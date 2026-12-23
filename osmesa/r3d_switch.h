/*
 * osmesa/r3d_switch.h - what the RISC3D switch (osmesa/r3d_switch.c) adds
 * to RISC3D's client API (risc3d/lib/r3d.h) for EGL and OSMesa's routing.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#ifndef R3D_SWITCH_H
#define R3D_SWITCH_H
#include "r3d.h"

/* the gl functions of the RISC3D route in use (in place of the client's
   r3d_gl_functions): the command stream's, or the GPU library's. Ends
   with a null name. */
const struct r3d_gl_function *r3d_functions(void);

/* 1: RISC3D's driver is a DRM device (a GPU module such as V3DRender),
   and the program's own GPU library draws for it; 0: the command stream
   (Linux3D on RISC OS on Linux), or nothing */
int r3d_in_program(void);

/* With the GPU library (r3d_in_program): the current context draws
   straight into this memory (an EGL surface's sprite or screen memory;
   rows row_bytes apart, top first, &BBGGRR words), with no copy: 1, or 0
   (it can't: it draws into its own frame, read back by r3d_swap as
   before). The memory must be 4 KB aligned, whole pages to its end, and
   stay put until r3d_draw_into(NULL, ...) or the context is destroyed.
   r3d_swap(pixels) then only waits for the frame. */
int r3d_draw_into(void *pixels, int row_bytes, int width, int height);
/* 1 if the current context draws straight into pixels */
int r3d_in_place(const void *pixels);

/* 1 if contexts can share objects (the GPU library, version 3): then
   r3d_create_shared makes one sharing share's (api as r3d_create_version's;
   major 0: the highest the GPU gives). NULL: it can't (the command stream
   shares nothing). Each thread has its own current context. */
int r3d_can_share(void);
struct r3d_context *r3d_create_shared(int api, int major, int minor, struct r3d_context *share);

/* With the GPU library (version 4): images over the program's memory
   (EGL_RISCOS_image_memory). r3d_image_create: rows row_bytes apart (a
   multiple of 16), the first GL's bottom row, 4 KB aligned with whole
   pages to its end; fourcc a DRM format (ARGB8888, XRGB8888, ABGR8888,
   XBGR8888). NULL: it can't (r3d_error says why). r3d_image_target:
   glEGLImageTargetTexture2DOES (renderbuffer 0) or
   glEGLImageTargetRenderbufferStorageOES (1) in the current context. */
int r3d_can_image(void);
void *r3d_image_create(void *pixels, int row_bytes, int width, int height, unsigned fourcc);
void r3d_image_destroy(void *image);
/* (version 13) the rectangles the GPU need write when it finishes a frame
   in the image (eglImageDamageRISCOS) */
int r3d_image_damage(void *image, const int *rects, int n);
void r3d_image_target(int renderbuffer, unsigned target, void *image);
/* (version 15) YUV images (EGL_RISCOS_image_memory_yuv): the formats
   the GPU can convert now (bits 1 I420, 2 YV12, 4 NV12; 0 none), and an
   image over a YUV picture (riscos_mesa_gpu.h's image_create_yuv) */
unsigned r3d_yuv_formats(void);
void *r3d_image_create_yuv(void *base, size_t size, int width, int height, unsigned fourcc,
                           const unsigned *offsets, const unsigned *pitches, unsigned flags);
/* (version 16) its picture presented straight onto the screen in n
   rectangles (6 ints each, as r3d_gpu_present's), scaled to sw x sh
   (0: its own size). 0, or -errno (ENOTTY/ENODEV: not offered) */
int r3d_present_yuv(void *image, const int *rects, int n, int sw, int sh);
/* (version 17) presents waited for at the next present (on 1) or before returning */
void r3d_present_late(int on);
/* (version 18) contexts made from now on ask for Mesa's GL thread on an MWC
   worker core, with 2 or 3 colour buffers (0: none), and whether one got it */
void r3d_gl_thread(int buffers);
int r3d_has_gl_thread(struct r3d_context *ctx);

/* With the GPU library (version 5) and V3DRender 0.31: the current
   context draws into a frame of its own in the GPU's tiles (r3d_draw_tiled
   1; 0 or r3d_draw_into: as before), and r3d_gpu_present has the GPU copy it
   into n screen rectangles (6 ints each: dst_x, dst_y, width, height,
   src_x, src_y; screen pixels from the top left), returning once stored.
   n 0: only whether a present would be taken. 0, or -errno: ENOTTY (not
   offered: the command stream, an older library or module), EINVAL (not
   this screen or frame), EBUSY (not just now). r3d_swap still reads the
   frame back. */
int r3d_draw_tiled(int on, int width, int height);
/* As r3d_create_shared (share NULL: none), with a 16-bit (RGB565) or
   32-bit colour buffer; 32 where 16 can't be (the frame reads back as
   R,G,B,A either way) */
struct r3d_context *r3d_create_format(int api, int major, int minor, struct r3d_context *share,
                                      int colour_bits);
int r3d_gpu_present(const int *rects, int n);
/* r3d_gpu_present of the frame scaled by the GPU to width x height first (the
   size it's shown at; the rectangles' source offsets are in that); 0 x 0:
   r3d_gpu_present. ENOTTY: the GPU library is older than version 8 */
int r3d_present_scaled(const int *rects, int n, int width, int height);
/* A picture in the program's memory (fourcc XBGR8888 or XRGB8888, rows
   row_bytes apart, top first) presented by the GPU with no context
   current (GPU library version 12): pixels NULL shows the last one again;
   sw x sh the size it's shown at (0: its own); n 0 only asks. 0, or a
   negative errno: ENOTTY when there's no such present */
int r3d_present_pixels(const void *pixels, int row_bytes, int width, int height, unsigned fourcc,
                       const int *rects, int n, int sw, int sh);
/* the end of the current context's frame (eglSwapBuffers): its depth and
   stencil, undefined after a swap, aren't stored (GPU library version 8;
   nothing otherwise) */
void r3d_end_frame(void);
/* r3d_end_frame for a frame r3d_gpu_present or r3d_present_scaled shows in this swap;
   overlap: the swap may show the frame before while the GPU draws this
   one (GPU library version 9, unless V3DM$Overlap 0; r3d_end_frame otherwise).
   r3d_swap_end after the swap's presents. */
void r3d_end_frame_shown(int overlap);
void r3d_swap_end(void);
/* (GPU library 10) a picture (R,G,B,A bytes, top row first) copied over
   the current GPU context's frame at x, y from its top left, before the
   frame ends: RISC3D's stats panel. 0, or -1 (not the GPU library, or
   one before 10: the caller draws it in memory if the frame is read
   back) */
int r3d_gpu_overlay(const void *rgba, int width, int height, int stride, unsigned serial, int x, int y);
/* (GPU library 6) a GL function of the GPU library's by name, including
   those Mesa 20.3.5 has no slot for (GL_EXT_clear_texture's
   glClearTexImageEXT, GL_EXT_multi_draw_indirect's ...): only for a GPU
   context. NULL: none, or no GPU library */
void (*r3d_gpu_get_proc(const char *name))(void);
/* (GPU library 11) a fence after all the current GPU context (this
   thread's) has drawn, its jobs submitted but not waited for; NULL: none
   (not a GPU context, or an older library). Waited for from any thread:
   1 done, 0 timed out (0 ns: just ask). */
void *r3d_gpu_fence_create(void);
int r3d_gpu_fence_wait(void *fence, unsigned long long timeout_ns);
void r3d_gpu_fence_destroy(void *fence);
unsigned r3d_gpu_fence_number(void *fence);

#endif
