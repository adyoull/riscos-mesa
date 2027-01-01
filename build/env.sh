# Source this. Point GCCSDK_ENV at the GCCSDK GCC 10 install (the directory
# containing bin/arm-riscos-gnueabihf-gcc): riscos-crossdev's toolchain
# ($RISCOS_TOOLCHAIN, set in its container image) is used when GCCSDK_ENV
# isn't set, else ~/gccsdk/env.
: "${GCCSDK_ENV:=${RISCOS_TOOLCHAIN:-$HOME/gccsdk/env}}"
# RO_PIC=1: the position-independent build that build/build-shared.sh
# makes the shared libraries (.so) from. It has its own install prefix
# (stage-pic) and build directories (build-ro-pic), so the ordinary static
# build is left as it is. RO_SUFFIX is "-pic" then, "" otherwise.
if [ -n "${RO_PIC:-}" ]; then
  RO_SUFFIX=-pic
  : "${STAGE:=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)/stage-pic}"
else
  RO_SUFFIX=
  : "${STAGE:=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)/stage}"   # install prefix for our libs
fi
export RO_SUFFIX
: "${SRC:=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)/src}"      # downloaded sources
# Programs (the tests, examples and ports) have UnixLib inside them, and can
# be linked with a newer one than the libraries are built for:
# PROGRAMS_TOOLCHAIN=<a newer riscos-crossdev's toolchain>. The libraries
# must be built with riscos-crossdev 1.14: with a later UnixLib's headers
# the shared ones need names that older programs haven't got, and wouldn't
# load (build-shared.sh checks). build/ci.sh sets both.
: "${PROGRAMS_TOOLCHAIN:=${MWC_TOOLCHAIN:-$GCCSDK_ENV}}"
export GCCSDK_ENV STAGE SRC PROGRAMS_TOOLCHAIN
export PATH="$GCCSDK_ENV/bin:$PATH"
export HOST=arm-riscos-gnueabihf
export CC=$HOST-gcc CXX=$HOST-g++ AR=$HOST-ar RANLIB=$HOST-ranlib STRIP=$HOST-strip
# -fstack-clash-protection is REQUIRED: ARMEABISupport maps the 1 MB stack
# a page at a time as the guard page below it is touched, so any function
# with a frame > 4 KB (Mesa has 19, up to 135 KB) must probe page by page or
# it jumps past the guard page and dies with "abort on data transfer"/SIGEMT.
# (The GCCSDK "NEON builds die with SIGEMT" warning is most likely this.)
# Flags chosen by benchmark on a Pi 4 (glbench): -O3 tuned for Cortex-A72;
# NEON added nothing. VFPv3, not VFPv4 (2026-09-28): the only VFPv4
# instruction GCC used was fused multiply-add, in 2 of Mesa's 18557
# functions (GLSL constant folding), and an interleaved A/B on the Pi 4
# measured every glbench scene within 0.5%. VFPv3 also runs on Cortex-A8/A9
# machines (BeagleBoard-xM, PandaBoard, ARMini, i.MX6); RO_FPU=vfpv4 gives
# the old Pi 2-and-later build.
: "${RO_FPU:=vfpv3}"
export RO_FPU
# -ffile-prefix-map: source paths that end up in programs (__FILE__ in
# asserts, debug information) name the repository, not the build machine's
# directories (build/package.sh checks).
RO_ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
export RO_CFLAGS="-O3 -mtune=cortex-a72 -mfpu=$RO_FPU -mfloat-abi=hard -fstack-clash-protection -ffile-prefix-map=$RO_ROOT=riscos-mesa"
# <errno.h>: each thread's own where the program's UnixLib has that
# (build/unixlib-compat/errno.h says how newer functions can be used)
RO_CFLAGS="$RO_CFLAGS -isystem $RO_ROOT/build/unixlib-compat"
# Shared library code must be position-independent: every program that
# shares it has it at its own address.
[ -n "${RO_PIC:-}" ] && RO_CFLAGS="$RO_CFLAGS -fPIC"
# Let meson/configure find our libs (zlib etc.) and nothing from the build host.
export PKG_CONFIG_LIBDIR="$STAGE/lib/pkgconfig:$STAGE/share/pkgconfig"
export PKG_CONFIG_SYSROOT_DIR=
mkdir -p "$STAGE" "$SRC"

# Build directories remember the FPU they were configured for: autotools and
# meson don't notice a flags change, so a different RO_FPU starts afresh.
# What a build directory was configured with: the FPU, the compiler flags
# and the toolchain (its directory and its libunixlib.a, so a new
# riscos-crossdev release is noticed even when unpacked in the same place).
# meson and configure remember the compiler they found, so a build dir
# kept across a toolchain change would go on using the old one.
build_dir_key() {
  local ul
  ul=$(arm-riscos-gnueabihf-gcc -print-file-name=libunixlib.a)
  echo "$RO_FPU $RO_CFLAGS $GCCSDK_ENV $(cksum < "$ul" | cut -d' ' -f1)"
}
fresh_build_dir() {   # dir [more]: starts afresh when build_dir_key (or more) changes
  local key
  key="$(build_dir_key)${2:+ $2}"
  if [ -d "$1" ] && [ "$(cat "$1/.ro-fpu" 2>/dev/null)" != "$key" ]; then
    echo "$1: built with other compiler flags, FPU or toolchain, starting afresh"
    rm -rf "$1"
  fi
  mkdir -p "$1"
  echo "$key" > "$1/.ro-fpu"
}

# libtool archives (.la) in a relocated toolchain name the directory it
# was built in: riscos-crossdev's prebuilt toolchain (the CI image's) has
# libdir='/opt/b14/...' in libstdc++.la and libm.la, and libtool, finding
# them for -lstdc++ -lm, fails with "is not a valid libtool archive". Our
# libraries are static and take nothing from those files, so after
# configure, keep libtool from looking for them, in the toolchain's
# directories or the C++ compiler's (-lstdc++ and -lm then go to the
# compiler driver as they are).
libtool_ignore_toolchain_la() {   # [path to the generated libtool script]
  sed -i -e 's|^sys_lib_search_path_spec=.*|sys_lib_search_path_spec=""|' \
         -e 's|^compiler_lib_search_dirs=.*|compiler_lib_search_dirs=""|' \
         -e 's|^compiler_lib_search_path=.*|compiler_lib_search_path=""|' "${1:-libtool}"
}

# Pinned sources: each downloaded tarball's version, URL and SHA-256, in one
# place (the build scripts and tools/mesa-branch.sh, sdl-overlay-regen.sh
# use these). freedesktop.org is often unreachable from build boxes, so
# Mesa comes from a GitHub mirror that carries the release tags; swap for
# archive.mesa3d.org if you prefer (the hash is of the mirror's archive).
MESA_V=20.3.5
MESA_URL=https://codeload.github.com/chaotic-cx/mesa-mirror/tar.gz/refs/tags/mesa-$MESA_V
MESA_SHA256=adabbe0161cd8db4f1935fca9e07b7ef86219951a2ac830586de149c1753b828
SDL_V=2.32.10
SDL_URL=https://codeload.github.com/libsdl-org/SDL/tar.gz/refs/tags/release-$SDL_V
SDL_SHA256=03f9d7c191a837525c9cda6406af2f2e48be02b5e7eb03d949cc9f1e9ca41c8b
ZLIB_V=1.3.1
ZLIB_URL=https://codeload.github.com/madler/zlib/tar.gz/refs/tags/v$ZLIB_V
ZLIB_SHA256=17e88863f3600672ab49182f217281b6fc4d3c762bde361935e436a95214d05c
OPENAL_V=1.19.1
OPENAL_URL=https://codeload.github.com/kcat/openal-soft/tar.gz/refs/tags/openal-soft-$OPENAL_V
OPENAL_URL2=http://archive.ubuntu.com/ubuntu/pool/universe/o/openal-soft/openal-soft_$OPENAL_V.orig.tar.gz
OPENAL_SHA256=9f3536ab2bb7781dbafabc6a61e0b34b17edd16bd6c2eaf2ae71bc63078f98c7

# Download a source tarball and refuse to use it unless its SHA-256 matches.
# The Mesa/SDL/zlib tarballs are GitHub-generated archives; GitHub has very
# occasionally changed those bytes. If a check fails, compare the unpacked
# tree with the upstream release before updating the pinned hash.
fetch_verified() {   # url sha256 outfile
  local url=$1 sum=$2 out=$3
  if [ ! -f "$out" ]; then
    curl -fsSL "$url" -o "$out.part" || { rm -f "$out.part"; return 1; }
    mv "$out.part" "$out"
  fi
  if ! echo "$sum  $out" | sha256sum -c --status; then
    echo "CHECKSUM MISMATCH for $out (from $url)" >&2
    echo "  expected $sum" >&2
    echo "  got      $(sha256sum "$out" | cut -d' ' -f1)" >&2
    rm -f "$out"; return 1
  fi
}
