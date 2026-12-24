# F14 - Successful bfs_write() leaves errno set

- **Finding (before):** After a link-`EEXIST` race, a successful `bfs_write()`
  returned 0 with `errno == EEXIST`, while a successful read preserved the
  caller's errno.
- **file:line (before):** `binaryfs.h:411-413` (`bfs_write` saved/restored
  errno only around revalidation) vs `binaryfs.h:344-346`
  (`bfs_read_weak_seq` did the same for reads); `binaryfs.h:399-401` (`link()`
  `EEXIST` tolerated without clearing errno).
- **Fixed in:** `binaryfs.h:650,694` - `bfs_write()` restores the caller's
  errno on success, as the read path does (`binaryfs.h:475,486`); the
  `EEXIST`-tolerant `link()` is at `binaryfs.h:638`.
- **Severity:** low (improvement plan).

## Expected vs actual

| | Behavior |
|---|---|
| Expected | Symmetric with the documented read behavior (`test.c:831-837`): a successful call preserves the caller's errno, or the header documents that errno is only meaningful when the return is negative. |
| Actual (before) | `bfs_write()` returns 0 with `errno == EEXIST`; the same process then reads with `errno` preset and the read keeps it. |

## Exact command

From `/home/james/.local/src/iakobvs-workspace/binaryfs`:

```
cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I. \
   test/reproduce/f14-errno-write/repro.c -o /tmp/opencode/f14-errno-write
/tmp/opencode/f14-errno-write
```

(or `test/reproduce/f14-errno-write/run.sh`)

## Observed output

Before (the bug):

```
bfs_write rc=0 errno=17 (File exists), link() raced: yes
bfs_read_weak_seq ok=1 value=5 errno=1234 (caller value kept: yes)
REPRODUCED: write succeeded but errno stayed EEXIST; read preserved 1234
exit=0
```

Current tree:

```
bfs_write rc=0 errno=0 (unset), link() raced: yes
bfs_read_weak_seq ok=1 value=5 errno=1234 (caller value kept: yes)
NOT REPRODUCED
exit=1
```

## Root cause analysis (before the fix)

`bfs_write()` saved and restored errno around `bfs_internal_revalidate()`,
but the creation path ran afterwards. On the first write to a missing path:
`open()` set `ENOENT`; `bfs_internal_create_file()` tolerated `link()` failing
with `EEXIST`, which left errno at `EEXIST`; the follow-up attach and the
atomic store succeeded without clearing errno (successful syscalls do not
reset it). The function returned 0 with the stale `EEXIST`.

The repro makes the race deterministic with a `link()` shim that wins the
link once (the same shim pattern `test.c` uses for `EINTR`). In production
this is a genuine race between two processes creating the counter between a
failed `open()` and the `link()`.

## Reproducibility

Race in production (two writers creating the same counter); deterministic in
the repro thanks to the link shim. The stale errno then persisted until some
later call changed it. Fixed: `bfs_write()` restores the caller's errno on
success (`binaryfs.h:650,694`), so the repro now reports NOT REPRODUCED.

## Suggested fix direction (implemented)

Save errno at entry and restore it on every success return of `bfs_write`
(mirroring the read path), which is what the current code does
(`binaryfs.h:650,694`).
