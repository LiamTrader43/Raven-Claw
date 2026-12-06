// Settings overlay: Dear ImGui drawn over the game, toggled with F1.
//
// Rendering happens in the SDL swap hook (sdl.c), on the game thread, with
// ImGui's OpenGL3 backend; the backend saves and restores the GL state it
// touches, and the default framebuffer is bound around it. Input comes from
// subclassing the game window's WndProc and feeding ImGui's Win32 backend;
// SDL still sees every message except F1 and, while the overlay is open,
// Esc. While open, the emulated cabinet ignores the PC's input
// (input_set_suspended), so clicking in the overlay doesn't shoot.
//
// Tabs:
//   Display   window/fullscreen, window size / resolution, vsync and fps cap (all live)
//   Controls  rebinding of the cabinet controls
//   Operator  coin/service/test buttons and the game's operator adjustments,
//             saved by the game itself into pmuser/adj
//   System    pausing, integrity check skip, gun calibration
//   Online    host or join a game
//   Paths     the game folder and TeknoParrot's library folder (root= and
//             tplibs=); saving them (re)starts the game. Without them
//             fireteam.exe opens the online player, which has this tab too.
// A Quit button (with a confirmation) at the bottom ends the game.
// Settings that live in fireteam.ini are saved when the overlay closes.
//
// With pausemenu=1 (default) the game is paused while the overlay is open:
// sdl.c holds the game thread and keeps showing the game's last frame.

#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "imgui_impl_win32.h"

extern "C" {
#include "adj.h"
#include "common.h"
#include "input.h"
#include "overlay.h"
#include "sdl.h"
#include "vfb.h"
#include "stream.h"
#include "wiimote.h"
#include "snapshot.h"
}

#include <windows.h>
#include <shobjidl.h>
#include <GL/gl.h>
#include <cmath>
#include <cstring>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

static bool g_ready, g_visible, g_dirty;
static HWND g_hwnd;
static WNDPROC g_prev_proc;
static DWORD g_hint_until;
static int g_capture_ctl = -1, g_capture_slot;
static char g_status[160];
static int g_force_tab = -1;  // debugging: FIRETEAM_OVERLAY_TAB=<0-5> opens on that tab
static int g_next_tab = -1;   // a tab to switch to on the next frame (from a button in another tab)
static DWORD g_status_until;

typedef void(APIENTRY *PFN_BindFramebuffer)(GLenum, GLuint);
static PFN_BindFramebuffer p_glBindFramebuffer;


static void status(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_status, sizeof g_status, fmt, ap);
    va_end(ap);
    g_status_until = GetTickCount() + 4000;
}

static void save_ini(void) {
    char *binds = input_bind_lines();
    bool ok = config_save(binds);
    free(binds);
    if (ok) g_dirty = false;
    status(ok ? "Saved to fireteam.ini" : "Could not write fireteam.ini");
}

static int g_wcal = -1, g_wcal_step;  // Wii Remote calibration: the remote; 0 = top-left target, 1 = bottom-right

static void set_visible(bool v) {
    if (v == g_visible) return;
    g_visible = v;
    g_capture_ctl = -1;
    g_wcal = -1;
    input_set_suspended(v);
    if (!v && g_dirty) save_ini();
}

// The mouse position in the window (client pixels), from its messages.
static volatile LONG g_mouse_x = -1, g_mouse_y = -1;
extern "C" bool overlay_mouse_pos(int *x, int *y) {
    if (g_mouse_x < 0) return false;
    *x = g_mouse_x;
    *y = g_mouse_y;
    return true;
}

static LRESULT CALLBACK overlay_wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_MOUSEMOVE) {
        g_mouse_x = (short)LOWORD(l);
        g_mouse_y = (short)HIWORD(l);
    }
    if (m == WM_KEYDOWN || m == WM_SYSKEYDOWN) {
        if (w == VK_F1) {
            if (!(l & (1 << 30))) set_visible(!g_visible);
            return 0;
        }
        // Checkpoints: F5 saves, F9 loads (snapshot.c), not while this menu is open.
        if ((w == VK_F5 || w == VK_F9) && !stream_client_mode()) {
            if (!g_visible && !(l & (1 << 30))) snapshot_request(w == VK_F5 ? SNAP_SAVE : SNAP_LOAD);
            return 0;
        }
        if (g_visible && w == VK_ESCAPE) {
            if (g_capture_ctl >= 0) g_capture_ctl = -1;
            else set_visible(false);
            return 0;
        }
    }
    if ((m == WM_KEYUP || m == WM_SYSKEYUP) && (w == VK_F1 || (g_visible && w == VK_ESCAPE))) return 0;
    if ((m == WM_KEYUP || m == WM_SYSKEYUP) && (w == VK_F5 || w == VK_F9) && !stream_client_mode()) return 0;
    if (g_visible && ImGui_ImplWin32_WndProcHandler(h, m, w, l)) return 1;
    return CallWindowProcW(g_prev_proc, h, m, w, l);
}

extern "C" void overlay_init(void) {
    if (g_ready) return;
    g_hwnd = (HWND)sdl_hwnd();
    if (!g_hwnd) {
        LOGW("overlay: no window handle, settings overlay disabled");
        return;
    }
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;  // nothing written into the game folder
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    RECT rc;
    GetClientRect(g_hwnd, &rc);
    float scale = (float)(rc.bottom - rc.top) / 1080.0f;
    if (scale < 1.0f) scale = 1.0f;
    if (scale > 2.5f) scale = 2.5f;
    ImGui::StyleColorsDark();
    ImGuiStyle &st = ImGui::GetStyle();
    st.WindowRounding = 6;
    st.FrameRounding = 4;
    st.GrabRounding = 4;
    st.ScaleAllSizes(scale);
    if (!io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 20.0f * scale))
        io.Fonts->AddFontDefault();

    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplOpenGL3_Init("#version 130");
    p_glBindFramebuffer = (PFN_BindFramebuffer)wglGetProcAddress("glBindFramebuffer");

    g_prev_proc = (WNDPROC)SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, (LONG_PTR)overlay_wndproc);
    g_hint_until = GetTickCount() + 12000;
    char tab[8];
    if (GetEnvironmentVariableA("FIRETEAM_OVERLAY_TAB", tab, sizeof tab)) {
        g_force_tab = atoi(tab);
        set_visible(true);
    }
    g_ready = true;
    LOGI("overlay: ready (F1)");
}

// ---------------------------------------------------------------- Display

struct Res { int w, h; };
static const Res k_res[] = {{1280, 720}, {1600, 900}, {1920, 1080}, {2560, 1440}, {3840, 2160}};

static void tab_display(void) {
    ImGui::SeparatorText("Window");
    int mode = !g_cfg.windowed ? 2 : g_cfg.borderless ? 1 : 0;
    bool pick = ImGui::RadioButton("Window", &mode, 0);
    ImGui::SameLine();
    pick |= ImGui::RadioButton("Borderless window", &mode, 1);
    ImGui::SameLine();
    pick |= ImGui::RadioButton("Fullscreen", &mode, 2);
    if (pick) {
        g_cfg.windowed = mode != 2;
        if (mode != 2) g_cfg.borderless = mode == 1;
        sdl_apply_display();
        g_dirty = true;
    }
    int mw = 0, mh = 0;
    sdl_monitor_size(&mw, &mh);
    if (mode == 0) {
        char cur[64];
        snprintf(cur, sizeof cur, "%d x %d", g_cfg.width, g_cfg.height);
        if (ImGui::BeginCombo("Window size", cur)) {
            for (const Res &r : k_res) {
                char lbl[64];
                snprintf(lbl, sizeof lbl, "%d x %d", r.w, r.h);
                bool sel = r.w == g_cfg.width && r.h == g_cfg.height;
                if (ImGui::Selectable(lbl, sel) && !sel) {
                    g_cfg.width = r.w;
                    g_cfg.height = r.h;
                    sdl_apply_size();
                    g_dirty = true;
                }
            }
            ImGui::EndCombo();
        }
    } else {
        ImGui::TextDisabled(mode == 1 ? "Covers the monitor, at its resolution: %d x %d."
                                      : "Exclusive fullscreen at the monitor's resolution: %d x %d.", mw, mh);
    }
    // The game's own resolution is fixed while it runs; the picture is scaled.
    int gw = 0, gh = 0, nw = 0, nh = 0;
    sdl_game_size(&nw, &nh);
    if (!vfb_active())
        ImGui::TextDisabled("This driver can't scale the game: changes apply after a restart.");
    else {
        vfb_size(&gw, &gh);
        if (gw != nw || gh != nh)
            ImGui::TextDisabled("The game draws at %d x %d, scaled to fit; from the next start at %d x %d.", gw, gh, nw, nh);
        else
            ImGui::TextDisabled("The game draws at %d x %d, scaled to fit%s.", gw, gh,
                                mode == 0 ? " (the window can also be resized or maximised)" : "");
    }

    ImGui::SeparatorText("Frame rate");
    const char *vs[] = {"Off", "On", "Game's choice (off)"};
    int vi = g_cfg.vsync < 0 ? 2 : g_cfg.vsync ? 1 : 0;
    if (ImGui::Combo("VSync", &vi, vs, 3)) {
        g_cfg.vsync = vi == 2 ? -1 : vi;
        sdl_apply_vsync();
        g_dirty = true;
    }
    if (ImGui::SliderInt("FPS cap", &g_cfg.fpscap, 0, 240, g_cfg.fpscap ? "%d" : "unlimited")) g_dirty = true;
    ImGui::TextDisabled("Some drivers ignore vsync in a window; the cap works regardless (0 = unlimited).");

    ImGui::SeparatorText("Mouse");
    if (ImGui::Checkbox("Hide the Windows cursor over the game", &g_cfg.hidecursor)) {
        sdl_show_cursor(!g_cfg.hidecursor);
        g_dirty = true;
    }
    if (ImGui::Checkbox("Keep the mouse inside the game while it has focus", &g_cfg.lockmouse)) g_dirty = true;
    ImGui::TextDisabled("The mouse is free while this menu is open, and when you switch to another window.");
}

// ---------------------------------------------------------------- Controls

// ---- Wii Remotes (wiimote.c): status and calibration, in the Controls tab ----

static float g_wcal_pts[4];
static uint16_t g_wm_prev[WIIMOTE_MAX];  // last frame's buttons, for presses

static void wiimote_section(void) {
    ImGui::SeparatorText("Wii Remotes");
    if (ImGui::Checkbox("Use Wii Remotes as light guns", &g_cfg.wiimote)) {
        g_dirty = true;
        if (g_cfg.wiimote) wiimote_start();
    }
    if (!g_cfg.wiimote) return;
    ImGui::TextWrapped("Pair a remote in Windows' Bluetooth settings (press 1 and 2 on it together to make it "
                       "visible), or connect it through a Mayflash DolphinBar in mode 4, and put a sensor bar above "
                       "or below the screen. The first remote is player 1's gun, the second player 2's. B fires, A "
                       "reloads, the D-pad throws a grenade, + starts, - inserts a coin and Home opens this menu.");
    for (int i = 0; i < WIIMOTE_MAX; i++) {
        ImGui::PushID(i);
        wiimote_info w;
        bool c = wiimote_get(i, &w);
        ImGui::Text("Player %d:", i + 1);
        ImGui::SameLine();
        if (!c) {
            ImGui::TextDisabled("no remote connected");
        } else {
            char bat[24] = "";
            if (w.battery >= 0) snprintf(bat, sizeof bat, ", battery %d%%", w.battery);
            if (w.pointing)
                ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.45f, 1), "sees the sensor bar (%d light%s)", w.dots,
                                   w.dots == 1 ? "" : "s");
            else ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.4f, 1), "can't see the sensor bar");
            ImGui::SameLine(0, 0);
            ImGui::Text("%s, %s", bat, w.calibrated ? "calibrated" : "not calibrated");
            ImGui::SameLine();
            if (g_wcal == i) {
                if (ImGui::SmallButton("Cancel")) g_wcal = -1;
            } else {
                if (g_wcal >= 0) ImGui::BeginDisabled();
                if (ImGui::SmallButton("Calibrate")) { g_wcal = i; g_wcal_step = 0; }
                if (w.calibrated) {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Clear")) {
                        g_cfg.wiimote_cal_have[i] = false;
                        wiimote_set_calibration(i, nullptr);
                        g_dirty = true;
                    }
                }
                if (g_wcal >= 0) ImGui::EndDisabled();
            }
        }
        ImGui::PopID();
    }
    if (g_wcal >= 0)
        ImGui::TextWrapped("Player %d: aim at the %s target on the game's picture and press B.", g_wcal + 1,
                           g_wcal_step == 0 ? "top-left" : "bottom-right");
}

// While calibrating: the target to aim at, and where the remote points now.
static void wiimote_calibration_frame(void) {
    if (g_wcal < 0) return;
    wiimote_info w;
    if (!wiimote_get(g_wcal, &w)) { g_wcal = -1; return; }
    ImGuiIO &io = ImGui::GetIO();
    int px, py, pw, ph;
    vfb_rect((int)io.DisplaySize.x, (int)io.DisplaySize.y, &px, &py, &pw, &ph);
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    float t = g_wcal_step == 0 ? 0.1f : 0.9f;
    ImVec2 c(px + t * pw, py + t * ph);
    float r = ImGui::GetFontSize() * 1.4f;
    ImU32 col = IM_COL32(255, 150, 70, 255);
    dl->AddCircle(c, r, col, 32, 3.0f);
    dl->AddLine(ImVec2(c.x - r * 1.5f, c.y), ImVec2(c.x + r * 1.5f, c.y), col, 2.0f);
    dl->AddLine(ImVec2(c.x, c.y - r * 1.5f), ImVec2(c.x, c.y + r * 1.5f), col, 2.0f);
    if (w.pointing)  // the uncalibrated pointer: only a guide, the calibration makes it exact
        dl->AddCircleFilled(ImVec2(px + w.raw_x * pw, py + w.raw_y * ph), r * 0.3f, IM_COL32(120, 200, 255, 220));
    if ((w.buttons & WM_B) && !(g_wm_prev[g_wcal] & WM_B)) {
        if (!w.pointing) {
            status("Player %d's remote can't see the sensor bar", g_wcal + 1);
            return;
        }
        g_wcal_pts[g_wcal_step * 2] = w.raw_x;
        g_wcal_pts[g_wcal_step * 2 + 1] = w.raw_y;
        if (++g_wcal_step < 2) return;
        if (fabsf(g_wcal_pts[2] - g_wcal_pts[0]) < 0.05f || fabsf(g_wcal_pts[3] - g_wcal_pts[1]) < 0.05f) {
            status("Those two aims were too close together: try again");
            g_wcal_step = 0;
            return;
        }
        memcpy(g_cfg.wiimote_cal[g_wcal], g_wcal_pts, sizeof g_wcal_pts);
        g_cfg.wiimote_cal_have[g_wcal] = true;
        wiimote_set_calibration(g_wcal, g_wcal_pts);
        g_dirty = true;
        status("Player %d's remote is calibrated", g_wcal + 1);
        g_wcal = -1;
    }
}

static void tab_controls(void) {
    if (g_capture_ctl >= 0) {
        int src = input_capture_poll();
        if (src >= 0) {
            input_set_binding(g_capture_ctl, g_capture_slot, src);
            g_capture_ctl = -1;
            g_dirty = true;
        }
    }
    ImGui::TextWrapped("Click a binding, then press a key, mouse button or controller button. "
                       "Esc cancels. Player 1 aims with the mouse; player 2 with the first controller's sticks.");
    if (ImGui::BeginTable("binds", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Control", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Bindings", ImGuiTableColumnFlags_WidthStretch, 2.6f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed);
        for (int c = 0; c < input_control_count(); c++) {
            ImGui::PushID(c);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(input_control_label(c));
            ImGui::TableNextColumn();
            int n = 0;
            for (int s = 0; s < INPUT_MAX_BIND; s++) {
                int src = input_binding(c, s);
                if (src < 0 && !(g_capture_ctl == c && g_capture_slot == s)) continue;
                char name[64];
                if (g_capture_ctl == c && g_capture_slot == s) snprintf(name, sizeof name, "press...");
                else input_source_name(src, name, sizeof name);
                ImGui::PushID(s);
                if (n++) ImGui::SameLine();
                if (ImGui::Button(name)) {
                    g_capture_ctl = c;
                    g_capture_slot = s;
                    input_capture_begin();
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click to change; right-click to remove");
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                    input_set_binding(c, s, -1);
                    g_dirty = true;
                }
                ImGui::PopID();
            }
            int free_slot = -1;
            for (int s = 0; s < INPUT_MAX_BIND && free_slot < 0; s++)
                if (input_binding(c, s) < 0) free_slot = s;
            if (free_slot >= 0 && !(g_capture_ctl == c && g_capture_slot == free_slot)) {
                if (n) ImGui::SameLine();
                if (ImGui::Button("+")) {
                    g_capture_ctl = c;
                    g_capture_slot = free_slot;
                    input_capture_begin();
                }
            }
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("Clear")) {
                for (int s = INPUT_MAX_BIND - 1; s >= 0; s--) input_set_binding(c, s, -1);
                g_dirty = true;
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (ImGui::Button("Reset all to defaults")) {
        input_reset_bindings();
        g_capture_ctl = -1;
        g_dirty = true;
    }
    wiimote_section();
}

// ---------------------------------------------------------------- Operator

static const struct { const char *group, *name, *label; } k_common[] = {
    {"playerCost", "freeplay", "Free play"},
    {"playerCost", "gameCost", "Cost to start"},
    {"playerCost", "continueCost", "Cost to continue"},
    {"coin", "coin0Value", "Coin 1 value"},
    {"coin", "coin1Value", "Coin 2 value"},
    {"sound", "gameVolume", "Game volume"},
    {"sound", "attractVolume", "Attract volume"},
    {"gameOptions", "minGameTime", "Minimum game time (s)"},
    {"gameOptions", "subtitles", "Subtitles"},
    {"gameOptions", "violence", "Violence"},
    {"gameOptions", "HUDviolence", "HUD violence"},
    {"hardware", "forcefeedback", "Force feedback"},
};

// One adjustment row: checkbox for 0/1, slider for small ranges, input otherwise.
static void adj_row(const char *group, const char *name, const char *label) {
    adj_info in;
    if (!adj_get(group, name, &in)) return;
    ImGui::PushID(group);
    ImGui::PushID(name);
    int v = in.value;
    bool money = in.has_def && in.raw[6] == 100;
    bool changed = false;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    if (in.has_def && in.min == 0 && in.max == 1) {
        bool b = v != 0;
        if (ImGui::Checkbox(label, &b)) { v = b; changed = true; }
    } else if (in.has_def && !money && in.max - in.min <= 2000) {
        ImGui::SliderInt(label, &v, in.min, in.max);
        changed = ImGui::IsItemDeactivatedAfterEdit();
    } else {
        int step = in.has_def && in.step > 0 ? in.step : 1;
        if (ImGui::InputInt(label, &v, step, step * 4)) changed = !ImGui::IsItemActive() || ImGui::IsKeyPressed(ImGuiKey_Enter);
        if (ImGui::IsItemDeactivatedAfterEdit()) changed = true;
    }
    if (money) {
        ImGui::SameLine();
        ImGui::TextDisabled("$%d.%02d", v / 100, v % 100);
    }
    if (in.has_def && v != in.def) {
        ImGui::SameLine();
        if (ImGui::SmallButton("default")) { v = in.def; changed = true; }
    }
    if (changed) {
        if (in.has_def) {
            if (v < in.min) v = in.min;
            if (v > in.max) v = in.max;
        }
        if (v != in.value) {
            bool ok = adj_set(group, name, v);
            status(ok ? "%s/%s saved" : "Could not save %s/%s", group, name);
        }
    }
    ImGui::PopID();
    ImGui::PopID();
}

static void tab_operator(void) {
    ImGui::SeparatorText("Cabinet");
    if (ImGui::Button("Insert coin")) input_pulse(INPUT_COIN1, 150);
    ImGui::SameLine();
    if (ImGui::Button("Service credit")) input_pulse(INPUT_SERVICE, 150);
    ImGui::SameLine();
    if (ImGui::Button("Open operator menu")) {
        set_visible(false);
        input_pulse(INPUT_TEST, 1000);  // the game ignores a shorter press of TEST
    }
    ImGui::TextDisabled("The operator menu is the game's own (TEST button); it has diagnostics and factory setup.");

    ImGui::SeparatorText("Common settings");
    for (const auto &c : k_common) adj_row(c.group, c.name, c.label);

    ImGui::SeparatorText("All operator adjustments");
    static adj_item items[512];
    int n = adj_list(items, 512);
    if (!n) ImGui::TextDisabled("(available once the game has started)");
    const char *open_group = nullptr;
    bool open = false;
    for (int i = 0; i < n; i++) {
        if (!open_group || strcmp(open_group, items[i].group)) {
            if (open_group && open) ImGui::TreePop();
            open_group = items[i].group;
            open = ImGui::TreeNode(open_group);
        }
        if (open) adj_row(items[i].group, items[i].name, items[i].name);
    }
    if (open_group && open) ImGui::TreePop();
    ImGui::TextDisabled("Saved immediately by the game. Some take effect at the next game or after a restart.");
}

// ---------------------------------------------------------------- System

static void tab_system(void) {
    ImGui::SeparatorText("This menu");
    if (ImGui::Checkbox("Pause the game while this menu is open", &g_cfg.pausemenu)) g_dirty = true;
    ImGui::TextDisabled("Freezes the game, its clock and its sound until the menu closes.");

    ImGui::SeparatorText("Boot");
    if (ImGui::Checkbox("Skip the filesystem integrity check", &g_cfg.skipfiletest)) g_dirty = true;
    ImGui::TextDisabled("The check always fails on a dumped game and then waits for TEST. Applies at the next start.");
    if (ImGui::Checkbox("Calibrate the guns automatically", &g_cfg.guncal)) g_dirty = true;
    ImGui::TextDisabled("Off: the game asks for gun calibration at boot. Applies at the next start.");

    ImGui::SeparatorText("Settings file");
    ImGui::TextWrapped("%ls", g_cfg.ini_path);
    if (ImGui::Button("Save now")) save_ini();
}

// ---------------------------------------------------------------- Online

static char g_join_code[64];
static char g_reply_code[64], g_reply_msg[200];

// Joining from inside the game: the online player is a separate window
// (fireteam.exe --join <code>); this game closes.
static void join_from_game(void) {
    wchar_t exe[1100], cmd[1300];
    GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
    swprintf(cmd, ARRAYSIZE(cmd), L"\"%ls\" --join %hs", exe, g_join_code);
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    // No console: this game's console closes with it (the player logs to fireteam_online.log).
    if (!CreateProcessW(exe, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        status("Could not start the online player (error %lu)", GetLastError());
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (g_dirty) save_ini();
    sdl_quit_game("joining an online game");
}

static void code_box(const char *code, float width = 22) {
    ImGui::PushFont(nullptr);
    char buf[64];
    snprintf(buf, sizeof buf, "%s", code);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * width);
    ImGui::InputText("##code", buf, sizeof buf, ImGuiInputTextFlags_ReadOnly);
    ImGui::PopFont();
    ImGui::SameLine();
    if (ImGui::Button("Copy")) {
        ImGui::SetClipboardText(code);
        status("Code copied");
    }
}

// ---- game setup, in the online player when the game can't start yet ----

// A folder picker (the Windows one); `path` is where it opens and gets the choice.
static bool pick_folder(const wchar_t *title, wchar_t *path, size_t n) {
    HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool ok = false;
    IFileOpenDialog *d = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) {
        DWORD o = 0;
        d->GetOptions(&o);
        d->SetOptions(o | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        d->SetTitle(title);
        IShellItem *start = nullptr;
        if (path[0] && SUCCEEDED(SHCreateItemFromParsingName(path, nullptr, IID_PPV_ARGS(&start)))) {
            d->SetFolder(start);
            start->Release();
        }
        IShellItem *res = nullptr;
        sdl_dialog_begin();  // borderless and fullscreen: a normal window while the dialog is open
        HRESULT shown = d->Show(g_hwnd);
        sdl_dialog_end();
        if (SUCCEEDED(shown) && SUCCEEDED(d->GetResult(&res))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(res->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                wcsncpy(path, p, n - 1);
                path[n - 1] = 0;
                CoTaskMemFree(p);
                ok = true;
            }
            res->Release();
        }
        d->Release();
    }
    if (SUCCEEDED(co)) CoUninitialize();
    return ok;
}

// One folder to choose: what was typed or picked, and whether it is usable
// (checked again only when the text changes).
struct setup_path {
    char text[1100];
    char checked[1100];
    bool ok;
    wchar_t found[1100];  // the usable folder (fixed up: e.g. ElfLdr2\x64\libs inside TeknoParrot's)
};
static setup_path g_set_root, g_set_libs;
static bool g_setup_init;
static char g_setup_msg[300];

static void setup_check(setup_path &sp, bool (*find)(wchar_t *, size_t)) {
    if (!strcmp(sp.text, sp.checked)) return;
    snprintf(sp.checked, sizeof sp.checked, "%s", sp.text);
    wchar_t *w = utf8_to_wide(sp.text);
    wcsncpy(sp.found, w, ARRAYSIZE(sp.found) - 1);
    sp.found[ARRAYSIZE(sp.found) - 1] = 0;
    free(w);
    sp.ok = find(sp.found, ARRAYSIZE(sp.found));
}

static void setup_row(const char *id, setup_path &sp, bool (*find)(wchar_t *, size_t), const wchar_t *title,
                      const char *found_msg, const char *missing_msg) {
    ImGui::PushID(id);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 24);
    ImGui::InputText("##path", sp.text, sizeof sp.text);
    ImGui::SameLine();
    static bool test_browsed;  // testing: FIRETEAM_TEST_BROWSE presses the first Browse button once
    bool test = !test_browsed && GetEnvironmentVariableA("FIRETEAM_TEST_BROWSE", nullptr, 0);
    if (ImGui::Button("Browse...") || test) {
        test_browsed = true;
        wchar_t *w = utf8_to_wide(sp.text);
        wchar_t pick[1100];
        wcsncpy(pick, w, ARRAYSIZE(pick) - 1);
        pick[ARRAYSIZE(pick) - 1] = 0;
        free(w);
        if (pick_folder(title, pick, ARRAYSIZE(pick))) {
            find(pick, ARRAYSIZE(pick));  // when usable, show the fixed-up folder
            char *u = wide_to_utf8(pick);
            snprintf(sp.text, sizeof sp.text, "%s", u);
            free(u);
        }
    }
    setup_check(sp, find);
    if (!sp.text[0]) ImGui::TextDisabled("Not chosen yet.");
    else if (sp.ok) ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.45f, 1), "%s", found_msg);
    else ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.4f, 1), "%s", missing_msg);
    ImGui::PopID();
}

static void setup_start_game(void) {
    if (g_dirty) save_ini();
    if (!config_save_paths(g_set_root.found, g_set_libs.found)) {
        snprintf(g_setup_msg, sizeof g_setup_msg, "Could not write fireteam.ini next to fireteam.exe.");
        return;
    }
    wchar_t exe[1100], cmd[1200];
    GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
    swprintf(cmd, ARRAYSIZE(cmd), L"\"%ls\"", exe);
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, cmd, nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, nullptr, &si, &pi)) {
        snprintf(g_setup_msg, sizeof g_setup_msg, "Saved, but the game could not be started (error %lu). Start fireteam.exe again.",
                 GetLastError());
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (stream_client_mode()) stream_client_leave();
    sdl_quit_game("starting the game with new paths");
}

static void tab_paths(void) {
    const wchar_t *problem = config_problem();
    bool game = !stream_client_mode();  // the game is running (so the paths work)
    if (!g_setup_init) {
        g_setup_init = true;
        char *r = wide_to_utf8(g_cfg.root), *l = wide_to_utf8(g_cfg.tplibs);
        snprintf(g_set_root.text, sizeof g_set_root.text, "%s", r);
        snprintf(g_set_libs.text, sizeof g_set_libs.text, "%s", l);
        free(r);
        free(l);
    }
    ImGui::SeparatorText("Game and TeknoParrot folders");
    if (game)
        ImGui::TextWrapped("Where Raven Claw finds your copy of the game and TeknoParrot's library files. Changing them "
                           "restarts the game.");
    else
        ImGui::TextWrapped("To play the game yourself (and host online games), choose your copy of the game and "
                           "TeknoParrot's library files. Joining a friend's game doesn't need them. See README.md, "
                           "\"Installation\".");
    if (problem[0]) {
        char *p = wide_to_utf8(problem);
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("%s", p);
        ImGui::PopStyleColor();
        free(p);
    }
    ImGui::Spacing();
    ImGui::TextUnformatted("Game folder (the one that contains pm\\g7\\halo\\game):");
    setup_row("root", g_set_root, config_find_root, L"Choose the game folder", "Found the game.",
              "The game isn't in this folder: choose the one that contains the pm folder.");
    ImGui::TextUnformatted("TeknoParrot's library folder (your TeknoParrot folder, or ElfLdr2\\x64\\libs in it):");
    setup_row("libs", g_set_libs, config_find_libs, L"Choose your TeknoParrot folder", "Found TeknoParrot's libraries.",
              "No 64-bit libstdc++.so.6 and libgcc_s.so.1 here, or in ElfLdr2\\x64\\libs inside it.");
    ImGui::Spacing();
    // In the game, only a change is worth a restart.
    bool changed = !game || _wcsicmp(g_set_root.found, g_cfg.root) || _wcsicmp(g_set_libs.found, g_cfg.tplibs);
    bool ready = g_set_root.ok && g_set_libs.ok && changed;
    if (!ready) ImGui::BeginDisabled();
    static bool test_saved;  // testing: FIRETEAM_SETUP_SAVE presses the button once it can be pressed
    bool test = ready && !test_saved && GetEnvironmentVariableA("FIRETEAM_SETUP_SAVE", nullptr, 0);
    if (ImGui::Button(game ? "Save and restart the game" : "Save and start the game") || test) {
        test_saved = true;
        setup_start_game();
    }
    if (!ready) ImGui::EndDisabled();
    if (g_setup_msg[0]) ImGui::TextWrapped("%s", g_setup_msg);
    // where: "fireteam.ini next to fireteam.exe" when it is, else the file's full path
    wchar_t exe[1100], next_to[1200];
    GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
    if (wchar_t *slash = wcsrchr(exe, L'\\')) *slash = 0;
    swprintf(next_to, ARRAYSIZE(next_to), L"%ls\\fireteam.ini", exe);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    if (!_wcsicmp(next_to, g_cfg.ini_path)) {
        ImGui::TextWrapped("Saved in fireteam.ini next to fireteam.exe.");
    } else {
        char *ini = wide_to_utf8(g_cfg.ini_path);
        ImGui::TextWrapped("Saved in %s", ini);
        free(ini);
    }
    ImGui::PopStyleColor();
}

static void tab_online_client(void) {
    char detail[300];
    client_state st = stream_client_state(detail, sizeof detail);
    ImGui::SeparatorText("Join a game");
    ImGui::TextWrapped("Enter the code from the player hosting the game. You play as player 2.");
    bool busy = st == CLIENT_CONNECTING || st == CLIENT_CONNECTED;
    if (busy) ImGui::BeginDisabled();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 22);
    bool enter = ImGui::InputTextWithHint("##join", "XXXX-XXXX-XXXX-...", g_join_code, sizeof g_join_code,
                                          ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsUppercase);
    ImGui::SameLine();
    if ((ImGui::Button("Join") || enter) && g_join_code[0]) {
        stream_client_join(g_join_code);
    }
    if (busy) ImGui::EndDisabled();
    if (busy) {
        ImGui::SameLine();
        if (ImGui::Button("Leave")) stream_client_leave();
    }
    if (detail[0]) ImGui::TextWrapped("%s", detail);
    char reply[32];
    if (stream_client_reply(reply, sizeof reply)) {
        ImGui::TextUnformatted("Reply code for the host:");
        code_box(reply, 12);
    }
    if (st == CLIENT_CONNECTED) ImGui::TextDisabled("F1 or Esc closes this menu. Aim with the mouse or a controller.");
    if (st != CLIENT_CONNECTED && config_problem()[0]) {
        ImGui::SeparatorText("Play the game on this PC");
        ImGui::TextWrapped("To play the game yourself, choose your game and TeknoParrot folders in the Paths tab.");
        if (ImGui::Button("Open the Paths tab")) g_next_tab = 5;
    }
}

static void tab_online(void) {
    if (stream_client_mode()) { tab_online_client(); return; }
    char code[64], detail[400];
    host_state st = stream_host_state(code, sizeof code, detail, sizeof detail);
    ImGui::SeparatorText("Host");
    switch (st) {
    case HOST_OFF:
    case HOST_FAILED:
        ImGui::TextWrapped("Play online with a friend: you host the game and get a code to send them. "
                           "They join with it and play as player 2; they don't need the game files.");
        if (st == HOST_FAILED) ImGui::TextWrapped("%s", detail);
        if (ImGui::Button("Host an online game")) stream_host_start();
        break;
    case HOST_STARTING:
        ImGui::TextWrapped("%s", detail);
        break;
    case HOST_WAITING:
    case HOST_CONNECTED:
        ImGui::TextUnformatted("Join code:");
        code_box(code);
        ImGui::TextWrapped("%s", detail);
        if (st == HOST_WAITING) {
            ImGui::TextUnformatted("Friend's reply code (if they can't connect):");
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
            bool enter = ImGui::InputTextWithHint("##reply", "XXXX-XXXX-XXXX-XXXX", g_reply_code, sizeof g_reply_code,
                                                  ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsUppercase);
            ImGui::SameLine();
            if ((ImGui::Button("Connect") || enter) && g_reply_code[0]) {
                // on success the status line above says what is happening
                if (stream_host_reply(g_reply_code, g_reply_msg, sizeof g_reply_msg)) g_reply_code[0] = g_reply_msg[0] = 0;
            }
            if (g_reply_msg[0]) ImGui::TextWrapped("%s", g_reply_msg);
        } else {
            g_reply_msg[0] = 0;
        }
        if (ImGui::Button("Stop hosting")) stream_host_stop();
        break;
    }
    ImGui::SeparatorText("Join");
    ImGui::TextWrapped("To join a friend's game instead, enter their code. This closes your game and opens the online player.");
    if (st == HOST_WAITING || st == HOST_CONNECTED || st == HOST_STARTING) ImGui::BeginDisabled();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 22);
    bool enter = ImGui::InputTextWithHint("##join", "XXXX-XXXX-XXXX-...", g_join_code, sizeof g_join_code,
                                          ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsUppercase);
    ImGui::SameLine();
    if ((ImGui::Button("Join") || enter) && g_join_code[0]) join_from_game();
    if (st == HOST_WAITING || st == HOST_CONNECTED || st == HOST_STARTING) ImGui::EndDisabled();
}

extern "C" void overlay_hide(void) { set_visible(false); }

extern "C" void overlay_show_online(void) {
    if (!GetEnvironmentVariableA("FIRETEAM_OVERLAY_TAB", nullptr, 0)) g_force_tab = 4;  // (debugging: that tab wins)
    set_visible(true);
}

// ---------------------------------------------------------------- frame

// "Quit game", right-aligned on the status line, asks before quitting;
// unsaved fireteam.ini settings are written first.
static void draw_quit(void) {
    const char *label = stream_client_mode() ? "Quit" : "Quit game";
    const char *reset = "Reset to title";
    ImGuiStyle &st = ImGui::GetStyle();
    float w = ImGui::CalcTextSize(label).x + st.FramePadding.x * 2;
    bool game = !stream_client_mode();  // (the online player has no game to reset)
    if (game) w += ImGui::CalcTextSize(reset).x + st.FramePadding.x * 2 + st.ItemSpacing.x;
    ImGui::SameLine(ImGui::GetContentRegionMax().x - w);
    if (game) {
        if (ImGui::Button(reset)) ImGui::OpenPopup("Reset to title?");
        ImGui::SameLine();
    }
    if (ImGui::Button(label)) ImGui::OpenPopup("Quit?");
    ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    // Reset to title: through the game's own operator menu (sdl_reset_to_title), hidden behind a
    // still picture, so the game keeps running and an online session stays connected
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Reset to title?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("End the current game and go back to the title screen?");
        ImGui::TextDisabled("It takes about 6 seconds.");
        if (stream_host_state(nullptr, 0, nullptr, 0) == HOST_CONNECTED)
            ImGui::TextDisabled("Player 2 stays connected.");
        ImGui::Spacing();
        if (ImGui::Button("Reset", ImVec2(ImGui::GetFontSize() * 6, 0))) {
            ImGui::CloseCurrentPopup();
            set_visible(false);  // the game has to run for it
            sdl_reset_to_title();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(ImGui::GetFontSize() * 6, 0))) ImGui::CloseCurrentPopup();
        ImGui::SetItemDefaultFocus();
        ImGui::EndPopup();
    }
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Quit?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Quit Halo: Fireteam Raven?");
        ImGui::Spacing();
        if (ImGui::Button("Quit", ImVec2(ImGui::GetFontSize() * 6, 0))) {
            if (g_dirty) save_ini();
            if (stream_client_mode()) stream_client_leave();  // tell the host
            sdl_quit_game("Quit in the settings overlay");
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(ImGui::GetFontSize() * 6, 0))) ImGui::CloseCurrentPopup();
        ImGui::SetItemDefaultFocus();
        ImGui::EndPopup();
    }
}

static void draw_settings(void) {
    ImGuiIO &io = ImGui::GetIO();
    ImVec2 size(io.DisplaySize.x * 0.55f, io.DisplaySize.y * 0.75f);
    ImGui::SetNextWindowSize(size, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_FirstUseEver,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.94f);
    bool open = true;
    if (ImGui::Begin(stream_client_mode() ? "Raven Claw  (F1)###settings" : "Fireteam settings  (F1)###settings", &open,
                     ImGuiWindowFlags_NoCollapse)) {
        if (g_next_tab >= 0) { g_force_tab = g_next_tab; g_next_tab = -1; }
        if (ImGui::BeginTabBar("tabs")) {
            ImGui::PushItemWidth(ImGui::GetFontSize() * 16);
            if (ImGui::BeginTabItem("Display", nullptr, g_force_tab == 0 ? ImGuiTabItemFlags_SetSelected : 0)) { tab_display(); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Controls", nullptr, g_force_tab == 1 ? ImGuiTabItemFlags_SetSelected : 0)) { tab_controls(); ImGui::EndTabItem(); }
            else if (g_capture_ctl >= 0) g_capture_ctl = -1;
            if (!stream_client_mode()) {
                if (ImGui::BeginTabItem("Operator", nullptr, g_force_tab == 2 ? ImGuiTabItemFlags_SetSelected : 0)) { tab_operator(); ImGui::EndTabItem(); }
                if (ImGui::BeginTabItem("System", nullptr, g_force_tab == 3 ? ImGuiTabItemFlags_SetSelected : 0)) { tab_system(); ImGui::EndTabItem(); }
            }
            if (ImGui::BeginTabItem("Online", nullptr, g_force_tab == 4 ? ImGuiTabItemFlags_SetSelected : 0)) { tab_online(); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Paths", nullptr, g_force_tab == 5 ? ImGuiTabItemFlags_SetSelected : 0)) { tab_paths(); ImGui::EndTabItem(); }
            ImGui::PopItemWidth();
            ImGui::EndTabBar();
            g_force_tab = -1;
        }
        ImGui::Separator();
        if (GetTickCount() < g_status_until) ImGui::TextUnformatted(g_status);
        else ImGui::TextDisabled(g_dirty ? "Unsaved changes are written to fireteam.ini when this closes." : "F1 or Esc closes.");
        draw_quit();
    }
    ImGui::End();
    if (!open) set_visible(false);
}

static void draw_hint(void) {
    ImGuiIO &io = ImGui::GetIO();
    float pad = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(ImVec2(pad, io.DisplaySize.y - pad), ImGuiCond_Always, ImVec2(0, 1));
    ImGui::SetNextWindowBgAlpha(0.6f);
    ImGui::Begin("hint", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
    ImGui::TextUnformatted("Press F1 for settings");
    ImGui::End();
}

// While Reset to title runs, the picture is a still (vfb_freeze): say why.
static void draw_resetting(void) {
    ImGuiIO &io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.85f);
    ImGui::Begin("resetting", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
    ImGui::TextUnformatted("Returning to the title screen...");
    ImGui::End();
}

// A checkpoint's result, for a few seconds at the top of the picture.
static void draw_checkpoint(const char *msg) {
    ImGuiIO &io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, ImGui::GetFontSize() * 2), ImGuiCond_Always, ImVec2(0.5f, 0));
    ImGui::SetNextWindowBgAlpha(0.8f);
    ImGui::Begin("checkpoint", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
    ImGui::TextUnformatted(msg);
    ImGui::End();
}

extern "C" void overlay_frame(void) {
    if (!g_ready) return;
    // A Wii Remote's Home button opens and closes this menu (not while calibrating).
    wiimote_info wm[WIIMOTE_MAX] = {};
    for (int i = 0; i < WIIMOTE_MAX && g_cfg.wiimote; i++) {
        wiimote_get(i, &wm[i]);
        if ((wm[i].buttons & WM_HOME) && !(g_wm_prev[i] & WM_HOME) && g_wcal < 0) set_visible(!g_visible);
    }
    bool hint = (int)(g_hint_until - GetTickCount()) > 0;
    bool resetting = !g_visible && vfb_frozen();
    unsigned msg_age = 0;
    const char *msg = snapshot_message(&msg_age);
    bool checkpoint = !g_visible && msg && msg_age < 2500;
    if (!g_visible && !hint && !resetting && !checkpoint) {
        for (int i = 0; i < WIIMOTE_MAX; i++) g_wm_prev[i] = wm[i].buttons;
        return;
    }

    ImGuiIO &io = ImGui::GetIO();
    io.MouseDrawCursor = g_visible && g_cfg.hidecursor;
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    if (g_visible) draw_settings();
    else if (resetting) draw_resetting();
    else if (hint) draw_hint();
    if (checkpoint) draw_checkpoint(msg);
    if (g_visible) wiimote_calibration_frame();
    for (int i = 0; i < WIIMOTE_MAX; i++) g_wm_prev[i] = wm[i].buttons;
    ImGui::Render();

    // Draw into the window's back buffer whatever the game left bound.
    GLint draw_fb = 0, draw_buf = 0;
    glGetIntegerv(0x8CA6 /* GL_DRAW_FRAMEBUFFER_BINDING */, &draw_fb);
    glGetIntegerv(GL_DRAW_BUFFER, &draw_buf);
    GLboolean srgb = glIsEnabled(0x8DB9 /* GL_FRAMEBUFFER_SRGB */);
    if (p_glBindFramebuffer) p_glBindFramebuffer(0x8CA9 /* GL_DRAW_FRAMEBUFFER */, 0);
    glDrawBuffer(GL_BACK);
    if (srgb) glDisable(0x8DB9);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    if (srgb) glEnable(0x8DB9);
    if (p_glBindFramebuffer) p_glBindFramebuffer(0x8CA9, (GLuint)draw_fb);
    glDrawBuffer((GLenum)draw_buf);
}

// ---------------------------------------------------------------- pausing

// The paused game's last frame stays in the off-screen buffer (vfb.c).
extern "C" bool overlay_visible(void) { return g_ready && g_visible; }
extern "C" bool overlay_wants_pause(void) { return g_ready && g_visible && g_cfg.pausemenu && vfb_active(); }
