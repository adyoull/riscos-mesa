/* v3dm_etna.c: what v3dm's present needs from Mesa's etnaviv driver
   (EtnaRender, the i.MX6's Vivante GPU), kept apart from v3dm.c so that
   etnaviv's headers and v3d's don't meet.

   SPDX-License-Identifier: MIT
   Copyright (c) 2026 Andrew Youll */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "etnaviv/etnaviv_resource.h"
#include "etnaviv/etnaviv_screen.h"
#include "etnaviv/etnaviv_tiling.h"
#include "etnaviv/etnaviv_format.h"
#include "drm/etnaviv_drmif.h"
#include "v3dm_etna.h"

/* res made ready to be read by another engine: drawing kept in a
   separate render buffer copied back, and tile status resolved (Mesa's
   flush_resource, as before a buffer is shown on Linux) */
void v3dm_etna_resolve(struct pipe_context *pipe, struct pipe_resource *res)
{
    pipe->flush_resource(pipe, res);
}

static void *v3dm_etna_imported;
/* (20.3.5-32test16) held from v3dm_etna_import to v3dm_etna_import_done: a
   YUV image's copy is made at its first bind, in any thread, while another
   may be making an image */
static simple_mtx_t import_lock = SIMPLE_MTX_INITIALIZER;

int v3dm_etna_source(struct pipe_resource *res, struct v3dm_etna_src *s)
{
    struct etna_resource *rsc = etna_resource(res);
    struct etna_resource_level *lv = &rsc->levels[0];
    memset(s, 0, sizeof *s);
    /* After flush_resource the memory is up to date. A resolve in place
       leaves the tile status valid, marked flushed (it still matches the
       memory), so that's what's checked: not whether there's tile status */
    if (!rsc->bo || res->nr_samples > 1 || etna_resource_level_needs_flush(lv))
        return -EINVAL;                 /* (not resolved: plotted) */
    /* the pixel engine stores RGBA formats as B, G, R, A (Mesa's RB_SWAP
       formats; only shared buffers are put back in RGBA order) */
    s->bgra_in_memory = translate_pe_format_rb_swap(res->format) && !rsc->shared;
    s->handle = etna_bo_handle(rsc->bo);
    s->stride = lv->stride;
    s->offset = lv->offset;
    switch (rsc->layout) {
    case ETNA_LAYOUT_LINEAR:
        break;
    case ETNA_LAYOUT_TILED:
        s->flags = V3DM_ETNA_TILED;
        s->padded_height = lv->padded_height;
        break;
    case ETNA_LAYOUT_SUPER_TILED:
        s->flags = V3DM_ETNA_SUPERTILED;
        s->padded_height = lv->padded_height;
        break;
    case ETNA_LAYOUT_MULTI_TILED:
        s->flags = V3DM_ETNA_TILED | V3DM_ETNA_MULTI;
        s->padded_height = lv->padded_height;
        break;
    case ETNA_LAYOUT_MULTI_SUPERTILED:
        s->flags = V3DM_ETNA_SUPERTILED | V3DM_ETNA_MULTI;
        s->padded_height = lv->padded_height;
        break;
    default:
        return -EINVAL;
    }
    return s->offset ? -EINVAL : 0;     /* (EtnaRender reads the frame from the BO's start) */
}

/* (from 20.3.5-29test22) the program's memory, imported through
   GEM_USERPTR as handle (size bytes), known to Mesa's etnaviv, so
   resource_from_handle (WINSYS_HANDLE_TYPE_KMS) takes it: 0, or -1 */
int v3dm_etna_import(struct pipe_screen *screen, uint32_t handle, uint32_t size)
{
    struct etna_bo *bo = etna_bo_from_handle_riscos(etna_screen(screen)->dev, handle, size);
    if (!bo)
        return -1;
    simple_mtx_lock(&import_lock);
    v3dm_etna_imported = bo;
    return 0;
}

/* the import's own hold, once a resource has it */
void v3dm_etna_import_done(void)
{
    if (v3dm_etna_imported)
        etna_bo_del((struct etna_bo *) v3dm_etna_imported);
    v3dm_etna_imported = NULL;
    simple_mtx_unlock(&import_lock);
}

/* An imported image's memory made right for the CPU (for_read: the GPU's
   writes waited for and the processor's cache of it dropped, so the
   program reads what the GPU drew) or for the GPU (the program's writes
   cleaned out of the processor's cache), as Linux's etnaviv does for user
   memory, with CPU_PREP and CPU_FINI */
void v3dm_etna_sync(struct pipe_resource *res, int for_read, int changed)
{
    struct etna_resource *rsc = etna_resource(res);
    if (!rsc || !rsc->bo)
        return;
    if (!etna_bo_cpu_prep(rsc->bo, for_read ? DRM_ETNA_PREP_READ : DRM_ETNA_PREP_WRITE))
        etna_bo_cpu_fini(rsc->bo);
    if (!for_read && changed)           /* (the program may have written it: newer than Mesa's copies) */
        etna_resource_level_mark_changed(&rsc->levels[0]);
}

/* the GPU had no memory for res: it has a stand-in, which isn't drawn */
int v3dm_etna_no_memory(struct pipe_resource *res)
{
    return etna_bo_is_stand_in(etna_resource(res)->bo);
}

int v3dm_etna_oom(void)
{
    return etna_riscos_oom_count();
}

/* res's layout, for V3DM$Trace */
const char *v3dm_etna_layout_name(struct pipe_resource *res)
{
    switch (etna_resource(res)->layout) {
    case ETNA_LAYOUT_LINEAR:           return "linear";
    case ETNA_LAYOUT_TILED:            return "4x4 tiled";
    case ETNA_LAYOUT_SUPER_TILED:      return "supertiled";
    case ETNA_LAYOUT_MULTI_TILED:      return "split 4x4 tiled";
    case ETNA_LAYOUT_MULTI_SUPERTILED: return "split supertiled";
    default:                           return "another layout";
    }
}

/* (20.3.5-32) etnaviv's pipe_fence_handle, as etnaviv_fence.c has it
   (private there; Mesa 26.1.6's, which this library is built with): the
   fence's number is the submit's timestamp */
struct v3dm_etna_fence_mirror {
    struct pipe_reference reference;
    struct etna_screen *screen;
    int fence_fd;
    uint32_t timestamp;
};

uint32_t v3dm_etna_fence_number(void *fence)
{
    return fence ? ((struct v3dm_etna_fence_mirror *) fence)->timestamp : 0;
}

/* (20.3.5-32) res's level 0 sequence number: changes when the GPU's
   resolve (or anything else) writes it, so an image not written since it
   was last made right for the CPU needn't be again */
uint32_t v3dm_etna_seqno(struct pipe_resource *res)
{
    return res ? etna_resource(res)->levels[0].seqno : 0;
}

/* (20.3.5-32) res's level 0 marked newer than Mesa's copies of it (its
   tiled copy for sampling is made again before it's next sampled) */
void v3dm_etna_changed(struct pipe_resource *res)
{
    if (res)
        etna_resource_level_mark_changed(&etna_resource(res)->levels[0]);
}

/* (20.3.5-32) 1 if the GPU samples res as it is (its layout is one the
   texture unit reads: linear on a GPU with LINEAR_TEXTURE_SUPPORT, as
   etnaviv_texture.c decides), 0 if Mesa's etnaviv samples a tiled copy
   made by the resolve engine */
int v3dm_etna_samples_directly(struct pipe_resource *res)
{
    struct etna_resource *rsc = etna_resource(res);
    struct etna_screen *screen = etna_screen(res->screen);
    if (rsc->layout == ETNA_LAYOUT_LINEAR)
        return VIV_FEATURE(screen, ETNA_FEATURE_LINEAR_TEXTURE_SUPPORT);
    return rsc->layout == ETNA_LAYOUT_TILED;
}

uint32_t etna_resource_handle(struct pipe_resource *res)
{
    struct etna_resource *rsc = res ? etna_resource(res) : NULL;
    return rsc && rsc->bo ? etna_bo_handle(rsc->bo) : 0;
}

/* (20.3.5-32) a GPU module buffer (handle, size bytes) held by Mesa's
   etnaviv for its CPU_PREP and CPU_FINI: the hold, or NULL (the handle is
   closed then). v3dm_etna_bo_release lets it go (and closes the handle
   when nothing else holds it) */
void *v3dm_etna_bo_hold(struct pipe_screen *screen, uint32_t handle, uint32_t size)
{
    return etna_bo_from_handle_riscos(etna_screen(screen)->dev, handle, size);
}

/* the processor's writes to the buffer's memory cleaned out of its
   cache, so the GPU reads them */
void v3dm_etna_bo_clean(void *bo)
{
    if (bo && !etna_bo_cpu_prep((struct etna_bo *) bo, DRM_ETNA_PREP_WRITE))
        etna_bo_cpu_fini((struct etna_bo *) bo);
}

void v3dm_etna_bo_release(void *bo)
{
    if (bo)
        etna_bo_del((struct etna_bo *) bo);
}

/* the present's fence ended (0: done, else a negative errno) */
int v3dm_etna_wait(struct pipe_screen *screen, uint32_t fence)
{
    struct etna_screen *es = etna_screen(screen);
    if (!fence)
        return 0;
    return etna_pipe_wait_ns(es->pipe, fence, 5000000000ull) ? -EIO : 0;
}
