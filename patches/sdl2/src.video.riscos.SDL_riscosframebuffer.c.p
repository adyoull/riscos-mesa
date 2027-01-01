diff --git src/video/riscos/SDL_riscosframebuffer.c src/video/riscos/SDL_riscosframebuffer.c
--- src/video/riscos/SDL_riscosframebuffer.c
+++ src/video/riscos/SDL_riscosframebuffer.c
@@ -1,6 +1,6 @@
 /*
   Simple DirectMedia Layer
-  Copyright (C) 1997-2025 Sam Lantinga <slouken@libsdl.org>
+  Copyright (C) 1997-2022 Sam Lantinga <slouken@libsdl.org>
 
   This software is provided 'as-is', without any express or implied
   warranty.  In no event will the authors be held liable for any damages
@@ -20,32 +20,41 @@
 */
 #include "../../SDL_internal.h"
 
-#ifdef SDL_VIDEO_DRIVER_RISCOS
+#if SDL_VIDEO_DRIVER_RISCOS
 
 #include "../SDL_sysvideo.h"
 #include "SDL_riscosframebuffer_c.h"
 #include "SDL_riscosvideo.h"
 #include "SDL_riscoswindow.h"
+#include "SDL_riscosopengl.h"
 
 #include <kernel.h>
 #include <swis.h>
 
-int RISCOS_CreateWindowFramebuffer(_THIS, SDL_Window *window, Uint32 *format, void **pixels, int *pitch)
+int RISCOS_CreateWindowFramebuffer(_THIS, SDL_Window * window, Uint32 * format, void ** pixels, int *pitch)
 {
-    SDL_WindowData *driverdata = (SDL_WindowData *)window->driverdata;
+    SDL_WindowData *driverdata = (SDL_WindowData *) window->driverdata;
     const char *sprite_name = "display";
     unsigned int sprite_mode;
     _kernel_oserror *error;
     _kernel_swi_regs regs;
     SDL_DisplayMode mode;
     int size;
-    int w, h;
 
-    SDL_GetWindowSizeInPixels(window, &w, &h);
+    /* 2026: an OpenGL window's sprite belongs to the GL context. */
+    if (driverdata->gl_active) {
+        return SDL_SetError("Window uses OpenGL; it has no framebuffer surface");
+    }
 
     /* Free the old framebuffer surface */
     RISCOS_DestroyWindowFramebuffer(_this, window);
 
+#if SDL_VIDEO_OPENGL_OSMESA
+    /* 2026: shown through EGL (a hardware overlay, a render size), if the
+       program asked for it and it can be had */
+    if (RISCOS_FB_Create(_this, window, format, pixels, pitch))
+        return 0;
+#endif
     /* Create a new one */
     SDL_GetCurrentDisplayMode(SDL_GetWindowDisplayIndex(window), &mode);
     if ((SDL_ISPIXELFORMAT_PACKED(mode.format) || SDL_ISPIXELFORMAT_ARRAY(mode.format))) {
@@ -56,32 +65,53 @@ int RISCOS_CreateWindowFramebuffer(_THIS, SDL_Window *window, Uint32 *format, vo
         sprite_mode = (1 | (90 << 1) | (90 << 14) | (6 << 27));
     }
 
+    /* 2026: full screen with a matching pixel format: hand SDL the screen
+       memory itself, so presenting a frame needs no extra copy or sprite plot.
+       VDU variables: 6 = LineLength, 9 = Log2BPP, 11/12 = X/YWindLimit,
+       148 = ScreenStart.  */
+    if (((SDL_VideoData *) _this->driverdata)->wimp_sdl_window != window &&
+        SDL_BYTESPERPIXEL(*format) == 4) {
+        int vars[6] = { 148, 6, 9, 11, 12, -1 };
+        int vals[5];
+        regs.r[0] = (int)vars;
+        regs.r[1] = (int)vals;
+        if (_kernel_swi(OS_ReadVduVariables, &regs, &regs) == NULL &&
+            vals[0] != 0 && vals[2] == 5 &&
+            window->w <= vals[3] + 1 && window->h <= vals[4] + 1) {
+            driverdata->fb_direct = 1;
+            *pixels = (void *)vals[0];
+            *pitch = vals[1];
+            return 0;
+        }
+    }
+
     /* Calculate pitch */
-    *pitch = (((w * SDL_BYTESPERPIXEL(*format)) + 3) & ~3);
+    *pitch = (((window->w * SDL_BYTESPERPIXEL(*format)) + 3) & ~3);
 
     /* Allocate the sprite area */
-    size = sizeof(sprite_area) + sizeof(sprite_header) + ((*pitch) * h);
+    size = sizeof(sprite_area) + sizeof(sprite_header) + ((*pitch) * window->h);
     driverdata->fb_area = SDL_malloc(size);
     if (!driverdata->fb_area) {
         return SDL_OutOfMemory();
     }
 
-    driverdata->fb_area->size = size;
+    driverdata->fb_area->size  = size;
     driverdata->fb_area->count = 0;
     driverdata->fb_area->start = 16;
-    driverdata->fb_area->end = 16;
+    driverdata->fb_area->end   = 16;
 
     /* Create the actual image */
-    regs.r[0] = 256 + 15;
+    regs.r[0] = 256+15;
     regs.r[1] = (int)driverdata->fb_area;
     regs.r[2] = (int)sprite_name;
     regs.r[3] = 0;
-    regs.r[4] = w;
-    regs.r[5] = h;
+    regs.r[4] = window->w;
+    regs.r[5] = window->h;
     regs.r[6] = sprite_mode;
     error = _kernel_swi(OS_SpriteOp, &regs, &regs);
-    if (error) {
+    if (error != NULL) {
         SDL_free(driverdata->fb_area);
+        driverdata->fb_area = NULL;     /* (it was freed again at the next try) */
         return SDL_SetError("Unable to create sprite: %s (%i)", error->errmess, error->errnum);
     }
 
@@ -91,31 +121,349 @@ int RISCOS_CreateWindowFramebuffer(_THIS, SDL_Window *window, Uint32 *format, vo
     return 0;
 }
 
-int RISCOS_UpdateWindowFramebuffer(_THIS, SDL_Window *window, const SDL_Rect *rects, int numrects)
+static void RISCOS_vdu_word(int v)
+{
+    _kernel_oswrch(v & 0xff);
+    _kernel_oswrch((v >> 8) & 0xff);
+}
+
+/* 2026: the eigen factors a sprite plots with: a mode word's dpi (180 = 0,
+   90 = 1, 45 = 2), or the eigs themselves in RISC OS 5's mode word with
+   flags (type 15 in bits 27-31: bits 4-5 and 6-7 XEig and YEig, bits 8-15
+   ModeFlags, bits 20-26 the sprite type; what OS_SpriteOp 15 makes from an
+   alpha mode such as C16M LABGR, where reading it as dpi halved the
+   picture: RISC3D, 23 Nov 2026); otherwise (a mode number or the screen's
+   own mode specifier) the screen's. */
+static void
+RISCOS_SpriteEigs(const sprite_header *spr, int xeig, int yeig, int *sxe, int *sye)
+{
+    unsigned int mode = (unsigned int) spr->mode;
+    *sxe = xeig;
+    *sye = yeig;
+    if ((mode & 1) && (mode >> 27) == 15) {
+        *sxe = (mode >> 4) & 3;
+        *sye = (mode >> 6) & 3;
+    } else if ((mode & 1) && (mode >> 27) != 0) {
+        int xdpi = (mode >> 1) & 0x1FFF, ydpi = (mode >> 14) & 0x1FFF;
+        *sxe = xdpi >= 180 ? 0 : xdpi >= 90 ? 1 : 2;
+        *sye = ydpi >= 180 ? 0 : ydpi >= 90 ? 1 : 2;
+    }
+}
+
+/* 2026: whether a sprite has the screen's bits per pixel, so it can be
+   plotted as it is (PutSpriteUserCoords copies pixels without converting
+   them). A mode word's sprite type gives the sprite's (type 5: 16 bpp,
+   6: 32 bpp; RISC OS 5's mode word with flags has it in bits 20-26); a
+   mode number or specifier is the screen's own. A GL window's 32 bpp
+   sprite on a 64K colour desktop was shown as pairs of 16-bit pixels at
+   double width (David Sharp, 23 Nov 2026). */
+static SDL_bool
+RISCOS_SpriteMatchesScreen(const sprite_header *spr)
+{
+    unsigned int mode = (unsigned int) spr->mode;
+    int type, log2bpp = -1, screen = 0;
+    _kernel_swi_regs regs;
+    if (!(mode & 1) || (mode >> 27) == 0)
+        return SDL_TRUE;                /* a mode number or specifier: the screen's */
+    type = (mode >> 27) == 15 ? (int) ((mode >> 20) & 0x7F) : (int) (mode >> 27);
+    switch (type) {
+    case 1: log2bpp = 0; break;
+    case 2: log2bpp = 1; break;
+    case 3: log2bpp = 2; break;
+    case 4: log2bpp = 3; break;
+    case 5: log2bpp = 4; break;
+    case 6: log2bpp = 5; break;
+    default: return SDL_FALSE;
+    }
+    regs.r[0] = -1;
+    regs.r[1] = 9;                      /* Log2BPP */
+    if (_kernel_swi(OS_ReadModeVariable, &regs, &regs) == NULL)
+        screen = regs.r[2];
+    return log2bpp == screen ? SDL_TRUE : SDL_FALSE;
+}
+
+/* A screen of 256 colours or fewer (Log2BPP <= 3).  The framebuffer is then
+   a true colour sprite (there is no paletted pixel format here), and plotting
+   one needs a translation table: without it OS_SpriteOp returns no error and
+   draws nothing. */
+static SDL_bool
+RISCOS_ScreenIsPaletted(void)
+{
+    _kernel_swi_regs regs;
+    regs.r[0] = -1;
+    regs.r[1] = 9;                      /* Log2BPP */
+    return _kernel_swi(OS_ReadModeVariable, &regs, &regs) == NULL && regs.r[2] <= 3;
+}
+
+/* The table from the sprite to the current mode and palette, made anew for
+   each update since either may change (ColourTrans caches the big part, so
+   this is only a few words).  NULL if it can't be had: the error is set. */
+static void *
+RISCOS_TranslationTable(SDL_WindowData *driverdata)
 {
-    SDL_WindowData *driverdata = (SDL_WindowData *)window->driverdata;
+    static int table[16];
     _kernel_swi_regs regs;
     _kernel_oserror *error;
 
-    regs.r[0] = 512 + 52;
-    regs.r[1] = (int)driverdata->fb_area;
-    regs.r[2] = (int)driverdata->fb_sprite;
-    regs.r[3] = 0; /* window->x << 1; */
-    regs.r[4] = 0; /* window->y << 1; */
-    regs.r[5] = 0x50;
-    regs.r[6] = 0;
-    regs.r[7] = 0;
-    error = _kernel_swi(OS_SpriteOp, &regs, &regs);
-    if (error) {
-        return SDL_SetError("OS_SpriteOp 52 failed: %s (%i)", error->errmess, error->errnum);
+    regs.r[0] = (int)driverdata->fb_area;
+    regs.r[1] = (int)driverdata->fb_sprite;
+    regs.r[2] = -1;                     /* to the current mode */
+    regs.r[3] = -1;                     /* and palette */
+    regs.r[4] = 0;                      /* how big? */
+    regs.r[5] = 1;                      /* R1 points to the sprite */
+    error = _kernel_swi(ColourTrans_SelectTable, &regs, &regs);
+    if (error == NULL && regs.r[4] > (int)sizeof(table)) {
+        SDL_SetError("Colour translation table too big (%i bytes)", regs.r[4]);
+        return NULL;
+    }
+    if (error == NULL) {
+        regs.r[4] = (int)table;
+        error = _kernel_swi(ColourTrans_SelectTable, &regs, &regs);
+    }
+    if (error != NULL) {
+        SDL_SetError("ColourTrans_SelectTable failed: %s (%i)", error->errmess, error->errnum);
+        return NULL;
+    }
+    return table;
+}
+
+/* Say once why nothing is appearing (SDL_GetError): programs rarely check
+   the update.  Not from inside a Wimp redraw loop: it prints. */
+static void
+RISCOS_PlotFailed(void)
+{
+    static SDL_bool told;
+    if (!told) {
+        told = SDL_TRUE;
+        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "%s", SDL_GetError());
+    }
+}
+
+/* 2026: plot the framebuffer sprite for each rectangle of a Wimp redraw or
+   update loop.  block is the Wimp_RedrawWindow/UpdateWindow block.  Each
+   SDL pixel covers wscale_x x wscale_y screen pixels (2x2 in EX0 EY0
+   modes, see RISCOS_ChooseWindowScale).  paletted: a screen of 256 colours
+   or fewer, plotted through table; with none (it couldn't be had) nothing is
+   plotted, but the loop still has to be finished.  -1 and SDL_GetError if a
+   plot failed. */
+static int
+RISCOS_PlotWindowLoop(_THIS, SDL_Window *window, RISCOS_Redraw *redraw, int more, SDL_bool paletted, void *table)
+{
+    SDL_WindowData *driverdata = (SDL_WindowData *) window->driverdata;
+    SDL_VideoData *vdata = (SDL_VideoData *) _this->driverdata;
+    int xeig = vdata->xeig, yeig = vdata->yeig;
+    int sx = vdata->wscale_x > 0 ? vdata->wscale_x : 1;
+    int sy = vdata->wscale_y > 0 ? vdata->wscale_y : 1;
+    int scale[4], sxe, sye, result = 0;
+    _kernel_swi_regs regs;
+    _kernel_oserror *error;
+
+    while (more) {
+        if (driverdata && driverdata->fb_sprite && !(paletted && table == NULL)) {
+            int ox = redraw->box.x0 - redraw->scroll_x;   /* work area origin on screen */
+            int oy = redraw->box.y1 - redraw->scroll_y;
+            /* A plain plot doubles a 90 dpi sprite in a 180 dpi mode, so it
+               does when that's the size wanted.  PutSpriteScaled's factors
+               are screen pixels to sprite pixels, whatever the sprite's dpi
+               (seen on an i.MX6, 2027-01-01: a quarter of the size in EX0
+               EY0 with the dpi in them). */
+            RISCOS_SpriteEigs(driverdata->fb_sprite, xeig, yeig, &sxe, &sye);
+            scale[0] = sx; scale[1] = sy;
+            scale[2] = 1;  scale[3] = 1;
+            regs.r[1] = (int)driverdata->fb_area;
+            regs.r[2] = (int)driverdata->fb_sprite;
+            regs.r[3] = ox;
+            regs.r[4] = oy - ((window->h * sy) << yeig);
+            regs.r[5] = 0;
+            if (!paletted && (sx << xeig) == (1 << sxe) && (sy << yeig) == (1 << sye) &&
+                RISCOS_SpriteMatchesScreen(driverdata->fb_sprite)) {
+                regs.r[0] = 512+34;     /* plain plot */
+            } else {
+                regs.r[0] = 512+52;     /* PutSpriteScaled (converting pixels too) */
+                regs.r[6] = (int)scale;
+                regs.r[7] = (int)table; /* none for a true colour screen: SpriteExtend converts */
+            }
+            error = _kernel_swi(OS_SpriteOp, &regs, &regs);
+            if (error != NULL) {
+                result = SDL_SetError("Unable to plot the framebuffer: %s (%i)", error->errmess, error->errnum);
+            }
+        }
+        regs.r[1] = (int)redraw;
+        if (_kernel_swi(Wimp_GetRectangle, &regs, &regs) != NULL)
+            break;
+        more = regs.r[0];
+    }
+    return result;
+}
+
+/* The table for a window's plots, if the screen needs one */
+static void *
+RISCOS_WindowTable(SDL_Window *window, SDL_bool *paletted)
+{
+    SDL_WindowData *driverdata = (SDL_WindowData *) window->driverdata;
+    void *table = NULL;
+    *paletted = RISCOS_ScreenIsPaletted();
+    if (*paletted && driverdata && driverdata->fb_sprite) {
+        table = RISCOS_TranslationTable(driverdata);
+    }
+    return table;
+}
+
+void
+RISCOS_WimpPlotWindow(_THIS, SDL_Window *window, RISCOS_Redraw *redraw, int more)
+{
+    SDL_bool paletted;
+    void *table = RISCOS_WindowTable(window, &paletted);
+    SDL_WindowData *driverdata = (SDL_WindowData *) window->driverdata;
+    int result = RISCOS_PlotWindowLoop(_this, window, redraw, more, paletted, table);
+
+    if (result < 0 || (paletted && table == NULL && driverdata && driverdata->fb_sprite)) {
+        RISCOS_PlotFailed();
+    }
+}
+
+static int
+RISCOS_WimpUpdateFramebuffer(_THIS, SDL_Window * window, const SDL_Rect * rects, int numrects)
+{
+    SDL_VideoData *vdata = (SDL_VideoData *) _this->driverdata;
+    int xeig = vdata->xeig, yeig = vdata->yeig;
+    int sx = vdata->wscale_x > 0 ? vdata->wscale_x : 1;
+    int sy = vdata->wscale_y > 0 ? vdata->wscale_y : 1;
+    RISCOS_Redraw update;
+    int i, result = 0;
+    _kernel_swi_regs regs;
+    _kernel_oserror *error;
+    SDL_bool paletted;
+    /* once for all the rectangles: the mode and palette can't change between
+       them (that needs a Wimp_Poll) */
+    void *table = RISCOS_WindowTable(window, &paletted);
+
+    if (paletted && table == NULL) {
+        RISCOS_PlotFailed();
+        return -1;                      /* (the error is set) */
+    }
+
+    for (i = 0; i < numrects || (numrects == 0 && i == 0); i++) {
+        int l = 0, t = 0, w = window->w, h = window->h;
+        if (numrects > 0) {
+            l = rects[i].x; t = rects[i].y; w = rects[i].w; h = rects[i].h;
+            if (w <= 0 || h <= 0) continue;
+        }
+        update.window = vdata->wimp_window;
+        update.box.x0 = (l * sx) << xeig;
+        update.box.y0 = -(((t + h) * sy) << yeig);
+        update.box.x1 = ((l + w) * sx) << xeig;
+        update.box.y1 = -((t * sy) << yeig);
+        regs.r[1] = (int)&update;
+        error = _kernel_swi(Wimp_UpdateWindow, &regs, &regs);
+        if (error != NULL) {
+            result = SDL_SetError("Wimp_UpdateWindow failed: %s (%i)", error->errmess, error->errnum);
+            continue;
+        }
+        if (RISCOS_PlotWindowLoop(_this, window, &update, regs.r[0], paletted, table) < 0) {
+            result = -1;
+        }
+    }
+    if (result < 0) {
+        RISCOS_PlotFailed();
+    }
+    return result;
+}
+
+static int
+RISCOS_FullscreenUpdateFramebuffer(_THIS, SDL_Window * window, const SDL_Rect * rects, int numrects)
+{
+    /* 2026: plot only the dirty rectangles (by clipping the graphics window,
+       which SpriteExtend honours) and align the framebuffer with the top of
+       the screen so it matches the mouse coordinates from RISCOS_PollMouse. */
+    SDL_WindowData *driverdata = (SDL_WindowData *) window->driverdata;
+    _kernel_swi_regs regs;
+    _kernel_oserror *error = NULL;
+    SDL_Rect bounds;
+    int xeig = 1, yeig = 1, y0 = 0, i;
+    SDL_bool paletted = RISCOS_ScreenIsPaletted();
+    void *table = NULL;
+
+    if (paletted) {
+        table = RISCOS_TranslationTable(driverdata);
+        if (table == NULL) {
+            RISCOS_PlotFailed();
+            return -1;
+        }
+    }
+
+    xeig = ((SDL_VideoData *) _this->driverdata)->xeig;
+    yeig = ((SDL_VideoData *) _this->driverdata)->yeig;
+    if (SDL_GetDisplayBounds(0, &bounds) == 0 && bounds.h > window->h) {
+        y0 = (bounds.h - window->h) << yeig;
+    }
+
+    for (i = 0; i < numrects || (numrects == 0 && i == 0); i++) {
+        if (numrects > 0) {
+            int l = rects[i].x, t = rects[i].y, w = rects[i].w, h = rects[i].h;
+            if (w <= 0 || h <= 0) continue;
+            _kernel_oswrch(24);
+            RISCOS_vdu_word(l << xeig);
+            RISCOS_vdu_word(y0 + ((window->h - (t + h)) << yeig));
+            RISCOS_vdu_word(((l + w) << xeig) - 1);
+            RISCOS_vdu_word(y0 + ((window->h - t) << yeig) - 1);
+        }
+
+        /* Plain unscaled, untranslated plot (PutSpriteUserCoords, GCOL 0):
+           the sprite is already in the screen's pixel format.  Except on a
+           paletted screen: PutSpriteScaled, 1:1, through the table. */
+        regs.r[0] = paletted ? 512+52 : 512+34;
+        regs.r[1] = (int)driverdata->fb_area;
+        regs.r[2] = (int)driverdata->fb_sprite;
+        regs.r[3] = 0;
+        regs.r[4] = y0;
+        regs.r[5] = 0;
+        regs.r[6] = 0;          /* (PutSpriteScaled: pixel for pixel) */
+        regs.r[7] = (int)table;
+        error = _kernel_swi(OS_SpriteOp, &regs, &regs);
+        if (error != NULL) break;
+    }
+    if (numrects > 0) {
+        _kernel_oswrch(26); /* restore default graphics window */
+    }
+    if (error != NULL) {
+        SDL_SetError("Unable to plot the framebuffer: %s (%i)", error->errmess, error->errnum);
+        RISCOS_PlotFailed();
+        return -1;
     }
 
     return 0;
 }
 
-void RISCOS_DestroyWindowFramebuffer(_THIS, SDL_Window *window)
+int RISCOS_UpdateWindowFramebuffer(_THIS, SDL_Window * window, const SDL_Rect * rects, int numrects)
 {
-    SDL_WindowData *driverdata = (SDL_WindowData *)window->driverdata;
+    SDL_WindowData *driverdata = (SDL_WindowData *) window->driverdata;
+
+#if SDL_VIDEO_OPENGL_OSMESA
+    if (driverdata && driverdata->fb_egl)
+        return RISCOS_FB_Update(_this, window, rects, numrects) ? 0 : -1;
+#endif
+    if (RISCOS_IsWindowed((SDL_VideoData *)_this->driverdata) &&
+        ((SDL_VideoData *) _this->driverdata)->wimp_sdl_window == window) {
+        return RISCOS_WimpUpdateFramebuffer(_this, window, rects, numrects);
+    }
+    if (driverdata && driverdata->fb_direct) {
+        /* Already drawn straight into screen memory. */
+        return 0;
+    }
+    return RISCOS_FullscreenUpdateFramebuffer(_this, window, rects, numrects);
+}
+
+void RISCOS_DestroyWindowFramebuffer(_THIS, SDL_Window * window)
+{
+    SDL_WindowData *driverdata = (SDL_WindowData *) window->driverdata;
+
+    if (driverdata->gl_active)
+        return;             /* 2026: the GL sprite is freed by the GL code */
+    driverdata->fb_direct = 0;
+#if SDL_VIDEO_OPENGL_OSMESA
+    RISCOS_FB_Destroy(window);
+#endif
 
     if (driverdata->fb_area) {
         SDL_free(driverdata->fb_area);
