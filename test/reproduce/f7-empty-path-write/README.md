# F7 - Empty-path write creates and unlinks a temp file in CWD

- **Finding (before):** `bfs_write()` on a closed/never-opened handle created
  and unlinked a temporary file in the current working directory.
- **file:line (before):** `binaryfs.h:313-314` (empty path rejected only at
  open), `binaryfs.h:386-388` (temp template built as `"%s.XXXXXX"`),
  `binaryfs.h:414-419` (`bfs_write` called create for an empty path),
  `binaryfs.h:401` (temp unlinked).
- **Fixed in:** `binaryfs.h:648-649` - `bfs_write()` now rejects
  `!w || !w->map.path[0]` with `-EINVAL` before attach/create.
- **Severity:** low (improvement plan).

## Expected vs actual

| | Behavior |
|---|---|
| Expected | `-EINVAL` (or at least `-ENOENT` with no filesystem side effects); an empty path names no file. |
| Actual (before) | `-ENOENT`, and `.XXXXXX`-style temp files are created and deleted in CWD (twice: never-opened and opened-then-closed handle). |
| Actual (now) | `-EINVAL`, no temp files. |

## Exact command

From `/home/james/.local/src/iakobvs-workspace/binaryfs`:

```
cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I. \
   test/reproduce/f7-empty-path-write/repro.c \
   -o /tmp/opencode/f7-empty-path-write
/tmp/opencode/f7-empty-path-write
```

(or `test/reproduce/f7-empty-path-write/run.sh`)

## Observed output

Before (the bug):

```
never-opened handle {0}:
  bfs_write rc=-2 errno=2 (No such file or directory)
  inotify: CREATE .y5wC7V
  inotify: DELETE .y5wC7V
opened-then-closed handle:
  bfs_write rc=-2 errno=2 (No such file or directory)
  inotify: CREATE .wfPjpq
  inotify: DELETE .wfPjpq
temporary files created in CWD: 2, deleted: 2, left behind: 0
REPRODUCED: empty-path write created and removed temp files in CWD
exit=0
```

Current tree:

```
never-opened handle {0}:
  bfs_write rc=-22 errno=0 (Success)
opened-then-closed handle:
  bfs_write rc=-22 errno=0 (Success)
temporary files created in CWD: 0, deleted: 0, left behind: 0
NOT REPRODUCED
exit=1
```

## Root cause analysis (before the fix)

`bfs_internal_init_map()` rejected `!path || !*path`, but `bfs_write()` did
not re-check `w->map.path`. For a zeroed (or closed) handle the path was
`""`, so `open("")` failed with `ENOENT`; `bfs_write` treated `-ENOENT` as
"counter missing, create it". `bfs_internal_create_file()` built the template
`".XXXXXX"` relative to CWD, `mkstemp()` created it, `link(tmp, "")` failed,
and the temp file was unlinked again. The final `-ENOENT` came from the failed
`link()`, not from an empty-path check.

## Reproducibility

Always (deterministic). The repro `chdir()`s into a scratch directory and
watches it with inotify.

## Suggested fix direction (implemented)

Validate `w->map.path[0]` in `bfs_write` before attempting attach/create,
returning `-EINVAL`; this also removes the surprising CWD side effect for a
handle that was never opened (`binaryfs.h:648-649`).
