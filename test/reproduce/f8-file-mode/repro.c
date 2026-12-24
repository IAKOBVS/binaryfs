/* F8: the counter file mode ignores the process umask.
 *
 * bfs_internal_create_file() hardcodes fchmod(fd, 0644), so a restrictive
 * umask is discarded and the counter is world-readable.
 *
 * Build from the binaryfs repo root:
 *   cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I. \
 *      test/reproduce/f8-file-mode/repro.c \
 *      -o /tmp/opencode/f8-file-mode
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "binaryfs.h"

int
main(void)
{
	char dir[] = "/tmp/opencode/f8-repro-XXXXXX";
	char path[BFS_PATH_MAX];

	if (!mkdtemp(dir)) {
		perror("mkdtemp");
		return 2;
	}
	if (snprintf(path, sizeof path, "%s/counter", dir) >= (int)sizeof path)
		return 2;

	mode_t old_umask = umask(0077);
	bfs_writer_ty w = {0};
	int rc = bfs_writer_open(&w, path);
	if (rc == 0)
		rc = bfs_write(&w, 1);
	umask(old_umask);
	if (rc != 0) {
		fprintf(stderr, "setup failed: %d (%s)\n", rc, strerror(-rc));
		return 2;
	}
	bfs_writer_close(&w);

	struct stat st;
	if (stat(path, &st) != 0) {
		perror("stat");
		return 2;
	}
	mode_t mode = st.st_mode & 0777;
	printf("umask=0077 counter mode=%04o\n", (unsigned)mode);

	int reproduced = (mode & 0077) != 0;
	if (reproduced)
		printf("REPRODUCED: counter mode %04o ignores umask 0077\n",
		       (unsigned)mode);
	else
		printf("NOT REPRODUCED\n");

	(void)unlink(path);
	(void)rmdir(dir);
	return reproduced ? 0 : 1;
}
