/* Shared definitions for the Fireteam loader. */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <wchar.h>
#include <limits.h>
#include <errno.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Every function the Linux code calls (or that calls into Linux code) uses
 * the System V x86-64 calling convention instead of the Microsoft one. */
#define SYSV __attribute__((sysv_abi))
#define NAKED __attribute__((naked))
#define NORETURN __attribute__((noreturn))
#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

/* Linux x86-64 types whose size differs from Windows x64. */
typedef long long lx_long;           /* Linux `long` is 64-bit; Windows `long` is 32. */
typedef unsigned long long lx_ulong;
typedef uint32_t lx_wchar;           /* Linux wchar_t is UTF-32. */
typedef int64_t lx_off_t;
typedef int64_t lx_time_t;
typedef int64_t lx_ssize_t;

/* ---- logging (log.c) ---- */
enum { LOG_ERR, LOG_WARN, LOG_INFO, LOG_DEBUG, LOG_TRACE };
extern int g_log_level;
void log_init(const wchar_t *path);
void log_msg(int level, const char *fmt, ...);
NORETURN void fatal(const char *fmt, ...);
#define LOGE(...) log_msg(LOG_ERR, __VA_ARGS__)
#define LOGW(...) log_msg(LOG_WARN, __VA_ARGS__)
#define LOGI(...) log_msg(LOG_INFO, __VA_ARGS__)
#define LOGD(...) do { if (g_log_level >= LOG_DEBUG) log_msg(LOG_DEBUG, __VA_ARGS__); } while (0)
#define LOGT(...) do { if (g_log_level >= LOG_TRACE) log_msg(LOG_TRACE, __VA_ARGS__); } while (0)

/* Log a call into a shim that only partly emulates Linux behaviour, once. */
#define STUB_ONCE(...) do { static int warned_; if (!warned_) { warned_ = 1; LOGW("stub: " __VA_ARGS__); } } while (0)

/* ---- configuration (main.c) ---- */
typedef struct {
    wchar_t root[1024];     /* folder that contains pm\g7\halo */
    wchar_t halo[1024];     /* <root>\pm\g7\halo, the game's working directory */
    wchar_t tplibs[1024];   /* TeknoParrot ElfLdr2\x64\libs (Linux .so files, FMOD/SDL DLLs) */
    char    args[512];      /* extra command-line arguments passed to the game */
    int     width, height;
    bool    windowed;
    bool    borderless;     /* windowed mode without a frame */
    int     vsync;          /* 1 on, 0 off, -1 leave it to the game */
    int     fpscap;         /* frames per second limit, 0 = none */
    bool    hidecursor;     /* hide the Windows cursor over the game window */
    bool    lockmouse;      /* keep the cursor on the game's picture while the window has focus */
    bool    guncal;         /* apply the emulated guns' calibration (skip the calibration screen) */
    bool    skipfiletest;   /* skip the boot-time filesystem integrity test */
    bool    pausemenu;      /* the settings overlay pauses the game while open */
    bool    wiimote;        /* use Wii Remotes as light guns (wiimote.c) */
    float   wiimote_cal[2][4];    /* fireteam.ini wiimote1_cal=, wiimote2_cal=: pointer at the two targets */
    bool    wiimote_cal_have[2];
    wchar_t ini_path[1100]; /* fireteam.ini that was read (and that the overlay saves) */
    int     nbinds;         /* fireteam.ini bind_<control>=... lines */
    char    bind_key[32][32];
    char    bind_val[32][128];
} config_t;
extern config_t g_cfg;
/* Write the current settings back to fireteam.ini, keeping comments and
 * unrelated lines. `bind_lines` replaces every bind_ line (may be NULL). */
bool config_save(const char *bind_lines);
/* Game setup (main.c). Without a usable game folder and TeknoParrot library
 * folder, fireteam.exe opens the online player, whose menu can set them up. */
const wchar_t *config_problem(void);              /* why the game can't start; L"" when it can */
bool config_find_root(wchar_t *path, size_t n);   /* game folder, or a folder inside it: fixed up in place */
bool config_find_libs(wchar_t *path, size_t n);   /* libs folder, or a TeknoParrot folder: fixed up in place */
bool config_save_paths(const wchar_t *root, const wchar_t *tplibs);  /* root= and tplibs= in fireteam.ini */

/* ---- pausing the game (sdl.c holds the game thread; these stop time) ---- */
void lx_clock_pause(bool on);   /* freeze the clocks the game reads (shim/misc.c) */
int64_t lx_realtime_ns(void);   /* the game's CLOCK_REALTIME, in ns since 1970 */
int64_t lx_clock_game_ticks(void);          /* the game's monotonic clock, QPC ticks (checkpoints) */
void lx_clock_set_game_ticks(int64_t now);   /* make it read `now` again */
void fmod_pause(bool on);       /* suspend or resume FMOD's mixer (shim/fmod.c) */

/* ---- string helpers (util.c) ---- */
wchar_t *utf8_to_wide(const char *s);          /* malloc'd */
char    *wide_to_utf8(const wchar_t *s);       /* malloc'd */

#ifdef __cplusplus
}
#endif
