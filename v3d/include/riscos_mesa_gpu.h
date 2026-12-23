/*
 * riscos_mesa_gpu.h - the GPU library (Mesa 26.x with its GPU drivers,
 * v3d/gpu) as riscos-mesa's libOSMesa sees it.
 *
 * On native RISC OS the GPU's driver module (V3DRender on the Pi 4)
 * registers with RISC3D as a DRM device, which takes no command stream:
 * the program runs Mesa's driver for it itself. This library is that
 * Mesa, with every symbol hidden but riscos_mesa_gpu(), so that it lives
 * beside Mesa 20.3.5 (the software renderer) in one program. libOSMesa's
 * RISC3D switch (osmesa/r3d_switch.c) gives its contexts to EGL and to
 * OSMesa's routing in the shape of RISC3D's client, as RISC3D's own
 * client does on RISC OS on Linux. Nothing else uses this header.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#ifndef RISCOS_MESA_GPU_H
#define RISCOS_MESA_GPU_H
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RISCOS_MESA_GPU_VERSION 18

/* a gl function by its GL name, as RISC3D's client lists its own */
struct riscos_mesa_gpu_function { const char *name; void (*fn)(void); };

struct riscos_mesa_gpu {
    int version;                        /* RISCOS_MESA_GPU_VERSION */
    /* the DRM driver name of the GPU RISC3D lists ("v3d") if this library
       has a Mesa driver for it, else NULL */
    const char *(*device)(void);
    /* a context: api as RISC3D's (R3D_API_GLES2 0, R3D_API_GL 1,
       R3D_API_GLES1 2); major 0: the highest the GPU gives (OpenGL:
       compatibility profile). NULL: see error() */
    void *(*create)(int api, int major, int minor);
    void (*destroy)(void *context);
    /* drawing into an off-screen frame of this size (made again when the
       size changes); context NULL: none current. 1, or 0 */
    int (*make_current)(void *context, int width, int height);
    /* the current frame, finished, as R,G,B,A bytes (&BBGGRR words),
       rows row_bytes apart, the top row first or (top_first 0) last.
       0, or -1 */
    int (*read)(void *context, void *pixels, int row_bytes, int top_first);
    /* the gl entry points, ending with a NULL name: they draw with the
       current context */
    const struct riscos_mesa_gpu_function *functions;
    const char *(*error)(void);
    /* (version 2) the context, made current at this size, draws straight
       into the caller's memory (R,G,B,A bytes, rows row_bytes apart, the
       top first; 4 KB aligned with whole pages to its end, rows a
       multiple of 16 bytes): 1, or 0 if it can't and draws into its own
       frame as before. pixels NULL: its own frame. The memory must stay
       put until then, or until destroy. */
    int (*draw_into)(void *context, void *pixels, int row_bytes, int width, int height);
    /* (version 2) the frame is finished. 0, or -1 */
    int (*finish)(void *context);
    /* (version 3) create, sharing share's objects (textures, buffers,
       renderbuffers, framebuffers, programs...): the same api. Contexts
       may be current in different threads at once: each thread's current
       context is its own (Mesa's glapi keeps one per thread once a second
       thread makes one current). NULL: see error() */
    void *(*create_shared)(int api, int major, int minor, void *share);
    /* (version 4) an image over the caller's memory (EGL_RISCOS_image_memory):
       rows row_bytes apart (a multiple of 16), the first GL's bottom row,
       4 KB aligned with whole pages to its end; fourcc a DRM format
       (ARGB8888: B,G,R,A bytes; XRGB8888; ABGR8888: R,G,B,A; XBGR8888).
       It can be used in any of the library's contexts. NULL: see error() */
    void *(*image_create)(void *pixels, int row_bytes, int width, int height, unsigned fourcc);
    void (*image_destroy)(void *image);
    /* (version 4) glEGLImageTargetTexture2DOES (renderbuffer 0) or
       glEGLImageTargetRenderbufferStorageOES (1) with such an image, in the
       current context */
    void (*image_target)(int renderbuffer, unsigned target, void *image);
    /* (version 5) on: the context, made current at this size, draws into
       a frame of its own in the GPU's tiles, to be shown with present
       (read still reads it); off: its own frame in rows, as before.
       1, or 0 */
    int (*draw_tiled)(void *context, int on, int width, int height);
    /* (version 5, V3DRender 0.31) the context's current frame copied by
       the GPU into the screen, into n rectangles of 6 ints (dst_x, dst_y,
       width, height, src_x, src_y: screen pixels from the screen's top
       left, and the offset in the frame, top row first), returning once
       it is stored. n 0: only whether it would be taken. 0, or -errno:
       ENOTTY not offered, EINVAL not this screen or frame, EBUSY not just
       now (plot it this time) */
    int (*present)(void *context, const int *rects, int n);
    /* (version 6) any gl entry point by its GL name, as Mesa's own
       GetProcAddress gives it, including the extension functions that
       aren't in functions (glActiveStencilFaceEXT, say); NULL if Mesa 26
       doesn't know the name. libOSMesa fills its list from this. */
    void (*(*get_proc)(const char *name))(void);
    /* (version 7) create_shared (share NULL: none) with a colour buffer of
       32 bits (RGBA8) or 16 (RGB565: EGL's 5:6:5 configs). read still
       gives R,G,B,A bytes. NULL: see error() */
    void *(*create_format)(int api, int major, int minor, void *share, int colour_bits);
    /* (version 8) present, of the frame scaled by the GPU to width x
       height first (the size it's shown at: the rectangles' source
       offsets are in that), when that isn't the frame's own size; 0 x 0:
       as present. Nearest when both are whole multiples, else bilinear */
    int (*present_scaled)(void *context, const int *rects, int n, int width, int height);
    /* (version 8) the end of the context's frame (eglSwapBuffers, before
       it's shown or read): its depth and stencil, undefined after a swap,
       aren't stored, and its jobs are submitted (drawn while the swap
       waits for the vsync) */
    void (*end_frame)(void *context);
    /* (version 9) end_frame for a frame that present (or present_scaled)
       shows in this swap. overlap 1: the caller allows the swap to show
       the frame before this one while the GPU draws this one (the whole
       frame shown, nothing reading the back buffer's old contents); the
       library does so unless V3DM$Overlap is 0. Then swap_end once the
       swap's presents are done. */
    void (*end_frame_shown)(void *context, int overlap);
    void (*swap_end)(void *context);
    /* (version 10) a picture (R,G,B,A bytes, top row first, rows stride
       bytes apart) copied over the context's current frame with its top
       left at x, y (frame pixels from the top left), clipped to the
       frame, before end_frame/end_frame_shown: RISC3D's stats panel. The
       library keeps it on the GPU and updates it when serial changes.
       0, or -1 */
    int (*overlay)(void *context, const void *rgba, int width, int height, int stride,
                   unsigned serial, int x, int y);
    /* (version 11) a fence after everything the context (current in this
       thread) has drawn so far: its jobs are submitted, nothing is waited
       for. NULL: none (then wait as before, with glFinish) */
    void *(*fence_create)(void *context);
    /* (version 11) 1 once the fence's work is done, 0 if timeout_ns (0:
       just ask) passed first. Any thread, any context or none. */
    int (*fence_wait)(void *fence, unsigned long long timeout_ns);
    void (*fence_destroy)(void *fence);
    /* (version 12) a picture in the program's memory (fourcc XBGR8888:
       bytes R,G,B,X; or XRGB8888) presented by the GPU, with no GL
       context: presenter_create (NULL: no present on this GPU), then
       present_pixels into rects (6 ints each, as present's), shown at
       sw x sh (0: its own size); pixels NULL: the last picture again;
       n 0: only whether it would be taken. 0 or a negative errno
       (ENOTTY: not offered) */
    void *(*presenter_create)(void);
    void (*presenter_destroy)(void *presenter);
    int (*present_pixels)(void *presenter, const void *pixels, int row_bytes, int width, int height,
                          unsigned fourcc, const int *rects, int n, int sw, int sh);
    /* (version 13) from now on, the GPU need only write these rectangles
       of an image_create image's memory when it finishes drawing into it
       (n rectangles of 4 ints: x, y, width, height, in the image's pixels,
       y the memory's row, i.e. GL's y); the rest of the memory may keep
       its old contents. n 0: the whole image again. Until the next call.
       Called in the thread that draws into the image, between frames.
       0, or -errno (EINVAL: not an image) */
    int (*image_damage)(void *image, const int *rects, int n);
    /* (version 14) fence_create's fence as the GPU module's own number,
       to be given to RISC3D (RISC3D_Wait, a present's IN_FENCE) by this
       or another task: EtnaRender's etnaviv fence; V3DRender's queue << 29
       | job (its published fences, 0.59 on). 0: none to give (the
       work is done, or this GPU's fences have no such number yet). Never
       waits. */
    unsigned (*fence_number)(void *fence);
    /* (version 15) the YUV formats images can be made of now: bits 1
       I420 (DRM_FORMAT_YUV420), 2 YV12 (YVU420), 4 NV12; 0 none (this
       GPU, or its module's setting, has no way to convert them). Asks
       the GPU module each time. */
    unsigned (*yuv_formats)(void);
    /* (version 15) an image over a YUV picture in the caller's memory
       (EGL_RISCOS_image_memory_yuv): the planes at offsets[0..2] from
       base (4 KB aligned; size bytes, 0: as far as the planes go), rows
       pitches[0..2] apart, flags 1 BT.709 (else BT.601), 2 full range
       (else video). For textures (image_target): an RGB copy, made again
       from the memory by the GPU at each bind. image_destroy lets it go.
       NULL: see error() */
    void *(*image_create_yuv)(void *base, size_t size, int width, int height, unsigned fourcc,
                              const unsigned *offsets, const unsigned *pitches, unsigned flags);
    /* (version 16) an image_create_yuv image's picture presented straight
       onto the screen (eglPresentImageRISCOS), scaled to sw x sh (0: its
       own size), in n rectangles of 6 ints (dst x, y, width, height on
       the screen; src x, y in the scaled picture), done when it returns.
       0, or -errno (ENOTTY/ENODEV: not offered here or now) */
    int (*present_yuv)(void *image, const int *rects, int n, int sw, int sh);
    /* (version 17) on 1: from now on the presents (present, present_scaled,
       present_yuv) return once queued, each waited for at the next present
       instead (i.MX6; elsewhere nothing changes). A present_yuv image's
       memory may then be read until the next present returns. 0: waited
       for before returning (the default) */
    void (*present_late)(int on);
    /* (version 18) the contexts made from now on ask for Mesa's GL thread
       (EGL_CONTEXT_GL_THREAD_RISCOS): 0 none; 2 or 3 one, on a Multicore
       (MWC) worker core, with that many colour buffers (a swap shows a
       frame one or two behind). Without the MWC module, or a UnixLib that
       knows it, no thread is started. has_gl_thread: whether a context
       got one */
    void (*gl_thread)(int buffers);
    int (*has_gl_thread)(void *context);
};

/* the library's one exported name */
const struct riscos_mesa_gpu *riscos_mesa_gpu(void);

#ifdef __cplusplus
}
#endif
#endif
