/* Fireteam: runs the Linux build of Halo: Fireteam Raven natively on Windows.
 *
 * The game's x86-64 code runs unmodified (apart from small patches) inside
 * this process; every Linux library call it makes lands in a System V ABI
 * shim that implements it with Win32.
 *
 * Startup:
 *   1. map `game` at its link address (0x400000) before anything else can
 *      take that range
 *   2. load the real Linux C++ runtime (libstdc++, libgcc_s) from
 *      TeknoParrot's ElfLdr2\x64\libs, and halo.so from the game folder
 *   3. relocate everything against the shim registry, rebuild the game's
 *      import table, patch stack-guard reads, redirect HASP calls
 *   4. run constructors, then main(argc, argv, envp) on this thread
 */
#include "lx.h"
#include "registry.h"
#include "loader.h"
#include "game.h"
#include "sdl.h"
#include "input.h"
#include "det.h"
#include "stream.h"
#include "wiimote.h"
#include "shim/lxthread.h"
#include <shellapi.h>
#include <mmsystem.h>
#include <intrin.h>

config_t g_cfg;
static bool g_join;           /* --join: run as the online player (stream_client.cpp) */
static char g_join_code[64];
void elf_register_shims(void);

/* ---------------- configuration ---------------- */
static bool file_exists(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

static bool root_ok(const wchar_t *root) {
    wchar_t p[1200];
    swprintf(p, ARRAY_LEN(p), L"%ls\\pm\\g7\\halo\\game", root);
    return file_exists(p);
}

/* A 64-bit Linux library (ELFCLASS64), so a 32-bit libs folder isn't taken. */
static bool elf64(const wchar_t *path) {
    FILE *f = _wfopen(path, L"rb");
    if (!f) return false;
    unsigned char h[5] = {0};
    size_t n = fread(h, 1, 5, f);
    fclose(f);
    return n == 5 && h[0] == 0x7F && h[1] == 'E' && h[2] == 'L' && h[3] == 'F' && h[4] == 2;
}

/* TeknoParrot's ElfLdr2\x64\libs: libgcc_s.so.1 and libstdc++.so.6 (or a
 * versioned libstdc++.so.6.x, as TeknoParrot ships it). */
static bool libs_ok(const wchar_t *dir) {
    wchar_t p[1200];
    swprintf(p, ARRAY_LEN(p), L"%ls\\libgcc_s.so.1", dir);
    if (!elf64(p)) return false;
    swprintf(p, ARRAY_LEN(p), L"%ls\\libstdc++.so.6", dir);
    if (file_exists(p)) return true;
    swprintf(p, ARRAY_LEN(p), L"%ls\\libstdc++.so.6.*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(p, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    FindClose(h);
    return true;
}

static void trim(wchar_t *s);

static void clean_path(wchar_t *path) {
    trim(path);
    size_t n = wcslen(path);
    while (n > 3 && (path[n - 1] == L'\\' || path[n - 1] == L'/')) path[--n] = 0;
}

bool config_find_root(wchar_t *path, size_t n) {
    clean_path(path);
    if (!path[0]) return false;
    wchar_t cand[1100];
    wcsncpy(cand, path, ARRAY_LEN(cand) - 1);
    cand[ARRAY_LEN(cand) - 1] = 0;
    for (;;) {  /* the folder itself, or one it is inside (pm, g7, halo) */
        if (root_ok(cand)) {
            wcsncpy(path, cand, n - 1);
            path[n - 1] = 0;
            return true;
        }
        wchar_t *s = wcsrchr(cand, L'\\');
        if (!s) return false;
        *s = 0;
    }
}

bool config_find_libs(wchar_t *path, size_t n) {
    clean_path(path);
    if (!path[0]) return false;
    if (libs_ok(path)) return true;
    /* a TeknoParrot folder, or its ElfLdr2 folder */
    static const wchar_t *const sub[] = {L"ElfLdr2\\x64\\libs", L"x64\\libs"};
    for (size_t i = 0; i < ARRAY_LEN(sub); i++) {
        wchar_t cand[1200];
        swprintf(cand, ARRAY_LEN(cand), L"%ls\\%ls", path, sub[i]);
        if (libs_ok(cand)) {
            wcsncpy(path, cand, n - 1);
            path[n - 1] = 0;
            return true;
        }
    }
    return false;
}

static wchar_t g_problem[1200];  /* why the game can't start (empty when it can) */
const wchar_t *config_problem(void) { return g_problem; }

static void trim(wchar_t *s) {
    size_t n = wcslen(s);
    while (n && (s[n - 1] == L'\r' || s[n - 1] == L'\n' || s[n - 1] == L' ' || s[n - 1] == L'"')) s[--n] = 0;
    size_t k = 0;
    while (s[k] == L' ' || s[k] == L'"') k++;
    if (k) memmove(s, s + k, (wcslen(s + k) + 1) * sizeof *s);
}

/* fireteam.ini next to the exe:  root=...  tplibs=...  loglevel=...  args=...
 * (FIRETEAM_INI=<path> reads and saves another file, for testing). */
static void load_ini(const wchar_t *exe_dir) {
    wchar_t path[1100];
    if (!GetEnvironmentVariableW(L"FIRETEAM_INI", path, ARRAY_LEN(path)) || !path[0])
        swprintf(path, ARRAY_LEN(path), L"%ls\\fireteam.ini", exe_dir);
    wcsncpy(g_cfg.ini_path, path, ARRAY_LEN(g_cfg.ini_path) - 1);
    FILE *f = _wfopen(path, L"r, ccs=UTF-8");
    if (!f) return;
    wchar_t line[1200];
    while (fgetws(line, ARRAY_LEN(line), f)) {
        trim(line);
        if (!line[0] || line[0] == L'#' || line[0] == L';' || line[0] == L'[') continue;
        wchar_t *eq = wcschr(line, L'=');
        if (!eq) continue;
        *eq = 0;
        wchar_t *k = line, *v = eq + 1;
        trim(k);
        trim(v);
        if (!_wcsicmp(k, L"root")) wcsncpy(g_cfg.root, v, ARRAY_LEN(g_cfg.root) - 1);
        else if (!_wcsicmp(k, L"tplibs")) wcsncpy(g_cfg.tplibs, v, ARRAY_LEN(g_cfg.tplibs) - 1);
        else if (!_wcsicmp(k, L"loglevel")) g_log_level = _wtoi(v);
        else if (!_wcsicmp(k, L"width")) g_cfg.width = _wtoi(v);
        else if (!_wcsicmp(k, L"height")) g_cfg.height = _wtoi(v);
        else if (!_wcsicmp(k, L"windowed")) g_cfg.windowed = _wtoi(v) != 0;
        else if (!_wcsicmp(k, L"borderless")) g_cfg.borderless = _wtoi(v) != 0;
        else if (!_wcsicmp(k, L"vsync")) g_cfg.vsync = _wtoi(v);
        else if (!_wcsicmp(k, L"fpscap")) g_cfg.fpscap = _wtoi(v);
        else if (!_wcsicmp(k, L"guncal")) g_cfg.guncal = _wtoi(v) != 0;
        else if (!_wcsicmp(k, L"skipfiletest")) g_cfg.skipfiletest = _wtoi(v) != 0;
        else if (!_wcsicmp(k, L"pausemenu")) g_cfg.pausemenu = _wtoi(v) != 0;
        else if (!_wcsicmp(k, L"wiimote")) g_cfg.wiimote = _wtoi(v) != 0;
        else if (!_wcsicmp(k, L"wiimote1_cal") || !_wcsicmp(k, L"wiimote2_cal")) {
            int r = k[7] - L'1';
            float *c = g_cfg.wiimote_cal[r];
            g_cfg.wiimote_cal_have[r] = swscanf(v, L"%f,%f,%f,%f", &c[0], &c[1], &c[2], &c[3]) == 4;
        }
        else if (!_wcsnicmp(k, L"bind_", 5) && g_cfg.nbinds < 32) {
            char *ku = wide_to_utf8(k + 5), *vu = wide_to_utf8(v);
            snprintf(g_cfg.bind_key[g_cfg.nbinds], sizeof g_cfg.bind_key[0], "%s", ku);
            snprintf(g_cfg.bind_val[g_cfg.nbinds], sizeof g_cfg.bind_val[0], "%s", vu);
            g_cfg.nbinds++;
            free(ku);
            free(vu);
        }
        else if (!_wcsicmp(k, L"hidecursor")) g_cfg.hidecursor = _wtoi(v) != 0;
        else if (!_wcsicmp(k, L"lockmouse")) g_cfg.lockmouse = _wtoi(v) != 0;
        else if (!_wcsicmp(k, L"args")) {
            char *a = wide_to_utf8(v);
            snprintf(g_cfg.args, sizeof g_cfg.args, "%s", a);
            free(a);
        }
    }
    fclose(f);
}

/* ---- saving (the overlay's Save button) ---- */
static const char *skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

static bool key_is(const char *line, const char *key) {
    line = skip_ws(line);
    size_t n = strlen(key);
    if (_strnicmp(line, key, n)) return false;
    return *skip_ws(line + n) == '=';
}

bool config_save(const char *bind_lines) {
    if (!g_cfg.ini_path[0]) return false;
    struct { const char *key; int val; } kv[] = {
        {"windowed", g_cfg.windowed}, {"borderless", g_cfg.borderless}, {"vsync", g_cfg.vsync}, {"fpscap", g_cfg.fpscap},
        {"width", g_cfg.width}, {"height", g_cfg.height}, {"hidecursor", g_cfg.hidecursor},
        {"lockmouse", g_cfg.lockmouse},
        {"guncal", g_cfg.guncal}, {"skipfiletest", g_cfg.skipfiletest},
        {"pausemenu", g_cfg.pausemenu}, {"wiimote", g_cfg.wiimote},
    };
    bool done[ARRAY_LEN(kv)] = {0};

    /* Keep every line of the existing file except the keys rewritten here
     * (and, when bindings are given, the old bind_ lines). */
    size_t cap = 1 << 16, len = 0;
    char *out = malloc(cap);
#define EMIT(...)                                                             \
    do {                                                                      \
        int n_ = snprintf(out + len, cap - len, __VA_ARGS__);                 \
        if (n_ > 0) len = len + (size_t)n_ < cap ? len + (size_t)n_ : cap - 1; \
    } while (0)
    FILE *f = _wfopen(g_cfg.ini_path, L"rb");
    if (f) {
        char line[2048];
        bool first = true;
        while (fgets(line, sizeof line, f)) {
            char *p = line;
            if (first && (uint8_t)p[0] == 0xEF && (uint8_t)p[1] == 0xBB && (uint8_t)p[2] == 0xBF) p += 3;
            first = false;
            size_t n = strlen(p);
            while (n && (p[n - 1] == '\n' || p[n - 1] == '\r')) p[--n] = 0;
            if (bind_lines && !_strnicmp(skip_ws(p), "bind_", 5)) continue;
            if (key_is(p, "escquit")) continue;  /* removed setting: Esc no longer quits */
            if (key_is(p, "wiimote1_cal") || key_is(p, "wiimote2_cal")) continue;  /* written below */
            bool replaced = false;
            for (size_t i = 0; i < ARRAY_LEN(kv); i++)
                if (key_is(p, kv[i].key)) {
                    if (!done[i]) EMIT("%s=%d\r\n", kv[i].key, kv[i].val);
                    done[i] = replaced = true;
                }
            if (!replaced) EMIT("%s\r\n", p);
        }
        fclose(f);
    }
    for (size_t i = 0; i < ARRAY_LEN(kv); i++)
        if (!done[i]) EMIT("%s=%d\r\n", kv[i].key, kv[i].val);
    for (int r = 0; r < 2; r++)
        if (g_cfg.wiimote_cal_have[r]) {
            const float *c = g_cfg.wiimote_cal[r];
            EMIT("wiimote%d_cal=%.4f,%.4f,%.4f,%.4f\r\n", r + 1, c[0], c[1], c[2], c[3]);
        }
    if (bind_lines) EMIT("%s", bind_lines);
#undef EMIT
    wchar_t tmp[1200];
    swprintf(tmp, ARRAY_LEN(tmp), L"%ls.tmp", g_cfg.ini_path);
    f = _wfopen(tmp, L"wb");
    bool ok = f && fwrite(out, 1, len, f) == len;
    if (f) ok = fclose(f) == 0 && ok;
    free(out);
    if (ok) ok = MoveFileExW(tmp, g_cfg.ini_path, MOVEFILE_REPLACE_EXISTING) != 0;
    LOGI("settings saved to %ls%s", g_cfg.ini_path, ok ? "" : " (FAILED)");
    return ok;
}

bool config_save_paths(const wchar_t *root, const wchar_t *tplibs) {
    if (!g_cfg.ini_path[0]) return false;
    char *r = wide_to_utf8(root), *t = wide_to_utf8(tplibs);
    size_t cap = 1 << 16, len = 0;
    char *out = malloc(cap);
#define EMIT(...)                                                             \
    do {                                                                      \
        int n_ = snprintf(out + len, cap - len, __VA_ARGS__);                 \
        if (n_ > 0) len = len + (size_t)n_ < cap ? len + (size_t)n_ : cap - 1; \
    } while (0)
    /* Replace the first root= and tplibs= lines (dropping repeats), keep the rest. */
    bool have_root = false, have_libs = false;
    FILE *f = _wfopen(g_cfg.ini_path, L"rb");
    char *rest = malloc(cap);
    size_t rlen = 0;
    if (f) {
        char line[2048];
        bool first = true;
        while (fgets(line, sizeof line, f)) {
            char *p = line;
            if (first && (uint8_t)p[0] == 0xEF && (uint8_t)p[1] == 0xBB && (uint8_t)p[2] == 0xBF) p += 3;
            first = false;
            size_t n = strlen(p);
            while (n && (p[n - 1] == '\n' || p[n - 1] == '\r')) p[--n] = 0;
            char buf[2200];
            if (key_is(p, "root")) {
                if (have_root) continue;
                have_root = true;
                snprintf(buf, sizeof buf, "root=%s", r);
                p = buf;
            } else if (key_is(p, "tplibs")) {
                if (have_libs) continue;
                have_libs = true;
                snprintf(buf, sizeof buf, "tplibs=%s", t);
                p = buf;
            }
            int k = snprintf(rest + rlen, cap - rlen, "%s\r\n", p);
            if (k > 0) rlen = rlen + (size_t)k < cap ? rlen + (size_t)k : cap - 1;
        }
        fclose(f);
    }
    if (!have_root) EMIT("root=%s\r\n", r);
    if (!have_libs) EMIT("tplibs=%s\r\n", t);
    if (len + rlen < cap) { memcpy(out + len, rest, rlen); len += rlen; }
#undef EMIT
    free(rest);
    free(r);
    free(t);
    wchar_t tmp[1200];
    swprintf(tmp, ARRAY_LEN(tmp), L"%ls.tmp", g_cfg.ini_path);
    f = _wfopen(tmp, L"wb");
    bool ok = f && fwrite(out, 1, len, f) == len;
    if (f) ok = fclose(f) == 0 && ok;
    free(out);
    if (ok) ok = MoveFileExW(tmp, g_cfg.ini_path, MOVEFILE_REPLACE_EXISTING) != 0;
    LOGI("game setup saved to %ls%s", g_cfg.ini_path, ok ? "" : " (FAILED)");
    return ok;
}

static void usage(void) {
    fprintf(stderr,
            "usage: fireteam.exe [--root <game folder>] [--tplibs <ElfLdr2\\x64\\libs>] [--log <0-4>]\n"
            "  --root    the game folder: the one containing pm\\g7\\halo (Halo: Fireteam Raven v3.11)\n"
            "  --tplibs  TeknoParrot's ElfLdr2\\x64\\libs (Linux libstdc++/libgcc_s, FMOD DLLs)\n"
            "  --log     0 errors .. 4 trace (default 2)\n"
            "  --join [code]        open the online player (to join a friend's game)\n"
            "  --wiimote-selftest   check the Wii Remote aiming maths (no remote needed)\n"
            "Settings can also go in fireteam.ini next to the exe (root=, tplibs=, loglevel=).\n");
}

/* Just enough of the command line to tell the online player from the game. */
static void parse_config_args_only(void) {
    int argc;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; i++)
        if (!wcscmp(argv[i], L"--join")) g_join = true;
    LocalFree(argv);
}

static void parse_config(void) {
    wchar_t exe[1024];
    GetModuleFileNameW(NULL, exe, ARRAY_LEN(exe));
    wchar_t *slash = wcsrchr(exe, L'\\');
    if (slash) *slash = 0;
    g_cfg.width = 1920;
    g_cfg.height = 1080;
    g_cfg.windowed = true;
    g_cfg.vsync = 1;
    g_cfg.fpscap = 60;
    g_cfg.guncal = true;
    g_cfg.skipfiletest = true;
    g_cfg.pausemenu = true;
    g_cfg.hidecursor = true;
    g_cfg.lockmouse = true;
    g_cfg.wiimote = true;
    load_ini(exe);
    det_init();

    int argc;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; i++) {
        if (!wcscmp(argv[i], L"--root") && i + 1 < argc) wcsncpy(g_cfg.root, argv[++i], ARRAY_LEN(g_cfg.root) - 1);
        else if (!wcscmp(argv[i], L"--tplibs") && i + 1 < argc) wcsncpy(g_cfg.tplibs, argv[++i], ARRAY_LEN(g_cfg.tplibs) - 1);
        else if (!wcscmp(argv[i], L"--log") && i + 1 < argc) g_log_level = _wtoi(argv[++i]);
        else if (!wcscmp(argv[i], L"--join")) {
            /* Online play as the guest: --join [code] */
            g_join = true;
            if (i + 1 < argc && wcsncmp(argv[i + 1], L"--", 2)) {
                char *c = wide_to_utf8(argv[++i]);
                snprintf(g_join_code, sizeof g_join_code, "%s", c);
                free(c);
            }
        }
        else if (!wcscmp(argv[i], L"--help") || !wcscmp(argv[i], L"-h")) { usage(); exit(0); }
        else { usage(); fatal("unknown argument: %ls", argv[i]); }
    }
    LocalFree(argv);

    /* Without --root, accept being run from inside the dump folder. */
    if (!g_cfg.root[0]) {
        wchar_t cwd[1024];
        GetCurrentDirectoryW(ARRAY_LEN(cwd), cwd);
        for (wchar_t *cand = cwd; cand;) {
            if (root_ok(cand)) { wcsncpy(g_cfg.root, cand, ARRAY_LEN(g_cfg.root) - 1); break; }
            wchar_t *s = wcsrchr(cand, L'\\');
            if (!s) break;
            *s = 0;
        }
    }
    /* What's missing for the game to start. Then fireteam.exe opens the online
     * player instead, whose menu offers joining a game and setting these up. */
    g_problem[0] = 0;
    size_t pl = 0;
    clean_path(g_cfg.root);
    if (!g_cfg.root[0])
        pl += swprintf(g_problem + pl, ARRAY_LEN(g_problem) - pl, L"The game folder isn't set yet. ");
    else if (!root_ok(g_cfg.root))
        pl += swprintf(g_problem + pl, ARRAY_LEN(g_problem) - pl,
                       L"The game folder %ls doesn't contain pm\\g7\\halo\\game. ", g_cfg.root);
    clean_path(g_cfg.tplibs);
    if (!g_cfg.tplibs[0])
        swprintf(g_problem + pl, ARRAY_LEN(g_problem) - pl, L"TeknoParrot's library folder isn't set yet.");
    else if (!libs_ok(g_cfg.tplibs))
        swprintf(g_problem + pl, ARRAY_LEN(g_problem) - pl,
                 L"TeknoParrot's library folder %ls doesn't contain 64-bit libgcc_s.so.1 and libstdc++.so.6.", g_cfg.tplibs);
    if (root_ok(g_cfg.root)) swprintf(g_cfg.halo, ARRAY_LEN(g_cfg.halo), L"%ls\\pm\\g7\\halo", g_cfg.root);
}

/* ---------------- crash reporting ---------------- */
static LONG CALLBACK on_exception(EXCEPTION_POINTERS *ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if ((code & 0xF0000000) != 0xC0000000) return EXCEPTION_CONTINUE_SEARCH;  /* not an error */
    CONTEXT *c = ep->ContextRecord;
    char where[256];
    elf_describe_addr(c->Rip, where, sizeof where);
    if (code == EXCEPTION_ACCESS_VIOLATION)
        LOGE("CRASH: access violation %s address %#llx at %s",
             ep->ExceptionRecord->ExceptionInformation[0] == 1 ? "writing" : ep->ExceptionRecord->ExceptionInformation[0] == 8 ? "executing" : "reading",
             (unsigned long long)ep->ExceptionRecord->ExceptionInformation[1], where);
    else
        LOGE("CRASH: exception %#lx at %s", code, where);
    LOGE("  thread %lu", lx_gettid());
    LOGE("  rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx", c->Rax, c->Rbx, c->Rcx, c->Rdx);
    LOGE("  rsi=%016llx rdi=%016llx rbp=%016llx rsp=%016llx", c->Rsi, c->Rdi, c->Rbp, c->Rsp);
    LOGE("  r8 =%016llx r9 =%016llx r10=%016llx r11=%016llx", c->R8, c->R9, c->R10, c->R11);
    LOGE("  r12=%016llx r13=%016llx r14=%016llx r15=%016llx", c->R12, c->R13, c->R14, c->R15);
    /* what kind of memory the registers point at */
    const struct { const char *n; DWORD64 v; } regs[] = {{"rax", c->Rax}, {"rbx", c->Rbx}, {"rcx", c->Rcx}, {"rdx", c->Rdx},
        {"rsi", c->Rsi}, {"rdi", c->Rdi}, {"rbp", c->Rbp}, {"r12", c->R12}, {"r13", c->R13}, {"r14", c->R14}, {"r15", c->R15}};
    for (size_t i = 0; i < ARRAY_LEN(regs); i++) {
        MEMORY_BASIC_INFORMATION mbi;
        if (regs[i].v < 0x10000 || !VirtualQuery((void *)regs[i].v, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) continue;
        char mod[MAX_PATH] = "";
        GetModuleFileNameA((HMODULE)mbi.AllocationBase, mod, sizeof mod);
        LOGE("  %s -> %s alloc %p size %#zx%s%s", regs[i].n, mbi.Type == MEM_IMAGE ? "image" : mbi.Type == MEM_MAPPED ? "mapped" : "private",
             mbi.AllocationBase, mbi.RegionSize, mod[0] ? " " : "", mod);
    }
    /* No frame pointers in the game: list return-address-looking stack values. */
    uint64_t *sp = (uint64_t *)c->Rsp;
    int shown = 0;
    for (int i = 0; i < 2048 && shown < 16; i++) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(sp + i, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) break;
        uintptr_t v = sp[i];
        if (elf_module_for_addr(v)) {
            elf_describe_addr(v, where, sizeof where);
            LOGE("  stack[%4d] %s", i, where);
            shown++;
        }
    }
    fflush(NULL);
    TerminateProcess(GetCurrentProcess(), 0xDEAD);
    return EXCEPTION_CONTINUE_SEARCH;
}

/* ---------------- startup ---------------- */
typedef SYSV int (*main_fn)(int, char **, char **);
typedef SYSV void (*csu_init_fn)(int, char **, char **);
static DWORD WINAPI game_thread(void *arg);

/* The game must live at 0x400000-0x23E3000, but Windows maps system data,
 * heaps and thread stacks into that range while a process starts up, before
 * main() runs. So the first fireteam.exe only launches a second copy of itself
 * suspended, reserves the range in it before any of its code has run, then
 * resumes it and waits. The child commits pages inside that reservation. */
#define GAME_RANGE_LO 0x400000ull
#define GAME_RANGE_HI 0x2500000ull
#define CHILD_ENV L"FIRETEAM_CHILD"

static int run_launcher(void) {
    wchar_t exe[1024];
    GetModuleFileNameW(NULL, exe, ARRAY_LEN(exe));
    SetEnvironmentVariableW(CHILD_ENV, L"1");
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, GetCommandLineW(), NULL, NULL, TRUE, CREATE_SUSPENDED, NULL, NULL, &si, &pi))
        fatal("could not start the game process (error %lu)", GetLastError());
    void *r = VirtualAllocEx(pi.hProcess, (void *)GAME_RANGE_LO, GAME_RANGE_HI - GAME_RANGE_LO, MEM_RESERVE, PAGE_NOACCESS);
    if (!r) {
        DWORD err = GetLastError();
        MEMORY_BASIC_INFORMATION mbi;
        for (uint8_t *a = (uint8_t *)GAME_RANGE_LO; a < (uint8_t *)GAME_RANGE_HI && VirtualQueryEx(pi.hProcess, a, &mbi, sizeof mbi);
             a = (uint8_t *)mbi.BaseAddress + mbi.RegionSize)
            if (mbi.State != MEM_FREE)
                fprintf(stderr, "  in use in new process: %p-%p type=%#lx\n", mbi.BaseAddress,
                        (uint8_t *)mbi.BaseAddress + mbi.RegionSize, mbi.Type);
        TerminateProcess(pi.hProcess, 1);
        fatal("could not reserve 0x400000 in the game process (error %lu)", err);
    }
    ResumeThread(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD rc = 1;
    GetExitCodeProcess(pi.hProcess, &rc);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)rc;
}

/* The online player, without the game: fireteam.exe --join [code], or
 * fireteam.exe before the game is set up. */
static int run_client(void) {
    /* Double-clicked (this process owns its console): close the console
     * window, which a player has no use for. Errors show in a message box
     * (log.c), and everything is in fireteam_online.log. Started from a
     * command prompt, the log stays there. */
    DWORD procs[4];
    if (GetConsoleProcessList(procs, ARRAY_LEN(procs)) == 1) {
        FreeConsole();
        /* The C runtime still holds the console's handles, whose numbers the
         * log file could be given next: send its output nowhere instead. */
        freopen("NUL", "w", stdout);
        freopen("NUL", "w", stderr);
    }
    wchar_t exe[1024], logpath[1100];
    GetModuleFileNameW(NULL, exe, ARRAY_LEN(exe));
    wchar_t *slash = wcsrchr(exe, L'\\');
    if (slash) *slash = 0;
    swprintf(logpath, ARRAY_LEN(logpath), L"%ls\\fireteam_online.log", exe);
    log_init(logpath);
    LOGI("Raven Claw online player");
    if (g_problem[0]) LOGI("the game isn't set up: %ls", g_problem);
    timeBeginPeriod(1);
    sdl_bridge_load();
    return stream_client_main(g_join_code);
}

int main(void) {
    SetConsoleOutputCP(CP_UTF8);
    if (wcsstr(GetCommandLineW(), L"--wiimote-selftest")) return wiimote_selftest();
    parse_config_args_only();
    if (g_join) {
        parse_config();
        return run_client();
    }
    if (!GetEnvironmentVariableW(CHILD_ENV, NULL, 0)) {
        /* Check the setup here: without the game, open the online player. */
        parse_config();
        if (g_problem[0]) return run_client();
        return run_launcher();
    }
    SetEnvironmentVariableW(CHILD_ENV, NULL);
    parse_config();
    if (g_problem[0]) fatal("%ls", g_problem);

    wchar_t logpath[1100];
    swprintf(logpath, ARRAY_LEN(logpath), L"%ls\\fireteam.log", g_cfg.halo);
    log_init(logpath);
    LOGI("Fireteam loader: game at %ls", g_cfg.halo);
    LOGI("TeknoParrot libs: %ls", g_cfg.tplibs);

    wchar_t game_path[1100];
    swprintf(game_path, ARRAY_LEN(game_path), L"%ls\\game", g_cfg.halo);
    elf_module *game = elf_load(game_path, "game");
    if (!game) fatal("could not load %ls", game_path);

    AddVectoredExceptionHandler(1, on_exception);
    timeBeginPeriod(1);

    /* Run the game on a thread whose 64 MiB stack is committed up front:
     * Linux code never probes stack guard pages in order, so a stack that
     * grows on demand (the Windows default) faults on large frames. */
    HANDLE t = CreateThread(NULL, 64u << 20, game_thread, game, 0, NULL);
    if (!t) fatal("could not create the game thread");
    /* The game ends the process itself (exit()). Its thread isn't waited on:
     * loading a checkpoint replaces it with another Windows thread. */
    for (;;) Sleep(INFINITE);
}

static DWORD WINAPI game_thread(void *arg) {
    elf_module *game = arg;
    lx_thread_register_main();
    det_main_thread();

    /* Shims. */
    elf_register_shims();
    shims_register_string();
    shims_register_locale();
    shims_register_stdio();
    shims_register_fs();
    shims_register_misc();
    shims_register_math();
    shims_register_pthread();
    shims_register_net();
    shims_register_dl();
    shims_register_gl();
    shims_register_fmod();
    shims_register_udev();
    paths_init();
    lx_env_init();
    SetCurrentDirectoryW(g_cfg.halo);

    /* Stack-protector canary, just past the game image (below 2 GiB). */
    g_canary_addr = (uint64_t)g_low_area;
    uint64_t canary = __rdtsc() * 0x9E3779B97F4A7C15ull;
    canary &= ~0xFFull;  /* glibc keeps the low byte zero */
    *(uint64_t *)g_canary_addr = canary;

    /* Linux argv/envp. The cabinet runs: game2 -f<resolution> -n */
    static char res_arg[64];
    int game_w, game_h;
    sdl_game_size(&game_w, &game_h);
    snprintf(res_arg, sizeof res_arg, "-f%dx%d", game_w, game_h);
    static char *argv_buf[32] = {"/pm/g7/halo/game2", res_arg, "-n"};
    int gargc = 3;
    if (g_cfg.args[0]) {
        char *s = _strdup(g_cfg.args);
        for (char *tok = strtok(s, " "); tok && gargc < 31; tok = strtok(NULL, " ")) argv_buf[gargc++] = tok;
    }
    argv_buf[gargc] = NULL;
    lib_set_args(gargc, argv_buf, g_lx_environ);

    /* Real Linux C++ runtime + the dump's helper library. */
    if (!lib_load("libgcc_s.so.1")) fatal("libgcc_s.so.1 not found in %ls", g_cfg.tplibs);
    if (!lib_load("libstdc++.so.6")) fatal("libstdc++.so.6 not found in %ls", g_cfg.tplibs);
    /* LAPACK (and its BLAS/gfortran dependencies), for the game's 20 solver calls. */
    if (!lib_load("liblapack.so.3")) LOGW("liblapack.so.3 not found in %ls: LAPACK calls will stop the game", g_cfg.tplibs);

    wchar_t halo_path[1100];
    swprintf(halo_path, ARRAY_LEN(halo_path), L"%ls\\halo.so", g_cfg.halo);
    elf_module *halo = elf_load(halo_path, "halo.so");
    if (!halo) fatal("could not load %ls", halo_path);
    elf_relocate(halo);
    elf_patch_stack_guard(halo, g_canary_addr);
    /* halo.so's constructors are not run: its initialize() is the Linux-side
     * hook installer, which game_* below replaces. */

    elf_relocate(game);  /* COPY relocs (stdout, typeinfo vtables) etc. */
    game_fix_imports(game);
    elf_patch_stack_guard(game, g_canary_addr);
    game_install_hasp_hooks(game, halo);
    sdl_bridge_load();
    game_install_sdl_hooks(game);
    input_install();

    uintptr_t main_addr, init_addr;
    game_find_entry(game, &main_addr, &init_addr);

    LOGI("running constructors");
    ((csu_init_fn)init_addr)(gargc, argv_buf, g_lx_environ);
    /* The game's own "skip the filesystem integrity test" flag (checked at the
     * top of the test, 0x49ea00). The test always fails on a dump. */
    if (g_cfg.skipfiletest) *(volatile uint8_t *)0x1766d98ull = 1;
    LOGI("entering main()");
    int rc = ((main_fn)main_addr)(gargc, argv_buf, g_lx_environ);
    LOGI("main() returned %d", rc);
    sh_exit(rc);
}
