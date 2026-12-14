/* fpstest.c: the stats panel's frame rate (risc3d/lib/r3d_hud.c) against a
   clock that counts centiseconds, as UnixLib's clock_gettime before
   5.0.3.13 and the C library some programs link (OS_ReadMonotonicTime).
   Frames come at a steady rate; the panel's figure must be that rate, also
   above 100 fps, where most frames fall in the same centisecond as the
   last. Also a nanosecond clock, as before. */
#include "r3d_hud.c"
#include <math.h>

static uint64_t t_ns;			/* the real time */
static int centi;			/* the clock counts centiseconds */
static uint64_t fake_now (void) { return centi ? t_ns / 10000000u * 10000000u : t_ns; }
static const char *fake_var (void) { return "on"; }
static int fails;

static void
run2 (double fps, int cs, int pairs)
{
  struct r3d_hud_source s = { 0 };
  s.now_ns = fake_now;
  s.variable = fake_var;
  r3d_hud_source (&s);
  centi = cs;
  t_ns = 1000000000u;
  uint64_t step = (uint64_t) (1e9 / fps);
  for (int i = 0; i < (int) (fps * 5); i++)	/* 5 seconds */
    {
      r3d_hud_frame ();
      /* pairs: frames two at a time, 1 ms apart, as a program that
	 finishes a frame just after waiting for the last */
      t_ns += !pairs ? step : i & 1 ? 2 * step - 1000000u : 1000000u;
    }
  double err = fabs (H.fps - fps) / fps;
  int ok = err < (pairs ? 0.05 : 0.03);	/* a half-second can end inside a pair */
  printf ("%s  %6.1f fps%s, %s clock: panel %6.1f fps, %5.2f ms\n", ok ? "PASS" : "FAIL",
	  fps, pairs ? " in pairs" : "", cs ? "centisecond" : "nanosecond", H.fps, H.avg_ms);
  fails += !ok;
}

static void run (double fps, int cs) { run2 (fps, cs, 0); }

int
main (void)
{
  static const double rates[] = { 25, 43, 60, 72.9, 99, 150, 246, 500 };
  for (unsigned i = 0; i < sizeof rates / sizeof rates[0]; i++)
    {
      run (rates[i], 1);
      run (rates[i], 0);
    }
  run2 (60, 1, 1);
  run2 (80, 1, 1);
  run2 (60, 0, 1);
  printf (fails ? "hud: %d FAILED\n" : "hud: all passed\n", fails);
  return fails != 0;
}
