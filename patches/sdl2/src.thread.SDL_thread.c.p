diff --git src/thread/SDL_thread.c src/thread/SDL_thread.c
--- src/thread/SDL_thread.c
+++ src/thread/SDL_thread.c
@@ -356,7 +356,20 @@ void SDL_RunThread(SDL_Thread *thread)
 #define SDL_CreateThreadWithStackSize SDL_CreateThreadWithStackSize_REAL
 #endif
 
-#ifdef SDL_PASSED_BEGINTHREAD_ENDTHREAD
+#ifdef __riscos__
+/* 2026: SDL's own threads (SDL_CreateThreadInternal) are told apart */
+static SDL_Thread *RISCOS_CreateThread(int(SDLCALL *fn)(void *), const char *name,
+                                       const size_t stacksize, void *data, SDL_bool internal);
+
+SDL_Thread *SDL_CreateThreadWithStackSize(int(SDLCALL *fn)(void *),
+                              const char *name, const size_t stacksize, void *data)
+{
+    return RISCOS_CreateThread(fn, name, stacksize, data, SDL_FALSE);
+}
+
+static SDL_Thread *RISCOS_CreateThread(int(SDLCALL *fn)(void *), const char *name,
+                                       const size_t stacksize, void *data, SDL_bool internal)
+#elif defined(SDL_PASSED_BEGINTHREAD_ENDTHREAD)
 SDL_Thread *SDL_CreateThreadWithStackSize(int(SDLCALL *fn)(void *),
                               const char *name, const size_t stacksize, void *data,
                               pfnSDL_CurrentBeginThread pfnBeginThread,
@@ -393,6 +406,9 @@ SDL_Thread *SDL_CreateThreadWithStackSize(int(SDLCALL *fn)(void *),
     thread->userfunc = fn;
     thread->userdata = data;
     thread->stacksize = stacksize;
+#ifdef __riscos__
+    thread->riscos_internal = internal;
+#endif
 
     /* Create the thread and go! */
 #ifdef SDL_PASSED_BEGINTHREAD_ENDTHREAD
@@ -446,7 +462,9 @@ DECLSPEC SDL_Thread *SDLCALL SDL_CreateThread(int(SDLCALL *fn)(void *),
 SDL_Thread *SDL_CreateThreadInternal(int(SDLCALL *fn)(void *), const char *name,
                          const size_t stacksize, void *data)
 {
-#ifdef SDL_PASSED_BEGINTHREAD_ENDTHREAD
+#ifdef __riscos__
+    return RISCOS_CreateThread(fn, name, stacksize, data, SDL_TRUE);
+#elif defined(SDL_PASSED_BEGINTHREAD_ENDTHREAD)
     return SDL_CreateThreadWithStackSize(fn, name, stacksize, data, NULL, NULL);
 #else
     return SDL_CreateThreadWithStackSize(fn, name, stacksize, data);
