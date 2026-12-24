#!/bin/sh
# Standalone reproduction; NOT part of any default suite.
#
# The shim reports the type actually used by binaryfs.h (_Atomic long on
# LP64) as not lock-free. If binaryfs.h still compiles, its static assert
# checks a different type than the one it uses (F11).
set -eu
repo=$(cd "$(dirname "$0")/../../.." && pwd)
out=${BFS_REPRO_OUT:-/tmp/opencode}
mkdir -p "$out"
if ! printf '#include <stdint.h>\n_Static_assert(_Generic((int64_t)0, long: 1, default: 0), "int64_t is not long");\nint main(void){return 0;}\n' \
	| cc -std=gnu11 -x c - -o "$out/f11-type-probe" 2>/dev/null; then
	echo "SKIP: int64_t is not long on this target"
	exit 1
fi
if cc -std=gnu11 -Wall -Wextra -Werror \
	-I"$repo/test/reproduce/f11-atomic-asserts/shim" -I"$repo" \
	"$repo/test/reproduce/f11-atomic-asserts/repro.c" \
	-o "$out/f11-atomic-asserts" 2>"$out/f11-atomic-asserts.log"; then
	echo "REPRODUCED: header accepts a non-lock-free int64_t atomic"
	exit 0
fi
echo "NOT REPRODUCED: header rejects a non-lock-free int64_t atomic"
sed -n '1,8p' "$out/f11-atomic-asserts.log"
exit 1
