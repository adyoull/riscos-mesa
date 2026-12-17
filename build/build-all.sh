#!/bin/bash
# Builds everything, in the right order, into $STAGE:
#   zlib, Mesa (slow the first time), the GPU library (Mesa 26.x, v3d: also
#   slow the first time; needs MESON=<meson 1.4 or later>), GLU, SDL2,
#   OpenAL Soft, libEGL/libbcm_host, freeglut, then the test programs, the
#   Pi examples and the ports.
#
#   GCCSDK_ENV=/path/to/gccsdk/env build/build-all.sh [VERSION]
#
# With a VERSION it also makes the release zips and devkit in dist/
# (build/package.sh VERSION). Each step's output goes to
# $STAGE/logs/<step>.log; the first failure stops the build and shows the
# end of its log. Steps can still be run on their own (see README.md), e.g.
# after changing only egl/, build-egl.sh and the programs after it.
# SKIP_ZLIB=1 leaves out zlib when the GCCSDK environment already has it.
# SHARED=1 also makes the shared libraries for mixed programs, !MesaLibs
# and the mixed test programs (build-shared.sh: every library built again,
# position-independent; needs riscos-crossdev 1.11 or later).
set -euo pipefail
B=$(cd "$(dirname "$0")" && pwd)
source "$B/env.sh"
mkdir -p "$STAGE/logs"

STEPS="zlib mesa v3d glu sdl2 openal egl freeglut tests hello-pi ports"
[ -n "${SKIP_ZLIB:-}" ] && STEPS=${STEPS#zlib }
[ -n "${SHARED:-}" ] && STEPS="$STEPS shared"
# (20.3.5-30) without SHARED=1, an older build's shared libraries and mixed
# tests are removed, so package.sh can't zip them as this version's
[ -z "${SHARED:-}" ] && rm -rf "$STAGE/shared" "$STAGE/tests-mixed"

for s in $STEPS; do
    printf "%-10s " "$s"
    start=$(date +%s)
    if "$B/build-$s.sh" > "$STAGE/logs/$s.log" 2>&1; then
        echo "ok ($(( $(date +%s) - start )) s)"
    else
        echo "FAILED - end of $STAGE/logs/$s.log:"
        tail -20 "$STAGE/logs/$s.log"
        exit 1
    fi
done

if [ $# -ge 1 ]; then
    printf "%-10s " package
    "$B/package.sh" "$1" > "$STAGE/logs/package.log" 2>&1 && echo "ok: dist/*-$1.*" || {
        echo "FAILED - see $STAGE/logs/package.log"; exit 1; }
fi
echo "everything built into $STAGE"
