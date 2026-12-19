/* r3d_hud.c: RISC3D's stats panel, drawn into a program's own frames.
   See r3d_hud.h.

   Copyright (c) 2026 Andrew Youll. MIT licence (see LICENSE).
   The font (r3d_hud_font.h) is made from DejaVu Sans Mono Bold: Bitstream
   Vera licence (third/dejavu/LICENSE). */
#include "r3d_hud.h"
#include "r3d_stats.h"
#include "r3d_hud_font.h"
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef __riscos__
#include <kernel.h>
#include <swis.h>
#ifndef RISC3D_Info
#define RISC3D_Info 0x5AF80
#endif
#endif

#define PAD	8			/* pixels round the text */
#define COLS	32			/* characters a line */
#define LINES	6			/* text lines at most */
#define GRAPH_H	36
#define HIST	96			/* graph bars, a half-second each (48 s) */
#define BAR_W	3			/* COLS * R3D_HUD_FW / HIST */
#define PW	(PAD * 2 + COLS * R3D_HUD_FW)
#define PH_MAX	(PAD * 2 + LINES * R3D_HUD_FH + 4 + GRAPH_H)
#define PERIOD	500000000ull		/* redraw every half-second */
#define GRAPH_MS 50.0			/* the graph's top */
#define STATS_BYTES (288 + 56 * 16)	/* struct r3d_stats and 16 clients */

/* ---- where it gets things: RISC OS, or a test's ---- */

static uint64_t
os_now_ns (void)
{
  struct timespec t;
  clock_gettime (CLOCK_MONOTONIC, &t);
  return (uint64_t) t.tv_sec * 1000000000u + (uint64_t) t.tv_nsec;
}

static int
os_key_down (void)
{
#ifdef __riscos__
  /* INKEY -2 (Ctrl), -1 (Shift), -85 (H): OS_Byte 129, r1 = the negative
     number's low byte, r2 = &FF -> r1 = &FF if held */
  static const int keys[3] = { -2, -1, -85 };
  for (int i = 0; i < 3; i++)
    {
      int r1 = 0;
      if (_swix (OS_Byte, _INR (0, 2) | _OUT (1), 129, keys[i] & 0xFF, 0xFF, &r1) || (r1 & 0xFF) != 0xFF)
	return 0;
    }
  return 1;
#else
  return 0;
#endif
}

static const char *
os_variable (void)
{
  return getenv ("RISC3D$HUD");
}

static uint32_t
os_task (void)
{
#ifdef __riscos__
  int t = 0;
  if (_swix (Wimp_ReadSysInfo, _IN (0) | _OUT (0), 5, &t))
    return 0;
  return (uint32_t) t;
#else
  return 0;
#endif
}

static int
os_statistics (struct r3d_stats *buf, int size, const char **driver)
{
#ifdef __riscos__
  int need = 0;
  const char *nm = 0;
  _kernel_oserror *e = _swix (RISC3D_Statistics, _INR (0, 2) | _OUTR (2, 3), 0, buf, size, &need, &nm);
  if (!e)
    {
      *driver = nm ? nm : "";
      return 0;
    }
  /* (client 0.13-5) Why not? No RISC3D (SWI not known), no driver
     (&823D00), or a driver drawing in software (Linux3D 0.07's &823C08):
     software. Otherwise a driver that gives no figures (&823D05: V3DRender
     before 0.44, Linux3D before 0.07; &823C09: an older rol-3d): it may
     well draw on a GPU, so not "software" unless RISC3D_Info says so
     (r4 bit 1, as Linux3D 0.06 on a machine without one). 0.13-4 said
     "Drawn in software" for all of these. */
  if (e->errnum == 0x823D00 || e->errnum == 0x823C08 || e->errnum == 0x1E6 || e->errnum == 0x1E4)
    return -1;
  const char *dn = 0;
  int flags = 0;
  if (_swix (RISC3D_Info, _OUT (3) | _OUT (4), &dn, &flags) || !dn || (flags & 2))
    return -1;
  *driver = dn;
  return -2;
#else
  (void) buf, (void) size, (void) driver;
  return -1;
#endif
}

static struct r3d_hud_source src = { os_now_ns, os_key_down, os_variable, os_task, os_statistics };

/* ---- state ---- */

static struct
{
  int ready;				/* the variable has been read */
  int off;				/* RISC3D$HUD off: never */
  int shown;
  int key_was;
  int corner;
  uint64_t last;			/* the previous frame's time, 0 if none */
  uint64_t t0;				/* this half-second's start */
  unsigned frames;			/* frame intervals in it */
  uint64_t sum_ns, max_ns;
  int fine;				/* a frame time that isn't whole centiseconds */
  int coarse;				/* the clock counts centiseconds: show averages */
  int software;				/* (0.13-4) the program draws in software (r3d_hud_software) */
  float hist[HIST];			/* each half-second's longest frame, ms */
  int nhist;
  /* the figures shown */
  double fps, avg_ms, max_ms;
  int have_stats;
  int no_figures;			/* (0.13-5) a driver, but it gives no figures */
  char driver[32];
  double gpu_pct, mine_pct;
  int have_mine;
  uint32_t flags;
  uint64_t mem_used, mem_limit;
  uint32_t clock_mhz;
  int32_t temp_mc;
  /* the previous sample, for rates */
  int prev_ok;
  uint64_t prev_now, prev_busy[R3D_STATS_ENGINES], prev_mine;
  /* the panel */
  int ph;
  unsigned serial;
  uint8_t img[PH_MAX * PW * 4];
  struct r3d_hud_image image;
} H;

void
r3d_hud_source (const struct r3d_hud_source *s)
{
  struct r3d_hud_source d = { os_now_ns, os_key_down, os_variable, os_task, os_statistics };
  if (s)
    {
      if (s->now_ns) d.now_ns = s->now_ns;
      if (s->key_down) d.key_down = s->key_down;
      if (s->variable) d.variable = s->variable;
      if (s->task) d.task = s->task;
      if (s->statistics) d.statistics = s->statistics;
    }
  src = d;
  memset (&H, 0, sizeof H);
}

static int
same (const char *a, const char *b)
{
  for (; *a && *b; a++, b++)
    if ((*a | 32) != (*b | 32))
      return 0;
  return !*a && !*b;
}

static void
read_variable (void)
{
  const char *v = src.variable ();
  H.ready = 1;
  H.corner = R3D_HUD_TOP_LEFT;
  if (!v || !*v)
    return;				/* hidden; the key shows it */
  if (same (v, "off") || same (v, "0") || same (v, "no"))
    {
      H.off = 1;
      return;
    }
  H.shown = 1;
  if (same (v, "top-right"))
    H.corner = R3D_HUD_TOP_RIGHT;
  else if (same (v, "bottom-left"))
    H.corner = R3D_HUD_BOTTOM_LEFT;
  else if (same (v, "bottom-right"))
    H.corner = R3D_HUD_BOTTOM_RIGHT;
}

/* ---- drawing the panel (premultiplied RGBA, top row first) ---- */

static void
fill (int x0, int y0, int x1, int y1, int r, int g, int b, int a)
{
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > PW) x1 = PW;
  if (y1 > H.ph) y1 = H.ph;
  for (int y = y0; y < y1; y++)
    for (int x = x0; x < x1; x++)
      {
	uint8_t *p = H.img + (y * PW + x) * 4;
	/* src over dst, both premultiplied */
	p[0] = (uint8_t) ((r * a + p[0] * (255 - a)) / 255);
	p[1] = (uint8_t) ((g * a + p[1] * (255 - a)) / 255);
	p[2] = (uint8_t) ((b * a + p[2] * (255 - a)) / 255);
	p[3] = (uint8_t) (a + p[3] * (255 - a) / 255);
      }
}

static int
glyph (unsigned char c)
{
  if (c >= 32 && c < 127)
    return c - 32;
  if (c == 0xB0)
    return R3D_HUD_FN - 1;		/* degree sign (Latin-1) */
  return '?' - 32;
}

static void
text (int col, int line, const char *s, int r, int g, int b)
{
  int y0 = PAD + line * R3D_HUD_FH;
  for (int x0 = PAD + col * R3D_HUD_FW; *s && x0 + R3D_HUD_FW <= PW; s++, x0 += R3D_HUD_FW)
    {
      const unsigned char *gl = r3d_hud_font[glyph ((unsigned char) *s)];
      for (int y = 0; y < R3D_HUD_FH; y++)
	for (int x = 0; x < R3D_HUD_FW; x++)
	  {
	    int a = gl[y * R3D_HUD_FW + x];
	    if (a)
	      {
		uint8_t *p = H.img + ((y0 + y) * PW + x0 + x) * 4;
		p[0] = (uint8_t) ((r * a + p[0] * (255 - a)) / 255);
		p[1] = (uint8_t) ((g * a + p[1] * (255 - a)) / 255);
		p[2] = (uint8_t) ((b * a + p[2] * (255 - a)) / 255);
		p[3] = (uint8_t) (a + p[3] * (255 - a) / 255);
	      }
	  }
    }
}

#define LABEL 170, 170, 170
#define VALUE 255, 255, 255
#define TITLE 120, 200, 255

static void
row (int line, const char *label, const char *value)
{
  text (0, line, label, LABEL);
  text (9, line, value, VALUE);
}

static void
redraw (void)
{
  char b[64];
  int lines = H.have_stats ? LINES : H.no_figures ? 4 : 3;
  H.ph = PAD * 2 + lines * R3D_HUD_FH + 4 + GRAPH_H;
  memset (H.img, 0, sizeof H.img);
  fill (0, 0, PW, H.ph, 12, 12, 16, 200);	/* the panel */
  fill (0, 0, PW, 1, 120, 200, 255, 255);	/* a line along the top */

  int line = 0;
  text (0, line, H.have_stats || H.no_figures ? H.driver : "Drawn in software", TITLE);
  text (COLS - 6, line++, "RISC3D", LABEL);

  if (H.fps > 0 && H.coarse)
    snprintf (b, sizeof b, "%5.1f  %5.1f ms", H.fps, H.avg_ms);
  else if (H.fps > 0)
    snprintf (b, sizeof b, "%5.1f  %5.1f ms  max %.0f", H.fps, H.avg_ms, H.max_ms);
  else
    snprintf (b, sizeof b, "  -");
  row (line++, "FPS", b);

  if (H.no_figures)
    row (line++, "GPU", "driver gives no figures");
  if (H.have_stats)
    {
      if (H.prev_ok && H.have_mine)
	snprintf (b, sizeof b, "%3.0f%%  this program %.0f%%", H.gpu_pct, H.mine_pct);
      else if (H.prev_ok)
	snprintf (b, sizeof b, "%3.0f%%", H.gpu_pct);
      else
	snprintf (b, sizeof b, "  -");
      row (line++, "GPU", b);

      if (H.flags & R3D_STATS_MEMORY)
	snprintf (b, sizeof b, "%llu of %llu MB", (unsigned long long) (H.mem_used >> 20),
		  (unsigned long long) (H.mem_limit >> 20));
      else
	snprintf (b, sizeof b, "  -");
      row (line++, "Memory", b);

      b[0] = 0;
      if (H.flags & R3D_STATS_CLOCK)
	snprintf (b, sizeof b, "%u MHz", (unsigned) H.clock_mhz);
      if (H.flags & R3D_STATS_TEMPERATURE)
	{
	  size_t n = strlen (b);
	  snprintf (b + n, sizeof b - n, "%s%.0f\xB0" "C", n ? "   " : "", H.temp_mc / 1000.0);
	}
      row (line++, "Clock", b[0] ? b : "  -");
    }

  text (0, line++, H.coarse ? "Frame time (average), last 48 s" : "Frame time, last 48 s", LABEL);

  /* the graph: each half-second's longest frame, 0-50 ms */
  int gy1 = PAD + line * R3D_HUD_FH + 4 + GRAPH_H, gy0 = gy1 - GRAPH_H;
  int gx0 = PAD;
  fill (gx0, gy0, gx0 + HIST * BAR_W, gy1, 255, 255, 255, 18);
  for (int k = 0; k < H.nhist; k++)
    {
      float ms = H.hist[k];
      int h = (int) (ms / GRAPH_MS * GRAPH_H + 0.5f);
      if (h > GRAPH_H) h = GRAPH_H;
      if (h < 1) h = 1;
      int x = gx0 + (HIST - H.nhist + k) * BAR_W;
      if (ms <= 20)
	fill (x, gy1 - h, x + BAR_W - 1, gy1, 90, 200, 90, 255);
      else if (ms <= 40)
	fill (x, gy1 - h, x + BAR_W - 1, gy1, 230, 180, 60, 255);
      else
	fill (x, gy1 - h, x + BAR_W - 1, gy1, 230, 80, 70, 255);
    }
  /* 60 and 30 frames a second */
  int y60 = gy1 - (int) (16.7 / GRAPH_MS * GRAPH_H), y30 = gy1 - (int) (33.3 / GRAPH_MS * GRAPH_H);
  fill (gx0, y60, gx0 + HIST * BAR_W, y60 + 1, 255, 255, 255, 70);
  fill (gx0, y30, gx0 + HIST * BAR_W, y30 + 1, 255, 255, 255, 70);

  H.serial++;
  H.image.width = PW;
  H.image.height = H.ph;
  H.image.stride = PW * 4;
  H.image.rgba = H.img;
  H.image.serial = H.serial;
  H.image.corner = H.corner;
}

/* ---- sampling ---- */

/* the driver's name up to its first space or bracket ("Linux3D (Linux's
   graphics driver)" -> "Linux3D") */
static void
short_name (const char *nm)
{
  size_t n = 0;
  if (nm)
    while (nm[n] && nm[n] != ' ' && nm[n] != '(' && n < sizeof H.driver - 1)
      n++;
  if (!n)
    {
      snprintf (H.driver, sizeof H.driver, "GPU");
      return;
    }
  memcpy (H.driver, nm, n);
  H.driver[n] = 0;
}

static void
sample_stats (void)
{
  static uint64_t buf[STATS_BYTES / 8];
  struct r3d_stats *s = (struct r3d_stats *) buf;
  const char *nm = "";
  memset (buf, 0, sizeof buf);
  int got = H.software ? -1 : src.statistics (s, (int) sizeof buf, &nm);
  H.no_figures = got == -2;
  if (got || s->version < 1)
    {
      H.have_stats = 0;
      H.prev_ok = 0;
      if (H.no_figures)
	short_name (nm);
      return;
    }
  H.have_stats = 1;
  snprintf (H.driver, sizeof H.driver, "%s", nm && *nm ? nm : "GPU");
  H.flags = s->flags;
  H.mem_used = s->mem_used;
  H.mem_limit = s->mem_limit;
  H.clock_mhz = s->clock_mhz;
  H.temp_mc = s->temp_mc;

  unsigned ne = s->nengines > R3D_STATS_ENGINES ? R3D_STATS_ENGINES : s->nengines;
  uint32_t me = src.task ();
  uint64_t mine = 0;
  int found = 0;
  if (s->flags & R3D_STATS_CLIENTS)
    {
      /* this program: its task handle; outside the desktop (0), the one
	 client if there is only one */
      unsigned nc = s->nclients;
      size_t room = (sizeof buf - offsetof (struct r3d_stats, client)) / sizeof (struct r3d_client);
      if (nc > room)
	nc = (unsigned) room;
      for (unsigned i = 0; i < nc; i++)
	if ((me && s->client[i].task == me) || (!me && nc == 1))
	  {
	    mine = s->client[i].busy_ns;
	    found = 1;
	  }
    }
  if (H.prev_ok && s->now_ns > H.prev_now)
    {
      double dt = (double) (s->now_ns - H.prev_now);
      double busiest = 0;
      for (unsigned k = 0; k < ne; k++)
	{
	  double v = s->engine[k].busy_ns >= H.prev_busy[k] ? (double) (s->engine[k].busy_ns - H.prev_busy[k]) : 0;
	  if (v > busiest)
	    busiest = v;
	}
      H.gpu_pct = busiest * 100.0 / dt;
      if (H.gpu_pct > 100)
	H.gpu_pct = 100;
      H.have_mine = found && mine >= H.prev_mine;
      if (H.have_mine)
	{
	  H.mine_pct = (double) (mine - H.prev_mine) * 100.0 / dt;
	  if (H.mine_pct > 100)
	    H.mine_pct = 100;
	}
    }
  else
    H.have_mine = 0;
  H.prev_ok = 1;
  H.prev_now = s->now_ns;
  for (unsigned k = 0; k < R3D_STATS_ENGINES; k++)
    H.prev_busy[k] = k < ne ? s->engine[k].busy_ns : 0;
  H.prev_mine = found ? mine : 0;
}

int
r3d_hud_frame (void)
{
  if (!H.ready)
    read_variable ();
  if (H.off)
    return 0;
  int k = src.key_down ();
  if (k && !H.key_was)
    {
      H.shown = !H.shown;
      H.last = 0;
      H.t0 = 0;
      H.nhist = 0;
      H.prev_ok = 0;
      H.serial++;			/* (so a new panel is drawn at once) */
    }
  H.key_was = k;
  if (!H.shown)
    return 0;

  uint64_t now = src.now_ns ();
  if (H.last)
    {
      /* (client 0.14-1, David Sharp, riscos-mesa PR #8) every frame
	 counts, also one in the same clock tick as the last: with a clock
	 in centiseconds, two frames in one tick are 0 ms apart, and
	 skipping them held the panel at 100 fps at most, and low when
	 frames come in pairs */
      uint64_t d = now > H.last ? now - H.last : 0;
      H.frames++;
      H.sum_ns += d;
      if (d % 10000000u)
	H.fine = 1;
      if (d > H.max_ns)
	H.max_ns = d;
    }
  H.last = now;

  if (!H.t0 || now - H.t0 >= PERIOD)
    {
      if (H.t0 && H.frames)
	{
	  H.fps = H.frames * 1e9 / (double) (now - H.t0);
	  H.avg_ms = H.sum_ns / 1e6 / H.frames;
	  H.max_ms = H.max_ns / 1e6;
	  /* a clock in centiseconds (UnixLib's before 5.0.3.13) makes each
	     frame 0, 10 or 20 ms: then the longest frame means little, and
	     the graph shows the half-second's average */
	  H.coarse = !H.fine && H.frames >= 4;
	  H.fine = 0;
	  if (H.nhist == HIST)
	    memmove (H.hist, H.hist + 1, (HIST - 1) * sizeof H.hist[0]);
	  else
	    H.nhist++;
	  H.hist[H.nhist - 1] = (float) (H.coarse ? H.avg_ms : H.max_ms);
	}
      else if (H.t0)
	{
	  H.fps = 0;			/* no frame for half a second */
	}
      sample_stats ();
      redraw ();
      H.t0 = now;
      H.frames = 0;
      H.sum_ns = 0;
      H.max_ns = 0;
    }
  return 1;
}

void
r3d_hud_software (int on)
{
  on = on != 0;
  if (on != H.software)
    {
      H.software = on;
      H.prev_ok = 0;
      if (H.shown && H.t0)
	{
	  /* redrawn at once, with this half-second's frames so far */
	  sample_stats ();
	  redraw ();
	}
    }
}

const struct r3d_hud_image *
r3d_hud_image (void)
{
  return &H.image;
}

void
r3d_hud_place (int fw, int fh, int *x, int *y)
{
  int w = H.image.width, h = H.image.height;
  *x = (H.corner == R3D_HUD_TOP_RIGHT || H.corner == R3D_HUD_BOTTOM_RIGHT) ? fw - w - 8 : 8;
  *y = (H.corner == R3D_HUD_BOTTOM_LEFT || H.corner == R3D_HUD_BOTTOM_RIGHT) ? fh - h - 8 : 8;
  if (*x < 0) *x = 0;
  if (*y < 0) *y = 0;
}

void
r3d_hud_draw (void *pixels, int fw, int fh, int stride, int format, int y_up)
{
  const struct r3d_hud_image *im = &H.image;
  if (!im->rgba || !pixels)
    return;
  int px, py;
  r3d_hud_place (fw, fh, &px, &py);
  for (int y = 0; y < im->height && py + y < fh; y++)
    {
      int fy = y_up ? fh - 1 - (py + y) : py + y;
      uint8_t *d = (uint8_t *) pixels + (size_t) fy * (size_t) stride;
      const uint8_t *s = im->rgba + (size_t) y * (size_t) im->stride;
      for (int x = 0; x < im->width && px + x < fw; x++, s += 4)
	{
	  int a = s[3], ia = 255 - a;
	  if (!a)
	    continue;
	  int fx = px + x;
	  if (format == R3D_HUD_RGBX || format == R3D_HUD_BGRX)
	    {
	      uint8_t *p = d + fx * 4;
	      int ri = format == R3D_HUD_RGBX ? 0 : 2, bi = 2 - ri;
	      p[ri] = (uint8_t) (s[0] + p[ri] * ia / 255);
	      p[1] = (uint8_t) (s[1] + p[1] * ia / 255);
	      p[bi] = (uint8_t) (s[2] + p[bi] * ia / 255);
	    }
	  else
	    {
	      uint16_t *p = (uint16_t *) (void *) (d + fx * 2), v = *p;
	      int hi = v >> 11, mid = (v >> 5) & 63, lo = v & 31;
	      int r = format == R3D_HUD_RGB565 ? hi : lo, b = format == R3D_HUD_RGB565 ? lo : hi;
	      r = (s[0] + (r * 255 / 31) * ia / 255) * 31 / 255;
	      int g = (s[1] + (mid * 255 / 63) * ia / 255) * 63 / 255;
	      b = (s[2] + (b * 255 / 31) * ia / 255) * 31 / 255;
	      *p = (uint16_t) (format == R3D_HUD_RGB565 ? (r << 11 | g << 5 | b) : (b << 11 | g << 5 | r));
	    }
	}
    }
}
