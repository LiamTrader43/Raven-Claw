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

#ifdef __cplusplus
}
#endif
