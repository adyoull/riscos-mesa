/*
 * EGL host harness: runs egl/egl_riscos.c against a host-built OSMesa and
 * the fake RISC OS in fake_riscos.c, and checks what reaches the "screen".
 * See README.md for the build line.
 */
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <malloc.h>
#include <pthread.h>
#include <sys/mman.h>

#define EGL_EGLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <EGL/eglext_riscos.h>
#include "r3d_hud.h"
#include <GL/gl.h>
#include <GL/osmesa.h>

#include "fake_riscos.h"

int failures, checks;
void test_gles(EGLDisplay dpy);
void test_dispmanx(EGLDisplay dpy);
void test_overlay(EGLDisplay dpy);

#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define RGB(p) ((p) & 0x00FFFFFFu)
/* 0x00BBGGRR (TBGR) / 0x00RRGGBB (TRGB) values */
#define RED_TBGR   0x0000FFu
#define BLUE_TBGR  0xFF0000u
#define GREEN      0x00FF00u
#define RED_TRGB   0xFF0000u

static EGLDisplay dpy;

static EGLConfig choose(EGLint layout_visual, EGLint depth, EGLint surface_type)
{
    EGLint attrs[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_SURFACE_TYPE, surface_type,
                       EGL_DEPTH_SIZE, depth, EGL_NONE };
    EGLConfig cfgs[16];
    EGLint n = 0, i, v;
    eglChooseConfig(dpy, attrs, cfgs, 16, &n);
    for (i = 0; i < n; i++) {
        eglGetConfigAttrib(dpy, cfgs[i], EGL_NATIVE_VISUAL_ID, &v);
        if (v == layout_visual) return cfgs[i];
    }
    return NULL;
}

static void clear(float r, float g, float b)
{
    glClearColor(r, g, b, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
}

/* Count screen pixels (x, y from top, pixels) in a box equal to v. */
static int box_is(int x0, int y0, int w, int h, unsigned int v)
{
    int x, y;
    for (y = y0; y < y0 + h; y++)
        for (x = x0; x < x0 + w; x++)
            if (RGB(fake_screen_pixel(x, y)) != v) return 0;
    return 1;
}

static void test_basics(void)
{
    EGLint major = 0, minor = 0, n = 0, v;
    EGLConfig cfgs[16];
    const char *ext;

    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    CHECK(dpy != EGL_NO_DISPLAY, "eglGetDisplay");
    CHECK(eglGetDisplay((EGLNativeDisplayType) 5) == EGL_NO_DISPLAY, "only the default display");
    CHECK(!eglGetConfigs(dpy, cfgs, 16, &n) && eglGetError() == EGL_NOT_INITIALIZED, "not initialised");
    CHECK(eglInitialize(dpy, &major, &minor) && major == 1 && minor == 4, "initialise 1.4");
    CHECK(strcmp(eglQueryString(dpy, EGL_CLIENT_APIS), "OpenGL OpenGL_ES") == 0, "client APIs");
    ext = eglQueryString(dpy, EGL_EXTENSIONS);
    CHECK(ext && strstr(ext, "EGL_RISCOS_wimp_window"), "extension string");
    CHECK(eglGetConfigs(dpy, NULL, 0, &n) && n == 12, "12 configs: 8888 in two orders, 5:6:5 (got %d)", n);

    /* The spec's default EGL_RENDERABLE_TYPE is ES: desktop GL configs don't match. */
    CHECK(eglChooseConfig(dpy, NULL, cfgs, 16, &n) && n == 12, "default choose (ES) = all (%d)", n);
    {
        EGLint a[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
        CHECK(eglChooseConfig(dpy, a, cfgs, 16, &n) && n == 12, "GL configs (%d)", n);
        eglGetConfigAttrib(dpy, cfgs[0], EGL_DEPTH_SIZE, &v);
        CHECK(v == 0, "sorted: smallest depth first (%d)", v);
        eglGetConfigAttrib(dpy, cfgs[0], EGL_NATIVE_VISUAL_ID, &v);
        CHECK(v == EGL_RISCOS_VISUAL_TBGR, "screen's colour order first");
    }
    {
        EGLint a[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_DEPTH_SIZE, 17, EGL_STENCIL_SIZE, 1, EGL_NONE };
        CHECK(eglChooseConfig(dpy, a, cfgs, 16, &n) && n == 3, "depth>=17 stencil>=1: one a colour format (%d)", n);
        eglGetConfigAttrib(dpy, cfgs[0], EGL_DEPTH_SIZE, &v);
        CHECK(v == 24, "depth 24");
    }
    {
        EGLint a[] = { EGL_CONFIG_ID, 3, EGL_RENDERABLE_TYPE, EGL_OPENVG_BIT, EGL_NONE };
        CHECK(eglChooseConfig(dpy, a, cfgs, 16, &n) && n == 1, "CONFIG_ID ignores the rest");
        eglGetConfigAttrib(dpy, cfgs[0], EGL_CONFIG_ID, &v);
        CHECK(v == 3, "config id 3");
    }
    {
        EGLint a[] = { EGL_FRONT_BUFFER_AUTO_REFRESH_ANDROID, 1, EGL_NONE };
        CHECK(!eglChooseConfig(dpy, a, cfgs, 16, &n) && eglGetError() == EGL_BAD_ATTRIBUTE, "bad attribute");
    }
    CHECK(eglQueryAPI() == EGL_OPENGL_ES_API, "initial API is OpenGL ES (EGL spec)");
    CHECK(!eglBindAPI(EGL_OPENVG_API) && eglGetError() == EGL_BAD_PARAMETER, "no OpenVG");
    CHECK(eglBindAPI(EGL_OPENGL_API) && eglQueryAPI() == EGL_OPENGL_API, "bind GL");
    CHECK(eglGetProcAddress("glClear") != NULL, "GetProcAddress gl");
    CHECK(eglGetProcAddress("eglRedrawWindowRISCOS") ==
          (__eglMustCastToProperFunctionPointerType) eglRedrawWindowRISCOS, "GetProcAddress RISC OS ext");
    CHECK(eglGetProcAddress("eglNoSuchThing") == NULL, "unknown egl function");
    {
        extern void fake_gpu_clear_tex_image_ext(void);
        CHECK(eglGetProcAddress("glClearTexImageEXT") == (void *) fake_gpu_clear_tex_image_ext,
              "a function only Mesa 26 has: the GPU library's");
        CHECK(eglGetProcAddress("glNoSuchThingEXT") == NULL, "unknown gl function");
    }
}

static void test_pbuffer(void)
{
    EGLConfig cfg = choose(EGL_RISCOS_VISUAL_TBGR, 24, EGL_PBUFFER_BIT);
    EGLint pa[] = { EGL_WIDTH, 64, EGL_HEIGHT, 32, EGL_NONE };
    EGLint ca33[] = { EGL_CONTEXT_MAJOR_VERSION_KHR, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 3,
                      EGL_CONTEXT_OPENGL_PROFILE_MASK_KHR, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT_KHR, EGL_NONE };
    EGLSurface pb;
    EGLContext ctx;
    unsigned char px[4];
    EGLint v;
    const char *ver;

    pb = eglCreatePbufferSurface(dpy, cfg, pa);
    CHECK(pb != EGL_NO_SURFACE, "pbuffer");
    CHECK(eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ca33) == EGL_NO_CONTEXT &&
          eglGetError() == EGL_BAD_MATCH, "GL 3.3 core refused");
    ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    CHECK(ctx != EGL_NO_CONTEXT, "context");
    CHECK(eglMakeCurrent(dpy, pb, pb, ctx), "make current pbuffer");
    ver = (const char *) glGetString(GL_VERSION);
    CHECK(ver && strncmp(ver, "2.1", 3) == 0, "GL 2.1 (%s)", ver ? ver : "null");
    eglQuerySurface(dpy, pb, EGL_WIDTH, &v);
    CHECK(v == 64, "pbuffer width");
    {
        GLint vp[4];
        glGetIntegerv(GL_VIEWPORT, vp);
        CHECK(vp[2] == 64 && vp[3] == 32, "initial viewport = surface");
    }
    clear(1, 0, 0);
    glReadPixels(3, 3, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(px[0] == 255 && px[1] == 0 && px[2] == 0, "pbuffer red (%d %d %d)", px[0], px[1], px[2]);
    CHECK(eglSwapBuffers(dpy, pb), "swap pbuffer = no-op");

    /* destroy while current: deferred until released */
    CHECK(eglDestroySurface(dpy, pb), "destroy current pbuffer");
    CHECK(eglGetCurrentSurface(EGL_DRAW) == pb, "still current");
    CHECK(!eglQuerySurface(dpy, pb, EGL_WIDTH, &v) && eglGetError() == EGL_BAD_SURFACE, "handle dead to the app");
    CHECK(eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT), "release");
    CHECK(eglGetCurrentContext() == EGL_NO_CONTEXT, "released");
    CHECK(eglDestroyContext(dpy, ctx), "destroy context");
}

/* The largest surface: EGL's pbuffer limit must be OSMesa's (Mesa's
   SWRAST_MAX_WIDTH, patches/mesa riscos-size-limit) and what GL reports,
   and a surface exactly that wide must render (full-width spans through
   colour masking and logic ops). */
static void test_size_limit(void)
{
    EGLConfig cfg = choose(EGL_RISCOS_VISUAL_TBGR, 24, EGL_PBUFFER_BIT);
    EGLint max_w = 0, max_h = 0, osm_w = 0, osm_h = 0, w;
    GLint vp[2], tex, rb;
    EGLSurface pb;
    EGLContext ctx;
    unsigned char *row;
    int x, ok;

    eglGetConfigAttrib(dpy, cfg, EGL_MAX_PBUFFER_WIDTH, &max_w);
    eglGetConfigAttrib(dpy, cfg, EGL_MAX_PBUFFER_HEIGHT, &max_h);
    {
        /* EGL_LARGEST_PBUFFER reads back as given, and clamps the size */
        EGLint pa[] = { EGL_WIDTH, max_w + 10, EGL_HEIGHT, 4, EGL_LARGEST_PBUFFER, EGL_TRUE, EGL_NONE };
        EGLint v = -1, vw = 0;
        pb = eglCreatePbufferSurface(dpy, cfg, pa);
        eglQuerySurface(dpy, pb, EGL_LARGEST_PBUFFER, &v);
        eglQuerySurface(dpy, pb, EGL_WIDTH, &vw);
        CHECK(pb != EGL_NO_SURFACE && v == EGL_TRUE && vw == max_w,
              "largest pbuffer: flag reads back, width clamped (%d, %d)", v, vw);
        eglDestroySurface(dpy, pb);
    }
    {
        EGLint pa[] = { EGL_WIDTH, max_w, EGL_HEIGHT, 8, EGL_NONE };
        pb = eglCreatePbufferSurface(dpy, cfg, pa);
    }
    CHECK(pb != EGL_NO_SURFACE, "pbuffer %d wide", max_w);
    ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    CHECK(eglMakeCurrent(dpy, pb, pb, ctx), "make current full-width pbuffer");
    OSMesaGetIntegerv(OSMESA_MAX_WIDTH, &osm_w);
    OSMesaGetIntegerv(OSMESA_MAX_HEIGHT, &osm_h);
    CHECK(max_w == osm_w && max_h == osm_h, "EGL max pbuffer %dx%d = OSMesa max %dx%d",
          max_w, max_h, osm_w, osm_h);
    glGetIntegerv(GL_MAX_VIEWPORT_DIMS, vp);
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &tex);
    glGetIntegerv(0x84E8 /* GL_MAX_RENDERBUFFER_SIZE */, &rb);
    CHECK(vp[0] == max_w && vp[1] == max_h && tex == max_w && rb == max_w,
          "GL limits = %d (viewport %dx%d, texture %d, renderbuffer %d)",
          max_w, vp[0], vp[1], tex, rb);
    {
        EGLint pa[] = { EGL_WIDTH, max_w + 1, EGL_HEIGHT, 8, EGL_NONE };
        CHECK(eglCreatePbufferSurface(dpy, cfg, pa) == EGL_NO_SURFACE &&
              eglGetError() == EGL_BAD_MATCH, "pbuffer wider than %d refused", max_w);
    }

    /* Spans exactly as wide as the surface (triangles never make one: each
       row of a triangle is shorter). Rows 4-7: a full-width glDrawPixels
       of yellow with red masked off, ORed onto blue -> cyan. Rows 1-3: a
       3-pixel-wide horizontal line across the whole surface, in white. */
    glViewport(0, 0, max_w, 8);
    clear(0, 0, 1);
    glMatrixMode(GL_PROJECTION); glLoadIdentity();
    glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    row = malloc(max_w * 4 * 4);
    for (x = 0; x < max_w * 4; x++) {
        row[x * 4] = 255; row[x * 4 + 1] = 255; row[x * 4 + 2] = 0; row[x * 4 + 3] = 255;
    }
    glColorMask(GL_FALSE, GL_TRUE, GL_TRUE, GL_TRUE);
    glEnable(GL_COLOR_LOGIC_OP); glLogicOp(GL_OR);
    glRasterPos2f(-1, 0);                        /* window row 4 */
    glDrawPixels(max_w, 4, GL_RGBA, GL_UNSIGNED_BYTE, row);
    glDisable(GL_COLOR_LOGIC_OP);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glLineWidth(3);
    glColor3f(1, 1, 1);
    glBegin(GL_LINES);
    glVertex2f(-1, -0.5f + 1.0f / 8); glVertex2f(1, -0.5f + 1.0f / 8);   /* row 2 */
    glEnd();
    glLineWidth(1);
    glReadPixels(0, 5, max_w, 1, GL_RGBA, GL_UNSIGNED_BYTE, row);
    for (ok = 1, x = 0; x < max_w; x++)
        if (row[x * 4] != 0 || row[x * 4 + 1] != 255 || row[x * 4 + 2] != 255) ok = 0;
    CHECK(ok, "full-width glDrawPixels: masked red, OR'd green, blue kept (x=0: %d %d %d, last: %d %d %d)",
          row[0], row[1], row[2], row[(max_w - 1) * 4], row[(max_w - 1) * 4 + 1],
          row[(max_w - 1) * 4 + 2]);
    glReadPixels(0, 2, max_w, 1, GL_RGBA, GL_UNSIGNED_BYTE, row);
    for (ok = 1, x = 1; x < max_w - 1; x++)
        if (row[x * 4] != 255 || row[x * 4 + 1] != 255 || row[x * 4 + 2] != 255) ok = 0;
    CHECK(ok, "full-width wide line (x=1: %d %d %d, x=%d: %d %d %d)", row[4], row[5], row[6],
          max_w - 2, row[(max_w - 2) * 4], row[(max_w - 2) * 4 + 1], row[(max_w - 2) * 4 + 2]);
    free(row);
    eglQuerySurface(dpy, pb, EGL_WIDTH, &w);
    CHECK(w == max_w, "surface width %d", w);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, pb);
    eglDestroyContext(dpy, ctx);
}

static int *make_sprite(int w, int h, int trgb)
{
    /* A 32bpp sprite in its own area; header layout as OS_SpriteOp makes. */
    int *area = malloc(16 + 44 + w * h * 4);
    int *spr = area + 4;
    static int sel[] = { 1, 0, 0, 5, -1, 0, 0x4000, -1 };
    area[0] = 16 + 44 + w * h * 4; area[1] = 1; area[2] = 16; area[3] = area[0];
    memset(spr, 0, 44 + w * h * 4);
    spr[0] = 44 + w * h * 4;
    spr[4] = w - 1; spr[5] = h - 1; spr[6] = 0; spr[7] = 31; spr[8] = 44; spr[9] = 44;
    spr[10] = trgb ? (int) (long) sel : (1 | (90 << 1) | (90 << 14) | (6 << 27));
    return spr;
}

static void test_pixmap(void)
{
    int *spr = make_sprite(16, 8, 0), *spr2 = make_sprite(16, 8, 1), *spr8;
    EGLConfig tbgr = choose(EGL_RISCOS_VISUAL_TBGR, 0, EGL_PIXMAP_BIT);
    EGLConfig trgb = choose(EGL_RISCOS_VISUAL_TRGB, 0, EGL_PIXMAP_BIT);
    EGLContext ctx = eglCreateContext(dpy, tbgr, EGL_NO_CONTEXT, NULL);
    EGLContext ctx2 = eglCreateContext(dpy, trgb, EGL_NO_CONTEXT, NULL);
    EGLSurface ps, ps2;
    EGLConfig cfgs[16];
    EGLint n, v;
    unsigned int *pix = (unsigned int *) ((char *) spr + 44);
    unsigned int *pix2 = (unsigned int *) ((char *) spr2 + 44);

    {
        EGLint a[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_SURFACE_TYPE, EGL_PIXMAP_BIT,
                       EGL_MATCH_NATIVE_PIXMAP, (EGLint) (long) spr2, EGL_NONE };
        CHECK(eglChooseConfig(dpy, a, cfgs, 16, &n) && n == 4, "MATCH_NATIVE_PIXMAP (%d)", n);
        eglGetConfigAttrib(dpy, cfgs[0], EGL_NATIVE_VISUAL_ID, &v);
        CHECK(v == EGL_RISCOS_VISUAL_TRGB, "matched TRGB");
    }
    ps = eglCreatePixmapSurface(dpy, tbgr, spr, NULL);
    CHECK(ps != EGL_NO_SURFACE, "pixmap surface");
    CHECK(eglCreatePixmapSurface(dpy, tbgr, spr2, NULL) == EGL_NO_SURFACE &&
          eglGetError() == EGL_BAD_MATCH, "colour order mismatch refused");
    spr8 = make_sprite(16, 8, 0);
    spr8[10] = 28;                              /* an 8bpp numbered mode */
    CHECK(eglCreatePixmapSurface(dpy, tbgr, spr8, NULL) == EGL_NO_SURFACE &&
          eglGetError() == EGL_BAD_NATIVE_PIXMAP, "8bpp sprite refused");

    CHECK(eglMakeCurrent(dpy, ps, ps, ctx), "current pixmap");
    clear(0, 1, 0);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 7, 1, 1);                      /* GL row 7 = top row of the sprite */
    clear(1, 0, 0);
    glDisable(GL_SCISSOR_TEST);
    glFinish();
    CHECK(RGB(pix[0]) == RED_TBGR, "sprite top-left red (%08x)", pix[0]);
    CHECK(RGB(pix[16 * 7]) == GREEN, "sprite bottom-left green");
    eglQuerySurface(dpy, ps, EGL_RENDER_BUFFER, &v);
    CHECK(v == EGL_SINGLE_BUFFER, "pixmap single buffered");
    CHECK(!eglMakeCurrent(dpy, ps, ps, ctx2) && eglGetError() == EGL_BAD_MATCH, "ctx/surface order mismatch");

    /* eglCopyBuffers swaps R and B into a TRGB sprite */
    CHECK(eglCopyBuffers(dpy, ps, spr2), "copy buffers");
    CHECK(RGB(pix2[0]) == RED_TRGB, "copied top-left red in TRGB (%08x)", pix2[0]);

    ps2 = eglCreatePixmapSurface(dpy, trgb, spr2, NULL);
    CHECK(eglMakeCurrent(dpy, ps2, ps2, ctx2), "TRGB pixmap current");
    clear(0, 0, 1);
    glFinish();
    CHECK(RGB(pix2[5]) == 0x0000FF, "TRGB blue = 0x0000FF (%08x)", pix2[5]);

    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, ps);
    eglDestroySurface(dpy, ps2);
    eglDestroyContext(dpy, ctx);
    eglDestroyContext(dpy, ctx2);
}

/* EGL_KHR_image_pixmap + GL_OES_EGL_image: a sprite used in place as a
   texture (for video frames). */
typedef void *GLeglImageOES_t;
typedef void (*TargetTexture_t)(GLenum, GLeglImageOES_t);
typedef void (*TargetRenderbuffer_t)(GLenum, GLeglImageOES_t);

/* The test pattern: red from x, green from y, blue from k; the fourth byte
   (unused by images) is 0, as in sprites without alpha. */
static void fill_pattern(int *spr, int trgb, int k)
{
    unsigned int *pix = (unsigned int *) ((char *) spr + spr[8]);
    int w = spr[4] + 1, h = spr[5] + 1, x, y;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            unsigned int r = (x * 6 + k) & 255, g = (y * 10 + k) & 255, b = (0x80 + k) & 255;
            pix[y * w + x] = trgb ? (r << 16 | g << 8 | b) : (b << 16 | g << 8 | r);
        }
}

/* Draw the bound texture over the whole w x h viewport, sprite row 0 at the
   top, and count pixels that don't match pattern k. Vertex arrays and a
   triangle fan, so it works in OpenGL ES 1.1 contexts too. */
static int draw_and_compare(int w, int h, int k)
{
    static const GLfloat pos[] = { -1, -1, 1, -1, 1, 1, -1, 1 };
    static const GLfloat st[] = { 0, 1, 1, 1, 1, 0, 0, 0 };
    unsigned char *px = malloc(w * h * 4);
    int x, y, bad = 0;
    glMatrixMode(GL_PROJECTION); glLoadIdentity();
    glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, pos);
    glTexCoordPointer(2, GL_FLOAT, 0, st);
    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
    glDisableClientState(GL_VERTEX_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    for (y = 0; y < h; y++)                     /* GL row y = sprite row h-1-y */
        for (x = 0; x < w; x++) {
            const unsigned char *p = px + (y * w + x) * 4;
            int sy = h - 1 - y;
            if (p[0] != ((x * 6 + k) & 255) || p[1] != ((sy * 10 + k) & 255) ||
                p[2] != ((0x80 + k) & 255) || p[3] != 255)
                bad++;
        }
    free(px);
    return bad;
}

static void test_image(void)
{
    const int W = 37, H = 23;                   /* not powers of two */
    int *spr = make_sprite(W, H, 0), *spr_trgb = make_sprite(W, H, 1), *spr8 = make_sprite(4, 4, 0);
    unsigned int *pix = (unsigned int *) ((char *) spr + 44);
    EGLint pa[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
    EGLint preserved[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
    EGLint bad_attr[] = { EGL_WIDTH, 4, EGL_NONE };
    EGLConfig cfg = choose(EGL_RISCOS_VISUAL_TBGR, 0, EGL_PBUFFER_BIT);
    EGLContext ctx;
    EGLSurface pb;
    EGLImageKHR img, img2, img_trgb;
    TargetTexture_t target_texture;
    TargetRenderbuffer_t target_rb;
    GLuint tex, rb;
    GLint v;
    const char *ext;
    int tag;

    eglBindAPI(EGL_OPENGL_API);
    ext = eglQueryString(dpy, EGL_EXTENSIONS);
    CHECK(strstr(ext, "EGL_KHR_image_base") && strstr(ext, "EGL_KHR_image_pixmap"), "image extensions");
    CHECK(eglGetProcAddress("eglCreateImageKHR") == (void *) eglCreateImageKHR &&
          eglGetProcAddress("eglDestroyImageKHR") == (void *) eglDestroyImageKHR, "image procs");

    fill_pattern(spr, 0, 0);
    fill_pattern(spr_trgb, 1, 0);
    spr8[10] = 28;                              /* an 8bpp numbered mode */

    /* Errors */
    ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    CHECK(eglCreateImageKHR(dpy, ctx, EGL_NATIVE_PIXMAP_KHR, spr, NULL) == EGL_NO_IMAGE_KHR &&
          eglGetError() == EGL_BAD_PARAMETER, "pixmap image with a context refused");
    CHECK(eglCreateImageKHR(dpy, EGL_NO_CONTEXT, 0x30B1 /* GL_TEXTURE_2D_KHR */, spr, NULL) ==
          EGL_NO_IMAGE_KHR && eglGetError() == EGL_BAD_PARAMETER, "other targets refused");
    CHECK(eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_NATIVE_PIXMAP_KHR, spr8, NULL) ==
          EGL_NO_IMAGE_KHR && eglGetError() == EGL_BAD_PARAMETER, "8bpp sprite refused");
    CHECK(eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_NATIVE_PIXMAP_KHR, spr, bad_attr) ==
          EGL_NO_IMAGE_KHR && eglGetError() == EGL_BAD_PARAMETER, "bad attribute refused");
    CHECK(eglCreateImageKHR((EGLDisplay) 0x42, EGL_NO_CONTEXT, EGL_NATIVE_PIXMAP_KHR, spr, NULL) ==
          EGL_NO_IMAGE_KHR && eglGetError() == EGL_BAD_DISPLAY, "bad display");

    img = eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_NATIVE_PIXMAP_KHR, spr, preserved);
    CHECK(img != EGL_NO_IMAGE_KHR && eglGetError() == EGL_SUCCESS, "image from a TBGR sprite");
    CHECK(eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_NATIVE_PIXMAP_KHR, spr, NULL) ==
          EGL_NO_IMAGE_KHR && eglGetError() == EGL_BAD_ACCESS, "second image of one sprite refused");
    img_trgb = eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_NATIVE_PIXMAP_KHR, spr_trgb, NULL);
    CHECK(img_trgb != EGL_NO_IMAGE_KHR, "image from a TRGB sprite");
    CHECK(eglLabelObjectKHR(dpy, EGL_OBJECT_IMAGE_KHR, img, &tag) == EGL_SUCCESS, "image label");
    CHECK(!eglDestroyImageKHR(dpy, (EGLImageKHR) &tag) && eglGetError() == EGL_BAD_PARAMETER,
          "destroying a non-image refused");

    /* A texture using the sprite's pixels */
    pb = eglCreatePbufferSurface(dpy, cfg, pa);
    CHECK(eglMakeCurrent(dpy, pb, pb, ctx), "GL context current");
    CHECK(strstr((const char *) glGetString(GL_EXTENSIONS), "GL_OES_EGL_image") != NULL,
          "GL_OES_EGL_image advertised");
    target_texture = (TargetTexture_t) eglGetProcAddress("glEGLImageTargetTexture2DOES");
    target_rb = (TargetRenderbuffer_t) eglGetProcAddress("glEGLImageTargetRenderbufferStorageOES");
    CHECK(target_texture && target_rb, "GL_OES_EGL_image procs");
    if (!target_texture || !target_rb)
        return;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glEnable(GL_TEXTURE_2D);
    target_texture(GL_TEXTURE_2D, img);
    CHECK(glGetError() == GL_NO_ERROR, "glEGLImageTargetTexture2DOES");
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &v);
    CHECK(v == W, "texture width %d", v);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &v);
    CHECK(v == H, "texture height %d", v);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &v);
    CHECK(v == GL_RGB, "texture is GL_RGB (%x)", v);
    CHECK(draw_and_compare(W, H, 0) == 0, "texture shows the sprite, row 0 at t = 0, opaque");

    /* The next frame: write the sprite, draw, no GL upload in between */
    fill_pattern(spr, 0, 40);
    CHECK(draw_and_compare(W, H, 40) == 0, "changed sprite shows at the next draw");
    /* Writes through GL land in the sprite */
    {
        const unsigned char red[4] = { 255, 0, 0, 255 };
        glTexSubImage2D(GL_TEXTURE_2D, 0, 3, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, red);
        CHECK(RGB(pix[2 * W + 3]) == RED_TBGR, "glTexSubImage2D writes into the sprite (%08x)",
              pix[2 * W + 3]);
        fill_pattern(spr, 0, 40);
    }
    /* Linear filtering (the general texture path) runs on it too */
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    CHECK(draw_and_compare(W, H, 40) == 0, "linear filter at texel centres");
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    /* The other colour order */
    target_texture(GL_TEXTURE_2D, img_trgb);
    CHECK(glGetError() == GL_NO_ERROR && draw_and_compare(W, H, 0) == 0, "TRGB sprite as a texture");

    /* Destroying the image leaves the texture using the sprite */
    target_texture(GL_TEXTURE_2D, img);
    CHECK(eglDestroyImageKHR(dpy, img) && eglGetError() == EGL_SUCCESS, "image destroyed");
    CHECK(draw_and_compare(W, H, 40) == 0, "texture still shows the sprite");
    target_texture(GL_TEXTURE_2D, img);
    CHECK(glGetError() == GL_INVALID_VALUE, "destroyed image refused by GL");

    /* Replacing the texture's storage must not free the sprite's memory */
    {
        static unsigned char texels[4 * 4 * 4];
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
        CHECK(glGetError() == GL_NO_ERROR, "glTexImage2D over an image texture");
        pix[0] = 0x123456;
        CHECK(pix[0] == 0x123456, "sprite memory still ours");
    }
    img2 = eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_NATIVE_PIXMAP_KHR, spr, NULL);
    CHECK(img2 != EGL_NO_IMAGE_KHR, "a new image of the sprite once the old one is gone");

    /* Rendering into an image isn't supported */
    {
        typedef void (*GenRb_t)(GLsizei, GLuint *);
        typedef void (*BindRb_t)(GLenum, GLuint);
        GenRb_t gen = (GenRb_t) eglGetProcAddress("glGenRenderbuffersEXT");
        BindRb_t bindrb = (BindRb_t) eglGetProcAddress("glBindRenderbufferEXT");
        gen(1, &rb);
        bindrb(0x8D41 /* GL_RENDERBUFFER */, rb);
        target_rb(0x8D41, img2);
        CHECK(glGetError() == GL_INVALID_OPERATION, "renderbuffer from an image refused");
    }

    glDeleteTextures(1, &tex);

    /* OpenGL ES 1.1 */
    {
        EGLint es1[] = { EGL_CONTEXT_CLIENT_VERSION, 1, EGL_NONE };
        EGLContext ectx;
        eglBindAPI(EGL_OPENGL_ES_API);
        ectx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, es1);
        CHECK(ectx && eglMakeCurrent(dpy, pb, pb, ectx), "ES 1.1 context current");
        CHECK(strstr((const char *) glGetString(GL_EXTENSIONS), "GL_OES_EGL_image") != NULL,
              "GL_OES_EGL_image in ES 1.1");
        fill_pattern(spr, 0, 7);
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
        glEnable(GL_TEXTURE_2D);
        target_texture(GL_TEXTURE_2D, img2);
        CHECK(glGetError() == GL_NO_ERROR && draw_and_compare(W, H, 7) == 0, "sprite texture in ES 1.1");
        glDeleteTextures(1, &tex);
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroyContext(dpy, ectx);
        eglBindAPI(EGL_OPENGL_API);
    }

    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    CHECK(eglDestroyImageKHR(dpy, img2) && eglDestroyImageKHR(dpy, img_trgb), "images destroyed");
    eglDestroySurface(dpy, pb);
    eglDestroyContext(dpy, ctx);
    free(spr - 4);
    free(spr_trgb - 4);
    free(spr8 - 4);
}

/* RISC3D (egl/parts/risc3d.c), against the fake in fake_riscos.c: which
   contexts go to it, the dispatch switch, swap and glFinish copy-back,
   EGLImage as a copy, and OSMesa contexts unaffected around it. */
extern int fake_r3d_no_es1, fake_r3d_max, fake_r3d_versioned;
extern int fake_r3d_on, fake_r3d_fail, fake_r3d_live, fake_r3d_finishes, fake_r3d_swaps,
    fake_r3d_overlapped, fake_r3d_tex_w, fake_r3d_tex_h;
extern unsigned int fake_r3d_tex_first;
static void test_risc3d(void)
{
    EGLConfig wcfg = choose(EGL_RISCOS_VISUAL_TBGR, 16, EGL_WINDOW_BIT);
    EGLConfig wtrgb = choose(EGL_RISCOS_VISUAL_TRGB, 16, EGL_WINDOW_BIT);
    EGLConfig pcfg = choose(EGL_RISCOS_VISUAL_TBGR, 0, EGL_PIXMAP_BIT);
    EGLint es1[] = { EGL_CONTEXT_CLIENT_VERSION, 1, EGL_NONE };
    EGLint es2[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLint gl30[] = { EGL_CONTEXT_MAJOR_VERSION_KHR, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 0, EGL_NONE };
    EGLContext r, r2, o, e1, e2, gl3;
    EGLSurface ws, ws2, ps;
    int *spr = make_sprite(16, 8, 0);
    unsigned int *pix = (unsigned int *) ((char *) spr + 44);
    const char *s;
    int before = fake_r3d_live;

    eglBindAPI(EGL_OPENGL_API);
    /* Off: everything OSMesa, as before */
    o = eglCreateContext(dpy, wcfg, EGL_NO_CONTEXT, NULL);
    CHECK(o != EGL_NO_CONTEXT && fake_r3d_live == before, "no driver: OSMesa context");

    fake_r3d_on = 1;
    r = eglCreateContext(dpy, wcfg, EGL_NO_CONTEXT, NULL);
    CHECK(r != EGL_NO_CONTEXT && fake_r3d_live == before + 1, "driver: GL context is RISC3D's");
    CHECK(eglCreateContext(dpy, wcfg, r, NULL) == EGL_NO_CONTEXT && eglGetError() == EGL_BAD_MATCH,
          "sharing with a RISC3D context refused (the command stream shares nothing)");
    {
        /* the GPU library (natively) shares: a RISC3D context sharing r's
           objects, never an OSMesa one */
        extern int fake_r3d_share, fake_r3d_shared;
        EGLContext sh;
        int n = fake_r3d_shared;
        fake_r3d_share = 1;
        sh = eglCreateContext(dpy, wcfg, r, NULL);
        CHECK(sh != EGL_NO_CONTEXT && fake_r3d_shared == n + 1 && fake_r3d_live == before + 2,
              "GPU library: sharing with a RISC3D context gives a RISC3D context");
        eglDestroyContext(dpy, sh);
        fake_r3d_fail = 1;
        CHECK(eglCreateContext(dpy, wcfg, r, NULL) == EGL_NO_CONTEXT && eglGetError() == EGL_BAD_MATCH &&
              fake_r3d_live == before + 1, "GPU library can't make one: refused, not an OSMesa context sharing nothing");
        fake_r3d_fail = 0;
        fake_r3d_share = 0;
    }
    r2 = eglCreateContext(dpy, wcfg, o, NULL);
    CHECK(r2 != EGL_NO_CONTEXT && fake_r3d_live == before + 1, "sharing with OSMesa: OSMesa");
    {
        /* GL 3.x and GLES 3.x (RISC3D 0.5): RISC3D's if it gives them,
           refused otherwise (OSMesa has GL 2.1 and GLES 2.0) */
        EGLint gl32core[] = { EGL_CONTEXT_MAJOR_VERSION_KHR, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 2,
                              EGL_CONTEXT_OPENGL_PROFILE_MASK_KHR, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT_KHR, EGL_NONE };
        EGLint es30[] = { EGL_CONTEXT_MAJOR_VERSION_KHR, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 0, EGL_NONE };
        EGLint es32[] = { EGL_CONTEXT_MAJOR_VERSION_KHR, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 2, EGL_NONE };
        EGLint v = 0, rt = 0;
        int ver = fake_r3d_versioned;
        gl3 = eglCreateContext(dpy, wcfg, EGL_NO_CONTEXT, gl30);
        CHECK(gl3 != EGL_NO_CONTEXT && fake_r3d_live == before + 2 && fake_r3d_versioned == ver + 1,
              "GL 3.0 asked for: RISC3D's");
        eglDestroyContext(dpy, gl3);
        CHECK(eglCreateContext(dpy, wcfg, EGL_NO_CONTEXT, gl32core) == EGL_NO_CONTEXT &&
              eglGetError() == EGL_BAD_MATCH && fake_r3d_live == before + 1, "GL 3.2 core: refused (RISC3D stops at 3.1)");
        eglBindAPI(EGL_OPENGL_ES_API);
        gl3 = eglCreateContext(dpy, wcfg, EGL_NO_CONTEXT, es30);
        CHECK(gl3 != EGL_NO_CONTEXT && fake_r3d_live == before + 2 &&
              eglQueryContext(dpy, gl3, EGL_CONTEXT_CLIENT_VERSION, &v) && v == 3, "GLES 3.0: RISC3D's (version %d)", v);
        eglDestroyContext(dpy, gl3);
        CHECK(eglCreateContext(dpy, wcfg, EGL_NO_CONTEXT, es32) == EGL_NO_CONTEXT && eglGetError() == EGL_BAD_MATCH,
              "GLES 3.2: refused");
        CHECK(eglGetConfigAttrib(dpy, wcfg, EGL_RENDERABLE_TYPE, &rt) && (rt & EGL_OPENGL_ES3_BIT_KHR),
              "configs offer GLES 3 (%x)", rt);
        fake_r3d_max = 21;          /* a renderer with only GL 2.1 / GLES 2.0 */
        CHECK(eglCreateContext(dpy, wcfg, EGL_NO_CONTEXT, es30) == EGL_NO_CONTEXT && eglGetError() == EGL_BAD_MATCH &&
              fake_r3d_live == before + 1, "GLES 3.0, renderer without it: refused, not OSMesa's ES 2");
        fake_r3d_max = 31;
        eglBindAPI(EGL_OPENGL_API);
        fake_r3d_on = 0;
        CHECK(eglGetConfigAttrib(dpy, wcfg, EGL_RENDERABLE_TYPE, &rt) && !(rt & EGL_OPENGL_ES3_BIT_KHR),
              "no RISC3D: no GLES 3 in configs (%x)", rt);
        gl3 = eglCreateContext(dpy, wcfg, EGL_NO_CONTEXT, gl30);
        CHECK(gl3 == EGL_NO_CONTEXT && fake_r3d_live == before + 1, "no RISC3D: GL 3.0 refused as before");
        fake_r3d_on = 1;
    }
    setenv("RISC3D$Disable", "1", 1);
    e1 = eglCreateContext(dpy, wcfg, EGL_NO_CONTEXT, NULL);
    CHECK(e1 != EGL_NO_CONTEXT && fake_r3d_live == before + 1, "RISC3D$Disable: OSMesa");
    unsetenv("RISC3D$Disable");
    eglDestroyContext(dpy, e1);
    fake_r3d_fail = 1;
    e1 = eglCreateContext(dpy, wcfg, EGL_NO_CONTEXT, NULL);
    CHECK(e1 != EGL_NO_CONTEXT && fake_r3d_live == before + 1, "RISC3D can't make one: OSMesa");
    fake_r3d_fail = 0;
    eglDestroyContext(dpy, e1);
    eglBindAPI(EGL_OPENGL_ES_API);
    fake_r3d_no_es1 = 1;
    e1 = eglCreateContext(dpy, wcfg, EGL_NO_CONTEXT, es1);
    CHECK(e1 != EGL_NO_CONTEXT && fake_r3d_live == before + 1, "GLES 1, rol-3d before 0.4: OSMesa");
    eglDestroyContext(dpy, e1);
    fake_r3d_no_es1 = 0;
    e1 = eglCreateContext(dpy, wcfg, EGL_NO_CONTEXT, es1);
    CHECK(e1 != EGL_NO_CONTEXT && fake_r3d_live == before + 2, "GLES 1: RISC3D (0.4)");
    eglDestroyContext(dpy, e1);
    e2 = eglCreateContext(dpy, wcfg, EGL_NO_CONTEXT, es2);
    CHECK(e2 != EGL_NO_CONTEXT && fake_r3d_live == before + 2, "GLES 2: RISC3D");
    eglBindAPI(EGL_OPENGL_API);

    /* the one choice (riscos_mesa_pick_renderer), and LIBGL_ALWAYS_SOFTWARE */
    CHECK(riscos_mesa_pick_renderer(EGL_OPENGL_API, 0, 0) == RISCOS_MESA_RISC3D &&
          riscos_mesa_pick_renderer(EGL_OPENGL_API, 2, 1) == RISCOS_MESA_RISC3D &&
          riscos_mesa_pick_renderer(EGL_OPENGL_API, 3, 1) == RISCOS_MESA_RISC3D &&
          riscos_mesa_pick_renderer(EGL_OPENGL_API, 3, 2) == RISCOS_MESA_SOFTWARE &&
          riscos_mesa_pick_renderer(EGL_OPENGL_ES_API, 1, 1) == RISCOS_MESA_RISC3D &&
          riscos_mesa_pick_renderer(EGL_OPENGL_ES_API, 2, 0) == RISCOS_MESA_RISC3D &&
          riscos_mesa_pick_renderer(EGL_OPENGL_ES_API, 3, 1) == RISCOS_MESA_RISC3D &&
          riscos_mesa_pick_renderer(EGL_OPENGL_ES_API, 3, 2) == RISCOS_MESA_SOFTWARE,
          "pick_renderer: GL up to 3.1 and GLES 1.1 to 3.1 to RISC3D, GL 3.2 and GLES 3.2 not");
    setenv("LIBGL_ALWAYS_SOFTWARE", "1", 1);
    e1 = eglCreateContext(dpy, wcfg, EGL_NO_CONTEXT, NULL);
    CHECK(e1 != EGL_NO_CONTEXT && fake_r3d_live == before + 2 &&
          riscos_mesa_pick_renderer(EGL_OPENGL_API, 0, 0) == RISCOS_MESA_SOFTWARE &&
          !strstr(eglQueryString(dpy, EGL_VERSION), "RISC3D"), "LIBGL_ALWAYS_SOFTWARE 1: OSMesa");
    eglDestroyContext(dpy, e1);
    setenv("LIBGL_ALWAYS_SOFTWARE", "False", 1);
    CHECK(riscos_mesa_pick_renderer(EGL_OPENGL_API, 0, 0) == RISCOS_MESA_RISC3D, "LIBGL_ALWAYS_SOFTWARE False: RISC3D");
    unsetenv("LIBGL_ALWAYS_SOFTWARE");
    setenv("RISC3D$Disable", "1", 1);
    CHECK(riscos_mesa_pick_renderer(EGL_OPENGL_ES_API, 2, 0) == RISCOS_MESA_SOFTWARE, "pick_renderer: RISC3D$Disable");
    unsetenv("RISC3D$Disable");
    /* RISC3D's driver drawing in software (RISC3D_Info bit 1): only GL 3 and
       GLES 3, which OSMesa can't give, go to it; RISC3D$Force: everything */
    {
        extern int fake_r3d_flags;
        EGLContext sc;
        int live = fake_r3d_live;
        fake_r3d_flags = 2;
        CHECK(riscos_mesa_pick_renderer(EGL_OPENGL_API, 0, 0) == RISCOS_MESA_SOFTWARE &&
              riscos_mesa_pick_renderer(EGL_OPENGL_API, 2, 1) == RISCOS_MESA_SOFTWARE &&
              riscos_mesa_pick_renderer(EGL_OPENGL_ES_API, 1, 1) == RISCOS_MESA_SOFTWARE &&
              riscos_mesa_pick_renderer(EGL_OPENGL_ES_API, 2, 0) == RISCOS_MESA_SOFTWARE &&
              riscos_mesa_pick_renderer(EGL_OPENGL_API, 3, 1) == RISCOS_MESA_RISC3D &&
              riscos_mesa_pick_renderer(EGL_OPENGL_ES_API, 3, 0) == RISCOS_MESA_RISC3D,
              "software driver: GL 2.1 and GLES 1/2 in our renderer, GL 3 and GLES 3 still RISC3D");
        sc = eglCreateContext(dpy, wcfg, EGL_NO_CONTEXT, NULL);
        CHECK(sc != EGL_NO_CONTEXT && fake_r3d_live == live, "software driver: a GL context is OSMesa's");
        eglDestroyContext(dpy, sc);
        setenv("RISC3D$Force", "1", 1);
        CHECK(riscos_mesa_pick_renderer(EGL_OPENGL_API, 0, 0) == RISCOS_MESA_RISC3D, "software driver, RISC3D$Force: RISC3D");
        unsetenv("RISC3D$Force");
        fake_r3d_flags = 0;
    }
    /* the rest as before: an OSMesa GLES 1 context beside the RISC3D ones */
    eglBindAPI(EGL_OPENGL_ES_API);
    fake_r3d_no_es1 = 1;
    e1 = eglCreateContext(dpy, wcfg, EGL_NO_CONTEXT, es1);
    fake_r3d_no_es1 = 0;
    eglBindAPI(EGL_OPENGL_API);

    /* A window, drawn by RISC3D: the gl calls reach it through the table */
    fake_open_window(0x3000, 200, 300, 400, 460, 0, 0);       /* 100x80 at (100, 250) */
    ws = eglCreateWindowSurface(dpy, wcfg, 0x3000, NULL);
    CHECK(ws != EGL_NO_SURFACE && eglMakeCurrent(dpy, ws, ws, r), "RISC3D context current");
    s = (const char *) glGetString(GL_RENDERER);
    CHECK(s && !strcmp(s, "fake RISC3D"), "gl calls go to RISC3D (%s)", s ? s : "null");
    s = (const char *) glGetString(GL_EXTENSIONS);
    CHECK(s && !strcmp(s, "GL_ARB_multitexture GL_EXT_bgra GL_OES_EGL_image"),
          "GL_EXTENSIONS: RISC3D's, plus GL_OES_EGL_image (EGL's) (%s)", s ? s : "null");
    clear(0, 0, 1);
    CHECK(eglSwapBuffers(dpy, ws) && fake_r3d_swaps == 1, "swap takes the frame");
    CHECK(box_is(100, 250, 100, 80, BLUE_TBGR), "RISC3D's frame on screen");

    /* Back to OSMesa: its own table again, drawing as before */
    CHECK(eglMakeCurrent(dpy, ws, ws, o), "OSMesa context current on the same window");
    s = (const char *) glGetString(GL_RENDERER);
    CHECK(s && strstr(s, "OffScreen"), "OSMesa's table back (%s)", s ? s : "null");
    clear(1, 0, 0);
    eglSwapBuffers(dpy, ws);
    CHECK(box_is(100, 250, 100, 80, RED_TBGR) && fake_r3d_swaps == 1, "OSMesa's frame, RISC3D untouched");

    /* The other colour order */
    fake_open_window(0x3001, 200, 300, 400, 460, 0, 0);
    ws2 = eglCreateWindowSurface(dpy, wtrgb, 0x3001, NULL);
    r2 = eglCreateContext(dpy, wtrgb, EGL_NO_CONTEXT, NULL);
    CHECK(eglMakeCurrent(dpy, ws2, ws2, r2), "RISC3D on a TRGB window");
    clear(1, 0, 0);
    eglSwapBuffers(dpy, ws2);
    /* the TRGB sprite is converted to this (TBGR) screen on plot: red only
       if EGL swapped RISC3D's &BBGGRR into &RRGGBB (else it shows blue) */
    CHECK(box_is(100, 250, 100, 80, RED_TBGR), "TRGB window: red, colours swapped right");

    /* A pixmap: glFinish brings the sprite up to date */
    ps = eglCreatePixmapSurface(dpy, pcfg, spr, NULL);
    {
        EGLContext rp = eglCreateContext(dpy, pcfg, EGL_NO_CONTEXT, NULL);
        CHECK(eglMakeCurrent(dpy, ps, ps, rp), "RISC3D on a pixmap");
        clear(0, 1, 0);
        fake_r3d_finishes = 0;
        glFinish();
        CHECK(fake_r3d_finishes == 1 && (pix[0] & 0xFFFFFF) == 0x00FF00 && (pix[16 * 8 - 1] & 0xFFFFFF) == 0x00FF00,
              "glFinish: the frame in the sprite (%08x)", pix[0]);
        pix[0] = 0;
        CHECK(eglWaitClient() && (pix[0] & 0xFFFFFF) == 0x00FF00, "eglWaitClient too");

        /* EGLImage on a RISC3D context: a copy, at the call */
        {
            typedef void (*Target_t)(GLenum, void *);
            Target_t target = (Target_t) eglGetProcAddress("glEGLImageTargetTexture2DOES");
            int *ispr = make_sprite(5, 3, 0);
            EGLImageKHR img;
            ((unsigned int *) ((char *) ispr + 44))[0] = 0x00123456;
            img = eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_NATIVE_PIXMAP_KHR, ispr, NULL);
            CHECK(img != EGL_NO_IMAGE_KHR && target, "image and its target function");
            if (target)
                target(GL_TEXTURE_2D, img);
            CHECK(fake_r3d_tex_w == 5 && fake_r3d_tex_h == 3 && (fake_r3d_tex_first & 0xFFFFFF) == 0x123456,
                  "EGLImage copied into a RISC3D texture (%dx%d %08x)", fake_r3d_tex_w, fake_r3d_tex_h, fake_r3d_tex_first);
            eglDestroyImageKHR(dpy, img);
            free(ispr - 4);           /* make_sprite: the area is 4 words before */
        }

        /* EGL_RISCOS_image_memory: the GPU library's images over the
           program's memory (fake_r3d_image: as on a native Pi 4) */
        {
            extern int fake_r3d_image, fake_r3d_images, fake_r3d_image_rb, fake_r3d_image_target;
            extern unsigned fake_r3d_image_fourcc;
            extern void *fake_r3d_image_last;
            typedef void (*Target_t)(GLenum, void *);
            Target_t storage = (Target_t) eglGetProcAddress("glEGLImageTargetRenderbufferStorageOES");
            Target_t texture = (Target_t) eglGetProcAddress("glEGLImageTargetTexture2DOES");
            EGLint wh[] = { EGL_WIDTH, 64, EGL_HEIGHT, 16, EGL_NONE };
            EGLint rgba[] = { EGL_WIDTH, 64, EGL_HEIGHT, 16, EGL_ROW_BYTES_RISCOS, 512,
                              EGL_LINUX_DRM_FOURCC_EXT, 0x34324241, EGL_NONE };
            EGLint odd[] = { EGL_WIDTH, 64, EGL_HEIGHT, 16, EGL_ROW_BYTES_RISCOS, 260, EGL_NONE };
            EGLint fmt[] = { EGL_WIDTH, 64, EGL_HEIGHT, 16, EGL_LINUX_DRM_FOURCC_EXT, 0x36314752, EGL_NONE };
            unsigned char *mem = (unsigned char *) aligned_alloc(4096, 16384);
            EGLImageKHR m1, m2;
            int n = fake_r3d_images;

            CHECK(!strstr(eglQueryString(dpy, EGL_EXTENSIONS), "EGL_RISCOS_image_memory") &&
                  eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, mem, wh) == EGL_NO_IMAGE_KHR &&
                  eglGetError() == EGL_BAD_PARAMETER, "image_memory: not listed, nor made, without the GPU library");
            fake_r3d_image = 1;
            CHECK(strstr(eglQueryString(dpy, EGL_EXTENSIONS), "EGL_RISCOS_image_memory") != NULL,
                  "image_memory: listed with the GPU library");
            CHECK(eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, mem + 64, wh) == EGL_NO_IMAGE_KHR &&
                  eglGetError() == EGL_BAD_PARAMETER &&
                  eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, mem, odd) == EGL_NO_IMAGE_KHR &&
                  eglGetError() == EGL_BAD_PARAMETER &&
                  eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, mem, fmt) == EGL_NO_IMAGE_KHR &&
                  eglGetError() == EGL_BAD_PARAMETER &&
                  eglCreateImageKHR(dpy, rp, EGL_MEMORY_RISCOS, mem, wh) == EGL_NO_IMAGE_KHR &&
                  eglGetError() == EGL_BAD_PARAMETER && fake_r3d_images == n,
                  "image_memory: misaligned, odd rows, another format, a context: EGL_BAD_PARAMETER");
            m1 = eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, mem, wh);
            CHECK(m1 != EGL_NO_IMAGE_KHR && fake_r3d_images == n + 1 && fake_r3d_image_rb == 256 &&
                  fake_r3d_image_fourcc == 0x34325241, "image_memory: made (rows 4 x width, ARGB8888 by default)");
            CHECK(eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, mem, wh) == EGL_NO_IMAGE_KHR &&
                  eglGetError() == EGL_BAD_ACCESS, "image_memory: the same memory again: EGL_BAD_ACCESS");
            m2 = eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, mem + 8192, rgba);
            CHECK(m2 != EGL_NO_IMAGE_KHR && fake_r3d_image_rb == 512 && fake_r3d_image_fourcc == 0x34324241,
                  "image_memory: rows and format given");
            fake_r3d_fail = 1;
            CHECK(eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, mem + 4096, wh) == EGL_NO_IMAGE_KHR &&
                  eglGetError() == EGL_BAD_ALLOC, "image_memory: the GPU library refuses: EGL_BAD_ALLOC");
            fake_r3d_fail = 0;
            fake_r3d_image_last = NULL;
            if (storage)
                storage(GL_RENDERBUFFER, m1);
            CHECK(storage && fake_r3d_image_target == 1 && fake_r3d_image_last != NULL && fake_r3d_image_last != m1,
                  "image_memory: glEGLImageTargetRenderbufferStorageOES gets the GPU library's image");
            fake_r3d_image_last = NULL;
            fake_r3d_tex_w = 0;
            texture(GL_TEXTURE_2D, m2);
            CHECK(fake_r3d_image_target == 0 && fake_r3d_image_last != NULL && fake_r3d_tex_w == 0,
                  "image_memory: glEGLImageTargetTexture2DOES too (no copy)");
            {
                extern int fake_r3d_damage_n, fake_r3d_damage_r[4];
                extern void *fake_r3d_damage_image;
                PFNEGLIMAGEDAMAGERISCOSPROC damage =
                    (PFNEGLIMAGEDAMAGERISCOSPROC) eglGetProcAddress("eglImageDamageRISCOS");
                static const EGLint r[] = { 10, 20, 65, 66 }, neg[] = { 0, 0, -1, 4 };
                CHECK(damage && damage(dpy, m1, r, 1) && fake_r3d_damage_n == 1 && fake_r3d_damage_r[0] == 10 &&
                      fake_r3d_damage_r[1] == 20 && fake_r3d_damage_r[2] == 65 && fake_r3d_damage_r[3] == 66 &&
                      fake_r3d_damage_image != NULL && fake_r3d_damage_image != m1,
                      "image_memory: eglImageDamageRISCOS passes the rectangles to the GPU library's image");
                CHECK(damage && damage(dpy, m1, NULL, 0) && fake_r3d_damage_n == 0,
                      "image_memory: eglImageDamageRISCOS with none: the whole image");
                fake_r3d_damage_n = -1;
                CHECK(damage && !damage(dpy, m1, neg, 1) && eglGetError() == EGL_BAD_PARAMETER &&
                      !damage(dpy, m1, NULL, 1) && eglGetError() == EGL_BAD_PARAMETER &&
                      !damage(dpy, (EGLImageKHR) mem, r, 1) && eglGetError() == EGL_BAD_PARAMETER &&
                      fake_r3d_damage_n == -1,
                      "image_memory: eglImageDamageRISCOS refuses a negative size, no rectangles, not an image");
            }
            CHECK(eglDestroyImageKHR(dpy, m1) && fake_r3d_images == n + 1, "image_memory: destroyed");
            CHECK(eglDestroyImageKHR(dpy, m2) && fake_r3d_images == n, "image_memory: both destroyed");
            /* (20.3.5-32) EGL_RISCOS_image_memory_yuv */
            {
                extern unsigned fake_r3d_yuv, fake_r3d_yuv_fourcc, fake_r3d_yuv_flags;
                extern unsigned fake_r3d_yuv_offsets[3], fake_r3d_yuv_pitches[3];
                extern int fake_r3d_yuv_w, fake_r3d_yuv_h;
                EGLint i420[] = { EGL_WIDTH, 64, EGL_HEIGHT, 16, EGL_LINUX_DRM_FOURCC_EXT, 0x32315559,
                                  EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0, EGL_DMA_BUF_PLANE0_PITCH_EXT, 64,
                                  EGL_DMA_BUF_PLANE1_OFFSET_EXT, 1024, EGL_DMA_BUF_PLANE1_PITCH_EXT, 32,
                                  EGL_DMA_BUF_PLANE2_OFFSET_EXT, 1280, EGL_DMA_BUF_PLANE2_PITCH_EXT, 32,
                                  EGL_YUV_COLOR_SPACE_HINT_EXT, EGL_ITU_REC709_EXT,
                                  EGL_SAMPLE_RANGE_HINT_EXT, EGL_YUV_NARROW_RANGE_EXT, EGL_NONE };
                EGLint nv12[] = { EGL_WIDTH, 64, EGL_HEIGHT, 16, EGL_LINUX_DRM_FOURCC_EXT, 0x3231564E,
                                  EGL_DMA_BUF_PLANE0_PITCH_EXT, 64,
                                  EGL_DMA_BUF_PLANE1_OFFSET_EXT, 1024, EGL_DMA_BUF_PLANE1_PITCH_EXT, 64, EGL_NONE };
                EGLint full[] = { EGL_WIDTH, 64, EGL_HEIGHT, 16, EGL_LINUX_DRM_FOURCC_EXT, 0x3231564E,
                                  EGL_DMA_BUF_PLANE0_PITCH_EXT, 64,
                                  EGL_DMA_BUF_PLANE1_OFFSET_EXT, 1024, EGL_DMA_BUF_PLANE1_PITCH_EXT, 64,
                                  EGL_SAMPLE_RANGE_HINT_EXT, EGL_YUV_FULL_RANGE_EXT, EGL_NONE };
                EGLint bt2020[] = { EGL_WIDTH, 64, EGL_HEIGHT, 16, EGL_LINUX_DRM_FOURCC_EXT, 0x3231564E,
                                    EGL_DMA_BUF_PLANE0_PITCH_EXT, 64,
                                    EGL_DMA_BUF_PLANE1_OFFSET_EXT, 1024, EGL_DMA_BUF_PLANE1_PITCH_EXT, 64,
                                    EGL_YUV_COLOR_SPACE_HINT_EXT, EGL_ITU_REC2020_EXT, EGL_NONE };
                EGLint noplane1[] = { EGL_WIDTH, 64, EGL_HEIGHT, 16, EGL_LINUX_DRM_FOURCC_EXT, 0x3231564E,
                                      EGL_DMA_BUF_PLANE0_PITCH_EXT, 64, EGL_NONE };
                EGLint rgbplanes[] = { EGL_WIDTH, 64, EGL_HEIGHT, 16, EGL_DMA_BUF_PLANE1_PITCH_EXT, 64, EGL_NONE };
                EGLImageKHR y1, y2;
                CHECK(!strstr(eglQueryString(dpy, EGL_EXTENSIONS), "EGL_RISCOS_image_memory_yuv") &&
                      eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, mem, nv12) == EGL_NO_IMAGE_KHR &&
                      eglGetError() == EGL_BAD_MATCH && fake_r3d_images == n,
                      "image_memory_yuv: not listed, and EGL_BAD_MATCH, while the GPU can't convert");
                fake_r3d_yuv = 5;       /* (I420 and NV12) */
                CHECK(strstr(eglQueryString(dpy, EGL_EXTENSIONS), "EGL_RISCOS_image_memory_yuv") != NULL,
                      "image_memory_yuv: listed while the GPU can convert");
                y1 = eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, mem, i420);
                CHECK(y1 != EGL_NO_IMAGE_KHR && fake_r3d_images == n + 1 && fake_r3d_yuv_fourcc == 0x32315559 &&
                      fake_r3d_yuv_w == 64 && fake_r3d_yuv_h == 16 && fake_r3d_yuv_flags == 1 &&
                      fake_r3d_yuv_offsets[1] == 1024 && fake_r3d_yuv_offsets[2] == 1280 &&
                      fake_r3d_yuv_pitches[0] == 64 && fake_r3d_yuv_pitches[2] == 32,
                      "image_memory_yuv: an I420 image, BT.709, its planes passed on");
                y2 = eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, mem + 4096, nv12);
                CHECK(y2 != EGL_NO_IMAGE_KHR && fake_r3d_yuv_fourcc == 0x3231564E && fake_r3d_yuv_flags == 0 &&
                      fake_r3d_yuv_offsets[0] == 0 && fake_r3d_yuv_pitches[1] == 64,
                      "image_memory_yuv: an NV12 image, BT.601 by default");
                fake_r3d_image_last = NULL;
                texture(0x8D65, y2);   /* GL_TEXTURE_EXTERNAL_OES */
                CHECK(fake_r3d_image_target == 0 && fake_r3d_image_last != NULL,
                      "image_memory_yuv: glEGLImageTargetTexture2DOES gets the GPU library's image");
                CHECK(eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, mem + 8192, full) == EGL_NO_IMAGE_KHR &&
                      eglGetError() == EGL_BAD_MATCH &&
                      eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, mem + 8192, bt2020) == EGL_NO_IMAGE_KHR &&
                      eglGetError() == EGL_BAD_MATCH,
                      "image_memory_yuv: full range the GPU can't do, and BT.2020: EGL_BAD_MATCH");
                CHECK(eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, mem + 8192, noplane1) == EGL_NO_IMAGE_KHR &&
                      eglGetError() == EGL_BAD_PARAMETER &&
                      eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, mem + 8192, rgbplanes) == EGL_NO_IMAGE_KHR &&
                      eglGetError() == EGL_BAD_PARAMETER &&
                      eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, mem + 64, nv12) == EGL_NO_IMAGE_KHR &&
                      eglGetError() == EGL_BAD_PARAMETER,
                      "image_memory_yuv: a plane's pitch missing, planes for RGB, misaligned: EGL_BAD_PARAMETER");
                {
                    extern int fake_r3d_yuv_presents, fake_r3d_yuv_present_fail, fake_r3d_yuv_sw, fake_r3d_yuv_sh;
                    extern int fake_r3d_present;
                    PFNEGLPRESENTIMAGERISCOSPROC present_image =
                        (PFNEGLPRESENTIMAGERISCOSPROC) eglGetProcAddress("eglPresentImageRISCOS");
                    int before_p = fake_r3d_yuv_presents;
                    EGLBoolean shown;
                    CHECK(present_image != NULL, "image_memory_yuv: eglPresentImageRISCOS from eglGetProcAddress");
                    if (present_image) {
                        CHECK(!present_image(dpy, ps, y2) && eglGetError() == EGL_BAD_MATCH,
                              "image_memory_yuv: eglPresentImageRISCOS on a pbuffer: EGL_BAD_MATCH");
                        CHECK(!present_image(dpy, ws, (EGLImageKHR) mem) && eglGetError() == EGL_BAD_PARAMETER,
                              "image_memory_yuv: eglPresentImageRISCOS of no image: EGL_BAD_PARAMETER");
                        CHECK(!present_image(dpy, ws, y2) && eglGetError() == EGL_BAD_MATCH,
                              "image_memory_yuv: eglPresentImageRISCOS where RISC3D has no present: EGL_BAD_MATCH");
                        fake_r3d_present = 1;   /* (the GPU library's presents, in the program) */
                        shown = present_image(dpy, ws, y2);
                        CHECK(shown && fake_r3d_yuv_presents > before_p && fake_r3d_yuv_sw > 0 && fake_r3d_yuv_sh > 0,
                              "image_memory_yuv: eglPresentImageRISCOS on a window surface: presented by the GPU "
                              "(%d presents, shown at %dx%d, error %x)", fake_r3d_yuv_presents - before_p,
                              fake_r3d_yuv_sw, fake_r3d_yuv_sh, shown ? 0x3000 : eglGetError());
                        {
                            extern int fake_r3d_present_late;
                            EGLint late = -1;
                            CHECK(fake_r3d_present_late == 0 && eglQuerySurface(dpy, ws, EGL_PRESENT_LATE_RISCOS, &late) &&
                                  late == EGL_FALSE, "present late: off by default (the GPU library told %d)",
                                  fake_r3d_present_late);
                            {
                                /* EGL_RISCOS_gl_thread: asked for only while its context is made */
                                extern int fake_r3d_gl_thread, fake_r3d_gl_thread_max;
                                EGLint at[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_CONTEXT_GL_THREAD_RISCOS, EGL_TRUE, EGL_NONE };
                                EGLint got = -1;
                                EGLConfig tc;
                                EGLint tn = 0;
                                static const EGLint ta[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE };
                                EGLContext t2;
                                EGLenum api_was = eglQueryAPI();
                                eglBindAPI(EGL_OPENGL_ES_API);
                                eglChooseConfig(dpy, ta, &tc, 1, &tn);
                                CHECK(tn == 1 && strstr(eglQueryString(dpy, EGL_EXTENSIONS), "EGL_RISCOS_gl_thread ") != NULL,
                                      "gl_thread: listed with the GPU library");
                                fake_r3d_gl_thread_max = 0;
                                t2 = eglCreateContext(dpy, tc, EGL_NO_CONTEXT, at);
                                CHECK(t2 != EGL_NO_CONTEXT && fake_r3d_gl_thread_max == 2 && fake_r3d_gl_thread == 0 &&
                                      eglQueryContext(dpy, t2, EGL_CONTEXT_GL_THREAD_RISCOS, &got) && got == EGL_TRUE,
                                      "gl_thread: EGL_TRUE asks for one with 2 buffers, for that context only (%d, %d, %d)",
                                      fake_r3d_gl_thread_max, fake_r3d_gl_thread, got);
                                eglDestroyContext(dpy, t2);
                                at[3] = 3;
                                t2 = eglCreateContext(dpy, tc, EGL_NO_CONTEXT, at);
                                CHECK(t2 != EGL_NO_CONTEXT && fake_r3d_gl_thread_max == 3, "gl_thread: 3 buffers");
                                eglDestroyContext(dpy, t2);
                                fake_r3d_gl_thread_max = 0;
                                at[3] = EGL_FALSE;
                                t2 = eglCreateContext(dpy, tc, EGL_NO_CONTEXT, at);
                                CHECK(t2 != EGL_NO_CONTEXT && fake_r3d_gl_thread_max == 0, "gl_thread: EGL_FALSE: not asked for");
                                eglDestroyContext(dpy, t2);
                                at[3] = 3;
                                t2 = eglCreateContext(dpy, tc, EGL_NO_CONTEXT, at);
                                eglDestroyContext(dpy, t2);
                                fake_r3d_gl_thread_max = 0;
                                at[2] = EGL_NONE;       /* (the attribute not given, after a context with it) */
                                t2 = eglCreateContext(dpy, tc, EGL_NO_CONTEXT, at);
                                CHECK(t2 != EGL_NO_CONTEXT && fake_r3d_gl_thread_max == 0, "gl_thread: not given: not asked for");
                                eglDestroyContext(dpy, t2);
                                at[2] = EGL_CONTEXT_GL_THREAD_RISCOS;
                                at[3] = 4;
                                CHECK(eglCreateContext(dpy, tc, EGL_NO_CONTEXT, at) == EGL_NO_CONTEXT &&
                                      eglGetError() == EGL_BAD_ATTRIBUTE, "gl_thread: 4: EGL_BAD_ATTRIBUTE");
                                eglBindAPI(api_was);
                            }
                            CHECK(!eglSurfaceAttrib(dpy, ws, EGL_PRESENT_LATE_RISCOS, 7) &&
                                  eglGetError() == EGL_BAD_PARAMETER, "present late: not a boolean: EGL_BAD_PARAMETER");
                            CHECK(eglSurfaceAttrib(dpy, ws, EGL_PRESENT_LATE_RISCOS, EGL_TRUE) &&
                                  eglQuerySurface(dpy, ws, EGL_PRESENT_LATE_RISCOS, &late) && late == EGL_TRUE &&
                                  present_image(dpy, ws, y2) && fake_r3d_present_late == 1,
                                  "present late: EGL_TRUE, and the GPU library told at the present");
                            eglSurfaceAttrib(dpy, ws, EGL_PRESENT_LATE_RISCOS, EGL_FALSE);
                            CHECK(present_image(dpy, ws, y2) && fake_r3d_present_late == 0,
                                  "present late: EGL_FALSE again, and the GPU library told");
                        }
                        fake_r3d_yuv_present_fail = 1;
                        CHECK(!present_image(dpy, ws, y2) && eglGetError() == EGL_BAD_MATCH,
                              "image_memory_yuv: refused by the GPU: EGL_BAD_MATCH (draw it with GL)");
                        fake_r3d_yuv_present_fail = 0;
                        fake_r3d_present = 0;
                    }
                }
                fake_r3d_yuv = 1;       /* (I420 only) */
                CHECK(eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, mem + 8192, nv12) == EGL_NO_IMAGE_KHR &&
                      eglGetError() == EGL_BAD_MATCH, "image_memory_yuv: a format the GPU can't convert: EGL_BAD_MATCH");
                CHECK(eglDestroyImageKHR(dpy, y1) && eglDestroyImageKHR(dpy, y2) && fake_r3d_images == n,
                      "image_memory_yuv: destroyed");
                fake_r3d_yuv = 0;
            }
            fake_r3d_image = 0;
            free(mem);
        }
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroyContext(dpy, rp);
    }

    /* Overlapped swaps (EGL$Overlapped): the frame before comes back */
    setenv("EGL$Overlapped", "1", 1);
    {
        EGLContext ro = eglCreateContext(dpy, wcfg, EGL_NO_CONTEXT, NULL);
        unsetenv("EGL$Overlapped");
        CHECK(eglMakeCurrent(dpy, ws, ws, ro), "overlapped context current");
        clear(0, 0, 1); eglSwapBuffers(dpy, ws);
        clear(1, 0, 0); eglSwapBuffers(dpy, ws);
        CHECK(fake_r3d_overlapped == 2 && box_is(100, 250, 100, 80, BLUE_TBGR),
              "overlapped: the second swap shows the first frame");
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroyContext(dpy, ro);
    }

    /* Released: with no context current, gl calls go nowhere (not still
       to RISC3D) */
    CHECK(eglMakeCurrent(dpy, ws, ws, r), "RISC3D current again");
    CHECK(eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT), "release");
    CHECK(glGetString(GL_RENDERER) == NULL, "no context: gl calls do nothing");
    eglDestroyContext(dpy, r);
    eglDestroyContext(dpy, r2);
    eglDestroyContext(dpy, e2);
    CHECK(fake_r3d_live == before, "RISC3D contexts destroyed (%d left)", fake_r3d_live - before);
    eglDestroyContext(dpy, e1);
    eglDestroyContext(dpy, o);
    eglDestroySurface(dpy, ws);
    eglDestroySurface(dpy, ws2);
    eglDestroySurface(dpy, ps);
    fake_r3d_on = 0;
    free(spr - 4);
}

/* RISC3D's display plane (zero-copy window surfaces), the software
   attribute and EGL_VERSION, against the fake */
extern int fake_r3d_plane, fake_r3d_plane_stop, fake_r3d_places, fake_r3d_plane_frames, fake_r3d_place[4];
#define KEY 0x080008u
static void test_risc3d_plane(void)
{
    EGLConfig cfg = choose(EGL_RISCOS_VISUAL_TBGR, 16, EGL_WINDOW_BIT);
    EGLint sw[] = { EGL_CONTEXT_SOFTWARE_RISCOS, EGL_TRUE, EGL_NONE };
    EGLint bad[] = { EGL_CONTEXT_SOFTWARE_RISCOS, 7, EGL_NONE };
    EGLint off[] = { EGL_OVERLAY_RISCOS, EGL_FALSE, EGL_NONE };
    EGLContext r, o;
    EGLSurface ws, ws2;
    EGLint v;
    int block[64], swaps, places;
    const char *ver;

    eglBindAPI(EGL_OPENGL_API);
    fake_r3d_on = 1;
    ver = eglQueryString(dpy, EGL_VERSION);
    CHECK(ver && strstr(ver, "RISC3D"), "EGL_VERSION says RISC3D draws (%s)", ver ? ver : "null");
    CHECK(strstr(eglQueryString(dpy, EGL_EXTENSIONS), "EGL_RISCOS_renderer") != NULL, "EGL_RISCOS_renderer listed");
    o = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, sw);
    CHECK(o != EGL_NO_CONTEXT && eglQueryContext(dpy, o, EGL_CONTEXT_SOFTWARE_RISCOS, &v) && v == EGL_TRUE,
          "EGL_CONTEXT_SOFTWARE_RISCOS: OSMesa, and it says so");
    CHECK(eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, bad) == EGL_NO_CONTEXT && eglGetError() == EGL_BAD_ATTRIBUTE,
          "EGL_CONTEXT_SOFTWARE_RISCOS other than true/false refused");
    r = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    CHECK(eglQueryContext(dpy, r, EGL_CONTEXT_SOFTWARE_RISCOS, &v) && v == EGL_FALSE, "RISC3D context says so");

    /* No plane from the renderer: read back, as before */
    fake_open_window(0x3100, 200, 300, 400, 460, 0, 0);        /* 100x80 at (100, 250) */
    ws = eglCreateWindowSurface(dpy, cfg, 0x3100, NULL);
    eglMakeCurrent(dpy, ws, ws, r);
    swaps = fake_r3d_swaps; places = fake_r3d_places;
    clear(0, 0, 1);
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_places == places + 1 && fake_r3d_swaps == swaps + 1 && box_is(100, 250, 100, 80, BLUE_TBGR),
          "no plane: asked once, then read back and plotted");
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_places == places + 1, "a refusal isn't asked again in the same place");

    /* The plane */
    fake_r3d_plane = 1;
    fake_open_window(0x3100, 202, 300, 402, 460, 0, 0);        /* moved 1 pixel: asks again */
    swaps = fake_r3d_swaps;
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_plane_frames == 1 && fake_r3d_swaps == swaps, "on the plane: no read back");
    CHECK(fake_r3d_place[0] == 101 && fake_r3d_place[1] == 250 && fake_r3d_place[2] == 100 && fake_r3d_place[3] == 80,
          "placed at the visible area in pixels (%d,%d %dx%d)", fake_r3d_place[0], fake_r3d_place[1],
          fake_r3d_place[2], fake_r3d_place[3]);
    CHECK(box_is(101, 250, 100, 80, KEY), "visible area painted in the key colour");
    places = fake_r3d_places;
    clear(1, 0, 0);
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_plane_frames == 2 && fake_r3d_places == places, "next frame: not placed again");
    CHECK(box_is(101, 250, 100, 80, KEY), "nothing plotted over the key");

    /* A redraw paints the key, not the (stale) sprite */
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    block[0] = 0x3100;
    CHECK(eglRedrawWindowRISCOS(dpy, block) && box_is(101, 250, 100, 80, KEY), "redraw paints the key");

    /* Moved: placed again */
    fake_open_window(0x3100, 240, 300, 440, 460, 0, 0);
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_places == places + 1 && fake_r3d_place[0] == 120, "moved: placed again (x %d)", fake_r3d_place[0]);

    /* The plane stops: read back, the whole window plotted */
    fake_r3d_plane_stop = 1;
    swaps = fake_r3d_swaps;
    clear(0, 1, 0);
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_swaps == swaps + 1 && box_is(120, 250, 100, 80, 0x00FF00u), "plane stopped: read back and plotted");
    CHECK(fake_r3d_place[2] == 0, "and hidden there");

    /* Swap interval 0: unpaced, so read back */
    fake_open_window(0x3100, 200, 300, 400, 460, 0, 0);
    eglSwapBuffers(dpy, ws);                                    /* back on the plane */
    CHECK(box_is(100, 250, 100, 80, KEY), "on the plane again");
    eglSwapInterval(dpy, 0);
    swaps = fake_r3d_swaps;
    clear(0, 0, 1);
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_swaps == swaps + 1 && fake_r3d_place[2] == 0 && box_is(100, 250, 100, 80, BLUE_TBGR),
          "swap interval 0: off the plane, read back");
    eglSwapInterval(dpy, 1);

    /* EGL$Overlay off, and a program that refused overlays */
    setenv("EGL$Overlay", "off", 1);
    swaps = fake_r3d_swaps;
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_swaps == swaps + 1, "EGL$Overlay off: read back");
    unsetenv("EGL$Overlay");
    fake_open_window(0x3101, 200, 300, 400, 460, 0, 0);
    ws2 = eglCreateWindowSurface(dpy, cfg, 0x3101, off);
    eglMakeCurrent(dpy, ws2, ws2, r);
    swaps = fake_r3d_swaps;
    eglSwapBuffers(dpy, ws2);
    CHECK(fake_r3d_swaps == swaps + 1, "EGL_OVERLAY_RISCOS false: read back");

    /* Not in a 16 million colour mode */
    eglMakeCurrent(dpy, ws, ws, r);
    fake_set_screen(640, 480, 0, 4);
    swaps = fake_r3d_swaps;
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_swaps == swaps + 1, "16 bit mode: read back");
    fake_set_screen(640, 480, 0, 5);
    fake_reset_clip();

    /* Destroying the surface hides it on the plane */
    eglSwapBuffers(dpy, ws);
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_place[2] > 0, "on the plane before destroying");
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, ws);
    CHECK(fake_r3d_place[2] == 0, "destroyed: hidden on the plane");

    eglDestroySurface(dpy, ws2);
    eglDestroyContext(dpy, r);
    eglDestroyContext(dpy, o);
    fake_r3d_plane = 0;
    fake_r3d_on = 0;
}

/* a thread running a Wimp redraw loop of its own over one surface */
static void test_review_33(void);
static struct { EGLSurface surf; int handle, plotted; } replot;
static void *replot_thread(void *arg)
{
    static int block[64];               /* (static: the fake SWIs take 32-bit addresses) */
    _kernel_swi_regs rr;
    int more;
    (void) arg;
    replot.plotted = 0;
    block[0] = replot.handle;
    rr.r[1] = (int) (long) block;
    _kernel_swi(0x400C8, &rr, &rr);             /* Wimp_RedrawWindow */
    more = rr.r[0];
    while (more) {
        replot.plotted += eglPlotSurfaceRISCOS(dpy, replot.surf, block) == EGL_TRUE;
        rr.r[1] = (int) (long) block;
        _kernel_swi(0x400CA, &rr, &rr);         /* Wimp_GetRectangle */
        more = rr.r[0];
    }
    return NULL;
}

/* The GPU's present (V3DRender 0.31): a visible-area window surface drawn
   in the GPU's tiles and copied into the Wimp's rectangles by the GPU,
   nothing read back; refusals plotted as before */
static void test_risc3d_present(void)
{
    extern int fake_r3d_present, fake_r3d_present_screen, fake_r3d_present_err, fake_r3d_presents,
        fake_r3d_present_tests, fake_r3d_present_rects, fake_r3d_present_last[6], fake_r3d_tiled;
    EGLConfig cfg = choose(EGL_RISCOS_VISUAL_TBGR, 16, EGL_WINDOW_BIT);
    EGLContext r;
    EGLSurface ws, ws2;
    EGLint dmg[4] = { 10, 10, 20, 20 };
    int block[64], swaps, pres, vs, *l = fake_r3d_present_last;

    eglBindAPI(EGL_OPENGL_API);
    fake_r3d_on = 1;
    fake_r3d_present = 1;
    fake_r3d_present_screen = 0;
    r = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    fake_open_window(0x3100, 200, 300, 400, 460, 0, 0);        /* 100x80 at (100, 250) */
    ws = eglCreateWindowSurface(dpy, cfg, 0x3100, NULL);
    eglMakeCurrent(dpy, ws, ws, r);
    CHECK(fake_r3d_tiled == 1 && fake_r3d_present_tests > 0, "present offered: drawn in the GPU's tiles");

    swaps = fake_r3d_swaps; pres = fake_r3d_presents; vs = fake_vsyncs;
    clear(0, 0, 1);
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_swaps == swaps && fake_r3d_presents == pres + 1, "swap: presented, nothing read back");
    {
        /* one context for two windows (Octave's figures): moving to the
           other reads the presented one's last frame into its sprite, for
           the Wimp's redraws of it; coming back doesn't */
        EGLSurface w3;
        fake_open_window(0x3101, 600, 300, 800, 460, 0, 0);   /* (the slot test_risc3d_plane used) */
        w3 = eglCreateWindowSurface(dpy, cfg, 0x3101, NULL);
        swaps = fake_r3d_swaps;
        eglMakeCurrent(dpy, w3, w3, r);
        CHECK(fake_r3d_swaps == swaps + 1, "one context, another window: the presented one's frame read into its sprite");
        swaps = fake_r3d_swaps;
        eglMakeCurrent(dpy, ws, ws, r);
        CHECK(fake_r3d_swaps == swaps, "back again from a window never swapped: nothing read");
        eglDestroySurface(dpy, w3);
    }
    CHECK(box_is(100, 250, 100, 80, BLUE_TBGR), "the frame on screen");
    CHECK(l[0] == 100 && l[1] == 250 && l[2] == 100 && l[3] == 80 && l[4] == 0 && l[5] == 0,
          "one rectangle: the visible area in pixels from the top left (%d,%d %dx%d from %d,%d)",
          l[0], l[1], l[2], l[3], l[4], l[5]);
    CHECK(fake_vsyncs > vs, "swap interval 1: timed to a vsync");
    {
        extern int fake_r3d_end_frames;
        int ef = fake_r3d_end_frames;
        eglSwapBuffers(dpy, ws);
        CHECK(fake_r3d_end_frames == ef + 1, "a swap ends the GPU's frame (depth/stencil not stored)");
    }
    {
        /* the whole frame shown: the swap may overlap (show the frame before
           while the GPU draws this one); then the swap's end. Damage, buffer
           age or a preserved buffer: never. */
        extern int fake_r3d_overlap_asked, fake_r3d_swap_ends;
        int ov = fake_r3d_overlap_asked, se = fake_r3d_swap_ends;
        EGLint age;
        eglSwapBuffers(dpy, ws);
        CHECK(fake_r3d_overlap_asked == ov + 1 && fake_r3d_swap_ends == se + 1,
              "a whole-frame swap: overlap allowed, and the swap's end told");
        ov = fake_r3d_overlap_asked;
        eglSwapBuffersWithDamageKHR(dpy, ws, dmg, 1);
        CHECK(fake_r3d_overlap_asked == ov, "a swap with damage: no overlap");
        eglQuerySurface(dpy, ws, EGL_BUFFER_AGE_EXT, &age);
        eglSwapBuffers(dpy, ws);
        CHECK(fake_r3d_overlap_asked == ov, "buffer age asked: no overlap");
        eglSurfaceAttrib(dpy, ws, EGL_SWAP_BEHAVIOR, EGL_BUFFER_PRESERVED);
        eglSwapBuffers(dpy, ws);
        CHECK(fake_r3d_overlap_asked == ov, "EGL_BUFFER_PRESERVED: no overlap");
        eglSurfaceAttrib(dpy, ws, EGL_SWAP_BEHAVIOR, EGL_BUFFER_DESTROYED);
        {
            /* a frame drawn after a pause (Octave: a button redraws a
               figure) is shown by its own swap: no overlap; frame after
               frame again: overlap */
            long long keep = fake_time_us;
            fake_time_us = 50000000;
            eglSwapBuffers(dpy, ws);
            fake_time_us += 500000;     /* half a second later */
            ov = fake_r3d_overlap_asked;
            eglSwapBuffers(dpy, ws);
            CHECK(fake_r3d_overlap_asked == ov, "a swap after a pause: no overlap (the new frame shown at once)");
            {
                /* with a GL thread (EGL_RISCOS_gl_thread) a second's pause */
                extern int fake_r3d_gl_thread_max;
                int was = fake_r3d_gl_thread_max;
                fake_r3d_gl_thread_max = 2;
                fake_time_us += 500000;
                eglSwapBuffers(dpy, ws);
                CHECK(fake_r3d_overlap_asked == ov + 1, "with a GL thread half a second later: overlap");
                fake_time_us += 1500000;
                eglSwapBuffers(dpy, ws);
                CHECK(fake_r3d_overlap_asked == ov + 1, "with a GL thread 1.5 s later: no overlap");
                fake_r3d_gl_thread_max = was;
                ov = fake_r3d_overlap_asked;
            }
            fake_time_us += 20000;
            eglSwapBuffers(dpy, ws);
            CHECK(fake_r3d_overlap_asked == ov + 1, "the next swap 20 ms later: overlap allowed again");
            fake_time_us = keep;
        }
    }

    /* damage: only that part, with its offset in the frame */
    pres = fake_r3d_presents;
    eglSwapBuffersWithDamageKHR(dpy, ws, dmg, 1);
    CHECK(fake_r3d_presents == pres + 1 && l[2] <= 100 && l[3] <= 80 && l[2] < 100 &&
          l[4] == l[0] - 100 && l[5] == l[1] - 250 && l[4] <= 10 && l[4] + l[2] >= 30 &&
          l[5] <= 50 && l[5] + l[3] >= 70,
          "damage: part of the frame, at its own offset (%d,%d %dx%d from %d,%d)", l[0], l[1], l[2], l[3], l[4], l[5]);

    /* a redraw copies again, with nothing read back */
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    swaps = fake_r3d_swaps; pres = fake_r3d_presents;
    block[0] = 0x3100;
    CHECK(eglRedrawWindowRISCOS(dpy, block) && fake_r3d_presents == pres + 1 && fake_r3d_swaps == swaps &&
          box_is(100, 250, 100, 80, BLUE_TBGR), "redraw: presented again");

    {
        /* (20.3.5-30) the program's redraw loop in another thread (OpenJDK:
           the Wimp thread replots, the event thread draws and swaps): the
           present needs the context, so the sprite is plotted there, and
           from then on each swap also reads the frame back into it (before,
           the presented surface's sprite was empty: WorldWind black) */
        pthread_t pt;
        pthread_attr_t pa;
        int ov;
        extern int fake_r3d_overlap_asked;
        size_t ss = 1 << 20;
        /* (a stack the fake SWIs' 32-bit addresses can reach) */
        void *st = mmap((void *) 0x63000000, ss, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        CHECK(st != MAP_FAILED, "replot thread stack");
        long long keep = fake_time_us;
        EGLSurface ws3;
        pthread_attr_init(&pa);
        pthread_attr_setstack(&pa, st, ss);
        fake_open_window(0x3102, 200, 300, 400, 460, 0, 0);   /* (over ws's place) */
        ws3 = eglCreateWindowSurface(dpy, cfg, 0x3102, NULL);
        eglMakeCurrent(dpy, ws3, ws3, r);
        clear(0, 0, 1);
        eglSwapBuffers(dpy, ws3);
        replot.surf = ws3;
        replot.handle = 0x3102;
        pthread_create(&pt, &pa, replot_thread, NULL);
        pthread_join(pt, NULL);
        CHECK(replot.plotted > 0, "another thread's redraw loop: plotted");
        swaps = fake_r3d_swaps; pres = fake_r3d_presents; ov = fake_r3d_overlap_asked;
        fake_time_us += 20000;
        clear(0, 0, 1);
        eglSwapBuffers(dpy, ws3);
        CHECK(fake_r3d_presents == pres + 1 && fake_r3d_swaps == swaps + 1 && fake_r3d_overlap_asked == ov,
              "then each swap: presented, read back into the sprite too, not overlapped");
        memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
        pres = fake_r3d_presents;
        pthread_create(&pt, &pa, replot_thread, NULL);
        pthread_join(pt, NULL);
        CHECK(replot.plotted > 0 && fake_r3d_presents == pres && box_is(100, 250, 100, 80, BLUE_TBGR),
              "another thread's redraw then shows the frame (plotted from the sprite)");
        munmap(st, ss);
        eglMakeCurrent(dpy, ws, ws, r);
        eglDestroySurface(dpy, ws3);
        {
            static int del[1] = { 0x3102 };
            _kernel_swi_regs dr;
            dr.r[1] = (int) (long) del;
            _kernel_swi(0x400C3, &dr, &dr);     /* Wimp_DeleteWindow */
        }
        fake_time_us = keep;
    }

    /* EBUSY: plotted this time, presented next time */
    fake_r3d_present_err = -EBUSY;
    swaps = fake_r3d_swaps; pres = fake_r3d_presents;
    clear(1, 0, 0);
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_swaps == swaps + 1 && box_is(100, 250, 100, 80, 0xFFu) && fake_r3d_tiled == 1,
          "busy: read back and plotted, still in tiles");
    clear(0, 1, 0);
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_presents == pres + 1 && box_is(100, 250, 100, 80, 0x00FF00u), "then presented again");

    /* EINVAL: plotted, and drawn into the sprite from the next frame */
    fake_r3d_present_err = -EINVAL;
    swaps = fake_r3d_swaps; pres = fake_r3d_presents;
    clear(0, 0, 1);
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_swaps == swaps + 1 && box_is(100, 250, 100, 80, BLUE_TBGR) && fake_r3d_tiled == 0,
          "refused: read back and plotted, then out of tiles");
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_presents == pres && fake_r3d_swaps == swaps + 2, "and not presented again on this screen");
    /* another screen mode: asked again */
    fake_set_screen(800, 600, 0, 5);
    eglSwapBuffers(dpy, ws);
    pres = fake_r3d_presents;
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_tiled == 1 && fake_r3d_presents == pres + 1, "a new screen mode: presented again");
    fake_set_screen(640, 480, 0, 5);
    fake_reset_clip();
    eglSwapBuffers(dpy, ws);

    /* swap interval 0: no vsync wait */
    eglSwapInterval(dpy, 0);
    vs = fake_vsyncs;
    eglSwapBuffers(dpy, ws);
    CHECK(fake_vsyncs == vs, "swap interval 0: no vsync wait");
    eglSwapInterval(dpy, 1);

    /* not current in any thread: a redraw still has the frame (20.3.5-33) */
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    pres = fake_r3d_presents;
    block[0] = 0x3100;
    CHECK(eglRedrawWindowRISCOS(dpy, block) && fake_r3d_presents == pres + 1, "context not current: the redraw is presented");

    /* a screen the module won't take, and no present at all */
    fake_r3d_present_screen = -EINVAL;
    fake_open_window(0x3101, 200, 300, 400, 460, 0, 0);
    ws2 = eglCreateWindowSurface(dpy, cfg, 0x3101, NULL);
    eglMakeCurrent(dpy, ws2, ws2, r);
    swaps = fake_r3d_swaps;
    eglSwapBuffers(dpy, ws2);
    CHECK(fake_r3d_tiled == 0 && fake_r3d_swaps == swaps + 1, "screen refused: read back as before");
    fake_r3d_present_screen = 0;
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    fake_r3d_present = 0;
    eglMakeCurrent(dpy, ws2, ws2, r);
    swaps = fake_r3d_swaps;
    eglSwapBuffers(dpy, ws2);
    CHECK(fake_r3d_tiled == 0 && fake_r3d_swaps == swaps + 1, "no present (ENOTTY): read back as before");

    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, ws);
    eglDestroySurface(dpy, ws2);
    eglDestroyContext(dpy, r);
    fake_r3d_on = 0;
}

/* A work area surface alone in its window is presented too (20.3.5-27:
   ReelEGL's picture with icons below it); with another EGL surface in the
   window it goes back to being plotted */
static void test_risc3d_present_work_area(void)
{
    extern int fake_r3d_present, fake_r3d_present_screen, fake_r3d_presents, fake_r3d_present_last[6],
        fake_r3d_tiled, fake_r3d_scaled_ok, fake_r3d_shown_w, fake_r3d_shown_h, fake_r3d_scaled_presents;
    EGLConfig cfg = choose(EGL_RISCOS_VISUAL_TBGR, 16, EGL_WINDOW_BIT);
    EGLint wa[] = { EGL_WORK_AREA_X_RISCOS, 20, EGL_WORK_AREA_Y_RISCOS, -10,
                    EGL_WORK_AREA_WIDTH_RISCOS, 40, EGL_WORK_AREA_HEIGHT_RISCOS, 20, EGL_NONE };
    EGLint wa2[] = { EGL_WORK_AREA_X_RISCOS, 20, EGL_WORK_AREA_Y_RISCOS, -10,
                     EGL_WORK_AREA_WIDTH_RISCOS, 40, EGL_WORK_AREA_HEIGHT_RISCOS, 20,
                     EGL_WINDOW_SCALE_RISCOS, 2, EGL_NONE };
    EGLContext r;
    EGLSurface fx, other;
    EGLint v = -1;
    int block[64], swaps, pres, *l = fake_r3d_present_last;

    eglBindAPI(EGL_OPENGL_API);
    fake_r3d_on = 1;
    fake_r3d_present = 1;
    fake_r3d_present_screen = 0;
    fake_r3d_scaled_ok = 1;
    r = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);

    /* 40x20 at work area (20, -10), window scrolled by (10, -4): px 105,
       row 273 (as the plotted case in test_windows) */
    fake_open_window(0x3200, 200, 300, 500, 420, 10, -4);
    fx = eglCreateWindowSurface(dpy, cfg, 0x3200, wa);
    eglMakeCurrent(dpy, fx, fx, r);
    CHECK(fake_r3d_tiled == 1, "work area surface alone: drawn in the GPU's tiles");
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    swaps = fake_r3d_swaps; pres = fake_r3d_presents;
    clear(0, 0, 1);
    eglSwapBuffers(dpy, fx);
    CHECK(fake_r3d_swaps == swaps && fake_r3d_presents == pres + 1, "work area surface: presented, nothing read back");
    CHECK(l[0] == 105 && l[1] == 273 && l[2] == 40 && l[3] == 20 && l[4] == 0 && l[5] == 0,
          "its place in the work area (%d,%d %dx%d from %d,%d)", l[0], l[1], l[2], l[3], l[4], l[5]);
    CHECK(box_is(105, 273, 40, 20, BLUE_TBGR) && RGB(fake_screen_pixel(104, 273)) == 0 &&
          RGB(fake_screen_pixel(145, 273)) == 0 && RGB(fake_screen_pixel(105, 272)) == 0,
          "only there, not the rest of the visible area");
    eglQuerySurface(dpy, fx, EGL_PRESENT_RISCOS, &v);
    CHECK(v == EGL_TRUE, "EGL_PRESENT_RISCOS says so");

    /* scrolled so its left 10 OS units (5 px) are off the visible area:
       screen OS x 200-30+20 = 190, clipped at 200 */
    fake_open_window(0x3200, 200, 300, 500, 420, 30, -4);
    pres = fake_r3d_presents;
    eglSwapBuffers(dpy, fx);
    CHECK(fake_r3d_presents == pres + 1 && l[0] == 100 && l[2] == 35 && l[4] == 5 && l[5] == 0,
          "partly scrolled away: the part on screen, from its offset (%d,%d %dx%d from %d,%d)",
          l[0], l[1], l[2], l[3], l[4], l[5]);

    /* scrolled right off: nothing presented, nothing plotted */
    fake_open_window(0x3200, 200, 300, 500, 420, 400, -4);
    pres = fake_r3d_presents; swaps = fake_r3d_swaps;
    eglSwapBuffers(dpy, fx);
    CHECK(fake_r3d_presents == pres && fake_r3d_swaps == swaps, "scrolled out of sight: nothing to copy");
    fake_open_window(0x3200, 200, 300, 500, 420, 10, -4);

    /* a redraw: presented again */
    pres = fake_r3d_presents;
    block[0] = 0x3200;
    CHECK(eglRedrawWindowRISCOS(dpy, block) && fake_r3d_presents == pres + 1, "redraw: presented");

    /* the program's own redraw loop, eglPlotSurfaceRISCOS for each
       rectangle (ReelEGL): presented by the GPU too, only its own area,
       never the stale sprite */
    {
        _kernel_swi_regs rr;
        int more, plotted = 0;
        pres = fake_r3d_presents;
        memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
        block[0] = 0x3200;
        rr.r[1] = (int) (long) block;
        _kernel_swi(0x400C8, &rr, &rr);             /* Wimp_RedrawWindow */
        more = rr.r[0];
        while (more) {
            plotted += eglPlotSurfaceRISCOS(dpy, fx, block) == EGL_TRUE;
            rr.r[1] = (int) (long) block;
            _kernel_swi(0x400CA, &rr, &rr);         /* Wimp_GetRectangle */
            more = rr.r[0];
        }
        CHECK(plotted > 0 && fake_r3d_presents > pres && l[0] == 105 && l[1] == 273 && l[2] == 40 &&
              l[3] == 20 && box_is(105, 273, 40, 20, BLUE_TBGR) && RGB(fake_screen_pixel(104, 273)) == 0,
              "eglPlotSurfaceRISCOS: presented, its own area only (%d,%d %dx%d from %d,%d)",
              l[0], l[1], l[2], l[3], l[4], l[5]);
    }

    /* another EGL surface in the window: plotted from the next frame */
    other = eglCreateWindowSurface(dpy, cfg, 0x3200, NULL);
    CHECK(other != EGL_NO_SURFACE, "a second surface in the window");
    eglSwapBuffers(dpy, fx);            /* (this one may still be presented) */
    pres = fake_r3d_presents; swaps = fake_r3d_swaps;
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    clear(1, 0, 0);
    eglSwapBuffers(dpy, fx);
    CHECK(fake_r3d_tiled == 0 && fake_r3d_presents == pres && fake_r3d_swaps == swaps + 1 &&
          box_is(105, 273, 40, 20, RED_TBGR), "not alone: read back and plotted");
    eglQuerySurface(dpy, fx, EGL_PRESENT_RISCOS, &v);
    CHECK(v == EGL_FALSE, "and EGL_PRESENT_RISCOS says so");
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, other);
    eglDestroySurface(dpy, fx);

    /* a window scale of 2: shown 80x40, through the scaled present */
    fx = eglCreateWindowSurface(dpy, cfg, 0x3200, wa2);
    eglMakeCurrent(dpy, fx, fx, r);
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    pres = fake_r3d_scaled_presents;
    clear(0, 0, 1);
    eglSwapBuffers(dpy, fx);
    CHECK(fake_r3d_scaled_presents == pres + 1 && fake_r3d_shown_w == 80 && fake_r3d_shown_h == 40 &&
          l[0] == 105 && l[1] == 273 && l[2] == 80 && l[3] == 40 && l[4] == 0 && l[5] == 0,
          "window scale 2: presented scaled to 80x40 (%dx%d; %d,%d %dx%d from %d,%d)",
          fake_r3d_shown_w, fake_r3d_shown_h, l[0], l[1], l[2], l[3], l[4], l[5]);
    CHECK(box_is(105, 273, 80, 40, BLUE_TBGR), "the shown size filled");
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, fx);

    eglDestroyContext(dpy, r);
    fake_r3d_present = 0;
    fake_r3d_scaled_ok = 0;
    fake_r3d_on = 0;
    {
        int i;                          /* (the fake's window table is small) */
        for (i = 0; i < FAKE_MAX_WINDOWS; i++)
            if (fake_windows[i].handle == 0x3200)
                fake_windows[i].handle = 0;
    }
}

/* eglPresentImageRISCOS and EGL_PRESENT_LATE_RISCOS, from the review of
   22 Dec 2026 (20.3.5-32test16): a resized window, a covered one, a
   redraw the GPU refuses, a surface destroyed, a work area surface that
   isn't alone, and the swap after a picture */
static void test_present_image_fixes(void)
{
    extern int fake_r3d_presents;
    extern int fake_r3d_present, fake_r3d_present_screen, fake_r3d_image, fake_r3d_yuv_presents,
        fake_r3d_yuv_present_fail, fake_r3d_yuv_sw, fake_r3d_yuv_sh, fake_r3d_present_late,
        fake_r3d_overlap_asked, fake_r3d_scaled_ok;
    extern unsigned fake_r3d_yuv;
    static char room[8192 + 4096];
    char *mem = (char *) (((uintptr_t) room + 4095) & ~(uintptr_t) 4095);
    EGLint nv12[] = { EGL_WIDTH, 64, EGL_HEIGHT, 16, EGL_LINUX_DRM_FOURCC_EXT, 0x3231564E,
                      EGL_DMA_BUF_PLANE0_PITCH_EXT, 64,
                      EGL_DMA_BUF_PLANE1_OFFSET_EXT, 1024, EGL_DMA_BUF_PLANE1_PITCH_EXT, 64, EGL_NONE };
    EGLint wa[] = { EGL_WORK_AREA_X_RISCOS, 20, EGL_WORK_AREA_Y_RISCOS, -10,
                    EGL_WORK_AREA_WIDTH_RISCOS, 40, EGL_WORK_AREA_HEIGHT_RISCOS, 20, EGL_NONE };
    EGLConfig cfg = choose(EGL_RISCOS_VISUAL_TBGR, 16, EGL_WINDOW_BIT);
    PFNEGLPRESENTIMAGERISCOSPROC show = (PFNEGLPRESENTIMAGERISCOSPROC) eglGetProcAddress("eglPresentImageRISCOS");
    PFNEGLCREATEIMAGEKHRPROC create = (PFNEGLCREATEIMAGEKHRPROC) eglGetProcAddress("eglCreateImageKHR");
    PFNEGLDESTROYIMAGEKHRPROC destroy = (PFNEGLDESTROYIMAGEKHRPROC) eglGetProcAddress("eglDestroyImageKHR");
    EGLContext r;
    EGLSurface ws, fx, other;
    EGLImageKHR y;
    EGLint w = 0, h = 0;
    int block[64], pres, plots, asked, i;

    eglBindAPI(EGL_OPENGL_API);
    fake_r3d_on = 1;
    fake_r3d_present = 1;
    fake_r3d_present_screen = 0;
    fake_r3d_scaled_ok = 1;
    fake_r3d_image = 1;
    fake_r3d_yuv = 5;
    r = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    fake_open_window(0x3200, 200, 300, 400, 460, 0, 0);         /* 100x80 */
    ws = eglCreateWindowSurface(dpy, cfg, 0x3200, NULL);
    y = create(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, mem, nv12);
    CHECK(ws != EGL_NO_SURFACE && y != EGL_NO_IMAGE_KHR, "present image fixes: set up");

    /* resized with no swap in between */
    CHECK(show(dpy, ws, y) && fake_r3d_yuv_sw == 100 && fake_r3d_yuv_sh == 80, "present image: at the window's size");
    fake_open_window(0x3200, 200, 300, 480, 500, 0, 0);         /* 140x100 */
    CHECK(show(dpy, ws, y) && fake_r3d_yuv_sw == 140 && fake_r3d_yuv_sh == 100 &&
          eglQuerySurface(dpy, ws, EGL_WIDTH, &w) && eglQuerySurface(dpy, ws, EGL_HEIGHT, &h) && w == 140 && h == 100,
          "present image: the window resized, shown at its new size at once (%dx%d, surface %dx%d)",
          fake_r3d_yuv_sw, fake_r3d_yuv_sh, w, h);

    /* the swap after a picture isn't one of a run of GL frames */
    eglMakeCurrent(dpy, ws, ws, r);
    clear(0, 0, 1); eglSwapBuffers(dpy, ws);
    asked = fake_r3d_overlap_asked;
    clear(0, 0, 1); eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_overlap_asked == asked + 1, "GL frame after GL frame: overlapped");
    CHECK(show(dpy, ws, y), "present image: with a context current");
    asked = fake_r3d_overlap_asked;
    clear(0, 0, 1); eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_overlap_asked == asked, "present image, then a GL frame: that frame shown, not the one before");
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);

    /* a redraw the GPU refuses: plotted, not left as it is */
    CHECK(show(dpy, ws, y), "present image: again");
    pres = fake_r3d_yuv_presents;
    block[0] = 0x3200;
    CHECK(eglRedrawWindowRISCOS(dpy, block) && fake_r3d_yuv_presents == pres + 1, "present image: a redraw shows it again");
    fake_r3d_yuv_present_fail = 1;
    plots = fake_plots + fake_r3d_presents;
    block[0] = 0x3200;
    CHECK(eglRedrawWindowRISCOS(dpy, block) && fake_plots + fake_r3d_presents > plots,
          "present image: a redraw the GPU refuses shows the surface's own frame (%d)", fake_plots + fake_r3d_presents - plots);
    fake_r3d_yuv_present_fail = 0;

    /* late presents: waited for when nothing follows */
    eglSurfaceAttrib(dpy, ws, EGL_PRESENT_LATE_RISCOS, EGL_TRUE);
    CHECK(show(dpy, ws, y) && fake_r3d_present_late == 1, "present late: queued");
    fake_open_window(0x3200, 200, 300, 200, 300, 0, 0);         /* (nothing of it to see) */
    pres = fake_r3d_yuv_presents;
    show(dpy, ws, y);
    CHECK(fake_r3d_yuv_presents == pres && fake_r3d_present_late == 0,
          "present late: nothing to show, the one before waited for (%d)", fake_r3d_present_late);
    fake_open_window(0x3200, 200, 300, 400, 460, 0, 0);
    CHECK(show(dpy, ws, y) && fake_r3d_present_late == 1, "present late: queued again");
    eglDestroySurface(dpy, ws);
    CHECK(fake_r3d_present_late == 0, "present late: the surface destroyed, its last present waited for");

    /* a work area surface: only when it's alone in its window */
    fake_open_window(0x3200, 200, 300, 500, 420, 10, -4);
    fx = eglCreateWindowSurface(dpy, cfg, 0x3200, wa);
    CHECK(show(dpy, fx, y), "present image: a work area surface, alone in its window");
    other = eglCreateWindowSurface(dpy, cfg, 0x3200, NULL);
    CHECK(other != EGL_NO_SURFACE && !show(dpy, fx, y) && eglGetError() == EGL_BAD_MATCH,
          "present image: not alone: EGL_BAD_MATCH");
    eglDestroySurface(dpy, other);
    eglDestroySurface(dpy, fx);
    destroy(dpy, y);
    eglDestroyContext(dpy, r);
    fake_r3d_yuv = 0;
    fake_r3d_image = 0;
    fake_r3d_present = 0;
    fake_r3d_scaled_ok = 0;
    fake_r3d_on = 0;
    for (i = 0; i < FAKE_MAX_WINDOWS; i++)
        if (fake_windows[i].handle == 0x3200)
            fake_windows[i].handle = 0;
}

/* Scaled windows (a render size, or a window scale) presented too: the
   GPU scales the frame to the visible area first (GPU library version 8);
   with an older library, plotted as before */
static void test_risc3d_present_scaled(void)
{
    extern int fake_r3d_present, fake_r3d_present_screen, fake_r3d_presents, fake_r3d_present_last[6],
        fake_r3d_tiled, fake_r3d_scaled_ok, fake_r3d_shown_w, fake_r3d_shown_h, fake_r3d_scaled_presents;
    EGLConfig cfg = choose(EGL_RISCOS_VISUAL_TBGR, 16, EGL_WINDOW_BIT);
    EGLint rs[] = { EGL_RENDER_WIDTH_RISCOS, 50, EGL_RENDER_HEIGHT_RISCOS, 40, EGL_NONE };
    EGLint sc[] = { EGL_WINDOW_SCALE_RISCOS, 2, EGL_NONE };
    EGLContext r;
    EGLSurface ws;
    EGLint dmg[4] = { 10, 10, 5, 5 };
    int block[64], swaps, pres, *l = fake_r3d_present_last;

    eglBindAPI(EGL_OPENGL_API);
    fake_r3d_on = 1;
    fake_r3d_present = 1;
    fake_r3d_present_screen = 0;
    fake_r3d_scaled_ok = 1;
    r = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);

    /* a render size: 50x40 shown in a 100x80 visible area */
    fake_open_window(0x3100, 200, 300, 400, 460, 0, 0);
    ws = eglCreateWindowSurface(dpy, cfg, 0x3100, rs);
    eglMakeCurrent(dpy, ws, ws, r);
    CHECK(fake_r3d_tiled == 1, "render size: drawn in the GPU's tiles");
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    swaps = fake_r3d_swaps; pres = fake_r3d_scaled_presents;
    clear(0, 0, 1);
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_swaps == swaps && fake_r3d_scaled_presents == pres + 1,
          "render size: presented scaled, nothing read back");
    CHECK(fake_r3d_shown_w == 100 && fake_r3d_shown_h == 80, "scaled to the visible area (%dx%d)",
          fake_r3d_shown_w, fake_r3d_shown_h);
    CHECK(box_is(100, 250, 100, 80, BLUE_TBGR), "the whole visible area filled");
    CHECK(l[0] == 100 && l[1] == 250 && l[2] == 100 && l[3] == 80 && l[4] == 0 && l[5] == 0,
          "one rectangle, offsets in the shown size (%d,%d %dx%d from %d,%d)", l[0], l[1], l[2], l[3], l[4], l[5]);

    /* damage is stretched to the shown size */
    pres = fake_r3d_scaled_presents;
    eglSwapBuffersWithDamageKHR(dpy, ws, dmg, 1);
    CHECK(fake_r3d_scaled_presents == pres + 1 && l[4] == l[0] - 100 && l[5] == l[1] - 250 &&
          l[4] <= 20 && l[4] + l[2] >= 30 && l[2] < 100,
          "damage stretched (%d,%d %dx%d from %d,%d)", l[0], l[1], l[2], l[3], l[4], l[5]);

    /* the window resized: the new visible area */
    fake_open_window(0x3100, 200, 300, 500, 500, 0, 0);
    pres = fake_r3d_scaled_presents;
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_scaled_presents == pres + 1 && fake_r3d_shown_w == 150 && fake_r3d_shown_h == 100,
          "resized: scaled to the new visible area (%dx%d)", fake_r3d_shown_w, fake_r3d_shown_h);

    /* a redraw: presented scaled again */
    pres = fake_r3d_scaled_presents; swaps = fake_r3d_swaps;
    block[0] = 0x3100;
    CHECK(eglRedrawWindowRISCOS(dpy, block) && fake_r3d_scaled_presents == pres + 1 && fake_r3d_swaps == swaps,
          "redraw: presented scaled");
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, ws);

    /* a window scale of 2 (visible area): presented, filling it */
    fake_open_window(0x3100, 200, 300, 400, 460, 0, 0);
    ws = eglCreateWindowSurface(dpy, cfg, 0x3100, sc);
    eglMakeCurrent(dpy, ws, ws, r);
    pres = fake_r3d_scaled_presents; swaps = fake_r3d_swaps;
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_scaled_presents == pres + 1 && fake_r3d_swaps == swaps &&
          fake_r3d_shown_w == 100 && fake_r3d_shown_h == 80,
          "window scale 2: presented scaled (%dx%d)", fake_r3d_shown_w, fake_r3d_shown_h);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, ws);

    /* an older GPU library: a scaled one is plotted, an unscaled one still presented */
    fake_r3d_scaled_ok = 0;
    ws = eglCreateWindowSurface(dpy, cfg, 0x3100, rs);
    eglMakeCurrent(dpy, ws, ws, r);
    swaps = fake_r3d_swaps; pres = fake_r3d_presents;
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_tiled == 0 && fake_r3d_swaps == swaps + 1 && fake_r3d_presents == pres,
          "GPU library before version 8: scaled one read back and plotted");
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, ws);
    ws = eglCreateWindowSurface(dpy, cfg, 0x3100, NULL);
    eglMakeCurrent(dpy, ws, ws, r);
    pres = fake_r3d_presents;
    eglSwapBuffers(dpy, ws);
    CHECK(fake_r3d_tiled == 1 && fake_r3d_presents == pres + 1, "and an unscaled one still presented");

    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, ws);
    eglDestroyContext(dpy, r);
    fake_r3d_present = 0;
    fake_r3d_on = 0;
}

static void test_window(void)
{
    EGLConfig cfg = choose(EGL_RISCOS_VISUAL_TBGR, 16, EGL_WINDOW_BIT);
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    EGLSurface ws, fs;
    EGLint v, w, h;
    int block[64];

    /* Window 0x1000: visible area x 200..400, y 300..460 OS units = 100x80
       pixels, top left pixel (100, 480-230=250) on a 640x480 eig 1 screen. */
    fake_open_window(0x1000, 200, 300, 400, 460, 0, 0);
    CHECK(eglCreateWindowSurface(dpy, cfg, 0x2222, NULL) == EGL_NO_SURFACE &&
          eglGetError() == EGL_BAD_NATIVE_WINDOW, "unknown window refused");
    ws = eglCreateWindowSurface(dpy, cfg, 0x1000, NULL);
    CHECK(ws != EGL_NO_SURFACE, "window surface");
    eglQuerySurface(dpy, ws, EGL_WIDTH, &w);
    eglQuerySurface(dpy, ws, EGL_HEIGHT, &h);
    CHECK(w == 100 && h == 80, "window size %dx%d", w, h);
    CHECK(eglMakeCurrent(dpy, ws, ws, ctx), "current window");
    clear(0, 0, 1);
    CHECK(!box_is(100, 250, 100, 80, BLUE_TBGR), "nothing on screen before swap");
    CHECK(eglSwapBuffers(dpy, ws), "swap");
    CHECK(box_is(100, 250, 100, 80, BLUE_TBGR), "blue in the visible area");
    CHECK(RGB(fake_screen_pixel(99, 250)) == 0 && RGB(fake_screen_pixel(200, 250)) == 0 &&
          RGB(fake_screen_pixel(100, 249)) == 0 && RGB(fake_screen_pixel(100, 330)) == 0,
          "nothing outside it");
    CHECK(fake_update_calls == 1 && fake_vsyncs == 1,
          "one UpdateWindow, the plot timed to just after a vsync (up to one vsync's wait)");

    /* Redraw: wipe the screen, then the Redraw_Window_Request path */
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    block[0] = 0x1000;
    CHECK(eglRedrawWindowRISCOS(dpy, block), "redraw helper");
    CHECK(box_is(100, 250, 100, 80, BLUE_TBGR), "redraw restored the frame");
    block[0] = 0x3333;
    CHECK(!eglRedrawWindowRISCOS(dpy, block) && eglGetError() == EGL_BAD_NATIVE_WINDOW,
          "redraw of a window without surfaces declined");

    /* Scrolling doesn't move a default surface (pinned to the visible area) */
    fake_open_window(0x1000, 200, 300, 400, 460, 40, -20);
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    clear(1, 0, 0);
    eglSwapBuffers(dpy, ws);
    CHECK(box_is(100, 250, 100, 80, RED_TBGR), "scrolled window: still at the visible area");

    /* Resize to 150x60: the finished frame shows, the next one is the new size */
    fake_open_window(0x1000, 200, 300, 500, 420, 0, 0);
    clear(0, 1, 0);
    eglSwapBuffers(dpy, ws);
    eglQuerySurface(dpy, ws, EGL_WIDTH, &w);
    eglQuerySurface(dpy, ws, EGL_HEIGHT, &h);
    CHECK(w == 150 && h == 60, "resized to %dx%d", w, h);
    glViewport(0, 0, w, h);
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    clear(0, 0, 1);
    eglSwapBuffers(dpy, ws);
    /* top now at y 420 OS = row 480-210 = 270 */
    CHECK(box_is(100, 270, 150, 60, BLUE_TBGR), "new size on screen");

    /* Fixed work area surface: 40x20 pixels at work area (20, -10), window
       scrolled by (10, -4): screen OS x = 200-10+20 = 210 -> px 105;
       top OS y = 420-(-4)+(-10) = 414 -> row 480-207 = 273. */
    {
        EGLint a[] = { EGL_WORK_AREA_X_RISCOS, 20, EGL_WORK_AREA_Y_RISCOS, -10,
                       EGL_WORK_AREA_WIDTH_RISCOS, 40, EGL_WORK_AREA_HEIGHT_RISCOS, 20, EGL_NONE };
        EGLint bad[] = { EGL_WORK_AREA_WIDTH_RISCOS, 40, EGL_NONE };
        EGLSurface fx;
        CHECK(eglCreateWindowSurface(dpy, cfg, 0x1000, bad) == EGL_NO_SURFACE &&
              eglGetError() == EGL_BAD_ATTRIBUTE, "width without height refused");
        fake_open_window(0x1000, 200, 300, 500, 420, 10, -4);
        fx = eglCreateWindowSurface(dpy, cfg, 0x1000, a);
        CHECK(fx != EGL_NO_SURFACE, "work area surface");
        eglQuerySurface(dpy, fx, EGL_WIDTH, &w);
        CHECK(w == 40, "fixed width");
        CHECK(eglMakeCurrent(dpy, fx, fx, ctx), "current fixed");
        memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
        clear(1, 1, 1);
        eglSwapBuffers(dpy, fx);
        CHECK(box_is(105, 273, 40, 20, 0xFFFFFF), "fixed surface at its work area position");
        CHECK(RGB(fake_screen_pixel(104, 273)) == 0 && RGB(fake_screen_pixel(105, 272)) == 0,
              "and only there");
        /* redraw helper plots both surfaces of the window, fixed on top */
        memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
        block[0] = 0x1000;
        eglRedrawWindowRISCOS(dpy, block);
        CHECK(box_is(105, 273, 40, 20, 0xFFFFFF) && RGB(fake_screen_pixel(101, 271)) == BLUE_TBGR,
              "redraw: both surfaces");
        /* swapping the visible area surface replots the work area one on top */
        eglMakeCurrent(dpy, ws, ws, ctx);
        memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
        clear(0, 0, 1);
        eglSwapBuffers(dpy, ws);
        CHECK(box_is(105, 273, 40, 20, 0xFFFFFF) && RGB(fake_screen_pixel(101, 271)) == BLUE_TBGR,
              "swap of the window surface keeps the work area surface on top");
        /* ... without ever plotting the window surface over it (that
           flashes the wrong image while the screen is scanned out) */
        fake_watch[0] = 105; fake_watch[1] = 273; fake_watch[2] = 145; fake_watch[3] = 293;
        fake_watch_value = BLUE_TBGR;
        fake_watch_hits = 0;
        clear(0, 0, 1);
        eglSwapBuffers(dpy, ws);
        CHECK(fake_watch_hits == 0, "window surface never drawn under the work area surface (%d px)", fake_watch_hits);
        block[0] = 0x1000;
        eglRedrawWindowRISCOS(dpy, block);
        CHECK(fake_watch_hits == 0 && box_is(105, 273, 40, 20, 0xFFFFFF) &&
              RGB(fake_screen_pixel(146, 273)) == BLUE_TBGR && RGB(fake_screen_pixel(105, 294)) == BLUE_TBGR,
              "redraw: same, and the window surface still fills around it");
        fake_watch[2] = fake_watch[0];      /* watch off */
        eglDestroySurface(dpy, fx);

        /* Work area surfaces stack in creation order: a later one (10x10
           at (40, -14): px 115, row 275) is on top of an earlier one, and
           showing the earlier one replots it (a subwindow's subwindow). */
        {
            EGLint b[] = { EGL_WORK_AREA_X_RISCOS, 40, EGL_WORK_AREA_Y_RISCOS, -14,
                           EGL_WORK_AREA_WIDTH_RISCOS, 10, EGL_WORK_AREA_HEIGHT_RISCOS, 10, EGL_NONE };
            EGLSurface fa = eglCreateWindowSurface(dpy, cfg, 0x1000, a);
            EGLSurface fb = eglCreateWindowSurface(dpy, cfg, 0x1000, b);
            CHECK(fa != EGL_NO_SURFACE && fb != EGL_NO_SURFACE, "two work area surfaces");
            eglMakeCurrent(dpy, fb, fb, ctx);
            clear(1, 0, 0);
            eglSwapBuffers(dpy, fb);
            eglMakeCurrent(dpy, fa, fa, ctx);
            clear(0, 1, 0);
            eglSwapBuffers(dpy, fa);
            CHECK(box_is(115, 275, 10, 10, RED_TBGR) && RGB(fake_screen_pixel(105, 273)) == GREEN &&
                  RGB(fake_screen_pixel(125, 285)) == GREEN,
                  "showing the lower surface keeps the later one on top");
            memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
            block[0] = 0x1000;
            eglRedrawWindowRISCOS(dpy, block);
            CHECK(box_is(115, 275, 10, 10, RED_TBGR) && RGB(fake_screen_pixel(105, 273)) == GREEN,
                  "redraw: same stacking");
            eglMakeCurrent(dpy, ws, ws, ctx);
            eglDestroySurface(dpy, fb);
            eglDestroySurface(dpy, fa);
        }
    }

    /* Swapping a surface that isn't current */
    fs = eglCreateWindowSurface(dpy, cfg, 0x1000, NULL);
    CHECK(!eglSwapBuffers(dpy, fs) && eglGetError() == EGL_BAD_SURFACE, "swap non-current refused");
    eglDestroySurface(dpy, fs);

    /* Full screen, double buffered: plotted top aligned, with vsync */
    fs = eglCreateWindowSurface(dpy, cfg, EGL_RISCOS_SCREEN_WINDOW, NULL);
    CHECK(fs != EGL_NO_SURFACE, "screen surface");
    eglQuerySurface(dpy, fs, EGL_WIDTH, &w);
    eglQuerySurface(dpy, fs, EGL_HEIGHT, &h);
    CHECK(w == 640 && h == 480, "screen size %dx%d", w, h);
    eglMakeCurrent(dpy, fs, fs, ctx);
    eglSwapInterval(dpy, 2);
    fake_vsyncs = 0;
    clear(1, 0, 0);
    CHECK(RGB(fake_screen_pixel(0, 0)) != RED_TBGR, "not on screen before swap");
    eglSwapBuffers(dpy, fs);
    CHECK(box_is(0, 0, 640, 480, RED_TBGR) && fake_vsyncs == 2, "full screen red, 2 vsyncs (%d)", fake_vsyncs);
    eglQuerySurface(dpy, fs, EGL_RENDER_BUFFER, &v);
    CHECK(v == EGL_BACK_BUFFER, "double buffered");
    eglMakeCurrent(dpy, ws, ws, ctx);
    eglDestroySurface(dpy, fs);

    /* Full screen with screen banks: 3 when screen memory can grow that far */
    {
        EGLint nb = -1, sb = 0;
        int bank;
        fake_screen.da_max = 3 * 640 * 480 * 4;
        memset(fake_screen.mem, 0, 3 * 640 * 480 * 4);
        EGLint b3[] = { EGL_SCREEN_BANKS_RISCOS, 3, EGL_NONE };
        EGLint b2[] = { EGL_SCREEN_BANKS_RISCOS, 2, EGL_NONE };
        fs = eglCreateWindowSurface(dpy, cfg, EGL_RISCOS_SCREEN_WINDOW, NULL);
        eglQuerySurface(dpy, fs, EGL_SCREEN_BANKS_RISCOS, &nb);
        CHECK(nb == 0 && fake_screen.da_size == 640 * 480 * 4, "no banks unless asked for");
        eglDestroySurface(dpy, fs);
        fs = eglCreateWindowSurface(dpy, cfg, EGL_RISCOS_SCREEN_WINDOW, b3);
        eglQuerySurface(dpy, fs, EGL_SCREEN_BANKS_RISCOS, &nb);
        eglQuerySurface(dpy, fs, EGL_SWAP_BEHAVIOR, &sb);
        CHECK(nb == 3 && fake_screen.da_size == 3 * 640 * 480 * 4, "3 screen banks (%d), memory grown", nb);
        CHECK(sb == EGL_BUFFER_DESTROYED, "bank surface: contents not preserved");
        eglMakeCurrent(dpy, fs, fs, ctx);
        eglSwapInterval(dpy, 1);
        fake_vsyncs = 0;
        fake_plots = 0;
        clear(1, 0, 0);
        glFinish();
        CHECK(fake_screen.display_bank == 1 && RGB(fake_bank_pixel(1, 5, 5)) != RED_TBGR &&
              RGB(fake_bank_pixel(2, 5, 5)) == RED_TBGR, "drawn into hidden bank 2, bank 1 still shown");
        CHECK(!eglSwapWouldWaitRISCOS(dpy, fs), "first swap wouldn't wait");
        eglSwapBuffers(dpy, fs);
        CHECK(fake_screen.display_bank == 2 && fake_vsyncs == 0 && fake_plots == 0,
              "first swap: show bank 2 at once (no earlier switch to wait for), no plot");
        clear(0, 1, 0);
        glFinish();
        CHECK(RGB(fake_bank_pixel(3, 5, 5)) == GREEN && RGB(fake_bank_pixel(2, 5, 5)) == RED_TBGR,
              "next frame goes to bank 3; bank 2 untouched while shown");
        CHECK(eglSwapWouldWaitRISCOS(dpy, fs), "no vsync since: a swap would wait");
        eglSwapBuffers(dpy, fs);
        bank = fake_screen.display_bank;
        CHECK(fake_vsyncs == 1, "second swap within a frame: waited for one vsync (%d)", fake_vsyncs);
        clear(0, 0, 1);
        glFinish();
        CHECK(bank == 3 && RGB(fake_bank_pixel(1, 5, 5)) == BLUE_TBGR, "then bank 3 shown, bank 1 drawn");
        fake_vsyncs++;                  /* a vsync goes by */
        CHECK(!eglSwapWouldWaitRISCOS(dpy, fs), "a vsync has passed: wouldn't wait");
        eglSwapBuffers(dpy, fs);
        CHECK(fake_screen.display_bank == 1 && fake_screen.vdu_bank == 1 && fake_vsyncs == 2,
              "round to bank 1, no wait (%d)", fake_vsyncs);
        eglSwapInterval(dpy, 2);
        fake_vsyncs++;
        CHECK(eglSwapWouldWaitRISCOS(dpy, fs), "interval 2, one vsync passed: would wait");
        clear(1, 1, 1);
        eglSwapBuffers(dpy, fs);
        CHECK(fake_vsyncs == 4 && fake_screen.display_bank == 2, "interval 2: waited for the second (%d)", fake_vsyncs);
        eglSwapInterval(dpy, 0);
        CHECK(!eglSwapWouldWaitRISCOS(dpy, fs), "interval 0: never waits");
        eglSwapInterval(dpy, 1);
        fake_vsyncs++;
        eglSwapBuffers(dpy, fs);
        clear(1, 1, 1);
        eglSwapBuffers(dpy, fs);
        CHECK(fake_screen.display_bank == 1, "bank 1 again (%d)", fake_screen.display_bank);
        /* asking for preserved contents switches to the sprite method */
        CHECK(eglSurfaceAttrib(dpy, fs, EGL_SWAP_BEHAVIOR, EGL_BUFFER_PRESERVED), "set preserved");
        eglQuerySurface(dpy, fs, EGL_SCREEN_BANKS_RISCOS, &nb);
        CHECK(nb == 0 && fake_screen.display_bank == 1, "preserved: no banks, display back on bank 1");
        memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
        clear(0, 1, 0);
        eglSwapBuffers(dpy, fs);
        CHECK(box_is(0, 0, 640, 480, GREEN) && fake_plots == 1, "then plotted as a sprite");
        eglMakeCurrent(dpy, ws, ws, ctx);
        eglDestroySurface(dpy, fs);

        /* 2 banks when that's all there is; destroying restores bank 1 */
        fake_screen.da_size = 640 * 480 * 4;
        fake_screen.da_max = 2 * 640 * 480 * 4;
        fs = eglCreateWindowSurface(dpy, cfg, EGL_RISCOS_SCREEN_WINDOW, b3);
        eglQuerySurface(dpy, fs, EGL_SCREEN_BANKS_RISCOS, &nb);
        CHECK(nb == 2, "2 banks (%d)", nb);
        CHECK(eglCreateWindowSurface(dpy, cfg, 0x1000, b2) == EGL_NO_SURFACE &&
              eglGetError() == EGL_BAD_ATTRIBUTE, "banks only for the whole screen");
        eglMakeCurrent(dpy, fs, fs, ctx);
        clear(1, 0, 0);
        eglSwapBuffers(dpy, fs);
        clear(0, 1, 0);
        glFinish();
        CHECK(fake_screen.display_bank == 2 && RGB(fake_bank_pixel(1, 5, 5)) == GREEN, "2 banks alternate");
        eglMakeCurrent(dpy, ws, ws, ctx);
        eglSwapBuffers(dpy, fs);            /* not current: refused, no flip */
        eglGetError();
        eglDestroySurface(dpy, fs);
        CHECK(fake_screen.display_bank == 1 && fake_screen.vdu_bank == 1, "destroy: display back on bank 1");
        fake_screen.da_size = fake_screen.da_max = 640 * 480 * 4;
    }

    /* Full screen, single buffered: straight into screen memory */
    {
        EGLint a[] = { EGL_RENDER_BUFFER, EGL_SINGLE_BUFFER, EGL_NONE };
        fs = eglCreateWindowSurface(dpy, cfg, EGL_RISCOS_SCREEN_WINDOW, a);
        eglMakeCurrent(dpy, fs, fs, ctx);
        eglQuerySurface(dpy, fs, EGL_RENDER_BUFFER, &v);
        CHECK(v == EGL_SINGLE_BUFFER, "direct rendering");
        eglSwapInterval(dpy, 0);
        fake_plots = 0;
        clear(0, 1, 0);
        glFinish();
        CHECK(box_is(0, 0, 640, 480, GREEN), "drawn straight to the screen");
        eglSwapBuffers(dpy, fs);
        CHECK(fake_plots == 0, "no plot on swap");
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(dpy, fs);
    }
    eglDestroySurface(dpy, ws);
    eglDestroyContext(dpy, ctx);
}

/* A high resolution desktop (EX0 EY0, "180 dpi": one OS unit per pixel).
   Surfaces are the window's size in real pixels and plot pixel for pixel. */
static void test_eig0(void)
{
    EGLConfig cfg;
    EGLContext ctx;
    EGLSurface ws, fs;
    EGLint w = 0, h = 0;

    eglTerminate(dpy);
    fake_set_screen(1280, 960, 0, 5);
    fake_screen.xeig = fake_screen.yeig = 0;
    fake_reset_clip();
    eglInitialize(dpy, NULL, NULL);
    cfg = choose(EGL_RISCOS_VISUAL_TBGR, 0, EGL_WINDOW_BIT);
    ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    /* visible area x 200..400, y 300..460 OS units = 200x160 pixels,
       top left pixel (200, 960 - 460 = 500) */
    fake_open_window(0x1000, 200, 300, 400, 460, 0, 0);
    ws = eglCreateWindowSurface(dpy, cfg, 0x1000, NULL);
    eglQuerySurface(dpy, ws, EGL_WIDTH, &w);
    eglQuerySurface(dpy, ws, EGL_HEIGHT, &h);
    CHECK(w == 200 && h == 160, "EX0 EY0: window surface in real pixels %dx%d", w, h);
    eglMakeCurrent(dpy, ws, ws, ctx);
    clear(1, 0, 0);
    eglSwapBuffers(dpy, ws);
    CHECK(box_is(200, 500, 200, 160, RED_TBGR), "EX0 EY0: frame fills the window");
    CHECK(RGB(fake_screen_pixel(400, 500)) == 0 && RGB(fake_screen_pixel(200, 660)) == 0 &&
          RGB(fake_screen_pixel(199, 500)) == 0, "EX0 EY0: and not beyond it (not doubled)");
    fs = eglCreateWindowSurface(dpy, cfg, EGL_RISCOS_SCREEN_WINDOW, NULL);
    eglQuerySurface(dpy, fs, EGL_WIDTH, &w);
    eglMakeCurrent(dpy, fs, fs, ctx);
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    clear(0, 1, 0);
    eglSwapBuffers(dpy, fs);
    CHECK(w == 1280 && box_is(0, 0, 1280, 960, GREEN), "EX0 EY0: full screen pixel for pixel");
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, ws);
    eglDestroySurface(dpy, fs);
    eglDestroyContext(dpy, ctx);
}

/* Window scale (EGL_WINDOW_SCALE_RISCOS, eglWindowScaleRISCOS) on a high
   resolution (EX0 EY0) desktop: each surface pixel shown as 2x2, so a
   window is the size it is in a normal mode. */
static void test_window_scale(void)
{
    EGLConfig cfg;
    EGLContext ctx;
    EGLSurface ws, wa, bad;
    EGLint w = 0, h = 0, v = 0;
    EGLint two[] = { EGL_WINDOW_SCALE_RISCOS, 2, EGL_NONE };
    EGLint any[] = { EGL_WINDOW_SCALE_RISCOS, EGL_DONT_CARE, EGL_NONE };
    EGLint five[] = { EGL_WINDOW_SCALE_RISCOS, 5, EGL_NONE };
    EGLint zero[] = { EGL_WINDOW_SCALE_RISCOS, 0, EGL_NONE };
    EGLint wa2[] = { EGL_WORK_AREA_X_RISCOS, 20, EGL_WORK_AREA_Y_RISCOS, -10,
                     EGL_WORK_AREA_WIDTH_RISCOS, 50, EGL_WORK_AREA_HEIGHT_RISCOS, 40,
                     EGL_WINDOW_SCALE_RISCOS, 2, EGL_NONE };

    eglTerminate(dpy);
    fake_set_screen(1280, 960, 0, 5);
    fake_screen.xeig = fake_screen.yeig = 0;
    fake_reset_clip();
    CHECK(eglWindowScaleRISCOS(dpy, 320, 240) == 0, "scale: 0 before eglInitialize");
    eglInitialize(dpy, NULL, NULL);
    CHECK(eglWindowScaleRISCOS(dpy, 320, 240) == 2, "scale: 2 in EX0 EY0");
    CHECK(eglWindowScaleRISCOS(dpy, 0, 0) == 2, "scale: 2 without a size");
    CHECK(eglWindowScaleRISCOS(dpy, 700, 400) == 1, "scale: 1 when twice as wide doesn't fit");
    CHECK(eglWindowScaleRISCOS(dpy, 400, 450) == 1, "scale: 1 when twice as high doesn't fit");
    setenv("EGL$WindowScale", "3", 1);
    CHECK(eglWindowScaleRISCOS(dpy, 700, 400) == 3, "scale: EGL$WindowScale chooses");
    setenv("EGL$WindowScale", "7", 1);
    CHECK(eglWindowScaleRISCOS(dpy, 320, 240) == 2, "scale: EGL$WindowScale 7 ignored");
    unsetenv("EGL$WindowScale");
    cfg = choose(EGL_RISCOS_VISUAL_TBGR, 0, EGL_WINDOW_BIT);
    ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);

    /* bad values and surfaces refused */
    fake_open_window(0x1002, 100, 200, 740, 680, 0, 0);     /* 640x480 pixels */
    bad = eglCreateWindowSurface(dpy, cfg, 0x1002, five);
    CHECK(bad == EGL_NO_SURFACE && eglGetError() == EGL_BAD_ATTRIBUTE, "scale 5 refused");
    bad = eglCreateWindowSurface(dpy, cfg, 0x1002, zero);
    CHECK(bad == EGL_NO_SURFACE && eglGetError() == EGL_BAD_ATTRIBUTE, "scale 0 refused");
    bad = eglCreateWindowSurface(dpy, cfg, EGL_RISCOS_SCREEN_WINDOW, two);
    CHECK(bad == EGL_NO_SURFACE && eglGetError() == EGL_BAD_ATTRIBUTE, "scale on full screen refused");

    /* visible area 640x480 pixels, scale 2: renders 320x240, shown 2x2 */
    ws = eglCreateWindowSurface(dpy, cfg, 0x1002, two);
    eglQuerySurface(dpy, ws, EGL_WIDTH, &w);
    eglQuerySurface(dpy, ws, EGL_HEIGHT, &h);
    eglQuerySurface(dpy, ws, EGL_WINDOW_SCALE_RISCOS, &v);
    CHECK(w == 320 && h == 240 && v == 2, "scale 2: surface %dx%d, scale %d", w, h, v);
    eglMakeCurrent(dpy, ws, ws, ctx);
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    clear(1, 0, 0);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, 160, 240);                  /* left half green */
    clear(0, 1, 0);
    glDisable(GL_SCISSOR_TEST);
    eglSwapBuffers(dpy, ws);
    CHECK(box_is(100, 280, 320, 480, GREEN) && box_is(420, 280, 320, 480, RED_TBGR),
          "scale 2: fills the visible area, each pixel 2x2");
    CHECK(RGB(fake_screen_pixel(740, 280)) == 0 && RGB(fake_screen_pixel(100, 760)) == 0 &&
          RGB(fake_screen_pixel(99, 280)) == 0 && RGB(fake_screen_pixel(100, 279)) == 0,
          "scale 2: and not beyond it");
    /* the redraw helper plots it scaled too */
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    {
        int block[11];
        block[0] = 0x1002;
        eglRedrawWindowRISCOS(dpy, block);
    }
    CHECK(box_is(100, 280, 320, 480, GREEN) && box_is(420, 280, 320, 480, RED_TBGR),
          "scale 2: redraw");
    /* back to 1 with eglSurfaceAttrib: the real size at once */
    CHECK(eglSurfaceAttrib(dpy, ws, EGL_WINDOW_SCALE_RISCOS, 1), "scale set to 1");
    eglQuerySurface(dpy, ws, EGL_WIDTH, &w);
    eglQuerySurface(dpy, ws, EGL_WINDOW_SCALE_RISCOS, &v);
    CHECK(w == 640 && v == 1, "scale 1: surface %d wide, scale %d", w, v);
    CHECK(!eglSurfaceAttrib(dpy, ws, EGL_WINDOW_SCALE_RISCOS, 9) && eglGetError() == EGL_BAD_PARAMETER,
          "scale 9 refused by eglSurfaceAttrib");
    /* EGL_DONT_CARE follows the desktop: 2 here, 1 after a change to EX1 EY1 */
    CHECK(eglSurfaceAttrib(dpy, ws, EGL_WINDOW_SCALE_RISCOS, EGL_DONT_CARE), "scale: don't care");
    eglQuerySurface(dpy, ws, EGL_WIDTH, &w);
    eglQuerySurface(dpy, ws, EGL_WINDOW_SCALE_RISCOS, &v);
    CHECK(w == 320 && v == 2, "don't care in EX0 EY0: %d wide, scale %d", w, v);
    glViewport(0, 0, w, 240);
    clear(0, 0, 1);
    eglSwapBuffers(dpy, ws);
    CHECK(box_is(100, 280, 640, 480, BLUE_TBGR), "after eglSurfaceAttrib: drawn at the new size, shown scaled");
    setenv("EGL$WindowScale", "1", 1);
    eglSwapBuffers(dpy, ws);
    eglQuerySurface(dpy, ws, EGL_WINDOW_SCALE_RISCOS, &v);
    CHECK(v == 1, "don't care: EGL$WindowScale 1 turns it off (%d)", v);
    unsetenv("EGL$WindowScale");
    fake_screen.xeig = fake_screen.yeig = 1;    /* same pixels: the window is now 320x240 */
    eglSwapBuffers(dpy, ws);
    eglSwapBuffers(dpy, ws);
    eglQuerySurface(dpy, ws, EGL_WIDTH, &w);
    eglQuerySurface(dpy, ws, EGL_WINDOW_SCALE_RISCOS, &v);
    CHECK(w == 320 && v == 1, "don't care in EX1 EY1: %d wide, scale %d", w, v);
    fake_screen.xeig = fake_screen.yeig = 0;
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, ws);
    CHECK(!eglSurfaceAttrib(dpy, eglCreateWindowSurface(dpy, cfg, EGL_RISCOS_SCREEN_WINDOW, NULL),
                            EGL_WINDOW_SCALE_RISCOS, 2) && eglGetError() == EGL_BAD_MATCH,
          "eglSurfaceAttrib scale on full screen refused");

    /* work area surface 50x40 at (20, -10), scale 2: shown 100x80 at
       px (900 + 20, 960 - 400 + 10) */
    fake_open_window(0x1003, 900, 100, 1200, 400, 0, 0);
    wa = eglCreateWindowSurface(dpy, cfg, 0x1003, wa2);
    eglQuerySurface(dpy, wa, EGL_WIDTH, &w);
    eglQuerySurface(dpy, wa, EGL_WINDOW_SCALE_RISCOS, &v);
    CHECK(w == 50 && v == 2, "work area scale 2: %d wide, scale %d", w, v);
    eglMakeCurrent(dpy, wa, wa, ctx);
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    clear(1, 1, 1);
    eglSwapBuffers(dpy, wa);
    CHECK(box_is(920, 570, 100, 80, 0xFFFFFF), "work area scale 2: shown twice its size");
    CHECK(RGB(fake_screen_pixel(1020, 570)) == 0 && RGB(fake_screen_pixel(920, 650)) == 0 &&
          RGB(fake_screen_pixel(919, 570)) == 0, "work area scale 2: and only there");
    /* a visible-area surface in the same window is never plotted under all
       of the scaled work area surface (its shown size, not its own) */
    ws = eglCreateWindowSurface(dpy, cfg, 0x1003, two);
    eglMakeCurrent(dpy, ws, ws, ctx);
    clear(1, 0, 0);
    fake_watch[0] = 920; fake_watch[1] = 570; fake_watch[2] = 1020; fake_watch[3] = 650;
    fake_watch_value = RED_TBGR;
    fake_watch_hits = 0;
    eglSwapBuffers(dpy, ws);
    fake_watch[2] = fake_watch[0];      /* watch off */
    CHECK(fake_watch_hits == 0 && box_is(920, 570, 100, 80, 0xFFFFFF) &&
          RGB(fake_screen_pixel(1021, 570)) == RED_TBGR,
          "scaled work area surface: window surface plotted around it (%d px under)", fake_watch_hits);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, ws);
    eglDestroySurface(dpy, wa);
    eglDestroyContext(dpy, ctx);
    fake_screen.xeig = fake_screen.yeig = 1;
}

/* A TRGB config on a TBGR screen renders into a sprite made from a mode
   selector that carries the screen's eig factors. A mode change that keeps
   the pixel size but changes the eigs (EX1 EY1 to EX0 EY0) must make the
   sprite again, or it would plot at the old scale. */
static void test_eig_change_selector(void)
{
    EGLConfig cfg;
    EGLContext ctx;
    EGLSurface fs;
    int n;

    eglTerminate(dpy);
    fake_set_screen(640, 480, 0, 5);
    fake_reset_clip();
    eglInitialize(dpy, NULL, NULL);
    cfg = choose(EGL_RISCOS_VISUAL_TRGB, 0, EGL_WINDOW_BIT);
    ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    fs = eglCreateWindowSurface(dpy, cfg, EGL_RISCOS_SCREEN_WINDOW, NULL);
    eglMakeCurrent(dpy, fs, fs, ctx);
    clear(1, 0, 0);
    eglSwapBuffers(dpy, fs);
    n = fake_sprite_creates;
    eglSwapBuffers(dpy, fs);
    CHECK(fake_sprite_creates == n, "same mode: sprite kept");
    fake_screen.xeig = fake_screen.yeig = 0;        /* same 640x480 pixels, EX0 EY0 */
    eglSwapBuffers(dpy, fs);
    eglSwapBuffers(dpy, fs);
    CHECK(fake_sprite_creates == n + 1, "new eig factors: sprite made again (%d)", fake_sprite_creates - n);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, fs);
    eglDestroyContext(dpy, ctx);
    fake_screen.xeig = fake_screen.yeig = 1;
}

static void test_trgb_screen(void)
{
    EGLConfig cfgs[16], cfg;
    EGLContext ctx;
    EGLSurface ws;
    EGLint n, v;
    EGLint a[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };

    eglTerminate(dpy);
    fake_set_screen(640, 480, 1, 5);
    eglInitialize(dpy, NULL, NULL);
    eglChooseConfig(dpy, a, cfgs, 16, &n);
    eglGetConfigAttrib(dpy, cfgs[0], EGL_NATIVE_VISUAL_ID, &v);
    CHECK(v == EGL_RISCOS_VISUAL_TRGB, "TRGB screen: TRGB configs first");
    {
        EGLint d[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_DEPTH_SIZE, 16, EGL_NONE };
        EGLConfig c[16];
        EGLint d0, d1;
        eglChooseConfig(dpy, d, c, 16, &n);
        eglGetConfigAttrib(dpy, c[0], EGL_DEPTH_SIZE, &d0);
        eglGetConfigAttrib(dpy, c[1], EGL_DEPTH_SIZE, &d1);
        CHECK(n == 9 && d0 == 16 && d1 == 16, "sorted by depth before config id (%d)", n);
    }
    cfg = cfgs[0];
    ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    fake_open_window(0x1000, 200, 300, 400, 460, 0, 0);
    ws = eglCreateWindowSurface(dpy, cfg, 0x1000, NULL);
    eglMakeCurrent(dpy, ws, ws, ctx);
    clear(1, 0, 0);
    eglSwapBuffers(dpy, ws);
    CHECK(box_is(100, 250, 100, 80, RED_TRGB), "red on a TRGB screen");

    /* A TBGR config on the TRGB screen: type 6 sprite, converted on plot */
    {
        EGLConfig c2 = choose(EGL_RISCOS_VISUAL_TBGR, 0, EGL_WINDOW_BIT);
        EGLContext x2 = eglCreateContext(dpy, c2, EGL_NO_CONTEXT, NULL);
        EGLSurface w2 = eglCreateWindowSurface(dpy, c2, 0x1000, NULL);
        CHECK(eglMakeCurrent(dpy, w2, w2, x2), "TBGR on TRGB screen");
        clear(0, 0, 1);
        eglSwapBuffers(dpy, w2);
        CHECK(box_is(100, 250, 100, 80, 0x0000FF), "blue after conversion");
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(dpy, w2);
        eglDestroyContext(dpy, x2);
    }
    /* Terminate with nothing current frees everything */
    CHECK(eglTerminate(dpy), "terminate");
    CHECK(!eglMakeCurrent(dpy, ws, ws, ctx) && eglGetError() == EGL_NOT_INITIALIZED, "gone after terminate");
}

/* A desktop of 256 colours (20.3.5-40): the sprite is still true colour, so
   it's plotted through a ColourTrans table; without one RISC OS draws
   nothing and gives no error. A window, one with a render size, and full
   screen. */
static void test_256(void)
{
    static const EGLint rs[] = { EGL_RENDER_WIDTH_RISCOS, 50, EGL_RENDER_HEIGHT_RISCOS, 40, EGL_NONE };
    EGLConfig cfg;
    EGLContext c;
    int i, blank = fake_blank_plots;
    fake_set_screen(640, 480, 0, 3);
    eglInitialize(dpy, NULL, NULL);
    eglBindAPI(EGL_OPENGL_API);
    cfg = choose(EGL_RISCOS_VISUAL_TBGR, 16, EGL_WINDOW_BIT);
    c = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    fake_reset_clip();
    fake_open_window(0x3300, 200, 300, 400, 460, 0, 0);         /* 100x80 at (100, 250) */
    for (i = 0; i < 3; i++) {
        static const char *const names[] = { "a window", "a window with a render size", "full screen" };
        EGLSurface ws = eglCreateWindowSurface(dpy, cfg, i == 2 ? EGL_RISCOS_SCREEN_WINDOW : 0x3300, i == 1 ? rs : NULL);
        CHECK(ws != EGL_NO_SURFACE && eglMakeCurrent(dpy, ws, ws, c), "256 colours, %s", names[i]);
        memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
        clear(0, 0, 1);
        eglSwapBuffers(dpy, ws);
        CHECK(i == 2 ? RGB(fake_screen_pixel(0, 0)) == BLUE_TBGR && RGB(fake_screen_pixel(639, 479)) == BLUE_TBGR
                     : box_is(100, 250, 100, 80, BLUE_TBGR), "    drawn");
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(dpy, ws);
    }
    CHECK(fake_blank_plots == blank, "no plot without a table (%d)", fake_blank_plots - blank);
    eglDestroyContext(dpy, c);
    eglTerminate(dpy);
    fake_set_screen(640, 480, 0, 5);
    fake_reset_clip();
}

/* 16-bit (5:6:5) configs: red in bits 0-4, as sprite type 10 and a C64K
   mode. First in a 16 bpp desktop; plotted pixel for pixel in a 5:6:5
   one, converted in a 32 bpp one; full screen straight into a 5:6:5
   screen; pbuffers, pixmaps and eglCopyBuffers; RISC3D contexts asked
   for a 16-bit colour buffer. */
static void test_565(void)
{
    extern int fake_r3d_16;
    EGLConfig cfgs[16], c565, c32;
    EGLContext ctx, x32;
    EGLSurface ws, ps, ds;
    EGLint n, v, r, g, b, a, bs;
    EGLint gl[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
    EGLint want565[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_RED_SIZE, 5, EGL_GREEN_SIZE, 6,
                         EGL_BLUE_SIZE, 5, EGL_NONE };
    EGLint want8[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_RED_SIZE, 8, EGL_NONE };
    EGLint fmt[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_MATCH_FORMAT_KHR, EGL_FORMAT_RGB_565_KHR, EGL_NONE };
    int plots, scaled, plots16;

    /* a 32 bpp desktop: 8888 first, even when 5/6/5 is asked for */
    fake_set_screen(640, 480, 0, 5);
    eglInitialize(dpy, NULL, NULL);
    eglChooseConfig(dpy, want565, cfgs, 16, &n);
    eglGetConfigAttrib(dpy, cfgs[0], EGL_BUFFER_SIZE, &bs);
    CHECK(n == 12 && bs == 32, "32 bpp desktop: 5/6/5 asked for, 8888 first (%d configs, %d bits)", n, bs);
    eglChooseConfig(dpy, fmt, cfgs, 16, &n);
    eglGetConfigAttrib(dpy, cfgs[0], EGL_RED_SIZE, &r);
    eglGetConfigAttrib(dpy, cfgs[0], EGL_GREEN_SIZE, &g);
    eglGetConfigAttrib(dpy, cfgs[0], EGL_BLUE_SIZE, &b);
    eglGetConfigAttrib(dpy, cfgs[0], EGL_ALPHA_SIZE, &a);
    eglGetConfigAttrib(dpy, cfgs[0], EGL_BUFFER_SIZE, &bs);
    eglGetConfigAttrib(dpy, cfgs[0], EGL_NATIVE_VISUAL_ID, &v);
    CHECK(n == 4 && r == 5 && g == 6 && b == 5 && a == 0 && bs == 16 && v == EGL_RISCOS_VISUAL_565,
          "EGL_FORMAT_RGB_565_KHR: 4 configs, 5/6/5/0, 16 bits, visual &80 (%d: %d %d %d %d %d &%X)",
          n, r, g, b, a, bs, v);
    eglTerminate(dpy);

    /* a 5:6:5 desktop: 5:6:5 first, unless more is asked for */
    fake_set_screen(640, 480, 2, 4);
    eglInitialize(dpy, NULL, NULL);
    eglChooseConfig(dpy, gl, cfgs, 16, &n);
    eglGetConfigAttrib(dpy, cfgs[0], EGL_BUFFER_SIZE, &bs);
    CHECK(bs == 16, "16 bpp desktop: 5:6:5 first (%d bits)", bs);
    eglChooseConfig(dpy, want565, cfgs, 16, &n);
    eglGetConfigAttrib(dpy, cfgs[0], EGL_BUFFER_SIZE, &bs);
    CHECK(bs == 16, "and when 5/6/5 is asked for (%d bits)", bs);
    eglChooseConfig(dpy, want8, cfgs, 16, &n);
    eglGetConfigAttrib(dpy, cfgs[0], EGL_BUFFER_SIZE, &bs);
    CHECK(n == 8 && bs == 32, "red 8 asked for: 8888 only (%d, %d bits)", n, bs);

    c565 = choose(EGL_RISCOS_VISUAL_565, 16, EGL_WINDOW_BIT);
    c32 = choose(EGL_RISCOS_VISUAL_TBGR, 16, EGL_WINDOW_BIT);
    ctx = eglCreateContext(dpy, c565, EGL_NO_CONTEXT, NULL);
    CHECK(ctx != EGL_NO_CONTEXT, "5:6:5 context (software)");
    fake_open_window(0x1000, 200, 300, 400, 460, 0, 0);     /* 100x80 at (100, 250) */
    ws = eglCreateWindowSurface(dpy, c565, 0x1000, NULL);
    CHECK(ws != EGL_NO_SURFACE && eglMakeCurrent(dpy, ws, ws, ctx), "5:6:5 window surface current");
    {
        GLint rb = 0, gb = 0, bb = 0;
        glGetIntegerv(GL_RED_BITS, &rb); glGetIntegerv(GL_GREEN_BITS, &gb); glGetIntegerv(GL_BLUE_BITS, &bb);
        CHECK(rb == 5 && gb == 6 && bb == 5, "GL sees 5/6/5 (%d %d %d)", rb, gb, bb);
    }
    plots = fake_plots; scaled = fake_scaled_plots; plots16 = fake_plots_16;
    clear(0, 0, 1);
    eglSwapBuffers(dpy, ws);
    CHECK(box_is(100, 250, 100, 80, BLUE_TBGR), "blue on the 5:6:5 screen");
    CHECK(fake_plots_16 > plots16 && fake_scaled_plots == scaled,
          "a 5:6:5 sprite, plotted pixel for pixel (%d plots, %d scaled)", fake_plots - plots, fake_scaled_plots - scaled);
    clear(1, 1, 0);
    eglSwapBuffers(dpy, ws);
    CHECK(box_is(100, 250, 100, 80, 0x00FFFF), "yellow too (red in the low bits)");
    {
        /* context and surface must match: a 32-bit one is EGL_BAD_MATCH */
        x32 = eglCreateContext(dpy, c32, EGL_NO_CONTEXT, NULL);
        CHECK(!eglMakeCurrent(dpy, ws, ws, x32) && eglGetError() == EGL_BAD_MATCH,
              "8888 context, 5:6:5 surface: EGL_BAD_MATCH");
        eglMakeCurrent(dpy, ws, ws, ctx);
    }

    /* the same surface in a 32 bpp desktop: converted on plot */
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    fake_set_screen(640, 480, 0, 5);
    fake_reset_clip();
    eglMakeCurrent(dpy, ws, ws, ctx);
    scaled = fake_scaled_plots;
    clear(0, 1, 0);
    eglSwapBuffers(dpy, ws);
    CHECK(box_is(100, 250, 100, 80, 0x00FF00) && fake_scaled_plots > scaled,
          "in a 32 bpp desktop: converted (OS_SpriteOp 52)");
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, ws);

    /* full screen, straight into a 5:6:5 screen's memory */
    fake_set_screen(640, 480, 2, 4);
    fake_reset_clip();
    {
        EGLint sb[] = { EGL_RENDER_BUFFER, EGL_SINGLE_BUFFER, EGL_NONE };
        ds = eglCreateWindowSurface(dpy, c565, EGL_RISCOS_SCREEN_WINDOW, sb);
        CHECK(ds != EGL_NO_SURFACE && eglMakeCurrent(dpy, ds, ds, ctx), "5:6:5 full screen, single buffered");
        plots = fake_plots;
        clear(1, 0, 0);
        glFinish();
        CHECK(RGB(fake_screen_pixel(0, 0)) == 0x0000FF && RGB(fake_screen_pixel(639, 479)) == 0x0000FF &&
              fake_plots == plots, "drawn straight into screen memory, 2 bytes a pixel (&%06X)",
              RGB(fake_screen_pixel(639, 479)));
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(dpy, ds);
    }

    /* a pbuffer, and eglCopyBuffers into a 32 bpp and a 5:6:5 pixmap */
    {
        EGLConfig pc = choose(EGL_RISCOS_VISUAL_565, 16, EGL_PBUFFER_BIT);
        EGLint pa[] = { EGL_WIDTH, 7, EGL_HEIGHT, 5, EGL_NONE };
        int *s32 = make_sprite(7, 5, 0), *area16, *s16;
        unsigned char px[4];
        ps = eglCreatePbufferSurface(dpy, pc, pa);
        CHECK(ps != EGL_NO_SURFACE && eglMakeCurrent(dpy, ps, ps, ctx), "5:6:5 pbuffer (7x5: odd rows)");
        clear(0, 1, 1);
        glReadPixels(6, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        CHECK(px[0] == 0 && px[1] == 255 && px[2] == 255, "pbuffer reads back cyan (%d %d %d)", px[0], px[1], px[2]);
        CHECK(eglCopyBuffers(dpy, ps, (EGLNativePixmapType) s32) &&
              RGB(((unsigned *) ((char *) s32 + s32[8]))[6 + 4 * 7]) == 0xFFFF00,
              "copied into a 32 bpp sprite (&%06X)", RGB(((unsigned *) ((char *) s32 + s32[8]))[6 + 4 * 7]));
        /* a 7x5 5:6:5 sprite: rows of 4 words (8 pixels, the last unused) */
        area16 = (int *) calloc(1, 16 + 44 + 16 * 5 + 16);
        area16[0] = 16 + 44 + 16 * 5 + 16; area16[2] = 16; area16[3] = 16;
        {
            _kernel_swi_regs rr;
            rr.r[0] = 256 + 15; rr.r[1] = (int) (long) area16; rr.r[2] = (int) (long) "p16"; rr.r[3] = 0;
            rr.r[4] = 7; rr.r[5] = 5; rr.r[6] = 1 | (90 << 1) | (90 << 14) | (10 << 27);
            _kernel_swi(0x2E /* OS_SpriteOp */, &rr, &rr);
        }
        s16 = area16 + 4;
        CHECK(s16[7] == 15 && s16[4] == 3, "fake: a 7-wide 5:6:5 sprite is 4 words a row");
        CHECK(eglCopyBuffers(dpy, ps, (EGLNativePixmapType) s16) &&
              ((unsigned short *) ((char *) s16 + s16[8]))[6 + 4 * 8] == 0xFFE0,
              "copied into a 5:6:5 sprite as it is (&%04X)", ((unsigned short *) ((char *) s16 + s16[8]))[6 + 4 * 8]);
        {
            /* and a pixmap surface on it */
            EGLConfig xc = choose(EGL_RISCOS_VISUAL_565, 0, EGL_PIXMAP_BIT);
            EGLContext x0 = eglCreateContext(dpy, xc, EGL_NO_CONTEXT, NULL);
            EGLSurface xs = eglCreatePixmapSurface(dpy, xc, (EGLNativePixmapType) s16, NULL);
            CHECK(xs != EGL_NO_SURFACE && eglMakeCurrent(dpy, xs, xs, x0), "pixmap surface on a 5:6:5 sprite");
            clear(1, 0, 0);
            glFinish();
            CHECK(((unsigned short *) ((char *) s16 + s16[8]))[6 + 4 * 8] == 0x001F &&
                  ((unsigned short *) ((char *) s16 + s16[8]))[0] == 0x001F,
                  "drawn into it, rows 8 pixels apart (&%04X)", ((unsigned short *) ((char *) s16 + s16[8]))[6 + 4 * 8]);
            eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            eglDestroySurface(dpy, xs);
            eglDestroyContext(dpy, x0);
        }
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(dpy, ps);
        free(area16);
    }

    /* RISC3D: a 5:6:5 config asks the GPU library for a 16-bit colour
       buffer; its frame is read back into the 5:6:5 sprite */
    {
        extern int fake_r3d_present;
        EGLContext r;
        int before = fake_r3d_16;
        fake_r3d_on = 1;
        fake_r3d_present = 1;           /* (r3d_in_program: the GPU library) */
        r = eglCreateContext(dpy, c565, EGL_NO_CONTEXT, NULL);
        CHECK(r != EGL_NO_CONTEXT && fake_r3d_16 == before + 1, "GPU library: a 16-bit colour buffer asked for");
        fake_r3d_present = 0;           /* (no present: read back) */
        ws = eglCreateWindowSurface(dpy, c565, 0x1000, NULL);
        eglMakeCurrent(dpy, ws, ws, r);
        clear(1, 0, 1);
        eglSwapBuffers(dpy, ws);
        CHECK(box_is(100, 250, 100, 80, 0xFF00FF), "its frame read back into 5:6:5 and plotted");
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(dpy, ws);
        eglDestroyContext(dpy, r);
        fake_r3d_on = 0;
    }
    eglDestroyContext(dpy, ctx);
    eglDestroyContext(dpy, x32);
    eglTerminate(dpy);
    fake_set_screen(640, 480, 0, 5);
    fake_reset_clip();
}

/* ------------------------------------------------------------------ */
/* Extensions                                                          */

static int dbg_calls;
static EGLenum dbg_error;
static const char *dbg_command;
static EGLint dbg_type;
static EGLLabelKHR dbg_thread, dbg_object;

static void EGLAPIENTRY dbg_cb(EGLenum error, const char *command, EGLint messageType,
                               EGLLabelKHR threadLabel, EGLLabelKHR objectLabel,
                               const char *message)
{
    (void) message;
    dbg_calls++;
    dbg_error = error;
    dbg_command = command;
    dbg_type = messageType;
    dbg_thread = threadLabel;
    dbg_object = objectLabel;
}

static void wipe(void)
{
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
}

static void test_client_and_platform(void)
{
    const char *s;
    int handle = 0x1000;
    EGLConfig cfg = choose(EGL_RISCOS_VISUAL_TBGR, 0, EGL_WINDOW_BIT);
    EGLSurface ws, ps;
    EGLint w = 0;
    int *spr = make_sprite(8, 8, 0);

    s = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
    CHECK(s && strstr(s, "EGL_EXT_platform_base") && strstr(s, "EGL_KHR_debug") &&
          strstr(s, "EGL_RISCOS_platform_wimp") && eglGetError() == EGL_SUCCESS, "client extensions");
    CHECK(eglQueryString(EGL_NO_DISPLAY, EGL_VENDOR) == NULL && eglGetError() == EGL_BAD_DISPLAY,
          "other strings need a display");
    s = eglQueryString(dpy, EGL_EXTENSIONS);
    CHECK(s && strstr(s, "EGL_KHR_fence_sync") && strstr(s, "EGL_KHR_surfaceless_context") &&
          !strstr(s, "EGL_EXT_platform_base"), "display extensions, without the client ones");

    CHECK(eglGetPlatformDisplayEXT(EGL_PLATFORM_RISCOS, NULL, NULL) == dpy, "platform display");
    CHECK(eglGetPlatformDisplayEXT(0x31DD /* EGL_PLATFORM_SURFACELESS_MESA */, NULL, NULL) == dpy &&
          strstr(eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS), "EGL_MESA_platform_surfaceless"),
          "the surfaceless platform is the same display");
    CHECK(eglGetPlatformDisplayEXT(EGL_PLATFORM_X11_KHR, NULL, NULL) == EGL_NO_DISPLAY &&
          eglGetError() == EGL_BAD_PARAMETER, "other platform refused");
    CHECK(eglGetPlatformDisplayEXT(EGL_PLATFORM_RISCOS, &handle, NULL) == EGL_NO_DISPLAY &&
          eglGetError() == EGL_BAD_PARAMETER, "non-default native display refused");

    fake_open_window(0x1000, 200, 300, 400, 460, 0, 0);
    ws = eglCreatePlatformWindowSurfaceEXT(dpy, cfg, &handle, NULL);
    eglQuerySurface(dpy, ws, EGL_WIDTH, &w);
    CHECK(ws != EGL_NO_SURFACE && w == 100, "platform window surface (width %d)", w);
    CHECK(eglCreatePlatformWindowSurfaceEXT(dpy, cfg, NULL, NULL) == EGL_NO_SURFACE &&
          eglGetError() == EGL_BAD_NATIVE_WINDOW, "NULL native window refused");
    ps = eglCreatePlatformPixmapSurfaceEXT(dpy, cfg, spr, NULL);
    CHECK(ps != EGL_NO_SURFACE, "platform pixmap surface");
    eglDestroySurface(dpy, ws);
    eglDestroySurface(dpy, ps);
    free(spr - 4);

    CHECK(eglGetProcAddress("eglCreateSyncKHR") == (__eglMustCastToProperFunctionPointerType) eglCreateSyncKHR &&
          eglGetProcAddress("eglSwapBuffersWithDamageKHR") != NULL &&
          eglGetProcAddress("eglLockSurfaceKHR") != NULL &&
          eglGetProcAddress("eglDebugMessageControlKHR") != NULL &&
          eglGetProcAddress("eglGetPlatformDisplayEXT") != NULL, "extension functions by name");
}

static void test_surfaceless_and_sync(void)
{
    EGLConfig cfg = choose(EGL_RISCOS_VISUAL_TBGR, 24, EGL_PBUFFER_BIT);
    EGLint pa[] = { EGL_WIDTH, 64, EGL_HEIGHT, 32, EGL_NONE };
    EGLint none_attr[] = { EGL_CONTEXT_RELEASE_BEHAVIOR_KHR, EGL_CONTEXT_RELEASE_BEHAVIOR_NONE_KHR, EGL_NONE };
    EGLint bad_rel[] = { EGL_CONTEXT_RELEASE_BEHAVIOR_KHR, 7, EGL_NONE };
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL), ctx2;
    EGLSurface pb = eglCreatePbufferSurface(dpy, cfg, pa);
    EGLSyncKHR f, r;
    EGLint v;
    GLint vp[4];

    /* surfaceless */
    CHECK(eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx), "surfaceless make current");
    CHECK(eglGetCurrentContext() == ctx && eglGetCurrentSurface(EGL_DRAW) == EGL_NO_SURFACE,
          "context current, no surface");
    CHECK(glGetString(GL_VERSION) != NULL, "GL usable without a surface");
    CHECK(!eglMakeCurrent(dpy, pb, EGL_NO_SURFACE, ctx) && eglGetError() == EGL_BAD_MATCH,
          "only one surface: BAD_MATCH");
    CHECK(eglMakeCurrent(dpy, pb, pb, ctx), "then with a surface");
    glGetIntegerv(GL_VIEWPORT, vp);
    CHECK(vp[2] == 64 && vp[3] == 32, "viewport = surface after surfaceless start (%dx%d)", vp[2], vp[3]);

    /* flush control */
    ctx2 = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, none_attr);
    CHECK(ctx2 != EGL_NO_CONTEXT, "release behaviour NONE accepted");
    CHECK(eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, bad_rel) == EGL_NO_CONTEXT &&
          eglGetError() == EGL_BAD_ATTRIBUTE, "bad release behaviour refused");
    CHECK(eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx2) &&
          eglMakeCurrent(dpy, pb, pb, ctx), "switch between them");

    /* fence */
    f = eglCreateSyncKHR(dpy, EGL_SYNC_FENCE_KHR, NULL);
    CHECK(f != EGL_NO_SYNC_KHR, "fence");
    CHECK(eglGetSyncAttribKHR(dpy, f, EGL_SYNC_STATUS_KHR, &v) && v == EGL_SIGNALED_KHR, "fence signalled");
    CHECK(eglGetSyncAttribKHR(dpy, f, EGL_SYNC_TYPE_KHR, &v) && v == EGL_SYNC_FENCE_KHR, "fence type");
    CHECK(eglGetSyncAttribKHR(dpy, f, EGL_SYNC_CONDITION_KHR, &v) &&
          v == EGL_SYNC_PRIOR_COMMANDS_COMPLETE_KHR, "fence condition");
    CHECK(eglClientWaitSyncKHR(dpy, f, EGL_SYNC_FLUSH_COMMANDS_BIT_KHR, EGL_FOREVER_KHR) ==
          EGL_CONDITION_SATISFIED_KHR, "wait on fence");
    CHECK(!eglSignalSyncKHR(dpy, f, EGL_UNSIGNALED_KHR) && eglGetError() == EGL_BAD_MATCH,
          "can't signal a fence");
    CHECK(eglWaitSyncKHR(dpy, f, 0) == EGL_TRUE, "server wait");
    CHECK(eglWaitSyncKHR(dpy, f, 1) == EGL_FALSE && eglGetError() == EGL_BAD_PARAMETER, "server wait flags");
    CHECK(eglDestroySyncKHR(dpy, f), "destroy fence");
    CHECK(!eglGetSyncAttribKHR(dpy, f, EGL_SYNC_STATUS_KHR, &v) && eglGetError() == EGL_BAD_PARAMETER,
          "destroyed sync");
    {
        EGLint a[] = { EGL_SYNC_STATUS_KHR, EGL_SIGNALED_KHR, EGL_NONE };
        CHECK(eglCreateSyncKHR(dpy, EGL_SYNC_FENCE_KHR, a) == EGL_NO_SYNC_KHR &&
              eglGetError() == EGL_BAD_ATTRIBUTE, "fence attributes refused");
    }
    CHECK(eglCreateSyncKHR(dpy, 0x1234, NULL) == EGL_NO_SYNC_KHR && eglGetError() == EGL_BAD_ATTRIBUTE,
          "unknown sync type");

    /* reusable */
    r = eglCreateSyncKHR(dpy, EGL_SYNC_REUSABLE_KHR, NULL);
    CHECK(r != EGL_NO_SYNC_KHR && eglGetSyncAttribKHR(dpy, r, EGL_SYNC_STATUS_KHR, &v) &&
          v == EGL_UNSIGNALED_KHR, "reusable starts unsignalled");
    CHECK(eglClientWaitSyncKHR(dpy, r, 0, 1000000) == EGL_TIMEOUT_EXPIRED_KHR, "wait times out");
    CHECK(!eglGetSyncAttribKHR(dpy, r, EGL_SYNC_CONDITION_KHR, &v) && eglGetError() == EGL_BAD_ATTRIBUTE,
          "no condition on a reusable sync");
    CHECK(!eglSignalSyncKHR(dpy, r, 0x1234) && eglGetError() == EGL_BAD_PARAMETER, "bad signal mode");
    CHECK(eglSignalSyncKHR(dpy, r, EGL_SIGNALED_KHR) &&
          eglClientWaitSyncKHR(dpy, r, 0, 0) == EGL_CONDITION_SATISFIED_KHR, "signalled: satisfied");

    /* fences need a current context */
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    CHECK(eglCreateSyncKHR(dpy, EGL_SYNC_FENCE_KHR, NULL) == EGL_NO_SYNC_KHR &&
          eglGetError() == EGL_BAD_MATCH, "fence without context");
    CHECK(eglWaitSyncKHR(dpy, r, 0) == EGL_FALSE && eglGetError() == EGL_BAD_MATCH,
          "server wait without context");
    /* r left for eglTerminate to free */
    eglDestroySurface(dpy, pb);
    eglDestroyContext(dpy, ctx);
    eglDestroyContext(dpy, ctx2);

    {
        /* (20.3.5-27) a GPU context's fence is the GPU's: made without
           glFinish, waited for only when asked */
        extern int fake_r3d_on, fake_r3d_finishes, fake_gpu_fence_done, fake_gpu_fences,
            fake_gpu_fence_waits, fake_gpu_fences_destroyed;
        extern unsigned long long fake_gpu_fence_last_timeout;
        EGLContext g;
        EGLSurface gpb;
        EGLSyncKHR gf;
        int fin, made, waits, gone;
        eglBindAPI(EGL_OPENGL_ES_API);
        fake_r3d_on = 1;
        g = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
        gpb = eglCreatePbufferSurface(dpy, cfg, pa);
        CHECK(g != EGL_NO_CONTEXT && eglMakeCurrent(dpy, gpb, gpb, g), "GPU context for fences");
        fin = fake_r3d_finishes; made = fake_gpu_fences; waits = fake_gpu_fence_waits;
        gone = fake_gpu_fences_destroyed;
        fake_gpu_fence_done = 0;
        gf = eglCreateSyncKHR(dpy, EGL_SYNC_FENCE_KHR, NULL);
        CHECK(gf != EGL_NO_SYNC_KHR && fake_gpu_fences == made + 1 && fake_r3d_finishes == fin,
              "GPU fence made without a glFinish");
        CHECK(eglGetSyncAttribKHR(dpy, gf, EGL_SYNC_STATUS_KHR, &v) && v == EGL_UNSIGNALED_KHR &&
              fake_gpu_fence_last_timeout == 0, "unsignalled while the GPU works (asked, not waited)");
        waits = fake_gpu_fence_waits;
        CHECK(eglGetSyncAttribKHR(dpy, gf, EGL_SYNC_GPU_FENCE_RISCOS, &v) && (unsigned) v == 0x8000002Au &&
              fake_gpu_fence_waits == waits, "EGL_SYNC_GPU_FENCE_RISCOS: the GPU module's number, not waited for");
        CHECK(eglClientWaitSyncKHR(dpy, gf, 0, 1000) == EGL_TIMEOUT_EXPIRED_KHR &&
              fake_gpu_fence_last_timeout == 1000, "a timed wait passes its timeout on");
        CHECK(eglClientWaitSyncKHR(dpy, gf, 0, EGL_FOREVER_KHR) == EGL_CONDITION_SATISFIED_KHR &&
              fake_gpu_fences_destroyed == gone + 1, "wait for ever: satisfied, the GPU fence let go");
        CHECK(eglGetSyncAttribKHR(dpy, gf, EGL_SYNC_STATUS_KHR, &v) && v == EGL_SIGNALED_KHR,
              "then signalled");
        CHECK(eglGetSyncAttribKHR(dpy, gf, EGL_SYNC_GPU_FENCE_RISCOS, &v) && v == 0,
              "EGL_SYNC_GPU_FENCE_RISCOS once signalled: 0");
        waits = fake_gpu_fence_waits;
        CHECK(eglClientWaitSyncKHR(dpy, gf, 0, EGL_FOREVER_KHR) == EGL_CONDITION_SATISFIED_KHR &&
              fake_gpu_fence_waits == waits, "a signalled fence isn't waited for again");
        CHECK(eglDestroySyncKHR(dpy, gf), "destroy it");
        gone = fake_gpu_fences_destroyed;
        gf = eglCreateSyncKHR(dpy, EGL_SYNC_FENCE_KHR, NULL);
        CHECK(eglWaitSyncKHR(dpy, gf, 0) && eglGetSyncAttribKHR(dpy, gf, EGL_SYNC_STATUS_KHR, &v) &&
              v == EGL_SIGNALED_KHR, "server wait: done after");
        gf = eglCreateSyncKHR(dpy, EGL_SYNC_FENCE_KHR, NULL);
        CHECK(eglDestroySyncKHR(dpy, gf) && fake_gpu_fences_destroyed == gone + 2,
              "destroyed unsignalled: its GPU fence let go");
        fake_gpu_fence_done = 1;
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(dpy, gpb);
        eglDestroyContext(dpy, g);
        fake_r3d_on = 0;
        eglBindAPI(EGL_OPENGL_API);
    }
}

static void test_damage(void)
{
    EGLConfig cfg = choose(EGL_RISCOS_VISUAL_TBGR, 0, EGL_WINDOW_BIT);
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    EGLSurface ws, other, fs;
    EGLint age = -1, calls;
    EGLint r1[] = { 10, 10, 20, 20 };
    EGLint r2[] = { 0, 0, 5, 5, 95, 75, 5, 5 };
    EGLint big[4 * 20];
    int i;

    fake_open_window(0x1000, 200, 300, 400, 460, 0, 0);    /* 100x80 at pixel (100, 250) */
    ws = eglCreateWindowSurface(dpy, cfg, 0x1000, NULL);
    other = eglCreateWindowSurface(dpy, cfg, 0x1000, NULL);
    eglMakeCurrent(dpy, ws, ws, ctx);
    CHECK(!eglQuerySurface(dpy, other, EGL_BUFFER_AGE_EXT, &age) && eglGetError() == EGL_BAD_SURFACE,
          "age only of the current surface");
    CHECK(!eglSetDamageRegionKHR(dpy, ws, r1, 1) && eglGetError() == EGL_BAD_ACCESS,
          "damage region needs the age asked for first");
    CHECK(eglQuerySurface(dpy, ws, EGL_BUFFER_AGE_EXT, &age) && age == 0, "new buffer: age 0 (%d)", age);
    clear(0, 0, 1);
    eglSwapBuffers(dpy, ws);
    CHECK(eglQuerySurface(dpy, ws, EGL_BUFFER_AGE_EXT, &age) && age == 1, "after a swap: age 1 (%d)", age);

    /* one damaged rectangle, 10,10 20x20 from the bottom left: screen
       pixels x 110..129, rows 250+80-30 = 300..319 */
    wipe();
    clear(1, 0, 0);
    calls = fake_update_calls;
    CHECK(eglSwapBuffersWithDamageKHR(dpy, ws, r1, 1), "swap with damage");
    CHECK(box_is(110, 300, 20, 20, RED_TBGR), "damaged part shown");
    CHECK(RGB(fake_screen_pixel(109, 300)) == 0 && RGB(fake_screen_pixel(110, 299)) == 0 &&
          RGB(fake_screen_pixel(130, 319)) == 0 && RGB(fake_screen_pixel(110, 320)) == 0 &&
          RGB(fake_screen_pixel(100, 250)) == 0, "nothing else");
    CHECK(fake_update_calls == calls + 1, "one UpdateWindow");

    /* two rectangles in opposite corners, one clipped by the surface edge */
    wipe();
    clear(0, 1, 0);
    calls = fake_update_calls;
    CHECK(eglSwapBuffersWithDamageEXT(dpy, ws, r2, 2), "EXT swap with damage");
    CHECK(box_is(100, 325, 5, 5, GREEN) && box_is(195, 250, 5, 5, GREEN) &&
          RGB(fake_screen_pixel(150, 290)) == 0 && fake_update_calls == calls + 2, "two corners, two updates");
    CHECK(!eglSwapBuffersWithDamageKHR(dpy, ws, r1, -1) && eglGetError() == EGL_BAD_PARAMETER,
          "negative count refused");

    /* more than 16: their bounding box */
    for (i = 0; i < 20; i++) {
        big[i * 4] = 10 + i; big[i * 4 + 1] = 10; big[i * 4 + 2] = 1; big[i * 4 + 3] = 1;
    }
    wipe();
    calls = fake_update_calls;
    eglSwapBuffersWithDamageKHR(dpy, ws, big, 20);
    CHECK(fake_update_calls == calls + 1 && box_is(110, 319, 20, 1, GREEN), "many rectangles: one box");

    /* n = 0: all of it */
    wipe();
    eglSwapBuffersWithDamageKHR(dpy, ws, NULL, 0);
    CHECK(box_is(100, 250, 100, 80, GREEN), "no rectangles = whole surface");

    /* partial update: the damage region set for the frame is what's shown */
    eglQuerySurface(dpy, ws, EGL_BUFFER_AGE_EXT, &age);
    CHECK(eglSetDamageRegionKHR(dpy, ws, r1, 1), "set damage region");
    CHECK(!eglSetDamageRegionKHR(dpy, ws, r1, 1) && eglGetError() == EGL_BAD_ACCESS, "only once a frame");
    CHECK(!eglSetDamageRegionKHR(dpy, other, r1, 1) && eglGetError() == EGL_BAD_MATCH,
          "only on the current surface");
    wipe();
    clear(1, 1, 1);
    eglSwapBuffers(dpy, ws);
    CHECK(box_is(110, 300, 20, 20, 0xFFFFFF) && RGB(fake_screen_pixel(100, 250)) == 0,
          "plain swap shows the damage region");
    CHECK(!eglSetDamageRegionKHR(dpy, ws, r1, 1) && eglGetError() == EGL_BAD_ACCESS,
          "age must be asked again each frame");
    wipe();
    eglSwapBuffers(dpy, ws);
    CHECK(box_is(100, 250, 100, 80, 0xFFFFFF), "next frame: whole surface again");

    /* resize: new buffer, age 0 */
    fake_open_window(0x1000, 200, 300, 500, 420, 0, 0);
    eglSwapBuffers(dpy, ws);
    CHECK(eglQuerySurface(dpy, ws, EGL_BUFFER_AGE_EXT, &age) && age == 0, "resized: age 0 (%d)", age);
    fake_open_window(0x1000, 200, 300, 400, 460, 0, 0);

    /* full screen sprite: the damaged part only, after the vsync wait */
    fs = eglCreateWindowSurface(dpy, cfg, EGL_RISCOS_SCREEN_WINDOW, NULL);
    eglMakeCurrent(dpy, fs, fs, ctx);
    glViewport(0, 0, 640, 480);
    clear(0, 1, 0);
    eglSwapBuffers(dpy, fs);
    wipe();
    clear(1, 0, 0);
    fake_vsyncs = 0;
    {
        EGLint r[] = { 0, 0, 10, 10 };
        eglSwapBuffersWithDamageKHR(dpy, fs, r, 1);
    }
    CHECK(box_is(0, 470, 10, 10, RED_TBGR) && RGB(fake_screen_pixel(0, 469)) == 0 &&
          RGB(fake_screen_pixel(10, 479)) == 0 && fake_vsyncs == 1, "full screen: bottom left corner only");
    eglSwapBuffers(dpy, fs);
    CHECK(box_is(0, 0, 640, 480, RED_TBGR), "graphics window restored afterwards");

    /* screen banks: age = banks once each has been drawn */
    eglMakeCurrent(dpy, ws, ws, ctx);
    eglDestroySurface(dpy, fs);
    {
        EGLint b3[] = { EGL_SCREEN_BANKS_RISCOS, 3, EGL_NONE };
        EGLint ages[4];
        fake_screen.da_max = 3 * 640 * 480 * 4;
        fs = eglCreateWindowSurface(dpy, cfg, EGL_RISCOS_SCREEN_WINDOW, b3);
        eglMakeCurrent(dpy, fs, fs, ctx);
        for (i = 0; i < 4; i++) {
            eglQuerySurface(dpy, fs, EGL_BUFFER_AGE_EXT, &ages[i]);
            eglSwapBuffers(dpy, fs);
        }
        CHECK(ages[0] == 0 && ages[1] == 0 && ages[2] == 0 && ages[3] == 3,
              "3 banks: ages 0 0 0 3 (%d %d %d %d)", ages[0], ages[1], ages[2], ages[3]);
        eglMakeCurrent(dpy, ws, ws, ctx);
        eglDestroySurface(dpy, fs);
        fake_screen.da_size = fake_screen.da_max = 640 * 480 * 4;
    }

    /* pbuffers have no history */
    {
        EGLint pa[] = { EGL_WIDTH, 8, EGL_HEIGHT, 8, EGL_NONE };
        EGLSurface pb = eglCreatePbufferSurface(dpy, cfg, pa);
        eglMakeCurrent(dpy, pb, pb, ctx);
        eglSwapBuffers(dpy, pb);
        CHECK(eglQuerySurface(dpy, pb, EGL_BUFFER_AGE_EXT, &age) && age == 0, "pbuffer age 0");
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(dpy, pb);
    }
    eglDestroySurface(dpy, ws);
    eglDestroySurface(dpy, other);
    eglDestroyContext(dpy, ctx);
}

/* RISC3D's stats panel (risc3d/lib/r3d_hud.c) in a software window's
   frame: shown on the screen, top left, and not left in the surface's
   pixels, which a program may keep between frames */
static const char *hud_var;
static const char *hud_variable(void) { return hud_var; }

static void test_hud(void)
{
    struct r3d_hud_source src = { 0 };
    EGLConfig cfg = choose(EGL_RISCOS_VISUAL_TBGR, 0, EGL_WINDOW_BIT);
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    EGLSurface ws;
    EGLint r1[] = { 300, 10, 20, 20 };
    unsigned char px[4];
    int calls;

    src.variable = hud_variable;
    hud_var = "on";
    r3d_hud_source(&src);
    fake_open_window(0x1300, 100, 200, 820, 600, 0, 0);   /* 360x200 at pixel (50, 180) */
    ws = eglCreateWindowSurface(dpy, cfg, 0x1300, NULL);
    eglMakeCurrent(dpy, ws, ws, ctx);
    wipe();
    clear(0, 1, 0);
    eglSwapBuffers(dpy, ws);
    CHECK(RGB(fake_screen_pixel(50 + 8 + 40, 180 + 8 + 40)) != GREEN, "panel shown at the top left");
    CHECK(RGB(fake_screen_pixel(50 + 350, 180 + 190)) == GREEN, "the rest of the frame as drawn");
    glReadPixels(8 + 40, 200 - 1 - (8 + 40), 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(px[0] == 0 && px[1] == 255 && px[2] == 0, "the surface's pixels put back (%d,%d,%d)", px[0], px[1], px[2]);

    /* a swap with damage elsewhere: the whole frame shown, so the panel too */
    wipe();
    calls = fake_update_calls;
    CHECK(eglSwapBuffersWithDamageKHR(dpy, ws, r1, 1), "swap with damage, panel on");
    CHECK(RGB(fake_screen_pixel(50 + 8 + 40, 180 + 8 + 40)) != GREEN &&
          RGB(fake_screen_pixel(50 + 350, 180 + 190)) == GREEN, "all of it shown, panel included");

    /* off: as before */
    hud_var = "off";
    r3d_hud_source(&src);
    wipe();
    eglSwapBuffers(dpy, ws);
    CHECK(RGB(fake_screen_pixel(50 + 8 + 40, 180 + 8 + 40)) == GREEN, "off: no panel");
    (void) calls;

    hud_var = NULL;
    r3d_hud_source(&src);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, ws);
    eglDestroyContext(dpy, ctx);
}

static void test_lock(void)
{
    EGLConfig cfgs[16], cfg = choose(EGL_RISCOS_VISUAL_TBGR, 0, EGL_WINDOW_BIT);
    EGLConfig trgb = choose(EGL_RISCOS_VISUAL_TRGB, 0, EGL_WINDOW_BIT);
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    EGLSurface ws, ls;
    EGLint n, v, pitch = 0, ptr = 0;
    EGLAttribKHR p64 = 0;
    int x, y;

    eglGetConfigAttrib(dpy, cfg, EGL_SURFACE_TYPE, &v);
    CHECK(v & EGL_LOCK_SURFACE_BIT_KHR, "configs are lockable");
    eglGetConfigAttrib(dpy, cfg, EGL_MATCH_FORMAT_KHR, &v);
    CHECK(v == EGL_FORMAT_RGBA_8888_KHR, "TBGR format RGBA_8888");
    eglGetConfigAttrib(dpy, trgb, EGL_MATCH_FORMAT_KHR, &v);
    CHECK(v == EGL_FORMAT_RGBA_8888_EXACT_KHR, "TRGB format RGBA_8888_EXACT (B,G,R,A bytes)");
    {
        EGLint a[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_MATCH_FORMAT_KHR, EGL_FORMAT_RGBA_8888_EXACT_KHR, EGL_NONE };
        EGLint b[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_MATCH_FORMAT_KHR, EGL_FORMAT_RGBA_8888_KHR, EGL_NONE };
        EGLint c[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_MATCH_FORMAT_KHR, EGL_NONE, EGL_NONE };
        EGLint e = 0, f = 0, g = 0;
        eglChooseConfig(dpy, a, cfgs, 16, &e);
        eglChooseConfig(dpy, b, cfgs, 16, &f);
        eglChooseConfig(dpy, c, cfgs, 16, &g);
        CHECK(e == 4 && f == 8 && g == 0, "MATCH_FORMAT: exact 4, 8888 8, none 0 (%d %d %d)", e, f, g);
    }

    fake_open_window(0x1000, 200, 300, 400, 460, 0, 0);
    ws = eglCreateWindowSurface(dpy, cfg, 0x1000, NULL);
    eglMakeCurrent(dpy, ws, ws, ctx);
    CHECK(!eglLockSurfaceKHR(dpy, ws, NULL) && eglGetError() == EGL_BAD_ACCESS, "current surface can't be locked");

    ls = eglCreateWindowSurface(dpy, cfg, 0x1000, NULL);
    CHECK(!eglQuerySurface(dpy, ls, EGL_BITMAP_POINTER_KHR, &v) && eglGetError() == EGL_BAD_ACCESS,
          "bitmap only while locked");
    {
        EGLint bad[] = { EGL_WIDTH, 1, EGL_NONE };
        CHECK(!eglLockSurfaceKHR(dpy, ls, bad) && eglGetError() == EGL_BAD_ATTRIBUTE, "lock attribute checked");
    }
    {
        EGLint a[] = { EGL_MAP_PRESERVE_PIXELS_KHR, EGL_TRUE, EGL_LOCK_USAGE_HINT_KHR, EGL_WRITE_SURFACE_BIT_KHR, EGL_NONE };
        CHECK(eglLockSurfaceKHR(dpy, ls, a), "lock");
    }
    CHECK(!eglLockSurfaceKHR(dpy, ls, NULL) && eglGetError() == EGL_BAD_ACCESS, "already locked");
    eglQuerySurface(dpy, ls, EGL_BITMAP_POINTER_KHR, &ptr);
    eglQuerySurface(dpy, ls, EGL_BITMAP_PITCH_KHR, &pitch);
    eglQuerySurface64KHR(dpy, ls, EGL_BITMAP_POINTER_KHR, &p64);
    CHECK(ptr != 0 && (EGLAttribKHR) ptr == p64 && pitch == 400, "pointer and pitch (%d)", pitch);
    eglQuerySurface(dpy, ls, EGL_BITMAP_ORIGIN_KHR, &v);
    CHECK(v == EGL_UPPER_LEFT_KHR, "origin top left");
    eglQuerySurface(dpy, ls, EGL_BITMAP_PIXEL_RED_OFFSET_KHR, &v);
    CHECK(v == 0, "TBGR red at bit 0");
    eglQuerySurface(dpy, ls, EGL_BITMAP_PIXEL_BLUE_OFFSET_KHR, &v);
    CHECK(v == 16, "TBGR blue at bit 16");
    eglQuerySurface(dpy, ls, EGL_BITMAP_PIXEL_SIZE_KHR, &v);
    CHECK(v == 32, "32 bits a pixel");
    CHECK(!eglMakeCurrent(dpy, ls, ls, ctx) && eglGetError() == EGL_BAD_ACCESS, "locked can't be current");
    CHECK(!eglSwapBuffers(dpy, ls) && eglGetError() == EGL_BAD_ACCESS, "locked can't be swapped");
    for (y = 0; y < 80; y++)
        for (x = 0; x < 100; x++)
            ((unsigned int *) ((char *) (long) ptr + y * pitch))[x] = y < 40 ? RED_TBGR : GREEN;
    CHECK(eglUnlockSurfaceKHR(dpy, ls), "unlock");
    CHECK(!eglUnlockSurfaceKHR(dpy, ls) && eglGetError() == EGL_BAD_ACCESS, "not locked");
    wipe();
    CHECK(eglSwapBuffers(dpy, ls), "swap a written lockable surface without a context");
    CHECK(box_is(100, 250, 100, 40, RED_TBGR) && box_is(100, 290, 100, 40, GREEN), "what was written is shown");
    {
        /* GPU library 12 with a present: the written picture is given to
           the GPU once a swap and presented, not plotted; a redraw
           presents it again without giving it again */
        extern int fake_r3d_present, fake_r3d_pixels_ok, fake_r3d_pixel_presents, fake_r3d_pixel_uploads;
        int was = fake_r3d_present;
        EGLint pres = 0;
        fake_r3d_present = 1;
        fake_r3d_pixels_ok = 1;
        fake_r3d_pixel_presents = fake_r3d_pixel_uploads = 0;
        setenv("EGL$LockPresent", "1", 1);      /* (unscaled: presented only when asked) */
        wipe();
        CHECK(eglSwapBuffers(dpy, ls), "swap a written surface with the GPU's present");
        CHECK(fake_r3d_pixel_uploads == 1 && fake_r3d_pixel_presents >= 1,
              "picture given to the GPU once and presented (%d, %d)", fake_r3d_pixel_uploads, fake_r3d_pixel_presents);
        CHECK(!box_is(100, 250, 100, 40, RED_TBGR), "presented, not plotted");
        eglQuerySurface(dpy, ls, EGL_PRESENT_RISCOS, &pres);
        CHECK(pres == EGL_TRUE, "EGL_PRESENT_RISCOS says presented");
        CHECK(eglSwapBuffers(dpy, ls) && fake_r3d_pixel_uploads == 2, "each swap gives the picture again");
        fake_r3d_pixels_ok = 0;
        fake_r3d_present = was;
        unsetenv("EGL$LockPresent");
    }
    {
        EGLint l[] = { EGL_NONE };
        EGLSurface t2;
        eglLockSurfaceKHR(dpy, ls, l);
        eglUnlockSurfaceKHR(dpy, ls);
        t2 = eglCreateWindowSurface(dpy, cfg, 0x1000, NULL);
        CHECK(!eglSwapBuffers(dpy, t2) && eglGetError() == EGL_BAD_SURFACE,
              "never-locked, non-current surface still can't be swapped");
        eglDestroySurface(dpy, t2);
    }
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, ws);
    eglDestroySurface(dpy, ls);
    eglDestroyContext(dpy, ctx);
}

static void test_debug(void)
{
    EGLConfig cfg = choose(EGL_RISCOS_VISUAL_TBGR, 0, EGL_PBUFFER_BIT);
    EGLint pa[] = { EGL_WIDTH, 8, EGL_HEIGHT, 8, EGL_NONE };
    EGLSurface pb = eglCreatePbufferSurface(dpy, cfg, pa);
    EGLAttrib on[] = { EGL_DEBUG_MSG_WARN_KHR, EGL_TRUE, EGL_NONE };
    EGLAttrib off[] = { EGL_DEBUG_MSG_ERROR_KHR, EGL_FALSE, EGL_NONE };
    EGLAttrib bad[] = { EGL_WIDTH, EGL_TRUE, EGL_NONE };
    EGLAttrib a;
    EGLint v;
    static int thread_tag, dpy_tag, surf_tag;

    CHECK(eglQueryDebugKHR(EGL_DEBUG_MSG_ERROR_KHR, &a) && a == EGL_TRUE, "errors reported by default");
    CHECK(eglQueryDebugKHR(EGL_DEBUG_MSG_INFO_KHR, &a) && a == EGL_FALSE, "info not by default");
    CHECK(eglDebugMessageControlKHR(dbg_cb, on) == EGL_SUCCESS, "set callback");
    CHECK(eglQueryDebugKHR(EGL_DEBUG_MSG_WARN_KHR, &a) && a == EGL_TRUE &&
          eglQueryDebugKHR(EGL_DEBUG_MSG_ERROR_KHR, &a) && a == EGL_TRUE, "warn on, error unchanged");
    CHECK(eglQueryDebugKHR(EGL_DEBUG_CALLBACK_KHR, &a) && a == (EGLAttrib) dbg_cb, "callback queried");
    CHECK(eglDebugMessageControlKHR(dbg_cb, bad) == EGL_BAD_ATTRIBUTE, "bad message type");

    CHECK(eglLabelObjectKHR(NULL, EGL_OBJECT_THREAD_KHR, NULL, &thread_tag) == EGL_SUCCESS, "label thread");
    CHECK(eglLabelObjectKHR(dpy, EGL_OBJECT_DISPLAY_KHR, dpy, &dpy_tag) == EGL_SUCCESS, "label display");
    CHECK(eglLabelObjectKHR(dpy, EGL_OBJECT_SURFACE_KHR, pb, &surf_tag) == EGL_SUCCESS, "label surface");
    CHECK(eglLabelObjectKHR(dpy, EGL_OBJECT_SURFACE_KHR, (EGLObjectKHR) 0x1234, &surf_tag) == EGL_BAD_PARAMETER,
          "label a bad surface");
    CHECK(eglLabelObjectKHR(dpy, EGL_OBJECT_DISPLAY_KHR, (EGLObjectKHR) 0x1234, &dpy_tag) == EGL_BAD_PARAMETER,
          "display label object must be the display");

    dbg_calls = 0;
    eglQuerySurface(dpy, pb, 0x1234, &v);
    CHECK(dbg_calls == 1 && dbg_error == EGL_BAD_ATTRIBUTE && dbg_type == EGL_DEBUG_MSG_ERROR_KHR &&
          dbg_command && strcmp(dbg_command, "eglQuerySurface") == 0 &&
          dbg_thread == &thread_tag && dbg_object == &surf_tag, "error reported with command and labels (%s)",
          dbg_command ? dbg_command : "null");
    eglInitialize((EGLDisplay) 0x42, NULL, NULL);
    CHECK(dbg_calls == 2 && dbg_error == EGL_BAD_DISPLAY && dbg_object == NULL &&
          strcmp(dbg_command, "eglInitialize") == 0, "bad display reported");
    eglGetConfigs(dpy, NULL, 0, NULL);
    CHECK(dbg_calls == 3 && dbg_object == &dpy_tag, "display label");
    CHECK(eglDebugMessageControlKHR(dbg_cb, off) == EGL_SUCCESS, "errors off");
    eglQuerySurface(dpy, pb, 0x1234, &v);
    CHECK(dbg_calls == 3 && eglGetError() == EGL_BAD_ATTRIBUTE, "not reported, still an error");
    eglDebugMessageControlKHR(NULL, NULL);
    {
        EGLAttrib reset[] = { EGL_DEBUG_MSG_ERROR_KHR, EGL_TRUE, EGL_DEBUG_MSG_WARN_KHR, EGL_FALSE, EGL_NONE };
        eglDebugMessageControlKHR(NULL, reset);
    }
    eglLabelObjectKHR(NULL, EGL_OBJECT_THREAD_KHR, NULL, NULL);
    eglDestroySurface(dpy, pb);
}

/* ---- EGL 1.4 rules fixed after the dEQP-EGL run (see tests/host-harness/deqp) ---- */

static unsigned char px_at(int x, int y)
{
    unsigned char px[4];
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    return px[0] ? 'r' : px[1] ? 'g' : px[2] ? 'b' : 'k';
}

/* Different draw and read surfaces; one surface shared by two contexts
   (its depth buffer belongs to the surface); surfaces must match the
   context's depth and stencil; one current context per client API. */
static void test_current_rules(void)
{
    EGLConfig cfg = choose(EGL_RISCOS_VISUAL_TBGR, 24, EGL_PBUFFER_BIT);
    EGLConfig nodepth = choose(EGL_RISCOS_VISUAL_TBGR, 0, EGL_PBUFFER_BIT);
    EGLint pa[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
    EGLint es2[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLSurface a, b, c = EGL_NO_SURFACE;
    EGLContext gl1, gl2, es;
    GLfloat z = 1;
    EGLint d = -1;

    eglBindAPI(EGL_OPENGL_API);
    a = eglCreatePbufferSurface(dpy, cfg, pa);
    b = eglCreatePbufferSurface(dpy, cfg, pa);
    gl1 = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    gl2 = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    CHECK(a && b && gl1 && gl2, "surfaces and contexts");

    /* draw != read */
    eglMakeCurrent(dpy, b, b, gl1);
    clear(0, 0, 1);
    eglMakeCurrent(dpy, a, a, gl1);
    clear(1, 0, 0);
    CHECK(eglMakeCurrent(dpy, a, b, gl1), "draw a, read b");
    CHECK(eglGetCurrentSurface(EGL_DRAW) == a && eglGetCurrentSurface(EGL_READ) == b, "current draw/read");
    CHECK(px_at(2, 2) == 'b', "reads from b (%c)", px_at(2, 2));
    clear(0, 1, 0);                       /* draws to a */
    CHECK(px_at(2, 2) == 'b', "b untouched by drawing");
    eglMakeCurrent(dpy, a, a, gl1);
    CHECK(px_at(2, 2) == 'g', "a drawn (%c)", px_at(2, 2));

    /* a surface's depth buffer is shared by the contexts that use it */
    glClearDepth(0.25);
    glClear(GL_DEPTH_BUFFER_BIT);
    CHECK(eglMakeCurrent(dpy, a, a, gl2), "second context on a");
    glReadPixels(1, 1, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &z);
    CHECK(z > 0.24f && z < 0.26f, "depth belongs to the surface (%f)", z);
    CHECK(px_at(2, 2) == 'g', "colour too");

    /* a context current in another thread's slot is refused below;
       here: a depthless surface does not match a depth-24 context */
    if (nodepth) {
        eglGetConfigAttrib(dpy, nodepth, EGL_DEPTH_SIZE, &d);
        c = eglCreatePbufferSurface(dpy, nodepth, pa);
    }
    CHECK(c && d == 0, "depthless pbuffer");
    CHECK(!eglMakeCurrent(dpy, c, c, gl1) && eglGetError() == EGL_BAD_MATCH, "depth mismatch refused");
    CHECK(eglGetCurrentContext() == gl2, "old binding kept");

    /* one current context per client API */
    eglBindAPI(EGL_OPENGL_ES_API);
    es = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, es2);
    CHECK(es && eglGetCurrentContext() == EGL_NO_CONTEXT, "no ES context current yet");
    CHECK(eglMakeCurrent(dpy, b, b, es), "ES current on b");
    CHECK(strncmp((const char *) glGetString(GL_VERSION), "OpenGL ES", 9) == 0, "ES renders");
    clear(1, 0, 0);
    eglBindAPI(EGL_OPENGL_API);
    CHECK(eglGetCurrentContext() == gl2 && eglGetCurrentSurface(EGL_DRAW) == a, "GL context still current");
    CHECK(strncmp((const char *) glGetString(GL_VERSION), "2.1", 3) == 0, "GL renders after bind");
    CHECK(px_at(2, 2) == 'g', "GL sees a");
    eglBindAPI(EGL_OPENGL_ES_API);
    CHECK(eglGetCurrentContext() == es, "ES context still current");
    CHECK(px_at(2, 2) == 'r', "ES sees b");
    CHECK(eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT), "release ES");
    eglBindAPI(EGL_OPENGL_API);
    CHECK(eglGetCurrentContext() == gl2, "releasing ES leaves GL");
    CHECK(eglReleaseThread(), "release thread");
    CHECK(eglGetCurrentContext() == EGL_NO_CONTEXT && eglQueryAPI() == EGL_OPENGL_ES_API,
          "release thread: nothing current, API back to ES");
    eglBindAPI(EGL_OPENGL_API);

    eglDestroyContext(dpy, es);
    eglDestroyContext(dpy, gl1);
    eglDestroyContext(dpy, gl2);
    eglDestroySurface(dpy, a);
    eglDestroySurface(dpy, b);
    if (c) eglDestroySurface(dpy, c);
}

/* Threads: each has its own error, API and current context; a context or
   surface current in one thread can't be made current in another. */
static struct { EGLConfig cfg; EGLContext busy; EGLSurface busy_surf; int ok[8]; unsigned char seen; } th;

static void *thread_body(void *arg)
{
    EGLint pa[] = { EGL_WIDTH, 8, EGL_HEIGHT, 8, EGL_NONE };
    EGLSurface s;
    EGLContext c;
    int i;
    (void) arg;
    th.ok[0] = eglGetError() == EGL_SUCCESS;                 /* main thread's error not seen */
    th.ok[1] = eglQueryAPI() == EGL_OPENGL_ES_API;          /* own API, default ES */
    th.ok[2] = eglGetCurrentContext() == EGL_NO_CONTEXT;    /* nothing current here */
    eglBindAPI(EGL_OPENGL_API);
    s = eglCreatePbufferSurface(dpy, th.cfg, pa);
    th.ok[3] = !eglMakeCurrent(dpy, s, s, th.busy) && eglGetError() == EGL_BAD_ACCESS;
    c = eglCreateContext(dpy, th.cfg, EGL_NO_CONTEXT, NULL);
    th.ok[4] = !eglMakeCurrent(dpy, th.busy_surf, th.busy_surf, c) && eglGetError() == EGL_BAD_ACCESS;
    th.ok[5] = eglMakeCurrent(dpy, s, s, c);
    for (i = 0; i < 50; i++) {                               /* render alongside the main thread */
        clear(0, 1, 0);
        glFinish();
    }
    th.seen = px_at(1, 1);
    th.ok[6] = eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, c);
    eglDestroySurface(dpy, s);
    th.ok[7] = eglReleaseThread();
    return NULL;
}

/* A thread that ends with a context current: EGL releases it at exit */
static void *leaves_current(void *arg)
{
    (void) arg;
    eglBindAPI(EGL_OPENGL_API);
    th.ok[0] = eglMakeCurrent(dpy, th.busy_surf, th.busy_surf, th.busy);
    return NULL;
}

/* (20.3.5-30) A thread that ends holding a context and surface that
   another thread destroyed meanwhile (OpenJDK's JOGL): the thread's end
   only updates EGL's records (UnixLib has taken its other keys away by
   then, so GL can't be called), and the next EGL call elsewhere destroys
   them. */
static pthread_mutex_t ends_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ends_cond = PTHREAD_COND_INITIALIZER;
static int ends_stage;
static EGLContext ends_ctx;
static EGLSurface ends_surf;

/* (linked with --wrap: run-all.sh) GL and OSMesa calls a thread makes
   after its function has returned, that is from its key destructors */
static __thread int returned;
static int calls_after_return;
void __real_glFlush(void);
void __wrap_glFlush(void)
{
    if (returned)
        calls_after_return++;
    __real_glFlush();
}
GLboolean __real_OSMesaMakeCurrent(OSMesaContext c, void *b, GLenum t, GLsizei w, GLsizei h);
GLboolean __wrap_OSMesaMakeCurrent(OSMesaContext c, void *b, GLenum t, GLsizei w, GLsizei h)
{
    if (returned)
        calls_after_return++;
    return __real_OSMesaMakeCurrent(c, b, t, w, h);
}

static void *ends_holding(void *arg)
{
    (void) arg;
    eglBindAPI(EGL_OPENGL_API);
    th.ok[0] = eglMakeCurrent(dpy, ends_surf, ends_surf, ends_ctx);
    glClear(GL_COLOR_BUFFER_BIT);
    pthread_mutex_lock(&ends_lock);
    ends_stage = 1;
    pthread_cond_broadcast(&ends_cond);
    while (ends_stage != 2)
        pthread_cond_wait(&ends_cond, &ends_lock);
    pthread_mutex_unlock(&ends_lock);
    th.ok[1] = eglGetCurrentContext() == ends_ctx;      /* still current here */
    returned = 1;
    return NULL;
}

static void test_thread_ends_destroyed(EGLConfig cfg, pthread_attr_t *attr)
{
    EGLint pa[] = { EGL_WIDTH, 8, EGL_HEIGHT, 8, EGL_NONE };
    EGLint v;
    pthread_t t;

    ends_surf = eglCreatePbufferSurface(dpy, cfg, pa);
    ends_ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    th.ok[0] = th.ok[1] = 0;
    ends_stage = 0;
    pthread_create(&t, attr, ends_holding, NULL);
    pthread_mutex_lock(&ends_lock);
    while (ends_stage != 1)
        pthread_cond_wait(&ends_cond, &ends_lock);
    pthread_mutex_unlock(&ends_lock);
    CHECK(eglDestroyContext(dpy, ends_ctx), "context destroyed while current in another thread");
    CHECK(eglDestroySurface(dpy, ends_surf), "its surface too");
    pthread_mutex_lock(&ends_lock);
    ends_stage = 2;
    pthread_cond_broadcast(&ends_cond);
    pthread_mutex_unlock(&ends_lock);
    pthread_join(t, NULL);
    CHECK(th.ok[0] && th.ok[1], "the other thread kept them current until it ended");
    CHECK(calls_after_return == 0, "its end called no GL or OSMesa (%d calls)", calls_after_return);
    CHECK(!eglQuerySurface(dpy, ends_surf, EGL_WIDTH, &v) && eglGetError() == EGL_BAD_SURFACE,
          "after it ended: the surface is gone");
    CHECK(!eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ends_ctx) && eglGetError() == EGL_BAD_CONTEXT,
          "and the context");
    CHECK(eglGetCurrentContext() == EGL_NO_CONTEXT, "nothing current here");
}

static void test_threads(void)
{
    EGLint pa[] = { EGL_WIDTH, 8, EGL_HEIGHT, 8, EGL_NONE };
    pthread_attr_t attr;
    pthread_t t;
    size_t stack_size = 4 << 20;
    void *stack;
    int i, reds = 0;

    eglBindAPI(EGL_OPENGL_API);
    th.cfg = choose(EGL_RISCOS_VISUAL_TBGR, 24, EGL_PBUFFER_BIT);
    th.busy_surf = eglCreatePbufferSurface(dpy, th.cfg, pa);
    th.busy = eglCreateContext(dpy, th.cfg, EGL_NO_CONTEXT, NULL);
    CHECK(eglMakeCurrent(dpy, th.busy_surf, th.busy_surf, th.busy), "main thread current");
    eglQuerySurface(dpy, EGL_NO_SURFACE, EGL_WIDTH, &i);     /* leave an error in this thread */

    stack = mmap((void *) 0x62000000, stack_size, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    CHECK(stack != MAP_FAILED, "thread stack");
    pthread_attr_init(&attr);
    pthread_attr_setstack(&attr, stack, stack_size);
    pthread_create(&t, &attr, thread_body, NULL);
    for (i = 0; i < 50; i++) {
        clear(1, 0, 0);
        glFinish();
        reds += px_at(1, 1) == 'r';
    }
    pthread_join(t, NULL);

    CHECK(eglGetError() == EGL_BAD_SURFACE, "error is per thread");
    for (i = 0; i < 8; i++)
        CHECK(th.ok[i], "thread check %d", i);
    CHECK(th.seen == 'g' && reds == 50, "both threads rendered their own surfaces (%c, %d)", th.seen, reds);
    CHECK(eglGetCurrentContext() == th.busy, "main thread's context unchanged");
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);

    th.ok[0] = 0;
    pthread_create(&t, &attr, leaves_current, NULL);
    pthread_join(t, NULL);
    CHECK(th.ok[0], "other thread made the context current");
    CHECK(eglMakeCurrent(dpy, th.busy_surf, th.busy_surf, th.busy),
          "usable here after that thread ended without releasing it");
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    test_thread_ends_destroyed(th.cfg, &attr);
    munmap(stack, stack_size);
    eglDestroyContext(dpy, th.busy);
    eglDestroySurface(dpy, th.busy_surf);
}

/* Found by the 2026-10-04 audit */
/* eglSwapWouldWaitRISCOS on a full screen surface plotted after the vsync
   (one buffer): with the vsync timing known (a HAL counter, a few swaps),
   true unless the vsync the swap needs is due within 3 ms; false while the
   timing isn't known; and the swap interval counts from the last plot. */
static void test_swap_soon(void)
{
    EGLConfig cfg = choose(EGL_RISCOS_VISUAL_TBGR, 16, EGL_WINDOW_BIT);
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    EGLSurface fs = eglCreateWindowSurface(dpy, cfg, EGL_RISCOS_SCREEN_WINDOW, NULL);
    long long t;
    int i, v, plots;

    CHECK(fs != EGL_NO_SURFACE && eglMakeCurrent(dpy, fs, fs, ctx), "screen surface (one buffer)");
    eglSwapInterval(dpy, 1);
    /* no HAL counter: the timing is never known, and it never says wait */
    fake_time_us = -1;
    for (i = 0; i < 5; i++) {
        clear(1, 0, 0);
        eglSwapBuffers(dpy, fs);
    }
    CHECK(!eglSwapWouldWaitRISCOS(dpy, fs), "no HAL counter: wouldn't wait");

    /* with one: vsyncs every 16667 us */
    fake_time_us = 1000;
    fake_vsyncs = 0;
    CHECK(!eglSwapWouldWaitRISCOS(dpy, fs), "timing not known yet: wouldn't wait");
    for (i = 0; i < 5; i++) {
        clear(0, 1, 0);
        fake_advance_us(5000);              /* drawing */
        eglSwapBuffers(dpy, fs);
    }
    CHECK(fake_time_us % 16667 == 0 && fake_vsyncs == 5, "each swap waited for the next vsync (%d)", fake_vsyncs);
    fake_advance_us(2000);
    CHECK(eglSwapWouldWaitRISCOS(dpy, fs), "2 ms after a vsync: a swap would wait (14.7 ms)");
    fake_advance_us(11500);
    CHECK(eglSwapWouldWaitRISCOS(dpy, fs), "3.2 ms before the vsync: still would");
    fake_advance_us(500);
    CHECK(!eglSwapWouldWaitRISCOS(dpy, fs), "2.7 ms before the vsync: wouldn't");
    t = fake_time_us;
    v = fake_vsyncs;
    plots = fake_plots;
    clear(0, 0, 1);
    eglSwapBuffers(dpy, fs);
    CHECK(fake_vsyncs == v + 1 && fake_time_us - t < 3000 && fake_plots > plots &&
          box_is(0, 0, 640, 480, BLUE_TBGR), "the swap waited %lld us for one vsync and plotted",
          fake_time_us - t);
    /* a vsync goes by while drawing: the swap waits for the next one */
    fake_advance_us(17000);
    CHECK(eglSwapWouldWaitRISCOS(dpy, fs), "a vsync passed unseen, the next is 16 ms off: would wait");

    /* interval 2 counts from the last plot */
    eglSwapInterval(dpy, 2);
    eglSwapBuffers(dpy, fs);                /* (waits for the next vsync) */
    v = fake_vsyncs;
    fake_advance_us(20000);                 /* one vsync passes while drawing */
    CHECK(fake_vsyncs == v + 1, "one vsync passed");
    CHECK(eglSwapWouldWaitRISCOS(dpy, fs), "interval 2, 13.3 ms to the second vsync: would wait");
    fake_advance_us(11500);
    CHECK(!eglSwapWouldWaitRISCOS(dpy, fs), "1.8 ms to it: wouldn't");
    eglSwapBuffers(dpy, fs);
    CHECK(fake_vsyncs == v + 2 && fake_time_us % 16667 == 0,
          "interval 2: the swap waited for the second vsync since the last plot only (%d)", fake_vsyncs - v);

    /* Straight into screen memory: a frame later than its swap interval
       doesn't wait for another vsync (the frame rate of a program a little
       slower than the display isn't halved) */
    {
        EGLint a[] = { EGL_RENDER_BUFFER, EGL_SINGLE_BUFFER, EGL_NONE };
        EGLSurface ds = eglCreateWindowSurface(dpy, cfg, EGL_RISCOS_SCREEN_WINDOW, a);
        CHECK(ds != EGL_NO_SURFACE && eglMakeCurrent(dpy, ds, ds, ctx), "direct screen surface");
        eglSwapInterval(dpy, 1);
        eglSwapBuffers(dpy, ds);                /* (waits for the next vsync) */
        v = fake_vsyncs;
        fake_advance_us(5000);
        eglSwapBuffers(dpy, ds);
        CHECK(fake_vsyncs == v + 1 && fake_time_us % 16667 == 0, "direct, on time: waited for the vsync");
        v = fake_vsyncs;
        fake_advance_us(20000);                 /* one vsync passes while drawing */
        t = fake_time_us;
        eglSwapBuffers(dpy, ds);
        CHECK(fake_vsyncs == v + 1 && fake_time_us == t, "direct, late: no wait for another vsync");
        fake_advance_us(20000);
        CHECK(!eglSwapWouldWaitRISCOS(dpy, ds), "direct, late again: wouldn't wait");
        /* EGL$SwapInterval overrides the program's interval */
        setenv("EGL$SwapInterval", "0", 1);
        eglSwapInterval(dpy, 1);
        fake_advance_us(1000);
        t = fake_time_us;
        eglSwapBuffers(dpy, ds);
        eglSwapBuffers(dpy, ds);
        CHECK(fake_time_us == t, "EGL$SwapInterval 0: no waits");
        setenv("EGL$SwapInterval", "x", 1);
        eglSwapInterval(dpy, 1);
        eglSwapBuffers(dpy, ds);
        eglSwapBuffers(dpy, ds);
        CHECK(fake_time_us > t, "EGL$SwapInterval not a number: the program's interval");
        unsetenv("EGL$SwapInterval");
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(dpy, ds);
        eglMakeCurrent(dpy, fs, fs, ctx);
    }

    /* a desktop window is timed as a full screen plot (as through an
       overlay: up to one vsync), and says when a swap would wait longer
       than 3 ms, so a program can wait in the Wimp instead */
    fake_open_window(0x1000, 200, 300, 400, 460, 0, 0);
    {
        EGLSurface ws = eglCreateWindowSurface(dpy, cfg, 0x1000, NULL);
        eglMakeCurrent(dpy, ws, ws, ctx);
        for (i = 0; i < 5; i++) {
            fake_advance_us(5000);
            eglSwapBuffers(dpy, ws);
        }
        CHECK(fake_time_us % 16667 == 0, "a window: each swap plotted just after a vsync");
        fake_advance_us(2000);
        CHECK(eglSwapWouldWaitRISCOS(dpy, ws), "a window, 14.7 ms to the vsync: would wait");
        fake_advance_us(12000);
        CHECK(!eglSwapWouldWaitRISCOS(dpy, ws), "a window, 2.7 ms to it: wouldn't");
        t = fake_time_us;
        eglSwapBuffers(dpy, ws);
        CHECK(fake_time_us - t < 3000, "and the swap waited %lld us", fake_time_us - t);
        eglSwapInterval(dpy, 0);
        fake_advance_us(2000);
        t = fake_time_us;
        CHECK(!eglSwapWouldWaitRISCOS(dpy, ws), "a window, swap interval 0: wouldn't wait");
        eglSwapBuffers(dpy, ws);
        CHECK(fake_time_us == t, "and doesn't");
        eglSwapInterval(dpy, 1);
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(dpy, ws);
    }
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, fs);
    eglDestroyContext(dpy, ctx);
    fake_time_us = -1;
}

static void test_audit_fixes(void)
{
    EGLConfig cfg = choose(EGL_RISCOS_VISUAL_TBGR, 16, EGL_WINDOW_BIT | EGL_PBUFFER_BIT);
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    EGLint pa[] = { EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE };
    EGLint big[] = { EGL_WORK_AREA_X_RISCOS, 0, EGL_WORK_AREA_Y_RISCOS, 0,
                     EGL_WORK_AREA_WIDTH_RISCOS, 64, EGL_WORK_AREA_HEIGHT_RISCOS, 262145, EGL_NONE };
    EGLSurface s1, s2, a, b;
    unsigned char px[4];
    int i;

    /* A work area larger than OSMesa can draw is refused (its sprite size
       overflowed: a small sprite for a huge surface) */
    fake_open_window(0x1000, 200, 300, 400, 460, 0, 0);
    CHECK(eglCreateWindowSurface(dpy, cfg, 0x1000, big) == EGL_NO_SURFACE &&
          eglGetError() == EGL_BAD_ATTRIBUTE, "work area 64x262145 refused");
    big[5] = 4097;
    big[7] = 1;
    CHECK(eglCreateWindowSurface(dpy, cfg, 0x1000, big) == EGL_NO_SURFACE &&
          eglGetError() == EGL_BAD_ATTRIBUTE, "work area 4097x1 refused");

    /* The same context moved to other surfaces: what it drew before (still
       queued in Mesa) goes to the old surface, not the new one */
    s1 = eglCreatePbufferSurface(dpy, cfg, pa);
    s2 = eglCreatePbufferSurface(dpy, cfg, pa);
    eglMakeCurrent(dpy, s2, s2, ctx);
    clear(1, 0, 0);
    glFinish();
    eglMakeCurrent(dpy, s1, s1, ctx);
    clear(0, 0, 0);
    glColor3f(0, 1, 0);
    glBegin(GL_QUADS);
    glVertex2f(-1, -1); glVertex2f(1, -1); glVertex2f(1, 1); glVertex2f(-1, 1);
    glEnd();
    CHECK(eglMakeCurrent(dpy, s2, s2, ctx), "same context, other surfaces");
    glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(px[0] == 255 && px[1] == 0, "the queued quad didn't land in the new surface (%d,%d,%d)",
          px[0], px[1], px[2]);
    eglMakeCurrent(dpy, s1, s1, ctx);
    glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(px[0] == 0 && px[1] == 255, "it's in the old one (%d,%d,%d)", px[0], px[1], px[2]);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, s1);
    eglDestroySurface(dpy, s2);

    /* eglMakeCurrent re-makes the draw surface's buffer (its window was
       resized), then fails on the read surface (its window is gone): the
       context, still current, must draw into the new buffer, not the freed
       old one */
    fake_open_window(0x1000, 200, 300, 400, 460, 0, 0);
    fake_open_window(0x2000, 100, 100, 300, 260, 0, 0);
    a = eglCreateWindowSurface(dpy, cfg, 0x1000, NULL);
    b = eglCreateWindowSurface(dpy, cfg, 0x2000, NULL);
    CHECK(a && b && eglMakeCurrent(dpy, a, a, ctx), "two window surfaces, one current");
    clear(0, 0, 1);
    fake_open_window(0x1000, 0, 0, 1200, 900, 0, 0);       /* 600x450 pixels */
    for (i = 0; i < FAKE_MAX_WINDOWS; i++)
        if (fake_windows[i].handle == 0x2000)
            fake_windows[i].handle = 0;
    CHECK(!eglMakeCurrent(dpy, a, b, ctx) && eglGetError() == EGL_BAD_NATIVE_WINDOW,
          "read surface's window gone: refused");
    CHECK(eglGetCurrentContext() == ctx && eglGetCurrentSurface(EGL_DRAW) == a,
          "the context is still current on the draw surface");
    glViewport(0, 0, 600, 450);
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    clear(0, 1, 0);
    eglSwapBuffers(dpy, a);
    CHECK(box_is(0, 30, 600, 450, GREEN), "it drew into the draw surface's new buffer");
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, a);
    eglDestroySurface(dpy, b);
    eglDestroyContext(dpy, ctx);
    fake_open_window(0x1000, 200, 300, 400, 460, 0, 0);
}

static void *run(void *arg)
{
    (void) arg;
    fake_set_screen(640, 480, 0, 5);
    fake_reset_clip();
    test_basics();
    test_pbuffer();
    test_size_limit();
    test_pixmap();
    test_image();
    test_window();
    test_client_and_platform();
    test_surfaceless_and_sync();
    test_damage();
    test_hud();
    test_lock();
    test_debug();
    test_current_rules();
    test_threads();
    test_audit_fixes();
    test_swap_soon();
    test_gles(dpy);
    test_dispmanx(dpy);
    test_eig0();
    test_window_scale();
    test_eig_change_selector();
    test_risc3d();
    test_risc3d_plane();
    test_risc3d_present();
    test_risc3d_present_scaled();
    test_risc3d_present_work_area();
    test_present_image_fixes();
    test_review_33();
    test_trgb_screen();
    test_256();
    test_565();

    test_overlay(dpy);          /* last: hooks in the fake VideoOverlay */
    return NULL;
}

extern int fake_gpu_fence_done, fake_gpu_fences, fake_gpu_fences_destroyed; extern volatile int fake_fence_in_wait, fake_fence_freed_in_use, fake_fence_hold;
static struct { EGLSyncKHR y; int first; } fw;
static PFNEGLCLIENTWAITSYNCKHRPROC cws;
static void *wait_thread(void *a){ (void)a; cws(dpy, fw.y, 0, 1000000000ull); return NULL; }
static int redraw_rc;
static void *rw_thread(void *a){ int b[64]; (void)a; b[0]=0x3301; redraw_rc = eglRedrawWindowRISCOS(dpy,b); return NULL; }
/* faults found by the full review of 20.3.5-32 (22 Dec 2026) */
static void test_review_33(void)
{
    extern int fake_r3d_present, fake_r3d_presents, fake_r3d_present_screen, fake_r3d_scaled_ok;
    EGLConfig cfg = choose(EGL_RISCOS_VISUAL_TBGR, 16, EGL_WINDOW_BIT);
    EGLContext a, b; EGLSurface w1, w2; int block[64], p, i;
    pthread_t t1, t2; pthread_attr_t pa; size_t ss = 1 << 20;
    void *st = mmap((void *) 0x63000000, ss, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED_NOREPLACE, -1, 0);
    for (i = 0; i < FAKE_MAX_WINDOWS; i++) fake_windows[i].handle = 0;
    eglBindAPI(EGL_OPENGL_API);
    fake_r3d_on = 1; fake_r3d_present = 1; fake_r3d_present_screen = 0; fake_r3d_scaled_ok = 1;
    a = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    b = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    fake_open_window(0x3301, 200, 300, 400, 460, 0, 0);
    fake_open_window(0x3302, 600, 300, 800, 460, 0, 0);
    w1 = eglCreateWindowSurface(dpy, cfg, 0x3301, NULL);
    w2 = eglCreateWindowSurface(dpy, cfg, 0x3302, NULL);
    eglMakeCurrent(dpy, w1, w1, a); clear(0,0,1); eglSwapBuffers(dpy, w1);
    CHECK(box_is(100, 250, 100, 80, BLUE_TBGR), "window presented by the GPU");
    eglMakeCurrent(dpy, w2, w2, b); clear(1,0,0); eglSwapBuffers(dpy, w2);
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    block[0] = 0x3301; eglRedrawWindowRISCOS(dpy, block);
    CHECK(box_is(100, 250, 100, 80, BLUE_TBGR), "two contexts, two windows: redraw of the first keeps its picture (%x)", fake_screen_pixel(110,260));
    eglMakeCurrent(dpy, w1, w1, a); clear(0,0,1); eglSwapBuffers(dpy, w1);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    block[0] = 0x3301; eglRedrawWindowRISCOS(dpy, block);
    CHECK(box_is(100, 250, 100, 80, BLUE_TBGR), "context released, redraw keeps the picture (%x)", fake_screen_pixel(110,260));
    /* released, then the context goes to the other window: the first keeps its picture */
    eglMakeCurrent(dpy, w2, w2, a); clear(1,0,0); eglSwapBuffers(dpy, w2);
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    block[0] = 0x3301; eglRedrawWindowRISCOS(dpy, block);
    CHECK(box_is(100, 250, 100, 80, BLUE_TBGR), "released, then on another window: redraw of the first (%x)", fake_screen_pixel(110,260));
    /* releasing every frame reads nothing back */
    p = fake_r3d_swaps;
    for (i = 0; i < 5; i++) {
        eglMakeCurrent(dpy, w2, w2, a); clear(1,0,0); eglSwapBuffers(dpy, w2);
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    CHECK(fake_r3d_swaps == p, "context released every frame: %d frames read back", fake_r3d_swaps - p);
    /* the context destroyed: its window keeps its picture */
    eglDestroyContext(dpy, a);
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    block[0] = 0x3302; eglRedrawWindowRISCOS(dpy, block);
    CHECK(box_is(300, 250, 100, 80, RED_TBGR), "context destroyed, redraw keeps the picture (%x)", fake_screen_pixel(310,260));
    a = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    eglMakeCurrent(dpy, w1, w1, a); clear(0,0,1); eglSwapBuffers(dpy, w1);
    pthread_attr_init(&pa); pthread_attr_setstack(&pa, st, ss);
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    pthread_create(&t1, &pa, rw_thread, NULL); pthread_join(t1, NULL);
    clear(0,0,1); eglSwapBuffers(dpy, w1);
    memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
    pthread_create(&t1, &pa, rw_thread, NULL); pthread_join(t1, NULL);
    CHECK(redraw_rc && box_is(100, 250, 100, 80, BLUE_TBGR), "eglRedrawWindowRISCOS from another thread, after a second swap (%x)", fake_screen_pixel(110,260));
    { EGLint d[12] = { 0,0,5,5, 40,40,5,5, 80,70,5,5 };
      p = fake_r3d_presents; eglSwapBuffersWithDamageKHR(dpy, w1, d, 3);
      CHECK(fake_r3d_presents == p + 1, "one present for 3 damage rectangles: %d presents", fake_r3d_presents - p); }
    /* two waiters */
    cws = (PFNEGLCLIENTWAITSYNCKHRPROC) eglGetProcAddress("eglClientWaitSyncKHR");
    fw.y = eglCreateSyncKHR(dpy, EGL_SYNC_FENCE_KHR, NULL);
    fake_gpu_fence_done = 1; fake_fence_hold = 1; fake_fence_freed_in_use = 0;
    pthread_create(&t1, NULL, wait_thread, NULL); while (fake_fence_in_wait < 1) usleep(1000);
    pthread_create(&t2, NULL, wait_thread, NULL); while (fake_fence_in_wait < 2) usleep(1000);
    fake_fence_hold = 2; usleep(100000); fake_fence_hold = 0;
    pthread_join(t1, NULL); pthread_join(t2, NULL);
    CHECK(!fake_fence_freed_in_use, "two threads wait for one sync: its fence outlives both waits");
    ((PFNEGLDESTROYSYNCKHRPROC) eglGetProcAddress("eglDestroySyncKHR"))(dpy, fw.y);
    fake_gpu_fence_done = 0;
    { EGLint d[8] = { 10, 10, 2147483647, 2147483647, 0, 0, 5, 5 };
      p = fake_r3d_presents; clear(1,0,0); eglSwapBuffersWithDamageKHR(dpy, w1, d, 2);
      CHECK(RGB(fake_screen_pixel(190,255)) == RGB(RED_TBGR), "a huge damage rectangle is clipped, not skipped (%x)", fake_screen_pixel(190,255)); }
    p = fake_gpu_fences - fake_gpu_fences_destroyed;
    eglCreateSyncKHR(dpy, EGL_SYNC_FENCE_KHR, NULL);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, w1); eglDestroySurface(dpy, w2);
    /* F: many work area surfaces over a plotted one */
    fake_r3d_on = 0; fake_r3d_present = 0;
    { EGLContext o; EGLSurface base, sub[16]; int x, y, n = 0;
      EGLint wa[] = { EGL_WORK_AREA_X_RISCOS, 0, EGL_WORK_AREA_Y_RISCOS, 0, EGL_WORK_AREA_WIDTH_RISCOS, 10, EGL_WORK_AREA_HEIGHT_RISCOS, 10, EGL_NONE };
      o = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
      fake_open_window(0x3301, 200, 300, 400, 460, 0, 0);
      base = eglCreateWindowSurface(dpy, cfg, 0x3301, NULL);
      for (y = 0; y < 4; y++) for (x = 0; x < 4; x++) { wa[1] = 10 + x * 40; wa[3] = -(10 + y * 36); sub[n++] = eglCreateWindowSurface(dpy, cfg, 0x3301, wa); }
      eglMakeCurrent(dpy, base, base, o); clear(0,0,1);
      memset(fake_screen.mem, 0, fake_screen.w * fake_screen.h * 4);
      eglSwapBuffers(dpy, base);
      { int bad = 0; for (y = 0; y < 80; y++) for (x = 0; x < 100; x++) { int in = 0, i, j; for (i=0;i<4;i++) for(j=0;j<4;j++) if (x>=5+i*20&&x<15+i*20&&y>=5+j*18&&y<15+j*18) in=1;
          if (!in && RGB(fake_screen_pixel(100+x,250+y)) != RGB(BLUE_TBGR)) bad++; }
        CHECK(!bad, "16 subwindows: %d pixels between them not drawn", bad); }
      eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    eglTerminate(dpy);
    CHECK(fake_gpu_fences - fake_gpu_fences_destroyed == p, "eglTerminate: %d GPU fences leaked", fake_gpu_fences - fake_gpu_fences_destroyed - p);
}
int main(void)
{
    /* Keep every allocation and the test stack below 2 GB (32-bit SWI registers). */
    pthread_attr_t attr;
    pthread_t t;
    size_t stack_size = 8 << 20;
    void *stack;

    mallopt(M_ARENA_MAX, 1);           /* threads use the brk heap too */
    mallopt(M_MMAP_MAX, 0);
    mallopt(M_TOP_PAD, 64 << 20);
    /* At 1.5 GB, well clear of the brk heap (which must be free to grow:
       when brk is blocked glibc falls back to mmap, far above 4 GB). */
    stack = mmap((void *) 0x60000000, stack_size, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (stack == MAP_FAILED) { perror("mmap"); return 2; }
    pthread_attr_init(&attr);
    pthread_attr_setstack(&attr, stack, stack_size);
    pthread_create(&t, &attr, run, NULL);
    pthread_join(t, NULL);

    printf("%d checks, %d failures: %s\n", checks, failures, failures ? "FAIL" : "ALL PASS");
    return failures != 0;
}
