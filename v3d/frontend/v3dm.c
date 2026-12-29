/*
 * v3dm.c - riscos-mesa's frontend for Mesa's GPU drivers on native RISC
 * OS: a context and an off-screen framebuffer of a given size, as OSMesa
 * gives, but drawn by the GPU. The GPU's RISC OS driver module (V3DRender
 * on the Raspberry Pi 4) is found through RISC3D, and Mesa's driver for it
 * is chosen by the DRM driver name the module registered with RISC3D
 * (v3d for V3DRender, vc4 for VC4Render, etnaviv for EtnaRender).
 *
 * PROTOTYPE (v3d branch). It follows the frontends Mesa carries for
 * systems without DRI (gallium/frontends/hgl, and the OSMesa frontend
 * Mesa removed in 25.1): one pipe screen on the module's file, a
 * pipe_frontend_screen, and for each context a
 * pipe_frontend_drawable whose colour and depth buffers are resources
 * of the GPU. The program reads the frame back with glReadPixels (or
 * v3dm_read), as with OSMesa.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "frontend/api.h"
#include "state_tracker/st_context.h"
#include "util/u_atomic.h"
#include "util/box.h"
#include "util/format/u_format.h"
#include "util/u_inlines.h"
#include "util/u_memory.h"
#include "util/simple_mtx.h"
#include "util/hash_table.h"
#include "util/xmlconfig.h"
#include "util/driconf.h"
#include "v3d/v3d_screen.h"
#include "broadcom/common/v3d_limits.h"
#include "v3d/v3d_resource.h"
#include "v3d/v3d_bufmgr.h"
#include "v3d/v3d_context.h"

#include <errno.h>
#include "xf86drm.h"
#include "drm-uapi/v3d_drm.h"
#include "drm-uapi/vc4_drm.h"
#include "drm-uapi/drm_fourcc.h"
#include "frontend/winsys_handle.h"
#include "main/errors.h"
#include "main/context.h"
#include "main/glthread.h"
#include "util/u_queue.h"
#include "state_tracker/st_cb_bitmap.h"
#include "drm_riscos.h"
#include "v3dm.h"
#include "v3dm_etna.h"
#include "drm-uapi/etnaviv_drm.h"   /* (GEM_USERPTR: images over the program's memory) */

struct v3dm_buffer {
    struct pipe_frontend_drawable base;
    struct st_visual visual;
    unsigned width, height;
    struct pipe_resource *textures[ST_ATTACHMENT_COUNT];
    enum st_attachment_type main;       /* the colour buffer drawn into */
    void *requested;                    /* the caller's memory asked for (v3dm_draw_into) */
    void *target;                       /* the caller's memory it is, or NULL */
    int target_row_bytes;
    int tiled;                          /* in the GPU's tiles, for v3dm_present */
    /* Overlapped frames (v3dm_end_frame_shown, V3DM$Overlap): two colour
       buffers in turn. The swap shows the frame before (show) while the
       GPU draws the one just finished (other, once rotated), and the
       program draws the next into textures[main]. */
    struct pipe_resource *other;        /* the other colour buffer */
    struct pipe_resource *third;        /* V3DM$GLFrames 3: a third */
    struct pipe_resource *show;         /* shown by this swap's present (until v3dm_swap_end) */
    int rotated;                        /* other holds the newest finished frame */
};

struct v3dm_context {
    struct st_context *st;
    struct v3dm_buffer *fb;
    struct st_visual visual;
    void *target;                       /* v3dm_draw_into's memory, or NULL */
    int target_row_bytes;
    int tiled;                          /* v3dm_draw_tiled: frames in tiles, shown by v3dm_present */
    /* frames used lately, kept for coming back to: EGL's screen banks
       take turns, each drawn into where it is */
#define V3DM_SPARE_FBS 3
    struct v3dm_buffer *spare[V3DM_SPARE_FBS];
    /* v3dm_present_scaled: the frame scaled by the GPU to the size it's
       shown at, in tiles, presented instead of the frame (NULL: none yet) */
    struct pipe_resource *scaled;
    /* etnaviv: a context of its own for the present's copy (etna_present),
       so the newest frame's jobs, queued in c's, needn't go first */
    struct pipe_context *etna_pipe;
    int unflushed;                      /* the newest frame's jobs not submitted yet (overlapped) */
    /* v3dm_overlay: the picture copied over frames (RISC3D's stats
       panel), and the serial it was last updated for */
    struct pipe_resource *overlay;
    unsigned overlay_serial;
    unsigned long gl_thread;            /* V3DM$GLThread: its thread, its waits polled; 0: none */
    /* V3DM$GLThread's swaps (gs_*): the frame's end runs on the GL thread
       (gs_end_frame) and the swap presents the frame before it */
    int gl_frames;                      /* its swaps' colour buffers: 2, or 3 (V3DM$GLFrames, v3dm_gl_thread) */
    int gs_started;                     /* a frame has ended that way */
    int gs_async;                       /* this swap's frame did */
    struct util_queue_fence gs_ended;   /* the last gs_end_frame has run */
    struct util_queue_fence *gs_job;    /* the job it was given to the GL thread as; NULL: none */
    struct pipe_resource *gs_ready;     /* the frame it ended (set on the GL thread) */
    struct pipe_resource *gs_show;      /* the frame this swap shows */
    struct pipe_resource *gs_q[2];      /* V3DM$GLFrames 3: frames ended, not yet shown, oldest first */
    int gs_nq;
};

/* Mesa's driver for RISC3D's GPU module (the table in v3dm_init). v3d has
   V3DRender's own requests (present, imported memory, the GPU's tiles
   shown); etnaviv has EtnaRender's present and imported memory
   (GEM_USERPTR); vc4 draws into a buffer that is read back */
enum { KIND_V3D, KIND_VC4, KIND_ETNAVIV, KIND_PANFROST };

static struct {
    int fd;
    struct pipe_screen *screen;
    struct pipe_frontend_screen *fscreen;
    driOptionCache options, options_info;
    int options_cache;          /* (panfrost) options filled in: freed with driDestroyOptionCache */
    int tiled;                  /* V3DM$Tiled: colour buffers in tiles */
    int no_cached;              /* V3DM$Uncached, or a module before V3DRender 0.11 */
    int no_import;              /* V3DM$NoImport */
    int no_uncached;            /* a module before V3DRender 0.13 (no DRM_RISCOS_IMPORT_UNCACHED) */
    int trace;                  /* V3DM$Trace: frames made, chosen and finished, on stderr */
    int keep_depth;             /* V3DM$KeepDepth: v3dm_end_frame keeps depth/stencil (to compare) */
    int late_flush;             /* V3DM$LateFlush: v3dm_end_frame doesn't submit the frame (to compare) */
    /* etnaviv's present switches, read once at init (20.3.5-30: not a
       getenv, an OS_ReadVarVal, at every present) */
    int etna_no_present;        /* V3DM$NoEtnaPresent */
    int etna_one_context;       /* V3DM$EtnaOneContext */
    int etna_in_step_off;       /* V3DM$EtnaInStep 0 */
    char etna_layout;           /* V3DM$EtnaInStepLayout: 0 (unset), 't' (tiled), '0' (Mesa's choice) */
    int present_wait;           /* V3DM$PresentWait */
    int present_late;           /* (20.3.5-32) v3dm_present_late: a present isn't waited for until the next */
    uint32_t present_pending;   /* the last present not waited for (0: none) */
    int overlap;                /* v3dm_end_frame_shown may overlap frames (V3DM$Overlap 0: not) */
    int gl_swap;                /* with V3DM$GLThread, swaps don't wait for the GL thread (V3DM$GLSwap 0: they do) */
    int gl_spin_ms;             /* ...and wait for the frame before in user mode, up to this (V3DM$GLSpin, 0: off) */
    int gl_frames;              /* ...and show a frame 1 (2) or 2 (3) behind (V3DM$GLFrames; 0: not set) */
    int present_compute;        /* V3DM$PresentCompute 1: 1:1 presents as a "scaled" one, on the compute engine */
    int keep_colour;            /* V3DM$KeepColour: an overlapped frame's colour buffer is loaded as before */
    uint32_t present_sync;      /* syncobj v3dm_present waits on (0: not made yet) */
    int kind;                   /* KIND_V3D, KIND_VC4, KIND_ETNAVIV or KIND_PANFROST: Mesa's driver for the module */
    char error[160];
} dev;

/* (20.3.5-32) panfrost's driconf options (Mesa's driinfo_panfrost.h) */
static const driOptionDescription panfrost_driconf[] = {
#include "panfrost/driinfo_panfrost.h"
};

static void v3dm_options_free(void)
{
    if (dev.options_cache)
        driDestroyOptionCache(&dev.options);
    dev.options_cache = 0;
    driDestroyOptionInfo(&dev.options_info);
}

static uint32_t fb_ids;

const char *v3dm_error(void)
{
    return dev.error;
}

/* ---- the framebuffer ---- */

/* ---- the colour buffer drawn into ----
   With V3DRender 0.11 the GPU draws, in rows, either straight into memory
   the caller has (DRM_IOCTL_RISCOS_IMPORT_MEMORY: an EGL surface's sprite
   or screen memory; no copy at all), or into a BO the CPU sees cached
   (DRM_RISCOS_BO_CPU_CACHED: read back at cached speed). The module
   cleans and invalidates the CPU's caches around the jobs. Older
   modules: an ordinary (uncached) buffer, as before. */

static struct pipe_resource *from_handle(const struct pipe_resource *t, uint32_t handle,
                                         unsigned stride)
{
    struct winsys_handle wh;
    memset(&wh, 0, sizeof wh);
    wh.type = WINSYS_HANDLE_TYPE_KMS;
    wh.handle = handle;
    wh.stride = stride;
    wh.modifier = DRM_FORMAT_MOD_LINEAR;
    wh.format = t->format;
    return dev.screen->resource_from_handle(dev.screen, t, &wh, PIPE_HANDLE_USAGE_FRAMEBUFFER_WRITE);
}

/* (20.3.5-32) RISC3D 0.17's caps and Wait for the presents (below) */
static void present_grid(unsigned *gx, unsigned *gy);
static unsigned present_max_rects(void);
static int present_fence_wait(uint32_t fence);
static int present_pending_wait(void);
static int present_done(uint32_t fence);

static void close_handle(uint32_t handle)
{
    struct drm_gem_close cl;
    memset(&cl, 0, sizeof cl);
    cl.handle = handle;
    drmIoctl(dev.fd, DRM_IOCTL_GEM_CLOSE, &cl);
}

/* DRM_IOCTL_RISCOS_IMPORT_MEMORY of im's memory; memory the CPU doesn't
   cache (screen memory) marked so (V3DRender 0.13: no cache cleaning and
   invalidating around jobs), or not on an older module */
static uintptr_t missing_page;         /* import_memory refused: the page with none behind it */

static int import_memory(struct drm_riscos_import_memory *im)
{
    im->flags = 0;
    missing_page = 0;
    if (!drm_riscos_memory_present((void *) (uintptr_t) im->address, im->size, &missing_page)) {
        if (dev.trace)
            fprintf(stderr, "v3dm: not mapped: %08x has no page behind it\n", (unsigned) missing_page);
        errno = EFAULT;
        return -1;
    }
    if (!dev.no_uncached && drm_riscos_cpu_uncached((void *) (uintptr_t) im->address, im->size)) {
        im->flags = DRM_RISCOS_IMPORT_UNCACHED;
        if (drmIoctl(dev.fd, DRM_IOCTL_RISCOS_IMPORT_MEMORY, im) == 0)
            return 0;
        if (errno != EINVAL)
            return -1;
        dev.no_uncached = 1;            /* before V3DRender 0.13 */
        im->flags = 0;
    }
    return drmIoctl(dev.fd, DRM_IOCTL_RISCOS_IMPORT_MEMORY, im);
}

/* etnaviv (from 20.3.5-29test22): the program's memory given to the GPU
   with GEM_USERPTR (EtnaRender 0.15), as Linux's etnaviv offers for the
   same, as a linear resource: the pixel engine draws into a tiled buffer
   of Mesa's own and resolves it into the memory when the frame is
   flushed. The memory is cached by the processor: see v3dm_etna_sync.
   NULL (dev.error says why) if it couldn't be. */
static struct pipe_resource *etna_userptr_resource(const struct pipe_resource *t, void *pixels, int row_bytes,
                                                   size_t size)
{
    struct drm_etnaviv_gem_userptr up;
    struct pipe_resource *r;
    uintptr_t missing = 0;
    if (!drm_riscos_memory_present(pixels, size, &missing)) {
        snprintf(dev.error, sizeof dev.error, "the memory at %08x has no page behind it", (unsigned) missing);
        return NULL;
    }
    memset(&up, 0, sizeof up);
    up.user_ptr = (uintptr_t) pixels;
    up.user_size = size;
    up.flags = ETNA_USERPTR_READ | ETNA_USERPTR_WRITE;
    if (drmIoctl(dev.fd, DRM_IOCTL_ETNAVIV_GEM_USERPTR, &up)) {
        snprintf(dev.error, sizeof dev.error, "EtnaRender wouldn't map the memory (%d; GEM_USERPTR is in 0.15 or later)",
                 errno);
        return NULL;
    }
    if (v3dm_etna_import(dev.screen, up.handle, (uint32_t) size)) {
        /* (20.3.5-30: not closed again here: etna_bo_from_handle_riscos
           fails only for want of memory, having closed it) */
        snprintf(dev.error, sizeof dev.error, "Mesa's etnaviv refused the mapped memory");
        return NULL;
    }
    r = from_handle(t, up.handle, (unsigned) row_bytes);
    v3dm_etna_import_done();            /* (the resource holds it now, or it's closed) */
    if (!r)
        snprintf(dev.error, sizeof dev.error, "Mesa's etnaviv refused the mapped memory as a %ux%u buffer",
                 t->width0, t->height0);
    return r;
}

static struct pipe_resource *colour_resource(struct v3dm_buffer *b, const struct pipe_resource *t)
{
    struct pipe_resource *r;
    unsigned stride = t->width0 * util_format_get_blocksize(t->format);
    if (b->tiled)
        return dev.screen->resource_create(dev.screen, t);     /* the GPU's own, in tiles */
    if (!dev.tiled && b->target && dev.kind == KIND_V3D) {
        /* the caller's memory: whole 4 KB pages (the caller pads it), rows
           a multiple of 16 bytes */
        struct drm_riscos_import_memory im;
        memset(&im, 0, sizeof im);
        im.address = (uintptr_t) b->target;
        im.size = (b->target_row_bytes * t->height0 + 4095) & ~4095u;
        if (!dev.no_import && !((uintptr_t) b->target & 4095) && !(b->target_row_bytes & 15) &&
            import_memory(&im) == 0) {
            r = from_handle(t, im.handle, b->target_row_bytes);
            if (r)
                return r;
            close_handle(im.handle);
        }
        b->target = NULL;               /* drawn into a buffer of its own, and copied */
    }
    if (dev.kind != KIND_V3D)
        b->target = NULL;               /* (no imported memory: read back) */
    if (!dev.no_cached && dev.kind == KIND_V3D) {
        struct drm_v3d_create_bo cb;
        memset(&cb, 0, sizeof cb);
        cb.size = (stride * t->height0 + 4095) & ~4095u;
        cb.flags = DRM_RISCOS_BO_CPU_CACHED;
        if (drmIoctl(dev.fd, DRM_IOCTL_V3D_CREATE_BO, &cb) == 0) {
            r = from_handle(t, cb.handle, stride);
            if (r)
                return r;
            close_handle(cb.handle);
        } else if (errno == EINVAL) {
            dev.no_cached = 1;          /* before V3DRender 0.11 */
        }
    } else if (!dev.no_cached && dev.kind == KIND_VC4) {
        /* VC4Render 0.04: the same flag on vc4's CREATE_BO. The rows are
           vc4's raster stride, which the hardware takes from the width (a
           whole micro-tile: 4 pixels at 32 bpp, 8 at 16 bpp), not from the
           stride we pass; Mesa's own linear slices are the same */
        struct drm_vc4_create_bo cb;
        unsigned cpp = util_format_get_blocksize(t->format);
        unsigned utile_w = cpp <= 2 ? 8 : cpp == 4 ? 4 : 2;
        unsigned vstride = ((t->width0 + utile_w - 1) & ~(utile_w - 1)) * cpp;
        memset(&cb, 0, sizeof cb);
        cb.size = (vstride * t->height0 + 4095) & ~4095u;
        cb.flags = DRM_RISCOS_BO_CPU_CACHED;
        if (drmIoctl(dev.fd, DRM_IOCTL_VC4_CREATE_BO, &cb) == 0) {
            r = from_handle(t, cb.handle, vstride);
            if (r)
                return r;
            close_handle(cb.handle);
        } else if (errno == EINVAL) {
            dev.no_cached = 1;          /* before VC4Render 0.04 */
        }
    }
    return dev.screen->resource_create(dev.screen, t);
}

/* b->textures[a], made: 1, or 0 if the visual has no such buffer (or it
   couldn't be made: textures[a] stays NULL) */
static int fb_make(struct v3dm_buffer *b, enum st_attachment_type a)
{
    struct pipe_resource t;
    memset(&t, 0, sizeof t);
    t.target = PIPE_TEXTURE_2D;
    t.width0 = b->width;
    t.height0 = b->height;
    t.depth0 = 1;
    t.array_size = 1;
    if (a == ST_ATTACHMENT_DEPTH_STENCIL) {
        t.format = b->visual.depth_stencil_format;
        t.bind = PIPE_BIND_DEPTH_STENCIL;
    } else {
        t.format = b->visual.color_format;
        t.bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW;
        /* in rows (raster), not the GPU's tiles: the frame is read back as
           one sequential copy (or not at all), with no detiling by the CPU
           (V3DM$Tiled: tiles, to compare) */
        if (!dev.tiled && !(a == b->main && b->tiled))
            t.bind |= PIPE_BIND_LINEAR;
        /* (20.3.5-39) panfrost: read back at the CPU cache's speed (PanRender
           0.04's WB_MMAP; V3DM$Uncached: as before). Mesa makes the buffer
           and syncs it round each map: pan_bo.h's PAN_BO_CACHED */
        if (dev.kind == KIND_PANFROST && !dev.no_cached && a == b->main)
            t.flags |= PIPE_RESOURCE_FLAG_DRV_PRIV;
    }
    if (t.format == PIPE_FORMAT_NONE)
        return 0;
    b->textures[a] = a == b->main ? colour_resource(b, &t) : dev.screen->resource_create(dev.screen, &t);
    return 1;
}

static bool
fb_validate(struct st_context *st, struct pipe_frontend_drawable *drawable,
            const enum st_attachment_type *statts, unsigned count,
            struct pipe_resource **out, struct pipe_resource **resolve)
{
    struct v3dm_buffer *b = (struct v3dm_buffer *) drawable;
    unsigned i;
    (void) st;
    (void) resolve;
    for (i = 0; i < count; i++) {
        enum st_attachment_type a = statts[i];
        if (!b->textures[a] && !fb_make(b, a))
            continue;                   /* (no format: no such buffer) */
        if (!b->textures[a])
            return false;
        pipe_resource_reference(&out[i], b->textures[a]);
    }
    return true;
}

static bool
fb_flush_front(struct st_context *st, struct pipe_frontend_drawable *drawable,
               enum st_attachment_type statt)
{
    (void) st; (void) drawable; (void) statt;
    return true;            /* the program reads the frame back itself */
}

static struct v3dm_buffer *fb_create(const struct st_visual *visual, unsigned w, unsigned h,
                                     void *target, int target_row_bytes, int tiled)
{
    struct v3dm_buffer *b = CALLOC_STRUCT(v3dm_buffer);
    if (!b)
        return NULL;
    b->visual = *visual;
    b->width = w;
    b->height = h;
    b->main = visual->buffer_mask & ST_ATTACHMENT_BACK_LEFT_MASK ? ST_ATTACHMENT_BACK_LEFT
                                                                 : ST_ATTACHMENT_FRONT_LEFT;
    b->requested = b->target = target;
    b->target_row_bytes = target_row_bytes;
    b->tiled = !target && tiled;
    b->base.visual = &b->visual;
    b->base.flush_front = fb_flush_front;
    b->base.validate = fb_validate;
    p_atomic_set(&b->base.stamp, 1);
    b->base.ID = p_atomic_inc_return(&fb_ids);
    b->base.fscreen = dev.fscreen;
    return b;
}

static void fb_destroy(struct v3dm_buffer *b)
{
    unsigned i;
    if (!b)
        return;
    st_api_destroy_drawable(&b->base);  /* the state tracker lets go of it */
    for (i = 0; i < ST_ATTACHMENT_COUNT; i++)
        pipe_resource_reference(&b->textures[i], NULL);
    pipe_resource_reference(&b->other, NULL);
    pipe_resource_reference(&b->third, NULL);
    pipe_resource_reference(&b->show, NULL);
    FREE(b);
}

/* ---- images over the caller's memory (EGL_RISCOS_image_memory) ----
   A colour buffer in rows over memory the program has (a
   shared memory buffer, say), mapped into the GPU by the module
   (DRM_IOCTL_RISCOS_IMPORT_MEMORY), for glEGLImageTargetRenderbuffer-
   StorageOES (the GPU draws straight into it) or glEGLImageTarget-
   Texture2DOES. The GPU's row 0 (GL's y = 0, the bottom) is the
   memory's first. Mesa asks the frontend what an image handle is
   (get_egl_image), from whatever thread draws. */

struct v3dm_image {
    struct pipe_resource *res;
    struct v3dm_image *next;
    uint32_t synced;            /* etnaviv: the level's sequence number when last made right for the CPU (0 never) */
    /* (20.3.5-32, EGL_RISCOS_image_memory_yuv) a YUV image: res is an RGB
       copy of the GPU's own (NULL until the first bind), made again from the program's YUV memory
       (imported as yuv_handle) by the GPU each time the image is bound
       to a texture (yuv set: the 2D request with its source and
       destination filled in) */
    uint32_t yuv_handle;
    struct drm_riscos_etna_2d *yuv;
    void *yuv_bo;               /* the picture's memory as Mesa's etnaviv holds it (closes yuv_handle) */
    int yuv_cached;             /* the CPU caches the picture's memory: cleaned before each conversion */
    int yuv_made;               /* res has had a picture put in it */
};

static simple_mtx_t images_lock = SIMPLE_MTX_INITIALIZER;
static struct v3dm_image *images;
/* etnaviv (20.3.5-30): images destroyed while a renderbuffer or texture
   still has their resource: still made right for the CPU after waits
   (the GPU may go on drawing into the program's memory), until only this
   list holds the resource */
static struct v3dm_image *images_gone;

static enum pipe_format fourcc_format(unsigned fourcc)
{
    switch (fourcc) {
    case DRM_FORMAT_ARGB8888: return PIPE_FORMAT_B8G8R8A8_UNORM;    /* B,G,R,A bytes (cairo's ARGB32) */
    case DRM_FORMAT_XRGB8888: return PIPE_FORMAT_B8G8R8X8_UNORM;
    case DRM_FORMAT_ABGR8888: return PIPE_FORMAT_R8G8B8A8_UNORM;    /* R,G,B,A bytes (a sprite's &BBGGRR) */
    case DRM_FORMAT_XBGR8888: return PIPE_FORMAT_R8G8B8X8_UNORM;
    default: return PIPE_FORMAT_NONE;
    }
}

static v3dm_image *image_make(void *pixels, int row_bytes, unsigned width, unsigned height, unsigned fourcc);

v3dm_image *v3dm_image_create(void *pixels, int row_bytes, unsigned width, unsigned height, unsigned fourcc)
{
    v3dm_image *m = image_make(pixels, row_bytes, width, height, fourcc);
    if (dev.trace && m)
        fprintf(stderr, "v3dm: image %p over %p, %ux%u, rows %d bytes\n", (void *) m, pixels, width, height,
                row_bytes);
    else if (dev.trace)
        fprintf(stderr, "v3dm: no image over %p (%s)\n", pixels, dev.error);
    return m;
}

static v3dm_image *image_add(struct pipe_resource *r);

/* etnaviv: the screen's fence_finish (glFinish, eglClientWaitSyncKHR,
   anything that waits for the GPU's work), then images over the
   program's memory made right for it to read */
static bool (*etna_fence_finish)(struct pipe_screen *, struct pipe_context *,
                                 struct pipe_fence_handle *, uint64_t);
static bool image_fence_finish(struct pipe_screen *screen, struct pipe_context *ctx,
                               struct pipe_fence_handle *fence, uint64_t timeout)
{
    bool done = etna_fence_finish(screen, ctx, fence, timeout);
    if (done)
        v3dm_images_for_cpu();
    return done;
}

/* etnaviv (from 20.3.5-29test22): the program's memory given to the GPU
   with GEM_USERPTR (EtnaRender 0.15), which Linux's etnaviv offers for
   the same: the pixel engine draws into a tiled buffer of Mesa's own and
   resolves it into the memory (linear) when the frame is flushed. The
   memory is cached by the processor: v3dm_images_for_cpu drops the
   processor's copy after glFinish and fence waits, and its writes are
   cleaned out before the GPU first reads it. */
static v3dm_image *image_make_etna(const struct pipe_resource *t, void *pixels, int row_bytes, size_t size)
{
    struct pipe_resource *r = etna_userptr_resource(t, pixels, row_bytes, size);
    if (!r)
        return NULL;
    v3dm_etna_sync(r, 0, 1);            /* the program's writes cleaned out of the cache */
    return image_add(r);
}

static v3dm_image *image_make(void *pixels, int row_bytes, unsigned width, unsigned height, unsigned fourcc)
{
    struct drm_riscos_import_memory im;
    struct pipe_resource t, *r;
    struct v3dm_image *m;
    if (!v3dm_init())
        return NULL;
    memset(&t, 0, sizeof t);
    t.target = PIPE_TEXTURE_2D;
    t.format = fourcc_format(fourcc);
    t.width0 = width;
    t.height0 = height;
    t.depth0 = 1;
    t.array_size = 1;
    t.bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_LINEAR;
    if (t.format == PIPE_FORMAT_NONE ||
        !dev.screen->is_format_supported(dev.screen, t.format, PIPE_TEXTURE_2D, 0, 0, PIPE_BIND_RENDER_TARGET)) {
        snprintf(dev.error, sizeof dev.error, "the GPU can't draw into memory of format %08x", fourcc);
        return NULL;
    }
    /* (20.3.5-30) rows at most 64 KB, so row_bytes * height can't wrap */
    if (!pixels || ((uintptr_t) pixels & 4095) || !width || !height || width > 4096 || height > 4096 ||
        row_bytes < (int) width * 4 || row_bytes > 65536 || (row_bytes & 15)) {
        snprintf(dev.error, sizeof dev.error, "memory for the GPU: 4 KB aligned, at most 4096 x 4096, "
                 "rows a multiple of 16 bytes (at most 64 KB)");
        return NULL;
    }
    if (dev.no_import) {
        snprintf(dev.error, sizeof dev.error, "the GPU module can't map memory (V3DM$NoImport)");
        return NULL;
    }
    memset(&im, 0, sizeof im);
    im.address = (uintptr_t) pixels;
    im.size = ((size_t) row_bytes * height + 4095) & ~4095u;
    if (dev.kind == KIND_ETNAVIV) {
        /* (20.3.5-30) Mesa's etnaviv takes linear memory with rows a
           multiple of 64 bytes (16 pixels) and whole groups of 4 rows
           (the resolve engine writes them): said here rather than as a
           refusal later. (20.3.5-32) The memory mapped is the height
           rounded up to 4, as EGL's guide asks the program to have room
           for, so an image needn't say a padded height: before, an
           image whose height wasn't a multiple of 4 was always refused,
           as only the rows it named were mapped */
        if (row_bytes & 63) {
            snprintf(dev.error, sizeof dev.error, "memory for the i.MX6's GPU: rows a multiple of 64 bytes, "
                     "and room for a height rounded up to a multiple of 4");
            return NULL;
        }
        im.size = ((size_t) row_bytes * ((height + 3) & ~3u) + 4095) & ~4095u;
        if (!etna_fence_finish && dev.screen->fence_finish) {
            etna_fence_finish = dev.screen->fence_finish;
            dev.screen->fence_finish = image_fence_finish;
        }
        return image_make_etna(&t, pixels, row_bytes, im.size);
    }
    if (import_memory(&im)) {
        if (missing_page)
            snprintf(dev.error, sizeof dev.error, "the memory at %08x has no page behind it",
                     (unsigned) missing_page);
        else
            snprintf(dev.error, sizeof dev.error, "the GPU module wouldn't map the memory (%d)", errno);
        return NULL;
    }
    r = from_handle(&t, im.handle, (unsigned) row_bytes);
    if (!r) {
        close_handle(im.handle);
        snprintf(dev.error, sizeof dev.error, "Mesa's driver refused the mapped memory");
        return NULL;
    }
    return image_add(r);
}

/* m and what it holds let go of (images_lock not needed: m is off the lists) */
static void image_free(struct v3dm_image *m)
{
    pipe_resource_reference(&m->res, NULL);
    if (m->yuv_bo)
        v3dm_etna_bo_release(m->yuv_bo);
    else if (m->yuv_handle)
        close_handle(m->yuv_handle);
    free(m->yuv);
    FREE(m);
}

/* onto the list, m filled in (other threads walk it) */
static v3dm_image *image_link(v3dm_image *m)
{
    simple_mtx_lock(&images_lock);
    m->next = images;
    images = m;
    simple_mtx_unlock(&images_lock);
    return m;
}

static v3dm_image *image_add(struct pipe_resource *r)
{
    v3dm_image *m = CALLOC_STRUCT(v3dm_image);
    if (!m) {
        snprintf(dev.error, sizeof dev.error, "no memory");
        pipe_resource_reference(&r, NULL);
        return NULL;
    }
    m->res = r;
    return image_link(m);
}

/* ---- YUV images (20.3.5-32, EGL_RISCOS_image_memory_yuv) ----
   An image over the program's YUV picture (a hardware video decoder's
   buffer: I420, YV12 or NV12, the planes at offsets in one block of
   memory), for glEGLImageTargetTexture2DOES. The GPU can't sample the
   planes as they are, so the image is an RGB copy of the GPU's own
   (linear B,G,R,X; Mesa's etnaviv keeps its tiled copy for sampling),
   made from the picture by the GPU each time the image is bound to a
   texture: the decoder writes a new picture into the same memory
   behind the GPU's back, and the bind says it has.

   On the i.MX6 the copy is made by its 2D core (the GC320, EtnaRender's
   'R' 0x20 request, 0.26 on, while EtnaRender's 2D setting is on), which
   converts at BT.601 or BT.709, video range only. From 0.28 it is queued
   (the bind doesn't wait; the module orders the GC2000's next use of the
   copy after it); 0.26's and 0.27's request is done when it returns
   (about 6 ms for 720p), so the bind waits for it there. Other GPUs:
   none yet (refused). */

static int etna_2d(struct drm_riscos_etna_2d *a)
{
    return drmIoctl(dev.fd, DRM_IOCTL_RISCOS_ETNA_2D, a) ? -errno : 0;
}

static const char *etna_2d_state(unsigned state)
{
    switch (state) {
    case 0: return "EtnaRender's 2D setting is off";
    case 2: return "Turbo Graphics has the 2D core";
    case 3: return "the 2D core has no clock or power";
    case 4: return "the 2D core isn't a GC320";
    case 5: return "the 2D core didn't reset";
    default: return "the 2D core can't be had";
    }
}

/* the YUV formats images can be made of now (V3DM_YUV_ bits), asking
   the GPU module each time (its 2D setting can change) */
unsigned v3dm_yuv_formats(void)
{
    struct drm_riscos_etna_2d a;
    const char *name = drm_riscos_device();
    int r;
    /* (eglQueryString and eglCreateImage ask: Mesa's driver isn't started
       on a GPU that can't have them, or on none) */
    if (!name || strcmp(name, "etnaviv"))
        return 0;
    if (!v3dm_init() || dev.kind != KIND_ETNAVIV || dev.no_import)
        return 0;
    memset(&a, 0, sizeof a);
    a.op = DRM_RISCOS_2D_INFO;
    r = etna_2d(&a);
    if (r || a.out[DRM_RISCOS_2D_OUT_STATE] != 1) {
        if (dev.trace)
            fprintf(stderr, "v3dm: no YUV images: %s (%d)\n",
                    r == -ENOTTY || r == -EINVAL ? "EtnaRender 0.26 or later is needed"
                                                 : etna_2d_state(a.out[DRM_RISCOS_2D_OUT_STATE]), r);
        return 0;
    }
    return V3DM_YUV_I420 | V3DM_YUV_YV12 | V3DM_YUV_NV12;
}

static unsigned yuv_converts, yuv_us;  /* (V3DM$Trace: the binds' conversions, and their time) */

/* the picture converted into the image's RGB copy, once the GPU has
   finished reading the copy before (a bind before a draw of the last
   picture had been done) */
static int yuv_sync_only;               /* EtnaRender before 0.28: no async 2D request */

static int yuv_convert(struct pipe_resource *res, struct drm_riscos_etna_2d *a, void *src_bo)
{
    struct drm_riscos_etna_2d_async q;
    unsigned long long t0;
    int r = -EINVAL, queued = 0;
    if (src_bo)                         /* (memory the CPU caches: what it wrote cleaned out first) */
        v3dm_etna_bo_clean(src_bo);
    t0 = drm_riscos_now_ns();
    /* (20.3.5-32test11) EtnaRender 0.28's async form: queued, the bind not
       waiting for it. The module orders it after the GC2000's use of the
       copy, and the GC2000's next job on the copy (Mesa's tiled copy of
       it, at the next draw that samples it) after it */
    if (!yuv_sync_only) {
        memset(&q, 0, sizeof q);
        q.a = *a;
        q.a.flags |= DRM_RISCOS_2D_F_ASYNC;
        r = drmIoctl(dev.fd, DRM_IOCTL_RISCOS_ETNA_2D_ASYNC, &q) ? -errno : 0;
        memcpy(a->out, q.a.out, sizeof a->out);
        queued = !r;
    }
    if (yuv_sync_only || r == -EINVAL || r == -ENOTTY) {
        v3dm_etna_sync(res, 0, 0);      /* (0.26, 0.27: the GPU's reads of the copy waited for) */
        r = etna_2d(a);
        if (!r && !yuv_sync_only) {
            yuv_sync_only = 1;
            if (dev.trace)
                fprintf(stderr, "v3dm: YUV pictures converted with the bind waiting (EtnaRender before 0.28)\n");
        }
    }
    if (r) {
        snprintf(dev.error, sizeof dev.error, "the GPU's 2D core wouldn't convert the picture: %s (%d)",
                 r == -ENODEV ? etna_2d_state(a->out[DRM_RISCOS_2D_OUT_STATE]) : "refused", r);
        return r;
    }
    v3dm_etna_changed(res);             /* (newer than Mesa's tiled copy: made again before it's sampled) */
    yuv_converts++;
    yuv_us += (unsigned) ((drm_riscos_now_ns() - t0) / 1000);
    if (dev.trace && (yuv_converts <= 3 || yuv_converts % 100 == 0))
        fprintf(stderr, "v3dm: YUV picture %u %s: %u us at the bind (%u us a picture so far; "
                "the 2D core's own time %u us)\n", yuv_converts, queued ? "queued" : "converted",
                (unsigned) ((drm_riscos_now_ns() - t0) / 1000), yuv_us / yuv_converts,
                (unsigned) a->out[DRM_RISCOS_2D_OUT_US]);
    return 0;
}

/* m's RGB copy, made at its first bind (images_lock held): a picture only
   ever shown by v3dm_present_yuv needs none (1280x720: 3.5 MB an image,
   and a video decoder has 4 or more; from 20.3.5-32test16). A buffer of
   the GPU's, write-combined (the CPU never reads it), rows a multiple of
   64 bytes and the height of 4, as Mesa's etnaviv and the resolve engine
   take linear memory */
static int yuv_copy(struct v3dm_image *m)
{
    struct drm_riscos_etna_2d *a = m->yuv;
    struct drm_etnaviv_gem_new nw;
    struct pipe_resource t, *r = NULL;
    unsigned stride = (a->src_width * 4 + 63) & ~63u;
    if (m->res)
        return 0;
    memset(&nw, 0, sizeof nw);
    nw.size = (uint64_t) stride * ((a->src_height + 3) & ~3u);
    nw.flags = ETNA_BO_WC;
    if (drmIoctl(dev.fd, DRM_IOCTL_ETNAVIV_GEM_NEW, &nw)) {
        snprintf(dev.error, sizeof dev.error, "no GPU memory for the picture's RGB copy (%d)", errno);
        return -ENOMEM;
    }
    memset(&t, 0, sizeof t);
    t.target = PIPE_TEXTURE_2D;
    t.format = PIPE_FORMAT_B8G8R8X8_UNORM;     /* (the 2D core's A8R8G8B8: B, G, R, A bytes) */
    t.width0 = a->src_width;
    t.height0 = a->src_height;
    t.depth0 = 1;
    t.array_size = 1;
    t.bind = PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_LINEAR;
    if (!v3dm_etna_import(dev.screen, nw.handle, (uint32_t) nw.size)) {
        r = from_handle(&t, nw.handle, stride);
        v3dm_etna_import_done();        /* (the resource holds it now, or it's closed) */
    }
    if (!r) {
        snprintf(dev.error, sizeof dev.error, "Mesa's etnaviv refused the picture's RGB copy");
        return -EINVAL;
    }
    a->dst_handle = etna_resource_handle(r);
    if (!a->dst_handle) {
        snprintf(dev.error, sizeof dev.error, "Mesa's etnaviv gave no buffer for the RGB copy");
        pipe_resource_reference(&r, NULL);
        return -EINVAL;
    }
    a->dst_stride = stride;
    a->dst_width = a->src_width;
    a->dst_height = a->src_height;
    m->res = r;
    if (dev.trace)
        fprintf(stderr, "v3dm: YUV image %p: its RGB copy, %ux%u, %s\n", (void *) m, a->src_width, a->src_height,
                v3dm_etna_samples_directly(r) ? "sampled as it is (the GPU reads linear textures)"
                                              : "sampled through Mesa's tiled copy (the resolve engine)");
    return 0;
}

static v3dm_image *image_make_yuv(void *base, size_t size, unsigned width, unsigned height, unsigned fourcc,
                                  const unsigned *offsets, const unsigned *pitches, unsigned flags)
{
    struct drm_etnaviv_gem_userptr up;
    struct drm_riscos_etna_2d *a;
    struct v3dm_image *m;
    void *bo;
    unsigned c_rows = (height + 1) / 2, c_bytes;
    uintptr_t missing = 0;
    uint64_t end;
    int uncached;
    if (!v3dm_init())
        return NULL;
    if (dev.kind != KIND_ETNAVIV) {
        snprintf(dev.error, sizeof dev.error, "YUV images: only on the i.MX6's GPU so far");
        return NULL;
    }
    if (flags & V3DM_YUV_FULL_RANGE) {
        snprintf(dev.error, sizeof dev.error, "YUV images: the i.MX6's 2D core converts video range only");
        return NULL;
    }
    if (fourcc != DRM_FORMAT_YUV420 && fourcc != DRM_FORMAT_YVU420 && fourcc != DRM_FORMAT_NV12) {
        snprintf(dev.error, sizeof dev.error, "YUV images: I420, YV12 or NV12 (not %08x)", fourcc);
        return NULL;
    }
    c_bytes = fourcc == DRM_FORMAT_NV12 ? (width + 1) & ~1u : (width + 1) / 2;
    /* (EtnaRender 0.26: even sizes; offsets and strides multiples of 8; one chroma stride) */
    if (!base || ((uintptr_t) base & 4095) || width < 2 || height < 2 || width > 4096 || height > 4096 ||
        ((width | height) & 1) || pitches[0] < width || pitches[1] < c_bytes ||
        ((offsets[0] | offsets[1] | pitches[0] | pitches[1]) & 7) ||
        (fourcc != DRM_FORMAT_NV12 && (pitches[2] != pitches[1] || (offsets[2] & 7)))) {
        snprintf(dev.error, sizeof dev.error, "YUV images: memory 4 KB aligned, sizes even (2-4096), plane "
                 "offsets and pitches multiples of 8, the chroma planes' pitches the same");
        return NULL;
    }
    end = offsets[0] + (uint64_t) pitches[0] * (height - 1) + width;
    end = MAX2(end, offsets[1] + (uint64_t) pitches[1] * (c_rows - 1) + c_bytes);
    if (fourcc != DRM_FORMAT_NV12)
        end = MAX2(end, offsets[2] + (uint64_t) pitches[1] * (c_rows - 1) + c_bytes);
    if (!size)
        size = (size_t) end;
    if (end > size || size > 0x10000000u) {
        snprintf(dev.error, sizeof dev.error, "YUV images: the planes go beyond the memory's %u bytes",
                 (unsigned) size);
        return NULL;
    }
    size = (size + 4095) & ~(size_t) 4095;
    if (dev.no_import) {
        snprintf(dev.error, sizeof dev.error, "the GPU module can't map memory (V3DM$NoImport)");
        return NULL;
    }
    if (!drm_riscos_memory_present(base, size, &missing)) {
        snprintf(dev.error, sizeof dev.error, "the memory at %08x has no page behind it", (unsigned) missing);
        return NULL;
    }
    a = calloc(1, sizeof *a);
    if (!a) {
        snprintf(dev.error, sizeof dev.error, "no memory");
        return NULL;
    }
    /* the picture's memory, read by the GPU only: the CPU neither writes
       nor reads it (EtnaRender 0.27's no-CPU flags, so no cache work;
       0.26 takes only READ and WRITE) */
    uncached = drm_riscos_cpu_uncached(base, size);
    memset(&up, 0, sizeof up);
    up.user_ptr = (uintptr_t) base;
    up.user_size = size;
    up.flags = ETNA_USERPTR_READ | 0x20000u | 0x40000u | (uncached ? 0x10000u : 0);
    if (drmIoctl(dev.fd, DRM_IOCTL_ETNAVIV_GEM_USERPTR, &up)) {
        up.flags = ETNA_USERPTR_READ;
        if (drmIoctl(dev.fd, DRM_IOCTL_ETNAVIV_GEM_USERPTR, &up)) {
            snprintf(dev.error, sizeof dev.error, "EtnaRender wouldn't map the picture's memory (%d)", errno);
            free(a);
            return NULL;
        }
    }
    bo = v3dm_etna_bo_hold(dev.screen, up.handle, (uint32_t) size);
    if (!bo) {                          /* (closed: only for want of memory) */
        snprintf(dev.error, sizeof dev.error, "no memory");
        free(a);
        return NULL;
    }
    a->op = DRM_RISCOS_2D_YUV;
    a->flags = flags & V3DM_YUV_BT709 ? DRM_RISCOS_2D_F_BT709 : 0;
    a->src_handle = up.handle;
    a->src_format = fourcc;
    a->src_width = width;
    a->src_height = height;
    a->y_offset = offsets[0];
    a->y_stride = pitches[0];
    a->c_stride = pitches[1];
    if (fourcc == DRM_FORMAT_YVU420) {  /* (as EGL's dma-buf import: plane 1 is V, plane 2 U) */
        a->v_offset = offsets[1];
        a->u_offset = offsets[2];
    } else {
        a->u_offset = offsets[1];
        a->v_offset = fourcc == DRM_FORMAT_NV12 ? 0 : offsets[2];
    }
    /* (the RGB copy, and a->dst_*, at the first bind: yuv_copy) */
    m = CALLOC_STRUCT(v3dm_image);
    if (!m) {
        snprintf(dev.error, sizeof dev.error, "no memory");
        v3dm_etna_bo_release(bo);
        free(a);
        return NULL;
    }
    m->yuv_handle = up.handle;
    m->yuv_bo = bo;
    m->yuv_cached = !uncached;
    m->yuv = a;
    return image_link(m);
}

/* (20.3.5-32, interface version 16) a YUV image's picture presented
   straight onto the screen (eglPresentImageRISCOS): RISC3D's YUV present
   (EtnaRender 0.28: converted by the i.MX6's 2D core into the screen,
   scaled to sw x sh, with no GL draw or RGB copy), in n rectangles (6
   ints each: dst x, y, width, height on the screen, src x, y in the
   picture scaled to sw x sh), waited for before returning (the Wimp may
   draw there next). 0, or -errno (ENOTTY or ENODEV: not offered here or
   now; EINVAL: not a YUV image, or one this present can't take) */
int v3dm_present_yuv(v3dm_image *m, const int *rects, unsigned n, unsigned sw, unsigned sh)
{
    struct drm_riscos_present_yuv y;
    struct drm_riscos_etna_2d a;
    struct v3dm_image *i;
    void *src_bo = NULL;
    uint32_t fence = 0;
    int r, have = 0;
    memset(&a, 0, sizeof a);
    simple_mtx_lock(&images_lock);
    for (i = images; i && i != m; i = i->next)
        ;
    if (i && i->yuv) {
        a = *i->yuv;
        src_bo = i->yuv_cached ? i->yuv_bo : NULL;
        have = 1;
    }
    simple_mtx_unlock(&images_lock);
    if (!have)
        return -EINVAL;
    if (a.y_offset)                     /* (RISC3D's block: Y at the buffer's start) */
        return -EINVAL;
    memset(&y, 0, sizeof y);
    y.handle = a.src_handle;
    y.format = a.src_format == DRM_FORMAT_NV12 ? DRM_FORMAT_NV12 : DRM_FORMAT_YUV420;   /* (YV12: as I420, its planes named) */
    y.width = a.src_width;
    y.height = a.src_height;
    y.y_pitch = a.y_stride;
    y.c_pitch = a.c_stride;
    y.plane1 = a.u_offset;
    y.plane2 = a.src_format == DRM_FORMAT_NV12 ? 0 : a.v_offset;
    y.flags = (a.flags & DRM_RISCOS_2D_F_BT709 ? 64u : 0) | (src_bo ? 8u : 0);    /* BT709; CPU_WROTE */
    if (!sw || !sh) {
        sw = a.src_width;
        sh = a.src_height;
    }
    if (sw != a.src_width || sh != a.src_height) {
        y.flags |= 2u | 4u;             /* SCALE, BILINEAR */
        y.scaled_width = sw;
        y.scaled_height = sh;
    }
    y.rect_count = n;
    y.rects = rects;
    (void) present_pending_wait();      /* (the one before: its failure isn't this one's) */
    r = drm_riscos_present_yuv(&y, &fence);
    if (r) {
        if (dev.trace)
            fprintf(stderr, "v3dm: YUV image %p not presented: %d (%s)\n", (void *) m, r,
                    r == -ENOTTY ? "no RISC3D 0.17 YUV present here" :
                    r == -ENODEV ? "the GPU can't present YUV now: its 2D setting, or Turbo Graphics" : "refused");
        return r;
    }
    if (present_done(fence))
        return -EIO;
    if (dev.trace) {
        static unsigned shown;
        if (++shown <= 3 || shown % 100 == 0)
            fprintf(stderr, "v3dm: YUV image %p presented (%u so far), %ux%u shown at %ux%u, %u rectangles\n",
                    (void *) m, shown, a.src_width, a.src_height, sw, sh, n);
    }
    return 0;
}

int v3dm_image_is_yuv(v3dm_image *m)
{
    struct v3dm_image *i;
    int yuv;
    simple_mtx_lock(&images_lock);
    for (i = images; i && i != m; i = i->next)
        ;
    yuv = i && i->yuv;
    simple_mtx_unlock(&images_lock);
    return yuv;
}

v3dm_image *v3dm_image_create_yuv(void *base, size_t size, unsigned width, unsigned height, unsigned fourcc,
                                  const unsigned *offsets, const unsigned *pitches, unsigned flags)
{
    v3dm_image *m = image_make_yuv(base, size, width, height, fourcc, offsets, pitches, flags);
    if (dev.trace && m)
        fprintf(stderr, "v3dm: YUV image %p over %p, %ux%u %.4s, %s\n", (void *) m, base, width, height,
                (const char *) &fourcc, flags & V3DM_YUV_BT709 ? "BT.709" : "BT.601");
    else if (dev.trace)
        fprintf(stderr, "v3dm: no YUV image over %p (%s)\n", base, dev.error);
    return m;
}

/* (20.3.5-32) 1 if m's memory was written (by the GPU's resolve, or the
   program, marked changed) since it was last made right for the CPU */
static unsigned image_needs_sync(const struct v3dm_image *m)
{
    if (m->yuv)                         /* (the GPU's own RGB copy: the program never reads it) */
        return 0;
    return !m->synced || m->synced != v3dm_etna_seqno(m->res);
}

/* etnaviv: every image's memory made right for the program to read (after
   glFinish, or a fence's wait): the GPU's writes waited for, and the
   processor's cached copy dropped */
void v3dm_images_for_cpu(void)
{
    struct v3dm_image *m, **p, *freed = NULL;
    struct { struct pipe_resource *res; unsigned seqno; } *res = NULL;
    unsigned n = 0, i;
    if (dev.kind != KIND_ETNAVIV || (!images && !images_gone))
        return;
    /* (20.3.5-30) the resources taken, with a reference each, under the
       lock, and synced after it: a CPU_PREP can wait (another context's
       newer work into the memory), and other threads' image calls
       shouldn't wait with it */
    simple_mtx_lock(&images_lock);
    for (p = &images_gone; (m = *p) != NULL;) {
        if (p_atomic_read(&m->res->reference.count) <= 1) {     /* (only this list: done with) */
            *p = m->next;
            m->next = freed;
            freed = m;
        } else {
            p = &m->next;
        }
    }
    /* (20.3.5-32) only the images written since they were last made
       right for the CPU (a browser's swap chain: one image of 2-4 drawn a
       frame, and each CPU_PREP over all 5.6 MB of the others cost time
       even with nothing to invalidate). Mesa moves the number on when it
       queues the resolve, in the same flush that submits it; the CPU_PREP
       waits for the GPU's writes to the memory, so one made now covers
       everything queued up to the number noted. (A program flushing an
       image in one thread while waiting in another could be noted
       between the two: draw and wait for an image in one thread.) */
    for (m = images; m; m = m->next)
        n += image_needs_sync(m);
    for (m = images_gone; m; m = m->next)
        n += image_needs_sync(m);
    res = n ? calloc(n, sizeof *res) : NULL;
    if (res) {
        i = 0;
        for (m = images; m && i < n; m = m->next)
            if (image_needs_sync(m)) {
                res[i].seqno = v3dm_etna_seqno(m->res);
                pipe_resource_reference(&res[i++].res, m->res);
            }
        for (m = images_gone; m && i < n; m = m->next)
            if (image_needs_sync(m)) {
                res[i].seqno = v3dm_etna_seqno(m->res);
                pipe_resource_reference(&res[i++].res, m->res);
            }
        n = i;
    }
    simple_mtx_unlock(&images_lock);
    for (i = 0; res && i < n; i++)
        v3dm_etna_sync(res[i].res, 1, 0);
    if (res) {                          /* (noted only now: another thread waiting for the same image waits too) */
        simple_mtx_lock(&images_lock);
        for (i = 0; i < n; i++) {
            for (m = images; m && m->res != res[i].res; m = m->next)
                ;
            for (m = m ? m : images_gone; m && m->res != res[i].res; m = m->next)
                ;
            if (m)
                m->synced = res[i].seqno;
        }
        simple_mtx_unlock(&images_lock);
        for (i = 0; i < n; i++)
            pipe_resource_reference(&res[i].res, NULL);
    }
    free(res);
    while (freed) {
        m = freed;
        freed = m->next;
        image_free(m);
    }
}

/* The image goes; its memory stays mapped while a renderbuffer or texture
   made from it is left (the resource is theirs too) */
void v3dm_image_destroy(v3dm_image *m)
{
    struct v3dm_image **p;
    if (m && m->yuv)
        present_pending_wait();         /* (a late present may still read its memory) */
    simple_mtx_lock(&images_lock);
    for (p = &images; *p && *p != m; p = &(*p)->next)
        ;
    if (*p)
        *p = m->next;
    if (m && dev.kind == KIND_ETNAVIV && m->res && p_atomic_read(&m->res->reference.count) > 1) {
        m->next = images_gone;          /* (still drawn into: see images_gone) */
        images_gone = m;
        simple_mtx_unlock(&images_lock);
        return;
    }
    simple_mtx_unlock(&images_lock);
    if (!m)
        return;
    image_free(m);
}

/* (20.3.5-32, interface version 13) the rectangles of m's memory the
   GPU need write when it finishes drawing into it, until the next call (n
   0: all of it). On the i.MX6 Mesa's etnaviv draws into a tiled copy of
   its own and the resolve engine copies it into the memory at each
   flush: all 1536x921 of it for a spinner's 65x65, about 35 ms. With
   this, only the rectangles (rounded out to the resolve engine's grid)
   are copied, as for EGL_KHR_partial_update's damage. Mesa takes it only
   once the tiled copy exists (after the image's first frame), so the
   first frame is copied whole. Other GPUs write only the tiles they draw
   anyway: nothing to do. rects: x, y, width, height, y the memory's row
   (GL's y in a framebuffer object on the image). */
#define DAMAGE_MAX 16
int v3dm_image_damage(v3dm_image *m, const int *rects, unsigned n)
{
    struct pipe_box boxes[DAMAGE_MAX];
    struct v3dm_image *i;
    struct pipe_resource *res;
    unsigned k, nb = 0;
    int w, h;
    simple_mtx_lock(&images_lock);
    for (i = images; i && i != m; i = i->next)
        ;
    if (!i) {
        simple_mtx_unlock(&images_lock);
        return -EINVAL;
    }
    res = m->res;                       /* (NULL: a YUV image's copy, not made yet; the GPU never draws into it) */
    if (m->yuv) {
        simple_mtx_unlock(&images_lock);
        return 0;
    }
    if (dev.kind != KIND_ETNAVIV || !dev.screen->set_damage_region) {
        simple_mtx_unlock(&images_lock);
        return 0;
    }
    w = (int) res->width0;
    h = (int) res->height0;
    for (k = 0; k < n; k++) {
        int x0 = rects[k * 4], y0 = rects[k * 4 + 1];
        int x1 = x0 + rects[k * 4 + 2], y1 = y0 + rects[k * 4 + 3];
        struct pipe_box b;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > w) x1 = w;
        if (y1 > h) y1 = h;
        if (x1 <= x0 || y1 <= y0)
            continue;
        memset(&b, 0, sizeof b);
        b.x = x0;
        b.y = h - y1;                   /* (etnaviv flips EGL's lower-left origin back) */
        b.width = x1 - x0;
        b.height = y1 - y0;
        b.depth = 1;
        if (nb < DAMAGE_MAX) {
            boxes[nb++] = b;
        } else {                        /* too many: the last box grows to hold the rest */
            struct pipe_box *u = &boxes[DAMAGE_MAX - 1];
            int ux1 = MAX2(u->x + u->width, b.x + b.width), uy1 = MAX2(u->y + u->height, b.y + b.height);
            u->x = MIN2(u->x, b.x);
            u->y = MIN2(u->y, b.y);
            u->width = ux1 - u->x;
            u->height = uy1 - u->y;
        }
    }
    /* (nothing left after clipping: the whole image, which is always right) */
    dev.screen->set_damage_region(dev.screen, res, nb, nb ? boxes : NULL);
    simple_mtx_unlock(&images_lock);
    if (dev.trace)
        fprintf(stderr, "v3dm: image %p damage: %u rectangles given, %u kept\n", (void *) m, n, nb);
    return 0;
}

static bool get_egl_image(struct pipe_frontend_screen *fscreen, void *image, struct st_egl_image *out)
{
    struct v3dm_image *m;
    struct drm_riscos_etna_2d yuv;
    void *yuv_bo = NULL;
    bool is_yuv = false, had_picture = false;
    (void) fscreen;
    simple_mtx_lock(&images_lock);
    for (m = images; m && m != image; m = m->next)
        ;
    if (m) {
        if (m->yuv && yuv_copy(m)) {
            simple_mtx_unlock(&images_lock);
            if (dev.trace)
                fprintf(stderr, "v3dm: YUV image %p: %s\n", image, dev.error);
            return false;
        }
        if (m->yuv) {                   /* (converted below, without the lock: it takes a few ms) */
            yuv = *m->yuv;
            yuv_bo = m->yuv_cached ? m->yuv_bo : NULL;     /* (held while out->texture is: m can't go) */
            is_yuv = true;
            had_picture = m->yuv_made;
        } else if (dev.kind == KIND_ETNAVIV) {  /* (the program's writes reach the GPU: see image_make_etna) */
            v3dm_etna_sync(m->res, 0, 1);
        }
        pipe_resource_reference(&out->texture, m->res);
        out->format = m->res->format;
        out->level = 0;
        out->layer = 0;
        out->internalformat = 0x1908;   /* GL_RGBA */
    }
    simple_mtx_unlock(&images_lock);
    /* (20.3.5-32) a YUV image: a bind says the program's memory has a new
       picture, so the RGB copy is made again from it (if the 2D core
       refuses now, the last picture stays, or with none before the bind
       is refused: V3DM$Trace says why) */
    if (is_yuv && yuv_convert(out->texture, &yuv, yuv_bo)) {
        if (dev.trace)
            fprintf(stderr, "v3dm: YUV image %p: %s\n", image, dev.error);
        if (!had_picture) {
            pipe_resource_reference(&out->texture, NULL);
            return false;
        }
    } else if (is_yuv && !had_picture) {
        simple_mtx_lock(&images_lock);
        for (m = images; m && m != image; m = m->next)
            ;
        if (m)
            m->yuv_made = 1;
        simple_mtx_unlock(&images_lock);
        return true;
    }
    return m != NULL;
}

static bool validate_egl_image(struct pipe_frontend_screen *fscreen, void *image)
{
    struct v3dm_image *m;
    (void) fscreen;
    simple_mtx_lock(&images_lock);
    for (m = images; m && m != image; m = m->next)
        ;
    simple_mtx_unlock(&images_lock);
    return m != NULL;
}

/* ---- the device ---- */

/* (V3DM$GLThread) called on Mesa's GL thread as it starts; nothing to
   do (dri's adds the thread to its HUD) */
static void set_background_context(struct st_context *st, struct util_queue_monitoring *queue_info)
{
    (void) st;
    (void) queue_info;
}

static int get_param(struct pipe_frontend_screen *fscreen, enum st_manager_param param)
{
    (void) fscreen;
    return param == ST_MANAGER_BROKEN_INVALIDATE;
}

/* Mesa's driver for each kind of GPU module, by the DRM driver name the
   module gives (RISC3D_Info r6, or its DRM_IOCTL_VERSION) */
static struct pipe_screen *create_v3d(int fd, struct pipe_screen_config *config)
{
    return v3d_screen_create(fd, config, NULL);
}

/* (Mesa's vc4 and etnaviv headers clash with v3d's in one file) */
struct renderonly;
struct pipe_screen *vc4_screen_create(int fd, const struct pipe_screen_config *config,
                                      struct renderonly *ro);
static struct pipe_screen *create_vc4(int fd, struct pipe_screen_config *config)
{
    return vc4_screen_create(fd, config, NULL);
}

/* etnaviv: as Mesa's winsys (etnaviv_drm_winsys.c) but on the module's
   file itself, not a dup() of it (it isn't a UnixLib descriptor): the
   first core with 3D, and the first NPU if any */
struct etna_device;
struct etna_gpu;
struct etna_core_info;
struct etna_device *etna_device_new(int fd);
void etna_device_del(struct etna_device *dev);
struct etna_gpu *etna_gpu_new(struct etna_device *dev, unsigned int core);
void etna_gpu_del(struct etna_gpu *gpu);
int etnaviv_riscos_core_is(struct etna_gpu *gpu, int npu);
struct pipe_screen *etna_screen_create(struct etna_device *dev, struct etna_gpu *gpu,
                                       struct etna_gpu *npu, struct renderonly *ro);
static struct pipe_screen *create_etnaviv(int fd, struct pipe_screen_config *config)
{
    struct etna_device *d = etna_device_new(fd);
    struct etna_gpu *gpu = NULL, *npu = NULL;
    unsigned i;
    (void) config;
    if (!d)
        return NULL;
    for (i = 0; (!gpu || !npu) && i < 8; i++) {
        struct etna_gpu *core = etna_gpu_new(d, i);
        if (!core)
            break;
        if (!gpu && etnaviv_riscos_core_is(core, 0))
            gpu = core;
        else if (!npu && etnaviv_riscos_core_is(core, 1))
            npu = core;
        else
            etna_gpu_del(core);
    }
    if (!gpu && !npu) {
        etna_device_del(d);
        return NULL;
    }
    return etna_screen_create(d, gpu, npu, NULL);
}

/* panfrost (20.3.5-30): Mali Midgard and Bifrost (PanRender: the RK3399's
   Mali-T860). Mesa's screen on the module's file itself, not a dup() of it
   (the riscos-mesa patch: the device doesn't own it, v3dm closes it) */
struct pipe_screen *panfrost_create_screen(int fd, const struct pipe_screen_config *config,
                                           struct renderonly *ro);
static struct pipe_screen *create_panfrost(int fd, struct pipe_screen_config *config)
{
    return panfrost_create_screen(fd, config, NULL);
}

/* Touch KB of stack below the caller, so the stack has grown (on RISC OS,
   by ARMEABISupport's abort handler) before RESERVE NOW claims its pages.
   On the Pi with V3DRender 0.49, a program whose stack first needed a new
   page just after a RESERVE NOW that had to claim fresh pages died with
   "ARMEABISupport could not handle an abort" (4 of 4 runs right after
   *V3DRender pool 0; 0 of 4 with 64 KB touched first). Until the cause is
   found: V3DM$ReserveStack <KB>, default 64, 0 off. */
static void __attribute__((noinline)) v3dm_touch_stack(long kb)
{
    volatile char page[4096];
    page[0] = 0;
    page[sizeof page - 1] = 0;
    if (kb > 4)
        v3dm_touch_stack(kb - 4);
    page[1] = 0;                /* not a tail call: each 4 KB stays */
}

static const struct {
    const char *name;
    struct pipe_screen *(*create)(int fd, struct pipe_screen_config *config);
} drivers[] = {
    { "v3d", create_v3d },              /* Raspberry Pi 4 and 400 (V3DRender) */
    { "vc4", create_vc4 },              /* Raspberry Pi 1, 2, 3 and Zero (VC4Render) */
    { "etnaviv", create_etnaviv },      /* i.MX6's Vivante GC2000 and others (EtnaRender) */
    { "panfrost", create_panfrost },    /* RK3399's Mali-T860 and other Malis (PanRender, 20.3.5-30) */
    /* another GPU's module: a row here, and its Mesa driver in build-v3d.sh */
};

/* RISC3D lists a GPU, but the GPU library can't use it: said once on
   stderr, whatever V3DM$Trace says, as the program then draws in software
   with nothing else to show why (RISC3D, 2 Dec 2026: V3DRender couldn't
   make its page table, and two programs fell back silently). Not said
   when there's no GPU at all: software is then the normal case. */
static void v3dm_say_refused(void)
{
    static int said;
    if (said++)
        return;
    fprintf(stderr, "riscos-mesa: drawing in software: %s\n", dev.error);
}

int v3dm_init(void)
{
    struct pipe_screen_config config;
    const char *name;
    unsigned i;
    static int refused;                 /* (20.3.5-30) Mesa refused the GPU: not asked again */
    if (dev.screen)
        return 1;
    if (refused)
        return 0;                       /* (dev.error still says why) */
    name = drm_riscos_device();
    if (!name) {
        snprintf(dev.error, sizeof dev.error, "no GPU: RISC3D isn't loaded, or lists no GPU driver module (DRM device)");
        return 0;
    }
    for (i = 0; i < sizeof drivers / sizeof drivers[0] && strcmp(drivers[i].name, name); i++)
        ;
    if (i == sizeof drivers / sizeof drivers[0]) {
        snprintf(dev.error, sizeof dev.error, "this build has no Mesa driver for the \"%s\" GPU", name);
        v3dm_say_refused();
        return 0;
    }
    dev.kind = i == 0 ? KIND_V3D : i == 1 ? KIND_VC4 : i == 2 ? KIND_ETNAVIV : KIND_PANFROST;
    dev.tiled = dev.kind == KIND_V3D && getenv("V3DM$Tiled") != NULL;
    dev.no_cached = dev.tiled || getenv("V3DM$Uncached") != NULL;
    dev.no_import = dev.tiled || getenv("V3DM$NoImport") != NULL;
    dev.trace = getenv("V3DM$Trace") != NULL;
    dev.keep_depth = getenv("V3DM$KeepDepth") != NULL;
    dev.late_flush = getenv("V3DM$LateFlush") != NULL;
    dev.etna_no_present = getenv("V3DM$NoEtnaPresent") != NULL;
    dev.etna_one_context = getenv("V3DM$EtnaOneContext") != NULL;
    {
        const char *v = getenv("V3DM$EtnaInStep");
        dev.etna_in_step_off = v && v[0] == '0';
        v = getenv("V3DM$EtnaInStepLayout");
        dev.etna_layout = !v ? 0 : (v[0] == 't' || v[0] == 'T') ? 't' : v[0] == '0' ? '0' : 0;
    }
    dev.present_wait = getenv("V3DM$PresentWait") != NULL;
    {
        const char *v = getenv("V3DM$GLSwap");
        dev.gl_swap = !(v && v[0] == '0');
        v = getenv("V3DM$GLSpin");
        dev.gl_spin_ms = v ? atoi(v) : 0;   /* (MWC 0.19 serves the GL thread's requests inside the module's wait) */
        v = getenv("V3DM$GLFrames");
        dev.gl_frames = !v ? 0 : atoi(v) >= 3 ? 3 : 2;
        v = getenv("V3DM$PresentCompute");
        dev.present_compute = v && atoi(v) > 0;
    }
    dev.keep_colour = getenv("V3DM$KeepColour") != NULL;
    {
        const char *v = getenv("V3DM$Overlap");     /* on unless "0" (20.3.5-25test9) */
        dev.overlap = !(v && v[0] == '0');
    }
    dev.fd = drm_riscos_open();
    if (dev.fd < 0) {
        const char *why = drm_riscos_open_error();
        snprintf(dev.error, sizeof dev.error, "the %s GPU's module wouldn't open%s%s", name,
                 why[0] ? ": " : "", why);
        dev.fd = 0;
        v3dm_say_refused();
        return 0;
    }
    /* V3DM_RESERVE / V3DM$Reserve <MB> (V3DRender 0.49 on): the buffer
       memory the program expects to make, claimed from RISC OS now, so its
       first buffers don't wait for pages (about 3 s on a web browser's
       first page load). V3DM_RESERVE, with no $, is the program's own
       environment (UnixLib keeps names without a $ to the program and its
       children), so a program can setenv() it for itself before EGL starts;
       set, it wins, so "0" also turns a system-wide V3DM$Reserve off.
       V3DM$Reserve is the system variable, for a !Run, seen by every GPU
       program started while it's set. An older V3DRender refuses: nothing
       changes. */
    {
        const char *name = "V3DM_RESERVE", *v = getenv(name);
        if (!v)
            v = getenv(name = "V3DM$Reserve");
        long mb = v ? strtol(v, NULL, 10) : 0;
        if (mb > 0) {
            const char *sv = getenv("V3DM$ReserveStack");
            long skb = sv ? strtol(sv, NULL, 10) : 64;
            struct drm_riscos_reserve r;
            if (skb > 0)
                v3dm_touch_stack(skb > 1024 ? 1024 : skb);
            int e;
            memset(&r, 0, sizeof r);
            r.bytes = (uint64_t) (mb > 1024 ? 1024 : mb) << 20;
            r.flags = DRM_RISCOS_RESERVE_NOW;
            e = drmIoctl(dev.fd, DRM_IOCTL_RISCOS_RESERVE, &r) ? errno : 0;
            if (dev.trace || getenv("V3DM$Stats"))
                fprintf(stderr, "v3dm: %s %ld MB: %s, %u KB claimed ahead\n", name, mb,
                        e ? (e == EINVAL || e == ENOTTY ? "not offered (V3DRender before 0.49, or another GPU's module)" : strerror(e)) : "claimed",
                        e ? 0u : (unsigned) r.ready_kb);
        }
    }
    /* (20.3.5-32) panfrost reads its driconf options as the screen is
       made (its core masks: pan_compute_core_mask and
       pan_fragment_core_mask, all cores by default). With none given they
       read as 0 and it refused the GPU (an RK3399, MesaPanTest-4), so
       it gets its own, at their defaults, as Mesa's pipe-loader gives
       them (no drirc is read on RISC OS). The others read none at screen
       creation and are given none, as before */
    if (dev.kind == KIND_PANFROST) {
        driParseOptionInfo(&dev.options_info, panfrost_driconf,
                           sizeof panfrost_driconf / sizeof panfrost_driconf[0]);
        driParseConfigFiles(&dev.options, &dev.options_info, 0, name, NULL, NULL, NULL, 0, NULL, 0);
        dev.options_cache = 1;
    } else {
        driParseOptionInfo(&dev.options_info, NULL, 0);
    }
    memset(&config, 0, sizeof config);
    config.options = &dev.options;
    config.options_info = &dev.options_info;
    dev.screen = drivers[i].create(dev.fd, &config);
    if (!dev.screen) {
        snprintf(dev.error, sizeof dev.error, "Mesa's %s driver refused the GPU module's file", name);
        drm_riscos_close(dev.fd);
        dev.fd = 0;
        v3dm_options_free();
        refused = 1;
        v3dm_say_refused();
        return 0;
    }
    dev.fscreen = CALLOC_STRUCT(pipe_frontend_screen);
    if (!dev.fscreen) {
        snprintf(dev.error, sizeof dev.error, "no memory");
        dev.screen->destroy(dev.screen);
        if (dev.kind == KIND_ETNAVIV || dev.kind == KIND_PANFROST)
            drm_riscos_close(dev.fd);
        dev.screen = NULL;
        dev.fd = 0;
        v3dm_options_free();
        return 0;
    }
    dev.fscreen->screen = dev.screen;
    dev.fscreen->get_param = get_param;
    dev.fscreen->get_egl_image = get_egl_image;
    dev.fscreen->validate_egl_image = validate_egl_image;
    dev.fscreen->set_background_context = set_background_context;
    return 1;
}

void v3dm_shutdown(void)
{
    struct v3dm_image *m;
    if (!dev.screen)
        return;
    /* (20.3.5-30) the images' resources belong to the screen going: freed
       first, and the fence wrapper put back with it */
    simple_mtx_lock(&images_lock);
    while ((m = images) != NULL || (m = images_gone) != NULL) {
        if (m == images)
            images = m->next;
        else
            images_gone = m->next;
        image_free(m);
    }
    simple_mtx_unlock(&images_lock);
    etna_fence_finish = NULL;
    st_screen_destroy(dev.fscreen);
    FREE(dev.fscreen);
    dev.screen->destroy(dev.screen);     /* v3d, vc4: closes the module's file */
    if (dev.kind == KIND_ETNAVIV || dev.kind == KIND_PANFROST)
        drm_riscos_close(dev.fd);        /* (etnaviv's and panfrost's devices don't own it) */
    dev.screen = NULL;
    dev.fscreen = NULL;
    dev.fd = 0;
    dev.present_sync = 0;               /* (a syncobj of the file closed) */
    v3dm_options_free();
}

const char *v3dm_device_name(void)
{
    const char *name = drm_riscos_device();
    unsigned i;
    for (i = 0; name && i < sizeof drivers / sizeof drivers[0]; i++)
        if (!strcmp(drivers[i].name, name))
            return name;
    return NULL;
}

const char *v3dm_device(void)
{
    static char text[64];
    const char *name = drm_riscos_device();
    if (!name)
        return "none";
    snprintf(text, sizeof text, "%s, through RISC3D", name);
    return text;
}

const char *v3dm_renderer(void)
{
    return dev.screen ? dev.screen->get_name(dev.screen) : NULL;
}

/* ---- formats ----
   The first of a list that the driver can use for this kind of buffer.
   (A format v3d's table doesn't know is accepted for the resource but
   stored by the GPU in a colour format: a depth store then never
   finishes. V3DRender found it: Z24_UNORM_S8_UINT, 15 Nov 2026.) */

static enum pipe_format pick_format(const enum pipe_format *list, unsigned bind)
{
    for (; *list != PIPE_FORMAT_NONE; list++)
        if (dev.screen->is_format_supported(dev.screen, *list, PIPE_TEXTURE_2D, 0, 0, bind))
            return *list;
    return PIPE_FORMAT_NONE;
}

static const enum pipe_format colour_formats[] = {
    PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_FORMAT_B8G8R8A8_UNORM, PIPE_FORMAT_NONE
};
/* 16-bit colour (EGL's 5:6:5 configs): red at the top, as the GPU stores
   5:6:5 (V3DRender's present stores it in the screen's own order) */
static const enum pipe_format colour_formats_16[] = {
    PIPE_FORMAT_B5G6R5_UNORM, PIPE_FORMAT_NONE
};
static const enum pipe_format depth_formats[] = {
    PIPE_FORMAT_S8_UINT_Z24_UNORM, PIPE_FORMAT_X8Z24_UNORM, PIPE_FORMAT_Z16_UNORM, PIPE_FORMAT_NONE
};

/* ---- contexts ---- */

/* V3DM$GLThread (a test, off by default): Mesa's glthread. The
   program's GL calls are recorded and carried out by a thread of Mesa's
   own, so drawing (validation, state, the GPU's command lists) overlaps
   the program's next work. 1: that thread asks for a Multicore (MWC)
   worker core, where UnixLib 5.0.3.13 and MWC are there (with no MWC it
   shares core 0); 2: it stays on core 0. Its GPU waits are polled while
   it's on a worker (drm_riscos_poll_waits). Everything here that uses
   the context itself first waits for the thread to catch up
   (gt_finish). */
extern int riscos_mesa_thread_on_worker;        /* (c11/impl/threads_posix.c) */
extern int pthread_attr_setmwc_np(pthread_attr_t *attr, int on) __attribute__((weak));  /* (UnixLib 5.0.3.13) */
static int glthread_mode = -1;
static int glthread_used;               /* a context has one */

/* (version 18) what the contexts made from now on ask for: 0 no GL thread;
   2 or 3 one, with that many colour buffers (V3DM$GLFrames). Only on an
   MWC worker core: without the MWC module none is started, as on one core
   the two threads would only take turns. V3DM$GLThread, if it's set, is
   the user's choice and counts instead. */
static int glthread_asked;

void v3dm_gl_thread(int buffers)
{
    glthread_asked = buffers <= 0 ? 0 : buffers >= 3 ? 3 : 2;
}

int v3dm_has_gl_thread(v3dm_context *c)
{
    return c && c->st && c->st->ctx->GLThread.enabled;
}

static void glthread_start(v3dm_context *c)
{
    int mode;
    struct gl_context *ctx = c->st->ctx;
    static int said;
    if (glthread_mode < 0) {
        const char *v = getenv("V3DM$GLThread");
        glthread_mode = v && *v ? atoi(v) : 0;
        if (glthread_mode < 0 || glthread_mode > 2)
            glthread_mode = 0;
        if (!v || !*v)
            glthread_mode = 3;          /* (not set: as the program asks) */
    }
    mode = glthread_mode == 3 ? glthread_asked && pthread_attr_setmwc_np && drm_riscos_mwc() : glthread_mode;
    c->gl_frames = dev.gl_frames ? dev.gl_frames : glthread_mode == 3 && glthread_asked ? glthread_asked : 2;
    if (!mode)
        return;
    /* (20.3.5-30) riscos_mesa_thread_on_worker is one flag for every
       context: set, consumed by thrd_create and read back under a lock, so
       two contexts made at once on different threads can't mix them */
    static simple_mtx_t start_lock = SIMPLE_MTX_INITIALIZER;
    int on_worker;
    simple_mtx_lock(&start_lock);
    riscos_mesa_thread_on_worker = mode == 1;
    _mesa_glthread_init(ctx);
    on_worker = riscos_mesa_thread_on_worker < 0;
    riscos_mesa_thread_on_worker = 0;
    simple_mtx_unlock(&start_lock);
    if (ctx->GLThread.enabled)
        glthread_used = 1;
    if (ctx->GLThread.enabled && on_worker) {
        c->gl_thread = (unsigned long) ctx->GLThread.queue.threads[0];
        drm_riscos_poll_waits(c->gl_thread, 1);
    }
    if (glthread_mode != 3 && !said++)  /* (a test switch says what it did; a program asks: v3dm_has_gl_thread) */
        fprintf(stderr, "riscos-mesa: V3DM$GLThread %d (up to %u batches queued, V3DM$GLQueue; swaps %s, %d colour buffers,"
                " V3DM$GLFrames; waits %s, V3DM$GLSpin): %s\n", glthread_mode,
                ctx->GLThread.enabled ? (unsigned) ctx->GLThread.queue.max_jobs : 0u,
                dev.gl_swap ? "don't wait for the GL thread" : "wait for the GL thread (V3DM$GLSwap 0)", c->gl_frames,
                dev.gl_spin_ms > 0 ? "polled from user mode" : "in the GPU module (MWC 0.19 serves inside them)",
                !ctx->GLThread.enabled ? "Mesa's GL thread isn't available" :
                on_worker ? "GL calls on their own thread, asked for an MWC worker core" :
                mode == 1 ? "GL calls on their own thread, on core 0 (UnixLib has no MWC)" :
                "GL calls on their own thread, on core 0");
}

/* V3DM$GLThread: a line every 5 s on where the time went, from the
   frames' ends (drm_riscos_gt: the GL thread's batches and GPU
   requests, the program's thread's waits for it) */
static int getenv_stats(void)           /* (V3DM$Stats, asked once) */
{
    static int on = -1;
    if (on < 0)
        on = getenv("V3DM$Stats") != NULL;
    return on;
}

static void gt_report(v3dm_context *c)
{
    static unsigned long long since;
    static unsigned frames;
    unsigned long long now;
    struct drm_riscos_gt_stats g;
    if (glthread_mode == 3 && !getenv_stats())
        return;                         /* (a program's own: the lines only with V3DM$Stats) */
    double f, ms = 1e-6;
    if (!c->st->ctx->GLThread.enabled)
        return;
    now = drm_riscos_now_ns();
    if (!since) {
        since = now;
        memset(&drm_riscos_gt, 0, sizeof drm_riscos_gt);
        return;
    }
    frames++;
    if (now - since < 5000000000ull)
        return;
    g = drm_riscos_gt;
    memset(&drm_riscos_gt, 0, sizeof drm_riscos_gt);
    f = frames;
    fprintf(stderr, "V3DM$GLThread: %.1f s, %u frames (%.1f a second), a frame:\n", (now - since) / 1e9, frames,
            frames / ((now - since) / 1e9));
    fprintf(stderr, "V3DM$GLThread:   GL thread ran %.1f batches in %.2f ms; of that, GPU requests %.2f ms:"
            " busy checks %.1f (%.2f ms), waits %.1f (%.2f ms, %.1f checks), submits %.1f (%.2f ms), others %.1f (%.2f ms)\n",
            g.gt_batches / f, g.gt_batch_ns * ms / f,
            (g.req_ns[0] + g.req_ns[1] + g.req_ns[2] + g.req_ns[3]) * ms / f,
            g.req_n[0] / f, g.req_ns[0] * ms / f, g.req_n[1] / f, g.req_ns[1] * ms / f, g.polls / f,
            g.req_n[2] / f, g.req_ns[2] * ms / f, g.req_n[3] / f, g.req_ns[3] * ms / f);
    fprintf(stderr, "V3DM$GLThread:   program's thread waited %.2f ms with the queue full (%.1f times) and %.2f ms at syncs"
            " (%.1f), then ran %.1f batches itself in %.2f ms\n",
            g.app_full_ns * ms / f, g.app_fulls / f, g.app_sync_ns * ms / f, g.app_syncs / f,
            g.app_batches / f, g.app_batch_ns * ms / f);
    if (g.app_swaps)
        fprintf(stderr, "V3DM$GLThread:   at the swaps it waited %.2f ms for the frame before (%.1f swaps), and %.2f ms for its"
                " presents (%.1f; V3DM$GLSpin %d)\n",
                g.app_swap_ns * ms / f, g.app_swaps / f, g.app_present_ns * ms / f, g.app_presents / f, dev.gl_spin_ms);
    if (g.swap_checks && g.end_checks)
        fprintf(stderr, "V3DM$GLThread:   at the swaps the GL thread had %.1f batches still to run (about %.1f ms of"
                " its work); as it ended frames, the GPU still had our last job %.0f%% of the time\n",
                (double) g.swap_backlog / g.swap_checks,
                g.gt_batches ? (double) g.swap_backlog / g.swap_checks * g.gt_batch_ns / g.gt_batches / 1e6 : 0.0,
                100.0 * g.end_busy / g.end_checks);
    if (g.jobs)
        fprintf(stderr, "V3DM$GLThread:   jobs %.1f; their binning waited for the last job in %.1f (vertex textures"
                " the GPU wrote, or indirect draws), and was let run beside it in %.1f (vertex textures the GPU never"
                " wrote; V3DM$BinWait 1: Mesa's rule, waits)\n",
                g.jobs / f, g.bin_wait_jobs / f, g.bin_free_jobs / f);
    {
        char line[256];
        int i, k = 0;
        line[0] = 0;
        for (i = 0; i < 8 && g.why[i].what && k < (int) sizeof line; i++)
            k += snprintf(line + k, k < (int) sizeof line ? sizeof line - k : 0, "%s %s %.1f (%.2f ms)",
                          i ? "," : "", g.why[i].what, g.why[i].n / f, g.why[i].ns * ms / f);
        if (i)
            fprintf(stderr, "V3DM$GLThread:   its waits were for:%s\n", line);
    }
    since = now;
    frames = 0;
}

/* the GL thread (if any) has done everything recorded for c */
static void gt_finish(v3dm_context *c)
{
    if (c && c->st && c->st->ctx->GLThread.enabled)
        _mesa_glthread_finish(c->st->ctx);
}

/* and for the context current in this thread */
static void gt_finish_current(void)
{
    struct st_context *st;
    if (glthread_used && (st = st_api_get_current()) != NULL && st->ctx->GLThread.enabled)
        _mesa_glthread_finish(st->ctx);
}

v3dm_context *v3dm_create(int api, int major, int minor, int depth, v3dm_context *share)
{
    return v3dm_create_format(api, major, minor, depth, share, 32);
}

v3dm_context *v3dm_create_format(int api, int major, int minor, int depth, v3dm_context *share,
                                 int colour_bits)
{
    struct st_context_attribs attribs;
    enum st_context_error err;
    v3dm_context *c;
    if (!v3dm_init())
        return NULL;
    c = CALLOC_STRUCT(v3dm_context);
    if (!c)
        return NULL;
    c->visual.color_format = pick_format(colour_bits == 16 ? colour_formats_16 : colour_formats,
                                         PIPE_BIND_RENDER_TARGET);
    c->visual.depth_stencil_format = depth ? pick_format(depth_formats, PIPE_BIND_DEPTH_STENCIL)
                                           : PIPE_FORMAT_NONE;
    if (c->visual.color_format == PIPE_FORMAT_NONE) {
        snprintf(dev.error, sizeof dev.error, "the GPU offers no %s render target",
                 colour_bits == 16 ? "RGB565" : "RGBA8");
        FREE(c);
        return NULL;
    }
    c->visual.accum_format = PIPE_FORMAT_NONE;
    c->visual.buffer_mask = ST_ATTACHMENT_FRONT_LEFT_MASK | ST_ATTACHMENT_BACK_LEFT_MASK |
                            (depth ? ST_ATTACHMENT_DEPTH_STENCIL_MASK : 0);
    memset(&attribs, 0, sizeof attribs);
    attribs.profile = api == V3DM_API_GLES1 ? API_OPENGLES :
                      api == V3DM_API_GLES2 ? API_OPENGLES2 : API_OPENGL_COMPAT;
    attribs.major = major;
    attribs.minor = minor;
    attribs.visual = c->visual;
    /* share: the objects (textures, buffers, programs...) of another
       context, which may be current in another thread */
    c->st = st_api_create_context(dev.fscreen, &attribs, &err, share ? share->st : NULL);
    if (!c->st) {
        snprintf(dev.error, sizeof dev.error, "st_api_create_context failed (%d)", (int) err);
        FREE(c);
        return NULL;
    }
    c->st->frontend_context = c;
    util_queue_fence_init(&c->gs_ended);
    glthread_start(c);
    return c;
}

/* the GPU has finished drawing into b's colour buffer (it is mapped and
   unmapped for reading: v3d flushes the jobs writing it and waits) */
static int fb_finish(v3dm_context *c, struct v3dm_buffer *b)
{
    struct pipe_context *pipe = c->st->pipe;
    struct pipe_resource *res = b ? b->textures[b->main] : NULL;
    struct pipe_transfer *t = NULL;
    struct pipe_box box;
    if (!res)
        return -1;
    if (dev.trace)
        fprintf(stderr, "v3dm: finish frame %p (into %p)\n", (void *) b, b->target);
    st_context_flush(c->st, 0, NULL, NULL, NULL);
    u_box_2d(0, 0, 1, 1, &box);
    if (!pipe->texture_map(pipe, res, 0, PIPE_MAP_READ, &box, &t))
        return -1;
    pipe->texture_unmap(pipe, t);
    return 0;
}

static int fb_fits(const struct v3dm_buffer *b, unsigned w, unsigned h, void *target, int row_bytes,
                   int tiled)
{
    return b && b->width == w && b->height == h && b->requested == target &&
           (!target || b->target_row_bytes == row_bytes) && b->tiled == (!target && tiled);
}

/* The frame c->fb was, kept as a spare (the oldest spare goes) */
static struct v3dm_buffer *fb_keep(v3dm_context *c, struct v3dm_buffer *b)
{
    struct v3dm_buffer *gone = c->spare[V3DM_SPARE_FBS - 1];
    unsigned i;
    for (i = V3DM_SPARE_FBS - 1; i > 0; i--)
        c->spare[i] = c->spare[i - 1];
    c->spare[0] = b;
    return gone;
}

int v3dm_make_current(v3dm_context *c, unsigned width, unsigned height)
{
    struct v3dm_buffer *gone = NULL, *dropped = NULL;
    unsigned i;
    int ok;
    if (c && c->st->ctx->GLThread.enabled && st_api_get_current() == c->st &&
        fb_fits(c->fb, width, height, c->target, c->target_row_bytes, c->tiled))
        return 1;                       /* (V3DM$GLThread: nothing changes, and no wait for the GL thread) */
    gt_finish_current();
    if (!c)
        return st_api_make_current(NULL, NULL, NULL);
    gt_finish(c);
    if (!fb_fits(c->fb, width, height, c->target, c->target_row_bytes, c->tiled)) {
        struct v3dm_buffer *b = NULL;
        for (i = 0; i < V3DM_SPARE_FBS && !b; i++)
            if (fb_fits(c->spare[i], width, height, c->target, c->target_row_bytes, c->tiled)) {
                b = c->spare[i];
                for (; i + 1 < V3DM_SPARE_FBS; i++)
                    c->spare[i] = c->spare[i + 1];
                c->spare[V3DM_SPARE_FBS - 1] = NULL;
            }
        if (!b) {
            b = fb_create(&c->visual, width, height, c->target, c->target_row_bytes, c->tiled);
            if (!b)
                return 0;
            fb_make(b, b->main);        /* now: whether it draws into c->target is known */
            if (dev.trace)
                fprintf(stderr, "v3dm: new frame %p %ux%u, into %p\n", (void *) b, width, height, b->target);
        } else if (dev.trace) {
            fprintf(stderr, "v3dm: frame %p %ux%u again, into %p\n", (void *) b, width, height, b->target);
        }
        /* (20.3.5-30) a frame drawn into the caller's memory isn't kept as
           a spare: that memory may be freed or moved once the frame stops
           being the current one, and a spare would keep the GPU's import
           of it (and could be matched again, by address, to new memory
           there) */
        if (c->fb && c->fb->target)
            dropped = c->fb;
        else if (c->fb)
            gone = fb_keep(c, c->fb);
        c->fb = b;
    }
    ok = st_api_make_current(c->st, &c->fb->base, &c->fb->base);
    if (dropped) {
        fb_finish(c, dropped);          /* nothing more goes into the caller's memory */
        fb_destroy(dropped);
    }
    if (gone) {
        if (gone->target)
            fb_finish(c, gone);         /* nothing more goes into the caller's memory */
        fb_destroy(gone);
    }
    return ok;
}

/* Every frame that draws into the caller's memory finished and let go
   (the caller is about to free or move some of it) */
static void drop_targets(v3dm_context *c)
{
    unsigned i, j;
    if (c->fb && c->fb->target)
        fb_finish(c, c->fb);
    for (i = j = 0; i < V3DM_SPARE_FBS; i++) {
        struct v3dm_buffer *b = c->spare[i];
        c->spare[i] = NULL;
        if (b && b->target) {
            fb_finish(c, b);
            fb_destroy(b);
        } else if (b) {
            c->spare[j++] = b;
        }
    }
}

int v3dm_draw_into(v3dm_context *c, void *pixels, int row_bytes, unsigned width, unsigned height)
{
    if (!c)
        return 0;
    gt_finish(c);
    if (!pixels)
        drop_targets(c);
    c->target = pixels;
    c->target_row_bytes = pixels ? row_bytes : 0;
    c->tiled = 0;
    if (!v3dm_make_current(c, width, height))
        return 0;
    return pixels && c->fb->target == pixels;
}

int v3dm_draw_tiled(v3dm_context *c, int on, unsigned width, unsigned height)
{
    if (!c || (on && dev.kind == KIND_VC4))
        return 0;                       /* (V3DRender and EtnaRender show the GPU's own
                                           buffers; VC4Render has no present) */
    gt_finish(c);
    if (on && c->target)
        drop_targets(c);
    if (on)
        c->target = NULL, c->target_row_bytes = 0;
    c->tiled = on != 0;
    return v3dm_make_current(c, width, height);
}

/* the DRM fourcc of a colour buffer's format, for V3DRender's present;
   0 if it has none */
static uint32_t present_fourcc(enum pipe_format f)
{
    switch (f) {
    case PIPE_FORMAT_R8G8B8A8_UNORM: case PIPE_FORMAT_R8G8B8A8_SRGB: return DRM_FORMAT_ABGR8888;
    case PIPE_FORMAT_R8G8B8X8_UNORM: case PIPE_FORMAT_R8G8B8X8_SRGB: return DRM_FORMAT_XBGR8888;
    case PIPE_FORMAT_B8G8R8A8_UNORM: case PIPE_FORMAT_B8G8R8A8_SRGB: return DRM_FORMAT_ARGB8888;
    case PIPE_FORMAT_B8G8R8X8_UNORM: case PIPE_FORMAT_B8G8R8X8_SRGB: return DRM_FORMAT_XRGB8888;
    case PIPE_FORMAT_B5G6R5_UNORM: return DRM_FORMAT_RGB565;
    default: return 0;
    }
}

/* V3DRender 0.31: the current frame copied by the GPU into the screen's
   rectangles (6 ints each: dst_x, dst_y, width, height, src_x, src_y),
   waiting until it's stored. n 0: only whether it would be taken. 0, or
   -errno (ENOTTY: not offered) */
/* c's frame scaled by the GPU to width x height (c->scaled, made or
   remade at that size): nearest when both are whole multiples of the
   frame's, else bilinear. The scaled frame, or NULL (couldn't be made) */
static struct pipe_resource *scale_frame(v3dm_context *c, struct pipe_resource *res,
                                         unsigned width, unsigned height)
{
    struct pipe_context *pipe = c->st->pipe;
    struct pipe_blit_info bi;
    if (!c->scaled || c->scaled->width0 != width || c->scaled->height0 != height ||
        c->scaled->format != res->format) {
        struct pipe_resource t;
        pipe_resource_reference(&c->scaled, NULL);
        memset(&t, 0, sizeof t);
        t.target = PIPE_TEXTURE_2D;
        t.format = res->format;
        t.width0 = width;
        t.height0 = height;
        t.depth0 = 1;
        t.array_size = 1;
        t.bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW;
        c->scaled = dev.screen->resource_create(dev.screen, &t);
        if (!c->scaled)
            return NULL;
    }
    memset(&bi, 0, sizeof bi);
    bi.src.resource = res;
    bi.src.format = res->format;
    u_box_2d(0, 0, res->width0, res->height0, &bi.src.box);
    bi.dst.resource = c->scaled;
    bi.dst.format = c->scaled->format;
    u_box_2d(0, 0, width, height, &bi.dst.box);
    bi.mask = PIPE_MASK_RGBA;
    bi.filter = width % res->width0 == 0 && height % res->height0 == 0
                ? PIPE_TEX_FILTER_NEAREST : PIPE_TEX_FILTER_LINEAR;
    pipe->blit(pipe, &bi);
    return c->scaled;
}

int v3dm_present(v3dm_context *c, const int *rects, unsigned n)
{
    return v3dm_present_scaled(c, rects, n, 0, 0);
}

/* the present's request for a source (res: its colour buffer), or
   -EINVAL if it can't be presented (small frames in other tilings, or a
   format it has no fourcc for: plotted) */
static int present_source(struct drm_riscos_present *p, struct pipe_resource *res)
{
    struct v3d_resource *rsc = v3d_resource(res);
    const struct v3d_resource_slice *sl = &rsc->slices[0];
    p->handle = rsc->bo->handle;
    p->format = present_fourcc(res->format);
    p->width = res->width0;
    p->height = res->height0;
    switch (sl->tiling) {
    case V3D_TILING_UIF_NO_XOR:
        p->flags = DRM_RISCOS_PRESENT_SRC_UIF;
        p->uif_height_or_stride = sl->padded_height;
        break;
    case V3D_TILING_UIF_XOR:
        p->flags = DRM_RISCOS_PRESENT_SRC_UIF | DRM_RISCOS_PRESENT_SRC_UIF_XOR;
        p->uif_height_or_stride = sl->padded_height;
        break;
    case V3D_TILING_RASTER:
        p->uif_height_or_stride = sl->stride;
        break;
    default:
        return -EINVAL;
    }
    return p->format ? 0 : -EINVAL;
}

/* V3DRender 0.38 scales in the present itself (DRM_RISCOS_PRESENT_SCALE):
   asked once (a test, no rectangles), V3DM$NoScale: never (our blit, to
   compare). 1, or 0 */
static int present_scales(void)
{
    static int known = -1;
    if (known < 0) {
        struct drm_riscos_present t;
        memset(&t, 0, sizeof t);
        t.flags = DRM_RISCOS_PRESENT_SRC_UIF | DRM_RISCOS_PRESENT_SCALE;
        t.scaled_width = t.scaled_height = 1;
        known = !getenv("V3DM$NoScale") && !drmIoctl(dev.fd, DRM_IOCTL_RISCOS_PRESENT_SCALED, &t);
    }
    return known;
}

/* V3DM$PresentCompute 1 (a test): an unscaled present of a UIF frame sent
   as a 1:1 bilinear "scaled" one, which V3DRender (0.38 on) copies on the
   compute engine. A plain present's copy is a render job, run in order
   behind whatever render job is queued or running: with the GL thread,
   the next frame's (0 A.D.: 10 ms of the present's 11-13, with two
   colour buffers or three). At 1:1 bilinear samples each pixel's own
   centre: the same pixels. 1: p changed (and *request), 0: as it was */
static int present_on_compute(struct drm_riscos_present *p, const struct pipe_resource *res,
                              unsigned long *request)
{
    static int said;
    if (!dev.present_compute || !(p->flags & DRM_RISCOS_PRESENT_SRC_UIF) || !present_scales())
        return 0;
    if (!said) {
        said = 1;
        fprintf(stderr, "riscos-mesa: V3DM$PresentCompute 1: presents copied by the GPU's compute engine, "
                "not in the render queue\n");
    }
    p->flags |= DRM_RISCOS_PRESENT_SCALE | DRM_RISCOS_PRESENT_LINEAR;
    p->scaled_width = res->width0;
    p->scaled_height = res->height0;
    *request = DRM_IOCTL_RISCOS_PRESENT_SCALED;
    return 1;
}

/* (and back, when V3DRender refuses it) */
static void present_on_render(struct drm_riscos_present *p, unsigned long *request)
{
    p->flags &= ~(DRM_RISCOS_PRESENT_SCALE | DRM_RISCOS_PRESENT_LINEAR);
    p->scaled_width = p->scaled_height = 0;
    *request = DRM_IOCTL_RISCOS_PRESENT;
}

/* V3DM$GLThread's swaps (V3DM$GLSwap 0: as without the GL thread).
   The program's thread doesn't wait at the swap for the GL thread to
   finish the frame: the frame's end (sending its jobs to the GPU, the two
   colour buffers changing places) is queued on the GL thread after the
   frame's calls (gs_end_frame), and the swap shows the frame before,
   which that thread ended at the last swap. So the program makes the next
   frame while the GL thread draws this one: a frame later on screen, as
   overlapped frames are (and in place of them, for these swaps).
   Only for a frame the GPU presents whole (v3dm_end_frame_shown with
   overlap); anything else waits for the GL thread as before. */
static void flush_kept_drawing(v3dm_context *c);

/* on the GL thread: the end of the frame just drawn */
static void gs_end_frame(void *cv)
{
    v3dm_context *c = cv;
    struct v3dm_buffer *b = c->fb;
    struct pipe_context *pipe = c->st->pipe;
    struct pipe_resource *t;
    flush_kept_drawing(c);
    if (!dev.keep_depth && pipe->invalidate_resource && b->textures[ST_ATTACHMENT_DEPTH_STENCIL])
        pipe->invalidate_resource(pipe, b->textures[ST_ATTACHMENT_DEPTH_STENCIL]);
    {
        /* (V3DM$GLThread's lines) does the GPU still have our last job as
           this frame's go to it? If so, its bin can run beside that job's
           render; if not, the GPU has been waiting for this frame */
        struct v3d_context *v3d = dev.kind == KIND_V3D ? v3d_context(pipe) : NULL;
        if (v3d && v3d->out_sync) {
            drm_riscos_wait_for("frame-end check");
            drm_riscos_gt.end_checks++;
            if (drmSyncobjWait(dev.fd, &v3d->out_sync, 1, 0, 0, NULL))
                drm_riscos_gt.end_busy++;
        }
    }
    st_context_flush(c->st, 0, NULL, NULL, NULL);       /* (its jobs to the GPU) */
    pipe_resource_reference(&c->gs_ready, b->textures[b->main]);
    t = b->textures[b->main];
    if (b->third) {
        /* V3DM$GLFrames 3: this frame joins the ones waiting to be shown,
           and the next goes into the buffer of the three that's neither
           waiting nor being drawn into (shown at a swap, and presented
           before the program recorded any of the next frame's calls) */
        struct pipe_resource *f, *rest;
        if (c->gs_nq < 2)
            pipe_resource_reference(&c->gs_q[c->gs_nq++], t);
        if (b->other != c->gs_q[0] && b->other != c->gs_q[1])
            f = b->other, rest = b->third;
        else
            f = b->third, rest = b->other;
        b->textures[b->main] = f;
        b->other = t;
        b->third = rest;
    } else {
        /* the next frame into the other buffer (shown at the last swap: the
           program's thread had presented it before it recorded any of the
           next frame's calls); its old contents are undefined to the program */
        b->textures[b->main] = b->other;
        b->other = t;
    }
    if (pipe->invalidate_resource && !dev.keep_colour)
        pipe->invalidate_resource(pipe, b->textures[b->main]);
    p_atomic_inc(&b->base.stamp);
    st_context_invalidate_state(c->st, ST_INVALIDATE_FB_STATE);
    util_queue_fence_signal(&c->gs_ended);
}

/* on the program's thread: the frame before has ended. Waited for in
   user mode, reading the fence, rather than asleep in UnixLib's
   pthread_cond_wait: that sleeps core 0 in a SWI (MWC_Core0Wait), and
   a SWI the GL thread forwards from its worker meanwhile (a GPU busy
   check, as it ends that very frame) isn't served until the sleep ends,
   so each held the other up: 2 a frame waited 1-10 ms in 0 A.D.'s fight
   (MWC 0.16's counts). In user mode the forwarded SWI's callback runs at
   once. Up to V3DM$GLSpin ms (0, the default: asleep as before), then asleep. */
static void gs_wait_ended(v3dm_context *c)
{
    unsigned long long t0 = drm_riscos_now_ns();
    if (dev.gl_spin_ms > 0) {
        unsigned long long end = t0 + (unsigned long long) dev.gl_spin_ms * 1000000;
        unsigned n = 0;
        while (!*(volatile int *) &c->gs_ended.signalled)
            if (!(++n & 255) && drm_riscos_now_ns() > end)
                break;
    }
    /* Waited for by the job that runs it: at the program's exit Mesa stops
       the GL thread and drops the work it had left, gs_end_frame with it,
       and only the jobs' own fences are signalled. A swap after that (from
       a function given to atexit before GL started) waited for ever. (The
       job's place may be another's by now: then it has been run) */
    if (c->gs_job && !util_queue_fence_is_signalled(&c->gs_ended)) {
        util_queue_fence_wait(c->gs_job);
        if (!util_queue_fence_is_signalled(&c->gs_ended)) {
            if (dev.trace)
                fprintf(stderr, "v3dm: the GL thread has stopped: the frame isn't ended\n");
            util_queue_fence_signal(&c->gs_ended);
        }
    }
    util_queue_fence_wait(&c->gs_ended);        /* (and its lock: the GL thread's writes are seen) */
    drm_riscos_gt.app_swap_ns += drm_riscos_now_ns() - t0;
    drm_riscos_gt.app_swaps++;
}

/* on the program's thread, at the swap */
static void gs_end_frame_shown(v3dm_context *c)
{
    struct v3dm_buffer *b = c->fb;
    gt_report(c);
    if (b->rotated || c->unflushed || !b->other || (c->gl_frames >= 3 && !b->third)) {
        /* from frames overlapped without the GL thread (or the first):
           with the GL thread idle, as those did */
        gt_finish(c);
        if (c->unflushed) {
            st_context_flush(c->st, 0, NULL, NULL, NULL);
            c->unflushed = 0;
        }
        b->rotated = 0;
        pipe_resource_reference(&b->show, NULL);
        pipe_resource_reference(&c->gs_q[0], NULL);
        pipe_resource_reference(&c->gs_q[1], NULL);
        c->gs_nq = 0;
        if (!b->other) {
            struct pipe_resource t = *b->textures[b->main];
            pipe_reference_init(&t.reference, 1);
            t.screen = dev.screen;
            t.next = NULL;
            b->other = dev.screen->resource_create(dev.screen, &t);
            if (!b->other) {
                v3dm_end_frame(c);
                return;
            }
        }
        if (c->gl_frames >= 3 && !b->third) {
            struct pipe_resource t = *b->textures[b->main];
            pipe_reference_init(&t.reference, 1);
            t.screen = dev.screen;
            t.next = NULL;
            b->third = dev.screen->resource_create(dev.screen, &t);    /* (NULL: two, as by default) */
        }
    }
    gs_wait_ended(c);                           /* the frame before has ended */
    if (b->third) {
        /* V3DM$GLFrames 3: the older of the two ended frames waiting (the
           only one at the start), so its GPU work had a whole frame more
           to finish and the present rarely waits for it */
        pipe_resource_reference(&c->gs_show, c->gs_nq ? c->gs_q[0] : NULL);
        if (c->gs_nq >= 2) {
            pipe_resource_reference(&c->gs_q[0], NULL);
            c->gs_q[0] = c->gs_q[1];
            c->gs_q[1] = NULL;
            c->gs_nq = 1;
        }
    } else
        pipe_resource_reference(&c->gs_show, c->gs_ready);  /* (NULL at the first: shown when ended) */
    util_queue_fence_reset(&c->gs_ended);
    drm_riscos_gt.swap_backlog += (unsigned) p_atomic_read(&c->st->ctx->GLThread.queue.num_queued);
    drm_riscos_gt.swap_checks++;
    _mesa_glthread_riscos_call(c->st->ctx, gs_end_frame, c);
    {
        struct glthread_state *gt = &c->st->ctx->GLThread;
        c->gs_job = gt->enabled ? &gt->batches[gt->last].fence : NULL;
    }
    c->gs_started = 1;
    c->gs_async = 1;
    if (dev.trace)
        fprintf(stderr, "v3dm: GL thread swap: showing %p, the frame just recorded ends on the GL thread\n",
                (void *) c->gs_show);
}

/* the present's wait for its copy (and so for the frame's own GPU jobs,
   which it follows), on the program's thread. Polled from user mode, as
   gs_wait_ended: the GPU module waits for the GPU in a SWI (V3DRender's
   WFI), and while core 0 is in a SWI no request the GL thread forwards
   from its worker is served; the GL thread, held up so, ended the next
   frame late, so its jobs reached the GPU late, so the next present
   waited longer (0 A.D.'s swap 17 ms with the GL thread, 1.5 without;
   MWC 0.18 found core 0 in V3DRender's wait). Each poll asks with no
   time to wait and returns to user mode, where forwarded requests are
   served. Up to V3DM$GLSpin ms (0: waits in the module as before). */
static int gs_wait_presented(void)
{
    unsigned long long t0 = drm_riscos_now_ns();
    int r;
    if (dev.gl_spin_ms > 0) {
        unsigned long long end = t0 + (unsigned long long) dev.gl_spin_ms * 1000000;
        while ((r = drmSyncobjWait(dev.fd, &dev.present_sync, 1, 0, 0, NULL)) == -ETIME)
            if (drm_riscos_now_ns() > end)
                break;
    }
    r = drmSyncobjWait(dev.fd, &dev.present_sync, 1, INT64_MAX, 0, NULL);
    drm_riscos_gt.app_present_ns += drm_riscos_now_ns() - t0;
    drm_riscos_gt.app_presents++;
    return r;
}

/* the present for those: the frame before (this swap), or the newest
   ended (a redraw) */
static int gs_present(v3dm_context *c, const int *rects, unsigned n, unsigned width, unsigned height)
{
    struct drm_riscos_present p;
    struct pipe_resource *res;
    unsigned long request = DRM_IOCTL_RISCOS_PRESENT;
    unsigned done = 0;
    int scaled, compute = 0;
    if (c->gs_async) {
        if (!c->gs_show) {              /* the first: wait for it to end */
            gs_wait_ended(c);
            pipe_resource_reference(&c->gs_show, c->gs_ready);
        }
        res = c->gs_show;
    } else {
        gt_finish(c);
        res = c->gs_ready;
    }
    if (width > V3D_MAX_IMAGE_DIMENSION || height > V3D_MAX_IMAGE_DIMENSION)
        return -EINVAL;
    if (!res)
        return n ? -ENOENT : 0;
    memset(&p, 0, sizeof p);
    if (present_source(&p, res))
        return -EINVAL;
    if (!n)
        return drmIoctl(dev.fd, DRM_IOCTL_RISCOS_PRESENT, &p) ? -errno : 0;
    scaled = width && height && (width != res->width0 || height != res->height0);
    if (!scaled)
        compute = present_on_compute(&p, res, &request);
    else if ((p.flags & DRM_RISCOS_PRESENT_SRC_UIF) && present_scales()) {
        p.flags |= DRM_RISCOS_PRESENT_SCALE;
        if (width % res->width0 || height % res->height0)
            p.flags |= DRM_RISCOS_PRESENT_LINEAR;
        p.scaled_width = width;
        p.scaled_height = height;
        request = DRM_IOCTL_RISCOS_PRESENT_SCALED;
    } else {
        gt_finish(c);                   /* (our blit uses the context: the GL thread idle) */
        res = scale_frame(c, res, width, height);
        if (!res)
            return -ENOMEM;
        memset(&p, 0, sizeof p);
        if (present_source(&p, res))
            return -EINVAL;
        st_context_flush(c->st, 0, NULL, NULL, NULL);   /* (the blit's jobs) */
    }
    if (!dev.present_sync && drmSyncobjCreate(dev.fd, 0, &dev.present_sync))
        return -errno;
    p.out_sync = dev.present_sync;
    while (done < n) {
        unsigned k = n - done > present_max_rects() ? present_max_rects() : n - done;
        p.rect_count = k;
        p.rects = (uintptr_t) (rects + 6 * done);
        if (drmIoctl(dev.fd, request, &p)) {
            int e = errno;
            if (!done && e == EINVAL && compute) {
                present_on_render(&p, &request);    /* (V3DM$PresentCompute: refused, so as usual) */
                compute = 0;
                continue;
            }
            if (!done && e == EINVAL && (p.flags & DRM_RISCOS_PRESENT_SCALE)) {
                gt_finish(c);
                res = scale_frame(c, res, width, height);
                memset(&p, 0, sizeof p);
                if (!res || present_source(&p, res))
                    return -EINVAL;
                st_context_flush(c->st, 0, NULL, NULL, NULL);
                p.out_sync = dev.present_sync;
                request = DRM_IOCTL_RISCOS_PRESENT;
                continue;
            }
            return done ? -EIO : -e;
        }
        done += k;
    }
    if (gs_wait_presented())
        return -EIO;
    return 0;
}

/* EtnaRender 0.06's present (V3DRender's 'R' 4, its own source layouts,
   and the etnaviv fence written back in out_sync: the request with
   _IOC_READ). Not scaled: EtnaRender refuses SCALE, so a scaled surface
   is plotted (and the test for a scaled present says -ENOTTY). Older
   EtnaRenders refuse it, and the frame is plotted as before. */
#define DRM_IOCTL_RISCOS_PRESENT_FENCE \
  _IOC (_IOC_READ | _IOC_WRITE, DRM_RISCOS_BASE, 0x04, sizeof (struct drm_riscos_present))

/* (20.3.5-32) RISC3D 0.17's caps, where RISC3D and the driver give them
   (drm_riscos_gpu_caps); 0.16's rules otherwise. */
/* the grid the GPU copies in full (EtnaRender: 16 x 4, the resolve
   engine's blocks; powers of two only, else 16 x 4 as before) */
static void present_grid(unsigned *gx, unsigned *gy)
{
    struct drm_riscos_gpu_caps c;
    *gx = 16;
    *gy = 4;
    if (drm_riscos_gpu_caps(&c) && c.align_x && c.align_y && c.align_x <= 64 && c.align_y <= 64 &&
        !(c.align_x & (c.align_x - 1)) && !(c.align_y & (c.align_y - 1))) {
        *gx = c.align_x;
        *gy = c.align_y;
    }
}

/* the most rectangles one present takes */
static unsigned present_max_rects(void)
{
    struct drm_riscos_gpu_caps c;
    unsigned m = DRM_RISCOS_PRESENT_MAX_RECTS;
    if (drm_riscos_gpu_caps(&c) && c.max_rects && c.max_rects < m)
        m = c.max_rects;
    return m;
}

/* a present's fence (etnaviv's) waited for: RISC3D_Wait where RISC3D 0.17
   and the driver offer it, else etnaviv's own wait. 0, or -EIO */
static int present_fence_wait(uint32_t fence)
{
    int r = drm_riscos_present_wait(fence, 5000000000ull);
    if (r == -ENOTTY)
        return v3dm_etna_wait(dev.screen, fence);
    if (r && dev.trace)
        fprintf(stderr, "v3dm: RISC3D_Wait on fence %#x: %d\n", (unsigned) fence, r);
    return r ? -EIO : 0;
}

/* (20.3.5-32) the present before, made with v3dm_present_late on and not
   waited for then, waited for now: before the next present (one at most
   in flight, in order), and before anything it reads goes */
static int present_pending_wait(void)
{
    uint32_t f = dev.present_pending;
    dev.present_pending = 0;
    return f ? present_fence_wait(f) : 0;       /* (says so in V3DM$Trace if it failed) */
}

/* a present's fence: waited for now, or (late) left for the next */
static int present_done(uint32_t fence)
{
    if (!fence)
        return 0;
    if (dev.present_late && !dev.present_wait) {
        dev.present_pending = fence;
        return 0;
    }
    return present_fence_wait(fence);
}

/* (20.3.5-32, interface version 17) from now on (on 1), etnaviv's presents
   (a swap's, a YUV image's) return once queued, and each is waited for at
   the next present instead: the GPU copies while the program makes its
   next picture. A window or menu opened over the picture in those few ms
   can have that picture copied over it. Off: waited for before returning
   (the default) */
void v3dm_present_late(int on)
{
    if (!on && dev.present_late)
        present_pending_wait();
    dev.present_late = on != 0;
}

/* EtnaRender's GPU copies a rectangle only when its place on the screen
   and in the source are in step: dst_x - src_x a multiple of 16 pixels,
   dst_y - src_y of 4 (the resolve engine's blocks); otherwise its CPU
   copies it, reading GPU memory (8 fps for a 640x480 window). A window's
   rectangles all have the window's offset, so the frame is copied by the
   GPU into a buffer 16 x 4 pixels larger, at (dx, dy) = that offset's
   remainders, and presented from there with src_x + dx, src_y + dy: then
   every rectangle is in step. A frame shown at another size (sw x sh) is
   scaled in the same copy. c->scaled holds the buffer. NULL if it
   couldn't be made. */
static struct pipe_resource *etna_in_step(struct pipe_resource **bufp, struct pipe_context *pipe,
                                          struct pipe_resource *res,
                                          unsigned dx, unsigned dy, unsigned sw, unsigned sh)
{
#define scaled (*bufp)
    struct pipe_blit_info bi;
    unsigned gx, gy, w, h;
    present_grid(&gx, &gy);
    w = sw + gx;
    h = sh + gy;
    if (!scaled || scaled->width0 != w || scaled->height0 != h ||
        scaled->format != res->format) {
        struct pipe_resource t;
        pipe_resource_reference(&scaled, NULL);
        memset(&t, 0, sizeof t);
        t.target = PIPE_TEXTURE_2D;
        t.format = res->format;
        t.width0 = w;
        t.height0 = h;
        t.depth0 = 1;
        t.array_size = 1;
        t.bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW;
        /* a layout EtnaRender resolves straight to the screen, without its
           staging copy. On a GPU with two pixel pipes (the GC2000): split
           4x4 tiles (from 20.3.5-29test18), which the pixel engine draws
           into itself and EtnaRender 0.14 resolves directly (flags 0x500),
           so Mesa doesn't draw into a render buffer of its own and copy
           that into the buffer presented at flush_resource: one
           full-picture pass less. Otherwise (and on the GC2000 before,
           where Mesa refuses the plain modifier for a two-pipe pixel
           engine and resource_create gave plain 4x4 tiles with a split
           render buffer) plain 4x4 tiles, which EtnaRender 0.12 resolves
           directly. V3DM$EtnaInStepLayout: tiled, as before 29test18 (for
           EtnaRender 0.12 and 0.13, which take a split source through
           their staging copy); 0, Mesa's choice, to compare */
        {
            uint64_t mod[2] = { DRM_FORMAT_MOD_VIVANTE_SPLIT_TILED, DRM_FORMAT_MOD_VIVANTE_TILED };
            int plain = dev.etna_layout == 't';
            if (dev.etna_layout != '0' && dev.screen->resource_create_with_modifiers) {
                if (!plain)
                    scaled = dev.screen->resource_create_with_modifiers(dev.screen, &t, &mod[0], 1);
                if (!scaled)            /* (one pixel pipe: no split layout) */
                    scaled = dev.screen->resource_create_with_modifiers(dev.screen, &t, &mod[1], 1);
            }
            if (!scaled)
                scaled = dev.screen->resource_create(dev.screen, &t);
            if (dev.trace && scaled)
                fprintf(stderr, "v3dm: etnaviv in-step buffer %ux%u, %s\n", w, h,
                        v3dm_etna_layout_name(scaled));
        }
        if (scaled && v3dm_etna_no_memory(scaled))      /* (20.3.5-36) asked for again at the next */
            pipe_resource_reference(&scaled, NULL);
        if (!scaled)
            return NULL;
    }
    memset(&bi, 0, sizeof bi);
    bi.src.resource = res;
    bi.src.format = res->format;
    u_box_2d(0, 0, res->width0, res->height0, &bi.src.box);
    bi.dst.resource = scaled;
    bi.dst.format = scaled->format;
    u_box_2d(dx, dy, sw, sh, &bi.dst.box);
    bi.mask = PIPE_MASK_RGBA;
    /* scaled by the GPU's 3D engine as it copies (EtnaRender's present,
       on the resolve engine, can't scale): nearest for whole multiples,
       else bilinear, as V3DRender's scaled present */
    bi.filter = sw % res->width0 == 0 && sh % res->height0 == 0
                ? PIPE_TEX_FILTER_NEAREST : PIPE_TEX_FILTER_LINEAR;
    pipe->blit(pipe, &bi);
    return scaled;
#undef scaled
}

static int etna_present(v3dm_context *c, const int *rects, unsigned n,
                        unsigned width, unsigned height)
{
    struct drm_riscos_present p;
    struct v3dm_etna_src es;
    struct pipe_resource *res = c->fb ? c->fb->textures[c->fb->main] : NULL;
    struct pipe_context *pipe;
    unsigned done = 0;
    if (dev.etna_no_present)
        return -ENOTTY;
    (void) present_pending_wait();      /* (the one before: its failure isn't this one's) */
    if (c->gs_started) {
        /* swaps that don't wait for the GL thread (gs_present, for V3D): the
           frame before this swap's, or in a redraw the newest ended. The GL
           thread has done with it, and the copies below are made in a
           context of their own, so it carries on meanwhile */
        if (c->gs_async) {
            if (!c->gs_show) {          /* the first: wait for it to end */
                gs_wait_ended(c);
                pipe_resource_reference(&c->gs_show, c->gs_ready);
            }
            res = c->gs_show;
        } else {
            gt_finish(c);
            res = c->gs_ready;
        }
    } else
        gt_finish(c);
    /* The present's copies are made in a context of their own: the frame
       shown (the one before) was submitted at the last swap, while the
       newest frame's jobs are still queued in c's context, so they go
       after the present instead of before it, and the GPU draws them
       while the program makes the next (as v3d's overlapped present).
       V3DM$EtnaOneContext: in c's context, all submitted first, to
       compare. */
    if (!c->etna_pipe && !dev.etna_one_context)
        c->etna_pipe = dev.screen->context_create(dev.screen, NULL, 0);
    if (!c->etna_pipe && c->gs_started)
        gt_finish(c);                   /* (no memory for one: the GL thread idle) */
    pipe = c->etna_pipe ? c->etna_pipe : c->st->pipe;
    if (c->gs_started)
        ;                               /* (chosen above) */
    else if (c->fb && c->fb->show)
        res = c->fb->show;
    else if (c->fb && c->fb->rotated && c->fb->other)
        res = c->fb->other;
    memset(&p, 0, sizeof p);
    if (res) {
        p.format = present_fourcc(res->format);
        p.width = res->width0;
        p.height = res->height0;
        if (!p.format) {
            if (dev.trace)
                fprintf(stderr, "v3dm: etnaviv frame not presented: format %s has no fourcc\n",
                        util_format_name(res->format));
            return -EINVAL;
        }
    } else if (n) {
        return -ENOENT;
    }
    if (!n)                             /* would one be taken? (the screen) */
        return drmIoctl(dev.fd, DRM_IOCTL_RISCOS_PRESENT_FENCE, &p) ? -errno : 0;
    /* out of step with the screen (see etna_in_step): copied in step by
       the GPU, the rectangles' sources moved with it (V3DM$EtnaInStep 0:
       as it is, to compare) */
    {
        int ox = rects[0] - rects[4], oy = rects[1] - rects[5];
        unsigned gx, gy, dx, dy, i;
        int scaled = width && height && (width != res->width0 || height != res->height0);
        present_grid(&gx, &gy);
        dx = (unsigned) ox & (gx - 1);
        dy = (unsigned) oy & (gy - 1);
        if (scaled && (width > 8192 || height > 8192 || n > 256))
            return -EINVAL;
        if (dev.etna_in_step_off && !scaled)
            dx = dy = 0;
        if ((dx || dy || scaled) && n <= 256) {
            struct pipe_resource *in = etna_in_step(&c->scaled, pipe, res, dx, dy, scaled ? width : res->width0,
                                                    scaled ? height : res->height0);
            static int moved[256 * 6];
            if (!in && scaled)
                return -ENOMEM;
            if (in) {
                for (i = 0; i < n * 6; i++)
                    moved[i] = rects[i] + (i % 6 == 4 ? (int) dx : i % 6 == 5 ? (int) dy : 0);
                rects = moved;
                res = in;
                p.width = res->width0;
                p.height = res->height0;
            }
        }
    }
    /* the frame resolved (tile status, a separate render buffer) and the
       copies submitted: EtnaRender's copy goes after them in the queue */
    v3dm_etna_resolve(pipe, res);
    if (c->etna_pipe)
        c->etna_pipe->flush(c->etna_pipe, NULL, 0);
    else {
        st_context_flush(c->st, 0, NULL, NULL, NULL);
        c->unflushed = 0;
    }
    if (v3dm_etna_source(res, &es)) {
        if (dev.trace)
            fprintf(stderr, "v3dm: etnaviv frame %p not presented: its buffer isn't one EtnaRender reads (tile status not resolved, a layout or an offset)\n",
                    (void *) res);
        return -EINVAL;
    }
    p.handle = es.handle;
    p.flags = es.flags;
    if (es.bgra_in_memory)
        p.format = p.format == DRM_FORMAT_ABGR8888 ? DRM_FORMAT_ARGB8888 :
                   p.format == DRM_FORMAT_XBGR8888 ? DRM_FORMAT_XRGB8888 :
                   p.format == DRM_FORMAT_ARGB8888 ? DRM_FORMAT_ABGR8888 :
                   p.format == DRM_FORMAT_XRGB8888 ? DRM_FORMAT_XBGR8888 : 0;
    if (!p.format)
        return -EINVAL;
    p.uif_height_or_stride = es.stride;
    p.pad = es.padded_height;
    while (done < n) {
        unsigned k = n - done > present_max_rects() ? present_max_rects() : n - done;
        p.rect_count = k;
        p.rects = (uintptr_t) (rects + 6 * done);
        p.out_sync = 0;
        if (drmIoctl(dev.fd, DRM_IOCTL_RISCOS_PRESENT_FENCE, &p)) {
            int e = errno;
            if (dev.trace)
                fprintf(stderr, "v3dm: etnaviv present refused: errno %d (layout flags %#x, format %#x, stride %u, padded height %u)\n",
                        e, es.flags, p.format, es.stride, es.padded_height);
            return done ? -EIO : -e;
        }
        /* stored before the caller lets the Wimp draw anything else there
           (20.3.5-32: unless presents are late: the last waited for at
           the next present) */
        done += k;
        if (done < n ? present_fence_wait(p.out_sync) : present_done(p.out_sync))
            return -EIO;
    }
    if (c->unflushed) {
        /* the newest frame's jobs, after the present of the one before */
        st_context_flush(c->st, 0, NULL, NULL, NULL);
        c->unflushed = 0;
    }
    if (dev.trace)
        fprintf(stderr, "v3dm: presented %p on etnaviv (layout flags %#x, stride %u, padded height %u), %u rectangles\n",
                (void *) res, es.flags, es.stride, es.padded_height, n);
    return 0;
}

int v3dm_present_scaled(v3dm_context *c, const int *rects, unsigned n,
                        unsigned width, unsigned height)
{
    struct drm_riscos_present p;
    struct pipe_resource *res = c && c->fb ? c->fb->textures[c->fb->main] : NULL, *src;
    unsigned long request = DRM_IOCTL_RISCOS_PRESENT;
    unsigned done = 0;
    int scaled, flush_after = 0, compute = 0;
    if (!c || !dev.fd)
        return -ENODEV;
    if (dev.kind == KIND_ETNAVIV)
        return etna_present(c, rects, n, width, height);
    if (dev.kind != KIND_V3D)
        return -ENOTTY;                 /* no present (vc4): plotted */
    if (c->gs_started)
        return gs_present(c, rects, n, width, height);
    gt_finish(c);
    /* Overlapped (v3dm_end_frame_shown): in a swap, the frame before this
       one (show), finished while the program drew this one, presented
       before this one's jobs are submitted, so the GPU draws this one
       while the CPU makes the next; otherwise (a redraw) the newest
       finished frame. */
    if (c->fb && c->fb->show)
        res = c->fb->show;
    else if (c->fb && c->fb->rotated && c->fb->other)
        res = c->fb->other;
    if (c->unflushed) {
        if (c->fb && res == c->fb->show && res != c->fb->other)
            flush_after = 1;
        else {
            st_context_flush(c->st, 0, NULL, NULL, NULL);       /* (it's the one shown) */
            c->unflushed = 0;
        }
    }
    src = res;
    if (width > V3D_MAX_IMAGE_DIMENSION || height > V3D_MAX_IMAGE_DIMENSION)
        return -EINVAL;
    scaled = res && n && width && height && (width != res->width0 || height != res->height0);
    memset(&p, 0, sizeof p);
    if (res) {
        if (present_source(&p, res))
            return -EINVAL;             /* plotted */
    } else if (n) {
        return -ENOENT;                 /* no frame drawn yet */
    }
    if (!n)
        return drmIoctl(dev.fd, DRM_IOCTL_RISCOS_PRESENT, &p) ? -errno : 0;
    if (!scaled)
        compute = present_on_compute(&p, res, &request);
    else if ((p.flags & DRM_RISCOS_PRESENT_SRC_UIF) && present_scales()) {
        /* scaled by V3DRender as it copies: nearest for whole multiples,
           else bilinear, as our blit */
        p.flags |= DRM_RISCOS_PRESENT_SCALE;
        if (width % res->width0 || height % res->height0)
            p.flags |= DRM_RISCOS_PRESENT_LINEAR;
        p.scaled_width = width;
        p.scaled_height = height;
        request = DRM_IOCTL_RISCOS_PRESENT_SCALED;
        pipe_resource_reference(&c->scaled, NULL);      /* (our own blit's buffer: not needed) */
    } else {
        /* scaled by our blit into a buffer of the size it's shown at */
        res = scale_frame(c, res, width, height);
        if (!res)
            return -ENOMEM;
        memset(&p, 0, sizeof p);
        if (present_source(&p, res))
            return -EINVAL;
    }
    if (!dev.present_sync && drmSyncobjCreate(dev.fd, 0, &dev.present_sync))
        return -errno;
    if (res != src && flush_after)
        /* our blit's jobs only (the scaled copy of the frame before), not
           this frame's, which go after the present as without the blit:
           flushing them all lost the overlap (0 A.D. at 75%, V3DM$NoScale:
           15 fps against 24) */
        v3d_flush_jobs_writing_resource(v3d_context(c->st->pipe), res, V3D_FLUSH_ALWAYS, false);
    if (!flush_after) {
        st_context_flush(c->st, 0, NULL, NULL, NULL);   /* its jobs submitted: present waits for them */
        c->unflushed = 0;
    }
    p.out_sync = dev.present_sync;
    while (done < n) {
        unsigned k = n - done > present_max_rects() ? present_max_rects() : n - done;
        p.rect_count = k;
        p.rects = (uintptr_t) (rects + 6 * done);
        if (drmIoctl(dev.fd, request, &p)) {
            int e = errno;
            if (!done && e == EINVAL && compute) {
                present_on_render(&p, &request);    /* (V3DM$PresentCompute: refused, so as usual) */
                compute = 0;
                continue;
            }
            if (!done && e == EINVAL && (p.flags & DRM_RISCOS_PRESENT_SCALE)) {
                /* this frame not taken scaled (its padding, say): our blit */
                pipe_resource_reference(&c->scaled, NULL);
                res = scale_frame(c, src, width, height);
                memset(&p, 0, sizeof p);
                if (!res || present_source(&p, res))
                    return -EINVAL;
                st_context_flush(c->st, 0, NULL, NULL, NULL);   /* (the blit's jobs) */
                c->unflushed = 0;
                flush_after = 0;
                p.out_sync = dev.present_sync;
                request = DRM_IOCTL_RISCOS_PRESENT;
                continue;
            }
            if (flush_after) {
                st_context_flush(c->st, 0, NULL, NULL, NULL);
                c->unflushed = 0;
            }
            return done ? -EIO : -e;
        }
        done += k;
    }
    if (flush_after) {
        /* the newest frame's jobs, queued after the present of the one
           before: the GPU draws it while the program makes the next */
        st_context_flush(c->st, 0, NULL, NULL, NULL);
        c->unflushed = 0;
    }
    /* stored before the caller lets the Wimp draw anything else there */
    if (drmSyncobjWait(dev.fd, &dev.present_sync, 1, INT64_MAX, 0, NULL))
        return -EIO;
    if (dev.trace)
        fprintf(stderr, "v3dm: presented %p (%s), %u rectangles%s\n", (void *) src,
                c->fb->show ? "in a swap" : c->fb->rotated ? "newest finished" : "the frame", n,
                compute ? ", on the compute engine (V3DM$PresentCompute)" :
                request == DRM_IOCTL_RISCOS_PRESENT_SCALED ? ", scaled by the present" : "");
    return 0;
}

/* ---- the present of a picture the program drew itself (v3dm_presenter) ----

   EGL_KHR_lock_surface's window surfaces (and any picture in the
   program's memory) shown by the GPU's present, with no GL context: the
   picture is copied into a GPU buffer in rows (the CPU's one copy, where
   plotting it would be the CPU's copy too), then the GPU scales it to the
   size it's shown at and the driver copies it into the screen
   (V3DRender, EtnaRender). From GPU library version 12 (20.3.5-29). */
struct v3dm_presenter {
    struct pipe_context *pipe;
    struct pipe_resource *src;          /* the last picture, in rows (one of srcs) */
    struct pipe_resource *srcs[2];      /* etnaviv: taken in turn, so a picture is written while
                                           the GPU may still be copying the one before */
    unsigned next;                      /* srcs[next]: the one written next */
    struct pipe_resource *buf;          /* V3D: scaled, in UIF tiles; etnaviv: in step, scaled */
    uint32_t pending;                   /* etnaviv: the last present's fence, not yet waited for (0 none) */
};

v3dm_presenter *v3dm_presenter_create(void)
{
    v3dm_presenter *pr;
    if (!v3dm_init() || dev.kind == KIND_VC4 || dev.kind == KIND_PANFROST)
        return NULL;                    /* (VC4Render and PanRender have no present) */
    pr = CALLOC_STRUCT(v3dm_presenter);
    if (!pr)
        return NULL;
    pr->pipe = dev.screen->context_create(dev.screen, NULL, 0);
    if (!pr->pipe) {
        FREE(pr);
        return NULL;
    }
    return pr;
}

void v3dm_presenter_destroy(v3dm_presenter *pr)
{
    if (!pr)
        return;
    pr->pipe->flush(pr->pipe, NULL, 0);
    if (pr->pending)
        present_fence_wait(pr->pending);
    pipe_resource_reference(&pr->src, NULL);
    pipe_resource_reference(&pr->srcs[0], NULL);
    pipe_resource_reference(&pr->srcs[1], NULL);
    pipe_resource_reference(&pr->buf, NULL);
    pr->pipe->destroy(pr->pipe);
    FREE(pr);
}

/* the picture (top row first) into pr->src, made or remade at this size */
static int presenter_upload(v3dm_presenter *pr, const void *pixels, int row_bytes,
                            unsigned w, unsigned h, unsigned fourcc)
{
    enum pipe_format f = fourcc == DRM_FORMAT_XRGB8888 || fourcc == DRM_FORMAT_ARGB8888
                         ? PIPE_FORMAT_B8G8R8X8_UNORM : PIPE_FORMAT_R8G8B8X8_UNORM;
    struct pipe_box box;
    /* etnaviv: the other of the two (the GPU may still be copying the one
       before, presented without waiting) */
    struct pipe_resource **slot = dev.kind == KIND_ETNAVIV ? &pr->srcs[pr->next] : &pr->srcs[0];
    if (dev.kind == KIND_ETNAVIV)
        pr->next ^= 1;
    pipe_resource_reference(&pr->src, *slot);
    if (!pr->src || pr->src->width0 != w || pr->src->height0 != h || pr->src->format != f) {
        struct pipe_resource t;
        pipe_resource_reference(&pr->src, NULL);
        pipe_resource_reference(slot, NULL);
        memset(&t, 0, sizeof t);
        t.target = PIPE_TEXTURE_2D;
        t.format = f;
        t.width0 = w;
        t.height0 = h;
        t.depth0 = 1;
        t.array_size = 1;
        t.bind = PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_LINEAR;
        pr->src = dev.screen->resource_create(dev.screen, &t);
        if (!pr->src)
            return -ENOMEM;
        pipe_resource_reference(slot, pr->src);
    }
    u_box_2d(0, 0, w, h, &box);
    pr->pipe->texture_subdata(pr->pipe, pr->src, 0, PIPE_MAP_WRITE | PIPE_MAP_DISCARD_WHOLE_RESOURCE,
                              &box, pixels, (unsigned) row_bytes, 0);
    return 0;
}

/* pr->src (or a GPU copy of it) presented into rects (6 ints each), at
   sw x sh (0: its own size); n 0: only whether a present would be taken.
   0, or -errno (ENOTTY: not offered; plotted) */
int v3dm_present_pixels(v3dm_presenter *pr, const void *pixels, int row_bytes,
                        unsigned width, unsigned height, unsigned fourcc,
                        const int *rects, unsigned n, unsigned sw, unsigned sh)
{
    struct drm_riscos_present p;
    struct pipe_resource *res;
    unsigned done = 0;
    int scaled;
    if (!pr)
        return -ENOTTY;
    if (!n) {                           /* would one be taken? (the screen) */
        memset(&p, 0, sizeof p);
        /* a format it takes (EtnaRender checks it even with no buffer:
           29test14's check without one was refused, so nothing was
           presented) */
        p.format = fourcc == DRM_FORMAT_XRGB8888 ? DRM_FORMAT_XRGB8888 : DRM_FORMAT_XBGR8888;
        if (dev.kind == KIND_ETNAVIV)
            return drmIoctl(dev.fd, DRM_IOCTL_RISCOS_PRESENT_FENCE, &p) ? -errno : 0;
        return drmIoctl(dev.fd, DRM_IOCTL_RISCOS_PRESENT, &p) ? -errno : 0;
    }
    if (pixels && presenter_upload(pr, pixels, row_bytes, width, height, fourcc))
        return -ENOMEM;
    if (!pr->src)
        return -ENOENT;                 /* (a redraw before any picture) */
    if (!sw || !sh)
        sw = pr->src->width0, sh = pr->src->height0;
    scaled = sw != pr->src->width0 || sh != pr->src->height0;
    if (sw > 8192 || sh > 8192)
        return -EINVAL;
    if (dev.kind == KIND_ETNAVIV) {
        /* in step with the screen and scaled by the GPU (etna_in_step),
           then EtnaRender's present, as a GL frame's */
        int ox = rects[0] - rects[4], oy = rects[1] - rects[5];
        unsigned gx, gy, dx, dy, i;
        static int moved[DRM_RISCOS_PRESENT_MAX_RECTS * 6];
        struct v3dm_etna_src es;
        present_grid(&gx, &gy);
        dx = (unsigned) ox & (gx - 1);
        dy = (unsigned) oy & (gy - 1);
        if (n > present_max_rects())
            n = present_max_rects();
        /* the present before (not waited for when it was made): done
           first, so one at most is in flight, and they stay in order */
        if (pr->pending) {
            if (present_fence_wait(pr->pending))
                return -EIO;
            pr->pending = 0;
        }
        res = etna_in_step(&pr->buf, pr->pipe, pr->src, dx, dy, sw, sh);
        if (!res)
            return -ENOMEM;
        for (i = 0; i < n * 6; i++)
            moved[i] = rects[i] + (i % 6 == 4 ? (int) dx : i % 6 == 5 ? (int) dy : 0);
        v3dm_etna_resolve(pr->pipe, res);
        pr->pipe->flush(pr->pipe, NULL, 0);
        memset(&p, 0, sizeof p);
        p.format = present_fourcc(res->format);
        p.width = res->width0;
        p.height = res->height0;
        if (v3dm_etna_source(res, &es) || !p.format)
            return -EINVAL;
        /* (not R and B swapped as a GL frame's buffer is: the picture
           comes through a texture copied from its rows, and stays in its
           own byte order. Seen on the ARMX6 with 29test15: red and blue
           swapped with the swap) */
        p.handle = es.handle;
        p.flags = es.flags;
        p.uif_height_or_stride = es.stride;
        p.pad = es.padded_height;
        p.rect_count = n;
        p.rects = (uintptr_t) moved;
        if (drmIoctl(dev.fd, DRM_IOCTL_RISCOS_PRESENT_FENCE, &p))
            return -errno;
        /* Not waited for here: the GPU copies it while the program makes
           its next picture (ReelEGL: decodes the next frame); the next
           present waits for it first. The copy lands a few ms after the
           swap returns. V3DM$PresentWait: waited for now, to compare. */
        if (dev.present_wait) {
            if (present_fence_wait(p.out_sync))
                return -EIO;
        } else {
            pr->pending = p.out_sync;
        }
        if (dev.trace)
            fprintf(stderr, "v3dm: presented the program's picture %ux%u on etnaviv%s, %u rectangles\n",
                    pr->src->width0, pr->src->height0, scaled ? ", scaled by the GPU" : "", n);
        return 0;
    }
    /* V3D: the picture in rows presented as it is, or scaled by the GPU
       into a buffer in UIF tiles of the size it's shown at */
    res = pr->src;
    if (scaled) {
        struct pipe_blit_info bi;
        if (!pr->buf || pr->buf->width0 != sw || pr->buf->height0 != sh || pr->buf->format != res->format) {
            struct pipe_resource t;
            pipe_resource_reference(&pr->buf, NULL);
            memset(&t, 0, sizeof t);
            t.target = PIPE_TEXTURE_2D;
            t.format = res->format;
            t.width0 = sw;
            t.height0 = sh;
            t.depth0 = 1;
            t.array_size = 1;
            t.bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW;
            pr->buf = dev.screen->resource_create(dev.screen, &t);
            if (!pr->buf)
                return -ENOMEM;
        }
        memset(&bi, 0, sizeof bi);
        bi.src.resource = res;
        bi.src.format = res->format;
        u_box_2d(0, 0, res->width0, res->height0, &bi.src.box);
        bi.dst.resource = pr->buf;
        bi.dst.format = pr->buf->format;
        u_box_2d(0, 0, sw, sh, &bi.dst.box);
        bi.mask = PIPE_MASK_RGBA;
        bi.filter = sw % res->width0 == 0 && sh % res->height0 == 0
                    ? PIPE_TEX_FILTER_NEAREST : PIPE_TEX_FILTER_LINEAR;
        pr->pipe->blit(pr->pipe, &bi);
        res = pr->buf;
    }
    pr->pipe->flush(pr->pipe, NULL, 0);
    memset(&p, 0, sizeof p);
    if (present_source(&p, res))
        return -EINVAL;
    if (!dev.present_sync && drmSyncobjCreate(dev.fd, 0, &dev.present_sync))
        return -errno;
    p.out_sync = dev.present_sync;
    while (done < n) {
        unsigned k = n - done > present_max_rects() ? present_max_rects() : n - done;
        p.rect_count = k;
        p.rects = (uintptr_t) (rects + 6 * done);
        if (drmIoctl(dev.fd, DRM_IOCTL_RISCOS_PRESENT, &p))
            return done ? -EIO : -errno;
        done += k;
    }
    if (drmSyncobjWait(dev.fd, &dev.present_sync, 1, INT64_MAX, 0, NULL))
        return -EIO;
    if (dev.trace)
        fprintf(stderr, "v3dm: presented the program's picture %ux%u%s, %u rectangles\n",
                pr->src->width0, pr->src->height0, scaled ? ", scaled by the GPU" : "", n);
    return 0;
}

/* The end of c's frame (eglSwapBuffers): its depth and stencil are
   undefined after a swap (EGL 1.4, 3.9.3), so the frame's last job doesn't
   store them, and the next frame doesn't load them (as Linux's DRI
   frontend does: __DRI2_FLUSH_INVALIDATE_ANCILLARY). V3DM$KeepDepth:
   kept, to compare.
   Then the frame's jobs are submitted, so the GPU draws it while the swap
   waits for the vsync, rather than from when it's shown (V3DM$LateFlush:
   as before, to compare). */
/* Drawing Mesa has kept back to send later: immediate-mode vertices
   (glBegin/glEnd, kept in the vbo module's buffer until something flushes
   it) and glBitmap's cache. Sent now, into the frame being ended, before
   the colour buffers change places or the depth buffer is dropped: with
   overlapped frames they were drawn into the next frame's buffer instead,
   and a program drawing with glBegin showed only its glClear (David
   Sharp's vsyncsnd; 20.3.5-25 to -27test7). */
static void flush_kept_drawing(v3dm_context *c)
{
    struct gl_context *ctx = c->st->ctx;
    FLUSH_VERTICES(ctx, 0, 0);
    st_flush_bitmap_cache(c->st);
}

void v3dm_end_frame(v3dm_context *c)
{
    struct pipe_context *pipe;
    if (!c || !c->fb)
        return;
    gt_finish(c);
    c->gs_started = 0;
    pipe_resource_reference(&c->gs_ready, NULL);    /* (20.3.5-30: not shown by a later GL-thread swap) */
    pipe_resource_reference(&c->gs_q[0], NULL);
    pipe_resource_reference(&c->gs_q[1], NULL);
    c->gs_nq = 0;
    gt_report(c);
    flush_kept_drawing(c);
    pipe = c->st->pipe;
    if (!dev.keep_depth && pipe->invalidate_resource && c->fb->textures[ST_ATTACHMENT_DEPTH_STENCIL]) {
        struct pipe_resource *ds = c->fb->textures[ST_ATTACHMENT_DEPTH_STENCIL];
        pipe->invalidate_resource(pipe, ds);
        /* (20.3.5-31) Only the frame's pending store of depth and stencil
           is dropped, not their next load. v3d's invalidate also marks the
           buffer "invalidated", which the first job made after the next
           framebuffer change takes as "don't load depth". Here nothing
           changes the framebuffer at the swap (the overlapped swap gives
           it a new colour buffer, which does), so that first job could be
           one halfway through the next frame, after a pass into another
           framebuffer: dhewm3's lighting pass, after its depth copy, ran
           with no depth and drew nothing: black frames whenever a swap
           wasn't overlapped (V3DM$Overlap 0, or after a pause since
           20.3.5-29), and not with RISC3D's stats panel, whose copy into
           the frame changes the framebuffer (GitHub issue #10). */
        if (dev.kind == KIND_V3D) {
            struct v3d_resource *rsc = v3d_resource(ds);
            rsc->invalidated = false;
            if (rsc->separate_stencil)
                rsc->separate_stencil->invalidated = false;
        }
    }
    if (!dev.late_flush)
        st_context_flush(c->st, 0, NULL, NULL, NULL);
}

/* v3dm_end_frame for a frame to be shown by v3dm_present in this swap.
   overlap (the caller allows it: the whole frame shown, nothing reading
   the back buffer's old contents) and V3DM$Overlap: the frame just drawn
   is kept, its jobs not yet submitted, and this swap's present shows the
   frame before it, which the GPU finished while the program drew this
   one; then this one's jobs go, and the program draws the next into the
   other colour buffer. The CPU and the GPU work at once: the swap waits
   only for the copy of a finished frame, not for this frame's drawing
   (V3DRender, measuring YSFlight: about 4 ms of each frame). A frame
   later on screen. Otherwise as v3dm_end_frame. v3dm_swap_end after the
   swap's presents. */
void v3dm_end_frame_shown(v3dm_context *c, int overlap)
{
    struct v3dm_buffer *b;
    struct pipe_context *pipe;
    if (!c || !c->fb)
        return;
    c->gs_async = 0;
    b = c->fb;
    if (overlap && dev.overlap && dev.gl_swap && b->tiled && !dev.late_flush && b->textures[b->main] &&
        (dev.kind == KIND_V3D || (dev.kind == KIND_ETNAVIV && !dev.etna_one_context)) &&
        c->st->ctx->GLThread.enabled) {
        gs_end_frame_shown(c);
        return;
    }
    gt_finish(c);
    c->gs_started = 0;                  /* (the newest frame is this one again) */
    pipe_resource_reference(&c->gs_ready, NULL);    /* (20.3.5-30: not shown by a later GL-thread swap) */
    pipe_resource_reference(&c->gs_q[0], NULL);
    pipe_resource_reference(&c->gs_q[1], NULL);
    c->gs_nq = 0;
    gt_report(c);
    pipe = c->st->pipe;
    flush_kept_drawing(c);
    if (!(overlap && dev.overlap && b->tiled && !dev.late_flush && b->textures[b->main])) {
        if (b->rotated) {
            /* not overlapped any more: the newest finished frame was
               other, the one just drawn is newer still */
            b->rotated = 0;
            pipe_resource_reference(&b->show, NULL);
        }
        v3dm_end_frame(c);
        return;
    }
    if (!b->other) {
        struct pipe_resource t = *b->textures[b->main];
        pipe_reference_init(&t.reference, 1);
        t.screen = dev.screen;
        t.next = NULL;
        b->other = dev.screen->resource_create(dev.screen, &t);
        if (!b->other) {
            v3dm_end_frame(c);
            return;
        }
    }
    if (!dev.keep_depth && pipe->invalidate_resource && b->textures[ST_ATTACHMENT_DEPTH_STENCIL])
        pipe->invalidate_resource(pipe, b->textures[ST_ATTACHMENT_DEPTH_STENCIL]);
    if (dev.trace && dev.kind == KIND_V3D) {
        /* each job not yet submitted: the colour buffer it draws into */
        struct v3d_context *v3d = v3d_context(pipe);
        hash_table_foreach(v3d->jobs, entry) {
            struct v3d_job *job = entry->data;
            fprintf(stderr, "v3dm:   job %p: colour %p, depth %p, %u draws, clear %x/%x%s\n", (void *) job,
                    (void *) job->key.cbufs[0].texture, (void *) job->key.zsbuf.texture,
                    (unsigned) job->draw_calls_queued, (unsigned) job->clear_tlb, (unsigned) job->clear_draw,
                    job->needs_flush ? ", needs flush" : "");
        }
    }
    if (c->unflushed) {                 /* the frame before wasn't presented: now it's due */
        st_context_flush(c->st, 0, NULL, NULL, NULL);
        c->unflushed = 0;
    }
    if (b->rotated) {
        pipe_resource_reference(&b->show, b->other);    /* the frame before: shown this swap */
        c->unflushed = 1;               /* this one's jobs go after its present */
    } else {
        pipe_resource_reference(&b->show, b->textures[b->main]);  /* the first: shown at once */
        st_context_flush(c->st, 0, NULL, NULL, NULL);
    }
    {
        struct pipe_resource *t = b->textures[b->main];
        b->textures[b->main] = b->other;
        b->other = t;
    }
    b->rotated = 1;
    /* the new back buffer's colour is undefined to the program (EGL: the
       caller allows overlap only when nothing reads the old contents), so
       a frame that doesn't start with a full clear doesn't load it into
       every tile first (0 A.D.: about 1.3 ms a frame at 1440x900). Its
       last frame's jobs have been submitted (above), so nothing pending
       loses its store; the present reads the buffer as it is. */
    if (pipe->invalidate_resource && !dev.keep_colour)
        pipe->invalidate_resource(pipe, b->textures[b->main]);
    /* the state tracker takes the new colour buffer: a new stamp, and the
       framebuffer state marked changed (it only looks at the stamp when it
       revalidates the framebuffer; without this it went on drawing into
       the old buffer, and every other frame shown was stale or black) */
    p_atomic_inc(&b->base.stamp);
    st_context_invalidate_state(c->st, ST_INVALIDATE_FB_STATE);
    if (dev.trace)
        fprintf(stderr, "v3dm: overlap: frame %p shown next, %p shown now, drawing into %p\n",
                (void *) b->other, (void *) b->show, (void *) b->textures[b->main]);
}

/* the end of a swap that called v3dm_end_frame_shown: the frame just
   finished goes to the GPU if no present sent it */
void v3dm_swap_end(v3dm_context *c)
{
    if (!c || !c->fb)
        return;
    if (c->gs_async) {                  /* (V3DM$GLThread: the frame's end is the GL thread's) */
        pipe_resource_reference(&c->gs_show, NULL);
        c->gs_async = 0;
        return;
    }
    gt_finish(c);
    pipe_resource_reference(&c->fb->show, NULL);
    if (c->unflushed) {
        st_context_flush(c->st, 0, NULL, NULL, NULL);
        c->unflushed = 0;
    }
}

/* A picture (R,G,B,A bytes, top row first, rows stride bytes apart)
   copied over c's frame with its top left at x, y (frame pixels from the
   top left), clipped to the frame: RISC3D's stats panel, from EGL's swap
   before the frame ends. It's kept on the GPU and updated when serial
   changes. Copied, not blended: the panel's premultiplied pixels over
   black, which is how it's meant to look copied. 0, or -1 */
int v3dm_overlay(v3dm_context *c, const void *rgba, int width, int height, int stride,
                 unsigned serial, int x, int y)
{
    struct pipe_context *pipe;
    struct pipe_resource *dst;
    struct pipe_blit_info bi;
    struct pipe_box box;
    int w = width, h = height;
    if (!c || !c->fb || !rgba || width <= 0 || height <= 0 || x < 0 || y < 0)
        return -1;
    gt_finish(c);
    dst = c->fb->textures[c->fb->main];
    if (!dst)
        return -1;
    flush_kept_drawing(c);              /* (the panel goes on top of it) */
    pipe = c->st->pipe;
    if (!c->overlay || (int) c->overlay->width0 != width || (int) c->overlay->height0 != height) {
        struct pipe_resource t;
        pipe_resource_reference(&c->overlay, NULL);
        memset(&t, 0, sizeof t);
        t.target = PIPE_TEXTURE_2D;
        t.format = PIPE_FORMAT_R8G8B8A8_UNORM;
        t.width0 = width;
        t.height0 = height;
        t.depth0 = 1;
        t.array_size = 1;
        t.bind = PIPE_BIND_SAMPLER_VIEW;
        c->overlay = dev.screen->resource_create(dev.screen, &t);
        if (!c->overlay)
            return -1;
        c->overlay_serial = serial + 1;         /* (filled below) */
    }
    if (c->overlay_serial != serial) {
        u_box_2d(0, 0, width, height, &box);
        pipe->texture_subdata(pipe, c->overlay, 0, 0, &box, rgba, stride, 0);
        c->overlay_serial = serial;
    }
    if (x + w > (int) dst->width0)
        w = (int) dst->width0 - x;
    if (y + h > (int) dst->height0)
        h = (int) dst->height0 - y;
    if (w <= 0 || h <= 0)
        return -1;
    memset(&bi, 0, sizeof bi);
    bi.src.resource = c->overlay;
    bi.src.format = c->overlay->format;
    u_box_2d(0, 0, w, h, &bi.src.box);
    bi.dst.resource = dst;
    bi.dst.format = dst->format;
    u_box_2d(x, y, w, h, &bi.dst.box);
    bi.mask = PIPE_MASK_RGBA;
    bi.filter = PIPE_TEX_FILTER_NEAREST;
    pipe->blit(pipe, &bi);
    return 0;
}

/* Buffers the GPU module refused since this was last asked (v3d_bo_alloc
   gave stand-ins: what needed them wasn't drawn): GL_OUT_OF_MEMORY in the
   current context, for its next glGetError. The count. */
int v3dm_report_oom(void)
{
    struct st_context *st;
    int n;
    if (!dev.screen)
        return 0;
    if (dev.kind == KIND_ETNAVIV)       /* (20.3.5-36) etna_bo_new's too */
        n = v3dm_etna_oom();
    else if (dev.kind == KIND_V3D)
        n = p_atomic_xchg(&v3d_screen(dev.screen)->riscos_oom, 0);
    else
        return 0;
    if (n > 0)
        gt_finish_current();
    if (n > 0 && (st = st_api_get_current()) != NULL)
        _mesa_error(st->ctx, GL_OUT_OF_MEMORY, "the GPU's memory is full (%d buffers refused)", n);
    return n;
}

void *v3dm_fence_create(v3dm_context *c)
{
    struct pipe_fence_handle *f = NULL;
    if (!c || !dev.screen || !dev.screen->fence_finish || !dev.screen->fence_reference)
        return NULL;
    gt_finish(c);
    st_context_flush(c->st, 0, &f, NULL, NULL);
    if (c->fb)
        c->unflushed = 0;               /* (an overlapped frame's jobs went too) */
    return f;
}

int v3dm_fence_wait(void *fence, unsigned long long timeout_ns)
{
    if (!fence || !dev.screen)
        return 1;
    return dev.screen->fence_finish(dev.screen, NULL, (struct pipe_fence_handle *) fence, timeout_ns) ? 1 : 0;
}

/* (20.3.5-32, interface version 14) the fence as the GPU module's own
   number: etnaviv's (one counter for the GPU, good from any file, so the
   browser task's present can wait on the web task's render with
   RISC3D's IN_FENCE). The flush that made the fence submitted the
   context's work, the resolve into image memory included. On the Pi 4,
   V3DRender's form of the flush's job, where its published fences are
   there (0.59 on). 0 elsewhere. */
/* (20.3.5-32) v3d's pipe_fence_handle, as v3d_fence.c has it (private
   there; riscos-mesa's patch adds the published fence {seq, queue} that
   v3d_fence_riscos_note reads at the flush, from V3DRender's published
   fences, 0.59 on) */
struct v3dm_v3d_fence_mirror {
    struct pipe_reference reference;
    int fd;
    bool riscos_has;
    uint32_t riscos_seq, riscos_queue;
};

unsigned v3dm_fence_number(void *fence)
{
    if (!fence)
        return 0;
    if (dev.kind == KIND_ETNAVIV)
        return v3dm_etna_fence_number(fence);
    if (dev.kind == KIND_V3D) {
        /* V3DRender's own form (0.62 on): queue << 29 | job's low 29 bits */
        const struct v3dm_v3d_fence_mirror *f = (const struct v3dm_v3d_fence_mirror *) fence;
        if (!f->riscos_has || f->riscos_queue > 7 || !f->riscos_seq)
            return 0;
        return f->riscos_queue << 29 | (f->riscos_seq & 0x1FFFFFFFu);
    }
    return 0;
}

void v3dm_fence_destroy(void *fence)
{
    struct pipe_fence_handle *f = (struct pipe_fence_handle *) fence;
    if (f && dev.screen)
        dev.screen->fence_reference(dev.screen, &f, NULL);
}

int v3dm_finish(v3dm_context *c)
{
    gt_finish(c);
    return c ? fb_finish(c, c->fb) : -1;
}

void v3dm_destroy(v3dm_context *c)
{
    if (!c)
        return;
    present_pending_wait();             /* (a late present may still read its frame) */
    gt_finish(c);
    drop_targets(c);                    /* the caller may free its memory after this */
    /* (st_destroy_context binds c while it works and then binds again
       whatever this thread had current, so c mustn't be that) */
    if (st_api_get_current() == c->st)
        st_api_make_current(NULL, NULL, NULL);
    st_context_flush(c->st, 0, NULL, NULL, NULL);
    st_destroy_context(c->st);
    if (c->gl_thread)
        drm_riscos_poll_waits(c->gl_thread, 0);
    pipe_resource_reference(&c->gs_ready, NULL);
    pipe_resource_reference(&c->gs_show, NULL);
    pipe_resource_reference(&c->gs_q[0], NULL);
    pipe_resource_reference(&c->gs_q[1], NULL);
    util_queue_fence_destroy(&c->gs_ended);
    fb_destroy(c->fb);
    pipe_resource_reference(&c->scaled, NULL);
    pipe_resource_reference(&c->overlay, NULL);
    if (c->etna_pipe) {
        c->etna_pipe->flush(c->etna_pipe, NULL, 0);
        c->etna_pipe->destroy(c->etna_pipe);
        c->etna_pipe = NULL;
    }
    {
        unsigned i;
        for (i = 0; i < V3DM_SPARE_FBS; i++)
            fb_destroy(c->spare[i]);
    }
    FREE(c);
}

/* Copying out of the GPU's buffers, which the CPU sees uncached: reads
   are slow, and slowest a word at a time, so 128 bytes go at once through
   VFP's 16 upper double registers (VFPv3-D32: every ARMv7 target here;
   d16-d31 need no saving). Then the rest a word at a time. */
static void copy_from_gpu(void *dst, const void *src, size_t n)
{
#if defined(__arm__) && defined(__ARM_FP)
    unsigned char *d = (unsigned char *) dst;
    const unsigned char *s = (const unsigned char *) src;
    if ((((uintptr_t) d | (uintptr_t) s) & 7) == 0) {
        /* Each 128-byte store mustn't be the first touch of a page
           ARMEABISupport maps on demand (a thread's stack, if the caller's
           buffer is there; malloc'd and mmap'd memory is mapped when it's
           allocated):
           it completes at most 60 bytes of such an access (UnixLib
           5.0.3.11-rc8, M3). Loading a byte from each page first maps it
           the ordinary way. */
        if (n >= 128) {
            uintptr_t last = (uintptr_t) d + (n & ~(size_t) 127) - 1, p;
            for (p = (uintptr_t) d; ; p = (p | 4095) + 1) {
                (void) *(const volatile unsigned char *) p;
                if ((p | 4095) >= last)
                    break;
            }
        }
        while (n >= 128) {
            __asm__ volatile("vldmia %0!, {d16-d31}\n\tvstmia %1!, {d16-d31}"
                             : "+r"(s), "+r"(d) : : "memory",
                               "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23",
                               "d24", "d25", "d26", "d27", "d28", "d29", "d30", "d31");
            n -= 128;
        }
    }
    memcpy(d, s, n);
#else
    memcpy(dst, src, n);
#endif
}

/* The frame is a window-system framebuffer (Mesa draws it with y
   flipped), so its row 0 is the top one. */
int v3dm_read(v3dm_context *c, void *pixels, int row_bytes, int top_first)
{
    struct pipe_context *pipe;
    struct pipe_resource *res;
    struct pipe_transfer *t = NULL;
    struct pipe_box box;
    const unsigned char *src;
    unsigned y, x, w, h;
    int bgra;
    if (!c || !c->fb)
        return -1;
    gt_finish(c);
    res = c->fb->textures[ST_ATTACHMENT_BACK_LEFT] ? c->fb->textures[ST_ATTACHMENT_BACK_LEFT]
                                                   : c->fb->textures[ST_ATTACHMENT_FRONT_LEFT];
    if (c->fb->rotated && c->fb->other)
        res = c->fb->other;             /* (overlapped: the newest finished frame) */
    if (c->gs_started && c->gs_ready)
        res = c->gs_ready;              /* (20.3.5-30: V3DM$GLThread swaps: the frame last ended) */
    if (!res)
        return -1;
    w = c->fb->width;
    h = c->fb->height;
    bgra = res->format == PIPE_FORMAT_B8G8R8A8_UNORM;
    st_context_flush(c->st, 0, NULL, NULL, NULL);
    pipe = c->st->pipe;
    u_box_2d(0, 0, w, h, &box);
    src = (const unsigned char *) pipe->texture_map(pipe, res, 0, PIPE_MAP_READ, &box, &t);
    if (!src)
        return -1;
    if (res->format != PIPE_FORMAT_R8G8B8A8_UNORM && !bgra) {
        /* 16-bit colour: each row unpacked to R,G,B,A bytes (through a
           cached copy: the frame is uncached) */
        unsigned bytes = w * util_format_get_blocksize(res->format);
        unsigned char *tmp = (unsigned char *) malloc(bytes);
        if (!tmp) {
            pipe->texture_unmap(pipe, t);
            return -1;
        }
        for (y = 0; y < h; y++) {
            copy_from_gpu(tmp, src + (size_t) y * t->stride, bytes);
            util_format_unpack_rgba_8unorm_rect(res->format,
                                                (uint8_t *) pixels + (size_t) (top_first ? y : h - 1 - y) * row_bytes,
                                                (unsigned) row_bytes, tmp, bytes, w, 1);
        }
        free(tmp);
        pipe->texture_unmap(pipe, t);
        return 0;
    }
    if (!bgra && top_first && t->stride == w * 4 && (unsigned) row_bytes == w * 4) {
        copy_from_gpu(pixels, src, (size_t) w * h * 4);     /* the whole frame at once */
        pipe->texture_unmap(pipe, t);
        return 0;
    }
    for (y = 0; y < h; y++) {
        const unsigned char *row = src + (size_t) y * t->stride;
        unsigned char *out = (unsigned char *) pixels + (size_t) (top_first ? y : h - 1 - y) * row_bytes;
        copy_from_gpu(out, row, (size_t) w * 4);
        if (bgra) {                     /* then R and B swapped, in cached memory */
            uint32_t *p = (uint32_t *) out;
            for (x = 0; x < w; x++)
                p[x] = (p[x] & 0xFF00FF00u) | ((p[x] & 0xFF) << 16) | ((p[x] >> 16) & 0xFF);
        }
    }
    pipe->texture_unmap(pipe, t);
    return 0;
}

const char *v3dm_formats(v3dm_context *c)
{
    static char text[96];
    if (!c)
        return "";
    snprintf(text, sizeof text, "colour %s, depth/stencil %s",
             util_format_short_name(c->visual.color_format),
             util_format_short_name(c->visual.depth_stencil_format));
    return text;
}
