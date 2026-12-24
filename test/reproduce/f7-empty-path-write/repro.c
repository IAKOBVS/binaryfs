/* F7: bfs_write() on a closed/never-opened handle created and unlinked a
 * temporary file in the current working directory.
 *
 * Before the fix the empty-path check lived only in bfs_internal_init_map()
 * (binaryfs.h:438-454), not in bfs_write().  With path "", attach failed with
 * -ENOENT, then bfs_internal_create_file() built the template ".XXXXXX"
 * (binaryfs.h:619-625), created it in CWD, failed to link() it to "", and
 * unlinked it again (binaryfs.h:638-641).  inotify showed the create/delete.
 * bfs_write() now rejects an empty path with -EINVAL (binaryfs.h:648-649),
 * so this repro exits 1 (NOT REPRODUCED) on the fixed tree.
 *
 * Build from the binaryfs repo root:
 *   cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I. \
 *      test/reproduce/f7-empty-path-write/repro.c \
 *      -o /tmp/opencode/f7-empty-path-write
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#include "binaryfs.h"

static void
drain(int ifd, int *creates, int *deletes)
{
	_Alignas(struct inotify_event) char buf[4096];
	ssize_t n;
	while ((n = read(ifd, buf, sizeof buf)) > 0) {
		for (char *p = buf; p < buf + n;) {
			struct inotify_event *ev = (struct inotify_event *)p;
			if (ev->len && (ev->mask & (IN_CREATE | IN_DELETE))) {
				printf("  inotify: %s %s\n",
				       (ev->mask & IN_CREATE) ? "CREATE" : "DELETE",
				       ev->name);
				if (ev->mask & IN_CREATE)
					++*creates;
				if (ev->mask & IN_DELETE)
					++*deletes;
			}
			p += sizeof *ev + ev->len;
		}
	}
}

static int
count_entries(const char *path)
{
	DIR *d = opendir(path);
	int n = 0;
	if (!d)
		return -1;
	while (readdir(d))
		++n;
	closedir(d);
	return n - 2; /* . and .. */
}

int
main(void)
{
	char dir[] = "/tmp/opencode/f7-repro-XXXXXX";
	int creates = 0;
	int deletes = 0;

	if (!mkdtemp(dir)) {
		perror("mkdtemp");
		return 2;
	}
	if (chdir(dir) != 0) {
		perror("chdir");
		return 2;
	}

	int ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (ifd < 0) {
		perror("inotify_init1");
		return 2;
	}
	if (inotify_add_watch(ifd, ".", IN_CREATE | IN_DELETE) < 0) {
		perror("inotify_add_watch");
		return 2;
	}

	printf("never-opened handle {0}:\n");
	bfs_writer_ty w = {0};
	errno = 0;
	int rc1 = bfs_write(&w, 7);
	printf("  bfs_write rc=%d errno=%d (%s)\n", rc1, errno, strerror(errno));
	drain(ifd, &creates, &deletes);

	printf("opened-then-closed handle:\n");
	bfs_writer_ty w2 = {0};
	char path[BFS_PATH_MAX];
	if (snprintf(path, sizeof path, "%s/counter", dir) >= (int)sizeof path)
		return 2;
	if (bfs_writer_open(&w2, path) != 0)
		return 2;
	bfs_writer_close(&w2);
	errno = 0;
	int rc2 = bfs_write(&w2, 8);
	printf("  bfs_write rc=%d errno=%d (%s)\n", rc2, errno, strerror(errno));
	drain(ifd, &creates, &deletes);

	int left = count_entries(".");
	printf("temporary files created in CWD: %d, deleted: %d, left behind: %d\n",
	       creates, deletes, left);

	int reproduced = creates == deletes && creates >= 2 && left == 0 &&
	                 rc1 == -ENOENT && rc2 == -ENOENT;
	printf("%s\n", reproduced
	                   ? "REPRODUCED: empty-path write created and removed temp files in CWD"
	                   : "NOT REPRODUCED");

	close(ifd);
	if (chdir("/") != 0)
		return 2;
	(void)rmdir(dir);
	return reproduced ? 0 : 1;
}
