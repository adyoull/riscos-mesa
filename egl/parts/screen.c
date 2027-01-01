/*
 * egl/parts/screen.c - the screen, Wimp windows and plotting frames (swap/present).
 * Part of egl_riscos.c: it is compiled by being included from there, as
 * one unit with the other parts (so their helpers stay private to the
 * library), not on its own. MIT licence (see LICENSE).
 */

#include "../egl_internal.h"

/* ------------------------------------------------------------------ */
/* Screen and Wimp                                                     */


/* One VDU variable (OS_ReadVduVariables), or 0 if it can't be read. */
static int vdu_variable(int var)
{
    int vars[2] = { var, -1 }, val = 0;
    _kernel_swi_regs r;
    r.r[0] = (int) vars;
    r.r[1] = (int) &val;
    if (_kernel_swi(OS_ReadVduVariables, &r, &r) != NULL)
        return 0;
    return val;
}

static void read_screen(screen_info *s)
{
    /* VDU variables: 0 ModeFlags, 4/5 X/YEigFactor, 9 Log2BPP,
       11/12 X/YWindLimit, 148 ScreenStart, 6 LineLength. */
    static const int vars[] = { 0, 4, 5, 9, 11, 12, 148, 6, -1 };
    int vals[8];
    _kernel_swi_regs r;

    memset(vals, 0, sizeof vals);
    vals[1] = vals[2] = 1;
    r.r[0] = (int) vars;
    r.r[1] = (int) vals;
    _kernel_swi(OS_ReadVduVariables, &r, &r);
    s->flags = vals[0];
    s->xeig = vals[1];
    s->yeig = vals[2];
    s->log2bpp = vals[3];
    s->width = vals[4] + 1;
    s->height = vals[5] + 1;
    s->start = (void *) vals[6];
    s->line_length = vals[7];
    s->table_sprite = NULL;
}

/* Colour order of the screen, or -1 if it isn't 32bpp. */
static int screen_layout(const screen_info *s)
{
    if (s->log2bpp == 4)        /* only 5:6:5 in TBGR order is a layout of ours */
        return (s->flags & (MODEFLAG_565 | MODEFLAG_TRGB)) == MODEFLAG_565 ? LAYOUT_565 : -1;
    if (s->log2bpp != 5)
        return -1;
    return (s->flags & MODEFLAG_TRGB) ? LAYOUT_TRGB : LAYOUT_TBGR;
}

/* A pixel of a row in a layout (LAYOUT_*) as &AABBGGRR (5:6:5: opaque),
   and back */
static unsigned int pixel_get(const void *row, int x, int layout)
{
    unsigned int p;
    if (layout == LAYOUT_565) {
        unsigned int r, g, b;
        p = ((const unsigned short *) row)[x];
        r = p & 31; g = (p >> 5) & 63; b = p >> 11;
        return 0xFF000000u | (r << 3 | r >> 2) | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2) << 16;
    }
    p = ((const unsigned int *) row)[x];
    if (layout == LAYOUT_TRGB)
        p = (p & 0xFF00FF00u) | ((p >> 16) & 0xFF) | ((p & 0xFF) << 16);
    return p;
}

static void pixel_put(void *row, int x, int layout, unsigned int p)
{
    if (layout == LAYOUT_565)
        ((unsigned short *) row)[x] = (unsigned short) (((p >> 3) & 31) | ((p >> 10) & 63) << 5 |
                                                        ((p >> 19) & 31) << 11);
    else if (layout == LAYOUT_TRGB)
        ((unsigned int *) row)[x] = (p & 0xFF00FF00u) | ((p >> 16) & 0xFF) | ((p & 0xFF) << 16);
    else
        ((unsigned int *) row)[x] = p;
}

static int read_mode_variable(int mode, int var, int *value)
{
    _kernel_swi_regs r;
    int invalid = 0;
    r.r[0] = mode;
    r.r[1] = var;
    if (_kernel_swi_c(OS_ReadModeVariable, &r, &r, &invalid) != NULL || invalid)
        return 0;               /* C set: not a valid mode or variable */
    *value = r.r[2];
    return 1;
}

/* A sprite mode for a 32bpp sprite in the given colour order. TBGR is sprite
   type 6. TRGB uses the screen's own mode when that is 32bpp TRGB (what the
   SDL driver does), else a mode selector asking for TRGB. */
static int sprite_mode_for(int layout, const screen_info *s)
{
    static int trgb_selector[] = {
        1, 640, 480, 5, -1,     /* flags, x, y, log2bpp, frame rate */
        0, MODEFLAG_TRGB,       /* ModeFlags */
        3, -1,                  /* NColour: 16M */
        4, 1, 5, 1,             /* X/YEigFactor */
        -1
    };
    _kernel_swi_regs r;

    if (layout == LAYOUT_TBGR)
        return SPRITE_MODE_TYPE6_EIG(s->xeig, s->yeig);
    if (layout == LAYOUT_565)
        return SPRITE_MODE_TYPE10_EIG(s->xeig, s->yeig);
    if (screen_layout(s) == LAYOUT_TRGB) {
        r.r[0] = 1;             /* return current mode specifier */
        if (_kernel_swi(OS_ScreenMode, &r, &r) == NULL)
            return r.r[1];
    }
    trgb_selector[10] = s->xeig;
    trgb_selector[12] = s->yeig;
    return (int) trgb_selector;
}


/* The vsync counter (OS_Byte 176: counts down, 8 bits here), and how many
   vsyncs have passed since it read `then` (a wrap after 255 reads as few,
   so waits stay short). */
static int vsync_counter(void)
{
    return _kernel_osbyte(OSBYTE_VSYNC_COUNT, 0, 255) & 0xFF;
}

static int vsyncs_since(int then)
{
    return (then - vsync_counter()) & 0xFF;
}

/* Wait for n vsyncs (the start of the next frame, n times). */
static void wait_vsyncs(int n)
{
    while (n-- > 0)
        _kernel_osbyte(OSBYTE_WAIT_VSYNC, 0, 0);
}

/* (20.3.5-27) The same for a desktop window's swap, by watching the vsync
   counter from the program's own (user) mode rather than in OS_Byte 19.
   OS_Byte 19 keeps the program in the OS until the vsync, and UnixLib can
   switch threads only on the way back to user mode, so for up to a frame
   none of the program's other threads (a sound mixer) ran: with SDL's wait
   in Wimp_PollIdle before it, dhewm3's sound fell behind and then took the
   main thread's time (David Sharp). Here each read of the counter is a
   chance for UnixLib to run them. As precise: the counter changes at the
   vsync. */
static unsigned int monotonic_cs(void);

static void wait_vsyncs_threads(int n)
{
    while (n-- > 0) {
        int c = vsync_counter();
        unsigned int t0 = monotonic_cs();
        while (vsync_counter() == c)
            if (monotonic_cs() - t0 > 10)
                return;                 /* no vsyncs (a blanked screen?): don't hang */
    }
}

/*
 * When the next vsync will come, for eglSwapWouldWaitRISCOS on a full
 * screen surface plotted after the vsync (one buffer). The plot has to
 * start just after a vsync, so eglSwapBuffers waits for one; a program
 * with other work (decoding video) asks first and swaps only when that
 * wait will be short (SWAP_SOON_US), doing its work meanwhile.
 *
 * The time comes from HAL counter 0 (the centisecond timer, read to the
 * microsecond, as tests/hrtime.c does). Each time OS_Byte 19 returns, a
 * vsync has just happened: its time and the vsync counter then give the
 * phase, and the vsyncs counted over a run of swaps give the period.
 */
#define SWAP_SOON_US 3000

static int hal_state;                       /* 1 usable; else asked again each time */
static unsigned int hal_rate, hal_period;
static long long vs_time = -1;              /* us: when a vsync was last seen to happen */
static int vs_count;                        /* the vsync counter then */
static long long vs_first = -1;             /* start of the run measuring the period */
static int vs_run;                          /* vsyncs since vs_first */
static int vs_period;                       /* us, 0 not known yet */

static int hal_call(int entry, unsigned int *out)
{
    _kernel_swi_regs r;
    r.r[0] = 0;                             /* counter 0: the centisecond timer */
    r.r[8] = 0;                             /* OS_Hardware 0: call a HAL routine */
    r.r[9] = entry;
    if (_kernel_swi(OS_Hardware, &r, &r) != NULL)
        return 0;
    *out = (unsigned int) r.r[0];
    return 1;
}

static unsigned int monotonic_cs(void)
{
    _kernel_swi_regs r;
    _kernel_swi(OS_ReadMonotonicTime, &r, &r);
    return (unsigned int) r.r[0];
}

/* *Set EGL$Stats 1: every 5 seconds, a line on stderr of what window
   swaps did: how many, how many window updates and rectangles they gave
   (and Wimp redraws), how many frames the GPU's present showed or
   refused, and how many were plotted. For telling a program's frame count
   from what reached the screen (0 A.D., 20.3.5-26). */
static struct {
    unsigned calls, swaps, updates, rects, redraw_rects, gpu_shown, gpu_refused, plotted, last;
    int in_swap;
} est;

static int est_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *v = getenv("EGL$Stats");
        on = v && v[0] && v[0] != '0';
    }
    return on;
}

static void est_tick(void)
{
    unsigned now;
    if (!est_on())
        return;
    now = monotonic_cs();
    if (!est.last)
        est.last = now;
    if (now - est.last < 500)
        return;
    fprintf(stderr, "EGL$Stats: %u eglSwapBuffers calls, %u window swaps, %u window updates (%u rectangles; %u in redraws), "
            "%u shown by the GPU, %u refused, %u plotted, in %.1f s\n",
            est.calls, est.swaps, est.updates, est.rects, est.redraw_rects, est.gpu_shown, est.gpu_refused,
            est.plotted, (now - est.last) / 100.0);
    memset(&est, 0, sizeof est);
    est.last = now;
}

/* Microseconds (monotonic), or -1 if there's no HAL counter to read. */
static long long now_us(void)
{
    unsigned int cs1, cs2, cnt;
    if (hal_state != 1) {
        /* HAL_CounterRate 19, HAL_CounterPeriod 20: one reload a cs */
        if (hal_call(19, &hal_rate) && hal_call(20, &hal_period) && hal_rate >= 10000 &&
            hal_period + hal_rate / 10000 + 1 >= hal_rate / 100 &&
            hal_period <= hal_rate / 100 + hal_rate / 10000 + 1)
            hal_state = 1;
        else
            return -1;
    }
    do {
        cs1 = monotonic_cs();
        if (!hal_call(21, &cnt)) {          /* HAL_CounterRead: counts down */
            hal_state = 0;
            return -1;
        }
        cs2 = monotonic_cs();
    } while (cs1 != cs2);
    if (cnt > hal_period)
        cnt = hal_period;
    return (long long) cs1 * 10000 +
           (long long) (hal_period - cnt) * 1000000 / hal_rate;
}

/* Call just after OS_Byte 19 returned: a vsync has just happened. */
static void note_vsync(void)
{
    long long t = now_us();
    int c = vsync_counter();
    if (t < 0)
        return;
    if (vs_time >= 0) {
        int n = (vs_count - c) & 0xFF;
        long long dt = t - vs_time;
        if (n > 0 && dt > 0 && dt < 2000000 && dt / n >= 4000 && dt / n <= 50000 &&
            (!vs_period || (dt / n > vs_period - vs_period / 20 &&
                            dt / n < vs_period + vs_period / 20))) {
            if (vs_first < 0) {
                vs_first = vs_time;
                vs_run = 0;
            }
            vs_run += n;
            if (vs_run >= 3)
                vs_period = (int) ((t - vs_first) / vs_run);
        } else {
            /* a long gap, or a different refresh rate: measure again */
            vs_first = -1;
            if (n > 0 && dt > 0 && dt / n >= 4000 && dt / n <= 50000 && dt < 2000000)
                vs_period = 0;
        }
    }
    vs_time = t;
    vs_count = c;
}

/* Vsyncs a swap of a one-buffer full screen surface waits for: its swap
   interval counted from its last plot, and at least the next one (the
   plot is timed to it). */
static int plot_vsyncs_needed(const egl_surface *surf)
{
    int n = surf->swap_interval;
    if (surf->plot_vsync >= 0)
        n -= vsyncs_since(surf->plot_vsync);
    /* Drawn straight into screen memory, the frame is on show already:
       waiting only paces. A frame later than its swap interval doesn't
       wait for yet another vsync (that halved the frame rate of anything
       a little slower than the display, as with screen banks). */
    if (surf->direct)
        return n < 0 ? 0 : n;
    return n < 1 ? 1 : n;
}

/* How long, in us, eglSwapBuffers on that surface would wait now, or -1
   if that isn't known (no HAL counter, too few swaps yet, or the timing
   and the vsync counter disagree). */
static long long plot_wait_us(const egl_surface *surf)
{
    long long t = now_us(), since, next;
    int seen;
    if (t < 0 || vs_time < 0 || !vs_period)
        return -1;
    since = t - vs_time;
    seen = (vs_count - vsync_counter()) & 0xFF;
    if (since < 0 || since > 200LL * vs_period)
        return -1;
    if (seen > since / vs_period + 1 || seen + 1 < since / vs_period)
        return -1;
    next = vs_time + (long long) (seen + 1) * vs_period;
    next += (long long) (plot_vsyncs_needed(surf) - 1) * vs_period;
    return next > t ? next - t : 0;
}

static int get_window_state(int handle, window_state *ws)
{
    _kernel_swi_regs r;
    ws->handle = handle;
    r.r[1] = (int) ws;
    return _kernel_swi(Wimp_GetWindowState, &r, &r) == NULL;
}

/* EGL$WindowScale: 1 to 4 sets the window scale (see eglWindowScaleRISCOS)
   for every program that lets EGL choose; 0 if unset or anything else.
   Read with OS_ReadVarVal, not getenv (see ovl_user_setting). */
static int user_window_scale(void)
{
    char v[4];
    _kernel_swi_regs r;
    r.r[0] = (int) "EGL$WindowScale";
    r.r[1] = (int) v;
    r.r[2] = (int) sizeof v - 1;
    r.r[3] = 0;
    r.r[4] = 3;                                 /* expanded to a string */
    if (_kernel_swi(OS_ReadVarVal, &r, &r) != NULL || r.r[2] != 1)
        return 0;
    return v[0] >= '1' && v[0] <= '4' ? v[0] - '0' : 0;
}

/* EGL$SwapInterval: 0 to 4 replaces every swap interval programs set or
   leave (for finding out whether waiting for vsyncs is what holds a
   program's frame rate down); -1 if unset or anything else. */
static int user_swap_interval(void)
{
    char v[4];
    _kernel_swi_regs r;
    r.r[0] = (int) "EGL$SwapInterval";
    r.r[1] = (int) v;
    r.r[2] = (int) sizeof v - 1;
    r.r[3] = 0;
    r.r[4] = 3;                                 /* expanded to a string */
    if (_kernel_swi(OS_ReadVarVal, &r, &r) != NULL || r.r[2] != 1)
        return -1;
    return v[0] >= '0' && v[0] <= '0' + MAX_SWAP_INTERVAL ? v[0] - '0' : -1;
}

/* The window scale for a window showing w x h pixels (0: don't check that
   it fits): EGL$WindowScale if set; else 2 in a high resolution (EX0 EY0,
   "180 dpi") mode, so a window is the size it would be in a normal mode,
   unless that wouldn't fit on the screen (with room for a title bar); else
   1. The same choice as SDL's RISC OS driver makes for its windows. */
static int choose_window_scale(const screen_info *s, int w, int h)
{
    int scale = user_window_scale();
    if (scale)
        return scale;
    if (s->xeig >= 1 || s->yeig >= 1)
        return 1;
    if ((w > 0 && w * 2 > s->width) || (h > 0 && h * 2 > s->height - (80 >> s->yeig)))
        return 1;
    return 2;
}

/* The scale a window surface is shown at now: what the program asked for
   (EGL_WINDOW_SCALE_RISCOS), or for EGL_DONT_CARE the desktop's (followed
   when the mode changes). Not for full screen, DispmanX or render size
   surfaces. */
static int surface_scale(const egl_surface *surf, const screen_info *s)
{
    if (surf->kind != SURF_WINDOW || surf->handle == HANDLE_SCREEN || surf->dmx || surf->rw)
        return 1;
    if (surf->scale_want == EGL_DONT_CARE)
        return choose_window_scale(s, 0, 0);
    return surf->scale_want;
}

/* The size a window surface should have now. */
static int wanted_size(const egl_surface *surf, const screen_info *s, int *w, int *h)
{
    window_state ws;

    if (surf->rw && !surf->fixed && !surf->dmx) {
        *w = surf->rw;              /* a render size, scaled when shown */
        *h = surf->rh;
    } else if (surf->handle == HANDLE_SCREEN) {
        *w = s->width;
        *h = s->height;
    } else if (surf->fixed || surf->dmx) {
        *w = surf->w;
        *h = surf->h;
    } else {
        if (!get_window_state(surf->handle, &ws))
            return 0;
        *w = ((ws.x1 - ws.x0) >> s->xeig) / surf->scale;
        *h = ((ws.y1 - ws.y0) >> s->yeig) / surf->scale;
    }
    if (*w < 1) *w = 1;
    if (*h < 1) *h = 1;
    return 1;
}


/* In a Wimp_RedrawWindow / Wimp_UpdateWindow loop: the rectangle to draw
   now (words 7 to 10 of the block), and the next one (0 at the end). */
static os_rect redraw_clip(const int *block)
{
    os_rect c;
    c.x0 = block[7]; c.y0 = block[8]; c.x1 = block[9]; c.y1 = block[10];
    return c;
}

static int next_redraw_rect(int *block)
{
    _kernel_swi_regs r;
    r.r[1] = (int) block;
    if (_kernel_swi(Wimp_GetRectangle, &r, &r) != NULL)
        return 0;
    return r.r[0];
}

/* Is this a live window surface in the Wimp window `handle`? */
static int window_surface_in(const egl_surface *surf, int handle)
{
    return surf->kind == SURF_WINDOW && surf->handle == handle && !surf->destroy_pending;
}

#define MAX_PIECES 128

static int r3dw_pres_hold;      /* plot_loop leaves its rectangles for present_window's one present */

/* Set the graphics window (VDU 24 takes inclusive coordinates). */
static void set_graphics_window(const os_rect *c)
{
    int v[4], i;
    v[0] = c->x0; v[1] = c->y0; v[2] = c->x1 - 1; v[3] = c->y1 - 1;
    _kernel_oswrch(24);
    for (i = 0; i < 4; i++) {
        _kernel_oswrch(v[i] & 0xFF);
        _kernel_oswrch((v[i] >> 8) & 0xFF);
    }
}

/* A surface with a render size (EGL_RENDER_WIDTH/HEIGHT_RISCOS): shown
   scaled to fill its window's visible area, or the screen; or a window
   surface with a window scale above 1 (EGL_WINDOW_SCALE_RISCOS): a
   visible-area one likewise fills the visible area, a work area one is
   shown that many times its size. */
static int is_scaled(const egl_surface *surf)
{
    return (surf->rw && !surf->fixed && !surf->dmx) || surf->scale > 1 ||
           (surf->fixed && surf->show_w && (surf->show_w != surf->w || surf->show_h != surf->h));
}

/* A work area surface's size on the screen, in pixels: its work area size
   for one with a render size, else its own size times its window scale */
static int fixed_shown_w(const egl_surface *surf)
{
    return surf->show_w ? surf->show_w : surf->w * surf->scale;
}

static int fixed_shown_h(const egl_surface *surf)
{
    return surf->show_h ? surf->show_h : surf->h * surf->scale;
}

/* The size, in screen pixels, a surface is shown at: its own size, or for
   a scaled one the window's or screen's (a work area one: times its
   window scale). */
static void shown_size(const egl_surface *surf, const window_state *ws, const screen_info *s,
                       int *w, int *h)
{
    if (!is_scaled(surf) || surf->fixed) {
        *w = surf->fixed ? fixed_shown_w(surf) : surf->w * surf->scale;
        *h = surf->fixed ? fixed_shown_h(surf) : surf->h * surf->scale;
        return;
    }
    if (surf->handle == HANDLE_SCREEN) {
        *w = s->width;
        *h = s->height;
    } else {
        *w = (ws->x1 - ws->x0) >> s->xeig;
        *h = (ws->y1 - ws->y0) >> s->yeig;
    }
    if (*w < 1) *w = 1;
    if (*h < 1) *h = 1;
}

/* The work area a visible-area surface covers, as box[0..3] = x0, y0,
   x1, y1 (OS units): from the top left of the visible area, the size it's
   shown at. */
static void shown_area(const egl_surface *surf, const window_state *ws, const screen_info *s,
                       int box[4])
{
    int dw, dh;
    shown_size(surf, ws, s, &dw, &dh);
    box[0] = ws->scroll_x;
    box[1] = ws->scroll_y - (dh << s->yeig);
    box[2] = ws->scroll_x + (dw << s->xeig);
    box[3] = ws->scroll_y;
}

/* A screen of 256 colours or fewer (20.3.5-40):
   a true colour sprite needs a translation table there. Without one
   OS_SpriteOp 52 draws nothing, and gives no error. The table from the
   surface's sprite to the screen's mode and palette, for R7: 0 if none is
   needed (or, said once, if it can't be had). ColourTrans keeps the big part,
   and what it writes is three words. */
#ifndef ColourTrans_SelectTable
#define ColourTrans_SelectTable 0x40740
#endif

static const char *table_refused;       /* why there was no table */

/* (after a redraw loop, not in it: text would land on the desktop) */
static void say_table_refused(void)
{
    static int told;
    if (!table_refused || told)
        return;
    told = 1;
    fprintf(stderr, "EGL: no colour table for this screen mode, so nothing is drawn (%s)\n", table_refused);
}

static int translation_table(const egl_surface *surf, const screen_info *scr)
{
    screen_info *s = (screen_info *) scr;       /* (only the table is changed) */
    _kernel_oserror *e;
    _kernel_swi_regs r;
    if (s->log2bpp > 3)
        return 0;
    if (s->table_sprite == surf->sprite)
        return (int) s->table;
    r.r[0] = (int) surf->area;
    r.r[1] = (int) surf->sprite;
    r.r[2] = -1;                                /* the current mode */
    r.r[3] = -1;                                /* and palette */
    r.r[4] = 0;                                 /* how big? */
    r.r[5] = 1;                                 /* R1 points to the sprite */
    e = _kernel_swi(ColourTrans_SelectTable, &r, &r);
    if (!e && r.r[4] > 0 && r.r[4] <= (int) sizeof s->table) {
        r.r[4] = (int) s->table;
        e = _kernel_swi(ColourTrans_SelectTable, &r, &r);
        if (!e) {
            s->table_sprite = surf->sprite;
            return (int) s->table;
        }
    }
    table_refused = e ? e->errmess : "too big";
    return 0;
}

/* Plot a window surface's sprite for one rectangle of a Wimp redraw or
   update loop (block = the Wimp_RedrawWindow/UpdateWindow block). */
static void plot_rectangle(const egl_surface *surf, const int *block, const screen_info *s,
                           const os_rect *clip)
{
    _kernel_swi_regs r;
    int x, top;
    os_rect vis;

    if (!surf->sprite)
        return;
    if (is_scaled(surf)) {
        /* stretched over the visible area (or the screen); the plain plot
           below when that happens to be the render size */
        riscos_dmx_placement pl;
        int base_x, top_os;
        memset(&pl, 0, sizeof pl);
        pl.visible = 1;
        if (surf->handle == HANDLE_SCREEN) {
            base_x = 0;
            top_os = s->height << s->yeig;
            pl.w = s->width;
            pl.h = s->height;
        } else if (surf->fixed) {
            base_x = block[1] - block[5] + surf->wa_x;  /* work area origin + offset */
            top_os = block[4] - block[6] + surf->wa_y;
            pl.w = fixed_shown_w(surf);
            pl.h = fixed_shown_h(surf);
        } else {
            base_x = block[1];
            top_os = block[4];
            pl.w = (block[3] - block[1]) >> s->xeig;
            pl.h = (block[4] - block[2]) >> s->yeig;
        }
        if (pl.w != surf->w || pl.h != surf->h) {
            dmx_plot(surf, s, &pl, base_x, top_os, *clip);
            set_graphics_window(clip);
            return;
        }
    }
    if (surf->handle == HANDLE_SCREEN) {
        x = 0;
        top = s->height << s->yeig;                 /* top of the screen */
    } else if (surf->fixed) {
        x = block[1] - block[5] + surf->wa_x;       /* work area origin + offset */
        top = block[4] - block[6] + surf->wa_y;
    } else {
        x = block[1];                               /* visible area top left */
        top = block[4];
    }
    if (surf->sprite_h > surf->h) {
        /* padded sprite: show only the surface's own rows */
        vis.x0 = x > clip->x0 ? x : clip->x0;
        vis.x1 = x + (surf->w << s->xeig) < clip->x1 ? x + (surf->w << s->xeig) : clip->x1;
        vis.y1 = top < clip->y1 ? top : clip->y1;
        vis.y0 = top - (surf->h << s->yeig) > clip->y0 ? top - (surf->h << s->yeig) : clip->y0;
        if (vis.x0 >= vis.x1 || vis.y0 >= vis.y1)
            return;
        set_graphics_window(&vis);
    }
    r.r[0] = SPRITEOP_PUT_USER;  /* pixel for pixel */
    r.r[1] = (int) surf->area;
    r.r[2] = (int) surf->sprite;
    r.r[3] = x;
    r.r[4] = top - (surf->sprite_h << s->yeig);
    r.r[5] = 0;
    if (surf->cfg->layout == LAYOUT_565 ? screen_layout(s) != LAYOUT_565 : s->log2bpp != 5) {
        /* the sprite's pixels aren't the screen's (a 32 bpp sprite in a
           64K colour desktop, say): PutSpriteUserCoords would copy them as
           they are, two to a screen pixel (David Sharp, 23 Nov 2026), so
           PutSpriteScaled at 1:1, whose SpriteExtend converts true colour
           with no table. A 5:6:5 sprite in a 5:6:5 desktop is copied. */
        static const int one[4] = { 1, 1, 1, 1 };
        r.r[0] = SPRITEOP_PUT_SCALED;
        r.r[6] = (int) one;
        r.r[7] = translation_table(surf, s);
    }
    _kernel_swi(OS_SpriteOp, &r, &r);
    if (surf->sprite_h > surf->h)
        set_graphics_window(clip);
}

/* Where a work area surface sits on screen during a redraw/update loop. */
static os_rect fixed_rect(const egl_surface *surf, const int *block, const screen_info *s)
{
    os_rect r;
    r.x0 = block[1] - block[5] + surf->wa_x;
    r.y1 = block[4] - block[6] + surf->wa_y;
    r.x1 = r.x0 + (fixed_shown_w(surf) << s->xeig);
    r.y0 = r.y1 - (fixed_shown_h(surf) << s->yeig);
    return r;
}

/* Remove hole from the list of rectangles (each splits into up to 4).
   (20.3.5-33) Where there might be no room for the parts, the rectangle is
   kept whole: the hole's surface is plotted over it after. Parts were
   dropped, and left undrawn. */
static int subtract_rect(os_rect *pieces, int n, const os_rect *hole)
{
    os_rect out[MAX_PIECES];
    int i, m = 0;
    for (i = 0; i < n; i++) {
        os_rect a = pieces[i];
        if (m + 4 + (n - i - 1) > MAX_PIECES || hole->x0 >= a.x1 || hole->x1 <= a.x0 || hole->y0 >= a.y1 || hole->y1 <= a.y0) {
            out[m++] = a;
            continue;
        }
        if (hole->y1 < a.y1) {            /* band above */
            out[m].x0 = a.x0; out[m].x1 = a.x1; out[m].y0 = hole->y1; out[m].y1 = a.y1; m++;
        }
        if (hole->y0 > a.y0) {            /* band below */
            out[m].x0 = a.x0; out[m].x1 = a.x1; out[m].y0 = a.y0; out[m].y1 = hole->y0; m++;
        }
        {
            int y0 = hole->y0 > a.y0 ? hole->y0 : a.y0;
            int y1 = hole->y1 < a.y1 ? hole->y1 : a.y1;
            if (hole->x0 > a.x0) {        /* left of it */
                out[m].x0 = a.x0; out[m].x1 = hole->x0; out[m].y0 = y0; out[m].y1 = y1; m++;
            }
            if (hole->x1 < a.x1) {        /* right of it */
                out[m].x0 = hole->x1; out[m].x1 = a.x1; out[m].y0 = y0; out[m].y1 = y1; m++;
            }
        }
    }
    memcpy(pieces, out, m * sizeof out[0]);
    return m;
}

static void plot_loop(egl_display *d, int handle, egl_surface *only, int *block, int more)
{
    screen_info s;
    egl_surface *surf, *f;
    os_rect clip, pieces[MAX_PIECES], hole;
    int n, i, above;

    /* Visible area surfaces first, but never over the work area surfaces
       (plotting them twice would flash the wrong image there while the
       screen is being scanned out); then the work area surfaces. Showing a
       visible area surface (only != NULL) replots the work area ones too. */
    read_screen(&s);
    while (more) {
        if (est.in_swap) est.rects++; else est.redraw_rects++;
        clip = redraw_clip(block);
        for (surf = d->surfaces; surf; surf = surf->next) {
            if (!window_surface_in(surf, handle) || surf->fixed || (only && only != surf))
                continue;
            if (surf->ovl_shown) {
                ovl_redraw_rectangle(surf, block);  /* the overlay shows it */
                continue;
            }
            if (surf->r3d_ovl == R3O_ON) {
                r3dw_paint_key(surf, block);        /* RISC3D's plane shows it */
                continue;
            }
            pieces[0] = clip;
            n = 1;
            for (f = d->surfaces; f; f = f->next) {
                if (window_surface_in(f, handle) && f->fixed && f->sprite) {
                    hole = fixed_rect(f, block, &s);
                    n = subtract_rect(pieces, n, &hole);
                }
            }
            if (surf->r3d_pres || surf->yuv_gpu) {
                /* the GPU copies it into the screen, after the loop
                   (parts/risc3d.c); or (20.3.5-32) presents its YUV
                   picture there */
                for (i = 0; i < n; i++)
                    r3dw_collect(surf, block, &s, &pieces[i]);
            } else if (n == 1 && pieces[0].x0 == clip.x0 && pieces[0].x1 == clip.x1 &&
                pieces[0].y0 == clip.y0 && pieces[0].y1 == clip.y1) {
                est.plotted++;
                plot_rectangle(surf, block, &s, &clip);
            } else {
                for (i = 0; i < n; i++) {
                    set_graphics_window(&pieces[i]);
                    plot_rectangle(surf, block, &s, &pieces[i]);
                }
                set_graphics_window(&clip);
            }
        }
        /* Work area surfaces in stacking order. Showing one replots those
           above it too (a subwindow's own subwindows, say). */
        above = (only == NULL || !only->fixed);
        for (surf = d->surfaces; surf; surf = surf->next) {
            if (surf == only)
                above = 1;
            if (!window_surface_in(surf, handle) || !surf->fixed)
                continue;
            if (above && (surf->r3d_pres || surf->yuv_gpu)) {
                /* alone in its window (parts/risc3d.c): the GPU copies the
                   part of the loop's rectangle it covers, after the loop */
                hole = fixed_rect(surf, block, &s);
                if (hole.x0 < clip.x0) hole.x0 = clip.x0;
                if (hole.y0 < clip.y0) hole.y0 = clip.y0;
                if (hole.x1 > clip.x1) hole.x1 = clip.x1;
                if (hole.y1 > clip.y1) hole.y1 = clip.y1;
                r3dw_collect(surf, block, &s, &hole);
            } else if (above)
                plot_rectangle(surf, block, &s, &clip);
        }
        more = next_redraw_rect(block);
    }
    if (!r3dw_pres_hold)
        r3dw_present_collected(d);      /* before the Wimp can draw anything else there */
    say_table_refused();
}

/* ---- damage: what a frame changed ---- */

static int px_rect_empty(const px_rect *r)
{
    return r->x0 >= r->x1 || r->y0 >= r->y1;
}

/* *acc grows to cover r as well */
static void px_rect_union(px_rect *acc, const px_rect *r)
{
    if (px_rect_empty(r))
        return;
    if (px_rect_empty(acc)) {
        *acc = *r;
        return;
    }
    if (r->x0 < acc->x0) acc->x0 = r->x0;
    if (r->y0 < acc->y0) acc->y0 = r->y0;
    if (r->x1 > acc->x1) acc->x1 = r->x1;
    if (r->y1 > acc->y1) acc->y1 = r->y1;
}

static int px_rect_touch(const px_rect *a, const px_rect *b)   /* overlap or share an edge */
{
    return a->x0 <= b->x1 && b->x0 <= a->x1 && a->y0 <= b->y1 && b->y0 <= a->y1;
}

static long long px_rect_area(const px_rect *r)
{
    return (long long) (r->x1 - r->x0) * (r->y1 - r->y0);
}

/* Add r to the list: merged with a rectangle it touches (and then with any
   that one now touches), else kept apart; when the list is full, merged
   into the one that grows least. */
static void px_rect_list_add(px_rect_list *l, const px_rect *r)
{
    int i, j, best = 0;
    long long best_growth = -1;

    if (px_rect_empty(r))
        return;
    for (i = 0; i < l->n && !px_rect_touch(&l->r[i], r); i++)
        ;
    if (i == l->n && l->n < PX_RECT_LIST_MAX) {
        l->r[l->n++] = *r;
        return;
    }
    if (i == l->n) {                    /* full: the cheapest merge */
        for (j = 0; j < l->n; j++) {
            px_rect u = l->r[j];
            long long growth;
            px_rect_union(&u, r);
            growth = px_rect_area(&u) - px_rect_area(&l->r[j]);
            if (best_growth < 0 || growth < best_growth) {
                best_growth = growth;
                best = j;
            }
        }
        i = best;
    }
    px_rect_union(&l->r[i], r);
    /* the grown rectangle may now touch others: take them in */
    for (j = 0; j < l->n; j++) {
        if (j != i && px_rect_touch(&l->r[i], &l->r[j])) {
            px_rect_union(&l->r[i], &l->r[j]);
            l->r[j] = l->r[--l->n];
            if (i == l->n)
                i = j;                  /* it was moved into j's place */
            j = -1;                     /* look again from the start */
        }
    }
}

static int clamp_int(long long v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : (int) v;
}

static long long div_floor(long long a, long long b)   /* b > 0 */
{
    long long q = a / b;
    return (a % b != 0 && a < 0) ? q - 1 : q;
}

static long long div_ceil(long long a, long long b)    /* b > 0 */
{
    return -div_floor(-a, b);
}

/* Clip damage rectangles (x, y, w, h in pixels from the bottom left, as
   eglSwapBuffersWithDamageKHR gives them) to the surface and turn them into
   OS unit offsets from its top left: out[i] = x0, y0, x1, y1 with y going up
   (so y values are <= 0). More than MAX_DAMAGE become their bounding box.
   Returns the number of rectangles, or -1 for "the whole surface". */
static int damage_rects(const egl_surface *surf, const EGLint *rects, int n,
                        const screen_info *s, os_rect *out)
{
    int i, m = 0, over = 0;
    os_rect box = { 0, 0, 0, 0 };

    if (!rects || n <= 0)
        return -1;
    for (i = 0; i < n; i++) {
        long long x0 = rects[i * 4], y0 = rects[i * 4 + 1];
        long long x1 = x0 + rects[i * 4 + 2], y1 = y0 + rects[i * 4 + 3];   /* (sizes as big as INT_MAX) */
        os_rect r;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > surf->w) x1 = surf->w;
        if (y1 > surf->h) y1 = surf->h;
        if (x0 >= x1 || y0 >= y1)
            continue;
        r.x0 = (int) x0 << s->xeig;
        r.x1 = (int) x1 << s->xeig;
        r.y0 = ((int) y0 - surf->h) << s->yeig;
        r.y1 = ((int) y1 - surf->h) << s->yeig;
        if (m == 0 && !over) {
            box = r;
        } else {
            if (r.x0 < box.x0) box.x0 = r.x0;
            if (r.y0 < box.y0) box.y0 = r.y0;
            if (r.x1 > box.x1) box.x1 = r.x1;
            if (r.y1 > box.y1) box.y1 = r.y1;
        }
        if (m < MAX_DAMAGE)
            out[m++] = r;
        else
            over = 1;
    }
    if (over) {
        out[0] = box;
        return 1;
    }
    return m;
}

/* damage_rects()'s rectangles in surface pixels from the top left */
static void damage_pixels(const screen_info *s, const os_rect *dmg, int nd, px_rect *out)
{
    int i;
    for (i = 0; i < nd; i++) {
        out[i].x0 = dmg[i].x0 >> s->xeig;
        out[i].x1 = dmg[i].x1 >> s->xeig;
        out[i].y0 = -(dmg[i].y1 >> s->yeig);    /* y up from the top -> rows down */
        out[i].y1 = -(dmg[i].y0 >> s->yeig);
    }
}

/* Does a stretched surface plot only its damage? A render size stretched
   over the window or screen does (stretch_damage); a work area surface's
   window scale plots all of it. */
static int stretches_damage(const egl_surface *surf)
{
    return surf->rw && !surf->fixed && !surf->dmx;
}

/* damage_rects()'s rectangles of a surface stretched to dw x dh screen
   pixels, moved to where they land on the screen. Rounded out by a pixel
   each side, which covers the nearest-neighbour stretch's rounding both
   ways (OS_SpriteOp 52 picks each screen pixel's source pixel). The
   offsets are whole pixels, so the shifts are exact. */
static void stretch_damage(const egl_surface *surf, const screen_info *s, int dw, int dh,
                           os_rect *dmg, int nd)
{
    int i;
    for (i = 0; i < nd; i++) {
        long long x0 = dmg[i].x0 >> s->xeig, x1 = dmg[i].x1 >> s->xeig;
        long long y0 = dmg[i].y0 >> s->yeig, y1 = dmg[i].y1 >> s->yeig;   /* <= 0 */
        dmg[i].x0 = clamp_int(div_floor(x0 * dw, surf->w) - 1, 0, dw) << s->xeig;
        dmg[i].x1 = clamp_int(div_ceil(x1 * dw, surf->w) + 1, 0, dw) << s->xeig;
        dmg[i].y0 = clamp_int(div_floor(y0 * dh, surf->h) - 1, -dh, 0) << s->yeig;
        dmg[i].y1 = clamp_int(div_ceil(y1 * dh, surf->h) + 1, -dh, 0) << s->yeig;
    }
}

/* DispmanX compatibility: plot the surface (its source rectangle) scaled to
   the element's destination rectangle. base_x/top: where the element's
   coordinate space starts (its top left, OS units on screen: the screen's
   top left, or a window's work area origin); clip: the part of the screen
   that may be drawn (OS units, x1/y1 exclusive). */
static void dmx_plot(const egl_surface *surf, const screen_info *s,
                     const riscos_dmx_placement *pl, int base_x, int top_os,
                     os_rect clip)
{
    _kernel_swi_regs r;
    int factors[4], sw, sh, sxe, sye;
    long long top, y;
    os_rect e;

    sw = pl->src_w > 0 ? pl->src_w : surf->w;
    sh = pl->src_h > 0 ? pl->src_h : surf->h;
    sxe = s->xeig;                      /* the sprite is at the screen's resolution */
    sye = s->yeig;
    factors[0] = pl->w << s->xeig;      /* x: multiply, then divide */
    factors[1] = pl->h << s->yeig;
    factors[2] = sw << sxe;
    factors[3] = sh << sye;

    e.x0 = base_x + (pl->x << s->xeig);
    e.x1 = base_x + ((pl->x + pl->w) << s->xeig);
    e.y1 = top_os - (pl->y << s->yeig);
    e.y0 = top_os - ((pl->y + pl->h) << s->yeig);
    if (clip.x0 < e.x0) clip.x0 = e.x0;
    if (clip.y0 < e.y0) clip.y0 = e.y0;
    if (clip.x1 > e.x1) clip.x1 = e.x1;
    if (clip.y1 > e.y1) clip.y1 = e.y1;
    if (clip.x0 >= clip.x1 || clip.y0 >= clip.y1)
        return;

    /* The source rectangle's top left lands on the destination's top left;
       the sprite's padding rows (see MIN_SPRITE_BYTES) fall outside. */
    top = (long long) e.y1 + ((long long) (pl->src_y << sye) * factors[1]) / factors[3];
    /* whole screen pixels, so the top row lands on the destination's top */
    y = top - (((((long long) (surf->sprite_h << sye) * factors[1]) / factors[3])
                >> s->yeig) << s->yeig);
    set_graphics_window(&clip);
    r.r[0] = SPRITEOP_PUT_SCALED;
    r.r[1] = (int) surf->area;
    r.r[2] = (int) surf->sprite;
    r.r[3] = (int) (e.x0 - ((long long) (pl->src_x << sxe) * factors[0]) / factors[2]);
    r.r[4] = (int) y;
    r.r[5] = 0;
    r.r[6] = (int) factors;
    r.r[7] = translation_table(surf, s);
    _kernel_swi(OS_SpriteOp, &r, &r);
}

/* Plot a DispmanX surface shown in a window over each rectangle of a
   Wimp_RedrawWindow / Wimp_UpdateWindow loop. */
static void dmx_window_loop(const egl_surface *surf, const screen_info *s,
                            const riscos_dmx_placement *pl, int *block, int more)
{
    while (more) {
        os_rect clip = redraw_clip(block);
        dmx_plot(surf, s, pl, block[1] - block[5], block[4] - block[6], clip);
        set_graphics_window(&clip);
        more = next_redraw_rect(block);
    }
}

/* DispmanX compatibility: show a frame of an element. Full screen: after
   the vsync wait, plot it on the screen. Window mode (libbcm_host shows its
   display in a desktop window): update the window with no vsync wait (it
   would stop the desktop); swap() then lets libbcm_host poll the Wimp. */
static void present_dmx(egl_surface *surf, const screen_info *s)
{
    riscos_dmx_placement pl;

    memset(&pl, 0, sizeof pl);
    if (!__riscos_dispmanx_placement || !__riscos_dispmanx_placement(surf->dmx, &pl))
        return;                         /* element gone */
    if (pl.window) {
        if (pl.visible && surf->sprite && pl.w > 0 && pl.h > 0) {
            _kernel_swi_regs r;
            int block[11];
            block[0] = pl.window;
            block[1] = pl.x << s->xeig;
            block[2] = -((pl.y + pl.h) << s->yeig);
            block[3] = (pl.x + pl.w) << s->xeig;
            block[4] = -(pl.y << s->yeig);
            r.r[1] = (int) block;
            if (_kernel_swi(Wimp_UpdateWindow, &r, &r) == NULL)
                dmx_window_loop(surf, s, &pl, block, r.r[0]);
        }
        return;
    }
    wait_vsyncs(surf->swap_interval);
    if (!pl.visible || !surf->sprite || pl.w <= 0 || pl.h <= 0)
        return;
    {
        os_rect all;
        all.x0 = 0; all.y0 = 0;
        all.x1 = s->width << s->xeig; all.y1 = s->height << s->yeig;
        dmx_plot(surf, s, &pl, 0, all.y1, all);
        set_graphics_window(&all);
    }
}

/* Present a full screen surface: switch screen banks, or wait for the
   vsync and plot the frame (all of it, or the nd damaged rectangles;
   nd < 0 = all). */
static void present_fullscreen(egl_surface *surf, const screen_info *s, os_rect *dmg, int nd)
{
    os_rect all;
    int top = s->height << s->yeig, i;

    if (surf->banks) {
        /* Wait only until swap_interval vsyncs have passed since the last
           switch: at most one switch per vsync (so no tearing with three
           banks), without blocking for the next vsync when one has
           already gone by (that cost a 60 fps video player most of a
           frame). */
        while (surf->bank_vsync >= 0 && vsyncs_since(surf->bank_vsync) < surf->swap_interval)
            wait_vsyncs(1);
        /* Show the finished bank, then draw into the oldest one. With
           three banks that one isn't on screen even if the display only
           switches at the next vsync. */
        _kernel_osbyte(OSBYTE_DISPLAY_BANK, surf->draw_bank, 0);
        surf->bank_vsync = vsync_counter();
        surf->draw_bank = surf->draw_bank % surf->banks + 1;
        surf->pixels = surf->bank_addr[surf->draw_bank];
        return;
    }
    /* one buffer: the wait times the plot to just after a vsync (the
       swap interval counts from the last plot) */
    if (surf->swap_interval > 0) {
        int n = plot_vsyncs_needed(surf);
        if (n > 0) {
            wait_vsyncs(n);
            note_vsync();
        }
        surf->plot_vsync = vsync_counter();
    }
    if (surf->direct || !surf->sprite)
        return;
    all.x0 = 0; all.y0 = 0;
    all.x1 = s->width << s->xeig; all.y1 = top;
    if (nd > 0 && is_scaled(surf))
        stretch_damage(surf, s, s->width, s->height, dmg, nd);
    if (nd < 0) {
        plot_rectangle(surf, NULL, s, &all);
        return;
    }
    for (i = 0; i < nd; i++) {
        os_rect c;
        c.x0 = dmg[i].x0; c.x1 = dmg[i].x1;
        c.y0 = top + dmg[i].y0; c.y1 = top + dmg[i].y1;
        set_graphics_window(&c);
        plot_rectangle(surf, NULL, s, &c);
    }
    set_graphics_window(&all);
    say_table_refused();
}

/* Present a window surface: through its hardware overlay if it has one
   showing, else update the part of the work area it covers (or each of
   the nd damaged parts; nd < 0 = all) and plot it there. */
static void present_window(egl_display *d, egl_surface *surf, const screen_info *s,
                           os_rect *dmg, int nd)
{
    _kernel_swi_regs r;
    int block[11];
    int i, left, top, dw = surf->w, dh = surf->h;

    /* A visible-area surface shown through a hardware overlay: the frame
       is copied into it instead of being plotted (parts/overlay.c). If the
       overlay was showing and now isn't, plot the whole surface. */
    if (!surf->fixed) {
        int was_shown = surf->ovl_shown;
        if (ovl_update(d, surf, s, 1))
            return;
        if (was_shown)
            nd = -1;
    }

    if (surf->fixed) {
        left = surf->wa_x;
        top = surf->wa_y;
        dw = fixed_shown_w(surf);
        dh = fixed_shown_h(surf);
    } else {
        window_state ws;
        if (!get_window_state(surf->handle, &ws))
            return;
        left = ws.scroll_x;
        top = ws.scroll_y;
        shown_size(surf, &ws, s, &dw, &dh);
        if (nd > 0 && is_scaled(surf))
            stretch_damage(surf, s, dw, dh, dmg, nd);
    }
    /* (20.3.5-33) several damaged parts: one GPU present for them all, not
       one each (a whole frame's copy and a wait each on the i.MX6). Nothing
       else can draw in between: the Wimp isn't polled. */
    r3dw_pres_hold = nd > 1;
    for (i = 0; i < (nd < 0 ? 1 : nd); i++) {
        block[0] = surf->handle;
        if (nd < 0) {
            block[1] = left;
            block[2] = top - (dh << s->yeig);
            block[3] = left + (dw << s->xeig);
            block[4] = top;
        } else {
            block[1] = left + dmg[i].x0;
            block[2] = top + dmg[i].y0;
            block[3] = left + dmg[i].x1;
            block[4] = top + dmg[i].y1;
        }
        r.r[1] = (int) block;
        if (_kernel_swi(Wimp_UpdateWindow, &r, &r) != NULL)
            break;
        est.updates++;
        plot_loop(d, surf->handle, surf, block, r.r[0]);
    }
    if (r3dw_pres_hold) {
        r3dw_pres_hold = 0;
        r3dw_present_collected(d);
    }
}

/* Show a finished frame of a window surface: all of it, or only the damaged
   rectangles (rects/n as for eglSwapBuffersWithDamageKHR; NULL = all).
   A surface stretched to a render size plots only where the damage lands
   on the screen; the overlay's buffers are told what changed. */
static void present(egl_display *d, egl_surface *surf, const screen_info *s,
                    const EGLint *rects, int n)
{
    os_rect dmg[MAX_DAMAGE];
    int nd;

    if (surf->dmx) {
        present_dmx(surf, s);           /* always the whole surface */
        return;
    }
    nd = damage_rects(surf, rects, n, s, dmg);
    if (nd == 0 && !surf->banks)
        return;                         /* all rectangles empty: nothing changed */
    if (nd < 0) {
        ovl_note_damage(surf, NULL, 0);
    } else {
        px_rect changed[MAX_DAMAGE];
        damage_pixels(s, dmg, nd, changed);
        ovl_note_damage(surf, changed, nd);
    }
    if (is_scaled(surf) && !stretches_damage(surf))
        nd = -1;                        /* a window scale: always all of it */
    if (surf->handle == HANDLE_SCREEN)
        present_fullscreen(surf, s, dmg, nd);
    else
        present_window(d, surf, s, dmg, nd);
}
