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

#ifdef __cplusplus
}
#endif
