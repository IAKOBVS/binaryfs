/* CBMC harness: bfs_internal_attach's success path.
 *
 * The four syscalls of the success path are harness seams (the file system
 * and the counter's inode are not modeled): open returns a fixed fd, fstat
 * reports a regular 24-byte file, mmap returns a harness-owned counter with
 * a valid magic, flock succeeds. Both callers are exercised - a reader
 * (no flock) and a writer (flock) - over the same counter.
 *
 * Asserted post-state per handle: the call succeeds, the mapping is the
 * counter, the anchoring fd is the one open returned, errno is unchanged
 * (success restores nothing here because nothing failed), and the path is
 * preserved.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cprover_stubs.h"

extern long __VERIFIER_nondet_long(void);
extern unsigned long __VERIFIER_nondet_ulong(void);

static void *harness_map_addr;
static int harness_open_fd;

static int
harness_open(const char *path, int flags)
{
	(void)path;
	(void)flags;
	return harness_open_fd;
}

static int
harness_fstat(int fd, struct stat *st)
{
	(void)fd;
	st->st_mode = S_IFREG | 0644;
	st->st_size = 24; /* BFS__COUNTER_SIZE */
	return 0;
}

static void *
harness_mmap(void *addr, size_t length, int prot, int flags, int fd,
             off_t offset)
{
	(void)addr;
	(void)length;
	(void)prot;
	(void)flags;
	(void)fd;
	(void)offset;
	return harness_map_addr;
}

static int
harness_flock(int fd, int op)
{
	(void)fd;
	(void)op;
	return 0;
}

#define open harness_open
#define fstat harness_fstat
#define mmap harness_mmap
#define flock harness_flock

#include "binaryfs.h"

int
main(void)
{
	bfs_internal_shm counter;
	bfs_internal_map r = {0};
	bfs_internal_map w = {0};

	counter.magic = BFS__MAGIC_CURRENT;
	counter.value = __VERIFIER_nondet_long();
	counter.seq = __VERIFIER_nondet_ulong();
	harness_map_addr = &counter;
	harness_open_fd = 3;

	memcpy(r.path, "/tmp/cbmc/r.bfs", sizeof "/tmp/cbmc/r.bfs");
	r.m = NULL;
	r.fd = -1;
	memcpy(w.path, "/tmp/cbmc/w.bfs", sizeof "/tmp/cbmc/w.bfs");
	w.m = NULL;
	w.fd = -1;

	int errno0 = errno;

	int rc = bfs_internal_attach(&r, false);
	__CPROVER_assert(rc == 0, "reader attach succeeds");
	__CPROVER_assert(r.m == &counter, "reader maps the counter");
	__CPROVER_assert(r.fd == harness_open_fd, "reader keeps the anchoring fd");
	__CPROVER_assert(errno == errno0, "reader attach leaves errno alone");
	__CPROVER_assert(strcmp(r.path, "/tmp/cbmc/r.bfs") == 0,
	                 "reader path preserved");

	rc = bfs_internal_attach(&w, true);
	__CPROVER_assert(rc == 0, "writer attach succeeds");
	__CPROVER_assert(w.m == &counter, "writer maps the counter");
	__CPROVER_assert(w.fd == harness_open_fd, "writer keeps the flock fd");
	__CPROVER_assert(errno == errno0, "writer attach leaves errno alone");
	__CPROVER_assert(strcmp(w.path, "/tmp/cbmc/w.bfs") == 0,
	                 "writer path preserved");
	return 0;
}
