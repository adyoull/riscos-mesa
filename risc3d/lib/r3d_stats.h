/* RISC3D_Statistics (RISC3D 0.12 on): what the 3D driver has done, for
   monitors such as !RISC3DStats. Driver-neutral: a driver fills what it knows
   and says so in flags.

   SWI RISC3D_Statistics (&5AF87)
     r0 = flags (0)
     r1 -> buffer (word-aligned), r2 = its size in bytes
     -> r2 = the size the whole block needs (with every client), r3 -> the
        driver's name. The buffer holds struct r3d_stats, as much as fits:
        size says how much was written; clients that didn't fit are left
        out and nclients counts only those written.
     Error &823D05 if the driver doesn't give statistics (it registered
     without flags bit 5), &823D00 if there is no driver.

   A driver's entry, reason 6 (drivers registered with flags bit 5):
     r0 = 6, r1 -> buffer, r2 = its size -> r2 = the size needed.
     The driver writes version, size and what it knows; RISC3D zeroes the
     buffer first.

   Every count and time is since the driver started, and only goes up;
   a monitor takes two samples and divides by now_ns's difference.

   Copyright (c) 2026 Andrew Youll. MIT licence (see LICENSE). */

#ifndef R3D_STATS_H
#define R3D_STATS_H

#ifndef R3D_STATS_NO_STDINT		/* (a freestanding module gives its own) */
#include <stdint.h>
#endif

#define RISC3D_Statistics	0x5AF87

#define R3D_STATS_VERSION	1
#define R3D_STATS_ENGINES	8	/* at most */

/* flags: which fields the driver filled */
#define R3D_STATS_MEMORY	(1u << 0)	/* mem_used, mem_limit */
#define R3D_STATS_CLOCK		(1u << 1)	/* clock_mhz, clock_max_mhz */
#define R3D_STATS_TEMPERATURE	(1u << 2)	/* temp_mc */
#define R3D_STATS_CLIENTS	(1u << 3)	/* client[] */
#define R3D_STATS_PRESENTS	(1u << 4)	/* presents */
#define R3D_STATS_DESKTOP2D	(1u << 5)	/* desktop2d_ops */
#define R3D_STATS_RESETS	(1u << 6)	/* resets, timeouts */
#define R3D_STATS_ARM_CLOCK	(1u << 7)	/* arm_mhz */

struct r3d_engine			/* 24 bytes */
{
  char name[12];			/* "bin", "render", "TFU", "compute", "cache", ... */
  uint32_t jobs;			/* finished */
  uint64_t busy_ns;			/* time on the GPU of those jobs */
};

struct r3d_client			/* 56 bytes: a program with the GPU open */
{
  uint32_t task;			/* Wimp task handle, or 0 if not a task */
  char name[28];			/* its task name, or "" */
  uint32_t jobs;
  uint32_t pad;
  uint64_t busy_ns;			/* its jobs' time on the GPU, all engines */
  uint64_t mem_bytes;			/* its buffers' memory */
};

struct r3d_stats
{
  uint32_t version;			/* R3D_STATS_VERSION */
  uint32_t size;			/* bytes written */
  uint32_t flags;			/* R3D_STATS_* */
  uint32_t nengines;			/* <= R3D_STATS_ENGINES */
  uint64_t now_ns;			/* the driver's clock, when sampled */
  uint64_t mem_used;			/* GPU buffer memory in use, bytes */
  uint64_t mem_limit;			/* the most it may grow to, bytes */
  uint32_t clock_mhz, clock_max_mhz;	/* the GPU's */
  int32_t temp_mc;			/* the chip's temperature, millidegrees C */
  uint32_t arm_mhz;			/* the ARM's, measured */
  uint32_t resets, timeouts;
  uint32_t presents;			/* frames shown by the GPU's copy */
  uint32_t desktop2d_ops;		/* desktop copies and fills done on the GPU */
  uint32_t reserved[4];			/* 0 */
  struct r3d_engine engine[R3D_STATS_ENGINES];
  uint32_t nclients;
  uint32_t pad;
  struct r3d_client client[];		/* nclients */
};

/* RISC3D_Counters (RISC3D 0.13 on): the GPU's performance counters,
   counted for every job, whoever runs it.

   SWI RISC3D_Counters (&5AF88)
     r0 = flags (0)
     r1 = 0 list:   r2 = an event number -> r0 -> its name, r1 -> its
                    description (static). An error past the last event,
                    so a caller can count them.
     r1 = 1 select: r2 -> r3 words, event numbers (r3 <= 32; 0 stops).
                    One selection for everyone: the last select wins.
                    Counting stops when the selecting task ends.
     r1 = 2 read:   r2 -> buffer, r3 = its size -> r3 = the size written:
                    struct r3d_counters.
     Error &823D06 if the driver doesn't give counters (flags bit 6).

   A driver's entry, reason 7 (drivers registered with flags bit 6):
     r0 = 7 and r1-r3 as above; RISC3D passes r0-r3 back. */

#define RISC3D_Counters		0x5AF88
#define R3D_COUNTERS_MAX	32

struct r3d_counters			/* 400 bytes */
{
  uint32_t count;			/* events selected */
  uint32_t events[R3D_COUNTERS_MAX];
  uint32_t task;			/* the selecting task, 0 if none */
  uint64_t now_ns;			/* the driver's clock */
  uint64_t values[R3D_COUNTERS_MAX];	/* since the select */
};

#endif
