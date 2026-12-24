/* F1: bfs_write() silently destroys a regular file at the counter path.
 *
 * Before the fix, bfs_internal_unlink_stale() unlinked ANY regular file
 * (wrong size or magic), so a misconfigured path or an unrelated file was
 * removed and replaced by a counter, and the writer reported success.
 * Recovery is now limited to empty or legacy text files, and anything else
 * makes bfs_write() return -EPROTO with the file preserved: this repro
 * exits 1 (NOT REPRODUCED) on the fixed tree.
 *
 * Build from the binaryfs repo root:
 *   cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I. \
 *      test/reproduce/f1-destructive-recovery/repro.c \
 *      -o /tmp/opencode/f1-destructive-recovery
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "binaryfs.h"

int
main(void)
{
	char dir[] = "/tmp/opencode/f1-repro-XXXXXX";
	char path[BFS_PATH_MAX];
	static const char payload[] = "irreplaceable user data, not a counter\n";
	struct stat before;
	struct stat after;
	bfs_internal_shm now = {0};
	bool exists;
	bool preserved;
	int n;

	if (!mkdtemp(dir)) {
		perror("mkdtemp");
		return 2;
	}
	if (snprintf(path, sizeof path, "%s/counter", dir) >= (int)sizeof path)
		return 2;

	/* A perfectly ordinary regular file, not a counter. */
	int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	if (fd < 0) {
		perror("open");
		return 2;
	}
	if (write(fd, payload, sizeof payload - 1) != (ssize_t)(sizeof payload - 1)) {
		perror("write");
		return 2;
	}
	close(fd);
	if (stat(path, &before) != 0) {
		perror("stat");
		return 2;
	}

	/* One write is enough to "recover" the path. */
	bfs_writer_ty w = {0};
	if (bfs_writer_open(&w, path) != 0)
		return 2;
	errno = 0;
	int rc = bfs_write(&w, 1234);
	int err = errno;
	bfs_writer_close(&w);

	exists = lstat(path, &after) == 0;
	int rfd = open(path, O_RDONLY);
	if (rfd >= 0) {
		n = (int)read(rfd, &now, sizeof now);
		close(rfd);
	} else {
		n = -1;
	}
	preserved = exists && after.st_dev == before.st_dev &&
	            after.st_ino == before.st_ino && n == (int)sizeof now &&
	            now.magic == BFS__MAGIC &&
	            bfs_internal_pack_value(now.packed) == 1234;

	printf("bfs_write rc=%d errno=%d\n", rc, err);
	printf("inode before=%llu after=%llu\n",
	       (unsigned long long)before.st_ino,
	       exists ? (unsigned long long)after.st_ino : 0ULL);
	printf("path now holds magic=0x%016llx value=%lld (BFS__MAGIC=0x%016llx)\n",
	       (unsigned long long)now.magic,
	       (long long)bfs_internal_pack_value(now.packed),
	       (unsigned long long)BFS__MAGIC);
	printf("original file preserved: %s\n", preserved ? "yes" : "no");
	printf("%s\n", rc == 0 && !preserved
	                   ? "REPRODUCED: the unrelated file was unlinked and replaced"
	                   : "NOT REPRODUCED");

	(void)unlink(path);
	(void)rmdir(dir);
	return rc == 0 && !preserved ? 0 : 1;
}
