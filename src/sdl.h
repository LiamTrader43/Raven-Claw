#pragma once
#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Load SDL2.dll and resolve the functions the bridge forwards to. */
void sdl_bridge_load(void);
/* System V wrapper for an SDL function name, or NULL. */
void *sdl_bridge_find(const char *name);

/* PC input for the emulated cabinet. */
const uint8_t *sdl_keyboard_state(int *n);
uint32_t sdl_mouse_state(int *x, int *y, int *w, int *h);  /* buttons; position and window size */
bool sdl_pad_button(int pad, int button);
int sdl_pad_axis(int pad, int axis);
int sdl_scancode_from_name(const char *name);    /* SDL key name -> scancode, 0 if unknown */
int sdl_pad_button_from_name(const char *name);  /* "a", "start", ... -> button, -1 if unknown */
const char *sdl_scancode_name(int sc);
const char *sdl_pad_button_string(int b);

/* For the settings overlay (game thread only). */
void *sdl_window(void);
void *sdl_hwnd(void);          /* HWND of the game window */
void sdl_apply_display(void);  /* g_cfg.windowed: window or exclusive fullscreen */
/* Around a Windows dialog: a normal window meanwhile (borderless and
 * fullscreen windows can stay over the dialog), then the chosen mode again. */
void sdl_dialog_begin(void);
void sdl_dialog_end(void);
void sdl_apply_vsync(void);    /* g_cfg.vsync */
void sdl_apply_size(void);     /* g_cfg.width/height as the window size (the game's stays) */
void sdl_monitor_size(int *w, int *h);  /* desktop resolution of the window's (or primary) monitor */
void sdl_game_size(int *w, int *h);     /* the resolution the game draws at, for the current mode */
void sdl_show_cursor(bool show);
void sdl_quit_game(const char *why);  /* exits the process at once */
void sdl_reset_to_title(void);        /* back to the title screen, the game's operator menu hidden */
void sdl_gl_release(void);            /* checkpoints: the game's GL context isn't current on this thread */
void sdl_gl_acquire(void);            /* ... and is again */
/* The streaming client (no game): its own window, sound and frame loop. */
bool sdl_client_open(void);
bool sdl_client_pump(void);              /* false once the window is closed */
void sdl_client_size(int *w, int *h);
void sdl_client_present(void);           /* menu, swap, pacing */
bool sdl_audio_open(int rate);           /* stereo signed 16-bit */
void sdl_audio_queue(const void *pcm, uint32_t bytes);
uint32_t sdl_audio_queued(void);
void sdl_audio_clear(void);

#ifdef __cplusplus
}
#endif
