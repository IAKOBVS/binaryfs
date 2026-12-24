/* F2: a mapped counter delivers SIGBUS when the file is truncated.
 *
 * The size is checked when the reader attaches (binaryfs.h:386) and again on
 * every access during revalidation (binaryfs.h:412-433).  A truncate that
 * lands between that check and the following atomic load is still not
 * noticed, and the load touches a page past EOF: SIGBUS.
 *
 * Build from the binaryfs repo root:
 *   cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I. \
 *      test/reproduce/f2-sigbus/repro.c -o /tmp/opencode/f2-sigbus
 * Run with core dumps disabled:
 *   ulimit -c 0 && /tmp/opencode/f2-sigbus
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "binaryfs.h"

int
main(void)
{
	char dir[] = "/tmp/opencode/f2-repro-XXXXXX";
	char path[BFS_PATH_MAX];
	bfs_writer_ty w = {0};
	int go[2];
	int ack[2];
	char c = 'x';

	if (!mkdtemp(dir)) {
		perror("mkdtemp");
		return 2;
	}
	if (snprintf(path, sizeof path, "%s/counter", dir) >= (int)sizeof path)
		return 2;

	/* Seed a valid counter. */
	if (bfs_writer_open(&w, path) != 0 || bfs_write(&w, 10) != 0) {
		fprintf(stderr, "setup: cannot create counter\n");
		return 2;
	}
	bfs_writer_close(&w);

	if (pipe(go) != 0 || pipe(ack) != 0) {
		perror("pipe");
		return 2;
	}

	pid_t pid = fork();
	if (pid < 0) {
		perror("fork");
		return 2;
	}
	if (pid == 0) {
		close(go[1]);
		close(ack[0]);
		bfs_reader_ty r = {0};
		int64_t v = 0;
		if (bfs_reader_open(&r, path) != 0)
			_exit(10);
		if (!bfs_read_weak(&r, &v)) /* attaches the mapping */
			_exit(11);
		if (write(ack[1], &c, 1) != 1)
			_exit(12);
		if (read(go[0], &c, 1) != 1)
			_exit(13);
		(void)bfs_read_weak(&r, &v); /* touches the truncated page */
		_exit(0);                  /* only reached if no SIGBUS */
	}

	close(go[0]);
	close(ack[1]);
	if (read(ack[0], &c, 1) != 1) {
		fprintf(stderr, "child never attached\n");
		kill(pid, SIGKILL);
		(void)waitpid(pid, NULL, 0);
		return 2;
	}

	/* Truncate the file the child has mapped. */
	int fd = open(path, O_WRONLY);
	if (fd < 0) {
		perror("open for truncate");
		kill(pid, SIGKILL);
		(void)waitpid(pid, NULL, 0);
		return 2;
	}
	if (ftruncate(fd, 0) != 0)
		perror("ftruncate");
	close(fd);

	if (write(go[1], &c, 1) != 1) {
		perror("write go");
		return 2;
	}

	int status = 0;
	if (waitpid(pid, &status, 0) != pid) {
		perror("waitpid");
		return 2;
	}

	if (WIFSIGNALED(status))
		printf("child died from signal %d (%s); SIGBUS = %d\n",
		       WTERMSIG(status), strsignal(WTERMSIG(status)), SIGBUS);
	else
		printf("child exited with %d\n", WEXITSTATUS(status));

	int reproduced = WIFSIGNALED(status) && WTERMSIG(status) == SIGBUS;
	printf("%s\n", reproduced
	                   ? "REPRODUCED: read after truncate raised SIGBUS"
	                   : "NOT REPRODUCED");

	(void)unlink(path);
	(void)rmdir(dir);
	return reproduced ? 0 : 1;
}
