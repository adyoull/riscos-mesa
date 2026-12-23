# RISC OS EGL programming guide

For riscos-mesa v20.3.5-34 (December 2026). Andrew Youll.

> **New to OpenGL, EGL or cross-compiling?** Start with the devkit's
> beginner's guide (`README.md` at the top of the devkit, `devkit/README.md`
> in the repository) and its six commented example programs
> (`examples/`). They go from nothing to a running RISC OS application and
> explain why each step is done. This guide is the full reference: come
> back to it when you need a feature the examples don't show.

## Overview

`libEGL` gives RISC OS programs the standard Khronos way to set up OpenGL: EGL 1.4 on top of Mesa's software renderer (OSMesa), with desktop OpenGL 2.1 (GLSL 1.20), OpenGL ES 1.1 and OpenGL ES 2.0. You write ordinary EGL and GL code; the library handles Wimp windows, full screen and sprites. Code written for the Raspberry Pi's Khronos stack can keep its DispmanX window code through a compatibility library.

- **Where it comes from:** riscos-mesa, release v20.3.5-3 or later; the standard extensions need v20.3.5-4, OpenGL ES and DispmanX compatibility v20.3.5-5, images (sprites as textures) v20.3.5-7, and the EGL 1.4 thread and context rules (see [Choosing configs and creating contexts](#choosing-configs-and-creating-contexts)) v20.3.5-8, hardware overlays and the render size (`EGL_RISCOS_overlay`) v20.3.5-9 (first run on a Pi, and the 2048x1200 overlay size limit, in v20.3.5-10). The GPU through RISC3D (`EGL_RISCOS_renderer`, OpenGL 3 and OpenGL ES 3) and the shared libraries for mixed programs (`lib/shared`, !MesaLibs) need v20.3.5-19; the Pi 4's GPU on native RISC OS (V3DRender, `libMesaGPU`), `EGL$SwapInterval` and late direct full screen frames not waiting for another vsync, v20.3.5-20; !MesaLibs installing the so/2 loader, v20.3.5-21; RISC3D's allocated SWIs (RISC3D module 0.05 or later), v20.3.5-22; `EGL_MESA_platform_surfaceless`, shared contexts current in several threads on the GPU, and the GPU drawing into the program's own memory (`EGL_RISCOS_image_memory`), v20.3.5-23; 16-bit (5:6:5) configs (`EGL_RISCOS_VISUAL_565`), and natively on a Pi 4 windows shown by the GPU itself under menus and other windows (V3DRender 0.31 or later; scaled windows with 0.38), v20.3.5-24; overlapped frames on the GPU, `EGL_PRESENT_RISCOS` and `EGL_SWAP_WAIT_US_RISCOS`, and the shader disk cache, and RISC3D's stats panel in window and full-screen frames (`*Set RISC3D$HUD on`), v20.3.5-26; GPU fences for `eglCreateSyncKHR` in GPU contexts, the GL functions only Mesa 26 has from `eglGetProcAddress`, work area surfaces shown by the GPU, and other threads running while one waits for the GPU (`*V3DRender sleep on`, V3DRender 0.52 or later and UnixLib 5.0.3.13-rc12 or later), v20.3.5-27; the i.MX6's GPU (EtnaRender) through `libMesaGPU`, v20.3.5-29; the RK3399's Mali GPU (PanRender, Mesa's panfrost), v20.3.5-30. The devkit (`riscos-mesa-devkit-VERSION.tgz`) has `lib/libEGL.a`, `lib/libOSMesa.a`, `lib/libbcm_host.a`, the GPU library `lib/libMesaGPU.a`, the shared libraries in `lib/shared` and the headers: `include/EGL/`, `include/GL/`, `include/GLES/`, `include/GLES2/`, with this guide and the porting guides in `docs/`.
- **Runs on:** RISC OS 5 on ARMv7 or later with VFPv3 (Raspberry Pi 2, 3, 4; Cortex-A8/A9/A15 boards such as the BeagleBoard-xM, PandaBoard, ARMini and Titanium), with SharedUnixLibrary and ARMEABISupport loaded. Not the Pi 1 or Zero (ARMv6). Tested on a Pi 4.
- **Toolchain:** GCCSDK GCC 10 (`arm-riscos-gnueabihf`), static ELF programs.
- **The GPU:** the program doesn't choose between the GPU and software: RISC3D decides. Where RISC3D has a GPU driver (loaded at start-up by !RISC3D in !Boot.Resources: Linux3D on RISC OS on Linux, V3DRender on a Pi 4 running RISC OS, the latter with the program linked with `-lMesaGPU`), contexts are drawn by the GPU instead of riscos-mesa's software renderer, with nothing to change in the program; `EGL_VERSION` mentions RISC3D when it draws. That adds OpenGL ES 3.0/3.1, and under RISC OS on Linux OpenGL 3.0/3.1 (compatibility), which only RISC3D gives (natively on a Pi 4, OpenGL stays at 2.1). To carry the GPU library, link `-Wl,-u,riscos_mesa_gpu -lMesaGPU` after `-lOSMesa` (static) or `-lMesaGPU` (mixed); programs without it draw in software on a native Pi 4. `v3d/README.md` describes the GPU library and its `V3DM$Stats` and `V3DM$Why` variables. `LIBGL_ALWAYS_SOFTWARE` or `RISC3D$Disable` (system variables) keep everything in software. `egl/README.md` has the details: what stays in software, EGLImage textures being copies, `EGL_CONTEXT_SOFTWARE_RISCOS`.

Compile and link:

```
arm-riscos-gnueabihf-gcc -O2 -mfpu=vfpv3 -mfloat-abi=hard -fstack-clash-protection \
    -I<devkit>/include -c myprog.c
arm-riscos-gnueabihf-gcc -static myprog.o -o myprog,e1f \
    -L<devkit>/lib -lEGL -lOSMesa -lstdc++ -lz -lm
```

`-mfpu=vfpv3` keeps your program runnable everywhere the libraries run; `-mfpu=vfpv4` (fused multiply-add) would stop it running on the Cortex-A8 and A9 boards, and measured no faster on a Pi 4. `-lEGL` must come before `-lOSMesa`. Always use `-fstack-clash-protection`: GCC 10 programs on RISC OS crash seemingly at random without it. Never pass `-pthread`.

Headers to include:

```c
#define EGL_EGLEXT_PROTOTYPES 1          /* declare the extension functions */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <EGL/eglext_riscos.h>   /* RISC OS additions */
#include <GL/gl.h>
```

## Core concepts

Every EGL program follows the same five steps: get the display, initialise it, choose a config, create a surface and a context, then make them current and draw.

| EGL object | What it is on RISC OS |
| --- | --- |
| Display | The screen. Only `EGL_DEFAULT_DISPLAY` (0) is accepted. |
| Config | A pixel format: RGBA 8888 plus a depth/stencil combination (0/0, 16/0, 24/0, 24/8), in one of the two 32bpp colour orders. 8 in all. |
| Context | An OpenGL 2.1 compatibility, OpenGL ES 1.1 or OpenGL ES 2.0 context (all GL state lives here). |
| Surface | Where GL draws: a window surface, a pbuffer (plain memory) or a pixmap (a sprite). |
| Image | A sprite that a GL texture reads in place (`EGL_KHR_image_pixmap`): see [Video frames as textures](#using-the-extensions). |

**Native types** (defined in `EGL/eglplatform.h` when `__riscos__` is set):

| Type | Meaning |
| --- | --- |
| `EGLNativeDisplayType` (int) | `EGL_DEFAULT_DISPLAY` (0) = the screen |
| `EGLNativeWindowType` (int) | A Wimp window handle, or `EGL_RISCOS_SCREEN_WINDOW` (-1) for the whole screen |
| `EGLNativePixmapType` (void *) | A pointer to a 32bpp sprite's header, in any sprite area |

**Colour order.** RISC OS 32bpp modes store pixels as either `0x00BBGGRR` (ModeFlags bit 14 clear, same as sprite type 6) or `0x00RRGGBB` (bit 14 set). Each config belongs to one order; `EGL_NATIVE_VISUAL_ID` tells you which (`EGL_RISCOS_VISUAL_TBGR` = 0, `EGL_RISCOS_VISUAL_TRGB` = 0x4000). Configs matching the current screen mode get the lowest IDs, so the first config `eglChooseConfig` returns is normally the right one.

**The library never calls `Wimp_Poll`.** Your task keeps its own event loop; EGL draws only when you call `eglSwapBuffers` or one of the redraw helpers.

## Quick start: a full screen program

This complete program draws a spinning triangle over the whole screen for 5 seconds (300 frames at 60 Hz), then exits.

```c
#include <stdio.h>
#include <EGL/egl.h>
#define EGL_EGLEXT_PROTOTYPES 1
#include <EGL/eglext_riscos.h>
#include <GL/gl.h>

int main(void)
{
    static const EGLint cfg_attrs[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,     /* desktop GL, not the ES default */
        EGL_SURFACE_TYPE,    EGL_WINDOW_BIT,
        EGL_NONE
    };
    EGLDisplay dpy;
    EGLConfig cfg;
    EGLint n, w, h;
    EGLSurface surf;
    EGLContext ctx;
    int frame;

    /* 1. display */
    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(dpy, NULL, NULL)) return 1;
    eglBindAPI(EGL_OPENGL_API);

    /* 2. config: the first one matches the screen's colour order */
    if (!eglChooseConfig(dpy, cfg_attrs, &cfg, 1, &n) || n < 1) return 1;

    /* 3. surface (the whole screen) and context */
    surf = eglCreateWindowSurface(dpy, cfg, EGL_RISCOS_SCREEN_WINDOW, NULL);
    ctx  = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    if (surf == EGL_NO_SURFACE || ctx == EGL_NO_CONTEXT) {
        printf("EGL error 0x%x\n", eglGetError());
        return 1;
    }

    /* 4. make current; 1 = wait for vsync on each swap */
    eglMakeCurrent(dpy, surf, surf, ctx);
    eglSwapInterval(dpy, 1);
    eglQuerySurface(dpy, surf, EGL_WIDTH, &w);
    eglQuerySurface(dpy, surf, EGL_HEIGHT, &h);
    glViewport(0, 0, w, h);

    /* 5. draw */
    for (frame = 0; frame < 300; frame++) {
        glClearColor(0.1f, 0.1f, 0.3f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glLoadIdentity();
        glRotatef(frame * 2.0f, 0, 0, 1);
        glBegin(GL_TRIANGLES);
        glColor3f(1, 0, 0); glVertex2f(-0.5f, -0.4f);
        glColor3f(0, 1, 0); glVertex2f( 0.5f, -0.4f);
        glColor3f(0, 0, 1); glVertex2f( 0.0f,  0.6f);
        glEnd();
        eglSwapBuffers(dpy, surf);      /* waits for vsync, then shows the frame */
    }

    /* 6. tidy up */
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, ctx);
    eglDestroySurface(dpy, surf);
    eglTerminate(dpy);
    return 0;
}
```

Points to note:

- **Ask for `EGL_OPENGL_BIT`.** EGL's default `EGL_RENDERABLE_TYPE` is OpenGL ES. This library's configs support both, but other EGL implementations may not, so desktop GL code should say what it needs.
- **The swap shows the frame.** GL draws into an off-screen sprite; `eglSwapBuffers` waits for vsync (if the swap interval is 1 or more) and copies it to the screen.
- **From the desktop,** this draws over it and doesn't redraw it afterwards. A desktop program should either use a window (next section) or repaint the desktop when it finishes: call `Wimp_Initialise` at the start (it needn't open a window), then `Wimp_ForceRedraw` with window handle -1 and `Wimp_CloseDown` at the end. The request has to come from a task: from a plain program the desktop is left half-repainted. The devkit's example 1 does exactly this.

## Desktop programs: GL in a Wimp window

In the desktop you create the window yourself, pass its handle to `eglCreateWindowSurface`, and keep your normal `Wimp_Poll` loop. EGL takes part in two places: `eglSwapBuffers` after each frame, and `eglRedrawWindowRISCOS` on every redraw request.

```c
/* after Wimp_Initialise, Wimp_CreateWindow and Wimp_OpenWindow: */
surf = eglCreateWindowSurface(dpy, cfg, window_handle, NULL);
eglBindAPI(EGL_OPENGL_API);                /* desktop GL (the initial API is ES) */
ctx  = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
eglMakeCurrent(dpy, surf, surf, ctx);

for (;;) {
    int block[64];
    _kernel_swi_regs r;
    r.r[0] = 0;                               /* null events on: animate */
    r.r[1] = (int) block;
    _kernel_swi(Wimp_Poll, &r, &r);
    switch (r.r[0]) {
    case 0: {                                 /* null: draw a frame */
        EGLint w, h;
        eglQuerySurface(dpy, surf, EGL_WIDTH, &w);   /* follows the window size */
        eglQuerySurface(dpy, surf, EGL_HEIGHT, &h);
        glViewport(0, 0, w, h);
        draw_scene(w, h);
        eglSwapBuffers(dpy, surf);            /* Wimp_UpdateWindow + plot */
        break;
    }
    case 1:                                   /* Redraw_Window_Request */
        if (!eglRedrawWindowRISCOS(dpy, block)) {
            /* not an EGL window: do your own redraw loop */
        }
        break;
    case 2:                                   /* Open_Window_Request */
        r.r[1] = (int) block;
        _kernel_swi(Wimp_OpenWindow, &r, &r);
        break;
    case 3:                                   /* Close_Window_Request */
        goto done;
    case 17: case 18:                         /* User_Message (Recorded) */
        if (block[4] == 0) goto done;         /* Message_Quit: must exit */
        break;
    }
}
```

**Starting the program.** A program that opens windows must be its own Wimp task: start it from the Filer (a `!Run` file or a double-clicked Obey file) or with `*WimpTask`. In a TaskWindow `Wimp_Initialise` fails with "Window Manager is currently in use", because the TaskWindow already is the program's task; check `TaskWindow_TaskInfo 0` (SWI &43380, non-zero in a TaskWindow) to tell the user to use `*WimpTask`. Full screen programs and pbuffers work from a TaskWindow.

**The window surface:**

- It covers the window's **visible area** and stays put when the window scrolls. It follows the window's size: after a resize, the next `eglSwapBuffers` shows the finished frame, then resizes the surface for the following one. Read `EGL_WIDTH`/`EGL_HEIGHT` and set `glViewport` every frame.
- Give the window a **background colour** (not transparent). The Wimp then clears any part of the window the GL image doesn't cover, for example just after a resize.
- A plain GL window doesn't need scroll bars. Without them, the scroll wheel is free for your program (the wheel position is `OS_Pointer 2`).

**High resolution desktops (EX0 EY0).** In a "180 dpi" mode one OS unit is one pixel, so a window opened at your program's size in pixels (`WIDTH << XEigFactor` OS units) comes out half as wide and high as in a normal mode. Use the window scale, as SDL programs get automatically:

```c
EGLint scale = eglWindowScaleRISCOS(display, WIDTH, HEIGHT);  /* after eglInitialize */
/* open the window (WIDTH * scale) << XEigFactor by (HEIGHT * scale) << YEigFactor OS units */
EGLint attrs[] = { EGL_WINDOW_SCALE_RISCOS, scale, EGL_NONE };
surface = eglCreateWindowSurface(display, config, window, attrs);
```

`eglWindowScaleRISCOS` returns 2 in an EX0 EY0 mode when a window twice the size fits on the screen, else 1; the user can choose 1 to 4 for every program with `*Set EGL$WindowScale`. With the scale the surface renders at the visible area's size divided by it (`EGL_WIDTH` and `EGL_HEIGHT` are `WIDTH` x `HEIGHT` here) and each pixel is shown as 2x2 screen pixels, so the window is the size it is in a normal mode and costs no more to draw. Pointer positions in your pixels are (OS units from the visible area's left `>> XEigFactor`) / scale. `EGL_WINDOW_SCALE_RISCOS` = `EGL_DONT_CARE` follows the desktop instead (2 in EX0 EY0, 1 otherwise, changing with the mode). Without the attribute a surface is drawn pixel for pixel in real screen pixels, as sharp as the rest of the desktop but four times the pixels. freeglut programs and the ports' window code use the window scale already.

**Redraws.** When another window is dragged over yours, the Wimp sends Redraw_Window_Request. `eglRedrawWindowRISCOS(dpy, block)` runs the whole `Wimp_RedrawWindow` / `Wimp_GetRectangle` loop and plots the last finished frame of every EGL surface in that window. It returns `EGL_FALSE`, without starting a redraw, if the window has no EGL surfaces.

**Quitting.** Message_Quit (0) means the desktop is closing down or the Task Manager quit the task: tidy up and exit, as the loop above does. To ask the user about unsaved work first, answer Message_PreQuit (8), which comes as a recorded message (reason 18) before a shutdown: acknowledge it (send it back to the sender as reason 19 with your_ref set to its my_ref) to stop the shutdown, then restart it once you're done with `Wimp_ProcessKey` &1FC (Ctrl-Shift-F12) if bit 0 of the flags at block+20 was clear.

**Pacing: don't hog the machine.** In a window `eglSwapBuffers` doesn't wait for vsync, because waiting would stop every other task (the exception is a surface shown through a hardware overlay, below, which waits at most until the next vsync). A program that draws on every null event uses all the CPU it's given, while still multitasking. To limit the frame rate, use `Wimp_PollIdle` with a time a frame ahead instead of `Wimp_Poll`. To draw only when something changes, turn null events off (poll mask bit 0) and call your draw code from the events that change the scene.

### Hardware overlays (EGL_RISCOS_overlay)

Two optional speed-ups for window surfaces, mainly for the Raspberry Pi:

- **Draw smaller, show bigger.** Render at a fixed size, such as 320x240, and let each frame be stretched to fill the window. Drawing time depends on the number of pixels, so this is the biggest saving there is. It works on every machine.
- **A hardware overlay.** Normally EGL *plots* each frame: the CPU copies it into the window with `OS_SpriteOp`, which takes a few milliseconds a frame. With an overlay the display hardware shows the frame itself, and does any stretching for free. This needs the VideoOverlay module, which RISC OS for the Pi has in `!System` (tested with version 0.02).

**Quick start.** Ask for either or both when you make the surface:

```c
EGLint attrs[] = {
    EGL_RENDER_WIDTH_RISCOS, 320, EGL_RENDER_HEIGHT_RISCOS, 240,   /* draw at 320x240 */
    EGL_OVERLAY_RISCOS, EGL_TRUE,                                  /* use an overlay if there is one */
    EGL_NONE
};
surf = eglCreateWindowSurface(dpy, cfg, window_handle, attrs);
```

Or turn them on and off at any time, for example from a menu:

```c
eglSurfaceAttrib(dpy, surf, EGL_OVERLAY_RISCOS, on ? EGL_TRUE : EGL_FALSE);
eglSurfaceAttrib(dpy, surf, EGL_RENDER_WIDTH_RISCOS, on ? 320 : 0);   /* 0: follow the window again */
if (on) eglSurfaceAttrib(dpy, surf, EGL_RENDER_HEIGHT_RISCOS, 240);
```

And load the module in `!Run` if it's there (the program runs without it):

```
RMEnsure VideoOverlay 0.00 IfThere System:Modules.VideoOverlay Then RMLoad System:Modules.VideoOverlay
```

The devkit's example 2 (`!GLWindow`) does all of this from its menu, with comments. Nothing else in your program changes: `EGL_WIDTH` and `EGL_HEIGHT` report the render size, so a program that sets `glViewport` from them (as it should) draws correctly.

**How much it helps** (Pi 4, a lit spinning cube in a 1024x768 window, through SDL):

| | Frames a second |
| --- | --- |
| Drawing at 1024x768, plotted | 78 |
| Drawing at 640x480, stretched by the plot | 134 |
| Drawing at 640x480, stretched by an overlay | 214 |

**Things to know**

- **Both are off unless you ask**, and if an overlay can't be had (no module, not enough GPU memory, any error) EGL quietly plots the frames as usual. You never have to handle a failure. (If overlays never appear on a Pi with the module loaded, the GPU's memory may be too small for the buffers: the `gpu_mem` setting in `CONFIG/TXT` on the boot partition.)
- **The overlay sits on top of everything on the screen.** So EGL hides it and plots your frames whenever another window or menu overlaps your window, and brings it back when nothing does. Two consequences:
  - Draw anything that should appear over the picture (a score, subtitles) with GL, into the frame. Anything plotted on the screen over it is hidden.
  - Draw it at the surface's own pixels, sized for how big it will look. With a render size the display stretches everything in the frame, text included, so text drawn at screen size and then shrunk into a smaller frame loses whole rows and columns of every letter. For example, 20-pixel text on the screen in a 1280-wide frame shown 1920 wide is drawn about 13 pixels high (20 x 1280 / 1920).
  - Open your program's other windows beside the GL window, not over it, or every frame is plotted (slower).
- **If your program stops drawing for a while** (a paused game or video), call `eglCheckOverlaysRISCOS(dpy)` on null events, a few times a second. EGL then puts the window back to plotting, so menus over it behave normally. The next `eglSwapBuffers` uses the overlay again.
- **Mouse positions.** The Wimp gives the pointer in screen OS units, as always, so with a render size scale it into the picture yourself. With the window's visible area from `Wimp_GetWindowState` (`x0`, `y0`, `x1`, `y1`) and the mode's eigen factors:

  ```c
  int win_w = (x1 - x0) >> xeig, win_h = (y1 - y0) >> yeig;      /* window, pixels */
  int px = ((mouse_x - x0) >> xeig) * render_w / win_w;           /* 0 at the left */
  int py = ((y1 - mouse_y) >> yeig) * render_h / win_h;           /* 0 at the top  */
  ```

  (GL counts y from the bottom: use `render_h - 1 - py` for that. SDL programs get all this done for them: see [porting/sdl2.md](porting/sdl2.md).)
- **Screen grabs** (Snapper, `*ScreenSave`) don't see an overlay: they show what's plotted underneath.
- **Users can override you:** `*Set EGL$Overlay off` turns overlays off for every program; `*Set EGL$Overlay on` gives one to every program that hasn't said no. Leaving the attribute out isn't saying no; giving `EGL_OVERLAY_RISCOS, EGL_FALSE` is.
- **Why isn't it an overlay?** `*Show EGL$OverlayStatus` after running the program: EGL sets it to how the last overlay-backed surface was shown (`overlay: 640x480 shown at 1024x768`) or why it was plotted (overlays off with `EGL$Overlay`, which RDPServer sets while a client is connected; VideoOverlay not loaded; Create refused; a shown size the overlay can't do; too big). Overlays never reach a remote desktop client, so watch overlay tests on the Pi's own screen.
- **To check it's working,** `eglQuerySurface(dpy, surf, EGL_OVERLAY_RISCOS, &v)` gives 1 when frames are going through an overlay, 2 when it's hidden because something overlaps, and 0 when they're being plotted. Example 2 shows this in its title bar. From 20.3.5-26, `eglQuerySurface(dpy, surf, EGL_PRESENT_RISCOS, &v)` gives `EGL_TRUE` when the GPU itself shows the frames (natively on a Pi 4, with V3DRender 0.31 or later), so a program can tell all three apart: overlay, GPU present, CPU plot. `*Show EGL$OverlayStatus` says "presented by the GPU" then too.

#### The details

- **Which surfaces get an overlay:** a window surface covering the visible area (the default), when it's the only EGL surface in its window, once the program is animating (three swaps in a row, each within a quarter of a second of the last), and no bigger than 2048 pixels each way and 2048x1200 pixels in all. Bigger ones are plotted: on a Pi 4 a 4K overlay ran the GPU short of memory and the whole screen kept blanking. For big video or a big window, give the surface a render size of 1920x1080 or less and let the overlay stretch it. Surfaces placed in the work area (see [GL views inside a window](#gl-views-inside-a-window)), full screen surfaces and windows opened by the DispmanX compatibility library are always plotted.
- **Retrying:** after a failure the surface tries again when its size or the screen mode changes, or when you set `EGL_OVERLAY_RISCOS` to `EGL_TRUE` again. A mode change gets a new overlay. The overlay uses three buffers, or two if GPU memory is short.
- **When the overlap is checked:** at every `eglSwapBuffers` and `eglRedrawWindowRISCOS`, and at every `eglCheckOverlaysRISCOS`, which also puts a surface that hasn't been swapped for a quarter of a second back to plotting (keeping the overlay and its buffers for the next swap). To free the GPU memory during a long pause as well, turn the overlay off with `eglSurfaceAttrib` and on again afterwards. freeglut (in the devkit) checks for you while a window has an overlay.
- **Vsync:** with an overlay, `eglSwapBuffers` waits for a vsync only if none has passed since the previous frame was shown (with the default swap interval of 1; 0 never waits), because writing the next buffer any sooner would tear. A program with other work to do can avoid even that wait: `eglSwapWouldWaitRISCOS(dpy, surf)` returns `EGL_TRUE` if a swap right now would wait, so do the other work first and swap on the next pass.
- **Changing the render size:** `eglSurfaceAttrib` with `EGL_RENDER_WIDTH_RISCOS` or `EGL_RENDER_HEIGHT_RISCOS` takes effect at the next swap. Setting one when there's no render size yet takes the other from the surface's current size, so set both. Setting either to 0 removes the render size (both). At creation, give both or neither.
- **Without an overlay,** the sprite plot does the stretching (`OS_SpriteOp 52`): slower than an overlay, but the same picture. A render size equal to the window's size uses the ordinary plot.
- **Full screen** surfaces take a render size too, stretched to the screen by the sprite plot (never an overlay, screen banks or direct rendering).
- **Turning the overlay off** with `EGL_FALSE` hides and frees it at once and plots the last frame.
- **Tested so far:** on a Pi 4, an SDL window with a render size, through an overlay and through the plot, including mouse positions. The rest (other windows and menus over the overlay, pausing, full screen with a render size, mode changes) has been tested against a stand-in VideoOverlay on a PC, and follows the Pi's measured behaviour, but hasn't yet been run on a Pi.

## GL views inside a window

To put a fixed-size GL view at a position in a window that has other content (a 3D preview in a tool window, say), give the surface a work area rectangle. It then scrolls with the work area instead of filling the visible area.

```c
static const EGLint view_attrs[] = {
    EGL_WORK_AREA_X_RISCOS,      32,     /* top left corner, work area OS units */
    EGL_WORK_AREA_Y_RISCOS,     -32,     /* (y is usually 0 or negative) */
    EGL_WORK_AREA_WIDTH_RISCOS,  320,    /* size in pixels */
    EGL_WORK_AREA_HEIGHT_RISCOS, 240,
    EGL_NONE
};
EGLSurface view = eglCreateWindowSurface(dpy, cfg, window_handle, view_attrs);
```

- Width and height must both be given; X and Y default to 0.
- A window can have several surfaces, and one context can draw into each in turn: `eglMakeCurrent` the surface, draw, `eglSwapBuffers`, move on. Set `glViewport` each time, since each surface has its own size.
- Natively on a Pi 4 (V3DRender), a work area surface that is the **only** EGL surface in its window is shown by the GPU's present, as a visible-area surface is (from 20.3.5-27; `EGL_PRESENT_RISCOS` says so): a picture with icons below it in the same window, say. Several EGL surfaces in one window are plotted, so they stack correctly; adding a second surface to the window switches the first back to plotting from its next frame.
- Work area surfaces are always drawn on top of a visible area surface in the same window, and the library never plots the visible area surface underneath them (that would flash).
- Work area surfaces in the same window stack in the order they were created: a later one is drawn over an earlier one where they overlap, and showing the earlier one (its `eglSwapBuffers`) replots the later ones over it. freeglut uses this for subwindows inside subwindows.
- `eglRedrawWindowRISCOS` redraws all of them.

**Mixing GL with your own drawing.** If the window also has text, icons or Draw graphics, run the redraw loop yourself and call `eglPlotSurfaceRISCOS` for each rectangle:

```c
case 1: {                                   /* Redraw_Window_Request */
    int more;
    r.r[1] = (int) block;
    _kernel_swi(Wimp_RedrawWindow, &r, &r);
    more = r.r[0];
    while (more) {
        draw_my_content(block);             /* your own plotting */
        eglPlotSurfaceRISCOS(dpy, view, block);   /* the GL view on top */
        r.r[1] = (int) block;
        _kernel_swi(Wimp_GetRectangle, &r, &r);
        more = r.r[0];
    }
    break;
}
```

`eglSwapBuffers` on such a surface only updates its own rectangle (`Wimp_UpdateWindow` over the view), so the rest of your window is left alone.

## Full screen programs

Use the native window `EGL_RISCOS_SCREEN_WINDOW` (-1). The surface is the size of the current screen mode, and the default method, plotting a sprite after the vsync wait, gives clean frames on the Pi 4.

| Method | How to get it | Behaviour | Pi 4, 1920x1200 |
| --- | --- | --- | --- |
| Sprite plot (default) | no attributes | GL draws into a sprite; the swap waits for vsync and plots it | Clean; ~6 ms per copy |
| Direct | `EGL_RENDER_BUFFER`, `EGL_SINGLE_BUFFER` | GL draws straight into the visible screen; nothing to copy | Fastest (~100 fps for the test cube), but you see the frame being drawn |
| Screen banks (experimental) | `EGL_SCREEN_BANKS_RISCOS`, 2 or 3 | GL draws into a hidden screen bank; the swap switches banks with `OS_Byte 113`, waiting only until `swap interval` vsyncs have passed since the last switch | Tears badly: the bank switch isn't applied in step with vsync |

```c
static const EGLint direct[] = { EGL_RENDER_BUFFER, EGL_SINGLE_BUFFER, EGL_NONE };
surf = eglCreateWindowSurface(dpy, cfg, EGL_RISCOS_SCREEN_WINDOW, direct);

EGLint rb;
eglQuerySurface(dpy, surf, EGL_RENDER_BUFFER, &rb);   /* what you actually got */
```

- **Vsync:** `eglSwapInterval(dpy, n)` shows each frame for at least n vertical syncs (`OS_Byte 19`); the default is 1, and 0 means don't wait. The user can override every program's interval with `*Set EGL$SwapInterval 0` (to 4), for instance to find out whether waiting for vsyncs is what holds a program's frame rate down. With the sprite plot the swap always waits for the next vsync (the plot starts just after it), so a program with other work can ask `eglSwapWouldWaitRISCOS` first and do that work instead of blocking (see [Reference: RISC OS additions](#reference-risc-os-additions)).
- **Direct and banks need** a 32bpp mode in the config's colour order; otherwise the library falls back to the sprite plot. Check `EGL_RENDER_BUFFER` or `EGL_SCREEN_BANKS_RISCOS` to see what you got.
- **Bank surfaces don't keep their contents** between frames (`EGL_SWAP_BEHAVIOR` is `EGL_BUFFER_DESTROYED`). Setting `EGL_BUFFER_PRESERVED` with `eglSurfaceAttrib` switches back to the sprite plot. The library returns the display to bank 1 when the surface is destroyed and at exit.
- **Mode changes** are picked up at the next swap: the surface takes the new size.
- **From the desktop:** a full screen program started in the desktop draws over it. While it runs the desktop is frozen (unless you poll), and afterwards you should repaint it: as a Wimp task (`Wimp_Initialise` first), `Wimp_ForceRedraw` with window -1, then `Wimp_CloseDown`. Running as a Wimp task and changing mode with `Wimp_SetMode` is kinder still.

## Off-screen rendering

For rendering that isn't shown straight away (thumbnails, textures, batch rendering, screenshots), use a pbuffer or render into a sprite.

**Pbuffers** are plain memory, up to 4096x4096 (the largest surface of any kind). Read the result with `glReadPixels`.

```c
static const EGLint pb_attrs[] = { EGL_WIDTH, 256, EGL_HEIGHT, 256, EGL_NONE };
/* choose the config with EGL_SURFACE_TYPE, EGL_PBUFFER_BIT */
EGLSurface pb = eglCreatePbufferSurface(dpy, cfg, pb_attrs);
eglMakeCurrent(dpy, pb, pb, ctx);
/* draw, then: */
glReadPixels(0, 0, 256, 256, GL_RGBA, GL_UNSIGNED_BYTE, buffer);   /* bottom row first */
```

**Sprites as pixmaps.** GL renders straight into a 32bpp sprite's image, so the result is an ordinary sprite you can plot, save or edit, with no copying.

```c
/* spr = pointer to a 32bpp sprite's header (e.g. from OS_SpriteOp 24, select sprite) */
static const EGLint pm_attrs[] = {
    EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
    EGL_SURFACE_TYPE, EGL_PIXMAP_BIT,
    EGL_MATCH_NATIVE_PIXMAP, (EGLint) spr,   /* a config in the sprite's colour order */
    EGL_NONE
};
eglChooseConfig(dpy, pm_attrs, &cfg, 1, &n);
EGLSurface ps = eglCreatePixmapSurface(dpy, cfg, spr, NULL);
eglMakeCurrent(dpy, ps, ps, ctx);            /* ctx made from the same cfg */
/* draw, then glFinish() or eglWaitClient() before using the sprite */
```

- The sprite must be 32bpp. A type 6 sprite (or a mode with ModeFlags bit 14 clear) is `0x00BBGGRR`; bit 14 set is `0x00RRGGBB`. A mismatch with the context's config gives `EGL_BAD_MATCH`.
- GL row 0 (the bottom of the GL image) is the sprite's bottom row, so images come out the right way up.
- Don't move or resize the sprite (for example by adding sprites before it in the same area) while the surface exists.
- Pixmap surfaces are single buffered: `eglSwapBuffers` does nothing, and drawing lands in the sprite as it happens.

**Copying out.** `eglCopyBuffers(dpy, surface, spr)` copies any surface (window, pbuffer or pixmap) into a 32bpp sprite, swapping red and blue if the colour orders differ. It's a quick way to take a screenshot of a window surface.

**Sprites as textures.** The other way round, a 32bpp sprite can be the storage of a GL texture: make an EGL image of it and bind that to a texture, and GL reads the sprite's pixels in place every time it draws. That suits video or anything else you write into memory every frame; see "Video frames as textures" under [Using the extensions](#using-the-extensions).

## Choosing configs and creating contexts

Ask only for what you need; `eglChooseConfig` sorts the matches as the EGL spec says, smallest depth and stencil first, and the screen's colour order breaks ties.

| Attribute | Useful values | Notes |
| --- | --- | --- |
| `EGL_RENDERABLE_TYPE` | `EGL_OPENGL_BIT`, `EGL_OPENGL_ES_BIT`, `EGL_OPENGL_ES2_BIT` | Every config supports all three; the default is ES |
| `EGL_SURFACE_TYPE` | `EGL_WINDOW_BIT`, `EGL_PBUFFER_BIT`, `EGL_PIXMAP_BIT` | All configs support all three |
| `EGL_DEPTH_SIZE` | 0, 16, 24 | 3D scenes need 16 or 24 |
| `EGL_STENCIL_SIZE` | 0, 8 | 8 only comes with depth 24 |
| `EGL_MATCH_NATIVE_PIXMAP` | a sprite pointer | Picks the sprite's colour order |
| `EGL_NATIVE_VISUAL_ID` (read it) | 0 or 0x4000 | The config's colour order |

All configs are RGBA 8888, with no multisampling and no caveat.

**Contexts.** After `eglBindAPI(EGL_OPENGL_API)`, `eglCreateContext(dpy, cfg, share, attrs)` makes an OpenGL 2.1 compatibility context. (The initial API is OpenGL ES, as the EGL spec says: without the bind you get an ES 1.1 context.) With `EGL_KHR_create_context` you can ask for a version or profile:

```c
static const EGLint want_21[] = {
    EGL_CONTEXT_MAJOR_VERSION_KHR, 2,
    EGL_CONTEXT_MINOR_VERSION_KHR, 1,
    EGL_NONE
};
ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, want_21);
```

- Asking for GL 3.0 or later, or a core profile, fails with `EGL_BAD_MATCH`. Check for `EGL_NO_CONTEXT` and fall back to 2.1 if your program can.
- The debug flag is accepted (and ignored); robust access fails with `EGL_BAD_MATCH`.
- **Sharing:** pass an existing context as `share` to share textures, display lists and buffer objects between contexts.
- **Surfaces and contexts must match**, as EGL requires: the same colour order and the same depth and stencil sizes. Otherwise `eglMakeCurrent` fails with `EGL_BAD_MATCH`. Using the same config for both always works. (Before 20.3.5-8 depth and stencil belonged to the context, so any depth worked with any surface.)
- **Depth and stencil belong to the surface.** Two contexts that draw into one surface in turn share its depth buffer.
- **Draw and read can differ:** `eglMakeCurrent(dpy, draw, read, ctx)` renders into `draw`, while `glReadPixels` and `glCopyTexImage2D` read from `read`.
- **One current context per API:** a thread can have a GL context and an ES context current at the same time. `eglBindAPI` chooses which one `eglGetCurrentContext` reports and which one GL calls go to.
- **Threads:** each thread has its own current context, error and bound API. A context or surface can be current in only one thread at a time; making it current in another gives `EGL_BAD_ACCESS`. EGL calls are serialised by one lock. The rendering itself isn't faster with threads: Mesa renders on the CPU, and RISC OS runs one thread at a time. On the GPU, through the GPU library (natively on a Pi 4, from 20.3.5-23), threads can each draw with their own context and contexts can share objects; through RISC3D's command stream (RISC OS on Linux) the same needs RISC3D and Linux3D 0.06 with rol-3d 0.20 (RISC3D client 0.12); with older ones one thread draws and RISC3D contexts can't share. Link threaded programs with UnixLib 5.0.1 or later and load the PThreadTicker module from `!Run` (see the porting guide).
- **Threads on other cores (Multicore's MWC module), on the Pi 4 and the i.MX6:** a program's thread runs on another core only if the program is linked with UnixLib 5.0.3.13 or later and opts in (`pthread_mwc_default_np(1)` or `pthread_attr_setmwc_np(&attr, 1)`). The libraries carry no UnixLib of their own, and make a thread only when the program asks for one (`EGL_CONTEXT_GL_THREAD_RISCOS`). **From 20.3.5-35 a thread that draws on the GPU can be on another core:** its waits for the GPU no longer go to core 0 (V3DRender 0.59, EtnaRender 0.15 or later); what still does is about two requests a frame, and the desktop calls that show a window. **Before 20.3.5-35 keep threads that draw on the GPU on core 0** (`pthread_attr_setmwc_np(&attr, 0)`), as every GPU wait goes there; and before 20.3.5-34 don't draw on a Pi 4's GPU from two threads at all. A thread rendering in software (OSMesa) can be on another core in any release. Decoding, physics and mixing sound are good candidates too.
- **Swap behaviour:** a new surface reports `EGL_SWAP_BEHAVIOR` as `EGL_BUFFER_DESTROYED`, EGL's default. Window, sprite and pbuffer surfaces do keep their contents from frame to frame (the buffer age is 1), but only screen banks rely on the difference. If your program depends on the last frame still being there, say so with `eglSurfaceAttrib(dpy, surf, EGL_SWAP_BEHAVIOR, EGL_BUFFER_PRESERVED)`; `eglSetDamageRegionKHR` (partial update) is then refused, as that extension requires.

**Function pointers.** `eglGetProcAddress` returns every EGL function (including the RISC OS ones) and every GL function, including core GL 1.x/2.x entry points (`EGL_KHR_get_all_proc_addresses`).

## OpenGL ES

OpenGL ES uses the native RISC OS EGL exactly as desktop GL does: the same configs, and the same Wimp windows, work area views, full screen, sprites and pbuffers. Only the context differs. Bind the ES API before creating it, and say which version you want with `EGL_CONTEXT_CLIENT_VERSION`: 1 (the default) gives OpenGL ES 1.1, 2 gives OpenGL ES 2.0 with GLSL ES 1.00.

```c
#include <EGL/egl.h>
#include <GLES2/gl2.h>                /* or <GLES/gl.h> for ES 1.1 */

static const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
eglBindAPI(EGL_OPENGL_ES_API);
ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
surf = eglCreateWindowSurface(dpy, cfg, wimp_window_handle, NULL);   /* or -1, a sprite ... */
eglMakeCurrent(dpy, surf, surf, ctx);
/* Wimp_Poll loop, eglSwapBuffers and eglRedrawWindowRISCOS as in the desktop section */
```

`tests/glestest.c` is a complete example: ES 1.1 or 2.0 in a desktop window, full screen and into a sprite.

- Link as for desktop GL: `-lEGL -lOSMesa -lstdc++ -lz -lm`. The ES functions (including ES 1.1's `glOrthof`, `glFrustumf` and fixed-point calls) are in libOSMesa.
- **ETC1 textures** (`GL_OES_compressed_ETC1_RGB8_texture`, from 20.3.5-13), the format the Raspberry Pi's GPU uses: `glCompressedTexImage2D` with `GL_ETC1_RGB8_OES` works in ES 1.1 and 2.0. They are decoded once, when loaded, and then draw as fast as any RGB texture. `glCompressedTexSubImage2D` updates them in whole 4x4 blocks.
- **ES 2.0 code in a desktop GL context** (`GL_ARB_ES2_compatibility`, from 20.3.5-13): `#version 100` shaders with precision qualifiers, `glClearDepthf`, `glDepthRangef`, `glGetShaderPrecisionFormat` and `GL_FIXED` vertex attributes also work in an OpenGL 2.1 context, so a renderer written for GLES2 can be built for desktop GL too.
- ES 3.x gives `EGL_BAD_MATCH`: the renderer lacks what ES 3.0 needs.
- A desktop GL context and an ES context can't share objects.
- A thread can have one desktop GL context and one ES context current at the same time (EGL keeps one per API). `eglBindAPI` chooses which one `eglGetCurrentContext` reports and which one GL calls go to.
- **Speed:** ES 1.1 is fixed function and runs as fast as desktop GL. ES 2.0 is all shaders, and shaders run through Mesa's GLSL interpreter, several times slower for the same scene. Keep ES 2.0 programs small, or render at a low resolution and scale up.
- With SDL2, ask for ES the usual way: `SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES)` and a major version of 1 or 2.

## Running existing Raspberry Pi 1–3 programs (DispmanX)

**Not the way to write RISC OS programs.** This layer exists only so that existing programs written for the Raspberry Pi 1–3's Khronos stack run on this backend without rewriting their window set-up; new code uses the native types, as in the previous section. Programs written for the Raspberry Pi's Khronos stack get their window through DispmanX, then use EGL and OpenGL ES. The DispmanX compatibility library (`libbcm_host`) lets that code build and run unchanged in the usual case. Linking it changes nothing for native windows, and one program can use both. The element you create is a rectangle of the screen, and each `eglSwapBuffers` plots the surface there, after the vsync wait, scaled from the source rectangle to the destination.

```c
#include "bcm_host.h"                 /* first: makes the native window a pointer */
#include <EGL/egl.h>
#include <GLES2/gl2.h>

static EGL_DISPMANX_WINDOW_T nativewindow;
uint32_t w, h;
VC_RECT_T dst, src;

bcm_host_init();
graphics_get_display_size(0, &w, &h);             /* the current screen mode */
vc_dispmanx_rect_set(&dst, 0, 0, w, h);            /* whole screen ... */
vc_dispmanx_rect_set(&src, 0, 0, (w / 2) << 16, (h / 2) << 16);   /* ... from half size */
DISPMANX_DISPLAY_HANDLE_T disp = vc_dispmanx_display_open(0);
DISPMANX_UPDATE_HANDLE_T upd = vc_dispmanx_update_start(0);
nativewindow.element = vc_dispmanx_element_add(upd, disp, 0, &dst, 0, &src,
                                               DISPMANX_PROTECTION_NONE, 0, 0, 0);
nativewindow.width = w / 2;
nativewindow.height = h / 2;
vc_dispmanx_update_submit_sync(upd);
surface = eglCreateWindowSurface(dpy, cfg, &nativewindow, NULL);
```

Link with `-lbcm_host -lEGL -lOSMesa -lstdc++ -lz -lm`. Empty `libGLESv2`, `libGLESv1_CM`, `libvcos` and `libvchiq_arm` are supplied, so a Pi link line only needs `-lOSMesa -lstdc++ -lz -lm` added at the end.

- **Include `bcm_host.h` before the EGL headers** (the Pi examples do), or compile with `-DEGL_RISCOS_DISPMANX`. It makes `EGLNativeWindowType` a pointer, as on the Pi; the compiler stops with an error if the order is wrong.
- **Supported:** `bcm_host_init`, `graphics_get_display_size`, opening and closing the display and `vc_dispmanx_display_get_info`, updates (they take effect at once), adding, moving (`vc_dispmanx_element_change_attributes`: destination, source, opacity 0 to hide) and removing elements.
- **When the element is removed or the program exits,** the desktop underneath is redrawn.
- **Not supported:** layers and alpha blending between elements, rotation and flips, DispmanX resources (`vc_dispmanx_resource_*`, 2D images), `vc_dispmanx_vsync_callback`, and other VideoCore services (OpenMAX, MMAL).
- **Window mode (the default in the desktop):** the program's "display" is a desktop window, 640 pixels wide unless `<App>$Display` or `DispmanX$Display` says otherwise. `graphics_get_display_size` reports the window's size, so the program renders that many pixels. libEGL plots into the window, and libbcm_host polls the Wimp after every `eglSwapBuffers`, so the unchanged program multitasks. Closing the window ends it.
- **Full screen** (`<App>$Display` set to `full`, or outside the desktop): as on the Pi, the program paints over the desktop without multitasking until it exits.
- For a new desktop program, use a Wimp window as the native window instead: see the sections above.

`tests/dmxtest.c` is a complete example; the `dmx-*` Obey files in the tests zip run it.

**Programs already built for the Pi's Khronos module** (for example the GCCSDK autobuilder's `!HelloTriangle`) can't use riscos-mesa as they are: they call that module's SWIs through stub libraries linked into them. Rebuild them from source against the riscos-mesa devkit instead. `ports/hello_pi` does exactly that for `hello_triangle` (ES 1.1), `hello_triangle2` (ES 2.0 shaders and a framebuffer object) and `hello_teapot`, and [porting/hello_pi.md](porting/hello_pi.md) is a step-by-step porting guide. The applications are in the release's `riscos-mesa-hello_pi` zip.

**Porting other programs:** [porting/](porting/README.md) has guides, each with a worked port, for Mesa's EGL demos (eglut), the *OpenGL ES 2.0 Programming Guide* samples (esUtil) and SDL 2 GL programs, and a checklist of what changes in every port.

- **Initial API:** the initial EGL API is OpenGL ES, as the EGL spec says and Pi code expects, so it doesn't need `eglBindAPI`.
- **Precision:** fragment shaders with no default float precision compile, using mediump with a warning, as they did on the Pi.
- **Speed:** shaders run on the CPU, so render a shader-heavy program at a reduced size and let the DispmanX source rectangle scale it up.

## Reference: RISC OS additions

All of these are in `EGL/eglext_riscos.h`, under the extension name `EGL_RISCOS_wimp_window` (listed in `EGL_EXTENSIONS`). The values are provisional: they aren't registered with Khronos and may change: a registration is ready to submit (`docs/khronos/`). If they change, the library will keep accepting the old values.

**Constants**

| Name | Value | Use |
| --- | --- | --- |
| `EGL_RISCOS_SCREEN_WINDOW` | -1 | Native window meaning the whole screen |
| `EGL_WORK_AREA_X_RISCOS` | 0x3FF0 | Window surface attribute: left edge, work area OS units |
| `EGL_WORK_AREA_Y_RISCOS` | 0x3FF1 | Window surface attribute: top edge, work area OS units |
| `EGL_WORK_AREA_WIDTH_RISCOS` | 0x3FF2 | Window surface attribute: width in pixels |
| `EGL_WORK_AREA_HEIGHT_RISCOS` | 0x3FF3 | Window surface attribute: height in pixels |
| `EGL_SCREEN_BANKS_RISCOS` | 0x3FF4 | Full screen: banks wanted (0, 2, 3) at creation; banks in use when queried. Experimental |
| `EGL_WINDOW_SCALE_RISCOS` | 0x3FF9 | Wimp window surface attribute and `eglSurfaceAttrib` (at once): show each pixel as scale x scale screen pixels, 1 to 4 (default 1), or `EGL_DONT_CARE` for the desktop's (2 in EX0 EY0). A visible-area surface renders at the visible area / scale; a work area surface is shown scale times its size. Queried: the scale in use. A render size takes precedence. See "High resolution desktops" in [Desktop programs](#desktop-programs-gl-in-a-wimp-window) |
| `EGL_RENDER_WIDTH_RISCOS` | 0x3FF7 | Visible-area window or full screen surface: render width, the frame stretched to fill the window or screen (with `EGL_RENDER_HEIGHT_RISCOS` at creation; either with `eglSurfaceAttrib`, 0 = follow the window). Extension `EGL_RISCOS_overlay` |
| `EGL_RENDER_HEIGHT_RISCOS` | 0x3FF8 | Render height, as above |
| `EGL_OVERLAY_RISCOS` | 0x3FF6 | Window surface attribute and `eglSurfaceAttrib`: `EGL_TRUE` asks for a hardware overlay, `EGL_FALSE` refuses one (default: none, unless `EGL$Overlay` is `on`). Queried: 0 plotted, 1 shown through an overlay, 2 overlay hidden. Extension `EGL_RISCOS_overlay` |
| `EGL_RISCOS_VISUAL_TBGR` | 0x0000 | `EGL_NATIVE_VISUAL_ID` of `0x00BBGGRR` configs |
| `EGL_RISCOS_VISUAL_TRGB` | 0x4000 | `EGL_NATIVE_VISUAL_ID` of `0x00RRGGBB` configs |

**Functions**

```c
EGLBoolean eglRedrawWindowRISCOS(EGLDisplay dpy, int *block);
```

Call on Redraw_Window_Request with the `Wimp_Poll` block (window handle at `block[0]`). Runs the complete `Wimp_RedrawWindow` loop and plots every EGL surface in the window. Returns `EGL_FALSE` with `EGL_BAD_NATIVE_WINDOW`, without starting a redraw, if the window has no EGL surfaces.

```c
EGLBoolean eglPlotSurfaceRISCOS(EGLDisplay dpy, EGLSurface surface, const int *block);
```

Plots one window surface's last frame for the current rectangle of a redraw or update loop you are running yourself (`block` as returned by `Wimp_RedrawWindow` / `Wimp_GetRectangle`). Not for full screen surfaces.

```c
EGLint eglWindowScaleRISCOS(EGLDisplay dpy, EGLint width, EGLint height);
```

The window scale for a window showing `width` x `height` pixels on the current screen: `EGL$WindowScale` (1 to 4) if the user set it, else 2 in a high resolution (EX0 EY0) mode when a window twice the size fits on the screen (with room for a title bar; 0 for either size skips that check), else 1. Open the window that many times the size and give the same value as `EGL_WINDOW_SCALE_RISCOS`. Returns 0 if `dpy` isn't initialised.

```c
EGLBoolean eglCheckOverlaysRISCOS(EGLDisplay dpy);
```

Re-checks every surface shown through a hardware overlay: hides the overlay (and plots the last frame) while a window or menu overlaps the surface, shows it again when nothing does, and goes back to plotting for good once the surface hasn't been swapped for a quarter of a second (until its next `eglSwapBuffers`). Only needed while a program isn't calling `eglSwapBuffers` (a paused video): call it on null events. Extension `EGL_RISCOS_overlay`.

```c
EGLBoolean eglSwapWouldWaitRISCOS(EGLDisplay dpy, EGLSurface surface);
```

`EGL_TRUE` when `eglSwapBuffers` on the surface would block right now waiting for a vsync that swapping a little later wouldn't need. Do other work and swap on the next pass:

- a surface shown through a hardware overlay, or a full screen surface with screen banks: when fewer than its swap interval of vsyncs have passed since its last switch;
- a full screen sprite plot (from 20.3.5-13): the plot has to start just after a vsync, so the swap always waits for one; this says `EGL_TRUE` unless that vsync is due within 3 ms. A program that asks between short pieces of work (a few ms each) swaps within 3 ms of the vsync, instead of blocking for up to a whole frame. It needs the vsync timing, which the library learns from the first few swaps and HAL counter 0 (the centisecond timer, read to the microsecond); until then, or without it, it says `EGL_FALSE` and the swap waits as it always did.

`EGL_FALSE` for a window that is plotted (it never waits) and for swap interval 0. Extension `EGL_RISCOS_overlay`.

```c
/* a video player's main loop, full screen */
if (frame_ready && !eglSwapWouldWaitRISCOS(dpy, surf))
    eglSwapBuffers(dpy, surf);              /* waits 3 ms at most */
else
    decode_some();                          /* a few ms of other work */
```

All four are also available through `eglGetProcAddress` (`PFNEGLREDRAWWINDOWRISCOSPROC`, `PFNEGLPLOTSURFACERISCOSPROC`, `PFNEGLCHECKOVERLAYSRISCOSPROC`, `PFNEGLSWAPWOULDWAITRISCOSPROC`).

**`EGL_CONTEXT_GL_THREAD_RISCOS`** (an attribute for `eglCreateContext`; extension `EGL_RISCOS_gl_thread`, from 20.3.5-35)

With the MWC module (Multicore) and a GPU, has another core carry out the program's OpenGL calls while the program goes on: worth it for a game or a 3D program that makes many draws a frame.

```c
EGLint attribs[8] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
if (strstr(eglQueryString(dpy, EGL_EXTENSIONS), "EGL_RISCOS_gl_thread")) {
    attribs[2] = EGL_CONTEXT_GL_THREAD_RISCOS;
    attribs[3] = EGL_TRUE;              /* or 3: a third colour buffer */
    attribs[4] = EGL_NONE;
}
```

- Where MWC isn't loaded, or the program's UnixLib is before 5.0.3.13, there's no thread and nothing changes. `eglQueryContext` with the attribute says whether there is one.
- A swap less than a second after the last shows the frame before it (with 3, two before).
- Calls that give a value back (`glGet...`, `glGetError`, `glReadPixels`, a mapped buffer) and texture uploads from the program's memory (not from a pixel buffer object) wait for the other core: keep them out of the frame where you can.
- The user's `V3DM$GLThread` (`0` never, `1` always) counts instead when it's set.

**Standard EGL 1.4 on RISC OS: behaviour worth knowing**

| Call | RISC OS behaviour |
| --- | --- |
| `eglSwapBuffers` (window) | `Wimp_UpdateWindow` over the surface and plot; never waits for vsync. Through a hardware overlay: copy into an overlay buffer and show it, waiting for a vsync only if none has passed since the last frame |
| `eglSwapBuffers` (full screen) | Sprite plot: waits for the next vsync, or until `swap interval` vsyncs have passed since the last frame was shown if that's later, then shows the frame. Direct and screen banks: wait only until `swap interval` vsyncs have passed since the last frame (from 20.3.5-20 for direct: a late frame no longer waits for another vsync, which halved the frame rate of anything a little slower than the display) |
| `eglSwapBuffers` (pbuffer, pixmap) | No effect |
| `eglSwapInterval` | 0 to 4; applies to the current surface |
| `eglWaitClient`, `eglWaitGL` | `glFinish` |
| `eglWaitNative` | Nothing to do (RISC OS drawing is synchronous) |
| `eglBindAPI` | `EGL_OPENGL_API` or `EGL_OPENGL_ES_API`. The initial API is OpenGL ES, as the EGL spec says, so desktop GL programs must call `eglBindAPI(EGL_OPENGL_API)` before creating a context |
| `eglBindTexImage`, `eglCreatePbufferFromClientBuffer` | Not supported |

## Standard extensions

`eglQueryString(dpy, EGL_EXTENSIONS)` lists the display extensions below;
`eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS)` lists the client ones.
Every function is also returned by `eglGetProcAddress`. To call them
directly, `#define EGL_EGLEXT_PROTOTYPES 1` before including `EGL/egl.h`
and include `EGL/eglext.h`.

| Extension | What it does here |
| --- | --- |
| `EGL_KHR_create_context` | GL version, profile and flags when creating a context (2.1 compatibility is what you get) |
| `EGL_KHR_get_all_proc_addresses`, `EGL_KHR_client_get_all_proc_addresses` | `eglGetProcAddress` returns core functions as well |
| `EGL_KHR_surfaceless_context` | `eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)` works: for loading textures or rendering to framebuffer objects without a window. Giving just one of draw and read is `EGL_BAD_MATCH` |
| `EGL_KHR_fence_sync`, `EGL_KHR_reusable_sync`, `EGL_KHR_wait_sync` | Sync objects. GL runs on the CPU, in order, so a fence is signalled as soon as it's created (the library calls `glFinish`). `eglClientWaitSyncKHR` doesn't block: an unsignalled reusable sync returns `EGL_TIMEOUT_EXPIRED_KHR` at once, whatever the timeout |
| `EGL_EXT_buffer_age` | `eglQuerySurface(..., EGL_BUFFER_AGE_EXT, ...)` on the current surface: 0 = contents unknown (first frame, or the surface was just resized or the mode changed), 1 = the buffer still holds the previous frame (window sprites, full screen sprite, direct rendering), N = the frame from N swaps ago (N screen banks). Pbuffers and pixmaps: 0 |
| `EGL_KHR_swap_buffers_with_damage`, `EGL_EXT_swap_buffers_with_damage` | `eglSwapBuffersWithDamageKHR(dpy, surf, rects, n)`, rectangles x, y, w, h in pixels from the bottom left. In a window only those parts are updated (one `Wimp_UpdateWindow` each; more than 16 become their bounding box); full screen only those parts are plotted after the vsync wait. A surface stretched to a render size plots only where the rectangles land on the screen, and copies only what changed into overlay buffers. Screen banks and direct rendering show the whole frame. `n` = 0 is a normal swap |
| `EGL_KHR_partial_update` | After querying the buffer age, `eglSetDamageRegionKHR` says which parts of the surface this frame will change; the next `eglSwapBuffers` then shows only those |
| `EGL_KHR_lock_surface`, `2`, `3` | `eglLockSurfaceKHR` gives direct access to a surface's pixels (a surface that isn't current): query `EGL_BITMAP_POINTER_KHR`, `EGL_BITMAP_PITCH_KHR` (bytes), origin (always `EGL_UPPER_LEFT_KHR`) and the pixel offsets (red at 0, blue at 16 for 0x00BBGGRR configs; the other way round for 0x00RRGGBB), `eglQuerySurface64KHR` for the pointer as an `EGLAttribKHR`. A locked surface can't be made current or swapped. After `eglUnlockSurfaceKHR`, `eglSwapBuffers` shows a window surface written this way even though no context is current to it. `EGL_MATCH_FORMAT_KHR`: 0x00RRGGBB configs are `EGL_FORMAT_RGBA_8888_EXACT_KHR` (B, G, R, A bytes), 0x00BBGGRR ones `EGL_FORMAT_RGBA_8888_KHR` |
| `EGL_KHR_image`, `EGL_KHR_image_base`, `EGL_KHR_image_pixmap`, and `GL_OES_EGL_image` in GL and GLES contexts | `eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_NATIVE_PIXMAP_KHR, sprite, NULL)` makes an image of a 32bpp sprite (any size, either colour order); `glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, image)` makes the bound texture use the sprite's pixels in place, with no copy: whatever the program writes into the sprite shows at the next draw (for video frames). Row 0 of the sprite (the top) is t = 0; the textures are opaque (`GL_RGB`), level 0 only. Keep the sprite while a texture uses it, even after `eglDestroyImageKHR`. Other targets, a context, or a second image of the same sprite are refused; rendering into a sprite's image (`glEGLImageTargetRenderbufferStorageOES`) isn't supported |
| `EGL_RISCOS_image_memory` (listed only where the GPU library draws: natively, RISC3D with V3DRender) | `eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, pixels, attribs)` makes an image over the program's own memory (4 KB aligned, whole pages; `EGL_WIDTH`, `EGL_HEIGHT`, `EGL_ROW_BYTES_RISCOS` a multiple of 16 (on the i.MX6 a multiple of 64, with room for the height rounded up to a multiple of 4), `EGL_LINUX_DRM_FOURCC_EXT` ARGB8888 (B,G,R,A, the default), XRGB8888, ABGR8888 (R,G,B,A) or XBGR8888). `glEGLImageTargetRenderbufferStorageOES(GL_RENDERBUFFER, image)` makes the bound renderbuffer draw straight into the memory: a framebuffer object on it is drawn with nothing read back. `glEGLImageTargetTexture2DOES` makes a texture of it. The memory's first row is GL's y = 0. After `glFinish` (or a fence, waited for) the frame is in the memory. Keep the memory while the image or a renderbuffer or texture made from it is left. `EGL/eglext_riscos.h` has the details |
| `EGL_KHR_context_flush_control` | `EGL_CONTEXT_RELEASE_BEHAVIOR_KHR` = `EGL_CONTEXT_RELEASE_BEHAVIOR_NONE_KHR` skips the flush when a context stops being current |
| `EGL_KHR_debug` | `eglDebugMessageControlKHR` sets a callback that gets every EGL error with the function name and object labels (`eglLabelObjectKHR`); `eglQueryDebugKHR` reads the settings. Errors and critical messages are on by default |
| `EGL_EXT_client_extensions`, `EGL_EXT_platform_base`, `EGL_RISCOS_platform_wimp`, `EGL_MESA_platform_surfaceless` | `eglGetPlatformDisplayEXT(EGL_PLATFORM_RISCOS, NULL, NULL)`; `EGL_PLATFORM_SURFACELESS_MESA` (from 20.3.5-23) gives the same display, for programs that make no window surfaces. For `eglCreatePlatformWindowSurfaceEXT` the native window is a *pointer to* an int holding the Wimp handle (or -1); for `eglCreatePlatformPixmapSurfaceEXT` it's the sprite pointer. `EGL_PLATFORM_RISCOS` is provisional |
| `EGL_RISCOS_wimp_window` | The RISC OS native types, work area surfaces, full screen options and redraw helpers (see the reference above) |

`egltest -w -D` (Obey file `egl-damage`) is a small example of buffer age
with swap with damage.

## Using the extensions

The biggest saving is redrawing only what changed: with buffer age and a damage swap, a mostly still window costs a fraction of a full frame to show. The other extensions matter mainly to code and libraries ported from elsewhere.

**Redraw only what changed.** Ask for the buffer age each frame. With age 1 the buffer still holds the last frame, so draw only the part that changed and swap with that rectangle. Rectangles are x, y, width, height in pixels from the surface's bottom left, like `glScissor`.

```c
EGLint age = 0, rect[4] = { x, y, w, h };      /* the part that changes */
eglQuerySurface(dpy, surf, EGL_BUFFER_AGE_EXT, &age);
if (age == 1) {                               /* last frame still there */
    glEnable(GL_SCISSOR_TEST);
    glScissor(rect[0], rect[1], rect[2], rect[3]);
    draw_scene();
    glDisable(GL_SCISSOR_TEST);
    eglSwapBuffersWithDamageKHR(dpy, surf, rect, 1);
} else {                                      /* 0: first frame, resized, mode change */
    draw_scene();
    eglSwapBuffers(dpy, surf);
}
```

- In a window each rectangle is one `Wimp_UpdateWindow`; more than 16 are merged into their bounding box.
- Full screen, each rectangle is plotted after the vsync wait. Screen banks and direct rendering always show the whole frame.
- The age is 0 again after the window is resized or the screen mode changes: redraw everything then.
- With `EGL_KHR_partial_update`, call `eglSetDamageRegionKHR` after the age query and before drawing; a plain `eglSwapBuffers` then shows only that region. It's `EGL_BAD_ACCESS` if you didn't query the age this frame or call it twice.
- `egltest -w -D` (Obey file `egl-damage`) is a complete example: the edges keep the first frame while the middle changes colour.

**Sync objects.** Fences and server waits exist so code written for GPUs runs unchanged. Here a fence is already signalled when you get it.

```c
EGLSyncKHR fence = eglCreateSyncKHR(dpy, EGL_SYNC_FENCE_KHR, NULL);  /* needs a current context */
eglClientWaitSyncKHR(dpy, fence, EGL_SYNC_FLUSH_COMMANDS_BIT_KHR, EGL_FOREVER_KHR);
                                              /* -> EGL_CONDITION_SATISFIED_KHR */
eglDestroySyncKHR(dpy, fence);
```

A reusable sync (`EGL_SYNC_REUSABLE_KHR`) starts unsignalled and changes with `eglSignalSyncKHR`. The library doesn't block in `eglClientWaitSyncKHR`: an unsignalled wait returns `EGL_TIMEOUT_EXPIRED_KHR` at once, whatever the timeout. Poll it from your event loop.

**No surface needed.** Make a context current with no surface to load textures or build framebuffer objects before a window exists.

```c
eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx);   /* both, or neither */
/* ... glTexImage2D, glGenFramebuffersEXT ... */
eglMakeCurrent(dpy, win, win, ctx);    /* viewport and scissor start at the window's size */
```

Drawing to framebuffer 0 while surfaceless goes into a 1x1 stand-in buffer and is lost.

**Pixel access.** Lock a surface that isn't current to read or write its pixels directly: for software rendering of your own, or a video frame.

```c
EGLint ptr, pitch;
eglLockSurfaceKHR(dpy, surf, NULL);           /* surf must not be current */
eglQuerySurface(dpy, surf, EGL_BITMAP_POINTER_KHR, &ptr);
eglQuerySurface(dpy, surf, EGL_BITMAP_PITCH_KHR, &pitch);       /* bytes per row */
/* rows run top down; 32 bits a pixel */
eglUnlockSurfaceKHR(dpy, surf);
eglSwapBuffers(dpy, surf);                    /* shows it, no context needed */
```

- Red is at bit 0 and blue at bit 16 for `0x00BBGGRR` configs, the other way round for `0x00RRGGBB`. Query `EGL_BITMAP_PIXEL_RED_OFFSET_KHR` and friends rather than assuming.
- In `eglChooseConfig`, `EGL_MATCH_FORMAT_KHR` = `EGL_FORMAT_RGBA_8888_EXACT_KHR` picks the `0x00RRGGBB` configs; `EGL_FORMAT_RGBA_8888_KHR` matches all of them.
- A locked surface can't be made current or swapped (`EGL_BAD_ACCESS`).

**Video frames as textures.** To texture with a picture that changes every frame (video, a camera, your own software rendering), make the picture a 32bpp sprite and turn it into a texture once. The texture then reads the sprite's pixels in place: write the next frame into the sprite and draw, with no `glTexSubImage2D` copy in between.

```c
typedef void (*TargetTexture)(GLenum target, void *image);
TargetTexture target = (TargetTexture) eglGetProcAddress("glEGLImageTargetTexture2DOES");

EGLImageKHR img = eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_NATIVE_PIXMAP_KHR,
                                    (EGLClientBuffer) sprite, NULL);   /* the sprite's header */
glBindTexture(GL_TEXTURE_2D, tex);
glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);     /* no mipmaps */
target(GL_TEXTURE_2D, img);                   /* level 0 is now the sprite */

for (;;) {
    decode_next_frame_into(sprite);           /* write the pixels directly */
    draw_scene();                             /* the texture shows the new frame */
    eglSwapBuffers(dpy, surf);
}
```

- Check for `GL_OES_EGL_image` in `glGetString(GL_EXTENSIONS)` and keep an upload path for other GL libraries. In GLES code, `<GLES2/gl2ext.h>` declares `glEGLImageTargetTexture2DOES`; in desktop GL code get it with `eglGetProcAddress` as above.
- The sprite can be any size (1920x1080 is fine; up to 4096 each way) and either 32bpp colour order: `0x00BBGGRR` (type 6) or `0x00RRGGBB`. The top byte of each pixel isn't used: the texture is opaque (`GL_RGB`).
- Row 0 of the sprite (its top) is t = 0, the same as uploading the rows with `glTexImage2D`, so draw the top of the quad with t = 0 to see it the right way up.
- Only level 0: use `GL_LINEAR` or `GL_NEAREST` for `GL_TEXTURE_MIN_FILTER` (the default needs mipmaps, which would make the texture incomplete).
- The sprite must stay in memory while a texture uses it, even after `eglDestroyImageKHR`. Giving the texture new storage (`glTexImage2D`) ends the link and leaves the sprite alone.
- Speed: drawing with the texture costs the same as with an uploaded one of the same size (video sizes aren't powers of two, so both go through Mesa's general texture path); what's saved is the copy of every frame, and the second copy of the picture in memory.

**Error reporting.** A debug callback gets every EGL error with the function that raised it, so you needn't check `eglGetError` after each call while developing.

```c
static void EGLAPIENTRY on_egl_error(EGLenum error, const char *command, EGLint type,
                                     EGLLabelKHR thread, EGLLabelKHR object, const char *msg)
{
    log_printf("%s: %s\n", command, msg);      /* e.g. "eglMakeCurrent: EGL_BAD_MATCH" */
}

eglDebugMessageControlKHR(on_egl_error, NULL);  /* errors and critical messages */
eglLabelObjectKHR(dpy, EGL_OBJECT_SURFACE_KHR, surf, "main view");   /* shows up as object */
```

Write to a file, not stdout: printing from a Wimp task opens a command window.

**Platform displays.** Code that uses `eglGetPlatformDisplayEXT` (SDL, GLFW-style libraries) works with the RISC OS platform. The native window is a *pointer to* the Wimp handle; the pixmap is the sprite pointer as usual.

```c
int handle = window_handle;                   /* or -1 for the whole screen */
EGLDisplay dpy = eglGetPlatformDisplayEXT(EGL_PLATFORM_RISCOS, NULL, NULL);
EGLSurface s = eglCreatePlatformWindowSurfaceEXT(dpy, cfg, &handle, NULL);
```

**Flush control.** Creating a context with `EGL_CONTEXT_RELEASE_BEHAVIOR_KHR`, `EGL_CONTEXT_RELEASE_BEHAVIOR_NONE_KHR` skips the `glFlush` when you switch away from it. With software GL the saving is small.

## Limits, performance and troubleshooting

Rendering is Mesa's software rasteriser on one CPU core, so keep scenes simple and resolutions modest: fixed-function GL 1.x at 320x240 to 640x480 is where programs stay smooth.

**Pi 4 measurements (RISC OS 5, `egltest`)**

| Case | Frame rate | Render / present per frame |
| --- | --- | --- |
| Lit cube, 640x480 desktop window | ~210 fps | 1.3 ms / 3.1 ms |
| Same, plus a 160x120 GL view in the window | ~170 fps | 1.3 ms / 4.4 ms |
| Lit cube, full screen 1920x1200, vsync | 60 fps | 9.2 ms / waits for vsync |
| Same, no vsync | ~67 fps | 9.2 ms / 5.7 ms |
| Same, direct to screen | ~100 fps | 9.9 ms / 0 ms |

The window and full screen figures are from the 20.3.5-4 tests; rendering has got faster since. The riscos-mesa benchmark (`glbench`, Pi 4, 640x480, 24-bit depth + 8-bit stencil, 20.3.5-15, ms per frame and frames per second):

| Scene | ms | fps |
| --- | --- | --- |
| clear colour + depth | 0.58 | 1725 |
| lit cube | 1.78 | 562 |
| 12288 lit triangles | 9.79 | 102 |
| full-screen bilinear texture | 9.90 | 101 |
| 4 blended full-screen quads | 10.08 | 99 |
| fogged sky and ground, depth-tested | 11.31 | 88 |
| GLSL per-pixel shaded cube | 13.10 | 76 |
| racing-game-like scene (`game`, run only when named) | 10.72 | 93 |
| the same as TORCS draws it (`torcs`: alpha test, blending, fog) | 16.84 | 59 |

**NEON:** on CPUs that have it (every Pi 2 and later), the commonest per-pixel work runs four or eight pixels at a time: bilinear (`GL_LINEAR`) RGBA and RGB textures with `GL_MODULATE` or `GL_REPLACE` (and `GL_DECAL` for RGB), the usual transparency (`glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)`), smooth and one-colour fills, the depth test, the alpha test and vertex fog. 3D scenes also get a direct route for depth-tested rows of pixels, and pixels the depth test will hide aren't textured. The picture is exactly the same either way. Setting the system variable `MESA_NO_NEON` (`*Set MESA_NO_NEON 1`) turns it all off, for comparison. (`*Set MESA_NO_ROWGATHER 1` turns off just one part of it, the reading of texels a row at a time for pictures drawn square to the screen, for comparison.)

**GLSL is slower** than fixed-function GL for the same result, but less than it was, because of the shader JIT (from 20.3.5-14; see below). `*Set MESA_NO_JIT 1` turns it off.

**How shaders are made faster: the JIT**

A JIT ("just in time" compiler) turns code into machine code while the program runs. riscos-mesa has a small one of its own for GLSL fragment shaders, the per-pixel part of a shader.

- **Before:** Mesa's classic renderer runs shaders through an interpreter. It reads each instruction of the compiled shader, works out what it means and does it, for a batch of pixels, then moves on to the next. Much of the time goes on reading instructions and moving values in and out of memory rather than on the arithmetic itself.
- **Now:** the first time a shader is drawn, riscos-mesa looks for runs of plain arithmetic in it (adds, multiplies, dot products, mix, clamp, sin, pow and so on), between the parts it leaves to the interpreter: loops, IFs, discards and texture reads. Each run is translated into ARM NEON code that does four pixels at once and keeps values in NEON registers between instructions. The interpreter still runs the shader, and calls the compiled code for those runs.
- **Kept and reused:** the compiled code is stored by what the shader contains, in a 512 KB area inside the program (so a program needs about half a megabyte more WimpSlot), and reused every frame. The processor is told about new code with `OS_SynchroniseCodeAreas`, as RISC OS requires.
- **Accuracy:** sin, cos, exp, log, pow and 1/sqrt use approximations of their own, accurate to about 1 part in 10 million, so a colour can come out a step in 255 different from the interpreter's here and there. Everything else is computed as the interpreter computes it. It's checked against the interpreter on typical shaders and on hundreds of random ones, under emulation and on a Raspberry Pi 4. This is the one speed-up in riscos-mesa that isn't bit-for-bit identical, by design: no visible difference is the rule.
- **Speed:** glbench's shaded cube went from 27.1 ms to 13.3 ms a frame on a Pi 4. Texture reads and the per-pixel work around the shader (interpolating inputs, depth, writing the colour) aren't compiled, so shaders are still slower than fixed-function GL for the same picture.
- **When it's used:** only on processors with NEON (every Pi 2 and later); others run the interpreter as before. `*Set MESA_NO_JIT 1` before a program starts turns it off, for comparison or if you suspect it.

The fixed-function speed-ups (textures, blending, colour fills) aren't a JIT: for the commonest cases, Mesa's C code has been converted to NEON code and optimised, ahead of time, and it gives exactly the same pixels as the C code.

**Getting speed out of the renderer**

- **Finding out what your program draws:** `*Set MESA_STATS <Wimp$ScrapDir>.MesaStats` (from 20.3.5-15) before it starts makes riscos-mesa count the spans (rows of a triangle) it writes, and write the counts to that file when the program ends (and every 500 frames or so): how many depth-tested spans took the fast route, how many of their pixels passed the depth test (the rest were textured for nothing), and how many spans took the slower general route, with the commonest reasons (stencil test, alpha test, blending, fog, cut by the window). It changes nothing drawn and costs next to nothing; `*Unset MESA_STATS` turns it off.
- **Pixels cost most.** Time grows with the pixels drawn: a smaller window, or rendering smaller and scaling up full screen, is the biggest saving.
- **Textured triangles have a fast path.** It takes one 2D texture, a power of two in size, RGB or RGBA (8 bits a channel), in `GL_REPEAT` or `GL_CLAMP_TO_EDGE` mode (or `GL_CLAMP` with `GL_NEAREST`), with or without fog. Anything else goes through the general path, which can be much slower per pixel.
  - Use `GL_CLAMP_TO_EDGE`, not `GL_CLAMP`, with `GL_LINEAR`: `GL_CLAMP` blends in the border colour at the edges, which only the general path does.
  - Mipmaps, or different minification and magnification filters, use the general path unless you set `glHint(GL_PERSPECTIVE_CORRECTION_HINT, GL_FASTEST)`. Then each triangle uses one mipmap level, and perspective is corrected every 16 pixels instead of every pixel. Without the hint, rendering is exact.
  - Generic compressed formats (`GL_COMPRESSED_RGBA` and so on) are stored uncompressed, so they cost nothing, and ETC1 (OpenGL ES) is decoded once when loaded. Explicit S3TC formats are decoded for every texel: avoid them.
  - Several texture units, combiners and shaders take the general path.
- **Ask for a 24-bit depth buffer.** From 20.3.5-12 clearing one is a plain fill (glbench's colour and depth clear takes 62% less time than before); 16-bit depth buffers are cleared value by value as before. Programs clear every frame.
- **Fog** on smooth-shaded triangles is blended in integers, worked out exactly every 8 pixels under the default fog hint (a picture can differ by at most 1 in a colour channel).
- **Lighting with `GL_COLOR_MATERIAL`** is set up again only when a vertex's colour changes, so give a whole polygon or object one colour where you can.
- **Turn `GL_BLEND` off for opaque drawing.** Blending reads every pixel back first, even when the source is fully opaque.
- **Blending and colour masks** read the destination in place when it's a plain 32-bit buffer, so they're cheaper than they were, but each blended layer still costs a full pass over its pixels.
- **Surfaces, textures and viewports** are at most 4096 pixels each way.

**Limits**

- OpenGL 2.1, OpenGL ES 1.1 and ES 2.0; GL 3.x, core profiles and ES 3.x are refused.
- Threads work as EGL describes (see [Choosing configs and creating contexts](#choosing-configs-and-creating-contexts)), but have only been tested on the host test harness, not yet on a Pi.
- Swap interval in a desktop window is accepted but doesn't wait for vertical sync: that would stop every other task. Pace frames with `Wimp_PollIdle`. Full screen honours it.
- `EGL_CONFORMANT` is 0 for every config: the library passes the Khronos dEQP-EGL tests it can run (see `tests/host-harness/deqp`), but isn't certified by Khronos, and only certified implementations may claim conformance. Don't put `EGL_CONFORMANT` in the attributes you give `eglChooseConfig`.
- No multisampling, no EGL 1.5 entry points. No `eglBindTexImage` (pbuffers as textures); to texture from memory you write yourself, make an image of a sprite (see [Using the extensions](#using-the-extensions)).
- Static linking only; each program carries its own copy of Mesa (about 9 MB).

**Troubleshooting**

| Symptom | Cause and fix |
| --- | --- |
| `eglChooseConfig` returns no configs | Check what you asked for: all configs are 32-bit RGBA with depth 0, 16 or 24 and no multisampling |
| `eglCreateContext` returns `EGL_NO_CONTEXT`, `EGL_BAD_MATCH` | You asked for GL 3.x or core; ask for 2.1 or nothing |
| `eglMakeCurrent` fails, `EGL_BAD_MATCH` | The surface and the context were made from configs that differ in colour order, depth or stencil: use the same config for both |
| `eglMakeCurrent` fails, `EGL_BAD_ACCESS` | The context, or one of the surfaces, is current in another thread: release it there first |
| `eglChooseConfig` returns no configs, and you asked for `EGL_CONFORMANT` | No config claims conformance (see Limits): leave it out |
| Random crashes (abort on data transfer, illegal instruction) | Compile everything with `-fstack-clash-protection` |
| Image in a window doesn't come back after another window covers it | Call `eglRedrawWindowRISCOS` on Redraw_Window_Request |
| Colours swapped (red and blue) | A sprite or config in the other colour order: use `EGL_MATCH_NATIVE_PIXMAP`, or check `EGL_NATIVE_VISUAL_ID` |
| A window's image is missing from a screen grab, or sits over a menu | It's shown through a hardware overlay (the program asked, or `EGL$Overlay` is `on`): grabs don't see overlays; over a menu, call `eglCheckOverlaysRISCOS` on null events while not swapping. `*Set EGL$Overlay off` to rule overlays out |
| Full screen tears | Use the default sprite plot with a swap interval of 1; direct rendering and (on the Pi 4) screen banks tear |
| Desktop left covered after a full screen run | Be a Wimp task (`Wimp_Initialise`), then `Wimp_ForceRedraw` with window -1 and `Wimp_CloseDown` before exiting |
| "Window Manager is currently in use" | The program was started in a TaskWindow, which is already its Wimp task: start it with `*WimpTask` or from the Filer |
| Printing from a Wimp task pops up a window | Normal for UnixLib programs: write results to a file instead |
| Textured drawing much slower than expected | The textures miss the fast path: see "Getting speed out of the renderer" above (usually `GL_CLAMP`, mipmaps without the `GL_FASTEST` hint, or sizes that aren't powers of two) |
| A texture made from an image shows nothing (black or white) | The min filter still needs mipmaps: set `GL_TEXTURE_MIN_FILTER` to `GL_LINEAR` or `GL_NEAREST` |

**A Pi 4 quirk the library works around:** small sprites (well under 1 MB) plotted repeatedly kept showing their first image, black or a frozen frame, even though their memory had changed. Window surface sprites are therefore padded to at least 1 MB with rows that are never shown. If your own code plots small sprites that change every frame, it may need the same treatment.

**Licences.** Programs built with the devkit contain Mesa, UnixLib and the GCC runtime (and SDL, GLU, zlib, freeglut or OpenAL if used). Ship `LICENCES.txt` from the devkit with them. UnixLib (in part) and OpenAL are LGPL v2: open source programs are fine as they are; a closed source program must offer its object files so it can be relinked.

Further reading: the devkit's `examples/` (six small commented programs, from a full screen triangle to shaders, SDL2, GLUT and OpenAL); `tests/egltest.c` in the riscos-mesa repository, a complete example of every surface type and of a sprite used as a texture; `tests/glestest.c` for OpenGL ES; the [porting guides](porting/README.md); and `egl/README.md`, for how the library itself is put together.
