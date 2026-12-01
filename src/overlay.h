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
 * the game thread in its swap hook and keeps redrawing the game's last frame
 * under the overlay. freeze() copies the back buffer the game just drew,
 * show_frozen() puts it back; both take the drawable's size. */
bool overlay_wants_pause(void);
bool overlay_freeze(int w, int h);
void overlay_show_frozen(int w, int h);

#ifdef __cplusplus
}
#endif
