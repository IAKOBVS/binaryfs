#!/bin/sh
# Standalone reproduction; NOT part of any default suite.
set -eu
repo=$(cd "$(dirname "$0")/../../.." && pwd)
out=${BFS_REPRO_OUT:-/tmp/opencode}
mkdir -p "$out"
cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I"$repo" \
	"$repo/test/reproduce/f6-fsync-order/repro.c" \
	-o "$out/f6-fsync-order"
"$out/f6-fsync-order"
