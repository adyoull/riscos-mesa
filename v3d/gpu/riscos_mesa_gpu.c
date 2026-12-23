/*
 * riscos_mesa_gpu.c - the GPU library's one exported name (see
 * v3d/include/riscos_mesa_gpu.h): the frontend (v3d/frontend/v3dm.c) in
 * the shape libOSMesa's RISC3D switch expects.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <stddef.h>
#include <errno.h>

#include "riscos_mesa_gpu.h"
#include "v3dm.h"
#include "calltime.c"     /* V3DM$CallTime */

/* gpu_functions.c (made by the build from the library's gl* entry points) */
extern const struct riscos_mesa_gpu_function riscos_mesa_gpu_functions[];

static const char *device(void)
{
    return v3dm_device_name();
}

static void *create_format(int api, int major, int minor, void *share, int colour_bits)
{
    int a = api == 1 ? V3DM_API_GL : api == 2 ? V3DM_API_GLES1 : V3DM_API_GLES2;
    if (major <= 0) {                   /* the highest the GPU gives */
        major = a == V3DM_API_GLES1 ? 1 : a == V3DM_API_GLES2 ? 2 : 1;
        minor = a == V3DM_API_GLES1 ? 1 : 0;
    }
    return v3dm_create_format(a, major, minor, 1, (v3dm_context *) share, colour_bits == 16 ? 16 : 32);
}

static void *create_shared(int api, int major, int minor, void *share)
{
    return create_format(api, major, minor, share, 32);
}

static void *create(int api, int major, int minor)
{
    return create_shared(api, major, minor, NULL);
}

static void destroy(void *context)
{
    v3dm_destroy((v3dm_context *) context);
}

static int make_current(void *context, int width, int height)
{
    if (width <= 0 || height <= 0)
        width = height = 1;
    return v3dm_make_current((v3dm_context *) context, (unsigned) width, (unsigned) height);
}

static int read_frame(void *context, void *pixels, int row_bytes, int top_first)
{
    return v3dm_read((v3dm_context *) context, pixels, row_bytes, top_first);
}

static int draw_into(void *context, void *pixels, int row_bytes, int width, int height)
{
    if (width <= 0 || height <= 0)
        return 0;
    return v3dm_draw_into((v3dm_context *) context, pixels, row_bytes, (unsigned) width, (unsigned) height);
}

static int finish(void *context)
{
    return v3dm_finish((v3dm_context *) context);
}

static void *image_create(void *pixels, int row_bytes, int width, int height, unsigned fourcc)
{
    if (width <= 0 || height <= 0)
        return NULL;
    return v3dm_image_create(pixels, row_bytes, (unsigned) width, (unsigned) height, fourcc);
}

static void image_destroy(void *image)
{
    v3dm_image_destroy((v3dm_image *) image);
}

/* (Mesa's glapi; these two aren't among the library's static gl entry
   points, so they are found by name, through the current dispatch) */
void *_mesa_glapi_get_proc_address(const char *name);

static void image_target(int renderbuffer, unsigned target, void *image)
{
    static void (*texture)(unsigned, void *), (*storage)(unsigned, void *);
    void (*fn)(unsigned, void *);
    /* (20.3.5-30) each looked up for itself, so a thread can't see one set
       and the other not yet (it would skip the call) */
    if (renderbuffer && !__atomic_load_n(&storage, __ATOMIC_ACQUIRE))
        __atomic_store_n(&storage, (void (*)(unsigned, void *))
                         _mesa_glapi_get_proc_address("glEGLImageTargetRenderbufferStorageOES"), __ATOMIC_RELEASE);
    if (!renderbuffer && !__atomic_load_n(&texture, __ATOMIC_ACQUIRE))
        __atomic_store_n(&texture, (void (*)(unsigned, void *))
                         _mesa_glapi_get_proc_address("glEGLImageTargetTexture2DOES"), __ATOMIC_RELEASE);
    if (renderbuffer && v3dm_image_is_yuv((v3dm_image *) image))
        return;                         /* (20.3.5-32: a YUV image is for textures only) */
    fn = renderbuffer ? __atomic_load_n(&storage, __ATOMIC_ACQUIRE) : __atomic_load_n(&texture, __ATOMIC_ACQUIRE);
    if (fn)
        fn(target, image);
}

static int draw_tiled(void *context, int on, int width, int height)
{
    if (width <= 0 || height <= 0)
        width = height = 1;
    return v3dm_draw_tiled((v3dm_context *) context, on, (unsigned) width, (unsigned) height);
}

static int present(void *context, const int *rects, int n)
{
    return n < 0 ? -EINVAL : v3dm_present((v3dm_context *) context, rects, (unsigned) n);
}

static int present_scaled(void *context, const int *rects, int n, int width, int height)
{
    if (n < 0 || width < 0 || height < 0)
        return -EINVAL;
    return v3dm_present_scaled((v3dm_context *) context, rects, (unsigned) n,
                               (unsigned) width, (unsigned) height);
}

static int calltime_on;

static void end_frame(void *context)
{
    v3dm_end_frame((v3dm_context *) context);
    if (calltime_on)
        calltime_frame();
}

static void end_frame_shown(void *context, int overlap)
{
    v3dm_end_frame_shown((v3dm_context *) context, overlap);
    if (calltime_on)
        calltime_frame();
}

static void swap_end(void *context)
{
    v3dm_swap_end((v3dm_context *) context);
}

static int overlay(void *context, const void *rgba, int width, int height, int stride,
                   unsigned serial, int x, int y)
{
    return v3dm_overlay((v3dm_context *) context, rgba, width, height, stride, serial, x, y);
}

/* glGetError, in riscos_mesa_gpu_functions (tools/gpu-functions.py): a
   buffer the GPU module refused is GL_OUT_OF_MEMORY */
unsigned glGetError(void);
unsigned riscos_mesa_gpu_glGetError(void);
unsigned riscos_mesa_gpu_glGetError(void)
{
    v3dm_report_oom();
    return glGetError();
}

static void *fence_create(void *context)
{
    return v3dm_fence_create((v3dm_context *) context);
}

static int fence_wait(void *fence, unsigned long long timeout_ns)
{
    return v3dm_fence_wait(fence, timeout_ns);
}

static void fence_destroy(void *fence)
{
    v3dm_fence_destroy(fence);
}

static void *presenter_create(void)
{
    return v3dm_presenter_create();
}

static void presenter_destroy(void *presenter)
{
    v3dm_presenter_destroy((v3dm_presenter *) presenter);
}

static int present_pixels(void *presenter, const void *pixels, int row_bytes, int width, int height,
                          unsigned fourcc, const int *rects, int n, int sw, int sh)
{
    if (width < 1 || height < 1 || n < 0 || sw < 0 || sh < 0)
        return -EINVAL;
    return v3dm_present_pixels((v3dm_presenter *) presenter, pixels, row_bytes, (unsigned) width,
                               (unsigned) height, fourcc, rects, (unsigned) n, (unsigned) sw, (unsigned) sh);
}

static int image_damage(void *image, const int *rects, int n)
{
    if (n < 0 || (n && !rects))
        return -EINVAL;
    return v3dm_image_damage((v3dm_image *) image, rects, (unsigned) n);
}

static unsigned fence_number(void *fence)
{
    return v3dm_fence_number(fence);
}

static unsigned yuv_formats(void)
{
    return v3dm_yuv_formats();
}

static void *image_create_yuv(void *base, size_t size, int width, int height, unsigned fourcc,
                              const unsigned *offsets, const unsigned *pitches, unsigned flags)
{
    if (width <= 0 || height <= 0 || !offsets || !pitches)
        return NULL;
    return v3dm_image_create_yuv(base, size, (unsigned) width, (unsigned) height, fourcc, offsets, pitches,
                                 flags);
}

static int present_yuv(void *image, const int *rects, int n, int sw, int sh)
{
    if (!image || n < 0 || (n && !rects) || sw < 0 || sh < 0)
        return -EINVAL;
    return v3dm_present_yuv((v3dm_image *) image, rects, (unsigned) n, (unsigned) sw, (unsigned) sh);
}

static int has_gl_thread(void *context)
{
    return v3dm_has_gl_thread((v3dm_context *) context);
}

static void (*get_proc(const char *name))(void)
{
    return (void (*)(void)) _mesa_glapi_get_proc_address(name);
}

static const struct riscos_mesa_gpu gpu = {
    RISCOS_MESA_GPU_VERSION, device, create, destroy, make_current, read_frame,
    riscos_mesa_gpu_functions, v3dm_error, draw_into, finish, create_shared,
    image_create, image_destroy, image_target, draw_tiled, present, get_proc, create_format,
    present_scaled, end_frame, end_frame_shown, swap_end, overlay,
    fence_create, fence_wait, fence_destroy,
    presenter_create, presenter_destroy, present_pixels, image_damage, fence_number,
    yuv_formats, image_create_yuv, present_yuv, v3dm_present_late,
    v3dm_gl_thread, has_gl_thread,
};

__attribute__((visibility("default")))
const struct riscos_mesa_gpu *riscos_mesa_gpu(void)
{
    /* V3DM$CallTime (calltime.c): the list with the busiest functions
       timed; read once, when libOSMesa first asks */
    static int asked;
    static struct riscos_mesa_gpu timed;
    if (!asked) {
        asked = 1;
        if (getenv("V3DM$CallTime")) {
            const struct riscos_mesa_gpu_function *list = calltime_functions(riscos_mesa_gpu_functions);
            if (list) {
                timed = gpu;
                timed.functions = list;
                calltime_on = 1;
            }
        }
    }
    return calltime_on ? &timed : &gpu;
}
