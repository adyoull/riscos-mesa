diff --git src/thread/pthread/SDL_systhread.c src/thread/pthread/SDL_systhread.c
--- src/thread/pthread/SDL_systhread.c
+++ src/thread/pthread/SDL_systhread.c
@@ -84,6 +84,25 @@ static int (*ppthread_setname_np)(const char *) = NULL;
 static SDL_bool checked_setname = SDL_FALSE;
 static int (*ppthread_setname_np)(pthread_t, const char *) = NULL;
 #endif
+#ifdef __riscos__
+/* 2026 (20.3.5-38): in UnixLib 5.0.3.13 or later, and only if the program
+   is linked with it (the shared SDL gets it from the program) */
+extern int pthread_attr_setmwc_np(pthread_attr_t *attr, int on) __attribute__((weak));
+
+int SDL_RISCOS_CoresForThreads(void)
+{
+    const char *cores;
+    int n;
+
+    if (!SDL_GetHintBoolean("SDL_RISCOS_THREADS_ON_CORES", SDL_FALSE) || !pthread_attr_setmwc_np) {
+        return 0;
+    }
+    cores = SDL_getenv("MWC$Cores");    /* set while MWC is loaded: its worker cores + 1 */
+    n = cores ? SDL_atoi(cores) : 0;
+    return n > 1 ? n : 0;
+}
+#endif
+
 int SDL_SYS_CreateThread(SDL_Thread *thread)
 {
     pthread_attr_t type;
@@ -112,6 +131,15 @@ int SDL_SYS_CreateThread(SDL_Thread *thread)
         pthread_attr_setstacksize(&type, thread->stacksize);
     }
 
+#ifdef __riscos__
+    /* 2026: the program's own threads on the other cores if it asked, and
+       then SDL's (sound, timers: mostly waiting, and their SWIs would come
+       back to core 0) not, whatever the program's default is */
+    if (SDL_RISCOS_CoresForThreads() > 0) {
+        pthread_attr_setmwc_np(&type, thread->riscos_internal ? 0 : 1);
+    }
+#endif
+
     /* Create the thread and go! */
     if (pthread_create(&thread->handle, &type, RunThread, thread) != 0) {
         return SDL_SetError("Not enough resources to create thread");
