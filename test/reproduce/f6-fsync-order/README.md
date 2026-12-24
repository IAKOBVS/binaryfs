# F6 - counter linked into place without fsync

- **Finding:** `bfs_internal_create_file()` writes the counter into a
  `mkstemp()` file and `link()`s it to the final path without fsyncing the
  data first.
- **file:line:** `binaryfs.h` (`bfs_internal_create_file`, reached from
  `bfs_write` on first creation).
- **Severity:** low (improvement plan).

## Expected vs actual

| | Behavior |
|---|---|
| Expected | The 24-byte counter is durable on disk before its name becomes visible, so a crash cannot expose a partially written file. |
| Actual | `link()` is the first operation that touches persistent state; a crash after it can leave a zero or partially written counter. An empty file is recoverable, but a partially written one is neither empty nor legacy text, so the writer refuses it with `-EPROTO` forever. |

## Exact command

From `/home/james/.local/src/iakobvs-workspace/binaryfs`:

```
test/reproduce/f6-fsync-order/run.sh
```

or

```
cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I. \
   test/reproduce/f6-fsync-order/repro.c -o /tmp/opencode/f6-fsync-order
/tmp/opencode/f6-fsync-order
```

## Observed output

Before:

```
syscall order during create: l
REPRODUCED: link() without a preceding fsync()
```

After:

```
syscall order during create: sl
NOT REPRODUCED
```

## Root cause analysis

The temporary counter is created, filled and `link()`ed in one go. Nothing
orders the data write against the link, so the directory entry can reach disk
before the file contents. The reproduction shims `fsync()` and `link()` to
record their call order during a real creation: before the fix no `fsync()`
is issued at all (order `l`), after it the file is synced first (order `sl`).

## Reproducibility

Always (deterministic). The shim observes the call order, not a real crash.
