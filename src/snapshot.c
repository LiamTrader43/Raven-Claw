/* Checkpoints: save the game's whole state on F5, put it back on F9.
 *
 * The game runs natively, so its state is the process itself. A checkpoint
 * copies everything the game owns:
 *   - its heap (gameheap.c: one address range, allocator state included);
 *   - its ELF images (code, data, bss, the low area past the executable);
 *   - its mmap()s and shared memory segments (fs.c);
 *   - .ghd/.ghb: our own state that belongs with the game's (the heap's
 *     globals, the futex table of pthread.c);
 *   - each game thread's stack, registers (extended AVX state included), ELF
 *     TLS pointers and our own thread-local data (pthread keys, errno...);
 *   - the game's clocks: wall, monotonic and CPU time.
 * The copy goes to two temp files, not memory (see "the checkpoint file"):
 * the heap as a page-for-page image updated with only the pages written
 * since (write watch), the rest as runs of non-zero pages.
 * What the game holds outside its memory is kept in step by the shims:
 *   - open files: where each one is, put back by a load; files open at the
 *     save stay open when the game closes them, files opened after it are
 *     closed by a load (stdio.c, fs.c);
 *   - OpenGL objects, FMOD banks, event instances and sounds: what the game
 *     deletes stays alive until the next save (a load may bring back the
 *     game's references to it), and what it creates after a save is deleted
 *     by a load (nothing refers to it any more) (gl.c, fmod.c).
 *
 * Saving and loading run on a worker thread while the game thread waits at
 * the end of a frame. Every other game thread is suspended where it is,
 * which must be a place where all of its state is in the copy: in game code,
 * in the heap or pthread code (.ghc), or asleep in a futex wait or sleep()
 * (lx_thread.safe). Otherwise the threads are resumed and it tries again a
 * moment later.
 *
 * A load can't move a thread back in time in place (one blocked in a wait
 * would only notice once woken), so every game thread is replaced: the old
 * Windows threads stay suspended for good (ending them would free their
 * stacks) and new ones take over their stacks, their logical thread
 * (lx_thread), their thread-local data and the registers saved with the
 * checkpoint, which the kernel installs (SetThreadContext). A thread that
 * was saved inside a wait comes back as if the wait had timed out (its
 * caller checks again).
 *
 * Debugging: FIRETEAM_TESTSNAP=<s>:save,<s>:load,... (sdl.c) runs them on a
 * timer, FIRETEAM_SNAPTRACE=1 writes snapshot_trace.txt next to fireteam.log. */
#include "snapshot.h"
#include "elf.h"
#include "gameheap.h"
#include "sdl.h"
#include "det.h"
#include "stream.h"
#include "shim/lxthread.h"
#include <windows.h>

/* x64 TEB fields */
#define TEB_STACK_BASE 0x08
#define TEB_STACK_LIMIT 0x10
#define TEB_TLS_POINTER 0x58
#define TEB_DEALLOC_STACK 0x1478
#define TEB_TLS_SLOTS 0x1480
#define TEB_TLS_EXPANSION 0x1780

#define MAX_THREADS 256
#define MAX_TLS 16

extern ULONG _tls_index;  /* our module's slot in the thread's static TLS array (CRT) */

/* A block of the game's memory in the checkpoint file: the runs of pages
 * that aren't all zero (the game's memory pools are mostly empty). */
typedef struct { size_t off, len; uint64_t at; } run;  /* offset in the block, length, file offset */
typedef struct { uint8_t *addr; size_t size; run *runs; int nruns; } blob;

typedef struct {
    lx_thread *t;
    CONTEXT *ctx;              /* registers, with the extended (AVX) state */
    void *ctx_buf;
    volatile LONG ready;       /* its new Windows thread is set up and waiting for them */
    uint8_t *lo, *hi;          /* stack */
    blob stack;
    void *elf_tls[MAX_TLS];
    LONG done, detached, safe;
    void *ret;
    int64_t cpu;               /* its CPU-time clock at the save */
    /* filled in by a load */
    uintptr_t stack_base, stack_limit, dealloc;
    void *exe_tls;
    uint8_t *exe_tls_copy;     /* our thread-locals (lx_thread, pthread keys, errno...) at the save */
} saved_thread;

static struct {
    volatile bool have;
    blob *regions;
    int nregions;
    saved_thread threads[MAX_THREADS];
    int nthreads;
    int64_t game_ticks;
    int64_t cpu_process;
    uint8_t *heap_base, *heap_brk;
    size_t bytes;              /* memory covered */
    uint64_t file_bytes;       /* of it, written to the file */
} g_snap;

static SRWLOCK g_gate = SRWLOCK_INIT;
static volatile LONG g_request;
static volatile LONG g_op, g_op_done, g_result;
static HANDLE g_done_event;
static char g_msg[160];
static ULONGLONG g_msg_at;
static uint8_t *g_ghc_lo, *g_ghc_hi;
static unsigned long g_tls_slots[MAX_TLS];
static int g_ntls;
static size_t g_exe_tls_size;  /* our module's static TLS block */
static DWORD64 g_xmask;        /* extended register state to save (AVX...) beyond the legacy x87/SSE */

/* A CONTEXT that holds every register, the extended state included. */
static CONTEXT *context_new(void **buf) {
    DWORD flags = CONTEXT_FULL | (g_xmask ? CONTEXT_XSTATE : 0), len = 0;
    InitializeContext(NULL, flags, NULL, &len);
    CONTEXT *c = NULL;
    *buf = malloc(len);
    if (!*buf || !InitializeContext(*buf, flags, &c, &len)) return NULL;
    if (g_xmask) SetXStateFeaturesMask(c, g_xmask);
    return c;
}

enum { R_RETRY, R_FAILED, R_SAVED, R_LOADED };
static volatile LONG g_carried_on;
static DWORD WINAPI watchdog(void *arg);

/* Debugging: a trace written straight to a file (no locks a stopped thread could hold). */
static HANDLE g_trace = INVALID_HANDLE_VALUE;
static void trace(const char *fmt, ...) {
    if (g_trace == INVALID_HANDLE_VALUE) return;
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b - 2, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof b - 2) n = sizeof b - 2;
    b[n++] = '\n';
    DWORD w;
    WriteFile(g_trace, b, (DWORD)n, &w, NULL);
}

bool snapshot_exists(void) { return g_snap.have; }
void snapshot_gate_enter(void) { AcquireSRWLockShared(&g_gate); }
void snapshot_gate_leave(void) { ReleaseSRWLockShared(&g_gate); }

static void message(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_msg, sizeof g_msg, fmt, ap);
    va_end(ap);
    g_msg_at = GetTickCount64();
    LOGI("checkpoint: %s", g_msg);
}

const char *snapshot_message(unsigned *age_ms) {
    if (!g_msg_at) return NULL;
    if (age_ms) *age_ms = (unsigned)(GetTickCount64() - g_msg_at);
    return g_msg;
}

void snapshot_request(int op) {
    if (g_det || stream_client_mode()) return;
    InterlockedExchange(&g_request, op);
}

/* ---- our own image: the .ghc/.ghd/.ghb sections ---- */
static bool pe_section(const char *name, uint8_t **lo, size_t *size) {
    uint8_t *base = (uint8_t *)GetModuleHandleW(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        if (!strncmp((const char *)s[i].Name, name, IMAGE_SIZEOF_SHORT_NAME)) {
            *lo = base + s[i].VirtualAddress;
            *size = s[i].Misc.VirtualSize;
            return true;
        }
    }
    return false;
}

static void init_once(void) {
    static bool done;
    if (done) return;
    done = true;
    g_done_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_xmask = GetEnabledXStateFeatures() & ~(DWORD64)3;
    if (GetEnvironmentVariableA("FIRETEAM_SNAPTRACE", NULL, 0)) {
        wchar_t p[1200];
        swprintf(p, ARRAY_LEN(p), L"%ls\\snapshot_trace.txt", g_cfg.halo);
        g_trace = CreateFileW(p, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, 0, NULL);
    }
    size_t n;
    if (pe_section(".ghc", &g_ghc_lo, &n)) g_ghc_hi = g_ghc_lo + n;
    uint8_t *base = (uint8_t *)GetModuleHandleW(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
    if (dd->Size) {
        IMAGE_TLS_DIRECTORY64 *td = (IMAGE_TLS_DIRECTORY64 *)(base + dd->VirtualAddress);
        g_exe_tls_size = (size_t)(td->EndAddressOfRawData - td->StartAddressOfRawData) + td->SizeOfZeroFill;
    }
    for (int i = 0; i < elf_module_count() && g_ntls < MAX_TLS; i++) {
        elf_module *m = elf_module_at(i);
        if (m->tls_modid) g_tls_slots[g_ntls++] = m->tls_slot;
    }
}

/* ---- threads ---- */
typedef struct {
    LONG ExitStatus;
    void *TebBaseAddress;
    void *ClientId[2];
    ULONG_PTR AffinityMask;
    LONG Priority, BasePriority;
} thread_basic_info;

static uint8_t *teb_of(HANDLE h) {
    static LONG(NTAPI * query)(HANDLE, int, void *, ULONG, ULONG *);
    if (!query) *(FARPROC *)&query = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread");
    thread_basic_info tbi = {0};
    if (!query || query(h, 0, &tbi, sizeof tbi, NULL) < 0) return NULL;
    return tbi.TebBaseAddress;
}

static void *teb_tls(uint8_t *teb, unsigned long slot) {
    if (slot < 64) return ((void **)(teb + TEB_TLS_SLOTS))[slot];
    void **exp = *(void ***)(teb + TEB_TLS_EXPANSION);
    return exp ? exp[slot - 64] : NULL;
}

typedef struct { lx_thread *t; CONTEXT ctx; uint8_t *teb; } stopped;
static stopped g_stopped[MAX_THREADS];

static void resume_all(int n) {
    for (int i = 0; i < n; i++) ResumeThread(g_stopped[i].t->os);
}

static bool in_ghc(uintptr_t a) { return a >= (uintptr_t)g_ghc_lo && a < (uintptr_t)g_ghc_hi; }

/* Suspend every game thread. -1 (all resumed again) if one is somewhere its
 * state isn't all in the checkpoint; `why` says where. */
static int stop_game_threads(char *why, size_t whysz) {
    int n = 0;
    AcquireSRWLockShared(&g_lx_threads_lock);
    for (lx_thread *t = g_lx_threads; t; t = t->next) {
        if (!t->game || t->exited || !t->os) continue;
        if (n == MAX_THREADS) break;
        if (SuspendThread(t->os) == (DWORD)-1) continue;
        stopped *s = &g_stopped[n++];
        s->t = t;
        s->ctx.ContextFlags = CONTEXT_FULL;
        if (!GetThreadContext(t->os, &s->ctx)) s->ctx.Rip = 0;
        s->teb = teb_of(t->os);
    }
    ReleaseSRWLockShared(&g_lx_threads_lock);
    for (int i = 0; i < n; i++) {
        stopped *s = &g_stopped[i];
        uintptr_t rip = s->ctx.Rip;
        if (s->teb && rip && (s->t->safe || elf_module_for_addr(rip) || in_ghc(rip))) continue;
        uintptr_t tid = s->t->tid;
        resume_all(n);
        HMODULE mod = NULL;
        char name[MAX_PATH] = "?";
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)rip, &mod))
            GetModuleFileNameA(mod, name, sizeof name);
        const char *base = strrchr(name, '\\');
        int k = snprintf(why, whysz, "thread %llu busy in %s+%#llx", (unsigned long long)tid, base ? base + 1 : name,
                         (unsigned long long)(rip - (uintptr_t)mod));
        /* who called it: return addresses into our code or the game's on its stack */
        uintptr_t exe_lo = (uintptr_t)GetModuleHandleW(NULL);
        const uintptr_t *sp = (const uintptr_t *)s->ctx.Rsp;
        for (int j = 0, shown = 0; j < 64 && shown < 4 && k < (int)whysz - 100; j++) {
            uintptr_t v = sp[j];
            if (elf_module_for_addr(v)) {
                char d[96];
                elf_describe_addr(v, d, sizeof d);
                k += snprintf(why + k, whysz - k, " <- %s", d);
                shown++;
            } else if (v > exe_lo && v < exe_lo + 0x400000) {
                k += snprintf(why + k, whysz - k, " <- exe+%#llx", (unsigned long long)(v - exe_lo));
                shown++;
            }
        }
        return -1;
    }
    return n;
}

/* ---- the checkpoint file ----
 * The checkpoint lives in a file in the temp folder instead of memory. It
 * only makes sense to this process (it is full of addresses, thread and
 * object handles), so Windows deletes it when the game exits, however it
 * exits. Writing goes through the file cache, which hands the memory back
 * once the data is on disk; a load reads it back straight into the game's
 * memory (from the cache if it is still there). */
static HANDLE g_file = INVALID_HANDLE_VALUE, g_heap_file = INVALID_HANDLE_VALUE;
static wchar_t g_file_path[MAX_PATH + 64];
static uint64_t g_fpos;
static DWORD g_file_err;

static HANDLE temp_file(const wchar_t *suffix, wchar_t *path_out) {
    wchar_t dir[MAX_PATH + 1], path[MAX_PATH + 64];
    if (!GetTempPathW(ARRAY_LEN(dir), dir)) return INVALID_HANDLE_VALUE;
    swprintf(path, ARRAY_LEN(path), L"%lsRavenClaw-checkpoint-%lu%ls.bin", dir, GetCurrentProcessId(), suffix);
    if (path_out) wcscpy(path_out, path);
    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE | DELETE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (h == INVALID_HANDLE_VALUE) g_file_err = GetLastError();
    return h;
}

static bool file_open(void) {
    if (g_file == INVALID_HANDLE_VALUE) g_file = temp_file(L"", g_file_path);
    if (g_heap_file == INVALID_HANDLE_VALUE) g_heap_file = temp_file(L"-heap", NULL);
    return g_file != INVALID_HANDLE_VALUE && g_heap_file != INVALID_HANDLE_VALUE;
}

static bool write_at(HANDLE h, uint64_t at, const void *p, size_t n) {
    LARGE_INTEGER li = {.QuadPart = (LONGLONG)at};
    if (!SetFilePointerEx(h, li, NULL, FILE_BEGIN)) { g_file_err = GetLastError(); return false; }
    const uint8_t *c = p;
    while (n) {
        DWORD k = n > (64u << 20) ? (64u << 20) : (DWORD)n, done = 0;
        if (!WriteFile(h, c, k, &done, NULL) || done != k) { g_file_err = GetLastError(); return false; }
        c += k;
        n -= k;
    }
    return true;
}

static bool read_at(HANDLE h, uint64_t at, void *p, size_t n) {
    LARGE_INTEGER li = {.QuadPart = (LONGLONG)at};
    if (!SetFilePointerEx(h, li, NULL, FILE_BEGIN)) { g_file_err = GetLastError(); return false; }
    uint8_t *c = p;
    while (n) {
        DWORD k = n > (64u << 20) ? (64u << 20) : (DWORD)n, done = 0;
        if (!ReadFile(h, c, k, &done, NULL) || done != k) { g_file_err = GetLastError(); return false; }
        c += k;
        n -= k;
    }
    return true;
}

static bool file_write(const void *p, size_t n) {
    if (!write_at(g_file, g_fpos, p, n)) return false;
    g_fpos += n;
    return true;
}
static bool file_read(uint64_t at, void *p, size_t n) { return read_at(g_file, at, p, n); }

/* ---- the heap: a page-for-page image in its own file ----
 * The heap is reserved with write watch (gameheap.c), so Windows knows which
 * pages were written since a save or a load. A save writes only those (and
 * the whole heap the first time); a load reads back only those. The image is
 * right for pages below g_heap_valid: everything the heap held at the last
 * save, or at the last load up to that checkpoint's end. */
static uint8_t *g_heap_valid;
static uint64_t g_heap_io;  /* bytes moved by the last save or load, for the log */
#define WW_PAGES 65536      /* GetWriteWatch in pieces of this many pages */
static void *g_ww[WW_PAGES];

/* Each run of pages in [lo, hi) written since the watch was last reset
 * (which this resets), or every page of it if `all`. */
static bool heap_runs(uint8_t *base, uint8_t *lo, uint8_t *hi, bool all,
                      bool (*fn)(uint8_t *base, uint8_t *p, size_t n)) {
    for (uint8_t *piece = lo; piece < hi; piece += (size_t)WW_PAGES * 4096) {
        size_t len = (size_t)(hi - piece) < (size_t)WW_PAGES * 4096 ? (size_t)(hi - piece) : (size_t)WW_PAGES * 4096;
        ULONG_PTR count = WW_PAGES;
        DWORD gran = 4096;
        if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, piece, len, g_ww, &count, &gran)) return false;
        if (all) {
            if (!fn(base, piece, len)) return false;
            continue;
        }
        for (ULONG_PTR i = 0; i < count;) {
            uint8_t *start = g_ww[i];
            size_t n = gran;
            while (++i < count && (uint8_t *)g_ww[i] == start + n) n += gran;
            if (start + n > piece + len) n = (size_t)(piece + len - start);
            if (!fn(base, start, n)) return false;
        }
    }
    return true;
}
static bool heap_put(uint8_t *base, uint8_t *p, size_t n) {
    g_heap_io += n;
    return write_at(g_heap_file, (uint64_t)(p - base), p, n);
}
static bool heap_get(uint8_t *base, uint8_t *p, size_t n) {
    g_heap_io += n;
    return read_at(g_heap_file, (uint64_t)(p - base), p, n);
}
static bool heap_save(uint8_t *base, uint8_t *brk) {
    g_heap_io = 0;
    uint8_t *valid = g_heap_valid && g_heap_valid < brk ? g_heap_valid : (g_heap_valid ? brk : base);
    if (!heap_runs(base, base, valid, false, heap_put)) return false;  /* changed since */
    if (!heap_runs(base, valid, brk, true, heap_put)) return false;    /* not in the image yet */
    g_heap_valid = brk;
    return true;
}
static bool heap_load(uint8_t *base, uint8_t *brk) {
    g_heap_io = 0;
    bool ok = heap_runs(base, base, brk, false, heap_get);
    ResetWriteWatch(base, (size_t)(brk - base));  /* (reading it back wrote those pages too) */
    g_heap_valid = brk;
    return ok;
}

static bool page_is_zero(const uint8_t *p, size_t n) {
    const uint64_t *q = (const uint64_t *)p;
    uint64_t acc = 0;
    for (size_t i = 0; i < n / 8; i++) acc |= q[i];
    for (size_t i = n / 8 * 8; i < n; i++) acc |= p[i];
    return !acc;
}

#define CHUNK 4096
/* Write a block of memory: its non-zero runs, straight from where it is. */
static bool blob_save(blob *b, uint8_t *addr, size_t size) {
    memset(b, 0, sizeof *b);
    b->addr = addr;
    b->size = size;
    int cap = 0;
    for (size_t off = 0; off < size;) {
        size_t n = size - off < CHUNK ? size - off : CHUNK;
        if (page_is_zero(addr + off, n)) { off += n; continue; }
        size_t end = off + n;
        while (end < size) {
            size_t m = size - end < CHUNK ? size - end : CHUNK;
            if (page_is_zero(addr + end, m)) break;
            end += m;
        }
        if (b->nruns == cap) {
            cap = cap ? cap * 2 : 16;
            run *r = realloc(b->runs, cap * sizeof *r);
            if (!r) return false;
            b->runs = r;
        }
        b->runs[b->nruns++] = (run){off, end - off, g_fpos};
        if (!file_write(addr + off, end - off)) return false;
        off = end;
    }
    return true;
}

/* Put a block back: the runs from the file, zeros in between. */
static bool blob_load(const blob *b) {
    size_t at = 0;
    for (int i = 0; i < b->nruns; i++) {
        const run *r = &b->runs[i];
        if (r->off > at) memset(b->addr + at, 0, r->off - at);
        if (!file_read(r->at, b->addr + r->off, r->len)) return false;
        at = r->off + r->len;
    }
    if (b->size > at) memset(b->addr + at, 0, b->size - at);
    return true;
}

static void snap_free(void) {
    g_snap.have = false;
    for (int i = 0; i < g_snap.nregions; i++) free(g_snap.regions[i].runs);
    free(g_snap.regions);
    g_snap.regions = NULL;
    g_snap.nregions = 0;
    for (int i = 0; i < g_snap.nthreads; i++) {
        free(g_snap.threads[i].stack.runs);
        free(g_snap.threads[i].ctx_buf);
        free(g_snap.threads[i].exe_tls_copy);
    }
    g_snap.nthreads = 0;
    g_snap.bytes = 0;
    g_snap.file_bytes = 0;
    if (g_file != INVALID_HANDLE_VALUE) {  /* empty the file */
        LARGE_INTEGER zero = {0};
        SetFilePointerEx(g_file, zero, NULL, FILE_BEGIN);
        SetEndOfFile(g_file);
    }
    g_fpos = 0;
}

static bool add_region(uint8_t *addr, size_t size) {
    if (!addr || !size) return true;
    blob *r = realloc(g_snap.regions, (g_snap.nregions + 1) * sizeof *r);
    if (!r) return false;
    g_snap.regions = r;
    if (!blob_save(&g_snap.regions[g_snap.nregions], addr, size)) {
        free(g_snap.regions[g_snap.nregions].runs);
        return false;
    }
    g_snap.nregions++;
    g_snap.bytes += size;
    return true;
}

static void add_map(void *ok, uint8_t *addr, size_t len) {
    if (*(bool *)ok) *(bool *)ok = add_region(addr, len);
}

static int do_save(char *msg, size_t msgsz) {
    if (!TryAcquireSRWLockExclusive(&g_gate)) { snprintf(msg, msgsz, "FMOD is calling the game"); return R_RETRY; }
    int n = stop_game_threads(msg, msgsz);
    if (n < 0) { ReleaseSRWLockExclusive(&g_gate); return R_RETRY; }
    snap_free();
    g_file_err = 0;
    bool ok = true;
    uint8_t *base, *brk, *sec;
    size_t secsz;
    gh_range(&base, &brk);
    ok = ok && heap_save(base, brk);
    if (!ok) g_heap_valid = NULL;  /* the image is half updated: write it all next time */
    g_snap.heap_base = base;
    g_snap.heap_brk = brk;
    g_snap.bytes += (size_t)(brk - base);
    if (pe_section(".ghd", &sec, &secsz)) ok = ok && add_region(sec, secsz);
    if (pe_section(".ghb", &sec, &secsz)) ok = ok && add_region(sec, secsz);
    for (int i = 0; ok && i < elf_module_count(); i++) {
        elf_module *m = elf_module_at(i);
        ok = add_region(m->map, m->map_size + (m->is_exec ? 0x10000 : 0));
    }
    int before = g_snap.nregions;
    if (ok) fs_maps_each(add_map, &ok);
    int nmaps = g_snap.nregions - before;
    for (int i = 0; ok && i < n; i++) {
        stopped *s = &g_stopped[i];
        saved_thread *st = &g_snap.threads[g_snap.nthreads];
        memset(st, 0, sizeof *st);
        st->t = s->t;
        uint8_t *stack_base = *(uint8_t **)(s->teb + TEB_STACK_BASE), *limit = *(uint8_t **)(s->teb + TEB_STACK_LIMIT);
        uint8_t *lo = (uint8_t *)((s->ctx.Rsp - 1024) & ~(uintptr_t)15);  /* below rsp: the red zone */
        if (lo < limit) lo = limit;
        st->lo = lo;
        st->hi = stack_base;
        st->ctx = context_new(&st->ctx_buf);
        if (!blob_save(&st->stack, lo, (size_t)(stack_base - lo)) || !st->ctx || !GetThreadContext(s->t->os, st->ctx)) {
            ok = false;
            break;
        }
        for (int k = 0; k < g_ntls; k++) st->elf_tls[k] = teb_tls(s->teb, g_tls_slots[k]);
        void *exe_tls = (*(void ***)(s->teb + TEB_TLS_POINTER))[_tls_index];
        st->exe_tls_copy = malloc(g_exe_tls_size ? g_exe_tls_size : 1);
        if (!st->exe_tls_copy) { ok = false; break; }
        memcpy(st->exe_tls_copy, exe_tls, g_exe_tls_size);
        st->done = s->t->done;
        st->detached = s->t->detached;
        st->safe = s->t->safe;
        st->ret = s->t->ret;
        st->cpu = lx_cpu_thread(s->t);
        g_snap.bytes += (size_t)(stack_base - lo);
        g_snap.nthreads++;
    }
    for (int i = 0; ok && i < g_snap.nthreads && g_trace != INVALID_HANDLE_VALUE; i++) {
        saved_thread *st = &g_snap.threads[i];
        uintptr_t rip = st->ctx->Rip;
        char where[96] = "";
        if (elf_module_for_addr(rip)) elf_describe_addr(rip, where, sizeof where);
        else snprintf(where, sizeof where, "%s%#llx", in_ghc(rip) ? ".ghc " : "", (unsigned long long)rip);
        trace("save: thread %lu (now %lu) safe %ld at %s rsp %llx", st->t->tid, st->t->os_tid, st->safe, where, st->ctx->Rsp);
    }
    g_snap.game_ticks = lx_clock_game_ticks();
    g_snap.cpu_process = lx_cpu_process();
    if (ok) {
        stdio_snapshot_save();
        fs_snapshot_save();
        g_snap.have = true;
    }
    else snap_free();
    resume_all(n);
    ReleaseSRWLockExclusive(&g_gate);
    if (!ok) {
        if (g_file_err == ERROR_DISK_FULL || g_file_err == ERROR_HANDLE_DISK_FULL)
            snprintf(msg, msgsz, "Couldn't save a checkpoint: the disk with the temp folder is full");
        else if (g_file_err)
            snprintf(msg, msgsz, "Couldn't save a checkpoint: writing it failed (error %lu)", g_file_err);
        else
            snprintf(msg, msgsz, "Couldn't save a checkpoint: not enough memory");
        return R_FAILED;
    }
    g_snap.file_bytes = g_fpos;
    LOGI("checkpoint: heap %.2f GB (%.0f MB written), %d other regions (%d mappings and shared memory) and %d threads (%.0f MB); %ls",
         (brk - base) / 1073741824.0, g_heap_io / 1048576.0, g_snap.nregions, nmaps, g_snap.nthreads,
         g_snap.file_bytes / 1048576.0, g_file_path);
    snprintf(msg, msgsz, "Checkpoint saved: F9 goes back to it");
    return R_SAVED;
}

/* A new Windows thread taking over a saved game thread. */
static DWORD WINAPI takeover(void *arg) {
    saved_thread *st = arg;
    uint8_t *teb = (uint8_t *)NtCurrentTeb();
    *(uintptr_t *)(teb + TEB_STACK_BASE) = st->stack_base;
    *(uintptr_t *)(teb + TEB_STACK_LIMIT) = st->stack_limit;
    *(uintptr_t *)(teb + TEB_DEALLOC_STACK) = st->dealloc;
    void **tls = *(void ***)(teb + TEB_TLS_POINTER);
    trace("takeover: thread %lu as %lu: rip %llx rsp %llx rax %llx stack %llx-%llx", st->t->tid, GetCurrentThreadId(),
          st->ctx->Rip, st->ctx->Rsp, st->ctx->Rax, st->stack_limit, st->stack_base);
    tls[_tls_index] = st->exe_tls;  /* our thread-locals: lx_thread, pthread keys, errno */
    memcpy(st->exe_tls, st->exe_tls_copy, g_exe_tls_size);  /* as they were at the save */
    for (int k = 0; k < g_ntls; k++) TlsSetValue(g_tls_slots[k], st->elf_tls[k]);
    /* The worker now suspends this thread, gives it the saved registers
     * (the kernel puts back the extended state too) and lets it go: it
     * never returns here. It spins in user mode meanwhile: a thread stopped
     * inside a system call gets its volatile registers (rax, rcx, rdx,
     * r8-r11) from the system call's return, not from the new context. */
    InterlockedExchange(&st->ready, 1);
    for (;;) YieldProcessor();
}

static int do_load(char *msg, size_t msgsz) {
    if (!TryAcquireSRWLockExclusive(&g_gate)) { snprintf(msg, msgsz, "FMOD is calling the game"); return R_RETRY; }
    int n = stop_game_threads(msg, msgsz);
    if (n < 0) { ReleaseSRWLockExclusive(&g_gate); return R_RETRY; }
    /* Each saved thread's stack must still be there, held by a stopped thread. */
    for (int i = 0; i < g_snap.nthreads; i++) {
        saved_thread *st = &g_snap.threads[i];
        int k;
        for (k = 0; k < n && g_stopped[k].t != st->t; k++) {}
        if (k == n) {
            resume_all(n);
            ReleaseSRWLockExclusive(&g_gate);
            snprintf(msg, msgsz, "Couldn't load the checkpoint: thread %lu has ended", st->t->tid);
            return R_FAILED;
        }
        uint8_t *teb = g_stopped[k].teb;
        st->stack_base = *(uintptr_t *)(teb + TEB_STACK_BASE);
        st->stack_limit = *(uintptr_t *)(teb + TEB_STACK_LIMIT);
        st->dealloc = *(uintptr_t *)(teb + TEB_DEALLOC_STACK);
        st->exe_tls = (*(void ***)(teb + TEB_TLS_POINTER))[_tls_index];
        if ((uintptr_t)st->lo < st->stack_limit || (uintptr_t)st->hi != st->stack_base) {
            resume_all(n);
            ReleaseSRWLockExclusive(&g_gate);
            snprintf(msg, msgsz, "Couldn't load the checkpoint: thread %lu's stack moved", st->t->tid);
            return R_FAILED;
        }
    }
    /* From here on there's no way back. */
    bool read_ok = heap_load(g_snap.heap_base, g_snap.heap_brk);
    uint64_t heap_read = g_heap_io;
    for (int i = 0; i < g_snap.nregions; i++) read_ok &= blob_load(&g_snap.regions[i]);
    for (int i = 0; i < g_snap.nthreads; i++) read_ok &= blob_load(&g_snap.threads[i].stack);
    if (!read_ok) LOGE("checkpoint: reading %ls failed (error %lu): the game's state is incomplete", g_file_path, g_file_err);
    /* The old Windows threads stay suspended for good: ending them would
     * free their stacks, which the new threads take over. (A suspended
     * thread doesn't take signals from the events it was waiting on.) */
    for (int i = 0; i < n; i++) {
        lx_thread *t = g_stopped[i].t;
        CloseHandle(t->os);
        t->os = NULL;
        InterlockedExchange(&t->exited, 1);
    }
    lx_clock_set_game_ticks(g_snap.game_ticks);
    lx_cpu_process_set(g_snap.cpu_process);
    stdio_snapshot_load();
    fs_snapshot_load();
    for (int i = 0; i < g_snap.nthreads; i++) {
        saved_thread *st = &g_snap.threads[i];
        lx_thread *t = st->t;
        CONTEXT *c = st->ctx;
        /* stopped inside a system call (a wait): come back as if it timed out */
        if (c->Rip >= 2 && *(const uint16_t *)(c->Rip - 2) == 0x050F) c->Rax = 0x102; /* STATUS_TIMEOUT */
        t->done = st->done;
        t->detached = st->detached;
        t->safe = st->safe;
        t->ret = st->ret;
        t->cpu_adjust = st->cpu;  /* the new Windows thread's count starts near zero */
        /* (its own stack is only used until it switches to the saved one) */
        st->ready = 0;
        t->os = CreateThread(NULL, 64 << 10, takeover, st, STACK_SIZE_PARAM_IS_A_RESERVATION, &t->os_tid);
        InterlockedExchange(&t->exited, t->os ? 0 : 1);
    }
    /* Each new thread sets up its thread block and stops; then it gets the
     * saved registers. */
    for (int i = 0; i < g_snap.nthreads; i++) {
        saved_thread *st = &g_snap.threads[i];
        HANDLE h = st->t->os;
        if (!h) continue;
        for (ULONGLONG t0 = GetTickCount64(); !st->ready && GetTickCount64() - t0 < 5000;) Sleep(1);
        SuspendThread(h);
        if (!st->ready || !SetThreadContext(h, st->ctx))
            LOGE("checkpoint: thread %lu didn't take over (%s)", st->t->tid, st->ready ? "registers" : "start");
    }
    g_result = R_LOADED;
    g_op_done = 1;
    g_carried_on = 0;
    if (g_trace != INVALID_HANDLE_VALUE) CloseHandle(CreateThread(NULL, 1 << 20, watchdog, NULL, 0, NULL));
    ReleaseSRWLockExclusive(&g_gate);
    for (int i = 0; i < g_snap.nthreads; i++)
        if (g_snap.threads[i].t->os)
            while (ResumeThread(g_snap.threads[i].t->os) > 1) {}
    SetEvent(g_done_event);
    LOGI("checkpoint: read back %.0f MB of the heap", heap_read / 1048576.0);
    return R_LOADED;
}

/* Debugging: where every thread of the process is, a few seconds after a load. */
#include <tlhelp32.h>
static volatile LONG g_carried_on;
static DWORD WINAPI watchdog(void *arg) {
    Sleep(3000);
    if (g_carried_on || g_trace == INVALID_HANDLE_VALUE) return 0;
    trace("watchdog: the game thread hasn't carried on; threads:");
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te = {sizeof te};
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
        HANDLE th = OpenThread(THREAD_ALL_ACCESS, FALSE, te.th32ThreadID);
        if (!th) continue;
        SuspendThread(th);
        CONTEXT c = {.ContextFlags = CONTEXT_FULL};
        GetThreadContext(th, &c);
        char line[400];
        int k = 0;
        const uintptr_t *sp = (const uintptr_t *)c.Rsp;
        uintptr_t addrs[8] = {c.Rip};
        int na = 1;
        for (int j = 0; j < 200 && na < 8; j++) {
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery(sp + j, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) break;
            uintptr_t v = sp[j];
            HMODULE mod;
            if (elf_module_for_addr(v) || GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)v, &mod))
                addrs[na++] = v;
        }
        k += snprintf(line + k, sizeof line - k, "  %5lu:", te.th32ThreadID);
        for (int j = 0; j < na && k < (int)sizeof line - 60; j++) {
            HMODULE mod = NULL;
            char name[MAX_PATH] = "";
            if (elf_module_for_addr(addrs[j])) {
                char d[96];
                elf_describe_addr(addrs[j], d, sizeof d);
                k += snprintf(line + k, sizeof line - k, " %s", d);
            } else if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)addrs[j], &mod)) {
                GetModuleFileNameA(mod, name, sizeof name);
                const char *b = strrchr(name, '\\');
                k += snprintf(line + k, sizeof line - k, " %s+%llx", b ? b + 1 : name, (unsigned long long)(addrs[j] - (uintptr_t)mod));
            }
        }
        ResumeThread(th);
        CloseHandle(th);
        trace("%s", line);
    }
    CloseHandle(snap);
    return 0;
}

/* Before a save (nothing changed yet): the file, and room for it. The size
 * is the memory to cover; empty pages aren't written, so it's an upper bound. */
static bool save_possible(char *msg, size_t msgsz) {
    if (!file_open()) {
        snprintf(msg, msgsz, "Couldn't create the checkpoint file in the temp folder (error %lu)", g_file_err);
        return false;
    }
    uint8_t *base, *brk;
    gh_range(&base, &brk);
    uint8_t *valid = g_heap_valid ? (g_heap_valid < brk ? g_heap_valid : brk) : base;
    uint64_t need = (uint64_t)(brk - valid) + (64ull << 20);  /* the heap image grows by this at most */
    for (int i = 0; i < elf_module_count(); i++) need += elf_module_at(i)->map_size;
    wchar_t dir[MAX_PATH + 1];
    ULARGE_INTEGER avail;
    if (GetTempPathW(ARRAY_LEN(dir), dir) && GetDiskFreeSpaceExW(dir, &avail, NULL, NULL) &&
        avail.QuadPart + g_snap.file_bytes < need) {
        snprintf(msg, msgsz, "Not enough disk space for a checkpoint: it needs up to %.1f GB free on the temp folder's drive",
                 need / 1073741824.0);
        return false;
    }
    return true;
}

static DWORD WINAPI worker(void *arg) {
    int op = (int)g_op, r = R_RETRY;
    char msg[512] = "";
    ULONGLONG t0 = GetTickCount64();
    if (op == SNAP_SAVE && !save_possible(msg, sizeof msg)) r = R_FAILED;
    while (r == R_RETRY && GetTickCount64() - t0 < 3000) {
        r = op == SNAP_SAVE ? do_save(msg, sizeof msg) : do_load(msg, sizeof msg);
        if (r == R_RETRY) Sleep(1);
    }
    if (r == R_RETRY) {
        LOGW("checkpoint: gave up: %s", msg);
        snprintf(msg, sizeof msg, "Couldn't %s right now: try again", op == SNAP_SAVE ? "save" : "load");
        r = R_FAILED;
    }
    LOGI("checkpoint: %s in %llu ms", r == R_SAVED ? "saved" : r == R_LOADED ? "loaded" : "failed", GetTickCount64() - t0);
    snprintf(g_msg, sizeof g_msg, "%s", r == R_LOADED ? "Checkpoint loaded" : msg);
    if (r != R_LOADED) {
        g_result = r;
        g_op_done = 1;
        SetEvent(g_done_event);
    }
    return 0;
}

/* The game thread, at the end of a frame. */
void snapshot_frame(void) {
    LONG op = InterlockedExchange(&g_request, 0);
    if (!op) return;
    init_once();
    if (op == SNAP_LOAD && !g_snap.have) {
        message("No checkpoint yet: F5 saves one");
        return;
    }
    fmod_pause(true);
    sdl_gl_release();  /* a load replaces this thread: the GL context must be free for the new one */
    g_op = op;
    g_op_done = 0;
    g_result = R_RETRY;
    HANDLE w = CreateThread(NULL, 1 << 20, worker, NULL, 0, NULL);
    if (w) {
        CloseHandle(w);
        lx_thread *me = lx_self();
        me->safe = 1;  /* stopping and restoring this thread anywhere in this loop is fine */
        while (!g_op_done) WaitForSingleObject(g_done_event, 100);
        me->safe = 0;
    } else {
        g_result = R_FAILED;
    }
    /* After a save this is the same thread; after a load it is a new one,
     * continuing from where the game thread was when it saved. */
    g_carried_on = 1;
    trace("game thread %lu carries on: result %d", GetCurrentThreadId(), (int)g_result);
    sdl_gl_acquire();
    trace("GL context taken");
    if (g_result == R_SAVED) {
        gl_snapshot_saved();
        fmod_snapshot_saved();
        fs_maps_saved();
        stdio_snapshot_saved();
        fs_snapshot_saved();
    } else if (g_result == R_LOADED) {
        gl_snapshot_loaded();
        fmod_snapshot_loaded();
        fs_maps_loaded();
    }
    trace("GL and FMOD done");
    g_msg_at = GetTickCount64();
    LOGI("checkpoint: %s", g_msg);
    fmod_pause(false);
    trace("back to the game");
}
