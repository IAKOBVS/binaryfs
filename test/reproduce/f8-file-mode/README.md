# F8 - counter file mode ignores umask

- **Finding:** `bfs_internal_create_file()` hardcodes `fchmod(fd, 0644)`
  instead of deriving the mode from the process umask.
- **file:line:** `binaryfs.h:443` (`bfs_internal_create_file`), reached from
  `bfs_write` -> `bfs_internal_create_file` on first creation.
- **Severity:** low (improvement plan).

## Expected vs actual

| | Behavior |
|---|---|
| Expected | A restrictive umask (`0077`) keeps the counter private: mode `0600`. |
| Actual | The counter is always `0644`, so group/other can read (and, with a permissive umask expectation, a private counter is exposed). |

## Exact command

From `/home/james/.local/src/iakobvs-workspace/binaryfs`:

```
test/reproduce/f8-file-mode/run.sh
```

or

```
cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I. \
   test/reproduce/f8-file-mode/repro.c -o /tmp/opencode/f8-file-mode
/tmp/opencode/f8-file-mode
```

## Observed output

Before:

```
umask=0077 counter mode=0644
REPRODUCED: counter mode 0644 ignores umask 0077
```

After:

```
umask=0077 counter mode=0600
NOT REPRODUCED
```

## Root cause analysis

`mkstemp()` creates the temporary file as `0600`, which already respects the
umask. `bfs_internal_create_file()` then explicitly widens it to `0644`
before linking it into place, discarding the caller's umask.

## Reproducibility

Always (deterministic). No race is involved.
