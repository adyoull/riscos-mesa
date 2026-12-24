/* r3d_gpu.h: RISC3D's GPU calls (RISC3D 0.16 on; client 0.15: 0.17's
   too): showing a program's finished frame on the screen, setting buffer
   memory aside, letting the GPU use memory the program already has, and
   (0.17) waiting for a present, freeing an imported buffer and asking
   what the GPU can do. The program calls RISC3D with its RISC3D context;
   RISC3D passes the call to the driver behind that context (driver
   reasons 9, 10 and 11, flags bit 8; 0.17: 12, 13 and 14, flags bit 9),
   and each driver does it its own way, so the program needn't know which
   GPU it is on: Import, Present (CPU_WROTE | FENCE), Wait, Release, and
   GPUCaps to choose its path, with no DRM ioctl at all.

   Each call returns 0 or a negative errno, as the drivers' own 'R'
   ioctls do. The numbers are Linux's, which UnixLib's <errno.h> doesn't
   share for every name (its ETIMEDOUT is 60, ours 110), so compare
   against the R3D_E* names below, never <errno.h>. R3D_ENOTTY when the
   driver doesn't offer the call (or RISC3D is too old: then the SWI
   isn't known, which these wrappers also give as R3D_ENOTTY), so a
   program can always try, and fall back to the 'R' ioctls or its own
   copy.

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
#define RISC3D_Wait	0x5AF8D		/* 0.17 */
#define RISC3D_GPUCaps	0x5AF8E		/* 0.17 */
#define RISC3D_Release	0x5AF8F		/* 0.17 */
#define RISC3D_CPURead	0x5AF90		/* 0.18 */
#define RISC3D_Convert	0x5AF91		/* 0.19 */

/* Results: 0, or minus one of these (Linux's numbers) */
#define R3D_EINTR	4	/* a wait ended early (Escape, or a nested wait): ask again */
#define R3D_EIO		5	/* a GPU reset lost the job */
#define R3D_EBADF	9	/* not a RISC3D context */
#define R3D_ENOMEM	12
#define R3D_EFAULT	14	/* an address that isn't mapped */
#define R3D_ENODEV	19	/* (client 0.17) the GPU core for this is off or taken (e.g. the 2D core by Turbo Graphics): ask GPUCaps again later */
#define R3D_EBUSY	16	/* can't now: plot this frame with the CPU */
#define R3D_EINVAL	22	/* bad block, flag, rectangle or handle */
#define R3D_ENOTTY	25	/* this call isn't offered (driver or RISC3D) */
#define R3D_EOPNOTSUPP	95	/* understood, but not on this GPU or screen */
#define R3D_ETIMEDOUT	110	/* RISC3D_Wait's timeout ran out */
#define R3D_ESTALE	116	/* the screen changed: this frame wasn't drawn */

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
  uint32_t rect_count;		/* 0: check the screen (and the source, if handle) only; at most max_rects (256) */
  const struct r3d_present_rect *rects;
  uint32_t in_sync, out_sync;	/* sync objects in the context's file, 0: none (drivers with sync objects); with R3D_PRESENT_IN_FENCE, in_sync is a fence */
  uint32_t pitch2;		/* a second figure some layouts need; 0 otherwise */
  uint32_t fence;		/* out: for RISC3D_Wait (0: nothing to wait for); set 0 */
};

/* (client 0.17) A present whose source is YUV (format R3D_FMT_I420 or
   R3D_FMT_NV12): the driver converts it to the screen's pixels as it
   copies, scaled with SCALE. size = 72. handle is an import (best with
   R3D_IMPORT_UNCACHED | NO_CPU_WRITES | NO_CPU_READS for a decoder's
   frames: no cache work); pitch is Y's bytes a row, pitch2 the chroma
   planes' (one figure for both of I420's); Y starts at the import's start.
   The source rectangle's x, y, width and height are even; a whole frame
   may be odd, its chroma ceil(w/2) x ceil(h/2). Offered when GPUCaps's
   formats has R3D_CAPS_FMT_I420 or _NV12; -R3D_ENODEV while the core
   that does it is off or taken. */
struct r3d_present_yuv
{
  struct r3d_present p;		/* p.size = 72 */
  uint32_t plane1;		/* bytes from the import's start to U (I420) or UV (NV12) */
  uint32_t plane2;		/* to V (I420); 0 for NV12 */
};

/* DRM fourccs, for format */
#define R3D_FOURCC(a, b, c, d) ((uint32_t) (a) | (uint32_t) (b) << 8 | (uint32_t) (c) << 16 | (uint32_t) (d) << 24)
#define R3D_FMT_XBGR8888	R3D_FOURCC ('X', 'B', '2', '4')
#define R3D_FMT_ABGR8888	R3D_FOURCC ('A', 'B', '2', '4')
#define R3D_FMT_XRGB8888	R3D_FOURCC ('X', 'R', '2', '4')
#define R3D_FMT_ARGB8888	R3D_FOURCC ('A', 'R', '2', '4')
#define R3D_FMT_RGB565		R3D_FOURCC ('R', 'G', '1', '6')
#define R3D_FMT_I420		R3D_FOURCC ('Y', 'U', '1', '2')	/* client 0.17: 3 planes, 4:2:0 */
#define R3D_FMT_NV12		R3D_FOURCC ('N', 'V', '1', '2')	/* client 0.17: Y, then UV interleaved, 4:2:0 */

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
#define R3D_LAYOUT_SAND128		10	/* (reserved, client 0.17) NV12 source in the Pi 4 HEVC decoder's 128-byte columns; not offered yet */

#define R3D_PRESENT_VSYNC	1u
#define R3D_PRESENT_SCALE	2u
#define R3D_PRESENT_BILINEAR	4u	/* with SCALE only */
#define R3D_PRESENT_CPU_WROTE	8u	/* 0.17: the CPU (any task, any core) may have written the source since it was last presented */
#define R3D_PRESENT_FENCE	16u	/* 0.17: put a fence for RISC3D_Wait in fence */
#define R3D_PRESENT_IN_FENCE	32u	/* (client 0.16) in_sync is a fence of this GPU, from any context: the copy reads the source only after it has passed (caps bit 7) */
#define R3D_PRESENT_BT709	64u	/* (client 0.17) YUV source: BT.709's matrix (clear: BT.601) */
#define R3D_PRESENT_FULL_RANGE	128u	/* (client 0.17) YUV source: full range (clear: video range, 16-235); only if present_flags has it */
/* Don't set CPU_WROTE on frames the GPU drew: it costs a clean for nothing. */

/* RISC3D_GPUCaps's block (0.17). Only ever added to at the end: a
   driver fills whole words, as far as the caller's buffer goes, and size
   says how far it got. */
struct r3d_gpu_caps
{
  uint32_t size;		/* bytes filled: 44 (client 0.17; 40 before) */
  uint32_t layouts;		/* bit n: present takes R3D_LAYOUT n */
  uint32_t formats;		/* R3D_CAPS_FMT_* */
  uint32_t present_flags;	/* the R3D_PRESENT_* bits it takes */
  uint16_t align_x, align_y;	/* the GPU copies this grid in full; edges off it another way */
  uint32_t src_rows;		/* a linear source's height a multiple of this (1: no rule) */
  uint32_t src_pitch_align;	/* a linear source's bytes a row a multiple of this */
  uint32_t page;		/* RISC3D_Import's page size */
  uint32_t features;		/* R3D_CAPS_* */
  uint32_t max_rects;		/* rectangles a present takes (0: no limit); missing (size < 40): 256 */
  uint32_t convert_layouts;	/* (client 0.17) bit n: RISC3D_Convert can write R3D_LAYOUT n; missing (size < 44): 0 */
};

#define R3D_CAPS_FMT_ABGR8888	1u
#define R3D_CAPS_FMT_XBGR8888	2u
#define R3D_CAPS_FMT_ARGB8888	4u
#define R3D_CAPS_FMT_XRGB8888	8u
#define R3D_CAPS_FMT_RGB565	16u
#define R3D_CAPS_FMT_I420	32u	/* (client 0.17) YUV presents and converts from I420 */
#define R3D_CAPS_FMT_NV12	64u	/* (client 0.17) and from NV12 */

#define R3D_CAPS_VSYNC_QUEUED	1u	/* VSYNC queues the copy for the next blank; its fence passes when it's on the screen */
#define R3D_CAPS_SYNCOBJ	2u	/* in_sync and out_sync work */
#define R3D_CAPS_FENCE_WAIT	4u	/* R3D_PRESENT_FENCE and RISC3D_Wait */
#define R3D_CAPS_IMPORT		8u	/* RISC3D_Import and RISC3D_Release */
#define R3D_CAPS_ESTALE		16u	/* a present after a screen change gives -R3D_ESTALE, once */
#define R3D_CAPS_BUSY		32u	/* a present may give -R3D_EBUSY: keep a CPU path */
#define R3D_CAPS_SCALE_LINEAR	64u	/* R3D_PRESENT_SCALE works from a linear source */
#define R3D_CAPS_IN_FENCE	128u	/* R3D_PRESENT_IN_FENCE; the driver's fences are good from any context on the GPU */
#define R3D_CAPS_CPU_READ	256u	/* RISC3D_CPURead (RISC3D 0.18) */
#define R3D_CAPS_CONVERT	512u	/* (client 0.17) RISC3D_Convert works now (RISC3D 0.19) */
#define R3D_CAPS_2D_GONE	1024u	/* (client 0.17) the core that does YUV is held by another owner (Turbo Graphics): -R3D_ENODEV until it isn't */

/* (client 0.17, for RISC3D 0.19's RISC3D_Convert, driver reason 16) Convert
   a YUV frame in one buffer into RGB in another, scaling it, for a GPU to
   sample (an EGL image). The GPU writes the destination only after
   in_fence has passed (the last job that read it); fence comes back for
   the job that samples it. Sources as for struct r3d_present_yuv; the
   destination in a layout GPUCaps's convert_layouts offers. Linear: base
   and pitch 64-byte aligned; Vivante 4x4 tiled: padded to 4, pitch a
   multiple of 16 pixels (drivers that need less say so in align_x/y and
   src_pitch_align). */
struct r3d_convert
{
  uint32_t size;		/* of this block: 92 */
  uint32_t src_handle;		/* an import */
  uint32_t src_format;		/* R3D_FMT_I420 or R3D_FMT_NV12 */
  uint32_t src_offset;		/* bytes to Y */
  uint32_t src_pitch;		/* Y's bytes a row */
  uint32_t plane1, plane2;	/* as struct r3d_present_yuv */
  uint32_t pitch2;		/* the chroma planes' bytes a row */
  uint32_t src_x, src_y, src_width, src_height;	/* even */
  uint32_t dst_handle;
  uint32_t dst_offset;
  uint32_t dst_pitch;		/* bytes a row */
  uint32_t dst_format;		/* R3D_FMT_XRGB8888 or R3D_FMT_ARGB8888 */
  uint32_t dst_layout;		/* R3D_LAYOUT_*, one of convert_layouts */
  uint32_t dst_width, dst_height;	/* scales to this */
  uint32_t flags;		/* R3D_CONVERT_* */
  uint32_t fence;		/* out, with R3D_CONVERT_FENCE */
  uint32_t in_fence;		/* a GPU-wide fence to wait for first; 0: none */
  uint32_t dst_padded_height;	/* rows, for V3D UIF destinations; 0 otherwise */
};

#define R3D_CONVERT_BT709	64u	/* as the present flags */
#define R3D_CONVERT_FULL_RANGE	128u
#define R3D_CONVERT_FENCE	16u
#define R3D_CONVERT_BILINEAR	4u

#define R3D_RESERVE_NOW		1u	/* claim it before returning */
#define R3D_RESERVE_KEEP_ONLY	2u	/* only raise what's kept when buffers are freed */

#define R3D_IMPORT_UNCACHED	1u	/* the CPU doesn't cache this memory */
#define R3D_IMPORT_NO_CPU_WRITES 2u	/* the CPU never writes it while imported */
#define R3D_IMPORT_NO_CPU_READS	4u	/* the CPU never reads it while imported */

/* The calls. ctx is RISC3D_Open's context. Each returns 0 or minus an
   R3D_E* number: -R3D_ENOTTY if the driver doesn't offer it or RISC3D is
   too old or not there (its "SWI not known"), -R3D_EBADF if ctx isn't a
   RISC3D context (or its driver has gone), -R3D_EIO if the driver gave a
   RISC OS error (0.18; -R3D_ENOTTY before, which hid it), and otherwise
   what the driver gives. */
static inline int
r3d__error (unsigned errnum)
{
  return errnum == 0x823D02 ? -R3D_EBADF : (errnum & 0xFFFFFF) == 0x1E6 ? -R3D_ENOTTY : -R3D_EIO;
}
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
      return r3d__error (*(unsigned *) r0_);				\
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

/* address and size page-aligned; the memory stays where it is until
   r3d_release (or the buffer's GEM_CLOSE) has returned. *handle: in the context's file;
   *gpu_address: the buffer's address on the GPU */
static inline int
r3d_import (unsigned ctx, void *address, uint32_t size, unsigned flags,
	    uint32_t *handle, uint32_t *gpu_address)
{
  R3D__CALL (RISC3D_Import, ctx, (unsigned) address, size, flags,
	     if (handle) *handle = r1_, if (gpu_address) *gpu_address = r2_);
}

/* (0.17) Wait for a present's fence. timeout_cs: 0 polls, -1 waits until
   done (or a GPU reset). 0 done; -R3D_ETIMEDOUT; -R3D_EIO the job was
   lost in a reset (it won't be done: plot that frame another way; the
   buffer is free to release); -R3D_EINTR ended early (Escape, or a wait
   inside another wait's UpCall): ask again. */
static inline int
r3d_wait (unsigned ctx, uint32_t fence, int timeout_cs)
{
  R3D__CALL (RISC3D_Wait, ctx, fence, (unsigned) timeout_cs, 0, (void) 0, (void) 0);
}

/* (0.17) Free a buffer from r3d_import, once the GPU's jobs using it are
   done. */
static inline int
r3d_release (unsigned ctx, uint32_t handle)
{
  R3D__CALL (RISC3D_Release, ctx, handle, 0, 0, (void) 0, (void) 0);
}

/* (0.18) The CPU is about to read size bytes at addr that the GPU wrote,
   and a wait has seen the GPU's job finish: make them visible to the CPU
   (whatever task's mapping or core the GPU's write came through). Call
   it before the CPU plots a frame the GPU drew. -R3D_ENOTTY: RISC3D
   older than 0.18 or a driver without it: keep invalidating another way
   (riscos-mesa's fence wait in the drawing task). */
static inline int
r3d_cpu_read (unsigned ctx, const void *addr, uint32_t size)
{
  R3D__CALL (RISC3D_CPURead, ctx, (unsigned) addr, size, 0, (void) 0, (void) 0);
}

/* (RISC3D 0.19) Convert as struct r3d_convert says. -R3D_ENOTTY from an
   older RISC3D or a driver without it; -R3D_ENODEV while the core is off
   or taken. */
static inline int
r3d_convert (unsigned ctx, struct r3d_convert *c)
{
  R3D__CALL (RISC3D_Convert, ctx, (unsigned) c, 0, 0,
	     if ((c->flags & R3D_CONVERT_FENCE) && r1_) c->fence = r1_, (void) 0);
}

/* (0.17) What the GPU behind ctx can do (ctx 0: the driver a new context
   would get). caps->... is filled as far as size goes; *filled (may be
   0): the bytes the driver filled. -R3D_ENOTTY: a driver or RISC3D
   older than 0.17; use 0.16's rules (probe and see). */
static inline int
r3d_gpu_caps (unsigned ctx, struct r3d_gpu_caps *caps, uint32_t size, uint32_t *filled)
{
  R3D__CALL (RISC3D_GPUCaps, ctx, (unsigned) caps, size, 0,
	     if (filled) *filled = r2_, (void) 0);
}

#endif
