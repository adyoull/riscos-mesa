#!/bin/bash
# The unattended build: what GitHub runs (.github/workflows/riscos-build.yml
# and riscos-deps-update.yml) in the riscos-crossdev container image, and
# what you can run there yourself:
#
#   docker run --rm -v "$PWD":/src ghcr.io/adyoull/riscos-crossdev:1.11 build/ci.sh [VERSION]
#
# From a clean checkout it builds everything (build/build-all.sh), makes
# the release zips and devkit in dist/ (named VERSION, default "ci"), and
# runs riscos-crossdev's checks on the test programs. Nothing has to be put
# in place by hand: the sources download by checksum (build/env.sh).
#
# The compiler is the image's: $RISCOS_TOOLCHAIN (GCCSDK GCC 10.2 with
# riscos-unixlib), unless GCCSDK_ENV says otherwise. Mesa's build needs
# meson and Mako, which the image doesn't have: they're installed into
# .ci-tools (pinned versions, no root needed) when they aren't already
# there. CI_FORCE_TOOLS=1 uses .ci-tools even then.
set -euo pipefail
R=$(cd "$(dirname "$0")/.." && pwd)
V=${1:-ci}

: "${GCCSDK_ENV:=${RISCOS_TOOLCHAIN:-}}"
[ -n "$GCCSDK_ENV" ] && [ -x "$GCCSDK_ENV/bin/arm-riscos-gnueabihf-gcc" ] || {
  echo "no compiler: set RISCOS_TOOLCHAIN or GCCSDK_ENV (run in the riscos-crossdev image)" >&2
  exit 1
}
# The image's toolchain links the programs; the libraries are built with
# riscos-crossdev 1.14's whichever image this is (build/env.sh says why), so
# .riscos-deps can go on to newer releases.
LIBS_V=1.14 LIBS_SHA=4ab92cf36c28c86922dcee718bf0ec1df469a88e7c8c85337d7ac633188260ff
: "${PROGRAMS_TOOLCHAIN:=${MWC_TOOLCHAIN:-$GCCSDK_ENV}}"
export PROGRAMS_TOOLCHAIN
T=${CI_TOOLS:-$R/.ci-tools}
case "$(basename "$(readlink -f "$GCCSDK_ENV")")" in
*-toolchain-$LIBS_V-*) ;;
*)
  L=$R/.ci-toolchain/riscos-crossdev-toolchain-$LIBS_V-x86_64-linux
  if [ ! -x "$L/bin/arm-riscos-gnueabihf-gcc" ]; then
    mkdir -p "$R/.ci-toolchain"
    f=$R/.ci-toolchain/$LIBS_V.tar.xz
    curl -fsSL --retry 3 -o "$f" \
      "https://github.com/adyoull/riscos-crossdev/releases/download/v$LIBS_V/$(basename "$L").tar.xz"
    echo "$LIBS_SHA  $f" | sha256sum -c -
    rm -rf "$R/.ci-toolchain/new" "$L"
    mkdir "$R/.ci-toolchain/new"
    tar xJf "$f" -C "$R/.ci-toolchain/new"
    mv "$R/.ci-toolchain/new/$(basename "$L")" "$L"     # (whole, or not there)
    rm -r "$f" "$R/.ci-toolchain/new"
  fi
  GCCSDK_ENV=$L;;
esac
export GCCSDK_ENV

# meson and Mako for Mesa's build, at the versions it's been built with
MESON_V=0.63.3 MAKO_V=1.3.5 MARKUPSAFE_V=3.0.4
if [ -n "${CI_FORCE_TOOLS:-}" ] || ! command -v meson >/dev/null || ! python3 -c 'import mako' 2>/dev/null; then
  if [ ! -f "$T/.done-$MESON_V-$MAKO_V" ]; then
    rm -rf "$T"
    pip3 install --quiet --disable-pip-version-check --break-system-packages --target "$T" \
      "meson==$MESON_V" "Mako==$MAKO_V" "MarkupSafe==$MARKUPSAFE_V"
    touch "$T/.done-$MESON_V-$MAKO_V"
  fi
  mkdir -p "$T/ci-bin"
  printf '#!/bin/sh\nexec python3 -m mesonbuild.mesonmain "$@"\n' > "$T/ci-bin/meson"
  chmod +x "$T/ci-bin/meson"
  export PYTHONPATH="$T${PYTHONPATH:+:$PYTHONPATH}" PATH="$T/ci-bin:$PATH"
fi
# The GPU library (build-v3d.sh, Mesa 26.x) needs meson 1.4 or later,
# PyYAML and (etnaviv's hardware database, src/etnaviv/hwdb) pycparser 2.20
# or later: a second meson, in its own directory, run as MESON (unless MESON
# is set already)
MESON_V3D_V=1.6.1 PYYAML_V=6.0.3 PACKAGING_V=26.3 PYCPARSER_V=2.22
if [ -z "${MESON:-}" ]; then
  T3=$T/v3d
  if [ ! -f "$T3/.done-$MESON_V3D_V-$PYYAML_V-$PYCPARSER_V" ]; then
    rm -rf "$T3"
    pip3 install --quiet --disable-pip-version-check --break-system-packages --target "$T3" \
      "meson==$MESON_V3D_V" "PyYAML==$PYYAML_V" "packaging==$PACKAGING_V" \
      "Mako==$MAKO_V" "MarkupSafe==$MARKUPSAFE_V" "pycparser==$PYCPARSER_V"
    touch "$T3/.done-$MESON_V3D_V-$PYYAML_V-$PYCPARSER_V"
  fi
  mkdir -p "$T/ci-bin"
  printf '#!/bin/sh\nPYTHONPATH="%s${PYTHONPATH:+:$PYTHONPATH}" exec python3 -m mesonbuild.mesonmain "$@"\n' "$T3" \
    > "$T/ci-bin/meson-v3d"
  chmod +x "$T/ci-bin/meson-v3d"
  export MESON=$T/ci-bin/meson-v3d MESON_PYTHONPATH="$T3${PYTHONPATH:+:$PYTHONPATH}"
fi
echo "compiler: $("$GCCSDK_ENV/bin/arm-riscos-gnueabihf-gcc" --version | head -1)"
echo "libraries: $GCCSDK_ENV; programs: $PROGRAMS_TOOLCHAIN"
echo "meson $(meson --version), Mako $(python3 -c 'import mako; print(mako.__version__)'); for the GPU library meson $($MESON --version)"

# (20.3.5-30) Mesa's panfrost driver (PanRender) compiles its helper
# shaders from OpenCL C while it builds: LLVM, libclang, libclc and the
# SPIR-V translator on the build machine (build-v3d.sh). Installed here
# when missing and apt-get can (the riscos-crossdev image: Ubuntu 24.04,
# LLVM 18; GitHub's container runs as root).
if ! pkg-config --exists libclc LLVMSPIRVLib 2>/dev/null && command -v apt-get >/dev/null && [ "$(id -u)" = 0 ]; then
  apt-get update -q && DEBIAN_FRONTEND=noninteractive apt-get install -y -q --no-install-recommends \
    llvm-18-dev libclang-18-dev libclang-cpp18-dev libclc-18-dev libllvmspirvlib-18-dev spirv-tools \
    clang-18 pkg-config >/dev/null
fi

# (20.3.5-30) the shared libraries too, libMesaGPU.so.1 and its import
# check against build/mixed-imports included, unless SHARED is set empty
: "${SHARED=1}"
export SHARED
"$R/build/build-all.sh" "$V"

# riscos-crossdev's checks (static, stack probes, FPU level, UnixLib) on
# the test programs, with the devkit's libraries for the FPU check
if [ -n "${RCD_DIR:-}" ] && [ -x "$RCD_DIR/checks/check-all.sh" ]; then
  S=${STAGE:-$R/stage}
  libs=$(ls "$S"/lib/lib{OSMesa,EGL,GLU,SDL2}.a 2>/dev/null || true)
  for p in glbench egltest glestest sdlgltest sdlfbtest; do
    f=$(ls "$S"/elf/$p,e1f 2>/dev/null | head -1)
    [ -n "$f" ] || { echo "no $p to check" >&2; exit 1; }
    "$RCD_DIR/checks/check-all.sh" "$f" $libs
  done
fi
echo "ci: built and checked; release files in dist/ (version $V)"
