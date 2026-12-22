/*
 * egl/parts/risc3d.c - contexts drawn by RISC3D, a hardware path, instead
 * of OSMesa.
 *
 * Where the RISC3D module has a driver registered (on RISC OS on Linux:
 * Linux's graphics driver) and RISC3D$Disable isn't set, eglCreateContext
 * gives an OpenGL (up to 2.1, compatibility), OpenGL ES 1.1 (RISC3D 0.4
 * and its rol-3d) or OpenGL ES 2 context to RISC3D; anywhere else, or if RISC3D can't make one, OSMesa draws as
 * before. A program sees the same EGL and GL either way.
 *
 * - The gl* entry points are glapi's stubs. For a RISC3D context the
 *   dispatch table is made from RISC3D's list of functions (by name,
 *   OSMesaMakeDispatchRISCOS), with a few of EGL's own in front; it is set
 *   when the context becomes current, so a call costs no more than before.
 * - eglSwapBuffers takes the finished frame with r3d_swap into the window
 *   surface's sprite (or screen memory), then shows it as before.
 *   EGL$Overlapped (a system variable, read when the context is made) set
 *   to 1 uses r3d_swap_overlapped instead: no wait for the GPU, a frame
 *   of latency.
 * - glFinish (also eglWaitClient/eglWaitGL, which call it) copies the
 *   frame into a pbuffer or pixmap surface being drawn, so its pixels are
 *   there as with OSMesa; so does eglCopyBuffers.
 * - glEGLImageTargetTexture2DOES on a RISC3D context copies the sprite into
 *   the texture at the call (RISC3D can't draw from RISC OS memory): later
 *   changes to the sprite need the call again. Images over the program's
 *   memory (EGL_RISCOS_image_memory, the GPU library only) are used in
 *   place, by glEGLImageTargetRenderbufferStorageOES too. A program that relies on
 *   the texture following the sprite (zero copy) asks for an OSMesa
 *   context with EGL_CONTEXT_SOFTWARE_RISCOS.
 * - Not given to RISC3D: OpenGL ES 3, OpenGL 3 and core profiles,
 *   and contexts sharing objects with another context (each RISC3D context
 *   is its own; sharing with a RISC3D context is EGL_BAD_MATCH).
 * - Zero-copy window surfaces: where RISC3D can put frames on a display
 *   plane, a window surface's frames go there (below), not read back.
 * - EGL_CONTEXT_SOFTWARE_RISCOS (EGL_RISCOS_renderer) asks for OSMesa.
 * - Each thread has its own current RISC3D context (RISC3D client 0.12
 *   and the GPU library): contexts may be current in several threads.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */

#include "r3d.h"


static void *r3dw_table;                /* the dispatch table, made once */
/* RISC3D's current context in the calling thread (each thread has its
   own: RISC3D client 0.12, and the GPU library) */
#define r3dw_current (thr()->active && thr()->active->r3d ? thr()->active->r3d : NULL)
static void (*r3dw_glFinish)(void);
static void (*r3dw_glTexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum,
                                 const void *);
static void (*r3dw_glPixelStorei)(GLenum, GLint);
static void (*r3dw_glGetIntegerv)(GLenum, GLint *);

static void (*r3dw_find(const char *name))(void)
{
    const struct r3d_gl_function *f;
    for (f = r3d_functions(); f->name; f++)
        if (!strcmp(f->name, name))
            return f->fn;
    return NULL;
}

/* A frame's pixels into a surface: r3d gives &BBGGRR words, top row first,
   w * h of them; the surface may have longer rows (screen memory) or the
   other colour order. */
static int r3dw_frame_into(egl_surface *s, int overlapped)
{
    egl_thread *t = thr();
    unsigned int *tmp;
    size_t words = (size_t) s->w * s->h, bytes = words * 4;
    unsigned int *dst = (unsigned int *) s->pixels;     /* (32-bit TBGR only) */
    int x, y, r;

    if (!s->pixels || s->w <= 0 || s->h <= 0)
        return 0;
    if (r3d_in_place(s->pixels))        /* drawn there already: wait for it */
        return r3d_swap(s->pixels, bytes);
    if (s->stride == s->w && s->cfg->layout == LAYOUT_TBGR)
        return overlapped ? r3d_swap_overlapped(dst, bytes) : r3d_swap(dst, bytes);
    if (t->frame_tmp_words < words) {
        unsigned int *n = (unsigned int *) realloc(t->frame_tmp, bytes);
        if (!n)
            return -1;
        t->frame_tmp = n;
        t->frame_tmp_words = words;
    }
    tmp = t->frame_tmp;
    r = overlapped ? r3d_swap_overlapped(tmp, bytes) : r3d_swap(tmp, bytes);
    if (r < 0)
        return r;
    for (y = 0; y < s->h; y++) {
        const unsigned int *src = tmp + (size_t) y * s->w;
        void *row = (char *) s->pixels + (size_t) y * s->stride * LAYOUT_BYTES(s->cfg->layout);
        if (s->cfg->layout == LAYOUT_TBGR)
            memcpy(row, src, (size_t) s->w * 4);
        else
            for (x = 0; x < s->w; x++)
                pixel_put(row, x, s->cfg->layout, src[x]);      /* TRGB, or 16 bits */
    }
    return r;
}

/* the current RISC3D context's draw surface, if not a window: its pixels
   brought up to date */
static void r3dw_copy_back(void)
{
    egl_context *c = thr()->active;
    if (c && c->r3d && c->draw && c->draw->kind != SURF_WINDOW)
        r3dw_frame_into(c->draw, 0);
}

static void APIENTRY r3dw_finish(void)
{
    if (r3dw_glFinish)
        r3dw_glFinish();
    r3dw_copy_back();
}

/* w x h pixels with no gaps to the bound texture, the program's own
   GL_UNPACK_ALIGNMENT put back after (20.3.5-33) */
static void r3dw_image_upload(int w, int h, const void *rgba)
{
    GLint was = 4;
    if (r3dw_glPixelStorei && r3dw_glGetIntegerv) {
        r3dw_glGetIntegerv(GL_UNPACK_ALIGNMENT, &was);
        if (was == 8)                   /* (1, 2 and 4 all fit whole words) */
            r3dw_glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    }
    r3dw_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    if (was == 8)
        r3dw_glPixelStorei(GL_UNPACK_ALIGNMENT, 8);
}

/* GL_OES_EGL_image on a RISC3D context: an image over the program's
   memory (EGL_RISCOS_image_memory) is the GPU library's own, used in
   place; a sprite's pixels are copied now */
static void APIENTRY r3dw_image_target(GLenum target, void *image)
{
    OSMesaImage m;
    void *gpu = gpu_image_lookup(image);
    if (gpu) {
        r3d_image_target(0, target, gpu);
        return;
    }
    if (target != GL_TEXTURE_2D || !r3dw_glTexImage2D || !image_lookup(image, &m))
        return;
    if (m.format == OSMESA_BGRA) {
        /* GL_BGRA isn't in OpenGL ES 2: swap to R,G,B,x first */
        unsigned int *rgba = (unsigned int *) malloc((size_t) m.width * m.height * 4);
        int x, y;
        if (!rgba)
            return;
        for (y = 0; y < m.height; y++) {
            const unsigned int *src = (const unsigned int *) ((const char *) m.pixels + (size_t) y * m.row_bytes);
            for (x = 0; x < m.width; x++) {
                unsigned int p = src[x];
                rgba[(size_t) y * m.width + x] = (p & 0xFF00FF00u) | ((p & 0xFF) << 16) | ((p >> 16) & 0xFF);
            }
        }
        r3dw_image_upload(m.width, m.height, rgba);
        free(rgba);
    } else {
        /* rows a multiple of 4 bytes: one image, rows m.row_bytes apart */
        if (m.row_bytes == m.width * 4) {
            r3dw_image_upload(m.width, m.height, m.pixels);
        } else {
            unsigned int *rgba = (unsigned int *) malloc((size_t) m.width * m.height * 4);
            int y;
            if (!rgba)
                return;
            for (y = 0; y < m.height; y++)
                memcpy(rgba + (size_t) y * m.width, (const char *) m.pixels + (size_t) y * m.row_bytes,
                       (size_t) m.width * 4);
            r3dw_image_upload(m.width, m.height, rgba);
            free(rgba);
        }
    }
}

/* glEGLImageTargetRenderbufferStorageOES on a RISC3D context: images over
   the program's memory only (the GPU draws straight into it); with a
   sprite's image it does nothing */
static void APIENTRY r3dw_image_storage(GLenum target, void *image)
{
    void *gpu = gpu_image_lookup(image);
    if (gpu)
        r3d_image_target(1, target, gpu);
}

/* glGetString on a RISC3D context: RISC3D's answer, but GL_EXTENSIONS
   always lists GL_OES_EGL_image, whose function EGL gives
   (r3dw_image_target) whatever the renderer has */
static const GLubyte *(*r3dw_glGetString)(GLenum);
static const GLubyte *APIENTRY r3dw_get_string(GLenum name)
{
    /* (20.3.5-30) one extended string for each renderer string, kept for
       the program's life (a program may keep the pointer, and contexts in
       other threads ask too), found and added under a lock */
    static struct ext_string { const GLubyte *from; char *with; struct ext_string *next; } *made;
    static pthread_mutex_t made_lock = PTHREAD_MUTEX_INITIALIZER;
    struct ext_string *x;
    const GLubyte *e = r3dw_glGetString ? r3dw_glGetString(name) : NULL;
    const char *p, *found = NULL;
    size_t n;

    if (name != GL_EXTENSIONS || !e)
        return e;
    for (p = (const char *) e; (p = strstr(p, "GL_OES_EGL_image")) != NULL; p += 16)
        if ((p == (const char *) e || p[-1] == ' ') && (p[16] == ' ' || p[16] == 0))
            return e;                   /* listed already */
    pthread_mutex_lock(&made_lock);
    for (x = made; x && x->from != e; x = x->next)
        ;
    if (x) {
        found = x->with;
    } else if ((x = (struct ext_string *) malloc(sizeof *x)) != NULL) {
        n = strlen((const char *) e);
        x->with = (char *) malloc(n + 18);
        if (x->with) {
            memcpy(x->with, e, n);
            strcpy(x->with + n, n && e[n - 1] != ' ' ? " GL_OES_EGL_image" : "GL_OES_EGL_image");
            x->from = e;
            x->next = made;
            made = x;
            found = x->with;
        } else {
            free(x);
        }
    }
    pthread_mutex_unlock(&made_lock);
    return found ? (const GLubyte *) found : e;
}

/* RISC3D's functions, with EGL's own in front where they differ */
static void *r3dw_dispatch(void)
{
    static const OSMesaDispatchEntry own[] = {
        { "glFinish", (void (*)(void)) r3dw_finish },
        { "glEGLImageTargetTexture2DOES", (void (*)(void)) r3dw_image_target },
        { "glEGLImageTargetRenderbufferStorageOES", (void (*)(void)) r3dw_image_storage },
        { "glGetString", (void (*)(void)) r3dw_get_string },
    };
    OSMesaDispatchEntry *list;
    const struct r3d_gl_function *fns;
    int n, i;

    if (r3dw_table)
        return r3dw_table;
    r3dw_glFinish = r3dw_find("glFinish");
    r3dw_glTexImage2D = (void (*)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum,
                                  const void *)) r3dw_find("glTexImage2D");
    r3dw_glPixelStorei = (void (*)(GLenum, GLint)) r3dw_find("glPixelStorei");
    r3dw_glGetIntegerv = (void (*)(GLenum, GLint *)) r3dw_find("glGetIntegerv");
    r3dw_glGetString = (const GLubyte *(*)(GLenum)) r3dw_find("glGetString");
    fns = r3d_functions();
    for (n = 0; fns[n].name; n++)
        ;
    list = (OSMesaDispatchEntry *) malloc((n + sizeof own / sizeof own[0]) * sizeof *list);
    if (!list)
        return NULL;
    /* later entries win: RISC3D's first, then EGL's */
    for (i = 0; i < n; i++) {
        list[i].name = fns[i].name;
        list[i].fn = fns[i].fn;
    }
    for (i = 0; i < (int) (sizeof own / sizeof own[0]); i++)
        list[n + i] = own[i];
    r3dw_table = OSMesaMakeDispatchRISCOS(list, n + (int) (sizeof own / sizeof own[0]));
    free(list);
    return r3dw_table;
}

/* eglCreateContext: a RISC3D context for this request, or NULL (OSMesa) */
static struct r3d_context *r3dw_create(EGLenum api, const context_request *q, const egl_context *share,
                                       const egl_config *cfg)
{
    struct r3d_context *r = NULL;

    if (q->software || (share && !share->r3d))
        return NULL;                    /* (OSMesa contexts share with OSMesa ones) */
    if (cfg->layout == LAYOUT_565 && r3d_in_program()) {
        /* a 5:6:5 config: the GPU library's colour buffer in 16 bits too
           (shown by V3DRender's present as it is, or read back) */
        int a, major = 0, minor = 0;
        if (api == EGL_OPENGL_ES_API) {
            if (!share && riscos_mesa_pick_renderer(api, q->major, q->minor) != RISCOS_MESA_RISC3D)
                return NULL;
            a = q->es == 1 ? R3D_API_GLES1 : R3D_API_GLES2;
            if (q->es == 3) { major = q->major; minor = q->minor; }
        } else if (!q->es) {
            if (!share && riscos_mesa_pick_renderer(api, q->explicit_version ? q->major : 0,
                                                    q->explicit_version ? q->minor : 0) != RISCOS_MESA_RISC3D)
                return NULL;
            a = R3D_API_GL;
            if (q->explicit_version && q->major >= 3) { major = q->major; minor = q->minor; }
        } else {
            return NULL;
        }
        r = r3d_create_format(a, major, minor, share ? share->r3d : NULL, 16);
        if (r && !r3dw_dispatch()) {
            r3d_destroy(r);
            r = NULL;
        }
        return r;
    }
    if (share) {
        /* sharing with a RISC3D context: the GPU library's contexts can
           (r3d_can_share), the command stream's can't (eglCreateContext
           says EGL_BAD_MATCH before this) */
        if (api == EGL_OPENGL_ES_API)
            r = r3d_create_shared(q->es == 1 ? R3D_API_GLES1 : R3D_API_GLES2,
                                  q->es == 3 ? q->major : 0, q->es == 3 ? q->minor : 0, share->r3d);
        else
            r = r3d_create_shared(R3D_API_GL, q->explicit_version && q->major >= 3 ? q->major : 0,
                                  q->explicit_version && q->major >= 3 ? q->minor : 0, share->r3d);
    } else if (api == EGL_OPENGL_ES_API) {
        if (riscos_mesa_pick_renderer(api, q->major, q->minor) != RISCOS_MESA_RISC3D)
            return NULL;
        if (q->es == 3)
            r = r3d_create_version(R3D_API_GLES2, q->major, q->minor);     /* RISC3D 0.5 */
        else if (q->es == 2)
            r = r3d_create();           /* the highest it has, ES 3.1 on a Pi 4, as Mesa's EGL */
        else if (q->es == 1)
            r = r3d_create_es1();       /* RISC3D 0.4 (rol-3d 0.4): else NULL, OSMesa */
    } else if (!q->es) {
        /* core profiles are 3.2 and later, so the version says it all */
        if (riscos_mesa_pick_renderer(api, q->explicit_version ? q->major : 0,
                                      q->explicit_version ? q->minor : 0) != RISCOS_MESA_RISC3D)
            return NULL;
        if (q->explicit_version && q->major >= 3)
            r = r3d_create_version(R3D_API_GL, q->major, q->minor);        /* RISC3D 0.5 */
        else
            r = r3d_create_gl();        /* the highest it has, compatibility profile */
    }
    if (r && !r3dw_dispatch()) {
        r3d_destroy(r);
        r = NULL;
    }
    return r;
}

/* (20.3.5-30) whether a system variable is set, with OS_ReadVarVal into
   a buffer of our own, not getenv (see ovl_user_setting): these are asked
   at swaps. A value too long for the buffer is set too ("Buffer
   overflow", &1E4); unset is "Variable not found". */
static int r3dw_var_exists(const char *name)
{
    char v[8];
    _kernel_swi_regs r;
    _kernel_oserror *e;
    r.r[0] = (int) name;
    r.r[1] = (int) v;
    r.r[2] = (int) sizeof v;
    r.r[3] = 0;
    r.r[4] = 0;
    e = _kernel_swi(OS_ReadVarVal, &r, &r);
    return !e || e->errnum == 0x1E4;
}

/* EGL$Overlapped, read when a context is made: 1 for overlapped swaps.
   With OS_ReadVarVal, not getenv (see ovl_user_setting). */
static int r3dw_want_overlapped(void)
{
    char v[4];
    _kernel_swi_regs r;
    r.r[0] = (int) "EGL$Overlapped";
    r.r[1] = (int) v;
    r.r[2] = (int) sizeof v - 1;
    r.r[3] = 0;
    r.r[4] = 3;
    if (_kernel_swi(OS_ReadVarVal, &r, &r) != NULL || r.r[2] < 0 || r.r[2] >= (int) sizeof v)
        return 0;
    v[r.r[2]] = 0;
    return strcmp(v, "1") == 0;
}

/* EGL_VERSION: says when RISC3D draws OpenGL and GLES contexts here */
static const char *r3dw_version(void)
{
    return riscos_mesa_pick_renderer(EGL_OPENGL_API, 0, 0) == RISCOS_MESA_RISC3D
           ? "1.4 riscos-mesa (OSMesa; RISC3D for OpenGL and OpenGL ES)" : EGL_RISCOS_VERSION;
}

/* EGL_OPENGL_ES3_BIT in configs' EGL_RENDERABLE_TYPE: only when RISC3D
   gives ES 3.0, which is known by making a context (once). */
static int r3dw_es3(void)
{
    static int known = -1;
    struct r3d_context *r;
    if (riscos_mesa_pick_renderer(EGL_OPENGL_ES_API, 3, 0) != RISCOS_MESA_RISC3D)
        return 0;
    if (known < 0) {
        r = r3d_create_version(R3D_API_GLES2, 3, 0);
        known = r != NULL;
        if (r)
            r3d_destroy(r);
    }
    return known;
}

/* With the GPU library in the program (natively, through V3DRender 0.11),
   a window surface's frames are drawn straight into its own memory, as
   Mesa 20.3.5 draws them: the sprite EGL plots, screen memory (direct),
   or each screen bank in turn. Nothing is read back: eglSwapBuffers only
   waits for the frame. Where it can't (not 4 KB aligned, rows not a
   multiple of 16 bytes, 0x00RRGGBB layout, an older GPU module), frames
   are read back as before. */
/* ------------------------------------------------------------------ */
/* The GPU's present (V3DRender 0.31: DRM_IOCTL_RISCOS_PRESENT)        */
/*                                                                     */
/* A visible-area window surface drawn by the GPU library is drawn in  */
/* the GPU's own tiles (faster to draw into than rows, and           */
/* glCopyTexSubImage2D from it stays on the GPU), and shown by the GPU */
/* copying it into the screen: the rectangles of the Wimp's update or  */
/* redraw loop, collected as plot_loop goes and copied when it ends.  */
/* To the Wimp it's an ordinary redraw, so menus and other windows     */
/* stay over it. The copy is waited for before the loop's caller goes  */
/* on: once the program polls the Wimp, a menu may be drawn there. If  */
/* the present is refused, the frame is read back and plotted as       */
/* before, and from the next frame the surface is drawn into its      */
/* sprite again (until the screen mode changes). EGL$Present 0: never. */
/* A scaled one (a render size, or a window scale, filling the visible  */
/* area) is scaled by the GPU to the visible area's size first (GPU    */
/* library version 8: nearest for whole multiples, else bilinear), so  */
/* it's presented too; with an older library it's plotted as before.  */

static void r3dw_place(egl_surface *s);

/* (20.3.5-33) A presented surface's last frame is in its context's GPU
   buffers. When that context isn't current in any thread (the thread went
   on to another window's context, or released it), it is made current here
   for a moment, so that a redraw can still have the frame (it was black).
   1: done, and r3dw_borrow_end must follow. The surface's frame isn't read
   back when its context is let go instead, as programs that change context
   or release it every frame would pay for that every frame. */
static int r3dw_borrow(const egl_surface *s)
{
    const egl_context *by = s->r3d_by;
    if (!by || by->thread || !by->r3d || s->swaps <= 0)
        return 0;
    r3d_make_current(by->r3d);
    return 1;
}

static void r3dw_borrow_end(void)
{
    const egl_context *c = thr()->active;
    r3d_make_current(c && c->r3d ? c->r3d : NULL);
}

/* c (current nowhere, or here) is about to draw another surface than
   before (keep: the new one, NULL for none), or to be destroyed: the last
   frame of a presented surface it drew goes into that one's sprite. The
   caller makes the right context current after. 1 if one was kept. */
static int r3dw_keep_frames(egl_display *d, egl_context *c, const egl_surface *keep)
{
    egl_surface *s;
    int kept = 0;
    for (s = d->surfaces; s; s = s->next) {
        if (s == keep || s->r3d_by != c)
            continue;
        if (s->r3d_pres && !s->r3d_lpres && s->swaps > 0) {
            r3d_make_current(c->r3d);
            r3dw_frame_into(s, 0);
            kept = 1;
        }
        s->r3d_by = NULL;
    }
    return kept;
}

/* one key for a screen mode, as far as the present cares (never 0) */
static int r3dw_mode_key(const screen_info *scr)
{
    return ((scr->width & 0x3FFF) << 18 | (scr->height & 0x3FFF) << 4 | (scr->log2bpp & 15)) + 1;
}

static int r3dw_present_setting(void)
{
    static int on = -1;
    if (on < 0) {
        const char *v = getenv("EGL$Present");
        on = !(v && (v[0] == '0' || v[0] == 'n' || v[0] == 'N' ||
                     ((v[0] == 'o' || v[0] == 'O') && (v[1] == 'f' || v[1] == 'F'))));
    }
    return on;
}

/* s is the only EGL surface in its window. A work area surface is
   presented only then: several in one window stack, a later one over an
   earlier one, and a CPU plot of one during the loop would be copied over
   by another's present at its end. */
static int r3dw_alone(const egl_surface *s)
{
    const egl_surface *o;
    for (o = display.surfaces; o; o = o->next)
        if (o != s && window_surface_in(o, s->handle))
            return 0;
    return 1;
}

/* A program that asked for a hardware overlay (EGL_OVERLAY_RISCOS
   EGL_TRUE: SDL does, to have its render size scaled) gets one where it
   can be had; where it can't (VideoOverlay isn't loaded, as on machines
   other than the Pi, or the overlay was refused for this size and mode),
   the GPU's present shows it instead, scaled by the GPU, rather than the
   CPU plotting it (from 20.3.5-29) */
static int r3dw_overlay_possible(const egl_surface *s)
{
    return r3dw_var_exists("EGL$NoPresentForOverlay") || (ovl_available() && s->ovl_state != OVL_FAILED);
}

/* s (the active RISC3D context's draw surface) can be shown by the GPU's
   present: a window surface shown as it is, filling the visible area or
   (from 20.3.5-27) at a place in the work area when it's the only EGL
   surface in its window, with no other way of showing it, on a screen the
   module takes */
static int r3dw_present_wanted(egl_surface *s)
{
    screen_info scr;
    int r;
    if (!r3d_in_program() || !r3dw_present_setting())
        return 0;
    if (s->kind != SURF_WINDOW || s->handle <= 0 || (s->fixed && !r3dw_alone(s)) || s->dmx || s->banks ||
        s->direct || s->ever_locked || (s->ovl_want == 1 && r3dw_overlay_possible(s)) || s->ovl_shown ||
        s->r3d_ovl == R3O_ON || !s->sprite)  /* (either layout: the GPU's frame is RGBA, V3DRender stores it in the screen's order) */
        return 0;
    /* a scaled one (a render size, or a window scale: it fills the visible
       area) is scaled by the GPU first: GPU library version 8 */
    if (is_scaled(s) && r3d_present_scaled(NULL, 0, 1, 1) == -ENOTTY)
        return 0;
    read_screen(&scr);
    if (s->r3d_pres_no == r3dw_mode_key(&scr))
        return 0;                       /* refused on this screen before */
    r = r3d_gpu_present(NULL, 0);
    if (r != 0 && r != -EBUSY)
        s->r3d_pres_no = r3dw_mode_key(&scr);   /* not asked again until the mode changes */
    return r == 0;
}

/* the rectangles collected for the present: screen pixels (6 ints each,
   as r3d_gpu_present takes them), and in OS units for a plot instead */
#define R3DW_PRESENT_RECTS 128
static struct {
    egl_surface *s;
    int handle, wa_dx, wa_dy;           /* the window; screen = work area + wa_d */
    int shown_w, shown_h;               /* a scaled surface: the size it's shown at (else 0) */
    int n;
    int px[R3DW_PRESENT_RECTS * 6];
    os_rect os[R3DW_PRESENT_RECTS];
} r3dw_pres;

/* plot_loop: one rectangle (OS units, screen) of s, which the GPU copies
   when the loop ends (block: the Wimp's) */
static void r3dw_collect(egl_surface *s, const int *block, const screen_info *scr, const os_rect *clip)
{
    int *p, top = scr->height << scr->yeig;
    int ox = block[1], oy = block[4];   /* the surface's top left on screen (OS units) */
    if (clip->x0 >= clip->x1 || clip->y0 >= clip->y1)
        return;
    if (r3dw_pres.n && (r3dw_pres.s != s || r3dw_pres.n == R3DW_PRESENT_RECTS))
        r3dw_present_collected(&display);
    r3dw_pres.s = s;
    r3dw_pres.handle = block[0];
    r3dw_pres.wa_dx = block[1] - block[5];
    r3dw_pres.wa_dy = block[4] - block[6];
    r3dw_pres.shown_w = r3dw_pres.shown_h = 0;
    if (s->fixed) {
        /* a work area surface: at its place in the work area (scrolled
           with it), shown scale times its size */
        ox = block[1] - block[5] + s->wa_x;
        oy = block[4] - block[6] + s->wa_y;
        if (is_scaled(s)) {
            r3dw_pres.shown_w = fixed_shown_w(s);
            r3dw_pres.shown_h = fixed_shown_h(s);
        }
    } else if (is_scaled(s)) {          /* filling the visible area */
        r3dw_pres.shown_w = (block[3] - block[1]) >> scr->xeig;
        r3dw_pres.shown_h = (block[4] - block[2]) >> scr->yeig;
        if (r3dw_pres.shown_w < 1) r3dw_pres.shown_w = 1;
        if (r3dw_pres.shown_h < 1) r3dw_pres.shown_h = 1;
        /* a render size the same as the visible area (SDL always gives
           one): shown as it is, not through the scaled present, which
           costs V3DRender a render job a frame (0 A.D.: one more GPU job
           for every frame shown) */
        if (r3dw_pres.shown_w == s->w && r3dw_pres.shown_h == s->h && s->scale <= 1)
            r3dw_pres.shown_w = r3dw_pres.shown_h = 0;
    }
    p = r3dw_pres.px + r3dw_pres.n * 6;
    p[0] = clip->x0 >> scr->xeig;
    p[1] = (top - clip->y1) >> scr->yeig;
    p[2] = (clip->x1 - clip->x0) >> scr->xeig;
    p[3] = (clip->y1 - clip->y0) >> scr->yeig;
    p[4] = (clip->x0 - ox) >> scr->xeig;           /* from the surface's top left */
    p[5] = (oy - clip->y1) >> scr->yeig;
    r3dw_pres.os[r3dw_pres.n++] = *clip;
}

/* A lockable window surface the program writes itself (EGL_KHR_lock_surface,
   no context bound to it: ReelEGL, say) shown by the GPU's present of its
   picture, scaled by the GPU to the size it's shown at, instead of plotted
   (GPU library version 12, from 20.3.5-29), where RISC3D's driver offers a
   present; asked at its first swap on a screen mode. EGL$NoLockPresent:
   plotted, to compare. */
#define R3DW_FOURCC_XBGR8888 0x34324258u
#define R3DW_FOURCC_XRGB8888 0x34325258u
static int r3dw_lock_present_wanted(egl_surface *s, const screen_info *scr)
{
    int r;
    if (r3dw_var_exists("EGL$NoLockPresent") || !r3dw_present_setting())
        return 0;
    if (s->kind != SURF_WINDOW || s->handle <= 0 || !s->ever_locked || s->bound ||
        (s->fixed && !r3dw_alone(s)) || s->dmx || s->banks || s->direct || s->ovl_shown ||
        (s->ovl_want == 1 && r3dw_overlay_possible(s)) || s->r3d_ovl == R3O_ON ||
        !s->sprite || !s->pixels || s->cfg->layout == LAYOUT_565)
        return 0;
    if (s->r3d_pres_no == r3dw_mode_key(scr) || !r3d_in_program())
        return 0;
    /* only a picture shown bigger or smaller than its own size: at its
       own size the CPU's plot costs less than giving the picture to the
       GPU (ReelEGL on the ARMX6, 640x360: 12 ms a picture plotted, 22 ms
       presented), while scaling is where the GPU saves the CPU most.
       EGL$LockPresent 1: at any size, to compare */
    if (!is_scaled(s) && !r3dw_var_exists("EGL$LockPresent"))
        return 0;
    r = r3d_present_pixels(NULL, 0, 1, 1, 0, NULL, 0, 0, 0);
    if (r != 0 && r != -EBUSY)
        s->r3d_pres_no = r3dw_mode_key(scr);    /* not asked again until the mode changes */
    return r == 0;
}

/* (20.3.5-32) EGL_PRESENT_LATE_RISCOS for s: the program's (1 on, -1 off),
   else EGL$PresentLate (read once) */
static int r3dw_present_late(const egl_surface *s)
{
    static int var = -1;
    if (s->present_late)
        return s->present_late > 0;
    if (var < 0) {
        const char *v = getenv("EGL$PresentLate");
        var = v && (v[0] == '1' || v[0] == 'y' || v[0] == 'Y' || ((v[0] == 'o' || v[0] == 'O') &&
                                                                   (v[1] == 'n' || v[1] == 'N')));
    }
    return var;
}

/* The presents asked of the GPU library so far, and whether the last was
   to be waited for at the next (EGL_PRESENT_LATE_RISCOS). Where no next
   one follows in this call (a swap or an image with nothing to show: the
   window covered or shut; the surface going), r3dw_late_done waits for
   it now, as the program may write that picture's memory from here on
   (20.3.5-32test16) */
static unsigned r3dw_presents;
static int r3dw_late_on;
static egl_surface *r3dw_image_surf;    /* eglPresentImageRISCOS's, during the call */

static void r3dw_late_done(void)
{
    if (r3dw_late_on) {
        r3dw_late_on = 0;
        r3d_present_late(0);
    }
}

/* n rectangles (6 ints each) of s presented: its GL frame, or its picture */
static int r3dw_present_rects(egl_surface *s, const int *px, int n, int shown_w, int shown_h)
{
    int r;
    r3dw_presents++;
    r3dw_late_on = r3dw_present_late(s);
    r3d_present_late(r3dw_late_on);
    if (s->yuv_gpu)                     /* (20.3.5-32) eglPresentImageRISCOS's picture, filling the surface */
        return r3d_present_yuv(s->yuv_gpu, px, n, shown_w ? shown_w : s->w, shown_h ? shown_h : s->h);
    if (!s->r3d_lpres)
        return r3d_present_scaled(px, n, shown_w, shown_h);
    r = r3d_present_pixels(s->r3d_lpres_new ? s->pixels : NULL, s->stride * 4, s->w, s->h,
                           s->cfg->layout == LAYOUT_TRGB ? R3DW_FOURCC_XRGB8888 : R3DW_FOURCC_XBGR8888,
                           px, n, shown_w, shown_h);
    if (r == 0)
        s->r3d_lpres_new = 0;
    return r;
}

static void r3dw_replot_elsewhere(egl_display *d, egl_surface *s);

/* the rectangles collected: copied by the GPU, or (refused, or the
   surface's context isn't current here) its frame plotted there */
static void r3dw_present_collected(egl_display *d)
{
    egl_context *c = thr()->active;
    egl_surface *s = r3dw_pres.s;
    os_rect all;
    int n = r3dw_pres.n, i, r, was, borrowed = 0, block[11];
    _kernel_swi_regs regs;

    if (!n)
        return;
    r3dw_pres.n = 0;
    if (s->yuv_gpu) {                   /* (20.3.5-32) a YUV picture: shown, or the caller told */
        r = r3dw_present_rects(s, r3dw_pres.px, n, r3dw_pres.shown_w, r3dw_pres.shown_h);
        if (r == 0) {
            est.gpu_shown++;
            return;
        }
        if (r3dw_image_surf == s) {     /* (the first failure: a later part shown doesn't undo it) */
            if (!s->yuv_failed)
                s->yuv_failed = r;
            est.gpu_refused++;
            return;
        }
        s->yuv_gpu = NULL;              /* (a redraw, nobody to tell: the surface's own frame instead) */
    }
    if (s->r3d_pres && !s->r3d_lpres && !(c && c->r3d && c->draw == s)) {
        borrowed = r3dw_borrow(s);
        if (!borrowed)
            r3dw_replot_elsewhere(d, s);    /* (current in another thread: read back at its swaps from now on) */
    }
    r = !s->r3d_pres ? -ENOENT : s->r3d_lpres || borrowed || (c && c->r3d && c->draw == s)
        ? r3dw_present_rects(s, r3dw_pres.px, n, r3dw_pres.shown_w, r3dw_pres.shown_h) : -ENOENT;
    if (r == 0) {
        if (borrowed)
            r3dw_borrow_end();
        est.gpu_shown++;
        /* (EGL$OverlayStatus said "plotted" for such windows, which was
           out of date: 0 A.D.) */
        ovl_status(r3dw_pres.shown_w ? "presented by the GPU (RISC3D's driver), scaled to %dx%d"
                                     : "presented by the GPU (RISC3D's driver)",
                   r3dw_pres.shown_w, r3dw_pres.shown_h);
        return;
    }
    est.gpu_refused++;
    if (r != -EBUSY && r != -ENOENT) {
        screen_info scr;
        read_screen(&scr);
        s->r3d_pres_no = r3dw_mode_key(&scr);
        s->r3d_pres_drop = 1;           /* plotted from the next frame (api.c's swap) */
    }
    /* plot it instead: the frame read back into its sprite, if its
       context is here (otherwise the sprite as it is: a picture the
       program writes is there already), then the same area updated as
       plot_loop does it */
    if (r != -ENOENT && !s->r3d_lpres)
        r3dw_frame_into(s, 0);
    if (borrowed)
        r3dw_borrow_end();
    all = r3dw_pres.os[0];
    for (i = 1; i < n; i++) {
        if (r3dw_pres.os[i].x0 < all.x0) all.x0 = r3dw_pres.os[i].x0;
        if (r3dw_pres.os[i].y0 < all.y0) all.y0 = r3dw_pres.os[i].y0;
        if (r3dw_pres.os[i].x1 > all.x1) all.x1 = r3dw_pres.os[i].x1;
        if (r3dw_pres.os[i].y1 > all.y1) all.y1 = r3dw_pres.os[i].y1;
    }
    block[0] = r3dw_pres.handle;
    block[1] = all.x0 - r3dw_pres.wa_dx;
    block[2] = all.y0 - r3dw_pres.wa_dy;
    block[3] = all.x1 - r3dw_pres.wa_dx;
    block[4] = all.y1 - r3dw_pres.wa_dy;
    regs.r[1] = (int) block;
    was = s->r3d_pres;
    s->r3d_pres = 0;                    /* (for plot_loop: plot it) */
    if (_kernel_swi(Wimp_UpdateWindow, &regs, &regs) == NULL)
        plot_loop(d, block[0], s, block, regs.r[0]);
    s->r3d_pres = was;
}

/* eglPlotSurfaceRISCOS from a thread other than the one s's context is
   current in (OpenJDK: Java's Wimp thread redraws, its event thread draws
   and swaps). The present needs the context, so here the sprite is
   plotted, and a presented surface's sprite had no picture (WorldWind's
   globe showed black). From then on, each swap also reads the frame back
   into the sprite, as an unpresented one does (from 20.3.5-30). */
static void r3dw_replot_elsewhere(egl_display *d, egl_surface *s)
{
    egl_context *c;
    egl_thread *t;
    if (!s->r3d_pres || s->r3d_lpres || s->r3d_pres_sprite)
        return;
    t = thr();
    for (c = d->contexts; c; c = c->next)
        if (c->r3d && c->draw == s && c->thread && c->thread != t) {
            s->r3d_pres_sprite = 1;
            return;
        }
}

/* eglPlotSurfaceRISCOS (the program's own redraw loop): one rectangle of
   a surface the GPU presents, copied by the GPU at once, as the program
   may draw other things there next. 0: not presented (the context isn't
   current here, or the present was refused), and the caller plots the
   sprite, the frame read back into it first where that's possible. No
   Wimp_UpdateWindow here: the program is inside its redraw loop. */
static int r3dw_present_now(egl_surface *s, const int *block, const screen_info *scr, os_rect clip)
{
    egl_context *c = thr()->active;
    int n, r, away, borrowed = 0;
    if (!s->r3d_pres && !s->yuv_gpu)
        return 0;
    away = !s->yuv_gpu && !s->r3d_lpres && (!c || !c->r3d || c->draw != s);
    if (away && (!s->r3d_by || s->r3d_by->thread || s->swaps <= 0))
        return 0;                       /* (the sprite is plotted as it is) */
    if (s->fixed) {
        os_rect f = fixed_rect(s, block, scr);
        if (f.x0 > clip.x0) clip.x0 = f.x0;
        if (f.y0 > clip.y0) clip.y0 = f.y0;
        if (f.x1 < clip.x1) clip.x1 = f.x1;
        if (f.y1 < clip.y1) clip.y1 = f.y1;
        if (clip.x0 >= clip.x1 || clip.y0 >= clip.y1)
            return 1;                   /* nothing of it here */
    }
    if (r3dw_pres.n)
        r3dw_present_collected(&display);       /* (another surface's, first) */
    r3dw_collect(s, block, scr, &clip);
    n = r3dw_pres.n;
    r3dw_pres.n = 0;
    if (!n)
        return 1;
    if (away)
        borrowed = r3dw_borrow(s);
    r = r3dw_present_rects(s, r3dw_pres.px, n, r3dw_pres.shown_w, r3dw_pres.shown_h);
    if (r == 0) {
        if (borrowed)
            r3dw_borrow_end();
        est.gpu_shown++;
        return 1;
    }
    est.gpu_refused++;
    if (s->yuv_gpu) {                   /* (the sprite plotted instead: the program is told at its next call) */
        s->yuv_failed = r;
        s->yuv_gpu = NULL;
        return 0;
    }
    if (r != -EBUSY) {
        s->r3d_pres_no = r3dw_mode_key(scr);
        s->r3d_pres_drop = 1;           /* plotted from the next frame */
    }
    if (!s->r3d_lpres)
        r3dw_frame_into(s, 0);
    if (borrowed)
        r3dw_borrow_end();
    return 0;
}

/* eglSwapBuffers of a desktop window surface (the GPU's present, or the
   CPU's plot): timed as a full screen plot is (its swap interval from the
   last one, starting just after a vsync), so the copy, quicker than the
   display's scan, doesn't tear. Not for DispmanX's windows (libbcm_host
   polls the Wimp itself), screen banks or the screen itself (timed in
   present_fullscreen), or a surface on a hardware overlay (timed by its
   buffer switch). As through an overlay, the wait is up to one vsync, and
   eglSwapWouldWaitRISCOS says when it would be longer than SWAP_SOON_US,
   so a program (SDL's driver) can wait in Wimp_PollIdle instead and keep
   the desktop running (docs/DECISIONS.md). */
static int r3dw_window_timed(const egl_surface *s)
{
    return s->kind == SURF_WINDOW && s->handle > 0 && !s->dmx && !s->banks && !s->direct &&
           !s->ovl_shown && s->swap_interval > 0;
}

static void r3dw_present_vsync(egl_surface *s)
{
    if (!r3dw_window_timed(s))
        return;
    if (s->swap_interval > 0) {
        int n = plot_vsyncs_needed(s);
        if (n > 0) {
            wait_vsyncs_threads(n);
            note_vsync();
        }
        s->plot_vsync = vsync_counter();
    }
}

/* the end of a swap: a surface whose present was refused goes back to
   being drawn into its sprite; on another screen mode, it's asked again */
static void r3dw_present_end_swap(egl_surface *s, const screen_info *scr)
{
    if (s->r3d_lpres) {                 /* (a picture the program writes: no context to place) */
        if (s->r3d_pres_drop)
            s->r3d_pres_drop = s->r3d_pres = s->r3d_lpres = 0;
        return;
    }
    if (s->r3d_pres_drop) {
        s->r3d_pres_drop = 0;
        s->r3d_pres = 0;
        r3dw_place(s);
    } else if (!s->r3d_pres && s->r3d_pres_no && s->r3d_pres_no != r3dw_mode_key(scr)) {
        r3dw_place(s);
    } else if (!s->r3d_pres && !s->r3d_pres_no && s->ovl_want == 1 && !s->r3d_pres_ovl_asked &&
               s->ovl_state == OVL_FAILED) {
        s->r3d_pres_ovl_asked = 1;      /* the overlay was refused this swap: the present instead */
        r3dw_place(s);
    }
}

static void r3dw_place(egl_surface *s)
{
    if (s && s->r3d_lpres)              /* a context draws it now: its frames, not the picture */
        s->r3d_lpres = s->r3d_pres = 0;
    if (!r3d_in_program())
        return;
    if (s && r3dw_present_wanted(s) && r3d_draw_tiled(1, s->w, s->h)) {
        s->r3d_pres = 1;
        return;
    }
    if (s)
        s->r3d_pres = 0;
    if (s && s->kind == SURF_WINDOW && s->pixels && s->cfg->layout == LAYOUT_TBGR &&
        s->r3d_ovl != R3O_ON && r3d_draw_into(s->pixels, s->stride * 4, s->w, s->h)) {
        egl_context *c = thr()->active;
        s->r3d_into = c ? c->r3d : NULL;
        return;
    }
    r3d_draw_into(NULL, 0, s ? s->w : 1, s ? s->h : 1);
}

/* (r3d_create_format: osmesa/r3d_switch.h) */

/* s's memory is about to go or move: the GPU stops drawing into it */
static void r3dw_release_pixels(egl_surface *s)
{
    egl_context *c = thr()->active;
    if (c && c->r3d && s->pixels && r3d_in_place(s->pixels)) {
        r3d_draw_into(NULL, 0, s->w, s->h);
    } else if (s->r3d_into && s->pixels && (!c || c->r3d != s->r3d_into)) {
        /* (20.3.5-30) a context not drawing in this thread drew into it
           last, and the GPU library may still have its memory mapped:
           let go, with that context made current here for a moment, if
           it isn't current in another thread (whose surface's buffers
           aren't changed under it: see eglSurfaceAttrib) */
        egl_context *o;
        for (o = display.contexts; o && o->r3d != s->r3d_into; o = o->next)
            ;
        if (o && !o->thread) {
            r3d_make_current(o->r3d);
            r3d_draw_into(NULL, 0, s->w, s->h);
            r3d_make_current(c && c->r3d ? c->r3d : NULL);
        }
    }
    s->r3d_into = NULL;
}

/* make c (a RISC3D context) the one drawing, after OSMesa's is released */
static int r3dw_activate(egl_context *c)
{
    egl_surface *s = c->draw;
    r3d_make_current(c->r3d);
    OSMesaSetDispatchRISCOS(r3dw_table);
    /* (20.3.5-30) placed first, then the size: before, r3d_surface's
       make-current at the new surface's size came while the context still
       drew into the old surface's memory, which the GPU library then
       mapped at the new height (past the old memory's end) */
    r3dw_place(s);
    if (s)
        s->r3d_by = c;
    r3d_surface(s ? s->w : 1, s ? s->h : 1);
    return 1;
}

/* a RISC3D context stops drawing */
static void r3dw_deactivate(void)
{
    r3d_make_current(NULL);
    OSMesaSetDispatchRISCOS(NULL);
}

/* ------------------------------------------------------------------ */
/* Zero-copy window surfaces (RISC3D 0.2: r3d_overlay)                 */
/*                                                                     */
/* Where the renderer can put a context's frames on a display plane   */
/* (RISC OS on Linux: rol-fb's overlays), a visible-area window       */
/* surface's frames go there instead of being read back and plotted.  */
/* The picture is under the desktop and shows where the desktop's     */
/* pixels are the key colour, so EGL paints the window's visible area */
/* in it (and repaints it in redraws), and anything over the window   */
/* clips the picture with nothing more to do. Only in a 16 million    */
/* colour mode (the key must be exact); not with a swap interval of 0 */
/* (the plane is paced by the display), EGL$Overlapped, a program     */
/* that set EGL_OVERLAY_RISCOS to EGL_FALSE, or EGL$Overlay off.      */


#ifndef ColourTrans_SetGCOL
#define ColourTrans_SetGCOL 0x40743
#endif
#ifndef OS_Plot
#define OS_Plot 0x45
#endif


static int r3dw_overlay_wanted(const egl_context *c, const egl_surface *s, const screen_info *scr)
{
    return s->kind == SURF_WINDOW && s->handle > 0 && !s->fixed && !s->dmx &&
           scr->log2bpp == 5 && s->swap_interval != 0 && !c->r3d_overlapped &&
           s->ovl_want != 0 && ovl_user_setting() >= 0;
}

/* Paint one rectangle of a redraw or update loop (block as Wimp gives it)
   in the surface's key colour: its visible area, clipped by the Wimp */
static void r3dw_paint_key(const egl_surface *s, const int *block)
{
    _kernel_swi_regs r;
    r.r[0] = (int) (s->r3d_key << 8);           /* &BBGGRR00 */
    r.r[3] = 0;
    r.r[4] = 0;
    _kernel_swi(ColourTrans_SetGCOL, &r, &r);
    r.r[0] = 4;                                 /* move */
    r.r[1] = block[1];
    r.r[2] = block[2];
    _kernel_swi(OS_Plot, &r, &r);
    r.r[0] = 96 + 5;                            /* rectangle fill, absolute */
    r.r[1] = block[3] - 1;
    r.r[2] = block[4] - 1;
    _kernel_swi(OS_Plot, &r, &r);
}

/* Paint the whole visible area of the surface's window in the key */
static void r3dw_paint_window(egl_surface *s, const window_state *ws)
{
    _kernel_swi_regs r;
    int block[11];
    block[0] = s->handle;
    block[1] = ws->scroll_x;                    /* work area coordinates */
    block[2] = ws->scroll_y - (ws->y1 - ws->y0);
    block[3] = ws->scroll_x + (ws->x1 - ws->x0);
    block[4] = ws->scroll_y;
    r.r[1] = (int) block;
    if (_kernel_swi(Wimp_UpdateWindow, &r, &r) != NULL)
        return;
    while (r.r[0]) {
        r3dw_paint_key(s, block);
        r.r[1] = (int) block;
        if (_kernel_swi(Wimp_GetRectangle, &r, &r) != NULL)
            break;
    }
}

/* Stop showing a surface on the plane: hide it there (as the context that
   placed it) and repaint the window from the surface's own pixels */
static void r3dw_overlay_off(egl_surface *s, int failed)
{
    unsigned key;
    if (s->r3d_ovl == R3O_ON && s->r3d_ovl_ctx) {
        if (s->r3d_ovl_ctx != r3dw_current)
            r3d_make_current(s->r3d_ovl_ctx);
        r3d_overlay(0, 0, 0, 0, &key);
        if (s->r3d_ovl_ctx != r3dw_current)
            r3d_make_current(r3dw_current);
    }
    s->r3d_ovl = failed ? R3O_FAILED : R3O_OFF;
    s->r3d_ovl_ctx = NULL;
}

/* eglSwapBuffers of a window surface on a RISC3D context: put the frame on
   the display plane. 1: done (nothing to plot); 0: not this way (read the
   frame back and plot it as usual); -1: as 0, and the whole window must be
   replotted (it showed the plane until now). */
static int r3dw_overlay_frame(egl_display *d, egl_context *c, egl_surface *s, const screen_info *scr)
{
    window_state ws;
    unsigned key;
    int x, y, w, h, was = s->r3d_ovl == R3O_ON;
    egl_surface *o;

    if (!r3dw_overlay_wanted(c, s, scr) || !get_window_state(s->handle, &ws) ||
        !(ws.flags & (1 << 16))) {
        if (was) {
            r3dw_overlay_off(s, 0);
            return -1;
        }
        s->r3d_ovl = R3O_OFF;
        return 0;
    }
    x = ws.x0 >> scr->xeig;
    y = ((scr->height << scr->yeig) - ws.y1) >> scr->yeig;
    w = (ws.x1 - ws.x0) >> scr->xeig;
    h = (ws.y1 - ws.y0) >> scr->yeig;
    if (s->r3d_ovl == R3O_FAILED && x == s->r3d_place[0] && y == s->r3d_place[1] &&
        w == s->r3d_place[2] && h == s->r3d_place[3] && scr->width == s->r3d_place[4])
        return 0;                       /* said no here before */
    if (!was || s->r3d_ovl_ctx != c->r3d || x != s->r3d_place[0] || y != s->r3d_place[1] ||
        w != s->r3d_place[2] || h != s->r3d_place[3]) {
        s->r3d_place[0] = x; s->r3d_place[1] = y; s->r3d_place[2] = w; s->r3d_place[3] = h;
        s->r3d_place[4] = scr->width;
        if (w <= 0 || h <= 0 || r3d_overlay(x, y, w, h, &key) != 1) {
            if (was)
                r3dw_overlay_off(s, 1);
            s->r3d_ovl = R3O_FAILED;
            return was ? -1 : 0;
        }
        /* one plane per context: a surface it showed before goes back to
           being plotted (its pixels are a frame old: repaint it all) */
        for (o = d->surfaces; o; o = o->next)
            if (o != s && o->r3d_ovl == R3O_ON && o->r3d_ovl_ctx == c->r3d) {
                o->r3d_ovl = R3O_OFF;
                o->r3d_ovl_ctx = NULL;
                if (o->kind == SURF_WINDOW)
                    present(d, o, scr, NULL, 0);
            }
        s->r3d_ovl = R3O_ON;
        s->r3d_ovl_ctx = c->r3d;
        s->r3d_key = key;
        r3dw_paint_window(s, &ws);
    }
    if (r3d_swap_overlay() < 0) {
        r3dw_overlay_off(s, 1);         /* stopped (a mode change, say) */
        return -1;
    }
    return 1;
}

/* eglDestroySurface / eglDestroyContext: nothing left on the plane */
static void r3dw_surface_gone(egl_surface *s)
{
    if (s->r3d_ovl == R3O_ON)
        r3dw_overlay_off(s, 0);
}

static void r3dw_context_gone(egl_display *d, struct r3d_context *r)
{
    egl_surface *s;
    for (s = d->surfaces; s; s = s->next)
        if (s->r3d_by && s->r3d_by->r3d == r) {
            /* (20.3.5-33) windows it presented stay as they are */
            if (r3dw_keep_frames(d, s->r3d_by, NULL))
                r3dw_borrow_end();
            break;
        }
    for (s = d->surfaces; s; s = s->next)
        if (s->r3d_ovl_ctx == r) {
            s->r3d_ovl = R3O_OFF;       /* r3d_destroy takes the plane away */
            s->r3d_ovl_ctx = NULL;
        }
    for (s = d->surfaces; s; s = s->next)
        if (s->r3d_into == r)
            s->r3d_into = NULL;         /* (its frames go with it) */
}
