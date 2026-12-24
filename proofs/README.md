# binaryfs proofs

Out-of-tree formal-methods artifacts for `binaryfs.h`. Nothing here is part
of the build or the default test run.

- `tla/` - bounded TLA+ model of the packed counter publication protocol
  (see [`tla/README.md`](tla/README.md)).
- `cbmc/` - CBMC harnesses for the C implementation.
- `frama-c/` - Frama-C harnesses for `bfs_internal_init_map` (Eva + WP),
  `bfs_internal_legacy_text` (Eva) and `bfs_internal_attach` (WP, partial).

## CBMC

Tool: CBMC 6.11.0 (640889b), 64-bit x86_64 Linux. All harnesses are compiled
by CBMC directly against the repo header (`-I binaryfs`); nothing is written
into the repo. Scratch runs live under `/tmp/opencode`.

### 0. packed-word bit fields - PROVED

Harness: [`cbmc/bfs_pack_harness.c`](cbmc/bfs_pack_harness.c).

```sh
cbmc --bounds-check --pointer-check --signed-overflow-check \
     --unsigned-overflow-check -I binaryfs \
     binaryfs/proofs/cbmc/bfs_pack_harness.c
```

Result:

```
** 0 of 47 failed (1 iterations)
VERIFICATION SUCCESSFUL
```

Exhaustive over every 32-bit `seq` and `value` (a bit-vector proof, not a
sample). Proved: pack/unpack round-trips both halves; the host/file word
conversion round-trips; the version bump changes only the version (advancing
modulo 256) and preserves the counter; the counter increment changes only
the counter (advancing modulo 2^24) and preserves the version. Together: no
bit-field overflow or carry between the fields, at any field value including
both wrap boundaries.

The same harness with `-DBFS__FORCE_BYTE_ORDER=big` (the swap path, normally
compiled out on this little-endian host) also reports `0 of 47 failed`: the
conversion is proved exhaustively for a host of the other order too.

### 1. `bfs_write` packed publish - PROVED

Harness: [`cbmc/bfs_write_harness.c`](cbmc/bfs_write_harness.c).

```sh
cbmc --unwind 24 --bounds-check --pointer-check --signed-overflow-check \
     --unsigned-overflow-check -I binaryfs \
     binaryfs/proofs/cbmc/bfs_write_harness.c
```

Result:

```
** 0 of 713 failed (1 iterations)
VERIFICATION SUCCESSFUL
```

Model and bounds: the 24-byte counter is a harness-owned object, so no file
I/O is modeled; the map is pre-attached (`m != NULL` with a valid fd, as
`binaryfs.h` requires) so the create/attach/upgrade paths are not entered.
The packed word is nondeterministic (any version/counter/value split, so both
wrap boundaries are covered) and `reserved` is zero. The value argument is
nondeterministic, assumed in `[0, UINT32_MAX]` for the success path; a second
nondeterministic argument is assumed out of range. Unwinding 24 covers the
fixed `strcpy`; no loop depends on the data.

Proved: an in-range call returns 0 and restores `errno`; the version advances
by exactly one modulo 256 and the counter by exactly one modulo 2^24 - each
inside its field, with no carry between them, for every starting split; the
published value is the argument; and a following `bfs_read_weak_seq` accepts
exactly that `(value, seq)` pair. An out-of-range value returns `-ERANGE` and
stores nothing.

### 2. create-file publication protocol - PROVED

Harness: [`cbmc/bfs_create_harness.c`](cbmc/bfs_create_harness.c).

```sh
cbmc --unwind 48 --bounds-check --pointer-check --signed-overflow-check \
     --unsigned-overflow-check -I binaryfs \
     binaryfs/proofs/cbmc/bfs_create_harness.c
```

Result:

```
** 0 of 301 failed (1 iterations)
VERIFICATION SUCCESSFUL
```

Model and bounds: CBMC cannot model the real filesystem, so the syscalls
`bfs_internal_create_file` uses are stubbed (`mkstemp`, `fcntl`, `write`,
`fchmod`, `fsync`, `link`, `unlink`, `close`, `umask`, `snprintf`) with
nondeterministic results; the stubs also record the calls. `BFS_PATH_MAX` is
32 (a documented compile-time knob) to keep the template formatting small.
CBMC 6.11's `vsnprintf` model does not implement `%s`, so the single
`snprintf(tmp, ..., "%s.XXXXXX", path)` call site is modeled faithfully
(with truncation) instead. `link`'s `EEXIST` is modeled as the code treats
it: success, because the path already exists and the caller re-attaches and
validates it. Every failing stub sets `errno` (assumed nonzero and not
`EINTR`: a failed syscall sets `errno`; no signal-interrupted retry).

Proved: on `mkstemp` failure the error is reported (`rc != 0`) and no temp
name or fd is touched; after a successful `mkstemp` the temp name is
unlinked exactly once and the temp fd closed exactly once on every path; on
success (`rc == 0`) the bytes handed to `write` are exactly one 24-byte
counter header with `BFS__MAGIC_CURRENT` and the argument value.

Not proved: the code ignores `unlink`'s return (cleanup is best effort), so
"temp file removed" is only "unlink attempted"; the real filesystem is not
modeled.

### 3. `bfs_read_weak_seq` snapshot - PROVED

Harness: [`cbmc/bfs_read_harness.c`](cbmc/bfs_read_harness.c).

```sh
cbmc --unwind 24 --bounds-check --pointer-check --signed-overflow-check \
     --unsigned-overflow-check -I binaryfs \
     binaryfs/proofs/cbmc/bfs_read_harness.c
```

Result:

```
** 0 of 392 failed (1 iterations)
VERIFICATION SUCCESSFUL
```

Model and bounds: same map setup as the write harness - the 24-byte counter
is harness-owned, the stale-path lstat seam is not reached, and the map is
pre-attached, so no file I/O is modeled. The packed word is nondeterministic
(any version/counter/value split). Unwinding 24 covers the fixed `strcpy`;
the read itself is one atomic load with no retry loop.

Proved: the call always returns true on an attached counter and restores
`errno`; the returned value is exactly the low 32 bits and the seq exactly
the high 32 bits of the one word loaded; the stale-path cache records that
seq; a NULL handle, NULL output pointers or an empty path return false with
`errno == EINVAL` and leave the outputs untouched (no file access). There is
no in-progress/odd state a reader must reject, so no `EAGAIN` case exists.

Not proved: the atomicity of the single load itself (a C11/hardware
property, not code); it is what `NoTornPair` captures in the TLA+ model
([`tla/`](tla/README.md)). The attach-failure path is proved separately
below.

#### 3a. `bfs_read_weak_seq` attach failure - PROVED

Harness: [`cbmc/bfs_read_attach_harness.c`](cbmc/bfs_read_attach_harness.c).

```sh
cbmc --unwind 24 --bounds-check --pointer-check --signed-overflow-check \
     --unsigned-overflow-check -I binaryfs \
     binaryfs/proofs/cbmc/bfs_read_attach_harness.c
```

Result:

```
** 0 of 424 failed (1 iterations)
VERIFICATION SUCCESSFUL
```

Model and bounds: a detached handle (`m == NULL`, `fd == -1`, non-empty path)
enters `bfs_internal_attach`, whose first syscall `open` is cut at a harness
seam failing with an arbitrary errno in the real Linux range (`1..4095`, not
`EINTR`: `bfs_internal_open` retries that forever). Proved: the call returns
false, `errno` is the `open` cause (not clobbered), both outputs are
untouched, and the handle stays detached with its path preserved. The
`-errno` negations in `bfs_internal_attach`/`bfs_read_weak_seq` are
overflow-free only because errno is a small positive value: a
nondeterministic `INT_MIN` errno makes `--signed-overflow-check` fail - a
harness artifact, fixed by the errno range, not a reachable bug.

### 4. `bfs_internal_legacy_text` grammar/bound contract - PROVED

Harness: [`cbmc/bfs_legacy_harness.c`](cbmc/bfs_legacy_harness.c).

```sh
cbmc --unwind 34 --unwinding-assertions --bounds-check --pointer-check \
     --signed-overflow-check --unsigned-overflow-check -I binaryfs \
     binaryfs/proofs/cbmc/bfs_legacy_harness.c
```

Result:

```
** 0 of 148 failed (1 iterations)
VERIFICATION SUCCESSFUL
```

Model and bounds: the file content is a harness-owned 32-byte buffer made
symbolic byte by byte (CBMC zero-initializes globals, so it is filled from
`__VERIFIER_nondet_int` explicitly - otherwise the accepted-text assertions
are vacuous), and `read` is cut at a seam that copies the content in and
returns a nondeterministic length in `0..count` (or -1 with a non-`EINTR`
errno); no file system is modeled. `size` is any `off_t`, fd any int.
Unwinding 34 covers every loop: the parser scans, the declarative grammar
search and the content fill run at most 32 iterations, the read retry at
most one; `--unwinding-assertions` proves that bound sufficient.

Proved (the documented contract, `test/fuzz/README.md`): accepted text is
`1..BFS__LEGACY_MAX` bytes; it is accepted only after a full read; accepted
text matches `[sign] digit+ blank*` covering exactly the bytes read, with
blank in `{'\n', '\r', ' ', '\t'}` - the grammar is stated declaratively
(there exists a split point) independently of the implementation's scan; and
rejected text is never a legacy counter. With `--bounds-check` every
`buf[i]` access is in bounds, so neither acceptance nor rejection reads past
the buffer.

Numeric range: not part of this function's contract - it never parses the
value. With `-DCHECK_INT64_RANGE` the harness also asserts that accepted
text fits `int64_t`: that assertion is **violated** (`main.assertion.5`
FAILURE, 1 of 179), e.g. the 19-digit `9223372036854775808` (`INT64_MAX + 1`)
is accepted. The int64 example in the `BFS__LEGACY_MAX` comment is
illustrative; the caller only decides stale-file recovery.

### 5. `bfs_internal_attach` success path - PROVED

Harness: [`cbmc/bfs_attach_harness.c`](cbmc/bfs_attach_harness.c).

```sh
cbmc --unwind 24 --unwinding-assertions --bounds-check --pointer-check \
     --signed-overflow-check --unsigned-overflow-check -I binaryfs \
     binaryfs/proofs/cbmc/bfs_attach_harness.c
```

Result:

```
** 0 of 243 failed (1 iterations)
VERIFICATION SUCCESSFUL
```

Model and bounds: the four syscalls of the success path are harness seams
(the file system and the counter's inode are not modeled): `open` returns a
fixed fd, `fstat` reports a regular 24-byte file, `mmap` returns a
harness-owned counter with valid magic, `flock` succeeds. Both callers run
over the same counter - a reader (no `flock`) and a writer (`flock`).
Unwinding 24 covers the three EINTR retry loops (one iteration each, since
the stubs never fail with `EINTR`), the path copies and `strcmp`;
`--unwinding-assertions` proves the bound sufficient.

Proved: for both handles the call returns 0, the mapping is the counter, the
fd is the one `open` returned (readers keep it too), errno is unchanged, and
the path is preserved. Together with 3a (attach failure), both attach
outcomes are proved.

## Frama-C

Tool: Frama-C 34.0 (Selenium), Eva and WP (Why3 with Alt-Ergo 2.6.4 and Z3
5.1.0), 64-bit x86_64 Linux. Harness:
[`frama-c/init_map_harness.c`](frama-c/init_map_harness.c). Run from the repo
root; scratch logs live under `/tmp/opencode`.

The harness drives `bfs_internal_init_map` (the path handling shared by
`bfs_reader_open`/`bfs_writer_open` of both daemons) with a nondeterministic
NUL-terminated path of any length `0 .. BFS_PATH_MAX` and a handle in any
state (attached or not, any fd, any first path byte). The ACSL contract of the
function is in `binaryfs.h` (a comment: no behavior change).

### 6. `bfs_internal_init_map` - Eva: 0 alarms; WP: 26/28 goals

```sh
frama-c -eva -cpp-extra-args="-I." proofs/frama-c/init_map_harness.c
```

Result: 0 alarms generated by the analysis. 16 of 17 preconditions valid (one
`valid_string` precondition is unknown from Eva's string abstraction); 5 of 6
harness assertions unknown (Eva does not refine the handle state by the return
value, so post-call assertions are left to WP). No runtime-error alarm on the
`strlen` calls, the `memcpy` bound, or the handle accesses.

```sh
frama-c -wp -wp-rte -wp-fct bfs_internal_init_map -wp-prover z3,alt-ergo \
        -wp-timeout 90 -cpp-extra-args="-I." proofs/frama-c/init_map_harness.c
```

Result:

```
Proved goals:   26 / 28
  Qed:            16
  Alt-Ergo :       8
  Z3 5.1.0:        2
  Timeout:         2
```

Alarm classification (every Eva/WP alarm or unproved goal):

| Item | Classification |
|---|---|
| `strlen`/`memcpy` memory-access RTE guards, `memcpy` destination/source validity | proved - no alarm |
| `memcpy` separation precondition | proved once the contract assumes `\separated(c, path + (0 .. strlen(path)))`; this is a real implicit precondition: `memcpy` is only reached when `path[0] != 0` and `c->path[0] == 0`, so a `path` aliasing inside `c->path` would overlap |
| `strlen(c->path) == strlen(path)` postcondition | prover-limited: Alt-Ergo and Z3 time out; the same property times out for a standalone `memcpy(dst, src, strlen(src) + 1)` contract, so it is a limitation of the libc string axiomatic provers, not of this function |
| byte-range `\forall` postcondition | prover-limited (same cause) |
| Eva harness assertions on the handle post-state | harness-limited: Eva's non-relational abstraction |
| first harness version: uninitialized reads, unaligned pointer | harness artifacts, fixed in the harness (Frama_C_make_unknown, field-wise handle init); never alarms in `binaryfs.h` |

### 7. `bfs_internal_legacy_text` - Eva: 0 alarms

Harness: [`frama-c/legacy_text_harness.c`](frama-c/legacy_text_harness.c).

```sh
frama-c -eva -cpp-extra-args="-I." proofs/frama-c/legacy_text_harness.c
```

Result: 0 alarms; 61/61 statements reached (100%); 4/4 preconditions valid;
the one harness assertion (`ok` implies `0 < size <= BFS__LEGACY_MAX`) is
unknown because Eva does not refine by the return value (harness-limited).

Model: `fd` and `size` are arbitrary (`-1..64`, `-64..64`); `read` is modeled
at its C contract by a harness stub (initializes the destination, returns
`-1..count`). Eva's builtin `read` model leaves the destination uninitialized
and raises 7 uninitialized-read alarms on `buf[i]` - model artifacts, not
binaryfs findings.

Proved: no out-of-bounds read on `buf[i]` (the `n != (ssize_t)size` check
bounds `n` by the read size, itself at most `sizeof buf`) and no overflow in
the index or digit arithmetic, for any fd and size.

WP on the grammar contract (`[sign]digits+ ws*` covering the whole buffer) is
blocked: WP 34.0 has no loop-unrolling option and the function's loops
cannot carry invariants (production code is read-only). The grammar contract
is proved by CBMC instead (entry 4).

### 8. `bfs_internal_attach` success path - WP: 67/86 goals (partial)

Harness: [`frama-c/attach_harness.c`](frama-c/attach_harness.c).

```sh
frama-c -wp -wp-rte -wp-prover alt-ergo,z3 -wp-timeout 20 \
        -cpp-extra-args="-I." proofs/frama-c/attach_harness.c
```

Result:

```
[wp] Proved goals:   67 / 86
  Terminating:     6
  Unreachable:     6
  Qed:            41 (0.79ms-27ms-667ms)
  Alt-Ergo :      14 (14ms-31ms-61ms)
  Timeout:        15
  Unknown:         4
```

Model: the four syscalls of the success path are harness stubs with ACSL
contracts - `open` returns a fixed fd, `fstat` reports a regular 24-byte file,
`mmap` returns a harness counter with valid magic, `flock` succeeds. The
handle starts detached with a path; `main` asserts the success post-state
(`rc == 0`, `m.fd == 3`, `m.m == &counter`, valid magic).

Proved (67): 41 by Qed, 14 by Alt-Ergo, 6 classified Terminating and 6
Unreachable.

Unproved (19), all classified:

| Goal | Classification |
|---|---|
| `main_assert` x4 (success post-state) | tool-limited: WP loses callee postconditions across the unannotated `do/while` EINTR retry loops. A 3-line repro (`do fd = f(); while (fd < 0 && errno == EINTR);` then `assert fd == 3;` with `f` returning 3) gives the same Timeout/Unknown, so this is WP's loop abstraction, not prover strength and not binaryfs |
| `terminates_part2` x4 (`open`, `flock`, `fstat`, `mmap`) | tool-limited: no loop variant/invariant can be added to production code |
| RTE signed overflow x4 (`-errno`, binaryfs.h:378/383/385/389) | harness-limited: `errno` is an unconstrained int in WP (can be `INT_MIN`); real errnos are small positives, and on the success path these branches are unreachable, which WP cannot establish through the loops |
| RTE mem_access x3 + `close` `valid_fd` | tool-limited: fd/pointer facts are lost across the loops |
| `harness_fstat` precondition `\valid(st)` | prover-limited: `st` is a valid local struct; the prover times out |
| `bfs_internal_init_map` postconditions x2 | prover-limited (already documented in entry 5) |

WP is not ready for a complete proof of this target, nor of
`bfs_internal_unlink_stale` (it calls the same loop-carrying wrappers); the
success path is closed by CBMC instead (entry 5).
