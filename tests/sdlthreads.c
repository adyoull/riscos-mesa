/*
 * sdlthreads.c - SDL's threads on the other cores (riscos-mesa 20.3.5-38):
 * the hint SDL_RISCOS_THREADS_ON_CORES with Multicore's MWC module.
 *
 * Three times (the hint off, on, then off again) it checks:
 * - what SDL_GetCPUCount says, and which cores the threads ran on;
 * - work shared by threads: every item done once, and the time it took;
 * - SDL's mutex, condition and semaphore between threads: nothing lost;
 * - SDL's own timer thread stays on core 0;
 * - with a window open, how long a call that core 0 must carry out waits
 *   while the program is in SDL_Delay.
 *
 *   sdlthreads [-o file]
 *
 * Without MWC, or linked with a UnixLib before 5.0.3.13, all three are the
 * same: one core. That's a pass too, and it says so.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <kernel.h>
#include <swis.h>
#include "SDL.h"

#define THREADS 3
#define ITEMS 96

static FILE *out;
static int checks, fails;
static int current_core_swi;
static volatile Uint32 cores_seen, timer_cores;
static SDL_atomic_t next_item, done[ITEMS];
static volatile unsigned sink;

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(out ? out : stdout, fmt, ap);
    va_end(ap);
    fflush(out ? out : stdout);
}

static void check(int ok, const char *fmt, ...)
{
    char s[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    checks++;
    if (!ok) fails++;
    say("  %s  %s\n", ok ? "ok  " : "FAIL", s);
}

static int core(void)
{
    int c = 0;
    if (!current_core_swi || _swix(current_core_swi, _OUT(0), &c))
        return 0;
    return c & 15;
}

static double ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

static void work(void)
{
    unsigned x = 12345, i;
    for (i = 0; i < 1500000; i++) x = x * 1664525u + 1013904223u;
    sink = x;
}

static int worker(void *arg)
{
    int i;
    (void) arg;
    __sync_fetch_and_or(&cores_seen, 1u << core());
    while ((i = SDL_AtomicAdd(&next_item, 1)) < ITEMS) {
        work();
        SDL_AtomicAdd(&done[i], 1);
    }
    return 7;
}

/* a queue of numbers from the main thread, through each of SDL's locks */
static struct { SDL_mutex *m; SDL_cond *more, *room; SDL_sem *got; int q[8], head, n, end; Uint32 sum; } q;
static int taker(void *arg)
{
    (void) arg;
    for (;;) {
        int v;
        SDL_LockMutex(q.m);
        while (!q.n && !q.end) SDL_CondWait(q.more, q.m);
        if (!q.n) { SDL_UnlockMutex(q.m); return 0; }
        v = q.q[q.head];
        q.head = (q.head + 1) % 8;
        q.n--;
        q.sum += (Uint32) v;
        SDL_CondSignal(q.room);
        SDL_UnlockMutex(q.m);
        SDL_SemPost(q.got);
    }
}

static Uint32 SDLCALL tick(Uint32 interval, void *n)
{
    SDL_AtomicAdd((SDL_atomic_t *) n, 1);
    __sync_fetch_and_or(&timer_cores, 1u << core());
    return interval;
}

/* calls carried out on core 0 (OS_File reads a file's details) */
static struct { int stop, n; double total, longest; } c0;
static int caller(void *arg)
{
    (void) arg;
    while (!*(volatile int *) &c0.stop) {
        double t = ms();
        int type;
        _swix(OS_File, _INR(0, 1) | _OUT(0), 17, "Resources:$", &type);
        t = ms() - t;
        c0.n++;
        c0.total += t;
        if (t > c0.longest) c0.longest = t;
        SDL_Delay(3);
    }
    return 0;
}

static void round_of(const char *name, const char *hint, int window)
{
    SDL_Thread *t[THREADS];
    SDL_TimerID id;
    SDL_atomic_t ticks;
    double t0;
    int i, r, bad = 0, cpus;
    Uint32 want = 0;

    SDL_SetHint("SDL_RISCOS_THREADS_ON_CORES", hint);
    cpus = SDL_GetCPUCount();
    say("%s: SDL_GetCPUCount %d\n", name, cpus);

    cores_seen = 0;
    SDL_AtomicSet(&next_item, 0);
    for (i = 0; i < ITEMS; i++) SDL_AtomicSet(&done[i], 0);
    t0 = ms();
    for (i = 0; i < THREADS; i++) t[i] = SDL_CreateThread(worker, "worker", NULL);
    for (i = 0; i < THREADS; i++) {
        r = 0;
        if (t[i]) SDL_WaitThread(t[i], &r);
        if (r != 7) bad++;
    }
    t0 = ms() - t0;
    for (i = 0; i < ITEMS; i++) if (SDL_AtomicGet(&done[i]) != 1) bad++;
    check(!bad, "%d threads did each of %d pieces of work once, in %.0f ms", THREADS, ITEMS, t0);
    check(cpus > 1 ? !(cores_seen & 1) : cores_seen == 1, "they ran on %s (cores %x)",
          cpus > 1 ? "the other cores" : "core 0", (unsigned) cores_seen);

    memset(&q, 0, sizeof q);
    q.m = SDL_CreateMutex();
    q.more = SDL_CreateCond();
    q.room = SDL_CreateCond();
    q.got = SDL_CreateSemaphore(0);
    for (i = 0; i < THREADS; i++) t[i] = SDL_CreateThread(taker, "taker", NULL);
    t0 = ms();
    for (i = 1; i <= 5000; i++) {
        SDL_LockMutex(q.m);
        while (q.n == 8) SDL_CondWait(q.room, q.m);
        q.q[(q.head + q.n) % 8] = i;
        q.n++;
        want += (Uint32) i;
        SDL_CondSignal(q.more);
        SDL_UnlockMutex(q.m);
    }
    for (i = 0; i < 5000; i++) if (SDL_SemWaitTimeout(q.got, 5000) != 0) { bad++; break; }
    SDL_LockMutex(q.m);
    q.end = 1;
    SDL_CondBroadcast(q.more);
    SDL_UnlockMutex(q.m);
    for (i = 0; i < THREADS; i++) if (t[i]) SDL_WaitThread(t[i], NULL);
    check(!bad && q.sum == want, "5000 numbers through a mutex, conditions and a semaphore, in %.0f ms", ms() - t0);
    SDL_DestroySemaphore(q.got);
    SDL_DestroyCond(q.more);
    SDL_DestroyCond(q.room);
    SDL_DestroyMutex(q.m);

    timer_cores = 0;
    SDL_AtomicSet(&ticks, 0);
    id = SDL_AddTimer(20, tick, &ticks);
    t0 = ms();
    while (ms() - t0 < 500) { SDL_PumpEvents(); SDL_Delay(10); }
    SDL_RemoveTimer(id);
    check(SDL_AtomicGet(&ticks) >= 5 && timer_cores == 1, "SDL's timer: %d ticks of 20 ms in half a second, on core 0 (cores %x)",
          SDL_AtomicGet(&ticks), (unsigned) timer_cores);
    SDL_QuitSubSystem(SDL_INIT_TIMER);          /* (its thread is made again in the next round) */
    SDL_InitSubSystem(SDL_INIT_TIMER);

    if (window) {
        memset(&c0, 0, sizeof c0);
        t[0] = SDL_CreateThread(caller, "caller", NULL);
        t0 = ms();
        while (ms() - t0 < 2000) { SDL_PumpEvents(); SDL_Delay(100); }
        c0.stop = 1;
        SDL_WaitThread(t[0], NULL);
        check(c0.n > 0, "while the program sleeps 100 ms at a time: %d calls for core 0, %.2f ms each, longest %.1f",
              c0.n, c0.n ? c0.total / c0.n : 0.0, c0.longest);
    }
}

int main(int argc, char **argv)
{
    SDL_Window *w;
    char cores[16] = "", version[32] = "not loaded";     /* (UnixLib's getenv gives one buffer) */
    int i;
    if (getenv("MWC$Cores")) snprintf(cores, sizeof cores, "%s", getenv("MWC$Cores"));
    if (getenv("MWC$Version")) snprintf(version, sizeof version, "%s", getenv("MWC$Version"));
    for (i = 1; i < argc; i++)
        if (!strcmp(argv[i], "-o") && i + 1 < argc) out = fopen(argv[++i], "w");
    if (_swix(OS_SWINumberFromString, _IN(1) | _OUT(0), "MWC_CurrentCore", &current_core_swi))
        current_core_swi = 0;
    else
        current_core_swi |= 0x20000;
    say("sdlthreads: MWC %s, cores %s\n", version, *cores ? cores : "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) < 0) { say("SDL_Init: %s\n", SDL_GetError()); return 1; }
    w = SDL_CreateWindow("SDL threads", 100, 100, 320, 200, 0);
    if (w) { SDL_Surface *s = SDL_GetWindowSurface(w); if (s) SDL_FillRect(s, NULL, SDL_MapRGB(s->format, 40, 90, 160)); SDL_UpdateWindowSurface(w); }
    round_of("the hint off", "0", w != NULL);
    round_of("the hint on", "1", w != NULL);
    if (atoi(cores) > 1)
        check(SDL_GetCPUCount() == atoi(cores), "with the hint, SDL_GetCPUCount is MWC's %s", cores);
    round_of("the hint off again", "0", w != NULL);
    if (w) SDL_DestroyWindow(w);
    SDL_Quit();
    say("%d checks, %d failures: %s\n", checks, fails, fails ? "FAIL" : "ALL PASS");
    if (out) fclose(out);
    return fails != 0;
}
