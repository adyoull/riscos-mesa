/* r3d_hud.h: RISC3D's stats panel, drawn into a program's own frames
   (RISC3D 0.33 on), so it shows over full-screen games and never takes a
   click or a key. Like Reel's stats on the picture, and Linux's MangoHud.

   It shows the frames a second and the frame time (measured here, from
   r3d_hud_frame's calls), and, where the 3D driver gives statistics
   (RISC3D_Statistics: RISC3D 0.12 on), how busy the GPU is, this
   program's share, GPU memory, the GPU's clock and the chip's
   temperature, with a graph of the frame times over the last 30 seconds.
   In software (no driver) it says so and shows the frame figures.

   The user turns it on:
     *Set RISC3D$HUD on         shown from the start, top left
     *Set RISC3D$HUD top-right  (or top-left, bottom-left, bottom-right)
     unset                      hidden; Ctrl+Shift+H shows it
     *Set RISC3D$HUD off        never, and the key does nothing
   Ctrl+Shift+H shows and hides it at any time (unless off).

   For the code that shows a program's frames (riscos-mesa's EGL): once a
   frame, just before it's shown, call r3d_hud_frame (). If it returns 1,
   put the panel on the frame:
     - a frame in memory (software): r3d_hud_draw (pixels, ...);
     - a frame on the GPU: r3d_hud_image () is the panel as premultiplied
       RGBA (bytes R, G, B, A, top row first); upload it when its serial
       changes (twice a second) and draw it at r3d_hud_place ()'s
       position, blended ONE, ONE_MINUS_SRC_ALPHA (or copied, opaque).
   It costs a key test a frame (OS_Byte 129) and, twice a second, a
   RISC3D_Statistics call and the panel's redraw (about 290 x 140 pixels).
   Not thread-safe: call it from the thread that shows frames.

   Copyright (c) 2026 Andrew Youll. MIT licence (see LICENSE). */
#ifndef R3D_HUD_H
#define R3D_HUD_H
#include <stdint.h>

/* pixel formats for r3d_hud_draw */
#define R3D_HUD_RGBX	0	/* bytes R, G, B, x: GL_RGBA, a RISC OS 32-bit sprite (&xxBBGGRR) */
#define R3D_HUD_BGRX	1	/* bytes B, G, R, x: GL_BGRA, &xxRRGGBB */
#define R3D_HUD_RGB565	2	/* 16 bits, red at the top (GL_RGB565) */
#define R3D_HUD_BGR565	3	/* 16 bits, red at the bottom (RISC OS 64K colours) */

/* corners */
#define R3D_HUD_TOP_LEFT	0
#define R3D_HUD_TOP_RIGHT	1
#define R3D_HUD_BOTTOM_LEFT	2
#define R3D_HUD_BOTTOM_RIGHT	3

struct r3d_hud_image
{
  int width, height;		/* pixels */
  int stride;			/* bytes a row */
  const uint8_t *rgba;		/* premultiplied R, G, B, A; top row first */
  unsigned serial;		/* changes when the panel is redrawn */
  int corner;			/* R3D_HUD_* */
};

/* Once a frame, just before it's shown. 1: show the panel on this frame. */
int r3d_hud_frame (void);

/* (client 0.13-4) on: this program draws in software (EGL's current
   context isn't RISC3D's), so the panel says "Drawn in software" and
   leaves out the GPU's figures, though RISC3D has a driver. Call it when
   that changes, or before each r3d_hud_frame; 0 (the default) is back to
   the GPU's figures where there are any. */
void r3d_hud_software (int on);

/* The panel as it is now (valid after r3d_hud_frame returned 1). */
const struct r3d_hud_image *r3d_hud_image (void);

/* Where its top-left pixel goes in a frame of this size (x from the left,
   y from the top), 8 pixels in from its corner. */
void r3d_hud_place (int frame_w, int frame_h, int *x, int *y);

/* Blends the panel into a frame in memory. stride in bytes; y_up: row 0
   of pixels is the bottom row (OSMesa's default). Clipped to the frame. */
void r3d_hud_draw (void *pixels, int frame_w, int frame_h, int stride, int format, int y_up);

/* For tests: where it gets the time, the key, the variable, the task and
   the statistics. Zero members keep the default (RISC OS). */
struct r3d_stats;
struct r3d_hud_source
{
  uint64_t (*now_ns) (void);
  int (*key_down) (void);		/* Ctrl+Shift+H held */
  const char *(*variable) (void);	/* RISC3D$HUD, or 0 if unset */
  uint32_t (*task) (void);		/* this program's Wimp task handle, or 0 */
  /* RISC3D_Statistics: fills buf (size bytes), returns 0 and the driver's
     name; -1 if there are none because there's no driver or it draws in
     software; (client 0.13-5) -2 and the driver's name if there is a
     driver that gives no figures */
  int (*statistics) (struct r3d_stats *buf, int size, const char **driver);
};
void r3d_hud_source (const struct r3d_hud_source *);	/* also forgets the state */

#endif
