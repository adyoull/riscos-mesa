/* v3dm_etna.h: v3dm's calls into Mesa's etnaviv driver (v3dm_etna.c).
   SPDX-License-Identifier: MIT
   Copyright (c) 2026 Andrew Youll */
#ifndef V3DM_ETNA_H
#define V3DM_ETNA_H
#include <stdint.h>

struct pipe_context;
struct pipe_resource;
struct pipe_screen;

/* EtnaRender's source layouts in V3DRender's 'R' 4 (its drm_riscos.h:
   proposed for RISC3D's layouts 5-8, which they mirror) */
#define V3DM_ETNA_TILED      0x100u     /* 4x4-pixel tiles in rows */
#define V3DM_ETNA_SUPERTILED 0x200u     /* 64x64 supertiles of 4x4 tiles */
#define V3DM_ETNA_MULTI      0x400u     /* split between two pixel pipes */

struct v3dm_etna_src {
    uint32_t handle, flags;
    uint32_t stride;                    /* bytes a row (of the padded width, if tiled) */
    uint32_t padded_height;             /* tiled: Mesa's; linear: 0 */
    uint32_t offset;
    int bgra_in_memory;                 /* an RGBA format stored B, G, R, A: the fourcc's R and B swapped */
};

void v3dm_etna_resolve(struct pipe_context *pipe, struct pipe_resource *res);
int v3dm_etna_source(struct pipe_resource *res, struct v3dm_etna_src *s);
int v3dm_etna_no_memory(struct pipe_resource *res);
int v3dm_etna_oom(void);
const char *v3dm_etna_layout_name(struct pipe_resource *res);
int v3dm_etna_import(struct pipe_screen *screen, uint32_t handle, uint32_t size);
void v3dm_etna_import_done(void);
void v3dm_etna_sync(struct pipe_resource *res, int for_read, int changed);
int v3dm_etna_wait(struct pipe_screen *screen, uint32_t fence);
uint32_t v3dm_etna_fence_number(void *fence);
uint32_t v3dm_etna_seqno(struct pipe_resource *res);
/* (20.3.5-32) res's level 0 marked newer than Mesa's copies of it (the
   GPU's 2D core wrote it) */
void v3dm_etna_changed(struct pipe_resource *res);
/* (20.3.5-32) res's buffer's handle in the GPU module (0: none) */
uint32_t etna_resource_handle(struct pipe_resource *res);
int v3dm_etna_samples_directly(struct pipe_resource *res);
/* (20.3.5-32) a module buffer held by Mesa's etnaviv, cleaned for the GPU */
void *v3dm_etna_bo_hold(struct pipe_screen *screen, uint32_t handle, uint32_t size);
void v3dm_etna_bo_clean(void *bo);
void v3dm_etna_bo_release(void *bo);

#endif
