# binaryfs fuzz harness

`legacy_fuzz.c` is a libFuzzer harness for the internal parsers that
`binaryfs.h` exposes through its `static inline` functions:

- `bfs_internal_magic_version` - the magic/version tag check;
- `bfs_internal_legacy_text` - the legacy decimal-text parser;
- `bfs_internal_stale_recoverable` - the stale-recovery predicate (regular
  file plus empty-or-legacy-text).

The harness does not only look for crashes: it compares every input with a
reference model of the documented behaviour and aborts on disagreement.

- `bfs_internal_magic_version` is total (`0`, `1` or `2`) and returns `1`
  exactly for `BFS__MAGIC_V1` (and `2` exactly for `BFS__MAGIC_V2`).
- `bfs_internal_legacy_text` accepts exactly: 1..`BFS__LEGACY_MAX` bytes, an
  optional sign, at least one digit, then only trailing blanks.
- `bfs_internal_stale_recoverable` returns true iff the file is empty or
  legacy text, and sets `*fd_out` iff it returns true.
- A short read (bytes staged through a pipe) is rejected, and a directory or
  a missing path is never reported as recoverable.

It is built with ASan + UBSan (`-fsanitize=fuzzer,address,undefined`).

## Corpus

`corpus/` seeds the cases used by `test.c`: an empty file, legacy text
(plain, signed, trailing blanks), a non-counter text file, a bad magic, the
pre-seq 16-byte layout, a valid 24-byte counter, and an oversized (> 32
bytes) file.

## Run

```sh
sh test/fuzz.sh                  # FUZZ_RUNS / FUZZ_MAX_LEN override the defaults
sh test/fuzz/coverage.sh         # gcov-style line/branch coverage
```

Both scripts build and run in a scratch directory under `/tmp/opencode` and
write nothing to the repo (the checked-in corpus is copied first, because
libFuzzer extends the corpus it is given).

The harness is not part of any default build: `binaryfs` has no build system
and `test.c` remains the normal suite. Run the harness on demand, as above.
