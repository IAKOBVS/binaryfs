# F4 - torn `(value, seq)` pair

- **Finding:** a reader can pair an old seq with a new value, because it loaded
  seq before value while the writer stores value before bumping seq.
- **file:line:** `binaryfs.h` `bfs_read_weak_seq()` (the seq/value loads) and
  `bfs_write()` (the value store and seq bump).
- **Severity:** low (improvement plan).

## Expected vs actual

| | Behavior |
|---|---|
| Expected | A returned `(value, seq)` pair belongs to one write: `seq` never describes an older state than `value`. |
| Actual (before) | `bfs_read_weak_seq()` loads seq, then value. A write that completes in between returns the old seq with the new value. |

## Exact command

From `/home/james/.local/src/iakobvs-workspace/binaryfs`:

```
cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I. \
   test/reproduce/f4-torn-pair/repro.c -o /tmp/opencode/f4-torn-pair
/tmp/opencode/f4-torn-pair
```

(or `test/reproduce/f4-torn-pair/run.sh`)

## Observed output

Before the fix:

```
reads=1535947 last value=2000000 last seq=2000001 mismatched pairs=336
REPRODUCED: reader paired an old seq with a new value
```

After the fix:

```
reads=2004480 last value=2000000 last seq=4000002 mismatched pairs=0
OK: every returned (seq, value) pair is consistent
```

## How it reproduces

A forked writer publishes `value = 1, 2, 3, ...`. The reader checks that every
returned pair lies on the single line that relates seq to value for this
counter (`seq` is a linear function of `value`), so it does not hard-code how
many seq steps a write performs. A torn pair - an old seq with a newer value -
deviates from that line.

The window is small, so it needs ~2M reads: each read and write does one
`lstat()` (revalidation), which gives the writer's value-store/seq-bump window
a measurable chance to land inside the reader's seq/value window. Before the
fix roughly one read in 6000 was torn.

## Root cause analysis

The writer stored `value` (relaxed) and then bumped `seq` (release); the
reader loaded `seq` (acquire) and then `value` (relaxed). Acquire/release makes
a new seq guarantee a matching-or-newer value, but not the reverse: a value
store can complete while the reader is between its two loads, so the reader
returns the previous seq with the new value.

## Fix

The counter is now a seqlock:

- writer: seq goes odd (`fetch_add`, acq_rel) before the value store, and even
  again (`fetch_add`, release) after it;
- reader: load seq, load value, acquire fence, re-load seq; retry while seq
  changed or is odd, bounded (`BFS__READ_TRIES`). On exhaustion the read fails
  with `EAGAIN` instead of returning a pair that may not match.

## Remaining limits

The pair is consistent on success, but the C11 guarantees still rest on the
counter atomics being lock-free and address-free (asserted, though
address-freeness is not formalised by C11), and a seq wrap after 2^63 writes
is not handled specially. Under a writer that never pauses the bounded retry
can give up with `EAGAIN`; callers already retry on `false`.
