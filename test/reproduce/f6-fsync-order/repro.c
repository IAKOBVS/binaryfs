/* F6: the counter is linked into place without first fsyncing its data.
 *
 * bfs_internal_create_file() writes the 24-byte counter into a mkstemp()
 * file and link()s it to the final path. Nothing forces the data to disk
 * before the name becomes visible, so a crash between link() and writeback
 * can leave the path naming a file with unwritten (zero or partial) content.
 * A zero-length file is recoverable, but a partially written one is not: it
 * is neither empty nor legacy text, so the writer refuses it with -EPROTO.
 *
 * White-box reproduction: shim fsync() and link() to record the order in
 * which they are called while a counter is created, then require at least
 * one fsync() before the link().
 *
 * Build from the binaryfs repo root:
 *   cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I. \
 *      test/reproduce/f6-fsync-order/repro.c -o /tmp/opencode/f6-fsync-order
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int (*const real_fsync)(int) = fsync;
static int (*const real_link)(const char *, const char *) = link;

static char order[64];
static size_t order_len;

static void
record(char c)
{
	if (order_len + 1 < sizeof order)
		order[order_len++] = c;
}

static int
shim_fsync(int fd)
{
	record('s');
	return real_fsync(fd);
}

static int
shim_link(const char *oldpath, const char *newpath)
{
	record('l');
	return real_link(oldpath, newpath);
}

#define fsync shim_fsync
#define link  shim_link
#include "binaryfs.h"
#undef fsync
#undef link

int
main(void)
{
	char dir[] = "/tmp/opencode/f6-repro-XXXXXX";
	char path[BFS_PATH_MAX];

	(void)shim_fsync; /* the shim may not be called before the fix */
	if (!mkdtemp(dir)) {
		perror("mkdtemp");
		return 2;
	}
	if (snprintf(path, sizeof path, "%s/counter", dir) >= (int)sizeof path)
		return 2;

	bfs_writer_ty w = {0};
	int rc = bfs_writer_open(&w, path);
	if (rc == 0)
		rc = bfs_write(&w, 1);
	bfs_writer_close(&w);
	if (rc != 0) {
		fprintf(stderr, "setup failed: %d (%s)\n", rc, strerror(-rc));
		return 2;
	}

	printf("syscall order during create: %s\n", order_len ? order : "(none)");
	const char *first_sync = strchr(order, 's');
	const char *first_link = strchr(order, 'l');
	int reproduced = first_link == NULL || first_sync == NULL || first_sync > first_link;
	if (reproduced)
		printf("REPRODUCED: link() without a preceding fsync()\n");
	else
		printf("NOT REPRODUCED\n");

	(void)unlink(path);
	(void)rmdir(dir);
	return reproduced ? 0 : 1;
}
