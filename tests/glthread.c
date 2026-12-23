/*
 * glthread.c - EGL_CONTEXT_GL_THREAD_RISCOS (EGL_RISCOS_gl_thread): Mesa's
 * GL thread on a Multicore (MWC) worker core, asked for by the program.
 *
 * As a game does, all on the main thread: each frame has some work of its
 * own, then many small draws (two uniforms each; every other one with its
 * vertices in the program's memory, which the GL thread's upload buffers
 * carry), a vertex buffer written anew, and a swap. (Read back, or with
 * -t, a texture is written anew too: glTexSubImage2D from the program's
 * memory waits for the GL thread, as Mesa has it.) Three
 * contexts in turn: without a GL thread, with one, and with one and a third
 * colour buffer. For each:
 *   read     frames read back with glReadPixels and checked all over;
 *   window   frames shown (swap interval 0): the time of a frame, and what
 *            the draws and the swap took of the program's thread;
 *   screen   what each swap showed, read from the screen: this frame or,
 *            with the GL thread, one or two before it; and that a redraw
 *            keeps it.
 *
 * Usage: glthread [-n frames] [-d draws] [-w ms] [-t] [-v vertices] [-o file]
 *   -n 200 a phase; -d 1500 a frame; -w 5 ms of the program's own work
 *   -v 4: the vertices of each draw from the program's memory. Thousands make
 *   the program's thread and the GL thread both take buffers from the
 *   driver's cache all the time (whose lock didn't work before 20.3.5-34)
 * Needs the MWC module and UnixLib 5.0.3.13 or later for the thread;
 * without them the three are alike, and it says so.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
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

#define TASK 0x4B534154
#define W 640
#define H 480
#define X0 100                  /* the window's corner, OS units */
#define Y1 (300 + H * 2)

static FILE *out;
static int frames = 200, draws = 1500, own = 5, fails, handle, textures, texture_now, vertices = 4;
static EGLDisplay dpy;
static EGLSurface win;

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(out ? out : stdout, fmt, ap);
    va_end(ap);
    fflush(out ? out : stdout);
}

static double now_ms(void) { return hr_seconds() * 1000; }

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

static GLuint shader(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    return s;
}

static GLuint buf, tex, fbo, col, big;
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
    glGenBuffers(1, &buf);
    glGenBuffers(1, &big);
    glBindBuffer(GL_ARRAY_BUFFER, buf);
    glBufferData(GL_ARRAY_BUFFER, 100 * 32, NULL, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(0);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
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

/* frame n: squares, 20 across and 10 down, over and over, that cover it.
   Every one is grey at a level that changes each frame, from the texture
   (texture_now) or the colour, and their corners are written each frame: a stale texture, buffer or
   upload shows, as blue (the clear) or as another frame's level. */
static unsigned level(int n) { return 64 + (unsigned) n * 37 % 192; }

static void draw(int n)
{
    static unsigned char texels[64 * 64 * 4];
    static float v[100][8], *mine;
    static int white;
    const float c = texture_now ? 1 : level(n) / 255.0f;
    int i, k;
    if (!mine && !(mine = malloc(vertices * 2 * sizeof *mine))) return;
    if (texture_now || !white) {
        memset(texels, texture_now ? (int) level(n) : 255, sizeof texels);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, texels);
        white = !texture_now;
    }
    for (i = 0; i < 100; i++) {
        float s = n & 1 ? 1.0f : 1.5f;              /* (odd frames the exact size) */
        v[i][0] = -s; v[i][1] = -s; v[i][2] = s; v[i][3] = -s;
        v[i][4] = -s; v[i][5] = s;  v[i][6] = s; v[i][7] = s;
    }
    glBindBuffer(GL_ARRAY_BUFFER, buf);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof v, v);
    glViewport(0, 0, W, H);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    for (i = 0; i < draws; i++) {
        glUniform4f(u_xf, -0.95f + 0.1f * (i % 20), -0.9f + 0.2f * (i / 20 % 10), 0.05f, 0.1f);
        glUniform4f(u_col, c, c, c, 1);
        if (i & 1) {
            /* the vertices in the program's memory, changed after the call:
               it must have taken its copy */
            memcpy(mine, v[i % 100], sizeof v[0]);
            for (k = 8; k < vertices * 2; k++)      /* (the last one again: no more to draw) */
                mine[k] = mine[k - 2];
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, mine);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, vertices);
            memset(mine, 0, sizeof v[0]);
        } else {
            if (vertices > 4) {
                /* a buffer of the GL thread's own upload buffers' size, new
                   each time, so both threads take that size from the cache */
                glBindBuffer(GL_ARRAY_BUFFER, big);
                glBufferData(GL_ARRAY_BUFFER, 1024 * 1024, NULL, GL_STREAM_DRAW);
            }
            glBindBuffer(GL_ARRAY_BUFFER, buf);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
            glDrawArrays(GL_TRIANGLE_STRIP, i % 100 * 4, 4);
        }
    }
}

static int wrong(const unsigned char *p, int n)
{
    int i, bad = 0;
    for (i = 0; i < W * H; i++)
        if (abs((int) p[i * 4] - (int) level(n)) > 3 || abs((int) p[i * 4 + 2] - (int) level(n)) > 3)
            bad++;
    return bad;
}

static void own_work(void)
{
    static volatile unsigned x = 1;
    double end = now_ms() + own;
    unsigned y = x, i;
    while (now_ms() < end)
        for (i = 0; i < 5000; i++)
            y = y * 1664525u + 1013904223u;
    x = y;
}

static void poll_wimp(int n)
{
    static int block[64];
    _kernel_swi_regs r;
    while (n-- > 0) {
        r.r[0] = 0;
        r.r[1] = (int) block;
        if (_kernel_swi(Wimp_Poll, &r, &r))
            return;
        if (r.r[0] == 1)
            eglRedrawWindowRISCOS(dpy, block);
        else if (r.r[0] == 2) {
            r.r[1] = (int) block;
            _kernel_swi(Wimp_OpenWindow, &r, &r);
        }
    }
}

/* how many frames before n the window shows (0, 1 or 2), from four of its
   pixels; -1: none of them, or not the same all over */
static int eig[2], screen_h;
static int shown(int n)
{
    static const int px[4][2] = { { 5, 5 }, { W - 6, 5 }, { W / 2, H / 2 }, { 40, H - 6 } };
    int age, i;
    for (age = 0; age < 3 && age <= n; age++) {
        for (i = 0; i < 4; i++) {
            long long c = read_point((X0 >> eig[0]) + px[i][0], screen_h - (Y1 >> eig[1]) + px[i][1]);
            if (c < 0 || abs((int) (c & 255) - (int) level(n - age)) > 9 ||
                abs((int) (c >> 16 & 255) - (int) level(n - age)) > 9)
                break;
        }
        if (i == 4)
            return age;
    }
    return -1;
}

static int read_var(int v)
{
    _kernel_swi_regs r;
    r.r[0] = -1; r.r[1] = v;
    _kernel_swi(OS_ReadModeVariable, &r, &r);
    return r.r[2];
}

static void context(EGLConfig cfg, int thread)
{
    EGLint at[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_CONTEXT_GL_THREAD_RISCOS, thread, EGL_NONE };
    EGLContext c;
    EGLint got = 0;
    unsigned char *pixels = malloc(W * H * 4);
    double t0, td = 0, ts = 0, t;
    int i, bad = 0, ages[4] = { 0, 0, 0, 0 }, kept = 0;
    eglBindAPI(EGL_OPENGL_ES_API);
    if (!thread)
        at[2] = EGL_NONE;
    c = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, at);
    if (!pixels || c == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, win, win, c)) {
        say("no context (error %x)\n", eglGetError());
        fails++;
        free(pixels);
        return;
    }
    if (eglQueryContext(dpy, c, EGL_CONTEXT_GL_THREAD_RISCOS, &got) && got && !thread) {
        say("a GL thread nobody asked for (V3DM$GLThread?)\n");
        fails++;
    }
    if (thread)
        eglQueryContext(dpy, c, EGL_CONTEXT_GL_THREAD_RISCOS, &got);
    gl_setup();
    if (!thread)
        say("GL_RENDERER %s; %d draws a frame, %d ms of the program's own work\n",
            (const char *) glGetString(GL_RENDERER), draws, own);
    say("%s\n", !thread ? "no GL thread:" : !got ? "GL thread asked for: there is none here (no MWC, or its UnixLib):" :
        thread == 3 ? "GL thread, three colour buffers:" : "GL thread:");
    eglSwapInterval(dpy, 0);
    texture_now = 1;
    for (i = 0; i < 20; i++) {
        int b;
        draw(i);
        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        b = wrong(pixels, i);
        if (b) bad++;
    }
    say("  read     %d of 20 frames wrong\n", bad);
    if (bad) fails++;
    texture_now = textures;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    for (i = 0; i < 10; i++) { draw(i); eglSwapBuffers(dpy, win); }
    t0 = now_ms();
    for (i = 0; i < frames; i++) {
        own_work();
        t = now_ms();
        draw(i);
        td += now_ms() - t;
        t = now_ms();
        eglSwapBuffers(dpy, win);
        ts += now_ms() - t;
        if (i % 8 == 7) poll_wimp(1);
    }
    t = now_ms() - t0;
    say("  window   %6.2f ms a frame (%.1f fps): draws %.2f, swap %.2f\n", t / frames, frames * 1000 / t, td / frames, ts / frames);
    for (i = 0; i < 2; i++) { draw(i); eglSwapBuffers(dpy, win); }      /* (so there are two before) */
    for (i = 2; i < 62; i++) {
        int a;
        draw(i);
        eglSwapBuffers(dpy, win);
        a = shown(i);
        ages[a < 0 ? 3 : a]++;
        if (i % 10 == 9) {
            /* redrawn: the newest there is, not an older one */
            _kernel_swi_regs r;
            int k;
            r.r[0] = handle; r.r[1] = 0; r.r[2] = -H * 2; r.r[3] = W * 2; r.r[4] = 0;
            _kernel_swi(Wimp_ForceRedraw, &r, &r);
            poll_wimp(4);
            k = shown(i);
            if (k >= 0 && (a < 0 || k <= a)) kept++;
        }
    }
    say("  screen   of 60 swaps %d showed their own frame, %d the one before, %d two before, %d something else; "
        "%d of 6 redraws right\n", ages[0], ages[1], ages[2], ages[3], kept);
    if (ages[3] || kept != 6 || (!got && ages[2])) fails++;
    if (glGetError()) { say("  a GL error\n"); fails++; }
    glDeleteTextures(1, &tex);
    glDeleteTextures(1, &col);
    glDeleteFramebuffers(1, &fbo);
    glDeleteBuffers(1, &buf);
    glDeleteBuffers(1, &big);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, c);
    free(pixels);
}

int main(int argc, char **argv)
{
    static const int messages[] = { 0 };
    static const EGLint attrs[] = { EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
                                    EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE };
    static int wb[23], block[64];
    _kernel_swi_regs r;
    EGLConfig cfg;
    EGLint n = 0;
    const char *ext;
    int i, task;

    for (i = 1; i < argc; i++)
        if (!strcmp(argv[i], "-o") && i + 1 < argc) out = fopen(argv[++i], "w");
        else if (!strcmp(argv[i], "-n") && i + 1 < argc) frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-d") && i + 1 < argc) draws = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-t")) textures = 1;
        else if (!strcmp(argv[i], "-w") && i + 1 < argc) own = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-v") && i + 1 < argc) vertices = atoi(argv[++i]);
    if (frames < 1) frames = 1;
    if (vertices < 4) vertices = 4;
    if (draws < 200) draws = 200;               /* (they cover the frame) */

    r.r[0] = 380; r.r[1] = TASK; r.r[2] = (int) "GLThread"; r.r[3] = (int) messages;
    if (_kernel_swi(Wimp_Initialise, &r, &r) != NULL) { say("no desktop\n"); return 1; }
    task = r.r[1];
    eig[0] = read_var(4); eig[1] = read_var(5); screen_h = read_var(12) + 1;
    wb[0] = X0; wb[1] = Y1 - H * 2; wb[2] = X0 + W * 2; wb[3] = Y1;
    wb[6] = -1;
    wb[7] = (int) 0x87000002u;
    wb[8] = 7 | (2 << 8) | (7 << 16) | (7 << 24);
    wb[9] = 3 | (1 << 8) | (12 << 16);
    wb[11] = -H * 2; wb[12] = W * 2;
    wb[14] = 0x07000019;
    memcpy(&wb[18], "GLThread", 9);
    r.r[1] = (int) wb;
    if (_kernel_swi(Wimp_CreateWindow, &r, &r) != NULL) { say("no window\n"); return 1; }
    block[0] = handle = r.r[0];
    memcpy(&block[1], wb, 7 * sizeof(int));
    r.r[1] = (int) block;
    _kernel_swi(Wimp_OpenWindow, &r, &r);
    poll_wimp(3);

    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(dpy, NULL, NULL);
    ext = eglQueryString(dpy, EGL_EXTENSIONS);
    if (!eglChooseConfig(dpy, attrs, &cfg, 1, &n) || n < 1) { say("no config\n"); return 1; }
    win = eglCreateWindowSurface(dpy, cfg, handle, NULL);
    eglSurfaceAttrib(dpy, win, EGL_PRESENT_LATE_RISCOS, EGL_FALSE);     /* (the screen is read at once) */
    context(cfg, 0);
    if (ext && strstr(ext, "EGL_RISCOS_gl_thread")) {
        context(cfg, EGL_TRUE);
        context(cfg, 3);
    } else
        say("EGL_RISCOS_gl_thread isn't listed: no GPU library here, or an older one\n");
    say("%s\n", fails ? "FAIL" : "PASS");
    eglDestroySurface(dpy, win);
    eglTerminate(dpy);
    r.r[0] = task; r.r[1] = TASK;
    _kernel_swi(Wimp_CloseDown, &r, &r);
    if (out) fclose(out);
    return fails != 0;
}
