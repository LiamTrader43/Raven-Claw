#pragma once
#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Wii Remotes as light guns (wiimote.c). A remote paired with Windows over
 * Bluetooth, or connected through a Mayflash DolphinBar in its Wii Remote
 * mode, is a HID device; its IR camera sees the sensor bar's two lights, and
 * where they appear gives where the remote points. The first remote found is
 * player 1's gun, the second player 2's. */
#define WIIMOTE_MAX 2

/* Buttons (wiimote_info.buttons) */
enum {
    WM_TWO = 0x0001, WM_ONE = 0x0002, WM_B = 0x0004, WM_A = 0x0008, WM_MINUS = 0x0010, WM_HOME = 0x0080,
    WM_LEFT = 0x0100, WM_RIGHT = 0x0200, WM_DOWN = 0x0400, WM_UP = 0x0800, WM_PLUS = 0x1000,
    WM_DPAD = WM_LEFT | WM_RIGHT | WM_DOWN | WM_UP,
};

typedef struct {
    bool connected;
    bool pointing;      /* the sensor bar is in view right now */
    bool aim_valid;     /* it has been in view since the remote connected: x, y hold an aim */
    float x, y;         /* aim, 0..1 across the game's picture (calibrated when there is a calibration) */
    float raw_x, raw_y; /* the uncalibrated pointer, for calibrating */
    uint16_t buttons;   /* WM_* */
    int battery;        /* percent, -1 until the remote has said */
    int dots;           /* IR lights the camera sees right now (the sensor bar has 2) */
    bool calibrated;
} wiimote_info;

void wiimote_start(void);                        /* look for remotes from now on (a background thread) */
bool wiimote_get(int i, wiimote_info *out);      /* false if remote i isn't connected */
/* Calibration: the uncalibrated pointer when aiming at (0.1, 0.1) and at
 * (0.9, 0.9) of the picture: { tl_x, tl_y, br_x, br_y }. NULL clears it. */
void wiimote_set_calibration(int i, const float cal[4]);
int wiimote_selftest(void);                      /* fireteam.exe --wiimote-selftest: 0 = passed */

#ifdef __cplusplus
}
#endif
