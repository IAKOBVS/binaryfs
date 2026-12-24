/* CBMC harness: bfs_write's packed publish on an attached counter.
 *
 * The harness owns the mapping, so no file I/O is modeled. The word is
 * nondeterministic (any version/counter/value split, so the version bump and
 * the counter increment are checked at their wrap boundaries too). Asserted:
 *   - an in-range call succeeds (rc == 0) and leaves errno alone;
 *   - the version advanced by exactly one modulo 256 and the counter by
 *     exactly one modulo 2^24, each inside its field: no carry between them;
 *   - the published value is the argument;
 *   - a following bfs_read_weak_seq accepts exactly that pair;
 *   - an out-of-range value is rejected with -ERANGE and stores nothing.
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

#include "binaryfs.h"

int
main(void)
{
	bfs_writer_ty w = {0};
	bfs_reader_ty r = {0};
	bfs_internal_shm counter;

	counter.magic = BFS__MAGIC_CURRENT;
	counter.packed = __VERIFIER_nondet_ulong();
	counter.reserved = 0;

	strcpy(w.map.path, "/tmp/cbmc/c.bfs");
	w.map.m = &counter;
	/* A mapped handle owns an fd (binaryfs.h); it is never dereferenced
	 * here because the map is pre-attached. */
	w.map.fd = 3;

	uint64_t p0 = counter.packed;
	uint32_t s0 = bfs_internal_pack_seq(p0);
	int64_t v = __VERIFIER_nondet_long();
	__CPROVER_assume(v >= 0 && v <= (int64_t)UINT32_MAX);
	int errno0 = errno;

	/* Out-of-range values are refused before anything is stored. */
	int64_t bad = __VERIFIER_nondet_long();
	__CPROVER_assume(bad < 0 || bad > (int64_t)UINT32_MAX);
	__CPROVER_assert(bfs_write(&w, bad) == -ERANGE, "out-of-range value is -ERANGE");
	__CPROVER_assert(counter.packed == p0, "rejected write stores nothing");

	int rc = bfs_write(&w, v);
	__CPROVER_assert(rc == 0, "bfs_write succeeds on an attached map");
	__CPROVER_assert(errno == errno0, "bfs_write restores errno on success");

	__CPROVER_assert(bfs_internal_seq_version(bfs_internal_pack_seq(counter.packed)) ==
	                     (bfs_internal_seq_version(s0) + 1) % 256,
	                 "version advanced by one modulo 256");
	__CPROVER_assert(bfs_internal_seq_counter(bfs_internal_pack_seq(counter.packed)) ==
	                     (bfs_internal_seq_counter(s0) + 1) % (1u << 24),
	                 "counter advanced by one modulo 2^24");
	__CPROVER_assert(bfs_internal_pack_value(counter.packed) == (uint32_t)v,
	                 "published value is the argument");

	/* A separate reader handle over the same shared mapping: its fields are
	 * initialised explicitly, never copied from the writer's handle. */
	strcpy(r.map.path, w.map.path);
	r.map.m = &counter;
	r.map.fd = 4;
	int64_t rv = 0;
	uint64_t rs = 0;
	bool ok = bfs_read_weak_seq(&r, &rv, &rs);
	__CPROVER_assert(ok, "reader accepts the published pair");
	__CPROVER_assert(rv == (int64_t)(uint32_t)v && rs == bfs_internal_pack_seq(counter.packed),
	                 "reader returns the published pair");
	return 0;
}
