/*
 * egl/parts/api.c - the EGL 1.4 entry points.
 * Part of egl_riscos.c: it is compiled by being included from there, as
 * one unit with the other parts (so their helpers stay private to the
 * library), not on its own. MIT licence (see LICENSE).
 */

#include "../egl_internal.h"

/* ------------------------------------------------------------------ */
/* EGL 1.4 API                                                         */

EGLAPI EGLint EGLAPIENTRY eglGetError(void)
{
    egl_thread *t = thr();
    EGLint e = t->error;
    t->error = EGL_SUCCESS;
    return e;
}

EGLAPI EGLDisplay EGLAPIENTRY eglGetDisplay(EGLNativeDisplayType display_id)
{
    ENTER();
    if (display_id != EGL_DEFAULT_DISPLAY)
        return EGL_NO_DISPLAY;
    return (EGLDisplay) &display;
}

EGLAPI EGLBoolean EGLAPIENTRY eglInitialize(EGLDisplay dpy, EGLint *major, EGLint *minor)
{
    egl_display *d;
    ENTER();
    if (!(d = get_display(dpy, 0)))
        return EGL_FALSE;
    if (!d->initialised) {
        make_configs(d);
        d->initialised = 1;
        OSMesaSetImageLookup(image_lookup);     /* GL_OES_EGL_image */
    }
    if (major) *major = 1;
    if (minor) *minor = 4;
    return ok();
}

EGLAPI EGLBoolean EGLAPIENTRY eglTerminate(EGLDisplay dpy)
{
    egl_display *d;
    egl_surface *s, *sn;
    egl_context *c, *cn;
    egl_sync *y, *yn;

    ENTER();
    if (!(d = get_display(dpy, 0)))
        return EGL_FALSE;
    /* Objects still current somewhere go when they stop being current */
    for (s = d->surfaces; s; s = sn) {
        sn = s->next;
        if (s->bound) s->destroy_pending = 1;
        else unlink_surface(d, s);
    }
    for (c = d->contexts; c; c = cn) {
        cn = c->next;
        if (c->thread) c->destroy_pending = 1;
        else unlink_context(d, c);
    }
    for (y = d->syncs; y; y = yn) {
        yn = y->next;
        sync_free(y);                   /* (20.3.5-33: with its GPU fence; one being waited for by its waiter) */
    }
    d->syncs = NULL;
    destroy_images(d);
    d->initialised = 0;
    return ok();
}

EGLAPI const char *EGLAPIENTRY eglQueryString(EGLDisplay dpy, EGLint name)
{
    ENTER();
    if (dpy == EGL_NO_DISPLAY && name == EGL_EXTENSIONS) {
        ok();                           /* EGL_EXT_client_extensions */
        return EGL_RISCOS_CLIENT_EXTENSIONS;
    }
    if (!get_display(dpy, 1))
        return NULL;
    ok();
    switch (name) {
    case EGL_VENDOR:      return EGL_RISCOS_VENDOR;
    case EGL_VERSION:     return r3dw_version();   /* says if RISC3D draws too */
    case EGL_EXTENSIONS:  /* (EGL_RISCOS_image_memory_yuv: while the GPU can convert, asked each time) */
        return !images_in_memory() ? EGL_RISCOS_EXTENSIONS
               : yuv_formats() ? EGL_RISCOS_EXTENSIONS_GPU_YUV : EGL_RISCOS_EXTENSIONS_GPU;
    case EGL_CLIENT_APIS: return "OpenGL OpenGL_ES";
    }
    fail(EGL_BAD_PARAMETER);
    return NULL;
}

EGLAPI EGLBoolean EGLAPIENTRY eglGetConfigs(EGLDisplay dpy, EGLConfig *configs,
                                            EGLint config_size, EGLint *num_config)
{
    egl_display *d;
    int i, n;

    ENTER();
    if (!(d = get_display(dpy, 1)))
        return EGL_FALSE;
    if (!num_config)
        return fail(EGL_BAD_PARAMETER);
    n = d->nconfigs;
    if (configs) {
        if (n > config_size) n = config_size;
        if (n < 0) n = 0;
        for (i = 0; i < n; i++)
            configs[i] = (EGLConfig) &d->configs[i];
    }
    *num_config = n;
    return ok();
}

EGLAPI EGLBoolean EGLAPIENTRY eglChooseConfig(EGLDisplay dpy, const EGLint *attrib_list,
                                              EGLConfig *configs, EGLint config_size,
                                              EGLint *num_config)
{
    egl_display *d;
    const egl_config *match[sizeof ((egl_display *) 0)->configs / sizeof (egl_config)];
    int i, n;

    ENTER();
    if (!(d = get_display(dpy, 1)))
        return EGL_FALSE;
    if (!num_config)
        return fail(EGL_BAD_PARAMETER);
    if ((n = choose_configs(d, attrib_list, match)) < 0)
        return EGL_FALSE;
    if (configs) {
        if (n > config_size) n = config_size;
        if (n < 0) n = 0;
        for (i = 0; i < n; i++)
            configs[i] = (EGLConfig) match[i];
    }
    *num_config = n;
    return ok();
}

EGLAPI EGLBoolean EGLAPIENTRY eglGetConfigAttrib(EGLDisplay dpy, EGLConfig config,
                                                 EGLint attribute, EGLint *value)
{
    egl_display *d;
    const egl_config *c;
    ENTER();
    if (!(d = get_display(dpy, 1)) || !(c = get_config(d, config)))
        return EGL_FALSE;
    if (!value)
        return fail(EGL_BAD_PARAMETER);
    if (!config_attrib(c, attribute, value))
        return fail(EGL_BAD_ATTRIBUTE);
    return ok();
}

static egl_surface *new_surface(egl_display *d, const egl_config *c, int kind)
{
    egl_surface *s = (egl_surface *) calloc(1, sizeof *s);
    (void) d;
    if (!s) {
        fail(EGL_BAD_ALLOC);
        return NULL;
    }
    s->magic = MAGIC_SURFACE;
    s->kind = kind;
    s->cfg = c;
    s->render_buffer = EGL_BACK_BUFFER;
    /* The usual initial value (the spec leaves it to the implementation).
       The contents are kept anyway (buffer age 1), but EGL_BUFFER_PRESERVED
       has to be asked for, and rules out partial update. */
    s->swap_behavior = EGL_BUFFER_DESTROYED;
    s->swap_interval = user_swap_interval() >= 0 ? user_swap_interval() : 1;
    s->handle = 0;
    s->n_damage = -1;
    s->bank_vsync = -1;
    s->plot_vsync = -1;
    s->ovl_want = -1;           /* hardware overlay only if asked for (or EGL$Overlay on) */
    s->ovl_last = -1;
    s->scale_want = s->scale = 1;   /* pixel for pixel unless asked */
    return s;
}

/* Surfaces are kept in creation order: for work area surfaces in the same
   window that is their stacking order (later ones on top). */
static void add_surface(egl_display *d, egl_surface *s)
{
    egl_surface **p = &d->surfaces;
    while (*p) {
        /* a work area surface the GPU presents is no longer alone in its
           window: plotted from its next frame (parts/risc3d.c) */
        if (s->kind == SURF_WINDOW && (*p)->fixed && (*p)->r3d_pres &&
            window_surface_in(*p, s->handle))
            (*p)->r3d_pres_drop = 1;
        p = &(*p)->next;
    }
    s->next = NULL;
    *p = s;
}

static EGLSurface create_window_surface(EGLDisplay dpy, EGLConfig config,
                                        EGLNativeWindowType win, const EGLint *attrib_list)
{
    egl_display *d;
    const egl_config *c;
    egl_surface *s;
    screen_info scr;
    window_state ws;
    int i, have_w = 0, have_h = 0, dmx = 0, dmx_w = 0, dmx_h = 0, have_rw = 0, have_rh = 0;

    if (!(d = get_display(dpy, 1)) || !(c = get_config(d, config)))
        return EGL_NO_SURFACE;
    /* The RISC OS native types come first: -1 (the screen) or a Wimp window
       handle. Only something that is neither is tried as a DispmanX window
       (a pointer to an EGL_DISPMANX_WINDOW_T, when libbcm_host is linked):
       the compatibility layer lets Raspberry Pi programs run, it doesn't
       change the native calls. */
    if (win != -1 && (win == 0 || !get_window_state(win, &ws))) {
        if (win == 0 || !__riscos_dispmanx_window ||
            !__riscos_dispmanx_window((const void *) win, &dmx, &dmx_w, &dmx_h)) {
            fail(EGL_BAD_NATIVE_WINDOW);
            return EGL_NO_SURFACE;
        }
    }
    if (!(s = new_surface(d, c, SURF_WINDOW)))
        return EGL_NO_SURFACE;
    s->handle = win;
    if (dmx) {
        s->handle = HANDLE_DISPMANX;
        s->dmx = dmx;
        s->w = dmx_w;
        s->h = dmx_h;
    }

    for (i = 0; attrib_list && attrib_list[i] != EGL_NONE; i += 2) {
        EGLint a = attrib_list[i], v = attrib_list[i + 1];
        switch (a) {
        case EGL_RENDER_BUFFER:
            if (v != EGL_BACK_BUFFER && v != EGL_SINGLE_BUFFER)
                goto bad_attr;
            s->render_buffer = v;
            break;
        case EGL_VG_COLORSPACE:
        case EGL_VG_ALPHA_FORMAT:
            break;              /* OpenVG only, ignored */
        case EGL_SCREEN_BANKS_RISCOS:
            if (s->handle != HANDLE_SCREEN || v < 0 || v == 1 || v > MAX_BANKS)
                goto bad_attr;
            s->want_banks = v;
            break;
        case EGL_OVERLAY_RISCOS:
            if (v != EGL_TRUE && v != EGL_FALSE)
                goto bad_attr;
            s->ovl_want = v == EGL_TRUE;
            break;
        case EGL_RENDER_WIDTH_RISCOS:     s->rw = v; have_rw = 1; break;
        case EGL_RENDER_HEIGHT_RISCOS:    s->rh = v; have_rh = 1; break;
        case EGL_WINDOW_SCALE_RISCOS:
            /* Wimp windows only (visible area or work area surfaces) */
            if ((v < 1 || v > MAX_WINDOW_SCALE) && v != EGL_DONT_CARE)
                goto bad_attr;
            if (s->handle == HANDLE_SCREEN || s->dmx)
                goto bad_attr;
            s->scale_want = v;
            break;
        case EGL_WORK_AREA_X_RISCOS:      s->wa_x = v; break;
        case EGL_WORK_AREA_Y_RISCOS:      s->wa_y = v; break;
        case EGL_WORK_AREA_WIDTH_RISCOS:  s->w = v; have_w = 1; break;
        case EGL_WORK_AREA_HEIGHT_RISCOS: s->h = v; have_h = 1; break;
        default:
            goto bad_attr;
        }
    }
    if (have_w || have_h) {
        /* at most MAX_PBUFFER, as OSMesa can't draw a larger buffer
           (larger ones also overflowed the sprite size) */
        if (!have_w || !have_h || s->w < 1 || s->h < 1 || s->w > MAX_PBUFFER ||
            s->h > MAX_PBUFFER || s->handle < 0)
            goto bad_attr;
        s->fixed = 1;
    }
    /* A render size, scaled to the window or screen (visible-area and full
       screen surfaces), or for a work area surface (from 20.3.5-29) to its
       work area size, which is then the size it's shown at, any scale (the
       surface itself being the render size): both sizes given, and not
       with a window scale */
    if (have_rw || have_rh) {
        if (!have_rw || !have_rh || s->rw < 1 || s->rh < 1 || s->rw > MAX_PBUFFER ||
            s->rh > MAX_PBUFFER || s->dmx)
            goto bad_attr;
        if (s->fixed) {
            if (s->scale_want != 1)
                goto bad_attr;
            s->show_w = s->w;
            s->show_h = s->h;
            s->w = s->rw;
            s->h = s->rh;
        }
    }

    read_screen(&scr);
    if (update_window_buffer(s, &scr) < 0) {
        free(s);
        return EGL_NO_SURFACE;
    }
    add_surface(d, s);
    ok();
    return (EGLSurface) s;

bad_attr:
    free(s);
    fail(EGL_BAD_ATTRIBUTE);
    return EGL_NO_SURFACE;
}

EGLAPI EGLSurface EGLAPIENTRY eglCreateWindowSurface(EGLDisplay dpy, EGLConfig config,
                                                     EGLNativeWindowType win,
                                                     const EGLint *attrib_list)
{
    ENTER();
    return create_window_surface(dpy, config, win, attrib_list);
}

EGLAPI EGLSurface EGLAPIENTRY eglCreatePbufferSurface(EGLDisplay dpy, EGLConfig config,
                                                      const EGLint *attrib_list)
{
    egl_display *d;
    const egl_config *c;
    egl_surface *s;
    int i, w = 0, h = 0, largest = 0;

    ENTER();
    if (!(d = get_display(dpy, 1)) || !(c = get_config(d, config)))
        return EGL_NO_SURFACE;
    for (i = 0; attrib_list && attrib_list[i] != EGL_NONE; i += 2) {
        EGLint a = attrib_list[i], v = attrib_list[i + 1];
        switch (a) {
        case EGL_WIDTH:  w = v; break;
        case EGL_HEIGHT: h = v; break;
        case EGL_LARGEST_PBUFFER: largest = v; break;
        case EGL_TEXTURE_FORMAT:
        case EGL_TEXTURE_TARGET:
            if (v != EGL_NO_TEXTURE) {
                fail(EGL_BAD_MATCH);
                return EGL_NO_SURFACE;
            }
            break;
        case EGL_MIPMAP_TEXTURE:
        case EGL_VG_COLORSPACE:
        case EGL_VG_ALPHA_FORMAT:
            break;
        default:
            fail(EGL_BAD_ATTRIBUTE);
            return EGL_NO_SURFACE;
        }
    }
    if (w < 0 || h < 0) {
        fail(EGL_BAD_PARAMETER);
        return EGL_NO_SURFACE;
    }
    if (w > MAX_PBUFFER || h > MAX_PBUFFER) {
        if (!largest) {
            fail(EGL_BAD_MATCH);
            return EGL_NO_SURFACE;
        }
        if (w > MAX_PBUFFER) w = MAX_PBUFFER;
        if (h > MAX_PBUFFER) h = MAX_PBUFFER;
    }
    if (!(s = new_surface(d, c, SURF_PBUFFER)))
        return EGL_NO_SURFACE;
    /* OSMesa can't bind a 0x0 buffer; keep 1x1 of storage but report 0. */
    s->w = w > 0 ? w : 1;
    s->h = h > 0 ? h : 1;
    s->stride = s->w;
    s->mem = calloc((size_t) s->w * s->h, LAYOUT_BYTES(c->layout));
    if (!s->mem) {
        free(s);
        fail(EGL_BAD_ALLOC);
        return EGL_NO_SURFACE;
    }
    s->pixels = s->mem;
    s->pb_w = w;                /* the size reported */
    s->pb_h = h;
    s->pb_largest = largest ? EGL_TRUE : EGL_FALSE;
    add_surface(d, s);
    ok();
    return (EGLSurface) s;
}

static EGLSurface create_pixmap_surface(EGLDisplay dpy, EGLConfig config,
                                        void *pixmap, const EGLint *attrib_list)
{
    egl_display *d;
    const egl_config *c;
    egl_surface *s;
    int i, w, h, layout, stride;
    void *px;

    if (!(d = get_display(dpy, 1)) || !(c = get_config(d, config)))
        return EGL_NO_SURFACE;
    for (i = 0; attrib_list && attrib_list[i] != EGL_NONE; i += 2) {
        if (attrib_list[i] != EGL_VG_COLORSPACE && attrib_list[i] != EGL_VG_ALPHA_FORMAT) {
            fail(EGL_BAD_ATTRIBUTE);
            return EGL_NO_SURFACE;
        }
    }
    if (!pixmap_info_stride(pixmap, &w, &h, &layout, &px, &stride)) {
        fail(EGL_BAD_NATIVE_PIXMAP);
        return EGL_NO_SURFACE;
    }
    if (layout != c->layout) {
        fail(EGL_BAD_MATCH);
        return EGL_NO_SURFACE;
    }
    if (!(s = new_surface(d, c, SURF_PIXMAP)))
        return EGL_NO_SURFACE;
    s->render_buffer = EGL_SINGLE_BUFFER;
    s->w = w;
    s->h = h;
    s->stride = stride;
    s->pixels = px;
    add_surface(d, s);
    ok();
    return (EGLSurface) s;
}

EGLAPI EGLSurface EGLAPIENTRY eglCreatePixmapSurface(EGLDisplay dpy, EGLConfig config,
                                                     EGLNativePixmapType pixmap,
                                                     const EGLint *attrib_list)
{
    ENTER();
    return create_pixmap_surface(dpy, config, (void *) pixmap, attrib_list);
}

EGLAPI EGLBoolean EGLAPIENTRY eglDestroySurface(EGLDisplay dpy, EGLSurface surface)
{
    egl_display *d;
    egl_surface *s;
    ENTER();
    if (!(d = get_display(dpy, 1)) || !(s = get_surface(d, surface)))
        return EGL_FALSE;
    if (s->kind == SURF_WINDOW)
        r3dw_late_done();               /* (its last present: the program's pictures are its own again) */
    if (s->bound)
        s->destroy_pending = 1;         /* when it stops being current */
    else
        unlink_surface(d, s);
    return ok();
}

/* eglQuerySurface and eglQuerySurface64KHR. */
static EGLBoolean query_surface(EGLDisplay dpy, EGLSurface surface, EGLint attribute,
                                EGLAttribKHR *value)
{
    egl_display *d;
    egl_surface *s;
    int trgb, s565;

    if (!(d = get_display(dpy, 1)) || !(s = get_surface(d, surface)))
        return EGL_FALSE;
    if (!value)
        return fail(EGL_BAD_PARAMETER);
    trgb = s->cfg->layout == LAYOUT_TRGB;
    s565 = s->cfg->layout == LAYOUT_565;
    switch (attribute) {
    case EGL_CONFIG_ID:        *value = s->cfg->id; break;
    case EGL_WIDTH:            *value = s->kind == SURF_PBUFFER ? s->pb_w : s->w; break;
    case EGL_HEIGHT:           *value = s->kind == SURF_PBUFFER ? s->pb_h : s->h; break;
    case EGL_LARGEST_PBUFFER:  if (s->kind == SURF_PBUFFER) *value = s->pb_largest; break;
    case EGL_RENDER_BUFFER:
        *value = (s->kind == SURF_PIXMAP || s->direct) ? EGL_SINGLE_BUFFER : EGL_BACK_BUFFER;
        break;
    case EGL_SWAP_BEHAVIOR:    *value = s->swap_behavior; break;
    case EGL_SCREEN_BANKS_RISCOS: *value = s->banks; break;
    case EGL_RENDER_WIDTH_RISCOS:  *value = s->rw; break;
    case EGL_RENDER_HEIGHT_RISCOS: *value = s->rh; break;
    case EGL_WINDOW_SCALE_RISCOS:  *value = s->scale; break;   /* in use now */
    case EGL_OVERLAY_RISCOS:
        /* 0 not using one, 1 shown through it, 2 one exists but it's hidden
           (something overlaps the window) */
        *value = s->ovl_shown ? 1 : s->ovl_id ? 2 : 0;
        break;
    case EGL_SWAP_WAIT_US_RISCOS:
        /* as eglSwapWouldWaitRISCOS, in microseconds */
        if (s->kind != SURF_WINDOW || s->swap_interval <= 0)
            *value = 0;
        else if (s->handle == HANDLE_SCREEN && s->banks)
            *value = -1;
        else if (s->handle == HANDLE_SCREEN || (s->handle >= 0 && !s->ovl_shown && r3dw_window_timed(s))) {
            long long us = plot_wait_us(s);
            *value = us < 0 ? -1 : us > 1000000 ? 1000000 : (EGLint) us;
        } else
            *value = -1;
        break;
    case EGL_PRESENT_LATE_RISCOS:
        *value = r3dw_present_late(s) ? EGL_TRUE : EGL_FALSE;
        break;
    case EGL_PRESENT_RISCOS:
        /* shown by the GPU's present (RISC3D's driver: V3DRender, EtnaRender), not plotted or overlaid */
        *value = s->kind == SURF_WINDOW && s->r3d_pres && !s->ovl_shown ? EGL_TRUE : EGL_FALSE;
        break;
    case EGL_MULTISAMPLE_RESOLVE: *value = EGL_MULTISAMPLE_RESOLVE_DEFAULT; break;
    case EGL_HORIZONTAL_RESOLUTION:
    case EGL_VERTICAL_RESOLUTION:
    case EGL_PIXEL_ASPECT_RATIO: *value = EGL_UNKNOWN; break;
    case EGL_TEXTURE_FORMAT:
    case EGL_TEXTURE_TARGET:   if (s->kind == SURF_PBUFFER) *value = EGL_NO_TEXTURE; break;
    case EGL_MIPMAP_TEXTURE:
    case EGL_MIPMAP_LEVEL:     if (s->kind == SURF_PBUFFER) *value = 0; break;
    case EGL_VG_ALPHA_FORMAT:  *value = EGL_VG_ALPHA_FORMAT_NONPRE; break;
    case EGL_VG_COLORSPACE:    *value = EGL_VG_COLORSPACE_sRGB; break;

    case EGL_BUFFER_AGE_EXT:
        /* How many frames old the back buffer's contents are (0 = unknown).
           A sprite or the screen itself keeps the last frame: 1. Screen
           banks hold the frame from 'banks' swaps ago. */
        if (!cur_context() || cur_context()->draw != s)
            return fail(EGL_BAD_SURFACE);
        if (s->kind != SURF_WINDOW || s->swaps == 0)
            *value = 0;
        else if (s->banks)
            *value = s->swaps >= s->banks ? s->banks : 0;
        else
            *value = 1;
        s->age_queried = 1;
        break;

    case EGL_BITMAP_POINTER_KHR:
    case EGL_BITMAP_PITCH_KHR:
    case EGL_BITMAP_ORIGIN_KHR:
    case EGL_BITMAP_PIXEL_RED_OFFSET_KHR:
    case EGL_BITMAP_PIXEL_GREEN_OFFSET_KHR:
    case EGL_BITMAP_PIXEL_BLUE_OFFSET_KHR:
    case EGL_BITMAP_PIXEL_ALPHA_OFFSET_KHR:
    case EGL_BITMAP_PIXEL_LUMINANCE_OFFSET_KHR:
    case EGL_BITMAP_PIXEL_SIZE_KHR:
        if (!s->locked)
            return fail(EGL_BAD_ACCESS);
        switch (attribute) {
        case EGL_BITMAP_POINTER_KHR:  *value = (EGLAttribKHR) s->pixels; break;
        case EGL_BITMAP_PITCH_KHR:    *value = s->stride * LAYOUT_BYTES(s->cfg->layout); break;
        case EGL_BITMAP_ORIGIN_KHR:   *value = EGL_UPPER_LEFT_KHR; break;
        case EGL_BITMAP_PIXEL_RED_OFFSET_KHR:   *value = s565 ? 0 : trgb ? 16 : 0; break;
        case EGL_BITMAP_PIXEL_GREEN_OFFSET_KHR: *value = s565 ? 5 : 8; break;
        case EGL_BITMAP_PIXEL_BLUE_OFFSET_KHR:  *value = s565 ? 11 : trgb ? 0 : 16; break;
        case EGL_BITMAP_PIXEL_ALPHA_OFFSET_KHR: *value = s565 ? 0 : 24; break;
        case EGL_BITMAP_PIXEL_LUMINANCE_OFFSET_KHR: *value = 0; break;
        case EGL_BITMAP_PIXEL_SIZE_KHR: *value = s565 ? 16 : 32; break;
        }
        break;
    default:
        return fail(EGL_BAD_ATTRIBUTE);
    }
    return ok();
}

EGLAPI EGLBoolean EGLAPIENTRY eglQuerySurface(EGLDisplay dpy, EGLSurface surface,
                                              EGLint attribute, EGLint *value)
{
    EGLAttribKHR v;
    ENTER();
    if (!value) {
        egl_display *d = get_display(dpy, 1);
        if (d && get_surface(d, surface))
            fail(EGL_BAD_PARAMETER);
        return EGL_FALSE;
    }
    v = *value;                 /* unchanged for attributes that don't apply */
    if (!query_surface(dpy, surface, attribute, &v))
        return EGL_FALSE;
    *value = (EGLint) v;
    return EGL_TRUE;
}

EGLAPI EGLBoolean EGLAPIENTRY eglQuerySurface64KHR(EGLDisplay dpy, EGLSurface surface,
                                                   EGLint attribute, EGLAttribKHR *value)
{
    ENTER();
    return query_surface(dpy, surface, attribute, value);
}

EGLAPI EGLBoolean EGLAPIENTRY eglSurfaceAttrib(EGLDisplay dpy, EGLSurface surface,
                                               EGLint attribute, EGLint value)
{
    egl_display *d;
    egl_surface *s;
    ENTER();
    if (!(d = get_display(dpy, 1)) || !(s = get_surface(d, surface)))
        return EGL_FALSE;
    switch (attribute) {
    case EGL_SWAP_BEHAVIOR:
        if (value != EGL_BUFFER_PRESERVED && value != EGL_BUFFER_DESTROYED)
            return fail(EGL_BAD_PARAMETER);
        if (value == EGL_BUFFER_PRESERVED && s->handle == HANDLE_SCREEN && !s->no_banks &&
            s->banks && s->bound && s->thread != thr())
            return fail(EGL_BAD_ACCESS);    /* (20.3.5-30: its buffers can't be changed under another thread) */
        s->swap_behavior = value;
        if (value == EGL_BUFFER_PRESERVED && s->handle == HANDLE_SCREEN && !s->no_banks) {
            s->no_banks = 1;            /* screen banks can't preserve: use a sprite */
            if (s->banks) {
                screen_info scr;
                read_screen(&scr);
                if (update_window_buffer(s, &scr) < 0)
                    return EGL_FALSE;
                if (!surface_changed(s))
                    return fail(EGL_BAD_ALLOC);
            }
        }
        break;
    case EGL_MIPMAP_LEVEL:
        break;
    case EGL_PRESENT_LATE_RISCOS:
        /* (20.3.5-32) its presents waited for at the next one, at any time */
        if (value != EGL_TRUE && value != EGL_FALSE)
            return fail(EGL_BAD_PARAMETER);
        s->present_late = value == EGL_TRUE ? 1 : -1;
        break;
    case EGL_OVERLAY_RISCOS:
        /* a program's "hardware acceleration" setting, at any time */
        if (value != EGL_TRUE && value != EGL_FALSE)
            return fail(EGL_BAD_PARAMETER);
        s->ovl_want = value == EGL_TRUE;
        if (s->kind == SURF_WINDOW) {
            screen_info scr;
            read_screen(&scr);
            if (s->ovl_want && s->ovl_state == OVL_FAILED)
                s->ovl_state = OVL_OFF;         /* try again at the next swap */
            ovl_update(d, s, &scr, 0);          /* off: hide it and plot the sprite */
        }
        break;
    case EGL_RENDER_WIDTH_RISCOS:
    case EGL_RENDER_HEIGHT_RISCOS:
        /* a new render size (0 = follow the window or screen again); the
           surface takes it at the next eglSwapBuffers, as after a resize */
        if (s->kind != SURF_WINDOW || s->fixed || s->dmx)
            return fail(EGL_BAD_MATCH);
        if (value < 0 || value > MAX_PBUFFER)
            return fail(EGL_BAD_PARAMETER);
        if (value == 0) {
            s->rw = s->rh = 0;
        } else if (attribute == EGL_RENDER_WIDTH_RISCOS) {
            s->rw = value;
            if (!s->rh) s->rh = s->h;
        } else {
            s->rh = value;
            if (!s->rw) s->rw = s->w;
        }
        break;
    case EGL_WINDOW_SCALE_RISCOS:
        /* a new window scale (EGL_DONT_CARE = the desktop's), at once: a
           program setting it just after eglCreateWindowSurface (when that
           call is in code it can't change) gets the new size before its
           first frame */
        if (s->kind != SURF_WINDOW || s->handle == HANDLE_SCREEN || s->dmx)
            return fail(EGL_BAD_MATCH);
        if ((value < 1 || value > MAX_WINDOW_SCALE) && value != EGL_DONT_CARE)
            return fail(EGL_BAD_PARAMETER);
        /* (20.3.5-30) the window's buffer is remade at once: not while a
           context in another thread draws into it (the old one would be
           freed under it, the GPU or OSMesa still drawing there) */
        if (s->bound && s->thread != thr())
            return fail(EGL_BAD_ACCESS);
        s->scale_want = value;
        {
            screen_info scr;
            int changed;
            read_screen(&scr);
            changed = update_window_buffer(s, &scr);
            if (changed < 0)
                return EGL_FALSE;
            if (changed && !surface_changed(s))
                return fail(EGL_BAD_ALLOC);
        }
        break;
    case EGL_MULTISAMPLE_RESOLVE:
        if (value != EGL_MULTISAMPLE_RESOLVE_DEFAULT)
            return fail(EGL_BAD_MATCH);
        break;
    default:
        return fail(EGL_BAD_ATTRIBUTE);
    }
    return ok();
}

static EGLBoolean tex_image(EGLDisplay dpy, EGLSurface surface)
{
    egl_display *d;
    if (!(d = get_display(dpy, 1)) || !get_surface(d, surface))
        return EGL_FALSE;
    return fail(EGL_BAD_MATCH);         /* no bind-to-texture configs */
}

EGLAPI EGLBoolean EGLAPIENTRY eglBindTexImage(EGLDisplay dpy, EGLSurface surface, EGLint buffer)
{
    ENTER();
    (void) buffer;
    return tex_image(dpy, surface);
}

EGLAPI EGLBoolean EGLAPIENTRY eglReleaseTexImage(EGLDisplay dpy, EGLSurface surface, EGLint buffer)
{
    ENTER();
    (void) buffer;
    return tex_image(dpy, surface);
}

EGLAPI EGLBoolean EGLAPIENTRY eglBindAPI(EGLenum api)
{
    ENTER();
    egl_thread *t;
    if (api != EGL_OPENGL_API && api != EGL_OPENGL_ES_API)
        return fail(EGL_BAD_PARAMETER); /* no OpenVG */
    t = thr();
    t->api = api;
    /* GL calls now go to this API's current context, if there is one */
    if (t->ctx[API_SLOT(api)] && t->ctx[API_SLOT(api)] != t->active &&
        !activate(t, t->ctx[API_SLOT(api)]))
        return fail(EGL_BAD_ALLOC);
    return ok();
}

EGLAPI EGLenum EGLAPIENTRY eglQueryAPI(void)
{
    ENTER();
    return thr()->api;
}

EGLAPI EGLBoolean EGLAPIENTRY eglWaitClient(void)
{
    ENTER();
    if (thr()->active)
        glFinish();
    return ok();
}

EGLAPI EGLBoolean EGLAPIENTRY eglWaitGL(void)
{
    ENTER();
    if (thr()->active)
        glFinish();
    return ok();
}

EGLAPI EGLBoolean EGLAPIENTRY eglWaitNative(EGLint engine)
{
    ENTER();
    if (engine != EGL_CORE_NATIVE_ENGINE)
        return fail(EGL_BAD_PARAMETER);
    return ok();                        /* RISC OS drawing is synchronous */
}

EGLAPI EGLBoolean EGLAPIENTRY eglReleaseThread(void)
{
    egl_thread *t;
    ENTER();
    t = thr();
    release_slot(&display, t, 0);
    release_slot(&display, t, 1);
    t->api = EGL_OPENGL_ES_API;
    t->label = NULL;
    return ok();                        /* (the state itself goes at thread exit) */
}

EGLAPI EGLSurface EGLAPIENTRY eglCreatePbufferFromClientBuffer(EGLDisplay dpy, EGLenum buftype,
        EGLClientBuffer buffer, EGLConfig config, const EGLint *attrib_list)
{
    egl_display *d;
    ENTER();
    (void) buftype; (void) buffer; (void) attrib_list;
    if ((d = get_display(dpy, 1)) && get_config(d, config))
        fail(EGL_BAD_PARAMETER);        /* only OpenVG images exist for this */
    return EGL_NO_SURFACE;
}

EGLAPI EGLBoolean EGLAPIENTRY eglSwapInterval(EGLDisplay dpy, EGLint interval)
{
    ENTER();
    if (!get_display(dpy, 1))
        return EGL_FALSE;
    if (!cur_context())
        return fail(EGL_BAD_CONTEXT);
    if (!cur_context()->draw)
        return fail(EGL_BAD_SURFACE);
    if (interval < 0) interval = 0;
    if (interval > MAX_SWAP_INTERVAL) interval = MAX_SWAP_INTERVAL;
    if (user_swap_interval() >= 0)
        interval = user_swap_interval();    /* EGL$SwapInterval overrides */
    cur_context()->draw->swap_interval = interval;
    return ok();
}


/* Read and check eglCreateContext's attributes for the bound API. Returns
   0 (with the error set) if they can't be met. */
static int read_context_attribs(const EGLint *attrib_list, EGLenum api, context_request *q)
{
    int i;
    q->major = 1; q->minor = 0; q->flags = 0;
    q->profile = EGL_CONTEXT_OPENGL_COMPATIBILITY_PROFILE_BIT_KHR;
    q->explicit_version = q->explicit_profile = 0;
    q->release_flush = 1;
    q->es = 0;
    q->software = 0;
    q->gl_thread = 0;
    for (i = 0; attrib_list && attrib_list[i] != EGL_NONE; i += 2) {
        EGLint a = attrib_list[i], v = attrib_list[i + 1];
        switch (a) {
        case EGL_CONTEXT_MAJOR_VERSION_KHR:     /* = EGL_CONTEXT_CLIENT_VERSION */
            q->major = v; q->explicit_version = 1; break;
        case EGL_CONTEXT_MINOR_VERSION_KHR:
            q->minor = v; q->explicit_version = 1; break;
        case EGL_CONTEXT_FLAGS_KHR:
            q->flags = v; break;
        case EGL_CONTEXT_OPENGL_PROFILE_MASK_KHR:
            q->profile = v; q->explicit_profile = 1; break;
        case EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY_KHR:
            if (v != EGL_NO_RESET_NOTIFICATION_KHR)
                return fail(EGL_BAD_MATCH);
            break;
        case EGL_CONTEXT_RELEASE_BEHAVIOR_KHR:
            if (v != EGL_CONTEXT_RELEASE_BEHAVIOR_FLUSH_KHR &&
                v != EGL_CONTEXT_RELEASE_BEHAVIOR_NONE_KHR)
                return fail(EGL_BAD_ATTRIBUTE);
            q->release_flush = (v == EGL_CONTEXT_RELEASE_BEHAVIOR_FLUSH_KHR);
            break;
        case EGL_CONTEXT_SOFTWARE_RISCOS:   /* EGL_RISCOS_renderer */
            if (v != EGL_TRUE && v != EGL_FALSE)
                return fail(EGL_BAD_ATTRIBUTE);
            q->software = (v == EGL_TRUE);
            break;
        case EGL_CONTEXT_GL_THREAD_RISCOS:  /* EGL_RISCOS_gl_thread */
            if (v < 0 || v > 3)
                return fail(EGL_BAD_ATTRIBUTE);
            q->gl_thread = v == EGL_TRUE ? 2 : v;
            break;
        default:
            return fail(EGL_BAD_ATTRIBUTE);
        }
    }
    if (q->flags & ~(EGL_CONTEXT_OPENGL_DEBUG_BIT_KHR |
                     EGL_CONTEXT_OPENGL_FORWARD_COMPATIBLE_BIT_KHR |
                     EGL_CONTEXT_OPENGL_ROBUST_ACCESS_BIT_KHR))
        return fail(EGL_BAD_ATTRIBUTE);
    if (q->flags & EGL_CONTEXT_OPENGL_ROBUST_ACCESS_BIT_KHR)
        return fail(EGL_BAD_MATCH);             /* no robust access in classic swrast */
    if (q->profile != EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT_KHR &&
        q->profile != EGL_CONTEXT_OPENGL_COMPATIBILITY_PROFILE_BIT_KHR)
        return fail(EGL_BAD_MATCH);
    if (api == EGL_OPENGL_ES_API) {
        /* EGL_CONTEXT_CLIENT_VERSION (default 1); classic swrast gives
           ES 1.1 and ES 2.0 */
        if (q->explicit_profile || (q->flags & EGL_CONTEXT_OPENGL_FORWARD_COMPATIBLE_BIT_KHR))
            return fail(EGL_BAD_ATTRIBUTE);     /* desktop GL only */
        if (q->major == 1 && (q->minor == 0 || q->minor == 1))
            q->es = 1;
        else if (q->major == 2 && q->minor == 0)
            q->es = 2;
        else if (q->major == 3 && (q->minor == 0 || q->minor == 1))
            q->es = 3;                          /* RISC3D only (OSMesa has no ES 3) */
        else
            return fail(EGL_BAD_MATCH);
    }
    return 1;
}

/* OSMesaCreateContextAttribs's list for a config and a request. */
static void osmesa_context_attribs(const egl_config *c, const context_request *q, int attribs[20])
{
    int n = 0;
    attribs[n++] = OSMESA_FORMAT;
    attribs[n++] = osmesa_format(c->layout);
    attribs[n++] = OSMESA_DEPTH_BITS;   attribs[n++] = c->depth;
    attribs[n++] = OSMESA_STENCIL_BITS; attribs[n++] = c->stencil;
    attribs[n++] = OSMESA_ACCUM_BITS;   attribs[n++] = 0;
    /* EGL chooses RISC3D itself (egl/parts/risc3d.c): an OSMesa context
       here is one EGL wants in software */
    attribs[n++] = OSMESA_SOFTWARE_RISCOS; attribs[n++] = 1;
    /* The profile only applies to GL 3.2+ (EGL_KHR_create_context). */
    attribs[n++] = OSMESA_PROFILE;
    if (q->es)
        attribs[n++] = q->es == 1 ? OSMESA_ES1_PROFILE : OSMESA_ES2_PROFILE;
    else
        attribs[n++] = (q->explicit_profile && q->profile == EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT_KHR &&
                        (q->major > 3 || (q->major == 3 && q->minor >= 2)))
                       ? OSMESA_CORE_PROFILE : OSMESA_COMPAT_PROFILE;
    if (!q->es && q->explicit_version && (q->major > 2 || (q->major == 2 && q->minor > 1))) {
        attribs[n++] = OSMESA_CONTEXT_MAJOR_VERSION; attribs[n++] = q->major;
        attribs[n++] = OSMESA_CONTEXT_MINOR_VERSION; attribs[n++] = q->minor;
    }
    attribs[n++] = 0;
}

EGLAPI EGLContext EGLAPIENTRY eglCreateContext(EGLDisplay dpy, EGLConfig config,
                                               EGLContext share_context,
                                               const EGLint *attrib_list)
{
    egl_display *d;
    const egl_config *c;
    egl_context *ctx, *share = NULL;
    context_request q;
    int attribs[20];
    EGLenum api;

    ENTER();
    if (!(d = get_display(dpy, 1)) || !(c = get_config(d, config)))
        return EGL_NO_CONTEXT;
    api = thr()->api;
    if (share_context != EGL_NO_CONTEXT && !(share = get_context(d, share_context)))
        return EGL_NO_CONTEXT;
    if (share && share->api != api) {
        fail(EGL_BAD_MATCH);            /* can't share between GL and GLES */
        return EGL_NO_CONTEXT;
    }
    if (share && share->r3d && !r3d_can_share()) {
        fail(EGL_BAD_MATCH);            /* RISC3D's command stream shares nothing */
        return EGL_NO_CONTEXT;
    }
    if (!read_context_attribs(attrib_list, api, &q))
        return EGL_NO_CONTEXT;
    osmesa_context_attribs(c, &q, attribs);

    ctx = (egl_context *) calloc(1, sizeof *ctx);
    if (!ctx) {
        fail(EGL_BAD_ALLOC);
        return EGL_NO_CONTEXT;
    }
    /* RISC3D (a hardware path) where it has a driver; OSMesa otherwise */
    if (q.gl_thread)
        r3d_gl_thread(q.gl_thread);     /* (EGL_RISCOS_gl_thread; under EGL's lock) */
    ctx->r3d = r3dw_create(api, &q, share, c);
    if (q.gl_thread)
        r3d_gl_thread(0);
    if (ctx->r3d)
        ctx->r3d_overlapped = r3dw_want_overlapped();
    else if (share && share->r3d)
        ;                               /* (a GPU context's objects are only on the GPU) */
    else if (q.es != 3)
        ctx->om = OSMesaCreateContextAttribs(attribs, share ? share->om : NULL);
    if (!ctx->om && !ctx->r3d) {
        free(ctx);
        fail(EGL_BAD_MATCH);            /* e.g. GL 3.x or ES 3 asked for, no RISC3D: OSMesa is 2.1 / ES 2.0 */
        return EGL_NO_CONTEXT;
    }
    ctx->magic = MAGIC_CONTEXT;
    ctx->cfg = c;
    ctx->api = api;
    ctx->es = q.es;
    ctx->release_flush = q.release_flush;
    ctx->next = d->contexts;
    d->contexts = ctx;
    ok();
    return (EGLContext) ctx;
}

EGLAPI EGLBoolean EGLAPIENTRY eglDestroyContext(EGLDisplay dpy, EGLContext context)
{
    egl_display *d;
    egl_context *c;
    ENTER();
    if (!(d = get_display(dpy, 1)) || !(c = get_context(d, context)))
        return EGL_FALSE;
    if (c->thread)
        c->destroy_pending = 1;         /* when it stops being current */
    else
        unlink_context(d, c);
    return ok();
}

/* A surface can be current with a context if it is of the same colour
   order and has the same depth and stencil sizes (EGL 1.4 section 2.2,
   "compatible"), isn't locked, and isn't bound in another thread. */
static EGLBoolean check_surface(egl_thread *t, const egl_context *c, const egl_surface *s)
{
    if (s->thread && s->thread != t)
        return fail(EGL_BAD_ACCESS);
    if (s->cfg->layout != c->cfg->layout || s->cfg->depth != c->cfg->depth ||
        s->cfg->stencil != c->cfg->stencil)
        return fail(EGL_BAD_MATCH);
    if (s->locked)
        return fail(EGL_BAD_ACCESS);    /* EGL_KHR_lock_surface */
    return EGL_TRUE;
}

EGLAPI EGLBoolean EGLAPIENTRY eglMakeCurrent(EGLDisplay dpy, EGLSurface draw,
                                             EGLSurface read, EGLContext context)
{
    egl_display *d;
    egl_thread *t;
    egl_context *c;
    egl_surface *ds = NULL, *rs = NULL;

    ENTER();
    t = thr();
    if (context == EGL_NO_CONTEXT && draw == EGL_NO_SURFACE && read == EGL_NO_SURFACE) {
        /* release the bound API's current context */
        if (!(d = get_display(dpy, 0)))
            return EGL_FALSE;
        release_slot(d, t, API_SLOT(t->api));
        return ok();
    }
    if (!(d = get_display(dpy, 1)))
        return EGL_FALSE;
    if (context == EGL_NO_CONTEXT)
        return fail(EGL_BAD_MATCH);
    if (!(c = get_context(d, context)))
        return EGL_FALSE;
    if (c->thread && c->thread != t)
        return fail(EGL_BAD_ACCESS);        /* current in another thread */
    if ((draw == EGL_NO_SURFACE) != (read == EGL_NO_SURFACE))
        return fail(EGL_BAD_MATCH);
    if (draw != EGL_NO_SURFACE) {
        if (!(ds = get_surface(d, draw)) || !(rs = get_surface(d, read)))
            return EGL_FALSE;
        if (!check_surface(t, c, ds) || (rs != ds && !check_surface(t, c, rs)))
            return EGL_FALSE;
    }

    if (ds) {
        screen_info scr;
        int changed = 0;
        read_screen(&scr);
        if (ds->kind == SURF_WINDOW && (changed = update_window_buffer(ds, &scr)) < 0)
            return EGL_FALSE;
        if (rs != ds && rs->kind == SURF_WINDOW && update_window_buffer(rs, &scr) < 0) {
            /* the draw surface has a new buffer already: a context still
               current on it must move to it (the old one has been freed) */
            if (changed > 0)
                surface_changed(ds);
            return EGL_FALSE;
        }
    }
    if (!make_current(d, t, c, ds, rs))
        return fail(EGL_BAD_ALLOC);
    if (ds) {
        if (c->surfaceless && !c->had_surface) {
            /* Mesa sizes the viewport and scissor box the first time a
               context is bound, which was to the 1x1 stand-in: fix them. */
            glViewport(0, 0, ds->w, ds->h);
            glScissor(0, 0, ds->w, ds->h);
        }
        c->had_surface = 1;
    } else {
        c->surfaceless = 1;
    }
    return ok();
}

EGLAPI EGLContext EGLAPIENTRY eglGetCurrentContext(void)
{
    ENTER();
    return cur_context() ? (EGLContext) cur_context() : EGL_NO_CONTEXT;
}

EGLAPI EGLSurface EGLAPIENTRY eglGetCurrentSurface(EGLint readdraw)
{
    ENTER();
    if (readdraw != EGL_READ && readdraw != EGL_DRAW) {
        fail(EGL_BAD_PARAMETER);
        return EGL_NO_SURFACE;
    }
    if (!cur_context())
        return EGL_NO_SURFACE;
    return (EGLSurface) (readdraw == EGL_DRAW ? cur_context()->draw : cur_context()->read);
}

EGLAPI EGLDisplay EGLAPIENTRY eglGetCurrentDisplay(void)
{
    ENTER();
    return cur_context() ? (EGLDisplay) &display : EGL_NO_DISPLAY;
}

EGLAPI EGLBoolean EGLAPIENTRY eglQueryContext(EGLDisplay dpy, EGLContext context,
                                              EGLint attribute, EGLint *value)
{
    egl_display *d;
    egl_context *c;
    ENTER();
    if (!(d = get_display(dpy, 1)) || !(c = get_context(d, context)))
        return EGL_FALSE;
    if (!value)
        return fail(EGL_BAD_PARAMETER);
    switch (attribute) {
    case EGL_CONFIG_ID:              *value = c->cfg->id; break;
    case EGL_CONTEXT_CLIENT_TYPE:    *value = c->api; break;
    case EGL_CONTEXT_CLIENT_VERSION: *value = c->es; break;   /* ES only; 0 for GL */
    case EGL_CONTEXT_SOFTWARE_RISCOS: *value = c->r3d ? EGL_FALSE : EGL_TRUE; break;
    case EGL_CONTEXT_GL_THREAD_RISCOS: *value = c->r3d && r3d_has_gl_thread(c->r3d) ? EGL_TRUE : EGL_FALSE; break;
    case EGL_RENDER_BUFFER:
        if (!c->thread || !c->draw)
            *value = EGL_NONE;
        else
            *value = (c->draw->kind == SURF_PIXMAP || c->draw->direct)
                     ? EGL_SINGLE_BUFFER : EGL_BACK_BUFFER;
        break;
    default:
        return fail(EGL_BAD_ATTRIBUTE);
    }
    return ok();
}

/* RISC3D's stats panel (risc3d/lib/r3d_hud.h: *Set RISC3D$HUD, or
   Ctrl+Shift+H), drawn into a window's frame as it's shown. On the GPU
   (GPU library 10) it's copied into the frame there; otherwise into the
   frame in memory, with what was under it put back after the frame is
   shown, so a program that keeps its picture between frames (preserved
   contents, damage rectangles, SDL's framebuffer) never sees it. */
typedef struct {
    unsigned char *save;        /* what was under it (NULL: nothing to put back) */
    int x, y, w, h;
} hud_under;

static void hud_draw_memory(egl_surface *s, hud_under *u)
{
    static const int formats[3] = { R3D_HUD_RGBX, R3D_HUD_BGRX, R3D_HUD_BGR565 };
    const struct r3d_hud_image *im = r3d_hud_image();
    int bpp = LAYOUT_BYTES(s->cfg->layout), row = s->stride * bpp, r;
    unsigned char *p = s->pixels;
    u->save = NULL;
    if (!im || !p || (s->direct && !s->banks))
        return;                         /* (straight onto the screen: nowhere to put it back from) */
    r3d_hud_place(s->w, s->h, &u->x, &u->y);
    u->w = im->width < s->w - u->x ? im->width : s->w - u->x;
    u->h = im->height < s->h - u->y ? im->height : s->h - u->y;
    if (u->w <= 0 || u->h <= 0)
        return;
    if (!s->banks && (u->save = malloc((size_t) u->w * u->h * bpp)) != NULL)
        for (r = 0; r < u->h; r++)
            memcpy(u->save + (size_t) r * u->w * bpp, p + (size_t) (u->y + r) * row + u->x * bpp,
                   (size_t) u->w * bpp);
    r3d_hud_draw(p, s->w, s->h, row, formats[s->cfg->layout], 0);
}

static void hud_put_back(egl_surface *s, hud_under *u)
{
    int bpp, row, r;
    unsigned char *p = s->pixels;
    if (!u->save)
        return;
    bpp = LAYOUT_BYTES(s->cfg->layout);
    row = s->stride * bpp;
    for (r = 0; r < u->h; r++)
        memcpy(p + (size_t) (u->y + r) * row + u->x * bpp, u->save + (size_t) r * u->w * bpp,
               (size_t) u->w * bpp);
    free(u->save);
    u->save = NULL;
}

/* eglSwapBuffers and the with-damage versions. */
static EGLBoolean swap(EGLDisplay dpy, EGLSurface surface, const EGLint *rects, EGLint n)
{
    egl_display *d;
    egl_surface *s;
    screen_info scr;
    int changed, is_current, hud, n_given;
    unsigned presents = r3dw_presents;
    hud_under under;

    est.calls++;
    if (!(d = get_display(dpy, 1)) || !(s = get_surface(d, surface)))
        return EGL_FALSE;
    if (n < 0 || (n > 0 && !rects))
        return fail(EGL_BAD_PARAMETER);
    if (s->locked)
        return fail(EGL_BAD_ACCESS);
    /* The surface must be the draw surface of the calling thread's current
       context. A lockable window surface written through eglLockSurfaceKHR
       can be shown without a context current to it. */
    is_current = cur_context() && cur_context()->draw == s;
    if (!is_current && !(s->kind == SURF_WINDOW && s->ever_locked && !s->bound))
        return fail(EGL_BAD_SURFACE);
    if (s->kind != SURF_WINDOW)
        return ok();                    /* no effect on pbuffers/pixmaps */
    s->yuv_gpu = NULL;                  /* (20.3.5-32: the surface's own frame shown again, not a YUV image) */

    /* EGL_KHR_partial_update: the damage region set for this frame is what
       changed, unless the swap gives its own. */
    if (n == 0 && s->n_damage > 0) {
        rects = s->damage;
        n = s->n_damage;
    }

    read_screen(&scr);
    est.swaps++;
    est.in_swap = 1;
    /* (the panel says "Drawn in software" for a frame RISC3D didn't draw) */
    r3d_hud_software(!(is_current && thr()->active && thr()->active->r3d));
    hud = r3d_hud_frame();
    under.save = NULL;
    n_given = n;
    if (is_current && thr()->active && thr()->active->r3d) {
        /* RISC3D: the frame onto a display plane (zero copy), or read back
           into the surface's pixels and shown as usual */
        egl_context *c = thr()->active;
        int big = (size_t) s->w * s->h * 4 > 16u * 1024 * 1024;
        int plane;
        /* depth/stencil: undefined after the swap, not stored. A frame the
           GPU presents may overlap (the swap shows the one before while
           the GPU draws this: GPU library 9, unless V3DM$Overlap 0) when the whole
           frame is shown and the program can't see the old back buffer
           (no damage rectangles or partial update, buffer age not asked,
           not EGL_BUFFER_PRESERVED). */
        if (hud) {
            const struct r3d_hud_image *im = r3d_hud_image();
            int x, y;
            r3d_hud_place(s->w, s->h, &x, &y);
            if (im && r3d_gpu_overlay(im->rgba, im->width, im->height, im->stride, im->serial, x, y) == 0)
                hud = 0;                /* (on the GPU's frame) */
        }
        if (s->r3d_pres) {
            /* overlapped only while the program is drawing frame after
               frame (the swap before was under 100 ms ago): a frame drawn
               after a pause (Octave's figure, redrawn when a button is
               clicked) is shown by its own swap, not left until the next
               one (from 20.3.5-29test19; they showed the frame before).
               Under a second with a GL thread: a program that asks for one
               draws frame after frame, and one with slow frames has the
               most to gain from not waiting for the thread at the swap */
            unsigned now = monotonic_cs();
            int animating = s->swapped && now - s->swap_cs < (r3d_has_gl_thread(c->r3d) ? 100u : 10u);
            s->swap_cs = now;
            s->swapped = 1;
            r3d_end_frame_shown(animating && n_given == 0 && !s->age_queried &&
                                s->swap_behavior != EGL_BUFFER_PRESERVED && !s->r3d_pres_sprite);
        } else
            r3d_end_frame();
        plane = r3dw_overlay_frame(d, c, s, &scr);
        if (plane <= 0) {
            if (!s->r3d_pres && r3dw_frame_into(s, c->r3d_overlapped && !big) < 0) {
                est.in_swap = 0;
                return fail(EGL_BAD_SURFACE);
            }
            if (s->r3d_pres && s->r3d_pres_sprite)
                r3dw_frame_into(s, 0);  /* (for its replots from another thread) */
            r3dw_present_vsync(s);      /* (the GPU's present: nothing read back) */
            if (plane < 0)
                n = 0;                  /* was on the plane: show all of it */
            if (hud && !s->r3d_pres) {
                hud_draw_memory(s, &under);     /* (read back into memory) */
                n = 0;                  /* (the panel's corner shown too) */
            }
            present(d, s, &scr, n > 0 ? rects : NULL, n);
            hud_put_back(s, &under);
            if (s->r3d_pres)
                r3d_swap_end();
            r3dw_present_end_swap(s, &scr);
        }
    } else {
        if (is_current && thr()->active)
            glFinish();
        if (!is_current && s->ever_locked && !s->bound) {
            /* a picture the program writes: the GPU's present, where offered
               (parts/risc3d.c), this swap's picture given to the GPU once */
            if (!s->r3d_pres && r3dw_lock_present_wanted(s, &scr))
                s->r3d_pres = s->r3d_lpres = 1;
            if (s->r3d_lpres)
                s->r3d_lpres_new = 1;
        }
        r3dw_present_vsync(s);          /* a desktop window: timed to the vsync */
        if (hud) {
            hud_draw_memory(s, &under);
            n = 0;                      /* (the panel's corner shown too) */
        }
        present(d, s, &scr, n > 0 ? rects : NULL, n);
        hud_put_back(s, &under);
        if (s->r3d_lpres)
            r3dw_present_end_swap(s, &scr);
    }
    if (r3dw_presents == presents)
        r3dw_late_done();               /* (nothing presented: no next present to wait at) */
    est.in_swap = 0;
    est_tick();
    s->swaps++;
    s->age_queried = 0;
    s->n_damage = -1;

    /* Window resized or screen mode changed: the next frame gets a new
       buffer (the one just shown was complete). */
    changed = update_window_buffer(s, &scr);
    if (changed < 0)
        return EGL_FALSE;
    if (s->banks)
        changed = 1;                    /* now drawing into another bank */
    if (changed && !surface_changed(s))
        return fail(EGL_BAD_ALLOC);
    /* DispmanX compatibility in window mode: libbcm_host polls the Wimp
       here, last, so the program multitasks (and may exit if its window is
       closed, with EGL's state complete). It runs with the lock held and
       calls back into EGL (eglRedrawWindowRISCOS), which is why the lock is
       recursive; an exit from here leaves the lock held, which is harmless
       as the program is ending. */
    if (s->dmx && __riscos_dispmanx_swapped)
        __riscos_dispmanx_swapped();
    return ok();
}

EGLAPI EGLBoolean EGLAPIENTRY eglSwapBuffers(EGLDisplay dpy, EGLSurface surface)
{
    ENTER();
    return swap(dpy, surface, NULL, 0);
}

EGLAPI EGLBoolean EGLAPIENTRY eglSwapBuffersWithDamageKHR(EGLDisplay dpy, EGLSurface surface,
                                                          const EGLint *rects, EGLint n_rects)
{
    ENTER();
    return swap(dpy, surface, rects, n_rects);
}

EGLAPI EGLBoolean EGLAPIENTRY eglSwapBuffersWithDamageEXT(EGLDisplay dpy, EGLSurface surface,
                                                          const EGLint *rects, EGLint n_rects)
{
    ENTER();
    return swap(dpy, surface, rects, n_rects);
}

EGLAPI EGLBoolean EGLAPIENTRY eglCopyBuffers(EGLDisplay dpy, EGLSurface surface,
                                             EGLNativePixmapType target)
{
    egl_display *d;
    egl_surface *s;
    int w, h, layout, x, y, cw, ch, stride;
    void *px;

    ENTER();
    if (!(d = get_display(dpy, 1)) || !(s = get_surface(d, surface)))
        return EGL_FALSE;
    if (!pixmap_info_stride(target, &w, &h, &layout, &px, &stride))
        return fail(EGL_BAD_NATIVE_PIXMAP);
    if (thr()->active && thr()->active->r3d && thr()->active->draw == s) {
        if (!thr()->active->r3d_overlapped && s->r3d_ovl != R3O_ON)
            r3dw_frame_into(s, 0);      /* a window too: its latest frame */
    }
    else if (thr()->active)
        glFinish();
    cw = w < s->w ? w : s->w;
    ch = h < s->h ? h : s->h;
    for (y = 0; y < ch; y++) {
        const char *src = (const char *) s->pixels + (size_t) y * s->stride * LAYOUT_BYTES(s->cfg->layout);
        char *dst = (char *) px + (size_t) y * stride * LAYOUT_BYTES(layout);
        if (layout == s->cfg->layout)
            memcpy(dst, src, (size_t) cw * LAYOUT_BYTES(layout));
        else
            for (x = 0; x < cw; x++)
                pixel_put(dst, x, layout, pixel_get(src, x, s->cfg->layout));
    }
    return ok();
}
