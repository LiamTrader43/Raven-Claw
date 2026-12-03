/* Deterministic test mode (FIRETEAM_DET=<tag>), for online play research.
 *
 * Question: given the same inputs on the same frames, does the game always
 * produce exactly the same frames? If it does, two PCs can stay in step by
 * exchanging inputs only. Everything the game can observe from the outside
 * is made a function of the frame number:
 *   - its clocks (CLOCK_REALTIME/MONOTONIC, gettimeofday, time) advance by
 *     exactly 1/60 s per presented frame and stand still in between
 *     (shim/misc.c);
 *   - /dev/urandom and the boot id come from a fixed-seed generator (vfs.c);
 *   - cabinet input comes only from FIRETEAM_SCRIPT, timed in frames, with
 *     frame-based timestamps (input.c);
 *   - FMOD mixes without a sound device, one block per update, and Studio
 *     runs on the game thread (shim/fmod.c).
 * Every frame's picture (the game's off-screen buffer, vfb.c) is hashed and
 * written to pm\g7\halo\env\det_<tag>.txt as "<frame> <hash>". Two runs with
 * the same tag-free settings are then compared frame by frame.
 * FIRETEAM_DET_SAVE=<frame>,<frame>,... also saves those frames as
 * env\det_<tag>_<frame>.bmp to look at a divergence. */
#include "det.h"
#include "vfb.h"
#include "elf.h"
#include <windows.h>
#include <tlhelp32.h>

bool g_det;
static char g_tag[64];
static uint64_t g_frames;
static FILE *g_out;
static uint64_t g_save[32];
static int g_nsave;
static SRWLOCK g_rng_lock = SRWLOCK_INIT;
static uint64_t g_rng = 0x9E3779B97F4A7C15ull;


/* Watchdog: if no frame comes for 8 s, log every thread's likely call stack
 * (return addresses into the game or its libraries found on its stack). */
static void dump_threads(void) {
    DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 te = {sizeof te};
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
        HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
        if (!th) continue;
        if (SuspendThread(th) != (DWORD)-1) {
            CONTEXT c = {0};
            c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
            if (GetThreadContext(th, &c)) {
                char where[256];
                int shown = 0;
                if (elf_module_for_addr(c.Rip)) {
                    elf_describe_addr(c.Rip, where, sizeof where);
                    LOGW("det: thread %lu at %s", te.th32ThreadID, where);
                    shown++;
                }
                uint64_t *sp = (uint64_t *)c.Rsp;
                for (int i = 0; i < 4096 && shown < 10; i++) {
                    MEMORY_BASIC_INFORMATION mbi;
                    if (!VirtualQuery(sp + i, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) break;
                    if (elf_module_for_addr(sp[i])) {
                        elf_describe_addr(sp[i], where, sizeof where);
                        LOGW("det: thread %lu  stack[%d] %s", te.th32ThreadID, i, where);
                        shown++;
                    }
                }
            }
            ResumeThread(th);
        }
        CloseHandle(th);
    }
    CloseHandle(snap);
}

static DWORD WINAPI watchdog(void *arg) {
    uint64_t last = ~0ull;
    int still = 0;
    bool dumped = false;
    for (;;) {
        Sleep(1000);
        uint64_t f = g_frames;
        if (f != last) { last = f; still = 0; dumped = false; continue; }
        if (++still >= 8 && !dumped) {
            dumped = true;
            LOGW("det: no new frame for 8 s (frame %llu); thread stacks:", (unsigned long long)f);
            dump_threads();
        }
    }
    return 0;
}

void det_init(void) {
    if (!GetEnvironmentVariableA("FIRETEAM_DET", g_tag, sizeof g_tag) || !g_tag[0]) return;
    g_det = true;
    char buf[512];
    if (GetEnvironmentVariableA("FIRETEAM_DET_SAVE", buf, sizeof buf))
        for (char *t = strtok(buf, ","); t && g_nsave < 32; t = strtok(NULL, ",")) g_save[g_nsave++] = _strtoui64(t, NULL, 10);
}

uint64_t det_frames(void) { return g_frames; }

static DWORD g_main_tid;
static volatile int64_t g_main_sleep_ns;
void det_main_thread(void) { g_main_tid = GetCurrentThreadId(); }
void det_slept(int64_t ns) {
    if (g_det && ns > 0 && GetCurrentThreadId() == g_main_tid) g_main_sleep_ns += ns;
}
int64_t det_time_ns(void) { return (int64_t)g_frames * DET_FRAME_NS + g_main_sleep_ns; }

/* Stopgap: the main thread waits on real-time things by polling the clock
 * (per-frame work budgets, request timeouts). Every 1000 reads within the
 * same virtual instant move its time on by 1 ms. Not deterministic in itself
 * when what it waits for is real-time work, but it lets the test go on. */
void det_polled(void) {
    static int64_t at = -1;
    static uint32_t n;
    if (!g_det || GetCurrentThreadId() != g_main_tid) return;
    int64_t now = det_time_ns();
    if (now != at) { at = now; n = 0; return; }
    if (++n >= 1000) {
        g_main_sleep_ns += 1000000;
        at = det_time_ns();
        n = 0;
    }
}

void det_random(void *buf, size_t n) {
    uint8_t *p = buf;
    AcquireSRWLockExclusive(&g_rng_lock);
    for (size_t i = 0; i < n; i++) {
        /* splitmix64 */
        uint64_t z = (g_rng += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        p[i] = (uint8_t)(z ^ (z >> 31));
    }
    ReleaseSRWLockExclusive(&g_rng_lock);
}

static void save_bmp(const uint8_t *px, int w, int h, uint64_t frame) {
    extern config_t g_cfg;
    wchar_t path[1200];
    swprintf(path, ARRAY_LEN(path), L"%ls\\env\\det_%hs_%llu.bmp", g_cfg.halo, g_tag, (unsigned long long)frame);
    FILE *f = _wfopen(path, L"wb");
    if (!f) return;
    uint8_t hdr[54] = {'B', 'M'};
    uint32_t v, sz = (uint32_t)w * h * 4;
    v = 54 + sz; memcpy(hdr + 2, &v, 4);
    v = 54; memcpy(hdr + 10, &v, 4);
    v = 40; memcpy(hdr + 14, &v, 4);
    memcpy(hdr + 18, &w, 4);
    memcpy(hdr + 22, &h, 4);
    hdr[26] = 1; hdr[28] = 32;
    fwrite(hdr, 1, 54, f);
    fwrite(px, 1, sz, f);
    fclose(f);
}

/* The game's frame limiter (0x4b1880) spins on the clock until
 * now - last_frame reaches a minimum frame time it sets during a game
 * (milliseconds at 0x1810ef0). Virtual time only moves between frames, so
 * the spin would never end; its loop branch (jb, 72 e9 at 0x4b1895) is
 * removed. Pacing is the loader's job anyway (fpscap). */
#define GAME_LIMITER_JB 0x4b1895ull

void det_frame(void) {
    if (!g_det) return;
    static bool patched;
    if (!patched) {
        patched = true;
        uint8_t *jb = (uint8_t *)GAME_LIMITER_JB;
        if (jb[0] == 0x72 && jb[1] == 0xe9) jb[0] = jb[1] = 0x90;
        else LOGW("det: unexpected bytes at the frame limiter, left alone");
    }
    if (!g_out) {
        wchar_t path[1200];
        swprintf(path, ARRAY_LEN(path), L"%ls\\env\\det_%hs.txt", g_cfg.halo, g_tag);
        g_out = _wfopen(path, L"w");
        LOGI("det: deterministic test mode '%s', frame hashes to %ls", g_tag, path);
        CloseHandle(CreateThread(NULL, 0, watchdog, NULL, 0, NULL));
    }
    int w = 0, h = 0;
    vfb_size(&w, &h);
    static uint8_t *px;
    static size_t cap;
    size_t need = (size_t)w * h * 4;
    if (need && need > cap) { free(px); px = malloc(need); cap = need; }
    uint64_t hash = 0;
    if (need && vfb_read(px)) {
        /* 64-bit FNV-style mix over whole words, colour channels only */
        const uint32_t *q = (const uint32_t *)px;
        hash = 0xcbf29ce484222325ull;
        for (size_t i = 0, n = (size_t)w * h; i < n; i++) hash = (hash ^ (q[i] & 0x00FFFFFFu)) * 0x100000001b3ull;
        for (int i = 0; i < g_nsave; i++)
            if (g_save[i] == g_frames) save_bmp(px, w, h, g_frames);
    }
    if (g_out) {
        fprintf(g_out, "%llu %016llx\n", (unsigned long long)g_frames, (unsigned long long)hash);
        if (g_frames % 60 == 0) fflush(g_out);
    }
    g_frames++;
}
