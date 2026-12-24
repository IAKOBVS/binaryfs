/* F11: the atomic static assert covers the wrong type.
 *
 * binaryfs.h stores the counter in _Atomic int64_t and _Atomic uint64_t
 * (on this LP64 target: _Atomic long / _Atomic unsigned long), but asserts
 * ATOMIC_LLONG_LOCK_FREE == 2. A target where `long` atomics are not
 * lock-free would pass the check and then silently use non-lock-free
 * atomics in MAP_SHARED memory.
 *
 * White-box reproduction: a shim <stdatomic.h> reports the actually-used
 * type as not lock-free while keeping `long long` lock-free. The header
 * must refuse to compile; if it compiles, the assert is checking the
 * wrong type.
 *
 * Build from the binaryfs repo root:
 *   cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror \
 *      -Itest/reproduce/f11-atomic-asserts/shim -I. \
 *      test/reproduce/f11-atomic-asserts/repro.c -o /tmp/opencode/f11-atomic-asserts
 */
#include <stdint.h>

#include "binaryfs.h"

int
main(void)
{
	return (int)sizeof(bfs_reader_ty) - (int)sizeof(bfs_reader_ty);
}
