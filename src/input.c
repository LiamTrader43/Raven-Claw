/* Input: cabinet controls from the PC keyboard, mouse and game controllers.
 *
 * The game reads its cabinet I/O through device modules (a table at
 * 0x16f8380: type bit, init, quit, update(ms), data), enabled by a mask that
 * depends on the cabinet type. For cabinet type 4 (the TeknoParrot setup)
 * the mask is SDL | RIO2: the SDL module handles keyboard/mouse/joystick
 * events, and RIO2 is Raw Thrills' I/O board, whose 32 "switch" slots per
 * board carry the cabinet buttons, the gun buttons and the analog gun
 * positions.
 *
 * This file replaces the RIO2 module with an emulated board 0 and 1. Every
 * frame the game calls update(ms); each slot is filled from the PC's input
 * exactly as io_rio2_loop (0x6208e0) does from the real board:
 *   slot+0  type: 0 = analog, 1 = digital
 *   item = slot+8 (the game's input record):
 *     digital: +4 presses this frame, +8 releases this frame, +0xc held ms
 *              (0 when up), +0x10/+0x14 totals, +0x18 edge counter (odd =
 *              pressed), +0x20 timestamp
 *     analog:  set through the game's own setter 0x61cdc0(item, value),
 *              which applies the operator calibration.
 * Which slot means what comes from the game's input mappings (0x41baf0)
 * and switch-test names (0x16f7c20): board 0 slot 0 = TEST, 1 = SERVICE,
 * 2/3 = volume, 4 = coin, 8/9 = start P1/P2, 17-20 = gun X/Y P1/P2,
 * 21-23 / 25-27 = gun buttons P1 / P2 (trigger, grenade, reload, as
 * played); board 1 repeats this for P3/P4. */
#include "input.h"
#include "game.h"
#include "sdl.h"
#include "det.h"
#include "stream.h"
#include "wiimote.h"
#include "overlay.h"
#include "vfb.h"
#include <windows.h>

#define IN_BASE        0x180ae80ull   /* the game's input block (0x61cd50 returns it) */
#define MAP_ENTRIES    0x176f850ull   /* {source id, action id} pairs */
#define MAP_COUNT      0x1771850ull
#define RIO2_SLOTS     (IN_BASE + 0xaea0)
#define RIO2_MODULE    0x16f8580ull   /* device module entry for RIO2 (type 4) */
#define RIO2_EXPECTED  0x16f8a54ull   /* boards the cabinet type expects */
#define RIO2_FOUND     0x16f8a58ull   /* boards detected */
#define RIO2_JUMPERS   0x181e128ull   /* per-board jumper id (1 = OK) */
#define RIO2_READY     0x181e148ull
#define AXIS_SET       0x61cdc0ull    /* void set_axis(item*, float) */

typedef SYSV void (*axis_set_fn)(void *item, float v);

/* ---- controls ---- */
enum {
    C_TEST, C_SERVICE, C_VOLUP, C_VOLDOWN, C_COIN1, C_COIN2,
    C_START1, C_START2, C_START3, C_START4,
    C_TRIG1, C_TRIG2, C_TRIG3, C_TRIG4,
    C_RELOAD1, C_RELOAD2, C_RELOAD3, C_RELOAD4,
    C_GREN1, C_GREN2, C_GREN3, C_GREN4,
    C_COUNT
};
static const char *const k_ctl_names[C_COUNT] = {
    "test", "service", "volup", "voldown", "coin1", "coin2",
    "start1", "start2", "start3", "start4",
    "trigger1", "trigger2", "trigger3", "trigger4",
    "reload1", "reload2", "reload3", "reload4",
    "grenade1", "grenade2", "grenade3", "grenade4",
};
/* RIO2 board/slot of each control. */
static const uint8_t k_ctl_slot[C_COUNT][2] = {
    {0, 0}, {0, 1}, {0, 2}, {0, 3}, {0, 4}, {0, 5},
    {0, 8}, {0, 9}, {1, 8}, {1, 9},
    {0, 21}, {0, 25}, {1, 21}, {1, 25},
    {0, 23}, {0, 27}, {1, 23}, {1, 27},  /* reload */
    {0, 22}, {0, 26}, {1, 22}, {1, 26},  /* grenade */
};
/* Analog gun axes: {board, slot} for X and Y of players 1-4. */
static const uint8_t k_gun_axis[4][2][2] = {
    {{0, 17}, {0, 18}}, {{0, 19}, {0, 20}}, {{1, 17}, {1, 18}}, {{1, 19}, {1, 20}},
};

/* Bindings: up to 4 sources per control. A source is an SDL scancode
 * (0-511), a mouse button (MOUSE_BASE + 1..5) or a pad button (PAD_BASE +
 * pad*32 + button). */
#define MOUSE_BASE 0x1000
#define PAD_BASE   0x2000
#define MAX_BIND 4
static int g_bind[C_COUNT][MAX_BIND];

static void bind_defaults(void) {
    memset(g_bind, -1, sizeof g_bind);
    const struct { int c; int src[MAX_BIND]; } d[] = {
        {C_TEST, {0x3b /* F2 */, -1, -1, -1}},
        {C_SERVICE, {0x3c /* F3 */, -1, -1, -1}},
        {C_VOLUP, {0x4b /* PageUp */, 0x57 /* keypad + */, -1, -1}},
        {C_VOLDOWN, {0x4e /* PageDown */, 0x56 /* keypad - */, -1, -1}},
        {C_COIN1, {0x22 /* 5 */, 0xe1 /* LShift */, PAD_BASE + 4 /* Back */, -1}},
        {C_COIN2, {0x23 /* 6 */, -1, -1, -1}},
        {C_START1, {0x28 /* Return */, 0x1e /* 1 */, -1, -1}},
        {C_START2, {0x1f /* 2 */, PAD_BASE + 6 /* Start */, -1, -1}},
        {C_TRIG1, {MOUSE_BASE + 1, 0x2c /* Space */, -1, -1}},
        {C_RELOAD1, {MOUSE_BASE + 3, 0x15 /* R */, -1, -1}},
        {C_GREN1, {MOUSE_BASE + 2, 0x06 /* C */, -1, -1}},
        {C_TRIG2, {PAD_BASE + 0 /* A */, PAD_BASE + 10 /* RB */, -1, -1}},
        {C_RELOAD2, {PAD_BASE + 2 /* X */, -1, -1, -1}},
        {C_GREN2, {PAD_BASE + 1 /* B */, PAD_BASE + 9 /* LB */, -1, -1}},
    };
    for (size_t i = 0; i < ARRAY_LEN(d); i++) memcpy(g_bind[d[i].c], d[i].src, sizeof d[i].src);
}

/* fireteam.ini: bind_<control>=<source>[,<source>...] replaces a control's
 * bindings. A source is an SDL key name ("Return", "Left Shift", "F2"),
 * mouse1..mouse5 (left, middle, right, x1, x2) or pad_<button> ("pad_a",
 * "pad_start", "pad_rightshoulder"; pad 1 drives player 2's gun);
 * "none" clears the control. */
static void bind_from_config(void) {
    for (int i = 0; i < g_cfg.nbinds; i++) {
        int c;
        for (c = 0; c < C_COUNT; c++)
            if (!_stricmp(g_cfg.bind_key[i], k_ctl_names[c])) break;
        if (c == C_COUNT) { LOGW("fireteam.ini: unknown control bind_%s", g_cfg.bind_key[i]); continue; }
        int n = 0;
        int src[MAX_BIND] = {-1, -1, -1, -1};
        char buf[128];
        snprintf(buf, sizeof buf, "%s", g_cfg.bind_val[i]);
        for (char *tok = strtok(buf, ","); tok && n < MAX_BIND; tok = strtok(NULL, ",")) {
            while (*tok == ' ') tok++;
            size_t len = strlen(tok);
            while (len && tok[len - 1] == ' ') tok[--len] = 0;
            int s = -1;
            if (!_stricmp(tok, "none")) continue;
            if (!_strnicmp(tok, "mouse", 5) && tok[5] >= '1' && tok[5] <= '5' && !tok[6]) s = MOUSE_BASE + (tok[5] - '0');
            else if (!_strnicmp(tok, "pad_", 4)) { int b = sdl_pad_button_from_name(tok + 4); if (b >= 0) s = PAD_BASE + b; }
            else { int k = sdl_scancode_from_name(tok); if (k > 0) s = k; }
            if (s < 0) LOGW("fireteam.ini: bind_%s: unknown input '%s'", k_ctl_names[c], tok);
            else src[n++] = s;
        }
        memcpy(g_bind[c], src, sizeof src);
    }
}

/* ---- scripted input (testing aid) ----
 * FIRETEAM_SCRIPT="<ms>:<control>[+|-],..." presses (+, default) or releases
 * (-) a control at <ms> after the first frame; "<ms>:aim=<x>,<y>" moves the
 * P1 gun (0..1 window coordinates). Example: "8000:test,8200:test-". */
#define MAX_SCRIPT 64
typedef struct { DWORD t; int ctl; bool down; float x, y; int gun; } script_ev;
static script_ev g_script[MAX_SCRIPT];
static int g_script_n, g_script_pos;
static bool g_script_held[C_COUNT];
static bool g_script_aim[2];
static float g_script_x[2] = {0.5f, 0.5f}, g_script_y[2] = {0.5f, 0.5f};

static void script_parse(void) {
    char buf[2048];
    if (!GetEnvironmentVariableA("FIRETEAM_SCRIPT", buf, sizeof buf)) return;
    for (char *tok = strtok(buf, ","); tok && g_script_n < MAX_SCRIPT; tok = strtok(NULL, ",")) {
        char *colon = strchr(tok, ':');
        if (!colon) continue;
        *colon = 0;
        DWORD t = (DWORD)atoi(tok);
        char *what = colon + 1;
        if (!strncmp(what, "aim=", 4) || !strncmp(what, "aim2=", 5)) {
            int gun = what[3] == '2';
            char *next = strtok(NULL, ",");  /* "<x>,<y>" spans two tokens */
            float x = (float)atof(strchr(what, '=') + 1);
            float y = next ? (float)atof(next) : 0.5f;
            g_script[g_script_n++] = (script_ev){t, -1, false, x, y, gun};
            continue;
        }
        size_t len = strlen(what);
        bool down = true;
        if (len && (what[len - 1] == '-' || what[len - 1] == '+')) { down = what[len - 1] == '+'; what[--len] = 0; }
        for (int c = 0; c < C_COUNT; c++)
            if (!strcmp(what, k_ctl_names[c])) g_script[g_script_n++] = (script_ev){t, c, down, 0, 0, 0};
    }
    LOGI("input: %d scripted events", g_script_n);
}

static void script_step(DWORD elapsed) {
    while (g_script_pos < g_script_n && g_script[g_script_pos].t <= elapsed) {
        script_ev *e = &g_script[g_script_pos++];
        if (e->ctl < 0) {
            g_script_aim[e->gun] = true;
            g_script_x[e->gun] = e->x;
            g_script_y[e->gun] = e->y;
            LOGI("input: script aim gun %d %.2f,%.2f", e->gun + 1, e->x, e->y);
        } else {
            g_script_held[e->ctl] = e->down;
            LOGI("input: script %s %s", k_ctl_names[e->ctl], e->down ? "down" : "up");
        }
    }
}

/* ---- sampling the PC's input ---- */
static bool source_down(int src, const uint8_t *keys, int nkeys, uint32_t mouse) {
    if (src < 0) return false;
    if (src < MOUSE_BASE) return src < nkeys && keys[src];
    if (src < PAD_BASE) return (mouse >> (src - MOUSE_BASE - 1)) & 1;
    return sdl_pad_button((src - PAD_BASE) / 32, (src - PAD_BASE) % 32);
}

/* A pad's left stick moves player 2's crosshair (speed: a full sweep in
 * about a second; the right stick moves it at a quarter of that). */
static void pad_cursor(float ms, float *x, float *y) {
    static float cx = 0.5f, cy = 0.5f;
    float lx = sdl_pad_axis(0, 0) / 32767.0f, ly = sdl_pad_axis(0, 1) / 32767.0f;
    float rx = sdl_pad_axis(0, 2) / 32767.0f, ry = sdl_pad_axis(0, 3) / 32767.0f;
    const float dead = 0.15f;
    if (lx > -dead && lx < dead) lx = 0;
    if (ly > -dead && ly < dead) ly = 0;
    if (rx > -dead && rx < dead) rx = 0;
    if (ry > -dead && ry < dead) ry = 0;
    cx += (lx + rx * 0.25f) * ms / 1000.0f;
    cy += (ly + ry * 0.25f) * ms / 1000.0f;
    if (cx < 0) cx = 0; if (cx > 1) cx = 1;
    if (cy < 0) cy = 0; if (cy > 1) cy = 1;
    *x = cx;
    *y = cy;
}

/* ---- overlay support ---- */
static bool g_suspended;
static DWORD g_pulse_from[C_COUNT], g_pulse_until[C_COUNT];  /* a press held from .. until (ms ticks) */

static const char *const k_ctl_labels[C_COUNT] = {
    "Test (operator menu)", "Service", "Volume up", "Volume down", "Coin 1", "Coin 2",
    "P1 Start", "P2 Start", "P3 Start", "P4 Start",
    "P1 Trigger", "P2 Trigger", "P3 Trigger", "P4 Trigger",
    "P1 Reload", "P2 Reload", "P3 Reload", "P4 Reload",
    "P1 Grenade", "P2 Grenade", "P3 Grenade", "P4 Grenade",
};

/* Controls shown in the overlay: players 3 and 4 are not wired for this cabinet. */
static const int k_ui_controls[] = {
    C_TEST, C_SERVICE, C_COIN1, C_COIN2, C_VOLUP, C_VOLDOWN, C_START1, C_START2,
    C_TRIG1, C_RELOAD1, C_GREN1, C_TRIG2, C_RELOAD2, C_GREN2,
};

int input_control_count(void) { return (int)ARRAY_LEN(k_ui_controls); }
static int ui_ctl(int i) { return i >= 0 && i < (int)ARRAY_LEN(k_ui_controls) ? k_ui_controls[i] : C_TEST; }
const char *input_control_key(int i) { return k_ctl_names[ui_ctl(i)]; }
const char *input_control_label(int i) { return k_ctl_labels[ui_ctl(i)]; }
int input_binding(int i, int slot) { return slot >= 0 && slot < MAX_BIND ? g_bind[ui_ctl(i)][slot] : -1; }

void input_set_binding(int i, int slot, int src) {
    if (slot < 0 || slot >= MAX_BIND) return;
    int *b = g_bind[ui_ctl(i)];
    b[slot] = src;
    /* keep the list packed: no gaps, no duplicates */
    int packed[MAX_BIND] = {-1, -1, -1, -1}, n = 0;
    for (int k = 0; k < MAX_BIND; k++) {
        bool dup = false;
        for (int j = 0; j < n; j++) dup |= packed[j] == b[k];
        if (b[k] >= 0 && !dup) packed[n++] = b[k];
    }
    memcpy(b, packed, sizeof packed);
}

void input_reset_bindings(void) { bind_defaults(); }

void input_source_name(int src, char *buf, size_t n) {
    if (src < 0) snprintf(buf, n, "-");
    else if (src < MOUSE_BASE) snprintf(buf, n, "%s", sdl_scancode_name(src));
    else if (src < PAD_BASE) snprintf(buf, n, "mouse%d", src - MOUSE_BASE);
    else snprintf(buf, n, "pad_%s", sdl_pad_button_string((src - PAD_BASE) % 32));
}

char *input_bind_lines(void) {
    size_t cap = 8192, len = 0;
    char *out = malloc(cap);
    out[0] = 0;
    for (int c = 0; c < C_COUNT; c++) {
        char line[512];
        int k = snprintf(line, sizeof line, "bind_%s=", k_ctl_names[c]);
        bool any = false;
        for (int i = 0; i < MAX_BIND; i++) {
            if (g_bind[c][i] < 0) continue;
            char name[64];
            input_source_name(g_bind[c][i], name, sizeof name);
            k += snprintf(line + k, sizeof line - k, "%s%s", any ? ", " : "", name);
            any = true;
        }
        if (!any) k += snprintf(line + k, sizeof line - k, "none");
        len += snprintf(out + len, cap - len, "%s\r\n", line);
    }
    return out;
}

static uint8_t g_cap_keys[512];
static uint32_t g_cap_mouse;
static uint32_t g_cap_pad;

static uint32_t pad_mask(void) {
    uint32_t m = 0;
    for (int b = 0; b < 21; b++)
        if (sdl_pad_button(0, b)) m |= 1u << b;
    return m;
}

void input_capture_begin(void) {
    int n = 0, x, y, w, h;
    const uint8_t *k = sdl_keyboard_state(&n);
    memset(g_cap_keys, 0, sizeof g_cap_keys);
    if (k) memcpy(g_cap_keys, k, n < 512 ? n : 512);
    g_cap_mouse = sdl_mouse_state(&x, &y, &w, &h);
    g_cap_pad = pad_mask();
}

int input_capture_poll(void) {
    int n = 0, x, y, w, h, found = -1;
    const uint8_t *k = sdl_keyboard_state(&n);
    for (int i = 1; k && i < n && i < 512 && found < 0; i++)
        if (k[i] && !g_cap_keys[i]) found = i;
    uint32_t m = sdl_mouse_state(&x, &y, &w, &h);
    for (int b = 0; b < 5 && found < 0; b++)
        if ((m >> b & 1) && !(g_cap_mouse >> b & 1)) found = MOUSE_BASE + b + 1;
    uint32_t p = pad_mask();
    for (int b = 0; b < 21 && found < 0; b++)
        if ((p >> b & 1) && !(g_cap_pad >> b & 1)) found = PAD_BASE + b;
    /* releases re-arm keys so a key held while starting the capture still works */
    if (k) for (int i = 0; i < n && i < 512; i++) g_cap_keys[i] &= k[i];
    g_cap_mouse &= m;
    g_cap_pad &= p;
    return found;
}

void input_set_suspended(bool on) { g_suspended = on; }
bool input_pulse_active(void) {  /* (a press still to come counts) */
    DWORD now = GetTickCount();
    for (int c = 0; c < C_COUNT; c++)
        if ((int)(g_pulse_until[c] - now) > 0) return true;
    return false;
}
static bool pulse_down(int c, DWORD now) {
    return (int)(now - g_pulse_from[c]) >= 0 && (int)(g_pulse_until[c] - now) > 0;
}
void input_pulse_at(int c, int after_ms, int ms) {
    if (c < 0 || c >= C_COUNT) return;
    g_pulse_from[c] = GetTickCount() + (DWORD)after_ms;
    g_pulse_until[c] = g_pulse_from[c] + (DWORD)ms;
}
void input_pulse(int c, int ms) { input_pulse_at(c, 0, ms); }

/* Back to the title screen without restarting: the game's own operator menu
 * does it. TEST (held a second: the game ignores shorter presses) opens the
 * menu from anywhere, and SERVICE, its Exit button, leaves it; the game then
 * starts over from its title sequence. Online players stay connected. */
void input_reset_to_title(void) {
    LOGI("input: reset to title (operator menu in and out)");
    input_pulse_at(C_TEST, 0, 1000);
    input_pulse_at(C_SERVICE, 4000, 1000);
}

/* ---- emulated RIO2 ---- */
typedef struct {
    uint32_t flags, presses, releases, held, total_presses, total_releases, counter, pad;
    uint64_t stamp;
} switch_item;

static uint32_t *slot_of(int board, int slot) {
    return (uint32_t *)(RIO2_SLOTS + board * 0x2200ull + slot * 0x50ull);
}

static void switch_update(switch_item *it, bool down, uint32_t ms, uint64_t now, bool *changed) {
    uint32_t presses = 0, releases = 0;
    if (down != (bool)(it->counter & 1)) {
        it->counter++;
        if (down) presses = 1; else releases = 1;
        *changed = true;
    }
    it->presses = presses;
    it->releases = releases;
    if (!down) it->held = 0;
    else if (presses) it->held = ms + 1;
    else it->held += ms;
    it->total_presses += presses;
    it->total_releases += releases;
    it->stamp = now;
}

static DWORD g_first_tick;

static SYSV int rio2_init(void) {
    for (int b = 0; b < 2; b++)
        for (int s = 0; s < 32; s++) {
            uint32_t *slot = slot_of(b, s);
            memset(slot, 0, 0x50);
            bool analog = s >= 17 && s <= 20;
            slot[0] = analog ? 0 : 1;
        }
    /* Report the boards the cabinet expects as present and correctly jumpered. */
    uint32_t expected = *(uint32_t *)RIO2_EXPECTED;
    if (expected < 1) expected = 1;
    *(uint32_t *)RIO2_FOUND = expected;
    for (uint32_t i = 0; i < 3; i++) ((uint32_t *)RIO2_JUMPERS)[i] = i < expected ? 1 : 0;
    *(uint8_t *)RIO2_READY = 1;
    LOGI("input: emulated RIO2 board(s) ready (%u)", expected);
    return 0;
}
static SYSV int rio2_quit(void) { return 0; }

/* Wii Remotes (wiimote.c): the first is player 1's gun, the second player 2's.
 * B (the trigger underneath) fires, A reloads, the D-pad throws a grenade,
 * + starts and - inserts a coin. */
static void wiimote_begin(void) {
    if (!g_cfg.wiimote) return;
    for (int r = 0; r < WIIMOTE_MAX; r++) wiimote_set_calibration(r, g_cfg.wiimote_cal_have[r] ? g_cfg.wiimote_cal[r] : NULL);
    wiimote_start();
}

static bool wiimote_down(int c, const wiimote_info wm[WIIMOTE_MAX]) {
    int p = c == C_TRIG1 || c == C_RELOAD1 || c == C_GREN1 || c == C_START1 || c == C_COIN1 ? 0
          : c == C_TRIG2 || c == C_RELOAD2 || c == C_GREN2 || c == C_START2 || c == C_COIN2 ? 1 : -1;
    if (p < 0) return false;
    uint16_t b = wm[p].buttons;
    switch (c) {
    case C_TRIG1: case C_TRIG2: return b & WM_B;
    case C_RELOAD1: case C_RELOAD2: return b & WM_A;
    case C_GREN1: case C_GREN2: return b & WM_DPAD;
    case C_START1: case C_START2: return b & WM_PLUS;
    default: return b & WM_MINUS;  /* coin */
    }
}

/* The guest's buttons are player 2's. */
static bool remote_down(int c, uint32_t b) {
    switch (c) {
    case C_TRIG2: return b & ST_BTN_TRIGGER;
    case C_RELOAD2: return b & ST_BTN_RELOAD;
    case C_GREN2: return b & ST_BTN_GRENADE;
    case C_START2: return b & ST_BTN_START;
    case C_COIN2: return b & ST_BTN_COIN;
    default: return false;
    }
}

static SYSV int rio2_update(int ms) {
    DWORD now = GetTickCount();
    if (g_det) {
        /* Deterministic test mode: frame-based time, scripted input only. */
        now = (DWORD)(det_time_ns() / 1000000);
        script_step(now);
    } else {
        if (!g_first_tick) g_first_tick = now;
        script_step(now - g_first_tick);
    }

    int nkeys = 0;
    const uint8_t *keys = sdl_keyboard_state(&nkeys);
    int mx = 0, my = 0, ww = 1, wh = 1;
    uint32_t mouse = sdl_mouse_state(&mx, &my, &ww, &wh);
    if (g_det) { nkeys = 0; mouse = 0; mx = ww / 2; my = wh / 2; }
    /* An online guest (stream_host.cpp) plays as player 2. */
    float rx = 0.5f, ry = 0.5f;
    uint32_t rb = 0;
    bool remote = !g_det && stream_remote_input(&rx, &ry, &rb);
    wiimote_info wm[WIIMOTE_MAX] = {0};
    if (!g_det && g_cfg.wiimote)
        for (int r = 0; r < WIIMOTE_MAX; r++) wiimote_get(r, &wm[r]);
    if (remote) wm[1] = (wiimote_info){0};  /* an online guest is player 2 */

    bool changed = false;
    for (int c = 0; c < C_COUNT; c++) {
        bool down = g_script_held[c] || (!g_det && pulse_down(c, now));
        for (int i = 0; i < MAX_BIND && !down && !g_suspended && !g_det; i++) down = source_down(g_bind[c][i], keys, nkeys, mouse);
        if (!down && !g_suspended) down = wiimote_down(c, wm);
        if (!down && remote) down = remote_down(c, rb);
        uint32_t *slot = slot_of(k_ctl_slot[c][0], k_ctl_slot[c][1]);
        switch_update((switch_item *)(slot + 2), down, (uint32_t)ms, now, &changed);
    }

    /* Guns as 0..1023 readings: P1 from the mouse, P2 from a pad (or the
     * script); a Wii Remote that has aimed takes over its player's gun. */
    float gx[2], gy[2];
    gx[0] = (float)mx / (float)(ww > 0 ? ww : 1);
    gy[0] = (float)my / (float)(wh > 0 ? wh : 1);
    if (wm[0].aim_valid) { gx[0] = wm[0].x; gy[0] = wm[0].y; }
    if (g_det) gx[1] = gy[1] = 0.5f;
    else if (remote) { gx[1] = rx; gy[1] = ry; }
    else if (wm[1].aim_valid) { gx[1] = wm[1].x; gy[1] = wm[1].y; }
    else pad_cursor((float)ms, &gx[1], &gy[1]);
    if (g_suspended) return changed ? 1 : 0;  /* guns keep their last position */
    axis_set_fn set = (axis_set_fn)AXIS_SET;
    for (int g = 0; g < 2; g++) {
        float fx = g_script_aim[g] ? g_script_x[g] : gx[g];
        float fy = g_script_aim[g] ? g_script_y[g] : gy[g];
        if (fx < 0) fx = 0; if (fx > 1) fx = 1;
        if (fy < 0) fy = 0; if (fy > 1) fy = 1;
        set(slot_of(k_gun_axis[g][0][0], k_gun_axis[g][0][1]) + 2, fx * 1023.0f);
        /* A mounted gun's Y pot reads high at the top of the screen. */
        set(slot_of(k_gun_axis[g][1][0], k_gun_axis[g][1][1]) + 2, (1.0f - fy) * 1023.0f);
    }
    return changed ? 1 : 0;
}

/* ---- gun calibration ----
 * Mounted guns are potentiometers, so the game makes the operator calibrate
 * them (0x417aa0 decides whether that is needed at boot). The emulated guns
 * report 0..1023 across the window, so the matching calibration is known:
 * it is written into the game's calibration globals and applied with the
 * game's own 0x44bbc0, and the boot-time calibration screen is skipped.
 * fireteam.ini guncal=0 keeps the game's own calibration instead. */
#define CAL_Y      0x174c080ull  /* per gun: int min, max (8 bytes) */
#define CAL_X      0x174c0a0ull  /* per gun: int points[5] (20 bytes) */
#define CAL_APPLY  0x44bbc0ull   /* void apply_calibration(int gun) */
typedef SYSV void (*cal_apply_fn)(int gun);

static SYSV int gun_calibration_check(void) {
    static const int guns[] = {0, 3};  /* the two mounted guns of cabinet type 4 */
    for (size_t i = 0; i < ARRAY_LEN(guns); i++) {
        int g = guns[i];
        int *y = (int *)(CAL_Y + 8ull * g);
        int *x = (int *)(CAL_X + 20ull * g);
        y[0] = 0;
        y[1] = 1023;
        x[0] = 0; x[1] = 341; x[2] = 682; x[3] = 1023; x[4] = 1023;
        ((cal_apply_fn)CAL_APPLY)(g);
    }
    LOGI("input: gun calibration set for the emulated guns");
    return 0;  /* calibrated: no calibration screen */
}

/* ---- debugging ---- */
typedef SYSV void *(*lookup_fn)(int id);
static lookup_fn g_lookup_orig;
static uint8_t g_seen[0x1000];
static SYSV void *probe_lookup(int id) {
    void *r = g_lookup_orig(id);
    if (id >= 0 && id < 0x1000 && !g_seen[id]) {
        g_seen[id] = 1;
        LOGI("input: game polls id %#x -> %p (from %p)", id, r, __builtin_return_address(0));
    }
    return r;
}

void input_debug_dump(void) {
    uint32_t n = *(uint32_t *)MAP_COUNT;
    typedef SYSV int (*int_fn)(void);
    LOGI("input: cabinet type %d, enabled modules %#x, %u mappings", ((int_fn)0x5864b0)(), *(uint32_t *)0x181d8a0ull, n);
    for (uint32_t i = 0; i < n && i < 0x400; i++) {
        uint32_t *e = (uint32_t *)(MAP_ENTRIES + 8ull * i);
        LOGI("input:   map %#x -> %#x", e[0], e[1]);
    }
}

/* ---- the streaming client (no game): this PC's controls as the guest ---- */
void input_client_init(void) {
    bind_defaults();
    bind_from_config();
    wiimote_begin();
}

/* Player 1's and player 2's bindings both work on the guest's PC. */
uint32_t input_client_buttons(void) {
    if (g_suspended) return 0;
    int nkeys = 0;
    const uint8_t *keys = sdl_keyboard_state(&nkeys);
    int mx, my, ww, wh;
    uint32_t mouse = sdl_mouse_state(&mx, &my, &ww, &wh);
    static const struct { int c1, c2; uint32_t bit; } map[] = {
        {C_TRIG1, C_TRIG2, ST_BTN_TRIGGER}, {C_RELOAD1, C_RELOAD2, ST_BTN_RELOAD}, {C_GREN1, C_GREN2, ST_BTN_GRENADE},
        {C_START1, C_START2, ST_BTN_START}, {C_COIN1, C_COIN2, ST_BTN_COIN},
    };
    uint32_t b = 0;
    for (size_t k = 0; k < ARRAY_LEN(map); k++)
        for (int i = 0; i < MAX_BIND; i++)
            if (source_down(g_bind[map[k].c1][i], keys, nkeys, mouse) || source_down(g_bind[map[k].c2][i], keys, nkeys, mouse))
                b |= map[k].bit;
    /* the guest's first Wii Remote is their gun */
    wiimote_info wm[WIIMOTE_MAX] = {0};
    if (g_cfg.wiimote) wiimote_get(0, &wm[0]);
    for (size_t k = 0; k < ARRAY_LEN(map); k++)
        if (wiimote_down(map[k].c1, wm)) b |= map[k].bit;
    return b;
}

/* Aim: the mouse over the picture, or the first controller's sticks once
 * they have been moved (until the mouse moves again). */
void input_client_aim(float ms, float *x, float *y) {
    wiimote_info wm;
    if (g_cfg.wiimote && wiimote_get(0, &wm) && wm.aim_valid) {  /* the guest's Wii Remote */
        *x = wm.x < 0 ? 0 : wm.x > 1 ? 1 : wm.x;
        *y = wm.y < 0 ? 0 : wm.y > 1 ? 1 : wm.y;
        return;
    }
    static float px = 0.5f, py = 0.5f;  /* the pad cursor's last position */
    static int last_mx = -1, last_my = -1;
    static bool use_pad;
    int mx, my, ww, wh;
    sdl_mouse_state(&mx, &my, &ww, &wh);
    /* The window's own mouse messages (overlay.cpp) are the reference here:
     * the position relative to the picture, which vfb_rect places. */
    int wx, wy;
    if (overlay_mouse_pos(&wx, &wy)) {
        int cw, ch, rx, ry;
        sdl_client_size(&cw, &ch);
        vfb_rect(cw, ch, &rx, &ry, &ww, &wh);
        mx = wx - rx;
        my = wy - ry;
    }
    if (mx != last_mx || my != last_my) { use_pad = false; last_mx = mx; last_my = my; }
    float nx, ny;
    pad_cursor(ms, &nx, &ny);
    if (nx != px || ny != py) use_pad = true;
    px = nx; py = ny;
    if (use_pad) { *x = px; *y = py; return; }
    *x = ww > 0 ? (float)mx / (float)ww : 0.5f;
    *y = wh > 0 ? (float)my / (float)wh : 0.5f;
    if (*x < 0) *x = 0; if (*x > 1) *x = 1;
    if (*y < 0) *y = 0; if (*y > 1) *y = 1;
}

void input_install(void) {
    bind_defaults();
    bind_from_config();
    script_parse();
    wiimote_begin();
    /* Swap in the emulated RIO2 module. */
    uint64_t *mod = (uint64_t *)RIO2_MODULE;
    if ((uint32_t)mod[0] != 4 || mod[3] != 0x6208e0) fatal("unexpected RIO2 module entry at %#llx", RIO2_MODULE);
    mod[1] = (uint64_t)rio2_init;
    mod[2] = (uint64_t)rio2_quit;
    mod[3] = (uint64_t)rio2_update;
    if (g_cfg.guncal) game_hook(0x417aa0, (void *)gun_calibration_check);

    if (GetEnvironmentVariableA("FIRETEAM_INPUTPROBE", NULL, 0)) {
        /* Trampoline for 0x61e890: test edi,edi ; js 0x61ee68 ; (continue at 0x61e898) */
        uint8_t *t = exec_alloc(64), *c = t;
        uint64_t a1 = 0x61ee68, a2 = 0x61e898;
        *c++ = 0x85; *c++ = 0xFF;
        *c++ = 0x0F; *c++ = 0x89; *c++ = 14; *c++ = 0; *c++ = 0; *c++ = 0;  /* jns +14 */
        *c++ = 0xFF; *c++ = 0x25; memset(c, 0, 4); c += 4; memcpy(c, &a1, 8); c += 8;
        *c++ = 0xFF; *c++ = 0x25; memset(c, 0, 4); c += 4; memcpy(c, &a2, 8); c += 8;
        g_lookup_orig = (lookup_fn)t;
        game_hook(0x61e890, (void *)probe_lookup);
        LOGI("input: probing input id lookups");
    }
}
