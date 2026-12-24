/* libFuzzer harness for the internal parsers in binaryfs.h.
 *
 * binaryfs.h is header-only, so a TU that includes it can reach its static
 * inline internals. This harness drives the three pure-ish parsers:
 *
 *   - bfs_internal_magic_version: the magic/version tag check;
 *   - bfs_internal_legacy_text:  the legacy decimal-text parser;
 *   - bfs_internal_stale_recoverable: the stale-recovery predicate (the
 *     legacy parser plus the empty/regular-file checks).
 *
 * Each input is compared against a reference model of the documented
 * grammar, so disagreements (not only crashes) fail the run.
 *
 * Build and run (kept out of every default build; see README.md):
 *   clang -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I. \
 *       -fsanitize=fuzzer,address,undefined -g \
 *       test/fuzz/legacy_fuzz.c -o /tmp/opencode/legacy_fuzz
 *   /tmp/opencode/legacy_fuzz -runs=200000 test/fuzz/corpus
 */
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "binaryfs.h"

/* Reference model of the legacy-text grammar accepted by
 * bfs_internal_legacy_text: 1..BFS__LEGACY_MAX bytes, an optional sign, at
 * least one digit, then only digits followed by trailing blanks. */
static bool
ref_legacy_text(const uint8_t *b, size_t n)
{
	size_t i = 0;
	size_t digits = 0;

	if (n == 0 || n > BFS__LEGACY_MAX)
		return false;
	if (b[i] == '-' || b[i] == '+')
		++i;
	for (; i < n; ++i) {
		if (b[i] >= '0' && b[i] <= '9') {
			++digits;
			continue;
		}
		break;
	}
	if (!digits)
		return false;
	for (; i < n; ++i)
		if (b[i] != '\n' && b[i] != '\r' && b[i] != ' ' && b[i] != '\t')
			return false;
	return true;
}

/* One regular file reused across inputs; libFuzzer runs in one process. */
static int scratch_fd = -1;
static char scratch_path[BFS_PATH_MAX];

static void
scratch_cleanup(void)
{
	if (scratch_fd >= 0) {
		close(scratch_fd);
		scratch_fd = -1;
	}
	if (scratch_path[0] != '\0') {
		unlink(scratch_path);
		scratch_path[0] = '\0';
	}
}

static void
scratch_init(void)
{
	const char *tmpdir = getenv("TMPDIR");

	if (scratch_fd >= 0)
		return;
	if (!tmpdir || !*tmpdir)
		tmpdir = "/tmp";
	int n = snprintf(scratch_path, sizeof scratch_path,
	                 "%s/binaryfs-fuzz-XXXXXX", tmpdir);
	if (n < 0 || n >= (int)sizeof scratch_path)
		abort();
	scratch_fd = mkstemp(scratch_path);
	if (scratch_fd < 0)
		abort();
	if (atexit(scratch_cleanup) != 0)
		abort();
}

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	/* Magic/version tag: only the first 8 bytes matter, zero padded. */
	uint64_t raw = 0;

	memcpy(&raw, data, size < sizeof raw ? size : sizeof raw);
	unsigned version = bfs_internal_magic_version(raw);
	if (version > 2)
		abort(); /* total function: 0 (unknown), 1 (V1) or 2 (V2) */
	if ((raw == BFS__MAGIC_V1) != (version == 1))
		abort(); /* exact tag iff version 1 */
	if ((raw == BFS__MAGIC_V2) != (version == 2))
		abort(); /* exact tag iff version 2 */

	/* The legacy parser and the stale-recovery predicate read a regular
	 * file, so stage the input there. */
	scratch_init();
	if (ftruncate(scratch_fd, 0) < 0)
		abort();
	if (size > 0 && pwrite(scratch_fd, data, size, 0) != (ssize_t)size)
		abort();
	if (lseek(scratch_fd, 0, SEEK_SET) < 0)
		abort();
	if (bfs_internal_legacy_text(scratch_fd, (off_t)size) !=
	    ref_legacy_text(data, size))
		abort(); /* parser disagrees with its documented grammar */

	int out = -1;
	bool recovered = bfs_internal_stale_recoverable(scratch_path, &out);
	if (recovered != (out >= 0))
		abort(); /* contract: the fd is set iff the file is recoverable */
	if (out >= 0)
		close(out);
	if (recovered != (size == 0 || ref_legacy_text(data, size)))
		abort(); /* recoverable iff empty or legacy text */

	/* A short read (a pipe holding fewer bytes than claimed) must be
	 * rejected, not parsed. */
	int p[2];
	if (pipe(p) == 0) {
		size_t w = size < BFS__LEGACY_MAX - 1 ? size : BFS__LEGACY_MAX - 1;
		if (w > 0 && write(p[1], data, w) != (ssize_t)w)
			abort();
		close(p[1]);
		if (bfs_internal_legacy_text(p[0], (off_t)w + 1))
			abort(); /* short read accepted */
		close(p[0]);
	}

	/* A non-regular path (a directory) is never recoverable. */
	out = -1;
	if (bfs_internal_stale_recoverable(".", &out) || out != -1)
		abort(); /* directory treated as recoverable */

	/* A racing remover can delete the path between the caller's lstat and
	 * this open; the failure arm must report false and leave the fd unset. */
	char missing[BFS_PATH_MAX];
	if (strlen(scratch_path) + sizeof ".missing" <= sizeof missing) {
		strcpy(missing, scratch_path);
		strcat(missing, ".missing");
		out = -1;
		if (bfs_internal_stale_recoverable(missing, &out) || out != -1)
			abort(); /* missing path treated as recoverable */
	}
	return 0;
}
