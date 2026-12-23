/*
 * eglext_riscos.h - RISC OS additions to EGL (riscos-mesa).
 *
 * PROVISIONAL: the extension name, functions and enum values below are not
 * registered with Khronos. The enum values come from the top of the EGL
 * range, which Khronos has not handed out, and may change if a block is
 * registered.
 *
 * EGL_RISCOS_wimp_window
 *   EGLNativeWindowType is a Wimp window handle. By default a window surface
 *   covers the window's visible area (it stays put when the window scrolls)
 *   and follows its size: after the window is resized, the next
 *   eglSwapBuffers shows the finished frame, then resizes the surface for the
 *   next one (query EGL_WIDTH/EGL_HEIGHT to set your viewport).
 *
 *   Giving EGL_WORK_AREA_WIDTH_RISCOS and EGL_WORK_AREA_HEIGHT_RISCOS (pixels)
 *   instead makes a fixed-size surface at a work area position (top left
 *   corner at EGL_WORK_AREA_X_RISCOS, EGL_WORK_AREA_Y_RISCOS, in OS units,
 *   y usually <= 0). It scrolls with the work area, so you can put a GL
 *   view inside a window that has other content. Work area surfaces in a
 *   window stack in creation order (later ones on top).
 *
 *   The library never calls Wimp_Poll: the task owns its event loop. On a
 *   Redraw_Window_Request call eglRedrawWindowRISCOS with the poll block. It
 *   runs the Wimp_RedrawWindow loop and plots every EGL surface in that
 *   window, returning EGL_FALSE (without starting a redraw) if the window
 *   has none. If you draw other things in the same window, run the loop
 *   yourself and call eglPlotSurfaceRISCOS for each rectangle instead.
 *
 *   The native window EGL_RISCOS_SCREEN_WINDOW (-1) is the whole screen, for
 *   full screen / single tasking programs. By default GL renders into a
 *   sprite that eglSwapBuffers plots after the vsync wait.
 *   EGL_SCREEN_BANKS_RISCOS = 2 or 3 at creation (EXPERIMENTAL: tears on the
 *   Pi 4 so far) renders into a hidden screen bank instead, shown on swap
 *   (OS_Byte 113), in a 32bpp mode in the config's pixel order when screen
 *   memory allows (eglQuerySurface gives the number used, 0 = none). Bank
 *   surfaces don't preserve their contents (EGL_SWAP_BEHAVIOR is
 *   EGL_BUFFER_DESTROYED; setting EGL_BUFFER_PRESERVED goes back to the
 *   sprite). EGL_RENDER_BUFFER = EGL_SINGLE_BUFFER draws straight into the
 *   visible screen (no copy; you see the frame being drawn).
 *
 *   Swap interval: full screen, eglSwapBuffers waits for vertical sync
 *   (OS_Byte 19) that many times. In a desktop window it doesn't wait
 *   (that would stop every task); pace frames with Wimp_PollIdle instead.
 *   (A window shown through a hardware overlay is the exception: see
 *   EGL_RISCOS_overlay below.)
 *
 *   High resolution (EX0 EY0, "180 dpi") desktops: one OS unit is one
 *   pixel there, so a window opened at the program's size in pixels is
 *   half as wide and high as in a normal mode. A window scale shows each
 *   pixel as scale x scale screen pixels, as SDL's RISC OS driver does:
 *     scale = eglWindowScaleRISCOS(dpy, width, height);
 *       (2 in an EX0 EY0 mode if that fits on the screen, else 1; the user
 *       can set EGL$WindowScale to 1-4 to choose for every program)
 *     open the window (width * scale) << XEigFactor by
 *       (height * scale) << YEigFactor OS units;
 *     EGL_WINDOW_SCALE_RISCOS = scale in eglCreateWindowSurface's
 *       attributes (or EGL_DONT_CARE: the desktop's scale, followed when
 *       the mode changes).
 *   A visible-area surface then renders at the visible area's size divided
 *   by the scale (EGL_WIDTH/EGL_HEIGHT report it: width x height here),
 *   stretched over the visible area; a work area surface renders at its
 *   EGL_WORK_AREA_WIDTH/HEIGHT_RISCOS and is shown scale times that size.
 *   Pointer positions: (OS units from the visible area's left
 *   >> XEigFactor) / scale. eglSurfaceAttrib changes the scale at any time
 *   (at once: EGL_WIDTH/EGL_HEIGHT change; a program whose
 *   eglCreateWindowSurface call is in code it can't change sets it just
 *   after); eglQuerySurface gives the scale in use. Not
 *   for full screen surfaces; a render size (below) takes precedence. The
 *   default is 1: pixel for pixel, as before.
 *
 *   EGL_NATIVE_VISUAL_ID of a config is the RISC OS ModeFlags colour order
 *   of its pixels: 0 (0x00BBGGRR, as sprite type 6), 0x4000 (0x00RRGGBB),
 *   or 0x0080 (16 bits: 5:6:5 with red in bits 0-4, as sprite type 10 and
 *   a C64K mode). The configs matching the current screen mode have the
 *   lowest IDs, and in a 16 bpp mode the 5:6:5 ones sort first.
 */
#ifndef EGLEXT_RISCOS_H
#define EGLEXT_RISCOS_H

#include <EGL/egl.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef EGL_RISCOS_wimp_window
#define EGL_RISCOS_wimp_window 1

#define EGL_RISCOS_SCREEN_WINDOW        ((EGLNativeWindowType) -1)

#define EGL_WORK_AREA_X_RISCOS          0x3FF0
#define EGL_WORK_AREA_Y_RISCOS          0x3FF1
#define EGL_WORK_AREA_WIDTH_RISCOS      0x3FF2
#define EGL_WORK_AREA_HEIGHT_RISCOS     0x3FF3
/* Full screen: screen banks to flip between; creation (0, 2, 3) and query */
#define EGL_SCREEN_BANKS_RISCOS         0x3FF4
/* Window scale for high resolution (EX0 EY0) desktops: creation, query,
   eglSurfaceAttrib; 1 to 4 or EGL_DONT_CARE */
#define EGL_WINDOW_SCALE_RISCOS         0x3FF9

/* Hardware overlay for a visible-area window surface (EGL_RISCOS_overlay,
   below): creation attribute, eglSurfaceAttrib and eglQuerySurface. */
#define EGL_OVERLAY_RISCOS              0x3FF6

/* Render size of a visible-area window surface or the full screen,
   scaled to fill the window or screen when shown (EGL_RISCOS_overlay,
   below): creation attributes (both or neither), eglSurfaceAttrib (0 =
   follow the window again) and eglQuerySurface. From riscos-mesa
   20.3.5-29 also for a work area surface (creation only, not with
   EGL_WINDOW_SCALE_RISCOS): the surface is the render size, and
   EGL_WORK_AREA_WIDTH/HEIGHT_RISCOS are the size it's shown at in the
   work area, any scale (stretched by the GPU's present where there is
   one, otherwise by the CPU's plot). A program writing its pictures
   itself (EGL_KHR_lock_surface) can then convert at the picture's own
   size and leave the scaling to EGL. */
#define EGL_RENDER_WIDTH_RISCOS         0x3FF7
#define EGL_RENDER_HEIGHT_RISCOS        0x3FF8

/* eglQuerySurface only (riscos-mesa 20.3.5-26): EGL_TRUE when a window
   surface's frames are shown by the GPU itself (natively on a Pi 4, the
   GPU library drawing and V3DRender 0.31 or later presenting into the
   window's visible rectangles; from 20.3.5-29 also EtnaRender on the
   i.MX6), EGL_FALSE when they're plotted by the CPU or shown through an
   overlay. As EGL_OVERLAY_RISCOS, it says how the last frames were shown,
   so ask after a swap. EGL_OVERLAY_RISCOS gives 0 for a presented window
   as for a plotted one: a program that shows how its window is drawn asks
   this as well. */
#define EGL_PRESENT_RISCOS              0x3FFD

/* eglQuerySurface only (riscos-mesa 20.3.5-26): how long, in microseconds,
   eglSwapBuffers on this window surface would wait for the vsync now (0:
   it wouldn't; -1: not known). With eglSwapWouldWaitRISCOS's "yes", a
   program can spend most of the wait polling the Wimp and swap in time for
   the vsync rather than after it (SDL's driver does). */
#define EGL_SWAP_WAIT_US_RISCOS         0x3FFE

/* eglSurfaceAttrib and eglQuerySurface (riscos-mesa 20.3.5-32): EGL_TRUE
   lets the GPU's presents of this window surface (its swaps, and
   eglPresentImageRISCOS) return once queued: each is waited for at the
   next present instead, so the GPU copies while the program makes its
   next picture (on the i.MX6; elsewhere nothing changes). The cost: a
   window or menu opened over the picture in those few milliseconds can
   have that picture copied over it, until the next redraw. With
   eglPresentImageRISCOS the image's memory may then be read until the
   next present of the surface returns (or eglDestroyImageKHR,
   eglDestroySurface, or a swap or present with nothing of the window to
   see), so a decoder's buffer is given back one picture later. EGL_FALSE (the
   default; *Set EGL$PresentLate 1 makes EGL_TRUE every surface's
   default): waited for before returning. */
#define EGL_PRESENT_LATE_RISCOS         0x3FEF


/* ModeFlags colour order bits reported as EGL_NATIVE_VISUAL_ID */
#define EGL_RISCOS_VISUAL_TBGR          0x0000
#define EGL_RISCOS_VISUAL_TRGB          0x4000
#define EGL_RISCOS_VISUAL_565           0x0080

typedef EGLBoolean (EGLAPIENTRYP PFNEGLREDRAWWINDOWRISCOSPROC) (EGLDisplay dpy, int *block);
typedef EGLBoolean (EGLAPIENTRYP PFNEGLPLOTSURFACERISCOSPROC) (EGLDisplay dpy, EGLSurface surface, const int *block);
typedef EGLint (EGLAPIENTRYP PFNEGLWINDOWSCALERISCOSPROC) (EGLDisplay dpy, EGLint width, EGLint height);

#ifdef EGL_EGLEXT_PROTOTYPES
EGLAPI EGLBoolean EGLAPIENTRY eglRedrawWindowRISCOS (EGLDisplay dpy, int *block);
EGLAPI EGLBoolean EGLAPIENTRY eglPlotSurfaceRISCOS (EGLDisplay dpy, EGLSurface surface, const int *block);
EGLAPI EGLint EGLAPIENTRY eglWindowScaleRISCOS (EGLDisplay dpy, EGLint width, EGLint height);
#endif

#endif /* EGL_RISCOS_wimp_window */

/*
 * EGL_RISCOS_overlay
 *   A window surface that covers a window's visible area can be shown
 *   through a hardware overlay (the VideoOverlay module). Opt-in: the
 *   program asks for it (EGL_OVERLAY_RISCOS, below), or the user sets
 *   EGL$Overlay on. Then, when one can be had,
 *   eglSwapBuffers copies the finished frame into an overlay buffer and the
 *   display hardware shows it, switching buffers at vsync, instead of the
 *   frame being plotted into the window. GL still renders into ordinary
 *   memory. Everything else falls back to plotting, as before: VideoOverlay not loaded (load it in !Run with
 *     RMEnsure VideoOverlay 0.00 IfThere System:Modules.VideoOverlay Then RMLoad System:Modules.VideoOverlay
 *   ), no overlay of that size or format, a surface bigger than 2048
 *   pixels each way or 2048x1200 pixels in all, the GPU short of memory, any
 *   error, work area surfaces, full screen and DispmanX surfaces. The
 *   overlay is made once the program is animating (3 swaps in a row, each
 *   within a quarter of a second of the last).
 *
 *   On the Raspberry Pi the overlay sits over the whole desktop, so while
 *   any window or menu overlaps the surface the overlay is hidden and the
 *   frame is plotted instead; it comes back when nothing overlaps. This is
 *   checked at every eglSwapBuffers and eglRedrawWindowRISCOS. A program
 *   that stops swapping for a while (a paused video) should call
 *   eglCheckOverlaysRISCOS(dpy) on null events (a few times a second):
 *   a quarter of a second after the last swap it hides the overlay and
 *   plots the last frame instead, as without an overlay, until the next
 *   eglSwapBuffers, which shows through the overlay again at once.
 *
 *   With an overlay, eglSwapBuffers waits for a vsync when the previous
 *   frame was shown less than a frame ago (the switch happens at the next
 *   vsync, and writing sooner would tear), unless the swap interval is 0.
 *   Full screen surfaces with screen banks likewise wait only until swap
 *   interval vsyncs have passed since the last switch.
 *   eglSwapWouldWaitRISCOS(dpy, surface) says whether a swap right now
 *   would block like that: a program with other work to do (decoding the
 *   next video frame) does it and swaps on its next pass instead.
 *
 *   Render size: EGL_RENDER_WIDTH_RISCOS / EGL_RENDER_HEIGHT_RISCOS (both,
 *   at creation, or either with eglSurfaceAttrib at any time; 0 = follow
 *   the window again) fix the size a visible-area window surface or the
 *   full screen surface renders at; the frame is stretched to fill the
 *   window's visible area or the screen. Through an overlay the display
 *   hardware scales it at no cost; otherwise the sprite plot scales it
 *   (OS_SpriteOp 52). EGL_WIDTH/EGL_HEIGHT report the render size;
 *   pointer positions must be scaled by the program. Full screen with a
 *   render size uses the sprite plot (no direct rendering or banks).
 *
 *   A Basic overlay covers everything on the screen over its rectangle:
 *   anything that should be seen over the picture (a HUD, subtitles,
 *   statistics) must be drawn into the surface. And while any window
 *   overlaps the surface the frames are plotted, which is much slower:
 *   open a program's own windows beside the picture, not over it.
 *
 *   Turning it on and off ("hardware acceleration"):
 *     program:  EGL_OVERLAY_RISCOS = EGL_TRUE in eglCreateWindowSurface's
 *               attributes, or eglSurfaceAttrib(dpy, surface,
 *               EGL_OVERLAY_RISCOS, EGL_TRUE / EGL_FALSE) at any time,
 *               e.g. from a menu option. Without either, no overlay
 *               (unless the user turns them on).
 *     user:     *Set EGL$Overlay on    every program that hasn't said
 *                                      EGL_FALSE ("yes" and "1" too);
 *               *Set EGL$Overlay off   no program, whatever it asked for
 *                                      ("no" and "0" too).
 *   eglQuerySurface(EGL_OVERLAY_RISCOS): 0 not using an overlay, 1 shown
 *   through one, 2 has one but it's hidden (something overlaps the window).
 */
#ifndef EGL_RISCOS_overlay
#define EGL_RISCOS_overlay 1
typedef EGLBoolean (EGLAPIENTRYP PFNEGLCHECKOVERLAYSRISCOSPROC) (EGLDisplay dpy);
typedef EGLBoolean (EGLAPIENTRYP PFNEGLSWAPWOULDWAITRISCOSPROC) (EGLDisplay dpy, EGLSurface surface);
#ifdef EGL_EGLEXT_PROTOTYPES
EGLAPI EGLBoolean EGLAPIENTRY eglCheckOverlaysRISCOS (EGLDisplay dpy);
EGLAPI EGLBoolean EGLAPIENTRY eglSwapWouldWaitRISCOS (EGLDisplay dpy, EGLSurface surface);
#endif
#endif /* EGL_RISCOS_overlay */

/*
 * EGL_RISCOS_platform_wimp (client extension, needs EGL_EXT_platform_base)
 *   eglGetPlatformDisplayEXT(EGL_PLATFORM_RISCOS, NULL, NULL) gives the same
 *   display as eglGetDisplay(EGL_DEFAULT_DISPLAY); native_display must be
 *   NULL. For eglCreatePlatformWindowSurfaceEXT native_window points to an
 *   int holding the Wimp window handle (or -1 for the whole screen). For
 *   eglCreatePlatformPixmapSurfaceEXT native_pixmap is the sprite pointer,
 *   as for eglCreatePixmapSurface.
 */
#ifndef EGL_RISCOS_platform_wimp
#define EGL_RISCOS_platform_wimp 1
#define EGL_PLATFORM_RISCOS             0x3FF5
#endif /* EGL_RISCOS_platform_wimp */

/*
 * EGL_RISCOS_renderer
 *   Where the RISC3D module has a driver (a hardware path; on RISC OS on
 *   Linux, Linux's graphics driver), OpenGL 2.1, OpenGL ES 1.1 and 2.0 contexts
 *   are drawn by it instead of by OSMesa in software.
 *   EGL_CONTEXT_SOFTWARE_RISCOS = EGL_TRUE in eglCreateContext's
 *   attributes asks for OSMesa all the same: for a program that needs
 *   what only OSMesa gives, such as an EGLImage texture that follows its
 *   sprite (RISC3D textures are copies). eglQueryContext with it says
 *   which a context got: EGL_TRUE OSMesa, EGL_FALSE RISC3D.
 */
#ifndef EGL_RISCOS_renderer
#define EGL_RISCOS_renderer 1
#define EGL_CONTEXT_SOFTWARE_RISCOS     0x3FFA
#endif /* EGL_RISCOS_renderer */

/*
 * EGL_RISCOS_gl_thread (riscos-mesa 20.3.5-35 and later)
 *   Listed where the GPU library (libMesaGPU) draws. With the MWC module
 *   (Multicore) loaded, a context's OpenGL work can go on another core:
 *   the program's calls are only recorded, and a thread of Mesa's own on
 *   one of MWC's worker cores carries them out while the program goes on.
 *   Worth it for a program whose main thread spends long in OpenGL (many
 *   draws a frame). In eglCreateContext's attributes:
 *     EGL_CONTEXT_GL_THREAD_RISCOS: EGL_FALSE none (the default); EGL_TRUE
 *     or 2 one; 3 one, with a third colour buffer.
 *   The program needs UnixLib 5.0.3.13 or later. Where MWC isn't loaded
 *   there's no thread and nothing changes, so it can always be asked for;
 *   eglQueryContext with it says whether the context has one.
 *   What changes with one: a swap less than a second after the last shows
 *   the frame before it (with 3, two before), as it doesn't wait for the
 *   thread. So it's for programs that draw frame after frame, not for
 *   ones that draw when something changes. Calls that give a value back (glGet..., glReadPixels, a
 *   mapped buffer, glGetError) wait for it, and so do glTexImage2D and
 *   glTexSubImage2D from the program's memory (not from a pixel buffer
 *   object): keep them out of the frame.
 */
#ifndef EGL_RISCOS_gl_thread
#define EGL_RISCOS_gl_thread 1
#define EGL_CONTEXT_GL_THREAD_RISCOS    0x3FEE
#endif /* EGL_RISCOS_gl_thread */

/*
 * EGL_RISCOS_image_memory (riscos-mesa 20.3.5-23 and later)
 *   Listed in the display's EGL_EXTENSIONS only where the GPU library
 *   (libMesaGPU, natively: RISC3D with V3DRender on a Pi 4) draws OpenGL
 *   ES, and the program carries it. An EGLImage over the program's own
 *   memory, which the GPU draws into (or reads) in place, with no copy:
 *
 *     img = eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS,
 *                             (EGLClientBuffer) pixels, attribs);
 *
 *   attribs: EGL_WIDTH and EGL_HEIGHT (1 to 4096); EGL_ROW_BYTES_RISCOS
 *   (the bytes from one row to the next: a multiple of 16, at least 4 x
 *   width; default 4 x width); EGL_LINUX_DRM_FOURCC_EXT, the byte order:
 *   DRM_FORMAT_ARGB8888 (B,G,R,A bytes, as cairo's ARGB32; the default),
 *   DRM_FORMAT_XRGB8888, DRM_FORMAT_ABGR8888 (R,G,B,A, as a sprite's
 *   &BBGGRR words) or DRM_FORMAT_XBGR8888. pixels must be 4 KB aligned;
 *   whole pages from it to the end of its last row are mapped into the
 *   GPU, so the program's memory should be whole pages too. It must stay
 *   where it is (not moved, freed or shrunk) while the image, or a
 *   renderbuffer or texture made from it, is left.
 *   Errors: EGL_BAD_PARAMETER (an attribute, the alignment, a context
 *   given, or no GPU library drawing here), EGL_BAD_ACCESS (that memory is
 *   an image already), EGL_BAD_ALLOC (a page has no physical page behind
 *   it even after being read, or the GPU module wouldn't map it;
 *   *Set V3DM$Trace 1 says why).
 *
 *   Then, with the context current (of the GPU library: any of its
 *   contexts, which may share objects or be current in other threads):
 *   - glEGLImageTargetRenderbufferStorageOES(GL_RENDERBUFFER, img) makes a
 *     renderbuffer of it, to be a framebuffer object's colour attachment:
 *     the GPU draws straight into the memory;
 *   - glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, img) makes a texture of
 *     it. (The GPU samples a tiled copy, made again after the GPU draws
 *     into the image; after the program writes to the memory itself, call
 *     it again.)
 *   - Row order: the memory's first row is GL's y = 0, the bottom of a
 *     framebuffer object, as with any. A program that wants the top row
 *     first draws upside down (flips y in its projection).
 *   - The frame is in the memory once the GPU has finished: glFinish, or
 *     an EGL_KHR_fence_sync fence (made after the drawing: riscos-mesa's
 *     fences finish when made) and eglClientWaitSyncKHR, in any thread. The
 *     GPU module cleans the processor's caches, so another task can read
 *     the memory then.
 *   - eglDestroyImageKHR; the memory stays mapped while a renderbuffer or
 *     texture made from it is left.
 *   - (20.3.5-32) eglImageDamageRISCOS(dpy, img, rects, n_rects), through
 *     eglGetProcAddress: the parts of the memory that change in the frames
 *     drawn from now on, until the next call (rects: n_rects of x, y,
 *     width, height, in the image's pixels, y the memory's row, so GL's y
 *     in a framebuffer object on it); n_rects 0: the whole image. When the
 *     GPU finishes a frame it need only write those rectangles (rounded out
 *     to its own grid) into the memory; the rest of the memory may keep its
 *     old contents, so drawing outside them may not reach it. Call it in
 *     the thread that draws into the image, before each frame. It matters
 *     on the i.MX6, where the frame is drawn into a tiled copy and copied
 *     into the memory at each flush: with it, a small change costs a small
 *     copy, from the image's second frame on. Elsewhere it changes nothing.
 *     EGL_FALSE with EGL_BAD_PARAMETER: not a memory image, or a negative
 *     size.
 *
 * EGL_RISCOS_image_memory_yuv (riscos-mesa 20.3.5-32 and later; a test)
 *   Listed with EGL_RISCOS_image_memory while the GPU can convert YUV
 *   pictures now (asked each time EGL_EXTENSIONS is read). On the i.MX6:
 *   EtnaRender 0.26 or later, with its 2D setting on (*EtnaRender 2d on).
 *   A hardware video decoder's picture, its planes at offsets in one block
 *   of the program's memory, as an image for textures, the same call with
 *   EGL_EXT_image_dma_buf_import's attributes:
 *
 *     EGLint a[] = { EGL_WIDTH, 1280, EGL_HEIGHT, 720,
 *         EGL_LINUX_DRM_FOURCC_EXT, DRM_FORMAT_YUV420,   (or YVU420, NV12)
 *         EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0, EGL_DMA_BUF_PLANE0_PITCH_EXT, 1280,
 *         EGL_DMA_BUF_PLANE1_OFFSET_EXT, u, EGL_DMA_BUF_PLANE1_PITCH_EXT, 640,
 *         EGL_DMA_BUF_PLANE2_OFFSET_EXT, v, EGL_DMA_BUF_PLANE2_PITCH_EXT, 640,
 *         EGL_YUV_COLOR_SPACE_HINT_EXT, EGL_ITU_REC709_EXT,  (or 601, the default)
 *         EGL_SAMPLE_RANGE_HINT_EXT, EGL_YUV_NARROW_RANGE_EXT,  (the default)
 *         EGL_NONE };
 *     img = eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS,
 *                             (EGLClientBuffer) base, a);
 *     glEGLImageTargetTexture2DOES(GL_TEXTURE_EXTERNAL_OES, img);
 *
 *   base 4 KB aligned. NV12: planes 0 and 1 (Y, then U and V interleaved);
 *   YVU420: plane 1 is V, plane 2 U. On the i.MX6: sizes even, plane
 *   offsets and pitches multiples of 8, the two chroma pitches the same.
 *   The texture samples RGB (samplerExternalOES, or a GL_TEXTURE_2D
 *   sampler): the GPU makes an RGB copy of the picture each time the
 *   image is bound, so bind it again each time the memory has a new
 *   picture (a decoder's buffer used again): that bind is what says so.
 *   Hold the picture's memory until the GPU has drawn with it (a fence
 *   after the draw). One image per block of memory (EGL_BAD_ACCESS for a
 *   second). For textures only: as a renderbuffer it does nothing.
 *   Errors: EGL_BAD_MATCH (a format, colour space or range the GPU can't
 *   convert now: the i.MX6's 2D core does BT.601 and BT.709 at video range
 *   only; *Set V3DM$Trace 1 says why), EGL_BAD_PARAMETER (an attribute,
 *   the alignment, a plane's pitch missing), EGL_BAD_ACCESS, EGL_BAD_ALLOC.
 *
 *   eglPresentImageRISCOS(dpy, surface, img), through eglGetProcAddress
 *   (20.3.5-32): the picture shown as a window surface's, straight onto
 *   the screen by the GPU, with no GL draw: RISC3D's YUV present (RISC3D
 *   0.18 with EtnaRender 0.28 on the i.MX6: the 2D core converts and
 *   scales it into the window's visible rectangles, about 6 ms for 720p,
 *   bilinear when scaled to the size the surface is shown at). Timed as a
 *   swap (the surface's swap interval), and follows the window's size as a
 *   swap does. When it returns the picture is in
 *   the screen, so the decoder can have the buffer back. Redraws of the
 *   window show it again until the surface's next eglSwapBuffers (its own
 *   GL frame) or another call. For pictures with nothing drawn over them:
 *   to put subtitles or a panel over it, draw with GL instead (bind the
 *   image to a texture). The image's Y plane must start at its memory's
 *   start (plane 0 offset 0). EGL_FALSE with EGL_BAD_MATCH: the GPU
 *   can't present it here or now (RISC3D before 0.18, the 2D core's
 *   setting off, a surface on an overlay or the whole screen, a work area
 *   surface that isn't its window's only EGL surface): draw it with GL. EGL_BAD_PARAMETER: not a YUV image.
 *
 *   (with EtnaRender 0.28 the conversion is queued at
 *   the bind, which doesn't wait for it (about 6 ms for 720p on the
 *   i.MX6's 2D core); the GPU's draw that samples it is ordered after it.
 *   With 0.26 or 0.27 the bind waits for it. Mesa's tiled copy of the RGB
 *   is made when it's next sampled.)
 */
#ifndef EGL_RISCOS_image_memory
#define EGL_RISCOS_image_memory 1
#define EGL_MEMORY_RISCOS               0x3FFB
#define EGL_ROW_BYTES_RISCOS            0x3FFC
/* (20.3.5-32) eglGetSyncAttribKHR of an EGL_SYNC_FENCE_KHR made in a GPU
   context: the GPU module's own number for the fence, never waiting
   (EtnaRender: the etnaviv fence, good from any task on the GPU;
   V3DRender 0.59 on: its queue << 29 | job form). Give it
   to RISC3D: RISC3D_Wait, or a present's R3D_PRESENT_IN_FENCE, so another
   task can show the frame once the GPU has drawn it, image memory
   included. 0: nothing to wait for (done, or this GPU gives no such
   number: wait with eglClientWaitSyncKHR). Unsigned, in an EGLint. */
#define EGL_SYNC_GPU_FENCE_RISCOS       0x3FFF
#ifndef EGL_LINUX_DRM_FOURCC_EXT
#define EGL_LINUX_DRM_FOURCC_EXT        0x3271
#endif
typedef EGLBoolean (EGLAPIENTRYP PFNEGLIMAGEDAMAGERISCOSPROC) (EGLDisplay dpy, EGLImage image,
                                                               const EGLint *rects, EGLint n_rects);
#ifdef EGL_EGLEXT_PROTOTYPES
EGLAPI EGLBoolean EGLAPIENTRY eglImageDamageRISCOS(EGLDisplay dpy, EGLImage image, const EGLint *rects,
                                                   EGLint n_rects);
#endif
/* (20.3.5-32) EGL_RISCOS_image_memory_yuv: a YUV image shown as a window
   surface's picture, straight onto the screen (see above) */
typedef EGLBoolean (EGLAPIENTRYP PFNEGLPRESENTIMAGERISCOSPROC) (EGLDisplay dpy, EGLSurface surface,
                                                                EGLImage image);
#ifdef EGL_EGLEXT_PROTOTYPES
EGLAPI EGLBoolean EGLAPIENTRY eglPresentImageRISCOS(EGLDisplay dpy, EGLSurface surface, EGLImage image);
#endif
#endif /* EGL_RISCOS_image_memory */

/*
 * riscos_mesa_pick_renderer (riscos-mesa 20.3.5-19 and later)
 *   riscos-mesa's one choice of renderer, which eglCreateContext and SDL's
 *   GL windows both follow: for api EGL_OPENGL_API or EGL_OPENGL_ES_API
 *   and the version asked for (0, 0: none), RISCOS_MESA_SOFTWARE (OSMesa)
 *   or RISCOS_MESA_RISC3D. LIBGL_ALWAYS_SOFTWARE or RISC3D$Disable set
 *   (system variables) give software. RISCOS_MESA_RISC3D covers both
 *   kinds of RISC3D driver: a command stream (RISC OS on Linux), and a
 *   GPU module (a DRM device, natively), whose Mesa driver runs in the
 *   program when it has the GPU library (libMesaGPU). RISCOS_MESA_V3D is
 *   not returned (kept so that the number isn't reused).
 */
#define RISCOS_MESA_SOFTWARE 0
#define RISCOS_MESA_RISC3D   1
#define RISCOS_MESA_V3D      2
EGLAPI int EGLAPIENTRY riscos_mesa_pick_renderer (unsigned int api, int major, int minor);

#ifdef __cplusplus
}
#endif

#endif /* EGLEXT_RISCOS_H */
