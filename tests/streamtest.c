/*
 * streamtest.c - the CPU work the GL driver does on data a program hands
 * it each frame: texture uploads in several formats, indexed draws from
 * the program's own memory, and glReadPixels. For the GPU library on a
 * Pi 4 (or software: *Set LIBGL_ALWAYS_SOFTWARE 1).
 *
 * An off-screen OSMesa context, 256x256. Each mode runs for a time (or
 * -f frames) and prints milliseconds a frame:
 *   rgba rgb bgra lum   8 glTexSubImage2D a frame, 256x256, GL_UNSIGNED_BYTE
 *                       in that format, each drawn on a small triangle
 *   elems elems32       64 glDrawElements a frame from client arrays, 3000
 *                       GLushort / GLuint indices into 4000 vertices
 *   read readbgra       glReadPixels of the whole 256x256, RGBA / BGRA
 * Then a check: a 256x256 texture uploaded in each format is drawn over
 * the whole context and read back, every pixel against the colours it
 * should give ("ok" or "FAILED" and the first wrong pixel).
 *
 *   streamtest [-m mode] [-f frames | seconds a mode (1)] [-o file]
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/osmesa.h>
#include "hrtime.h"

#define SIZE 256
#define NV 4000
#define NI 3000

static FILE *outf;
static int failures;

static void out(const char *fmt, ...)
{
    va_list a;
    va_start(a, fmt); vprintf(fmt, a); va_end(a);
    if (outf) { va_start(a, fmt); vfprintf(outf, fmt, a); va_end(a); fflush(outf); }
    fflush(stdout);
}

static const char *const modes[] = { "rgba", "rgb", "bgra", "lum", "elems", "elems32", "read", "readbgra" };
#define NMODES (int) (sizeof modes / sizeof modes[0])

static unsigned char *px, *rd;
static float *verts;
static unsigned short *ix;
static unsigned *ix32;
static GLuint tex;

static GLenum fmt_of(const char *m)
{
    return !strcmp(m, "rgb") ? GL_RGB : !strcmp(m, "bgra") ? GL_BGRA : !strcmp(m, "lum") ? GL_LUMINANCE : GL_RGBA;
}

static void tex_for(const char *m)
{
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, !strcmp(m, "lum") ? GL_LUMINANCE : !strcmp(m, "rgb") ? GL_RGB : GL_RGBA,
                 SIZE, SIZE, 0, fmt_of(m), GL_UNSIGNED_BYTE, px);
}

static void frame(const char *m, int f)
{
    int k;
    glClear(GL_COLOR_BUFFER_BIT);
    if (!strcmp(m, "rgba") || !strcmp(m, "rgb") || !strcmp(m, "bgra") || !strcmp(m, "lum")) {
        glEnable(GL_TEXTURE_2D);
        for (k = 0; k < 8; k++) {
            px[k] = (unsigned char) (f + k);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, SIZE, SIZE, fmt_of(m), GL_UNSIGNED_BYTE, px);
            glBegin(GL_TRIANGLES);
            glTexCoord2f(0, 0); glVertex2f(0, 0);
            glTexCoord2f(1, 0); glVertex2f(0.1f, 0);
            glTexCoord2f(0, 1); glVertex2f(0, 0.1f);
            glEnd();
        }
        glDisable(GL_TEXTURE_2D);
    } else if (!strcmp(m, "elems") || !strcmp(m, "elems32")) {
        glEnableClientState(GL_VERTEX_ARRAY);
        glVertexPointer(2, GL_FLOAT, 0, verts);
        for (k = 0; k < 64; k++)
            glDrawElements(GL_TRIANGLES, NI, m[5] ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT,
                           m[5] ? (const void *) ix32 : (const void *) ix);
        glDisableClientState(GL_VERTEX_ARRAY);
    } else {
        glReadPixels(0, 0, SIZE, SIZE, m[4] ? GL_BGRA : GL_RGBA, GL_UNSIGNED_BYTE, rd);
    }
}

/* a texture uploaded in m's format, drawn 1:1 over the context with
   GL_NEAREST and GL_REPLACE, and read back: each pixel against what the
   format gives (RGB: alpha 255; luminance: L,L,L,255; BGRA swapped) */
static void check(const char *m)
{
    int x, y, bad = -1;
    unsigned char want[4], *p;
    for (x = 0; x < SIZE * SIZE * 4; x++)
        px[x] = (unsigned char) ((x * 7 + (x >> 10) * 13) ^ (x >> 4));
    tex_for(m);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glEnable(GL_TEXTURE_2D);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex2f(-1, -1);
    glTexCoord2f(1, 0); glVertex2f(1, -1);
    glTexCoord2f(1, 1); glVertex2f(1, 1);
    glTexCoord2f(0, 1); glVertex2f(-1, 1);
    glEnd();
    glDisable(GL_TEXTURE_2D);
    glReadPixels(0, 0, SIZE, SIZE, GL_RGBA, GL_UNSIGNED_BYTE, rd);
    for (y = 0; y < SIZE && bad < 0; y++)
        for (x = 0; x < SIZE; x++) {
            int i = y * SIZE + x;
            if (!strcmp(m, "rgb")) {
                p = px + i * 3; want[0] = p[0]; want[1] = p[1]; want[2] = p[2]; want[3] = 255;
            } else if (!strcmp(m, "lum")) {
                want[0] = want[1] = want[2] = px[i]; want[3] = 255;
            } else if (!strcmp(m, "bgra")) {
                p = px + i * 4; want[0] = p[2]; want[1] = p[1]; want[2] = p[0]; want[3] = p[3];
            } else {
                memcpy(want, px + i * 4, 4);
            }
            if (memcmp(want, rd + i * 4, 4)) {
                bad = i;
                break;
            }
        }
    if (bad < 0) {
        out("check %-5s ok\n", m);
    } else {
        failures++;
        out("check %-5s FAILED at %d,%d: %d,%d,%d,%d, expected %d,%d,%d,%d\n", m, bad % SIZE, bad / SIZE,
            rd[bad * 4], rd[bad * 4 + 1], rd[bad * 4 + 2], rd[bad * 4 + 3], want[0], want[1], want[2], want[3]);
    }
}

int main(int argc, char **argv)
{
    const char *only = NULL;
    int frames = 0, i, f, n;
    double secs = 1, t0, t;
    void *buf = malloc(SIZE * SIZE * 4);
    OSMesaContext ctx;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-m") && i + 1 < argc) only = argv[++i];
        else if (!strcmp(argv[i], "-f") && i + 1 < argc) frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) outf = fopen(argv[++i], "w");
        else if (atof(argv[i]) > 0) secs = atof(argv[i]);
    }
    px = malloc(SIZE * SIZE * 4);
    rd = malloc(SIZE * SIZE * 4);
    verts = malloc(NV * 2 * sizeof(float));
    ix = malloc(NI * sizeof *ix);
    ix32 = malloc(NI * sizeof *ix32);
    if (!buf || !px || !rd || !verts || !ix || !ix32)
        return 1;
    for (i = 0; i < SIZE * SIZE * 4; i++) px[i] = (unsigned char) (i * 7);
    for (i = 0; i < NV * 2; i++) verts[i] = (i % 97) / 97.0f - 0.5f;
    for (i = 0; i < NI; i++) ix32[i] = ix[i] = (unsigned short) ((i * 13) % NV);
    ctx = OSMesaCreateContextExt(OSMESA_RGBA, 0, 0, 0, NULL);
    if (!ctx || !OSMesaMakeCurrent(ctx, buf, GL_UNSIGNED_BYTE, SIZE, SIZE)) {
        out("no context\n");
        return 1;
    }
    out("streamtest: %s / %s\n", (const char *) glGetString(GL_RENDERER), (const char *) glGetString(GL_VERSION));
    glGenTextures(1, &tex);
    for (n = 0; n < NMODES; n++) {
        const char *m = modes[n];
        if (only && strcmp(only, m))
            continue;
        tex_for(m);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        frame(m, 0);
        glFinish();
        f = 0;
        t0 = hr_seconds();
        do {
            frame(m, f++);
            glFinish();
        } while (frames ? f < frames : hr_seconds() - t0 < secs);
        t = hr_seconds() - t0;
        out("%-9s %8.3f ms a frame\n", m, 1e3 * t / f);
    }
    for (n = 0; n < 4; n++)
        if (!only || !strcmp(only, modes[n]))
            check(modes[n]);
    out(failures ? "streamtest: %d FAILED\n" : "streamtest: all checks passed\n", failures);
    OSMesaDestroyContext(ctx);
    return failures != 0;
}
