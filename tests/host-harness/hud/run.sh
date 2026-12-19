#!/bin/bash
# The stats panel's frame rate with a centisecond clock and a nanosecond
# one: see fpstest.c.
#
#   tests/host-harness/hud/run.sh
#
#   OUT=<dir>  work directory (default /tmp/riscos-mesa-hud)
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$HERE/../../.." && pwd)
: "${OUT:=/tmp/riscos-mesa-hud}"
mkdir -p "$OUT"
cc -O1 -w -std=gnu99 -I"$R/risc3d/lib" "$HERE/fpstest.c" -o "$OUT/fpstest" -lm
"$OUT/fpstest"
