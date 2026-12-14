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

/* the present's fence ended (0: done, else a negative errno) */
int v3dm_etna_wait(struct pipe_screen *screen, uint32_t fence)
{
    struct etna_screen *es = etna_screen(screen);
    if (!fence)
        return 0;
    return etna_pipe_wait_ns(es->pipe, fence, 5000000000ull) ? -EIO : 0;
}
