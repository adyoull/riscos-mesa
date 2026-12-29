#!/bin/bash
# Shared libraries (.so) of the devkit's libraries, for "mixed" programs
# (riscos-crossdev 1.11 and later; docs/porting/mixed.md): UnixLib,
# libstdc++ and libgcc are linked into the program as usual, and
# OSMesa, EGL, GLU, GLUT, SDL 2 and OpenAL are shared libraries that
# !SharedLibs (SOManager and ld-riscos/so/2) loads when it starts. Programs
# that use the same library file then share one copy of it in memory.
#
#   build/build-shared.sh        (after build/build-all.sh)
#
# 1. Every library is built again, position-independent (RO_PIC=1, into
#    stage-pic/, in build-ro-pic directories; the static build is left as
#    it is). SHARED_SKIP_PIC=1 skips this, to remake only steps 2 and 3.
# 2. $STAGE/shared/: the .so files, named by their SONAME (libOSMesa.so.8
#    ...), with a libX.so link to each for linking, and !MesaLibs, the
#    library pack that goes in !Boot.Resources.
# 3. $STAGE/tests-mixed/: some of the test programs linked mixed, with
#    Obey files to run them, and riscos-crossdev's checks run on them.
#
# Needs a riscos-crossdev 1.11 or later toolchain (its mixed-link support
# and stand-ins); RCD_DIR=<riscos-crossdev checkout> for its checks.
set -euo pipefail
B=$(cd "$(dirname "$0")" && pwd)
source "$B/env.sh"
R=$(cd "$B/.." && pwd)
PIC=$R/stage-pic/lib
OUT=$STAGE/shared
LIB=$OUT/lib                       # libX.so.N and libX.so links
PACK=$OUT/!MesaLibs                # the library pack for !Boot.Resources
STUBS=$GCCSDK_ENV/$HOST/lib/mixed-stubs
LOGS=$STAGE/logs
mkdir -p "$LOGS"
[ -d "$STUBS" ] || { echo "this toolchain has no mixed-link support ($STUBS): riscos-crossdev 1.11 or later is needed" >&2; exit 1; }

# ---- 1. the position-independent build ----
if [ -z "${SHARED_SKIP_PIC:-}" ]; then
  for s in zlib mesa glu sdl2 openal egl freeglut v3d; do
    printf "%-14s " "$s (PIC)"
    if env -u STAGE RO_PIC=1 "$B/build-$s.sh" > "$LOGS/$s-pic.log" 2>&1; then
      echo ok
    else
      echo "FAILED - end of $LOGS/$s-pic.log:"; tail -20 "$LOGS/$s-pic.log"; exit 1
    fi
  done
fi

# ---- 2. the shared libraries ----
rm -rf "$OUT"; mkdir -p "$LIB"

# make_so SONAME LINKNAME ARCHIVE [LIBRARIES IT USES...]
# Every object in the archive goes in, once (tools/ar-unique.py: Mesa's
# folded libOSMesa.a holds some objects twice, harmless in a static link
# but duplicate definitions here).
# -nodefaultlibs: no UnixLib, libstdc++ or libgcc of its own (the program
# has them, and exports them to its libraries); only libgcc's helpers are
# linked in, privately, as riscos-crossdev's RISCOS_SO_LIBS does. Unlike
# -nostdlib it keeps the shared-library start files (crtbeginS.o), which
# define __dso_handle: C++ code with static objects (Mesa's GLSL compiler)
# registers their destructors with it.
# --gc-sections: only what the exported functions reach (Mesa and SDL are
# compiled with a section per function, and export only their API).
# The libraries it uses become its NEEDED entries. A link map is kept
# (obj/SONAME.map), for addresses in the libraries (V3DM$Why prints some).
make_so() {
  local soname=$1 linkname=$2 archive=$3; shift 3
  local objs=$OUT/obj/$soname
  python3 "$R/tools/ar-unique.py" "$archive" "$objs" > "$objs.list"
  $CC -shared -nodefaultlibs -Wl,--gc-sections -Wl,-soname,"$soname" -o "$LIB/$soname" \
      -Wl,-Map,"$objs.map" \
      @"$objs.list" "$@" -lgcc
  ln -sf "$soname" "$LIB/$linkname"
  printf "%-22s %6d KB\n" "$soname" $(( $(stat -c %s "$LIB/$soname") / 1024 ))
}
mkdir -p "$OUT/obj"
# zlib (Mesa uses its crc32) goes inside libOSMesa, hidden: programs that
# use zlib themselves link the devkit's libz.a as before.
make_so libOSMesa.so.8      libOSMesa.so "$PIC/libOSMesa.a" "$PIC/libz.a" -Wl,--exclude-libs,libz.a
make_so libEGL.so.1         libEGL.so    "$PIC/libEGL.a"    -L"$LIB" -lOSMesa
make_so libGLU.so.1         libGLU.so    "$PIC/libGLU.a"    -L"$LIB" -lOSMesa
make_so libglut.so.3        libglut.so   "$PIC/libglut.a"   -L"$LIB" -lEGL -lOSMesa
make_so libSDL2-2.0.so.0    libSDL2.so   "$PIC/libSDL2.a"   -L"$LIB" -lEGL -lOSMesa
make_so libopenal.so.1      libopenal.so "$PIC/libopenal.a" -L"$LIB" -lSDL2
# The GPU library (build-v3d.sh): Mesa 26.x with only its GPU drivers, its
# one exported name riscos_mesa_gpu(), which libOSMesa's RISC3D switch
# refers to weakly. A program that wants the GPU (natively, where RISC3D
# lists a GPU module) links it too: -lMesaGPU after -lOSMesa. Programs
# that don't never load it, so older programs are unaffected.
make_so libMesaGPU.so.1     libMesaGPU.so "$PIC/libMesaGPU.a"

# Each library: a SONAME, no shared UnixLib of its own, no text relocations
# (all of it PIC), and none of UnixLib's functions
if [ -n "${RCD_DIR:-}" ]; then
  RISCOS_TOOLCHAIN=$GCCSDK_ENV "$RCD_DIR/checks/check-shared-lib.sh" "$LIB"/*.so.*
else
  echo "note: RCD_DIR not set: riscos-crossdev's check-shared-lib.sh not run" >&2
fi

# No library may need more from UnixLib (or anything else outside
# !MesaLibs) than the same library in the 20.3.5-19j test build did (build/mixed-imports/):
# a mixed program exports only the UnixLib functions the libraries it was
# linked against needed, so a new one would stop older programs as soon as
# they called it. New names are fine when another library here defines them.
READELF=${CC%gcc}readelf
MI=$R/build/mixed-imports
defined=$(for f in "$LIB"/*.so.*; do $READELF --dyn-syms -W "$f" | awk '$7!="UND" && $8!="" {print $8}'; done | sed 's/@.*//' | sort -u)
# a library's list and those of the libraries it needed in the 20.3.5-19j test build
# (#needed: lines), and theirs: a program linked with it exports all those
allowed() {
  local todo="$1" done="" l
  while [ -n "${todo// }" ]; do
    set -- $todo; l=$1; shift; todo="$*"
    case " $done " in *" $l "*) continue ;; esac
    done="$done $l"
    [ -f "$MI/$l.txt" ] || continue
    grep -v '^#' "$MI/$l.txt"
    todo="$todo $(sed -n 's/^#needed://p' "$MI/$l.txt")"
  done | sort -u
}
for f in "$LIB"/*.so.*; do
  n=$(basename "$f")
  [ -f "$MI/$n.txt" ] || { echo "no build/mixed-imports/$n.txt: a new library needs a list there"; exit 1; }
  # (weak names are left out: one a program doesn't export is 0, and the
  # library checks it before use: V3DM$GLThread's pthread_attr_setmwc_np)
  new=$($READELF --dyn-syms -W "$f" | awk '$7=="UND" && $5!="WEAK" && $8!="" {print $8}' | sed 's/@.*//' | sort -u |
        comm -23 - <(allowed "$n") | comm -23 - <(echo "$defined"))
  [ -z "$new" ] || { echo "$(basename "$f") needs names the 20.3.5-19j test build's didn't (older mixed programs lack them):" $new; exit 1; }
done
echo "imports: no library needs more from UnixLib than in the 20.3.5-19j test build"

# Strip them of everything a program doesn't need to link to them or run
# with them (the symbol table names the build machine's directories). The
# pack has them under their SONAMEs (lib.libOSMesa/so/8 on RISC OS).
mkdir -p "$PACK/lib"
for f in "$LIB"/*.so.*; do
  $STRIP --strip-unneeded "$f"
  cp "$f" "$PACK/lib/$(basename "$f"),e1f"
done
cp -r "$R/shared/!MesaLibs/"* "$PACK/"
# SharedLibs: the ld-riscos/so/2 loader and SOManager 3.04 (from !GTKLibs
# 3.24.52-21, as GCCSDK built them), which !Boot copies into !SharedLibs
# where missing or older. They keep SOManager 3.04's date, 27 May 2021,
# so that Copy's date comparison (N) means something (git doesn't keep
# dates; the zips take the date from the file).
touch -d '2021-05-27 12:00:00 UTC' "$PACK/SharedLibs/SOManager,ffa" \
  "$PACK/SharedLibs/lib/ld-riscos-eabihf.so,e1f" "$PACK/SharedLibs/lib/ld-riscos.so.2,1c8"
# The icon (tools/mkmesalibsicon.py): !Sprites and !Sprites11
python3 "$R/tools/mkmesalibsicon.py" "$PACK"
# DAClamp, a 36-byte Utility that !Boot and !Run run: OS_DynamicArea
# 8,0,-1,0 lifts the 128 MB clamp on dynamic areas given a maximum size
# (SOManager's), leaving the other two clamps; errors are ignored. The same
# code as !GTKLibs' (riscos-gtk build/build-gtklibs.sh).
#   MOV r0,#8; MOV r1,#0; MVN r2,#0; MOV r3,#0; SWI XOS_DynamicArea
#   MOV r0,#0; MSR CPSR_f,r0; MOV pc,lr; DCD 0
python3 -c 'import struct,sys; sys.stdout.buffer.write(struct.pack("<9I",0xE3A00008,0xE3A01000,0xE3E02000,0xE3A03000,0xEF020066,0xE3A00000,0xE128F000,0xE1A0F00E,0))' > "$PACK/DAClamp,ffc"
echo "pack: $PACK"

# ---- 3. test programs, linked mixed ----
T=$R/tests
M=$STAGE/tests-mixed
rm -rf "$M"; mkdir -p "$M"
INC="-I$STAGE/include -I$STAGE/include/SDL2"
# -rdynamic: a dynamic program, with UnixLib (and libstdc++, which Mesa
# needs) still linked in and exported to the libraries; the stand-ins
# directory as riscos-crossdev's RISCOS_MIXED_LDFLAGS has it
MIXED="-rdynamic -Wl,-rpath-link=$STUBS -L$LIB"
mixed() {   # mixed NAME SOURCES... -- LIBRARIES...
  local name=$1; shift
  local src=() libs=()
  while [ "$1" != -- ]; do src+=("$1"); shift; done; shift
  libs=("$@")
  $CC $RO_CFLAGS $INC "${src[@]}" -o "$M/$name" $MIXED "${libs[@]}" -lm
}
# Programs whose threads go on Multicore (MWC) cores need UnixLib 5.0.3.13 or
# later linked in (riscos-crossdev 1.15). MWC_TOOLCHAIN=<its directory>
# links those with it, while everything else, the libraries above all, is
# built with GCCSDK_ENV's (riscos-crossdev 1.14): built with a newer UnixLib
# libMesaGPU would need names older mixed programs don't export (the imports
# check above: __errno_location, qsort_r and secure_getenv with 5.0.3.16).
mixed_mwc() {
  if [ -n "${MWC_TOOLCHAIN:-}" ]; then
    CC=$MWC_TOOLCHAIN/bin/$HOST-gcc \
      MIXED="-rdynamic -Wl,-rpath-link=$MWC_TOOLCHAIN/$HOST/lib/mixed-stubs -L$LIB" mixed "$@"
  else
    mixed "$@"
  fi
}
# !MesaLibs.GPUProbe's program (shared/gpuprobe.c): what the GPU RISC3D
# has gives, for RISC3D's setup window, with no other program running
$CC $RO_CFLAGS $INC "$R/shared/gpuprobe.c" -o "$OUT/gpuprobe" $MIXED -lEGL -lOSMesa -lMesaGPU -lm
mkdir -p "$PACK/bin"
$STRIP -o "$PACK/bin/gpuprobe,e1f" "$OUT/gpuprobe"
mixed glbench   "$T/glbench.c" "$T/hrtime.c"                 -- -lOSMesa
mixed glutest   "$T/glutest.c"                               -- -lGLU -lOSMesa
mixed egltest   "$T/egltest.c" "$T/hrtime.c"                 -- -lEGL -lOSMesa
mixed glestest  "$T/glestest.c" "$T/es_cube.c" "$T/hrtime.c" -- -lEGL -lOSMesa
mixed multitex  "$T/multitex.c"                              -- -lglut -lEGL -lOSMesa
mixed texload   "$T/texload.c"                               -- -lglut -lEGL -lOSMesa
# The same with the GPU library (natively: V3DRender through RISC3D)
mixed gpu-egltest  "$T/egltest.c" "$T/hrtime.c"                 -- -lEGL -lOSMesa -lMesaGPU
mixed gpu-glestest "$T/glestest.c" "$T/es_cube.c" "$T/hrtime.c" -- -lEGL -lOSMesa -lMesaGPU
mixed gpu-glbench  "$T/glbench.c" "$T/hrtime.c"                 -- -lOSMesa -lMesaGPU
mixed gpu-share    "$T/gpushare.c"                              -- -lEGL -lOSMesa -lMesaGPU
mixed gpu-image    "$T/gpuimage.c"                              -- -lEGL -lOSMesa -lMesaGPU
mixed gpu-yuvpresent "$T/yuvpresent.c" "$T/hrtime.c"           -- -lEGL -lOSMesa -lMesaGPU
mixed gpu-redraw   "$T/redrawtest.c" "$T/hrtime.c"              -- -lEGL -lOSMesa -lMesaGPU
mixed gpu-fbocheck "$T/fbocheck.c"                             -- -lEGL -lOSMesa -lMesaGPU
mixed gpu-oomtest  "$T/oomtest.c"                              -- -lEGL -lOSMesa -lMesaGPU
mixed gpu-pancache "$T/pancache.c"                             -- -lOSMesa -lMesaGPU
mixed gpu-mipmem   "$T/mipmem.c"                               -- -lOSMesa -lMesaGPU
mixed gpu-drawcost "$T/drawcost.c"                             -- -lOSMesa -lMesaGPU
mixed gpu-instancing "$T/instancing.c"                         -- -lEGL -lOSMesa -lMesaGPU
mixed gpu-exitswap "$T/exitswap.c" "$T/hrtime.c"                -- -lEGL -lOSMesa -lMesaGPU
mixed gpu-cachetest "$T/cachetest.c" "$T/hrtime.c"              -- -lOSMesa -lMesaGPU
# (regdraw: a game-like draw load with register and flag checks, beside
# worker threads on Multicore (MWC) cores; for 0 A.D.'s ARMX6 crashes. Its
# workers only go on MWC cores with MWC_TOOLCHAIN, above: without it they
# stay on core 0, as it reports)
# (workergl: GL drawn by a thread on an MWC worker core; as regdraw, only
# on a worker with MWC_TOOLCHAIN)
mixed_mwc gpu-workergl "$T/workergl.c" "$T/hrtime.c"                -- -lEGL -lOSMesa -lMesaGPU
# (glthread: Mesa's GL thread asked for by the program, the same)
mixed_mwc gpu-glthread "$T/glthread.c" "$T/hrtime.c"                -- -lEGL -lOSMesa -lMesaGPU
mixed_mwc gpu-regdraw  "$T/regdraw.c" "$T/hrtime.c"                 -- -lEGL -lOSMesa -lMesaGPU
# SDL: -ldl as well. The shared SDL holds all of SDL, SDL_LoadObject
# included, which calls dlopen; a static SDL only brings it in for programs
# that use it. (UnixLib's libdl.a: the program's own, as with UnixLib.)
mixed sdlgltest "$T/sdlgltest.c" "$T/hrtime.c"               -- -lSDL2 -lEGL -lOSMesa -ldl
mixed sdlfbtest "$T/sdlfbtest.c" "$T/hrtime.c"               -- -lSDL2 -lEGL -lOSMesa -ldl
# (sdlthreads: SDL_RISCOS_THREADS_ON_CORES; on worker cores only with MWC_TOOLCHAIN)
mixed_mwc sdlthreads "$T/sdlthreads.c"                       -- -lSDL2 -lEGL -lOSMesa -ldl
mixed altest    "$T/altest.c"                                -- -lopenal -lSDL2 -lEGL -lOSMesa -ldl

# Checks on the unstripped programs and on the package as it will be
# shipped: every library each program needs, directly or through another,
# is in the pack, and every name the libraries need is defined
if [ -n "${RCD_DIR:-}" ]; then
  for p in "$M"/*; do
    RISCOS_TOOLCHAIN=$GCCSDK_ENV "$RCD_DIR/checks/check-all.sh" "$p" > "$LOGS/check-$(basename "$p").log" 2>&1 ||
      { echo "check-all.sh failed for $p:"; tail -20 "$LOGS/check-$(basename "$p").log"; exit 1; }
    RISCOS_TOOLCHAIN=$GCCSDK_ENV "$RCD_DIR/checks/check-mixed-package.sh" "$p" "$PACK/lib" > "$LOGS/package-$(basename "$p").log" 2>&1 ||
      { echo "check-mixed-package.sh failed for $p:"; cat "$LOGS/package-$(basename "$p").log"; exit 1; }
  done
  echo "riscos-crossdev's checks: all passed"
fi
mkdir -p "$STAGE/elf-mixed"
for p in "$M"/*; do
  cp "$p" "$STAGE/elf-mixed/"
  $STRIP -o "$p,e1f" "$p" && rm "$p"
done
cp "$T"/mixed/*,feb "$T/mixed/ReadMe,fff" "$M/"
cp -a "$PACK" "$M/"                # (-a: SharedLibs keeps its dates)
cp "$R/devkit/riscos/PThrTicker,ffa" "$M/"
ls -la "$M"
