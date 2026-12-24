/* CBMC harness: bfs_read_weak_seq's attach-failure path.
 *
 * A detached reader handle (m == NULL, non-empty path) makes
 * bfs_read_weak_seq enter bfs_internal_attach, whose first syscall is
 * open(). The file system is not modeled: open() is cut at a harness seam
 * that fails with an arbitrary non-EINTR errno (EINTR is retried by
 * bfs_internal_open, which no failing syscall here would ever leave).
 * Asserted on the failure path:
 *   - the call returns false and sets errno to the open() cause;
 *   - both output arguments are untouched;
 *   - the handle stays detached and its path is preserved.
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

extern int __VERIFIER_nondet_int(void);
extern long __VERIFIER_nondet_long(void);
extern unsigned long __VERIFIER_nondet_ulong(void);

static int last_open_errno;

static int
harness_open(const char *path, int flags)
{
	(void)path;
	(void)flags;
	int e = __VERIFIER_nondet_int();
	/* A failed syscall sets errno to a small positive value (Linux: the
	 * EHWPOISON..EHWPOISON range is far below 4096), so -errno cannot
	 * overflow; EINTR would be retried forever here. */
	__CPROVER_assume(e > 0 && e <= 4095 && e != EINTR);
	errno = e;
	last_open_errno = e;
	return -1;
}
#define open harness_open

#include "binaryfs.h"

int
main(void)
{
	bfs_reader_ty r = {0};

	strcpy(r.map.path, "/tmp/cbmc/d.bfs");
	r.map.m = NULL;
	r.map.fd = -1; /* a detached handle owns no fd (binaryfs.h) */

	int64_t v0 = __VERIFIER_nondet_long();
	uint64_t s0 = __VERIFIER_nondet_ulong();
	int64_t v = v0;
	uint64_t s = s0;

	bool ok = bfs_read_weak_seq(&r, &v, &s);

	__CPROVER_assert(!ok, "attach failure: the read fails");
	__CPROVER_assert(errno == last_open_errno,
	                 "attach failure: errno is the open() cause");
	__CPROVER_assert(v == v0 && s == s0,
	                 "attach failure: outputs untouched");
	__CPROVER_assert(r.map.m == NULL, "attach failure: still detached");
	__CPROVER_assert(strcmp(r.map.path, "/tmp/cbmc/d.bfs") == 0,
	                 "attach failure: path preserved");
	return 0;
}
