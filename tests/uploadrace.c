/*
 * uploadrace.c - a texture the program changes while the GPU may still be
 * drawing with it. Each round draws a large framebuffer object many times
 * with texture T (one colour), submits it (glFlush), at once uploads the
 * other colour into T with glTexSubImage2D, then reads the framebuffer
 * back: every pixel must be the old colour. Mesa makes the upload wait
 * for the GPU to finish with T (or gives T a new buffer); a pixel of the
 * new colour means the GPU read T while the CPU was writing it.
 *
 * For the GPU library on a Pi 4 (or software: *Set LIBGL_ALWAYS_SOFTWARE 1).
 *
 *   uploadrace [-n rounds (40)] [-k draws a round (24)] [-o file]
 *
 * Modes, each for the given rounds:
 *   whole    all of T replaced (Mesa may give it a new buffer)
 *   rows     the top half of T's rows (the CPU writes into T's buffer
 *            once the GPU has finished with it)
 *   mipmap   all of level 0 of a mipmapped T, then glGenerateMipmap
 *   fbo-vs   T drawn by the GPU (a framebuffer object, one colour a
 *            round), then read by a vertex shader in the next draw, which
 *            passes its colour on: the draw must see this round's colour,
 *            all of it (Mesa makes the binner wait for the render before)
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

#define FB 1024                 /* the framebuffer object drawn into */
#define TS 256                  /* the texture */

static FILE *outf;

static void out(const char *fmt, ...)
{
    va_list a;
    va_start(a, fmt); vprintf(fmt, a); va_end(a);
    if (outf) { va_start(a, fmt); vfprintf(outf, fmt, a); va_end(a); fflush(outf); }
    fflush(stdout);
}

static unsigned char *texels, *readback;

static void fill(unsigned rgba)
{
    int i;
    for (i = 0; i < TS * TS; i++)
        memcpy(texels + i * 4, &rgba, 4);
}

static const char vs_src[] =
    "#version 120\n"
    "uniform sampler2D t;\n"
    "varying vec4 c;\n"
    "void main() {\n"
    "    c = texture2DLod(t, vec2(0.5, 0.5), 0.0);\n"
    "    gl_Position = gl_Vertex;\n"
    "}\n";
static const char fs_src[] =
    "#version 120\n"
    "varying vec4 c;\n"
    "void main() { gl_FragColor = c; }\n";

static GLuint vs_program(void)
{
    GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER), p;
    const char *a = vs_src, *b = fs_src;
    GLint ok = 0;
    glShaderSource(v, 1, &a, NULL);
    glShaderSource(f, 1, &b, NULL);
    glCompileShader(v);
    glCompileShader(f);
    p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    return ok ? p : 0;
}

/* fbo-vs: each round T (an FBO's texture) is cleared to this round's
   colour by the GPU, then the big framebuffer drawn k times with a vertex
   shader reading T: every pixel must be this round's colour */
static int fbo_vs(GLuint fbo, int rounds, int k, const unsigned *colours)
{
    GLuint t, tfbo, prog = vs_program();
    int i, bad_rounds = 0;
    double t0;
    if (!prog) {
        out("fbo-vs: the shaders didn't build\n");
        return rounds;
    }
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenFramebuffers(1, &tfbo);
    glBindFramebuffer(GL_FRAMEBUFFER, tfbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
    glUseProgram(prog);
    glUniform1i(glGetUniformLocation(prog, "t"), 0);
    t0 = hr_seconds();
    for (i = 0; i < rounds; i++) {
        unsigned now = colours[i & 1];
        const unsigned char *b = (const unsigned char *) &now;
        int p, bad = 0, j;
        glBindFramebuffer(GL_FRAMEBUFFER, tfbo);
        glViewport(0, 0, 64, 64);
        glClearColor(b[0] / 255.0f, b[1] / 255.0f, b[2] / 255.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, FB, FB);
        for (j = 0; j < k; j++) {
            glBegin(GL_QUADS);
            glVertex2f(-1, -1); glVertex2f(1, -1); glVertex2f(1, 1); glVertex2f(-1, 1);
            glEnd();
        }
        glReadPixels(0, 0, FB, FB, GL_RGBA, GL_UNSIGNED_BYTE, readback);
        for (p = 0; p < FB * FB; p++) {
            unsigned v;
            memcpy(&v, readback + p * 4, 4);
            if (v != now && !bad++)
                out("  fbo-vs round %d: pixel %d,%d is %08x, not %08x\n", i, p % FB, p / FB, v, now);
        }
        if (bad)
            bad_rounds++;
    }
    out("%-7s %3d rounds, %3d wrong, %.1f ms a round\n", "fbo-vs", rounds, bad_rounds,
        1e3 * (hr_seconds() - t0) / rounds);
    glUseProgram(0);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    return bad_rounds;
}

static void quads(int k)
{
    int i;
    for (i = 0; i < k; i++) {
        glBegin(GL_QUADS);
        glTexCoord2f(0, 0); glVertex2f(-1, -1);
        glTexCoord2f(1, 0); glVertex2f(1, -1);
        glTexCoord2f(1, 1); glVertex2f(1, 1);
        glTexCoord2f(0, 1); glVertex2f(-1, 1);
        glEnd();
    }
}

int main(int argc, char **argv)
{
    static const char *const modes[] = { "whole", "rows", "mipmap" };
    static const unsigned colours[2] = { 0xFF0000FFu, 0xFF00FF00u };  /* red, green (R,G,B,A bytes) */
    int rounds = 40, k = 24, m, i, failures = 0;
    void *buf = malloc(64 * 64 * 4);
    GLuint tex, fbtex, fbo;
    OSMesaContext ctx;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-n") && i + 1 < argc) rounds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-k") && i + 1 < argc) k = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) outf = fopen(argv[++i], "w");
    }
    texels = malloc(TS * TS * 4);
    readback = malloc(FB * FB * 4);
    if (!buf || !texels || !readback)
        return 1;
    ctx = OSMesaCreateContextExt(OSMESA_RGBA, 0, 0, 0, NULL);
    if (!ctx || !OSMesaMakeCurrent(ctx, buf, GL_UNSIGNED_BYTE, 64, 64)) {
        out("no context\n");
        return 1;
    }
    out("uploadrace: %s / %s; %d rounds of %d draws of %dx%d\n", (const char *) glGetString(GL_RENDERER),
        (const char *) glGetString(GL_VERSION), rounds, k, FB, FB);

    glGenTextures(1, &fbtex);
    glBindTexture(GL_TEXTURE_2D, fbtex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, FB, FB, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fbtex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        out("framebuffer object not complete\n");
        return 1;
    }
    glViewport(0, 0, FB, FB);
    glEnable(GL_TEXTURE_2D);

    for (m = 0; m < 3; m++) {
        int bad_rounds = 0, first_bad = -1, mip = m == 2;
        double t0;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mip ? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        fill(colours[0]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, TS, TS, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
        if (mip)
            glGenerateMipmap(GL_TEXTURE_2D);
        t0 = hr_seconds();
        for (i = 0; i < rounds; i++) {
            unsigned now = colours[i & 1], next = colours[(i + 1) & 1];
            int p, bad = 0, bad_row = -1;
            quads(k);
            glFlush();                  /* the GPU is drawing with T */
            fill(next);
            if (m == 1)
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, TS / 2, TS, TS / 2, GL_RGBA, GL_UNSIGNED_BYTE, texels);
            else
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, TS, TS, GL_RGBA, GL_UNSIGNED_BYTE, texels);
            if (mip)
                glGenerateMipmap(GL_TEXTURE_2D);
            glReadPixels(0, 0, FB, FB, GL_RGBA, GL_UNSIGNED_BYTE, readback);
            for (p = 0; p < FB * FB; p++) {
                unsigned v;
                memcpy(&v, readback + p * 4, 4);
                if (v != now) {
                    if (!bad++)
                        bad_row = p / FB;
                }
            }
            if (bad) {
                bad_rounds++;
                if (first_bad < 0) {
                    first_bad = i;
                    out("  %s round %d: %d pixels not the old colour, the first in row %d\n",
                        modes[m], i, bad, bad_row);
                }
            }
            if (m == 1) {
                /* the rest of T to the new colour, for the next round */
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, TS, TS / 2, GL_RGBA, GL_UNSIGNED_BYTE, texels);
            }
        }
        out("%-7s %3d rounds, %3d wrong, %.1f ms a round\n", modes[m], rounds, bad_rounds,
            1e3 * (hr_seconds() - t0) / rounds);
        failures += bad_rounds;
        glDeleteTextures(1, &tex);
    }
    failures += fbo_vs(fbo, rounds, k, colours);
    out(failures ? "uploadrace: %d rounds FAILED\n" : "uploadrace: all rounds right\n", failures);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    OSMesaDestroyContext(ctx);
    if (outf)
        fclose(outf);
    return failures != 0;
}
