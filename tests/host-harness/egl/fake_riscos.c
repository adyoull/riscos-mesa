/*
 * fake_riscos.c - just enough RISC OS for egl_riscos.c on a Linux host:
 * a 32bpp screen in memory, a few Wimp windows (one redraw rectangle each:
 * the visible area), OS_SpriteOp create/plot, mode and VDU variables.
 * Pointers go through 32-bit registers as on RISC OS, so everything that
 * reaches a SWI must live below 2 GB (the harness builds -no-pie, keeps
 * malloc on brk and runs its tests on a low stack). SWIs are serialised
 * by a lock, so threaded tests (dEQP's multithread groups) are safe.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <pthread.h>
#include <kernel.h>
#include <swis.h>
#include "fake_riscos.h"

fake_screen_t fake_screen;
fake_window_t fake_windows[FAKE_MAX_WINDOWS];
int fake_vsyncs, fake_update_calls, fake_redraw_calls, fake_plots;
int fake_plots_16;
int fake_no_table;                         /* ColourTrans_SelectTable fails */
int fake_blank_plots;                      /* plots of 5:6:5 sprites */
long long fake_time_us = -1;
int fake_vsync_us = 16667;

void fake_advance_us(long long us)
{
    long long before = fake_time_us / fake_vsync_us;
    fake_time_us += us;
    fake_vsyncs += (int) (fake_time_us / fake_vsync_us - before);
}
int fake_sprite_creates;
int fake_force_redraws, fake_force_rect[5], fake_scaled_plots;
int fake_wimp_nulls, fake_wimp_script[FAKE_SCRIPT_MAX][4], fake_wimp_script_len;
int fake_pointer[3], fake_wheel, fake_menus_opened, fake_pointer_shape = 1;
int fake_mouse_box[4] = { 0, 0, 0x7fff, 0x7fff };     /* OS_Word 21,1: left, bottom, right, top */
const int *fake_menu;
unsigned char fake_keys_down[128];
int fake_log_menus;
static int wimp_null_due, fake_wimp_title_window;
int fake_wimp_polls, fake_wimp_keys_passed, fake_wimp_tasks;
void (*fake_wimp_hook)(int reason);
int (*fake_swi_hook)(int no, _kernel_swi_regs *r, _kernel_oserror **e);
int fake_window_behind = -1;
const char *fake_wimp_title;
int fake_wimp_desktop;
static int wimp_next_handle = 0x7000, wimp_last_window, wimp_stage, wimp_step;
static int wimp_created[64], wimp_num_created;     /* windows in creation order */

static _kernel_oserror err = { 1, "fake error" };
static int clip[4];                  /* graphics window, OS units x0,y0,x1,y1 (excl.) */
unsigned int fake_gcol;              /* ColourTrans_SetGCOL's colour, &BBGGRR */
int fake_gcols, fake_fills;          /* ColourTrans_SetGCOL calls, OS_Plot rectangle fills */

/* A 32bpp mode selector like OS_ScreenMode 1 would return. */
static int screen_selector[16];

#define ColourTrans_SelectTable 0x40740

static _kernel_oserror *error(const char *msg)
{
    snprintf(err.errmess, sizeof err.errmess, "%s", msg);
    return &err;
}

void fake_set_screen(int w, int h, int trgb, int log2bpp)
{
    free(fake_screen.mem);
    fake_screen.w = w;
    fake_screen.h = h;
    fake_screen.xeig = fake_screen.yeig = 1;
    fake_screen.log2bpp = log2bpp;
    fake_screen.flags = trgb == 2 ? 0x80 : trgb ? 0x4000 : 0;
    fake_screen.line_length = w * 4;
    if (log2bpp == 4 && trgb == 2)          /* a real 5:6:5 screen: 16-bit pixels */
        fake_screen.line_length = (w * 2 + 3) & ~3;
    fake_screen.mem = calloc((size_t) w * h * 3, 4);
    fake_screen.da_size = fake_screen.da_max = w * h * 4;     /* one bank, can't grow */
    fake_screen.vdu_bank = fake_screen.display_bank = 1;
}

fake_window_t *fake_open_window(int handle, int x0, int y0, int x1, int y1, int sx, int sy)
{
    int i;
    for (i = 0; i < FAKE_MAX_WINDOWS; i++) {
        if (fake_windows[i].handle == 0 || fake_windows[i].handle == handle) {
            fake_windows[i].handle = handle;
            fake_windows[i].x0 = x0; fake_windows[i].y0 = y0;
            fake_windows[i].x1 = x1; fake_windows[i].y1 = y1;
            fake_windows[i].sx = sx; fake_windows[i].sy = sy;
            return &fake_windows[i];
        }
    }
    return NULL;
}

static fake_window_t *find_window(int handle)
{
    int i;
    for (i = 0; i < FAKE_MAX_WINDOWS; i++)
        if (fake_windows[i].handle == handle && handle != 0)
            return &fake_windows[i];
    return NULL;
}

unsigned int fake_bank_pixel(int bank, int x, int y_from_top)
{
    return fake_screen.mem[(size_t) (bank - 1) * fake_screen.w * fake_screen.h +
                           (size_t) y_from_top * (fake_screen.line_length / 4) + x];
}

static int fake_screen_565(void) { return fake_screen.log2bpp == 4 && (fake_screen.flags & 0x80); }
static unsigned int from_565(unsigned int p)
{
    unsigned int r = p & 31, g = (p >> 5) & 63, b = (p >> 11) & 31;
    return (r << 3 | r >> 2) | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2) << 16;
}
static unsigned int to_565(unsigned int p)
{
    return ((p >> 3) & 31) | ((p >> 10) & 63) << 5 | ((p >> 19) & 31) << 11;
}

unsigned int fake_screen_pixel(int x, int y_from_top)
{
    if (fake_screen_565())
        return from_565(((const unsigned short *) ((const char *) fake_screen.mem +
                         (size_t) y_from_top * fake_screen.line_length))[x]);
    return fake_screen.mem[(size_t) y_from_top * (fake_screen.line_length / 4) + x];
}

/* Colour order of a sprite mode word or mode selector: 1 = TRGB. -1 if not 32bpp. */
static int mode_info(int mode, int *log2bpp, int *flags)
{
    if (mode == -1) {
        *log2bpp = fake_screen.log2bpp;
        *flags = fake_screen.flags;
        return 1;
    }
    if (mode & 1) {                                 /* sprite mode word */
        int type = (mode >> 27) & 15;
        if (type == 6) { *log2bpp = 5; *flags = 0; return 1; }
        if (type == 10) { *log2bpp = 4; *flags = 0x80; return 1; }      /* 5:6:5 */
        if (type == 5) { *log2bpp = 4; *flags = 0; return 1; }
        return 0;
    }
    if (mode >= 256) {                              /* mode selector */
        const int *sel = (const int *) (long) mode;
        int i;
        if ((sel[0] & 0xFF) != 1) return 0;
        *log2bpp = sel[3];
        *flags = 0;
        for (i = 5; sel[i] != -1; i += 2)
            if (sel[i] == 0) *flags = sel[i + 1];
        return 1;
    }
    *log2bpp = 3;                                   /* old numbered mode: 8bpp */
    *flags = 0;
    return 1;
}

static _kernel_oserror *sprite_op(_kernel_swi_regs *r)
{
    int reason = r->r[0] & 255;

    if (reason == 15) {                             /* create sprite */
        int *area = (int *) (long) r->r[1];
        int w = r->r[4], h = r->r[5], mode = r->r[6], log2bpp, flags, size;
        int *spr;
        if ((r->r[0] & 0xF00) != 0x100) return error("create: user area only");
        if (!mode_info(mode, &log2bpp, &flags) || (log2bpp != 5 && !(log2bpp == 4 && (flags & 0x80))))
            return error("create: 32bpp and 5:6:5 only in the fake");
        size = 44 + (log2bpp == 4 ? (w * 2 + 3) & ~3 : w * 4) * h;
        if (area[3] + size > area[0]) return error("Not enough room in sprite area");
        spr = (int *) ((char *) area + area[3]);
        memset(spr, 0, size);
        spr[0] = size;
        strncpy((char *) &spr[1], (const char *) (long) r->r[2], 12);
        spr[4] = log2bpp == 4 ? (w + 1) / 2 - 1 : w - 1;      /* words a row - 1 */
        spr[5] = h - 1;
        spr[6] = 0;
        spr[7] = log2bpp == 4 && (w & 1) ? 15 : 31;
        spr[8] = 44;
        spr[9] = 44;
        spr[10] = mode;
        area[1]++;
        area[3] += size;
        fake_sprite_creates++;
        return NULL;
    }
    if (reason == 34 || reason == 52) {             /* put sprite (scaled) */
        const int *spr = (const int *) (long) r->r[2];
        const int *f = reason == 52 ? (const int *) (long) r->r[6] : NULL;
        int w = spr[4] + 1, h = spr[5] + 1, log2bpp, flags, dx, dy, ow, oh, swap, sxe, sye, s16;
        int px0 = r->r[3] >> fake_screen.xeig, py0 = r->r[4] >> fake_screen.yeig;
        const unsigned int *pix = (const unsigned int *) ((const char *) spr + spr[8]);
        if ((r->r[0] & 0xF00) != 0x200) return error("plot: pointer form only");
        mode_info(spr[10], &log2bpp, &flags);
        s16 = log2bpp == 4;
        if (s16) {
            w = (spr[4] + 1) * 2 - (spr[7] == 15);
            fake_plots_16++;
            if (reason == 34 && !fake_screen_565())
                return error("plot: a 5:6:5 sprite copied pixel for pixel into a screen of another format");
        } else if (reason == 34 && fake_screen.log2bpp != 5) {
            return error("plot: a 32bpp sprite copied pixel for pixel into a 16bpp screen");
        }
        swap = ((flags ^ fake_screen.flags) & 0x4000) != 0;
        /* a plain plot is at the sprite's own pixel size: a mode word's dpi,
           else the screen's. PutSpriteScaled counts pixels: its dpi makes no
           difference (an i.MX6, RISC OS 5, 1 Jan 2027) */
        sxe = fake_screen.xeig; sye = fake_screen.yeig;
        if (reason == 34 && (spr[10] & 1) && ((unsigned) spr[10] >> 27) != 0) {
            int xdpi = (spr[10] >> 1) & 0x1FFF, ydpi = (spr[10] >> 14) & 0x1FFF;
            sxe = xdpi >= 180 ? 0 : xdpi >= 90 ? 1 : 2;
            sye = ydpi >= 180 ? 0 : ydpi >= 90 ? 1 : 2;
        }
        ow = (int) (((long long) (w << sxe) * (f ? f[0] : 1) / (f ? f[2] : 1)) >> fake_screen.xeig);
        oh = (int) (((long long) (h << sye) * (f ? f[1] : 1) / (f ? f[3] : 1)) >> fake_screen.yeig);
        fake_plots++;
        if (reason == 52) fake_scaled_plots++;
        if (fake_screen.log2bpp <= 3) {             /* (the screen's pixels are kept as colours) */
            const int *t = (const int *) (long) r->r[7];
            if (!t || t[0] != 0x2E4B3233 || t[2] != 0x2E4B3233) {
                fake_blank_plots++;
                return NULL;
            }
        }
        for (dy = 0; dy < oh; dy++) {               /* dy: rows from the top of the plot */
            int y_up = py0 + (oh - 1 - dy), oy = y_up << fake_screen.yeig;
            int sy = (int) ((long long) dy * h / oh);
            if (y_up < 0 || y_up >= fake_screen.h || oy < clip[1] || oy >= clip[3]) continue;
            for (dx = 0; dx < ow; dx++) {
                int x = px0 + dx, ox = x << fake_screen.xeig;
                int sx = (int) ((long long) dx * w / ow);
                unsigned int p = s16 ? from_565(((const unsigned short *) ((const char *) pix +
                                                 (size_t) sy * (spr[4] + 1) * 4))[sx])
                                     : pix[(size_t) sy * w + sx];
                if (x < 0 || x >= fake_screen.w || ox < clip[0] || ox >= clip[2]) continue;
                if (swap) p = (p & 0xFF00FF00u) | ((p >> 16) & 0xFF) | ((p & 0xFF) << 16);
                if (x >= fake_watch[0] && x < fake_watch[2] &&
                    (fake_screen.h - 1 - y_up) >= fake_watch[1] && (fake_screen.h - 1 - y_up) < fake_watch[3] &&
                    (p & 0xFFFFFF) == (unsigned) fake_watch_value)
                    fake_watch_hits++;
                if (fake_screen_565())
                    ((unsigned short *) ((char *) fake_screen.mem + (size_t) (fake_screen.h - 1 - y_up) *
                                         fake_screen.line_length))[x] = (unsigned short) to_565(p);
                else
                    fake_screen.mem[(size_t) (fake_screen.h - 1 - y_up) * (fake_screen.line_length / 4) + x] = p;
            }
        }
        return NULL;
    }
    return error("SpriteOp reason not faked");
}

static void full_clip(void)
{
    clip[0] = 0;
    clip[1] = 0;
    clip[2] = fake_screen.w << fake_screen.xeig;
    clip[3] = fake_screen.h << fake_screen.yeig;
}

/* Fill in a redraw block for window w with one rectangle: the visible area
   clipped to the work area rectangle wa (NULL = everything). */
static int start_redraw(int *block, fake_window_t *w, const int *wa)
{
    int ox = w->x0 - w->sx, oy = w->y1 - w->sy;     /* work area origin on screen */
    int r0 = w->x0, r1 = w->y0, r2 = w->x1, r3 = w->y1;
    if (wa) {
        if (wa[0] + ox > r0) r0 = wa[0] + ox;
        if (wa[1] + oy > r1) r1 = wa[1] + oy;
        if (wa[2] + ox < r2) r2 = wa[2] + ox;
        if (wa[3] + oy < r3) r3 = wa[3] + oy;
    }
    block[1] = w->x0; block[2] = w->y0; block[3] = w->x1; block[4] = w->y1;
    block[5] = w->sx; block[6] = w->sy;
    block[7] = r0; block[8] = r1; block[9] = r2; block[10] = r3;
    if (r0 >= r2 || r1 >= r3)
        return 0;
    clip[0] = r0; clip[1] = r1; clip[2] = r2; clip[3] = r3;
    return 1;
}

/* Put the pointer at pixel x, y of the newest window's visible area. */
static void pointer_to(int x, int y)
{
    fake_window_t *w = find_window(wimp_last_window);
    if (!w) return;
    fake_pointer[0] = w->x0 + (x << fake_screen.xeig);
    fake_pointer[1] = w->y1 - (y << fake_screen.yeig) - 1;
    /* the mouse stays inside its bounding box, as on RISC OS */
    if (fake_pointer[0] < fake_mouse_box[0]) fake_pointer[0] = fake_mouse_box[0];
    if (fake_pointer[1] < fake_mouse_box[1]) fake_pointer[1] = fake_mouse_box[1];
    if (fake_pointer[0] > fake_mouse_box[2]) fake_pointer[0] = fake_mouse_box[2];
    if (fake_pointer[1] > fake_mouse_box[3]) fake_pointer[1] = fake_mouse_box[3];
}

/* The window under the pointer: the newest one if it's there, else any */
static int window_at_pointer(void)
{
    fake_window_t *w = find_window(wimp_last_window);
    int i;
    if (w && fake_pointer[0] >= w->x0 && fake_pointer[0] < w->x1 &&
        fake_pointer[1] >= w->y0 && fake_pointer[1] < w->y1)
        return w->handle;
    for (i = 0; i < FAKE_MAX_WINDOWS; i++) {
        w = &fake_windows[i];
        if (w->handle && fake_pointer[0] >= w->x0 && fake_pointer[0] < w->x1 &&
            fake_pointer[1] >= w->y0 && fake_pointer[1] < w->y1)
            return w->handle;
    }
    return -1;
}

static const char *icon_text(const int *icon_flags_and_data)
{
    static char buf[16];
    if (icon_flags_and_data[0] & 0x100)
        return (const char *) (long) icon_flags_and_data[1];
    memcpy(buf, &icon_flags_and_data[1], 12);
    buf[12] = 0;
    return buf;
}

static void log_menu(const int *m, int depth)
{
    const int *item = m + 7;
    const char *title;
    if (item[0] & 0x100) title = (const char *) (long) m[0];
    else { static char t[13]; memcpy(t, m, 12); t[12] = 0; title = t; }
    fprintf(stderr, "%*smenu \"%s\" (width %d)\n", depth * 2, "", title, m[4]);
    for (;; item += 6) {
        fprintf(stderr, "%*s  %s%s%s\n", depth * 2, "", icon_text(item + 2),
                (item[2] & (1 << 22)) ? " (shaded)" : "", item[1] != -1 ? " >" : "");
        if (item[1] != -1)
            log_menu((const int *) (long) item[1], depth + 2);
        if (item[0] & 0x80) break;
    }
}

static _kernel_oserror *swi(int no, _kernel_swi_regs *in, _kernel_swi_regs *out);

static pthread_mutex_t swi_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;

/* For callers that change the fake windows from threads (dEQP's platform) */
void fake_lock(void)   { pthread_mutex_lock(&swi_lock); }
void fake_unlock(void) { pthread_mutex_unlock(&swi_lock); }

_kernel_oserror *_kernel_swi(int no, _kernel_swi_regs *in, _kernel_swi_regs *out)
{
    _kernel_oserror *e;
    pthread_mutex_lock(&swi_lock);
    e = swi(no, in, out);
    pthread_mutex_unlock(&swi_lock);
    return e;
}

static _kernel_oserror *swi(int no, _kernel_swi_regs *in, _kernel_swi_regs *out)
{
    _kernel_swi_regs r = *in;
    _kernel_oserror *e = NULL;
    fake_window_t *w;
    int *block;

    switch (no) {
    case OS_SpriteOp:
        e = sprite_op(&r);
        break;
    case ColourTrans_SelectTable:                   /* a deep sprite's: three words */
        if (fake_no_table) { e = error("no colour table"); break; }
        if (r.r[0] < 256 || r.r[5] != 1 || r.r[2] != -1 || r.r[3] != -1) {
            e = error("ColourTrans_SelectTable: only from a sprite, by pointer, to the current mode");
        } else if (r.r[4] == 0) {
            r.r[4] = 12;
        } else {
            int *t = (int *) (long) r.r[4];
            t[0] = t[2] = 0x2E4B3233;
            t[1] = 0;
        }
        break;
    case OS_ReadVduVariables: {
        const int *vars = (const int *) (long) r.r[0];
        int *vals = (int *) (long) r.r[1];
        for (; *vars != -1; vars++, vals++) {
            switch (*vars) {
            case 0:   *vals = fake_screen.flags; break;
            case 4:   *vals = fake_screen.xeig; break;
            case 5:   *vals = fake_screen.yeig; break;
            case 6:   *vals = fake_screen.line_length; break;
            case 9:   *vals = fake_screen.log2bpp; break;
            case 11:  *vals = fake_screen.w - 1; break;
            case 12:  *vals = fake_screen.h - 1; break;
            case 7:   *vals = fake_screen.w * fake_screen.h * 4; break;
            case 148: *vals = (int) (long) (fake_screen.mem + (size_t) (fake_screen.vdu_bank - 1) *
                                            fake_screen.w * fake_screen.h); break;
            default:  *vals = 0;
            }
        }
        break;
    }
    case OS_ReadModeVariable: {
        int log2bpp, flags;
        if (!mode_info(r.r[0], &log2bpp, &flags)) { e = error("bad mode"); break; }
        switch (r.r[1]) {
        case 0:  r.r[2] = flags; break;
        case 9:  r.r[2] = log2bpp; break;
        case 4:  r.r[2] = fake_screen.xeig; break;      /* the current mode's */
        case 5:  r.r[2] = fake_screen.yeig; break;
        case 11: r.r[2] = fake_screen.w - 1; break;
        case 12: r.r[2] = fake_screen.h - 1; break;
        default: r.r[2] = 0;
        }
        break;
    }
    case 0x5C:      /* OS_ReadDynamicArea */
        if (r.r[0] != 2) { e = error("only the screen area is faked"); break; }
        r.r[1] = fake_screen.da_size;
        r.r[2] = fake_screen.da_max;
        break;
    case 0x2A:      /* OS_ChangeDynamicArea */
        if (r.r[0] != 2) { e = error("only the screen area is faked"); break; }
        if (fake_screen.da_size + r.r[1] > fake_screen.da_max) { e = error("Area can't grow"); break; }
        fake_screen.da_size += r.r[1];
        break;
    case OS_ScreenMode:
        if (r.r[0] != 1) { e = error("ScreenMode reason not faked"); break; }
        screen_selector[0] = 1;
        screen_selector[1] = fake_screen.w;
        screen_selector[2] = fake_screen.h;
        screen_selector[3] = fake_screen.log2bpp;
        screen_selector[4] = 60;
        screen_selector[5] = 0;
        screen_selector[6] = fake_screen.flags;
        screen_selector[7] = -1;
        r.r[1] = (int) (long) screen_selector;
        break;
    case 0x400C0:   /* Wimp_Initialise */
        fake_wimp_tasks++;
        wimp_stage = wimp_step = 0;
        r.r[0] = 380; r.r[1] = 0x4A00;
        break;
    case 0x400DD:   /* Wimp_CloseDown */
        fake_wimp_tasks--;
        break;
    case 0x400C1:   /* Wimp_CreateWindow: opened by Wimp_OpenWindow */
        block = (int *) (long) r.r[1];
        if (block[14] & 0x100) {         /* indirected */
            fake_wimp_title = (const char *) (long) block[18];
            fake_wimp_title_window = wimp_next_handle;
        }
        r.r[0] = wimp_last_window = wimp_next_handle++;
        if (wimp_num_created < 64) wimp_created[wimp_num_created++] = wimp_last_window;
        break;
    case 0x400C5:   /* Wimp_OpenWindow */
        block = (int *) (long) r.r[1];
        if (!fake_open_window(block[0], block[1], block[2], block[3], block[4], block[5], block[6]))
            e = error("too many windows");
        break;
    case 0x400C6:   /* Wimp_CloseWindow */
    case 0x400C3: { /* Wimp_DeleteWindow */
        int h = *(int *) (long) r.r[1], i, j;
        fake_window_t *cw = find_window(h);
        if (no == 0x400C3 && h == fake_wimp_title_window) fake_wimp_title = NULL;
        if (cw) cw->handle = 0;
        if (no == 0x400C3) {         /* the newest window left is the "newest" */
            for (i = j = 0; i < wimp_num_created; i++)
                if (wimp_created[i] != h) wimp_created[j++] = wimp_created[i];
            wimp_num_created = j;
            if (h == wimp_last_window)
                wimp_last_window = j ? wimp_created[j - 1] : 0;
        }
        break;
    }
    case 0x400D2:   /* Wimp_SetCaretPosition */
        break;
    case 0x400DC:   /* Wimp_ProcessKey: a key the task didn't use */
        fake_wimp_keys_passed++;
        break;
    case 0x400C7:   /* Wimp_Poll */
    case 0x400E1: { /* Wimp_PollIdle */
        int reason;
        block = (int *) (long) r.r[1];
        memset(block, 0, 64);
        fake_wimp_polls++;
        if (wimp_stage == 0) { reason = 1; block[0] = wimp_last_window; wimp_stage = 1; }
        else if (wimp_stage == 1 && wimp_step < fake_wimp_nulls && !(r.r[0] & 1)) {
            reason = 0; wimp_step++;
        } else {
            if (wimp_stage == 1) { wimp_stage = 2; wimp_step = 0; wimp_null_due = 0; }
            if (wimp_null_due && !(r.r[0] & 1)) {
                reason = 0;                  /* a null event after each entry */
                wimp_null_due = 0;
            } else if (wimp_step < fake_wimp_script_len) {
                const int *e = fake_wimp_script[wimp_step++];
                reason = e[0];
                wimp_null_due = 1;
                block[0] = wimp_last_window;
                switch (reason) {
                case 8:                      /* Key_Pressed */
                    block[6] = e[1];
                    break;
                case 2: {                    /* Open_Window_Request: new width and height, OS units */
                    fake_window_t *ow = find_window(wimp_last_window);
                    int v = e[1];
                    if (ow) {
                        block[1] = ow->x0; block[4] = ow->y1;
                        block[3] = ow->x0 + (v & 0xFFFF); block[2] = ow->y1 - (v >> 16);
                        block[5] = ow->sx; block[6] = ow->sy; block[7] = -1;
                    }
                    break;
                }
                case 6:                      /* Mouse_Click */
                    pointer_to(e[1], e[2]);
                    fake_pointer[2] = e[3] ? e[3] : 4;
                    block[0] = fake_pointer[0]; block[1] = fake_pointer[1];
                    block[2] = fake_pointer[2]; block[3] = wimp_last_window; block[4] = -1;
                    break;
                case 9:                      /* Menu_Selection */
                    block[0] = e[1]; block[1] = e[2]; block[2] = e[3]; block[3] = -1;
                    break;
                case 17:                     /* User_Message: a = message action */
                    block[0] = 20; block[4] = e[1];
                    break;
                case FAKE_MOVE:    pointer_to(e[1], e[2]); reason = 0; wimp_null_due = 0; break;
                case FAKE_RELEASE: fake_pointer[2] = 0;    reason = 0; wimp_null_due = 0; break;
                case FAKE_WHEEL:   fake_wheel += e[1];     reason = 0; wimp_null_due = 0; break;
                case FAKE_NULL:                           reason = 0; wimp_null_due = 0; break;
                }
            } else { reason = 3; block[0] = wimp_last_window; }
        }
        if (fake_wimp_hook) fake_wimp_hook(reason);
        r.r[0] = reason;
        break;
    }
    case 0x400F2:   /* Wimp_ReadSysInfo 0: active tasks (0 = no desktop); 5: current task */
        if (r.r[0] == 5) { r.r[0] = 0x4A00; break; }
        if (r.r[0] != 0) { e = error("ReadSysInfo reason not faked"); break; }
        r.r[0] = fake_wimp_desktop ? 1 + fake_wimp_tasks : 0;
        break;
    case 0x29:      /* OS_FSControl 37: canonicalise path (returned as given) */
        if (r.r[0] != 37) { e = error("FSControl reason not faked"); break; }
        snprintf((char *) (long) r.r[2], r.r[5], "%s", (const char *) (long) r.r[1]);
        break;
    case 0x23: {    /* OS_ReadVarVal (r4 = 3, string): from the host's environment */
        const char *v = getenv((const char *) (long) r.r[0]);
        static _kernel_oserror notfound = { 0x124, "System variable not found" };
        if (!v) { r.r[2] = 0; e = &notfound; break; }
        if ((int) strlen(v) > r.r[2]) { r.r[2] = ~(int) strlen(v); e = error("Buffer overflow"); break; }
        memcpy((char *) (long) r.r[1], v, strlen(v));
        r.r[2] = (int) strlen(v);
        break;
    }
    case 0x40743:   /* ColourTrans_SetGCOL: r0 = &BBGGRR00, the graphics foreground */
        fake_gcol = (unsigned int) r.r[0] >> 8;
        fake_gcols++;
        break;
    case 0x45: {    /* OS_Plot: 4 move, 101 rectangle fill (absolute, OS units, inclusive) */
        static int last_x, last_y;
        if (r.r[0] == 4) { last_x = r.r[1]; last_y = r.r[2]; break; }
        if (r.r[0] == 96 + 5) {
            int x0 = last_x < r.r[1] ? last_x : r.r[1], x1 = last_x < r.r[1] ? r.r[1] : last_x;
            int y0 = last_y < r.r[2] ? last_y : r.r[2], y1 = last_y < r.r[2] ? r.r[2] : last_y;
            unsigned int p = fake_gcol;
            int x, y;
            if (fake_screen.flags & 0x4000)
                p = (p & 0xFF00FF00u) | ((p >> 16) & 0xFF) | ((p & 0xFF) << 16);
            fake_fills++;
            for (y = y0 >> fake_screen.yeig; y <= y1 >> fake_screen.yeig; y++) {
                int oy = y << fake_screen.yeig;
                if (y < 0 || y >= fake_screen.h || oy < clip[1] || oy >= clip[3]) continue;
                for (x = x0 >> fake_screen.xeig; x <= x1 >> fake_screen.xeig; x++) {
                    int ox = x << fake_screen.xeig;
                    if (x < 0 || x >= fake_screen.w || ox < clip[0] || ox >= clip[2]) continue;
                    fake_screen.mem[(size_t) (fake_screen.h - 1 - y) * (fake_screen.line_length / 4) + x] = p;
                }
            }
            last_x = r.r[1]; last_y = r.r[2];
            break;
        }
        e = error("OS_Plot code not faked");
        break;
    }
    case 0x24:      /* OS_SetVarVal (r4 = 4, literal string): into the host's environment */
        if (r.r[4] != 4 || r.r[2] < 0) { e = error("SetVarVal type not faked"); break; }
        {
            char v[256];
            snprintf(v, sizeof v, "%.*s", r.r[2], (const char *) (long) r.r[1]);
            setenv((const char *) (long) r.r[0], v, 1);
        }
        break;
    case 0x42:      /* OS_ReadMonotonicTime: centiseconds */
        r.r[0] = fake_time_us >= 0 ? (int) (fake_time_us / 10000) : fake_wimp_polls * 2;
        break;
    case 0x7A:      /* OS_Hardware 0: HAL counter 0 at 1 MHz, 10000 a cs */
        if (fake_time_us < 0 || r.r[8] != 0 || r.r[0] != 0) { e = error("OS_Hardware not faked"); break; }
        if (r.r[9] == 19) r.r[0] = 1000000;                         /* HAL_CounterRate */
        else if (r.r[9] == 20) r.r[0] = 10000;                      /* HAL_CounterPeriod */
        else if (r.r[9] == 21) r.r[0] = 10000 - (int) (fake_time_us % 10000);   /* HAL_CounterRead (counts down) */
        else e = error("HAL entry not faked");
        break;
    case 0x400CB:   /* Wimp_GetWindowState */
        block = (int *) (long) r.r[1];
        if (!(w = find_window(block[0]))) { e = error("Illegal window handle"); break; }
        block[1] = w->x0; block[2] = w->y0; block[3] = w->x1; block[4] = w->y1;
        block[5] = w->sx; block[6] = w->sy; block[7] = w->handle == fake_window_behind ? -1 : fake_window_behind;
        block[8] = 1 << 16;
        break;
    case 0x400C8:   /* Wimp_RedrawWindow */
        block = (int *) (long) r.r[1];
        if (!(w = find_window(block[0]))) { e = error("Illegal window handle"); break; }
        fake_redraw_calls++;
        r.r[0] = start_redraw(block, w, NULL);
        break;
    case 0x400C9: { /* Wimp_UpdateWindow */
        int wa[4];
        block = (int *) (long) r.r[1];
        if (!(w = find_window(block[0]))) { e = error("Illegal window handle"); break; }
        fake_update_calls++;
        memcpy(wa, &block[1], sizeof wa);
        r.r[0] = start_redraw(block, w, wa);
        break;
    }
    case 0x400D1:   /* Wimp_ForceRedraw */
        fake_force_redraws++;
        fake_force_rect[0] = r.r[0]; fake_force_rect[1] = r.r[1]; fake_force_rect[2] = r.r[2];
        fake_force_rect[3] = r.r[3]; fake_force_rect[4] = r.r[4];
        break;
    case 0x400CF:   /* Wimp_GetPointerInfo */
        block = (int *) (long) r.r[1];
        block[0] = fake_pointer[0]; block[1] = fake_pointer[1]; block[2] = fake_pointer[2];
        block[3] = window_at_pointer(); block[4] = -1;
        break;
    case 0x400D4:   /* Wimp_CreateMenu */
        if (r.r[1] != -1) {
            fake_menu = (const int *) (long) r.r[1];
            fake_menus_opened++;
            if (fake_log_menus) log_menu(fake_menu, 0);
        }
        break;
    case 0x400E0:   /* Wimp_GetWindowOutline: 2 unit border, 40 unit title bar */
        block = (int *) (long) r.r[1];
        if (!(w = find_window(block[0]))) { e = error("Illegal window handle"); break; }
        block[1] = w->x0 - 2; block[2] = w->y0 - 2; block[3] = w->x1 + 2; block[4] = w->y1 + 40;
        break;
    case 0x64:      /* OS_Pointer */
        if (r.r[0] != 2) { e = error("OS_Pointer reason not faked"); break; }
        r.r[0] = 0; r.r[1] = fake_wheel;
        break;
    case 0x07:      /* OS_Word: 21,1 (mouse bounding box), 21,3 / 21,5 (set mouse / pointer position) */
        if (r.r[0] == 21) {
            const unsigned char *b = (const unsigned char *) (long) r.r[1];
            if (b[0] == 1) {
                int i;
                for (i = 0; i < 4; i++)
                    fake_mouse_box[i] = (short) (b[1 + 2 * i] | (b[2 + 2 * i] << 8));
            } else if (b[0] == 3 || b[0] == 5) {
                fake_pointer[0] = (short) (b[1] | (b[2] << 8));
                fake_pointer[1] = (short) (b[3] | (b[4] << 8));
            }
        }
        break;
    case 0x400CA:   /* Wimp_GetRectangle: only ever one rectangle */
        r.r[0] = 0;
        full_clip();
        break;
    default:
        if (fake_swi_hook && fake_swi_hook(no, &r, &e)) break;
        e = error("SWI not faked");
    }
    if (out) *out = r;
    return e;
}

/* OS_ValidateAddress: carry clear if every page of r0..r1 is mapped. */
_kernel_oserror *_kernel_swi_c(int no, _kernel_swi_regs *in, _kernel_swi_regs *out, int *carry)
{
    if (no == 0x3A) {
        long pg = sysconf(_SC_PAGESIZE);
        unsigned long a = (unsigned long) (unsigned) in->r[0] & ~(pg - 1);
        unsigned long end = (unsigned long) (unsigned) in->r[1];
        unsigned char v;
        *carry = 0;
        for (; a < end; a += pg)
            if (mincore((void *) a, pg, &v) != 0) { *carry = 1; break; }
        if (out) *out = *in;
        return NULL;
    }
    *carry = 0;
    return _kernel_swi(no, in, out);
}

int _kernel_osbyte(int op, int x, int y)
{
    (void) y;
    int banks = fake_screen.da_size / (fake_screen.w * fake_screen.h * 4);
    static int reads_176;               /* the counter read since the last vsync */
    /* a vsync: OS_Byte 19, or (libEGL's window swaps, 20.3.5-27, which watch
       the counter from user mode) the counter read 200 times since the last */
    if (op == 19 || (op == 176 && ++reads_176 > 200)) {
        reads_176 = 0;
        fake_vsyncs++;
        if (fake_time_us >= 0)
            fake_time_us = (fake_time_us / fake_vsync_us + 1) * fake_vsync_us;
    }
    if (op == 176) return (-fake_vsyncs) & 0xFF;        /* the vsync counter counts down */
    if (op == 106) { fake_pointer_shape = x; return 0; }
    if (op == 121) {                     /* keyboard scan / test one key */
        int k;
        if (x & 0x80) return fake_keys_down[x & 0x7F] ? 0xFF : 0;
        for (k = x; k < 128; k++) if (fake_keys_down[k]) return k;
        return 0xFF;
    }
    if ((op == 112 || op == 113) && x >= 0 && x <= banks) {
        if (x == 0) x = fake_screen.display_bank;
        if (op == 112) fake_screen.vdu_bank = x;
        else fake_screen.display_bank = x;
    }
    return 0;
}

/* VDU 24 (graphics window) only; four signed 16-bit inclusive coordinates. */
int fake_watch[4], fake_watch_value, fake_watch_hits;   /* pixels written in a rect with a value */

int _kernel_oswrch(int c)
{
    static int state = -1, bytes[8];
    if (state < 0) {
        if (c == 24) state = 0;
        return 0;
    }
    bytes[state++] = c & 0xFF;
    if (state == 8) {
        int i, v[4];
        for (i = 0; i < 4; i++)
            v[i] = (short) (bytes[2 * i] | (bytes[2 * i + 1] << 8));
        clip[0] = v[0]; clip[1] = v[1]; clip[2] = v[2] + 1; clip[3] = v[3] + 1;
        state = -1;
    }
    return 0;
}

void fake_reset_clip(void)
{
    full_clip();
}

#ifndef FAKE_NO_R3D     /* r3d_e2e.c links RISC3D's real client instead */
/* ------------------------------------------------------------------ */
/* RISC3D, faked (egl/parts/risc3d.c): off unless fake_r3d_on is set.  */
/* A context remembers its API, surface size and clear colour; its    */
/* "frame" is the clear colour, given out by r3d_swap as &BBGGRR.      */

#include "r3d.h"
/* GL's types and the two names used, without GL/gl.h (not every harness
   that builds this file has Mesa's headers) */
#define FR_RENDERER 0x1F01
#define FR_VERSION  0x1F02
#define FR_EXTENSIONS 0x1F03

int fake_r3d_flags;     /* RISC3D_Info r4: 2 = the driver draws in software */
int fake_r3d_on, fake_r3d_fail, fake_r3d_live, fake_r3d_finishes, fake_r3d_swaps,
    fake_r3d_overlapped, fake_r3d_tex_w, fake_r3d_tex_h;
unsigned int fake_r3d_tex_first;
struct r3d_context { int gl; unsigned int clear, prev; int w, h; };
static struct r3d_context *fr_cur;

int r3d_available(void) { return fake_r3d_on && !getenv("RISC3D$Disable"); }
static struct r3d_context *fr_new(int gl)
{
    struct r3d_context *c;
    if (fake_r3d_fail) return NULL;
    c = (struct r3d_context *) calloc(1, sizeof *c);
    c->gl = gl;
    fake_r3d_live++;
    return c;
}
struct r3d_context *r3d_create(void) { return fr_new(0); }
struct r3d_context *r3d_create_gl(void) { return fr_new(1); }
int r3d_driver_flags(void) { return fake_r3d_on ? fake_r3d_flags : -1; }
int fake_r3d_no_es1;    /* a rol-3d older than 0.4: no GLES 1.1 */
struct r3d_context *r3d_create_es1(void) { return fake_r3d_no_es1 ? NULL : fr_new(2); }
/* RISC3D 0.5: up to 3.1 (fake_r3d_max, as 10 * major + minor: 31) */
int fake_r3d_max = 31, fake_r3d_versioned;
struct r3d_context *r3d_create_version(int api, int major, int minor)
{
    (void) api;
    if (10 * major + minor > fake_r3d_max) return NULL;
    fake_r3d_versioned++;
    return fr_new(api == 1);
}
void r3d_make_current(struct r3d_context *c) { fr_cur = c; }
void r3d_destroy(struct r3d_context *c) { if (fr_cur == c) fr_cur = NULL; free(c); fake_r3d_live--; }
void r3d_surface(int w, int h) { if (fr_cur) { fr_cur->w = w; fr_cur->h = h; } }
static int fr_frame(void *pixels, size_t bytes, unsigned int v)
{
    size_t i;
    if (!fr_cur || bytes != (size_t) fr_cur->w * fr_cur->h * 4) return -1;
    for (i = 0; i < bytes / 4; i++) ((unsigned int *) pixels)[i] = v;
    return (int) bytes;
}
int r3d_swap(void *pixels, size_t bytes) { fake_r3d_swaps++; return fr_frame(pixels, bytes, fr_cur ? fr_cur->clear : 0); }
int r3d_swap_overlapped(void *pixels, size_t bytes)
{   /* the frame before (the first time, this one) */
    unsigned int v;
    if (!fr_cur) return -1;
    fake_r3d_overlapped++;
    v = fake_r3d_overlapped == 1 ? fr_cur->clear : fr_cur->prev;
    fr_cur->prev = fr_cur->clear;
    return fr_frame(pixels, bytes, v);
}
void r3d_flush(void) {}
/* the display plane (RISC3D 0.2): off unless fake_r3d_plane is set;
   fake_r3d_plane_stop makes the next r3d_swap_overlay fail */
int fake_r3d_plane, fake_r3d_plane_stop, fake_r3d_places, fake_r3d_plane_frames, fake_r3d_place[4];
int r3d_overlay(int x, int y, int w, int h, unsigned *key)
{
    if (!fr_cur) return -1;
    fake_r3d_places++;
    fake_r3d_place[0] = x; fake_r3d_place[1] = y; fake_r3d_place[2] = w; fake_r3d_place[3] = h;
    if (w == 0) return 1;
    if (!fake_r3d_plane) return 0;
    *key = 0x080008;
    return 1;
}
int r3d_swap_overlay(void)
{
    if (!fr_cur) return -1;
    if (fake_r3d_plane_stop) { fake_r3d_plane_stop = 0; return -1; }
    fake_r3d_plane_frames++;
    return 0;
}
const char *r3d_error(void) { return fake_r3d_fail ? "fake RISC3D: no context" : NULL; }

static unsigned char fr_byte(float f) { return f <= 0 ? 0 : f >= 1 ? 255 : (unsigned char) (f * 255.0f + 0.5f); }
static void fr_ClearColor(float r, float g, float b, float a)
{ (void) a; if (fr_cur) fr_cur->clear = fr_byte(r) | fr_byte(g) << 8 | (unsigned int) fr_byte(b) << 16; }
static void fr_Clear(unsigned int m) { (void) m; }
static void fr_Finish(void) { fake_r3d_finishes++; }
static const unsigned char *fr_GetString(unsigned int n)
{ return (const unsigned char *) (n == FR_EXTENSIONS ? "GL_ARB_multitexture GL_EXT_bgra" : n == FR_RENDERER ? "fake RISC3D" : n == FR_VERSION ? (fr_cur && !fr_cur->gl ? "OpenGL ES 2.0 fake" : "2.1 fake") : ""); }
static void fr_PixelStorei(unsigned int p, int v) { (void) p; (void) v; }
static void fr_TexImage2D(unsigned int t, int l, int i, int w, int h, int b, unsigned int f, unsigned int ty, const void *p)
{ (void) t; (void) l; (void) i; (void) b; (void) f; (void) ty; fake_r3d_tex_w = w; fake_r3d_tex_h = h; fake_r3d_tex_first = p ? *(const unsigned int *) p : 0; }
#define FR(n) { "gl" #n, (void (*)(void)) fr_##n }
const struct r3d_gl_function r3d_gl_functions[] = {
    FR(ClearColor), FR(Clear), FR(Finish), FR(GetString), FR(PixelStorei), FR(TexImage2D),
    { NULL, NULL }
};
/* osmesa/r3d_switch.h's (the switch itself is in the real libOSMesa) */
const struct r3d_gl_function *r3d_functions(void) { return r3d_gl_functions; }
/* the GPU library with V3DRender 0.31's present (fake_r3d_present: as on
   a native Pi 4 with it). The copy fills each rectangle (clipped to the
   screen) with the frame's colour; fake_r3d_present_screen is what a test
   (no rectangles) answers, fake_r3d_present_err what the next present
   with rectangles answers (then 0 again). */
int fake_r3d_present, fake_r3d_present_screen, fake_r3d_present_err, fake_r3d_presents,
    fake_r3d_present_tests, fake_r3d_present_rects, fake_r3d_present_last[6], fake_r3d_tiled;
int r3d_in_program(void) { return fake_r3d_present; }
/* a GPU context with a 16-bit colour buffer: as any other here (r3d_swap
   gives R,G,B,A all the same) */
int fake_r3d_16;
struct r3d_context *r3d_create_format(int api, int major, int minor, struct r3d_context *share, int colour_bits)
{
    (void) major; (void) minor; (void) share;
    if (colour_bits == 16) fake_r3d_16++;
    return fr_new(api == 1);
}
int r3d_draw_tiled(int on, int width, int height)
{ (void) width; (void) height; if (!fake_r3d_present || !fr_cur) return 0; fake_r3d_tiled = on; return 1; }
int r3d_gpu_present(const int *rects, int n)
{
    int i, x, y;
    if (!fake_r3d_present) return -ENOTTY;
    if (!fr_cur) return -EINVAL;
    if (n == 0) { fake_r3d_present_tests++; return fake_r3d_present_screen; }
    if (fake_r3d_present_err) { i = fake_r3d_present_err; fake_r3d_present_err = 0; return i; }
    fake_r3d_presents++;
    fake_r3d_present_rects += n;
    for (i = 0; i < n; i++) {
        const int *p = rects + 6 * i;
        memcpy(fake_r3d_present_last, p, sizeof fake_r3d_present_last);
        for (y = p[1]; y < p[1] + p[3]; y++)
            for (x = p[0]; x < p[0] + p[2]; x++)
                if (x >= 0 && y >= 0 && x < fake_screen.w && y < fake_screen.h &&
                    p[4] + x - p[0] < fr_cur->w && p[5] + y - p[1] < fr_cur->h)
                    fake_screen.mem[(size_t) y * (fake_screen.line_length / 4) + x] = fr_cur->clear;
    }
    return 0;
}
/* GPU library version 8 (fake_r3d_scaled_ok): the frame scaled to the
   size it's shown at first (fake_r3d_shown_w/h: the last one asked for) */
int fake_r3d_scaled_ok, fake_r3d_shown_w, fake_r3d_shown_h, fake_r3d_scaled_presents;
int fake_r3d_end_frames;
void r3d_end_frame(void) { fake_r3d_end_frames++; }
int fake_r3d_overlap_asked, fake_r3d_swap_ends;
void r3d_end_frame_shown(int overlap) { fake_r3d_end_frames++; fake_r3d_overlap_asked += overlap != 0; }
void r3d_swap_end(void) { fake_r3d_swap_ends++; }
/* GPU library 10: RISC3D's stats panel copied onto the GPU's frame
   (fake_r3d_overlay_ok: taken; the count of calls) */
int fake_r3d_overlay_ok, fake_r3d_overlays;
/* GPU library 11: fences. fake_gpu_fence_done: the GPU's work done;
   counts of fences made, waits (and how long asked) and destroyed */
int fake_gpu_fence_done = 1, fake_gpu_fences, fake_gpu_fence_waits, fake_gpu_fences_destroyed;
unsigned long long fake_gpu_fence_last_timeout;
static int fake_gpu_fence_token;
volatile int fake_fence_in_wait, fake_fence_freed_in_use, fake_fence_hold;
#include <unistd.h>
void *r3d_gpu_fence_create(void)
{
    if (!fake_r3d_on || !fr_cur)
        return NULL;
    fake_gpu_fences++;
    return &fake_gpu_fence_token;
}
int r3d_gpu_fence_wait(void *fence, unsigned long long timeout_ns)
{
    (void) fence;
    if (fake_fence_hold) {
        int me = ++fake_fence_in_wait;
        while (fake_fence_hold == 1 || (fake_fence_hold == 2 && me == 2)) usleep(1000);
        fake_fence_in_wait--;
    }
    fake_gpu_fence_waits++;
    fake_gpu_fence_last_timeout = timeout_ns;
    return fake_gpu_fence_done || timeout_ns == ~0ull;
}
void r3d_gpu_fence_destroy(void *fence) { (void) fence; if (fake_fence_in_wait > 0) fake_fence_freed_in_use = 1; fake_gpu_fences_destroyed++; }
unsigned r3d_gpu_fence_number(void *fence) { return fence ? 0x8000002Au : 0; }

/* GPU library 6: a function only Mesa 26 has (GL_EXT_clear_texture's) */
void fake_gpu_clear_tex_image_ext(void) {}
void (*r3d_gpu_get_proc(const char *name))(void)
{
    return name && !strcmp(name, "glClearTexImageEXT") ? fake_gpu_clear_tex_image_ext : NULL;
}
int r3d_gpu_overlay(const void *rgba, int width, int height, int stride, unsigned serial, int x, int y)
{
    (void) rgba; (void) width; (void) height; (void) stride; (void) serial; (void) x; (void) y;
    fake_r3d_overlays++;
    return fake_r3d_overlay_ok ? 0 : -1;
}
/* GPU library 12: a locked surface's picture presented (off unless a
   test turns it on) */
int fake_r3d_pixels_ok, fake_r3d_pixel_presents, fake_r3d_pixel_uploads, fake_r3d_pixel_sw;
int r3d_present_pixels(const void *pixels, int row_bytes, int width, int height, unsigned fourcc,
                       const int *rects, int n, int sw, int sh)
{
    (void) row_bytes; (void) width; (void) height; (void) fourcc; (void) rects; (void) sh;
    if (!fake_r3d_pixels_ok) return -ENOTTY;
    if (n == 0) return 0;
    if (pixels) fake_r3d_pixel_uploads++;
    fake_r3d_pixel_presents++;
    fake_r3d_pixel_sw = sw;
    return 0;
}
int r3d_present_scaled(const int *rects, int n, int width, int height)
{
    int i, x, y;
    if (!width && !height) return r3d_gpu_present(rects, n);
    if (!fake_r3d_present || !fake_r3d_scaled_ok) return -ENOTTY;
    if (!fr_cur) return -EINVAL;
    if (n == 0) { fake_r3d_present_tests++; return fake_r3d_present_screen; }
    if (fake_r3d_present_err) { i = fake_r3d_present_err; fake_r3d_present_err = 0; return i; }
    fake_r3d_presents++;
    fake_r3d_scaled_presents++;
    fake_r3d_present_rects += n;
    fake_r3d_shown_w = width;
    fake_r3d_shown_h = height;
    for (i = 0; i < n; i++) {
        const int *p = rects + 6 * i;
        memcpy(fake_r3d_present_last, p, sizeof fake_r3d_present_last);
        for (y = p[1]; y < p[1] + p[3]; y++)
            for (x = p[0]; x < p[0] + p[2]; x++)
                if (x >= 0 && y >= 0 && x < fake_screen.w && y < fake_screen.h &&
                    p[4] + x - p[0] < width && p[5] + y - p[1] < height)
                    fake_screen.mem[(size_t) y * (fake_screen.line_length / 4) + x] = fr_cur->clear;
    }
    return 0;
}
int r3d_draw_into(void *pixels, int row_bytes, int width, int height)
{ (void) pixels; (void) row_bytes; (void) width; (void) height; fake_r3d_tiled = 0; return 0; }
int r3d_in_place(const void *pixels) { (void) pixels; return 0; }
/* the GPU library's sharing (fake_r3d_share: as on a native Pi 4) */
int fake_r3d_share, fake_r3d_shared;
int r3d_can_share(void) { return fake_r3d_share; }
struct r3d_context *r3d_create_shared(int api, int major, int minor, struct r3d_context *share)
{
    struct r3d_context *c;
    (void) major; (void) minor;
    if (!fake_r3d_share || !share) return NULL;
    c = fr_new(api == R3D_API_GL ? 1 : api == R3D_API_GLES1 ? 2 : 0);
    if (c) fake_r3d_shared++;
    return c;
}
/* the GPU library's images over the program's memory (fake_r3d_image: as
   on a native Pi 4); fake_r3d_fail makes it refuse */
int fake_r3d_image, fake_r3d_images, fake_r3d_image_rb, fake_r3d_image_target = -1;
unsigned fake_r3d_image_fourcc;
void *fake_r3d_image_last;
int r3d_can_image(void) { return fake_r3d_image; }
void *r3d_image_create(void *pixels, int row_bytes, int width, int height, unsigned fourcc)
{
    (void) pixels; (void) width; (void) height;
    if (!fake_r3d_image || fake_r3d_fail) return NULL;
    fake_r3d_image_rb = row_bytes;
    fake_r3d_image_fourcc = fourcc;
    fake_r3d_images++;
    return malloc(4);
}
void r3d_image_destroy(void *image) { if (image) { fake_r3d_images--; free(image); } }
/* (20.3.5-32) YUV images: fake_r3d_yuv the formats the GPU converts now */
unsigned fake_r3d_yuv;
unsigned fake_r3d_yuv_fourcc, fake_r3d_yuv_flags, fake_r3d_yuv_offsets[3], fake_r3d_yuv_pitches[3];
int fake_r3d_yuv_w, fake_r3d_yuv_h;
unsigned r3d_yuv_formats(void) { return fake_r3d_image ? fake_r3d_yuv : 0; }
int fake_r3d_yuv_presents, fake_r3d_yuv_present_fail, fake_r3d_yuv_sw, fake_r3d_yuv_sh;
int fake_r3d_present_late = -1;
void r3d_present_late(int on) { fake_r3d_present_late = on; }
int fake_r3d_gl_thread, fake_r3d_gl_thread_max;    /* (version 18) asked for now; the most asked for */
void r3d_gl_thread(int n) { fake_r3d_gl_thread = n; if (n > fake_r3d_gl_thread_max) fake_r3d_gl_thread_max = n; }
int r3d_has_gl_thread(struct r3d_context *c) { return c && fake_r3d_gl_thread_max; }
int r3d_present_yuv(void *image, const int *rects, int n, int sw, int sh)
{
    (void) image; (void) rects;
    if (fake_r3d_yuv_present_fail) return -19;
    if (n > 0) { fake_r3d_yuv_presents++; fake_r3d_yuv_sw = sw; fake_r3d_yuv_sh = sh; }
    return 0;
}
void *r3d_image_create_yuv(void *base, size_t size, int width, int height, unsigned fourcc,
                           const unsigned *offsets, const unsigned *pitches, unsigned flags)
{
    (void) base; (void) size;
    if (!fake_r3d_image || fake_r3d_fail || (flags & 2)) return NULL;  /* (full range: as the i.MX6) */
    fake_r3d_yuv_fourcc = fourcc;
    fake_r3d_yuv_flags = flags;
    fake_r3d_yuv_w = width;
    fake_r3d_yuv_h = height;
    memcpy(fake_r3d_yuv_offsets, offsets, sizeof fake_r3d_yuv_offsets);
    memcpy(fake_r3d_yuv_pitches, pitches, sizeof fake_r3d_yuv_pitches);
    fake_r3d_images++;
    return malloc(4);
}
int fake_r3d_damage_n = -1, fake_r3d_damage_r[4];
void *fake_r3d_damage_image;
int r3d_image_damage(void *image, const int *rects, int n)
{
    fake_r3d_damage_image = image;
    fake_r3d_damage_n = n;
    if (n > 0) memcpy(fake_r3d_damage_r, rects, sizeof fake_r3d_damage_r);
    return 0;
}
void r3d_image_target(int renderbuffer, unsigned target, void *image)
{ (void) target; fake_r3d_image_target = renderbuffer; fake_r3d_image_last = image; }
#endif /* FAKE_NO_R3D */
