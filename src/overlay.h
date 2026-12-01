#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Settings overlay (Dear ImGui), toggled with F1. Both run on the game
 * thread: init right after the OpenGL context exists, frame right before
 * every buffer swap. */
void overlay_init(void);
void overlay_frame(void);

#ifdef __cplusplus
}
#endif
