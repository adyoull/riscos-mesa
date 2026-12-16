/*
 * regdraw - a GPU draw load like a game's, with the main thread's registers
 * and condition flags checked between the draws, while worker threads (on
 * Multicore (MWC) worker cores where UnixLib and MWC allow) make SWIs that
 * core 0 runs for them.
 *
 * Made for Multicore's question after 0 A.D.'s ARMX6 crashes (Dec 2026):
 * the main thread's registers or flags changed between two instructions in
 * Mesa's draw code, only with threads on the worker cores. MWC's own tests
 * (MWCTest33-38) pass without the GPU; this puts real GPU submits and waits
 * (EtnaRender or V3DRender, through libMesaGPU) on core 0 beside them.
 *
 * Each frame:
 *   - the main thread wakes the workers (a condition variable, as a
 *     game's task pool), each of which makes -j SWIs (OS_ReadMonotonicTime,
 *     and every 4th job a file opened, read and closed) and reports done;
 *   - the main thread draws -d small draws (a uniform and glDrawArrays
 *     each, alternating between one and two vertex buffers), and after
 *     every -b draws runs -c register checks;
 *   - halfway through the frame it waits for the workers (as a game waits
 *     for its pathfinder), then draws the rest, and swaps.
 * A register check sets r0-r12 and lr to a pattern and the flags (N Z C V)
 * to one of 5 patterns, runs 256 instructions that touch none of them, and
 * compares all 15 with what was set. A difference is reported with the
 * value seen and whose pattern value it is, if any.
 *
 * Usage: regdraw [-t secs] [-w workers] [-j swis] [-d draws] [-b batch]
 *                [-c checks] [-m blocks] [-f file] [-o results] [-s] [-1]
 *   -t 120    seconds to run (full screen)
 *   -w 3      worker threads (0: none); -1: workers on core 0 (no MWC)
 *   -j 40     SWIs per worker job
 *   -d 2500   draws a frame; -b 25: draws between checks; -c 4 checks
 *   -f file   the file the workers read (default: the program itself)
 *   -m 0      heap blocks each worker job (and the main thread, each check
 *             batch) mallocs, fills, checks and frees: the allocator shared
 *             between core 0 and the workers, as a game's pathfinder uses it
 *   -o file   write the summary there (then nothing goes to stdout or
 *             stderr, so the desktop opens no command window); -s: stop at
 *             the first difference
 * It's a Wimp task when started in the desktop (as glestest -f), and gives
 * the desktop back at the end: the screen mode is selected again, so the
 * display shows the desktop's screen whatever the full screen present left.
 * Link: -lEGL -lOSMesa -lMesaGPU (mixed), -lm. Needs UnixLib 5.0.3.13 or
 * later (riscos-crossdev 1.15) for the workers to go on MWC cores; with an
 * older UnixLib they run on core 0 and the summary says so.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <pthread.h>
#include <kernel.h>
#include <swis.h>
#define EGL_EGLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext_riscos.h>
#include <GLES2/gl2.h>
#include "hrtime.h"

/* UnixLib 5.0.3.13 and later: a thread asks for an MWC worker core */
extern int pthread_attr_setmwc_np(pthread_attr_t *attr, int on) __attribute__((weak));

/* ---- the register check (ARM code) ---- */

/* regcheck_once(seed, out, flags): sets r0-r12 and lr to seed + n *
   0x01010101 (n = register number, lr = 14), the flags to flags (bits
   31-28), runs 256 nops, then stores r0-r12, lr and the APSR in out[0..14]. */
void regcheck_once(unsigned seed, unsigned *out, unsigned flags);
__asm__(
    "    .text\n"
    "    .arm\n"
    "    .align 2\n"
    "    .global regcheck_once\n"
    "    .type regcheck_once, %function\n"
    "regcheck_once:\n"
    "    push  {r4-r11, lr}\n"
    "    push  {r1}\n"                      /* out, at [sp] */
    "    msr   APSR_nzcvq, r2\n"            /* the flags pattern */
    "    ldr   r3, =0x01010101\n"
    "    add   r1, r0, r3\n"
    "    add   r2, r1, r3\n"
    "    add   r4, r2, r3, lsl #1\n"
    "    add   r5, r4, r3\n"
    "    add   r6, r5, r3\n"
    "    add   r7, r6, r3\n"
    "    add   r8, r7, r3\n"
    "    add   r9, r8, r3\n"
    "    add   r10, r9, r3\n"
    "    add   r11, r10, r3\n"
    "    add   r12, r11, r3\n"
    "    add   lr, r12, r3, lsl #1\n"
    "    add   r3, r2, r3\n"                /* (r3 last: it held the step) */
    "    .rept 256\n"
    "    nop\n"
    "    .endr\n"
    "    push  {r0-r12, lr}\n"              /* 14 words */
    "    mrs   r0, APSR\n"
    "    ldr   r1, [sp, #56]\n"             /* out */
    "    mov   r2, sp\n"
    "    ldmia r2!, {r3-r9}\n"
    "    stmia r1!, {r3-r9}\n"
    "    ldmia r2!, {r3-r9}\n"
    "    stmia r1!, {r3-r9}\n"
    "    str   r0, [r1]\n"
    "    add   sp, sp, #60\n"
    "    pop   {r4-r11, pc}\n"
    "    .ltorg\n"
    "    .size regcheck_once, . - regcheck_once\n"
);

static const unsigned flag_patterns[5] = { 0x00000000, 0xF0000000, 0xA0000000, 0x50000000, 0x60000000 };
static unsigned long long checks, bad_checks;
static int stop_at_first;
static char report[4096];
static FILE *outf;

static pthread_mutex_t say_lock = PTHREAD_MUTEX_INITIALIZER;

static void say(const char *fmt, ...)     /* (the workers report heap changes too) */
{
    size_t n;
    va_list ap;
    pthread_mutex_lock(&say_lock);
    n = strlen(report);
    va_start(ap, fmt);
    vsnprintf(report + n, sizeof report - n, fmt, ap);
    va_end(ap);
    pthread_mutex_unlock(&say_lock);
}

static int check_registers(unsigned seed, int pattern)
{
    static const char *name[15] = { "r0","r1","r2","r3","r4","r5","r6","r7","r8","r9","r10","r11","r12","lr","flags" };
    unsigned out[15], want[15];
    int i, j, bad = 0;
    for (i = 0; i < 14; i++)
        want[i] = seed + (unsigned) i * 0x01010101u;
    want[13] = seed + 14u * 0x01010101u;            /* lr */
    want[14] = flag_patterns[pattern];
    regcheck_once(seed, out, flag_patterns[pattern]);
    checks++;
    for (i = 0; i < 15; i++) {
        unsigned got = i == 14 ? out[i] & 0xF0000000u : out[i];
        if (got == want[i]) continue;
        bad = 1;
        if (bad_checks < 20 && i == 14) {
            say("DIFFERENT: the flags were &%08X, set &%08X; check %llu\n", got, want[i], checks);
            if (!outf) fprintf(stderr, "regdraw: the flags were &%08X, set &%08X\n", got, want[i]);
        } else if (bad_checks < 20) {
            const char *whose = "no register's";
            for (j = 0; j < 14; j++)
                if (got == want[j]) whose = name[j];
            say("DIFFERENT: %s was &%08X, set &%08X (it is the value set in %s); check %llu\n",
                name[i], got, want[i], whose, checks);
            if (!outf) fprintf(stderr, "regdraw: %s was &%08X, set &%08X (%s's value)\n", name[i], got, want[i], whose);
        }
    }
    if (bad) bad_checks++;
    return bad;
}

/* ---- the heap check (-m) ---- */

static int heap_blocks;
static unsigned long long heap_checks, heap_bad;
static pthread_mutex_t heap_report = PTHREAD_MUTEX_INITIALIZER;

/* -m: n blocks of 16 bytes to 64 KB, each filled with a pattern made from
   its address and size, then checked and freed in another order */
static void heap_check_free(unsigned char **b, size_t *sz, int i)
{
    unsigned *w = (unsigned *) b[i];
    int k, bad = -1;
    if (!w) return;
    for (k = 0; k < (int) (sz[i] / 4); k++)
        if (w[k] != ((unsigned) (uintptr_t) b[i] ^ (unsigned) sz[i] ^ (unsigned) k * 0x9E3779B9u)) { bad = k; break; }
    pthread_mutex_lock(&heap_report);
    heap_checks++;
    if (bad >= 0) {
        heap_bad++;
        if (heap_bad <= 10)
            say("HEAP: block &%08X (%u bytes), word %d was &%08X, written &%08X\n",
                (unsigned) (uintptr_t) b[i], (unsigned) sz[i], bad, w[bad],
                (unsigned) (uintptr_t) b[i] ^ (unsigned) sz[i] ^ (unsigned) bad * 0x9E3779B9u);
    }
    pthread_mutex_unlock(&heap_report);
    free(b[i]);
}

static void heap_round(unsigned *rnd, int n)
{
    unsigned char *b[64];
    size_t sz[64];
    int i, k;
    if (n > 64) n = 64;
    for (i = 0; i < n; i++) {
        *rnd = *rnd * 1664525u + 1013904223u;
        sz[i] = 16u << (*rnd >> 28 & 7) | (*rnd >> 8 & 0xFF0);  /* 16 B .. ~6 KB, some up to 64 KB */
        if ((*rnd & 15) == 0) sz[i] = 65536;
        b[i] = malloc(sz[i]);
        if (b[i]) {
            unsigned *w = (unsigned *) b[i];
            for (k = 0; k < (int) (sz[i] / 4); k++) w[k] = (unsigned) (uintptr_t) b[i] ^ (unsigned) sz[i] ^ (unsigned) k * 0x9E3779B9u;
        }
    }
    for (i = n - 1; i >= 0; i -= 2)
        heap_check_free(b, sz, i);
    for (i = n - 2; i >= 0; i -= 2)
        heap_check_free(b, sz, i);
}

/* ---- the workers ---- */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t go = PTHREAD_COND_INITIALIZER, done = PTHREAD_COND_INITIALIZER;
static unsigned job_gen;
static int jobs_left, quit_workers, swis_per_job = 40;
static unsigned long long worker_swis;
static const char *read_file;
static int workers_on_mwc;

/* On an MWC worker core TPIDRURO holds the thread's MWC data; on core 0
   (and without MWC) it's 0. As drm_riscos.c's on_worker(). */
static int on_worker_core(void)
{
    unsigned v;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(v));
    return v != 0;
}

static void *worker(void *arg)
{
    unsigned seen = 0, n = 0, rnd = (unsigned) (uintptr_t) arg * 2654435761u;
    char buf[1024];
    pthread_mutex_lock(&lock);
    workers_on_mwc += on_worker_core();
    pthread_mutex_unlock(&lock);
    for (;;) {
        int i;
        pthread_mutex_lock(&lock);
        while (job_gen == seen && !quit_workers)
            pthread_cond_wait(&go, &lock);
        if (quit_workers) { pthread_mutex_unlock(&lock); return NULL; }
        seen = job_gen;
        pthread_mutex_unlock(&lock);

        for (i = 0; i < swis_per_job; i++) {
            _kernel_swi_regs r;
            _kernel_swi(OS_ReadMonotonicTime, &r, &r);
        }
        if ((n++ & 3) == 0 && read_file) {
            FILE *f = fopen(read_file, "rb");
            if (f) { fread(buf, 1, sizeof buf, f); fclose(f); }
        }
        if (heap_blocks)
            heap_round(&rnd, heap_blocks);

        pthread_mutex_lock(&lock);
        worker_swis += swis_per_job;
        if (--jobs_left == 0) pthread_cond_signal(&done);
        pthread_mutex_unlock(&lock);
    }
}

/* ---- the drawing ---- */

static const char *vs_src =
    "attribute vec2 pos; attribute vec2 off; uniform vec4 xf;\n"
    "void main() { gl_Position = vec4(pos * xf.z + off * xf.w + xf.xy, 0.0, 1.0); }\n";
static const char *fs_src =
    "precision mediump float; uniform vec4 col;\n"
    "void main() { gl_FragColor = col; }\n";

/* ---- the desktop ---- */

static int task;

static int wimp_start(void)
{
    static const int messages[] = { 0 };
    _kernel_swi_regs r;
    r.r[0] = 380; r.r[1] = 0x4B534154; r.r[2] = (int) "regdraw"; r.r[3] = (int) messages;
    if (_kernel_swi(Wimp_Initialise, &r, &r) != NULL)
        return 0;
    task = r.r[1];
    return 1;
}

/* Gives the screen back and writes the summary. In the desktop the mode is
   selected again (Wimp_SetMode with the mode in use), which puts the
   display back on the desktop's screen memory whatever the full screen
   present left it showing, then the whole screen is redrawn. */
static void finish(int in_desktop)
{
    _kernel_swi_regs r;
    if (in_desktop) {
        r.r[0] = 1;                                         /* OS_ScreenMode 1: the mode in use */
        if (_kernel_swi(OS_ScreenMode, &r, &r) == NULL) {
            r.r[0] = r.r[1];
            _kernel_swi(Wimp_SetMode, &r, &r);
        }
        r.r[0] = -1; r.r[1] = 0; r.r[2] = 0; r.r[3] = 0x7FFF; r.r[4] = 0x7FFF;
        _kernel_swi(Wimp_ForceRedraw, &r, &r);
        r.r[0] = task; r.r[1] = 0x4B534154;
        _kernel_swi(Wimp_CloseDown, &r, &r);
        task = 0;
    }
    if (outf) { fputs(report, outf); fclose(outf); outf = NULL; }
    else fputs(report, stdout);
}

static GLuint compile(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    GLint ok = 0;
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    return ok ? s : 0;
}

int main(int argc, char **argv)
{
    double limit = 120, tstart, t;
    int nworkers = 3, on_core0 = 0, draws = 2500, batch = 25, nchecks = 4, i;
    unsigned seed = 0x13572468u;
    long frames = 0;
    pthread_t th[16];
    int made = 0, on_workers = 0, in_desktop;
    EGLDisplay dpy;
    EGLConfig cfg;
    EGLContext ctx;
    EGLSurface surf;
    EGLint n, w = 0, h = 0;
    GLuint prog, vbo[2];
    GLint u_xf, u_col, a_pos, a_off;
    static const EGLint attr[] = { EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE };
    static const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    static const GLfloat tri[] = { 0, 0, 0.02f, 0, 0, 0.02f };
    static const GLfloat offs[] = { 0.01f, 0.01f, -0.01f, 0.01f, 0.01f, -0.01f };

    read_file = argv[0];
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-t") && i + 1 < argc) limit = atof(argv[++i]);
        else if (!strcmp(argv[i], "-w") && i + 1 < argc) nworkers = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-j") && i + 1 < argc) swis_per_job = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-d") && i + 1 < argc) draws = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-b") && i + 1 < argc) batch = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-c") && i + 1 < argc) nchecks = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-f") && i + 1 < argc) read_file = argv[++i];
        else if (!strcmp(argv[i], "-m") && i + 1 < argc) heap_blocks = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) outf = fopen(argv[++i], "w");
        else if (!strcmp(argv[i], "-s")) stop_at_first = 1;
        else if (!strcmp(argv[i], "-1")) on_core0 = 1;
    }
    if (nworkers > 16) nworkers = 16;
    if (batch < 1) batch = 1;

    /* the workers */
    for (i = 0; i < nworkers; i++) {
        pthread_attr_t a;
        int r;
        pthread_attr_init(&a);
        if (!on_core0 && pthread_attr_setmwc_np && pthread_attr_setmwc_np(&a, 1) == 0)
            on_workers++;
        r = pthread_create(&th[i], &a, worker, (void *) (uintptr_t) (i + 1));
        pthread_attr_destroy(&a);
        if (r == 0) made++;
    }
    nworkers = made;

    in_desktop = wimp_start();

    /* the GPU, full screen */
    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(dpy, NULL, NULL) || !eglChooseConfig(dpy, attr, &cfg, 1, &n) || n < 1 ||
        (ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr)) == EGL_NO_CONTEXT ||
        (surf = eglCreateWindowSurface(dpy, cfg, EGL_RISCOS_SCREEN_WINDOW, NULL)) == EGL_NO_SURFACE ||
        !eglMakeCurrent(dpy, surf, surf, ctx)) {
        say("regdraw: EGL setup failed (0x%04x)\n", eglGetError());
        finish(in_desktop);
        return 1;
    }
    eglQuerySurface(dpy, surf, EGL_WIDTH, &w);
    eglQuerySurface(dpy, surf, EGL_HEIGHT, &h);
    prog = glCreateProgram();
    {
        GLuint vs = compile(GL_VERTEX_SHADER, vs_src), fs = compile(GL_FRAGMENT_SHADER, fs_src);
        GLint ok = 0;
        if (!vs || !fs) { say("regdraw: shaders failed\n"); finish(in_desktop); return 1; }
        glAttachShader(prog, vs);
        glAttachShader(prog, fs);
        glLinkProgram(prog);
        glGetProgramiv(prog, GL_LINK_STATUS, &ok);
        if (!ok) { say("regdraw: link failed\n"); finish(in_desktop); return 1; }
    }
    glUseProgram(prog);
    u_xf = glGetUniformLocation(prog, "xf");
    u_col = glGetUniformLocation(prog, "col");
    a_pos = glGetAttribLocation(prog, "pos");
    a_off = glGetAttribLocation(prog, "off");
    glGenBuffers(2, vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof tri, tri, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, vbo[1]);
    glBufferData(GL_ARRAY_BUFFER, sizeof offs, offs, GL_STATIC_DRAW);

    say("regdraw: %s, %dx%d full screen; %d workers (%d asked for an MWC core%s), %d SWIs a job; "
        "%d draws a frame, %d checks every %d draws; heap blocks %d\n",
        (const char *) glGetString(GL_RENDERER), w, h, nworkers, on_workers,
        pthread_attr_setmwc_np ? "" : ": this UnixLib has no MWC", swis_per_job,
        draws, nchecks, batch, heap_blocks);

    tstart = hr_seconds();
    while ((t = hr_seconds() - tstart) < limit && !(stop_at_first && bad_checks)) {
        int d;
        if (nworkers) {                         /* the frame's jobs */
            pthread_mutex_lock(&lock);
            jobs_left = nworkers;
            job_gen++;
            pthread_cond_broadcast(&go);
            pthread_mutex_unlock(&lock);
        }
        glClearColor(0.1f, 0.1f, 0.25f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        for (d = 0; d < draws; d++) {
            int two = (d & 7) < 4;              /* one vertex buffer, or two */
            if (d == draws / 2 && nworkers) {   /* wait for the jobs, as for a pathfinder */
                pthread_mutex_lock(&lock);
                while (jobs_left > 0)
                    pthread_cond_wait(&done, &lock);
                pthread_mutex_unlock(&lock);
            }
            glBindBuffer(GL_ARRAY_BUFFER, vbo[0]);
            glVertexAttribPointer(a_pos, 2, GL_FLOAT, GL_FALSE, 0, 0);
            glEnableVertexAttribArray(a_pos);
            if (two) {
                glBindBuffer(GL_ARRAY_BUFFER, vbo[1]);
                glVertexAttribPointer(a_off, 2, GL_FLOAT, GL_FALSE, 0, 0);
                glEnableVertexAttribArray(a_off);
            } else {
                glDisableVertexAttribArray(a_off);
                glVertexAttrib2f(a_off, 0, 0);
            }
            glUniform4f(u_xf, -0.95f + 1.9f * (d % 50) / 50, -0.95f + 1.9f * ((d / 50) % 50) / 50,
                        1 + (frames & 3) * 0.25f, two ? 1 : 0);
            glUniform4f(u_col, (d & 1) ? 1 : 0.3f, (d & 2) ? 1 : 0.3f, (d & 4) ? 1 : 0.3f, 1);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            if ((d + 1) % batch == 0) {
                int c;
                for (c = 0; c < nchecks; c++) {
                    seed = seed * 1664525u + 1013904223u;
                    check_registers(seed, (int) (checks % 5));
                }
                if (heap_blocks)
                    heap_round(&seed, heap_blocks / 4 + 1);
            }
        }
        eglSwapBuffers(dpy, surf);
        frames++;
    }
    t = hr_seconds() - tstart;

    pthread_mutex_lock(&lock);
    quit_workers = 1;
    pthread_cond_broadcast(&go);
    pthread_mutex_unlock(&lock);
    for (i = 0; i < nworkers; i++)
        pthread_join(th[i], NULL);

    say("%ld frames in %.1f s (%.1f fps), %llu register checks, %llu with a difference; "
        "%llu SWIs made by the workers, %d of %d workers ran on MWC worker cores; "
        "%llu heap blocks checked, %llu changed\n",
        frames, t, frames / (t > 0 ? t : 1), checks, bad_checks, worker_swis,
        workers_on_mwc, nworkers, heap_checks, heap_bad);
    say(bad_checks || heap_bad ? "regdraw: FAILED\n" : "regdraw: all checks passed\n");
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, surf);
    eglDestroyContext(dpy, ctx);
    eglTerminate(dpy);
    finish(in_desktop);
    return bad_checks || heap_bad ? 1 : 0;
}
