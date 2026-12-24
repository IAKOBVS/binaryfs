#!/bin/sh
# Build and run the libFuzzer harness for the internal parsers in binaryfs.h.
# Kept out of every default build: this is the only entry point. Nothing is
# written to the repo - the build, the working corpus and any crashes live in
# a scratch directory under /tmp/opencode.
set -eu

repo=$(cd "$(dirname "$0")/.." && pwd)
base=${TMPDIR:-/tmp}/opencode
mkdir -p "$base"
scratch=$(mktemp -d "$base/binaryfs-fuzz-XXXXXX")
trap 'rm -rf "$scratch"' EXIT HUP INT TERM

clang -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I"$repo" \
	-fsanitize=fuzzer,address,undefined -g \
	"$repo/test/fuzz/legacy_fuzz.c" -o "$scratch/legacy_fuzz"

# Copy the checked-in seeds: libFuzzer adds new units to the corpus it is given.
cp -R "$repo/test/fuzz/corpus" "$scratch/corpus"
mkdir "$scratch/crashes"
"$scratch/legacy_fuzz" -runs="${FUZZ_RUNS:-200000}" -max_len="${FUZZ_MAX_LEN:-64}" \
	-artifact_prefix="$scratch/crashes/" "$scratch/corpus"
