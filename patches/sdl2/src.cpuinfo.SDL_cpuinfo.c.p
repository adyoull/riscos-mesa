diff --git src/cpuinfo/SDL_cpuinfo.c src/cpuinfo/SDL_cpuinfo.c
--- src/cpuinfo/SDL_cpuinfo.c
+++ src/cpuinfo/SDL_cpuinfo.c
@@ -671,11 +671,28 @@ static int CPU_haveAVX512F(void)
 
 static int SDL_CPUCount = 0;
 
+#if defined(__riscos__) && !defined(SDL_THREADS_DISABLED)
+extern int SDL_RISCOS_CoresForThreads(void);    /* (SDL_thread_c.h) */
+#endif
+
 int SDL_GetCPUCount(void)
 {
+#if defined(__riscos__) && !defined(SDL_THREADS_DISABLED)
+    /* 2026 (20.3.5-38): a program whose threads go on the other cores is
+       told how many there are (not remembered: the hint can change) */
+    int cores = SDL_RISCOS_CoresForThreads();
+    if (cores > 0) {
+        return cores;
+    }
+#endif
     if (!SDL_CPUCount) {
 #ifndef SDL_CPUINFO_DISABLED
-#if defined(HAVE_SYSCONF) && defined(_SC_NPROCESSORS_ONLN)
+/* RISC OS (riscos-mesa): not through sysconf. UnixLib 5.0.3.11's headers
+   name _SC_NPROCESSORS_ONLN and _SC_PHYS_PAGES at last, and asking would
+   make the shared SDL need sysconf from the program, which mixed programs
+   linked before don't give (build/build-shared.sh's check). UnixLib
+   answers 1 processor anyway, as the count falls back to here. */
+#if defined(HAVE_SYSCONF) && defined(_SC_NPROCESSORS_ONLN) && !defined(__riscos__)
         if (SDL_CPUCount <= 0) {
             SDL_CPUCount = (int)sysconf(_SC_NPROCESSORS_ONLN);
         }
@@ -1103,7 +1120,7 @@ int SDL_GetSystemRAM(void)
 {
     if (!SDL_SystemRAM) {
 #ifndef SDL_CPUINFO_DISABLED
-#if defined(HAVE_SYSCONF) && defined(_SC_PHYS_PAGES) && defined(_SC_PAGESIZE)
+#if defined(HAVE_SYSCONF) && defined(_SC_PHYS_PAGES) && defined(_SC_PAGESIZE) && !defined(__riscos__)
         if (SDL_SystemRAM <= 0) {
             SDL_SystemRAM = (int)((Sint64)sysconf(_SC_PHYS_PAGES) * sysconf(_SC_PAGESIZE) / (1024 * 1024));
         }
