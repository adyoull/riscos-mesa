diff --git src/thread/SDL_thread_c.h src/thread/SDL_thread_c.h
--- src/thread/SDL_thread_c.h
+++ src/thread/SDL_thread_c.h
@@ -70,12 +70,23 @@ struct SDL_Thread
     SDL_error errbuf;
     char *name;
     size_t stacksize; /* 0 for default, >0 for user-specified stack size. */
+#ifdef __riscos__
+    SDL_bool riscos_internal;   /* 2026: SDL's own (sound, timers): stays on core 0 */
+#endif
     int(SDLCALL *userfunc)(void *);
     void *userdata;
     void *data;
     void *endfunc; /* only used on some platforms. */
 };
 
+#ifdef __riscos__
+/* 2026 (20.3.5-38): the program's threads on the other cores (Multicore's
+   MWC module), as the hint SDL_RISCOS_THREADS_ON_CORES asks: how many cores
+   there are to use, core 0 included; 0 if it isn't asked for, MWC isn't
+   loaded, or the program's UnixLib can't (before 5.0.3.13) */
+extern int SDL_RISCOS_CoresForThreads(void);
+#endif
+
 /* This is the function called to run a thread */
 extern void SDL_RunThread(SDL_Thread *thread);
 
