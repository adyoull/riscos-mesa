/*
 * exitswap.c - swaps made while the program exits (20.3.5-39). A function
 * given to atexit before OpenGL started runs after Mesa has stopped its GL
 * thread: a swap there waited for that thread for ever.
 *
 *   exitswap [-o file]            (with *Set V3DM$GLThread 1)
 *
 * Draws 10 frames in a window and calls exit(); its atexit function draws
 * and swaps 3 more. "done" at the end of the results: nothing hung. (With
 * the fault the desktop stops: Alt-Break.)
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <kernel.h>
#include <swis.h>
#include <EGL/egl.h>
#include <GL/gl.h>
#include "hrtime.h"

#define TASK 0x4B534154
static FILE *out;
static EGLDisplay dpy;
static EGLSurface surf;

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(out ? out : stdout, fmt, ap);
    va_end(ap);
    if (out) fflush(out);
}

static void frame(float r)
{
    glClearColor(r, 0, 1 - r, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_TRIANGLES);
    glVertex2f(-1, -1); glVertex2f(1, -1); glVertex2f(0, 1);
    glEnd();
}

static int started, bad;

static void at_exit(void)
{
    int i;
    for (i = 0; i < 3; i++) {
        double t = hr_seconds();
        say("in atexit, swap %d...", i + 1);
        frame(1);
        bad += !eglSwapBuffers(dpy, surf);
        say(" %.1f ms\n", 1000 * (hr_seconds() - t));
    }
    say(started && !bad ? "done\n" : "FAIL: %d swaps refused\n", bad);
}

int main(int argc, char **argv)
{
    static int wb[32], block[64], messages[1];
    static const EGLint attrs[] = { EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
                                    EGL_RED_SIZE, 8, EGL_NONE };
    _kernel_swi_regs r;
    EGLConfig cfg;
    EGLContext c;
    EGLint n;
    int i;

    if (argc > 2 && !strcmp(argv[1], "-o"))
        out = fopen(argv[2], "w");
    atexit(at_exit);
    r.r[0] = 380; r.r[1] = TASK; r.r[2] = (int) "ExitSwap"; r.r[3] = (int) messages;
    if (_kernel_swi(Wimp_Initialise, &r, &r) != NULL) { say("no desktop\n"); return 1; }
    wb[0] = 200; wb[1] = 300; wb[2] = 800; wb[3] = 700;
    wb[6] = -1;
    wb[7] = (int) 0x87000002u;
    wb[8] = 7 | (2 << 8) | (7 << 16) | (7 << 24);
    wb[9] = 3 | (1 << 8) | (12 << 16);
    wb[11] = -400; wb[12] = 600;
    wb[14] = 0x07000019;
    memcpy(&wb[18], "ExitSwap", 9);
    r.r[1] = (int) wb;
    if (_kernel_swi(Wimp_CreateWindow, &r, &r) != NULL) { say("no window\n"); return 1; }
    block[0] = r.r[0];
    memcpy(&block[1], wb, 7 * sizeof(int));
    i = block[0];
    r.r[1] = (int) block;
    _kernel_swi(Wimp_OpenWindow, &r, &r);

    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(dpy, NULL, NULL);
    eglBindAPI(EGL_OPENGL_API);
    if (!eglChooseConfig(dpy, attrs, &cfg, 1, &n) || n < 1) { say("no config\n"); return 1; }
    c = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    surf = eglCreateWindowSurface(dpy, cfg, i, NULL);
    if (!c || !surf || !eglMakeCurrent(dpy, surf, surf, c)) { say("no context\n"); return 1; }
    started = 1;
    say("GL_RENDERER %s; V3DM$GLThread %s\n", (const char *) glGetString(GL_RENDERER),
        getenv("V3DM$GLThread") ? getenv("V3DM$GLThread") : "(unset)");
    for (i = 0; i < 10; i++) {
        frame(i / 10.0f);
        bad += !eglSwapBuffers(dpy, surf);
        r.r[0] = 0;
        r.r[1] = (int) block;
        _kernel_swi(Wimp_Poll, &r, &r);
    }
    say("10 frames shown; exit\n");
    exit(0);
}
