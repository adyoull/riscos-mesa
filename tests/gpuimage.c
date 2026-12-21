/*
 * gpuimage.c - the GPU drawing straight into the program's own memory
 * (EGL_RISCOS_image_memory), as a compositor would use it: an
 * EGLImage over a page-aligned buffer, made a renderbuffer and a
 * framebuffer's colour attachment, drawn, finished, and read by the
 * processor with no glReadPixels.
 *
 *   gpuimage [-o file] [-n frames]
 *
 * Checks: the extension listed (where it isn't, nothing else is tried:
 * software, RISC OS on Linux, an older GPU library); bad parameters
 * refused; an image in B,G,R,A bytes (cairo's ARGB32) and one in R,G,B,A;
 * a framebuffer on each; what the GPU drew in the memory, in that byte
 * order, row 0 GL's bottom row; glReadPixels agreeing; the image as a
 * texture drawn into the other; a fence; eglDestroyImageKHR. Then the time
 * for a 1024x768 frame drawn into memory against drawn and read back with
 * glReadPixels. Then a compositor's frames (from 20.3.5-32): each drawn
 * with a quad into the same image, finished, and found in the memory, at
 * 1536x921 with the image's height real and padded, and 1024x768; and a
 * texture given a smaller size with glTexImage2D after it was drawn. Then
 * (20.3.5-32) YUV images (EGL_RISCOS_image_memory_yuv), where listed. With
 * V3DM$Fake set nothing is drawn: the pictures aren't checked.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <EGL/eglext_riscos.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#ifndef EGL_PLATFORM_SURFACELESS_MESA
#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD
#endif
#define FOURCC_AR24 0x34325241          /* DRM_FORMAT_ARGB8888: B,G,R,A bytes */
#define FOURCC_AB24 0x34324241          /* DRM_FORMAT_ABGR8888: R,G,B,A bytes */

static FILE *out;
static int checks, failures, drawn = 1;
static EGLDisplay dpy;
static PFNEGLCREATEIMAGEKHRPROC create_image;
static PFNEGLDESTROYIMAGEKHRPROC destroy_image;
static PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC image_storage;
static PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_texture;

#define CHECK(c, ...) do { checks++; if (c) { fprintf(out, "ok    "); } \
    else { failures++; fprintf(out, "FAIL  "); } fprintf(out, __VA_ARGS__); fputc('\n', out); fflush(out); } while (0)

static double now(void)
{
    return (double) clock() / CLOCKS_PER_SEC;
}

/* page-aligned memory, whole pages */
static unsigned char *pages(size_t bytes)
{
    unsigned char *p = (unsigned char *) memalign(4096, (bytes + 4095) & ~(size_t) 4095);
    if (p)
        memset(p, 0x11, (bytes + 4095) & ~(size_t) 4095);
    return p;
}

static EGLImageKHR image(void *mem, int w, int h, int row_bytes, int fourcc)
{
    EGLint a[] = { EGL_WIDTH, w, EGL_HEIGHT, h, EGL_ROW_BYTES_RISCOS, row_bytes,
                   EGL_LINUX_DRM_FOURCC_EXT, fourcc, EGL_NONE };
    return create_image(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, (EGLClientBuffer) mem, a);
}

/* a framebuffer whose colour buffer is the image */
static GLuint framebuffer(EGLImageKHR img, GLuint *rb)
{
    GLuint fb;
    glGenRenderbuffers(1, rb);
    glBindRenderbuffer(GL_RENDERBUFFER, *rb);
    image_storage(GL_RENDERBUFFER, (GLeglImageOES) img);
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, *rb);
    return fb;
}

/* the 4 bytes at row y of memory with rows row_bytes apart, as b0 b1 b2 b3 */
static unsigned at(const unsigned char *mem, int row_bytes, int x, int y)
{
    const unsigned char *p = mem + (size_t) y * row_bytes + x * 4;
    return (unsigned) p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

static GLuint program(void)
{
    static const char *vs = "attribute vec2 p; varying vec2 t;\n"
                            "void main() { t = p * 0.5 + 0.5; gl_Position = vec4(p, 0.0, 1.0); }\n";
    static const char *fs = "precision mediump float; varying vec2 t; uniform sampler2D s;\n"
                            "void main() { gl_FragColor = texture2D(s, t); }\n";
    GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER), p = glCreateProgram();
    glShaderSource(v, 1, &vs, NULL);
    glCompileShader(v);
    glShaderSource(f, 1, &fs, NULL);
    glCompileShader(f);
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "p");
    glLinkProgram(p);
    return p;
}

/* a quad in one colour (uniform c) */
static GLuint colour_program(GLint *loc)
{
    static const char *vs = "attribute vec2 p; void main() { gl_Position = vec4(p, 0.0, 1.0); }\n";
    static const char *fs = "precision mediump float; uniform vec4 c; void main() { gl_FragColor = c; }\n";
    GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER), p = glCreateProgram();
    glShaderSource(v, 1, &vs, NULL);
    glCompileShader(v);
    glShaderSource(f, 1, &fs, NULL);
    glCompileShader(f);
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "p");
    glLinkProgram(p);
    *loc = glGetUniformLocation(p, "c");
    return p;
}

/* (20.3.5-32) a compositor's frames, as a browser draws them: an image of
   w x h over memory with room for mem_h rows (rows w * 4 bytes), image
   height img_h; frames drawn with a quad each (no clear), in a colour
   that changes each frame, each finished and read from the memory at
   three rows. Checks that the image is taken and every frame reaches the
   memory: the first, and the ones after it with nothing rebound. */
static void compositor(int w, int h, int img_h, int mem_h, int frames, const GLfloat *quad)
{
    static const unsigned char colours[4][3] = { { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 }, { 255, 255, 0 } };
    int rb = w * 4, i, ok = 0, first_bad = -1, y[3];
    unsigned char *mem = pages((size_t) rb * mem_h);
    EGLImageKHR img;
    GLuint rbo, fbo, prog;
    GLint loc;
    unsigned got = 0, want = 0;
    if (!mem)
        return;
    img = image(mem, w, img_h, rb, FOURCC_AB24);
    CHECK(img != EGL_NO_IMAGE_KHR, "compositor %dx%d (image height %d, memory for %d rows): image taken (error %x)",
          w, h, img_h, mem_h, eglGetError());
    if (img == EGL_NO_IMAGE_KHR) {
        free(mem);
        return;
    }
    fbo = framebuffer(img, &rbo);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "compositor: framebuffer complete");
    prog = colour_program(&loc);
    glUseProgram(prog);
    glViewport(0, 0, w, h);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
    glEnableVertexAttribArray(0);
    y[0] = 0;
    y[1] = h / 2;
    y[2] = h - 1;
    for (i = 0; i < frames; i++) {
        const unsigned char *c = colours[i & 3];
        int j, frame_ok = 1;
        glUniform4f(loc, c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f, 1.0f);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glFinish();
        want = (unsigned) c[0] << 24 | c[1] << 16 | c[2] << 8 | 0xFF;
        for (j = 0; j < 3; j++)
            if ((got = at(mem, rb, w / 2, y[j])) != want)
                frame_ok = 0;
        if (frame_ok)
            ok++;
        else if (first_bad < 0)
            first_bad = i;
    }
    if (drawn)
        CHECK(ok == frames, "compositor: %d of %d frames in the memory (first wrong: %d; last read %08x, wanted %08x)",
              ok, frames, first_bad, got, want);
    CHECK(glGetError() == GL_NO_ERROR, "compositor: no GL errors");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    glDeleteRenderbuffers(1, &rbo);
    glDeleteProgram(prog);
    destroy_image(dpy, img);
    free(mem);
}

/* (20.3.5-32) a texture given a smaller size with glTexImage2D, after it
   was drawn with at its first size (a browser's pooled video planes:
   1920x1080, then 640x360; unbound, bound again and its filters set
   again, as Skia does): the whole new picture must be drawn, not the
   new data in a corner of the old storage. Drawn into an image over
   memory and looked at in three places; then again after a
   glTexSubImage2D at the new size. fmt: GL_LUMINANCE or GL_RGBA */
static void respecify(GLenum fmt, const char *name, GLuint prog, const GLfloat *quad)
{
    const int w = 256, h = 256, rb = w * 4;
    const int bpp = fmt == GL_RGBA ? 4 : 1;
    unsigned char *mem = pages((size_t) rb * h), *pix = malloc((size_t) 1920 * 1080 * 4);
    EGLImageKHR img;
    GLuint rbo, fbo, tex;
    int pass, j, ok;
    unsigned got = 0;
    static const int pts[3][2] = { { 10, 10 }, { 128, 128 }, { 245, 245 } };
    if (!mem || !pix)
        return;
    img = image(mem, w, h, rb, FOURCC_AB24);
    if (img == EGL_NO_IMAGE_KHR) {
        CHECK(0, "%s: an image to draw into", name);
        free(pix);
        return;
    }
    fbo = framebuffer(img, &rbo);
    glViewport(0, 0, w, h);
    glUseProgram(prog);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
    glEnableVertexAttribArray(0);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    memset(pix, 0x20, (size_t) 1920 * 1080 * bpp);
    glTexImage2D(GL_TEXTURE_2D, 0, fmt, 1920, 1080, 0, fmt, GL_UNSIGNED_BYTE, pix);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);      /* drawn with at its first size */
    glFinish();
    for (pass = 0; pass < 2; pass++) {
        unsigned char v = pass ? 0x60 : 0xE0;
        unsigned want = (unsigned) v << 24 | v << 16 | v << 8 | (fmt == GL_RGBA ? v : 0xFF);
        memset(pix, v, (size_t) 640 * 360 * bpp);
        if (pass == 0)
            glTexImage2D(GL_TEXTURE_2D, 0, fmt, 640, 360, 0, fmt, GL_UNSIGNED_BYTE, pix);
        else
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 640, 360, fmt, GL_UNSIGNED_BYTE, pix);
        /* as a browser's Skia does: unbound after the upload, bound again
           by name, its filters set again, then drawn */
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glFinish();
        ok = 1;
        for (j = 0; j < 3; j++)
            if ((got = at(mem, rb, pts[j][0], pts[j][1])) != want)
                ok = 0;
        if (drawn)
            CHECK(ok, "%s: 1920x1080 then glTexImage2D at 640x360%s: the new picture all over (%08x at (%d,%d) etc., wanted %08x)",
                  name, pass ? ", then glTexSubImage2D" : "", at(mem, rb, 245, 245), 245, 245, want);
    }
    CHECK(glGetError() == GL_NO_ERROR, "%s: no GL errors", name);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    glDeleteRenderbuffers(1, &rbo);
    glDeleteTextures(1, &tex);
    destroy_image(dpy, img);
    free(mem);
    free(pix);
}

/* (20.3.5-32) eglImageDamageRISCOS: a browser's spinner, 65x65 changing
   in a 1536x921 frame. After a first frame in red, damage (100, 100,
   65x65), then a frame drawn green all over: the damage must be green;
   outside it, what's there is reported (the old red where the GPU
   honours the damage, the i.MX6; green where it writes what it drew).
   Then the time for a frame whose draws touch only that square, with the
   damage given and with the whole image. */
static void damage_check(int frames, GLint *dummy, const GLfloat *quad)
{
    const int w = 1536, h = 921, rb = w * 4;
    static const EGLint sq[] = { 100, 100, 65, 65 };
    PFNEGLIMAGEDAMAGERISCOSPROC damage = (PFNEGLIMAGEDAMAGERISCOSPROC) eglGetProcAddress("eglImageDamageRISCOS");
    unsigned char *mem = pages((size_t) rb * ((h + 3) & ~3));
    EGLImageKHR img;
    GLuint rbo, fbo, prog;
    GLint loc;
    double t0, t_damage = 0, t_whole = 0;
    unsigned in, outside;
    int i, pass;
    (void) dummy;
    CHECK(damage != NULL, "eglImageDamageRISCOS from eglGetProcAddress");
    if (!damage || !mem)
        return;
    img = image(mem, w, h, rb, FOURCC_AB24);
    if (img == EGL_NO_IMAGE_KHR) {
        CHECK(0, "damage: a %dx%d image", w, h);
        return;
    }
    fbo = framebuffer(img, &rbo);
    prog = colour_program(&loc);
    glUseProgram(prog);
    glViewport(0, 0, w, h);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
    glEnableVertexAttribArray(0);
    glUniform4f(loc, 1, 0, 0, 1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glFinish();
    CHECK(damage(dpy, img, sq, 1), "damage: 65x65 at (100, 100) given");
    glUniform4f(loc, 0, 1, 0, 1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glFinish();
    in = at(mem, rb, 132, 132);
    outside = at(mem, rb, 10, 10);
    if (drawn) {
        CHECK(in == 0x00FF00FFu && at(mem, rb, 100, 100) == 0x00FF00FFu && at(mem, rb, 164, 164) == 0x00FF00FFu,
              "damage: the square is the new frame's green (%08x)", in);
        fprintf(out, "      damage: outside it %s (%08x)\n",
                outside == 0xFF0000FFu ? "the memory kept the old red: the GPU wrote only the damage"
                : outside == 0x00FF00FFu ? "the new green: the GPU wrote the whole frame" : "something else", outside);
    }
    /* the timing: the draws touch only the square (scissored), as a
       compositor clipped to its damage does */
    glEnable(GL_SCISSOR_TEST);
    glScissor(sq[0], sq[1], sq[2], sq[3]);
    for (pass = 0; pass < 2; pass++) {
        damage(dpy, img, pass ? NULL : sq, pass ? 0 : 1);
        t0 = now();
        for (i = 0; i < frames; i++) {
            glUniform4f(loc, (float) (i & 1), 0.5f, 0, 1);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            glFinish();
        }
        if (pass)
            t_whole = (now() - t0) * 1000 / frames;
        else
            t_damage = (now() - t0) * 1000 / frames;
    }
    /* (20.3.5-32) the frame's fence as the GPU module's number, not waited for */
    {
        PFNEGLCREATESYNCKHRPROC cs = (PFNEGLCREATESYNCKHRPROC) eglGetProcAddress("eglCreateSyncKHR");
        PFNEGLGETSYNCATTRIBKHRPROC ga = (PFNEGLGETSYNCATTRIBKHRPROC) eglGetProcAddress("eglGetSyncAttribKHR");
        PFNEGLCLIENTWAITSYNCKHRPROC cw = (PFNEGLCLIENTWAITSYNCKHRPROC) eglGetProcAddress("eglClientWaitSyncKHR");
        PFNEGLDESTROYSYNCKHRPROC ds = (PFNEGLDESTROYSYNCKHRPROC) eglGetProcAddress("eglDestroySyncKHR");
        EGLSyncKHR y;
        EGLint num = -1, after = -1;
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        y = cs ? cs(dpy, EGL_SYNC_FENCE_KHR, NULL) : EGL_NO_SYNC_KHR;
        CHECK(y != EGL_NO_SYNC_KHR && ga(dpy, y, EGL_SYNC_GPU_FENCE_RISCOS, &num),
              "EGL_SYNC_GPU_FENCE_RISCOS asked (%#x: the GPU module's fence; 0 where it gives none)", (unsigned) num);
        if (y != EGL_NO_SYNC_KHR) {
            cw(dpy, y, 0, EGL_FOREVER_KHR);
            CHECK(ga(dpy, y, EGL_SYNC_GPU_FENCE_RISCOS, &after) && after == 0, "EGL_SYNC_GPU_FENCE_RISCOS once waited for: 0");
            ds(dpy, y);
        }
    }
    glDisable(GL_SCISSOR_TEST);
    fprintf(out, "      damage: a %dx%d frame with only %dx%d drawn, %d frames: %.2f ms a frame with the damage given, "
            "%.2f ms with the whole image\n", w, h, sq[2], sq[3], frames, t_damage, t_whole);
    CHECK(glGetError() == GL_NO_ERROR, "damage: no GL errors");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    glDeleteRenderbuffers(1, &rbo);
    glDeleteProgram(prog);
    destroy_image(dpy, img);
    free(mem);
}

/* (20.3.5-32) a browser's tile update by the GPU: each changed region
   uploaded whole into a new texture, made a framebuffer's colour
   attachment, and glCopyTexSubImage2D'd into the tile texture, which is
   being drawn with meanwhile (a 256x256 tile, 64x48 regions at offsets
   that aren't multiples of the GPU's 16x4 grid, in RGBA and in BGRA).
   Hung the GL thread on the i.MX6 in a browser; here it's done
   `rounds' times, the tile drawn into an image after each, and the last
   region's colour looked for in the memory. */
#ifndef GL_BGRA_EXT
#define GL_BGRA_EXT 0x80E1
#endif
static void copytex_check(int rounds, GLuint prog, const GLfloat *quad)
{
    const int w = 256, h = 256, rb = w * 4, rw = 64, rh = 48;
    unsigned char *mem = pages((size_t) rb * h), *pix = malloc((size_t) w * h * 4), *reg = malloc((size_t) rw * rh * 4);
    EGLImageKHR img;
    GLuint rbo, fbo, tile, rt, rf;
    GLint prev = 0;
    int i, j, ok = 1, bgra, done = 0, x = 0, y = 0;
    unsigned got = 0, want = 0;
    double t0;
    if (!mem || !pix || !reg)
        return;
    img = image(mem, w, h, rb, FOURCC_AB24);
    if (img == EGL_NO_IMAGE_KHR) {
        CHECK(0, "copytex: an image to draw into");
        return;
    }
    fbo = framebuffer(img, &rbo);
    memset(pix, 0x40, (size_t) w * h * 4);
    glGenTextures(1, &tile);
    glBindTexture(GL_TEXTURE_2D, tile);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pix);
    glUseProgram(prog);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
    glEnableVertexAttribArray(0);
    t0 = now();
    for (i = 0; i < rounds; i++) {
        unsigned char c = (unsigned char) (0x50 + (i * 37) % 160);
        bgra = i & 1;
        x = (i * 13) % (w - rw);
        y = (i * 7) % (h - rh);
        for (j = 0; j < rw * rh * 4; j++)
            reg[j] = c;
        /* 1: the region, uploaded whole into a new texture */
        glGenTextures(1, &rt);
        glBindTexture(GL_TEXTURE_2D, rt);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, bgra ? GL_BGRA_EXT : GL_RGBA, rw, rh, 0, bgra ? GL_BGRA_EXT : GL_RGBA,
                     GL_UNSIGNED_BYTE, reg);
        /* 2: a framebuffer on it */
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev);
        glGenFramebuffers(1, &rf);
        glBindFramebuffer(GL_FRAMEBUFFER, rf);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rt, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            ok = 0;
        /* 3: copied into the tile */
        glBindTexture(GL_TEXTURE_2D, tile);
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, x, y, 0, 0, rw, rh);
        /* 4: put back, let go */
        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint) prev);
        glDeleteFramebuffers(1, &rf);
        glDeleteTextures(1, &rt);
        /* the tile drawn, as the compositor does, into the image */
        glViewport(0, 0, w, h);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        if (i % 10 == 9 || i == rounds - 1)
            glFinish();
        want = (unsigned) c << 24 | c << 16 | c << 8 | c;
        done = i + 1;
    }
    got = at(mem, rb, x + rw / 2, y + rh / 2);
    fprintf(out, "      copytex: %d regions copied into the tile by the GPU in %.2f s\n", done, now() - t0);
    CHECK(ok, "copytex: the region's framebuffer complete every time");
    if (drawn)
        CHECK(got == want && at(mem, rb, 1, 1) != want,
              "copytex: the last region in the tile, drawn into memory (%08x, wanted %08x)", got, want);
    CHECK(glGetError() == GL_NO_ERROR, "copytex: no GL errors");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    glDeleteRenderbuffers(1, &rbo);
    glDeleteTextures(1, &tile);
    destroy_image(dpy, img);
    free(mem);
    free(pix);
    free(reg);
}

/* (20.3.5-32) EGL_RISCOS_image_memory_yuv: a video decoder's I420 picture
   (planes in one block of memory) as an image, sampled through
   GL_TEXTURE_EXTERNAL_OES, drawn into an image over memory and checked
   against the colours wanted; the picture changed in the memory and the
   image bound again (each bind makes the GPU convert the picture again);
   BT.709; full range refused where the GPU can't; and the time for 720p
   pictures, bound and drawn. Not listed (no 2D core, or its setting
   off): said, and nothing tried. */
#define FOURCC_I420 0x32315559u

/* an I420 picture of w x h at mem (Y rows w apart, then U, then V, rows
   w / 2 apart): the left half (y, u, v) a, the right half b */
static void i420_fill(unsigned char *mem, int w, int h, const unsigned char *a, const unsigned char *b)
{
    unsigned char *u = mem + (size_t) w * h, *v = u + (size_t) (w / 2) * (h / 2);
    int x, y;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            mem[(size_t) y * w + x] = x < w / 2 ? a[0] : b[0];
    for (y = 0; y < h / 2; y++)
        for (x = 0; x < w / 2; x++) {
            u[(size_t) y * (w / 2) + x] = x < w / 4 ? a[1] : b[1];
            v[(size_t) y * (w / 2) + x] = x < w / 4 ? a[2] : b[2];
        }
}

static EGLImageKHR i420_image(void *mem, int w, int h, EGLint space, EGLint range)
{
    EGLint at[] = { EGL_WIDTH, w, EGL_HEIGHT, h, EGL_LINUX_DRM_FOURCC_EXT, (EGLint) FOURCC_I420,
                    EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0, EGL_DMA_BUF_PLANE0_PITCH_EXT, w,
                    EGL_DMA_BUF_PLANE1_OFFSET_EXT, w * h, EGL_DMA_BUF_PLANE1_PITCH_EXT, w / 2,
                    EGL_DMA_BUF_PLANE2_OFFSET_EXT, w * h + (w / 2) * (h / 2), EGL_DMA_BUF_PLANE2_PITCH_EXT, w / 2,
                    EGL_YUV_COLOR_SPACE_HINT_EXT, space, EGL_SAMPLE_RANGE_HINT_EXT, range, EGL_NONE };
    return create_image(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, (EGLClientBuffer) mem, at);
}

static GLuint external_program(void)
{
    static const char *vs = "attribute vec2 p; varying vec2 t;\n"
                            "void main() { t = p * 0.5 + 0.5; gl_Position = vec4(p, 0.0, 1.0); }\n";
    static const char *fs = "#extension GL_OES_EGL_image_external : require\n"
                            "precision mediump float; varying vec2 t; uniform samplerExternalOES s;\n"
                            "void main() { gl_FragColor = texture2D(s, t); }\n";
    GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER), p = glCreateProgram();
    GLint ok = 0;
    glShaderSource(v, 1, &vs, NULL);
    glCompileShader(v);
    glShaderSource(f, 1, &fs, NULL);
    glCompileShader(f);
    glGetShaderiv(f, GL_COMPILE_STATUS, &ok);
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "p");
    glLinkProgram(p);
    return ok ? p : 0;
}

/* within d of R, G, B (bytes R, G, B, A in memory: at()'s b0 b1 b2) */
static int near_rgb(unsigned px, int r, int g, int b, int d)
{
    int pr = (int) (px >> 24), pg = (int) (px >> 16 & 255), pb = (int) (px >> 8 & 255);
    return abs(pr - r) <= d && abs(pg - g) <= d && abs(pb - b) <= d;
}

/* the picture drawn through the image into the target image's memory */
static void yuv_draw(GLuint prog, GLuint tex, EGLImageKHR img, int w, int h, const GLfloat *quad)
{
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, tex);
    image_texture(GL_TEXTURE_EXTERNAL_OES, (GLeglImageOES) img);   /* (a new picture: converted again) */
    glUseProgram(prog);
    glUniform1i(glGetUniformLocation(prog, "s"), 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
    glEnableVertexAttribArray(0);
    glViewport(0, 0, w, h);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glFinish();
}

static void yuv_check(const GLfloat *quad, int frames)
{
    /* BT.601 video range: red (81, 90, 240), green (145, 54, 34); BT.709: red (63, 102, 240) */
    static const unsigned char red601[] = { 81, 90, 240 }, green601[] = { 145, 54, 34 };
    static const unsigned char red709[] = { 63, 102, 240 }, blue709[] = { 32, 240, 118 };
    const int w = 256, h = 64, rb = w * 4, W = 1280, H = 720;
    const char *ext = eglQueryString(dpy, EGL_EXTENSIONS);
    unsigned char *pic, *pic2, *big, *mem;
    EGLImageKHR img, img2, tgt, full;
    GLuint prog, tex, fbo, rbo;
    unsigned l, r;
    double t0;
    int i;
    if (!ext || !strstr(ext, "EGL_RISCOS_image_memory_yuv")) {
        fprintf(out, "      yuv: EGL_RISCOS_image_memory_yuv not listed (no 2D core, or EtnaRender's 2D "
                "setting is off: *EtnaRender 2d on): not tried\n");
        return;
    }
    CHECK(1, "yuv: EGL_RISCOS_image_memory_yuv listed");
    pic = pages((size_t) w * h * 3 / 2);
    pic2 = pages((size_t) w * h * 3 / 2);
    big = pages((size_t) W * H * 3 / 2);
    mem = pages((size_t) rb * h);
    prog = external_program();
    CHECK(prog != 0, "yuv: a samplerExternalOES shader");
    if (!pic || !pic2 || !big || !mem || !prog)
        return;
    i420_fill(pic, w, h, red601, green601);
    img = i420_image(pic, w, h, EGL_ITU_REC601_EXT, EGL_YUV_NARROW_RANGE_EXT);
    CHECK(img != EGL_NO_IMAGE_KHR, "yuv: an I420 image, %dx%d, BT.601 (error %x)", w, h, eglGetError());
    tgt = image(mem, w, h, rb, FOURCC_AB24);
    if (img == EGL_NO_IMAGE_KHR || tgt == EGL_NO_IMAGE_KHR)
        return;
    fbo = framebuffer(tgt, &rbo);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, tex);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    yuv_draw(prog, tex, img, w, h, quad);
    l = at(mem, rb, w / 4, h / 2);
    r = at(mem, rb, 3 * w / 4, h / 2);
    if (drawn)
        CHECK(near_rgb(l, 255, 0, 0, 6) && near_rgb(r, 0, 255, 0, 6),
              "yuv: drawn: left red, right green (%08x %08x)", l, r);
    /* a new picture in the same memory, the image bound again */
    i420_fill(pic, w, h, green601, red601);
    yuv_draw(prog, tex, img, w, h, quad);
    l = at(mem, rb, w / 4, h / 2);
    r = at(mem, rb, 3 * w / 4, h / 2);
    if (drawn)
        CHECK(near_rgb(l, 0, 255, 0, 6) && near_rgb(r, 255, 0, 0, 6),
              "yuv: a new picture in the memory, bound again: the new one drawn (%08x %08x)", l, r);
    /* BT.709 */
    i420_fill(pic2, w, h, red709, blue709);
    img2 = i420_image(pic2, w, h, EGL_ITU_REC709_EXT, EGL_YUV_NARROW_RANGE_EXT);
    CHECK(img2 != EGL_NO_IMAGE_KHR, "yuv: a BT.709 image");
    if (img2 != EGL_NO_IMAGE_KHR) {
        yuv_draw(prog, tex, img2, w, h, quad);
        l = at(mem, rb, w / 4, h / 2);
        r = at(mem, rb, 3 * w / 4, h / 2);
        if (drawn)
            CHECK(near_rgb(l, 255, 0, 0, 6) && near_rgb(r, 0, 0, 255, 6),
                  "yuv: BT.709 drawn: left red, right blue (%08x %08x)", l, r);
        destroy_image(dpy, img2);
    }
    full = i420_image(big, w, h, EGL_ITU_REC601_EXT, EGL_YUV_FULL_RANGE_EXT);
    CHECK(full == EGL_NO_IMAGE_KHR ? eglGetError() == EGL_BAD_MATCH : 1,
          "yuv: full range: %s", full == EGL_NO_IMAGE_KHR ? "refused, EGL_BAD_MATCH (the i.MX6's 2D core can't)"
                                                          : "taken");
    if (full != EGL_NO_IMAGE_KHR)
        destroy_image(dpy, full);
    CHECK(glGetError() == GL_NO_ERROR, "yuv: no GL errors");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    glDeleteRenderbuffers(1, &rbo);
    destroy_image(dpy, tgt);
    destroy_image(dpy, img);
    /* 720p pictures, as a player shows them: bound (converted) and drawn
       into a 1280x720 image, finished */
    {
        unsigned char *m720 = pages((size_t) W * 4 * H);
        EGLImageKHR big_img, t720;
        i420_fill(big, W, H, red601, green601);
        big_img = i420_image(big, W, H, EGL_ITU_REC601_EXT, EGL_YUV_NARROW_RANGE_EXT);
        t720 = m720 ? image(m720, W, H, W * 4, FOURCC_AB24) : EGL_NO_IMAGE_KHR;
        CHECK(big_img != EGL_NO_IMAGE_KHR && t720 != EGL_NO_IMAGE_KHR, "yuv: a 1280x720 image, and one to draw into");
        if (big_img != EGL_NO_IMAGE_KHR && t720 != EGL_NO_IMAGE_KHR) {
            fbo = framebuffer(t720, &rbo);
            yuv_draw(prog, tex, big_img, W, H, quad);  /* (the first: Mesa's tiled copy made) */
            t0 = now();
            for (i = 0; i < frames; i++)
                yuv_draw(prog, tex, big_img, W, H, quad);
            t0 = now() - t0;
            fprintf(out, "      yuv: 1280x720, %d pictures bound and drawn: %.1f ms a picture (%.1f a second)\n",
                    frames, t0 * 1000 / frames, t0 > 0 ? frames / t0 : 0);
            l = at(m720, W * 4, W / 4, H / 2);
            r = at(m720, W * 4, 3 * W / 4, H / 2);
            if (drawn)
                CHECK(near_rgb(l, 255, 0, 0, 6) && near_rgb(r, 0, 255, 0, 6),
                      "yuv: 1280x720 drawn: left red, right green (%08x %08x)", l, r);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glDeleteFramebuffers(1, &fbo);
            glDeleteRenderbuffers(1, &rbo);
        }
        if (t720 != EGL_NO_IMAGE_KHR)
            destroy_image(dpy, t720);
        if (big_img != EGL_NO_IMAGE_KHR)
            destroy_image(dpy, big_img);
        free(m720);
    }
    glDeleteTextures(1, &tex);
    glDeleteProgram(prog);
    free(pic);
    free(pic2);
    free(big);
    free(mem);
}

int main(int argc, char **argv)
{
    static const EGLint cfg_attrs[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE };
    static const EGLint es2[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    static const GLfloat quad[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    PFNEGLGETPLATFORMDISPLAYEXTPROC get_platform_display;
    PFNEGLCREATESYNCKHRPROC create_sync;
    PFNEGLCLIENTWAITSYNCKHRPROC client_wait;
    PFNEGLDESTROYSYNCKHRPROC destroy_sync;
    EGLConfig cfg;
    EGLContext ctx;
    EGLint n = 0;
    EGLImageKHR a, b, bad;
    EGLSyncKHR fence;
    GLuint rba, rbb, fba, fbb, tex, prog;
    unsigned char *mema, *memb, *big, *copy;
    unsigned char px[4];
    const char *ext;
    int i, frames = 100, w = 256, h = 64, rb = 1024;
    double t0, t_into, t_read;

    out = stdout;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) {
            FILE *f = fopen(argv[++i], "w");
            if (f)
                out = f;
        } else if (!strcmp(argv[i], "-n") && i + 1 < argc) {
            frames = atoi(argv[++i]);
        }
    }
    if (getenv("V3DM$Fake"))
        drawn = 0;
    fprintf(out, "gpuimage: the GPU drawing into the program's memory (EGL_RISCOS_image_memory)\n");

    get_platform_display = (PFNEGLGETPLATFORMDISPLAYEXTPROC) eglGetProcAddress("eglGetPlatformDisplayEXT");
    dpy = get_platform_display ? get_platform_display(EGL_PLATFORM_SURFACELESS_MESA, NULL, NULL)
                               : eglGetDisplay(EGL_DEFAULT_DISPLAY);
    CHECK(dpy != EGL_NO_DISPLAY && eglInitialize(dpy, NULL, NULL), "a display");
    ext = eglQueryString(dpy, EGL_EXTENSIONS);
    fprintf(out, "      EGL_VERSION: %s\n", eglQueryString(dpy, EGL_VERSION));
    if (!ext || !strstr(ext, "EGL_RISCOS_image_memory")) {
        fprintf(out, "      EGL_RISCOS_image_memory isn't listed: the GPU library doesn't draw here "
                "(software, RISC OS on Linux, or LIBGL_ALWAYS_SOFTWARE / RISC3D$Disable)\n");
        fprintf(out, "%d checks, %d failures: %s\n", checks, failures, failures ? "FAILED" : "ALL PASS (not here)");
        return failures != 0;
    }
    CHECK(1, "EGL_RISCOS_image_memory listed");
    create_image = (PFNEGLCREATEIMAGEKHRPROC) eglGetProcAddress("eglCreateImageKHR");
    destroy_image = (PFNEGLDESTROYIMAGEKHRPROC) eglGetProcAddress("eglDestroyImageKHR");
    image_storage = (PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC)
        eglGetProcAddress("glEGLImageTargetRenderbufferStorageOES");
    image_texture = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC) eglGetProcAddress("glEGLImageTargetTexture2DOES");
    create_sync = (PFNEGLCREATESYNCKHRPROC) eglGetProcAddress("eglCreateSyncKHR");
    client_wait = (PFNEGLCLIENTWAITSYNCKHRPROC) eglGetProcAddress("eglClientWaitSyncKHR");
    destroy_sync = (PFNEGLDESTROYSYNCKHRPROC) eglGetProcAddress("eglDestroySyncKHR");
    CHECK(create_image && destroy_image && image_storage && image_texture, "the functions");
    if (!create_image || !destroy_image || !image_storage || !image_texture)
        return 1;

    eglBindAPI(EGL_OPENGL_ES_API);
    CHECK(eglChooseConfig(dpy, cfg_attrs, &cfg, 1, &n) && n == 1, "a GLES 2 config");
    ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, es2);
    CHECK(ctx != EGL_NO_CONTEXT && eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx),
          "a GLES 2 context, current with no surface");
    fprintf(out, "      renderer: %s\n", (const char *) glGetString(GL_RENDERER));

    mema = pages((size_t) rb * h);
    memb = pages((size_t) rb * h);
    if (!mema || !memb)
        return 1;
    bad = image(mema + 16, w, h, rb, FOURCC_AR24);
    CHECK(bad == EGL_NO_IMAGE_KHR && eglGetError() == EGL_BAD_PARAMETER, "memory not 4 KB aligned: EGL_BAD_PARAMETER");
    bad = image(mema, w, h, 1000, FOURCC_AR24);
    CHECK(bad == EGL_NO_IMAGE_KHR && eglGetError() == EGL_BAD_PARAMETER, "rows not a multiple of 16: EGL_BAD_PARAMETER");
    bad = image(mema, w, h, rb, 0x36314752);     /* RG16 */
    CHECK(bad == EGL_NO_IMAGE_KHR && eglGetError() == EGL_BAD_PARAMETER, "another format: EGL_BAD_PARAMETER");

    a = image(mema, w, h, rb, FOURCC_AR24);
    CHECK(a != EGL_NO_IMAGE_KHR, "image A over %dx%d, rows %d bytes, B,G,R,A (error %x)", w, h, rb, eglGetError());
    bad = image(mema, w, h, rb, FOURCC_AR24);
    CHECK(bad == EGL_NO_IMAGE_KHR && eglGetError() == EGL_BAD_ACCESS, "the same memory again: EGL_BAD_ACCESS");
    b = image(memb, w, h, rb, FOURCC_AB24);
    CHECK(b != EGL_NO_IMAGE_KHR, "image B, R,G,B,A");
    if (a == EGL_NO_IMAGE_KHR || b == EGL_NO_IMAGE_KHR)
        return 1;

    fba = framebuffer(a, &rba);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && glGetError() == GL_NO_ERROR,
          "A: a framebuffer on it");
    glViewport(0, 0, w, h);
    glClearColor(1, 0, 0, 1);                   /* red */
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, w, 16);                     /* GL's bottom 16 rows green */
    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glFinish();
    if (drawn) {
        CHECK(at(mema, rb, 5, 0) == 0x00FF00FFu, "A's memory, row 0: green as B,G,R,A (%08x)", at(mema, rb, 5, 0));
        CHECK(at(mema, rb, 5, h - 1) == 0x0000FFFFu, "A's memory, last row: red (%08x)", at(mema, rb, 5, h - 1));
        CHECK(at(mema, rb, w - 1, 15) == 0x00FF00FFu && at(mema, rb, w - 1, 16) == 0x0000FFFFu,
              "A: rows 0-15 green, from 16 red (GL's y = memory row)");
        CHECK(mema[(size_t) rb * h - 1] == 0xFF && (rb * h) % 4096 == 0, "A: the last byte drawn");
        glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        CHECK(px[0] == 0 && px[1] == 255 && px[2] == 0, "glReadPixels agrees (y 0 green)");
    }

    /* B: A as a texture, drawn over all of B */
    fbb = framebuffer(b, &rbb);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "B: a framebuffer on it");
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    image_texture(GL_TEXTURE_2D, (GLeglImageOES) a);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    CHECK(glGetError() == GL_NO_ERROR, "A as a texture");
    prog = program();
    glUseProgram(prog);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
    glEnableVertexAttribArray(0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    fence = create_sync ? create_sync(dpy, EGL_SYNC_FENCE_KHR, NULL) : EGL_NO_SYNC_KHR;
    CHECK(fence != EGL_NO_SYNC_KHR && client_wait(dpy, fence, 0, EGL_FOREVER_KHR) == EGL_CONDITION_SATISFIED_KHR,
          "a fence, waited for");
    if (fence != EGL_NO_SYNC_KHR)
        destroy_sync(dpy, fence);
    if (drawn) {
        CHECK(at(memb, rb, 5, 0) == 0x00FF00FFu, "B's memory, row 0: A's green as R,G,B,A (%08x)", at(memb, rb, 5, 0));
        CHECK(at(memb, rb, 5, h - 1) == 0xFF0000FFu, "B's memory, last row: A's red as R,G,B,A (%08x)",
              at(memb, rb, 5, h - 1));
    }
    CHECK(glGetError() == GL_NO_ERROR, "no GL errors");

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fba);
    glDeleteFramebuffers(1, &fbb);
    glDeleteRenderbuffers(1, &rba);
    glDeleteRenderbuffers(1, &rbb);
    glDeleteTextures(1, &tex);
    CHECK(destroy_image(dpy, a) && destroy_image(dpy, b), "the images destroyed");
    CHECK(!destroy_image(dpy, a) && eglGetError() == EGL_BAD_PARAMETER, "destroyed again: EGL_BAD_PARAMETER");

    /* 1024x768: drawn into memory, against drawn and read back */
    w = 1024;
    h = 768;
    rb = w * 4;
    big = pages((size_t) rb * h);
    copy = pages((size_t) rb * h);
    a = big ? image(big, w, h, rb, FOURCC_AR24) : EGL_NO_IMAGE_KHR;
    CHECK(a != EGL_NO_IMAGE_KHR, "a %dx%d image", w, h);
    if (a != EGL_NO_IMAGE_KHR && copy && frames > 0) {
        fba = framebuffer(a, &rba);
        glViewport(0, 0, w, h);
        glUseProgram(0);
        t0 = now();
        for (i = 0; i < frames; i++) {
            glClearColor((float) (i & 1), 0.5f, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            glFinish();
        }
        t_into = (now() - t0) * 1000 / frames;
        t0 = now();
        for (i = 0; i < frames; i++) {
            glClearColor((float) (i & 1), 0.5f, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, copy);
        }
        t_read = (now() - t0) * 1000 / frames;
        fprintf(out, "      %dx%d, %d frames: %.2f ms a frame drawn into memory, %.2f ms drawn and read back\n",
                w, h, frames, t_into, t_read);
        if (drawn)
            CHECK(at(big, rb, 100, 100) == ((frames - 1) & 1 ? 0x0080FFFFu : 0x008000FFu) ||
                  at(big, rb, 100, 100) == ((frames - 1) & 1 ? 0x007FFFFFu : 0x007F00FFu),
                  "the last frame in memory (%08x)", at(big, rb, 100, 100));
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteFramebuffers(1, &fba);
        glDeleteRenderbuffers(1, &rba);
        destroy_image(dpy, a);
    }

    /* (20.3.5-32) a browser's compositor: 1536x921 (a height that isn't a
       multiple of 4), the image's height the real one and padded, and a
       height that is */
    compositor(1536, 921, 921, 924, 20, quad);
    compositor(1536, 921, 928, 928, 20, quad);
    compositor(1024, 768, 768, 768, 20, quad);
    /* (20.3.5-32) a texture re-specified at a smaller size */
    respecify(GL_LUMINANCE, "luminance texture", prog, quad);
    respecify(GL_RGBA, "RGBA texture", prog, quad);
    /* (20.3.5-32) a browser's tile updates by glCopyTexSubImage2D */
    copytex_check(getenv("GPUImage$CopyRounds") ? atoi(getenv("GPUImage$CopyRounds")) : 200, prog, quad);
    /* (20.3.5-32) eglImageDamageRISCOS */
    damage_check(frames < 30 ? frames : 30, NULL, quad);
    /* (20.3.5-32) EGL_RISCOS_image_memory_yuv */
    yuv_check(quad, frames < 30 ? frames : 30);

    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, ctx);
    eglTerminate(dpy);
    if (drawn == 0)
        fprintf(out, "      (V3DM$Fake: nothing drawn, the pictures aren't checked)\n");
    fprintf(out, "%d checks, %d failures: %s\n", checks, failures, failures ? "FAILED" : "ALL PASS");
    return failures != 0;
}
