/*
 * workergl.c - OpenGL drawn by a thread on a Multicore (MWC) worker core,
 * while the main thread runs the desktop: how long frames take, how much
 * of core 0 is left, and whether the pictures are right.
 *
 * The GL thread draws 640x480 frames of 200 small draws, each frame with a
 * vertex buffer and a texture written anew:
 *   fence    into a framebuffer object, each frame's EGL fence waited for;
 *   finish   the same with glFinish;
 *   read     the same with the whole frame read back and checked;
 *   window   into a window, with eglSwapBuffers (interval 0).
 * The main thread calls Wimp_Poll and between polls does a fixed piece of
 * work, counted: the count against the same time with no GL thread is the
 * share of core 0 left to it.
 *
 * Usage: workergl [-n frames] [-0] [-o file]
 *   -n 200   frames a phase; -0: the GL thread stays on core 0
 * Settings to compare: V3DM$Fences 0 and V3DM$PollWaits 0 (as 20.3.5-33);
 * V3DM$Stats 1 counts the requests made from workers. Needs the MWC module
 * and UnixLib 5.0.3.13 or later (riscos-crossdev 1.15) for a worker core.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <kernel.h>
#include <swis.h>
#define EGL_EGLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <EGL/eglext_riscos.h>
#include <GLES2/gl2.h>
#include "hrtime.h"

extern int pthread_attr_setmwc_np(pthread_attr_t *attr, int on) __attribute__((weak));

#define TASK 0x4B534154
#define W 640
#define H 480
#define DRAWS 200

static FILE *out;
static int frames = 200, stay, handle, fails;
static EGLDisplay dpy;
static EGLConfig cfg;
static EGLSurface win;
static volatile int phase = -1, finished;       /* the GL thread's */
static volatile unsigned work;                  /* the main thread's */

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(out ? out : stdout, fmt, ap);
    va_end(ap);
    fflush(out ? out : stdout);
}

/* ms, from MWC's counter (no trip to core 0 from a worker) */
static int mwc_counter;
static double now_ms(void)
{
    _kernel_swi_regs r;
    if (mwc_counter && !_kernel_swi(mwc_counter, &r, &r) && r.r[2])
        return ((double) (unsigned) r.r[1] * 4294967296.0 + (unsigned) r.r[0]) * 1000 / (unsigned) r.r[2];
    return hr_seconds() * 1000;
}

static int on_worker(void)
{
    unsigned v;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(v));
    return v != 0;
}

static GLuint shader(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    return s;
}

static GLuint buf[2], tex, fbo, col;
static GLint u_xf, u_col;

static void gl_setup(void)
{
    static const char vs[] = "attribute vec2 p; uniform vec4 xf; varying vec2 t;\n"
        "void main() { t = p * 0.5 + 0.5; gl_Position = vec4(p * xf.zw + xf.xy, 0.0, 1.0); }\n";
    static const char fs[] = "precision mediump float; uniform vec4 c; uniform sampler2D s; varying vec2 t;\n"
        "void main() { gl_FragColor = c * texture2D(s, t); }\n";
    GLuint p = glCreateProgram();
    glAttachShader(p, shader(GL_VERTEX_SHADER, vs));
    glAttachShader(p, shader(GL_FRAGMENT_SHADER, fs));
    glBindAttribLocation(p, 0, "p");
    glLinkProgram(p);
    glUseProgram(p);
    u_xf = glGetUniformLocation(p, "xf");
    u_col = glGetUniformLocation(p, "c");
    glGenBuffers(1, buf);
    glBindBuffer(GL_ARRAY_BUFFER, buf[0]);
    glBufferData(GL_ARRAY_BUFFER, DRAWS * 32, NULL, GL_DYNAMIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnableVertexAttribArray(0);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenRenderbuffers(1, &col);
    glBindRenderbuffer(GL_RENDERBUFFER, col);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA4, W, H);
    glDeleteRenderbuffers(1, &col);
    /* (a texture: RGBA8 on every driver) */
    glGenTextures(1, &col);
    glBindTexture(GL_TEXTURE_2D, col);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, col, 0);
    glBindTexture(GL_TEXTURE_2D, tex);
}

/* frame n: 200 squares, 20 across and 10 down, that cover it. The texture
   is white but for a grey level that changes each frame, and the squares'
   corners are written each frame: a stale buffer or texture shows. */
static unsigned level(int n) { return 64 + (unsigned) n * 37 % 192; }

static void draw(int n)
{
    static unsigned char texels[64 * 64 * 4];
    static float v[DRAWS][8];
    int i;
    memset(texels, (int) level(n), sizeof texels);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    for (i = 0; i < DRAWS; i++) {
        float s = n & 1 ? 1.0f : 1.5f;              /* (odd frames the exact size) */
        v[i][0] = -s; v[i][1] = -s; v[i][2] = s; v[i][3] = -s;
        v[i][4] = -s; v[i][5] = s;  v[i][6] = s; v[i][7] = s;
    }
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof v, v);
    glViewport(0, 0, W, H);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    for (i = 0; i < DRAWS; i++) {
        glUniform4f(u_xf, -0.95f + 0.1f * (i % 20), -0.9f + 0.2f * (i / 20), 0.05f, 0.1f);
        glUniform4f(u_col, 1, (i % 20) / 20.0f, 0, 1);
        glDrawArrays(GL_TRIANGLE_STRIP, i * 4, 4);
    }
}

/* pixels wrong in the frame read back (the red channel is the level all over) */
static int wrong(const unsigned char *p, int n)
{
    int i, bad = 0;
    for (i = 0; i < W * H; i++)
        if (abs((int) p[i * 4] - (int) level(n)) > 3)
            bad++;
    return bad;
}

static void *gl_thread(void *arg)
{
    static const char *const names[4] = { "fence", "finish", "read", "window" };
    static const EGLint es2[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    unsigned char *pixels = malloc(W * H * 4);
    EGLContext c;
    int ph, i;
    (void) arg;
    eglBindAPI(EGL_OPENGL_ES_API);
    c = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, es2);
    if (!eglMakeCurrent(dpy, win, win, c)) {
        say("no context (error %x)\n", eglGetError());
        fails++;
        finished = 1;
        return NULL;
    }
    gl_setup();
    say("GL_RENDERER %s; the GL thread is on %s\n", (const char *) glGetString(GL_RENDERER),
        on_worker() ? "a worker core" : "core 0");
    for (i = 0; i < 20; i++) { draw(i); glFinish(); }   /* (shaders made, caches warm) */
    eglSwapInterval(dpy, 0);
    for (ph = 0; ph < 4; ph++) {
        double t0, t, last, worst = 0, sum = 0, cpu = 0;
        int bad = 0, badf = 0;
        unsigned w0;
        glBindFramebuffer(GL_FRAMEBUFFER, ph == 3 ? 0 : fbo);
        phase = ph;
        w0 = work;
        t0 = last = now_ms();
        for (i = 0; i < frames; i++) {
            draw(i);
            cpu += now_ms() - last;
            if (ph == 0) {
                EGLSyncKHR s = eglCreateSyncKHR(dpy, EGL_SYNC_FENCE_KHR, NULL);
                eglClientWaitSyncKHR(dpy, s, EGL_SYNC_FLUSH_COMMANDS_BIT_KHR, EGL_FOREVER_KHR);
                eglDestroySyncKHR(dpy, s);
            } else if (ph == 1) {
                glFinish();
            } else if (ph == 2) {
                int b;
                glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
                b = wrong(pixels, i);
                bad += b;
                badf += b != 0;
            } else {
                eglSwapBuffers(dpy, win);
            }
            t = now_ms();
            if (t - last > worst) worst = t - last;
            sum += t - last;
            last = t;
        }
        t = now_ms() - t0;
        say("%-7s %6.2f ms a frame (%.2f of it drawing calls), longest %6.2f; core 0 did %.0f pieces of work a second",
            names[ph], sum / frames, cpu / frames, worst, (work - w0) * 1000.0 / t);
        if (ph == 2) say("; %d frames wrong (%d pixels)", badf, bad);
        say("\n");
        if (badf || glGetError()) fails++;
    }
    phase = -1;
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, c);
    free(pixels);
    finished = 1;
    return NULL;
}

static void piece_of_work(void)                 /* a fraction of a millisecond */
{
    static volatile unsigned x = 1;
    unsigned y = x;
    int i;
    for (i = 0; i < 50000; i++)
        y = y * 1664525u + 1013904223u;
    x = y;
    work++;
}

/* one Wimp_Poll, then 4 pieces of work */
static void poll_wimp(void)
{
    static int block[64];
    _kernel_swi_regs r;
    int i;
    r.r[0] = 0;
    r.r[1] = (int) block;
    if (_kernel_swi(Wimp_Poll, &r, &r) == NULL) {
        if (r.r[0] == 1)
            eglRedrawWindowRISCOS(dpy, block);
        else if (r.r[0] == 2) {
            r.r[1] = (int) block;
            _kernel_swi(Wimp_OpenWindow, &r, &r);
        }
    }
    for (i = 0; i < 4; i++)
        piece_of_work();
}

int main(int argc, char **argv)
{
    static const int messages[] = { 0 };
    static const EGLint attrs[] = { EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
                                    EGL_ALPHA_SIZE, 8, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE };
    _kernel_swi_regs r;
    pthread_attr_t at;
    pthread_t t;
    int i, wb[23], block[64], task;
    EGLint n = 0;
    double t0, longest = 0, last;

    for (i = 1; i < argc; i++)
        if (!strcmp(argv[i], "-o") && i + 1 < argc) out = fopen(argv[++i], "w");
        else if (!strcmp(argv[i], "-n") && i + 1 < argc) frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-0")) stay = 1;
    r.r[1] = (int) "MWC_ReadCounter";
    if (_kernel_swi(OS_SWINumberFromString, &r, &r) == NULL) mwc_counter = r.r[0] & ~0x20000;
    else say("the MWC module isn't loaded\n");

    r.r[0] = 380; r.r[1] = TASK; r.r[2] = (int) "WorkerGL"; r.r[3] = (int) messages;
    if (_kernel_swi(Wimp_Initialise, &r, &r) != NULL) { say("no desktop\n"); return 1; }
    task = r.r[1];
    memset(wb, 0, sizeof wb);
    wb[0] = 100; wb[1] = 300; wb[2] = 100 + W * 2; wb[3] = 300 + H * 2;
    wb[6] = -1;
    wb[7] = (int) 0x87000002u;
    wb[8] = 7 | (2 << 8) | (7 << 16) | (7 << 24);
    wb[9] = 3 | (1 << 8) | (12 << 16);
    wb[11] = -H * 2; wb[12] = W * 2;
    wb[14] = 0x07000019;
    memcpy(&wb[18], "WorkerGL", 9);
    r.r[1] = (int) wb;
    if (_kernel_swi(Wimp_CreateWindow, &r, &r) != NULL) { say("no window\n"); return 1; }
    block[0] = handle = r.r[0];
    memcpy(&block[1], wb, 7 * sizeof(int));
    r.r[1] = (int) block;
    _kernel_swi(Wimp_OpenWindow, &r, &r);

    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(dpy, NULL, NULL);
    if (!eglChooseConfig(dpy, attrs, &cfg, 1, &n) || n < 1) { say("no config\n"); return 1; }
    win = eglCreateWindowSurface(dpy, cfg, handle, NULL);

    t0 = now_ms();
    while (now_ms() - t0 < 1000) poll_wimp();
    say("with no GL thread core 0 does %.0f pieces of work a second\n", work * 1000.0 / (now_ms() - t0));

    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 1024 * 1024);
    if (!stay && pthread_attr_setmwc_np) pthread_attr_setmwc_np(&at, 1);
    if (pthread_create(&t, &at, gl_thread, NULL)) { say("no thread\n"); return 1; }
    last = now_ms();
    while (!finished) {
        double x;
        poll_wimp();
        x = now_ms();
        if (phase >= 0 && x - last > longest) longest = x - last;
        last = x;
    }
    pthread_join(t, NULL);
    say("the main thread's longest turn (a poll and 4 pieces of work): %.1f ms\n%s\n", longest, fails ? "FAIL" : "PASS");
    eglDestroySurface(dpy, win);
    eglTerminate(dpy);
    r.r[0] = task; r.r[1] = TASK;
    _kernel_swi(Wimp_CloseDown, &r, &r);
    if (out) fclose(out);
    return fails != 0;
}
