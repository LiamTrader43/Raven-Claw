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
 *    borderless flags are removed and the window is centred. */
#include "sdl.h"
#include "input.h"
#include "adj.h"
#include "overlay.h"
#include <windows.h>

#define SDL_INIT_VIDEO 0x20u
#define SDL_WINDOW_FULLSCREEN 0x1u
#define SDL_WINDOW_BORDERLESS 0x10u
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
} S;

static void *g_window;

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
static void place_window(void) {
    HWND h = (HWND)sdl_hwnd();
    if (!h || !g_cfg.windowed) return;
    MONITORINFO mi = {sizeof mi};
    if (!GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi)) return;
    RECT wr;
    GetWindowRect(h, &wr);
    int w = wr.right - wr.left, hgt = wr.bottom - wr.top;
    RECT area = g_cfg.borderless ? mi.rcMonitor : mi.rcWork;
    int x = area.left + ((area.right - area.left) - w) / 2;
    int y = area.top + ((area.bottom - area.top) - hgt) / 2;
    if (y < area.top) y = area.top;
    if (x < area.left) x = area.left;
    SetWindowPos(h, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static HMODULE g_sdl;

void sdl_bridge_load(void) {
    wchar_t path[1100];
    swprintf(path, ARRAY_LEN(path), L"%ls\\SDL2.dll", g_cfg.tplibs);
    g_sdl = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_sdl) g_sdl = LoadLibraryW(L"SDL2.dll");
    if (!g_sdl) fatal("SDL2.dll not found in %ls (error %lu)", g_cfg.tplibs, GetLastError());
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
#undef BIND
    uint8_t v[3];
    S.GetVersion(v);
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

uint32_t sdl_mouse_state(int *x, int *y, int *w, int *h) {
    uint32_t b = S.GetMouseState(x, y);
    if (g_window) S.GetWindowSize(g_window, w, h);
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
    if (!g_window) return NULL;
    uint8_t info[256] = {0};
    info[0] = 2; info[1] = 0; info[2] = 18;  /* SDL_version: anything >= 2.0.6 fills the Windows fields */
    if (!S.GetWindowWMInfo(g_window, info)) return NULL;
    void *hwnd;
    memcpy(&hwnd, info + 8, sizeof hwnd);
    return hwnd;
}

void sdl_apply_display(void) {
    if (!g_window) return;
    if (g_cfg.windowed) {
        S.SetWindowFullscreen(g_window, 0);
        S.SetWindowBordered(g_window, !g_cfg.borderless);
        place_window_soon(500);
    } else {
        S.SetWindowFullscreen(g_window, SDL_WINDOW_FULLSCREEN);
    }
}

void sdl_apply_vsync(void) {
    if (g_cfg.vsync >= 0) S.GL_SetSwapInterval(g_cfg.vsync);
}

void sdl_show_cursor(bool show) { S.ShowCursor(show ? 1 : 0); }
int sdl_pad_button_from_name(const char *name) { return S.GameControllerGetButtonFromString(name); }

int sdl_pad_axis(int pad, int axis) {
    if (pad < 0 || pad >= MAX_PADS || !g_pads[pad]) return 0;
    return S.GameControllerGetAxis(g_pads[pad], axis);
}

static SYSV void sh_SDL_GetWindowSize(void *w, int *x, int *y) { S.GetWindowSize(w, x, y); }

static SYSV int sh_SDL_GL_SetAttribute(int attr, int value) {
    int rc = S.GL_SetAttribute(attr, value);
    LOGD("SDL_GL_SetAttribute(%d, %d) = %d", attr, value, rc);
    return rc;
}

static SYSV void *sh_SDL_CreateWindow(const char *title, int x, int y, int w, int h, uint32_t flags) {
    uint32_t orig = flags;
    if (g_cfg.windowed) {
        flags &= ~(SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_BORDERLESS);
        if (g_cfg.borderless) flags |= SDL_WINDOW_BORDERLESS;
        x = y = SDL_WINDOWPOS_CENTERED;
    }
    void *win = S.CreateWin(title, x, y, w, h, flags);
    if (win) g_window = win;
    if (win && g_cfg.windowed) place_window_soon(100);
    if (win && g_cfg.hidecursor) S.ShowCursor(0);
    LOGI("SDL_CreateWindow(\"%s\", %dx%d, flags %#x -> %#x) = %p%s%s", title ? title : "", w, h, orig, flags, win,
         win ? "" : ": ", win ? "" : S.GetError());
    return win;
}

static SYSV void *sh_SDL_GL_CreateContext(void *win) {
    void *ctx = S.GL_CreateContext(win);
    if (!ctx) {
        LOGE("SDL_GL_CreateContext failed: %s", S.GetError());
        return NULL;
    }
    const char *(WINAPI *get_string)(unsigned) = (void *)GetProcAddress(GetModuleHandleW(L"opengl32.dll"), "glGetString");
    if (get_string)
        LOGI("OpenGL: %s / %s / %s", get_string(0x1F00), get_string(0x1F01), get_string(0x1F02));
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
    S.GetWindowSize(win, &w, &h);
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
    wchar_t path[1100];
    static int seq;
    if (GetEnvironmentVariableA("FIRETEAM_SHOT_SEQ", NULL, 0))
        swprintf(path, ARRAY_LEN(path), L"%ls\\env\\shot_%03d.bmp", g_cfg.halo, seq++);
    else
        swprintf(path, ARRAY_LEN(path), L"%ls\\env\\shot.bmp", g_cfg.halo);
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

static void window_upkeep(void) {
    if (g_place_at && (int)(GetTickCount() - g_place_at) >= 0) {
        g_place_at = 0;
        place_window();
    }
}

static SYSV int sh_SDL_PollEvent(uint8_t *ev);

/* The settings overlay is open with pausemenu=1: hold the game thread here,
 * after it presented its frame. The game's clocks stand still and FMOD's
 * mixer is suspended; meanwhile the window keeps handling messages (SDL
 * events are drained, apart from quit, which still exits) and shows the
 * game's last frame with the overlay on top. A pulse from the overlay
 * (Insert coin, Service credit) lets the game run until it is over. */
static void hold_while_paused(void *w) {
    LOGI("game paused (settings overlay)");
    lx_clock_pause(true);
    fmod_pause(true);
    int fps = g_cfg.fpscap > 0 && g_cfg.fpscap < 60 ? g_cfg.fpscap : 60;
    while (overlay_wants_pause() && !input_pulse_active()) {
        uint8_t ev[56];
        while (sh_SDL_PollEvent(ev)) {}
        window_upkeep();
        int cw = 0, ch = 0;
        S.GetWindowSize(w, &cw, &ch);
        overlay_show_frozen(cw, ch);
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
    if (hold) {
        int fw = 0, fh = 0;
        S.GetWindowSize(w, &fw, &fh);
        hold = overlay_freeze(fw, fh);  /* before the overlay is drawn over it */
    }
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
    /* Testing aids: FIRETEAM_ADJSET="group/name=value" and FIRETEAM_SAVECFG=1
     * exercise the overlay's write paths 30 s in. */
    static bool test_done, test2_done;
    if (test_done && !test2_done && now - first_tick > 38000 && GetEnvironmentVariableA("FIRETEAM_TESTFS", NULL, 0)) {
        test2_done = true;
        g_cfg.windowed = !g_cfg.windowed;
        sdl_apply_display();
        LOGI("test: display mode -> %s", g_cfg.windowed ? "windowed" : "fullscreen");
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
        if (GetEnvironmentVariableA("FIRETEAM_SAVECFG", NULL, 0)) {
            char *b = input_bind_lines();
            config_save(b);
            free(b);
        }
    }
    if (now - last_log >= 10000) {
        LOGD("frame %llu", (unsigned long long)frames);
        last_log = now;
    }
    debug_shot(w);
    S.GL_SwapWindow(w);
    frame_limit(g_cfg.fpscap);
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
        /* Closing the window (or Esc, unless escquit=0) ends the game. An
         * arcade build never expects to exit, so skip its shutdown path. */
        bool quit = type == 0x100;
        if (type == 0x300 && g_cfg.escquit) {
            int32_t scancode;
            memcpy(&scancode, tmp + 16, 4);
            quit = scancode == 41;  /* SDL_SCANCODE_ESCAPE */
        }
        if (quit) {
            LOGI("SDL: quit requested, exiting");
            TerminateProcess(GetCurrentProcess(), 0);
        }
        if (!event_known(type)) continue;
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
