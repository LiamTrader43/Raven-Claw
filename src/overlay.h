#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Settings overlay (Dear ImGui), toggled with F1. Both run on the game
 * thread: init right after the OpenGL context exists, frame right before
 * every buffer swap. */
void overlay_init(void);
void overlay_frame(void);

/* Pausing (fireteam.ini pausemenu=1): while the overlay is open sdl.c holds
 * the game thread in its swap hook and keeps showing the game's last frame
 * (from the off-screen buffer, vfb.c) under the overlay. */
bool overlay_wants_pause(void);
bool overlay_visible(void);
void overlay_show_online(void);   /* open the menu on the Online tab */
void overlay_hide(void);
bool overlay_mouse_pos(int *x, int *y);  /* last mouse position in the window (client pixels) */

#ifdef __cplusplus
}
#endif
