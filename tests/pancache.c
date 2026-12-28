/*
 * pancache.c - frames read back through a cached buffer on the RK3399's
 * driver (panfrost, 20.3.5-39), with no RK3399: run with V3DM$Fake set to
 * panfrost, whose cached buffers are two copies, the program's and the
 * GPU's, the same only once synced (v3d/libdrm/src/drm_riscos_fake.c).
 * Each fragment job there fills the frame with a colour of its own (red
 * 1 to 255), so a frame that comes back with an older colour, or with two,
 * was read without its sync.
 *
 *   pancache [-n frames (40)] [-o file]
 *
 * *Set V3DM$Uncached 1 reads through an uncached buffer, as before. (The
 * fake's uncached buffers hold what the CPU last wrote: nothing is drawn
 * there, so the checks can't pass, and only the times mean something.)
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <GL/gl.h>
#include <GL/osmesa.h>

static FILE *outf;
static int checks, failures;

static void out(const char *fmt, ...)
{
    va_list a;
    va_start(a, fmt); vprintf(fmt, a); va_end(a);
    if (outf) { va_start(a, fmt); vfprintf(outf, fmt, a); va_end(a); fflush(outf); }
    fflush(stdout);
}

static void check(int ok, const char *what, int w, int h, int frame)
{
    checks++;
    if (!ok) {
        failures++;
        out("FAIL  %dx%d, frame %d: %s\n", w, h, frame, what);
    }
}

/* the one red value of the w x h pixels at p, or 0 if they aren't all of
   one job's colour */
static int colour(const unsigned char *p, int w, int h)
{
    int i, red = p[0];
    for (i = 0; i < w * h; i++, p += 4)
        if (p[0] != red || p[1] || p[2] || p[3] != 255)
            return 0;
    return red;
}

static void size(int w, int h, int frames)
{
    unsigned char *pic = calloc(1, (size_t) w * h * 4), *px = calloc(1, (size_t) w * h * 4);
    OSMesaContext c = OSMesaCreateContextExt(OSMESA_RGBA, 24, 8, 0, NULL);
    int f, last = 0, red;
    if (!pic || !px || !c || !OSMesaMakeCurrent(c, pic, GL_UNSIGNED_BYTE, w, h)) {
        check(0, "no context", w, h, 0);
        return;
    }
    if (!checks)
        out("%s\n", (const char *) glGetString(GL_RENDERER));
    for (f = 0; f < frames; f++) {
        glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glBegin(GL_TRIANGLES);
        glColor3f(1, 1, 1); glVertex2f(-1, -1); glVertex2f(1, -1); glVertex2f(0, 1);
        glEnd();
        glFinish();                     /* read back into pic */
        red = colour(pic, w, h);
        check(red != 0, "the frame isn't one job's", w, h, f);
        check(red != last, "the frame is an older one", w, h, f);
        last = red;
        /* a part, a second time, after another job */
        glClear(GL_COLOR_BUFFER_BIT);
        glReadPixels(3, 5, w - 7, h - 9, GL_RGBA, GL_UNSIGNED_BYTE, px);
        red = colour(px, w - 7, h - 9);
        check(red != 0, "glReadPixels isn't one job's", w, h, f);
        check(red != last, "glReadPixels is an older frame", w, h, f);
        last = red;
    }
    OSMesaDestroyContext(c);
    free(pic);
    free(px);
}

int main(int argc, char **argv)
{
    int i, n = 40;
    const char *fake = getenv("V3DM$Fake");
    for (i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "-n")) n = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "-o")) outf = fopen(argv[i + 1], "w");
    }
    if (!fake || strcmp(fake, "panfrost")) {
        out("run with *Set V3DM$Fake panfrost\n");
        return 1;
    }
    size(64, 48, n);
    size(130, 70, n);
    size(641, 333, n);
    out("%d checks, %d failures: %s\n", checks, failures, failures ? "FAIL" : "ALL PASS");
    return failures != 0;
}
