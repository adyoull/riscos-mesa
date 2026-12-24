/*
 * fbocheck.c - which texture formats OpenGL 2.1 says it can draw into
 * (glGetInternalformativ, ARB_internalformat_query2), and whether it can.
 *
 * Wine's Direct3D asks first and makes no device where 32-bit colour is
 * refused; it keeps its colours in sRGB textures, read without the
 * conversion (EXT_texture_sRGB_decode). On the i.MX6 (GC2000), which can't
 * draw sRGB, the answer was no although a framebuffer takes such a texture
 * as a linear one (until 20.3.5-36). For each format:
 *   the two answers, GL_FRAMEBUFFER_RENDERABLE and GL_FRAMEBUFFER_BLEND;
 *   whether a framebuffer with such a texture is complete: the same answer;
 *   if so, a clear, a half-transparent square blended over it, read back;
 *   and the texture then drawn into another framebuffer, read as it is.
 *
 * Usage: fbocheck [-o file]
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define EGL_EGLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>

#ifndef GL_TEXTURE_SRGB_DECODE_EXT
#define GL_TEXTURE_SRGB_DECODE_EXT 0x8A48
#define GL_SKIP_DECODE_EXT 0x8A4A
#endif
#define N 64

static FILE *out;
static int checks, fails;

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(out ? out : stdout, fmt, ap);
    va_end(ap);
    fflush(out ? out : stdout);
}

static void check(int ok, const char *fmt, ...)
{
    va_list ap;
    checks++;
    if (!ok) fails++;
    say("%s  ", ok ? "ok  " : "FAIL");
    va_start(ap, fmt);
    vfprintf(out ? out : stdout, fmt, ap);
    va_end(ap);
    say("\n");
}

static const struct {
    const char *name;
    GLenum internal, format, type;
    int bits;                   /* a channel's, for how close the colours must be */
    int must;                   /* a program such as Wine needs it */
    int srgb;
} formats[] = {
    { "GL_RGBA8 (as BGRA)", GL_RGBA8, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, 8, 1, 0 },
    { "GL_RGBA8", GL_RGBA8, GL_RGBA, GL_UNSIGNED_INT_8_8_8_8_REV, 8, 1, 0 },
    { "GL_RGB8 (as BGRX)", GL_RGB8, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, 8, 1, 0 },
    { "GL_RGB8", GL_RGB8, GL_BGR, GL_UNSIGNED_BYTE, 8, 1, 0 },
    { "GL_SRGB8_ALPHA8 (as BGRA)", GL_SRGB8_ALPHA8, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, 8, 1, 1 },
    { "GL_SRGB8_ALPHA8", GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_INT_8_8_8_8_REV, 8, 1, 1 },
    { "GL_SRGB8 (as BGRX)", GL_SRGB8, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, 8, 1, 1 },
    { "GL_RGB565", GL_RGB565, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, 5, 0, 0 },
    { "GL_RGB5_A1", GL_RGB5_A1, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, 5, 0, 0 },
    { "GL_RGBA4", GL_RGBA4, GL_BGRA, GL_UNSIGNED_SHORT_4_4_4_4_REV, 4, 0, 0 },
    { "GL_RGB10_A2", GL_RGB10_A2, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, 8, 0, 0 },
};

static unsigned char map[N / 4][N / 4];  /* the pixels wrong in each 4x4 block */

static void where(void)         /* which blocks were wrong: . none, + some, # all; the top row first */
{
    int x, y;
    for (y = N / 4 - 1; y >= 0; y--) {
        char line[N / 4 + 1];
        for (x = 0; x < N / 4; x++)
            line[x] = !map[y][x] ? '.' : map[y][x] == 16 ? '#' : '+';
        line[x] = 0;
        say("        %s\n", line);
    }
}

static GLuint texture(int i)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, formats[i].internal, N, N, 0, formats[i].format, formats[i].type, NULL);
    return t;
}

static void square(float s)     /* -s to s, with the whole texture over it */
{
    glBegin(GL_TRIANGLE_STRIP);
    glTexCoord2f(0, 0); glVertex2f(-s, -s);
    glTexCoord2f(1, 0); glVertex2f(s, -s);
    glTexCoord2f(0, 1); glVertex2f(-s, s);
    glTexCoord2f(1, 1); glVertex2f(s, s);
    glEnd();
}

/* the framebuffer's pixels: the edge one colour, the middle another */
static int picture(int bits, const int edge[3], const int middle[3], unsigned char got[2][4])
{
    static unsigned char p[N * N * 4];
    int tol = bits >= 8 ? 2 : (256 >> bits) * 2,     /* (some GPUs dither) */
         k, x, y, bad = 0;
    memset(map, 0, sizeof map);
    memset(p, 0x55, sizeof p);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, N, N, GL_RGBA, GL_UNSIGNED_BYTE, p);
    memcpy(got[0], p + (2 * N + 2) * 4, 4);
    memcpy(got[1], p + (N / 2 * N + N / 2) * 4, 4);
    for (y = 0; y < N; y++)
        for (x = 0; x < N; x++) {
            const int *want = x >= N / 4 && x < N - N / 4 && y >= N / 4 && y < N - N / 4 ? middle : edge;
            for (k = 0; k < 3; k++)
                if (abs(p[(y * N + x) * 4 + k] - want[k]) > tol) { bad++; map[y / 4][x / 4]++; break; }
        }
    return bad;
}

int main(int argc, char **argv)
{
    static const EGLint ca[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_RED_SIZE, 8, EGL_NONE };
    static const EGLint pa[] = { EGL_WIDTH, N, EGL_HEIGHT, N, EGL_NONE };
    static const int edge[3] = { 0x33, 0x66, 0xCC }, middle[3] = { 0x99, 0x33, 0x66 };  /* half red over it */
    EGLDisplay d;
    EGLConfig cfg;
    EGLContext c;
    EGLSurface s;
    EGLint n = 0;
    GLuint fbo[2], back;
    const char *ext;
    int i, query, decode;
    for (i = 1; i < argc; i++)
        if (!strcmp(argv[i], "-o") && i + 1 < argc) out = fopen(argv[++i], "w");
    d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(d, NULL, NULL);
    eglBindAPI(EGL_OPENGL_API);
    eglChooseConfig(d, ca, &cfg, 1, &n);
    c = n ? eglCreateContext(d, cfg, EGL_NO_CONTEXT, NULL) : EGL_NO_CONTEXT;
    s = n ? eglCreatePbufferSurface(d, cfg, pa) : EGL_NO_SURFACE;
    if (c == EGL_NO_CONTEXT || !eglMakeCurrent(d, s, s, c)) { say("no OpenGL context (%x)\nFAIL\n", eglGetError()); return 1; }
    ext = (const char *) glGetString(GL_EXTENSIONS);
    query = strstr(ext, "GL_ARB_internalformat_query2") != NULL;
    decode = strstr(ext, "GL_EXT_texture_sRGB_decode") != NULL;
    say("%s, %s\nGL_ARB_internalformat_query2: %s; GL_EXT_texture_sRGB_decode: %s\n", (const char *) glGetString(GL_RENDERER),
        (const char *) glGetString(GL_VERSION), query ? "yes" : "no", decode ? "yes" : "no");
    glGenFramebuffers(2, fbo);
    back = texture(1);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo[1]);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, back, 0);
    glViewport(0, 0, N, N);
    for (i = 0; i < (int) (sizeof formats / sizeof formats[0]); i++) {
        GLint can = 0, blend = 0;
        unsigned char got[2][4];
        GLuint t;
        GLenum st, e;
        int bad;
        while (glGetError()) ;
        if (query) {
            PFNGLGETINTERNALFORMATIVPROC get = (PFNGLGETINTERNALFORMATIVPROC) eglGetProcAddress("glGetInternalformativ");
            if (get) {
                get(GL_TEXTURE_2D, formats[i].internal, GL_FRAMEBUFFER_RENDERABLE, 1, &can);
                get(GL_TEXTURE_2D, formats[i].internal, GL_FRAMEBUFFER_BLEND, 1, &blend);
            }
        }
        t = texture(i);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo[0]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
        st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        say("%s: asked, %s to draw into, %s to blend; a framebuffer with it is %s (%x)\n", formats[i].name,
            can == GL_FULL_SUPPORT ? "yes" : "no", blend == GL_FULL_SUPPORT ? "yes" : "no",
            st == GL_FRAMEBUFFER_COMPLETE ? "complete" : "not complete", st);
        if (query)
            check((can == GL_FULL_SUPPORT) == (st == GL_FRAMEBUFFER_COMPLETE) && blend == can, "%s: the answers are right", formats[i].name);
        if (formats[i].must)
            check(st == GL_FRAMEBUFFER_COMPLETE, "%s: can be drawn into", formats[i].name);
        if (st == GL_FRAMEBUFFER_COMPLETE) {
            glDisable(GL_TEXTURE_2D);
            glDisable(GL_BLEND);
            glClearColor(0x33 / 255.0f, 0x66 / 255.0f, 0xCC / 255.0f, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            glColor3f(0x99 / 255.0f, 0x33 / 255.0f, 0x66 / 255.0f);
            square(0.5f);
            bad = picture(formats[i].bits, edge, middle, got);
            check(!bad, "%s: cleared and drawn into (%d pixels wrong; edge %02x%02x%02x, middle %02x%02x%02x)", formats[i].name, bad,
                  got[0][0], got[0][1], got[0][2], got[1][0], got[1][1], got[1][2]);
            if (bad) where();
            glClear(GL_COLOR_BUFFER_BIT);
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glColor4f(1, 0, 0, 0.5f);
            square(0.5f);
            glDisable(GL_BLEND);
            bad = picture(formats[i].bits, edge, middle, got);
            check(!bad, "%s: cleared and blended into (%d pixels wrong; edge %02x%02x%02x, middle %02x%02x%02x)", formats[i].name, bad,
                  got[0][0], got[0][1], got[0][2], got[1][0], got[1][1], got[1][2]);
            if (bad) where();
            glBindFramebuffer(GL_FRAMEBUFFER, fbo[1]);
            glClearColor(0, 0, 0, 0);
            glClear(GL_COLOR_BUFFER_BIT);
            glEnable(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D, t);
            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
            if (formats[i].srgb && decode)
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SRGB_DECODE_EXT, GL_SKIP_DECODE_EXT);
            square(1);
            if (!formats[i].srgb || decode) {
                bad = picture(formats[i].bits, edge, middle, got);
                check(!bad, "%s: then drawn from (%d pixels wrong; edge %02x%02x%02x, middle %02x%02x%02x)", formats[i].name, bad,
                      got[0][0], got[0][1], got[0][2], got[1][0], got[1][1], got[1][2]);
                if (bad) where();
            }
        }
        glDeleteTextures(1, &t);
        e = glGetError();
        check(e == GL_NO_ERROR, "%s: no GL error (%x)", formats[i].name, e);
    }
    /* depth buffers: a near square, then a far one all over: the near one stays */
    for (i = 0; i < 2; i++) {
        static const GLenum d16[2] = { GL_DEPTH_COMPONENT16, GL_DEPTH_COMPONENT24 };
        unsigned char got[2][4];
        GLuint rb;
        int bad;
        glBindFramebuffer(GL_FRAMEBUFFER, fbo[1]);
        glGenRenderbuffers(1, &rb);
        glBindRenderbuffer(GL_RENDERBUFFER, rb);
        glRenderbufferStorage(GL_RENDERBUFFER, d16[i], N, N);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb);
        glDisable(GL_TEXTURE_2D);
        glDisable(GL_BLEND);
        glClearColor(0, 0, 0, 1);
        glClearDepth(1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LESS);
        glColor3f(0x99 / 255.0f, 0x33 / 255.0f, 0x66 / 255.0f);
        glPushMatrix(); glTranslatef(0, 0, -0.5f); square(0.5f); glPopMatrix();
        glColor3f(0x33 / 255.0f, 0x66 / 255.0f, 0xCC / 255.0f);
        glPushMatrix(); glTranslatef(0, 0, 0.5f); square(1); glPopMatrix();
        glDisable(GL_DEPTH_TEST);
        bad = picture(8, edge, middle, got);
        check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && !bad,
              "a depth buffer of %d bits (%d pixels wrong)", i ? 24 : 16, bad);
        if (bad) where();
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
        glDeleteRenderbuffers(1, &rb);
    }
    say("%d checks, %d failures: %s\n", checks, fails, fails ? "FAIL" : "ALL PASS");
    eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglTerminate(d);
    if (out) fclose(out);
    return fails != 0;
}
