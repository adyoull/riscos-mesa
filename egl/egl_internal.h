/*
 * egl_internal.h - what the parts of riscos-mesa's EGL share: limits, SWI
 * numbers, the object types, the lock, and the helpers one part uses from
 * another. MIT licence (see LICENSE).
 *
 * The library is one compilation unit: egl_riscos.c includes this, then
 * each file in parts/. Every part also includes this header itself (the
 * include guard makes that a no-op in the build), so an editor or a tool
 * such as clangd can make sense of a part on its own. Everything is
 * static: nothing here is visible to programs linking libEGL.a.
 */
#ifndef EGL_INTERNAL_H
#define EGL_INTERNAL_H

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <pthread.h>

#define EGL_EGLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <EGL/eglext_riscos.h>
#include <GL/osmesa.h>

#include <kernel.h>
#include <swis.h>

/* DispmanX compatibility: libbcm_host provides these when it's linked. */
#include "riscos_dispmanx.h"
#pragma weak __riscos_dispmanx_window
#pragma weak __riscos_dispmanx_placement
#pragma weak __riscos_dispmanx_swapped

#ifndef OSMESA_ES1_PROFILE                  /* riscos-mesa's Mesa patch */
#define OSMESA_ES1_PROFILE 0x1001
#define OSMESA_ES2_PROFILE 0x1002
#endif
#define RENDERABLE_BITS (EGL_OPENGL_BIT | EGL_OPENGL_ES_BIT | EGL_OPENGL_ES2_BIT)

#define EGL_RISCOS_VENDOR  "riscos-mesa"
#define EGL_RISCOS_VERSION "1.4 riscos-mesa (OSMesa)"
#define EGL_RISCOS_EXTENSIONS_KHR \
    "EGL_EXT_buffer_age EGL_EXT_swap_buffers_with_damage " \
    "EGL_KHR_context_flush_control EGL_KHR_create_context EGL_KHR_fence_sync " \
    "EGL_KHR_get_all_proc_addresses EGL_KHR_image EGL_KHR_image_base " \
    "EGL_KHR_image_pixmap EGL_KHR_lock_surface EGL_KHR_lock_surface2 " \
    "EGL_KHR_lock_surface3 EGL_KHR_partial_update EGL_KHR_reusable_sync " \
    "EGL_KHR_surfaceless_context EGL_KHR_swap_buffers_with_damage EGL_KHR_wait_sync "
#define EGL_RISCOS_EXTENSIONS_OWN \
    "EGL_RISCOS_overlay EGL_RISCOS_renderer EGL_RISCOS_wimp_window"
#define EGL_RISCOS_EXTENSIONS EGL_RISCOS_EXTENSIONS_KHR EGL_RISCOS_EXTENSIONS_OWN
/* with the GPU library drawing (images over the program's memory) */
#define EGL_RISCOS_EXTENSIONS_GPU \
    EGL_RISCOS_EXTENSIONS_KHR "EGL_RISCOS_gl_thread EGL_RISCOS_image_memory " EGL_RISCOS_EXTENSIONS_OWN
/* (20.3.5-32) and the GPU able to convert YUV pictures now */
#define EGL_RISCOS_EXTENSIONS_GPU_YUV \
    EGL_RISCOS_EXTENSIONS_KHR "EGL_RISCOS_gl_thread EGL_RISCOS_image_memory EGL_RISCOS_image_memory_yuv " EGL_RISCOS_EXTENSIONS_OWN
/* Client extensions: eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS) */
#define EGL_RISCOS_CLIENT_EXTENSIONS \
    "EGL_EXT_client_extensions EGL_EXT_platform_base " \
    "EGL_KHR_client_get_all_proc_addresses EGL_KHR_debug EGL_MESA_platform_surfaceless " \
    "EGL_RISCOS_platform_wimp"

#define MAGIC_DISPLAY 0x444C4745   /* "EGLD" */
#define MAGIC_SURFACE 0x534C4745   /* "EGLS" */
#define MAGIC_CONTEXT 0x434C4745   /* "EGLC" */
#define MAGIC_SYNC    0x594C4745   /* "EGLY" */
#define MAGIC_IMAGE   0x494C4745   /* "EGLI" */
#define MAX_DAMAGE    16           /* more rectangles than this: use their bounds */

#define LAYOUT_TBGR 0              /* 0x00BBGGRR: R,G,B,X in memory = OSMESA_RGBA */
#define LAYOUT_TRGB 1              /* 0x00RRGGBB: B,G,R,X in memory = OSMESA_BGRA */
#define LAYOUT_565  2              /* 16 bits: red in bits 0-4, blue in 11-15, as RISC OS's
                                      5:6:5 (sprite type 10, a C64K mode) = OSMESA_RGB_565_RISCOS */
#define LAYOUT_BYTES(l) ((l) == LAYOUT_565 ? 2 : 4)    /* bytes a pixel */
#define MODEFLAG_TRGB 0x4000
#define MODEFLAG_565  0x0080       /* a 16 bpp mode is 5:6:5 (else 1:5:5:5) */

/* Native window handles that aren't Wimp windows */
#define HANDLE_SCREEN   (-1)       /* the whole screen (EGL_RISCOS_SCREEN_WINDOW) */
#define HANDLE_DISPMANX (-3)       /* a DispmanX element (libbcm_host) */

/* OS_SpriteOp reason codes: +256 sprite given by name in a user area,
   +512 by pointer */
#define SPRITEOP_CREATE     (256 + 15)
#define SPRITEOP_PUT_USER   (512 + 34)     /* PutSpriteUserCoords */
#define SPRITEOP_PUT_SCALED (512 + 52)     /* PutSpriteScaled */

/* OS_Byte reason codes */
#define OSBYTE_WAIT_VSYNC    19
#define OSBYTE_DRAW_BANK     112           /* screen bank the VDU draws into */
#define OSBYTE_DISPLAY_BANK  113           /* screen bank the display shows */
#define OSBYTE_VSYNC_COUNT   176           /* counts down once a vsync */

#define WINDOW_FLAG_OPEN (1 << 16)         /* Wimp window flags: the window is open */
#define SWI_X_BIT 0x20000                  /* the "X" (return errors) SWI bit */

/* Largest pbuffer: OSMesa's largest buffer (Mesa's SWRAST_MAX_WIDTH/HEIGHT,
   set by patches/mesa riscos-size-limit). The EGL host harness checks
   they agree. */
#define MAX_PBUFFER 4096
#define MAX_SWAP_INTERVAL 4
#define MAX_BANKS 3
/* Window surface sprites smaller than this get extra (unused, clipped off)
   rows. On the Pi 4 (RISC OS 5) a small sprite kept showing the image it
   had when first plotted - black, or a frozen frame - while 400x300 and
   bigger ones updated: something caches small sprites between plots.
   Cleaning the CPU cache or using SpriteOp 52 didn't help; padding did. */
#define MIN_SPRITE_BYTES (1024 * 1024)

/* EGL_WINDOW_SCALE_RISCOS and EGL$WindowScale: 1 to this */
#define MAX_WINDOW_SCALE 4

/* 32bpp sprite type 6 (0x00BBGGRR) at the screen's resolution, so it plots
   pixel for pixel: 90 dpi in a normal (EX1 EY1) mode, 180 dpi in a high
   resolution (EX0 EY0) one. */
#define SPRITE_MODE_TYPE6_EIG(xeig, yeig) \
    (1 | ((180 >> (xeig)) << 1) | ((180 >> (yeig)) << 14) | (6 << 27))
/* 16bpp 5:6:5 sprite type 10 (red in bits 0-4), likewise */
#define SPRITE_MODE_TYPE10_EIG(xeig, yeig) \
    (1 | ((180 >> (xeig)) << 1) | ((180 >> (yeig)) << 14) | (10 << 27))

#ifndef Wimp_GetWindowState
#define Wimp_GetWindowState 0x400CB
#endif
#ifndef Wimp_RedrawWindow
#define Wimp_RedrawWindow   0x400C8
#endif
#ifndef Wimp_UpdateWindow
#define Wimp_UpdateWindow   0x400C9
#endif
#ifndef Wimp_GetRectangle
#define Wimp_GetRectangle   0x400CA
#endif
#ifndef OS_ReadDynamicArea
#define OS_ReadDynamicArea  0x5C
#ifndef OS_Hardware
#define OS_Hardware         0x7A
#endif
#ifndef OS_ReadMonotonicTime
#define OS_ReadMonotonicTime 0x42
#endif
#endif
#ifndef OS_ChangeDynamicArea
#define OS_ChangeDynamicArea 0x2A
#endif
#ifndef OS_ScreenMode
#define OS_ScreenMode       0x65
#endif
#ifndef OS_SetVarVal
#define OS_SetVarVal        0x24
#endif
#ifndef OS_SWINumberFromString
#define OS_SWINumberFromString 0x39
#endif
#ifndef Wimp_ReadSysInfo
#define Wimp_ReadSysInfo    0x400F2
#endif

/* ------------------------------------------------------------------ */
/* Objects                                                             */

typedef struct egl_config {
    EGLint id;
    EGLint depth, stencil;
    int layout;
    int rank;                   /* sorts before depth: 0 the screen's own depth's configs
                                   (565 first in a 16 bpp desktop), 1 the others */
} egl_config;

enum { SURF_WINDOW, SURF_PBUFFER, SURF_PIXMAP };

/* egl_surface.ovl_state (parts/overlay.c) */
#define OVL_OFF      0          /* no overlay (yet): the sprite is plotted */
#define OVL_ON       1          /* an overlay exists */
#define OVL_FAILED   2          /* gave up until the size or mode changes */
#define OVL_MAX_BANKS 3         /* overlay buffers: 3, else 2 */

/* A rectangle of a surface's pixels, from its top left; x1/y1 exclusive,
   empty when x0 >= x1 or y0 >= y1 */
typedef struct { int x0, y0, x1, y1; } px_rect;
/* A few such rectangles: what has changed, kept apart so that changes far
   from each other aren't joined into one big box (px_rect_list_add) */
#define PX_RECT_LIST_MAX 8
typedef struct { int n; px_rect r[PX_RECT_LIST_MAX]; } px_rect_list;

struct r3d_context;            /* RISC3D (parts/risc3d.c) */
struct r3d_gl_function;
/* libOSMesa's RISC3D switch (osmesa/r3d_switch.h): the gl functions of
   the RISC3D route in use, the command stream's or the GPU library's */
const struct r3d_gl_function *r3d_functions(void);
int r3d_in_program(void);
int r3d_draw_into(void *pixels, int row_bytes, int width, int height);
int r3d_in_place(const void *pixels);
int r3d_draw_tiled(int on, int width, int height);
struct r3d_context *r3d_create_format(int api, int major, int minor, struct r3d_context *share, int colour_bits);
int r3d_gpu_present(const int *rects, int n);
int r3d_present_scaled(const int *rects, int n, int width, int height);
int r3d_present_pixels(const void *pixels, int row_bytes, int width, int height, unsigned fourcc,
                       const int *rects, int n, int sw, int sh);
void r3d_end_frame(void);
void r3d_end_frame_shown(int overlap);
void r3d_swap_end(void);
int r3d_gpu_overlay(const void *rgba, int width, int height, int stride, unsigned serial, int x, int y);
void (*r3d_gpu_get_proc(const char *name))(void);
void *r3d_gpu_fence_create(void);
int r3d_gpu_fence_wait(void *fence, unsigned long long timeout_ns);
void r3d_gpu_fence_destroy(void *fence);
unsigned r3d_gpu_fence_number(void *fence);
int r3d_can_share(void);
struct r3d_context *r3d_create_shared(int api, int major, int minor, struct r3d_context *share);
int r3d_can_image(void);
void *r3d_image_create(void *pixels, int row_bytes, int width, int height, unsigned fourcc);
void r3d_image_destroy(void *image);
int r3d_image_damage(void *image, const int *rects, int n);
void r3d_image_target(int renderbuffer, unsigned target, void *image);
unsigned r3d_yuv_formats(void);
void *r3d_image_create_yuv(void *base, size_t size, int width, int height, unsigned fourcc,
                           const unsigned *offsets, const unsigned *pitches, unsigned flags);
int r3d_present_yuv(void *image, const int *rects, int n, int sw, int sh);
void r3d_present_late(int on);
void r3d_gl_thread(int buffers);        /* (version 18) */
int r3d_has_gl_thread(struct r3d_context *ctx);
const char *r3d_error(void);

#include "r3d_hud.h"         /* RISC3D's stats panel (risc3d/lib) */

typedef struct egl_surface {
    EGLint magic;
    int kind;
    const egl_config *cfg;
    int w, h;                   /* pixels */
    int stride;                 /* pixels per row */
    void *pixels;               /* what OSMesa renders into */
    EGLint render_buffer;       /* what the app asked for */
    EGLint swap_behavior;
    int swap_interval;
    /* window */
    int handle;                 /* Wimp window handle, HANDLE_SCREEN or HANDLE_DISPMANX */
    int dmx;                    /* DispmanX element (handle HANDLE_DISPMANX) */
    int fixed;                  /* work area rectangle given */
    int wa_x, wa_y;             /* its top left, OS units */
    int pb_w, pb_h;             /* pbuffer: the size asked for (0x0 is kept as 1x1) */
    int pb_largest;             /* pbuffer: EGL_LARGEST_PBUFFER as given */
    int direct;                 /* rendering into screen memory */
    int banks;                  /* > 0: flipping between this many screen banks */
    int draw_bank;              /* bank being drawn (1..banks) */
    int rw, rh;                 /* EGL_RENDER_WIDTH/HEIGHT_RISCOS: render size, scaled to the window or screen (0 = follow it) */
    int scale_want;             /* EGL_WINDOW_SCALE_RISCOS: 1 to 4, or EGL_DONT_CARE (the desktop's) */
    int scale;                  /* the window scale in use now (1 = pixel for pixel) */
    int show_w, show_h;         /* a work area surface with a render size: the size it's shown at (else 0) */
    int bank_vsync;             /* vsync counter (OS_Byte 176) at the last bank switch, -1 none */
    int plot_vsync;             /* full screen, one buffer: the vsync counter at the last plot, -1 none */
    void *bank_addr[MAX_BANKS + 1];
    int no_banks;               /* don't try screen banks (failed, or preserved contents wanted) */
    int want_banks;             /* banks asked for at creation: 0 (sprite plot), 2 or 3 */
    int *area;                  /* malloc'd sprite area */
    void *area_mem;             /* what was malloc'd for it, when area isn't (page-aligned pixels) */
    int *sprite;                /* sprite in it */
    int sprite_mode;            /* mode word / selector used to make it */
    int sprite_eig;             /* the screen's xeig << 4 | yeig then (a selector's
                                   address stays the same when its eigs change) */
    int sprite_h;               /* rows in the sprite: > h when padded (see MIN_SPRITE_BYTES) */
    /* hardware overlay (parts/overlay.c) */
    int ovl_want;               /* EGL_OVERLAY_RISCOS: 1 program asked, 0 program refused, -1 unset (EGL$Overlay decides) */
    int ovl_state;              /* OVL_OFF, OVL_ON, OVL_FAILED */
    int ovl_id, ovl_type;       /* VideoOverlay ID (0 = none); 0 Z-Order, 1 Basic */
    int ovl_min_w, ovl_min_h, ovl_max_w, ovl_max_h; /* shown sizes it can scale to (0 max: any) */
    int ovl_banks, ovl_next, ovl_last;  /* buffers; next to write; last shown (-1 none) */
    int ovl_shown;              /* the overlay is showing the surface */
    int ovl_w, ovl_h, ovl_mode; /* the size and screen mode it was made for */
    int ovl_placed[4];          /* scroll x/y and size last given to SetPosition/SetScale */
    int ovl_vsync;              /* the vsync counter at the last buffer switch */
    int ovl_run, ovl_swap_cs;   /* swaps in a row (each soon after the last), time of the last */
    px_rect_list ovl_stale[OVL_MAX_BANKS]; /* per buffer: what has changed since it was last filled */
    const void *ovl_src;        /* the pixels the buffers were filled from (a new buffer: all stale) */
    /* RISC3D's display plane (parts/risc3d.c) */
    int r3d_ovl;                /* R3O_OFF, R3O_ON, R3O_FAILED */
    struct r3d_context *r3d_ovl_ctx;    /* the context whose plane shows it */
    unsigned int r3d_key;       /* the colour to paint (&BBGGRR) */
    int r3d_place[5];           /* x, y, w, h (pixels) placed or refused at; screen width */
    /* the GPU's present (V3DRender 0.31, parts/risc3d.c) */
    int r3d_pres;               /* drawn in the GPU's tiles, shown by its copy into the screen */
    struct egl_context *r3d_by; /* (20.3.5-33) the RISC3D context last drawing it: its frame is in that
                                   context's GPU buffers, until the context draws another surface */
    struct r3d_context *r3d_into;   /* the RISC3D context last drawing into its pixels in place (20.3.5-30) */
    int r3d_pres_no;            /* the screen (r3dw_mode_key) the present was refused for; 0 none */
    int r3d_pres_drop;          /* refused: go back to plotting at the end of this swap */
    int r3d_pres_ovl_asked;     /* the present asked for once after the overlay was refused */
    int r3d_lpres;              /* r3d_pres for a picture the program writes (EGL_KHR_lock_surface, no context) */
    int r3d_lpres_new;          /* this swap's picture not yet given to the GPU */
    void *yuv_gpu;              /* (20.3.5-32) eglPresentImageRISCOS: the YUV image (the GPU library's) shown
                                   as the surface's picture, presented straight onto the screen; NULL: none */
    int yuv_failed;             /* its last present's -errno (0: shown) */
    int present_late;           /* (20.3.5-32) EGL_PRESENT_LATE_RISCOS: its presents waited for at the next one */
    int r3d_pres_sprite;        /* also read back into its sprite at each swap: the program
                                   replots it from a thread its context isn't current in (20.3.5-30) */
    /* pbuffer */
    void *mem;
    /* buffer age (EGL_EXT_buffer_age), partial update, locking */
    int swaps;                  /* swaps since this buffer was (re)made */
    int age_queried;            /* since the last swap */
    unsigned swap_cs;           /* monotonic time of its last presented swap */
    int swapped;                /* swap_cs is set */
    int n_damage;               /* eglSetDamageRegionKHR for this frame: -1 none */
    EGLint damage[MAX_DAMAGE * 4];
    int locked;                 /* EGL_KHR_lock_surface */
    int ever_locked;
    /* bookkeeping */
    OSMesaBuffer buf;           /* what OSMesa draws into: pixels + depth/stencil */
    int bound;                  /* bindings to current contexts (as draw or read) */
    struct egl_thread *thread;  /* the thread whose contexts bind it */
    int destroy_pending;
    EGLLabelKHR label;
    struct egl_surface *next;
} egl_surface;

/* What eglCreateContext was asked for (EGL_KHR_create_context) */
typedef struct context_request {
    EGLint major, minor, flags, profile;
    int explicit_version, explicit_profile;
    int release_flush;          /* EGL_KHR_context_flush_control */
    int es;                     /* OpenGL ES version: 1 or 2 (0 = desktop GL) */
    int gl_thread;              /* EGL_CONTEXT_GL_THREAD_RISCOS: 0, or 2 or 3 colour buffers */
    int software;               /* EGL_CONTEXT_SOFTWARE_RISCOS: OSMesa even with RISC3D */
} context_request;

typedef struct egl_context {
    EGLint magic;
    const egl_config *cfg;
    OSMesaContext om;           /* NULL for a RISC3D context */
    struct r3d_context *r3d;    /* a RISC3D context (parts/risc3d.c), or NULL */
    int r3d_overlapped;         /* its window swaps overlapped (EGL$Overlapped) */
    EGLenum api;                /* EGL_OPENGL_API or EGL_OPENGL_ES_API */
    int es;                     /* OpenGL ES version: 1 or 2 (0 = desktop GL) */
    int release_flush;          /* EGL_KHR_context_flush_control */
    int surfaceless;            /* has been current without a surface */
    int had_surface;            /* has been current with one */
    struct egl_thread *thread;  /* the thread it is current in, or NULL */
    struct egl_surface *draw, *read;    /* while current (NULL: surfaceless) */
    int destroy_pending;
    EGLLabelKHR label;
    struct egl_context *next;
} egl_context;

typedef struct egl_sync {
    EGLint magic;
    EGLenum type;               /* EGL_SYNC_FENCE_KHR or EGL_SYNC_REUSABLE_KHR */
    EGLint status;              /* EGL_SIGNALED_KHR / EGL_UNSIGNALED_KHR */
    EGLLabelKHR label;
    void *gpu_fence;            /* a GPU context's fence (GPU library 11), until signalled */
    int waiters;                /* threads waiting for gpu_fence with EGL's lock released */
    int destroyed;              /* eglDestroySyncKHR while waited for: the last waiter frees it */
    struct egl_sync *next;
} egl_sync;

typedef struct egl_image {
    EGLint magic;
    const void *sprite;         /* the native pixmap it was made from, or NULL */
    void *gpu;                  /* or (EGL_RISCOS_image_memory) the GPU library's image */
    void *pixels;
    int w, h;
    int layout;                 /* LAYOUT_TBGR or LAYOUT_TRGB */
    int yuv;                    /* (20.3.5-32) an EGL_RISCOS_image_memory_yuv image */
    EGLLabelKHR label;
    struct egl_image *next;
} egl_image;

typedef struct egl_display {
    EGLint magic;
    int initialised;
    egl_config configs[12];
    int nconfigs;
    egl_surface *surfaces;
    egl_context *contexts;
    egl_sync *syncs;
    egl_image *images;
    EGLLabelKHR label;
} egl_display;


/* Per-thread state (EGL 1.4 section 3.1): made the first time a thread
   calls EGL, freed by eglReleaseThread and at thread exit. */
typedef struct egl_thread {
    EGLint error;               /* eglGetError */
    EGLenum api;                /* eglBindAPI */
    egl_context *ctx[2];        /* current context for OpenGL [0] and OpenGL ES [1] */
    egl_context *active;        /* the one drawing: OSMesa's or RISC3D's (see current.c) */
    EGLLabelKHR label;          /* EGL_KHR_debug: eglLabelObjectKHR(THREAD) */
    unsigned int *frame_tmp;    /* r3dw_frame_into's conversion buffer (20.3.5-30: */
    size_t frame_tmp_words;     /*   each thread's own, as glFinish reaches it unlocked) */
} egl_thread;
#define API_SLOT(api) ((api) == EGL_OPENGL_API ? 0 : 1)

/* ------------------------------------------------------------------ */
/* The screen and the Wimp (parts/screen.c)                            */

typedef struct screen_info {
    int flags, xeig, yeig, log2bpp;
    int width, height;          /* pixels */
    void *start;
    int line_length;            /* bytes */
    /* 256 colours or fewer: the colour table last made, and the sprite it's
       from (translation_table). Each swap and redraw reads the screen anew,
       so it's made once for all of its rectangles. */
    const void *table_sprite;
    int table[16];
} screen_info;

typedef struct window_state {
    int handle;
    int x0, y0, x1, y1;         /* visible area, screen OS units */
    int scroll_x, scroll_y;
    int behind, flags;
} window_state;

typedef struct { int x0, y0, x1, y1; } os_rect;    /* screen OS units, x1/y1 exclusive */

/* ------------------------------------------------------------------ */
/* Globals, the lock and errors (egl_riscos.c)                         */

static egl_display display;             /* the one display (initialised in egl_riscos.c) */
static const char *egl_cmd;             /* EGL_KHR_debug: the command being run */
static EGLLabelKHR egl_obj_label;       /* ... and the label of the object it found */
static EGLDEBUGPROCKHR debug_callback;
static int debug_enabled[4];

static egl_thread *thr(void);
static EGLBoolean fail(EGLint error);   /* set the thread's error; returns EGL_FALSE */
static EGLBoolean ok(void);             /* clear it; returns EGL_TRUE */
static int egl_enter(const char *cmd);
static void egl_leave(int *entered);
static int egl_lock(void);

/* Every public function starts with ENTER(): it takes the library's lock
   (recursive: the debug callback and libbcm_host may call back into EGL),
   which is released when the function returns (GCC's cleanup attribute),
   and records the function's name for EGL_KHR_debug. LOCK() takes the
   lock alone, for code Mesa calls. Helpers that take no lock themselves
   must only be called with it held. */
#define ENTER() int egl_entered __attribute__((cleanup(egl_leave), unused)) = egl_enter(__func__)
#define LOCK() int egl_locked __attribute__((cleanup(egl_leave), unused)) = egl_lock()

/* ------------------------------------------------------------------ */
/* Helpers one part uses from another, by the part that defines them   */

/* parts/screen.c */
static void dmx_plot(const egl_surface *surf, const screen_info *s,
                     const riscos_dmx_placement *pl, int base_x, int top_os,
                     os_rect clip);
static int vdu_variable(int var);
static void read_screen(screen_info *s);
static int screen_layout(const screen_info *s);
static int read_mode_variable(int mode, int var, int *value);
static int sprite_mode_for(int layout, const screen_info *s);
static int vsync_counter(void);
static int vsyncs_since(int then);
static void wait_vsyncs(int n);
static int get_window_state(int handle, window_state *ws);
static int wanted_size(const egl_surface *surf, const screen_info *s, int *w, int *h);
static os_rect redraw_clip(const int *block);
static int next_redraw_rect(int *block);
static int window_surface_in(const egl_surface *surf, int handle);
static void shown_size(const egl_surface *surf, const window_state *ws, const screen_info *s,
                       int *w, int *h);
static void shown_area(const egl_surface *surf, const window_state *ws, const screen_info *s,
                       int box[4]);
static void plot_rectangle(const egl_surface *surf, const int *block, const screen_info *s,
                           const os_rect *clip);
static void plot_loop(egl_display *d, int handle, egl_surface *only, int *block, int more);
static void dmx_window_loop(const egl_surface *surf, const screen_info *s,
                            const riscos_dmx_placement *pl, int *block, int more);
static void present(egl_display *d, egl_surface *surf, const screen_info *s,
                    const EGLint *rects, int n);

/* parts/buffers.c */
static void free_buffers(egl_surface *surf);
static int update_window_buffer(egl_surface *surf, const screen_info *s);
static int pixmap_info(void *pixmap, int *w, int *h, int *layout, void **pixels);

/* parts/overlay.c */
static void ovl_destroy(egl_surface *surf);
static void ovl_all_stale(egl_surface *surf);
static void ovl_note_damage(egl_surface *surf, const px_rect *changed, int n);
static int ovl_update(egl_display *d, egl_surface *surf, const screen_info *s, int new_frame);
static void ovl_redraw_rectangle(egl_surface *surf, int *block);
static void ovl_check_all(egl_display *d);

/* parts/risc3d.c (egl_surface.r3d_ovl: zero-copy window surfaces) */
#define R3O_OFF     0           /* frames read back and plotted */
#define R3O_ON      1           /* frames on a display plane, under the key colour */
#define R3O_FAILED  2           /* the plane said no: not until the place or mode changes */
static void r3dw_paint_key(const egl_surface *s, const int *block);
static void r3dw_collect(egl_surface *s, const int *block, const screen_info *scr, const os_rect *clip);
static void r3dw_present_collected(egl_display *d);
static void r3dw_surface_gone(egl_surface *s);
static void r3dw_release_pixels(egl_surface *s);
static void r3dw_context_gone(egl_display *d, struct r3d_context *r);

/* parts/validation.c */
static egl_display *get_display(EGLDisplay dpy, int need_init);
static const egl_config *get_config(egl_display *d, EGLConfig config);
static egl_surface *get_surface(egl_display *d, EGLSurface surface);
static egl_context *get_context(egl_display *d, EGLContext context);
static void unlink_surface(egl_display *d, egl_surface *surf);
static void unlink_context(egl_display *d, egl_context *ctx);

/* parts/configs.c */
static int config_attrib(const egl_config *c, EGLint attrib, EGLint *value);
static void make_configs(egl_display *d);
static int choose_configs(egl_display *d, const EGLint *attrib_list, const egl_config **match);

/* parts/current.c */
static egl_context *cur_context(void);
static int activate(egl_thread *t, egl_context *c);
static int surface_changed(egl_surface *s);
static void release_slot(egl_display *d, egl_thread *t, int slot);
static void release_ended(egl_display *d, egl_thread *t, int slot);
static int make_current(egl_display *d, egl_thread *t, egl_context *c,
                        egl_surface *draw, egl_surface *read);

/* parts/api.c */
static EGLSurface create_window_surface(EGLDisplay dpy, EGLConfig config,
                                        EGLNativeWindowType win, const EGLint *attrib_list);
static EGLSurface create_pixmap_surface(EGLDisplay dpy, EGLConfig config,
                                        void *pixmap, const EGLint *attrib_list);

/* parts/extensions.c */
static GLboolean image_lookup(void *image, OSMesaImage *desc);
static void *gpu_image_lookup(void *image);
static int images_in_memory(void);
static unsigned yuv_formats(void);
static void destroy_images(egl_display *d);
static void sync_free(egl_sync *y);

#endif /* EGL_INTERNAL_H */
