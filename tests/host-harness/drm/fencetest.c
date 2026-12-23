/*
 * fencetest.c - v3d/libdrm/src/drm_riscos.c's GPU waits from an MWC worker
 * core (the mwc branch): the real file, for ARM Linux under qemu-arm, over
 * a stand-in GPU module and MWC (this file's _swix). TPIDRURO is never 0
 * in an ARM Linux program, so every thread is "on a worker" while the
 * stand-in MWC is loaded. A second thread is the GPU: it finishes jobs.
 *   fencetest v3d|etnaviv worker|core0
 * Part of riscos-mesa, MIT licence.
 */
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <kernel.h>
#include <swis.h>
#include "xf86drm.h"
#include "drm-uapi/v3d_drm.h"
#include "drm-uapi/etnaviv_drm.h"
#include "drm_riscos.h"

#define MWC 0x5B140
static const char *driver;
static int mwc_there, checks, fails;
static unsigned requests, waits_blocking, yields, sleeps;
static unsigned last_request;

/* the published area: done[8] at 64, syncobjs at 256, BOs at 1024 */
static _Alignas(16) uint8_t pub[8192];
#define DONE ((volatile uint32_t *) (pub + 64))
static void set_sync(int h, uint32_t seq, uint32_t q)
{
    __atomic_store_n((uint64_t *) (pub + 256) + h, (uint64_t) (0x80000000u | q) << 32 | seq, __ATOMIC_SEQ_CST);
}

#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

static uint64_t ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t) t.tv_sec * 1000000000u + t.tv_nsec;
}
static unsigned cs(void) { return (unsigned) (ns() / 10000000); }

static int module(unsigned request, void *arg)
{
    requests++;
    last_request = request;
    if (request == DRM_IOCTL_RISCOS_FENCES) {
        struct drm_riscos_fences *f = arg;
        int etna = !strcmp(driver, "etnaviv");
        f->base = (uintptr_t) pub;
        f->done_offset = 64;
        f->syncobj_offset = 256;
        f->syncobj_count = etna ? 0 : 64;
        f->bo_offset = 1024;
        f->bo_count = 64;
        f->bo_stride = etna ? 8 : 20;
        f->version = 1;
        return 0;
    }
    if (request == DRM_IOCTL_ETNAVIV_GEM_NEW) {
        static uint32_t h;
        ((struct drm_etnaviv_gem_new *) arg)->handle = ++h;
        return 0;
    }
    if (request == DRM_IOCTL_V3D_WAIT_BO && ((struct drm_v3d_wait_bo *) arg)->timeout_ns)
        waits_blocking++;
    if (request == DRM_IOCTL_SYNCOBJ_WAIT)
        waits_blocking++;
    return 0;
}

/* (4 result registers at most, in register order) */
_kernel_oserror *_swix(int swi, unsigned mask, ...)
{
    static _kernel_oserror no = { 0x1E6, "SWI not known" };
    unsigned r[10] = { 0 }, o[10] = { 0 };
    va_list ap;
    int i;
    va_start(ap, mask);
    for (i = 0; i < 10; i++) if (mask & 1u << i) r[i] = va_arg(ap, unsigned);
    memcpy(o, r, sizeof o);
    swi &= ~0x20000;
    if (swi == 0x42) o[0] = cs();
    else if (swi == 0x39) { if (!mwc_there || strcmp((char *) r[1], "MWC_Info")) return &no; o[0] = MWC; }
    else if (swi == MWC && mwc_there) o[8] = 16;
    else if (swi == MWC + 5) yields++;
    else if (swi == MWC + 14) { uint64_t t = ns() / 15; o[0] = (unsigned) t; o[1] = t >> 32; o[2] = 66666667; }
    else if (swi == MWC + 3) { sleeps++; usleep(500); o[0] = 4; }
    else if (swi == 0x5AF80) { o[3] = (unsigned) driver; o[4] = 1; o[5] = 0x5AFC0; o[6] = (unsigned) driver; }
    else if (swi == 0x5AF82) { o[0] = 1; o[1] = 7; }
    else if (swi == 0x5AF83) ;
    else if (swi == 0x5AFC0) o[0] = module(r[1], (void *) r[2]);
    else return &no;
    for (i = 0; i < 10; i++) if (mask & 1u << (31 - i)) *va_arg(ap, unsigned *) = o[i];
    va_end(ap);
    return NULL;
}
void drm_riscos_dump_before(unsigned long r, void *a) { (void) r; (void) a; }
void drm_riscos_dump_after(unsigned long r, void *a, int e) { (void) r; (void) a; (void) e; }
const char *drm_riscos_fake_name(void) { return ""; }
void drm_riscos_fake_set(const char *s) { (void) s; }
int drm_riscos_fake_ioctl(unsigned long r, void *a) { (void) r; (void) a; return -1; }

static uint32_t gpu_seq, gpu_ms;
static void *gpu(void *x)
{
    (void) x;
    usleep(gpu_ms * 1000);
    __atomic_store_n(DONE, gpu_seq, __ATOMIC_SEQ_CST);
    return NULL;
}
static pthread_t gpu_finishes(uint32_t seq, uint32_t ms)
{
    pthread_t t;
    gpu_seq = seq;
    gpu_ms = ms;
    pthread_create(&t, NULL, gpu, NULL);
    return t;
}

#define TIMED(call) ({ uint64_t t0_ = ns(); int r_ = (call); ms = (ns() - t0_) / 1e6; r_; })

static void v3d(int fd, int worker)
{
    struct drm_v3d_wait_bo w = { .handle = 3 };
    volatile uint32_t *bo = (volatile uint32_t *) (pub + 1024 + 3 * 20);
    uint32_t h = 5;
    double ms;
    unsigned n;
    pthread_t t;

    DONE[0] = 10;
    bo[0] = 10;
    n = requests;
    CHECK(drmIoctl(fd, DRM_IOCTL_V3D_WAIT_BO, &w) == 0, "an idle buffer");
    n = requests - n;
    CHECK(worker ? n <= 1 && last_request != DRM_IOCTL_V3D_WAIT_BO : last_request == DRM_IOCTL_V3D_WAIT_BO,
          "asked %u (%x)", n, last_request);
    if (!worker) return;
    bo[0] = 11;
    n = requests;
    CHECK(drmIoctl(fd, DRM_IOCTL_V3D_WAIT_BO, &w) == -1 && errno == ETIME, "busy, no time to wait: ETIME (%d)", errno);
    CHECK(requests == n, "and not asked");
    t = gpu_finishes(11, 8);
    w.timeout_ns = 1000000000;
    CHECK(TIMED(drmIoctl(fd, DRM_IOCTL_V3D_WAIT_BO, &w)) == 0 && ms > 4 && ms < 60, "8 ms of work waited for (%.1f ms)", ms);
    CHECK(requests == n && sleeps > 0 && yields > 0, "watched: %u asked, %u sleeps, %u yields", requests - n, sleeps, yields);
    pthread_join(t, NULL);
    bo[0] = 12;
    w.timeout_ns = 20000000;
    CHECK(TIMED(drmIoctl(fd, DRM_IOCTL_V3D_WAIT_BO, &w)) == -1 && errno == ETIME && ms >= 19 && ms < 80,
          "20 ms and not done: ETIME (%.1f ms, %d)", ms, errno);
    CHECK(requests == n, "not asked");
    w.timeout_ns = 2000000000;
    CHECK(TIMED(drmIoctl(fd, DRM_IOCTL_V3D_WAIT_BO, &w)) == 0 && ms >= 190 && requests > n,
          "stuck: the module asked after 200 ms (%.0f ms)", ms);

    set_sync(5, 12, 0);
    DONE[0] = 11;
    n = requests;
    CHECK(drmSyncobjWait(fd, &h, 1, 0, 0, NULL) != 0, "a syncobj not done, no time");
    t = gpu_finishes(12, 5);
    CHECK(TIMED(drmSyncobjWait(fd, &h, 1, INT64_MAX, 0, NULL)) == 0 && ms > 2, "waited for (%.1f ms)", ms);
    CHECK(requests == n, "not asked (%u)", requests - n);
    pthread_join(t, NULL);
    CHECK(drm_riscos_fence_wait(fd, 12, 0, 0) == 1 && drm_riscos_fence_wait(fd, 13, 0, 0) == -1 &&
          drm_riscos_fence_wait(fd, 13, 0, 3000000) == -1, "a fence: done, not yet, not in 3 ms");
    CHECK(requests == n, "not asked");
    h = 9;                                  /* never given a fence: the module's to say */
    drmSyncobjWait(fd, &h, 1, 0, 0, NULL);
    CHECK(requests == n + 1, "a syncobj with no fence: asked");
}

static void etna(int fd, int worker)
{
    struct drm_etnaviv_gem_new wc = { .size = 4096, .flags = ETNA_BO_WC }, ca = { .size = 4096, .flags = ETNA_BO_CACHED };
    struct drm_etnaviv_gem_cpu_prep p = { .op = ETNA_PREP_READ };
    struct drm_etnaviv_gem_cpu_fini f = { 0 };
    struct drm_etnaviv_wait_fence w = { .fence = 21 };
    struct drm_gem_close c = { 0 };
    volatile uint32_t *bo = (volatile uint32_t *) (pub + 1024);
    double ms;
    unsigned n;
    pthread_t t;

    drmIoctl(fd, DRM_IOCTL_ETNAVIV_GEM_NEW, &wc);
    drmIoctl(fd, DRM_IOCTL_ETNAVIV_GEM_NEW, &ca);
    CHECK(wc.handle == 1 && ca.handle == 2, "buffers");
    DONE[0] = 20;
    bo[0] = 21; bo[1] = 20;                 /* handle 1: read by job 21, written by 20 */
    bo[2] = 20; bo[3] = 20;
    p.timeout.tv_sec = 1000000;
    p.handle = f.handle = 1;
    n = requests;
    CHECK(drmIoctl(fd, DRM_IOCTL_ETNAVIV_GEM_CPU_PREP, &p) == 0 && drmIoctl(fd, DRM_IOCTL_ETNAVIV_GEM_CPU_FINI, &f) == 0,
          "an uncached buffer to read");
    n = requests - n;
    if (!worker) { CHECK(n == 2, "both asked on core 0 (%u)", n); return; }
    CHECK(n <= 1, "no requests for it (%u)", n);
    n = requests;
    p.op = ETNA_PREP_WRITE | ETNA_PREP_NOSYNC;
    CHECK(drmIoctl(fd, DRM_IOCTL_ETNAVIV_GEM_CPU_PREP, &p) == -1 && errno == EBUSY, "to write, the GPU reading: EBUSY (%d)", errno);
    t = gpu_finishes(21, 6);
    p.op = ETNA_PREP_WRITE;
    CHECK(TIMED(drmIoctl(fd, DRM_IOCTL_ETNAVIV_GEM_CPU_PREP, &p)) == 0 && ms > 3, "waited for (%.1f ms)", ms);
    CHECK(requests == n, "no requests (%u)", requests - n);
    pthread_join(t, NULL);
    CHECK(drmIoctl(fd, DRM_IOCTL_ETNAVIV_WAIT_FENCE, &w) == 0 && requests == n, "its fence done, not asked");
    w.fence = 22;
    w.flags = ETNA_WAIT_NONBLOCK;
    CHECK(drmIoctl(fd, DRM_IOCTL_ETNAVIV_WAIT_FENCE, &w) == -1 && errno == EBUSY && requests == n, "the next: EBUSY");
    w.flags = 0;
    w.timeout.tv_sec = cs() / 100 + 1;
    t = gpu_finishes(22, 6);
    CHECK(TIMED(drmIoctl(fd, DRM_IOCTL_ETNAVIV_WAIT_FENCE, &w)) == 0 && ms > 3 && requests == n, "waited for (%.1f ms)", ms);
    pthread_join(t, NULL);
    p.handle = f.handle = 2;
    p.op = ETNA_PREP_READ;
    drmIoctl(fd, DRM_IOCTL_ETNAVIV_GEM_CPU_PREP, &p);
    drmIoctl(fd, DRM_IOCTL_ETNAVIV_GEM_CPU_FINI, &f);
    CHECK(requests == n + 2, "a cached buffer: its cache work asked for (%u)", requests - n);
    c.handle = 1;
    drmIoctl(fd, DRM_IOCTL_GEM_CLOSE, &c);
    n = requests;
    f.handle = 1;
    drmIoctl(fd, DRM_IOCTL_ETNAVIV_GEM_CPU_FINI, &f);
    CHECK(requests == n + 1, "closed: nothing is known of its handle");
}

int main(int argc, char **argv)
{
    int fd;
    driver = argc > 1 ? argv[1] : "v3d";
    mwc_there = argc > 2 && !strcmp(argv[2], "worker");
    fd = drm_riscos_open();
    CHECK(fd == 7, "opened (%d)", fd);
    if (!strcmp(driver, "v3d")) v3d(fd, mwc_there); else etna(fd, mwc_there);
    printf("%s, %s: %d checks, %d failures\n", driver, mwc_there ? "on a worker" : "on core 0", checks, fails);
    fflush(stdout);
    _exit(fails != 0);
}
