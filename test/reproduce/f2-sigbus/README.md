# F2 - SIGBUS when the mapped counter is truncated

- **Finding:** A truncate/replace race can deliver SIGBUS to a reader: the
  file size is checked at attach and revalidated before each access, but not
  atomically with the load.
- **file:line:** `binaryfs.h:386` (size checked at attach),
  `binaryfs.h:412-433` (revalidation: `lstat`, `fstat` and size check on every
  access), faulting accesses at `binaryfs.h:504-507`.
- **Severity:** medium (improvement plan). Still open as a product limit: the
  fault is a race that no check can close without sealing or a handler.

## Expected vs actual

| | Behavior |
|---|---|
| Expected | A reader either notices the truncation and fails cleanly (`false` + errno, mapping detached), or the API guarantees no fault (e.g. by sealing the file, or documenting an enforceable contract). |
| Actual | If the truncate lands between revalidation and the load, the child is killed by `SIGBUS` (signal 7); the stock repro now usually sees the clean failure instead. |

The header documents "Never truncate a live counter file: a mapped process
can receive SIGBUS" (`binaryfs.h:11-16`), so the fault is a documented
contract violation by the truncating writer; revalidation narrows the window
but cannot close it.

## Exact command

From `/home/james/.local/src/iakobvs-workspace/binaryfs`:

```
cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I. \
   test/reproduce/f2-sigbus/repro.c -o /tmp/opencode/f2-sigbus
ulimit -c 0 && /tmp/opencode/f2-sigbus
```

(or `test/reproduce/f2-sigbus/run.sh`, which disables core dumps)

## Observed output

Before revalidation ran on every access (the child mapped the file and the
parent truncated it before the child's next read):

```
child died from signal 7 (Bus error); SIGBUS = 7
REPRODUCED: read after truncate raised SIGBUS
exit=0
```

Current tree (the second read revalidates, sees the new size, detaches, and
fails cleanly):

```
child exited with 0
NOT REPRODUCED
exit=1
```

Parent side: the child attaches a reader, reads once, signals the parent; the
parent `ftruncate()`s the counter to 0 from another fd and lets the child read
again. The faulting case needs the truncate to land between the child's
revalidation and its atomic load, which the pipe handshake does not force.

## Root cause analysis

`bfs_internal_attach()` checks `st.st_size == sizeof(bfs_internal_shm)`
(`binaryfs.h:384-386`), and `bfs_internal_revalidate()` now runs before every
access and detaches when the path's size no longer matches
(`binaryfs.h:412-433`). A truncate that lands after that check but before the
next `atomic_load` of `seq`/`value` still touches a page the kernel
invalidated on truncate, so the fault is `SIGBUS`. There is no handler and no
way for the caller to recover; the window is now one check-to-load gap instead
of a one-second rate-limit window.

## Reproducibility

A race, not deterministic: the child must be preempted between revalidation
and the load while the parent truncates. Before revalidation ran on every
access the window was up to one second, so it reproduced in practice; now it
needs the exact interleaving and the stock repro usually reports
`NOT REPRODUCED`. The fault itself is unchanged and is why the header forbids
truncating a live counter (`binaryfs.h:11-16`).

## Suggested fix direction (no code)

Make the contract explicit and hard to violate, and/or make truncation
detectable: writers should never truncate (create + `rename`/`link` a new
file); optionally seal counters (`F_SEAL_SHRINK` on a memfd) where available;
or revalidate on every read (one `fstat`, cost) / install a documented
SIGBUS-handling pattern. At minimum, document that a truncating writer is
unsupported and that revalidation cannot protect the reader.
