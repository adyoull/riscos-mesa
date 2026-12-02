/* ctxbench: what a GPU context's everyday operations cost the CPU on
   riscos-mesa, as a web browser engine's graphics library uses them: GL calls (one
   thread, then with a second thread drawing in a shared context),
   eglMakeCurrent, glFlush, small FBO draws, a compositor-sized frame, and
   EGL fences. A mixed program: build against the devkit with
   -lEGL -lOSMesa -lMesaGPU -lpthread; ctxbench [results file [-s]]: it
   stops at once when the context isn't on the GPU, unless -s.
   Copyright (c) 2026 Andrew Youll. MIT licence. */
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>

static EGLDisplay dpy;
static EGLConfig cfg;
static EGLContext ctx_a, ctx_b;
static EGLSurface pb_a, pb_b;
static volatile int worker_run, worker_ready;
static FILE *out;
static volatile int spin_run;
static volatile unsigned long spin_count;

/* a thread with CPU work and no GL: how much of the core it gets while
   the main thread waits for the GPU (V3DM$WaitSlice) */
static void *spinner(void *arg)
{
    (void) arg;
    while (spin_run)
        spin_count++;
    return NULL;
}

static double now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static GLuint prog, fbo, tex;

static GLuint shader(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    return s;
}

static void setup_draw(void)
{
    static const char *vs = "attribute vec2 p; void main(){ gl_Position = vec4(p, 0.0, 1.0); }";
    static const char *fs = "precision mediump float; uniform vec4 c; void main(){ gl_FragColor = c; }";
    prog = glCreateProgram();
    glAttachShader(prog, shader(GL_VERTEX_SHADER, vs));
    glAttachShader(prog, shader(GL_FRAGMENT_SHADER, fs));
    glBindAttribLocation(prog, 0, "p");
    glLinkProgram(prog);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
}

static void draw_tile(int i)
{
    static const float quad[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, 256, 256);
    glClearColor((i & 1) * 1.0f, 0.5f, 0.2f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(prog);
    glUniform4f(glGetUniformLocation(prog, "c"), 0.1f * (i % 10), 0.3f, 0.6f, 1.0f);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
    glEnableVertexAttribArray(0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* a compositor-like frame: a 1536x921 framebuffer object, cleared, three
   textured full-size quads blended over it, then glFinish: ms a frame */
static GLuint cprog, cfbo, ctex, csrc;
static void setup_comp(void)
{
    static const char *vs = "attribute vec2 p; varying vec2 t; void main(){ t = p * 0.5 + 0.5; gl_Position = vec4(p, 0.0, 1.0); }";
    static const char *fs = "precision mediump float; varying vec2 t; uniform sampler2D s; void main(){ gl_FragColor = texture2D(s, t) * 0.5; }";
    cprog = glCreateProgram();
    glAttachShader(cprog, shader(GL_VERTEX_SHADER, vs));
    glAttachShader(cprog, shader(GL_FRAGMENT_SHADER, fs));
    glBindAttribLocation(cprog, 0, "p");
    glLinkProgram(cprog);
    glGenTextures(1, &ctex);
    glBindTexture(GL_TEXTURE_2D, ctex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1536, 921, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glGenFramebuffers(1, &cfbo);
    glBindFramebuffer(GL_FRAMEBUFFER, cfbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ctex, 0);
    csrc = tex;                         /* the 256x256 tile texture, stretched */
}

static double comp_frames_ms(int n)
{
    static const float quad[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    double t0 = now_us();
    int i, k;
    for (i = 0; i < n; i++) {
        glBindFramebuffer(GL_FRAMEBUFFER, cfbo);
        glViewport(0, 0, 1536, 921);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glUseProgram(cprog);
        glBindTexture(GL_TEXTURE_2D, csrc);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
        glEnableVertexAttribArray(0);
        for (k = 0; k < 3; k++)
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDisable(GL_BLEND);
        glFinish();
    }
    return (now_us() - t0) / 1000.0 / n;
}

static double calls_ns(int n)
{
    double t0 = now_us();
    int i;
    for (i = 0; i < n; i++) {
        glEnable(GL_BLEND);
        glDisable(GL_BLEND);
    }
    return (now_us() - t0) * 1000.0 / (2.0 * n);
}

static void *worker(void *arg)
{
    (void) arg;
    eglMakeCurrent(dpy, pb_b, pb_b, ctx_b);
    worker_ready = 1;
    while (worker_run) {
        glEnable(GL_BLEND);
        glDisable(GL_BLEND);
        sched_yield();
    }
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    return NULL;
}

int main(int argc, char **argv)
{
    static const EGLint cfg_attr[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE };
    static const EGLint pb_attr[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
    static const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    PFNEGLCREATESYNCKHRPROC create_sync;
    PFNEGLCLIENTWAITSYNCKHRPROC client_wait;
    PFNEGLDESTROYSYNCKHRPROC destroy_sync;
    PFNEGLWAITSYNCKHRPROC server_wait;
    pthread_t th;
    EGLint n = 0;
    double t0, t;
    int i;
    out = argc > 1 ? fopen(argv[1], "w") : stdout;
    if (!out) out = stdout;
    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(dpy, NULL, NULL) || !eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || n < 1) {
        fprintf(out, "no config\n");
        return 1;
    }
    eglBindAPI(EGL_OPENGL_ES_API);
    pb_a = eglCreatePbufferSurface(dpy, cfg, pb_attr);
    pb_b = eglCreatePbufferSurface(dpy, cfg, pb_attr);
    ctx_a = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
    ctx_b = eglCreateContext(dpy, cfg, ctx_a, ctx_attr);
    if (!ctx_a || !ctx_b || !eglMakeCurrent(dpy, pb_a, pb_a, ctx_a)) {
        fprintf(out, "no contexts\n");
        return 1;
    }
    create_sync = (PFNEGLCREATESYNCKHRPROC) eglGetProcAddress("eglCreateSyncKHR");
    client_wait = (PFNEGLCLIENTWAITSYNCKHRPROC) eglGetProcAddress("eglClientWaitSyncKHR");
    destroy_sync = (PFNEGLDESTROYSYNCKHRPROC) eglGetProcAddress("eglDestroySyncKHR");
    server_wait = (PFNEGLWAITSYNCKHRPROC) eglGetProcAddress("eglWaitSyncKHR");
    fprintf(out, "ctxbench: %s / %s\n", (const char *) glGetString(GL_RENDERER), (const char *) glGetString(GL_VERSION));
    if (strstr((const char *) glGetString(GL_RENDERER), "OffScreen") && !(argc > 2 && !strcmp(argv[2], "-s"))) {
        /* in software it measures nothing useful and takes minutes, holding
           the desktop if run single-tasking (2 Dec 2026): stop, unless -s */
        fprintf(out, "not on the GPU: stopped (add -s after the results file to run in software)\n");
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglTerminate(dpy);
        return 2;
    }
    setup_draw();
    setup_comp();
    glFinish();
    fprintf(out, "compositor frame (1536x921, 3 blended quads) + glFinish, one context: %.2f ms\n", comp_frames_ms(50));

    fprintf(out, "GL call (glEnable/glDisable), one thread: %.0f ns\n", calls_ns(100000));

    t0 = now_us();
    for (i = 0; i < 1000; i++) {
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglMakeCurrent(dpy, pb_a, pb_a, ctx_a);
    }
    fprintf(out, "eglMakeCurrent release + make: %.1f us a pair\n", (now_us() - t0) / 1000);

    t0 = now_us();
    for (i = 0; i < 1000; i++)
        glFlush();
    fprintf(out, "glFlush with nothing to do: %.1f us\n", (now_us() - t0) / 1000);

    t0 = now_us();
    for (i = 0; i < 200; i++) {
        draw_tile(i);
        glFlush();
    }
    glFinish();
    fprintf(out, "tile (256x256 clear + quad) + glFlush, then one glFinish: %.1f us a tile\n", (now_us() - t0) / 200);

    t0 = now_us();
    for (i = 0; i < 200; i++) {
        draw_tile(i);
        glFinish();
    }
    fprintf(out, "tile + glFinish: %.1f us a tile\n", (now_us() - t0) / 200);

    if (create_sync && client_wait && destroy_sync) {
        double cs = 0, cw = 0, sw = 0;
        for (i = 0; i < 200; i++) {
            EGLSyncKHR s;
            draw_tile(i);
            t = now_us();
            s = create_sync(dpy, EGL_SYNC_FENCE_KHR, NULL);
            cs += now_us() - t;
            t = now_us();
            if (server_wait)
                server_wait(dpy, s, 0);
            sw += now_us() - t;
            t = now_us();
            client_wait(dpy, s, EGL_SYNC_FLUSH_COMMANDS_BIT_KHR, EGL_FOREVER_KHR);
            cw += now_us() - t;
            destroy_sync(dpy, s);
        }
        fprintf(out, "tile then EGL fence: create %.1f us, server wait %.1f us, client wait %.1f us\n",
                cs / 200, sw / 200, cw / 200);
    }

    {
        /* the spinner alone for 1 s, then during 50 GPU-bound frames */
        pthread_t sp;
        unsigned long c0;
        double alone, during, ms;
        spin_run = 1;
        pthread_create(&sp, NULL, spinner, NULL);
        t0 = now_us();
        c0 = spin_count;
        while (now_us() - t0 < 1000000)
            sched_yield();
        alone = (spin_count - c0) / ((now_us() - t0) / 1e6);
        t0 = now_us();
        c0 = spin_count;
        ms = comp_frames_ms(50);
        during = (spin_count - c0) / ((now_us() - t0) / 1e6);
        spin_run = 0;
        pthread_join(sp, NULL);
        fprintf(out, "another thread's CPU work while frames wait for the GPU (%.2f ms a frame): "
                "%.0f%% of its rate with the main thread idle\n", ms, alone > 0 ? 100 * during / alone : 0);
    }

    worker_run = 1;
    pthread_create(&th, NULL, worker, NULL);
    while (!worker_ready)
        sched_yield();
    fprintf(out, "GL call, with a second thread drawing in a shared context: %.0f ns\n", calls_ns(100000));
    fprintf(out, "compositor frame, a shared context current in another thread: %.2f ms\n", comp_frames_ms(50));
    t0 = now_us();
    for (i = 0; i < 200; i++) {
        draw_tile(i);
        glFlush();
    }
    glFinish();
    fprintf(out, "tile + glFlush, two threads: %.1f us a tile\n", (now_us() - t0) / 200);
    worker_run = 0;
    pthread_join(th, NULL);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglTerminate(dpy);
    fprintf(out, "done\n");
    return 0;
}
