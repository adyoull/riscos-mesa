/*
 * yuvpresent.c - a video decoder's YUV picture shown in a desktop window
 * straight by the GPU (eglPresentImageRISCOS, riscos-mesa 20.3.5-32),
 * against the same picture drawn with GL through the image as a texture
 * (EGL_RISCOS_image_memory_yuv) and swapped.
 *
 *   yuvpresent [-o file] [-n pictures]
 *
 * Needs the desktop, the GPU library, and a GPU that presents YUV (on the
 * i.MX6: RISC3D 0.18 with EtnaRender 0.28, and its 2D core's setting on).
 * Where EGL_RISCOS_image_memory_yuv isn't listed, says so and stops.
 *
 * Opens a 1280x720 window (in screen pixels) and a 640x360 one, each with
 * a window surface, and a 1280x720 I420 picture (left half red, right half
 * green, BT.601 video range) in page-aligned memory. Checks: the call
 * found; presented into each window (the small one scaled); the screen's
 * pixels there red on the left and green on the right; a new picture in
 * the same memory presented (green then red); refused for a non-YUV
 * image. Times: the picture presented, and drawn with GL (bound, a quad,
 * eglSwapBuffers), at swap interval 0, each with presents waited for at
 * once and late (EGL_PRESENT_LATE_RISCOS), with and without 8 ms of other
 * work a picture; presented at swap interval 1.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <kernel.h>
#include <swis.h>
#define EGL_EGLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <EGL/eglext_riscos.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#include "hrtime.h"

#define TASK 0x4B534154
#define FOURCC_I420 0x32315559
#define W 1280
#define H 720

static FILE *out;
static int checks, failures;
static EGLDisplay dpy;
static int task_handle;
static int xeig = 1, yeig = 1, scr_h;

#define CHECK(c, ...) do { checks++; if (c) fprintf(out, "ok    "); \
    else { failures++; fprintf(out, "FAIL  "); } fprintf(out, __VA_ARGS__); fputc('\n', out); fflush(out); } while (0)

static int mode_var(int v)
{
    _kernel_swi_regs r;
    r.r[0] = -1;
    r.r[1] = v;
    _kernel_swi(OS_ReadModeVariable, &r, &r);
    return r.r[2];
}

static void poll_some(int n)
{
    int block[64];
    _kernel_swi_regs r;
    while (n-- > 0) {
        r.r[0] = 0;
        r.r[1] = (int) block;
        if (_kernel_swi(Wimp_Poll, &r, &r) != NULL)
            return;
        switch (r.r[0]) {
        case 1:
            if (!eglRedrawWindowRISCOS(dpy, block)) {
                r.r[1] = (int) block;
                _kernel_swi(Wimp_RedrawWindow, &r, &r);
                while (r.r[0]) { r.r[1] = (int) block; _kernel_swi(Wimp_GetRectangle, &r, &r); }
            }
            break;
        case 2:
            r.r[1] = (int) block;
            _kernel_swi(Wimp_OpenWindow, &r, &r);
            break;
        default:
            break;
        }
    }
}

/* a window of w x h screen pixels at (x, y) screen pixels from the top left */
static int open_window(int x, int y, int w, int h)
{
    int wb[23], block[8];
    _kernel_swi_regs r;
    memset(wb, 0, sizeof wb);
    wb[0] = x << xeig;
    wb[3] = (scr_h - y) << yeig;
    wb[1] = wb[3] - (h << yeig);
    wb[2] = wb[0] + (w << xeig);
    wb[4] = 0; wb[5] = 0; wb[6] = -1;
    wb[7] = (int) 0x87000002u;          /* moveable, back, title */
    wb[8] = 7 | (2 << 8) | (7 << 16) | (4 << 24);
    wb[9] = 3 | (1 << 8) | (12 << 16);
    wb[10] = 0; wb[11] = -(h << yeig); wb[12] = w << xeig; wb[13] = 0;
    wb[14] = 0x07000019;                /* title: text, centred */
    wb[16] = 1;                         /* the Wimp's sprite area (0 isn't one) */
    memcpy(&wb[18], "yuvpresent", 11);  /* (the title's 12 bytes at 72; the number of icons at 84: 0) */
    wb[21] = 0;
    r.r[1] = (int) wb;
    if (_kernel_swi(Wimp_CreateWindow, &r, &r) != NULL)
        return 0;
    block[0] = r.r[0];
    memcpy(&block[1], wb, 7 * sizeof(int));
    r.r[1] = (int) block;
    _kernel_swi(Wimp_OpenWindow, &r, &r);
    return block[0];
}

/* the screen pixel at (x, y) pixels from the window's visible area's top
   left, as R, G, B */
static void screen_rgb(int handle, int x, int y, int *rr, int *gg, int *bb)
{
    int st[9], vdu_in[] = { 149, 6, -1 }, vdu_out[2];
    _kernel_swi_regs r;
    unsigned p;
    int px, py, rgb = (mode_var(0) & 0x4000) != 0;
    st[0] = handle;
    r.r[1] = (int) st;
    _kernel_swi(Wimp_GetWindowState, &r, &r);
    r.r[0] = (int) vdu_in;
    r.r[1] = (int) vdu_out;
    _kernel_swi(OS_ReadVduVariables, &r, &r);
    px = (st[1] >> xeig) + x;
    py = scr_h - (st[4] >> yeig) + y;
    p = ((const unsigned *) (vdu_out[0] + py * vdu_out[1]))[px];
    *rr = rgb ? (p >> 16) & 255 : p & 255;
    *gg = (p >> 8) & 255;
    *bb = rgb ? p & 255 : (p >> 16) & 255;
}

static int near(int a, int b) { return a - b <= 8 && b - a <= 8; }

static void check_halves(int handle, int w, int h, int left_red, const char *what)
{
    int r1, g1, b1, r2, g2, b2;
    screen_rgb(handle, w / 4, h / 2, &r1, &g1, &b1);
    screen_rgb(handle, 3 * w / 4, h / 2, &r2, &g2, &b2);
    if (left_red)
        CHECK(near(r1, 255) && near(g1, 0) && near(b1, 0) && near(r2, 0) && near(g2, 255) && near(b2, 0),
              "%s: left red, right green on the screen (%d,%d,%d  %d,%d,%d)", what, r1, g1, b1, r2, g2, b2);
    else
        CHECK(near(r1, 0) && near(g1, 255) && near(b1, 0) && near(r2, 255) && near(g2, 0) && near(b2, 0),
              "%s: left green, right red on the screen (%d,%d,%d  %d,%d,%d)", what, r1, g1, b1, r2, g2, b2);
}

static void i420_fill(unsigned char *mem, const unsigned char *a, const unsigned char *b)
{
    unsigned char *u = mem + W * H, *v = u + (W / 2) * (H / 2);
    int x, y;
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++)
            mem[y * W + x] = x < W / 2 ? a[0] : b[0];
    for (y = 0; y < H / 2; y++)
        for (x = 0; x < W / 2; x++) {
            u[y * (W / 2) + x] = x < W / 4 ? a[1] : b[1];
            v[y * (W / 2) + x] = x < W / 4 ? a[2] : b[2];
        }
}

static GLuint external_program(void)
{
    static const char *vs = "attribute vec2 p; varying vec2 t;\n"
                            "void main() { t = vec2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5); gl_Position = vec4(p, 0.0, 1.0); }\n";
    static const char *fs = "#extension GL_OES_EGL_image_external : require\n"
                            "precision mediump float; varying vec2 t; uniform samplerExternalOES s;\n"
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

int main(int argc, char **argv)
{
    static const int messages[] = { 0 };
    static const EGLint cfg_attrs[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                                        EGL_NONE };
    static const EGLint es2[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    static const GLfloat quad[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    static const unsigned char red[] = { 81, 90, 240 }, green[] = { 145, 54, 34 };
    PFNEGLPRESENTIMAGERISCOSPROC present_image;
    PFNEGLCREATEIMAGEKHRPROC create_image;
    PFNEGLDESTROYIMAGEKHRPROC destroy_image;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_texture;
    _kernel_swi_regs r;
    EGLConfig cfg;
    EGLContext ctx;
    EGLSurface ws, ws2;
    EGLImageKHR img, rgb_img;
    unsigned char *pic, *rgbmem;
    const char *ext;
    int n = 60, i, win, win2, ok;
    double t0;
    GLuint prog, tex;

    out = stdout;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) {
            out = fopen(argv[++i], "w");
            if (!out) out = stdout;
        } else if (!strcmp(argv[i], "-n") && i + 1 < argc) {
            n = atoi(argv[++i]);
        }
    }
    fprintf(out, "yuvpresent: a YUV picture shown by the GPU straight into a window (eglPresentImageRISCOS)\n");
    r.r[0] = 380; r.r[1] = TASK; r.r[2] = (int) "yuvpresent"; r.r[3] = (int) messages;
    if (_kernel_swi(Wimp_Initialise, &r, &r) != NULL) {
        fprintf(out, "      needs the desktop: not tried\n");
        return 0;
    }
    task_handle = r.r[1];
    xeig = mode_var(4);
    yeig = mode_var(5);
    scr_h = mode_var(12) + 1;
    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(dpy, NULL, NULL)) {
        CHECK(0, "a display");
        goto end;
    }
    eglBindAPI(EGL_OPENGL_ES_API);
    ext = eglQueryString(dpy, EGL_EXTENSIONS);
    if (!ext || !strstr(ext, "EGL_RISCOS_image_memory_yuv")) {
        fprintf(out, "      EGL_RISCOS_image_memory_yuv not listed (no 2D core, or its setting is off): not tried\n");
        goto end;
    }
    present_image = (PFNEGLPRESENTIMAGERISCOSPROC) eglGetProcAddress("eglPresentImageRISCOS");
    create_image = (PFNEGLCREATEIMAGEKHRPROC) eglGetProcAddress("eglCreateImageKHR");
    destroy_image = (PFNEGLDESTROYIMAGEKHRPROC) eglGetProcAddress("eglDestroyImageKHR");
    image_texture = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC) eglGetProcAddress("glEGLImageTargetTexture2DOES");
    CHECK(present_image && create_image && destroy_image && image_texture, "the functions");
    if (!present_image || !create_image || !destroy_image || !image_texture)
        goto end;
    i = 0;
    if (!eglChooseConfig(dpy, cfg_attrs, &cfg, 1, &i) || i < 1) {
        CHECK(0, "a GLES 2 window config");
        goto end;
    }
    win = open_window(16, 48, W, H);
    ws = eglCreateWindowSurface(dpy, cfg, win, NULL);
    if (ws != EGL_NO_SURFACE)           /* whatever EGL$PresentLate says: the screen is read at once */
        eglSurfaceAttrib(dpy, ws, EGL_PRESENT_LATE_RISCOS, EGL_FALSE);
    ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, es2);
    CHECK(ws != EGL_NO_SURFACE && ctx != EGL_NO_CONTEXT && eglMakeCurrent(dpy, ws, ws, ctx),
          "a 1280x720 window, its surface and a GLES 2 context");
    fprintf(out, "      renderer: %s\n", (const char *) glGetString(GL_RENDERER));
    poll_some(8);

    pic = (unsigned char *) memalign(4096, (W * H * 3 / 2 + 4095) & ~4095);
    rgbmem = (unsigned char *) memalign(4096, 64 * 64 * 4);
    if (!pic || !rgbmem)
        goto end;
    i420_fill(pic, red, green);
    {
        EGLint at[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_LINUX_DRM_FOURCC_EXT, FOURCC_I420,
                        EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0, EGL_DMA_BUF_PLANE0_PITCH_EXT, W,
                        EGL_DMA_BUF_PLANE1_OFFSET_EXT, W * H, EGL_DMA_BUF_PLANE1_PITCH_EXT, W / 2,
                        EGL_DMA_BUF_PLANE2_OFFSET_EXT, W * H + (W / 2) * (H / 2), EGL_DMA_BUF_PLANE2_PITCH_EXT, W / 2,
                        EGL_NONE };
        EGLint rgb[] = { EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE };
        img = create_image(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, (EGLClientBuffer) pic, at);
        rgb_img = create_image(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, (EGLClientBuffer) rgbmem, rgb);
    }
    CHECK(img != EGL_NO_IMAGE_KHR, "a 1280x720 I420 image (error %x)", eglGetError());
    if (img == EGL_NO_IMAGE_KHR)
        goto end;
    if (rgb_img != EGL_NO_IMAGE_KHR)
        CHECK(!present_image(dpy, ws, rgb_img) && eglGetError() == EGL_BAD_PARAMETER,
              "an RGB image: EGL_BAD_PARAMETER");

    ok = present_image(dpy, ws, img);
    CHECK(ok, "presented into the 1280x720 window (error %x)", ok ? 0x3000 : eglGetError());
    if (ok)
        check_halves(win, W, H, 1, "1280x720");
    /* a 640x360 window over it: the picture scaled down */
    win2 = open_window(96, 128, W / 2, H / 2);
    ws2 = win2 ? eglCreateWindowSurface(dpy, cfg, win2, NULL) : EGL_NO_SURFACE;
    if (ws2 != EGL_NO_SURFACE)
        eglSurfaceAttrib(dpy, ws2, EGL_PRESENT_LATE_RISCOS, EGL_FALSE);
    poll_some(4);
    ok = ws2 != EGL_NO_SURFACE && present_image(dpy, ws2, img);
    CHECK(ok, "presented into a 640x360 window, scaled (error %x)", ok ? 0x3000 : eglGetError());
    if (ok)
        check_halves(win2, W / 2, H / 2, 1, "640x360, scaled");
    if (ws2 != EGL_NO_SURFACE)
        eglDestroySurface(dpy, ws2);
    if (win2) {
        int b[1];
        b[0] = win2;
        r.r[1] = (int) b;
        _kernel_swi(Wimp_DeleteWindow, &r, &r);
    }
    poll_some(4);                       /* (the big window redrawn: its picture presented again) */
    i420_fill(pic, green, red);
    ok = present_image(dpy, ws, img);
    if (ok)
        check_halves(win, W, H, 0, "a new picture in the same memory");
    poll_some(4);

    /* times: presented and drawn with GL, presents waited for at once and
       late (EGL_PRESENT_LATE_RISCOS), with no other work and with 8 ms of
       the processor's a picture between them (a decoder's share) */
    prog = external_program();
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, tex);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glUseProgram(prog);
    glUniform1i(glGetUniformLocation(prog, "s"), 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
    glEnableVertexAttribArray(0);
    glViewport(0, 0, W, H);
    i420_fill(pic, red, green);
    {
        int gl, late, work, all = 1;
        for (gl = 0; gl < 2; gl++)
            for (work = 0; work <= 8; work += 8)
                for (late = 0; late < 2; late++) {
                    eglSwapInterval(dpy, 0);
                    eglSurfaceAttrib(dpy, ws, EGL_PRESENT_LATE_RISCOS, late ? EGL_TRUE : EGL_FALSE);
                    t0 = hr_seconds();
                    for (i = 0, ok = 1; i < n && ok; i++) {
                        if (work) {             /* the processor busy, as decoding the next picture */
                            double w0 = hr_seconds();
                            while (hr_seconds() - w0 < work / 1000.0)
                                ;
                        }
                        if (gl) {
                            image_texture(GL_TEXTURE_EXTERNAL_OES, (GLeglImageOES) img);
                            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
                            ok = eglSwapBuffers(dpy, ws);
                        } else {
                            ok = present_image(dpy, ws, img);
                        }
                        poll_some(1);
                    }
                    t0 = hr_seconds() - t0;
                    all &= ok;
                    fprintf(out, "      %s, %s, %d ms of other work a picture: %.1f ms each (%.1f a second)\n",
                            gl ? "drawn with GL and swapped" : "presented",
                            late ? "late (waited for at the next)" : "waited for at once", work,
                            t0 * 1000 / (i ? i : 1), i && t0 > 0 ? i / t0 : 0);
                }
        CHECK(all, "every picture presented or swapped");
        eglSurfaceAttrib(dpy, ws, EGL_PRESENT_LATE_RISCOS, EGL_FALSE);
        eglSwapInterval(dpy, 1);
        t0 = hr_seconds();
        for (i = 0, ok = 1; i < n && ok; i++) {
            ok = present_image(dpy, ws, img);
            poll_some(1);
        }
        t0 = hr_seconds() - t0;
        fprintf(out, "      presented, swap interval 1: %d pictures, %.1f ms each (%.1f a second)\n", i,
                t0 * 1000 / (i ? i : 1), i && t0 > 0 ? i / t0 : 0);
        /* late, then shown: the screen right once the next present waited for it */
        eglSurfaceAttrib(dpy, ws, EGL_PRESENT_LATE_RISCOS, EGL_TRUE);
        present_image(dpy, ws, img);
        present_image(dpy, ws, img);
        check_halves(win, W, H, 1, "presented late");
        eglSurfaceAttrib(dpy, ws, EGL_PRESENT_LATE_RISCOS, EGL_FALSE);
        image_texture(GL_TEXTURE_EXTERNAL_OES, (GLeglImageOES) img);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        eglSwapBuffers(dpy, ws);
        check_halves(win, W, H, 1, "drawn with GL");
    }
    CHECK(glGetError() == GL_NO_ERROR, "no GL errors");

    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    destroy_image(dpy, img);
    if (rgb_img != EGL_NO_IMAGE_KHR)
        destroy_image(dpy, rgb_img);
    eglDestroySurface(dpy, ws);
    eglDestroyContext(dpy, ctx);
end:
    eglTerminate(dpy);
    r.r[0] = task_handle; r.r[1] = TASK;
    _kernel_swi(Wimp_CloseDown, &r, &r);
    fprintf(out, "%d checks, %d failures: %s\n", checks, failures, failures ? "FAILED" : "ALL PASS");
    return failures != 0;
}
