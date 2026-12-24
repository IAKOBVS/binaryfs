#!/bin/sh
# Standalone reproduction; NOT part of any default suite.
set -eu
ulimit -c 0
repo=$(cd "$(dirname "$0")/../../.." && pwd)
out=${BFS_REPRO_OUT:-/tmp/opencode}
mkdir -p "$out"
cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I"$repo" \
	"$repo/test/reproduce/f3-create-race/repro.c" \
	-o "$out/f3-create-race"
"$out/f3-create-race"
