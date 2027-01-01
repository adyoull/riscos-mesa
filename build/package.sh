#!/bin/bash
# Release zips for RISC OS. Filetypes go in each entry's Acorn extra field
# (tools/mkrozip.py), so SparkFS / the RISC OS unzip give the files their
# real types and plain names; NAME,xxx files in stage/ become NAME + type.
#   build/package.sh VERSION    -> dist/riscos-mesa-tests-VERSION.zip
#                                  dist/riscos-mesa-hello_pi-VERSION.zip
#                                  dist/riscos-mesa-ports-VERSION.zip
#                                  dist/riscos-mesa-glut-VERSION.zip
#                                  dist/riscos-mesa-devkit-VERSION.tgz
#                                  dist/riscos-mesa-examples-VERSION.zip
set -euo pipefail
source "$(dirname "$0")/env.sh"
HERE=$(cd "$(dirname "$0")/.." && pwd)
V=${1:?usage: package.sh VERSION}
mkdir -p "$HERE/dist"
# Nothing released may name the build machine's directories (source paths
# from __FILE__ or debug information): RO_CFLAGS maps them to
# "riscos-mesa" (-ffile-prefix-map), and this checks every program and
# library before packaging.
# (stage/elf, stage/elf-mixed: the unstripped test programs the checks run
# on; stage/shared/obj: build-shared.sh's working objects. Never packaged.)
leaks=$(find "$STAGE" \( -path "$STAGE/elf" -o -path "$STAGE/elf-mixed" -o -path "$STAGE/shared/obj" \) -prune -o \
          -type f \( -name '*,e1f' -o -name '*,ff8' -o -name '*.a' -o -name '*.so.*' \) -print0 |
        xargs -0 grep -l -a -i -E "$HOME/|/home/|/root/|claude" 2>/dev/null || true)
if [ -n "$leaks" ]; then
  echo "build paths in these files (rebuild them with the current RO_CFLAGS):" >&2
  echo "$leaks" | sed "s|^$STAGE/|  stage/|" >&2
  exit 1
fi
TMP=$(mktemp -d)
cp -r "$STAGE/tests" "$TMP/riscos-mesa-tests"
cp "$HERE/LICENCES.txt" "$TMP/riscos-mesa-tests/Licences,fff"
# The ReadMe's first line names the release: stamp it with this one
[ -f "$TMP/riscos-mesa-tests/ReadMe,fff" ] &&
  sed -i "1s/^riscos-mesa [^ ]* /riscos-mesa $V /" "$TMP/riscos-mesa-tests/ReadMe,fff"
rm -f "$HERE/dist/riscos-mesa-tests-$V.zip"
( cd "$TMP" && python3 "$HERE/tools/mkrozip.py" "$HERE/dist/riscos-mesa-tests-$V.zip" riscos-mesa-tests )
rm -rf "$TMP"
# The Raspberry Pi examples rebuilt from source (build-hello-pi.sh), in a
# zip of their own: -> dist/riscos-mesa-hello_pi-VERSION.zip
if [ -d "$STAGE/hello_pi" ]; then
  TMP=$(mktemp -d)
  cp -r "$STAGE/hello_pi" "$TMP/riscos-mesa-hello_pi"
  rm -f "$HERE/dist/riscos-mesa-hello_pi-$V.zip"
  ( cd "$TMP" && python3 "$HERE/tools/mkrozip.py" "$HERE/dist/riscos-mesa-hello_pi-$V.zip" riscos-mesa-hello_pi )
  rm -rf "$TMP"
fi
# Ported example programs (build-ports.sh): Mesa's EGL demos and SDL's GL
# tests. The ES 2.0 book samples have no licence, so they stay out.
if [ -d "$STAGE/ports" ]; then
  TMP=$(mktemp -d)
  mkdir -p "$TMP/riscos-mesa-ports"
  for d in mesa-demos sdl2-tests; do
    [ -d "$STAGE/ports/$d" ] && cp -r "$STAGE/ports/$d" "$TMP/riscos-mesa-ports/$d"
  done
  rm -f "$HERE/dist/riscos-mesa-ports-$V.zip"
  ( cd "$TMP" && python3 "$HERE/tools/mkrozip.py" "$HERE/dist/riscos-mesa-ports-$V.zip" riscos-mesa-ports )
  rm -rf "$TMP"
fi
# A !MesaLibs copy marked with this release (from 20.3.5-29): a VERSION
# file, and MesaLibs$Version set by its !Boot and !Run, so programs can
# tell which !MesaLibs they have (Octave: its workarounds for 28 and
# older). V is the release (20.3.5-29) or a test build (20.3.5-29test21).
stamp_mesalibs() {
  echo "riscos-mesa $V" > "$1/VERSION,fff"
  for f in '!Boot,feb' '!Run,feb'; do
    python3 - "$1/$f" "$V" <<'PYEOF'
import sys
p, v = sys.argv[1], sys.argv[2]
s = open(p, newline='').read()
a = 'Set MesaLibs$Path <MesaLibs$Dir>.lib.\n'
if a in s and 'MesaLibs$Version' not in s:
    s = s.replace(a, a + 'Set MesaLibs$Version ' + v + '\n', 1)
open(p, 'w', newline='').write(s)
PYEOF
  done
}

# Mixed programs (build-shared.sh), if made: the test programs linked
# against !MesaLibs, and !MesaLibs on its own for users
# -> dist/riscos-mesa-tests-mixed-VERSION.zip, dist/riscos-mesa-MesaLibs-VERSION.zip
if [ -d "$STAGE/tests-mixed" ]; then
  TMP=$(mktemp -d)
  cp -a "$STAGE/tests-mixed" "$TMP/riscos-mesa-tests-mixed"
  cp "$HERE/LICENCES.txt" "$TMP/riscos-mesa-tests-mixed/Licences,fff"
  [ -d "$TMP/riscos-mesa-tests-mixed/!MesaLibs" ] && stamp_mesalibs "$TMP/riscos-mesa-tests-mixed/!MesaLibs"
  rm -f "$HERE/dist/riscos-mesa-tests-mixed-$V.zip"
  ( cd "$TMP" && python3 "$HERE/tools/mkrozip.py" "$HERE/dist/riscos-mesa-tests-mixed-$V.zip" riscos-mesa-tests-mixed )
  rm -rf "$TMP"
  TMP=$(mktemp -d)
  cp -a "$STAGE/shared/!MesaLibs" "$TMP/"
  cp "$HERE/LICENCES.txt" "$TMP/!MesaLibs/Licences,fff"
  stamp_mesalibs "$TMP/!MesaLibs"
  rm -f "$HERE/dist/riscos-mesa-MesaLibs-$V.zip"
  ( cd "$TMP" && python3 "$HERE/tools/mkrozip.py" "$HERE/dist/riscos-mesa-MesaLibs-$V.zip" '!MesaLibs' )
  rm -rf "$TMP"
fi
# freeglut's demos over our freeglut (build-ports.sh), in a zip of their own:
# -> dist/riscos-mesa-glut-VERSION.zip
if [ -d "$STAGE/ports/freeglut" ]; then
  TMP=$(mktemp -d)
  cp -r "$STAGE/ports/freeglut" "$TMP/riscos-mesa-glut"
  rm -f "$HERE/dist/riscos-mesa-glut-$V.zip"
  ( cd "$TMP" && python3 "$HERE/tools/mkrozip.py" "$HERE/dist/riscos-mesa-glut-$V.zip" riscos-mesa-glut )
  rm -rf "$TMP"
fi
# The devkit: libraries and headers, plus the beginner's guide, the
# examples (devkit/examples), sdl2-config, pkg-config files and mkrozip.
TMP=$(mktemp -d); K=$TMP/riscos-mesa-devkit-$V
mkdir -p "$K/lib/pkgconfig" "$K/bin"
for l in libOSMesa libGLU libSDL2 libSDL2main libz libEGL libbcm_host libGLESv2 libGLESv1_CM \
         libvcos libvchiq_arm libglut libfreeglut-gles libopenal; do
  cp "$STAGE/lib/$l.a" "$K/lib/"
done
# the GPU library (build-v3d.sh), when made
[ -f "$STAGE/lib/libMesaGPU.a" ] && cp "$STAGE/lib/libMesaGPU.a" "$K/lib/"
cp -r "$STAGE/include" "$K/include"
cp "$HERE/LICENCES.txt" "$HERE/devkit/README.md" "$K/"
cp "$HERE/devkit/README.md" "$K/ReadMe,fff"            # the same guide, for RISC OS
cp "$HERE/devkit/pkgconfig/"*.pc "$K/lib/pkgconfig/"
cp "$HERE/devkit/bin/sdl2-config" "$HERE/tools/mkrozip.py" "$K/bin/"   # one mkrozip, in tools/
cp -r "$HERE/devkit/examples" "$K/examples"
cp -r "$HERE/devkit/riscos" "$K/riscos"              # PThreadTicker (UnixLib 5.0.1)
# The shared libraries for mixed programs (build/build-shared.sh), if they
# were made: lib/shared (libX.so.N, and libX.so links to link with) and the
# !MesaLibs pack users install
if [ -d "$STAGE/shared/lib" ]; then
  mkdir -p "$K/lib/shared"
  cp -P "$STAGE/shared/lib/"* "$K/lib/shared/"
  cp -a "$STAGE/shared/!MesaLibs" "$K/riscos/"
  cp "$HERE/LICENCES.txt" "$K/riscos/!MesaLibs/Licences,fff"   # (as in the MesaLibs zip: ports copy this one)
  stamp_mesalibs "$K/riscos/!MesaLibs"
fi
mkdir -p "$K/docs/porting"
cp "$HERE/docs/EGL-GUIDE.md" "$K/docs/"
cp "$HERE/docs/porting/"*.md "$K/docs/porting/"
cp "$HERE/devkit/docs-README.md" "$K/docs/README.md"
rm -rf "$K/examples/build"
echo "riscos-mesa devkit $V" > "$K/VERSION"
rm -f "$HERE/dist/riscos-mesa-devkit-$V.tgz"
( cd "$TMP" && tar czf "$HERE/dist/riscos-mesa-devkit-$V.tgz" "riscos-mesa-devkit-$V" )
# The examples, built from the packaged devkit exactly as a user would
# (make zip): -> dist/riscos-mesa-examples-VERSION.zip
make -s -C "$K/examples" GCCSDK_ENV="$PROGRAMS_TOOLCHAIN" zip
cp "$K/examples/build/examples.zip" "$HERE/dist/riscos-mesa-examples-$V.zip"
rm -rf "$TMP"
ls -la "$HERE/dist"
