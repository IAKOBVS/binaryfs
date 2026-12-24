# Reproductions

Standalone reproductions for findings in `projects/IMPROVEMENT-PLAN.md`
(section 1, binaryfs). They are not part of the default suite; each directory
holds `repro.c`, `run.sh`, and a `README.md` with the expected-vs-actual
behavior and root-cause analysis. `run.sh` builds into `/tmp/opencode`, never
into the repo.

| ID | Shows | Run |
|---|---|---|
| F1 | `bfs_write()` unlinks and replaces any regular file at the counter path (silent data loss). | `test/reproduce/f1-destructive-recovery/run.sh` |
| F2 | A truncate inside the 1 s revalidation window delivers SIGBUS to a mapped reader. | `test/reproduce/f2-sigbus/run.sh` (disables core dumps) |
| F3 | A writer that loses the creation race can return a spurious `-ENOENT`. | `test/reproduce/f3-create-race/run.sh` |
| F4 | A reader can pair an old seq with a new value (torn `(value, seq)` pair). | `test/reproduce/f4-torn-pair/run.sh` |
| F6 | `link()` publishes the counter before its contents are `fsync`ed. | `test/reproduce/f6-fsync-order/run.sh` |
| F7 | `bfs_write()` on an empty/closed handle creates and unlinks temp files in CWD. | `test/reproduce/f7-empty-path-write/run.sh` |
| F8 | The counter file mode is hardcoded `0644` and ignores the process umask. | `test/reproduce/f8-file-mode/run.sh` |
| F11 | The atomic assert checks `long long` while the counter uses `int64_t`/`uint64_t`. | `test/reproduce/f11-atomic-asserts/run.sh` |
| F14 | A successful `bfs_write()` can return with `errno == EEXIST`, while successful reads preserve errno. | `test/reproduce/f14-errno-write/run.sh` |
