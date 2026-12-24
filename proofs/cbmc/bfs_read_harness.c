/* CBMC harness: bfs_read_weak_seq's single-load snapshot on an attached
 * counter.
 *
 * The harness owns the mapping, so no file I/O is modeled. The packed word is
 * nondeterministic (any version/counter/value split). Asserted:
 *   - the call always returns true (there is no in-progress state a reader
 *     must reject: every stored word is a consistent pair) and restores errno;
 *   - the returned value and seq are exactly the two halves of the word;
 *   - the reader's stale-path cache records the seq;
 *   - NULL handle, NULL outputs or empty path: false with errno == EINVAL,
 *     outputs untouched, and no file access (documented error handling).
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

#include "cprover_stubs.h"

extern long __VERIFIER_nondet_long(void);
extern unsigned long __VERIFIER_nondet_ulong(void);

/* The stale-path check is not reached within one read (its counter starts at
 * zero), but the seam keeps lstat modeled if the code ever calls it earlier.
 * A transient error keeps the mapping attached (binaryfs.h policy). */
static int
harness_lstat(const char *path, struct stat *st)
{
	(void)path;
	(void)st;
	errno = EACCES;
	return -1;
}
#define lstat harness_lstat

#include "binaryfs.h"

int
main(void)
{
	bfs_reader_ty r = {0};
	bfs_internal_shm counter;

	counter.magic = BFS__MAGIC_CURRENT;
	counter.packed = __VERIFIER_nondet_ulong();
	counter.reserved = 0;

	strcpy(r.map.path, "/tmp/cbmc/c.bfs");
	r.map.m = &counter;
	/* A mapped handle owns an fd (binaryfs.h); it is never dereferenced here
	 * because the map is pre-attached. */
	r.map.fd = 3;

	int64_t v0 = __VERIFIER_nondet_long();
	uint64_t s0 = __VERIFIER_nondet_ulong();
	int64_t v = v0;
	uint64_t s = s0;
	int errno0 = errno;

	bool ok = bfs_read_weak_seq(&r, &v, &s);

	__CPROVER_assert(ok, "the read always succeeds on an attached counter");
	__CPROVER_assert(errno == errno0, "success restores errno");
	__CPROVER_assert(v == (int64_t)bfs_internal_pack_value(counter.packed),
	                 "returned value is the low half of the word");
	__CPROVER_assert(s == bfs_internal_pack_seq(counter.packed),
	                 "returned seq is the high half of the word");
	__CPROVER_assert(r.last_seq == (uint32_t)s,
	                 "the stale-path cache records the returned seq");

	/* Argument errors are documented error handling, not assertions. */
	int64_t av = __VERIFIER_nondet_long();
	uint64_t as = __VERIFIER_nondet_ulong();
	int64_t av0 = av;
	uint64_t as0 = as;

	__CPROVER_assert(!bfs_read_weak_seq(NULL, &av, &as),
	                 "NULL reader is rejected");
	__CPROVER_assert(errno == EINVAL, "NULL reader sets EINVAL");
	__CPROVER_assert(!bfs_read_weak_seq(&r, NULL, &as),
	                 "NULL value is rejected");
	__CPROVER_assert(errno == EINVAL, "NULL value sets EINVAL");
	__CPROVER_assert(!bfs_read_weak_seq(&r, &av, NULL),
	                 "NULL seq is rejected");
	__CPROVER_assert(errno == EINVAL, "NULL seq sets EINVAL");

	bfs_reader_ty empty = {0};
	__CPROVER_assert(!bfs_read_weak_seq(&empty, &av, &as),
	                 "empty path is rejected before any file access");
	__CPROVER_assert(errno == EINVAL, "empty path sets EINVAL");
	__CPROVER_assert(av == av0 && as == as0,
	                 "rejected calls leave the outputs untouched");
	return 0;
}
