/* F14: a successful bfs_write() could return with errno set (stale EEXIST
 * from the internal link()), while a successful read preserves errno.
 *
 * Before the fix, bfs_write() saved/restored errno only around revalidation;
 * the read path did the same for reads.  During creation, link() failing with
 * EEXIST was deliberately tolerated but errno was left as EEXIST, and the
 * later successful attach/store never cleared it, so bfs_write() returned 0
 * with errno == EEXIST.  It now restores the caller's errno on success
 * (binaryfs.h:650,694), so this repro exits 1 (NOT REPRODUCED) on the fixed
 * tree.
 *
 * The creation race is made deterministic here by a link() shim that wins
 * the link once, exactly like test.c shims open()/write() for EINTR.
 *
 * Build from the binaryfs repo root:
 *   cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I. \
 *      test/reproduce/f14-errno-write/repro.c \
 *      -o /tmp/opencode/f14-errno-write
 */
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int (*const real_link)(const char *, const char *) = link;
static int link_calls;
static int repro_link(const char *oldpath, const char *newpath);

#define link repro_link
#include "binaryfs.h"
#undef link

static int
repro_link(const char *oldpath, const char *newpath)
{
	if (link_calls++ == 0) {
		/* Simulate another process winning the creation race. */
		int fd = open(newpath, O_CREAT | O_EXCL | O_WRONLY, 0644);
		if (fd < 0)
			return -1;
		bfs_internal_shm init = {.magic = BFS__MAGIC,
		                         .packed = bfs_internal_pack(0, 900)};
		ssize_t n = write(fd, &init, sizeof init);
		close(fd);
		if (n != (ssize_t)sizeof init)
			return -1;
	}
	return real_link(oldpath, newpath);
}

int
main(void)
{
	char dir[] = "/tmp/opencode/f14-repro-XXXXXX";
	char path[BFS_PATH_MAX];

	if (!mkdtemp(dir)) {
		perror("mkdtemp");
		return 2;
	}
	if (snprintf(path, sizeof path, "%s/counter", dir) >= (int)sizeof path)
		return 2;

	bfs_writer_ty w = {0};
	if (bfs_writer_open(&w, path) != 0)
		return 2;
	errno = 0;
	int rc = bfs_write(&w, 5);
	int werr = errno;
	bfs_writer_close(&w);
	printf("bfs_write rc=%d errno=%d (%s), link() raced: %s\n", rc, werr,
	       werr ? strerror(werr) : "unset", link_calls ? "yes" : "no");

	bfs_reader_ty r = {0};
	int64_t v = 0;
	uint64_t seq = 0;
	if (bfs_reader_open(&r, path) != 0)
		return 2;
	errno = 1234;
	bool ok = bfs_read_weak_seq(&r, &v, &seq);
	int rerr = errno;
	bfs_reader_close(&r);
	printf("bfs_read_weak_seq ok=%d value=%lld errno=%d (caller value kept: %s)\n",
	       ok, (long long)v, rerr, rerr == 1234 ? "yes" : "no");

	int reproduced = rc == 0 && werr == EEXIST && ok && rerr == 1234;
	printf("%s\n", reproduced
	                   ? "REPRODUCED: write succeeded but errno stayed EEXIST; read preserved 1234"
	                   : "NOT REPRODUCED");

	(void)unlink(path);
	(void)rmdir(dir);
	return reproduced ? 0 : 1;
}
