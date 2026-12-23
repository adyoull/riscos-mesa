/*
 * v3dm.h - riscos-mesa's frontend for Mesa's v3d driver on native RISC OS
 * (through RISC3D). PROTOTYPE (v3d branch): the interface may change before
 * it goes behind riscos-mesa's EGL.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#ifndef V3DM_H
#define V3DM_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct v3dm_context v3dm_context;

#define V3DM_API_GL    0          /* OpenGL, compatibility profile */
#define V3DM_API_GLES1 1
#define V3DM_API_GLES2 2          /* OpenGL ES 2.0 and later */

/* Opens the GPU through RISC3D and starts Mesa's driver on it: 1, or 0 (see
   v3dm_error). v3dm_create does it when needed. */
int v3dm_init(void);
void v3dm_shutdown(void);
const char *v3dm_error(void);
/* the DRM driver name of the GPU RISC3D lists, if this build has a Mesa
   driver for it; else NULL */
const char *v3dm_device_name(void);
/* the GPU module's DRM driver name, as text */
const char *v3dm_device(void);
/* the driver's name for the GPU, once started */
const char *v3dm_renderer(void);

/* a context; depth: with a 24-bit depth and 8-bit stencil buffer; share:
   NULL, or a context whose objects it shares (of the same API). Contexts
   may be current in different threads at once. */
v3dm_context *v3dm_create(int api, int major, int minor, int depth, v3dm_context *share);
/* as v3dm_create, its colour buffer 32 bits (RGBA8) or 16 (RGB565) */
v3dm_context *v3dm_create_format(int api, int major, int minor, int depth, v3dm_context *share,
                                 int colour_bits);
/* makes c current, drawing into an off-screen RGBA frame of this size
   (made again if the size changes); NULL: none current */
int v3dm_make_current(v3dm_context *c, unsigned width, unsigned height);
void v3dm_destroy(v3dm_context *c);
/* c (made current at this size) draws straight into the caller's memory
   (rows row_bytes apart, the top first, R,G,B,A bytes): 1, or 0 if it
   can't (an older GPU module, or memory not 4 KB aligned with whole pages
   to the end, or rows not a multiple of 16 bytes) and draws into a buffer
   of its own, read with v3dm_read. The memory must stay put until
   another v3dm_draw_into (NULL: none) or v3dm_destroy. */
int v3dm_draw_into(v3dm_context *c, void *pixels, int row_bytes, unsigned width, unsigned height);
/* c's frame is finished (in the caller's memory, if drawn there). 0, or -1 */
int v3dm_finish(v3dm_context *c);
/* buffers the GPU module refused since last asked: GL_OUT_OF_MEMORY in the
   current context (its next glGetError). The count. */
int v3dm_report_oom(void);
/* on: the context's frames are in the GPU's own tiles (not the caller's
   memory, nor rows), at this size, to be shown with v3dm_present; off: as
   before. 1, or 0 */
int v3dm_draw_tiled(v3dm_context *c, int on, unsigned width, unsigned height);
/* V3DRender 0.31: the current frame copied by the GPU into the screen, into
   n rectangles of 6 ints (dst_x, dst_y, width, height, src_x, src_y: screen
   pixels from the top left, and the source's offset), returning once it is
   stored. n 0: whether it would be taken. 0, or -errno (ENOTTY: not
   offered; EINVAL: not this screen or frame; EBUSY: not just now) */
int v3dm_present(v3dm_context *c, const int *rects, unsigned n);
/* v3dm_present of the frame scaled by the GPU to width x height (the size
   it's shown at; rectangles' source offsets in that), when that isn't the
   frame's own size (0: as it is) */
/* the end of c's frame (eglSwapBuffers): its depth/stencil are dropped,
   not stored (undefined after a swap) */
void v3dm_end_frame(v3dm_context *c);
/* v3dm_end_frame for a frame shown by v3dm_present in this swap; overlap:
   the swap may show the frame before while the GPU draws this one
   (V3DM$Overlap). Then v3dm_swap_end after the swap's presents. */
void v3dm_end_frame_shown(v3dm_context *c, int overlap);
void v3dm_swap_end(v3dm_context *c);
/* A picture (R,G,B,A bytes, top row first) copied over the current frame
   at x, y from its top left (RISC3D's stats panel), before the frame
   ends; kept on the GPU, updated when serial changes. 0, or -1 */
int v3dm_overlay(v3dm_context *c, const void *rgba, int width, int height, int stride,
                 unsigned serial, int x, int y);
/* (20.3.5-27) A fence after all c has drawn (c current in this thread):
   its jobs are submitted, nothing waited for. NULL if none could be made.
   Waited for from any thread: 1 done, 0 timed out (timeout_ns 0: just
   ask). EGL's fences on GPU contexts, which were a glFinish each. */
void *v3dm_fence_create(v3dm_context *c);
int v3dm_fence_wait(void *fence, unsigned long long timeout_ns);
void v3dm_fence_destroy(void *fence);
/* A picture in the program's memory (an EGL_KHR_lock_surface window
   surface's) presented by the GPU, with no GL context: fourcc XBGR8888
   (bytes R,G,B,X) or XRGB8888 (B,G,R,X); pixels NULL: the last one again
   (a redraw); sw x sh the size it's shown at (0: its own); n 0: only
   whether a present would be taken. 0 or -errno (ENOTTY: not offered) */
typedef struct v3dm_presenter v3dm_presenter;
v3dm_presenter *v3dm_presenter_create(void);
void v3dm_presenter_destroy(v3dm_presenter *pr);
int v3dm_present_pixels(v3dm_presenter *pr, const void *pixels, int row_bytes,
                        unsigned width, unsigned height, unsigned fourcc,
                        const int *rects, unsigned n, unsigned sw, unsigned sh);
/* (etnaviv) images over the program's memory made right for it to read */
void v3dm_images_for_cpu(void);
int v3dm_present_scaled(v3dm_context *c, const int *rects, unsigned n,
                        unsigned width, unsigned height);
/* c's frame (c current), finished, as R,G,B,A bytes: rows row_bytes
   apart, the top row first or (top_first 0) last. 0, or -1 */
int v3dm_read(v3dm_context *c, void *pixels, int row_bytes, int top_first);
/* An image over the caller's memory (EGL_RISCOS_image_memory), for
   glEGLImageTargetRenderbufferStorageOES and glEGLImageTargetTexture2DOES
   in any context: rows row_bytes apart (a multiple of 16), row 0 GL's
   bottom one, the memory 4 KB aligned and whole pages to its end; fourcc
   DRM_FORMAT_ARGB8888 (B,G,R,A bytes), XRGB8888, ABGR8888 (R,G,B,A) or
   XBGR8888. NULL: see v3dm_error. The memory must stay put while the
   image, or a renderbuffer or texture made from it, is left. */
typedef struct v3dm_image v3dm_image;
v3dm_image *v3dm_image_create(void *pixels, int row_bytes, unsigned width, unsigned height, unsigned fourcc);
/* (20.3.5-32) YUV images (EGL_RISCOS_image_memory_yuv): the picture's
   planes at offsets[0..2] in the memory at base (size bytes, 0: as far as
   the planes go), rows pitches[0..2] apart (plane 2 for I420 and YV12
   only); an RGB copy of the GPU's, made again from the memory each time
   the image is bound to a texture. NULL: see v3dm_error */
#define V3DM_YUV_I420       1u      /* v3dm_yuv_formats: DRM_FORMAT_YUV420 */
#define V3DM_YUV_YV12       2u      /* DRM_FORMAT_YVU420 */
#define V3DM_YUV_NV12       4u      /* DRM_FORMAT_NV12 */
#define V3DM_YUV_BT709      1u      /* flags: BT.709 (else BT.601) */
#define V3DM_YUV_FULL_RANGE 2u      /* flags: 0-255 (else 16-235) */
v3dm_image *v3dm_image_create_yuv(void *base, size_t size, unsigned width, unsigned height, unsigned fourcc,
                                  const unsigned *offsets, const unsigned *pitches, unsigned flags);
unsigned v3dm_yuv_formats(void);
int v3dm_image_is_yuv(v3dm_image *m);
int v3dm_present_yuv(v3dm_image *m, const int *rects, unsigned n, unsigned sw, unsigned sh);
void v3dm_present_late(int on);
void v3dm_gl_thread(int buffers);
int v3dm_has_gl_thread(v3dm_context *c);
void v3dm_image_destroy(v3dm_image *m);
int v3dm_image_damage(v3dm_image *m, const int *rects, unsigned n);
unsigned v3dm_fence_number(void *fence);

/* the formats of c's frame, as text */
const char *v3dm_formats(v3dm_context *c);

#ifdef __cplusplus
}
#endif
#endif
