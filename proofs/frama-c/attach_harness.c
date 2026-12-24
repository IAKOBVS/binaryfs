/* Frama-C WP harness for bfs_internal_attach's success path (binaryfs.h).
 *
 * Not part of the build or the default test run. Run from the binaryfs repo
 * root:
 *
 *   frama-c -wp -wp-rte -cpp-extra-args="-I." proofs/frama-c/attach_harness.c
 *
 * The four syscalls the success path makes are harness stubs: open returns a
 * fixed fd, fstat reports a regular 24-byte file, mmap returns a harness
 * counter whose magic is valid, flock succeeds. Everything else (fd checks,
 * size/magic validation order, handle update) is the production code.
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
#ifdef __FRAMAC__
#	include "__fc_builtin.h"
#endif

static void *harness_map_addr;
static int harness_open_fd;

/*@ assigns \nothing;
    ensures \result == harness_open_fd;
*/
static int
harness_open(const char *path, int flags)
{
	(void)path;
	(void)flags;
	return harness_open_fd;
}

/*@ requires \valid(st);
    assigns *st;
    ensures st->st_mode == (mode_t)(S_IFREG | 0644);
    ensures st->st_size == 24;
    ensures \result == 0;
*/
static int
harness_fstat(int fd, struct stat *st)
{
	(void)fd;
	st->st_mode = S_IFREG | 0644;
	st->st_size = 24; /* BFS__COUNTER_SIZE */
	return 0;
}

/*@ assigns \nothing;
    ensures \result == harness_map_addr;
*/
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

/*@ assigns \nothing;
    ensures \result == 0;
*/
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

int main(void)
{
	bfs_internal_shm counter;
	bfs_internal_map m;

	counter.magic = BFS__MAGIC_CURRENT;
	harness_map_addr = &counter;
	harness_open_fd = 3;

	m.m = NULL;
	m.fd = -1;
	memcpy(m.path, "/tmp/attach.bfs", sizeof "/tmp/attach.bfs");

	int rc = bfs_internal_attach(&m, false);

	/*@ assert rc == 0; */
	/*@ assert m.fd == 3; */
	/*@ assert m.m == &counter; */
	/*@ assert m.m->magic == BFS__MAGIC_CURRENT; */
	return 0;
}
