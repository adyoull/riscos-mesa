/*
 * egl/parts/extensions.c - the extensions: partial update, lock surface, sync objects, platform, debug, EGL_RISCOS_wimp_window, eglGetProcAddress.
 * Part of egl_riscos.c: it is compiled by being included from there, as
 * one unit with the other parts (so their helpers stay private to the
 * library), not on its own. MIT licence (see LICENSE).
 */

#include "../egl_internal.h"

/* ------------------------------------------------------------------ */
/* EGL_KHR_partial_update                                              */

EGLAPI EGLBoolean EGLAPIENTRY eglSetDamageRegionKHR(EGLDisplay dpy, EGLSurface surface,
                                                    EGLint *rects, EGLint n_rects)
{
    egl_display *d;
    egl_surface *s;
    int i;

    ENTER();
    if (!(d = get_display(dpy, 1)) || !(s = get_surface(d, surface)))
        return EGL_FALSE;
    if (!cur_context() || cur_context()->draw != s || s->kind != SURF_WINDOW ||
        s->swap_behavior == EGL_BUFFER_PRESERVED)
        return fail(EGL_BAD_MATCH);
    if (n_rects < 0 || (n_rects > 0 && !rects))
        return fail(EGL_BAD_PARAMETER);
    if (!s->age_queried || s->n_damage >= 0)
        return fail(EGL_BAD_ACCESS);    /* age not asked for, or already set */
    if (n_rects == 0) {
        s->n_damage = 0;                /* whole surface */
        return ok();
    }
    if (n_rects > MAX_DAMAGE) {
        /* keep their bounding box */
        int x0 = rects[0], y0 = rects[1];
        int x1 = x0 + rects[2], y1 = y0 + rects[3];
        for (i = 1; i < n_rects; i++) {
            if (rects[i * 4] < x0) x0 = rects[i * 4];
            if (rects[i * 4 + 1] < y0) y0 = rects[i * 4 + 1];
            if (rects[i * 4] + rects[i * 4 + 2] > x1) x1 = rects[i * 4] + rects[i * 4 + 2];
            if (rects[i * 4 + 1] + rects[i * 4 + 3] > y1) y1 = rects[i * 4 + 1] + rects[i * 4 + 3];
        }
        s->damage[0] = x0; s->damage[1] = y0;
        s->damage[2] = x1 - x0; s->damage[3] = y1 - y0;
        s->n_damage = 1;
        return ok();
    }
    memcpy(s->damage, rects, n_rects * 4 * sizeof rects[0]);
    s->n_damage = n_rects;
    return ok();
}

/* ------------------------------------------------------------------ */
/* EGL_KHR_lock_surface3                                               */

EGLAPI EGLBoolean EGLAPIENTRY eglLockSurfaceKHR(EGLDisplay dpy, EGLSurface surface,
                                                const EGLint *attrib_list)
{
    egl_display *d;
    egl_surface *s;
    int i;

    ENTER();
    if (!(d = get_display(dpy, 1)) || !(s = get_surface(d, surface)))
        return EGL_FALSE;
    for (i = 0; attrib_list && attrib_list[i] != EGL_NONE; i += 2) {
        EGLint a = attrib_list[i], v = attrib_list[i + 1];
        if (a == EGL_MAP_PRESERVE_PIXELS_KHR)
            continue;                   /* contents are always kept */
        if (a == EGL_LOCK_USAGE_HINT_KHR &&
            !(v & ~(EGL_READ_SURFACE_BIT_KHR | EGL_WRITE_SURFACE_BIT_KHR)))
            continue;
        return fail(EGL_BAD_ATTRIBUTE);
    }
    if (s->locked || s->bound)
        return fail(EGL_BAD_ACCESS);
    if (s->kind == SURF_WINDOW) {
        screen_info scr;
        read_screen(&scr);              /* the window may have changed size */
        if (update_window_buffer(s, &scr) < 0)
            return EGL_FALSE;
    }
    s->locked = 1;
    s->ever_locked = 1;
    return ok();
}

EGLAPI EGLBoolean EGLAPIENTRY eglUnlockSurfaceKHR(EGLDisplay dpy, EGLSurface surface)
{
    egl_display *d;
    egl_surface *s;
    ENTER();
    if (!(d = get_display(dpy, 1)) || !(s = get_surface(d, surface)))
        return EGL_FALSE;
    if (!s->locked)
        return fail(EGL_BAD_ACCESS);
    s->locked = 0;
    return ok();
}

/* ------------------------------------------------------------------ */
/* EGL_KHR_fence_sync, EGL_KHR_reusable_sync, EGL_KHR_wait_sync         */
/* (20.3.5-27) A fence made in a GPU context (the GPU library, 11 on) is
   the GPU's own: making it submits the context's work and waits for
   nothing; eglClientWaitSyncKHR waits for that work only (with EGL's lock
   released, so the program's other threads go on using EGL), and
   eglWaitSyncKHR likewise. Before, every fence was a glFinish under the
   lock, a pbuffer surface read back too, which cost the web browser's
   GPU tile painting most of its gain.
   Otherwise rendering is done by the CPU, in order: a fence is signalled as soon as
   it's made (after glFinish). eglClientWaitSyncKHR doesn't wait: on an
   unsignalled reusable sync it returns EGL_TIMEOUT_EXPIRED_KHR at once,
   whatever the timeout. (Another thread could signal it meanwhile; a
   program that relies on that has to poll. Blocking would also stop the
   whole desktop, which is cooperatively multitasked.) */

/* A GPU fence's work done yet? timeout_ns 0: just ask, under the lock;
   otherwise waited for with EGL's lock released. The sync may be
   destroyed meanwhile: the last waiter frees it. Its status after. */
static EGLint sync_update(egl_sync *y, unsigned long long timeout_ns)
{
    void *f = y->gpu_fence;
    int done;
    if (!f || y->status == EGL_SIGNALED_KHR)
        return y->status;
    if (!timeout_ns) {
        done = r3d_gpu_fence_wait(f, 0);
    } else {
        y->waiters++;
        pthread_mutex_unlock(&egl_mutex);
        done = r3d_gpu_fence_wait(f, timeout_ns);
        pthread_mutex_lock(&egl_mutex);
        y->waiters--;
    }
    if (done)
        y->status = EGL_SIGNALED_KHR;
    /* (20.3.5-33) not while another thread is still in its wait for it:
       the last one out destroys it */
    if (y->status == EGL_SIGNALED_KHR && y->gpu_fence && !y->waiters) {
        r3d_gpu_fence_destroy(y->gpu_fence);
        y->gpu_fence = NULL;
    }
    return y->status;
}

static void sync_free(egl_sync *y)
{
    if (y->waiters) {
        y->destroyed = 1;               /* (a waiter frees it) */
        return;
    }
    if (y->gpu_fence)
        r3d_gpu_fence_destroy(y->gpu_fence);
    y->magic = 0;
    free(y);
}

static egl_sync *get_sync(egl_display *d, EGLSyncKHR sync)
{
    egl_sync *y;
    for (y = d->syncs; y; y = y->next)
        if (y == (egl_sync *) sync) {
            egl_obj_label = y->label;
            return y;
        }
    fail(EGL_BAD_PARAMETER);
    return NULL;
}

EGLAPI EGLSyncKHR EGLAPIENTRY eglCreateSyncKHR(EGLDisplay dpy, EGLenum type,
                                               const EGLint *attrib_list)
{
    egl_display *d;
    egl_sync *y;

    ENTER();
    if (!(d = get_display(dpy, 1)))
        return EGL_NO_SYNC_KHR;
    if (attrib_list && attrib_list[0] != EGL_NONE) {
        fail(EGL_BAD_ATTRIBUTE);
        return EGL_NO_SYNC_KHR;
    }
    if (type != EGL_SYNC_FENCE_KHR && type != EGL_SYNC_REUSABLE_KHR) {
        fail(EGL_BAD_ATTRIBUTE);
        return EGL_NO_SYNC_KHR;
    }
    if (type == EGL_SYNC_FENCE_KHR && !cur_context()) {
        fail(EGL_BAD_MATCH);
        return EGL_NO_SYNC_KHR;
    }
    y = (egl_sync *) calloc(1, sizeof *y);
    if (!y) {
        fail(EGL_BAD_ALLOC);
        return EGL_NO_SYNC_KHR;
    }
    y->magic = MAGIC_SYNC;
    y->type = type;
    if (type == EGL_SYNC_FENCE_KHR) {
        egl_context *c = thr()->active;
        if (c && c->r3d)
            y->gpu_fence = r3d_gpu_fence_create();
        if (y->gpu_fence) {
            y->status = EGL_UNSIGNALED_KHR;
        } else {
            glFinish();
            y->status = EGL_SIGNALED_KHR;
        }
    } else {
        y->status = EGL_UNSIGNALED_KHR;
    }
    y->next = d->syncs;
    d->syncs = y;
    ok();
    return (EGLSyncKHR) y;
}

EGLAPI EGLBoolean EGLAPIENTRY eglDestroySyncKHR(EGLDisplay dpy, EGLSyncKHR sync)
{
    egl_display *d;
    egl_sync *y, **p;
    ENTER();
    if (!(d = get_display(dpy, 1)) || !(y = get_sync(d, sync)))
        return EGL_FALSE;
    for (p = &d->syncs; *p; p = &(*p)->next)
        if (*p == y) {
            *p = y->next;
            break;
        }
    sync_free(y);
    return ok();
}

EGLAPI EGLint EGLAPIENTRY eglClientWaitSyncKHR(EGLDisplay dpy, EGLSyncKHR sync,
                                               EGLint flags, EGLTimeKHR timeout)
{
    egl_display *d;
    egl_sync *y;
    EGLint status;
    ENTER();
    if (!(d = get_display(dpy, 1)) || !(y = get_sync(d, sync)))
        return EGL_FALSE;
    if ((flags & EGL_SYNC_FLUSH_COMMANDS_BIT_KHR) && thr()->active && !y->gpu_fence)
        glFlush();                      /* (a GPU fence's work was submitted when it was made) */
    status = sync_update(y, timeout == EGL_FOREVER_KHR ? ~0ull : (unsigned long long) timeout);
    if (y->destroyed && !y->waiters) {
        sync_free(y);                   /* (destroyed while this thread waited) */
        y = NULL;
    }
    ok();
    return status == EGL_SIGNALED_KHR ? EGL_CONDITION_SATISFIED_KHR : EGL_TIMEOUT_EXPIRED_KHR;
}

EGLAPI EGLBoolean EGLAPIENTRY eglGetSyncAttribKHR(EGLDisplay dpy, EGLSyncKHR sync,
                                                  EGLint attribute, EGLint *value)
{
    egl_display *d;
    egl_sync *y;
    ENTER();
    if (!(d = get_display(dpy, 1)) || !(y = get_sync(d, sync)))
        return EGL_FALSE;
    if (!value)
        return fail(EGL_BAD_PARAMETER);
    switch (attribute) {
    case EGL_SYNC_TYPE_KHR:   *value = y->type; break;
    case EGL_SYNC_STATUS_KHR: *value = sync_update(y, 0); break;
    case EGL_SYNC_CONDITION_KHR:
        if (y->type != EGL_SYNC_FENCE_KHR)
            return fail(EGL_BAD_ATTRIBUTE);
        *value = EGL_SYNC_PRIOR_COMMANDS_COMPLETE_KHR;
        break;
    case EGL_SYNC_GPU_FENCE_RISCOS:     /* (20.3.5-32) the GPU module's own number; 0: nothing to wait for */
        if (y->type != EGL_SYNC_FENCE_KHR)
            return fail(EGL_BAD_ATTRIBUTE);
        *value = y->gpu_fence && y->status != EGL_SIGNALED_KHR ? (EGLint) r3d_gpu_fence_number(y->gpu_fence) : 0;
        break;
    default:
        return fail(EGL_BAD_ATTRIBUTE);
    }
    return ok();
}

EGLAPI EGLBoolean EGLAPIENTRY eglSignalSyncKHR(EGLDisplay dpy, EGLSyncKHR sync, EGLenum mode)
{
    egl_display *d;
    egl_sync *y;
    ENTER();
    if (!(d = get_display(dpy, 1)) || !(y = get_sync(d, sync)))
        return EGL_FALSE;
    if (y->type != EGL_SYNC_REUSABLE_KHR)
        return fail(EGL_BAD_MATCH);
    if (mode != EGL_SIGNALED_KHR && mode != EGL_UNSIGNALED_KHR)
        return fail(EGL_BAD_PARAMETER);
    y->status = mode;
    return ok();
}

EGLAPI EGLint EGLAPIENTRY eglWaitSyncKHR(EGLDisplay dpy, EGLSyncKHR sync, EGLint flags)
{
    egl_display *d;
    egl_sync *y;
    ENTER();
    if (!(d = get_display(dpy, 1)) || !(y = get_sync(d, sync)))
        return EGL_FALSE;
    if (!cur_context())
        return fail(EGL_BAD_MATCH);
    if (flags != 0)
        return fail(EGL_BAD_PARAMETER);
    /* A GPU fence: the work it follows done before this context's next
       (waited for here: the GPU module can't make one job wait for
       another's sync file). A software one: GL runs in order on the CPU
       anyway. */
    sync_update(y, ~0ull);
    if (y->destroyed && !y->waiters)
        sync_free(y);
    return ok();
}

/* ------------------------------------------------------------------ */
/* EGL_KHR_image_base, EGL_KHR_image_pixmap                            */
/* An image is a 32bpp sprite (the same native pixmaps as pixmap
   surfaces). It holds no copy: a GL texture made from it with
   glEGLImageTargetTexture2DOES (GL_OES_EGL_image) uses the sprite's pixels
   in place, so whatever the program writes into the sprite shows at the
   next draw. Mesa asks this library what an image handle is through
   image_lookup, registered with OSMesaSetImageLookup by eglInitialize.
   The sprite must stay in memory while a texture uses it, even after the
   image is destroyed. */

static egl_image *get_image(egl_display *d, EGLImageKHR image)
{
    egl_image *m;
    for (m = d->images; m; m = m->next)
        if (m == (egl_image *) image) {
            egl_obj_label = m->label;
            return m;
        }
    fail(EGL_BAD_PARAMETER);
    return NULL;
}

/* OSMesaImageLookupFunc: called by Mesa from glEGLImageTargetTexture2DOES,
   on the GL thread, so it takes the lock: another thread may be creating or
   destroying images at the same time. */
static GLboolean image_lookup(void *image, OSMesaImage *desc)
{
    egl_image *m;
    LOCK();
    if (!display.initialised)
        return GL_FALSE;
    for (m = display.images; m; m = m->next)
        if (m == (egl_image *) image && !m->gpu) {   /* (not the GPU library's) */
            desc->pixels = m->pixels;
            desc->width = m->w;
            desc->height = m->h;
            desc->row_bytes = m->w * 4;
            desc->format = m->layout == LAYOUT_TRGB ? OSMESA_BGRA : OSMESA_RGBA;
            return GL_TRUE;
        }
    return GL_FALSE;
}

/* The GPU library's image for an EGL image of EGL_RISCOS_image_memory (for
   glEGLImageTarget* on a context it draws), or NULL */
static void *gpu_image_lookup(void *image)
{
    egl_image *m;
    LOCK();
    if (!display.initialised)
        return NULL;
    for (m = display.images; m; m = m->next)
        if (m == (egl_image *) image)
            return m->gpu;
    return NULL;
}

/* EGL_RISCOS_image_memory: listed (and its images made) where the GPU
   library draws OpenGL ES (natively, through RISC3D and V3DRender) */
static int images_in_memory(void)
{
    return riscos_mesa_pick_renderer(EGL_OPENGL_ES_API, 0, 0) == RISCOS_MESA_RISC3D && r3d_can_image();
}

/* EGL_RISCOS_image_memory: an image over the program's own memory, drawn
   into (or read) by the GPU in place. buffer: the memory, 4 KB aligned;
   EGL_WIDTH, EGL_HEIGHT (1-4096), EGL_ROW_BYTES_RISCOS (a multiple of 16,
   at least 4 x width; default 4 x width), EGL_LINUX_DRM_FOURCC_EXT
   (DRM_FORMAT_ARGB8888, the default, XRGB8888, ABGR8888 or XBGR8888).
   Whole pages from buffer to the end of its last row are mapped. */
#define FOURCC_I420 0x32315559u        /* DRM_FORMAT_YUV420 ('YU12'): Y, then U, then V */
#define FOURCC_YV12 0x32315659u        /* DRM_FORMAT_YVU420 ('YV12'): Y, then V, then U */
#define FOURCC_NV12 0x3231564Eu        /* DRM_FORMAT_NV12: Y, then U and V interleaved */

/* (20.3.5-32) EGL_RISCOS_image_memory_yuv: the YUV formats the GPU can
   make images of now (bits 1 I420, 2 YV12, 4 NV12), 0 none */
static unsigned yuv_formats(void)
{
    return images_in_memory() ? r3d_yuv_formats() : 0;
}

static int yuv_format_bit(unsigned fourcc)
{
    return fourcc == FOURCC_I420 ? 1 : fourcc == FOURCC_YV12 ? 2 : fourcc == FOURCC_NV12 ? 4 : 0;
}

/* EGL_RISCOS_image_memory_yuv: a hardware video decoder's picture (the
   planes at offsets in one block of memory, 4 KB aligned), for
   glEGLImageTargetTexture2DOES (GL_TEXTURE_EXTERNAL_OES or
   GL_TEXTURE_2D): the GPU makes an RGB copy of the picture each time the
   image is bound, as the memory gets a new picture behind its back */
static egl_image *create_yuv_image(EGLClientBuffer buffer, int w, int h, unsigned fourcc, const unsigned *offsets,
                                   const unsigned *pitches, const int *pitch_given, EGLint space, EGLint range)
{
    unsigned flags = 0;
    egl_image *m;
    void *gpu;
    if (!(yuv_formats() & yuv_format_bit(fourcc))) {
        fail(EGL_BAD_MATCH);            /* (the GPU can't convert it now: V3DM$Trace says why) */
        return NULL;
    }
    if (!buffer || ((uintptr_t) buffer & 4095) || w <= 0 || h <= 0 || w > 4096 || h > 4096 ||
        !pitch_given[0] || !pitch_given[1] || (fourcc != FOURCC_NV12 && !pitch_given[2])) {
        fail(EGL_BAD_PARAMETER);
        return NULL;
    }
    if (space == EGL_ITU_REC709_EXT)
        flags |= 1;                     /* (BT.709; else BT.601) */
    else if (space != EGL_ITU_REC601_EXT) {
        fail(EGL_BAD_MATCH);            /* (BT.2020) */
        return NULL;
    }
    if (range == EGL_YUV_FULL_RANGE_EXT)
        flags |= 2;
    for (m = display.images; m; m = m->next)
        if (m->gpu && m->pixels == (void *) buffer) {
            fail(EGL_BAD_ACCESS);       /* already an image */
            return NULL;
        }
    m = (egl_image *) calloc(1, sizeof *m);
    gpu = m ? r3d_image_create_yuv((void *) buffer, 0, w, h, fourcc, offsets, pitches, flags) : NULL;
    if (!gpu) {                         /* (V3DM$Trace says why: full range on the i.MX6, say) */
        EGLint e = m ? EGL_BAD_MATCH : EGL_BAD_ALLOC;
        free(m);
        fail(e);
        return NULL;
    }
    m->gpu = gpu;
    m->pixels = (void *) buffer;
    m->w = w;
    m->h = h;
    m->layout = LAYOUT_TRGB;
    m->yuv = 1;
    return m;
}

static egl_image *create_memory_image(EGLClientBuffer buffer, const EGLint *attrib_list)
{
    int i, w = 0, h = 0, row_bytes = 0, pitch_given[3] = { 0, 0, 0 }, planes = 0;
    unsigned fourcc = 0x34325241;       /* DRM_FORMAT_ARGB8888 ('AR24'): B,G,R,A bytes */
    unsigned offsets[3] = { 0, 0, 0 }, pitches[3] = { 0, 0, 0 };
    EGLint space = EGL_ITU_REC601_EXT, range = EGL_YUV_NARROW_RANGE_EXT;
    egl_image *m;
    void *gpu;

    for (i = 0; attrib_list && attrib_list[i] != EGL_NONE; i += 2) {
        EGLint v = attrib_list[i + 1];
        switch (attrib_list[i]) {
        case EGL_WIDTH:                 w = v; break;
        case EGL_HEIGHT:                h = v; break;
        case EGL_ROW_BYTES_RISCOS:      row_bytes = v; break;
        case EGL_LINUX_DRM_FOURCC_EXT:  fourcc = (unsigned) v; break;
        /* (20.3.5-32) EGL_RISCOS_image_memory_yuv: as EGL_EXT_image_dma_buf_import's */
        case EGL_DMA_BUF_PLANE0_OFFSET_EXT: offsets[0] = (unsigned) v; planes = 1; if (v < 0) goto bad; break;
        case EGL_DMA_BUF_PLANE1_OFFSET_EXT: offsets[1] = (unsigned) v; planes = 1; if (v < 0) goto bad; break;
        case EGL_DMA_BUF_PLANE2_OFFSET_EXT: offsets[2] = (unsigned) v; planes = 1; if (v < 0) goto bad; break;
        case EGL_DMA_BUF_PLANE0_PITCH_EXT:  pitches[0] = (unsigned) v; pitch_given[0] = v > 0; planes = 1; break;
        case EGL_DMA_BUF_PLANE1_PITCH_EXT:  pitches[1] = (unsigned) v; pitch_given[1] = v > 0; planes = 1; break;
        case EGL_DMA_BUF_PLANE2_PITCH_EXT:  pitches[2] = (unsigned) v; pitch_given[2] = v > 0; planes = 1; break;
        case EGL_YUV_COLOR_SPACE_HINT_EXT:
            if (v != EGL_ITU_REC601_EXT && v != EGL_ITU_REC709_EXT && v != EGL_ITU_REC2020_EXT)
                goto bad;
            space = v;
            break;
        case EGL_SAMPLE_RANGE_HINT_EXT:
            if (v != EGL_YUV_FULL_RANGE_EXT && v != EGL_YUV_NARROW_RANGE_EXT)
                goto bad;
            range = v;
            break;
        case EGL_IMAGE_PRESERVED_KHR:
            if (v == EGL_TRUE || v == EGL_FALSE)
                break;
            /* fall through */
        default:
        bad:
            fail(EGL_BAD_PARAMETER);
            return NULL;
        }
    }
    if (yuv_format_bit(fourcc)) {
        if (row_bytes) {
            fail(EGL_BAD_PARAMETER);    /* (a YUV picture's rows are its planes' pitches) */
            return NULL;
        }
        return create_yuv_image(buffer, w, h, fourcc, offsets, pitches, pitch_given, space, range);
    }
    if (planes) {
        fail(EGL_BAD_PARAMETER);        /* (plane attributes: YUV formats only) */
        return NULL;
    }
    if (!row_bytes)
        row_bytes = w * 4;
    if (!buffer || ((uintptr_t) buffer & 4095) || w <= 0 || h <= 0 || w > 4096 || h > 4096 ||
        row_bytes < w * 4 || (row_bytes & 15) ||
        (fourcc != 0x34325241 && fourcc != 0x34325258 && fourcc != 0x34324241 && fourcc != 0x34324258)) {
        fail(EGL_BAD_PARAMETER);        /* (AR24, XR24, AB24, XB24) */
        return NULL;
    }
    for (m = display.images; m; m = m->next)
        if (m->gpu && m->pixels == (void *) buffer) {
            fail(EGL_BAD_ACCESS);       /* already an image */
            return NULL;
        }
    m = (egl_image *) calloc(1, sizeof *m);
    gpu = m ? r3d_image_create((void *) buffer, row_bytes, w, h, fourcc) : NULL;
    if (!gpu) {                         /* (V3DM$Trace says why) */
        free(m);
        fail(EGL_BAD_ALLOC);
        return NULL;
    }
    m->gpu = gpu;
    m->pixels = (void *) buffer;
    m->w = w;
    m->h = h;
    m->layout = fourcc == 0x34325241 || fourcc == 0x34325258 ? LAYOUT_TRGB : LAYOUT_TBGR;
    return m;
}

EGLAPI EGLImageKHR EGLAPIENTRY eglCreateImageKHR(EGLDisplay dpy, EGLContext ctx, EGLenum target,
                                                 EGLClientBuffer buffer, const EGLint *attrib_list)
{
    egl_display *d;
    egl_image *m;
    int i, w, h, layout;
    void *pixels;

    ENTER();
    if (!(d = get_display(dpy, 1)))
        return EGL_NO_IMAGE_KHR;
    if (target == EGL_MEMORY_RISCOS) {
        if (ctx != EGL_NO_CONTEXT || !images_in_memory()) {
            fail(EGL_BAD_PARAMETER);    /* (no GPU library drawing here) */
            return EGL_NO_IMAGE_KHR;
        }
        if (!(m = create_memory_image(buffer, attrib_list)))
            return EGL_NO_IMAGE_KHR;
    } else {
        for (i = 0; attrib_list && attrib_list[i] != EGL_NONE; i += 2)
            if (attrib_list[i] != EGL_IMAGE_PRESERVED_KHR ||
                (attrib_list[i + 1] != EGL_TRUE && attrib_list[i + 1] != EGL_FALSE)) {
                fail(EGL_BAD_PARAMETER);
                return EGL_NO_IMAGE_KHR;
            }
        /* EGL_KHR_image_pixmap: sprites only, and no context */
        if (target != EGL_NATIVE_PIXMAP_KHR || ctx != EGL_NO_CONTEXT ||
            !pixmap_info((void *) buffer, &w, &h, &layout, &pixels) ||
            layout == LAYOUT_565) {     /* (images: 32 bpp sprites only) */
            fail(EGL_BAD_PARAMETER);
            return EGL_NO_IMAGE_KHR;
        }
        for (m = d->images; m; m = m->next)
            if (m->sprite == (const void *) buffer) {
                fail(EGL_BAD_ACCESS);   /* already an image */
                return EGL_NO_IMAGE_KHR;
            }
        m = (egl_image *) calloc(1, sizeof *m);
        if (!m) {
            fail(EGL_BAD_ALLOC);
            return EGL_NO_IMAGE_KHR;
        }
        m->sprite = (const void *) buffer;
        m->pixels = pixels;
        m->w = w;
        m->h = h;
        m->layout = layout;
    }
    m->magic = MAGIC_IMAGE;
    m->next = d->images;
    d->images = m;
    ok();
    return (EGLImageKHR) m;
}

EGLAPI EGLBoolean EGLAPIENTRY eglDestroyImageKHR(EGLDisplay dpy, EGLImageKHR image)
{
    egl_display *d;
    egl_image *m, **p;
    ENTER();
    if (!(d = get_display(dpy, 1)) || !(m = get_image(d, image)))
        return EGL_FALSE;
    for (p = &d->images; *p != m; p = &(*p)->next)
        ;
    *p = m->next;
    m->magic = 0;
    {
        egl_surface *s;                 /* (20.3.5-32: no surface shows it any more) */
        for (s = d->surfaces; s; s = s->next)
            if (m->gpu && s->yuv_gpu == m->gpu)
                s->yuv_gpu = NULL;
    }
    r3d_image_destroy(m->gpu);
    free(m);
    return ok();
}

/* (20.3.5-32) eglPresentImageRISCOS: a YUV image's picture shown as a
   window surface's, presented straight onto the screen by the GPU
   (RISC3D's YUV present: on the i.MX6 the 2D core converts and scales it
   into the screen), with no GL draw. Timed as a swap (its swap interval);
   the picture is in the screen when it returns, so the program can let
   its decoder have the buffer again. Redraws of the window (the Wimp's,
   or eglPlotSurfaceRISCOS) present it again, until the surface's next
   eglSwapBuffers or another call here. EGL_FALSE: EGL_BAD_MATCH if the
   GPU can't present it here or now (draw it with GL instead), or
   EGL_BAD_PARAMETER / EGL_BAD_SURFACE. */
EGLAPI EGLBoolean EGLAPIENTRY eglPresentImageRISCOS(EGLDisplay dpy, EGLSurface surface, EGLImage image)
{
    egl_display *d;
    egl_surface *s;
    egl_image *m;
    screen_info scr;
    unsigned presents = r3dw_presents;
    int changed;
    ENTER();
    if (!(d = get_display(dpy, 1)) || !(s = get_surface(d, surface)))
        return EGL_FALSE;
    if (!(m = get_image(d, image)))
        return EGL_FALSE;
    if (!m->gpu || !m->yuv)
        return fail(EGL_BAD_PARAMETER);         /* (not a YUV image) */
    if (s->kind != SURF_WINDOW || s->handle <= 0 || (s->fixed && !r3dw_alone(s)) || s->dmx || s->banks ||
        s->direct || s->ovl_shown || s->r3d_ovl == R3O_ON)
        return fail(EGL_BAD_MATCH);             /* (a desktop window's surface only) */
    if (!r3d_in_program() || !r3dw_present_setting())
        return fail(EGL_BAD_MATCH);
    read_screen(&scr);
    /* the window's size and the screen's mode as they are now, as a swap
       does it afterwards (a program showing only pictures makes no swaps),
       unless another thread is drawing into the surface */
    if (!s->locked && (!s->bound || s->thread == thr())) {
        changed = update_window_buffer(s, &scr);
        if (changed < 0)
            return EGL_FALSE;
        if (changed && !surface_changed(s))
            return fail(EGL_BAD_ALLOC);
    }
    s->yuv_gpu = m->gpu;
    s->swapped = 0;                     /* (the next swap's frame is shown by that swap: see swap) */
    s->yuv_failed = 0;
    est.in_swap = 1;
    r3dw_image_surf = s;
    r3dw_present_vsync(s);
    present(d, s, &scr, NULL, 0);
    r3dw_image_surf = NULL;
    est.in_swap = 0;
    if (r3dw_presents == presents)
        r3dw_late_done();               /* (nothing shown: no next present to wait at) */
    if (s->yuv_failed) {
        s->yuv_gpu = NULL;
        return fail(EGL_BAD_MATCH);
    }
    return ok();
}

/* EGL_RISCOS_image_memory (20.3.5-32): the parts of an image's memory
   that changed in the frames from now on (n_rects rectangles of x, y,
   width, height; y the memory's row, GL's y in a framebuffer object on
   it), until the next call; 0 rectangles: the whole image. The GPU need
   only write those when it finishes a frame; the rest of the memory may
   keep its old contents. */
EGLAPI EGLBoolean EGLAPIENTRY eglImageDamageRISCOS(EGLDisplay dpy, EGLImage image, const EGLint *rects,
                                                   EGLint n_rects)
{
    egl_display *d;
    egl_image *m;
    EGLint i;
    ENTER();
    if (!(d = get_display(dpy, 1)) || !(m = get_image(d, image)))
        return EGL_FALSE;
    if (!m->gpu || n_rects < 0 || (n_rects && !rects))
        return fail(EGL_BAD_PARAMETER);
    for (i = 0; i < n_rects; i++)
        if (rects[i * 4 + 2] < 0 || rects[i * 4 + 3] < 0)
            return fail(EGL_BAD_PARAMETER);
    if (r3d_image_damage(m->gpu, (const int *) rects, n_rects) < 0)
        return fail(EGL_BAD_PARAMETER);
    return ok();
}

static void destroy_images(egl_display *d)
{
    egl_image *m, *mn;
    for (m = d->images; m; m = mn) {
        mn = m->next;
        m->magic = 0;
        r3d_image_destroy(m->gpu);
        free(m);
    }
    d->images = NULL;
}

/* ------------------------------------------------------------------ */
/* EGL_EXT_platform_base with EGL_RISCOS_platform_wimp                 */
/* and EGL_MESA_platform_surfaceless                                   */

#ifndef EGL_PLATFORM_SURFACELESS_MESA
#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD
#endif

/* The surfaceless platform (for programs that draw only into framebuffer
   objects and pbuffers) is the same display; programs
   that ask for it simply make no window surfaces. */
EGLAPI EGLDisplay EGLAPIENTRY eglGetPlatformDisplayEXT(EGLenum platform, void *native_display,
                                                       const EGLint *attrib_list)
{
    ENTER();
    if (platform != EGL_PLATFORM_RISCOS && platform != EGL_PLATFORM_SURFACELESS_MESA) {
        fail(EGL_BAD_PARAMETER);
        return EGL_NO_DISPLAY;
    }
    if (attrib_list && attrib_list[0] != EGL_NONE) {
        fail(EGL_BAD_ATTRIBUTE);
        return EGL_NO_DISPLAY;
    }
    if (native_display != NULL) {
        fail(EGL_BAD_PARAMETER);        /* only the default display (the screen) */
        return EGL_NO_DISPLAY;
    }
    ok();
    return (EGLDisplay) &display;
}

EGLAPI EGLSurface EGLAPIENTRY eglCreatePlatformWindowSurfaceEXT(EGLDisplay dpy, EGLConfig config,
                                                                void *native_window,
                                                                const EGLint *attrib_list)
{
    ENTER();
    /* native_window points to the Wimp window handle (or to -1) */
    if (!native_window) {
        egl_display *d = get_display(dpy, 1);
        if (d && get_config(d, config))
            fail(EGL_BAD_NATIVE_WINDOW);
        return EGL_NO_SURFACE;
    }
    /* an int (EGLNativeWindowType is an int on RISC OS, but not in every
       build of the headers: read exactly the int the extension documents) */
    return create_window_surface(dpy, config,
                                 (EGLNativeWindowType) (long) *(const int *) native_window,
                                 attrib_list);
}

EGLAPI EGLSurface EGLAPIENTRY eglCreatePlatformPixmapSurfaceEXT(EGLDisplay dpy, EGLConfig config,
                                                                void *native_pixmap,
                                                                const EGLint *attrib_list)
{
    ENTER();
    /* native_pixmap is the sprite header pointer itself */
    return create_pixmap_surface(dpy, config, native_pixmap, attrib_list);
}

/* ------------------------------------------------------------------ */
/* EGL_KHR_debug                                                       */

EGLAPI EGLint EGLAPIENTRY eglDebugMessageControlKHR(EGLDEBUGPROCKHR callback,
                                                    const EGLAttrib *attrib_list)
{
    int i, en[4];
    ENTER();
    memcpy(en, debug_enabled, sizeof en);
    for (i = 0; attrib_list && attrib_list[i] != EGL_NONE; i += 2) {
        EGLAttrib a = attrib_list[i];
        if (a < EGL_DEBUG_MSG_CRITICAL_KHR || a > EGL_DEBUG_MSG_INFO_KHR) {
            fail(EGL_BAD_ATTRIBUTE);
            return EGL_BAD_ATTRIBUTE;
        }
        en[a - EGL_DEBUG_MSG_CRITICAL_KHR] = attrib_list[i + 1] != EGL_FALSE;
    }
    memcpy(debug_enabled, en, sizeof en);
    debug_callback = callback;
    ok();
    return EGL_SUCCESS;
}

EGLAPI EGLBoolean EGLAPIENTRY eglQueryDebugKHR(EGLint attribute, EGLAttrib *value)
{
    ENTER();
    if (!value)
        return fail(EGL_BAD_PARAMETER);
    if (attribute >= EGL_DEBUG_MSG_CRITICAL_KHR && attribute <= EGL_DEBUG_MSG_INFO_KHR)
        *value = debug_enabled[attribute - EGL_DEBUG_MSG_CRITICAL_KHR] ? EGL_TRUE : EGL_FALSE;
    else if (attribute == EGL_DEBUG_CALLBACK_KHR)
        *value = (EGLAttrib) debug_callback;
    else
        return fail(EGL_BAD_ATTRIBUTE);
    return ok();
}

EGLAPI EGLint EGLAPIENTRY eglLabelObjectKHR(EGLDisplay dpy, EGLenum objectType,
                                            EGLObjectKHR object, EGLLabelKHR label)
{
    egl_display *d;
    ENTER();
    if (objectType == EGL_OBJECT_THREAD_KHR) {
        thr()->label = label;
        ok();
        return EGL_SUCCESS;
    }
    if (!(d = get_display(dpy, 0)))
        return EGL_BAD_DISPLAY;
    switch (objectType) {
    case EGL_OBJECT_DISPLAY_KHR:
        if (object != (EGLObjectKHR) dpy)
            break;
        d->label = label;
        ok();
        return EGL_SUCCESS;
    case EGL_OBJECT_CONTEXT_KHR:
    case EGL_OBJECT_SURFACE_KHR:
    case EGL_OBJECT_SYNC_KHR:
    case EGL_OBJECT_IMAGE_KHR:
        if (!d->initialised) {
            fail(EGL_NOT_INITIALIZED);
            return EGL_NOT_INITIALIZED;
        }
        if (objectType == EGL_OBJECT_CONTEXT_KHR) {
            egl_context *c = get_context(d, (EGLContext) object);
            if (!c) break;
            c->label = label;
        } else if (objectType == EGL_OBJECT_SURFACE_KHR) {
            egl_surface *s = get_surface(d, (EGLSurface) object);
            if (!s) break;
            s->label = label;
        } else if (objectType == EGL_OBJECT_IMAGE_KHR) {
            egl_image *m = get_image(d, (EGLImageKHR) object);
            if (!m) break;
            m->label = label;
        } else {
            egl_sync *y = get_sync(d, (EGLSyncKHR) object);
            if (!y) break;
            y->label = label;
        }
        ok();
        return EGL_SUCCESS;
    }
    fail(EGL_BAD_PARAMETER);
    return EGL_BAD_PARAMETER;
}

/* ------------------------------------------------------------------ */
/* EGL_RISCOS_wimp_window                                              */

EGLAPI EGLBoolean EGLAPIENTRY eglRedrawWindowRISCOS(EGLDisplay dpy, int *block)
{
    egl_display *d;
    egl_surface *s;
    _kernel_swi_regs r;
    int more;

    ENTER();
    if (!(d = get_display(dpy, 1)))
        return EGL_FALSE;
    if (!block)
        return fail(EGL_BAD_PARAMETER);
    for (s = d->surfaces; s; s = s->next)
        if (window_surface_in(s, block[0]))
            break;
    if (!s) {
        /* DispmanX compatibility in window mode: the window shows elements. */
        riscos_dmx_placement pl;
        screen_info scr;
        for (s = d->surfaces; s; s = s->next) {
            memset(&pl, 0, sizeof pl);
            if (s->kind == SURF_WINDOW && s->dmx && !s->destroy_pending &&
                __riscos_dispmanx_placement && __riscos_dispmanx_placement(s->dmx, &pl) &&
                pl.window == block[0])
                break;
        }
        if (!s)
            return fail(EGL_BAD_NATIVE_WINDOW);
        r.r[1] = (int) block;
        if (_kernel_swi(Wimp_RedrawWindow, &r, &r) != NULL)
            return fail(EGL_BAD_NATIVE_WINDOW);
        read_screen(&scr);
        if (pl.visible && s->sprite)
            dmx_window_loop(s, &scr, &pl, block, r.r[0]);
        else
            for (more = r.r[0]; more; more = next_redraw_rect(block))
                ;
        return ok();
    }
    ovl_check_all(d);                   /* overlays: something may cover them now */
    r.r[1] = (int) block;
    if (_kernel_swi(Wimp_RedrawWindow, &r, &r) != NULL)
        return fail(EGL_BAD_NATIVE_WINDOW);
    plot_loop(d, block[0], NULL, block, r.r[0]);
    return ok();
}

/* EGL_RISCOS_overlay: a program that stops calling eglSwapBuffers (a
   paused video) calls this on null events, so its overlays still hide
   when a window or menu covers them and come back afterwards. */
EGLAPI EGLBoolean EGLAPIENTRY eglCheckOverlaysRISCOS(EGLDisplay dpy)
{
    egl_display *d;
    ENTER();
    if (!(d = get_display(dpy, 1)))
        return EGL_FALSE;
    ovl_check_all(d);
    return ok();
}

/* EGL_RISCOS_overlay: would eglSwapBuffers on this surface block right now
   waiting for a vsync that a later swap wouldn't need? True for a surface
   shown through an overlay, or a full screen surface with screen banks,
   when fewer than its swap interval of vsyncs have passed since the last
   switch. A program with other work (decoding the next video frame) does
   that and swaps on its next pass instead (riscos-ffmpeg's Reel found the
   blocking wait cost a 60 fps player most of a frame).
   Full screen with one buffer (the sprite plot, timed to just after a
   vsync): true unless the vsync the swap needs is due within SWAP_SOON_US
   (3 ms), so a program that asks between short pieces of work waits at
   most that long. False until the vsync timing is known (after a few
   swaps, and only with a HAL counter): then the swap waits as it always
   did. A desktop window (the CPU's plot or the GPU's present) likewise:
   it is shown just after a vsync. False where there is no wait (swap
   interval 0, DispmanX's windows). */
EGLAPI EGLBoolean EGLAPIENTRY eglSwapWouldWaitRISCOS(EGLDisplay dpy, EGLSurface surface)
{
    egl_display *d;
    egl_surface *s;
    int wait = 0;

    ENTER();
    if (!(d = get_display(dpy, 1)) || !(s = get_surface(d, surface)))
        return EGL_FALSE;
    if (s->kind == SURF_WINDOW && s->swap_interval > 0) {
        if (s->handle == HANDLE_SCREEN && s->banks)
            wait = s->bank_vsync >= 0 && vsyncs_since(s->bank_vsync) < s->swap_interval;
        else if (s->handle == HANDLE_SCREEN)
            wait = plot_wait_us(s) > SWAP_SOON_US;
        else if (s->handle >= 0 && s->ovl_shown)
            wait = vsync_counter() == s->ovl_vsync;
        else if (r3dw_window_timed(s))
            wait = plot_wait_us(s) > SWAP_SOON_US;      /* a desktop window, timed as a full screen plot */
    }
    ok();
    return wait ? EGL_TRUE : EGL_FALSE;
}

/* EGL_RISCOS_wimp_window: the window scale for a window showing width x
   height pixels (<= 0: don't check that it fits) on the current screen:
   EGL$WindowScale (1 to 4) if set, else 2 in a high resolution (EX0 EY0)
   mode when twice the size fits on the screen, else 1. Open the window
   that many times the size, (width * scale) << XEigFactor OS units wide,
   and give the same value as EGL_WINDOW_SCALE_RISCOS: EGL_WIDTH and
   EGL_HEIGHT are then width x height. 0 if dpy isn't initialised. */
EGLAPI EGLint EGLAPIENTRY eglWindowScaleRISCOS(EGLDisplay dpy, EGLint width, EGLint height)
{
    screen_info scr;

    ENTER();
    if (!get_display(dpy, 1))
        return 0;
    read_screen(&scr);
    ok();
    return choose_window_scale(&scr, width, height);
}

EGLAPI EGLBoolean EGLAPIENTRY eglPlotSurfaceRISCOS(EGLDisplay dpy, EGLSurface surface,
                                                   const int *block)
{
    egl_display *d;
    egl_surface *s;
    screen_info scr;

    ENTER();
    if (!(d = get_display(dpy, 1)) || !(s = get_surface(d, surface)))
        return EGL_FALSE;
    if (!block)
        return fail(EGL_BAD_PARAMETER);
    if (s->kind != SURF_WINDOW || s->handle < 0)
        return fail(EGL_BAD_SURFACE);
    read_screen(&scr);
    if (s->ovl_shown) {
        ovl_redraw_rectangle(s, (int *) block);   /* shown through its overlay */
        return ok();
    }
    {
        os_rect clip = redraw_clip(block);
        /* a surface the GPU presents has no picture in its sprite: the GPU
           copies this rectangle now (20.3.5-27) */
        r3dw_replot_elsewhere(d, s);
        if (!r3dw_present_now(s, block, &scr, clip))
            plot_rectangle(s, block, &scr, &clip);
    }
    return ok();
}

/* ------------------------------------------------------------------ */
/* eglGetProcAddress                                                   */

#define F(name) { #name, (__eglMustCastToProperFunctionPointerType) name }
static const struct {
    const char *name;
    __eglMustCastToProperFunctionPointerType func;
} egl_functions[] = {
    F(eglBindAPI), F(eglBindTexImage), F(eglChooseConfig), F(eglCopyBuffers),
    F(eglCreateContext), F(eglCreatePbufferFromClientBuffer),
    F(eglCreatePbufferSurface), F(eglCreatePixmapSurface),
    F(eglCreateWindowSurface), F(eglDestroyContext), F(eglDestroySurface),
    F(eglGetConfigAttrib), F(eglGetConfigs), F(eglGetCurrentContext),
    F(eglGetCurrentDisplay), F(eglGetCurrentSurface), F(eglGetDisplay),
    F(eglGetError), F(eglGetProcAddress), F(eglInitialize), F(eglMakeCurrent),
    F(eglQueryAPI), F(eglQueryContext), F(eglQueryString), F(eglQuerySurface),
    F(eglReleaseTexImage), F(eglReleaseThread), F(eglSurfaceAttrib),
    F(eglSwapBuffers), F(eglSwapInterval), F(eglTerminate), F(eglWaitClient),
    F(eglWaitGL), F(eglWaitNative),
    /* extensions */
    F(eglClientWaitSyncKHR), F(eglCreateImageKHR), F(eglCreatePlatformPixmapSurfaceEXT),
    F(eglCreatePlatformWindowSurfaceEXT), F(eglCreateSyncKHR),
    F(eglDebugMessageControlKHR), F(eglDestroyImageKHR), F(eglDestroySyncKHR),
    F(eglGetPlatformDisplayEXT),
    F(eglGetSyncAttribKHR), F(eglLabelObjectKHR), F(eglLockSurfaceKHR),
    F(eglQueryDebugKHR), F(eglQuerySurface64KHR), F(eglSetDamageRegionKHR),
    F(eglSignalSyncKHR), F(eglSwapBuffersWithDamageEXT), F(eglSwapBuffersWithDamageKHR),
    F(eglUnlockSurfaceKHR), F(eglWaitSyncKHR),
    F(eglRedrawWindowRISCOS), F(eglPlotSurfaceRISCOS), F(eglCheckOverlaysRISCOS),
    F(eglSwapWouldWaitRISCOS), F(eglWindowScaleRISCOS), F(eglImageDamageRISCOS),
    F(eglPresentImageRISCOS),
};
#undef F

EGLAPI __eglMustCastToProperFunctionPointerType EGLAPIENTRY eglGetProcAddress(const char *procname)
{
    size_t i;
    ENTER();
    if (!procname)
        return NULL;
    if (procname[0] == 'e' && procname[1] == 'g' && procname[2] == 'l') {
        for (i = 0; i < sizeof egl_functions / sizeof egl_functions[0]; i++)
            if (strcmp(procname, egl_functions[i].name) == 0)
                return egl_functions[i].func;
        return NULL;
    }
    {
        /* Mesa 20.3.5's names first (its dispatch serves both kinds of
           context); then the GPU library's for the functions only Mesa 26
           has (20.3.5-27). Their extensions are in a GPU context's
           GL_EXTENSIONS, and a program that found them advertised without
           functions gave up on the GPU (the web browser: GL_EXT_clear_texture,
           GL_EXT_multi_draw_indirect). */
        __eglMustCastToProperFunctionPointerType f =
            (__eglMustCastToProperFunctionPointerType) OSMesaGetProcAddress(procname);
        if (!f)
            f = (__eglMustCastToProperFunctionPointerType) r3d_gpu_get_proc(procname);
        return f;
    }
}
