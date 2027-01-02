/*
 * readback.c - pictures in textures read back and copied: every pixel
 * right, and how long it takes.
 *
 * A texture is drawn into through a framebuffer object, in squares each of
 * its own colour, then read with glReadPixels (all of it, and parts that
 * start and end anywhere), and copied to another texture
 * (glCopyTexSubImage2D, glBlitFramebuffer) and that read. On the Raspberry
 * Pi 2 and 3 (vc4) each of these went pixel by pixel through memory the
 * processor doesn't cache until 20.3.5-41.
 *
 * Usage: readback [-o file]
 *
 * Copyright (c) 2027 Andrew Youll. MIT licence.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define EGL_EGLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>

static FILE *out;
static int checks, fails;
static unsigned char p[1100 * 800 * 4 + 64];

static double ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

/* the colour of the 16-pixel square that x, y is in (in 5 bits a channel,
   spread to 8, so that RGB565 and RGB5_A1 have it too); alpha 255 */
static void colour(int x, int y, int seed, unsigned char c[3])
{
    int i = x / 16, j = y / 16, v[3], k;
    v[0] = (i * 7 + seed) & 31; v[1] = (j * 5 + seed * 3) & 31; v[2] = (i + j * 3 + seed) & 31;
    for (k = 0; k < 3; k++) c[k] = v[k] << 3 | v[k] >> 2;
}

static GLuint texture(GLint internal, int w, int h)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, internal, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    return t;
}

static void draw(int w, int h, int seed)
{
    int x, y;
    glViewport(0, 0, w, h);
    glDisable(GL_DITHER);
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, w, 0, h, -1, 1);
    glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glBegin(GL_QUADS);
    for (y = 0; y < h; y += 16)
        for (x = 0; x < w; x += 16) {
            unsigned char c[3];
            colour(x, y, seed, c);
            glColor4ub(c[0], c[1], c[2], 255);
            glVertex2i(x, y); glVertex2i(x + 16, y); glVertex2i(x + 16, y + 16); glVertex2i(x, y + 16);
        }
    glEnd();
}

/* p (w x h, read from x0, y0 of a picture drawn with seed) is right: the
   number of pixels that aren't */
static int wrong(int x0, int y0, int w, int h, int seed, int order, int tol)
{
    int x, y, k, bad = 0;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            unsigned char c[3], *q = p + (y * w + x) * 4;
            colour(x0 + x, y0 + y, seed, c);
            for (k = 0; k < 3; k++)
                if (abs(q[order ? 2 - k : k] - c[k]) > tol) { bad++; break; }
        }
    return bad;
}

static void check(int bad, const char *fmt, ...)
{
    va_list ap;
    checks++;
    fails += bad != 0;
    fprintf(out, "%s  ", bad ? "FAIL" : "ok  ");
    va_start(ap, fmt); vfprintf(out, fmt, ap); va_end(ap);
    if (bad) fprintf(out, ": %d pixels wrong", bad);
    fprintf(out, "\n");
}

int main(int argc, char **argv)
{
    static const EGLint ca[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_RED_SIZE, 8, EGL_NONE };
    static const EGLint pa[] = { EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE };
    static const struct { const char *name; GLint internal; int tol; } f[] = {
        { "RGBA8", GL_RGBA8, 1 }, { "RGB8", GL_RGB8, 1 }, { "SRGB8_ALPHA8", GL_SRGB8_ALPHA8, 1 }, { "RGB565", GL_RGB565, 5 }, { "RGB5_A1", GL_RGB5_A1, 5 } };
    static const int size[][2] = { { 1024, 773 }, { 659, 369 }, { 100, 90 }, { 256, 256 } };
    static const int part[][4] = { { 0, 0, 659, 369 }, { 13, 27, 659, 369 }, { 64, 64, 128, 128 }, { 1, 1, 90, 88 }, { 300, 1, 359, 367 }, { 5, 5, 20, 20 } };
    EGLDisplay d; EGLConfig cfg; EGLContext c; EGLSurface s; EGLint n = 0;
    GLuint fbo[2];
    int i, j, k, r;
    out = stdout;
    for (i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "-o")) out = fopen(argv[i + 1], "w");
    if (!out) return 1;
    d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(d, NULL, NULL);
    eglBindAPI(EGL_OPENGL_API);
    eglChooseConfig(d, ca, &cfg, 1, &n);
    c = n ? eglCreateContext(d, cfg, EGL_NO_CONTEXT, NULL) : EGL_NO_CONTEXT;
    s = n ? eglCreatePbufferSurface(d, cfg, pa) : EGL_NO_SURFACE;
    if (c == EGL_NO_CONTEXT || !eglMakeCurrent(d, s, s, c)) { fprintf(out, "no OpenGL context\nFAIL\n"); fclose(out); return 1; }
    fprintf(out, "%s, %s\n", (const char *) glGetString(GL_RENDERER), (const char *) glGetString(GL_VERSION));
    glGenFramebuffers(2, fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    for (i = 0; i < (int) (sizeof f / sizeof f[0]); i++)
        for (j = 0; j < 4; j++) {
            int w = size[j][0], h = size[j][1];
            GLuint a = texture(f[i].internal, w, h), b = texture(f[i].internal, w, h);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo[0]);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, a, 0);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { fprintf(out, "      %s can't be drawn into\n", f[i].name); glDeleteTextures(1, &a); glDeleteTextures(1, &b); break; }
            glDisable(GL_TEXTURE_2D);
            /* each part read twice, drawn anew each time */
            for (k = 0; k < 6; k++)
                for (r = 0; r < 2; r++) {
                    int x = part[k][0], y = part[k][1], pw = part[k][2], ph = part[k][3];
                    if (x >= w || y >= h) continue;
                    if (x + pw > w) pw = w - x;
                    if (y + ph > h) ph = h - y;
                    draw(w, h, k * 2 + r);
                    memset(p, 0x55, sizeof p);
                    glReadPixels(x, y, pw, ph, r ? GL_BGRA : GL_RGBA, GL_UNSIGNED_BYTE, p);
                    check(wrong(x, y, pw, ph, k * 2 + r, r, f[i].tol) + 10000000 * (glGetError() != 0), "%s %dx%d, %dx%d at %d,%d as %s",
                          f[i].name, w, h, pw, ph, x, y, r ? "BGRA" : "RGBA");
                }
            /* copies to b, from a part to the same place in it */
            for (k = 0; k < 2; k++) {
                int x = w > 200 ? 37 : 3, y = 21, cw = w - x - 5, ch = h - y - 9;
                draw(w, h, 20 + k);
                if (!k) {
                    glBindTexture(GL_TEXTURE_2D, b);
                    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, x, y, x, y, cw, ch);
                }
                glBindFramebuffer(GL_FRAMEBUFFER, fbo[1]);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, b, 0);
                if (k) {
                    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo[0]);
                    glBlitFramebuffer(x, y, x + cw, y + ch, x, y, x + cw, y + ch, GL_COLOR_BUFFER_BIT, GL_NEAREST);
                    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo[1]);
                }
                memset(p, 0x55, sizeof p);
                glReadPixels(x, y, cw, ch, GL_RGBA, GL_UNSIGNED_BYTE, p);
                check(wrong(x, y, cw, ch, 20 + k, 0, f[i].tol) + 10000000 * (glGetError() != 0), "%s %dx%d copied by %s", f[i].name, w, h, k ? "glBlitFramebuffer" : "glCopyTexSubImage2D");
                glBindFramebuffer(GL_FRAMEBUFFER, fbo[0]);
            }
            glDeleteTextures(1, &a);
            glDeleteTextures(1, &b);
        }
    /* how long: the GPU's drawing ended first */
    for (i = 0; i < 4; i++) {
        static const int z[4][2] = { { 1024, 773 }, { 659, 369 }, { 200, 200 }, { 90, 90 } };
        GLuint a = texture(GL_RGBA8, 1024, 773), b = texture(GL_RGBA8, 1024, 773);
        double t[3] = { 0, 0, 0 }, t0;
        glBindFramebuffer(GL_FRAMEBUFFER, fbo[0]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, a, 0);
        for (r = 0; r < 24; r++) {
            glClearColor(r / 20.0f, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); glFinish();
            t0 = ms();
            glReadPixels(0, 0, z[i][0], z[i][1], GL_BGRA, GL_UNSIGNED_BYTE, p);
            if (r >= 4) t[0] += ms() - t0;
            glFinish();
            t0 = ms();
            glReadPixels(0, 0, z[i][0], z[i][1], GL_RGBA, GL_UNSIGNED_BYTE, p);
            if (r >= 4) t[1] += ms() - t0;
            glBindTexture(GL_TEXTURE_2D, b);
            glFinish();
            t0 = ms();
            glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, z[i][0], z[i][1]); glFinish();
            if (r >= 4) t[2] += ms() - t0;
        }
        fprintf(out, "%4dx%-4d of 1024x773: read as BGRA %6.2f ms, as RGBA %6.2f ms, copied %6.2f ms\n", z[i][0], z[i][1], t[0] / 20, t[1] / 20, t[2] / 20);
        glDeleteTextures(1, &a);
        glDeleteTextures(1, &b);
    }
    fprintf(out, "%d checks, %d failures: %s\n", checks, fails, fails ? "FAIL" : "ALL PASS");
    fclose(out);
    eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglTerminate(d);
    return fails != 0;
}
