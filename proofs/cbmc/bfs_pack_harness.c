/* CBMC harness: the packed-word bit fields, exhaustively over all 32-bit
 * seq and value inputs (a bit-vector proof, not a sample).
 *
 * Asserted:
 *   - pack/unpack round-trips both halves;
 *   - the version bump changes only the version (modulo 256) and preserves
 *     the counter - even when the version wraps or the counter is all ones;
 *   - the counter increment changes only the counter (modulo 2^24) and
 *     preserves the version - even when the counter wraps.
 */
#include <stdint.h>

#include "cprover_stubs.h"
#include "binaryfs.h"

extern unsigned int __VERIFIER_nondet_uint(void);

int
main(void)
{
	uint32_t seq = __VERIFIER_nondet_uint();
	uint32_t value = __VERIFIER_nondet_uint();

	uint64_t p = bfs_internal_pack(seq, value);
	__CPROVER_assert(bfs_internal_pack_seq(p) == seq, "seq round-trips");
	__CPROVER_assert(bfs_internal_pack_value(p) == value, "value round-trips");
	__CPROVER_assert(bfs_internal_from_file(bfs_internal_to_file(p)) == p,
	                 "host/file conversion round-trips");

	uint32_t bumped = bfs_internal_seq_version_next(seq);
	__CPROVER_assert(bfs_internal_seq_version(bumped) ==
	                     (bfs_internal_seq_version(seq) + 1) % 256,
	                 "version bump advances modulo 256");
	__CPROVER_assert(bfs_internal_seq_counter(bumped) ==
	                     bfs_internal_seq_counter(seq),
	                 "version bump preserves the counter");

	uint32_t next = bfs_internal_seq_next(seq);
	__CPROVER_assert(bfs_internal_seq_version(next) ==
	                     bfs_internal_seq_version(seq),
	                 "counter increment preserves the version");
	__CPROVER_assert(bfs_internal_seq_counter(next) ==
	                     (bfs_internal_seq_counter(seq) + 1) % (1u << 24),
	                 "counter increment advances modulo 2^24");
	return 0;
}
