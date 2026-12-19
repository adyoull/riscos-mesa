/* r3d_gpu.h: RISC3D's GPU calls (RISC3D 0.16 on): showing a program's
   finished frame on the screen, setting buffer memory aside, and letting
   the GPU use memory the program already has. The program calls RISC3D
   with its RISC3D context; RISC3D passes the call to the driver behind
   that context (driver reasons 9, 10 and 11, flags bit 8), and each
   driver does it its own way, so the program needn't know which GPU it
   is on.

   Each call returns 0 or a negative errno, as the drivers' own 'R'
   ioctls do: -ENOTTY (-25) when the driver doesn't offer it (or RISC3D
   is older than 0.16: then the SWI isn't known, which these wrappers
   also give as -ENOTTY), so a program can always try, and fall back to
   the 'R' ioctls or its own copy. The GPU's own requests (create,
   submit, wait, sync objects, fences) stay DRM ioctls through
   RISC3D_Info's r5.

   Layouts, formats and flags are only ever added to; a new one is
   agreed by handoff to RISC3D before a driver ships it. Which drivers
   answer what is in docs/DRIVER-GUIDE.md.

   Copyright (c) 2026 Andrew Youll. MIT licence (see LICENSE). */

#ifndef R3D_GPU_H
#define R3D_GPU_H

#ifndef R3D_GPU_NO_STDINT
#include <stdint.h>
#endif

#define RISC3D_Present	0x5AF8A
#define RISC3D_Reserve	0x5AF8B
#define RISC3D_Import	0x5AF8C

/* One rectangle of a present: in screen pixels from the top left, and the
   source pixel it starts from (in the scaled frame, with SCALE). */
struct r3d_present_rect
{
  int32_t dst_x, dst_y, width, height, src_x, src_y;
};

/* RISC3D_Present's block. Set size to sizeof (struct r3d_present); later
   fields are only ever added at the end, and a driver takes 0 for those
   its caller's size doesn't cover. */
struct r3d_present
{
  uint32_t size;		/* of this block, bytes: 64 */
  uint32_t handle;		/* the source buffer, in the context's file */
  uint32_t format;		/* DRM fourcc: ABGR8888, XBGR8888, ARGB8888, XRGB8888, RGB565 */
  uint32_t layout;		/* R3D_LAYOUT_* */
  uint32_t pitch;		/* by layout: bytes a row, or V3D UIF's padded height */
  uint32_t width, height;	/* the source's, pixels */
  uint32_t flags;		/* R3D_PRESENT_* */
  uint32_t scaled_width, scaled_height; /* with R3D_PRESENT_SCALE */
  uint32_t rect_count;		/* 0: check the screen (and the source, if handle) only; at most 256 */
  const struct r3d_present_rect *rects;
  uint32_t in_sync, out_sync;	/* sync objects in the context's file, 0: none (drivers with sync objects) */
  uint32_t pitch2;		/* a second figure some layouts need; 0 otherwise */
  uint32_t fence;		/* out: a GPU job number, from drivers without sync objects; set 0 */
};

/* layout, with what pitch and pitch2 mean */
#define R3D_LAYOUT_LINEAR		0	/* pitch: bytes a row (VC4: width to a utile x bytes a pixel) */
#define R3D_LAYOUT_V3D_UIF		1	/* pitch: padded height, pixels */
#define R3D_LAYOUT_V3D_UIF_XOR		2	/* pitch: padded height, pixels */
#define R3D_LAYOUT_VC4_T		3	/* pitch: width to 8 utiles x bytes a pixel */
#define R3D_LAYOUT_VC4_LT		4	/* pitch: width to a utile x bytes a pixel */
#define R3D_LAYOUT_VIV_TILED		5	/* pitch: bytes a row of the padded width */
#define R3D_LAYOUT_VIV_SUPERTILED	6	/* pitch: as 5 */
#define R3D_LAYOUT_VIV_SPLIT_TILED	7	/* pitch: as 5; pitch2: byte offset of pipe 1's half */
#define R3D_LAYOUT_VIV_SPLIT_SUPERTILED	8	/* pitch, pitch2: as 7 */
/* 9: kept for PanRender */

#define R3D_PRESENT_VSYNC	1u
#define R3D_PRESENT_SCALE	2u
#define R3D_PRESENT_BILINEAR	4u	/* with SCALE only */

#define R3D_RESERVE_NOW		1u	/* claim it before returning */
#define R3D_RESERVE_KEEP_ONLY	2u	/* only raise what's kept when buffers are freed */

#define R3D_IMPORT_UNCACHED	1u	/* the CPU doesn't cache this memory */
#define R3D_IMPORT_NO_CPU_WRITES 2u	/* the CPU never writes it while imported */
#define R3D_IMPORT_NO_CPU_READS	4u	/* the CPU never reads it while imported */

/* The calls. ctx is RISC3D_Open's context. Each returns 0 or a negative
   errno: -ENOTTY (-25) if the driver doesn't offer it or RISC3D is older
   than 0.16 (its "SWI not known"), -EBADF (-9) if ctx isn't a RISC3D
   context, and otherwise what the driver gives. */
#define R3D__CALL(swi, a0, a1, a2, a3, o1, o2)				\
  do {									\
    register unsigned r0_ __asm__ ("r0") = (a0);			\
    register unsigned r1_ __asm__ ("r1") = (a1);			\
    register unsigned r2_ __asm__ ("r2") = (a2);			\
    register unsigned r3_ __asm__ ("r3") = (a3);			\
    unsigned v_;							\
    __asm__ volatile ("swi %[n]\n\tmovvc %[v], #0\n\tmovvs %[v], #1"	\
		      : "+r" (r0_), "+r" (r1_), "+r" (r2_), [v] "=r" (v_)	\
		      : "r" (r3_), [n] "i" ((swi) | 0x20000)		\
		      : "r12", "lr", "cc", "memory");			\
    if (v_)								\
      return *(unsigned *) r0_ == 0x823D02 ? -9 : -25;			\
    o1; o2;								\
    return (int) r0_;							\
  } while (0)

static inline int
r3d_present (unsigned ctx, struct r3d_present *p)
{
  R3D__CALL (RISC3D_Present, ctx, (unsigned) p, 0, 0, (void) 0, (void) 0);
}

/* bytes: what the program expects to make in all (0 withdraws); *ready_kb:
   the KB claimed ahead now, for any program (may be 0) */
static inline int
r3d_reserve (unsigned ctx, uint32_t bytes, unsigned flags, uint32_t *ready_kb)
{
  R3D__CALL (RISC3D_Reserve, ctx, bytes, flags, 0,
	     if (ready_kb) *ready_kb = r1_, (void) 0);
}

/* address and size page-aligned; the memory stays where it is until the
   buffer's GEM_CLOSE has returned. *handle: in the context's file;
   *gpu_address: the buffer's address on the GPU */
static inline int
r3d_import (unsigned ctx, void *address, uint32_t size, unsigned flags,
	    uint32_t *handle, uint32_t *gpu_address)
{
  R3D__CALL (RISC3D_Import, ctx, (unsigned) address, size, flags,
	     if (handle) *handle = r1_, if (gpu_address) *gpu_address = r2_);
}

#endif
