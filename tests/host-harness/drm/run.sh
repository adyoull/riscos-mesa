#!/bin/bash
# GPU waits from an MWC worker core: v3d/libdrm/src/drm_riscos.c for ARM
# Linux under qemu-arm (fencetest.c). Needs arm-linux-gnueabihf-gcc,
# qemu-arm and Mesa 26's drm-uapi headers (build/build-v3d.sh's tree).
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); R=$(cd "$H/../../.." && pwd)
M=${V3D_MESA:-$(ls -d "$R"/build-v3d/mesa-*/ | head -1)}
OUT=${OUT:-/tmp/drm-fences}; mkdir -p "$OUT/fake"
cat > "$OUT/fake/kernel.h" <<'X'
#pragma once
typedef struct { int errnum; char errmess[252]; } _kernel_oserror;
X
cat > "$OUT/fake/swis.h" <<'X'
#pragma once
#include <kernel.h>
#define _IN(i)     (1U << (i))
#define _INR(i,j)  (~0U << (i) ^ ~0U << ((j) + 1))
#define _OUT(i)    (1U << (31 - (i)))
#define _OUTR(i,j) (~0U >> (i) ^ ~0U >> ((j) + 1))
_kernel_oserror *_swix(int, unsigned, ...);
#define OS_SWINumberFromString 0x39
#define OS_DynamicArea 0x66
#define OS_ScreenMode 0x65
#define OS_Memory 0x68
X
arm-linux-gnueabihf-gcc -static -O1 -g -w -std=gnu11 -D_GNU_SOURCE -DDRM_RISCOS_NO_CNTVCT -I"$OUT/fake" -I"$R/v3d/libdrm/include" -I"$M/include" \
    "$H/fencetest.c" "$R/v3d/libdrm/src/drm_riscos.c" -o "$OUT/fencetest" -lpthread
for d in v3d etnaviv; do for w in worker core0; do
    qemu-arm -cpu max "$OUT/fencetest" $d $w || bad=1; done; done
exit ${bad:-0}
