# F11 - atomic static assert checks the wrong type

- **Finding:** the header asserts `ATOMIC_LLONG_LOCK_FREE` while it uses
  `_Atomic int64_t` and `_Atomic uint64_t`, which on LP64 are `_Atomic long`
  and `_Atomic unsigned long`.
- **file:line:** `binaryfs.h` (static assertions near the implementation
  section).
- **Severity:** low (improvement plan).

## Expected vs actual

| | Behavior |
|---|---|
| Expected | The build fails if the atomic type actually used for the shared counter is not lock-free (and, since the counter is shared through `mmap`, ideally also documents the address-free requirement). |
| Actual | A target where `long` atomics are not lock-free but `long long` atomics are compiles fine, and the counter silently uses non-lock-free atomics in `MAP_SHARED` memory. |

## Exact command

From `/home/james/.local/src/iakobvs-workspace/binaryfs`:

```
test/reproduce/f11-atomic-asserts/run.sh
```

The shim `shim/stdatomic.h` reports `ATOMIC_LONG_LOCK_FREE` as 1 (the type
actually used on this target) while leaving `ATOMIC_LLONG_LOCK_FREE` at 2.

## Observed output

Before:

```
REPRODUCED: header accepts a non-lock-free int64_t atomic
```

After:

```
NOT REPRODUCED: header rejects a non-lock-free int64_t atomic
binaryfs.h:... error: static assertion failed: "need lock-free int64 atomics"
binaryfs.h:... error: static assertion failed: "need lock-free uint64 atomics"
```

## Root cause analysis

`ATOMIC_LLONG_LOCK_FREE` describes `long long`, not the typedef'd type the
code stores in the counter. The fix selects the macro with `_Generic` on
`int64_t`/`uint64_t`, so the assertion follows the actual type on every ABI,
and the comment records the address-free requirement of process-shared
atomics that no macro can check.

## Reproducibility

Always, on targets where `int64_t` is `long` (64-bit Linux). `run.sh` probes
for that and skips otherwise.
