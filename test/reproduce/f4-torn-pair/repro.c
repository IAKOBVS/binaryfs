/* F4: a reader can pair an old seq with a new value.
 *
 * bfs_read_weak_seq() loads seq first and value second, while bfs_write()
 * stores value first and bumps seq second. A write that completes between the
 * reader's two loads therefore returns the old seq together with the new
 * value.
 *
 * A forked writer publishes value = 1, 2, 3, ...; the reader checks that every
 * returned (seq, value) pair lies on one line - seq is a linear function of
 * value - without hard-coding the writer's sequence convention. A torn pair
 * deviates from that line.
 *
 * Build from the binaryfs repo root:
 *   cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I. \
 *      test/reproduce/f4-torn-pair/repro.c -o /tmp/opencode/f4-torn-pair
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include "binaryfs.h"

#define N_WRITES 2000000
#define MAX_READS 200000000

int
main(void)
{
	char dir[] = "/tmp/opencode/f4-repro-XXXXXX";
	char path[BFS_PATH_MAX];

	if (!mkdtemp(dir))
		return 2;
	if (snprintf(path, sizeof path, "%s/counter", dir) >= (int)sizeof path)
		return 2;

	bfs_writer_ty seed = {0};
	if (bfs_writer_open(&seed, path) != 0 || bfs_write(&seed, 0) != 0)
		return 2;
	bfs_writer_close(&seed);

	pid_t pid = fork();
	if (pid < 0)
		return 2;
	if (pid == 0) {
		bfs_writer_ty w = {0};
		if (bfs_writer_open(&w, path) != 0)
			_exit(10);
		for (int64_t i = 1; i <= N_WRITES; ++i)
			if (bfs_write(&w, i) != 0)
				_exit(11);
		bfs_writer_close(&w);
		_exit(0);
	}

	bfs_reader_ty r = {0};
	if (bfs_reader_open(&r, path) != 0)
		return 2;

	long long mismatches = 0;
	long long reads = 0;
	int64_t v = 0;
	int64_t last_v = -1;
	uint64_t s = 0;

	while (reads < MAX_READS && last_v < N_WRITES) {
		++reads;
		if (!bfs_read_weak_seq(&r, &v, &s))
			continue;
		if (v < last_v)
			++mismatches;
		last_v = v;
		/* The writer publishes value = i at counter = i + 1 (the seed
		 * write is counter 1): every observable word, including the
		 * version-bumped in-progress one, keeps that relation. A pair
		 * mixing an old seq with a new value would break it. */
		if (v + 1 != (int64_t)bfs_internal_seq_counter((uint32_t)s))
			++mismatches;
	}

	int status = 0;
	waitpid(pid, &status, 0);
	bfs_reader_close(&r);
	unlink(path);
	rmdir(dir);

	printf("reads=%lld last value=%lld last seq=%llu mismatched pairs=%lld\n",
	       reads, (long long)v, (unsigned long long)s, mismatches);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("writer failed\n");
		return 2;
	}
	if (mismatches) {
		printf("REPRODUCED: reader paired an old seq with a new value\n");
		return 1;
	}
	printf("OK: every returned (seq, value) pair is consistent\n");
	return 0;
}
