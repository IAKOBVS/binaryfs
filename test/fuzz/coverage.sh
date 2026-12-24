#!/bin/sh
# Line/branch coverage of the binaryfs.h internals exercised by the fuzz
# harness. Builds and runs in a scratch directory; nothing is written to the
# repo. clang emits gcov data, which gcovr reads through llvm-cov's gcov.
set -eu

repo=$(cd "$(dirname "$0")/../.." && pwd)
base=${TMPDIR:-/tmp}/opencode
mkdir -p "$base"
scratch=$(mktemp -d "$base/binaryfs-fuzz-cov-XXXXXX")
trap 'rm -rf "$scratch"' EXIT HUP INT TERM

clang -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I"$repo" --coverage \
	-fsanitize=fuzzer "$repo/test/fuzz/legacy_fuzz.c" \
	-o "$scratch/legacy_fuzz_cov"

cp -R "$repo/test/fuzz/corpus" "$scratch/corpus"
(cd "$scratch" && ./legacy_fuzz_cov -runs="${FUZZ_RUNS:-50000}" -max_len=64 \
	corpus >/dev/null 2>&1)

gcovr --gcov-executable "llvm-cov gcov" --root "$repo" \
	--filter 'binaryfs\.h$' --txt - "$scratch"
