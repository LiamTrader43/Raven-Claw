#pragma once
#include "common.h"
#include "registry.h"

#ifdef __cplusplus
extern "C" {
#endif

void input_install(void);
void input_debug_dump(void);

/* ---- for the settings overlay ---- */
#define INPUT_MAX_BIND 4
int  input_control_count(void);
const char *input_control_key(int c);    /* fireteam.ini name: "trigger1" */
const char *input_control_label(int c);  /* "P1 Trigger" */
int  input_binding(int c, int slot);     /* source id or -1 */
void input_set_binding(int c, int slot, int src);
void input_reset_bindings(void);
void input_source_name(int src, char *buf, size_t n);
char *input_bind_lines(void);            /* malloc'd bind_ lines for fireteam.ini */
/* Rebinding: begin() snapshots the current state; poll() returns the first
 * key / mouse button / pad button pressed since, or -1. */
void input_capture_begin(void);
int  input_capture_poll(void);
/* While suspended (overlay open) the cabinet sees no PC input; pulses still work. */
void input_set_suspended(bool on);
void input_pulse(int c, int ms);
void input_pulse_at(int c, int after_ms, int ms);  /* a press of ms, starting after_ms from now */
bool input_pulse_active(void);           /* a pulse is still being held (or still to come) */
void input_reset_to_title(void);         /* operator menu in and out: the game goes back to its title */

/* ---- the streaming client (stream_client.cpp) ---- */
void input_client_init(void);            /* bindings only (no game) */
uint32_t input_client_buttons(void);     /* ST_BTN_* from this PC's controls */
void input_client_aim(float ms, float *x, float *y);  /* 0..1 across the picture */
enum { INPUT_TEST = 0, INPUT_SERVICE = 1, INPUT_COIN1 = 4 };

#ifdef __cplusplus
}
#endif
