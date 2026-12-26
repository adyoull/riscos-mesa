diff --git src/video/riscos/SDL_riscosvideo.c src/video/riscos/SDL_riscosvideo.c
--- src/video/riscos/SDL_riscosvideo.c
+++ src/video/riscos/SDL_riscosvideo.c
@@ -1,6 +1,6 @@
 /*
   Simple DirectMedia Layer
-  Copyright (C) 1997-2025 Sam Lantinga <slouken@libsdl.org>
+  Copyright (C) 1997-2022 Sam Lantinga <slouken@libsdl.org>
 
   This software is provided 'as-is', without any express or implied
   warranty.  In no event will the authors be held liable for any damages
@@ -20,7 +20,7 @@
 */
 #include "../../SDL_internal.h"
 
-#ifdef SDL_VIDEO_DRIVER_RISCOS
+#if SDL_VIDEO_DRIVER_RISCOS
 
 #include "SDL_video.h"
 #include "SDL_mouse.h"
@@ -34,37 +34,53 @@
 #include "SDL_riscosmouse.h"
 #include "SDL_riscosmodes.h"
 #include "SDL_riscoswindow.h"
+#include "SDL_riscosopengl.h"
 #include "SDL_riscosmessagebox.h"
 
+#include <kernel.h>
+#include <swis.h>
+
 #define RISCOSVID_DRIVER_NAME "riscos"
 
+/* 2026: cooperative SDL_Delay (see SDL_systimer.c and RISCOS_WimpDelay) */
+extern int (*SDL_RISCOS_DelayHook)(Uint32 ms);
+
+static int
+RISCOS_DelayHook(Uint32 ms)
+{
+    SDL_VideoDevice *device = SDL_GetVideoDevice();
+    return (device && RISCOS_WimpDelay(device, ms)) ? 1 : 0;
+}
+
 /* Initialization/Query functions */
 static int RISCOS_VideoInit(_THIS);
 static void RISCOS_VideoQuit(_THIS);
 
 /* RISC OS driver bootstrap functions */
 
-static void RISCOS_DeleteDevice(SDL_VideoDevice *device)
+static void
+RISCOS_DeleteDevice(SDL_VideoDevice * device)
 {
     SDL_free(device->driverdata);
     SDL_free(device);
 }
 
-static SDL_VideoDevice *RISCOS_CreateDevice(void)
+static SDL_VideoDevice *
+RISCOS_CreateDevice(void)
 {
     SDL_VideoDevice *device;
     SDL_VideoData *phdata;
 
     /* Initialize all variables that we clean on shutdown */
-    device = (SDL_VideoDevice *)SDL_calloc(1, sizeof(SDL_VideoDevice));
+    device = (SDL_VideoDevice *) SDL_calloc(1, sizeof(SDL_VideoDevice));
     if (!device) {
         SDL_OutOfMemory();
-        return 0;
+        return (0);
     }
 
     /* Initialize internal data */
-    phdata = (SDL_VideoData *)SDL_calloc(1, sizeof(SDL_VideoData));
-    if (!phdata) {
+    phdata = (SDL_VideoData *) SDL_calloc(1, sizeof(SDL_VideoData));
+    if (phdata == NULL) {
         SDL_OutOfMemory();
         SDL_free(device);
         return NULL;
@@ -76,33 +92,53 @@ static SDL_VideoDevice *RISCOS_CreateDevice(void)
     device->VideoInit = RISCOS_VideoInit;
     device->VideoQuit = RISCOS_VideoQuit;
     device->PumpEvents = RISCOS_PumpEvents;
+    device->WaitEventTimeout = RISCOS_WaitEventTimeout;   /* 2026: idle at 0% CPU */
+    device->SendWakeupEvent = RISCOS_SendWakeupEvent;
 
     device->GetDisplayModes = RISCOS_GetDisplayModes;
     device->SetDisplayMode = RISCOS_SetDisplayMode;
 
     device->CreateSDLWindow = RISCOS_CreateWindow;
     device->DestroyWindow = RISCOS_DestroyWindow;
+    device->SetWindowSize = RISCOS_SetWindowSize;
+    device->SetWindowFullscreen = RISCOS_SetWindowFullscreen;
+    device->SetWindowTitle = RISCOS_SetWindowTitle;
+    device->ShowWindow = RISCOS_ShowWindow;
+    device->HideWindow = RISCOS_HideWindow;
     device->GetWindowWMInfo = RISCOS_GetWindowWMInfo;
 
     device->CreateWindowFramebuffer = RISCOS_CreateWindowFramebuffer;
     device->UpdateWindowFramebuffer = RISCOS_UpdateWindowFramebuffer;
     device->DestroyWindowFramebuffer = RISCOS_DestroyWindowFramebuffer;
 
-    device->free = RISCOS_DeleteDevice;
+#if SDL_VIDEO_OPENGL_OSMESA
+    /* 2026: software OpenGL via Mesa OSMesa */
+    device->GL_LoadLibrary = RISCOS_GL_LoadLibrary;
+    device->GL_GetProcAddress = RISCOS_GL_GetProcAddress;
+    device->GL_UnloadLibrary = RISCOS_GL_UnloadLibrary;
+    device->GL_CreateContext = RISCOS_GL_CreateContext;
+    device->GL_MakeCurrent = RISCOS_GL_MakeCurrent;
+    device->GL_SetSwapInterval = RISCOS_GL_SetSwapInterval;
+    device->GL_GetSwapInterval = RISCOS_GL_GetSwapInterval;
+    device->GL_SwapWindow = RISCOS_GL_SwapWindow;
+    device->GL_DeleteContext = RISCOS_GL_DeleteContext;
+#endif
 
-    /* TODO: Support windowed mode */
-    device->quirk_flags = VIDEO_DEVICE_QUIRK_FULLSCREEN_ONLY;
+    device->free = RISCOS_DeleteDevice;
 
     return device;
 }
 
+/* (no VIDEO_DEVICE_QUIRK_FULLSCREEN_ONLY, which SDL 2.32's own driver
+   sets: this one has desktop windows) */
 VideoBootStrap RISCOS_bootstrap = {
     RISCOSVID_DRIVER_NAME, "SDL RISC OS video driver",
     RISCOS_CreateDevice,
     RISCOS_ShowMessageBox
 };
 
-static int RISCOS_VideoInit(_THIS)
+static int
+RISCOS_VideoInit(_THIS)
 {
     if (RISCOS_InitEvents(_this) < 0) {
         return -1;
@@ -115,14 +151,53 @@ static int RISCOS_VideoInit(_THIS)
     if (RISCOS_InitModes(_this) < 0) {
         return -1;
     }
+    RISCOS_UpdateEigs(_this);
+
+    ((SDL_VideoData *) _this->driverdata)->main_thread = SDL_ThreadID();
+
+    /* The Wimp reads the pollword while other tasks are paged in, so it
+       must live in the RMA, not in application space. */
+    {
+        _kernel_swi_regs regs;
+        regs.r[0] = 6;                    /* OS_Module 6: claim RMA */
+        regs.r[3] = 4;
+        if (_kernel_swi(OS_Module, &regs, &regs) == NULL) {
+            volatile int *pw = (volatile int *) regs.r[2];
+            *pw = 0;
+            ((SDL_VideoData *) _this->driverdata)->wakeup_pollword = pw;
+        }
+    }
+    SDL_RISCOS_DelayHook = RISCOS_DelayHook;
+
+    /* Fix 13: if the desktop is running (Wimp_ReadSysInfo 0 = number of
+       active tasks), become a Wimp task now and stay one until we quit,
+       whether we run in a window or full screen. */
+    {
+        _kernel_swi_regs regs;
+        regs.r[0] = 0;
+        if (_kernel_swi(Wimp_ReadSysInfo, &regs, &regs) == NULL && regs.r[0] != 0) {
+            RISCOS_WimpStart(_this);
+        }
+    }
 
     /* We're done! */
     return 0;
 }
 
-static void RISCOS_VideoQuit(_THIS)
+static void
+RISCOS_VideoQuit(_THIS)
 {
+    SDL_RISCOS_DelayHook = NULL;
     RISCOS_QuitEvents(_this);
+    RISCOS_WimpQuit(_this);
+    if (((SDL_VideoData *) _this->driverdata)->wakeup_pollword) {
+        _kernel_swi_regs regs;
+        RISCOS_ForwardWord(_this, SDL_FALSE);
+        regs.r[0] = 7;                    /* OS_Module 7: free RMA */
+        regs.r[2] = (int) ((SDL_VideoData *) _this->driverdata)->wakeup_pollword;
+        _kernel_swi(OS_Module, &regs, &regs);
+        ((SDL_VideoData *) _this->driverdata)->wakeup_pollword = NULL;
+    }
 }
 
 #endif /* SDL_VIDEO_DRIVER_RISCOS */
