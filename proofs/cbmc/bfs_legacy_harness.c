/* CBMC harness: bfs_internal_legacy_text grammar/bound contract.
 *
 * The file content is a harness-owned symbolic buffer of BFS__LEGACY_MAX
 * bytes; read() is cut at a harness seam that returns a nondeterministic
 * length in 0 .. count (or -1 with a non-EINTR errno) and fills the buffer
 * from that content. No file system is modeled.
 *
 * Contract asserted (the one documented in test/fuzz/README.md):
 *   - accepted text is 1 .. BFS__LEGACY_MAX bytes (size bound honored);
 *   - accepted text matches  [sign] digit+ blank*  covering exactly the
 *     bytes read, where blank is '\n', '\r', ' ' or '\t' - stated here as an
 *     existential split point, independently of the implementation's scan;
 *   - rejected text is never a legacy counter (completeness);
 *   - every buf[i] access is in bounds (--bounds-check), so neither
 *     acceptance nor rejection reads past the buffer.
 *
 * With -DCHECK_INT64_RANGE the numeric range is also asserted: that is NOT
 * a contract of this function (it never parses the value; BFS__LEGACY_MAX's
 * int64 example is illustrative), so that run is expected to report a
 * counterexample and is recorded as a finding, not as a failed proof.
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cprover_stubs.h"

#define HARNESS_BUF_MAX 32

extern int __VERIFIER_nondet_int(void);
extern long __VERIFIER_nondet_long(void);

static char content[HARNESS_BUF_MAX];
static ssize_t last_read_n;

static ssize_t
harness_read(int fd, void *buf, size_t count)
{
	(void)fd;
	int r = __VERIFIER_nondet_int();
	ssize_t n;
	if (r < 0) {
		errno = EIO; /* a failed read; EINTR would be retried */
		n = -1;
	} else {
		n = (ssize_t)r;
		__CPROVER_assume((size_t)n <= count);
		/* Fill the whole buffer: only i < n is ever read, and those
		 * bytes equal content[i]. */
		memcpy(buf, content, count);
	}
	last_read_n = n;
	return n;
}
#define read harness_read

#include "binaryfs.h"

_Static_assert(HARNESS_BUF_MAX == BFS__LEGACY_MAX, "buffer bound");

/* Declarative grammar: exists a split point j such that the bytes after the
 * optional sign and before j are all digits (at least one) and the bytes
 * from j to n are all blanks. Different structure from the implementation,
 * which scans for the first non-digit. */
static bool
grammar(const char *b, size_t n)
{
	size_t i0 = 0;
	if (n == 0 || n > BFS__LEGACY_MAX)
		return false;
	if (b[0] == '-' || b[0] == '+')
		i0 = 1;
	for (size_t j = i0; j <= n; ++j) {
		bool digits_ok = j > i0;
		for (size_t k = i0; k < j; ++k)
			if (!(b[k] >= '0' && b[k] <= '9'))
				digits_ok = false;
		bool blanks_ok = true;
		for (size_t k = j; k < n; ++k)
			if (b[k] != '\n' && b[k] != '\r' && b[k] != ' ' &&
			    b[k] != '\t')
				blanks_ok = false;
		if (digits_ok && blanks_ok)
			return true;
	}
	return false;
}

#ifdef CHECK_INT64_RANGE
/* Exact int64 fit of the decimal text, saturating parse. */
static bool
fits_int64(const char *b, size_t n)
{
	size_t i = 0;
	bool neg = false;
	unsigned long long acc = 0;
	unsigned long long lim = (1ULL << 63) - 1;

	if (n && (b[0] == '-' || b[0] == '+')) {
		neg = b[0] == '-';
		i = 1;
	}
	if (neg)
		lim = 1ULL << 63;
	for (; i < n; ++i) {
		char c = b[i];
		if (c < '0' || c > '9')
			break;
		unsigned d = (unsigned)(c - '0');
		if (acc > (lim - d) / 10)
			return false;
		acc = acc * 10 + d;
	}
	return acc <= lim;
}
#endif

int main(void)
{
	int fd = __VERIFIER_nondet_int();
	off_t size = (off_t)__VERIFIER_nondet_long();

	/* Globals are zero-initialized by C, so make the file content symbolic
	 * explicitly; otherwise the accepted-text assertions are vacuous. */
	for (size_t i = 0; i < HARNESS_BUF_MAX; ++i)
		content[i] = (char)__VERIFIER_nondet_int();

	last_read_n = -2; /* sentinel: read not called */
	bool ok = bfs_internal_legacy_text(fd, size);
	ssize_t n = last_read_n;

	__CPROVER_assert(!ok || (size > 0 && size <= BFS__LEGACY_MAX),
	                 "accepted size is within 1..BFS__LEGACY_MAX");
	if (ok) {
		__CPROVER_assert(n >= 0 && (size_t)n == (size_t)size,
		                 "accepted only after a full read");
		__CPROVER_assert(grammar(content, (size_t)n),
		                 "accepted text matches [sign]digits+ blanks*");
	} else {
		__CPROVER_assert(!(n >= 0 && (size_t)n == (size_t)size &&
		                   size > 0 && size <= BFS__LEGACY_MAX &&
		                   grammar(content, (size_t)size)),
		                 "rejected text is not a legacy counter");
	}
#ifdef CHECK_INT64_RANGE
	if (ok)
		__CPROVER_assert(fits_int64(content, (size_t)size),
		                 "accepted text fits int64 (not a contract)");
#endif
	return 0;
}
