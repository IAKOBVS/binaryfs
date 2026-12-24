/* Shim for the F11 reproduction.
 *
 * binaryfs.h uses _Atomic int64_t and _Atomic uint64_t, which on this
 * LP64 target are _Atomic long and _Atomic unsigned long, yet it asserts
 * ATOMIC_LLONG_LOCK_FREE. Pretend the platform reports the type that is
 * actually used as not lock-free while the (unused) long long type is
 * lock-free; the correct assertion must reject this.
 */
#ifndef BFS_REPRO_STDATOMIC_H
#define BFS_REPRO_STDATOMIC_H

#include_next <stdatomic.h>

#undef ATOMIC_LLONG_LOCK_FREE
#define ATOMIC_LLONG_LOCK_FREE 2
#undef ATOMIC_LONG_LOCK_FREE
#define ATOMIC_LONG_LOCK_FREE 1

#endif /* BFS_REPRO_STDATOMIC_H */
