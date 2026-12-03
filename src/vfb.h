#pragma once
#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Virtual back buffer (vfb.c): the game draws at its own resolution into an
 * off-screen buffer that is scaled into the window, so the window can be
 * resized while the game runs. All on the game thread. */
void vfb_register(void);         /* the GL wrappers (from the gl shim table) */
void vfb_init(int w, int h);     /* right after the context is created */
bool vfb_active(void);
void vfb_size(int *w, int *h);   /* the game's resolution */
/* Where the game's picture goes in a ww x wh window (aspect kept, centred). */
void vfb_rect(int ww, int wh, int *x, int *y, int *w, int *h);
/* Scale the game's picture into the window's back buffer. */
void vfb_present(int ww, int wh);
/* Show (and stream) a still of the current picture for ms instead of the
 * game's, which keeps drawing underneath (Reset to title hides the game's
 * operator menu this way). */
void vfb_freeze(int ms);
bool vfb_frozen(void);
/* Copy the game's picture (BGRA, bottom-up, vfb_size) into buf. */
bool vfb_read(void *buf);
/* The game's picture scaled to w x h, top row first (BGRA), for streaming. */
bool vfb_read_scaled(void *buf, int w, int h);
/* Without a game (the streaming client): the shape of the picture shown in
 * the window, used by vfb_rect for letterboxing and mouse mapping. */
void vfb_set_aspect(int w, int h);

#ifdef __cplusplus
}
#endif
