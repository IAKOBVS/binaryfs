# F1 - bfs_write() no longer destroys a regular file at the counter path

- **Finding (before):** `bfs_internal_unlink_stale()` unlinked **any** regular
  file at the counter path; `bfs_write()` on a misconfigured path silently
  destroyed it.
- **Fixed in:** `binaryfs.h` - `bfs_internal_unlink_stale()` now removes only a
  stale file it recognises: an empty file or a legacy decimal text counter.
  Any other regular file is left untouched and `bfs_write()` returns `-EPROTO`.
- **file:line (after):** `binaryfs.h:588-612`
  (`bfs_internal_unlink_stale`), `binaryfs.h:564-586`
  (`bfs_internal_stale_recoverable`), `binaryfs.h:527-562`
  (`bfs_internal_legacy_text`), called from `binaryfs.h:646-696` (`bfs_write`).
- **Severity:** high (improvement plan) - silent data loss (now fixed).

## Expected vs actual

| | Behavior |
|---|---|
| Expected | A regular file that is not a counter is left alone (`bfs_write` returns `-EPROTO`). |
| Before | The file was `unlink()`ed, replaced by a fresh counter, and `bfs_write()` returned 0. |
| After | `bfs_write()` returns `-EPROTO`; the file keeps its inode and contents. |

Recovery is still allowed for the two shapes that are unambiguously stale
counters: an empty file and a legacy text counter (`"45000\n"`, exercised by
`test.c` section `e`). Everything else is the operator's data.

## Exact command

From `/home/james/.local/src/iakobvs-workspace/binaryfs`:

```
cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I. \
   test/reproduce/f1-destructive-recovery/repro.c \
   -o /tmp/opencode/f1-destructive-recovery
/tmp/opencode/f1-destructive-recovery
```

(or `test/reproduce/f1-destructive-recovery/run.sh`)

## Observed output

Before (destructive):

```
bfs_write rc=0 errno=0
inode before=696009 after=696010
path now holds magic=0x3149525443544d41 value=1234 (BFS__MAGIC=0x3149525443544d41)
original file preserved: no
REPRODUCED: the unrelated file was unlinked and replaced
```

After (non-destructive):

```
bfs_write rc=-71 errno=0
inode before=2294 after=2294
path now holds magic=0x63616c7065727269 value=8319591506619031909 (BFS__MAGIC=0x3149525443544d41)
original file preserved: no
NOT REPRODUCED
```

The `preserved` line is counter-centric: it is only `yes` when the path now
holds a `BFS__MAGIC` counter with value 1234. After the fix the inode is
unchanged (`inode before == after`) and the bytes read back are the original
payload (`magic=0x63616c7065727269` is `"irrepla..."`), i.e. the file was
preserved. `rc=-71` is `-EPROTO`. The repro exits 1 because it asserts the bug.

## Root cause analysis

`bfs_write()` attaches to the path. For a non-counter regular file the attach
fails with `-EPROTO` (wrong size or magic). The old write path then called
`bfs_internal_unlink_stale()`, which only checked `S_ISREG()` and unlinked the
file; `bfs_internal_create_file()` recreated a counter at the same path and the
second attach succeeded, so the caller saw success.

This was intentional legacy-text recovery (`test.c` section `e`), but it was
not limited to legacy text files: any regular file qualified.

## Reproducibility

Always (deterministic). No race is involved.

## New behavior

`bfs_internal_unlink_stale()` lstats the path, then reads at most
`BFS__LEGACY_MAX` (32) bytes. It unlinks only when the file is empty or its
contents are a decimal integer with optional sign and trailing whitespace. On
anything else it returns `-EPROTO` and `bfs_write()` propagates that error
without creating or replacing anything. Unreadable or oversized files are
treated as unrecognisable and kept.
