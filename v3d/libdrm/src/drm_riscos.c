/*
 * drm_riscos.c - the part of libdrm that Mesa's GPU drivers use, on RISC
 * OS: each call becomes a request to the GPU's RISC OS driver module
 * through its ioctl SWI, which takes Linux's request numbers and
 * structures (for the Pi 4's V3D: V3DRender's docs/INTERFACE.md).
 *
 * - The device: RISC3D lists GPU driver modules of the "DRM device" kind
 *   (RISC3D_Info: r4 bit 0, r5 = the module's ioctl SWI, r6 -> its DRM
 *   driver name, such as "v3d"), and RISC3D_Open gives the file
 *   (r1). Programs never call a GPU module's own SWIs other than the
 *   ioctl SWI RISC3D names: without RISC3D listing a DRM device there is
 *   no GPU.
 * - A "file" is the module's number, not a UnixLib descriptor: close it
 *   with drm_riscos_close, never close().
 * - drmGetVersion asks the module (DRM_IOCTL_VERSION, as on Linux); a
 *   module that doesn't answer it is taken as version 1.0 of the name
 *   RISC3D gave.
 * - A BO's mmap offset is already its address: drm_riscos_mmap returns
 *   it, and drm_riscos_munmap does nothing (the riscos-v3d patch points
 *   Mesa's mmap/munmap/close of these at them).
 * - Sync objects are requests as on Linux. drmSyncobjWait's timeout is
 *   absolute on Mesa's CLOCK_MONOTONIC: it is moved onto the modules'
 *   clock (OS_ReadMonotonicTime * 10,000,000 ns).
 * - Not offered: PRIME (dma-buf) import/export, timeline sync objects.
 *   They fail with EINVAL or ENOSYS, and Mesa doesn't need them for
 *   drawing.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <kernel.h>
#include <pthread.h>
#include <swis.h>

#include <stdio.h>
#include "xf86drm.h"
#include "drm-uapi/v3d_drm.h"   /* (V3DM$Stats: CREATE_BO sizes) */
#include "drm-uapi/vc4_drm.h"   /* (waits in slices) */
#include "drm-uapi/etnaviv_drm.h"
#include "drm-uapi/panfrost_drm.h"  /* (20.3.5-30: PanRender's WAIT_BO in slices) */
#include "drm_riscos.h"
#include "drm_riscos_fake.h"
#include "drm_riscos_dump.h"

/* RISC3D's SWIs, allocated (RISC OS Allocations, 18 Nov 2026; the same
   numbers as risc3d/lib/r3d.h, client 0.11). RISC3D 0.05 answers only these. */
#define RISC3D_Info     0x5AF80
#define RISC3D_Open     0x5AF82
#define RISC3D_Close    0x5AF83
#ifndef OS_ReadMonotonicTime
#define OS_ReadMonotonicTime 0x42
#endif

/* ---- V3DM$Fake (no V3D: drm_riscos_fake.c) and V3DM$Trace (each
   request on stderr), read once ---- */

static int fake = -1, trace, stats;
static int poll_all;            /* V3DM$PollWaits: threads on MWC workers don't hold core 0 for the GPU: 1 (the
                                   default from the mwc branch); 0: only the GL thread's */
static int poll_us = -1;       /* V3DM$WorkerPoll: a polled wait's pause, us (read in modes) */
static int fences_want, fence_spin_ms;  /* V3DM$Fences (0 never; 1 always; -1, not set: on MWC workers),
                                           V3DM$FenceSpin (see fence_watch) */
static long refuse_after = -1;  /* V3DM$Refuse <n>: CREATE_BO (GEM_NEW on the i.MX6) refused after n more (testing) */

/* (getenv: only whether it is set is kept, never the pointer, which
   UnixLib reuses for the next system variable read) */
static int var_set(const char *name)
{
    return getenv(name) != NULL;
}

static void modes(void)
{
    if (fake < 0) {
        fake = var_set("V3DM$Fake");
        if (fake)
            drm_riscos_fake_set(getenv("V3DM$Fake"));       /* (used at once: see var_set) */
        trace = var_set("V3DM$Trace");
        stats = var_set("V3DM$Stats");
        {
            const char *v = getenv("V3DM$PollWaits");
            poll_all = v ? atoi(v) > 0 : 1;
        }
        {
            const char *v = getenv("V3DM$Fences");
            fences_want = v ? atoi(v) > 0 : -1;
            v = getenv("V3DM$FenceSpin");
            fence_spin_ms = v ? atoi(v) : 2;
            if (fence_spin_ms < 0)
                fence_spin_ms = 0;
        }
        {
            const char *v = getenv("V3DM$Refuse");
            refuse_after = v ? strtol(v, NULL, 10) : -1;
        }
        {
            /* (20.3.5-30: here, at the first request, not first on a
               worker thread) */
            const char *v = getenv("V3DM$WorkerPoll");
            poll_us = v ? atoi(v) : 100;
            if (poll_us < 1)
                poll_us = 1;
        }
    }
}

/* ---- the device ---- */

static struct {
    int found;              /* 1: looked for; name[0]: one was found */
    char name[32];          /* its DRM driver name ("v3d") */
    unsigned ioctl_swi;
} device;

/* the program's file (sync files belong to it), and its RISC3D context */
static int program_file, program_context;

static void set_name(const char *n)
{
    size_t l = 0;
    while (n[l] >= ' ' && l < sizeof device.name - 1)
        l++;
    memcpy(device.name, n, l);
    device.name[l] = 0;
}

static void find_device(void)
{
    unsigned flags = 0, swi = 0;
    const char *driver = NULL, *drm_name = NULL;
    modes();
    if (device.found)
        return;
    device.found = 1;
    if (fake) {
        strcpy(device.name, drm_riscos_fake_name());
        return;
    }
    /* RISC3D's choice, if it is a DRM device */
    if (!_swix(RISC3D_Info, _OUTR(3, 6), &driver, &flags, &swi, &drm_name) &&
        driver && (flags & 1) && swi && drm_name) {
        set_name(drm_name);
        device.ioctl_swi = swi;
    }
}

const char *drm_riscos_device(void)
{
    find_device();
    return device.name[0] ? device.name : NULL;
}

int drm_riscos_available(void)
{
    return drm_riscos_device() != NULL;
}

/* The program's file is closed when it exits (exit() or returning from
   main), so its GPU memory and RISC3D's record of it go then. A program
   that isn't a Wimp task (a child process, a command) has no close-down
   for RISC3D to clean up after (its contexts were left, listed under task
   0 until a restart, 21 Nov 2026). Mesa's clean-up after that
   (another atexit handler, a library's destructor) finds every request
   answered with success, doing nothing. */
static int closed_at_exit;

static void close_at_exit(void)
{
    if (program_file > 0 && program_context && !fake)
        _swix(RISC3D_Close, _IN(0), program_context);
    program_file = program_context = 0;
    closed_at_exit = 1;
}

/* (20.3.5-41) Asked for as the library is loaded, before the program's main:
   atexit's functions run last first, so this runs after every one the
   program gives it. One that draws (or deletes what it drew with) still has
   the GPU's memory. Asked for when the GPU was opened, as until -40, it ran
   before those a program had given first, and on a Raspberry Pi 2 or 3,
   whose module gives the memory back at once, drawing there stopped the
   program. */
static void close_at_exit_wanted(void)
{
    static int asked;
    if (!asked) {
        asked = 1;
        atexit(close_at_exit);
    }
}

__attribute__((constructor)) static void close_at_exit_last(void)
{
    close_at_exit_wanted();
}

/* why the last drm_riscos_open failed: the module's error, as RISC OS
   gave it (for the GPU library's one line on stderr) */
static char open_error[128];

const char *drm_riscos_open_error(void)
{
    return open_error;
}

int drm_riscos_open(void)
{
    int fd = 0, context = 0;
    _kernel_oserror *e = NULL;
    find_device();
    open_error[0] = 0;
    if (fake)
        fd = 1;
    else if (!device.name[0] || (e = _swix(RISC3D_Open, _IN(0) | _OUTR(0, 1), 0, &context, &fd)) != NULL)
        fd = 0;
    if (e)
        snprintf(open_error, sizeof open_error, "%s (error &%X)", e->errmess, (unsigned) e->errnum);
    if (fd <= 0) {
        errno = ENODEV;
        return -1;
    }
    if (program_file <= 0) {
        program_file = fd;
        program_context = context;
    }
    close_at_exit_wanted();              /* (if constructors weren't run) */
    closed_at_exit = 0;
    return fd;
}

static void fences_forget(int fd);

int drm_riscos_close(int fd)
{
    modes();
    fences_forget(fd);                  /* (20.3.5-30: a later file asks again) */
    if (fd > 0 && !fake && fd == program_file && program_context)
        _swix(RISC3D_Close, _IN(0), program_context);       /* closes the module's file too */
    if (fd == program_file)
        program_file = program_context = 0;
    return 0;
}

void *drm_riscos_mmap(void *addr, size_t size, int prot, int flags, int fd, uint64_t offset)
{
    (void) addr; (void) size; (void) prot; (void) flags; (void) fd;
    return (void *) (uintptr_t) offset;
}

int drm_riscos_munmap(void *addr, size_t size)
{
    (void) addr; (void) size;
    return 0;
}

/* GPU modules answer with Linux's error numbers (-errno: V3DRender's
   docs/INTERFACE.md), but Mesa is compiled with UnixLib's <errno.h>, whose
   numbers differ above 10: Linux's ETIME (62) is UnixLib's ELOOP, so a
   timed-out wait (v3d_bo_wait with timeout 0, as a busy check) looked like
   a real failure and Mesa aborted ("wait failed: -62": YSFlight, 16 Nov
   2026). Each number Mesa can see is turned into UnixLib's. */
static int from_linux_errno(int e)
{
    switch (e) {
#ifdef EPERM
    case 1: return EPERM;
#endif
#ifdef ENOENT
    case 2: return ENOENT;
#endif
#ifdef ESRCH
    case 3: return ESRCH;
#endif
#ifdef EINTR
    case 4: return EINTR;
#endif
#ifdef EIO
    case 5: return EIO;
#endif
#ifdef ENXIO
    case 6: return ENXIO;
#endif
#ifdef E2BIG
    case 7: return E2BIG;
#endif
#ifdef ENOEXEC
    case 8: return ENOEXEC;
#endif
#ifdef EBADF
    case 9: return EBADF;
#endif
#ifdef ECHILD
    case 10: return ECHILD;
#endif
#ifdef EAGAIN
    case 11: return EAGAIN;
#endif
#ifdef ENOMEM
    case 12: return ENOMEM;
#endif
#ifdef EACCES
    case 13: return EACCES;
#endif
#ifdef EFAULT
    case 14: return EFAULT;
#endif
#ifdef ENOTBLK
    case 15: return ENOTBLK;
#endif
#ifdef EBUSY
    case 16: return EBUSY;
#endif
#ifdef EEXIST
    case 17: return EEXIST;
#endif
#ifdef EXDEV
    case 18: return EXDEV;
#endif
#ifdef ENODEV
    case 19: return ENODEV;
#endif
#ifdef ENOTDIR
    case 20: return ENOTDIR;
#endif
#ifdef EISDIR
    case 21: return EISDIR;
#endif
#ifdef EINVAL
    case 22: return EINVAL;
#endif
#ifdef ENFILE
    case 23: return ENFILE;
#endif
#ifdef EMFILE
    case 24: return EMFILE;
#endif
#ifdef ENOTTY
    case 25: return ENOTTY;
#endif
#ifdef ETXTBSY
    case 26: return ETXTBSY;
#endif
#ifdef EFBIG
    case 27: return EFBIG;
#endif
#ifdef ENOSPC
    case 28: return ENOSPC;
#endif
#ifdef ESPIPE
    case 29: return ESPIPE;
#endif
#ifdef EROFS
    case 30: return EROFS;
#endif
#ifdef EMLINK
    case 31: return EMLINK;
#endif
#ifdef EPIPE
    case 32: return EPIPE;
#endif
#ifdef EDOM
    case 33: return EDOM;
#endif
#ifdef ERANGE
    case 34: return ERANGE;
#endif
#ifdef EDEADLK
    case 35: return EDEADLK;
#endif
#ifdef ENAMETOOLONG
    case 36: return ENAMETOOLONG;
#endif
#ifdef ENOLCK
    case 37: return ENOLCK;
#endif
#ifdef ENOSYS
    case 38: return ENOSYS;
#endif
#ifdef ENOTEMPTY
    case 39: return ENOTEMPTY;
#endif
#ifdef ELOOP
    case 40: return ELOOP;
#endif
#ifdef ENOMSG
    case 42: return ENOMSG;
#endif
#ifdef EIDRM
    case 43: return EIDRM;
#endif
#ifdef ENOSTR
    case 60: return ENOSTR;
#endif
#ifdef ENODATA
    case 61: return ENODATA;
#endif
#ifdef ETIME
    case 62: return ETIME;
#endif
#ifdef ENOSR
    case 63: return ENOSR;
#endif
#ifdef ENOLINK
    case 67: return ENOLINK;
#endif
#ifdef EPROTO
    case 71: return EPROTO;
#endif
#ifdef EBADMSG
    case 74: return EBADMSG;
#endif
#ifdef EOVERFLOW
    case 75: return EOVERFLOW;
#endif
#ifdef EILSEQ
    case 84: return EILSEQ;
#endif
#ifdef EOPNOTSUPP
    case 95: return EOPNOTSUPP;
#endif
#ifdef ETIMEDOUT
    case 110: return ETIMEDOUT;
#endif
#ifdef ESTALE
    case 116: return ESTALE;            /* (RISC3D 0.17: the screen changed) */
#endif
#ifdef EALREADY
    case 114: return EALREADY;
#endif
#ifdef EINPROGRESS
    case 115: return EINPROGRESS;
#endif
#ifdef ECANCELED
    case 125: return ECANCELED;
#endif
    default: return EIO;
    }
}

/* ---- V3DM$Stats: what the GPU module was asked, and the time it took,
   on stderr every 5 seconds (for finding where a program's frames go) ---- */

#define HAL_CounterRate   19
#define HAL_CounterPeriod 20
#define HAL_CounterRead   21
#ifndef OS_Hardware
#define OS_Hardware 0x7A
#endif

static unsigned hal_rate, hal_period;

static int hal_counter(int entry, unsigned *out)
{
    return !_swix(OS_Hardware, _INR(0, 0) | _IN(8) | _IN(9) | _OUT(0), 0, 0, entry, out);
}

/* seconds, to the HAL counter's precision where it has one */
static int on_worker(void);
static int polls_waits(void);
static double stats_now(void)
{
    unsigned cs1 = 0, cs2 = 0, cnt = 0;
    if (polls_waits())                  /* (the GL thread on a worker: no SWIs, they'd go to core 0) */
        return drm_riscos_now_ns() / 1e9;
    if (!hal_rate && !(hal_counter(HAL_CounterRate, &hal_rate) && hal_counter(HAL_CounterPeriod, &hal_period) &&
                       hal_rate >= 10000 && hal_period))
        hal_rate = 1;                       /* centiseconds only */
    do {
        _swix(OS_ReadMonotonicTime, _OUT(0), &cs1);
        if (hal_rate == 1 || !hal_counter(HAL_CounterRead, &cnt))
            return cs1 / 100.0;
        _swix(OS_ReadMonotonicTime, _OUT(0), &cs2);
    } while (cs1 != cs2);
    if (cnt > hal_period)
        cnt = hal_period;
    return cs1 / 100.0 + (double) (hal_period - cnt) / hal_rate;
}

static struct { unsigned long request; unsigned n, errors; double secs; uint64_t bytes; } st[48];
static double st_start;
static struct drm_riscos_file_stats gpu_last;   /* the module's figures at the last line */
static int gpu_stats = 1;                       /* 0: the module has no FILE_STATS */

/* The GPU's own time for this file since the last line (V3DRender 0.13:
   time from a job put on the GPU to its interrupt; bin and render
   overlap) */
static void stats_gpu(int fd)
{
    static const char *const queue[5] = { "bin", "render", "TFU", "CSD", "clean" };
    struct drm_riscos_file_stats now;
    int r = -1, q;
    if (!gpu_stats || fake || !device.ioctl_swi)
        return;
    memset(&now, 0, sizeof now);
    if (_swix(device.ioctl_swi, _INR(0, 2) | _OUT(0), fd, DRM_IOCTL_RISCOS_FILE_STATS, &now, &r) || r) {
        gpu_stats = 0;                  /* before V3DRender 0.13 */
        return;
    }
    fprintf(stderr, "V3DM$Stats: GPU time:");
    for (q = 0; q < 5; q++) {
        unsigned jobs = now.file[q].jobs - gpu_last.file[q].jobs;
        if (jobs)
            fprintf(stderr, " %s %u jobs %.1f ms;", queue[q], jobs,
                    (double) (now.file[q].busy_ns - gpu_last.file[q].busy_ns) / 1e6);
    }
    fputc('\n', stderr);
    gpu_last = now;
}

/* Mesa's BO cache (the riscos-v3d patch, v3d_bufmgr.c): buffers given
   from it, and those made new (CREATE_BO), since the last line */
static unsigned bo_cached, bo_cached_kb, bo_new, bo_new_kb;

void drm_riscos_note_bo(int from_cache, uint32_t size)
{
    if (from_cache) {
        bo_cached++;
        bo_cached_kb += size / 1024;
    } else {
        bo_new++;
        bo_new_kb += size / 1024;
    }
}

static void stats_bos(void)
{
    if (!bo_cached && !bo_new)
        return;
    fprintf(stderr, "V3DM$Stats: buffers: %u from Mesa's cache (%u KB), %u made new (%u KB)\n",
            bo_cached, bo_cached_kb, bo_new, bo_new_kb);
    bo_cached = bo_cached_kb = bo_new = bo_new_kb = 0;
}

static void stats_fences(void);

/* (20.3.5-32) RISC3D's SWIs in V3DM$Stats: not requests, so numbers of
   our own ('R' &80 on: no driver has them) */
#define STATS_RISC3D_WAIT 0x5280ul
#define STATS_YUV_PRESENT 0x5281ul

static const char *request_name(unsigned long request)
{
    /* (etnaviv's requests have the same numbers as v3d's: named as
       etnaviv's on its GPU, from 20.3.5-29test19) */
    if (!strcmp(device.name, "etnaviv"))
        switch (request & 0xffff) {
        case 0x6440: return "GET_PARAM";
        case 0x6442: return "GEM_NEW";
        case 0x6443: return "GEM_INFO";
        case 0x6444: return "CPU_PREP";
        case 0x6445: return "CPU_FINI";
        case 0x6446: return "GEM_SUBMIT";
        case 0x6447: return "WAIT_FENCE";
        case 0x6448: return "USERPTR";
        case 0x6449: return "GEM_WAIT";
        default: break;
        }
    if (!strcmp(device.name, "panfrost"))       /* (20.3.5-30) */
        switch (request & 0xffff) {
        case 0x6440: return "SUBMIT";
        case 0x6441: return "WAIT_BO";
        case 0x6442: return "CREATE_BO";
        case 0x6443: return "MMAP_BO";
        case 0x6444: return "GET_PARAM";
        case 0x6445: return "GET_BO_OFFSET";
        case 0x6448: return "MADVISE";
        case 0x6449: return "SET_LABEL_BO";
        default: break;
        }
    switch (request & 0xffff) {
    case 0x6440: return "SUBMIT_CL";
    case 0x6441: return "WAIT_BO";
    case 0x6442: return "CREATE_BO";
    case 0x6443: return "MMAP_BO";
    case 0x6444: return "GET_PARAM";
    case 0x6445: return "GET_BO_OFFSET";
    case 0x6446: return "SUBMIT_TFU";
    case 0x6447: return "SUBMIT_CSD";
    case 0x6409: return "GEM_CLOSE";
    case 0x64C3: return "SYNCOBJ_WAIT";
    case 0x64C4: return "SYNCOBJ_RESET";
    case 0x5200: return "SYNC_FILE_WAIT";
    case 0x5202: return "IMPORT";
    case 0x5204: return "PRESENT";     /* (20.3.5-32) */
    case 0x5220: return "2D";          /* (EtnaRender's 2D core: YUV images) */
    case STATS_RISC3D_WAIT: return "RISC3D_WAIT";
    case STATS_YUV_PRESENT: return "YUV_PRESENT";
    default: return NULL;
    }
}

static void stats_note(int fd, unsigned long request, void *arg, int r, double secs)
{
    static int last_fd = -1;            /* (RISC3D's SWIs have no file: the GPU's own figures from the last) */
    unsigned i;
    double now;
    for (i = 0; i < sizeof st / sizeof st[0] && st[i].n && st[i].request != request; i++)
        ;
    if (i < sizeof st / sizeof st[0]) {
        st[i].request = request;
        st[i].n++;
        st[i].errors += r < 0;
        st[i].secs += secs;
        if ((request & 0xffff) == 0x6442)
            st[i].bytes += ((struct drm_v3d_create_bo *) arg)->size;
    }
    if (fd >= 0)
        last_fd = fd;
    now = stats_now();
    if (!st_start)
        st_start = now;
    if (now - st_start < 5)
        return;
    fprintf(stderr, "V3DM$Stats: %.1f s:", now - st_start);
    for (i = 0; i < sizeof st / sizeof st[0] && st[i].n; i++) {
        const char *name = request_name(st[i].request);
        if (name)
            fprintf(stderr, " %s %u", name, st[i].n);
        else
            fprintf(stderr, " %c&%02lX %u", (int) ((st[i].request >> 8) & 0xff), st[i].request & 0xff, st[i].n);
        if (st[i].errors)
            fprintf(stderr, " (%u refused)", st[i].errors);
        fprintf(stderr, " %.1f ms", st[i].secs * 1000);
        if (st[i].bytes)
            fprintf(stderr, " %llu KB", (unsigned long long) (st[i].bytes / 1024));
        fputc(';', stderr);
    }
    fputc('\n', stderr);
    stats_bos();
    stats_fences();
    if (last_fd >= 0)
        stats_gpu(last_fd);
    memset(st, 0, sizeof st);
    st_start = now;
}

/* ---- memory the CPU doesn't cache ---- */

#ifndef OS_DynamicArea
#define OS_DynamicArea 0x66
#endif
#ifndef OS_ScreenMode
#define OS_ScreenMode 0x65
#endif

int drm_riscos_cpu_uncached(const void *p, size_t n)
{
    int type, area, area2, flags, cache;
    if (!n)
        return 0;
    if (_swix(OS_DynamicArea, _INR(0, 1) | _OUTR(0, 1), 20, p, &type, &area) || type != 0 ||
        _swix(OS_DynamicArea, _INR(0, 1) | _OUTR(0, 1), 20, (const char *) p + n - 1, &type, &area2) ||
        type != 0 || area2 != area)
        return 0;                       /* not all in one dynamic area */
    if (_swix(OS_DynamicArea, _INR(0, 1) | _OUT(4), 2, area, &flags) || !(flags & (1 << 5)))
        return 0;                       /* cacheable (DA flag bit 5: not cacheable) */
    /* screen memory: RISC OS 5 can cache the screen and clean it every few
       vsyncs; only when that is suspended (OS_ScreenMode 4 bit 0) */
    if (area == 2 && (_swix(OS_ScreenMode, _INR(0, 2) | _OUT(1), 4, -1, -1, &cache) || !(cache & 1)))
        return 0;
    return 1;
}

/* ---- memory with pages behind it ----
   The GPU module maps memory by its physical pages when it is imported. A
   page with none behind it yet (ARMEABISupport's areas, which put a page in
   when it is first touched: UnixLib's shared memory, 21 Nov 2026)
   went to the GPU as page 0, and the GPU's writes went somewhere else.
   Each page is looked up (OS_Memory 0, logical to physical); one with no
   page is read once, so that an area that pages in on touch does so, and
   looked up again. */

#ifndef OS_Memory
#define OS_Memory 0x68
#endif

static int page_present(uintptr_t a)
{
    unsigned block[3] = { 0, (unsigned) a, 0 };
    return !_swix(OS_Memory, _INR(0, 2), (1 << 9) | (1 << 13), block, 1) && block[2] != 0;
}

int drm_riscos_memory_present(const void *p, size_t n, uintptr_t *missing)
{
    uintptr_t a = (uintptr_t) p & ~(uintptr_t) 4095, end = (uintptr_t) p + n;
    modes();
    if (fake)
        return 1;                       /* (nothing is mapped into a GPU) */
    for (; a < end; a += 4096) {
        if (page_present(a))
            continue;
        (void) *(volatile const unsigned char *) a;     /* paged in on touch */
        if (!page_present(a)) {
            if (missing)
                *missing = a;
            return 0;
        }
    }
    return 1;
}

/* ---- the call ---- */

/* ---- GPU waits in slices (V3DM$WaitSlice) ----

   The GPU modules wait for the GPU inside their SWI (SVC mode, the core
   asleep), and RISC OS runs callbacks, so UnixLib's thread switches and
   the Wimp's, only on the way back to user mode: a program's other
   threads wait as long as the GPU does. So long waits are made as short
   ones, one after another, each ending in user mode, where a switch due
   is taken. Each module's waits are passed as it takes them:
   - absolute on the modules' clock (OS_ReadMonotonicTime * 10,000,000 ns:
     v3d's SYNCOBJ_WAIT, etnaviv's WAIT_FENCE, GEM_WAIT and GEM_CPU_PREP):
     a slice ends at the next centisecond, when UnixLib's ticker would
     switch threads anyway;
   - relative (v3d's WAIT_BO, vc4's WAIT_SEQNO and WAIT_BO): slices of
     V3DM$WaitSlice ms (2 by default), the time left counted down as the
     modules do.
   V3DM$WaitSlice 0 waits in one go, as before. A wait is one request to
   V3DM$Stats and V3DM$Trace, however many slices it took. */

static int wait_slice_ms = -1;

static int64_t clock_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t) ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static int64_t module_cs_ns(void)
{
    unsigned int cs = 0;
    _swix(OS_ReadMonotonicTime, _OUT(0), &cs);
    return (int64_t) cs * 10000000;
}

static int is_timeout(int r)
{
    return r == -62 || r == -110;       /* ETIME, ETIMEDOUT (Linux's) */
}

static int on_worker(void);
static unsigned long worker_requests;   /* V3DM$Stats: requests made from workers (each goes to core 0) */

/* before a request from a worker: what this core has written (uncached
   buffers and command lists, still in its write buffer) reaches memory
   before core 0 gives the GPU the work */
static void worker_request(void)
{
    if (!on_worker())
        return;
    __asm__ volatile("dsb sy" ::: "memory");
    __atomic_fetch_add(&worker_requests, 1, __ATOMIC_RELAXED);
}

static _kernel_oserror *module_ioctl(int fd, unsigned long request, void *arg, int *r)
{
    worker_request();
    return _swix(device.ioctl_swi, _INR(0, 2) | _OUT(0), fd, request, arg, r);
}

/* an absolute deadline (ns on the modules' clock) at *dl: slices to the
   next centisecond */
static _kernel_oserror *wait_absolute(int fd, unsigned long request, void *arg, int64_t *dl, int *r)
{
    int64_t deadline = *dl;
    _kernel_oserror *e;
    for (;;) {
        int64_t next = module_cs_ns() + 10000000;
        if (deadline <= next)
            break;
        *dl = next;
        e = module_ioctl(fd, request, arg, r);
        *dl = deadline;
        if (e || !is_timeout(*r))
            return e;
    }
    return module_ioctl(fd, request, arg, r);
}

/* a relative timeout (ns) at *t, counted down: what is left is put back,
   as the modules do */
static _kernel_oserror *wait_relative(int fd, unsigned long request, void *arg, uint64_t *t, int *r)
{
    uint64_t slice = (uint64_t) wait_slice_ms * 1000000, left = *t, used;
    int64_t start = clock_ns();
    _kernel_oserror *e;
    for (;;) {
        used = (uint64_t) (clock_ns() - start);
        if (left - (used < left ? used : left) <= slice) {
            *t = used < left ? left - used : 0;
            return module_ioctl(fd, request, arg, r);
        }
        *t = slice;
        e = module_ioctl(fd, request, arg, r);
        if (e || !is_timeout(*r)) {
            used = (uint64_t) (clock_ns() - start);
            *t = used < left ? left - used : 0;
            return e;
        }
    }
}

/* (V3DM$GLThread) Waits by the GL thread on an MWC worker core. A SWI
   from a worker runs on core 0 (MWC forwards it), so a blocking wait
   there would hold core 0, and the program's own thread, until the GPU
   finished. Instead each wait is made with no time to wait (a busy
   check), and repeated every V3DM$WorkerPoll microseconds (100 by
   default; each check costs core 0 about 3 us) until it ends or its time
   is up. The first checks come sooner (10 us, then 20, 40...): most of
   these waits are short, and a whole pause each made a 10 us wait cost
   over 100 (0 A.D., 28test3). The pause is spun on the worker, timed by the generic timer,
   which MWC lets workers read (a UnixLib clock call might be a SWI). Only
   the threads v3dm names (drm_riscos_poll_waits) wait this way, and only
   while TPIDRURO says they're on a worker (it's 0 on core 0).
   V3DM$PollWaits 1: every thread on a worker does, not only the GL
   thread (a program whose own threads draw from workers, such as a web
   browser's compositor). */
#define POLL_THREADS 8
static pthread_t poll_thread[POLL_THREADS];
static int poll_threads;                /* entries in use */

void drm_riscos_poll_waits(unsigned long t, int on)
{
    pthread_t th = (pthread_t) t;
    int i;
    for (i = 0; i < poll_threads; i++)
        if (pthread_equal(poll_thread[i], th)) {
            if (!on)
                poll_thread[i] = poll_thread[--poll_threads];
            return;
        }
    if (on && poll_threads < POLL_THREADS)
        poll_thread[poll_threads++] = th;
}

/* MWC's SWIs used here, all answered on the worker itself: MWC_FutexWait
   (3), MWC_Yield (5) and MWC_ReadCounter (14). Found by name once; 0:
   no MWC, or one older than interface level 15, whose MWC_ReadCounter
   went through core 0 and gave no rate. */
static unsigned mwc_base;
static int mwc_asked;

static void mwc_find(void)
{
    unsigned base = 0, level = 0;
    if (__atomic_load_n(&mwc_asked, __ATOMIC_ACQUIRE))
        return;
    if (!_swix(OS_SWINumberFromString, _IN(1) | _OUT(0), "MWC_Info", &base) &&
        !_swix(base, _OUT(8), &level) && level >= 15)
        mwc_base = base & ~0x20000u;
    __atomic_store_n(&mwc_asked, 1, __ATOMIC_RELEASE);
}

int drm_riscos_mwc(void)
{
    mwc_find();
    return mwc_base != 0;
}

/* whether this thread is on an MWC worker core: MWC gives each thread its
   thread pointer in TPIDRURO there, and it's 0 on core 0. (RISC OS on
   Linux has Linux's own there on every core, so MWC is asked for too.) */
static int on_worker(void)
{
    unsigned v;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(v));   /* TPIDRURO */
    if (!v)
        return 0;
    mwc_find();
    return mwc_base != 0;
}

/* The counter is read with one instruction (CNTVCT) where the core has
   the ARM generic timer. The i.MX6's Cortex-A9 hasn't: there
   MWC_ReadCounter gives MWC's own, answered on the worker (level 15). */
static int has_generic_timer(void)
{
#ifdef DRM_RISCOS_NO_CNTVCT             /* (tests/host-harness/drm: qemu-arm doesn't give it to programs) */
    return 0;
#endif
    return strcmp(device.name, "etnaviv") != 0;
}

static int polls_waits(void)
{
    pthread_t self;
    int i;
    if (poll_all)
        return on_worker();             /* (any thread on a worker) */
    if (!poll_threads)
        return 0;
    self = pthread_self();
    for (i = 0; i < poll_threads; i++)
        if (pthread_equal(poll_thread[i], self))
            return on_worker();
    return 0;
}

/* (both only on a worker) */
static uint64_t worker_ticks(void)
{
    uint32_t lo, hi;
    if (!has_generic_timer()) {
        unsigned l = 0, h = 0;
        _swix(mwc_base + 14, _OUTR(0, 1), &l, &h);
        return (uint64_t) h << 32 | l;
    }
    __asm__ volatile("isb\n\tmrrc p15, 1, %0, %1, c14" : "=r"(lo), "=r"(hi));   /* CNTVCT */
    return (uint64_t) hi << 32 | lo;
}

static uint64_t worker_ticks_per_s(void)
{
    static unsigned rate;               /* (the same whoever writes it) */
    uint32_t f;
    if (!has_generic_timer()) {
        if (!rate) {
            unsigned r = 0;
            _swix(mwc_base + 14, _OUT(2), &r);
            rate = r ? r : 1000000;
        }
        return rate;
    }
    __asm__ volatile("mrc p15, 0, %0, c14, c0, 0" : "=r"(f));   /* CNTFRQ */
    return f ? f : 54000000;
}

struct drm_riscos_gt_stats drm_riscos_gt;
static const char *wait_what;

void drm_riscos_wait_for(const char *what)
{
    wait_what = what;
}

unsigned long long drm_riscos_now_ns(void)
{
    if ((poll_threads || poll_all) && on_worker()) {
        uint64_t t = worker_ticks(), hz = worker_ticks_per_s();
        return t / hz * 1000000000ull + t % hz * 1000000000ull / hz;   /* (exact for any rate) */
    }
    return (unsigned long long) clock_ns();
}

/* the wait at arg, its timeout either relative (ns, *rel) or absolute
   (ns on the modules' clock, *abs) */
static _kernel_oserror *poll_wait(int fd, unsigned long request, void *arg, int *r,
                                  uint64_t *rel, int64_t *abs)
{
    uint64_t hz = worker_ticks_per_s(), start = worker_ticks(), end, pause, step, left;
    _kernel_oserror *e;
    if (poll_us < 0) {
        const char *v = getenv("V3DM$WorkerPoll");
        poll_us = v ? atoi(v) : 100;
        if (poll_us < 1)
            poll_us = 1;
    }
    pause = hz * (uint64_t) poll_us / 1000000;
    step = hz * 10 / 1000000;           /* the first check again after 10 us, then 20, 40... up to the pause */
    if (step > pause)
        step = pause;
    if (rel)
        left = *rel;
    else
        left = *abs > module_cs_ns() ? (uint64_t) (*abs - module_cs_ns()) : 0;
    end = left >= UINT64_MAX / hz ? UINT64_MAX : start + left / 1000 * hz / 1000000;
    for (;;) {
        uint64_t keep_rel = rel ? *rel : 0, now, next;
        int64_t keep_abs = abs ? *abs : 0;
        if (rel)
            *rel = 0;
        else
            *abs = 0;                   /* (in the past: a busy check) */
        e = module_ioctl(fd, request, arg, r);
        drm_riscos_gt.polls++;
        if (rel)
            *rel = keep_rel;
        else
            *abs = keep_abs;
        if (e || !is_timeout(*r))
            break;
        now = worker_ticks();
        if (now >= end)
            break;
        next = end - now < step ? end : now + step;
        while (worker_ticks() < next)
            ;
        if (step < pause)
            step = step * 2 < pause ? step * 2 : pause;
    }
    if (rel) {
        uint64_t used = (worker_ticks() - start) * 1000000 / hz * 1000;
        *rel = used < *rel ? *rel - used : 0;
    }
    return e;
}


/* ---- V3DM$Fences: V3DRender 0.59's published fences ----
   V3DRender keeps, in a dynamic area every task can read, the last job
   finished on each queue (done[q]) and, for this file, each syncobj's
   fence {seq, queue} and each BO's last job on each queue. A wait whose
   work is done is then answered here, in user mode, with no request: from
   an MWC worker a request goes to core 0 and waits for the task's turn
   there (a web browser's compositor: 150-250 ms a fence wait). Not done: the
   request is made as before, after a short spin on a worker. A finished
   job holds done[] until V3DRender has invalidated the caches for CPU-read
   buffers, except imports in the application slot: a file with one of
   those makes every request, as before.
   EtnaRender 0.15 on publishes the same way: done[0], the last job
   finished (etnaviv fences), and by handle - 1 each BO's last job and
   last job that wrote it. A buffer the CPU caches still needs its
   GEM_CPU_PREP (its caches), so only buffers known to be uncached
   (fences_uncached, by handle) are answered here.
   From the mwc branch this is what a thread on an MWC worker does unless
   V3DM$Fences is 0: a request from there takes the thread off its core,
   waits for core 0 and, in the desktop, for the program's turn. A wait
   not over is watched from the worker (fence_watch) instead of asked. */
static int fences_state;                /* 0: not asked; 1: on; -1: off */
static int fences_fd, fences_app_import;
static const volatile uint32_t *fences_done;
static const volatile uint64_t *fences_sync;
static const volatile uint8_t *fences_bo;
static uint32_t fences_nsync, fences_nbo, fences_bostride;
static unsigned long fences_answered, fences_spun, fences_asked;
static int fences_etna;                 /* EtnaRender's */
#define ETNA_HANDLES 4096
static uint32_t fences_uncached[ETNA_HANDLES / 32 + 1];

static void stats_fences(void)
{
    unsigned long n = __atomic_exchange_n(&worker_requests, 0, __ATOMIC_RELAXED);
    if (n)
        fprintf(stderr, "V3DM$Stats: %lu requests made from MWC workers (core 0 carried them out)\n", n);
    if (fences_state <= 0 || !(fences_answered + fences_spun + fences_asked))
        return;
    fprintf(stderr, "V3DM$Stats: fences: %lu waits answered in user mode (done), %lu watched from a worker, %lu asked"
            " of the GPU module (not done)\n", fences_answered, fences_spun, fences_asked);
    fences_answered = fences_spun = fences_asked = 0;
}

/* (20.3.5-30) Set up once, under a lock, and published with release
   ordering: a thread on another core that sees fences_state 1 also sees
   the pointers. Reset when the file is closed (drm_riscos_close). */
static pthread_mutex_t fences_lock = PTHREAD_MUTEX_INITIALIZER;

/* (20.3.5-32) the published fences mapped for fd: from 20.3.5-32 whenever
   V3DRender (0.59 on) offers them, so a GPU fence's {seq, queue} can be
   given out as V3DRender's own number (EGL_SYNC_GPU_FENCE_RISCOS, for
   RISC3D's IN_FENCE); waits are answered from them only with V3DM$Fences
   (fences_on) */
static int fences_mapped(int fd);

static int fences_on(int fd)
{
    if (!fences_want || (fences_want < 0 && !on_worker()) || !fences_mapped(fd))
        return 0;
    return fences_etna || !fences_app_import;   /* (EtnaRender: caches are GEM_CPU_PREP's, which is made) */
}

static int fences_mapped(int fd)
{
    int state = __atomic_load_n(&fences_state, __ATOMIC_ACQUIRE);
    if (!state) {
        pthread_mutex_lock(&fences_lock);
        if (!fences_state) {
        struct drm_riscos_fences f;
        int r = -1, now = -1;
        memset(&f, 0, sizeof f);
        int etna = !strcmp(device.name, "etnaviv");
        if (!fake && device.ioctl_swi && (etna || !strcmp(device.name, "v3d")) &&
            !module_ioctl(fd, DRM_IOCTL_RISCOS_FENCES, &f, &r) && r == 0 && f.version >= 1 && f.base) {
            const volatile uint8_t *b = (const volatile uint8_t *) (uintptr_t) f.base;
            fences_done = (const volatile uint32_t *) (b + f.done_offset);
            fences_sync = (const volatile uint64_t *) (b + f.syncobj_offset);
            fences_nsync = f.syncobj_count;
            fences_bo = b + f.bo_offset;
            fences_nbo = f.bo_count;
            fences_bostride = f.bo_stride;
            fences_etna = etna;
            fences_fd = fd;
            now = 1;
            if (fences_want > 0)
            fprintf(stderr, "riscos-mesa: V3DM$Fences 1: GPU waits answered from the GPU module's published fences"
                    " when done (%u syncobjs, %u buffers; V3DM$FenceSpin %d ms on MWC workers)%s\n",
                    (unsigned) fences_nsync, (unsigned) fences_nbo, fence_spin_ms,
                    fences_app_import && !etna ? "; but not for this program: it imported memory in its application slot" : "");
        } else if (fences_want > 0)
            fprintf(stderr, "riscos-mesa: V3DM$Fences 1: the GPU module has no published fences (V3DRender 0.59,"
                    " EtnaRender 0.15 or later), so not used\n");
        __atomic_store_n(&fences_state, now, __ATOMIC_RELEASE);
        }
        pthread_mutex_unlock(&fences_lock);
        state = __atomic_load_n(&fences_state, __ATOMIC_ACQUIRE);
    }
    return state > 0 && fd == fences_fd;
}

static void fences_forget(int fd)
{
    pthread_mutex_lock(&fences_lock);
    if (fences_state && (fd == fences_fd || fences_state < 0)) {
        __atomic_store_n(&fences_state, 0, __ATOMIC_RELEASE);
        fences_fd = 0;
        fences_done = NULL;
        fences_sync = NULL;
        fences_bo = NULL;
        fences_nsync = fences_nbo = 0;
        fences_etna = 0;
        memset(fences_uncached, 0, sizeof fences_uncached);
    }
    pthread_mutex_unlock(&fences_lock);
}

static int seq_done(uint32_t seq, uint32_t q)
{
    if (!seq)
        return 1;
    if (q > 7)
        return 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);    /* (DMB: the entry, then done[]) */
    int done = (int32_t) (fences_done[q] - seq) >= 0;
    /* (20.3.5-30) and a DMB after: the caller's reads of what the job
       wrote come after done[] was seen (a control dependency doesn't
       order loads on ARM) */
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return done;
}

int drm_riscos_fence_peek(int fd, uint32_t syncobj, uint32_t *seq, uint32_t *queue)
{
    uint64_t e;
    if (!fences_mapped(fd) || fences_etna || syncobj >= fences_nsync)
        return 0;
    e = __atomic_load_n(&fences_sync[syncobj], __ATOMIC_RELAXED);     /* (one LDRD: written with one STRD) */
    if (!((uint32_t) (e >> 32) & DRM_RISCOS_FENCE_HAS))
        return 0;
    *seq = (uint32_t) e;
    *queue = (uint32_t) (e >> 32) & 7;
    return 1;
}

/* a BO idle by its entry: 1 idle, 0 busy, -1 no entry */
static int bo_idle(uint32_t handle)
{
    const volatile uint32_t *last;
    uint32_t v[5];
    int q;
    if (fences_etna || !handle || handle >= fences_nbo)
        return -1;
    last = (const volatile uint32_t *) (fences_bo + (size_t) handle * fences_bostride);
    for (q = 0; q < 5; q++)
        v[q] = last[q];
    for (q = 0; q < 5; q++)
        if (!seq_done(v[q], (uint32_t) q))
            return 0;
    return 1;
}

/* EtnaRender's: the last job to use the buffer (write 0: to write it),
   done? 1, 0, or -1 (no entry) */
struct etna_bo_use { uint32_t handle; int written; };
static int etna_bo_done(const void *p)
{
    const struct etna_bo_use *u = p;
    const volatile uint32_t *e;
    if (!u->handle || u->handle > fences_nbo)
        return -1;
    e = (const volatile uint32_t *) (fences_bo + (size_t) (u->handle - 1) * fences_bostride);
    return seq_done(e[u->written ? 1 : 0], 0);
}

static int etna_uncached(uint32_t handle)
{
    return handle && handle < ETNA_HANDLES &&
           (__atomic_load_n(&fences_uncached[handle / 32], __ATOMIC_RELAXED) >> (handle & 31) & 1);
}

static void etna_note(uint32_t handle, int uncached)
{
    uint32_t bit = 1u << (handle & 31);
    if (!handle || handle >= ETNA_HANDLES)
        return;
    if (uncached)
        __atomic_fetch_or(&fences_uncached[handle / 32], bit, __ATOMIC_RELAXED);
    else
        __atomic_fetch_and(&fences_uncached[handle / 32], ~bit, __ATOMIC_RELAXED);
}

/* On a worker, until done() or timeout_ns (UINT64_MAX: for ever): 1 done,
   -1 not in the time, 0 ask the GPU module (not on a worker, or
   V3DM$FenceSpin 0, or it's taking so long that the module should look for
   a GPU that has stopped). For the first V3DM$FenceSpin ms (2) the thread
   looks every few microseconds and gives way to others waiting for its
   core (MWC_Yield: at once when there are none); then it sleeps between
   looks (MWC_FutexWait on a word nobody wakes, with a deadline), which
   leaves the core free and is up to about 1.2 ms late. */
#define WATCH_ASK_MS 200
static int fence_watch(int (*done)(const void *), const void *what, uint64_t timeout_ns)
{
    static int never;
    uint64_t hz, start, now, spin, end, ask;
    if (!fence_spin_ms || !on_worker())
        return 0;
    if (!timeout_ns) {
        /* (a busy check: answered from the entry, but the module is asked
           now and then, as it's what notices a stopped GPU) */
        static unsigned checks;
        return __atomic_add_fetch(&checks, 1, __ATOMIC_RELAXED) & 255 ? -1 : 0;
    }
    hz = worker_ticks_per_s();
    start = worker_ticks();
    spin = start + hz / 1000 * (uint64_t) fence_spin_ms;
    ask = start + hz / 1000 * WATCH_ASK_MS;
    end = timeout_ns / 1000 >= UINT64_MAX / 2 / hz ? UINT64_MAX : start + timeout_ns / 1000 * hz / 1000000;
    for (;;) {
        if (done(what) > 0) {
            __atomic_fetch_add(&fences_spun, 1, __ATOMIC_RELAXED);
            return 1;
        }
        now = worker_ticks();
        if (now >= end)
            return -1;
        if (now >= ask)
            return 0;
        if (now < spin) {
            uint64_t next = now + hz / 200000;          /* 5 us */
            _swix(mwc_base + 5, 0);                     /* MWC_Yield */
            while (worker_ticks() < next)
                ;
        } else {
            uint64_t until = now + hz / 2000;           /* 0.5 ms */
            if (until > end)
                until = end;
            _swix(mwc_base + 3, _INR(0, 3), &never, 0, (unsigned) until, (unsigned) (until >> 32));
        }
    }
}

struct seq_q { uint32_t seq, q; };
static int seq_q_done(const void *p)
{
    const struct seq_q *s = p;
    return seq_done(s->seq, s->q);
}

/* 1 done; -1 not in the time; 0 not known here: make the requests */
int drm_riscos_fence_wait(int fd, uint32_t seq, uint32_t queue, uint64_t timeout_ns)
{
    struct seq_q s;
    int d;
    if (!fences_on(fd))
        return 0;
    if (seq_done(seq, queue)) {
        fences_answered++;
        return 1;
    }
    s.seq = seq;
    s.q = queue;
    d = fence_watch(seq_q_done, &s, timeout_ns);
    if (!d)
        fences_asked++;
    return d;
}

struct sync_set { const uint32_t *h; uint32_t n; int any; };
/* 1 all (or, wait-any, one) of the syncobjs done; 0 not; -1 one has no entry */
static int syncobjs_done(const struct sync_set *w)
{
    uint32_t i, seq, q;
    int all = 1, one = 0;
    for (i = 0; i < w->n; i++) {
        if (w->h[i] >= fences_nsync)
            return -1;
        {
            uint64_t e = __atomic_load_n(&fences_sync[w->h[i]], __ATOMIC_RELAXED);
            if (!((uint32_t) (e >> 32) & DRM_RISCOS_FENCE_HAS))
                return -1;
            seq = (uint32_t) e;
            q = (uint32_t) (e >> 32) & 7;
        }
        if (seq_done(seq, q))
            one = 1;
        else
            all = 0;
    }
    return w->any ? one : all;
}
static int sync_set_done(const void *p)
{
    return syncobjs_done(p) > 0;
}
static int bo_done(const void *p)
{
    return bo_idle(*(const uint32_t *) p) > 0;
}

/* a wait answered here: 1 (r = 0); 0: make the request */
/* RISC3D 0.16's GPU calls (RISC3D_Present, _Reserve, _Import: client
   0.14's lib/r3d_gpu.h): the 'R' 4, 5 and 2 requests made through RISC3D
   with the program's context, so each driver answers them its own way
   (driver reasons 9-11). -ENOTTY (the driver doesn't offer it, or RISC3D
   0.15 or older doesn't know the SWI) is remembered for that call, and
   the request goes to the module's ioctl as before; so does anything the
   block can't say (a Vivante tiled source whose padded height isn't the
   one RISC3D's layout implies). V3DM$NoGPUCalls: the ioctls only, to
   compare. */
#define RISC3D_Present 0x5AF8A
#define RISC3D_Reserve 0x5AF8B
#define RISC3D_Import  0x5AF8C
#define RISC3D_Wait    0x5AF8D           /* (0.17) */
#define RISC3D_GPUCaps 0x5AF8E           /* (0.17) */
#define R3D_PRESENT_FENCE_FLAG 16u      /* (0.17) a fence for RISC3D_Wait in the block's fence */
struct r3d_present_block {              /* r3d_gpu.h's struct r3d_present */
    uint32_t size, handle, format, layout, pitch, width, height, flags;
    uint32_t scaled_width, scaled_height, rect_count;
    const void *rects;
    uint32_t in_sync, out_sync, pitch2, fence;
};
#define DRM_IOCTL_RISCOS_PRESENT_FENCE \
  _IOC (_IOC_READ | _IOC_WRITE, DRM_RISCOS_BASE, 0x04, sizeof (struct drm_riscos_present))
static int gpu_calls_off = -1;          /* V3DM$NoGPUCalls */
static unsigned gpu_calls_missing;      /* 1 present, 2 reserve, 4 import: -ENOTTY */

/* the SWI's answer: 0 or a negative errno; an error (unknown SWI, or not a
   RISC3D context) as -ENOTTY / -EBADF */
static int gpu_swi(int swi, int r1, int r2, int r3, int *o1, int *o2)
{
    int r0 = program_context, a = 0, b = 0;
    _kernel_oserror *e;
    worker_request();
    e = _swix(swi, _INR(0, 3) | _OUT(0) | _OUTR(1, 2), r0, r1, r2, r3, &r0, &a, &b);
    if (e)
        return e->errnum == 0x823D02 ? -9 : -25;
    if (o1) *o1 = a;
    if (o2) *o2 = b;
    return r0;
}

/* 1 if answered through RISC3D (*r its result), 0 for the ioctl */
static int gpu_call(int fd, unsigned long request, void *arg, int *r)
{
    int which = request == DRM_IOCTL_RISCOS_PRESENT || request == DRM_IOCTL_RISCOS_PRESENT_SCALED ||
                request == DRM_IOCTL_RISCOS_PRESENT_FENCE ? 1 :
                request == DRM_IOCTL_RISCOS_RESERVE ? 2 :
                request == DRM_IOCTL_RISCOS_IMPORT_MEMORY ? 4 : 0;
    int e;
    if (!which || fd != program_file || !program_context || (gpu_calls_missing & which))
        return 0;
    if (gpu_calls_off < 0)
        gpu_calls_off = getenv("V3DM$NoGPUCalls") != NULL;
    if (gpu_calls_off)
        return 0;
    if (which == 1) {
        struct drm_riscos_present *p = arg;
        struct r3d_present_block b;
        unsigned src = p->flags & (DRM_RISCOS_PRESENT_SRC_UIF | DRM_RISCOS_PRESENT_SRC_UIF_XOR | 0x700u);
        int fence_back = request == DRM_IOCTL_RISCOS_PRESENT_FENCE;
        memset(&b, 0, sizeof b);
        b.size = sizeof b;
        b.handle = p->handle;
        b.format = p->format;
        b.pitch = p->uif_height_or_stride;
        b.width = p->width;
        b.height = p->height;
        switch (src) {
        case 0: b.layout = 0; break;
        case DRM_RISCOS_PRESENT_SRC_UIF: b.layout = 1; break;
        case DRM_RISCOS_PRESENT_SRC_UIF | DRM_RISCOS_PRESENT_SRC_UIF_XOR: b.layout = 2; break;
        case 0x100u:                    /* Vivante 4x4 tiled: RISC3D implies Mesa's padding */
            if (p->pad != ((p->height + 3) & ~3u)) return 0;
            b.layout = 5; break;
        case 0x200u:                    /* 64x64 supertiled */
            if (p->pad != ((p->height + 63) & ~63u)) return 0;
            b.layout = 6; break;
        case 0x500u: case 0x600u:       /* split between two pixel pipes: pipe 1's half */
            b.layout = src == 0x500u ? 7 : 8;
            b.pitch2 = p->uif_height_or_stride * (p->pad / 2);
            if (!b.pitch2) return 0;
            break;
        default:
            return 0;
        }
        if ((p->flags & 0xffu) & ~(DRM_RISCOS_PRESENT_SRC_UIF | DRM_RISCOS_PRESENT_SRC_UIF_XOR |
                                     DRM_RISCOS_PRESENT_VSYNC | DRM_RISCOS_PRESENT_SCALE | DRM_RISCOS_PRESENT_LINEAR))
            return 0;
        b.flags = (p->flags & DRM_RISCOS_PRESENT_VSYNC ? 1u : 0) |
                  (p->flags & DRM_RISCOS_PRESENT_SCALE ? 2u : 0) |
                  (p->flags & DRM_RISCOS_PRESENT_LINEAR ? 4u : 0);
        if (request != DRM_IOCTL_RISCOS_PRESENT) {
            b.scaled_width = p->scaled_width;
            b.scaled_height = p->scaled_height;
        }
        b.rect_count = p->rect_count;
        b.rects = (const void *) (uintptr_t) p->rects;
        b.in_sync = p->in_sync;
        b.out_sync = fence_back ? 0 : p->out_sync;      /* (etnaviv: no sync objects, the fence) */
        if (fence_back) {               /* (RISC3D 0.17: the fence asked for, where the driver takes the flag) */
            struct drm_riscos_gpu_caps c;
            if (drm_riscos_gpu_caps(&c) && (c.present_flags & R3D_PRESENT_FENCE_FLAG))
                b.flags |= R3D_PRESENT_FENCE_FLAG;
        }
        e = gpu_swi(RISC3D_Present, (int) &b, 0, 0, NULL, NULL);
        /* (RISC3D 0.17) -ESTALE: the screen changed since this file's last
           present, and this one wasn't drawn; the driver has taken note of
           the new screen, so the same present again draws */
        if (e == -116 && b.rect_count) {
            b.fence = 0;
            e = gpu_swi(RISC3D_Present, (int) &b, 0, 0, NULL, NULL);
        }
        if (e == -25) {
            gpu_calls_missing |= 1;
            return 0;
        }
        if (fence_back)
            p->out_sync = b.fence;
    } else if (which == 2) {
        struct drm_riscos_reserve *v = arg;
        int kb = 0;
        if (v->bytes > 0xffffffffull)
            return 0;
        e = gpu_swi(RISC3D_Reserve, (int) (uint32_t) v->bytes, (int) v->flags, 0, &kb, NULL);
        if (e == -25) {
            gpu_calls_missing |= 2;
            return 0;
        }
        if (!e)
            v->ready_kb = (uint32_t) kb;
    } else {
        struct drm_riscos_import_memory *im = arg;
        int h = 0, a = 0;
        e = gpu_swi(RISC3D_Import, (int) (uintptr_t) im->address, (int) im->size, (int) im->flags, &h, &a);
        if (e == -25) {
            gpu_calls_missing |= 4;
            return 0;
        }
        if (!e) {
            im->handle = (uint32_t) h;
            im->offset = (uint32_t) a;
        }
    }
    *r = e;
    return 1;
}

/* (20.3.5-32) RISC3D 0.17's GPUCaps, asked once for the program's context */
static struct drm_riscos_gpu_caps caps;
static int caps_state;                  /* 0 not asked; 1 got; -1 none */
static int caps_context;

int drm_riscos_gpu_caps(struct drm_riscos_gpu_caps *c)
{
    if (fake > 0 || !program_context) {
        memset(c, 0, sizeof *c);
        return 0;
    }
    if (caps_context != program_context) {
        caps_context = program_context;
        caps_state = 0;
    }
    if (!caps_state) {
        struct drm_riscos_gpu_caps got;     /* (asked again by drm_riscos_present_yuv: never half filled) */
        uint32_t buf[10];
        int filled = 0, e;
        if (gpu_calls_off < 0)
            gpu_calls_off = getenv("V3DM$NoGPUCalls") != NULL;
        memset(buf, 0, sizeof buf);
        e = gpu_calls_off ? -25 : gpu_swi(RISC3D_GPUCaps, (int) buf, (int) sizeof buf, 0, NULL, &filled);
        memset(&got, 0, sizeof got);
        if (e || filled < 8) {
            caps = got;
            caps_state = -1;
        } else {
            if (filled > (int) sizeof buf)
                filled = (int) sizeof buf;
            memset((char *) buf + (filled & ~3), 0, sizeof buf - (size_t) (filled & ~3));
            got.size = (uint32_t) filled;
            got.layouts = buf[1];
            got.formats = buf[2];
            got.present_flags = buf[3];
            got.align_x = (uint16_t) (buf[4] & 0xffff);
            got.align_y = (uint16_t) (buf[4] >> 16);
            got.src_rows = buf[5];
            got.src_pitch_align = buf[6];
            got.page = buf[7];
            got.features = buf[8];
            got.max_rects = filled >= 40 ? buf[9] : 256;
            caps = got;
            caps_state = 1;
        }
        if (trace) {
            if (caps_state > 0)
                fprintf(stderr, "drm: RISC3D_GPUCaps: %u bytes: layouts %#x, formats %#x, present flags %#x, grid %ux%u, "
                        "source rows %u, pitch %u, page %u, features %#x, at most %u rectangles\n", caps.size,
                        caps.layouts, caps.formats, caps.present_flags, caps.align_x, caps.align_y, caps.src_rows,
                        caps.src_pitch_align, caps.page, caps.features, caps.max_rects);
            else
                fprintf(stderr, "drm: RISC3D_GPUCaps: not offered (%d): RISC3D 0.16's rules\n", e);
        }
    }
    *c = caps;
    return caps_state > 0;
}

/* (20.3.5-32) RISC3D client 0.17's YUV present: the 64-byte block and
   the U (or UV) and V planes' offsets */
struct r3d_present_yuv_block {
    struct r3d_present_block p;         /* p.size 72 */
    uint32_t plane1, plane2;
};
#define R3D_FMT_I420_FOURCC 0x32315559u /* 'YU12' */
#define R3D_FMT_NV12_FOURCC 0x3231564Eu /* 'NV12' */
#define R3D_CAPS_FMT_I420_BIT 32u
#define R3D_CAPS_FMT_NV12_BIT 64u

int drm_riscos_present_yuv(const struct drm_riscos_present_yuv *y, uint32_t *fence)
{
    struct r3d_present_yuv_block b;
    struct drm_riscos_gpu_caps c;
    double t0 = 0;
    uint32_t bit;
    int e;
    *fence = 0;
    if (fake > 0 || !program_context)
        return -ENOTTY;
    if (gpu_calls_off < 0)
        gpu_calls_off = getenv("V3DM$NoGPUCalls") != NULL;
    if (gpu_calls_off || !drm_riscos_gpu_caps(&c))
        return -ENOTTY;
    bit = y->format == R3D_FMT_NV12_FOURCC ? R3D_CAPS_FMT_NV12_BIT : R3D_CAPS_FMT_I420_BIT;
    if (!(c.formats & bit)) {           /* (the 2D setting may have been turned on since: asked again) */
        caps_state = 0;
        if (!drm_riscos_gpu_caps(&c))
            return -ENOTTY;
    }
    if (!(c.formats & bit))
        return -ENODEV;                 /* (not now: the 2D setting off, or Turbo Graphics has the core) */
    memset(&b, 0, sizeof b);
    b.p.size = sizeof b;
    b.p.handle = y->handle;
    b.p.format = y->format;
    b.p.layout = 0;
    b.p.pitch = y->y_pitch;
    b.p.pitch2 = y->c_pitch;
    b.p.width = y->width;
    b.p.height = y->height;
    b.p.flags = y->flags & ~(uint32_t) R3D_PRESENT_FENCE_FLAG;
    if (c.present_flags & R3D_PRESENT_FENCE_FLAG)
        b.p.flags |= R3D_PRESENT_FENCE_FLAG;
    b.p.scaled_width = y->scaled_width;
    b.p.scaled_height = y->scaled_height;
    b.p.rect_count = y->rect_count;
    b.p.rects = y->rects;
    b.plane1 = y->plane1;
    b.plane2 = y->plane2;
    if (stats)
        t0 = stats_now();
    e = gpu_swi(RISC3D_Present, (int) &b, 0, 0, (int *) fence, NULL);
    if (e == -116 && b.p.rect_count) {  /* (-ESTALE: the screen changed; the driver has noted it) */
        b.p.fence = 0;
        e = gpu_swi(RISC3D_Present, (int) &b, 0, 0, (int *) fence, NULL);
    }
    if (stats)
        stats_note(-1, STATS_YUV_PRESENT, NULL, e, stats_now() - t0);
    if (e == -25)
        return -ENOTTY;
    if (!e && b.p.fence)
        *fence = b.p.fence;
    return e < 0 ? -from_linux_errno(-e) : e;
}

int drm_riscos_present_wait(uint32_t fence, uint64_t timeout_ns)
{
    struct drm_riscos_gpu_caps c;
    uint64_t start;
    double t0 = 0;
    int cs, e;
    if (!fence)
        return 0;
    /* (EtnaRender's: an etnaviv fence, published after the present's edges
       are on the screen) */
    if (!strcmp(device.name, "etnaviv") && fences_on(program_file)) {
        int d = drm_riscos_fence_wait(program_file, fence, 0, timeout_ns);
        if (d)
            return d > 0 ? 0 : -ETIMEDOUT;
    }
    if (!drm_riscos_gpu_caps(&c) || !(c.features & DRM_RISCOS_CAPS_FENCE_WAIT))
        return -ENOTTY;
    start = (uint64_t) drm_riscos_now_ns();
    cs = timeout_ns == ~(uint64_t) 0 || timeout_ns / 10000000u >= 0x7fffffffu ? -1
         : (int) ((timeout_ns + 9999999u) / 10000000u);
    if (stats)
        t0 = stats_now();
    /* (-EINTR: Escape, or a nested wait the driver can't block in: ask
       again, for what is left of the time) */
    while ((e = gpu_swi(RISC3D_Wait, (int) fence, cs, 0, NULL, NULL)) == -4)
        if (cs >= 0) {
            uint64_t gone = (uint64_t) drm_riscos_now_ns() - start;
            if (gone >= timeout_ns) {
                e = -110;               /* (Linux's ETIMEDOUT) */
                break;
            }
            cs = (int) ((timeout_ns - gone + 9999999u) / 10000000u);
        }
    if (stats)
        stats_note(-1, STATS_RISC3D_WAIT, NULL, e, stats_now() - t0);
    if (e == -25)
        return -ENOTTY;
    return e < 0 ? -from_linux_errno(-e) : 0;
}

/* a wait's answer from fence_watch: 1 with *r set, or 0 to make the request */
static int watched(int d, int *r, int late)
{
    if (!d) {
        fences_asked++;
        return 0;
    }
    *r = d > 0 ? 0 : late;
    return 1;
}

/* (ns left until an absolute time on the modules' clock; only on a worker,
   where MWC answers OS_ReadMonotonicTime) */
static uint64_t ns_until(int64_t deadline)
{
    int64_t now;
    if (deadline == INT64_MAX)
        return UINT64_MAX;
    now = deadline > 0 ? module_cs_ns() : 0;
    return deadline > now ? (uint64_t) (deadline - now) : 0;
}

static int etna_answer(unsigned long request, void *arg, int *r)
{
    if (request == DRM_IOCTL_ETNAVIV_WAIT_FENCE) {
        struct drm_etnaviv_wait_fence *w = arg;
        struct seq_q s = { w->fence, 0 };
        int now = w->flags & ETNA_WAIT_NONBLOCK;
        if (w->pipe || (w->flags & ~(uint32_t) ETNA_WAIT_NONBLOCK))
            return 0;
        if (seq_q_done(&s)) {
            fences_answered++;
            *r = 0;
            return 1;
        }
        return watched(fence_watch(seq_q_done, &s, now ? 0 :
                                   ns_until(w->timeout.tv_sec > INT64_MAX / 1000000000 - 1 ? INT64_MAX :
                                            w->timeout.tv_sec * 1000000000 + w->timeout.tv_nsec)),
                       r, now ? -16 : -110);        /* EBUSY, ETIMEDOUT */
    }
    if (request == DRM_IOCTL_ETNAVIV_GEM_CPU_FINI) {
        struct drm_etnaviv_gem_cpu_fini *f = arg;
        if (f->flags || !etna_uncached(f->handle))
            return 0;
        __asm__ volatile("dsb sy" ::: "memory");    /* (EtnaRender does nothing for an uncached buffer) */
        *r = 0;
        return 1;
    }
    if (request == DRM_IOCTL_ETNAVIV_GEM_CPU_PREP) {
        struct drm_etnaviv_gem_cpu_prep *p = arg;
        struct etna_bo_use u = { p->handle, !(p->op & ETNA_PREP_WRITE) };
        int now = p->op & ETNA_PREP_NOSYNC, d = etna_bo_done(&u);
        if (d < 0)
            return 0;
        if (!d) {
            d = fence_watch(etna_bo_done, &u, now ? 0 :
                            ns_until(p->timeout.tv_sec > INT64_MAX / 1000000000 - 1 ? INT64_MAX :
                                     p->timeout.tv_sec * 1000000000 + p->timeout.tv_nsec));
            if (d <= 0)
                return watched(d, r, now ? -16 : -110);
        } else
            fences_answered++;
        if (!etna_uncached(p->handle))
            return 0;                   /* done: the request now only sees to the caches */
        *r = 0;
        return 1;
    }
    return 0;
}

static int fences_answer(int fd, unsigned long request, void *arg, int *r)
{
    if (fences_want && !strcmp(device.name, "etnaviv") &&
        (request == DRM_IOCTL_ETNAVIV_WAIT_FENCE || request == DRM_IOCTL_ETNAVIV_GEM_CPU_PREP ||
         request == DRM_IOCTL_ETNAVIV_GEM_CPU_FINI))
        return fences_on(fd) ? etna_answer(request, arg, r) : 0;
    if (request == DRM_IOCTL_SYNCOBJ_WAIT && fences_on(fd)) {
        struct drm_syncobj_wait *w = arg;
        struct sync_set set;
        int d;
        if (!w->count_handles || (w->flags & ~(uint32_t) DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL))
            return 0;
        set.h = (const uint32_t *) (uintptr_t) w->handles;
        set.n = w->count_handles;
        set.any = !(w->flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL) && w->count_handles > 1;
        d = syncobjs_done(&set);
        if (d < 0)
            return 0;
        if (d)
            fences_answered++;
        else {
            if (!on_worker()) {
                fences_asked++;
                return 0;
            }
            d = fence_watch(sync_set_done, &set, ns_until(w->timeout_nsec));
            if (d <= 0)
                return watched(d, r, -62);      /* ETIME */
        }
        w->first_signaled = 0;
        *r = 0;
        return 1;
    }
    if (request == DRM_IOCTL_V3D_WAIT_BO && !strcmp(device.name, "v3d") && fences_on(fd)) {
        struct drm_v3d_wait_bo *w = arg;
        int d = bo_idle(w->handle);
        if (d < 0)
            return 0;
        if (d) {
            fences_answered++;
            *r = 0;
            return 1;
        }
        return watched(fence_watch(bo_done, &w->handle, w->timeout_ns), r, -62);
    }
    return 0;
}

static _kernel_oserror *ioctl_maybe_sliced(int fd, unsigned long request, void *arg, int *r)
{
    if (polls_waits()) {
        const char *n = device.name;
        if (request == DRM_IOCTL_SYNCOBJ_WAIT)
            return poll_wait(fd, request, arg, r, NULL, (int64_t *) &((struct drm_syncobj_wait *) arg)->timeout_nsec);
        if (!strcmp(n, "v3d") && request == DRM_IOCTL_V3D_WAIT_BO)
            return poll_wait(fd, request, arg, r, (uint64_t *) &((struct drm_v3d_wait_bo *) arg)->timeout_ns, NULL);
        if (!strcmp(n, "vc4") && request == DRM_IOCTL_VC4_WAIT_SEQNO)
            return poll_wait(fd, request, arg, r, (uint64_t *) &((struct drm_vc4_wait_seqno *) arg)->timeout_ns, NULL);
        if (!strcmp(n, "vc4") && request == DRM_IOCTL_VC4_WAIT_BO)
            return poll_wait(fd, request, arg, r, (uint64_t *) &((struct drm_vc4_wait_bo *) arg)->timeout_ns, NULL);
    }
    if (wait_slice_ms < 0) {
        const char *v = getenv("V3DM$WaitSlice");
        wait_slice_ms = v ? atoi(v) : 2;
        if (wait_slice_ms < 0)
            wait_slice_ms = 0;
    }
    if (wait_slice_ms) {
        const char *n = device.name;
        if (request == DRM_IOCTL_SYNCOBJ_WAIT) {
            struct drm_syncobj_wait *a = arg;
            return wait_absolute(fd, request, arg, (int64_t *) &a->timeout_nsec, r);
        }
        if (!strcmp(n, "v3d") && request == DRM_IOCTL_V3D_WAIT_BO)
            return wait_relative(fd, request, arg, (uint64_t *) &((struct drm_v3d_wait_bo *) arg)->timeout_ns, r);
        if (!strcmp(n, "vc4") && request == DRM_IOCTL_VC4_WAIT_SEQNO)
            return wait_relative(fd, request, arg, (uint64_t *) &((struct drm_vc4_wait_seqno *) arg)->timeout_ns, r);
        if (!strcmp(n, "vc4") && request == DRM_IOCTL_VC4_WAIT_BO)
            return wait_relative(fd, request, arg, (uint64_t *) &((struct drm_vc4_wait_bo *) arg)->timeout_ns, r);
        /* (20.3.5-30) panfrost's WAIT_BO: an absolute deadline already on
           the module's clock (PanRender: Mesa's panfrost only ever asks 0,
           look, or INT64_MAX, for ever), in slices as SYNCOBJ_WAIT */
        if (!strcmp(n, "panfrost") && request == DRM_IOCTL_PANFROST_WAIT_BO) {
            struct drm_panfrost_wait_bo *a = arg;
            if (a->timeout_ns > 0)
                return wait_absolute(fd, request, arg, (int64_t *) &a->timeout_ns, r);
        }
        if (!strcmp(n, "etnaviv")) {
            struct drm_etnaviv_timespec *ts = NULL;
            if (request == DRM_IOCTL_ETNAVIV_WAIT_FENCE) {
                struct drm_etnaviv_wait_fence *a = arg;
                if (!(a->flags & ETNA_WAIT_NONBLOCK))
                    ts = &a->timeout;
            } else if (request == DRM_IOCTL_ETNAVIV_GEM_WAIT) {
                struct drm_etnaviv_gem_wait *a = arg;
                if (!(a->flags & ETNA_WAIT_NONBLOCK))
                    ts = &a->timeout;
            } else if (request == DRM_IOCTL_ETNAVIV_GEM_CPU_PREP) {
                ts = &((struct drm_etnaviv_gem_cpu_prep *) arg)->timeout;
            }
            if (ts) {
                int64_t dl = ts->tv_sec > INT64_MAX / 1000000000 - 1 ? INT64_MAX
                             : ts->tv_sec * 1000000000 + ts->tv_nsec;
                struct drm_etnaviv_timespec keep = *ts;
                _kernel_oserror *e;
                int64_t deadline = dl;
                for (;;) {
                    int64_t next = module_cs_ns() + 10000000;
                    if (deadline <= next)
                        break;
                    ts->tv_sec = next / 1000000000;
                    ts->tv_nsec = next % 1000000000;
                    e = module_ioctl(fd, request, arg, r);
                    *ts = keep;
                    if (e || !is_timeout(*r))
                        return e;
                }
                return module_ioctl(fd, request, arg, r);
            }
        }
    }
    return module_ioctl(fd, request, arg, r);
}

int drmIoctl(int fd, unsigned long request, void *arg)
{
    int r = 0;
    _kernel_oserror *e = NULL;
    double t0 = 0;
    if (closed_at_exit)
        return 0;                               /* (exiting: see close_at_exit) */
    modes();
    if (request == DRM_IOCTL_GEM_CLOSE) /* (before: the number may be another thread's the moment it's closed) */
        etna_note(((const struct drm_gem_close *) arg)->handle, 0);
    drm_riscos_dump_before(request, arg);
    if (stats)
        t0 = stats_now();
    if (refuse_after >= 0 && (request == DRM_IOCTL_V3D_CREATE_BO || request == DRM_IOCTL_ETNAVIV_GEM_NEW) &&
        refuse_after-- == 0) {
        refuse_after = 0;               /* (and every one after) */
        r = -12;                        /* ENOMEM, in Linux's numbers as a module's are */
    } else if (fake)
        r = drm_riscos_fake_ioctl(request, arg);
    else if (!device.ioctl_swi)
        r = -ENODEV;
    else if (fences_answer(fd, request, arg, &r))
        ;                               /* (V3DM$Fences: done, answered in user mode) */
    else if (gpu_call(fd, request, arg, &r)) {
        /* (RISC3D 0.16's GPU calls; 20.3.5-30: EINTR and EAGAIN made again,
           as the requests below are) */
        while (r == -4 || r == -11)
            gpu_call(fd, request, arg, &r);
    }
    else {
        /* As Linux's libdrm: a request answered EINTR or EAGAIN is made
           again with the same arguments. A GPU module's wait answers EINTR
           when UnixLib claims its OS_UpCall 6 to run the program's other
           threads (planned: UnixLib after rc10); absolute deadlines are
           unchanged and relative timeouts already counted down, so the
           request carries on where it stopped. V3DM$Stats counts it once. */
        int gt = polls_waits();
        unsigned long long g0 = gt ? drm_riscos_now_ns() : 0;
        int kind = 3;
        if (gt) {
            if (request == DRM_IOCTL_V3D_WAIT_BO && !strcmp(device.name, "v3d"))
                kind = ((struct drm_v3d_wait_bo *) arg)->timeout_ns ? 1 : 0;
            else if (request == DRM_IOCTL_SYNCOBJ_WAIT)
                kind = 1;
            else if (request == DRM_IOCTL_V3D_SUBMIT_CL && !strcmp(device.name, "v3d"))
                kind = 2;
            else if (request == DRM_IOCTL_ETNAVIV_GEM_CPU_PREP)
                kind = ((struct drm_etnaviv_gem_cpu_prep *) arg)->op & ETNA_PREP_NOSYNC ? 0 : 1;
            else if (request == DRM_IOCTL_ETNAVIV_WAIT_FENCE)
                kind = 1;
            else if (request == DRM_IOCTL_ETNAVIV_GEM_SUBMIT)
                kind = 2;
        }
        do
            e = ioctl_maybe_sliced(fd, request, arg, &r);
        while (!e && (r == -4 || r == -11));    /* EINTR, EAGAIN (Linux's) */
        if (gt) {
            unsigned long long t = drm_riscos_now_ns() - g0;
            drm_riscos_gt.req_ns[kind] += t;
            drm_riscos_gt.req_n[kind]++;
            if (kind == 1) {
                const char *w = wait_what ? wait_what : "?";
                int i;
                for (i = 0; i < 8; i++)
                    if (drm_riscos_gt.why[i].what == w || !drm_riscos_gt.why[i].what || i == 7) {
                        if (!drm_riscos_gt.why[i].what)
                            drm_riscos_gt.why[i].what = w;
                        drm_riscos_gt.why[i].n++;
                        drm_riscos_gt.why[i].ns += t;
                        break;
                    }
            }
        }
        wait_what = NULL;
    }
    if (!e && !r && request == DRM_IOCTL_RISCOS_IMPORT_MEMORY &&
        ((const struct drm_riscos_import_memory *) arg)->address < 0x20000000u && !fences_app_import) {
        fences_app_import = 1;          /* (V3DM$Fences: V3DRender doesn't hold done[] for these) */
        if (fences_state > 0 && fences_want > 0 && !fences_etna)
            fprintf(stderr, "riscos-mesa: V3DM$Fences: memory imported in the application slot, so GPU waits are"
                    " asked of V3DRender from now on\n");
    }
    if (!e && !r && !fake && !strcmp(device.name, "etnaviv")) {
        if (request == DRM_IOCTL_ETNAVIV_GEM_NEW) {
            const struct drm_etnaviv_gem_new *g = arg;
            etna_note(g->handle, !(g->flags & ETNA_BO_CACHED));
        }
    }
    if (!e)
        drm_riscos_dump_after(request, arg, r);
    if (stats)
        stats_note(fd, request, arg, e ? -1 : r, stats_now() - t0);
    if (trace) {
        fprintf(stderr, "drm: file %d request %08lx (type %c nr &%02lX size %lu) -> %d%s\n", fd, request,
                (int) ((request >> 8) & 0xff), request & 0xff, (request >> 16) & 0x3fff, r,
                e ? " (SWI error)" : "");
        if (request == DRM_IOCTL_RISCOS_IMPORT_MEMORY) {
            const struct drm_riscos_import_memory *im = arg;
            fprintf(stderr, "drm:   import %08x size %u%s -> handle %u, GPU address %08x\n",
                    (unsigned) im->address, im->size,
                    im->flags & DRM_RISCOS_IMPORT_UNCACHED ? " (uncached)" : "", im->handle, im->offset);
        }
    }
    if (e) {
        errno = EBADF;
        return -1;
    }
    if (r < 0) {
        errno = from_linux_errno(-r);           /* (the stand-in answers in Linux's too) */
        return -1;
    }
    return 0;
}

/* (etnaviv's: as libdrm's, the direction in the request as Linux's
   DRM_IOW/DRM_IOR give it) */
int drmCommandWrite(int fd, unsigned long index, void *data, unsigned long size)
{
    unsigned long request = DRM_IOC(DRM_IOC_WRITE, DRM_IOCTL_BASE, DRM_COMMAND_BASE + index, size);
    return drmIoctl(fd, request, data) ? -errno : 0;
}

int drmCommandRead(int fd, unsigned long index, void *data, unsigned long size)
{
    unsigned long request = DRM_IOC(DRM_IOC_READ, DRM_IOCTL_BASE, DRM_COMMAND_BASE + index, size);
    return drmIoctl(fd, request, data) ? -errno : 0;
}

int drmCommandNone(int fd, unsigned long index)
{
    unsigned long request = DRM_IO(DRM_COMMAND_BASE + index);
    return drmIoctl(fd, request, NULL) ? -errno : 0;
}

int drmCommandWriteRead(int fd, unsigned long index, void *data, unsigned long size)
{
    unsigned long request = DRM_IOC(DRM_IOC_READ | DRM_IOC_WRITE, DRM_IOCTL_BASE,
                                    DRM_COMMAND_BASE + index, size);
    return drmIoctl(fd, request, data) ? -errno : 0;
}

int drmGetCap(int fd, uint64_t capability, uint64_t *value)
{
    struct drm_get_cap cap;
    memset(&cap, 0, sizeof cap);
    cap.capability = capability;
    if (drmIoctl(fd, DRM_IOCTL_GET_CAP, &cap))
        return -errno;
    *value = cap.value;
    return 0;
}

/* The module's DRM_IOCTL_VERSION (as libdrm asks it: the lengths first,
   then the strings); if it doesn't answer, version 1.0 of the device's
   name. (Some of Mesa's drivers choose features by the minor version.) */
static char *version_string(char *p, size_t len)
{
    char *s = malloc(len + 1);
    if (s) {
        memcpy(s, p ? p : "", p ? len : 0);
        s[p ? len : 0] = 0;
    }
    return s;
}

drmVersionPtr drmGetVersion(int fd)
{
    struct drm_version q;
    drmVersionPtr v = calloc(1, sizeof *v);
    char *name = NULL, *date = NULL, *desc = NULL;
    if (!v)
        return NULL;
    find_device();
    memset(&q, 0, sizeof q);
    if (drmIoctl(fd, DRM_IOCTL_VERSION, &q) == 0 && q.name_len > 0 && q.name_len < 64 &&
        q.date_len < 64 && q.desc_len < 256) {
        q.name = name = calloc(1, q.name_len + 1);
        q.date = date = calloc(1, q.date_len + 1);
        q.desc = desc = calloc(1, q.desc_len + 1);
        if (name && date && desc && drmIoctl(fd, DRM_IOCTL_VERSION, &q) == 0) {
            v->version_major = q.version_major;
            v->version_minor = q.version_minor;
            v->version_patchlevel = q.version_patchlevel;
            v->name = version_string(name, q.name_len);
            v->date = version_string(date, q.date_len);
            v->desc = version_string(desc, q.desc_len);
        }
        free(name);
        free(date);
        free(desc);
    }
    if (!v->name) {
        free(v->date);
        free(v->desc);
        v->version_major = 1;
        v->version_minor = v->version_patchlevel = 0;
        v->name = version_string(device.name, strlen(device.name));
        v->date = version_string("20260515", 8);
        v->desc = version_string("RISC OS", 7);
    }
    if (!v->name || !v->date || !v->desc) {
        drmFreeVersion(v);
        return NULL;
    }
    v->name_len = (int) strlen(v->name);
    v->date_len = (int) strlen(v->date);
    v->desc_len = (int) strlen(v->desc);
    return v;
}

void drmFreeVersion(drmVersionPtr v)
{
    if (!v)
        return;
    free(v->name);
    free(v->date);
    free(v->desc);
    free(v);
}

/* ---- sync objects ---- */

/* (20.3.5-30: panfrost's kmod) as libdrm's: GEM_CLOSE */
int drmCloseBufferHandle(int fd, uint32_t handle)
{
    struct drm_gem_close c;
    memset(&c, 0, sizeof c);
    c.handle = handle;
    return drmIoctl(fd, DRM_IOCTL_GEM_CLOSE, &c);
}

int drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle)
{
    struct drm_syncobj_create a;
    memset(&a, 0, sizeof a);
    a.flags = flags;
    if (drmIoctl(fd, DRM_IOCTL_SYNCOBJ_CREATE, &a))
        return -errno;
    *handle = a.handle;
    return 0;
}

int drmSyncobjDestroy(int fd, uint32_t handle)
{
    struct drm_syncobj_destroy a;
    memset(&a, 0, sizeof a);
    a.handle = handle;
    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_DESTROY, &a) ? -errno : 0;
}

int drmSyncobjHandleToFD(int fd, uint32_t handle, int *obj_fd)
{
    (void) fd; (void) handle; (void) obj_fd;
    return -EINVAL;         /* sync objects can't be shared between programs */
}

int drmSyncobjFDToHandle(int fd, int obj_fd, uint32_t *handle)
{
    (void) fd; (void) obj_fd; (void) handle;
    return -EINVAL;
}

int drmSyncobjImportSyncFile(int fd, uint32_t handle, int sync_file_fd)
{
    struct drm_syncobj_handle a;
    memset(&a, 0, sizeof a);
    a.handle = handle;
    a.fd = sync_file_fd;
    a.flags = DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE;
    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE, &a) ? -errno : 0;
}

int drmSyncobjExportSyncFile(int fd, uint32_t handle, int *sync_file_fd)
{
    struct drm_syncobj_handle a;
    memset(&a, 0, sizeof a);
    a.handle = handle;
    a.fd = -1;
    a.flags = DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE;
    if (drmIoctl(fd, DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD, &a))
        return -errno;
    *sync_file_fd = a.fd;
    return 0;
}

void drm_riscos_deadline_after(uint64_t ns, int64_t *sec, int64_t *nsec)
{
    unsigned int cs = 0;
    uint64_t t;
    _swix(OS_ReadMonotonicTime, _OUT(0), &cs);
    t = (uint64_t) cs * 10000000u;
    t = ns > UINT64_MAX / 2 - t ? UINT64_MAX / 2 : t + ns;
    *sec = (int64_t) (t / 1000000000u);
    *nsec = (int64_t) (t % 1000000000u);
}

/* Mesa's deadline (CLOCK_MONOTONIC, ns) on the modules' clock */
static int64_t to_module_clock(int64_t deadline)
{
    struct timespec ts;
    unsigned int cs = 0;
    int64_t mono_now, ours_now;
    if (deadline == INT64_MAX || deadline < 0)
        return deadline < 0 ? 0 : INT64_MAX;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    mono_now = (int64_t) ts.tv_sec * 1000000000 + ts.tv_nsec;
    _swix(OS_ReadMonotonicTime, _OUT(0), &cs);
    ours_now = (int64_t) cs * 10000000;
    if (deadline <= mono_now)
        return ours_now;
    if (deadline - mono_now > INT64_MAX - ours_now)
        return INT64_MAX;
    return ours_now + (deadline - mono_now);
}

int drmSyncobjWait(int fd, uint32_t *handles, unsigned num_handles, int64_t timeout_nsec,
                   unsigned flags, uint32_t *first_signaled)
{
    struct drm_syncobj_wait a;
    memset(&a, 0, sizeof a);
    a.handles = (uintptr_t) handles;
    a.timeout_nsec = to_module_clock(timeout_nsec);
    a.count_handles = num_handles;
    a.flags = flags;
    if (drmIoctl(fd, DRM_IOCTL_SYNCOBJ_WAIT, &a))
        return -errno;
    if (first_signaled)
        *first_signaled = a.first_signaled;
    return 0;
}

static int syncobj_array(int fd, unsigned long request, const uint32_t *handles, uint32_t count)
{
    struct drm_syncobj_array a;
    memset(&a, 0, sizeof a);
    a.handles = (uintptr_t) handles;
    a.count_handles = count;
    return drmIoctl(fd, request, &a) ? -errno : 0;
}

int drmSyncobjReset(int fd, const uint32_t *handles, uint32_t count)
{
    return syncobj_array(fd, DRM_IOCTL_SYNCOBJ_RESET, handles, count);
}

int drmSyncobjSignal(int fd, const uint32_t *handles, uint32_t count)
{
    return syncobj_array(fd, DRM_IOCTL_SYNCOBJ_SIGNAL, handles, count);
}

/* timeline sync objects: not offered (Mesa's v3d gallium driver doesn't
   use them) */
int drmSyncobjTimelineSignal(int fd, const uint32_t *handles, uint64_t *points, uint32_t count)
{
    (void) fd; (void) handles; (void) points; (void) count;
    return -ENOSYS;
}

int drmSyncobjTimelineWait(int fd, uint32_t *handles, uint64_t *points, unsigned num_handles,
                           int64_t timeout_nsec, unsigned flags, uint32_t *first_signaled)
{
    (void) fd; (void) handles; (void) points; (void) num_handles;
    (void) timeout_nsec; (void) flags; (void) first_signaled;
    return -ENOSYS;
}

int drmSyncobjQuery2(int fd, uint32_t *handles, uint64_t *points, uint32_t handle_count, uint32_t flags)
{
    (void) fd; (void) handles; (void) points; (void) handle_count; (void) flags;
    return -ENOSYS;
}

int drmSyncobjTransfer(int fd, uint32_t dst_handle, uint64_t dst_point,
                       uint32_t src_handle, uint64_t src_point, uint32_t flags)
{
    (void) fd; (void) dst_handle; (void) dst_point; (void) src_handle; (void) src_point; (void) flags;
    return -ENOSYS;
}

/* ---- PRIME (dma-buf): not on RISC OS ---- */

int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd)
{
    (void) fd; (void) handle; (void) flags; (void) prime_fd;
    errno = EINVAL;
    return -1;
}

int drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle)
{
    (void) fd; (void) prime_fd; (void) handle;
    errno = EINVAL;
    return -1;
}

/* ---- sync files (libsync.h) ----
   The module's file they belong to: the program's one file. */

#include "libsync.h"

static int riscos_sync_file(int fd, int timeout_ms, unsigned long request)
{
    struct drm_riscos_sync_file a;
    memset(&a, 0, sizeof a);
    a.fd = fd;
    a.timeout_ms = timeout_ms;
    if (program_file <= 0) {
        errno = EBADF;
        return -1;
    }
    /* (a wait from an MWC worker: asked again and again with no time to
       wait, as a wait in the module would hold core 0) */
    if (request == DRM_IOCTL_RISCOS_SYNC_FILE_WAIT && timeout_ms && polls_waits()) {
        uint64_t hz = worker_ticks_per_s(), start = worker_ticks(), pause = hz / 100000, next;
        for (;;) {
            a.timeout_ms = 0;
            a.signalled = 0;
            if (drmIoctl(program_file, request, &a) && errno != ETIME && errno != ETIMEDOUT)
                return -1;
            if (a.signalled)
                return 0;
            if (timeout_ms > 0 && worker_ticks() - start >= hz / 1000 * (uint64_t) timeout_ms) {
                errno = ETIME;
                return -1;
            }
            next = worker_ticks() + pause;
            while (worker_ticks() < next)
                _swix(mwc_base + 5, 0);         /* MWC_Yield */
            if (pause < hz / 10000)
                pause *= 2;                     /* 10 us, 20, ... 160 */
        }
    }
    if (drmIoctl(program_file, request, &a))
        return -1;
    if (request == DRM_IOCTL_RISCOS_SYNC_FILE_WAIT && !a.signalled) {
        errno = ETIME;
        return -1;
    }
    return 0;
}

int sync_wait(int fd, int timeout)
{
    return riscos_sync_file(fd, timeout, DRM_IOCTL_RISCOS_SYNC_FILE_WAIT);
}

int sync_close(int fd)
{
    return riscos_sync_file(fd, 0, DRM_IOCTL_RISCOS_SYNC_FILE_CLOSE);
}

int sync_merge(const char *name, int fd1, int fd2)
{
    (void) name; (void) fd1; (void) fd2;
    errno = EINVAL;
    return -1;
}

int sync_accumulate(const char *name, int *fd1, int fd2)
{
    (void) name; (void) fd1; (void) fd2;
    errno = EINVAL;
    return -1;
}
