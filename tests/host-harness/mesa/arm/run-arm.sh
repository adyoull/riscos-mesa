#!/bin/bash
# Runs the rendering checks (../*.c) on the RISC OS build of Mesa itself,
# under qemu-arm on a Linux host, and compares with ../expected/*.txt.
#
# The RISC OS libOSMesa.a is linked into a static ARM Linux program with
# shim.c standing in for the few UnixLib symbols Mesa uses (see shim.c).
# So this runs exactly the code GCCSDK compiled for the Pi, which catches
# anything the host build can't: compiler differences, ARM floating point.
# It must be the normal, not position-independent, library: -fPIC code
# looks for the RISC OS shared-library tables at &8038.
#
# Needs qemu-user and an ARM Linux cross compiler (Debian/Ubuntu:
# qemu-user gcc-arm-linux-gnueabihf g++-arm-linux-gnueabihf).
#
#   STAGE=<riscos-mesa stage dir with lib/libOSMesa.a, lib/libz.a and
#          include/>  tests/host-harness/mesa/arm/run-arm.sh
# OUT=<dir> sets the work directory (default /tmp/mesa-check-arm).
# Set RO_FPU as for the build (default vfpv3). QEMU_CPU=cortex-a8 checks
# that a VFPv3 build really runs on a Cortex-A8.
# The rendering checks run with the shader JIT off (MESA_NO_JIT): they
# compare with the interpreter's exact results. glsl-jit then compares
# the JIT with the interpreter, on its typical shaders and JIT_SHADERS
# (default 200) random ones from tools/gen-jit-shaders.py.
# QEMU_ALIGN=<a qemu-arm built by ../../qemu/build-qemu.sh> runs the checks
# with RISC OS's alignment rules: an unaligned load or store in Mesa (or in
# a check) stops it with SIGBUS, as it would abort on RISC OS. glibc's
# code, which never runs on RISC OS, is exempt (../../qemu/README.md).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
: "${STAGE:?STAGE=<riscos-mesa stage directory>}"
: "${OUT:=/tmp/mesa-check-arm}"
CC=arm-linux-gnueabihf-gcc
CXX=arm-linux-gnueabihf-g++
command -v qemu-arm >/dev/null && command -v $CC >/dev/null && command -v $CXX >/dev/null || {
    echo "needs qemu-arm, $CC and $CXX" >&2; exit 1; }
mkdir -p "$OUT/this"

# errno is thread-local in glibc: point Mesa's references at the shim's
cp "$STAGE/lib/libOSMesa.a" "$OUT/libOSMesa.a"
# and UnixLib's mutexes are laid out differently from glibc's: the checks
# run in one thread, so Mesa's mutex calls go to do-nothing shims
arm-linux-gnueabihf-objcopy --redefine-sym errno=ro_errno_shim \
    $(for f in mutex_init mutex_lock mutex_unlock mutex_destroy mutexattr_init mutexattr_settype \
               mutexattr_destroy; do echo "--redefine-sym pthread_$f=ro_pthread_${f}_shim"; done) \
    "$OUT/libOSMesa.a"
$CC -c -O2 -mfloat-abi=hard "$HERE/shim.c" -o "$OUT/shim.o"

CHECKS="render-fixed render-rows render-tex render-image render-matrix render-fog render-paths glsl-basic glsl-control glsl-edge glsl-special glsl-es2compat render-etc1 glsl-temps render-texspan render-blend render-depth render-spanfast render-alphafast render-stretch render-alphaoff"
for c in $CHECKS glsl-jit; do
    $CC -c -O2 -w -mfpu=${RO_FPU:-vfpv3} -mfloat-abi=hard -I"$STAGE/include" "$HERE/../$c.c" -o "$OUT/$c.o"
    $CXX -static -o "$OUT/$c" "$OUT/$c.o" "$OUT/shim.o" "$OUT/libOSMesa.a" \
        "$STAGE/lib/libz.a" -lm -lpthread -Wl,-Map="$OUT/$c.map" 2>&1 | grep -v "warning:\|NOTE:" || true
    if [ -n "${QEMU_ALIGN:-}" ]; then      # the code to trap: Mesa's and the check's
        python3 "$HERE/../../qemu/trapped-ranges.py" "$OUT/$c.map" "libOSMesa.a(" "/$c.o" > "$OUT/$c.ignore"
    fi
done
# threads.c draws in two threads, so its mutexes are real ones (threads_shim.c)
cp "$OUT/shim.o" "$OUT/shim-weak.o"
arm-linux-gnueabihf-objcopy --weaken-symbol ro_pthread_mutex_init_shim \
    --weaken-symbol ro_pthread_mutex_lock_shim --weaken-symbol ro_pthread_mutex_unlock_shim "$OUT/shim-weak.o"
$CC -c -O2 -w -mfloat-abi=hard "$HERE/threads_shim.c" -o "$OUT/threads_shim.o"
$CC -c -O2 -w -mfpu=${RO_FPU:-vfpv3} -mfloat-abi=hard -I"$STAGE/include" "$HERE/threads.c" -o "$OUT/threads.o"
$CXX -static -o "$OUT/threads" "$OUT/threads.o" "$OUT/shim-weak.o" "$OUT/threads_shim.o" "$OUT/libOSMesa.a" \
    "$STAGE/lib/libz.a" -lm -Wl,--whole-archive -lpthread -Wl,--no-whole-archive 2>&1 | grep -v "warning:\|NOTE:" || true
QEMU=qemu-arm
if [ -n "${QEMU_ALIGN:-}" ]; then
    QEMU=$QEMU_ALIGN
    export QEMU_ARM_ALIGN_TRAP=1
    # render-rows' byte-misaligned colour buffer is only a host check: on
    # RISC OS colour buffers are word aligned (see render-rows.c)
    export RENDER_ROWS_ALIGNED_ONLY=1
    echo "alignment faults trapped as on RISC OS ($QEMU_ALIGN)"
fi

# qemu-arm with retries, in case qemu itself fails (it used to be glibc
# aborting on UnixLib-initialised mutexes; see shim.c).
run() {
    local i st
    for i in 1 2 3 4 5 6 7 8; do
        st=0
        ( [ -n "${QEMU_ALIGN:-}" ] && export QEMU_ARM_ALIGN_IGNORE=$(cat "$1.ignore")
          "$QEMU" "$@" > "$OUT/run.tmp" ) 2>/dev/null || st=$?
        [ $st = 0 ] && { cat "$OUT/run.tmp"; return 0; }
        if [ $st = 135 ]; then
            echo "$1: unaligned access (SIGBUS), which would abort on RISC OS;" \
                 "run it under $QEMU -g 1234 and attach gdb-multiarch to find it" >&2
            return 1
        fi
    done
    echo "$* kept failing" >&2
    return 1
}
export MESA_NO_JIT=1
for d in "16 0" "24 0" "24 8" "32 0"; do run "$OUT/render-fixed" $d; done > "$OUT/this/render-fixed.txt"
run "$OUT/render-rows" > "$OUT/this/render-rows.txt"
run "$OUT/render-tex" > "$OUT/this/render-tex.txt"
run "$OUT/render-matrix" > "$OUT/this/render-matrix.txt"
run "$OUT/render-fog" > "$OUT/this/render-fog.txt"
run "$OUT/render-paths" > "$OUT/this/render-paths.txt"
run "$OUT/render-image" > "$OUT/this/render-image.txt" || true
run "$OUT/glsl-basic" > "$OUT/this/glsl-basic.txt"
run "$OUT/glsl-control" > "$OUT/this/glsl-control.txt"
run "$OUT/glsl-edge" > "$OUT/this/glsl-edge.txt"
run "$OUT/glsl-special" > "$OUT/this/glsl-special.txt"
run "$OUT/glsl-es2compat" > "$OUT/this/glsl-es2compat.txt"
run "$OUT/render-etc1" > "$OUT/this/render-etc1.txt"
run "$OUT/glsl-temps" > "$OUT/this/glsl-temps.txt"
run "$OUT/render-texspan" > "$OUT/this/render-texspan.txt"
# The NEON textured span (the shim reports a CPU with NEON) must give
# exactly what the C code gives, the out-of-range cases included
MESA_NO_NEON=1 run "$OUT/render-texspan" > "$OUT/this/render-texspan.c.txt"
# and so must the NEON blending and smooth colour spans
run "$OUT/render-blend" > "$OUT/this/render-blend.txt"
MESA_NO_NEON=1 run "$OUT/render-blend" > "$OUT/this/render-blend.c.txt"
# and the NEON depth tests, Z interpolation and BGRA rows
run "$OUT/render-depth" > "$OUT/this/render-depth.txt"
MESA_NO_NEON=1 run "$OUT/render-depth" > "$OUT/this/render-depth.c.txt"
# and the whole-span NEON textured spans with the fused depth-tested write
run "$OUT/render-spanfast" > "$OUT/this/render-spanfast.txt"
MESA_NO_NEON=1 run "$OUT/render-spanfast" > "$OUT/this/render-spanfast.c.txt"
# and the alpha test, opaque blending and NEON fog on that route
run "$OUT/render-alphafast" > "$OUT/this/render-alphafast.txt"
MESA_NO_NEON=1 run "$OUT/render-alphafast" > "$OUT/this/render-alphafast.c.txt"
# and textured quads drawn square to the screen (row gathers, depth first)
run "$OUT/render-stretch" > "$OUT/this/render-stretch.txt"
MESA_NO_NEON=1 run "$OUT/render-stretch" > "$OUT/this/render-stretch.c.txt"
# and an alpha test that passes everything: the same as none (ClassiCube)
run "$OUT/render-alphaoff" > "$OUT/this/render-alphaoff.txt"
MESA_NO_NEON=1 run "$OUT/render-alphaoff" > "$OUT/this/render-alphaoff.c.txt"
# The GLSL interpreter's NEON code (the shim reports a CPU with NEON) must
# give exactly what the C code gives, NaN cases included
MESA_NO_NEON=1 run "$OUT/glsl-special" > "$OUT/this/glsl-special.c.txt"
unset MESA_NO_JIT
python3 "$HERE/../../../../tools/gen-jit-shaders.py" 1 "${JIT_SHADERS:-200}" > "$OUT/jit-shaders.txt"
run "$OUT/glsl-jit" "$OUT/jit-shaders.txt" > "$OUT/this/glsl-jit.txt" 2>/dev/null || true

fail=0
for c in $CHECKS; do
    n=$(grep -vc '^undefined' "$OUT/this/$c.txt" || true)
    bad=$( (diff <(grep -v '^undefined' "$HERE/../expected/$c.txt") \
                 <(grep -v '^undefined' "$OUT/this/$c.txt") || true) | grep -c '^>' || true)
    if [ "$bad" = 0 ]; then
        printf "ok    %-13s %5d cases (ARM)\n" "$c" "$n"
    else
        printf "FAIL  %-13s %5d of %d cases differ (ARM)\n" "$c" "$bad" "$n"
        fail=1
    fi
done
if cmp -s "$OUT/this/glsl-special.txt" "$OUT/this/glsl-special.c.txt"; then
    printf "ok    %-13s %5d cases NEON = C (ARM)\n" glsl-special "$(wc -l < "$OUT/this/glsl-special.txt")"
else
    printf "FAIL  %-13s NEON and C differ (ARM)\n" glsl-special
    fail=1
fi
for c in render-texspan render-blend render-depth render-spanfast render-alphafast render-stretch render-alphaoff; do
    if cmp -s "$OUT/this/$c.txt" "$OUT/this/$c.c.txt"; then
        printf "ok    %-13s %5d cases NEON = C (ARM)\n" $c "$(wc -l < "$OUT/this/$c.txt")"
    else
        printf "FAIL  %-13s NEON and C differ (ARM)\n" $c
        fail=1
    fi
done
if tail -1 "$OUT/this/glsl-jit.txt" | grep -qx PASS; then
    printf "ok    %-13s %s (ARM)\n" glsl-jit "$(grep '^random' "$OUT/this/glsl-jit.txt" | sed 's/^random: //; s/;.*//')"
else
    printf "FAIL  %-13s the JIT and the interpreter differ (ARM): see %s\n" glsl-jit "$OUT/this/glsl-jit.txt"
    fail=1
fi
# two threads drawing at once, each with its context (not under QEMU_ALIGN,
# whose exempt ranges are made for the one-thread checks)
if qemu-arm "$OUT/threads" > "$OUT/this/threads.txt" 2>&1; then
    printf "ok    %-13s two threads drawing at once (ARM)\n" threads
else
    printf "FAIL  %-13s two threads drawing at once (ARM): see %s\n" threads "$OUT/this/threads.txt"
    fail=1
fi
[ $fail = 0 ] && echo "the RISC OS build renders exactly as expected" || echo "results in $OUT/this"
exit $fail
