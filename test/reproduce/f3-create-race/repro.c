/* F3: a writer that loses the creation race can return a spurious -ENOENT.
 *
 * Two writers race to create a missing counter.  The loser's link() fails
 * with EEXIST (the winner linked first) and bfs_write() attaches to the
 * winner's file.  If that file is gone again by then - the winner unlinked
 * it, a stale-recovery pass removed it, or it crashed before publishing -
 * the attach fails with ENOENT and bfs_write() returns -ENOENT to the
 * caller, which consumers treat as fatal.  The write could simply retry the
 * create/attach sequence.
 *
 * This white-box reproduction shims link() so the first call reports EEXIST
 * without creating the destination (the winner's file vanished); the next
 * call behaves normally.
 *
 * Build from the binaryfs repo root:
 *   cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I. \
 *      test/reproduce/f3-create-race/repro.c \
 *      -o /tmp/opencode/f3-create-race
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int (*const real_link)(const char *, const char *) = link;
static int link_race_left;

static int
test_link(const char *oldpath, const char *newpath)
{
	if (link_race_left > 0) {
		--link_race_left;
		errno = EEXIST;
		return -1;
	}
	return real_link(oldpath, newpath);
}

#define link test_link
#include "binaryfs.h"
#undef link

int
main(void)
{
	char dir[] = "/tmp/opencode/f3-repro-XXXXXX";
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

	link_race_left = 1;
	errno = 0;
	int rc = bfs_write(&w, 5);
	printf("bfs_write rc=%d errno=%d (%s)\n", rc, errno, strerror(errno));
	printf("link race consumed: %s\n", link_race_left == 0 ? "yes" : "no");

	bfs_reader_ty r = {0};
	int64_t value = 0;
	bool have = false;
	if (bfs_reader_open(&r, path) == 0)
		have = bfs_read_weak(&r, &value);
	printf("counter readable: %s value=%lld\n", have ? "yes" : "no",
	       (long long)value);

	int reproduced = rc == -ENOENT;
	printf("%s\n", reproduced
	                   ? "REPRODUCED: lost create race returns spurious -ENOENT"
	                   : "NOT REPRODUCED");

	bfs_reader_close(&r);
	bfs_writer_close(&w);
	(void)unlink(path);
	(void)rmdir(dir);
	return reproduced ? 0 : 1;
}
