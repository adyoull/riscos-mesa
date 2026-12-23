/*
 * drm_riscos.h - riscos-mesa's libdrm layer for GPU driver modules
 * that RISC3D lists as DRM devices (V3DRender on the Pi 4): the RISC OS parts
 * that Linux does with open, close and mmap (v3d/libdrm/src).
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#ifndef DRM_RISCOS_H
#define DRM_RISCOS_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <sys/ioccom.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The RISC OS requests (V3DRender's include/drm/drm.h; any module that
   offers sync files): waiting for and closing a sync file */
struct drm_riscos_sync_file { int32_t fd; int32_t timeout_ms; uint32_t signalled, pad; };
#define DRM_RISCOS_BASE 'R'
#define DRM_IOCTL_RISCOS_SYNC_FILE_WAIT \
  _IOC (_IOC_READ | _IOC_WRITE, DRM_RISCOS_BASE, 0x00, sizeof (struct drm_riscos_sync_file))
#define DRM_IOCTL_RISCOS_SYNC_FILE_CLOSE \
  _IOC (_IOC_WRITE, DRM_RISCOS_BASE, 0x01, sizeof (struct drm_riscos_sync_file))

/* V3DRender 0.11: a BO the CPU sees cached (drm_v3d_create_bo.flags), the
   module cleaning and invalidating it around the jobs that list it */
#define DRM_RISCOS_BO_CPU_CACHED 0x80000000u
/* V3DRender 0.11: memory the program has (4 KB aligned, a multiple of
   4 KB) as a BO, the GPU's MMU mapping its pages; handle and offset (the
   GPU address) out. The memory must stay where it is until GEM_CLOSE.
   flags (0.13; "pad" before, which 0.11 and 0.12 refuse nonzero with
   EINVAL): DRM_RISCOS_IMPORT_UNCACHED, the CPU doesn't cache this memory
   (screen memory), so no cache cleaning or invalidating around jobs.
   Never for memory the CPU caches: it would read stale lines. */
struct drm_riscos_import_memory { uint64_t address; uint32_t size, handle, offset, flags; };
#define DRM_RISCOS_IMPORT_UNCACHED 1u
#define DRM_IOCTL_RISCOS_IMPORT_MEMORY \
  _IOC (_IOC_READ | _IOC_WRITE, DRM_RISCOS_BASE, 0x02, sizeof (struct drm_riscos_import_memory))

/* V3DRender 0.13: per queue (bin, render, TFU, CSD, cache clean), the
   calling file's finished jobs and their time on the GPU, and everyone's.
   Older modules: ENOTTY. */
struct drm_riscos_queue_stats { uint64_t busy_ns; uint32_t jobs, pad; };
struct drm_riscos_file_stats { struct drm_riscos_queue_stats file[5], all[5]; };
#define DRM_IOCTL_RISCOS_FILE_STATS \
  _IOC (_IOC_READ, DRM_RISCOS_BASE, 0x03, sizeof (struct drm_riscos_file_stats))

/* V3DRender 0.31: a finished frame copied by the GPU into the screen, into
   rectangles (screen pixels, top-left origin, each with its offset in the
   source; clipped to the screen and the source). The source is a BO in
   UIF tiles (uif_height_or_stride: its padded height in rows) or in rows
   (bytes a row); format a DRM fourcc (ABGR8888/XBGR8888, ARGB8888/
   XRGB8888, RGB565; alpha ignored). rect_count 0: only whether a present
   would be taken (the screen, and the source if handle isn't 0). out_sync
   is signalled when the copy is stored. Errors: ENOTTY (not offered),
   EINVAL (this screen or source can't), EBUSY (the screen is cached by
   the CPU just now), EOPNOTSUPP (VSYNC), ENOENT (no such handle). */
struct drm_riscos_present_rect { int32_t dst_x, dst_y, width, height, src_x, src_y; };
struct drm_riscos_present {
    uint32_t handle, format, flags;
    uint32_t width, height;
    uint32_t uif_height_or_stride;
    uint32_t rect_count, pad;
    uint64_t rects;                     /* struct drm_riscos_present_rect[rect_count] */
    uint32_t in_sync, out_sync;
    uint32_t scaled_width, scaled_height;   /* (0.38) with SCALE: the size it's shown at */
};
#define DRM_RISCOS_PRESENT_SRC_UIF     1u
#define DRM_RISCOS_PRESENT_VSYNC       2u
#define DRM_RISCOS_PRESENT_SRC_UIF_XOR 4u
/* (V3DRender 0.38) shown at scaled_width x scaled_height (the rectangles'
   src_x, src_y in that), sampled by the GPU at each pixel's centre:
   nearest, or with LINEAR bilinear. UIF sources (RGBA8, RGB565) up to
   4096 x 4096 only. Only in the 56-byte request; 0.31-0.37 refuse it with
   EINVAL, so a test (rect_count 0) with SCALE says whether it's offered. */
#define DRM_RISCOS_PRESENT_SCALE       8u
#define DRM_RISCOS_PRESENT_LINEAR     16u
#define DRM_RISCOS_PRESENT_MAX_RECTS   256u
/* the 48-byte request (without the scaled size: every V3DRender from
   0.31), and the 56-byte one (0.38) */
#define DRM_IOCTL_RISCOS_PRESENT \
  _IOC (_IOC_WRITE, DRM_RISCOS_BASE, 0x04, 48)
#define DRM_IOCTL_RISCOS_PRESENT_SCALED \
  _IOC (_IOC_WRITE, DRM_RISCOS_BASE, 0x04, sizeof (struct drm_riscos_present))

/* V3DRender 0.49: how much buffer memory the program expects to make, in
   all, so V3DRender keeps that much claimed from RISC OS ahead of it (less
   what its buffers already hold). It replaces the file's last statement;
   0 withdraws it; it ends when the file closes. NOW: claimed before the
   request returns (about a second for 64 MB on a quiet desktop), so the
   program's first buffers cost nothing. ready_kb (out): the KB claimed
   ahead now. An older V3DRender: EINVAL. */
struct drm_riscos_reserve {
    uint64_t bytes;
    uint32_t flags;
    uint32_t ready_kb;
};
#define DRM_RISCOS_RESERVE_NOW 1u
#define DRM_IOCTL_RISCOS_RESERVE \
  _IOC (_IOC_READ | _IOC_WRITE, DRM_RISCOS_BASE, 0x05, sizeof (struct drm_riscos_reserve))

/* V3DRender 0.59: published fences, a dynamic area every task can read
   ("V3DRender fences"): done[q], the last job finished on each queue, and
   this file's syncobj and BO entries, so a wait can be answered in user
   mode with no request (V3DM$Fences). Older modules: ENOTTY. */
struct drm_riscos_fences {
    uint64_t base;
    uint32_t done_offset, syncobj_offset, syncobj_count, bo_offset, bo_count, bo_stride, version, pad;
};
#define DRM_RISCOS_FENCE_HAS 0x80000000u
#define DRM_IOCTL_RISCOS_FENCES \
  _IOC (_IOC_READ | _IOC_WRITE, DRM_RISCOS_BASE, 0x06, sizeof (struct drm_riscos_fences))

/* EtnaRender 0.26: the i.MX6's 2D core (GC320), EtnaRender's own request
   (its include/drm/drm_riscos.h; 140 bytes). Synchronous: the work is done
   when it returns. Off unless EtnaRender's 2D setting is on: ENODEV, with
   the reason in out[0] (1 up; 0 off; 2 Turbo Graphics has it; 3 no clock
   or power; 4 not a GC320; 5 didn't reset). Older modules: ENOTTY or
   EINVAL. */
struct drm_riscos_etna_2d {
    uint32_t op, flags;
    uint32_t src_handle, src_format;    /* a DRM_FORMAT_ YUV format */
    uint32_t src_width, src_height;     /* even */
    uint32_t y_offset, y_stride;        /* multiples of 8 */
    uint32_t u_offset, v_offset;        /* NV12: u_offset is UV's */
    uint32_t c_stride;
    uint32_t dst_handle, dst_offset, dst_stride;    /* linear: offset 64-byte aligned, stride a multiple of 16 */
    int32_t dst_x, dst_y;
    uint32_t dst_width, dst_height;     /* scales when not the source's */
    uint32_t colour;
    uint32_t out[16];
};
#define DRM_RISCOS_2D_INFO 0u
#define DRM_RISCOS_2D_CLEAR 1u
#define DRM_RISCOS_2D_YUV 2u           /* to A8R8G8B8 (bytes B, G, R, A) */
#define DRM_RISCOS_2D_F_BT709 1u
#define DRM_RISCOS_2D_F_FULL_RANGE 2u  /* EINVAL unless the core has it (the GC320 hasn't) */
#define DRM_RISCOS_2D_OUT_STATE 0
#define DRM_RISCOS_2D_OUT_US 8
#define DRM_IOCTL_RISCOS_ETNA_2D \
  _IOC (_IOC_READ | _IOC_WRITE, DRM_RISCOS_BASE, 0x20, sizeof (struct drm_riscos_etna_2d))
/* EtnaRender 0.28: the longer form, queued with DRM_RISCOS_2D_F_ASYNC (the
   request returns once the work is queued, its fence in fence; 3D jobs
   using its buffers are ordered after it, and it after 3D work on them),
   in_fence with DRM_RISCOS_2D_F_IN_FENCE. Before 0.28: refused */
struct drm_riscos_etna_2d_async {
    struct drm_riscos_etna_2d a;
    uint32_t in_fence, fence;
};
#define DRM_RISCOS_2D_F_ASYNC 128u
#define DRM_RISCOS_2D_F_IN_FENCE 256u
#define DRM_RISCOS_2D_F_BILINEAR 512u
#define DRM_IOCTL_RISCOS_ETNA_2D_ASYNC \
  _IOC (_IOC_READ | _IOC_WRITE, DRM_RISCOS_BASE, 0x20, sizeof (struct drm_riscos_etna_2d_async))


/* 1 if the CPU doesn't cache any of [p, p + n): all in one dynamic area
   whose flags say not cacheable (and, for screen memory, the screen cache
   suspended); 0 if it may */
int drm_riscos_cpu_uncached(const void *p, size_t n);

/* 1 if every page of [p, p + n) has a physical page behind it (a page not
   yet put in by an area that does so when touched is read once first); 0
   if not, with the first such page's address in *missing */
int drm_riscos_memory_present(const void *p, size_t n, uintptr_t *missing);

/* For V3DM$Stats: Mesa gave a buffer of size bytes from its cache
   (from_cache 1) or made a new one */
void drm_riscos_note_bo(int from_cache, uint32_t size);

/* the GPU's DRM driver name ("v3d"), if RISC3D's choice of driver is a
   DRM device; NULL: none */
const char *drm_riscos_device(void);
/* drm_riscos_device() != NULL */
int drm_riscos_available(void);
/* a file on that device (RISC3D_Open r1), or -1 with
   errno ENODEV */
int drm_riscos_open(void);
/* why the last drm_riscos_open failed ("" if it didn't, or no reason) */
const char *drm_riscos_open_error(void);
/* closes a file from drm_riscos_open (never close() it: it isn't a
   UnixLib descriptor) */
int drm_riscos_close(int fd);
/* mmap of a BO after DRM_IOCTL_V3D_MMAP_BO: the offset is its address.
   (The offset is uint64_t, not off_t: Mesa is built with
   _FILE_OFFSET_BITS=64, where UnixLib's off_t is 8 bytes, and 4 bytes
   without it; a header shared by both must not use off_t.) */
void *drm_riscos_mmap(void *addr, size_t size, int prot, int flags, int fd, uint64_t offset);
int drm_riscos_munmap(void *addr, size_t size);
/* now + ns on the GPU modules' clock (OS_ReadMonotonicTime, as
   sec/nsec): the absolute deadlines etnaviv's requests carry (WAIT_FENCE,
   GEM_CPU_PREP, GEM_WAIT) */
void drm_riscos_deadline_after(uint64_t ns, int64_t *sec, int64_t *nsec);
/* (V3DM$GLThread) the GPU waits of thread t (a pthread_t, as an
   unsigned long) are made by polling while it runs on a Multicore (MWC)
   worker core: a wait forwarded to core 0 would stop the program's own
   thread there until the GPU finished. on = 0 forgets t. */
void drm_riscos_poll_waits(unsigned long t, int on);
/* (V3DM$GLThread) where the GL thread's time goes, and the program
   thread's waits for it; filled by libdrm and glthread.c, read and reset
   by v3dm every 5 s. Times in ns (drm_riscos_now_ns). */
struct drm_riscos_gt_stats {
    unsigned long long gt_batch_ns, gt_batches;       /* batches run by the GL thread */
    unsigned long long app_batch_ns, app_batches;     /* batches run by the program's thread (at a sync) */
    unsigned long long app_full_ns, app_fulls;        /* program's thread waiting: the queue was full */
    unsigned long long app_sync_ns, app_syncs;        /* waiting at a sync (swap, read-back...) */
    unsigned long long app_swap_ns, app_swaps;        /* waiting at a swap for the frame before (V3DM$GLSwap) */
    unsigned long long app_present_ns, app_presents;  /* ...and for its present (the GPU finishing it, then the copy) */
    unsigned long long req_ns[4], req_n[4];           /* the GL thread's GPU requests: busy checks, waits, submits, others */
    unsigned long long polls;                         /* checks made by its waits */
    struct { const char *what; unsigned long long n, ns; } why[8];  /* its waits, by what was waited for */
    unsigned long long swap_backlog, swap_checks;     /* batches the GL thread had still to run at the swaps */
    unsigned long long end_busy, end_checks;          /* frame ends where the GPU still had our last job */
    unsigned long long jobs, bin_wait_jobs, bin_free_jobs; /* jobs; whose binning waited for the last job; with
                                                              vertex textures, let bin beside it (V3DM$BinWait) */
};
/* what the next GPU wait is for (v3d: the BO's name and the reason),
   for drm_riscos_gt.why; a string that lives as long as the library */
void drm_riscos_wait_for(const char *what);
extern struct drm_riscos_gt_stats drm_riscos_gt;
/* V3DM$Fences (V3DRender 0.59): a syncobj's published fence, {seq, queue}
   (1; 0: none, or not available), and whether it's done, answered in user
   mode; on an MWC worker ..._wait also waits for it there. 1: done; -1:
   not in the time; 0: not known, make the requests */
int drm_riscos_mwc(void);        /* the MWC module is there (interface level 15 or later) */
int drm_riscos_fence_peek(int fd, uint32_t syncobj, uint32_t *seq, uint32_t *queue);
int drm_riscos_fence_wait(int fd, uint32_t seq, uint32_t queue, uint64_t timeout_ns);

/* (20.3.5-32) RISC3D 0.17's GPUCaps for the program's context (client
   0.15's struct r3d_gpu_caps): what the GPU's present takes. */
struct drm_riscos_gpu_caps {
    uint32_t size;                      /* bytes the driver filled (40) */
    uint32_t layouts, formats, present_flags;
    uint16_t align_x, align_y;          /* the grid the GPU copies in full (screen pixels) */
    uint32_t src_rows, src_pitch_align, page, features;
    uint32_t max_rects;                 /* 256 when the driver didn't say */
};
#define DRM_RISCOS_CAPS_SYNCOBJ     2u
#define DRM_RISCOS_CAPS_FENCE_WAIT  4u
#define DRM_RISCOS_CAPS_IMPORT      8u
#define DRM_RISCOS_CAPS_ESTALE      16u
/* 1 with *c filled (fields the driver didn't fill 0, max_rects 256), or
   0: RISC3D before 0.17, a driver without flags bit 9, V3DM$NoGPUCalls,
   or V3DM$Fake (0.16's rules: probe and see). Asked once a file. */
int drm_riscos_gpu_caps(struct drm_riscos_gpu_caps *c);
/* (20.3.5-32) RISC3D_Wait on a present's fence (RISC3D 0.17, caps
   DRM_RISCOS_CAPS_FENCE_WAIT): 0 done, -ETIMEDOUT, -EIO (lost to a GPU
   reset), -ENOTTY (not offered: wait the driver's own way), or another
   -errno (UnixLib's numbers). timeout_ns ~0: until done. */
int drm_riscos_present_wait(uint32_t fence, uint64_t timeout_ns);
/* (20.3.5-32) RISC3D_Present of a YUV picture (RISC3D client 0.17's
   72-byte block: EtnaRender 0.28 converts it onto the screen with the
   i.MX6's 2D core): handle a buffer of the GPU module's in the program's
   file, Y at its start, U (or UV) at plane1, V at plane2 (NV12: 0);
   format 'YU12' or 'NV12'; flags RISC3D's (SCALE 2, BILINEAR 4,
   CPU_WROTE 8, BT709 64; FENCE is added where the driver takes it);
   rects 6 ints each, as RISC3D_Present's. 0 with *fence (0: nothing to
   wait for), -ENOTTY (no RISC3D 0.17 call here), -ENODEV (the GPU can't
   present this format now), or another -errno. */
struct drm_riscos_present_yuv {
    uint32_t handle, format, width, height, y_pitch, c_pitch, plane1, plane2;
    uint32_t flags, scaled_width, scaled_height, rect_count;
    const void *rects;
};
int drm_riscos_present_yuv(const struct drm_riscos_present_yuv *y, uint32_t *fence);

/* a clock for timing short stretches in one thread: the generic timer
   on an MWC worker (no SWI), clock_gettime elsewhere */
unsigned long long drm_riscos_now_ns(void);

#ifdef __cplusplus
}
#endif
#endif
