/* SDL bridge.
 *
 * SDL 2.0.3 is linked statically into `game`, and its only video backends
 * are X11, RPI and a dummy driver. game.c redirects every SDL function the
 * game's own code calls (23 of them, see k_sdl_hooks there) to the wrappers
 * below, which forward to a Windows SDL2.dll (TeknoParrot ships 2.32). The
 * game's copy of SDL is never initialised and none of its code runs.
 *
 * SDL 2.x keeps its ABI stable, so enums, flags, SDL_Event and SDL_Keysym
 * have the same layout in both versions. The wrappers only convert the
 * calling convention, plus:
 *  - events whose types did not exist in 2.0.3 are dropped;
 *  - SDL_GetWindowWMInfo is answered locally: the game passes a 24-byte
 *    buffer sized for the X11 variant, and the Windows variant is larger;
 *  - in windowed mode (fireteam.ini windowed=1) the cabinet's fullscreen and
 *    borderless flags are removed and the window is centred;
 *  - the game draws into an off-screen buffer of the size it created the
 *    window at (vfb.c), scaled into the window at every swap, so the window
 *    can change size; SDL_GetWindowSize keeps reporting the original size
 *    and window resize events are not passed on. */
#include "sdl.h"
#include "input.h"
#include "adj.h"
#include "overlay.h"
#include "vfb.h"
#include "det.h"
#include "stream.h"
#include "snapshot.h"
#include <windows.h>

#define SDL_INIT_VIDEO 0x20u
#define SDL_WINDOW_FULLSCREEN 0x1u
#define SDL_WINDOW_BORDERLESS 0x10u
#define SDL_WINDOW_RESIZABLE 0x20u
#define SDL_WINDOW_FULLSCREEN_DESKTOP 0x1001u
#define SDL_WINDOWPOS_CENTERED 0x2FFF0000

/* SDL2.dll entry points (Microsoft x64 calling convention). */
static struct {
    int (*Init)(uint32_t);
    int (*InitSubSystem)(uint32_t);
    uint32_t (*WasInit)(uint32_t);
    void (*Quit)(void);
    const char *(*GetError)(void);
    void (*GetVersion)(uint8_t *);
    int (*SetHint)(const char *, const char *);
    int (*IsGameController)(int);
    void *(*GameControllerOpen)(int);
    int (*GameControllerGetAttached)(void *);
    void (*GameControllerClose)(void *);
    int (*NumJoysticks)(void);
    void *(*JoystickOpen)(int);
    int (*JoystickGetAttached)(void *);
    int32_t (*JoystickInstanceID)(void *);
    void (*JoystickClose)(void *);
    void (*GetWindowSize)(void *, int *, int *);
    int (*GL_SetAttribute)(int, int);
    void *(*GL_CreateContext)(void *);
    int (*GL_MakeCurrent)(void *, void *);
    void *(*CreateWin)(const char *, int, int, int, int, uint32_t);
    int (*GL_SetSwapInterval)(int);
    void (*GL_SwapWindow)(void *);
    int (*ShowCursor)(int);
    int (*PollEvent)(void *);
    uint8_t (*EventState)(uint32_t, int);
    const uint8_t *(*GetKeyboardState)(int *);
    uint32_t (*GetMouseState)(int *, int *);
    uint8_t (*GameControllerGetButton)(void *, int);
    int16_t (*GameControllerGetAxis)(void *, int);
    void *(*GameControllerFromInstanceID)(int32_t);
    int32_t (*JoystickGetDeviceInstanceID)(int);
    int (*GetScancodeFromName)(const char *);
    int (*GameControllerGetButtonFromString)(const char *);
    const char *(*GetScancodeName)(int);
    const char *(*GameControllerGetStringForButton)(int);
    int (*SetWindowFullscreen)(void *, uint32_t);
    void (*SetWindowPosition)(void *, int, int);
    int (*GetWindowWMInfo)(void *, void *);
    void (*SetWindowBordered)(void *, int);
    void (*SetWindowResizable)(void *, int);
    void (*SetWindowSize)(void *, int, int);
    int (*SetWindowDisplayMode)(void *, const void *);
    int (*SetWindowMouseRect)(void *, const void *);
    uint32_t (*OpenAudioDevice)(const char *, int, const void *, void *, int);
    int (*QueueAudio)(uint32_t, const void *, uint32_t);
    uint32_t (*GetQueuedAudioSize)(uint32_t);
    void (*ClearQueuedAudio)(uint32_t);
    void (*PauseAudioDevice)(uint32_t, int);
} S;

static void *g_window, *g_gl_ctx;
static int g_game_w, g_game_h;  /* the size the game created its window at */
/* The picture is scaled into the window: the game's off-screen buffer, or
 * the streaming client's video. The window can then take any size. */
static bool scalable(void) { return vfb_active() || stream_client_mode(); }

/* Centre the window on its monitor, keeping a framed window's title bar
 * inside the work area (a 1080-pixel game in a frame doesn't fit on a
 * 1080-pixel monitor). Done a moment after creation or after leaving
 * exclusive fullscreen, whose desktop mode restore is asynchronous. */
static DWORD g_place_at;
static void place_window_soon(DWORD ms) {
    g_place_at = GetTickCount() + ms;
    if (!g_place_at) g_place_at = 1;
}
void *sdl_hwnd(void);
static void client_size(int *w, int *h);
static void place_window(void) {
    HWND h = (HWND)sdl_hwnd();
    if (!h || !g_cfg.windowed) return;
    MONITORINFO mi = {sizeof mi};
    if (!GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi)) return;
    RECT area = g_cfg.borderless ? mi.rcMonitor : mi.rcWork;
    RECT wr, cr;
    GetWindowRect(h, &wr);
    GetClientRect(h, &cr);
    /* Too big for the screen (a 1080-line picture plus a title bar on a
     * 1080-line monitor): shrink it, keeping the game's shape. */
    int fw = (wr.right - wr.left) - cr.right, fh = (wr.bottom - wr.top) - cr.bottom;
    int aw = (area.right - area.left) - fw, ah = (area.bottom - area.top) - fh;
    if (scalable() && cr.right > 0 && cr.bottom > 0 && (cr.right > aw || cr.bottom > ah)) {
        int nw = cr.right, nh = cr.bottom;
        if (nw > aw) { nh = (int)((int64_t)nh * aw / nw); nw = aw; }
        if (nh > ah) { nw = (int)((int64_t)nw * ah / nh); nh = ah; }
        S.SetWindowSize(g_window, nw, nh);
        GetWindowRect(h, &wr);
    }
    int w = wr.right - wr.left, hgt = wr.bottom - wr.top;
    int x = area.left + ((area.right - area.left) - w) / 2;
    int y = area.top + ((area.bottom - area.top) - hgt) / 2;
    if (y < area.top) y = area.top;
    if (x < area.left) x = area.left;
    SetWindowPos(h, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static HMODULE g_sdl;

void sdl_bridge_load(void) {
    /* TeknoParrot's libs (also when tplibs names the TeknoParrot folder
     * itself, before the game is set up), else next to fireteam.exe. */
    wchar_t libs[1100], path[1200];
    wcsncpy(libs, g_cfg.tplibs, ARRAY_LEN(libs) - 1);
    libs[ARRAY_LEN(libs) - 1] = 0;
    config_find_libs(libs, ARRAY_LEN(libs));
    if (libs[0]) {
        swprintf(path, ARRAY_LEN(path), L"%ls\\SDL2.dll", libs);
        g_sdl = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    }
    if (!g_sdl) g_sdl = LoadLibraryW(L"SDL2.dll");
    if (!g_sdl)
        fatal("SDL2.dll wasn't found next to fireteam.exe%ls%ls (error %lu)", libs[0] ? L" or in " : L"", libs, GetLastError());
#define BIND(field, name)                                               \
    do {                                                                \
        *(FARPROC *)&S.field = GetProcAddress(g_sdl, name);             \
        if (!S.field) fatal("SDL2.dll does not export %s", name);       \
    } while (0)
    BIND(Init, "SDL_Init");
    BIND(InitSubSystem, "SDL_InitSubSystem");
    BIND(WasInit, "SDL_WasInit");
    BIND(Quit, "SDL_Quit");
    BIND(GetError, "SDL_GetError");
    BIND(GetVersion, "SDL_GetVersion");
    BIND(GL_MakeCurrent, "SDL_GL_MakeCurrent");
    BIND(SetHint, "SDL_SetHint");
    BIND(IsGameController, "SDL_IsGameController");
    BIND(GameControllerOpen, "SDL_GameControllerOpen");
    BIND(GameControllerGetAttached, "SDL_GameControllerGetAttached");
    BIND(GameControllerClose, "SDL_GameControllerClose");
    BIND(NumJoysticks, "SDL_NumJoysticks");
    BIND(JoystickOpen, "SDL_JoystickOpen");
    BIND(JoystickGetAttached, "SDL_JoystickGetAttached");
    BIND(JoystickInstanceID, "SDL_JoystickInstanceID");
    BIND(JoystickClose, "SDL_JoystickClose");
    BIND(GetWindowSize, "SDL_GetWindowSize");
    BIND(GL_SetAttribute, "SDL_GL_SetAttribute");
    BIND(GL_CreateContext, "SDL_GL_CreateContext");
    BIND(CreateWin, "SDL_CreateWindow");
    BIND(GL_SetSwapInterval, "SDL_GL_SetSwapInterval");
    BIND(GL_SwapWindow, "SDL_GL_SwapWindow");
    BIND(ShowCursor, "SDL_ShowCursor");
    BIND(PollEvent, "SDL_PollEvent");
    BIND(EventState, "SDL_EventState");
    BIND(GetKeyboardState, "SDL_GetKeyboardState");
    BIND(GetMouseState, "SDL_GetMouseState");
    BIND(GameControllerGetButton, "SDL_GameControllerGetButton");
    BIND(GameControllerGetAxis, "SDL_GameControllerGetAxis");
    BIND(GameControllerFromInstanceID, "SDL_GameControllerFromInstanceID");
    BIND(JoystickGetDeviceInstanceID, "SDL_JoystickGetDeviceInstanceID");
    BIND(GetScancodeFromName, "SDL_GetScancodeFromName");
    BIND(GameControllerGetButtonFromString, "SDL_GameControllerGetButtonFromString");
    BIND(GetScancodeName, "SDL_GetScancodeName");
    BIND(GameControllerGetStringForButton, "SDL_GameControllerGetStringForButton");
    BIND(SetWindowFullscreen, "SDL_SetWindowFullscreen");
    BIND(SetWindowPosition, "SDL_SetWindowPosition");
    BIND(GetWindowWMInfo, "SDL_GetWindowWMInfo");
    BIND(SetWindowBordered, "SDL_SetWindowBordered");
    BIND(SetWindowResizable, "SDL_SetWindowResizable");
    BIND(SetWindowSize, "SDL_SetWindowSize");
    BIND(SetWindowDisplayMode, "SDL_SetWindowDisplayMode");
    BIND(SetWindowMouseRect, "SDL_SetWindowMouseRect");
    BIND(OpenAudioDevice, "SDL_OpenAudioDevice");
    BIND(QueueAudio, "SDL_QueueAudio");
    BIND(GetQueuedAudioSize, "SDL_GetQueuedAudioSize");
    BIND(ClearQueuedAudio, "SDL_ClearQueuedAudio");
    BIND(PauseAudioDevice, "SDL_PauseAudioDevice");
#undef BIND
    uint8_t v[3];
    S.GetVersion(v);
    GetModuleFileNameW(g_sdl, path, ARRAY_LEN(path));  /* where it was actually loaded from */
    LOGI("SDL bridge: using SDL %d.%d.%d from %ls", v[0], v[1], v[2], path);

    /* Keep the window at the requested size in pixels on scaled displays,
     * and let pads keep working while the window is unfocused. */
    S.SetHint("SDL_WINDOWS_DPI_AWARENESS", "permonitorv2");
    S.SetHint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1");
    if (S.InitSubSystem(0x2000 | 0x200)) LOGW("SDL: no game controller support: %s", S.GetError());
}

/* ---- wrappers called by the game (System V) ---- */

static SYSV int sh_SDL_Init(uint32_t flags) {
    int rc = S.Init(flags);
    LOGI("SDL_Init(%#x) = %d%s%s", flags, rc, rc ? ": " : "", rc ? S.GetError() : "");
    return rc;
}
static SYSV int sh_SDL_InitSubSystem(uint32_t flags) {
    int rc = S.InitSubSystem(flags);
    LOGI("SDL_InitSubSystem(%#x) = %d%s%s", flags, rc, rc ? ": " : "", rc ? S.GetError() : "");
    return rc;
}
static SYSV uint32_t sh_SDL_WasInit(uint32_t flags) { return S.WasInit(flags); }
static SYSV void sh_SDL_Quit(void) { S.Quit(); }

/* Joysticks. The game's SDL module (0x618870) looks inside SDL 2.0.3's
 * joystick object: joystick->hwdata (+0x50) -> {int fd; ...; char *fname
 * at +0x20}, which it hands to an evdev ioctl and to `udevadm info`. So the
 * game gets a small object with that layout wrapping SDL2.dll's joystick.
 * Pads are offered as plain joysticks (never as game controllers): the
 * cabinet's controls come from the emulated I/O board (input.c), which
 * reads pads through SDL's game-controller API on its own. */
typedef struct {
    int32_t instance_id;      /* +0x00, read by SDL_JoystickInstanceID in 2.0.3 */
    uint8_t pad0[0x4c];
    struct joy_hw *hwdata;    /* +0x50 */
    int32_t ref_count;        /* +0x58 */
    uint8_t closed;           /* +0x5c */
    uint8_t pad1[3];
    void *real;               /* SDL2.dll's joystick */
} fake_joystick;
struct joy_hw {
    int32_t fd;               /* +0x00 */
    uint8_t pad[0x1c];
    char *fname;              /* +0x20 */
    char name_buf[32];
};

static SYSV int sh_SDL_IsGameController(int i) { return 0; }
static SYSV void *sh_SDL_GameControllerOpen(int i) { return NULL; }
static SYSV int sh_SDL_GameControllerGetAttached(void *c) { return 0; }
static SYSV void sh_SDL_GameControllerClose(void *c) {}
static SYSV int sh_SDL_NumJoysticks(void) { return S.NumJoysticks(); }
static SYSV void *sh_SDL_JoystickOpen(int i) {
    void *real = S.JoystickOpen(i);
    if (!real) return NULL;
    fake_joystick *j = calloc(1, sizeof *j);
    struct joy_hw *hw = calloc(1, sizeof *hw);
    j->instance_id = S.JoystickInstanceID(real);
    j->hwdata = hw;
    j->ref_count = 1;
    j->real = real;
    hw->fd = -1;
    snprintf(hw->name_buf, sizeof hw->name_buf, "/dev/input/event%d", 60 + i);
    hw->fname = hw->name_buf;
    LOGI("SDL_JoystickOpen(%d) -> instance %d", i, j->instance_id);
    return j;
}
static SYSV int sh_SDL_JoystickGetAttached(fake_joystick *j) { return j ? S.JoystickGetAttached(j->real) : 0; }
static SYSV int32_t sh_SDL_JoystickInstanceID(fake_joystick *j) { return j ? j->instance_id : -1; }
static SYSV void sh_SDL_JoystickClose(fake_joystick *j) {
    if (!j || --j->ref_count > 0) return;
    S.JoystickClose(j->real);
    j->closed = 1;  /* leaked on purpose: the game may still compare the pointer */
}

/* ---- PC input state for the emulated cabinet (input.c) ---- */
const uint8_t *sdl_keyboard_state(int *n) { return S.GetKeyboardState ? S.GetKeyboardState(n) : NULL; }

/* Position relative to the game's picture, which may be scaled and centred
 * in the window (vfb.c); *w x *h is the picture's size on screen. */
uint32_t sdl_mouse_state(int *x, int *y, int *w, int *h) {
    uint32_t b = S.GetMouseState(x, y);
    if (g_window) {
        int ww = 0, wh = 0, rx, ry;
        client_size(&ww, &wh);
        vfb_rect(ww, wh, &rx, &ry, w, h);
        *x -= rx;
        *y -= ry;
    }
    return b;
}

/* Pads through the game-controller API, opened lazily by device index. */
#define MAX_PADS 4
static void *g_pads[MAX_PADS];
static DWORD g_pads_scan;
bool sdl_pad_button(int pad, int button) {
    DWORD now = GetTickCount();
    if (now - g_pads_scan > 1000) {
        g_pads_scan = now;
        int n = S.NumJoysticks(), slot = 0;
        for (int i = 0; i < n && slot < MAX_PADS; i++) {
            if (!S.IsGameController(i)) continue;
            if (!g_pads[slot] || !S.GameControllerGetAttached(g_pads[slot])) g_pads[slot] = S.GameControllerOpen(i);
            slot++;
        }
    }
    if (pad < 0 || pad >= MAX_PADS || !g_pads[pad]) return false;
    return S.GameControllerGetButton(g_pads[pad], button) != 0;
}

int sdl_scancode_from_name(const char *name) { return S.GetScancodeFromName(name); }
const char *sdl_scancode_name(int sc) {
    const char *n = S.GetScancodeName(sc);
    return n && *n ? n : "?";
}
const char *sdl_pad_button_string(int b) {
    const char *n = S.GameControllerGetStringForButton(b);
    return n ? n : "?";
}

/* ---- live display settings (overlay) ---- */
void *sdl_window(void) { return g_window; }

void *sdl_hwnd(void) {
    static void *hwnd, *for_window;
    if (!g_window) return NULL;
    if (hwnd && for_window == g_window) return hwnd;
    uint8_t info[256] = {0};
    info[0] = 2; info[1] = 0; info[2] = 18;  /* SDL_version: anything >= 2.0.6 fills the Windows fields */
    if (!S.GetWindowWMInfo(g_window, info)) return NULL;
    memcpy(&hwnd, info + 8, sizeof hwnd);
    for_window = g_window;
    return hwnd;
}

/* The window's drawable size, from Windows: SDL's own idea of it can run
 * ahead of the real window while a fullscreen mode change settles. */
static void client_size(int *w, int *h) {
    RECT r = {0};
    HWND hw = (HWND)sdl_hwnd();
    if (hw) GetClientRect(hw, &r);
    *w = r.right;
    *h = r.bottom;
}

/* A monitor's desktop resolution in pixels: the window's monitor, or the
 * primary one before there is a window. From the display settings, so it is
 * right whatever the process's DPI awareness and while a fullscreen mode is
 * active. */
void sdl_monitor_size(int *w, int *h) {
    HWND hw = g_window ? (HWND)sdl_hwnd() : NULL;
    POINT origin = {0, 0};
    HMONITOR mon = hw ? MonitorFromWindow(hw, MONITOR_DEFAULTTONEAREST) : MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mi;
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    DEVMODEW dm;
    memset(&dm, 0, sizeof dm);
    dm.dmSize = sizeof dm;
    if (GetMonitorInfoW(mon, (MONITORINFO *)&mi) &&
        (EnumDisplaySettingsW(mi.szDevice, ENUM_REGISTRY_SETTINGS, &dm) ||
         EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) &&
        dm.dmPelsWidth && dm.dmPelsHeight) {
        *w = (int)dm.dmPelsWidth;
        *h = (int)dm.dmPelsHeight;
        return;
    }
    *w = GetSystemMetrics(SM_CXSCREEN);
    *h = GetSystemMetrics(SM_CYSCREEN);
}

/* The resolution the game draws at (passed as -f<w>x<h> at start). In a
 * window: the window size setting. Borderless and fullscreen: the largest
 * 16:9 size that fits the monitor (the monitor's own on a 16:9 screen); the
 * game is made for 16:9 cabinets and doesn't start at ultrawide sizes. */
void sdl_game_size(int *w, int *h) {
    if (g_cfg.windowed && !g_cfg.borderless) {
        *w = g_cfg.width;
        *h = g_cfg.height;
        return;
    }
    int mw, mh;
    sdl_monitor_size(&mw, &mh);
    if ((int64_t)mw * 9 > (int64_t)mh * 16) {
        *h = mh;
        *w = (int)((int64_t)mh * 16 / 9) & ~1;
    } else {
        *w = mw;
        *h = (int)((int64_t)mw * 9 / 16) & ~1;
    }
}

/* Window: the window size setting, framed and resizable. Borderless: a
 * frameless window covering the monitor. Fullscreen: exclusive, at the
 * monitor's desktop resolution. The game's picture is scaled into each. */
void sdl_apply_display(void) {
    if (!g_window) return;
    int mw, mh;
    sdl_monitor_size(&mw, &mh);
    if (g_cfg.windowed) {
        S.SetWindowFullscreen(g_window, 0);
        S.SetWindowBordered(g_window, !g_cfg.borderless);
        S.SetWindowResizable(g_window, scalable() && !g_cfg.borderless);
        if (scalable()) {
            if (g_cfg.borderless) S.SetWindowSize(g_window, mw, mh);
            else S.SetWindowSize(g_window, g_cfg.width, g_cfg.height);
        }
        place_window_soon(500);
    } else {
        struct { uint32_t format; int w, h, refresh; void *driverdata; } mode = {0, mw, mh, 0, NULL};
        if (scalable()) {
            S.SetWindowSize(g_window, mw, mh);
            S.SetWindowDisplayMode(g_window, &mode);
        }
        S.SetWindowFullscreen(g_window, SDL_WINDOW_FULLSCREEN);
    }
}

/* A Windows dialog (the Paths tab's folder picker) doesn't show over a window
 * that covers the monitor: graphics drivers can keep a borderless or
 * fullscreen OpenGL window's picture on top. So the window is a normal one
 * while the dialog is open, then goes back to the chosen mode. */
static bool g_dialog_windowed, g_dialog_borderless, g_in_dialog;

void sdl_dialog_begin(void) {
    if (!g_window || g_in_dialog) return;
    g_in_dialog = true;
    g_dialog_windowed = g_cfg.windowed;
    g_dialog_borderless = g_cfg.borderless;
    if (g_cfg.windowed && !g_cfg.borderless) return;
    g_cfg.windowed = true;
    g_cfg.borderless = false;
    sdl_apply_display();
}

void sdl_dialog_end(void) {
    if (!g_in_dialog) return;
    g_in_dialog = false;
    if (g_cfg.windowed == g_dialog_windowed && g_cfg.borderless == g_dialog_borderless) return;
    g_cfg.windowed = g_dialog_windowed;
    g_cfg.borderless = g_dialog_borderless;
    sdl_apply_display();
}

/* The window size setting (g_cfg.width x height), applied in window mode;
 * borderless and fullscreen use the monitor's resolution. The game keeps
 * drawing at the size it started with, scaled to fit. */
void sdl_apply_size(void) {
    if (!g_window || !scalable() || !g_cfg.windowed || g_cfg.borderless) return;
    S.SetWindowSize(g_window, g_cfg.width, g_cfg.height);
    place_window_soon(300);
}

void sdl_apply_vsync(void) {
    if (g_cfg.vsync >= 0) S.GL_SetSwapInterval(g_cfg.vsync);
}

void sdl_show_cursor(bool show) { S.ShowCursor(show ? 1 : 0); }

/* Closing the window or the overlay's Quit button. An arcade build never
 * expects to exit, so its shutdown path is skipped. */
void sdl_quit_game(const char *why) {
    LOGI("quit (%s), exiting", why);
    stream_host_stop();  /* online play: tell the guest, close the router port */
    TerminateProcess(GetCurrentProcess(), 0);
}

/* Reset to title: the game's operator menu in and out (input_reset_to_title),
 * behind a still of the current picture for the ~6 s that takes, so neither
 * this player nor an online one sees the menu. Game thread (GL calls). */
/* Checkpoints: a load replaces the game thread, so the GL context is let go
 * of first and taken by whichever thread carries on. */
void sdl_gl_release(void) {
    if (g_window) S.GL_MakeCurrent(g_window, NULL);
}
void sdl_gl_acquire(void) {
    if (g_window && g_gl_ctx && S.GL_MakeCurrent(g_window, g_gl_ctx)) LOGE("SDL_GL_MakeCurrent failed: %s", S.GetError());
}

void sdl_reset_to_title(void) {
    vfb_freeze(6000);
    input_reset_to_title();
}

int sdl_pad_button_from_name(const char *name) { return S.GameControllerGetButtonFromString(name); }

int sdl_pad_axis(int pad, int axis) {
    if (pad < 0 || pad >= MAX_PADS || !g_pads[pad]) return 0;
    return S.GameControllerGetAxis(g_pads[pad], axis);
}

/* The game sizes everything from this: it keeps its original size. */
static SYSV void sh_SDL_GetWindowSize(void *w, int *x, int *y) {
    if (w && w == g_window && vfb_active()) {
        int vw, vh;
        vfb_size(&vw, &vh);
        if (x) *x = vw;
        if (y) *y = vh;
        return;
    }
    S.GetWindowSize(w, x, y);
}

static SYSV int sh_SDL_GL_SetAttribute(int attr, int value) {
    int rc = S.GL_SetAttribute(attr, value);
    LOGD("SDL_GL_SetAttribute(%d, %d) = %d", attr, value, rc);
    return rc;
}

static SYSV void *sh_SDL_CreateWindow(const char *title, int x, int y, int w, int h, uint32_t flags) {
    uint32_t orig = flags;
    /* w x h is the game's resolution (-f, from sdl_game_size), which it draws
     * at; borderless and fullscreen windows take the monitor's size and the
     * picture is scaled into them (vfb.c). */
    int cw = w, ch = h;
    if (!g_cfg.windowed || g_cfg.borderless) sdl_monitor_size(&cw, &ch);
    if (g_cfg.windowed) {
        flags &= ~(SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_BORDERLESS);
        flags |= g_cfg.borderless ? SDL_WINDOW_BORDERLESS : SDL_WINDOW_RESIZABLE;
        x = y = SDL_WINDOWPOS_CENTERED;
    } else {
        flags = (flags & ~SDL_WINDOW_FULLSCREEN_DESKTOP) | SDL_WINDOW_FULLSCREEN;
    }
    void *win = S.CreateWin(title, x, y, cw, ch, flags);
    if (win) {
        g_window = win;
        g_game_w = w;
        g_game_h = h;
    }
    if (win && g_cfg.windowed) place_window_soon(100);
    if (win && g_cfg.hidecursor) S.ShowCursor(0);
    LOGI("SDL_CreateWindow(\"%s\", %dx%d -> %dx%d, flags %#x -> %#x) = %p%s%s", title ? title : "", w, h, cw, ch, orig,
         flags, win, win ? "" : ": ", win ? "" : S.GetError());
    return win;
}

static SYSV void *sh_SDL_GL_CreateContext(void *win) {
    void *ctx = S.GL_CreateContext(win);
    if (!ctx) {
        LOGE("SDL_GL_CreateContext failed: %s", S.GetError());
        return NULL;
    }
    g_gl_ctx = ctx;
    const char *(WINAPI *get_string)(unsigned) = (void *)GetProcAddress(GetModuleHandleW(L"opengl32.dll"), "glGetString");
    if (get_string)
        LOGI("OpenGL: %s / %s / %s", get_string(0x1F00), get_string(0x1F01), get_string(0x1F02));
    vfb_init(g_game_w, g_game_h);
    overlay_init();
    if (g_cfg.vsync >= 0) {
        int rc = S.GL_SetSwapInterval(g_cfg.vsync);
        LOGI("vsync %s%s%s", g_cfg.vsync ? "on" : "off", rc ? " failed: " : "", rc ? S.GetError() : "");
    }
    return ctx;
}

/* The game asks for 0 (its default on the cabinet), 1 or -1 (adaptive).
 * fireteam.ini vsync=1/0 overrides it; vsync=-1 passes the game's choice. */
static SYSV int sh_SDL_GL_SetSwapInterval(int i) {
    int want = g_cfg.vsync >= 0 ? g_cfg.vsync : i;
    int rc = S.GL_SetSwapInterval(want);
    LOGI("SDL_GL_SetSwapInterval(%d) -> %d = %d", i, want, rc);
    return rc;
}

/* Debugging aid: with the environment variable FIRETEAM_SHOT=<seconds>, the
 * back buffer is saved to pm\g7\halo\env\shot.bmp at that interval. */
static void capture_backbuffer(void *win) {
    typedef void(WINAPI * read_pixels_fn)(int, int, int, int, unsigned, unsigned, void *);
    typedef void(WINAPI * get_iv_fn)(unsigned, int *);
    typedef void(WINAPI * bind_fn)(unsigned, unsigned);
    typedef void(WINAPI * pixel_store_fn)(unsigned, int);
    typedef void(WINAPI * buffer_fn)(unsigned);
    HMODULE gl = GetModuleHandleW(L"opengl32.dll");
    read_pixels_fn read_pixels = (read_pixels_fn)GetProcAddress(gl, "glReadPixels");
    get_iv_fn get_iv = (get_iv_fn)GetProcAddress(gl, "glGetIntegerv");
    pixel_store_fn pixel_store = (pixel_store_fn)GetProcAddress(gl, "glPixelStorei");
    buffer_fn read_buffer = (buffer_fn)GetProcAddress(gl, "glReadBuffer");
    bind_fn bind_fb = (bind_fn)wglGetProcAddress("glBindFramebuffer");
    bind_fn bind_buf = (bind_fn)wglGetProcAddress("glBindBuffer");
    if (!read_pixels || !get_iv || !bind_fb || !bind_buf) return;
    int w = 0, h = 0;
    client_size(&w, &h);
    if (w <= 0 || h <= 0) return;
    int fb = 0, pbo = 0, align = 4, rb = 0;
    get_iv(0x8CAA, &fb);   /* GL_READ_FRAMEBUFFER_BINDING */
    get_iv(0x88ED, &pbo);  /* GL_PIXEL_PACK_BUFFER_BINDING */
    get_iv(0x0D05, &align);
    get_iv(0x0C02, &rb);   /* GL_READ_BUFFER */
    bind_fb(0x8CA8, 0);
    bind_buf(0x88EB, 0);
    pixel_store(0x0D05, 4);
    read_buffer(0x0405);   /* GL_BACK */
    size_t sz = (size_t)w * h * 4;
    uint8_t *px = malloc(sz);
    read_pixels(0, 0, w, h, 0x80E1 /* GL_BGRA */, 0x1401, px);
    read_buffer(rb);
    pixel_store(0x0D05, align);
    bind_buf(0x88EB, pbo);
    bind_fb(0x8CA8, fb);
    wchar_t path[1100], dir[1100];
    static int seq;
    if (g_cfg.halo[0]) swprintf(dir, ARRAY_LEN(dir), L"%ls\\env", g_cfg.halo);
    else {  /* the online player has no game folder: next to the exe */
        GetModuleFileNameW(NULL, dir, ARRAY_LEN(dir));
        wchar_t *slash = wcsrchr(dir, L'\\');
        if (slash) *slash = 0;
    }
    if (GetEnvironmentVariableA("FIRETEAM_SHOT_SEQ", NULL, 0))
        swprintf(path, ARRAY_LEN(path), L"%ls\\shot_%03d.bmp", dir, seq++);
    else
        swprintf(path, ARRAY_LEN(path), L"%ls\\shot.bmp", dir);
    FILE *f = _wfopen(path, L"wb");
    if (f) {
        uint8_t hdr[54] = {'B', 'M'};
        uint32_t v;
        v = (uint32_t)(54 + sz); memcpy(hdr + 2, &v, 4);
        v = 54; memcpy(hdr + 10, &v, 4);
        v = 40; memcpy(hdr + 14, &v, 4);
        memcpy(hdr + 18, &w, 4);
        memcpy(hdr + 22, &h, 4);  /* positive height: bottom-up, as GL reads */
        hdr[26] = 1; hdr[28] = 32;
        fwrite(hdr, 1, 54, f);
        fwrite(px, 1, sz, f);
        fclose(f);
    }
    free(px);
}

/* fireteam.ini fpscap=N: pace presents to N per second. Drivers may ignore
 * the swap interval (vsync) for windowed OpenGL; this works regardless.
 * Sleeps in 1 ms steps (timeBeginPeriod(1) is active), then spins. */
static void frame_limit(int fps) {
    static LARGE_INTEGER freq, next;
    if (fps <= 0) return;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    int64_t period = freq.QuadPart / fps;
    if (!next.QuadPart || now.QuadPart - next.QuadPart > period) next.QuadPart = now.QuadPart;  /* (re)sync */
    next.QuadPart += period;
    for (;;) {
        QueryPerformanceCounter(&now);
        int64_t left = next.QuadPart - now.QuadPart;
        if (left <= 0) break;
        if (left * 1000 > freq.QuadPart * 2) Sleep(1);
        else YieldProcessor();
    }
}

static void debug_shot(void *w) {
    static DWORD shot_every, next_shot;
    static bool init;
    if (!init) {
        init = true;
        char v[16];
        if (GetEnvironmentVariableA("FIRETEAM_SHOT", v, sizeof v)) shot_every = (DWORD)atoi(v) * 1000;
    }
    DWORD now = GetTickCount();
    if (shot_every && (int)(now - next_shot) >= 0) {
        capture_backbuffer(w);
        next_shot = now + shot_every;
    }
}

/* lockmouse=1: the cursor stays on the game's picture (not the black bars)
 * while the window has input focus. SDL applies the confinement only while
 * the window is focused and re-applies it on focus, moves and resizes; it is
 * lifted while the settings overlay is open so the window can be moved and
 * resized. */
static void update_mouse_lock(void) {
    static struct { int x, y, w, h; } cur;
    static bool locked;
    bool want = g_cfg.lockmouse && !overlay_visible();
    struct { int x, y, w, h; } r = {0, 0, 0, 0};
    if (want) {
        int ww, wh;
        client_size(&ww, &wh);
        vfb_rect(ww, wh, &r.x, &r.y, &r.w, &r.h);
        want = r.w > 0 && r.h > 0;
    }
    if (!want) {
        if (locked) S.SetWindowMouseRect(g_window, NULL);
        locked = false;
        return;
    }
    if (locked && !memcmp(&r, &cur, sizeof r)) return;
    if (S.SetWindowMouseRect(g_window, &r)) {
        STUB_ONCE("SDL_SetWindowMouseRect failed: %s", S.GetError());
        return;
    }
    if (!locked) LOGI("mouse: kept inside %dx%d at %d,%d while the window has focus", r.w, r.h, r.x, r.y);
    cur.x = r.x; cur.y = r.y; cur.w = r.w; cur.h = r.h;
    locked = true;
}

static void window_upkeep(void) {
    if (g_place_at && (int)(GetTickCount() - g_place_at) >= 0) {
        g_place_at = 0;
        place_window();
    }
    if (g_window) update_mouse_lock();
}

static SYSV int sh_SDL_PollEvent(uint8_t *ev);

/* The settings overlay is open with pausemenu=1: hold the game thread here,
 * after it presented its frame. The game's clocks stand still and FMOD's
 * mixer is suspended; meanwhile the window keeps handling messages (SDL
 * events are drained, apart from quit, which still exits) and shows the
 * game's last frame, still in the off-screen buffer, with the overlay on
 * top. A pulse from the overlay (Insert coin, Service credit) lets the game
 * run until it is over. */
static void present(void *w) {
    int ww = 0, wh = 0;
    client_size(&ww, &wh);
    vfb_present(ww, wh);
}

static void hold_while_paused(void *w) {
    LOGI("game paused (settings overlay)");
    lx_clock_pause(true);
    fmod_pause(true);
    int fps = g_cfg.fpscap > 0 && g_cfg.fpscap < 60 ? g_cfg.fpscap : 60;
    while (overlay_wants_pause() && !input_pulse_active()) {
        uint8_t ev[56];
        while (sh_SDL_PollEvent(ev)) {}
        window_upkeep();
        present(w);
        overlay_frame();
        debug_shot(w);
        S.GL_SwapWindow(w);
        frame_limit(fps);
    }
    fmod_pause(false);
    lx_clock_pause(false);
    LOGI("game resumed");
}

static SYSV void sh_SDL_GL_SwapWindow(void *w) {
    static uint64_t frames, last_log;
    frames++;
    window_upkeep();
    bool hold = overlay_wants_pause() && !input_pulse_active();
    det_frame();  /* deterministic test mode: hash the game's frame, advance its clock */
    stream_host_frame();  /* online play: send this frame to the guest */
    present(w);
    overlay_frame();
    DWORD now = GetTickCount();
    if (frames == 1) LOGI("first frame presented");
    if (frames % 5000 == 600 && GetEnvironmentVariableA("FIRETEAM_INPUTPROBE", NULL, 0)) input_debug_dump();
    static DWORD first_tick;
    static bool adj_dumped;
    if (!first_tick) first_tick = now;
    if (!adj_dumped && now - first_tick > 40000 && GetEnvironmentVariableA("FIRETEAM_ADJDUMP", NULL, 0)) {
        adj_dumped = true;
        adj_debug_dump();
    }
    /* Testing aids: FIRETEAM_ADJSET="group/name=value", FIRETEAM_TESTFS=1,
     * FIRETEAM_TESTSIZE=<w>x<h> and FIRETEAM_SAVECFG=1 exercise the overlay's
     * write paths 30 s in. */
    static bool test_done, test2_done;
    if (test_done && !test2_done && now - first_tick > 38000 && GetEnvironmentVariableA("FIRETEAM_TESTFS", NULL, 0)) {
        test2_done = true;
        g_cfg.windowed = !g_cfg.windowed;
        sdl_apply_display();
        LOGI("test: display mode -> %s", g_cfg.windowed ? "windowed" : "fullscreen");
    }
    static bool host_done;
    if (!host_done && now - first_tick > 15000 && GetEnvironmentVariableA("FIRETEAM_HOST", NULL, 0)) {
        host_done = true;
        stream_host_start();
    }
    static bool host_shown;  /* FIRETEAM_HOST_SHOW: then open the Online tab (screenshots) */
    if (host_done && !host_shown && now - first_tick > 25000 && GetEnvironmentVariableA("FIRETEAM_HOST_SHOW", NULL, 0)) {
        host_shown = true;
        overlay_show_online();
    }
    if (!test_done && now - first_tick > 30000) {
        test_done = true;
        char buf[128];
        if (GetEnvironmentVariableA("FIRETEAM_ADJSET", buf, sizeof buf)) {
            char *slash = strchr(buf, '/'), *eq = strchr(buf, '=');
            if (slash && eq) {
                *slash = *eq = 0;
                adj_set(buf, slash + 1, atoi(eq + 1));
            }
        }
        if (GetEnvironmentVariableA("FIRETEAM_TESTFS", NULL, 0)) {
            g_cfg.windowed = !g_cfg.windowed;
            sdl_apply_display();
            LOGI("test: display mode -> %s", g_cfg.windowed ? "windowed" : "fullscreen");
        }
        if (GetEnvironmentVariableA("FIRETEAM_TESTSIZE", buf, sizeof buf) && sscanf(buf, "%dx%d", &g_cfg.width, &g_cfg.height) == 2) {
            sdl_apply_size();
            LOGI("test: window size -> %dx%d", g_cfg.width, g_cfg.height);
        }
        if (GetEnvironmentVariableA("FIRETEAM_SAVECFG", NULL, 0)) {
            char *b = input_bind_lines();
            config_save(b);
            free(b);
        }
    }
    static int reset_at = -1;  /* FIRETEAM_TESTRESET=<seconds>: Reset to title then */
    if (reset_at < 0) {
        char buf[16];
        reset_at = GetEnvironmentVariableA("FIRETEAM_TESTRESET", buf, sizeof buf) ? atoi(buf) : 0;
    }
    if (reset_at > 0 && now - first_tick > (DWORD)reset_at * 1000) {
        reset_at = 0;
        sdl_reset_to_title();
    }
    /* FIRETEAM_TESTSNAP=<s>:save,<s>:load,...: checkpoints at those times */
    static char snap_plan[256];
    static int snap_pos = -1;
    if (snap_pos < 0) {
        snap_pos = 0;
        if (!GetEnvironmentVariableA("FIRETEAM_TESTSNAP", snap_plan, sizeof snap_plan)) snap_plan[0] = 0;
    }
    if (snap_plan[snap_pos]) {
        int sec = atoi(snap_plan + snap_pos);
        if (now - first_tick > (DWORD)sec * 1000) {
            const char *c = strchr(snap_plan + snap_pos, ':');
            if (c) snapshot_request(c[1] == 's' ? SNAP_SAVE : SNAP_LOAD);
            const char *nx = strchr(snap_plan + snap_pos, ',');
            snap_pos = nx ? (int)(nx - snap_plan) + 1 : (int)strlen(snap_plan);
        }
    }
    if (now - last_log >= 10000) {
        LOGD("frame %llu", (unsigned long long)frames);
        last_log = now;
    }
    debug_shot(w);
    S.GL_SwapWindow(w);
    frame_limit(g_cfg.fpscap);
    snapshot_frame();  /* F5 / F9: checkpoints, between frames */
    if (hold) hold_while_paused(w);
}
/* The game draws its own crosshairs; hidecursor=1 (default) keeps the
 * Windows cursor hidden over the window whatever the game asks for. */
static SYSV int sh_SDL_ShowCursor(int toggle) {
    if (g_cfg.hidecursor && toggle >= 0) return S.ShowCursor(0);
    return S.ShowCursor(toggle);
}

/* The game only reads info->subsystem afterwards (and ignores the result). */
static SYSV int sh_SDL_GetWindowWMInfo(void *w, uint8_t *info) {
    if (!info) return 0;
    memset(info + 4, 0, 4);  /* SDL_SYSWM_UNKNOWN */
    return 0;
}

/* Event types SDL 2.0.3 knows; newer ones are filtered out. */
static bool event_known(uint32_t t) {
    return (t >= 0x100 && t <= 0x106)      /* quit, app lifecycle */
        || t == 0x200 || t == 0x201         /* window, syswm */
        || (t >= 0x300 && t <= 0x303)       /* keyboard, text */
        || (t >= 0x400 && t <= 0x403)       /* mouse */
        || (t >= 0x600 && t <= 0x606)       /* joystick */
        || (t >= 0x650 && t <= 0x655)       /* game controller */
        || (t >= 0x700 && t <= 0x702)       /* touch */
        || (t >= 0x800 && t <= 0x802)       /* gesture */
        || t == 0x900 || t == 0x1000 || t == 0x2000
        || (t >= 0x8000 && t < 0xFFFF);     /* user events */
}

static SYSV int sh_SDL_PollEvent(uint8_t *ev) {
    uint8_t tmp[56];
    for (;;) {
        if (!S.PollEvent(tmp)) return 0;
        uint32_t type;
        memcpy(&type, tmp, 4);
        if (type == 0x100) sdl_quit_game("window closed");
        if (!event_known(type)) continue;
        /* The game keeps its size when the window is resized (vfb.c). */
        if (type == 0x200 && (tmp[12] == 5 || tmp[12] == 6) && vfb_active()) continue;
        if (ev) memcpy(ev, tmp, 56);
        return 1;
    }
}

static SYSV uint8_t sh_SDL_EventState(uint32_t type, int state) { return S.EventState(type, state); }

static const struct { const char *name; void *fn; } k_wrappers[] = {
#define W(n) {#n, (void *)sh_##n}
    W(SDL_Init), W(SDL_InitSubSystem), W(SDL_WasInit), W(SDL_Quit),
    W(SDL_IsGameController), W(SDL_GameControllerOpen), W(SDL_GameControllerGetAttached), W(SDL_GameControllerClose),
    W(SDL_NumJoysticks), W(SDL_JoystickOpen), W(SDL_JoystickGetAttached), W(SDL_JoystickInstanceID),
    W(SDL_JoystickClose), W(SDL_GetWindowSize), W(SDL_GL_SetAttribute), W(SDL_GL_CreateContext),
    W(SDL_CreateWindow), W(SDL_GL_SetSwapInterval), W(SDL_GL_SwapWindow), W(SDL_GetWindowWMInfo),
    W(SDL_ShowCursor), W(SDL_PollEvent), W(SDL_EventState),
#undef W
};

void *sdl_bridge_find(const char *name) {
    for (size_t i = 0; i < ARRAY_LEN(k_wrappers); i++)
        if (!strcmp(k_wrappers[i].name, name)) return k_wrappers[i].fn;
    return NULL;
}

/* ---- the streaming client: a window of its own, without the game ---- */

static uint32_t g_audio_dev;

bool sdl_client_open(void) {
    if (S.Init(0x20 | 0x10 | 0x200 | 0x2000)) {  /* video, audio, joystick, game controller */
        LOGE("SDL_Init: %s", S.GetError());
        return false;
    }
    S.GL_SetAttribute(17, 3);  /* GL 3.3 compatibility, as the game uses */
    S.GL_SetAttribute(18, 3);
    S.GL_SetAttribute(21, 2);
    S.GL_SetAttribute(5, 1);
    int w = g_cfg.width, h = g_cfg.height;
    uint32_t flags = 0x2;  /* SDL_WINDOW_OPENGL */
    if (!g_cfg.windowed || g_cfg.borderless) sdl_monitor_size(&w, &h);
    if (!g_cfg.windowed) flags |= SDL_WINDOW_FULLSCREEN;
    else flags |= g_cfg.borderless ? SDL_WINDOW_BORDERLESS : SDL_WINDOW_RESIZABLE;
    g_window = S.CreateWin("Raven Claw (online)", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w, h, flags);
    if (!g_window) { LOGE("SDL_CreateWindow: %s", S.GetError()); return false; }
    if (!S.GL_CreateContext(g_window)) { LOGE("SDL_GL_CreateContext: %s", S.GetError()); return false; }
    S.GL_SetSwapInterval(g_cfg.vsync > 0 ? 1 : 0);
    if (g_cfg.hidecursor) S.ShowCursor(0);
    if (g_cfg.windowed) place_window_soon(100);
    overlay_init();
    return true;
}

/* Returns false when the window has been closed. */
bool sdl_client_pump(void) {
    uint8_t ev[56];
    while (S.PollEvent(ev)) {
        uint32_t type;
        memcpy(&type, ev, 4);
        if (type == 0x100) return false;  /* SDL_QUIT */
    }
    window_upkeep();
    return true;
}

void sdl_client_size(int *w, int *h) { client_size(w, h); }

void sdl_client_present(void) {
    overlay_frame();
    debug_shot(g_window);
    S.GL_SwapWindow(g_window);
    frame_limit(g_cfg.fpscap > 0 ? g_cfg.fpscap : 60);
}

bool sdl_audio_open(int rate) {
    if (g_audio_dev) return true;
    if (GetEnvironmentVariableA("FIRETEAM_NOSOUND", NULL, 0)) return false;
    struct { int freq; uint16_t format; uint8_t channels, silence; uint16_t samples, padding; uint32_t size; void *cb, *ud; } want, have;
    memset(&want, 0, sizeof want);
    want.freq = rate;
    want.format = 0x8010;  /* AUDIO_S16LSB */
    want.channels = 2;
    want.samples = 512;
    g_audio_dev = S.OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!g_audio_dev) { LOGW("stream: no sound output: %s", S.GetError()); return false; }
    S.PauseAudioDevice(g_audio_dev, 0);
    return true;
}
void sdl_audio_queue(const void *pcm, uint32_t bytes) { if (g_audio_dev) S.QueueAudio(g_audio_dev, pcm, bytes); }
uint32_t sdl_audio_queued(void) { return g_audio_dev ? S.GetQueuedAudioSize(g_audio_dev) : 0; }
void sdl_audio_clear(void) { if (g_audio_dev) S.ClearQueuedAudio(g_audio_dev); }
