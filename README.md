# binaryfs

A single-header, C11, 64-bit Linux shared-memory counter. One file holds one
counter (`uint32_t`, passed through the public API as `int64_t`) and a 32-bit
sequence number (`seq`). Readers are non-blocking and never wait for a writer.

- Header-only: `#include "binaryfs.h"`; no C file or link library.
- No heap allocations; the caller owns each handle.
- One atomic word carries both value and sequence, so a reader never observes a
  torn `(value, seq)` pair.
- Readers use `bfs_read_weak()` / `bfs_read_weak_seq()` and poll; writers use
  `bfs_write()`.
- Multiple readers are allowed; one writer is allowed per counter path
  (`flock(LOCK_EX | LOCK_NB)`).
- Requires lock-free, address-free 64-bit atomics (checked at compile time).
  The counter file is always little-endian, regardless of host byte order.

## Quick start

### Writer

```c
#include "binaryfs.h"

int
main(void)
{
    bfs_writer_ty writer = {0};
    if (bfs_writer_open(&writer, "/tmp/nvspeed/temp.bfs") != 0) {
        /* invalid path or handle already open */
        return 1;
    }

    /* The file is created or attached lazily on the first bfs_write(). */
    if (bfs_write(&writer, 45) != 0) {
        /* e.g. -EBUSY (another writer), -EPROTO, or a filesystem error */
        return 1;
    }

    /* Keep writing periodically: every successful call advances seq. */
    bfs_writer_close(&writer); /* releases the lock; leaves the file in place */
    return 0;
}
```

### Reader

```c
#include "binaryfs.h"

void
poll_reader(void)
{
    bfs_reader_ty reader = {0};
    if (bfs_reader_open(&reader, "/tmp/nvspeed/temp.bfs") != 0) {
        /* invalid path or handle already open */
        return;
    }

    int64_t value;
    uint64_t seq;
    if (bfs_read_weak_seq(&reader, &value, &seq)) {
        /* value and seq came from the same published write */
    } else {
        /* unavailable this attempt; errno holds the cause; retry later */
    }

    bfs_reader_close(&reader);
}
```

`bfs_reader_open()` and `bfs_writer_open()` only record the path. The actual
`open()`/`mmap()` happens lazily on the first read or write. `errno` is preserved
on a successful `bfs_read_weak*()` or `bfs_write()` call.

## API

### Types

```c
typedef struct { /* fields are implementation details */ } bfs_reader_ty;
typedef struct { /* fields are implementation details */ } bfs_writer_ty;
```

The handle fields are private implementation details. The only field callers
may inspect is `map.path`, the NUL-terminated path recorded in the handle
(empty before open and after close).

- Zero-initialise a handle before its first open:
  `bfs_reader_ty r = {0};` / `bfs_writer_ty w = {0};`.
- Do not copy a handle while it is in use.
- A handle must be closed before it can be opened again; reopening an open
  handle returns `-EBUSY`.
- A handle belongs to one thread.

### `bfs_reader_open`

```c
int bfs_reader_open(bfs_reader_ty *r, const char *path);
```

Records a copy of `path` in `r` without accessing the filesystem.

Returns `0` on success, or a negative errno:

- `-EINVAL`: `r` or `path` is `NULL`, or `path` is empty.
- `-ENAMETOOLONG`: `strlen(path) >= BFS_PATH_MAX`.
- `-EBUSY`: `r` is already open.

### `bfs_writer_open`

```c
int bfs_writer_open(bfs_writer_ty *w, const char *path);
```

Same contract as `bfs_reader_open()` for a writer handle. No file is created or
opened until `bfs_write()`.

### `bfs_read_weak`

```c
bool bfs_read_weak(bfs_reader_ty *r, int64_t *value);
```

One non-blocking attempt to read the counter. It attaches or re-attaches to the
path as needed.

- Returns `true` and stores the value in `*value` on success.
- Returns `false` when the counter is unavailable or invalid; `errno` holds the
  positive cause and `*value` is left untouched. Callers retry later.
- Never blocks waiting for a writer. Invalid arguments return `false` with
  `errno = EINVAL`.
- The returned value is the stored `uint32_t`, widened to `int64_t`.

### `bfs_read_weak_seq`

```c
bool bfs_read_weak_seq(bfs_reader_ty *r, int64_t *value, uint64_t *seq);
```

Same as `bfs_read_weak()`, but also returns the sequence number in `*seq`. The
sequence is a zero-extended 32-bit value:

```text
seq          = (version << 24) | counter
packed word  = ((uint64_t)seq << 32) | value
```

- `value` and `seq` always come from the same atomic load, so they always belong
  to the same published write.
- On failure, both `*value` and `*seq` are left untouched and `errno` holds the
  cause.
- Compare `seq` for equality only; its numeric order is not meaningful.
- Every successful `bfs_write()` changes `seq`, even when the value is
  unchanged. Repeated equal `seq` values therefore indicate a stalled writer
  (or a reading interval shorter than the writer's publish interval).

### `bfs_write`

```c
int bfs_write(bfs_writer_ty *w, int64_t value);
```

Publishes `value` and advances the sequence. `value` must be in
`[0, UINT32_MAX]`; values outside that range are rejected with `-ERANGE` and no
write is staged.

Returns `0` on success, or a negative errno:

- `-EINVAL`: `w` is `NULL`, never opened, or already closed.
- `-ERANGE`: `value` is negative or greater than `UINT32_MAX`.
- `-EBUSY`: another writer currently holds the counter's exclusive lock.
- `-EPROTO`: the path names an unsupported counter format or a file that must
  not be overwritten.
- Other negative errno values are filesystem errors.

`bfs_write()` also performs lazy attach/create:

- If the path does not exist, it creates a new counter.
- If the path is empty or contains a legacy decimal-text counter, it recovers it
  by removing it and creating a new counter.
- A V1 counter is upgraded to V2 while holding its lock; the last value is
  clamped to `uint32_t`.
- Any other regular file, wrong-sized file, unknown magic, directory, FIFO, or
  other non-counter is left in place and rejected with `-EPROTO`.

`bfs_write()` never waits for a writer lock. It retries transient syscall
failures and internal recovery races; if it returns an error, call it again on
a later cycle.

### `bfs_reader_close`

```c
void bfs_reader_close(bfs_reader_ty *r);
```

Detaches the mapping, closes the handle's fd, clears the recorded path, and
releases the handle for reuse. Safe on a `NULL` handle or an already-closed
handle.

### `bfs_writer_close`

```c
void bfs_writer_close(bfs_writer_ty *w);
```

Same as `bfs_reader_close()`, and also releases the writer's `flock`. The counter
file is left in place. A later writer can open and use the same path.

## Value and sequence model

The stored value is `uint32_t`, although `bfs_write()` takes `int64_t` and
`bfs_read_weak()` returns `int64_t` so that callers can represent errors/range
checks uniformly. Valid stored values are `0..UINT32_MAX`.

`seq` is 32 bits:

- Bits 31..24: an 8-bit write version, advanced at every write start; it wraps
  after 256 writes.
- Bits 23..0: a 24-bit publish counter, incremented on every successful
  publish; at 1 Hz it wraps after roughly 194 days.

Both fields wrap inside their own bit positions; neither carries into the
other. Because the version and counter wrap, `seq` must only be compared for
equality (heartbeat/stale detection), never ordered or used as a monotonic
clock.

The packed word is published with a release store and read with a single
acquire load:

```text
packed = (seq << 32) | value
```

There is no in-progress/odd state a reader must reject: every reader load sees a
complete published value and sequence from the same write.

## File format

A V2 counter is always exactly 24 bytes:

| Offset | Size | Field | Meaning |
|---:|---:|---|---|
| 0 | 8 | `magic` | Version tag, stored in file byte order |
| 8 | 8 | `packed` | `(seq << 32) \| uint32_t(value)`, one atomic word |
| 16 | 8 | `reserved` | Always zero in V2 |

The on-disk byte order is always little-endian. The host byte order is detected
at compile time and words are swapped around the atomic load/store when the
host is big-endian. Sharing a live counter between different machines is not
supported: `mmap`, `flock`, and the inode identity checks are same-machine
facilities.

V2 magic bytes on disk are `A M T C T R I 2` (`BFS__MAGIC_V2`). V1 is the older
24-byte seqlock layout (`magic` ending in `1`, native-order `int64_t value` plus
`uint64_t seq`); writers upgrade V1 counters to V2, while readers reject V1 with
`EPROTO`.

### Creation, recovery, and durability

A writer creates a counter through a temporary file named `<path>.XXXXXX`:

1. Write the complete 24-byte V2 counter.
2. Set the mode to `0644 & ~umask`.
3. `fsync()` the temporary file.
4. Publish it with `link()` (or `rename()` when replacing during V1 upgrade).
5. Remove the temporary name.

This makes the path appear only with a complete counter, never a partially
written one. The writer holds an exclusive `flock` on the counter's fd while
attached; that lock also prevents another writer from creating/recovering the
same path concurrently.

If an existing path is a regular file with an unknown magic, wrong size, or
unrelated contents, the writer rejects it with `-EPROTO` and preserves it. An
empty file or a legacy decimal-text counter is considered stale and is replaced.
A symlink is refused through `O_NOFOLLOW`.

## Concurrency and lifetime

### Writers

- Only one writer may hold a counter at a time. The lock is acquired with
  `LOCK_EX | LOCK_NB`; a competing writer's `bfs_write()` returns `-EBUSY`.
- The lock stays held until `bfs_writer_close()` (or a failed attach detaches
  the handle). Closing a writer does not unlink the file.
- A successful `bfs_write()` publishes both value and sequence atomically.
- If a writer exits or crashes, the last published value remains in the file;
  readers detect a stalled writer by observing an unchanged `seq` over repeated
  reads.

### Readers

- Readers do not lock the counter. Each reader keeps an fd for the mapped inode
  as well as an `mmap()`; closing the handle releases both.
- If the path is replaced or removed, a reader notices through its stale-path
  check. After repeated equal `seq` values (configurable with
  `BFS__STALE_TICKS`, default `3`), the next read performs one `lstat()` of the
  path. If the path no longer names the mapped inode or the file size is wrong,
  the handle detaches and re-attaches (or fails with `EPROTO`/the filesystem
  error). Normal reads do no `stat()`.
- A transient `lstat()` failure keeps the existing mapping. `ENOENT`, `ENOTDIR`,
  and `ELOOP` cause detach.
- A reader can be detached and left in place after a failure; the next
  `bfs_read_weak*()` retries attach.

### Important rules

- A handle belongs to one thread. Do not copy an active handle.
- Do not fork without `exec` while a writer handle is open.
- Never truncate a live counter file. A mapped reader can receive `SIGBUS`; no
  signal handler is installed. Writers replace counters atomically by creating
  and linking/renaming a new file, never by truncating.
- The library does no heap allocation.
- All API functions accept a zero-initialised handle; close is safe on a `NULL`
  pointer or an already-closed handle.

## Error handling

Integer-returning functions return `0` on success and a negative errno on
failure. Boolean-returning reads return `false` on failure and set `errno` to
the positive cause; on success they preserve the caller's `errno`.

Common errors:

| Error | Meaning |
|---|---|
| `-EINVAL` / `EINVAL` | `NULL` handle/output pointer, empty path, or handle not opened |
| `-ENAMETOOLONG` / `ENAMETOOLONG` | Path is at least `BFS_PATH_MAX` bytes (`BFS_PATH_MAX` includes the terminating NUL) |
| `-EBUSY` / `EBUSY` | Handle already open, or another writer owns the counter |
| `-ERANGE` / `ERANGE` | Value outside `[0, UINT32_MAX]` |
| `-EPROTO` / `EPROTO` | Wrong file type/size/magic, unsupported layout, or path replaced during a recovery race |
| Other `-errno` / `errno` | Filesystem/open/mmap/fsync/stat errors, propagated from the failing operation |

On a `bfs_read_weak*()` failure the output pointers are untouched. A rejected
`bfs_write()` does not stage a value or advance `seq`.

## Configuration

Define these before including `binaryfs.h`:

- `BFS_PATH_MAX` (default `256`): maximum path buffer size, including the NUL.
- `BFS__STALE_TICKS` (default `3`, `0` checks every read): number of repeated
  equal `seq` reads before a reader performs its stale-path `lstat()`.
- `ENABLE_ASSERTS`: enables debug-only internal contract assertions; disabled in
  release builds.

The header also exposes internal static-inline helpers and layout constants
(`bfs_internal_*`, `BFS__*`) for tests and proofs. They are not part of the
public API and may change without notice.

## Scope and limits

- 64-bit Linux targets with lock-free 64-bit atomics only.
- No cross-machine or network sharing of a live counter.
- Readers poll; there is no notification or blocking wait.
- No `SIGBUS` handler; do not truncate live counters.
- The counter file persists after a writer closes; readers determine liveness
  from `seq` changes, not from the path existing.
- Proof artifacts live under `proofs/` (CBMC, Frama-C, and TLA+ models); see
  [`proofs/README.md`](proofs/README.md).
