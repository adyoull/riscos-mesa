/*
 * mipmem.c - the GPU memory a mipmapped texture takes, and its levels'
 * pictures (20.3.5-39, for the i.MX6's GC2000: every texture whose levels
 * were made by the GPU kept three copies of itself).
 *
 *   mipmem [-n textures (8)] [-c command] [-o file]
 *
 * Textures of 1024x1024 are made and drawn in each of the ways programs
 * make them: level 0 only; every level given by the program; levels given
 * with no data, then glGenerateMipmap (as ANGLE does); glGenerateMipmap
 * alone. With -c, the command (EtnaRender, say) is run after each, and
 * again 3 seconds later, and what it says is in use is shown. Then the pictures: four
 * quarters of four colours, found in every level of 2x2 or more, for
 * several sizes, two formats and a cube's faces; after a second
 * glGenerateMipmap over a changed level 0; and for a texture that is drawn
 * into (its framebuffer bound while its levels are made).
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/osmesa.h>

#define WIN 1024
static FILE *outf;
static int checks, failures;
static const char *command;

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

/* kb: what the textures need; later, no more than half as much again may be
   in use than before them (EtnaRender's "in use (KB)") */
static long baseline = -1;
static void memory(const char *what, int later, double kb)
{

    char line[512];
    FILE *f;
    glFinish();
    if (!command)
        return;
    if (later) {                /* what was kept for reuse has had time to go */
        double t = now();
        while (now() - t < 3)
            ;
        glClear(GL_COLOR_BUFFER_BIT);
        glFinish();
    }
    out("-- %s%s\n", what, later ? ", 3 seconds later" : "");
    snprintf(line, sizeof line, "%s { > mipmem_tmp }", command);
    system(line);
    f = fopen("mipmem_tmp", "r");
    if (!f)
        return;
    while (fgets(line, sizeof line, f))
        if (strstr(line, "in use (") || strstr(line, "  refused:"))
        {
            const char *v = strstr(line, "in use (KB):");
            out("   %s", line);
            if (v) {
                long use = atol(v + 12);
                if (baseline < 0)
                    baseline = use;
                else if (later) {
                    int bad = use - baseline > kb * 1.5;
                    checks++;
                    failures += bad;
                    out("%s  %ld KB for %.0f KB of pictures\n", bad ? "FAIL" : "ok  ", use - baseline, kb);
                }
            }
        }
    fclose(f);
    remove("mipmem_tmp");
}

/* the four quarters' colours of picture k: 8 bits, exact in 5:6:5 too */
static void colour(int k, int q, unsigned char *c)
{
    int v = (k * 5 + q * 3 + 1) & 7;
    c[0] = v & 1 ? 255 : 0;
    c[1] = v & 2 ? 255 : 0;
    c[2] = v & 4 ? 255 : 0;
    c[3] = 255;
}

static unsigned char *picture(int k, int w, int h)
{
    unsigned char *p = malloc((size_t) w * h * 4 + 4);
    int x, y;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            colour(k, (y >= h / 2) * 2 + (x >= w / 2), p + ((size_t) y * w + x) * 4);
    return p;
}

static void quad(GLenum target, int face, int w, int h)
{
    static const signed char o[6][3] = { { 1,1,1 }, { -1,1,-1 }, { -1,1,-1 }, { -1,-1,1 }, { -1,1,1 }, { 1,1,-1 } };
    static const signed char s[6][3] = { { 0,0,-1 }, { 0,0,1 }, { 1,0,0 }, { 1,0,0 }, { 1,0,0 }, { -1,0,0 } };
    static const signed char t[6][3] = { { 0,-1,0 }, { 0,-1,0 }, { 0,0,1 }, { 0,0,-1 }, { 0,-1,0 }, { 0,-1,0 } };
    static const char st[4][2] = { { 0,0 }, { 1,0 }, { 1,1 }, { 0,1 } };
    int i;
    glViewport(0, 0, w, h);
    glEnable(target);
    glBegin(GL_QUADS);
    for (i = 0; i < 4; i++) {
        if (target == GL_TEXTURE_CUBE_MAP)
            glTexCoord3f(o[face][0] + 2 * st[i][0] * s[face][0] + 2 * st[i][1] * t[face][0],
                         o[face][1] + 2 * st[i][0] * s[face][1] + 2 * st[i][1] * t[face][1],
                         o[face][2] + 2 * st[i][0] * s[face][2] + 2 * st[i][1] * t[face][2]);
        else
            glTexCoord2f(st[i][0], st[i][1]);
        glVertex2f(st[i][0] * 2 - 1, st[i][1] * 2 - 1);
    }
    glEnd();
    glDisable(target);
}

/* every level of the bound texture (or a cube's face) has picture k */
static void levels(const char *what, GLenum target, int face, int k, int w, int h, int fuzz)
{
    unsigned char c[4], px[4];
    int l, q, i;
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    for (l = 0; (w >> l) >= 2 && (h >> l) >= 2; l++) {
        int lw = w >> l, lh = h >> l, bad = 0;
        glClearColor(0.5f, 0.5f, 0.5f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        quad(target, face, lw, lh);
        for (q = 0; q < 4; q++) {
            int x = q & 1 ? lw * 3 / 4 : lw / 4, y = q & 2 ? lh * 3 / 4 : lh / 4;
            if (lw == 2) x = q & 1;
            if (lh == 2) y = q >> 1;
            glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
            colour(k, q, c);
            for (i = 0; i < 3; i++)
                if (abs(px[i] - c[i]) > fuzz)
                    bad = 1;
            if (bad) {
                out("FAIL  %s %dx%d level %d quarter %d: %d,%d,%d, not %d,%d,%d\n", what, w, h, l, q,
                    px[0], px[1], px[2], c[0], c[1], c[2]);
                break;
            }
        }
        checks++;
        failures += bad;
    }
}

enum { NONE, OWN, ANGLE, GEN };

static GLuint make(int mode, int k, int w, int h, GLenum internal)
{
    unsigned char *p = picture(k, w, h);
    GLuint t;
    int l;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, internal, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, p);
    free(p);
    for (l = 1; (mode == OWN || mode == ANGLE) && ((w >> l) || (h >> l)); l++) {
        int lw = w >> l ? w >> l : 1, lh = h >> l ? h >> l : 1;
        p = mode == OWN ? picture(k, lw, lh) : NULL;
        glTexImage2D(GL_TEXTURE_2D, l, internal, lw, lh, 0, GL_RGBA, GL_UNSIGNED_BYTE, p);
        free(p);
    }
    if (mode == ANGLE || mode == GEN)
        glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                    mode == NONE ? GL_LINEAR : GL_LINEAR_MIPMAP_LINEAR);
    quad(GL_TEXTURE_2D, 0, 256, 256);
    return t;
}

int main(int argc, char **argv)
{
    static const char *const names[] = { "level 0 only", "every level given",
        "levels with no data, then glGenerateMipmap", "glGenerateMipmap alone" };
    static const int sizes[][2] = { { 1024, 1024 }, { 512, 128 }, { 128, 512 }, { 256, 256 }, { 64, 64 },
        { 32, 32 }, { 16, 16 }, { 8, 8 }, { 4, 64 }, { 320, 192 }, { 1024, 16 } };
    unsigned char *pic = calloc(1, WIN * WIN * 4);
    OSMesaContext c = OSMesaCreateContextExt(OSMESA_RGBA, 24, 8, 0, NULL);
    GLuint t[64], fb;
    int i, m, n = 8, f, before;
    char what[80];

    for (i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "-n")) n = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "-c")) command = argv[i + 1];
        else if (!strcmp(argv[i], "-o")) outf = fopen(argv[i + 1], "w");
    }
    if (n < 1 || n > 64) n = 8;
    if (!pic || !c || !OSMesaMakeCurrent(c, pic, GL_UNSIGNED_BYTE, WIN, WIN)) {
        out("no context\n");
        return 1;
    }
    out("%s\n", (const char *) glGetString(GL_RENDERER));
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glClear(GL_COLOR_BUFFER_BIT);       /* (the frame's own buffers are made) */
    memory("nothing made", 0, 0);
    if (command && baseline < 0) {
        checks++;
        failures++;
        out("FAIL  \"%s\" gave no \"in use (KB):\"\n", command);
    }
    for (m = NONE; m <= GEN; m++) {
        double mb = n * 4.0 * (m == NONE ? 1 : 4 / 3.0);
        double t0;
        glFinish();
        t0 = now();
        for (i = 0; i < n; i++)
            t[i] = make(m, i, 1024, 1024, GL_RGBA8);
        glFinish();
        t0 = now() - t0;
        snprintf(what, sizeof what, "%d of 1024x1024, %s: %.0f MB", n, names[m], mb);
        memory(what, 0, mb * 1024);
        memory(what, 1, mb * 1024);
        out("   %.1f ms each to make and draw\n", t0 * 1000 / n);
        glBindTexture(GL_TEXTURE_2D, t[n - 1]);
        if (m != NONE)
            levels(names[m], GL_TEXTURE_2D, 0, n - 1, 1024, 1024, 0);
        glDeleteTextures(n, t);
    }

    for (m = OWN; m <= GEN; m++)
        for (i = 0; i < (int) (sizeof sizes / sizeof *sizes); i++)
            for (f = 0; f < 2; f++) {
                t[0] = make(m, i + m, sizes[i][0], sizes[i][1], f ? GL_RGB5 : GL_RGBA8);
                levels(f ? "5:6:5" : names[m], GL_TEXTURE_2D, 0, i + m, sizes[i][0], sizes[i][1], 8);
                if (m != OWN) {         /* a new level 0, and the levels again */
                    unsigned char *p = picture(i + m + 1, sizes[i][0], sizes[i][1]);
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, sizes[i][0], sizes[i][1], GL_RGBA, GL_UNSIGNED_BYTE, p);
                    free(p);
                    glGenerateMipmap(GL_TEXTURE_2D);
                    levels("made again", GL_TEXTURE_2D, 0, i + m + 1, sizes[i][0], sizes[i][1], 8);
                }
                glDeleteTextures(1, t);
            }

    /* a cube, its faces' levels made one after another */
    glGenTextures(1, t);
    glBindTexture(GL_TEXTURE_CUBE_MAP, t[0]);
    for (f = 0; f < 6; f++) {
        unsigned char *p = picture(f, 256, 256);
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, GL_RGBA8, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, p);
        free(p);
    }
    glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
    for (f = 0; f < 6; f++)
        levels("cube", GL_TEXTURE_CUBE_MAP, f, f, 256, 256, 8);
    glDeleteTextures(1, t);

    /* drawn into, four times: a picture drawn into level 0 through a
       framebuffer, and the levels made with it bound and not */
    glGenFramebuffers(1, &fb);
    t[1] = make(GEN, 0, 256, 256, GL_RGBA8);
    for (f = 0; f < 4; f++) {
        t[0] = make(GEN, f + 2, 256, 256, GL_RGBA8);
        glBindFramebuffer(GL_FRAMEBUFFER, fb);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t[1], 0);
        quad(GL_TEXTURE_2D, 0, 256, 256);
        if (f & 1)
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glBindTexture(GL_TEXTURE_2D, t[1]);
        glGenerateMipmap(GL_TEXTURE_2D);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        levels("drawn into", GL_TEXTURE_2D, 0, f + 2, 256, 256, 8);
        glDeleteTextures(1, t);
    }
    glDeleteTextures(1, t + 1);

    /* drawn into level 1, more than once, then the levels made: they're made
       from level 0, and level 1 is not what was drawn there */
    for (f = 0; f < 4; f++) {
        t[0] = make(GEN, 1, 256, 256, GL_RGBA8);
        glBindFramebuffer(GL_FRAMEBUFFER, fb);
        for (i = 1; i <= (f & 2 ? 3 : 1); i++) {
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t[0], i);
            glViewport(0, 0, 256 >> i, 256 >> i);
            for (m = 0; m < 3 - (f & 1) * 2; m++) {
                glClearColor(0.5f, 0.25f, 0.5f, 1);
                glClear(GL_COLOR_BUFFER_BIT);
                glBegin(GL_TRIANGLES);
                glVertex2f(-1, -1); glVertex2f(1, -1); glVertex2f(0, 1);
                glEnd();
            }
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glBindTexture(GL_TEXTURE_2D, t[0]);
        glGenerateMipmap(GL_TEXTURE_2D);
        levels("level 1 drawn into before", GL_TEXTURE_2D, 0, 1, 256, 256, 8);
        glDeleteTextures(1, t);
    }
    before = (int) glGetError();
    checks++;
    if (before) {
        failures++;
        out("FAIL  glGetError %x\n", before);
    }
    out("%d checks, %d failures: %s\n", checks, failures, failures ? "FAIL" : "ALL PASS");
    OSMesaDestroyContext(c);
    return failures != 0;
}
