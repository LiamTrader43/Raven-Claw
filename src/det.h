#pragma once
#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Deterministic test mode (det.c), FIRETEAM_DET=<tag>. */
extern bool g_det;
#define DET_FRAME_NS 16666667LL     /* virtual time per presented frame */
#define DET_EPOCH_NS 1622505600000000000LL  /* CLOCK_REALTIME at frame 0: 2021-06-01 00:00 UTC */
#define DET_MONO_NS  100000000000LL         /* CLOCK_MONOTONIC at frame 0 */
void det_init(void);                /* from main.c, before the game starts */
uint64_t det_frames(void);          /* frames presented so far */
/* The game's virtual time in ns since frame 0: 1/60 s per frame, plus the
 * time the game's main thread asked to sleep (boot waits poll the clock
 * between sleeps without presenting frames). */
int64_t det_time_ns(void);
void det_main_thread(void);         /* called on the game's main thread */
void det_slept(int64_t ns);         /* a sleep shim: advances time on the main thread */
void det_polled(void);              /* a clock read: busy-polling on the main thread creeps time */
void det_frame(void);               /* swap hook: hash this frame, advance the clock */
void det_random(void *buf, size_t n);

#ifdef __cplusplus
}
#endif
