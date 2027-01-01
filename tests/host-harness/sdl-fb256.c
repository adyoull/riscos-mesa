/* SDL's software framebuffer on screens of 256 colours or fewer: SDL's own
   SDL_riscosframebuffer.c against the EGL harness's fake RISC OS, whose
   OS_SpriteOp draws nothing there without a colour table, and gives no
   error, as the real one. A window in a 90 and a 180 dpi mode, a part
   updated, a redraw, full screen, and a table that can't be had. Part of
   the sdl step of tests/run-all.sh. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <malloc.h>
#include <pthread.h>
#include <sys/mman.h>
#define ColourTrans_SelectTable 0x40740
#undef SDL_VIDEO_OPENGL_OSMESA
#define SDL_VIDEO_OPENGL_OSMESA 0
#include "../src/video/riscos/SDL_riscosframebuffer.c"
#include "fake_riscos.h"

static char errbuf[256];
static int logs, fails;
void *SDL_malloc(size_t n) { return malloc(n); }
void SDL_free(void *p) { free(p); }
int SDL_SetError(const char *fmt, ...) { va_list a; va_start(a, fmt); vsnprintf(errbuf, sizeof errbuf, fmt, a); va_end(a); return -1; }
const char *SDL_GetError(void) { return errbuf; }
int SDL_Error(SDL_errorcode c) { return SDL_SetError("error %d", (int) c); }
void SDL_LogError(int c, const char *fmt, ...) { (void) c; (void) fmt; logs++; }
int SDL_GetWindowDisplayIndex(SDL_Window *w) { (void) w; return 0; }
int SDL_GetCurrentDisplayMode(int i, SDL_DisplayMode *m) { (void) i; memset(m, 0, sizeof *m); m->format = SDL_PIXELFORMAT_INDEX8; return 0; }
int SDL_GetDisplayBounds(int i, SDL_Rect *r) { (void) i; r->x = r->y = 0; r->w = fake_screen.w; r->h = fake_screen.h; return 0; }

#define CHECK(c, ...) do { int c_ = (c); printf(c_ ? "  ok   " : "  FAIL "); printf(__VA_ARGS__); printf("\n"); fails += !c_; } while (0)
static unsigned px(int x, int y) { return fake_screen_pixel(x, y) & 0xFFFFFF; }
static void wipe(void) { memset(fake_screen.mem, 0, (size_t) fake_screen.w * fake_screen.h * 4); }
/* the four corners' colours, in a w x h picture shown at x, y, each of its
   pixels n of the screen's, and nothing outside */
static int shown(int x, int y, int w, int h, int n)
{
    return px(x, y) == 0x0000FF && px(x + w * n - 1, y) == 0x00FF00 && px(x, y + h * n - 1) == 0xFF0000 &&
           px(x + w * n - 1, y + h * n - 1) == 0xFFFFFF && px(x - 1, y) == 0 && px(x + w * n, y) == 0 &&
           px(x, y - 1) == 0 && px(x, y + h * n) == 0;
}

static void *run(void *arg)
{
    SDL_VideoDevice dev; SDL_VideoData vd; SDL_Window win; SDL_WindowData *wd = calloc(1, sizeof *wd);
    Uint32 format, *p; void *pixels; int pitch, eig, x, y, n;
    SDL_Rect part = { 40, 20, 10, 10 };
    (void) arg;
    memset(&dev, 0, sizeof dev); memset(&vd, 0, sizeof vd); memset(&win, 0, sizeof win);
    wd->window = &win; dev.driverdata = &vd; win.driverdata = wd; win.w = 100; win.h = 80;
    for (eig = 1; eig >= 0; eig--) {
        n = eig ? 1 : 2;
        fake_set_screen(640, 480, 0, 3);
        fake_screen.xeig = fake_screen.yeig = vd.xeig = vd.yeig = eig;
        vd.wscale_x = vd.wscale_y = n;
        fake_reset_clip(); wipe();
        fake_open_window(0x6000, 200, 200, 400, 360, 0, 0);
        vd.wimp_window = 0x6000; vd.wimp_sdl_window = &win;
        CHECK(RISCOS_CreateWindowFramebuffer(&dev, &win, &format, &pixels, &pitch) == 0, "a framebuffer, XEig %d", eig);
        p = pixels;
        for (y = 0; y < 80; y++)
            for (x = 0; x < 100; x++)
                p[y * (pitch / 4) + x] = y < 40 ? x < 50 ? 0x0000FF : 0x00FF00 : x < 50 ? 0xFF0000 : 0xFFFFFF;
        x = 200 >> eig; y = 480 - (360 >> eig);
        CHECK(RISCOS_UpdateWindowFramebuffer(&dev, &win, NULL, 0) == 0 && shown(x, y, 100, 80, n),
              "256 colours, a window: each pixel %d of the screen's", n);
        wipe();
        CHECK(RISCOS_UpdateWindowFramebuffer(&dev, &win, &part, 1) == 0 && px(x + 41 * n, y + 21 * n) == 0x0000FF &&
              px(x + 39 * n, y + 21 * n) == 0 && px(x + 41 * n, y + 31 * n) == 0, "a part of it");
        wipe(); fake_reset_clip();
        vd.wimp_sdl_window = NULL;
        CHECK(RISCOS_UpdateWindowFramebuffer(&dev, &win, NULL, 0) == 0 && px(0, 0) == 0x0000FF && px(99, 79) == 0xFFFFFF &&
              px(100, 0) == 0 && px(0, 80) == 0, "full screen: pixel for pixel, at the top left");
        fake_no_table = 1; errbuf[0] = 0; logs = 0;
        CHECK(RISCOS_UpdateWindowFramebuffer(&dev, &win, NULL, 0) == -1 && errbuf[0], "full screen, no table: %s", errbuf);
        vd.wimp_sdl_window = &win; errbuf[0] = 0;
        CHECK(RISCOS_UpdateWindowFramebuffer(&dev, &win, NULL, 0) == -1 && errbuf[0], "a window, no table: %s", errbuf);
        CHECK(logs == (eig ? 1 : 0), "said once in all");
        fake_no_table = 0;
        RISCOS_DestroyWindowFramebuffer(&dev, &win);
    }
    printf("%s\n", fails ? "FAILURES" : "ALL CHECKS PASSED");
    return NULL;
}

int main(void)
{
    /* every allocation and the stack below 2 GB, as in harness.c */
    pthread_attr_t attr; pthread_t t; size_t size = 8 << 20; void *stack;
    mallopt(M_ARENA_MAX, 1); mallopt(M_MMAP_MAX, 0); mallopt(M_TOP_PAD, 64 << 20);
    stack = mmap((void *) 0x60000000, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (stack == MAP_FAILED) { perror("mmap"); return 2; }
    pthread_attr_init(&attr); pthread_attr_setstack(&attr, stack, size);
    pthread_create(&t, &attr, run, NULL); pthread_join(t, NULL);
    return fails != 0;
}
