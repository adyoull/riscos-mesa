/*
 * drm_riscos_fake.c - a stand-in for V3DRender, for running Mesa's v3d
 * driver where there is no V3D (RISC OS on Linux under QEMU, or a Pi
 * without V3DRender): set the system variable V3DM$Fake (to anything).
 *
 * Everything Mesa does on the ARM then runs as on a Pi: its start-up, the
 * shader compiler, the command lists it builds, its buffers. The GPU
 * never runs, so nothing is drawn (frames read back hold what the CPU
 * last wrote there): the point is to find faults in that ARM side before
 * the Pi, not to check pictures.
 *
 * The identity answered is a Pi 4's V3D 4.2 (2 slices of 4 QPUs, rev 14);
 * with V3DM$Fake "vc4", a Pi 3's VideoCore IV (V3D 2.1, as VC4Render 0.04:
 * no sync objects), and with "etnaviv", an i.MX6Q's GC2000 rev 5108 (as
 * EtnaRender 0.01: version 1.4, no softpin, no sync objects). With
 * "panfrost" (20.3.5-39), an RK3399's Mali-T860 (as PanRender 0.11:
 * version 1.6, sync objects), whose cached buffers (WB_MMAP) are kept as a
 * CPU cache would have them: the program's own copy and the GPU's, the same
 * only after a SYNC_BO of the range. A fragment job fills the GPU's copy
 * with a colour of its own (R the job's number, 1 to 255; G 0, B 0, A 255), so
 * a frame read back without its sync shows; and one started with lines
 * the program wrote and didn't clean says so on stderr.
 * Buffers are malloc'd (4 KB aligned); their "GPU address" is their ARM
 * address. Jobs are accepted and finish at once; sync objects are always
 * signalled.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <errno.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "xf86drm.h"
#include "drm-uapi/v3d_drm.h"
#include "drm-uapi/vc4_drm.h"
#include "drm-uapi/etnaviv_drm.h"
#include "drm-uapi/panfrost_drm.h"
#include "drm_riscos.h"
#include "drm_riscos_fake.h"

#define MAX_BOS 4096
static struct {
    void *p;
    uint32_t size;
    int imported;
    uint8_t *mem, *clean;       /* panfrost, cached: the GPU's copy, and p as it was last synced */
} bos[MAX_BOS];
static uint32_t syncobjs;

static int nr(unsigned long request) { return (int) (request & 0xff); }

static int kind;                /* 0 v3d, 1 vc4, 2 etnaviv, 3 panfrost */
static uint64_t seqno;          /* vc4's jobs, etnaviv's fences: all done at once */

void drm_riscos_fake_set(const char *name)
{
    kind = name && !strcmp(name, "vc4") ? 1 : name && !strcmp(name, "etnaviv") ? 2 :
           name && !strcmp(name, "panfrost") ? 3 : 0;
}

const char *drm_riscos_fake_name(void)
{
    return kind == 1 ? "vc4" : kind == 2 ? "etnaviv" : kind == 3 ? "panfrost" : "v3d";
}

/* a new BO of size bytes (0 for none): its handle, or 0 */
static uint32_t new_bo(uint32_t size)
{
    uint32_t h;
    for (h = 1; h < MAX_BOS && bos[h].p; h++)
        ;
    if (h == MAX_BOS || posix_memalign(&bos[h].p, 4096, (size + 4095) & ~4095u))
        return 0;
    memset(bos[h].p, 0, size);
    bos[h].size = size;
    bos[h].imported = 0;
    return h;
}

static int vc4_ioctl(unsigned long request, void *arg)
{
    switch (nr(request) - DRM_COMMAND_BASE) {
    case DRM_VC4_GET_PARAM: {
        struct drm_vc4_get_param *a = arg;
        switch (a->param) {
        case DRM_VC4_PARAM_V3D_IDENT0: a->value = 0x02443356; break;   /* "V3D", 2 */
        case DRM_VC4_PARAM_V3D_IDENT1: a->value = 0x00030c41; break;   /* .1, 3 slices x 4 QPUs */
        case DRM_VC4_PARAM_V3D_IDENT2: a->value = 0; break;
        case DRM_VC4_PARAM_SUPPORTS_BRANCHES:
        case DRM_VC4_PARAM_SUPPORTS_ETC1:
        case DRM_VC4_PARAM_SUPPORTS_THREADED_FS:
        case DRM_VC4_PARAM_SUPPORTS_FIXED_RCL_ORDER:
        case DRM_VC4_PARAM_SUPPORTS_MADVISE: a->value = 1; break;
        default: return -EINVAL;                        /* perfmon */
        }
        return 0;
    }
    case DRM_VC4_CREATE_BO: {
        struct drm_vc4_create_bo *a = arg;
        a->handle = new_bo(a->size);
        return a->handle ? 0 : -ENOMEM;
    }
    case DRM_VC4_CREATE_SHADER_BO: {
        struct drm_vc4_create_shader_bo *a = arg;
        a->handle = new_bo(a->size);
        if (!a->handle)
            return -ENOMEM;
        memcpy(bos[a->handle].p, (const void *) (uintptr_t) a->data, a->size);
        return 0;
    }
    case DRM_VC4_MMAP_BO: {
        struct drm_vc4_mmap_bo *a = arg;
        if (a->handle >= MAX_BOS || !bos[a->handle].p)
            return -ENOENT;
        a->offset = (uintptr_t) bos[a->handle].p;
        return 0;
    }
    case DRM_VC4_SUBMIT_CL: {
        struct drm_vc4_submit_cl *a = arg;
        a->seqno = ++seqno;
        return 0;
    }
    case DRM_VC4_GEM_MADVISE: {
        struct drm_vc4_gem_madvise *a = arg;
        a->retained = 1;
        return 0;
    }
    case DRM_VC4_GET_TILING:
        return -EINVAL;
    case DRM_VC4_WAIT_SEQNO:
    case DRM_VC4_WAIT_BO:
    case DRM_VC4_SET_TILING:
    case DRM_VC4_LABEL_BO:
        return 0;
    default:
        return -EINVAL;
    }
}

static int etnaviv_ioctl(unsigned long request, void *arg)
{
    switch (nr(request) - DRM_COMMAND_BASE) {
    case DRM_ETNAVIV_GET_PARAM: {
        struct drm_etnaviv_param *a = arg;
        if (a->pipe != 0)
            return -ENXIO;                              /* one core */
        switch (a->param) {
        case ETNAVIV_PARAM_GPU_MODEL: a->value = 0x2000; break;
        case ETNAVIV_PARAM_GPU_REVISION: a->value = 0x5108; break;
        case ETNAVIV_PARAM_GPU_PRODUCT_ID:
        case ETNAVIV_PARAM_GPU_CUSTOMER_ID:
        case ETNAVIV_PARAM_GPU_ECO_ID: a->value = 0; break;
        case ETNAVIV_PARAM_SOFTPIN_START_ADDR: a->value = ~0ull; break;     /* MMU version 1 */
        default: return -EINVAL;                        /* (the rest: Mesa's hwdb has it) */
        }
        return 0;
    }
    case DRM_ETNAVIV_GEM_NEW: {
        struct drm_etnaviv_gem_new *a = arg;
        a->handle = a->size < 0xFFFFF000u ? new_bo((uint32_t) a->size) : 0;
        return a->handle ? 0 : -ENOMEM;
    }
    case DRM_ETNAVIV_GEM_INFO: {
        struct drm_etnaviv_gem_info *a = arg;
        if (a->handle >= MAX_BOS || !bos[a->handle].p)
            return -ENOENT;
        a->offset = (uintptr_t) bos[a->handle].p;
        return 0;
    }
    case DRM_ETNAVIV_GEM_SUBMIT: {
        struct drm_etnaviv_gem_submit *a = arg;
        if (a->flags & (ETNA_SUBMIT_FENCE_FD_IN | ETNA_SUBMIT_FENCE_FD_OUT | ETNA_SUBMIT_SOFTPIN))
            return -EINVAL;
        a->fence = (uint32_t) ++seqno;
        return 0;
    }
    case DRM_ETNAVIV_GEM_CPU_PREP:
    case DRM_ETNAVIV_GEM_CPU_FINI:
    case DRM_ETNAVIV_WAIT_FENCE:
    case DRM_ETNAVIV_GEM_WAIT:
        return 0;
    default:                                            /* USERPTR, PM_QUERY_*: refused */
        return -EINVAL;
    }
}

/* panfrost: a cached BO's lines from offset, size bytes: those the program
   changed go to the GPU's copy, and with inval the program sees the GPU's */
#define LINE 64
static void pan_sync(uint32_t h, uint32_t offset, uint32_t size, int inval)
{
    uint32_t end = offset + size, i;
    if (!size)
        return;
    end = end > bos[h].size ? bos[h].size : (end + LINE - 1) & ~(uint32_t) (LINE - 1);
    for (i = offset & ~(uint32_t) (LINE - 1); i < end; i += LINE) {
        uint8_t *p = (uint8_t *) bos[h].p + i, *m = bos[h].mem + i, *c = bos[h].clean + i;
        if (memcmp(p, c, LINE))
            memcpy(m, p, LINE);
        if (inval)
            memcpy(p, m, LINE);
        memcpy(c, p, LINE);
    }
}

static void pan_job(const struct drm_panfrost_submit *a)
{
    const uint32_t *hs = (const uint32_t *) (uintptr_t) a->bo_handles;
    static uint32_t jobs;
    uint32_t n, i, h, dirty = 0, word;
    if (!(a->requirements & PANFROST_JD_REQ_FS))
        return;
    word = 0xFF000000u | (jobs++ % 255 + 1);
    for (n = 0; n < a->bo_handle_count; n++) {
        h = hs[n];
        if (h >= MAX_BOS || !bos[h].mem)
            continue;
        for (i = 0; i < bos[h].size; i += LINE)
            dirty += memcmp((uint8_t *) bos[h].p + i, bos[h].clean + i, LINE) != 0;
        for (i = 0; i < bos[h].size / 4; i++)
            ((uint32_t *) bos[h].mem)[i] = word;
    }
    if (dirty)
        fprintf(stderr, "V3DM$Fake: a job began with %u lines of cached buffers not cleaned\n", (unsigned) dirty);
}

static int panfrost_ioctl(unsigned long request, void *arg)
{
    switch (nr(request) - DRM_COMMAND_BASE) {
    case DRM_PANFROST_GET_PARAM: {
        struct drm_panfrost_get_param *a = arg;
        switch (a->param) {
        case DRM_PANFROST_PARAM_GPU_PROD_ID: a->value = 0x860; break;       /* Mali-T860 r2p0, 4 cores */
        case DRM_PANFROST_PARAM_GPU_REVISION: a->value = 0x2000; break;
        case DRM_PANFROST_PARAM_SHADER_PRESENT: a->value = 0xF; break;
        case DRM_PANFROST_PARAM_TILER_PRESENT:
        case DRM_PANFROST_PARAM_L2_PRESENT: a->value = 1; break;
        case DRM_PANFROST_PARAM_TILER_FEATURES: a->value = 0x809; break;
        case DRM_PANFROST_PARAM_MEM_FEATURES: a->value = 1; break;
        case DRM_PANFROST_PARAM_MMU_FEATURES: a->value = 0x2830; break;     /* 48-bit */
        case DRM_PANFROST_PARAM_MAX_THREADS:
        case DRM_PANFROST_PARAM_THREAD_MAX_WORKGROUP_SZ:
        case DRM_PANFROST_PARAM_THREAD_MAX_BARRIER_SZ: a->value = 256; break;
        case DRM_PANFROST_PARAM_TEXTURE_FEATURES0:
        case DRM_PANFROST_PARAM_TEXTURE_FEATURES1:
        case DRM_PANFROST_PARAM_TEXTURE_FEATURES2:
        case DRM_PANFROST_PARAM_TEXTURE_FEATURES3: a->value = 0xFFFFFFFF; break;
        case DRM_PANFROST_PARAM_SYSTEM_TIMESTAMP: a->value = 0; break;
        case DRM_PANFROST_PARAM_SYSTEM_TIMESTAMP_FREQUENCY: a->value = 24000000; break;
        case DRM_PANFROST_PARAM_ALLOWED_JM_CTX_PRIORITIES: a->value = 3; break;
        case DRM_PANFROST_PARAM_SELECTED_COHERENCY: a->value = DRM_PANFROST_GPU_COHERENCY_NONE; break;
        default: a->value = 0; break;
        }
        return 0;
    }
    case DRM_PANFROST_CREATE_BO: {
        struct drm_panfrost_create_bo *a = arg;
        uint32_t h, size = (a->size + 4095) & ~4095u;
        if ((a->flags & ~7u) || ((a->flags & PANFROST_BO_WB_MMAP) && (a->flags & PANFROST_BO_HEAP)))
            return -EINVAL;
        /* a heap (the tiler's, 128 MB) gets memory as the GPU uses it: never here */
        if (!(h = new_bo(a->flags & PANFROST_BO_HEAP ? 4096 : size)))
            return -ENOMEM;
        if (a->flags & PANFROST_BO_WB_MMAP) {
            bos[h].mem = calloc(1, size);
            bos[h].clean = calloc(1, size);
            if (!bos[h].mem || !bos[h].clean) {
                free(bos[h].mem); free(bos[h].clean); free(bos[h].p);
                memset(&bos[h], 0, sizeof bos[h]);
                return -ENOMEM;
            }
        }
        a->handle = h;
        a->offset = (uintptr_t) bos[h].p;
        return 0;
    }
    case DRM_PANFROST_MMAP_BO: {
        struct drm_panfrost_mmap_bo *a = arg;
        if (a->handle >= MAX_BOS || !bos[a->handle].p)
            return -ENOENT;
        a->offset = (uintptr_t) bos[a->handle].p;
        return 0;
    }
    case DRM_PANFROST_GET_BO_OFFSET: {
        struct drm_panfrost_get_bo_offset *a = arg;
        if (a->handle >= MAX_BOS || !bos[a->handle].p)
            return -ENOENT;
        a->offset = (uintptr_t) bos[a->handle].p;
        return 0;
    }
    case DRM_PANFROST_SYNC_BO: {
        struct drm_panfrost_sync_bo *a = arg;
        const struct drm_panfrost_bo_sync_op *op = (const struct drm_panfrost_bo_sync_op *) (uintptr_t) a->ops;
        uint32_t i;
        for (i = 0; i < a->op_count; i++) {
            if (op[i].handle >= MAX_BOS || !bos[op[i].handle].p)
                return -ENOENT;
            if (op[i].offset > bos[op[i].handle].size || op[i].size > bos[op[i].handle].size - op[i].offset)
                return -EINVAL;
            if (bos[op[i].handle].mem)
                pan_sync(op[i].handle, op[i].offset, op[i].size, op[i].type == PANFROST_BO_SYNC_CPU_CACHE_FLUSH_AND_INVALIDATE);
        }
        return 0;
    }
    case DRM_PANFROST_QUERY_BO_INFO: {
        struct drm_panfrost_query_bo_info *a = arg;
        if (a->handle >= MAX_BOS || !bos[a->handle].p)
            return -ENOENT;
        a->extra_flags = 0;
        a->create_flags = bos[a->handle].mem ? PANFROST_BO_WB_MMAP : 0;
        return 0;
    }
    case DRM_PANFROST_MADVISE: {
        struct drm_panfrost_madvise *a = arg;
        a->retained = 1;
        return 0;
    }
    case DRM_PANFROST_JM_CTX_CREATE: {
        struct drm_panfrost_jm_ctx_create *a = arg;
        a->handle = 1;
        return 0;
    }
    case DRM_PANFROST_SUBMIT:
        pan_job(arg);
        return 0;
    case DRM_PANFROST_WAIT_BO:
    case DRM_PANFROST_SET_LABEL_BO:
    case DRM_PANFROST_JM_CTX_DESTROY:
        return 0;
    default:
        return -EINVAL;
    }
}

static int get_param(struct drm_v3d_get_param *a)
{
    switch (a->param) {
    case DRM_V3D_PARAM_V3D_CORE0_IDENT0: a->value = 0x04443356; break;   /* "V3D", 4 */
    case DRM_V3D_PARAM_V3D_CORE0_IDENT1: a->value = 0x40000422; break;   /* .2, 2 slices x 4 QPUs, VPM 4 x 8 KB */
    case DRM_V3D_PARAM_V3D_CORE0_IDENT2: a->value = 0; break;
    case DRM_V3D_PARAM_V3D_HUB_IDENT1:   a->value = 0; break;
    case DRM_V3D_PARAM_V3D_HUB_IDENT2:   a->value = 0; break;
    case DRM_V3D_PARAM_V3D_HUB_IDENT3:   a->value = 14 << 8; break;      /* rev 14 */
    case DRM_V3D_PARAM_V3D_UIFCFG:       a->value = 0; break;
    case DRM_V3D_PARAM_SUPPORTS_TFU:
    case DRM_V3D_PARAM_SUPPORTS_CSD:
    case DRM_V3D_PARAM_SUPPORTS_CACHE_FLUSH: a->value = 1; break;
    case DRM_V3D_PARAM_GLOBAL_RESET_COUNTER:
    case DRM_V3D_PARAM_CONTEXT_RESET_COUNTER: a->value = 0; break;
    default: return -EINVAL;                /* perfmon, multisync, CPU queue, super pages */
    }
    return 0;
}

int drm_riscos_fake_ioctl(unsigned long request, void *arg)
{
    if (request == DRM_IOCTL_RISCOS_IMPORT_MEMORY) {   /* the program's memory as a BO */
        struct drm_riscos_import_memory *a = arg;
        uint32_t h;
        if (!a->size || (a->size & 4095) || (a->address & 4095) || (a->flags & ~DRM_RISCOS_IMPORT_UNCACHED))
            return -EINVAL;
        for (h = 1; h < MAX_BOS && bos[h].p; h++)
            ;
        if (h == MAX_BOS)
            return -ENOMEM;
        bos[h].p = (void *) (uintptr_t) a->address;
        bos[h].size = a->size;
        bos[h].imported = 1;
        a->handle = h;
        a->offset = (uint32_t) a->address;
        return 0;
    }
    if (((request >> 8) & 0xff) != DRM_IOCTL_BASE)
        return 0;                           /* RISC OS sync files: nothing to wait for */
    if (kind && nr(request) >= DRM_COMMAND_BASE && (kind != 3 || nr(request) < 0xA0))   /* (0xA0 on: DRM's own again, sync objects) */
        return kind == 1 ? vc4_ioctl(request, arg) : kind == 2 ? etnaviv_ioctl(request, arg) : panfrost_ioctl(request, arg);
    switch (nr(request)) {
    case DRM_COMMAND_BASE + DRM_V3D_GET_PARAM:
        return get_param(arg);
    case DRM_COMMAND_BASE + DRM_V3D_CREATE_BO: {
        struct drm_v3d_create_bo *a = arg;
        uint32_t h;
        for (h = 1; h < MAX_BOS && bos[h].p; h++)
            ;
        if (h == MAX_BOS)
            return -ENOMEM;
        if (posix_memalign(&bos[h].p, 4096, (a->size + 4095) & ~4095u))
            bos[h].p = NULL;
        if (!bos[h].p)
            return -ENOMEM;
        memset(bos[h].p, 0, a->size);
        bos[h].size = a->size;
        bos[h].imported = 0;              /* (DRM_RISCOS_BO_CPU_CACHED: all fake BOs are cached) */
        a->handle = h;
        a->offset = (uint32_t) (uintptr_t) bos[h].p;
        return 0;
    }
    case DRM_COMMAND_BASE + DRM_V3D_MMAP_BO: {
        struct drm_v3d_mmap_bo *a = arg;
        if (a->handle >= MAX_BOS || !bos[a->handle].p)
            return -ENOENT;
        a->offset = (uintptr_t) bos[a->handle].p;
        return 0;
    }
    case DRM_COMMAND_BASE + DRM_V3D_GET_BO_OFFSET: {
        struct drm_v3d_get_bo_offset *a = arg;
        if (a->handle >= MAX_BOS || !bos[a->handle].p)
            return -ENOENT;
        a->offset = (uint32_t) (uintptr_t) bos[a->handle].p;
        return 0;
    }
    case DRM_COMMAND_BASE + DRM_V3D_WAIT_BO: {
        /* as a module answers a busy check (timeout 0) on a BO still in
           use: Linux's ETIME, -62 (the answers here are Linux's numbers,
           as a module's are). Nothing runs here, so every BO is idle;
           one busy check in four says busy all the same, so that both of
           Mesa's paths (reuse from its BO cache, and a new BO) are used. */
        static unsigned checks;
        struct drm_v3d_wait_bo *a = arg;
        return a->timeout_ns == 0 && (checks++ & 3) == 0 ? -62 : 0;
    }
    case DRM_COMMAND_BASE + DRM_V3D_SUBMIT_CL:
    case DRM_COMMAND_BASE + DRM_V3D_SUBMIT_TFU:
    case DRM_COMMAND_BASE + DRM_V3D_SUBMIT_CSD:
        return 0;
    case 0x09: {                            /* GEM_CLOSE */
        struct drm_gem_close *a = arg;
        if (a->handle < MAX_BOS && bos[a->handle].p) {
            if (!bos[a->handle].imported)
                free(bos[a->handle].p);
            free(bos[a->handle].mem);
            free(bos[a->handle].clean);
            memset(&bos[a->handle], 0, sizeof bos[0]);
        }
        return 0;
    }
    case 0x00: {                            /* VERSION: as V3DRender (VC4Render, EtnaRender) would answer it */
        struct drm_version *a = arg;
        const char *n = drm_riscos_fake_name();
        size_t l = strlen(n);
        a->version_major = 1;
        a->version_minor = kind == 2 ? 4 : kind == 3 ? 6 : 0;
        a->version_patchlevel = 0;
        if (a->name && a->name_len >= l) memcpy(a->name, n, l);
        if (a->date && a->date_len >= 8) memcpy(a->date, "20260515", 8);
        if (a->desc && a->desc_len >= 9) memcpy(a->desc, "V3DM$Fake", 9);
        a->name_len = l;
        a->date_len = 8;
        a->desc_len = 9;
        return 0;
    }
    case 0x0c: {                            /* GET_CAP */
        struct drm_get_cap *a = arg;
        a->value = a->capability == DRM_CAP_SYNCOBJ && (kind == 0 || kind == 3);
        return 0;
    }
    case 0xBF: {                            /* SYNCOBJ_CREATE */
        struct drm_syncobj_create *a = arg;
        a->handle = ++syncobjs;
        return 0;
    }
    case 0xC1: {                            /* SYNCOBJ_HANDLE_TO_FD: a sync file, always signalled */
        struct drm_syncobj_handle *a = arg;
        a->fd = 1;
        return 0;
    }
    default:                                /* other sync object requests: done */
        return 0;
    }
}
