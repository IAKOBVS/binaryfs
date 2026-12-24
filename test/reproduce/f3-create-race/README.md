# F3 - lost creation race returns a spurious -ENOENT

- **Finding:** `bfs_write()` cannot recover when it loses the counter
  creation race and the winner's file is already gone again; it returns
  `-ENOENT` (or `-EBUSY` when the winner still holds the lock).
- **file:line:** `binaryfs.h:460-471` (`bfs_write` create/attach sequence),
  `binaryfs.h:429-450` (`bfs_internal_create_file`, link EEXIST is treated as
  success), `binaryfs.h:417-426` (`bfs_internal_unlink_stale` can return
  `-ENOENT` when another writer removed the stale file first).
- **Severity:** medium (improvement plan).

## Expected vs actual

| | Behavior |
|---|---|
| Expected | The writer retries create/attach and publishes the value. |
| Actual | After `link()` reports `EEXIST`, the follow-up attach can see `ENOENT` (the file was unlinked in between) and `bfs_write()` returns `-ENOENT`. |

## Exact command

From `/home/james/.local/src/iakobvs-workspace/binaryfs`:

```
test/reproduce/f3-create-race/run.sh
```

or

```
cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I. \
   test/reproduce/f3-create-race/repro.c -o /tmp/opencode/f3-create-race
/tmp/opencode/f3-create-race
```

## Observed output

Before:

```
bfs_write rc=-2 errno=2 (No such file or directory)
link race consumed: yes
counter readable: no value=0
REPRODUCED: lost create race returns spurious -ENOENT
```

After:

```
bfs_write rc=0 errno=0 (Success)
link race consumed: yes
counter readable: yes value=5
NOT REPRODUCED
```

## Root cause analysis

On a missing counter `bfs_write()` attaches, gets `-ENOENT`, creates a
temporary file and `link()`s it into place. When another writer wins, the
link fails with `EEXIST`, which `bfs_internal_create_file()` treats as
success. The second attach then either succeeds, or fails with `-ENOENT`
because the winner's file disappeared (unlinked, stale-recovered, or the
winner died). The old code propagated that `-ENOENT`; a bounded retry of the
create/attach sequence recovers. The same retry also covers
`bfs_internal_unlink_stale()` returning `-ENOENT` after another writer
removed the stale counter.

## Reproducibility

Always (deterministic) with the `link()` shim: the first link reports EEXIST
without creating the destination, the next one is real.
