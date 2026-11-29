/*
 * v3dm_stubs.c - what Mesa's v3d driver refers to but riscos-mesa's
 * frontend never uses on RISC OS. renderonly (a separate display device
 * importing the GPU's buffers, as on Linux with KMS) is only reached with
 * the renderonly object v3dm.c doesn't give, and Mesa leaves its code out
 * of libgallium where the system has no KMS.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <stddef.h>

struct renderonly;
struct renderonly_scanout;
struct pipe_resource;
struct winsys_handle;

void renderonly_scanout_destroy(struct renderonly_scanout *scanout, struct renderonly *ro);
struct renderonly_scanout *renderonly_create_gpu_import_for_resource(struct pipe_resource *rsc,
                                                                     struct renderonly *ro,
                                                                     struct winsys_handle *out_handle);

void renderonly_scanout_destroy(struct renderonly_scanout *scanout, struct renderonly *ro)
{
    (void) scanout; (void) ro;
}

struct renderonly_scanout *renderonly_create_gpu_import_for_resource(struct pipe_resource *rsc,
                                                                     struct renderonly *ro,
                                                                     struct winsys_handle *out_handle)
{
    (void) rsc; (void) ro; (void) out_handle;
    return NULL;
}

/* The shader cache's identity (Mesa's v3d_disk_cache.c, riscos-mesa's
 * patch): build-v3d.sh passes Mesa's version, a hash of the RISC OS patch
 * and the commit, so a new GPU library never uses an older one's shaders. */
#ifndef RISCOS_MESA_CACHE_ID
#define RISCOS_MESA_CACHE_ID "riscos-mesa-unknown"
#endif
const char *riscos_mesa_cache_id(void);
const char *riscos_mesa_cache_id(void)
{
    return RISCOS_MESA_CACHE_ID;
}

/* Mesa's single-file and database caches call flock(), which UnixLib
 * doesn't have; riscos-mesa only uses the multi-file cache (disk_cache.c),
 * so these are never reached, but they're linked. */
int flock(int fd, int operation);
int flock(int fd, int operation)
{
    (void) fd; (void) operation;
    return 0;
}
