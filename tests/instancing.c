/*
 * instancing.c - GL_EXT_instanced_arrays and GL_EXT_shader_texture_lod in an
 * ES 2 context (20.3.5-40, for the i.MX6's GC2000, whose driver draws the
 * instances one by one).
 *
 *   instancing [-n instances timed (2000)] [-o file]
 *
 * A grid of squares, one an instance, each with its own place and colour;
 * every square is read back. Then what 2,000 cost as one call and as 2,000.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#define G 8                     /* squares across and down */
#define N (G * G)
#define C 8                     /* pixels a square */
#define S (G * C)

static FILE *outf;
static int checks, failures;
static PFNGLDRAWARRAYSINSTANCEDEXTPROC drawArrays;
static PFNGLDRAWELEMENTSINSTANCEDEXTPROC drawElements;
static PFNGLVERTEXATTRIBDIVISOREXTPROC divisor;

static void out(const char *fmt, ...)
{
    va_list a;
    va_start(a, fmt); vprintf(fmt, a); va_end(a);
    if (outf) { va_start(a, fmt); vfprintf(outf, fmt, a); va_end(a); fflush(outf); }
    fflush(stdout);
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void check(int ok, const char *what)
{
    checks++;
    failures += !ok;
    out("%s  %s\n", ok ? "ok  " : "FAIL", what);
}

static GLuint program(const char *vs, const char *fs)
{
    GLuint p = glCreateProgram(), s;
    GLint ok;
    char log[500];
    s = glCreateShader(GL_VERTEX_SHADER); glShaderSource(s, 1, &vs, NULL); glCompileShader(s); glAttachShader(p, s);
    s = glCreateShader(GL_FRAGMENT_SHADER); glShaderSource(s, 1, &fs, NULL); glCompileShader(s); glAttachShader(p, s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { glGetShaderInfoLog(s, sizeof log, NULL, log); out("shader: %s\n", log); }
    glBindAttribLocation(p, 0, "p");
    glBindAttribLocation(p, 1, "at");
    glBindAttribLocation(p, 2, "col");
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { glGetProgramInfoLog(p, sizeof log, NULL, log); out("FAIL  program: %s\n", log); failures++; }
    return p;
}

static float at[N][2];
static unsigned char col[N][4];
struct both { float at[2]; unsigned char col[4]; float p[2]; };
static struct both mix[N];

/* the squares from first to first + n have colour col[(i - first) / d], the
 * others are black */
static void squares(const char *what, int first, int n, int d)
{
    static unsigned char px[S * S * 4];
    int i, wrong = 0, bad = -1;
    glReadPixels(0, 0, S, S, GL_RGBA, GL_UNSIGNED_BYTE, px);
    for (i = 0; i < N; i++) {
        static const unsigned char black[4] = { 0, 0, 0, 0 };
        const unsigned char *want = i >= first && i < first + n ? col[(i - first) / d] : black;
        const unsigned char *a = px + ((i / G * C + C / 2) * S + i % G * C + C / 2) * 4;
        int k, w = 0;
        for (k = 0; k < 3; k++) w |= abs(a[k] - want[k]) > 2;
        if (w && bad < 0) bad = i;
        wrong += w;
    }
    checks++;
    failures += !!wrong;
    if (wrong) {
        const unsigned char *a = px + ((bad / G * C + C / 2) * S + bad % G * C + C / 2) * 4;
        out("FAIL  %s: %d squares wrong, the first %d (%d,%d,%d)\n", what, wrong, bad, a[0], a[1], a[2]);
    } else out("ok    %s\n", what);
    glClear(GL_COLOR_BUFFER_BIT);
}

static const float quad[12] = { 0, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 1 };
static const GLushort idx[10] = { 9, 9, 9, 0, 1, 2, 2, 1, 5, 9 };
static const GLubyte idx8[7] = { 9, 0, 1, 2, 2, 1, 5 };

static void lod(void)
{
    static const char *vs = "attribute vec2 p; varying vec2 t;\n"
        "void main() { t = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
    static const struct { const char *name, *expr; int level, cube; } T[] = {
        { "texture2DLodEXT, 0", "texture2DLodEXT(s, t, 0.0)", 0, 0 },
        { "texture2DLodEXT, 1", "texture2DLodEXT(s, t, 1.0)", 1, 0 },
        { "texture2DLodEXT, 3", "texture2DLodEXT(s, t, 3.0)", 3, 0 },
        { "texture2DProjLodEXT, vec3", "texture2DProjLodEXT(s, vec3(t * 2.0, 2.0), 2.0)", 2, 0 },
        { "texture2DProjLodEXT, vec4", "texture2DProjLodEXT(s, vec4(t * 2.0, 0.0, 2.0), 1.0)", 1, 0 },
        { "texture2DGradEXT, 2 texels", "texture2DGradEXT(s, t, vec2(0.25, 0.0), vec2(0.0, 0.25))", 1, 0 },
        { "texture2DGradEXT, 8 texels", "texture2DGradEXT(s, t, vec2(1.0, 0.0), vec2(0.0, 1.0))", 3, 0 },
        { "texture2DProjGradEXT, vec3", "texture2DProjGradEXT(s, vec3(t * 2.0, 2.0), vec2(0.5, 0.0), vec2(0.0, 0.5))", 2, 0 },
        { "textureCubeLodEXT, 2", "textureCubeLodEXT(c, vec3(1.0, t * 0.5), 2.0)", 2, 1 },
        { "textureCubeLodEXT, 0", "textureCubeLodEXT(c, vec3(1.0, t * 0.5), 0.0)", 0, 1 },
        { "textureCubeGradEXT, 4 texels", "textureCubeGradEXT(c, vec3(1.0, t * 0.5), vec3(0.0, 1.0, 0.0), vec3(0.0, 0.0, 1.0))", 2, 1 } };
    static const unsigned char L[4][4] = { { 255, 0, 0, 255 }, { 0, 255, 0, 255 }, { 0, 0, 255, 255 }, { 255, 255, 0, 255 } };
    unsigned i;
    int l, f, x;
    GLuint tex[2];

    if (!strstr((const char *) glGetString(GL_EXTENSIONS), "GL_EXT_shader_texture_lod")) {
        /* (ES 3 has it built in) */
        check(!strncmp((const char *) glGetString(GL_VERSION), "OpenGL ES 3", 11), "GL_EXT_shader_texture_lod, or ES 3");
        return;
    }
    glGenTextures(2, tex);
    glBindTexture(GL_TEXTURE_CUBE_MAP, tex[1]);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
    for (l = 0; l < 4; l++) {
        unsigned char t[64][4];
        for (x = 0; x < 64; x++) memcpy(t[x], L[l], 4);
        glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA, 8 >> l, 8 >> l, 0, GL_RGBA, GL_UNSIGNED_BYTE, t);
        for (f = 0; f < 6; f++)
            glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, l, GL_RGBA, 8 >> l, 8 >> l, 0, GL_RGBA, GL_UNSIGNED_BYTE, t);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glDisableVertexAttribArray(1); glDisableVertexAttribArray(2);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
    for (i = 0; i < sizeof T / sizeof T[0]; i++) {
        char fs[600];
        unsigned char a[4];
        snprintf(fs, sizeof fs, "#extension GL_EXT_shader_texture_lod : require\nprecision mediump float;\n"
                 "uniform %s; varying vec2 t;\nvoid main() { gl_FragColor = %s; }\n",
                 T[i].cube ? "samplerCube c" : "sampler2D s", T[i].expr);
        glUseProgram(program(vs, fs));
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        glReadPixels(20, 40, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, a);
        check(!memcmp(a, L[T[i].level], 3), T[i].name);
        if (memcmp(a, L[T[i].level], 3)) out("      %d,%d,%d where level %d is wanted\n", a[0], a[1], a[2], T[i].level);
    }
    check(glGetError() == 0, "no GL error");
}

int main(int argc, char **argv)
{
    static const EGLint ca[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                                 EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE };
    static const EGLint pa[] = { EGL_WIDTH, S, EGL_HEIGHT, S, EGL_NONE };
    static const EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLConfig cfg;
    EGLContext ctx;
    EGLSurface surf;
    EGLint n;
    int i, count = 2000, f;
    GLuint p, vb, ab, cb, mb, ib;
    GLint uat, ucol;
    double t;

    for (i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "-n")) count = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "-o")) outf = fopen(argv[i + 1], "w");
    }
    if (!eglInitialize(dpy, NULL, NULL) || !eglBindAPI(EGL_OPENGL_ES_API) ||
        !eglChooseConfig(dpy, ca, &cfg, 1, &n) || n < 1 ||
        !(ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, xa)) ||
        !(surf = eglCreatePbufferSurface(dpy, cfg, pa)) || !eglMakeCurrent(dpy, surf, surf, ctx)) {
        out("no context\n");
        return 1;
    }
    out("%s, %s\n", (const char *) glGetString(GL_RENDERER), (const char *) glGetString(GL_VERSION));
    glViewport(0, 0, S, S);
    glEnableVertexAttribArray(0);

    if (!strstr((const char *) glGetString(GL_EXTENSIONS), "GL_EXT_instanced_arrays")) {
        const char *r = (const char *) glGetString(GL_RENDERER);
        if (!strstr(r, "Vivante") && !strstr(r, "V3D 4") && !strstr(r, "Mali")) {
            out("NOT TRIED: this driver has no GL_EXT_instanced_arrays\n");
            return 2;
        }
        check(0, "GL_EXT_instanced_arrays is offered");
        goto lods;
    }
    drawArrays = (PFNGLDRAWARRAYSINSTANCEDEXTPROC) eglGetProcAddress("glDrawArraysInstancedEXT");
    drawElements = (PFNGLDRAWELEMENTSINSTANCEDEXTPROC) eglGetProcAddress("glDrawElementsInstancedEXT");
    divisor = (PFNGLVERTEXATTRIBDIVISOREXTPROC) eglGetProcAddress("glVertexAttribDivisorEXT");
    check(drawArrays && drawElements && divisor, "the three functions");
    if (!drawArrays || !drawElements || !divisor) goto lods;

    p = program("attribute vec2 p, at; attribute vec4 col; varying vec4 v;\n"
                "void main() { v = col; gl_Position = vec4((p + at) * 0.25 - 1.0, 0.0, 1.0); }\n",
                "precision mediump float; varying vec4 v;\nvoid main() { gl_FragColor = v; }\n");
    glUseProgram(p);
    for (i = 0; i < N; i++) {
        mix[i].at[0] = at[i][0] = i % G;
        mix[i].at[1] = at[i][1] = i / G;
        col[i][0] = 40 + i * 3; col[i][1] = 250 - i * 3; col[i][2] = i * 37 & 255; col[i][3] = 255;
        memcpy(mix[i].col, col[i], 4);
        if (i < 6) memcpy(mix[i].p, quad + i * 2, 8);
    }
    glGenBuffers(1, &vb); glBindBuffer(GL_ARRAY_BUFFER, vb); glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    glGenBuffers(1, &ab); glBindBuffer(GL_ARRAY_BUFFER, ab); glBufferData(GL_ARRAY_BUFFER, sizeof at, at, GL_STATIC_DRAW);
    glGenBuffers(1, &cb); glBindBuffer(GL_ARRAY_BUFFER, cb); glBufferData(GL_ARRAY_BUFFER, sizeof col, col, GL_STATIC_DRAW);
    glGenBuffers(1, &mb); glBindBuffer(GL_ARRAY_BUFFER, mb); glBufferData(GL_ARRAY_BUFFER, sizeof mix, mix, GL_STATIC_DRAW);
    glGenBuffers(1, &ib); glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib); glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof idx, idx, GL_STATIC_DRAW);
    glEnableVertexAttribArray(1); glEnableVertexAttribArray(2);
    glClear(GL_COLOR_BUFFER_BIT);

    glBindBuffer(GL_ARRAY_BUFFER, vb); glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glBindBuffer(GL_ARRAY_BUFFER, ab); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glBindBuffer(GL_ARRAY_BUFFER, cb); glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0, 0);
    divisor(1, 1); divisor(2, 1);
    drawArrays(GL_TRIANGLES, 0, 6, N); squares("arrays", 0, N, 1);
    drawArrays(GL_TRIANGLES, 0, 6, 1); squares("one instance", 0, 1, 1);
    drawArrays(GL_TRIANGLES, 0, 6, 0); squares("no instances", 0, 0, 1);
    glDrawArrays(GL_TRIANGLES, 0, 6); squares("an ordinary draw with divisors", 0, 1, 1);
    divisor(2, 3);
    drawArrays(GL_TRIANGLES, 0, 6, N); squares("a colour for every three", 0, N, 3);
    divisor(2, 1);
    drawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (void *) 6, N); squares("indexed, part of the buffer", 0, N, 1);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    drawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx + 3, N); squares("the program's own indices", 0, N, 1);
    drawElements(GL_TRIANGLES, 6, GL_UNSIGNED_BYTE, idx8 + 1, N); squares("the program's own bytes", 0, N, 1);
    glBindBuffer(GL_ARRAY_BUFFER, ab); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, (void *) (5 * 8));
    drawArrays(GL_TRIANGLES, 0, 6, N - 5); squares("from part of a buffer", 5, N - 5, 1);

    glBindBuffer(GL_ARRAY_BUFFER, mb);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof mix[0], (void *) 0);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof mix[0], (void *) 8);
    drawArrays(GL_TRIANGLES, 0, 6, N); squares("place and colour in one buffer", 0, N, 1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof mix[0], (void *) 12);
    drawArrays(GL_TRIANGLES, 0, 6, N); squares("the corners in it as well", 0, N, 1);
    divisor(2, 2);
    drawArrays(GL_TRIANGLES, 0, 6, N); squares("and two divisors", 0, N, 2);
    divisor(2, 1);

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, at);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0, col);
    drawArrays(GL_TRIANGLES, 0, 6, N); squares("the program's own memory", 0, N, 1);

    /* what Mesa puts together itself: places at odd addresses, a colour for
       every two; then the same from a buffer */
    {
        unsigned char *odd = malloc(N * 9 + 1 + N * 5 + 1), *oc = odd + N * 9 + 1;
        GLuint x;
        for (i = 0; i < N; i++) {
            memcpy(odd + 1 + i * 9, at[i], 8);
            memcpy(oc + 1 + i * 5, col[i], 4);
        }
        divisor(2, 2);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 9, odd + 1);
        glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, 5, oc + 1);
        drawArrays(GL_TRIANGLES, 0, 6, N); squares("odd addresses, two divisors", 0, N, 2);
        glGenBuffers(1, &x); glBindBuffer(GL_ARRAY_BUFFER, x);
        glBufferData(GL_ARRAY_BUFFER, N * 9 + 1 + N * 5 + 1, odd, GL_STATIC_DRAW);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 9, (void *) 1);
        glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, 5, (void *) (long) (N * 9 + 2));
        drawArrays(GL_TRIANGLES, 0, 6, N); squares("odd addresses in a buffer, two divisors", 0, N, 2);
        divisor(2, 1);
        free(odd);
        glDeleteBuffers(1, &x);
    }

    glBindBuffer(GL_ARRAY_BUFFER, vb); glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glBindBuffer(GL_ARRAY_BUFFER, ab); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glBindBuffer(GL_ARRAY_BUFFER, cb); glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0, 0);
    if (strncmp((const char *) glGetString(GL_VERSION), "OpenGL ES 3", 11)) {   /* (undefined: the i.MX6's must not lose the job) */
        drawArrays(GL_TRIANGLES, 0, 6, N + 500);
        squares("more instances than the buffers hold", 0, N, 1);
    }
    /* the same place 100 times, a hundredth of the light each */
    {
        unsigned char a[4];
        glDisableVertexAttribArray(1); glVertexAttrib2f(1, 2, 0);
        glDisableVertexAttribArray(2); glVertexAttrib4f(2, 2 / 255.0f, 1 / 255.0f, 0, 1);
        glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE);
        drawArrays(GL_TRIANGLES, 0, 6, 100);
        glDisable(GL_BLEND);
        glReadPixels(2 * C + 3, 3, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, a);
        check(abs(a[0] - 200) < 3 && abs(a[1] - 100) < 3, "a hundred with nothing of their own");
        glClear(GL_COLOR_BUFFER_BIT);
        glEnableVertexAttribArray(1); glEnableVertexAttribArray(2);
    }

    /* enough to fill several jobs */
    {
        int big = 20000 + N;
        float *b = calloc(big, 8);
        unsigned char *c = calloc(big, 4);
        GLuint x[2];
        if (b && c) {
            /* (the first N, a middle N and the last N each have a third of
               the grid: the rest are off the edge) */
            for (i = 0; i < big; i++) {
                int k = i < N ? i : i >= 10000 && i < 10000 + N ? i - 10000 : i >= 20000 ? i - 20000 : -1;
                int part = i < N ? 0 : i < 20000 ? 1 : 2;
                b[i * 2] = b[i * 2 + 1] = 100;
                if (k >= 0 && k % 3 == part) {
                    memcpy(b + i * 2, at[k], 8);
                    memcpy(c + i * 4, col[k], 4);
                }
            }
            glGenBuffers(2, x);
            glBindBuffer(GL_ARRAY_BUFFER, x[0]); glBufferData(GL_ARRAY_BUFFER, big * 8, b, GL_STATIC_DRAW);
            glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, 0);
            glBindBuffer(GL_ARRAY_BUFFER, x[1]); glBufferData(GL_ARRAY_BUFFER, big * 4, c, GL_STATIC_DRAW);
            glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0, 0);
            drawArrays(GL_TRIANGLES, 0, 6, big); squares("twenty thousand", 0, N, 1);

            /* what they cost */
            glFinish();
            t = now();
            for (f = 0; f < 10; f++) drawArrays(GL_TRIANGLES, 0, 6, count < 20000 ? count : 20000);
            t = now() - t;
            glFinish();
            out("%d in one call: %.2f us each\n", count, t * 1e6 / 10 / count);
        }
    }
    divisor(1, 0); divisor(2, 0);
    glDisableVertexAttribArray(1); glDisableVertexAttribArray(2);
    glClear(GL_COLOR_BUFFER_BIT);
    glVertexAttrib2f(1, 3, 2); glVertexAttrib4f(2, 1, 1, 1, 1);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    {
        unsigned char a[4], b[4];
        glReadPixels(3 * C + 3, 2 * C + 3, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, a);
        glReadPixels(3, 3, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, b);
        check(a[0] == 255 && b[0] == 0, "an ordinary draw after them");
    }
    glUseProgram(program("attribute vec2 p; uniform vec2 at; uniform vec4 col; varying vec4 v;\n"
                "void main() { v = col; gl_Position = vec4((p + at) * 0.25 - 1.0, 0.0, 1.0); }\n",
                "precision mediump float; varying vec4 v;\nvoid main() { gl_FragColor = v; }\n"));
    glGetIntegerv(GL_CURRENT_PROGRAM, &n); 
    uat = glGetUniformLocation(n, "at"); ucol = glGetUniformLocation(n, "col");
    glFinish();
    t = now();
    for (f = 0; f < 10; f++)
        for (i = 0; i < count; i++) {
            glUniform2f(uat, i % G, i / G % G);
            glUniform4f(ucol, i & 1, 0, 1, 1);
            glDrawArrays(GL_TRIANGLES, 0, 6);
        }
    t = now() - t;
    glFinish();
    out("%d in as many, two uniforms each: %.2f us each\n", count, t * 1e6 / 10 / count);
    check(glGetError() == 0, "no GL error");
lods:
    lod();
    out("%d checks, %d failures: %s\n", checks, failures, failures ? "FAIL" : "ALL PASS");
    eglTerminate(dpy);
    return !!failures;
}
