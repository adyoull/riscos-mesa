diff --git src/video/riscos/SDL_riscosevents.c src/video/riscos/SDL_riscosevents.c
--- src/video/riscos/SDL_riscosevents.c
+++ src/video/riscos/SDL_riscosevents.c
@@ -1,6 +1,6 @@
 /*
   Simple DirectMedia Layer
-  Copyright (C) 1997-2025 Sam Lantinga <slouken@libsdl.org>
+  Copyright (C) 1997-2022 Sam Lantinga <slouken@libsdl.org>
 
   This software is provided 'as-is', without any express or implied
   warranty.  In no event will the authors be held liable for any damages
@@ -20,19 +20,147 @@
 */
 #include "../../SDL_internal.h"
 
-#ifdef SDL_VIDEO_DRIVER_RISCOS
+#if SDL_VIDEO_DRIVER_RISCOS
 
 #include "../../events/SDL_events_c.h"
+#include "../../events/SDL_windowevents_c.h"
+#include "../../events/SDL_dropevents_c.h"
 
+#include "SDL.h"
 #include "SDL_log.h"
+#include "SDL_timer.h"
 #include "SDL_riscosvideo.h"
 #include "SDL_riscosevents_c.h"
+#include "SDL_riscoswindow.h"
+#include "SDL_riscosmodes.h"
+#include "SDL_riscosopengl.h"
 #include "scancodes_riscos.h"
+#if !SDL_THREADS_DISABLED
+#include "../../thread/SDL_thread_c.h"  /* SDL_RISCOS_CoresForThreads */
+#endif
 
 #include <kernel.h>
+#include <stdlib.h>
+#include <time.h>
 #include <swis.h>
 
-static SDL_Scancode SDL_RISCOS_translate_keycode(int keycode)
+/* 2026: quitting from the desktop.
+
+   Message_PreQuit (8) is sent to a task that the user quits from the Task
+   Manager, and broadcast to all tasks when the desktop is being shut down.
+   A task that doesn't object is then sent Message_Quit (0), and must exit.
+   We always object (by acknowledging the PreQuit), and post SDL_QUIT, so
+   the program can quit its own way: ask "are you sure?", save, clean up.
+   Bit 0 of the flag word at +20 is set when only this task is being quit;
+   it is clear (or the word is missing) for a desktop shutdown, and then,
+   once the program has quit, the shutdown has to be restarted: a
+   Ctrl-Shift-F12 key press through Wimp_ProcessKey
+   (RISCOS_RestartShutdown). If the program doesn't quit (the user said no),
+   the shutdown stays cancelled. SDL can't tell us which answer was given,
+   so the shutdown is only restarted if the program quits within
+   RISCOS_SHUTDOWN_ANSWER_MS of the PreQuit, and not if the user quits it
+   another way in the meantime (icon bar menu, close icon): after "no",
+   quitting the program later must not shut the desktop down.
+
+   Message_Quit means the task must go. We post SDL_APP_TERMINATING and
+   SDL_QUIT, and give the program the chance to act on them; if it takes
+   them and asks for more events instead of quitting, the driver quits
+   for it (SDL_Quit and exit). */
+#define RISCOS_SHUTDOWN_ANSWER_MS 30000
+
+static struct
+{
+    SDL_bool shutdown_pending;  /* we objected to a desktop shutdown */
+    Uint32 shutdown_ticks;      /* when (SDL_GetTicks) */
+    SDL_bool quit_received;     /* Message_Quit arrived: the task must exit */
+} riscos_quit;
+
+/* Restart a desktop shutdown that we objected to, if the program is now
+   quitting in answer to it. Called before Wimp_CloseDown, and at exit for
+   programs that exit without SDL_Quit. */
+void
+RISCOS_RestartShutdown(void)
+{
+    if (riscos_quit.shutdown_pending &&
+        SDL_GetTicks() - riscos_quit.shutdown_ticks < RISCOS_SHUTDOWN_ANSWER_MS) {
+        _kernel_swi_regs regs;
+        regs.r[0] = 0x1FC;      /* Ctrl-Shift-F12 */
+        _kernel_swi(Wimp_ProcessKey, &regs, &regs);
+    }
+    riscos_quit.shutdown_pending = SDL_FALSE;
+}
+
+/* The user asked to quit just the program (icon bar menu, close icon): a
+   desktop shutdown they said no to earlier must not restart. */
+static void
+RISCOS_ForgetShutdown(void)
+{
+    riscos_quit.shutdown_pending = SDL_FALSE;
+}
+
+static void
+RISCOS_WimpMessage(_THIS, RISCOS_Message *message)
+{
+    _kernel_swi_regs regs;
+
+    switch (message->action) {
+    case 8:  /* Message_PreQuit */
+        riscos_quit.shutdown_pending =
+            (message->size < 24 || (message->data[0] & 1) == 0) ? SDL_TRUE : SDL_FALSE;
+        riscos_quit.shutdown_ticks = SDL_GetTicks();
+        message->your_ref = message->my_ref;    /* object: acknowledge it */
+        regs.r[0] = 19;                          /* User_Message_Acknowledge */
+        regs.r[1] = (int)message;
+        regs.r[2] = message->sender;
+        _kernel_swi(Wimp_SendMessage, &regs, &regs);
+        SDL_SendQuit();
+        break;
+    case 0x400C1: /* Message_ModeChange: the desktop's screen mode changed */
+        RISCOS_UpdateEigs(_this);                /* OS units per pixel may have too */
+        RISCOS_PointerBoxReset();                /* the mouse's box is the new screen now;
+                                                    the next poll raises its bottom again */
+        RISCOS_DesktopModeChanged(_this);        /* SDL's desktop display mode */
+        RISCOS_WindowModeChanged(_this);         /* the window fits the new mode */
+        break;
+    case 3:  /* Message_DataLoad: a file dropped on a window or the icon bar icon */
+        /* data: window (-2: the icon bar), icon, x, y, estimated size, file type, then
+           the file's name. Files only: a directory (&1000) or application (&2000) isn't
+           taken, so the Filer leaves it alone; nor is anything while the program has
+           turned SDL_DROPFILE off. SDL_DROPFILE has the RISC OS name, as given, and the
+           window it was dropped on (NULL for the icon bar). Not handled yet: a drag
+           from another program's save box (Message_DataSave, which needs the
+           <Wimp$Scrap> exchange). */
+        if (message->data[5] != 0x1000 && message->data[5] != 0x2000 &&
+            SDL_GetEventState(SDL_DROPFILE) == SDL_ENABLE) {
+            SDL_VideoData *driverdata = (SDL_VideoData *) _this->driverdata;
+            SDL_Window *target = NULL;
+            char file[236];
+            if (message->data[0] != -2 && message->data[0] == driverdata->wimp_window)
+                target = driverdata->wimp_sdl_window;
+            SDL_strlcpy(file, (const char *)&message->data[6], sizeof(file));
+            message->your_ref = message->my_ref;
+            message->action = 4;                     /* Message_DataLoadAck */
+            regs.r[0] = 17;                          /* User_Message */
+            regs.r[1] = (int)message;
+            regs.r[2] = message->sender;
+            _kernel_swi(Wimp_SendMessage, &regs, &regs);
+            SDL_SendDropFile(target, file);
+            SDL_SendDropComplete(target);
+        }
+        break;
+    case 0:  /* Message_Quit */
+        riscos_quit.shutdown_pending = SDL_FALSE;
+        riscos_quit.quit_received = SDL_TRUE;
+        SDL_SendAppEvent(SDL_APP_TERMINATING);
+        SDL_SendQuit();
+        break;
+    default:
+        break;
+    }
+}
+
+static SDL_Scancode
+SDL_RISCOS_translate_keycode(int keycode)
 {
     SDL_Scancode scancode = SDL_SCANCODE_UNKNOWN;
 
@@ -49,23 +177,84 @@ static SDL_Scancode SDL_RISCOS_translate_keycode(int keycode)
     return scancode;
 }
 
-void RISCOS_PollKeyboard(_THIS)
+/* 2026: text input.  Key up/down events come from scanning the keyboard,
+   but typed characters come from the keyboard buffer (full screen) or the
+   Wimp's Key_Pressed events (windowed).  RISC OS characters are Latin-1. */
+static void
+RISCOS_SendTextChar(int c)
+{
+    char text[3];
+
+    if (c < 32 || c == 127 || (c >= 128 && c < 160) || c > 255)
+        return;                     /* control, delete and special keys */
+    if (c < 128) {
+        text[0] = (char)c;
+        text[1] = 0;
+    } else {
+        text[0] = (char)(0xC0 | (c >> 6));
+        text[1] = (char)(0x80 | (c & 0x3F));
+        text[2] = 0;
+    }
+    SDL_SendKeyboardText(text);
+}
+
+static void
+RISCOS_DrainKeyboardBuffer(void)
+{
+    _kernel_swi_regs regs;
+    int n;
+
+    /* OS_Byte 145: get a character from buffer 0 (keyboard); C set = empty. */
+    for (n = 0; n < 32; n++) {
+        int flags;
+        regs.r[0] = 145;
+        regs.r[1] = 0;
+        if (_kernel_swi_c(OS_Byte, &regs, &regs, &flags) != NULL || flags)
+            break;
+        RISCOS_SendTextChar(regs.r[2] & 0xFF);
+    }
+}
+
+void
+RISCOS_PollKeyboard(_THIS)
 {
     SDL_VideoData *driverdata = (SDL_VideoData *)_this->driverdata;
     Uint8 key = 2;
     int i;
 
+    /* 2026: in windowed mode only read the keyboard while we have the focus. */
+    if (RISCOS_IsWindowed(driverdata) && !driverdata->has_caret) {
+        for (i = 0; i < RISCOS_MAX_KEYS_PRESSED; i++) {
+            if (driverdata->key_pressed[i] != 255) {
+                SDL_SendKeyboardKey(SDL_RELEASED, SDL_RISCOS_translate_keycode(driverdata->key_pressed[i]));
+                driverdata->key_pressed[i] = 255;
+            }
+        }
+        driverdata->repeat_key = 255;
+        return;
+    }
+
     /* Check for key releases */
     for (i = 0; i < RISCOS_MAX_KEYS_PRESSED; i++) {
         if (driverdata->key_pressed[i] != 255) {
             if ((_kernel_osbyte(129, driverdata->key_pressed[i] ^ 0xff, 0xff) & 0xff) != 255) {
                 SDL_SendKeyboardKey(SDL_RELEASED, SDL_RISCOS_translate_keycode(driverdata->key_pressed[i]));
+                if (driverdata->key_pressed[i] == driverdata->repeat_key) {
+                    driverdata->repeat_key = 255;
+                }
                 driverdata->key_pressed[i] = 255;
             }
         }
     }
 
-    /* Check for key presses */
+    /* Typed characters (full screen; the Wimp delivers them when windowed). */
+    if (!RISCOS_IsWindowed(driverdata))
+        RISCOS_DrainKeyboardBuffer();
+
+    /* Check for key presses. 2026: only keys that weren't down at the last
+       poll are sent: the scan sees every key held, and sending those again
+       on every poll gave a repeat (SDL_KEYDOWN, repeat 1) each frame, so a
+       tap acted several times (reported by the fheroes2 port). */
     while (key < 0xff) {
         key = _kernel_osbyte(121, key + 1, 0) & 0xff;
         switch (key) {
@@ -82,20 +271,48 @@ void RISCOS_PollKeyboard(_THIS)
             break;
 
         default:
-            SDL_SendKeyboardKey(SDL_PRESSED, SDL_RISCOS_translate_keycode(key));
-
-            /* Record the press so we can detect release later. */
+            /* Already down, or a new press: record it so we can detect
+               the release later. A key that doesn't fit in the table
+               isn't sent at all, as its release couldn't be. */
             for (i = 0; i < RISCOS_MAX_KEYS_PRESSED; i++) {
                 if (driverdata->key_pressed[i] == key) {
                     break;
                 }
                 if (driverdata->key_pressed[i] == 255) {
+                    int delay;
                     driverdata->key_pressed[i] = key;
+                    SDL_SendKeyboardKey(SDL_PRESSED, SDL_RISCOS_translate_keycode(key));
+                    /* the newest key held auto-repeats, after the
+                       keyboard's delay (OS_Byte 196, centiseconds; 0 =
+                       no auto-repeat) */
+                    delay = _kernel_osbyte(196, 0, 255) & 0xff;
+                    driverdata->repeat_key = delay ? key : 255;
+                    driverdata->repeat_due = SDL_GetTicks() + delay * 10;
                     break;
                 }
             }
         }
     }
+
+    /* 2026: auto-repeat as the desktop does it: the held key is sent again
+       (SDL marks it as a repeat) at the keyboard's repeat rate (OS_Byte
+       197, centiseconds; 0 = none), read each time so *Configure and
+       *FX 11/12 changes apply. A slow frame gives one repeat, not a burst. */
+    if (driverdata->repeat_key != 255) {
+        const Uint32 now = SDL_GetTicks();
+        if (SDL_TICKS_PASSED(now, driverdata->repeat_due)) {
+            const int rate = (_kernel_osbyte(196, 0, 255) >> 8) & 0xff;
+            if (rate) {
+                SDL_SendKeyboardKey(SDL_PRESSED, SDL_RISCOS_translate_keycode(driverdata->repeat_key));
+                driverdata->repeat_due += rate * 10;
+                if (SDL_TICKS_PASSED(now, driverdata->repeat_due)) {
+                    driverdata->repeat_due = now + rate * 10;
+                }
+            } else {
+                driverdata->repeat_key = 255;
+            }
+        }
+    }
 }
 
 static const Uint8 mouse_button_map[] = {
@@ -109,49 +326,465 @@ static const Uint8 mouse_button_map[] = {
     SDL_BUTTON_X2 + 3
 };
 
-void RISCOS_PollMouse(_THIS)
+/* 2026: the icon bar's "bring to front automatically" option (Configure,
+   Windows) brings it forward when the pointer reaches the bottom of the
+   screen. Over a full window (full screen that multitasks) that flashed
+   the icon bar over the game whenever the player pushed the pointer down
+   to scroll (reported with fheroes2). So while the pointer is over a full
+   window the mouse's bounding box (OS_Word 21,1) stops a few pixels above
+   the screen's bottom, and a pointer at the box's bottom edge is reported
+   to the program as the window's bottom row (RISCOS_PollMouseWindowed),
+   so edge scrolling on the last row still works. The whole screen comes
+   back when the pointer leaves the window (onto a menu or another task's
+   window), when the window goes, on a mode change and at exit.
+   SDL$PointerMargin sets the margin in pixels (default 2, 0 = off). */
+static int riscos_box_raised;      /* OS units the bottom is raised by, 0 = whole screen */
+static int riscos_box_margin = -1; /* pixels, -1 = not read yet */
+
+static int
+RISCOS_ModeVar(int var)
+{
+    _kernel_swi_regs regs;
+    regs.r[0] = -1;
+    regs.r[1] = var;
+    if (_kernel_swi(OS_ReadModeVariable, &regs, &regs) != NULL)
+        return 0;
+    return regs.r[2];
+}
+
+static void
+RISCOS_WriteMouseBox(int bottom)
+{
+    /* the whole screen, but for the bottom: XWindLimit/YWindLimit are the
+       last pixel, so the box's right and top are inclusive OS units */
+    int right = ((RISCOS_ModeVar(11) + 1) << RISCOS_ModeVar(4)) - 1;
+    int top = ((RISCOS_ModeVar(12) + 1) << RISCOS_ModeVar(5)) - 1;
+    unsigned char block[9];
+    _kernel_swi_regs regs;
+
+    block[0] = 1;                  /* OS_Word 21,1: define the mouse's bounding box */
+    block[1] = 0; block[2] = 0;    /* left, bottom, right, top: 16 bits, low byte first */
+    block[3] = bottom & 0xff; block[4] = (bottom >> 8) & 0xff;
+    block[5] = right & 0xff;  block[6] = (right >> 8) & 0xff;
+    block[7] = top & 0xff;    block[8] = (top >> 8) & 0xff;
+    regs.r[0] = 21;
+    regs.r[1] = (int)block;
+    _kernel_swi(OS_Word, &regs, &regs);
+}
+
+static void
+RISCOS_RestoreMouseBox(void)
+{
+    if (riscos_box_raised) {
+        RISCOS_WriteMouseBox(0);
+        riscos_box_raised = 0;
+    }
+}
+
+void
+RISCOS_KeepPointerOffBottom(_THIS, SDL_bool keep)
+{
+    static SDL_bool at_exit;
+    SDL_VideoData *vdata = (SDL_VideoData *) _this->driverdata;
+    int raise = 0;
+
+    if (keep) {
+        if (riscos_box_margin < 0) {
+            const char *env = SDL_getenv("SDL$PointerMargin");
+            riscos_box_margin = 2;
+            if (env && *env >= '0' && *env <= '9') {
+                riscos_box_margin = SDL_atoi(env);
+                if (riscos_box_margin > 64)
+                    riscos_box_margin = 64;
+            }
+        }
+        raise = riscos_box_margin << vdata->yeig;
+    }
+    if (raise == riscos_box_raised)
+        return;
+    if (raise && !at_exit) {
+        atexit(RISCOS_RestoreMouseBox);     /* never leave the desktop's pointer boxed in */
+        at_exit = SDL_TRUE;
+    }
+    RISCOS_WriteMouseBox(raise);
+    riscos_box_raised = raise;
+}
+
+int
+RISCOS_PointerBoxRaised(void)
+{
+    return riscos_box_raised;
+}
+
+void
+RISCOS_PointerBoxReset(void)
+{
+    riscos_box_raised = 0;
+}
+
+/* 2026: where a window's pixels are on the screen, to map the pointer both
+   ways. Pixel (0, 0) starts at OS units (ox, oy), oy being its top row (y
+   counts down from there), and the window->w x window->h pixels cover
+   sw x sh screen pixels (more when a window scale or an EGL render size
+   stretches them). */
+typedef struct {
+    int ox, oy;
+    int sw, sh;
+} RISCOS_PointerMap;
+
+static SDL_bool
+RISCOS_GetPointerMap(_THIS, SDL_Window *window, RISCOS_PointerMap *m)
+{
+    SDL_VideoData *vdata = (SDL_VideoData *)_this->driverdata;
+    SDL_WindowData *wd = window ? (SDL_WindowData *)window->driverdata : NULL;
+    int xeig = vdata->xeig, yeig = vdata->yeig;
+
+    if (!window)
+        return SDL_FALSE;
+    if (RISCOS_IsWindowed(vdata)) {
+        RISCOS_WindowState state;
+        _kernel_swi_regs regs;
+        state.open.window = vdata->wimp_window;
+        regs.r[1] = (int)&state;
+        if (_kernel_swi(Wimp_GetWindowState, &regs, &regs) != NULL)
+            return SDL_FALSE;
+        if (wd && wd->gl_egl) {
+            /* EGL stretches the frame over the visible area, which is
+               smaller than the work area if the window doesn't fit on the
+               screen. (visible.y1 is exclusive: the top row of pixels
+               starts 1 OS unit below it.) */
+            m->ox = state.open.visible.x0;
+            m->oy = state.open.visible.y1 - 1;
+            m->sw = (state.open.visible.x1 - state.open.visible.x0) >> xeig;
+            m->sh = (state.open.visible.y1 - state.open.visible.y0) >> yeig;
+        } else {
+            m->ox = state.open.visible.x0 - state.open.scroll_x;
+            m->oy = state.open.visible.y1 - state.open.scroll_y - 1;
+            m->sw = RISCOS_ShownW(window) * (vdata->wscale_x > 0 ? vdata->wscale_x : 1);
+            m->sh = RISCOS_ShownH(window) * (vdata->wscale_y > 0 ? vdata->wscale_y : 1);
+        }
+    } else {
+        /* full screen: a GL window on the EGL path is stretched over the
+           whole screen; anything else is shown pixel for pixel */
+        SDL_Rect rect;
+        if (SDL_GetDisplayBounds(0, &rect) < 0)
+            return SDL_FALSE;
+        m->ox = 0;
+        m->oy = (rect.h << yeig) - 1;
+        m->sw = (wd && wd->gl_egl) ? rect.w : window->w;
+        m->sh = (wd && wd->gl_egl) ? rect.h : window->h;
+    }
+    if (m->sw < 1) m->sw = 1;
+    if (m->sh < 1) m->sh = 1;
+    return SDL_TRUE;
+}
+
+/* screen OS units -> window pixels (not clipped to the window) */
+static void
+RISCOS_ScreenToWindow(_THIS, SDL_Window *window, const RISCOS_PointerMap *m,
+                      int osx, int osy, int *x, int *y)
+{
+    SDL_VideoData *vdata = (SDL_VideoData *)_this->driverdata;
+    int px = (osx - m->ox) >> vdata->xeig, py = (m->oy - osy) >> vdata->yeig;
+    *x = (m->sw != window->w) ? (int)(((long long)px * window->w) / m->sw) : px;
+    *y = (m->sh != window->h) ? (int)(((long long)py * window->h) / m->sh) : py;
+}
+
+/* window pixels -> screen OS units: the first screen pixel that maps back
+   to x, y */
+static void
+RISCOS_WindowToScreen(_THIS, SDL_Window *window, const RISCOS_PointerMap *m,
+                      int x, int y, int *osx, int *osy)
+{
+    SDL_VideoData *vdata = (SDL_VideoData *)_this->driverdata;
+    int px = (int)(((long long)x * m->sw + window->w - 1) / window->w);
+    int py = (int)(((long long)y * m->sh + window->h - 1) / window->h);
+    *osx = m->ox + (px << vdata->xeig);
+    *osy = m->oy - (py << vdata->yeig);
+}
+
+/* OS_Word 21,3: move the pointer (OS units) */
+static void
+RISCOS_SetPointerPosition(int osx, int osy)
+{
+    unsigned char block[5];
+    _kernel_swi_regs regs;
+    block[0] = 3;
+    block[1] = osx & 0xff; block[2] = (osx >> 8) & 0xff;
+    block[3] = osy & 0xff; block[4] = (osy >> 8) & 0xff;
+    regs.r[0] = 21;
+    regs.r[1] = (int)block;
+    _kernel_swi(OS_Word, &regs, &regs);
+}
+
+/* SDL_WarpMouseInWindow: the pointer to window pixel x, y (and SDL told
+   at once, rather than at the next poll) */
+int
+RISCOS_WarpPointer(_THIS, SDL_Window *window, int x, int y)
+{
+    RISCOS_PointerMap m;
+    int osx, osy;
+    if (!RISCOS_GetPointerMap(_this, window, &m))
+        return SDL_Unsupported();
+    RISCOS_WindowToScreen(_this, window, &m, x, y, &osx, &osy);
+    RISCOS_SetPointerPosition(osx, osy);
+    SDL_SendMouseMotion(window, SDL_GetMouse()->mouseID, 0, x, y);
+    return 0;
+}
+
+/* 2026: where relative mode holds the pointer: the window's middle, on
+   the whole screen pixel OS_Word 21 really puts it on. (Off a pixel, every
+   poll read the half pixel between as a move: the view drifted with the
+   mouse still. David Sharp, dhewm3 on a Pi 4.) */
+static void
+RISCOS_RelativeCentre(_THIS, SDL_Window *window, const RISCOS_PointerMap *m, int *cx, int *cy)
+{
+    SDL_VideoData *vdata = (SDL_VideoData *)_this->driverdata;
+    RISCOS_WindowToScreen(_this, window, m, window->w / 2, window->h / 2, cx, cy);
+    *cx &= ~((1 << vdata->xeig) - 1);
+    *cy &= ~((1 << vdata->yeig) - 1);
+}
+
+void
+RISCOS_CentrePointer(_THIS, SDL_Window *window)
+{
+    RISCOS_PointerMap m;
+    int osx, osy;
+    if (window && RISCOS_GetPointerMap(_this, window, &m)) {
+        RISCOS_RelativeCentre(_this, window, &m, &osx, &osy);
+        RISCOS_SetPointerPosition(osx, osy);
+    }
+}
+
+/* 2026: relative mouse mode (mouse look in first person games): the
+   pointer is kept in the middle of the window. Each poll reports how far
+   it has moved from there in screen pixels, as other systems report a
+   mouse's own movement: not scaled to the window's pixels, so a game
+   turns as fast at any window scale or render size (a 300 line render
+   size full screen turned it at under half speed: David Sharp). Then it
+   puts the pointer back. Not while another task has the input focus: the
+   pointer is the desktop's then, and where it is when relative mode
+   takes it again isn't a move (rel_discard; likewise after the mode
+   starts and after a screen mode change: that turned the view at the
+   start of play). Returns SDL_TRUE if it took the motion. */
+static SDL_bool
+RISCOS_PollRelativeMotion(_THIS, SDL_Window *window, int osx, int osy)
+{
+    SDL_VideoData *vdata = (SDL_VideoData *)_this->driverdata;
+    RISCOS_PointerMap m;
+    int cx, cy, dx, dy;
+
+    if (!vdata->relative_mouse || !window || (RISCOS_IsWindowed(vdata) && !vdata->has_caret) ||
+        !RISCOS_GetPointerMap(_this, window, &m)) {
+        vdata->rel_discard = SDL_TRUE;
+        return SDL_FALSE;
+    }
+    RISCOS_RelativeCentre(_this, window, &m, &cx, &cy);
+    if (vdata->rel_discard) {
+        vdata->rel_discard = SDL_FALSE;
+        vdata->rel_rest_x = vdata->rel_rest_y = 0;
+    } else {
+        /* OS units moved (y up on the screen, down in SDL), sent as whole
+           screen pixels, the rest carried over */
+        vdata->rel_rest_x += osx - cx;
+        vdata->rel_rest_y += cy - osy;
+        dx = vdata->rel_rest_x / (1 << vdata->xeig);
+        dy = vdata->rel_rest_y / (1 << vdata->yeig);
+        vdata->rel_rest_x -= dx * (1 << vdata->xeig);
+        vdata->rel_rest_y -= dy * (1 << vdata->yeig);
+        if (dx != 0 || dy != 0)
+            SDL_SendMouseMotion(window, SDL_GetMouse()->mouseID, 1, dx, dy);
+    }
+    if (osx != cx || osy != cy)
+        RISCOS_SetPointerPosition(cx, cy);
+    return SDL_TRUE;
+}
+
+void
+RISCOS_SetCaretFocus(_THIS, SDL_bool has)
+{
+    SDL_VideoData *vdata = (SDL_VideoData *)_this->driverdata;
+    vdata->has_caret = has;
+    SDL_SetKeyboardFocus(has ? vdata->wimp_sdl_window : NULL);
+}
+
+/* 2026: mouse handling for a Wimp window. */
+static void
+RISCOS_PollMouseWindowed(_THIS)
 {
     SDL_VideoData *driverdata = (SDL_VideoData *)_this->driverdata;
     SDL_Mouse *mouse = SDL_GetMouse();
-    SDL_Rect rect;
+    SDL_Window *window = driverdata->wimp_sdl_window;
+    int xeig = driverdata->xeig, yeig = driverdata->yeig;
+    RISCOS_PointerMap map;
+    RISCOS_Pointer ptr;
+    int i, x, y, buttons;
+    SDL_bool inside, relative;
+    _kernel_swi_regs regs;
+
+    regs.r[1] = (int)&ptr;
+    if (_kernel_swi(Wimp_GetPointerInfo, &regs, &regs) != NULL)
+        return;
+    if (!RISCOS_GetPointerMap(_this, window, &map))
+        return;
+    /* (in relative mode the pointer is held in the window: see
+       RISCOS_PollRelativeMotion) */
+    relative = RISCOS_PollRelativeMotion(_this, window, ptr.x, ptr.y);
+
+    buttons = ptr.buttons & 7;
+    /* 2026: the work area only (icon -1): over the title bar, scroll bars
+       and border icons the Wimp gives our window handle too, with icons -2
+       to -13, and a drag of the window or a click on its close icon is not
+       the program's (a drag started inside still is, below) */
+    inside = (ptr.window == driverdata->wimp_window && ptr.icon == -1) ? SDL_TRUE : SDL_FALSE;
+    /* 2026: a click that was pressed and released between two polls (easy
+       when a frame takes 100 ms or more, as with software OpenGL) was never
+       seen. The Wimp's Mouse_Click event records it: report the press now
+       and the release on the next poll. */
+    if (driverdata->pending_clicks != 0) {
+        int missed = driverdata->pending_clicks & ~driverdata->last_mouse_buttons;
+        driverdata->pending_clicks = 0;
+        if (missed != 0) {
+            buttons |= missed;
+            inside = SDL_TRUE;
+            /* report the press where it happened (the pointer may have
+               moved on since); the next poll moves it back */
+            ptr.x = driverdata->pending_click_x;
+            ptr.y = driverdata->pending_click_y;
+        }
+    }
+    /* Keep reporting while a button pressed inside the window is held (drags). */
+    if (!inside && driverdata->buttons_inside != 0 && buttons != 0)
+        inside = SDL_TRUE;
+    if (relative)
+        inside = SDL_TRUE;
+
+    /* 2026: over a full window the pointer can't reach the screen's
+       bottom few pixels (the icon bar would come forward: see
+       RISCOS_KeepPointerOffBottom); on the lowest pixel row it can reach
+       it counts as the bottom row, so edge scrolling still works */
+    RISCOS_KeepPointerOffBottom(_this, (inside && driverdata->full_window) ? SDL_TRUE : SDL_FALSE);
+    if (inside && driverdata->full_window && RISCOS_PointerBoxRaised() > 0 &&
+        ptr.y < RISCOS_PointerBoxRaised() + (1 << yeig))
+        ptr.y = 0;
+
+    /* screen -> SDL pixels: the window may be scaled (wscale, and a render
+       size stretched over it; see RISCOS_GetPointerMap) */
+    RISCOS_ScreenToWindow(_this, window, &map, ptr.x, ptr.y, &x, &y);
+    if (x < 0) x = 0;
+    if (y < 0) y = 0;
+    if (x >= window->w) x = window->w - 1;
+    if (y >= window->h) y = window->h - 1;
+
+    if (inside != driverdata->pointer_in) {
+        driverdata->pointer_in = inside;
+        SDL_SetMouseFocus(inside ? window : NULL);
+        RISCOS_ApplyPointerVisibility(_this);
+    }
+    if (!inside) {
+        driverdata->buttons_inside = 0;
+        if (driverdata->last_mouse_buttons != 0) {
+            for (i = 0; i < SDL_arraysize(mouse_button_map); i++)
+                SDL_SendMouseButton(window, mouse->mouseID, SDL_RELEASED, mouse_button_map[i]);
+            driverdata->last_mouse_buttons = 0;
+        }
+        return;
+    }
+
+    if (!relative && (mouse->x != x || mouse->y != y)) {
+        SDL_SendMouseMotion(window, mouse->mouseID, 0, x, y);
+    }
+
+    if (driverdata->last_mouse_buttons != buttons) {
+        /* A click in the window claims the input focus. */
+        if ((buttons & ~driverdata->last_mouse_buttons) != 0 && !driverdata->has_caret) {
+            regs.r[0] = driverdata->wimp_window;
+            regs.r[1] = -1;
+            regs.r[2] = 0;
+            regs.r[3] = 0;
+            regs.r[4] = 1 << 25;
+            regs.r[5] = -1;
+            _kernel_swi(Wimp_SetCaretPosition, &regs, &regs);
+        }
+        for (i = 0; i < SDL_arraysize(mouse_button_map); i++) {
+            SDL_SendMouseButton(window, mouse->mouseID, (buttons & (1 << i)) ? SDL_PRESSED : SDL_RELEASED, mouse_button_map[i]);
+        }
+        driverdata->last_mouse_buttons = buttons;
+        driverdata->buttons_inside = buttons;
+    }
+}
+
+static void
+RISCOS_PollMouseFullscreen(_THIS)
+{
+    /* 2026: always report against our (full screen) window rather than
+       mouse->focus, so that once the pointer has touched a screen edge and
+       SDL has dropped the focus, it gets it back; convert OS units with the
+       real eigen factors instead of assuming 2 OS units per pixel. */
+    SDL_VideoData *driverdata = (SDL_VideoData *)_this->driverdata;
+    SDL_Mouse *mouse = SDL_GetMouse();
+    SDL_Window *window = _this->windows ? _this->windows : mouse->focus;
+    RISCOS_PointerMap map;
     _kernel_swi_regs regs;
     int i, x, y, buttons;
+    SDL_bool relative;
 
-    if (SDL_GetDisplayBounds(0, &rect) < 0) {
+    if (!RISCOS_GetPointerMap(_this, window, &map)) {
         return;
     }
 
     _kernel_swi(OS_Mouse, &regs, &regs);
-    x = (regs.r[0] >> 1);
-    y = rect.h - (regs.r[1] >> 1);
     buttons = regs.r[2];
+    relative = RISCOS_PollRelativeMotion(_this, window, regs.r[0], regs.r[1]);
+    /* screen -> SDL pixels (a GL window is stretched over the whole
+       screen: EGL renders at the window's size) */
+    RISCOS_ScreenToWindow(_this, window, &map, regs.r[0], regs.r[1], &x, &y);
+    if (x < 0) x = 0;
+    if (y < 0) y = 0;
+    if (x >= window->w) x = window->w - 1;
+    if (y >= window->h) y = window->h - 1;
+
+    if (mouse->focus != window) {
+        SDL_SetMouseFocus(window);
+    }
 
-    if (mouse->x != x || mouse->y != y) {
-        SDL_SendMouseMotion(mouse->focus, mouse->mouseID, 0, x, y);
+    if (!relative && (mouse->x != x || mouse->y != y)) {
+        SDL_SendMouseMotion(window, mouse->mouseID, 0, x, y);
     }
 
     if (driverdata->last_mouse_buttons != buttons) {
         for (i = 0; i < SDL_arraysize(mouse_button_map); i++) {
-            SDL_SendMouseButton(mouse->focus, mouse->mouseID, (buttons & (1 << i)) ? SDL_PRESSED : SDL_RELEASED, mouse_button_map[i]);
+            SDL_SendMouseButton(window, mouse->mouseID, (buttons & (1 << i)) ? SDL_PRESSED : SDL_RELEASED, mouse_button_map[i]);
         }
         driverdata->last_mouse_buttons = buttons;
     }
 }
 
-int RISCOS_InitEvents(_THIS)
+void
+RISCOS_PollMouse(_THIS)
 {
-    SDL_VideoData *driverdata = (SDL_VideoData *)_this->driverdata;
+    if (RISCOS_IsWindowed((SDL_VideoData *)_this->driverdata)) {
+        RISCOS_PollMouseWindowed(_this);
+    } else {
+        RISCOS_PollMouseFullscreen(_this);
+    }
+}
+
+int
+RISCOS_InitEvents(_THIS)
+{
+    SDL_VideoData *driverdata = (SDL_VideoData *) _this->driverdata;
     _kernel_swi_regs regs;
     int i, status;
 
-    for (i = 0; i < RISCOS_MAX_KEYS_PRESSED; i++) {
+    for (i = 0; i < RISCOS_MAX_KEYS_PRESSED; i++)
         driverdata->key_pressed[i] = 255;
-    }
+    driverdata->repeat_key = 255;
 
     status = (_kernel_osbyte(202, 0, 255) & 0xFF);
-    SDL_ToggleModState(KMOD_NUM, (status & (1 << 2)) ? SDL_FALSE : SDL_TRUE);
-    SDL_ToggleModState(KMOD_CAPS, (status & (1 << 4)) ? SDL_FALSE : SDL_TRUE);
-    SDL_ToggleModState(KMOD_SCROLL, (status & (1 << 1)) ? SDL_TRUE : SDL_FALSE);
+    SDL_ToggleModState(KMOD_NUM,    (status & (1 << 2)) == 0);
+    SDL_ToggleModState(KMOD_CAPS,   (status & (1 << 4)) == 0);
+    SDL_ToggleModState(KMOD_SCROLL, (status & (1 << 1)) != 0);
 
     _kernel_swi(OS_Mouse, &regs, &regs);
     driverdata->last_mouse_buttons = regs.r[2];
@@ -162,13 +795,859 @@ int RISCOS_InitEvents(_THIS)
     return 0;
 }
 
-void RISCOS_PumpEvents(_THIS)
+/* Icon bar menu: Info (leading to "About this program"), Help (if the
+   application has a !Help) and Quit, as in Edit and the other standard
+   applications. The Info window shows the program's name and, where the
+   program has set them with SDL_SetHint before making its window (a RISC
+   OS system variable of the same name isn't seen), the hints
+   SDL_RISCOS_APP_PURPOSE, SDL_RISCOS_APP_AUTHOR, SDL_RISCOS_APP_PORTED_BY
+   and SDL_RISCOS_APP_VERSION. The blocks stay static: the Wimp reads them
+   for as long as the menu is open. */
+enum { RISCOS_MENU_INFO, RISCOS_MENU_HELP, RISCOS_MENU_QUIT, RISCOS_MENU_OPTION };
+
+/* 2026: options with a tick, between Help and Quit, from the hint (or
+   system variable) SDL_RISCOS_MENU_OPTIONS: "Label=Variable;..." (at most
+   4). Each is ticked while its system variable is "on"; choosing it sets
+   the variable to "off" or "on", for the program to read. */
+#define RISCOS_MENU_OPTIONS_MAX 4
+static char riscos_option_label[RISCOS_MENU_OPTIONS_MAX][12];
+static char riscos_option_var[RISCOS_MENU_OPTIONS_MAX][48];
+static int riscos_options;
+
+static int riscos_iconbar_menu[7 + (3 + RISCOS_MENU_OPTIONS_MAX) * 6];
+static int riscos_menu_items[3 + RISCOS_MENU_OPTIONS_MAX];  /* item number -> RISCOS_MENU_* */
+static int riscos_menu_count;
+
+/* A system variable's value (OS_ReadVarVal, macros expanded): 0, or -1
+   if unset. Through SWIs rather than _kernel_getenv, _kernel_setenv and
+   _kernel_oscli: !MesaLibs' libSDL2 may only use the UnixLib functions it
+   used in 20.3.5-19j (build/build-shared.sh), and those three are new. */
+static int
+RISCOS_ReadVar(const char *name, char *buf, int size)
+{
+    _kernel_swi_regs regs;
+    regs.r[0] = (int)name;
+    regs.r[1] = (int)buf;
+    regs.r[2] = size - 1;
+    regs.r[3] = 0;
+    regs.r[4] = 3;                      /* expanded to a string */
+    if (_kernel_swi(OS_ReadVarVal, &regs, &regs) != NULL)
+        return -1;
+    buf[regs.r[2]] = 0;
+    return 0;
+}
+
+static void
+RISCOS_SetVar(const char *name, const char *value)
+{
+    _kernel_swi_regs regs;
+    regs.r[0] = (int)name;
+    regs.r[1] = (int)value;
+    regs.r[2] = (int)SDL_strlen(value);
+    regs.r[3] = 0;
+    regs.r[4] = 4;                      /* a literal string */
+    _kernel_swi(OS_SetVarVal, &regs, &regs);
+}
+
+/* A system variable's whole value, however long, in memory from SDL_malloc
+   (for the caller to SDL_free); NULL if unset. */
+static char *
+RISCOS_ReadVarAlloc(const char *name)
 {
+    int size;
+    for (size = 256; size <= 65536; size *= 2) {
+        _kernel_swi_regs regs;
+        _kernel_oserror *e;
+        char *buf = (char *)SDL_malloc(size);
+        if (!buf)
+            return NULL;
+        regs.r[0] = (int)name;
+        regs.r[1] = (int)buf;
+        regs.r[2] = size - 1;
+        regs.r[3] = 0;
+        regs.r[4] = 3;                  /* expanded to a string */
+        e = _kernel_swi(OS_ReadVarVal, &regs, &regs);
+        if (e == NULL) {
+            buf[regs.r[2]] = 0;
+            return buf;
+        }
+        SDL_free(buf);
+        if (e->errnum != 0x1E4)         /* anything but "Buffer overflow" */
+            return NULL;
+    }
+    return NULL;
+}
+
+static void
+RISCOS_ReadMenuOptions(void)
+{
+    char *list, *p, *next;
+    const char *hint = SDL_GetHint("SDL_RISCOS_MENU_OPTIONS");
+    riscos_options = 0;
+    list = hint ? SDL_strdup(hint) : RISCOS_ReadVarAlloc("SDL_RISCOS_MENU_OPTIONS");
+    if (!list)
+        return;
+    for (p = list; p && *p && riscos_options < RISCOS_MENU_OPTIONS_MAX; p = next) {
+        char *eq;
+        next = SDL_strchr(p, ';');
+        if (next)
+            *next++ = 0;
+        eq = SDL_strchr(p, '=');
+        if (!eq || eq == p || !eq[1])
+            continue;
+        *eq = 0;
+        SDL_strlcpy(riscos_option_label[riscos_options], p, sizeof(riscos_option_label[0]));
+        SDL_strlcpy(riscos_option_var[riscos_options], eq + 1, sizeof(riscos_option_var[0]));
+        riscos_options++;
+    }
+    SDL_free(list);
+}
+
+static SDL_bool
+RISCOS_OptionOn(int option)
+{
+    char value[8];
+    return !RISCOS_ReadVar(riscos_option_var[option], value, sizeof(value))
+        && SDL_strcasecmp(value, "on") == 0;
+}
+
+/* The ticks, from the variables (the program may have changed them). */
+static void
+RISCOS_MenuTicks(void)
+{
+    int n;
+    for (n = 0; n < riscos_menu_count; n++) {
+        int k = riscos_menu_items[n] - RISCOS_MENU_OPTION;
+        int *item = &riscos_iconbar_menu[7 + 6 * n];
+        if (k >= 0)
+            item[0] = (item[0] & ~1) | (RISCOS_OptionOn(k) ? 1 : 0);
+    }
+}
+static int riscos_info_window = -1;
+static int riscos_info_task;            /* the task it belongs to */
+static int riscos_info_link = -1;       /* its Website field's icon, or -1 */
+
+typedef struct RISCOS_InfoIcon
+{
+    int x0, y0, x1, y1;
+    unsigned int flags;
+    const char *buffer;
+    const char *validation;
+    int length;
+} RISCOS_InfoIcon;
+
+/* The program's !Help, or NULL. */
+static const char *
+RISCOS_HelpPath(void)
+{
+    static char path[300];
+    _kernel_swi_regs regs;
+    const char *dir = RISCOS_AppDir();
+    if (!dir || !*dir)
+        return NULL;
+    SDL_snprintf(path, sizeof(path), "%s.!Help", dir);
+    regs.r[0] = 17;                     /* OS_File 17: read catalogue information */
+    regs.r[1] = (int)path;
+    if (_kernel_swi(OS_File, &regs, &regs) != NULL || regs.r[0] == 0)
+        return NULL;
+    return path;
+}
+
+/* 2026: an Info field's value: the hint, but the website without its
+   "https://", so that it fits. */
+static const char *
+RISCOS_InfoValue(const char *hint)
+{
+    const char *v = SDL_GetHint(hint);
+    if (v && SDL_strcmp(hint, "SDL_RISCOS_APP_WEBSITE") == 0) {
+        if (SDL_strncmp(v, "https://", 8) == 0)
+            v += 8;
+        else if (SDL_strncmp(v, "http://", 7) == 0)
+            v += 7;
+    }
+    return v;
+}
+
+/* 2026: opens SDL_RISCOS_APP_WEBSITE in a web browser: through the URI
+   module if it's loaded (it isn't on every RISC OS 5); else by broadcasting
+   Message_URL to a running browser; if that comes back unclaimed (event 19),
+   RISCOS_WebsiteNotTaken starts one through the URLOpen_ alias a browser
+   sets when the Filer sees it. */
+#define RISCOS_MESSAGE_URL 0x4AF80
+
+static void
+RISCOS_OpenWebsite(int task)
+{
+    const char *url = SDL_GetHint("SDL_RISCOS_APP_WEBSITE");
+    _kernel_swi_regs regs;
+    RISCOS_Message message;
+
+    if (!url || !*url || SDL_strlen(url) >= sizeof(message.data))
+        return;
+    regs.r[0] = 0;
+    regs.r[1] = (int)url;
+    regs.r[2] = task;
+    if (_kernel_swi(0x4E381 /* URI_Dispatch */, &regs, &regs) == NULL)
+        return;
+    SDL_zero(message);
+    SDL_strlcpy((char *)message.data, url, sizeof(message.data));
+    message.size = (20 + (int)SDL_strlen(url) + 1 + 3) & ~3;
+    message.action = RISCOS_MESSAGE_URL;
+    regs.r[0] = 18;                     /* User_Message_Recorded */
+    regs.r[1] = (int)&message;
+    regs.r[2] = 0;                      /* to every task */
+    _kernel_swi(Wimp_SendMessage, &regs, &regs);
+}
+
+static void
+RISCOS_WebsiteNotTaken(void)
+{
+    const char *url = SDL_GetHint("SDL_RISCOS_APP_WEBSITE");
+    char alias[40], command[300];
+    struct { int number; char text[252]; } error;
+    _kernel_swi_regs regs;
+    size_t scheme;
+
+    if (!url)
+        return;
+    scheme = SDL_strchr(url, ':') ? (size_t)(SDL_strchr(url, ':') - url) : 0;
+    if (scheme > 0 && scheme < 16) {
+        SDL_snprintf(alias, sizeof(alias), "Alias$URLOpen_%.*s", (int)scheme, url);
+        if (RISCOS_ReadVar(alias, command, sizeof(command)) == 0) {
+            SDL_snprintf(command, sizeof(command), "URLOpen_%.*s %s", (int)scheme, url, url);
+            regs.r[0] = (int)command;
+            if (_kernel_swi(Wimp_StartTask, &regs, &regs) == NULL)
+                return;
+        }
+    }
+    error.number = 0;
+    SDL_snprintf(error.text, sizeof(error.text),
+                 "No web browser is running or known to the Filer. The website is %s", url);
+    regs.r[0] = (int)&error;
+    regs.r[1] = 1;                      /* OK */
+    regs.r[2] = (int)RISCOS_AppName();
+    _kernel_swi(Wimp_ReportError, &regs, &regs);
+}
+
+/* "About this program", laid out as Edit's progInfo template: labels on
+   the left, the values in sunken fields beside them. Made again when the
+   menu opens if a value has changed (a hint set after the first time). */
+#define RISCOS_INFO_VALUE 256
+#define RISCOS_INFO_MAX_W 1200    /* OS units, the widest a field gets */
+static int
+RISCOS_InfoWindow(int task)
+{
+    static const char *labels[6] = { "Name", "Purpose", "Author", "Ported by", "Version", "Website" };
+    static const char *hints[6] = { NULL, "SDL_RISCOS_APP_PURPOSE", "SDL_RISCOS_APP_AUTHOR",
+                                    "SDL_RISCOS_APP_PORTED_BY", "SDL_RISCOS_APP_VERSION",
+                                    "SDL_RISCOS_APP_WEBSITE" };
+    static char values[6][RISCOS_INFO_VALUE];
+    char now[6][RISCOS_INFO_VALUE];
+    static const char title[] = "About this program";
+    static const char field_valid[] = "R2";
+    static struct {
+        int visible[4];
+        int scroll[2];
+        int behind;
+        unsigned int flags;
+        unsigned char colours[8];
+        int extent[4];
+        unsigned int title_flags;
+        unsigned int button_type;
+        int sprite_area;
+        short min_w, min_h;
+        const char *title_buffer;
+        const char *title_validation;
+        int title_length;
+        int icon_count;
+        RISCOS_InfoIcon icons[12];
+    } block;
+    static const unsigned char colours[8] = { 7, 2, 7, 1, 12, 14, 12, 0 };
+    _kernel_swi_regs regs;
+    int i, rows = 0, h, w = 476, max_w;
+
+    SDL_memset(now, 0, sizeof(now));    /* compared whole with values */
+    for (i = 0; i < 6; i++) {
+        const char *v = i == 0 ? RISCOS_AppName() : RISCOS_InfoValue(hints[i]);
+        SDL_strlcpy(now[i], v ? v : "", sizeof(now[i]));
+    }
+    if (riscos_info_window != -1 && riscos_info_task == task) {
+        if (SDL_memcmp(now, values, sizeof(values)) == 0)
+            return riscos_info_window;
+        regs.r[1] = (int)&riscos_info_window;   /* a value changed: make it again */
+        _kernel_swi(Wimp_DeleteWindow, &regs, &regs);
+        riscos_info_window = -1;
+    }
+    SDL_memcpy(values, now, sizeof(values));
+
+    SDL_memset(&block, 0, sizeof(block));
+    /* the fields are as wide as the longest value, as held (16 OS units a
+       character in the desktop font, and a margin), but no wider than
+       RISCOS_INFO_MAX_W or the screen less the labels and a margin: a
+       longer value is cut off at the field's edge */
+    for (i = 0; i < 6; i++)
+        w = SDL_max(w, 16 * (int)SDL_strlen(values[i]) + 48);
+    max_w = SDL_min(RISCOS_INFO_MAX_W,
+                    ((RISCOS_ModeVar(11) + 1) << RISCOS_ModeVar(4)) - 192 - 128);
+    w = SDL_min(w, SDL_max(476, max_w));
+    riscos_info_link = -1;
+    for (i = 0; i < 6; i++) {
+        int top = -4 - 60 * rows;
+        if (!values[i][0])
+            continue;
+        block.icons[2 * rows].x0 = 184; block.icons[2 * rows].y0 = top - 52;
+        block.icons[2 * rows].x1 = 184 + w; block.icons[2 * rows].y1 = top;
+        block.icons[2 * rows].flags = 0x1700613D;  /* text, border, filled, indirected, centred */
+        if (16 * (int)SDL_strlen(values[i]) + 48 > w)
+            block.icons[2 * rows].flags &= ~0x8;   /* cut off: left aligned, so its start shows */
+        if (i == 5) {
+            /* 2026: the Website field is a link: dark blue, and a click
+               (button type 3) reports it */
+            block.icons[2 * rows].flags = (block.icons[2 * rows].flags & ~0xFF00F000) | 0x18003000;
+            riscos_info_link = 2 * rows;
+        }
+        block.icons[2 * rows].buffer = values[i];
+        block.icons[2 * rows].validation = field_valid;
+        block.icons[2 * rows].length = (int)SDL_strlen(values[i]) + 1;
+        block.icons[2 * rows + 1].x0 = 8; block.icons[2 * rows + 1].y0 = top - 48;
+        block.icons[2 * rows + 1].x1 = 184; block.icons[2 * rows + 1].y1 = top - 8;
+        block.icons[2 * rows + 1].flags = 0x17000311;  /* text, right aligned, indirected */
+        block.icons[2 * rows + 1].buffer = labels[i];
+        block.icons[2 * rows + 1].validation = (const char *)-1;
+        block.icons[2 * rows + 1].length = (int)SDL_strlen(labels[i]) + 1;
+        rows++;
+    }
+    h = 8 + 60 * rows;
+    block.visible[0] = 392; block.visible[1] = 628;
+    block.visible[2] = 392 + 192 + w; block.visible[3] = 628 + h;
+    block.behind = -1;
+    block.flags = 0x84000012;           /* moveable, auto-redraw, title bar, new format */
+    SDL_memcpy(block.colours, colours, sizeof(colours));
+    block.extent[1] = -h;
+    block.extent[2] = 192 + w;
+    block.title_flags = 0x0000013D;     /* text, border, centred, filled, indirected */
+    block.sprite_area = 1;
+    block.title_buffer = title;
+    block.title_validation = (const char *)-1;
+    block.title_length = sizeof(title);
+    block.icon_count = 2 * rows;
+    regs.r[1] = (int)&block;
+    if (_kernel_swi(Wimp_CreateWindow, &regs, &regs) != NULL)
+        return -1;
+    riscos_info_window = regs.r[0];
+    riscos_info_task = task;
+    return riscos_info_window;
+}
+
+static void
+RISCOS_IconbarMenu(_THIS, int x)
+{
+    SDL_VideoData *driverdata = (SDL_VideoData *)_this->driverdata;
+    static const char *const texts[3] = { "Info", "Help", "Quit" };
+    _kernel_swi_regs regs;
+    /* Title: the program's name (indirected, so it may be longer than 11
+       characters; flag bit 8 of the first item says so). */
+    static char title[64];
+    int i, n = 0, height;
+
+    SDL_strlcpy(title, RISCOS_AppName(), sizeof(title));
+    SDL_memset(riscos_iconbar_menu, 0, sizeof(riscos_iconbar_menu));
+    riscos_iconbar_menu[0] = (int)title;
+    riscos_iconbar_menu[1] = -1;
+    riscos_iconbar_menu[2] = (int)SDL_strlen(title) + 1;
+    riscos_iconbar_menu[3] = 0x00070207;    /* title fg 7, bg 2, work fg 7, bg 0 */
+    riscos_iconbar_menu[4] = SDL_max(160, 16 * (int)SDL_strlen(title) + 32);
+    riscos_iconbar_menu[5] = 44;            /* item height */
+    RISCOS_ReadMenuOptions();
+    for (i = 0; i < 3 + riscos_options; i++) {
+        /* in order: Info, Help, the options, Quit */
+        int what = i <= RISCOS_MENU_HELP ? i
+                 : i < 2 + riscos_options ? RISCOS_MENU_OPTION + i - 2
+                 : RISCOS_MENU_QUIT;
+        int *item = &riscos_iconbar_menu[7 + 6 * n];
+        if (what == RISCOS_MENU_HELP && !RISCOS_HelpPath())
+            continue;
+        item[0] = 0;
+        item[1] = what == RISCOS_MENU_INFO ? RISCOS_InfoWindow(driverdata->wimp_task) : -1;
+        item[2] = 0x07000021;               /* text, filled, black on white */
+        SDL_strlcpy((char *)&item[3], what >= RISCOS_MENU_OPTION
+                    ? riscos_option_label[what - RISCOS_MENU_OPTION] : texts[what], 12);
+        if (what >= RISCOS_MENU_OPTION && n > 0 && riscos_menu_items[n - 1] < RISCOS_MENU_OPTION)
+            riscos_iconbar_menu[7 + 6 * (n - 1)] |= 2;  /* a dotted line above the options */
+        if (what == RISCOS_MENU_QUIT && n > 0 && riscos_menu_items[n - 1] >= RISCOS_MENU_OPTION)
+            riscos_iconbar_menu[7 + 6 * (n - 1)] |= 2;  /* and below them */
+        /* wide enough for the longest item (16 OS units a character, and a margin) */
+        riscos_iconbar_menu[4] = SDL_max(riscos_iconbar_menu[4],
+                                         16 * (int)SDL_strlen((char *)&item[3]) + 32);
+        riscos_menu_items[n++] = what;
+    }
+    riscos_menu_count = n;
+    RISCOS_MenuTicks();
+    riscos_iconbar_menu[7] |= 0x100;                    /* title indirected */
+    riscos_iconbar_menu[7 + 6 * (n - 1)] |= 0x80;       /* last item */
+    /* its height: 44 OS units an item, and 24 for each dotted line */
+    height = 44 * n;
+    for (i = 0; i < n; i++)
+        if (riscos_iconbar_menu[7 + 6 * i] & 2)
+            height += 24;
+    regs.r[1] = (int)riscos_iconbar_menu;
+    regs.r[2] = x - 64;
+    regs.r[3] = 96 + height;                /* just above the icon bar */
+    _kernel_swi(Wimp_CreateMenu, &regs, &regs);
+}
+
+/* A choice from the icon bar menu. Adjust keeps the menu open. */
+static void
+RISCOS_IconbarMenuSelection(_THIS, const int *selection)
+{
+    _kernel_swi_regs regs;
+    int mouse[5];
+
+    if (selection[0] < 0 || selection[0] >= riscos_menu_count)
+        return;
+    if (riscos_menu_items[selection[0]] >= RISCOS_MENU_OPTION) {
+        int k = riscos_menu_items[selection[0]] - RISCOS_MENU_OPTION;
+        RISCOS_SetVar(riscos_option_var[k], RISCOS_OptionOn(k) ? "off" : "on");
+        RISCOS_MenuTicks();
+    }
+    switch (riscos_menu_items[selection[0]]) {
+    case RISCOS_MENU_HELP: {
+        const char *help = RISCOS_HelpPath();
+        if (help) {
+            char command[320];
+            SDL_snprintf(command, sizeof(command), "Filer_Run %s", help);
+            regs.r[0] = (int)command;
+            _kernel_swi(OS_CLI, &regs, &regs);
+        }
+        break;
+    }
+    case RISCOS_MENU_QUIT:
+        RISCOS_ForgetShutdown();
+        SDL_SendQuit();
+        return;
+    default:
+        break;
+    }
+    regs.r[1] = (int)mouse;
+    if (_kernel_swi(Wimp_GetPointerInfo, &regs, &regs) == NULL && (mouse[2] & 1)) {
+        regs.r[1] = (int)riscos_iconbar_menu;
+        _kernel_swi(Wimp_CreateMenu, &regs, &regs);
+    }
+}
+
+/* 2026: bring the program's desktop window to the front. */
+static void
+RISCOS_WimpToFront(SDL_VideoData *driverdata)
+{
+    RISCOS_WindowState state;
+    _kernel_swi_regs regs;
+    state.open.window = driverdata->wimp_window;
+    regs.r[1] = (int)&state;
+    if (_kernel_swi(Wimp_GetWindowState, &regs, &regs) == NULL && state.open.behind != -1) {
+        state.open.behind = -1;
+        regs.r[1] = (int)&state;
+        _kernel_swi(Wimp_OpenWindow, &regs, &regs);
+    }
+}
+
+/* 2026: handle one Wimp event. Returns 0 for a null event, 1 otherwise. */
+static int
+RISCOS_WimpHandleEvent(_THIS, int reason, RISCOS_PollBlock *event)
+{
+    SDL_VideoData *driverdata = (SDL_VideoData *)_this->driverdata;
+    _kernel_swi_regs regs;
+
+    switch (reason) {
+    case 0:  /* Null */
+        if (driverdata->keep_on_screen) {
+            driverdata->keep_on_screen = SDL_FALSE;
+            RISCOS_WimpKeepOnScreen(_this);
+        }
+        return 0;
+    case 13: /* Pollword_NonZero: SDL_SendWakeupEvent from another thread */
+        if (driverdata->wakeup_pollword)
+            *driverdata->wakeup_pollword = 0;
+        break;
+    case 1:  /* Redraw_Window_Request */
+        if (event->window == driverdata->wimp_window && driverdata->wimp_sdl_window) {
+            /* the Wimp turns the pointer back on when it redraws the screen
+               (after F12's command line, say) while it may still be over the
+               window: hide it again if it should be hidden */
+            RISCOS_ApplyPointerVisibility(_this);
+#if SDL_VIDEO_OPENGL_OSMESA
+            /* a GL window: EGL's redraw (its frame, or its overlay) */
+            if (RISCOS_GL_Redraw(_this, driverdata->wimp_sdl_window, &event->redraw))
+                break;
+#endif
+            regs.r[1] = (int)&event->redraw;
+            if (_kernel_swi(Wimp_RedrawWindow, &regs, &regs) == NULL)
+                RISCOS_WimpPlotWindow(_this, driverdata->wimp_sdl_window, &event->redraw, regs.r[0]);
+        }
+        break;
+    case 2:  /* Open_Window_Request */
+        regs.r[1] = (int)&event->open;
+        _kernel_swi(Wimp_OpenWindow, &regs, &regs);
+        break;
+    case 6:  /* Mouse_Click: the window's buttons are polled, but a short click
+                can come and go between two polls, so remember it */
+        if (event->click.window == driverdata->wimp_window && RISCOS_IsWindowed(driverdata)) {
+            driverdata->pending_clicks |= event->click.buttons & 7;
+            driverdata->pending_click_x = event->click.x;
+            driverdata->pending_click_y = event->click.y;
+            /* A full window has no title bar to click: a click on it
+               brings it back to the front, as in RDPClient */
+            if (driverdata->full_window)
+                RISCOS_WimpToFront(driverdata);
+        } else if (event->click.window == riscos_info_window && riscos_info_link != -1 &&
+                   event->click.icon == riscos_info_link && (event->click.buttons & 5)) {
+            /* 2026: the Info window's Website link; then close the menu */
+            RISCOS_OpenWebsite(driverdata->wimp_task);
+            regs.r[1] = -1;
+            _kernel_swi(Wimp_CreateMenu, &regs, &regs);
+        } else if (event->click.window == -2 && event->click.icon == driverdata->iconbar_icon) {
+            if (event->click.buttons & 2) {
+                RISCOS_IconbarMenu(_this, event->click.x);
+            } else if (RISCOS_IsWindowed(driverdata)) {
+                RISCOS_WimpToFront(driverdata);  /* Select/Adjust: the game to the front */
+            }
+        }
+        break;
+    case 9:  /* Menu_Selection: the icon bar menu (the only one) */
+        RISCOS_IconbarMenuSelection(_this, event->menu);
+        break;
+    case 3:  /* Close_Window_Request: SDL sends SDL_QUIT when the last
+                window is closed (unless SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE
+                is 0); a program can also handle the close itself */
+        if (event->window == driverdata->wimp_window && driverdata->wimp_sdl_window) {
+            RISCOS_ForgetShutdown();
+            SDL_SendWindowEvent(driverdata->wimp_sdl_window, SDL_WINDOWEVENT_CLOSE, 0, 0);
+        }
+        break;
+    case 8:  /* Key_Pressed: key up/down are scanned directly; typed characters become text */
+        if (event->key.caret.window == driverdata->wimp_window)
+            RISCOS_SendTextChar(event->key.code);
+        if (event->key.code >= 0x180 && event->key.code <= 0x1FF && event->key.code != 0x18B) {
+            /* function keys etc. that we might not want: hand F12 and friends to the Wimp */
+            if (event->key.code == 0x1CC || event->key.code == 0x1DC || event->key.code == 0x1EC || event->key.code == 0x1FC) {
+                regs.r[0] = event->key.code;
+                _kernel_swi(Wimp_ProcessKey, &regs, &regs);
+            }
+        }
+        break;
+    case 11: /* Lose_Caret: another window has the input focus */
+        if (event->caret.window == driverdata->wimp_window)
+            RISCOS_SetCaretFocus(_this, SDL_FALSE);
+        break;
+    case 12: /* Gain_Caret: we have it (FOCUS_GAINED for the program) */
+        if (event->caret.window == driverdata->wimp_window)
+            RISCOS_SetCaretFocus(_this, SDL_TRUE);
+        break;
+    case 17: /* User_Message */
+    case 18: /* User_Message_Recorded */
+        RISCOS_WimpMessage(_this, &event->message);
+        break;
+    case 19: /* User_Message_Acknowledge: a message of ours came back unclaimed */
+        if (event->message.action == RISCOS_MESSAGE_URL)
+            RISCOS_WebsiteNotTaken();
+        break;
+    default:
+        break;
+    }
+    return 1;
+}
+
+/* 2026 (20.3.5-38): with threads on the other cores (Multicore's MWC), their
+   SWIs are carried out on core 0 in this task's turn only. While the program
+   waits in the Wimp, MWC sets our poll word as soon as one comes, so the
+   Wimp gives us that turn at once rather than when the wait is up. Asked for
+   the first time it's wanted; off before the word is freed. */
+void
+RISCOS_ForwardWord(_THIS, SDL_bool on)
+{
+#if !SDL_THREADS_DISABLED
+    SDL_VideoData *driverdata = (SDL_VideoData *)_this->driverdata;
+    _kernel_swi_regs regs;
+    int swi;
+
+    if (driverdata->mwc_forward == on || driverdata->wakeup_pollword == NULL ||
+        (on && SDL_RISCOS_CoresForThreads() == 0))
+        return;
+    regs.r[1] = (int)"MWC_SetForwardWord";
+    if (_kernel_swi(OS_SWINumberFromString, &regs, &regs) != NULL)
+        return;                             /* no MWC, or one too old */
+    swi = regs.r[0];
+    regs.r[0] = on ? (int)driverdata->wakeup_pollword : 0;
+    if (_kernel_swi(swi | (1 << 17), &regs, &regs) == NULL)
+        driverdata->mwc_forward = on;
+#endif
+}
+
+/* 2026: Wimp event handling for windowed mode.
+   wait == SDL_FALSE: handle what is pending and return at the first null
+   event (the normal once-per-PumpEvents poll).
+   wait == SDL_TRUE: yield to other tasks with Wimp_PollIdle until the
+   monotonic time until_cs, handling any of our events that arrive in the
+   meantime (redraws, clicks, keys, messages). This is how the program waits
+   cooperatively: see RISCOS_WimpDelay. */
+static void
+RISCOS_PollWimpUntil(_THIS, SDL_bool wait, unsigned int until_cs)
+{
+    SDL_VideoData *driverdata = (SDL_VideoData *)_this->driverdata;
+    RISCOS_PollBlock event;
+    int n;
+    _kernel_swi_regs regs;
+
+    if (wait)
+        RISCOS_ForwardWord(_this, SDL_TRUE);
+    for (n = 0; wait || n < 32; n++) {
+        regs.r[0] = (1 << 4) | (1 << 5);  /* pointer leaving/entering are polled directly */
+        regs.r[1] = (int)&event;
+        regs.r[2] = (int)until_cs;
+        regs.r[3] = 0;
+        if (wait && driverdata->mwc_forward) {
+            regs.r[0] |= 1 << 22;         /* scan the poll word: the other cores' SWIs */
+            regs.r[3] = (int)driverdata->wakeup_pollword;
+        }
+        if (_kernel_swi(wait ? Wimp_PollIdle : Wimp_Poll, &regs, &regs) != NULL)
+            return;
+        if (RISCOS_WimpHandleEvent(_this, regs.r[0], &event) == 0)
+            return;                         /* null event: done (or time is up) */
+        if (wait && !RISCOS_IsWindowed(driverdata))
+            wait = SDL_FALSE;               /* went full screen while waiting */
+    }
+}
+
+/* 2026: the scroll wheel. RISC OS 5 doesn't deliver it to us as Wimp
+   Scroll_Request events, so read it directly: OS_Pointer 2 returns the
+   accumulated position of the "alternate positioning device" (the wheel),
+   R0 = X, R1 = Y, +ve Y = wheel pushed away (scroll up). This works both
+   in a window and in full screen. */
+static void
+RISCOS_PollWheel(_THIS)
+{
+    SDL_VideoData *driverdata = (SDL_VideoData *) _this->driverdata;
+    _kernel_swi_regs regs;
+    SDL_Window *window;
+    int dx, dy;
+
+    regs.r[0] = 2;
+    if (_kernel_swi(OS_Pointer, &regs, &regs) != NULL)
+        return;                         /* no wheel support in this OS */
+
+    if (!driverdata->wheel_valid) {     /* first read: just take a baseline */
+        driverdata->wheel_x = regs.r[0];
+        driverdata->wheel_y = regs.r[1];
+        driverdata->wheel_valid = SDL_TRUE;
+        return;
+    }
+    dx = regs.r[0] - driverdata->wheel_x;
+    dy = regs.r[1] - driverdata->wheel_y;
+    driverdata->wheel_x = regs.r[0];
+    driverdata->wheel_y = regs.r[1];
+    if (dx == 0 && dy == 0)
+        return;
+    /* Ignore a counter wrap or anything implausible. */
+    if (dx > 64 || dx < -64 || dy > 64 || dy < -64)
+        return;
+
+    /* Only while the pointer is over our window (always, in full screen). */
+    if (RISCOS_IsWindowed(driverdata) && !driverdata->pointer_in)
+        return;
+    window = SDL_GetMouseFocus();
+    if (window == NULL)
+        return;
+    SDL_SendMouseWheel(window, 0, (float)dx, (float)dy, SDL_MOUSEWHEEL_NORMAL);
+}
+
+static void
+RISCOS_PollWimp(_THIS)
+{
+    RISCOS_PollWimpUntil(_this, SDL_FALSE, 0);
+}
+
+static unsigned int
+RISCOS_MonotonicCs(void)
+{
+    _kernel_swi_regs regs;
+    _kernel_swi(OS_ReadMonotonicTime, &regs, &regs);
+    return (unsigned int)regs.r[0];
+}
+
+/* 2026: wait cooperatively. While we're a Wimp task with a desktop window,
+   waiting must not stop the desktop, so yield to the other tasks with
+   Wimp_PollIdle (still handling our own events) for the delay rounded to
+   the nearest centisecond, the resolution of RISC OS's cooperative timing.
+   Only delays under 5 ms are busy-waited, after one Wimp_Poll, so the desktop
+   is never held for more than 4 ms. Only the main thread may talk to the
+   Wimp. Returns SDL_FALSE (caller waits the ordinary way) when running full
+   screen (single tasking by design) or not in the desktop. */
+/* 2026 (20.3.5-27): whether the program's other threads need the time
+   we wait. While we wait in Wimp_PollIdle the task is paged out, and none
+   of its UnixLib threads runs: a sound mixer (SDL's audio thread, OpenAL's,
+   a game's own) falls behind and then catches up on the main thread's
+   time, so the next frame is later still and waits longer (David Sharp:
+   dhewm3 in a window with vsync and sound on fell to ~10 fps in busy rooms,
+   and vsyncsnd lost 16%). So while SDL's audio is open, or with
+   SDL_RISCOS_WAIT_THREADS "1" ("0": never), the wait is spent in short
+   sleeps, which let our threads run, with a Wimp_Poll before each so the
+   other tasks still get a turn every 2 ms or so.
+   Measured on a Pi 4 with vsyncsnd (vsync and sound on): 20.3.5-26 35.3
+   fps; with EGL's user-mode vsync wait and no double pacing (below and in
+   SDL_riscosopengl.c) 39.5 fps, against 40-41 with no sound; these sleeps
+   on top gave 37.6-38.8. So they're off unless SDL_RISCOS_WAIT_THREADS is
+   "1", for a program whose threads still starve. */
+static SDL_bool
+RISCOS_WaitForThreads(void)
+{
+    const char *hint = SDL_GetHint("SDL_RISCOS_WAIT_THREADS");
+    return hint && *hint && *hint != '0' ? SDL_TRUE : SDL_FALSE;
+}
+
+SDL_bool
+RISCOS_WimpDelay(_THIS, Uint32 ms)
+{
+    SDL_VideoData *driverdata = (SDL_VideoData *)_this->driverdata;
+    Uint32 cs = (ms + 5) / 10;
+
+    if (driverdata->wimp_task == 0 || !RISCOS_IsWindowed(driverdata) ||
+        SDL_ThreadID() != driverdata->main_thread)
+        return SDL_FALSE;
+
+    if (ms > 0 && RISCOS_WaitForThreads()) {
+        Uint32 until = SDL_GetTicks() + ms, now;
+        while (!SDL_TICKS_PASSED(now = SDL_GetTicks(), until)) {
+            struct timespec ts;
+            Uint32 left = until - now;
+            RISCOS_PollWimp(_this);           /* the other tasks' turn (and our events) */
+            if (!RISCOS_IsWindowed(driverdata))
+                break;                        /* went full screen meanwhile */
+            ts.tv_sec = 0;
+            ts.tv_nsec = (long)(left < 2 ? left : 2) * 1000000;
+            nanosleep(&ts, NULL);             /* our threads' turn */
+        }
+        return SDL_TRUE;
+    }
+
+    if (cs > 0) {
+        RISCOS_PollWimpUntil(_this, SDL_TRUE, RISCOS_MonotonicCs() + cs);
+    } else {
+        struct timespec ts;
+        RISCOS_PollWimp(_this);               /* give the desktop a turn */
+        ts.tv_sec = 0;
+        ts.tv_nsec = (long)ms * 1000000;
+        if (ms > 0)
+            nanosleep(&ts, NULL);
+    }
+    return SDL_TRUE;
+}
+
+/* 2026: SDL_WaitEvent / SDL_WaitEventTimeout. Block in the Wimp until
+   something happens, using no CPU while idle:
+   - any Wimp event for us wakes us (and is handled here);
+   - SDL_SendWakeupEvent (another thread) sets the RMA pollword;
+   - the pointer entering our window wakes us. While it is over the window
+     we also wake every 2 cs, because the Wimp has no pointer-motion events
+     and SDL needs to sample the mouse to report motion;
+   - while we have the input focus, every 2 or 5 cs, for key releases.
+   Returns 1 if woken (SDL then pumps and checks its queue), 0 on timeout, or
+   -1 (SDL falls back to polling) when full screen or not the main thread. */
+int
+RISCOS_WaitEventTimeout(_THIS, int timeout)
+{
+    SDL_VideoData *driverdata = (SDL_VideoData *)_this->driverdata;
+    unsigned int now, until = 0, deadline = 0;
+    RISCOS_PollBlock event;
+    _kernel_swi_regs regs;
+
+    if (driverdata->wimp_task == 0 || !RISCOS_IsWindowed(driverdata) ||
+        driverdata->wakeup_pollword == NULL || SDL_ThreadID() != driverdata->main_thread)
+        return -1;
+
+    RISCOS_ForwardWord(_this, SDL_TRUE);
+    now = RISCOS_MonotonicCs();
+    regs.r[0] = (1 << 4) | (1 << 22);     /* no Pointer_Leaving; scan the pollword */
+    if (timeout >= 0)
+        deadline = now + ((unsigned int)timeout + 9) / 10;
+#if SDL_VIDEO_OPENGL_OSMESA
+    {
+        /* a GL frame held for a vsync, or an overlay to keep right while
+           nothing is swapped: wake up for RISCOS_GL_Idle (in PumpEvents) */
+        int gl_cs = RISCOS_GL_Idle(_this, SDL_FALSE);
+        if (gl_cs > 0 && (!driverdata->pointer_in || gl_cs < 2)) {
+            until = now + (unsigned int)gl_cs;
+            if (timeout >= 0 && (int)(deadline - until) < 0)
+                until = deadline;
+            goto poll;
+        }
+    }
+#endif
+    if (driverdata->pointer_in || driverdata->has_caret) {
+        /* 2026 (20.3.5-33): with the input focus too, as the Wimp says
+           nothing of a key let go, or of Shift, Ctrl or Alt alone: those
+           waited for the next event with the pointer outside the window.
+           Every 2 cs while a key is down, else 5. */
+        int i, cs = driverdata->pointer_in ? 2 : 5;
+        for (i = 0; i < RISCOS_MAX_KEYS_PRESSED; i++)
+            if (driverdata->key_pressed[i] != 255)
+                cs = 2;
+        until = now + cs;
+        if (timeout >= 0 && (int)(deadline - until) < 0)
+            until = deadline;
+    } else if (timeout >= 0) {
+        until = deadline;
+    } else {
+        regs.r[0] |= 1;                   /* no null events: sleep until an event */
+    }
+#if SDL_VIDEO_OPENGL_OSMESA
+poll:
+#endif
+    regs.r[1] = (int)&event;
+    regs.r[2] = (int)until;
+    regs.r[3] = (int)driverdata->wakeup_pollword;
+    if (_kernel_swi(Wimp_PollIdle, &regs, &regs) != NULL)
+        return -1;
+
+    if (RISCOS_WimpHandleEvent(_this, regs.r[0], &event) == 0) {
+        /* Null event: our timeout, or a 2 cs wake to sample the mouse. */
+        if (timeout >= 0 && (int)(RISCOS_MonotonicCs() - deadline) >= 0)
+            return 0;
+    }
+    return 1;
+}
+
+void
+RISCOS_SendWakeupEvent(_THIS, SDL_Window *window)
+{
+    SDL_VideoData *driverdata = (SDL_VideoData *)_this->driverdata;
+    (void)window;
+    if (driverdata->wakeup_pollword)
+        *driverdata->wakeup_pollword = 1;
+}
+
+void
+RISCOS_PumpEvents(_THIS)
+{
+    /* Message_Quit: the program has taken SDL_APP_TERMINATING and SDL_QUIT
+       and carried on instead of quitting, but the task must go. */
+    if (riscos_quit.quit_received &&
+        !SDL_HasEvent(SDL_QUIT) && !SDL_HasEvent(SDL_APP_TERMINATING)) {
+        SDL_Quit();
+        exit(0);
+    }
+    /* Only multitask while we have a desktop window; full screen owns the machine. */
+    if (RISCOS_IsWindowed((SDL_VideoData *)_this->driverdata)) {
+        RISCOS_PollWimp(_this);
+#if SDL_VIDEO_OPENGL_OSMESA
+        RISCOS_GL_Idle(_this, SDL_TRUE);
+#endif
+    }
     RISCOS_PollMouse(_this);
+    RISCOS_PollWheel(_this);
     RISCOS_PollKeyboard(_this);
 }
 
-void RISCOS_QuitEvents(_THIS)
+void
+RISCOS_QuitEvents(_THIS)
 {
     /* Re-enable escape. */
     _kernel_osbyte(229, 0, 0);
