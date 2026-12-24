#!/bin/sh
# Line/branch coverage for binaryfs.h through test.c.
# Builds and runs in a scratch directory; nothing is written to the repo.
set -eu

repo=$(cd "$(dirname "$0")/.." && pwd)
base=${TMPDIR:-/tmp}/opencode
mkdir -p "$base"
scratch=$(mktemp -d "$base/binaryfs-coverage-XXXXXX")
trap 'rm -rf "$scratch"' EXIT HUP INT TERM

cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I"$repo" --coverage \
	"$repo/test.c" -o "$scratch/test"

# Run with CWD in the scratch dir so the .gcda files never land in the repo.
rc=0
(cd "$scratch" && ./test) || rc=$?

if command -v gcovr >/dev/null 2>&1; then
	gcovr --root "$repo" --filter 'binaryfs\.h$' --txt - "$scratch"
elif command -v gcov >/dev/null 2>&1; then
	echo "gcovr not found; gcov summary:"
	(cd "$scratch" && gcov -b -o "$scratch" "$repo/test.c")
else
	echo "neither gcovr nor gcov found; coverage data left unread" >&2
fi

exit "$rc"
