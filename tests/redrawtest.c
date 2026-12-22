/*
 * redrawtest.c - windows the GPU shows keep their picture when the Wimp
 * redraws them, whatever context is current then (20.3.5-33). Opens two
 * windows and, by forcing redraws and reading the screen (OS_ReadPoint):
 *   1. two contexts, one a window: the first window redrawn while the
 *      second's context is current;
 *   2. the context released: its window redrawn;
 *   3. that context then drawing the other window: the first redrawn;
 *   4. a redraw made by another thread, after its second swap;
 *   5. a swap with three damage rectangles;
 *   6. the context destroyed: its window redrawn.
 * and times swaps with the context released and made current every frame.
 * -nofill: windows with no background colour, so that the Wimp doesn't fill
 * them before each redraw. Results go to -o FILE. It takes a couple of seconds; no keys needed.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <kernel.h>
#include <swis.h>
#define EGL_EGLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <EGL/eglext_riscos.h>
#include <GL/gl.h>
#include "hrtime.h"

#define TASK 0x4B534154
#define W 300
#define H 200
#define BLUE  0xFF0000u         /* &BBGGRR */
#define RED   0x0000FFu
#define GREEN 0x00FF00u

static FILE *out;
static EGLDisplay dpy;
static EGLSurface surf[2];
static int handle[2], x0[2] = { 200, 900 }, y0 = 300, checks, fails, use_thread, redraws, no_fill;

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(out ? out : stdout, fmt, ap);
    va_end(ap);
    if (out) fflush(out);
}

/* the colour at a screen pixel (x, y from the top), as &BBGGRR; -1 if none */
static long long read_point(int x, int y)
{
    _kernel_swi_regs r;
    int xeig = 1, yeig = 1, h = 0;
    r.r[0] = -1; r.r[1] = 4; _kernel_swi(OS_ReadModeVariable, &r, &r); xeig = r.r[2];
    r.r[0] = -1; r.r[1] = 5; _kernel_swi(OS_ReadModeVariable, &r, &r); yeig = r.r[2];
    r.r[0] = -1; r.r[1] = 12; _kernel_swi(OS_ReadModeVariable, &r, &r); h = r.r[2] + 1;
    r.r[0] = x << xeig;
    r.r[1] = (h - 1 - y) << yeig;
    if (_kernel_swi(OS_ReadPoint, &r, &r) != NULL || r.r[4])
        return -1;
    return (long long) (unsigned) r.r[2] & 0xFFFFFF;    /* (without the alpha byte) */
}

/* whether a screen colour number is close to an &BBGGRR colour, in the
   current mode (true colour only: 16 or 32 bpp) */
static int colour_is(long long n, unsigned rgb)
{
    _kernel_swi_regs r;
    int l2;
    unsigned rr = rgb & 0xFF, gg = (rgb >> 8) & 0xFF, bb = (rgb >> 16) & 0xFF, R, G, B;
    r.r[0] = -1; r.r[1] = 9; _kernel_swi(OS_ReadModeVariable, &r, &r); l2 = r.r[2];
    if (n < 0) return 0;
    if (l2 == 5) {
        R = n & 0xFF; G = (n >> 8) & 0xFF; B = (n >> 16) & 0xFF;
        r.r[0] = -1; r.r[1] = 0; _kernel_swi(OS_ReadModeVariable, &r, &r);
        if (r.r[2] & 0x4000) { unsigned t = R; R = B; B = t; }      /* RGB order */
    } else if (l2 == 4) {
        r.r[0] = -1; r.r[1] = 0; _kernel_swi(OS_ReadModeVariable, &r, &r);
        if (r.r[2] & 0x80) {        /* 5:6:5 */
            R = (n & 31) << 3; G = ((n >> 5) & 63) << 2; B = ((n >> 11) & 31) << 3;
        } else {
            R = (n & 31) << 3; G = ((n >> 5) & 31) << 3; B = ((n >> 10) & 31) << 3;
        }
        if (r.r[2] & 0x4000) { unsigned t = R; R = B; B = t; }
    } else {
        return 0;
    }
    return abs((int) R - (int) rr) < 24 && abs((int) G - (int) gg) < 24 && abs((int) B - (int) bb) < 24;
}

static void *redraw_thread(void *block)
{
    eglRedrawWindowRISCOS(dpy, (int *) block);
    return NULL;
}

/* the Wimp's events until n null ones */
static void poll_wimp(int n)
{
    static int block[64];               /* (static: a thread uses it) */
    _kernel_swi_regs r;
    while (n > 0) {
        r.r[0] = 0;
        r.r[1] = (int) block;
        if (_kernel_swi(Wimp_Poll, &r, &r) != NULL)
            return;
        if (r.r[0] == 0) {
            n--;
        } else if (r.r[0] == 1) {
            redraws++;
            if (use_thread) {
                pthread_t t;
                pthread_create(&t, NULL, redraw_thread, block);
                pthread_join(t, NULL);
            } else {
                eglRedrawWindowRISCOS(dpy, block);
            }
        } else if (r.r[0] == 2) {
            r.r[1] = (int) block;
            _kernel_swi(Wimp_OpenWindow, &r, &r);
        } else if ((r.r[0] == 17 || r.r[0] == 18) && block[4] == 0) {
            exit(0);
        }
    }
}

/* window w redrawn by the Wimp, then its colour looked at in four places */
static void check(const char *what, int w, unsigned rgb)
{
    _kernel_swi_regs r;
    int i, sh, good = 0;
    long long c[4], mid;
    redraws = 0;
    r.r[0] = handle[w];
    r.r[1] = 0; r.r[2] = -H * 2; r.r[3] = W * 2; r.r[4] = 0;
    _kernel_swi(Wimp_ForceRedraw, &r, &r);
    poll_wimp(3);
    r.r[0] = -1; r.r[1] = 12;
    _kernel_swi(OS_ReadModeVariable, &r, &r);
    sh = r.r[2] + 1;
    for (i = 0; i < 4; i++) {
        c[i] = read_point(x0[w] / 2 + (i & 1 ? W - 10 : 10), sh - y0 / 2 - (i & 2 ? H - 10 : 10));
        good += colour_is(c[i], rgb);
    }
    mid = read_point(x0[w] / 2 + W / 2, sh - y0 / 2 - H / 2);
    checks++;
    if (good != 4 || !redraws)
        fails++;
    say("%s: %s (%d redraws, colours &%X &%X &%X &%X)\n", what, good == 4 && redraws ? "ok" : "FAIL", redraws,
        (unsigned) c[0], (unsigned) c[1], (unsigned) c[2], (unsigned) c[3]);
    if (good != 4) {                    /* was it only late? */
        double t = hr_seconds(), ms = 0;
        do {
            for (i = good = 0; i < 4; i++) {
                c[i] = read_point(x0[w] / 2 + (i & 1 ? W - 10 : 10), sh - y0 / 2 - (i & 2 ? H - 10 : 10));
                good += colour_is(c[i], rgb);
            }
            ms = 1000 * (hr_seconds() - t);
        } while (good != 4 && ms < 500);
        say("    the middle was %s; the corners %s %.2f ms later\n", colour_is(mid, rgb) ? "right" : "wrong",
            good == 4 ? "came right" : "were still wrong", ms);
    }
}

static void frame(int w, unsigned rgb)
{
    glClearColor((rgb & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, ((rgb >> 16) & 0xFF) / 255.0f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    eglSwapBuffers(dpy, surf[w]);
}

int main(int argc, char **argv)
{
    static const int messages[] = { 0 };
    const EGLint attrs[] = { EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
                             EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
    const EGLint damage[12] = { 0, 0, 20, 20, W / 2, H / 2, 20, 20, W - 20, H - 20, 20, 20 };
    int i, wb[23], block[64], task;
    _kernel_swi_regs r;
    EGLConfig cfg;
    EGLContext a, b;
    EGLint n, shown[2];
    double t;

    for (i = 1; i < argc; i++)
        if (!strcmp(argv[i], "-o") && i + 1 < argc)
            out = fopen(argv[++i], "w");
        else if (!strcmp(argv[i], "-nofill"))
            no_fill = 1;                /* the Wimp doesn't fill the windows' background first */
    r.r[0] = 380; r.r[1] = TASK; r.r[2] = (int) "RedrawTest"; r.r[3] = (int) messages;
    if (_kernel_swi(Wimp_Initialise, &r, &r) != NULL) { say("no desktop\n"); return 1; }
    task = r.r[1];
    for (i = 0; i < 2; i++) {
        memset(wb, 0, sizeof wb);
        wb[0] = x0[i]; wb[1] = y0; wb[2] = x0[i] + W * 2; wb[3] = y0 + H * 2;
        wb[6] = -1;
        wb[7] = (int) 0x87000002u;
        wb[8] = 7 | (2 << 8) | (7 << 16) | (7 << 24);           /* (black, where nothing is drawn) */
        wb[9] = 3 | (1 << 8) | (12 << 16);
        if (no_fill)
            wb[8] = (wb[8] & 0xFFFFFF) | 0xFF000000;
        wb[11] = -H * 2; wb[12] = W * 2;
        wb[14] = 0x07000019;
        memcpy(&wb[18], "RedrawTest", 11);
        r.r[1] = (int) wb;
        if (_kernel_swi(Wimp_CreateWindow, &r, &r) != NULL) { say("no window\n"); return 1; }
        block[0] = handle[i] = r.r[0];
        memcpy(&block[1], wb, 7 * sizeof(int));
        r.r[1] = (int) block;
        _kernel_swi(Wimp_OpenWindow, &r, &r);
    }
    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(dpy, NULL, NULL);
    eglBindAPI(EGL_OPENGL_API);
    if (!eglChooseConfig(dpy, attrs, &cfg, 1, &n) || n < 1) { say("no config\n"); return 1; }
    a = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    b = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    for (i = 0; i < 2; i++) {
        surf[i] = eglCreateWindowSurface(dpy, cfg, handle[i], NULL);
        /* waited for, whatever EGL$PresentLate says: the screen is read at once */
        eglSurfaceAttrib(dpy, surf[i], EGL_PRESENT_LATE_RISCOS, EGL_FALSE);
    }

    eglMakeCurrent(dpy, surf[0], surf[0], a);
    say("GL_RENDERER %s\n", (const char *) glGetString(GL_RENDERER));
    frame(0, BLUE); frame(0, BLUE);
    check("its own context current", 0, BLUE);
    eglMakeCurrent(dpy, surf[1], surf[1], b);
    frame(1, RED); frame(1, RED);
    eglQuerySurface(dpy, surf[0], EGL_PRESENT_RISCOS, &shown[0]);
    eglQuerySurface(dpy, surf[1], EGL_PRESENT_RISCOS, &shown[1]);
    say("shown by the GPU's present: %d %d\n", shown[0], shown[1]);
    check("1. two contexts: the first window, the second's context current", 0, BLUE);
    check("   and the second window", 1, RED);
    eglMakeCurrent(dpy, surf[0], surf[0], a);
    frame(0, GREEN);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    check("2. the context released", 0, GREEN);
    eglMakeCurrent(dpy, surf[1], surf[1], a);
    frame(1, BLUE);
    check("3. released, then drawing the other window: the first", 0, GREEN);
    check("   and the other", 1, BLUE);
    eglMakeCurrent(dpy, surf[0], surf[0], a);
    frame(0, RED);
    use_thread = 1;
    poll_wimp(1);
    r.r[0] = handle[0]; r.r[1] = 0; r.r[2] = -H * 2; r.r[3] = W * 2; r.r[4] = 0;
    _kernel_swi(Wimp_ForceRedraw, &r, &r);
    poll_wimp(3);                       /* (the first from there: from its next swap on it has the frame) */
    frame(0, RED);
    check("4. redrawn by another thread", 0, RED);
    use_thread = 0;
    {
        PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC swap =
            (PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC) eglGetProcAddress("eglSwapBuffersWithDamageKHR");
        glClearColor(0, 0, 1, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        t = hr_seconds();
        swap(dpy, surf[0], damage, 3);
        say("a swap with 3 damage rectangles: %.2f ms\n", 1000 * (hr_seconds() - t));
        check("5. after it, the whole window", 0, BLUE);
    }
    for (i = 0; i < 2; i++) {
        int k;
        eglSwapInterval(dpy, 0);
        t = hr_seconds();
        for (k = 0; k < 60; k++) {
            if (i) {
                eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
                eglMakeCurrent(dpy, surf[1], surf[1], a);
            } else if (!k) {
                eglMakeCurrent(dpy, surf[1], surf[1], a);
                eglSwapInterval(dpy, 0);
            }
            frame(1, RED);
        }
        say("%s: %.2f ms a frame\n", i ? "released every frame" : "kept current", 1000 * (hr_seconds() - t) / 60);
    }
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, a);
    check("6. its context destroyed", 1, RED);
    say("%d checks, %d failures: %s\n", checks, fails, fails ? "FAIL" : "PASS");
    for (i = 0; i < 2; i++)
        eglDestroySurface(dpy, surf[i]);
    eglDestroyContext(dpy, b);
    eglTerminate(dpy);
    r.r[0] = task; r.r[1] = TASK;
    _kernel_swi(Wimp_CloseDown, &r, &r);
    if (out) fclose(out);
    return fails != 0;
}
