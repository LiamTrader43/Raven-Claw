/* libc: errno, memory, environment, time, process, signals, setjmp, ucontext. */
#include "lx.h"
#include "registry.h"
#include "elf.h"
#include <time.h>
#include <sys/timeb.h>
#include <intrin.h>
#include "../det.h"
#include "lxthread.h"

/* ================= errno ================= */
static __declspec(thread) int t_errno;
static __declspec(thread) int t_h_errno;
int *lx_errno_ptr(void) { return &t_errno; }
static SYSV int *sh___errno_location(void) { return &t_errno; }
static SYSV int *sh___h_errno_location(void) { return &t_h_errno; }

int lx_errno_from_crt(int e) {
    if (e <= 34) return e;  /* 1..34 match */
    switch (e) {
    case 36: return LX_EDEADLK; case 38: return LX_ENAMETOOLONG; case 39: return LX_ENOLCK;
    case 40: return LX_ENOSYS; case 41: return LX_ENOTEMPTY; case 42: return LX_EILSEQ;
    case 138: return LX_ETIMEDOUT; case 140: return LX_EAGAIN;
    default: return LX_EINVAL;
    }
}

int lx_errno_from_win32(DWORD e) {
    switch (e) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_DRIVE:
    case ERROR_BAD_NETPATH: case ERROR_BAD_PATHNAME: return LX_ENOENT;
    case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION: return LX_EACCES;
    case ERROR_FILE_EXISTS: case ERROR_ALREADY_EXISTS: return LX_EEXIST;
    case ERROR_DIR_NOT_EMPTY: return LX_ENOTEMPTY;
    case ERROR_DIRECTORY: return LX_ENOTDIR;
    case ERROR_INVALID_HANDLE: return LX_EBADF;
    case ERROR_NOT_ENOUGH_MEMORY: case ERROR_OUTOFMEMORY: return LX_ENOMEM;
    case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL: return LX_ENOSPC;
    case ERROR_BROKEN_PIPE: case ERROR_NO_DATA: return LX_EPIPE;
    case ERROR_FILENAME_EXCED_RANGE: return LX_ENAMETOOLONG;
    case ERROR_NEGATIVE_SEEK: return LX_EINVAL;
    case ERROR_TOO_MANY_OPEN_FILES: return LX_EMFILE;
    case ERROR_NOT_SUPPORTED: return LX_ENOSYS;
    case ERROR_TIMEOUT: case WAIT_TIMEOUT: return LX_ETIMEDOUT;
    default: return LX_EIO;
    }
}

int lx_errno_from_wsa(int e) {
    switch (e) {
    case WSAEWOULDBLOCK: return LX_EAGAIN;
    case WSAEINPROGRESS: return LX_EINPROGRESS;
    case WSAEALREADY: return LX_EALREADY;
    case WSAENOTSOCK: return LX_ENOTSOCK;
    case WSAEDESTADDRREQ: return LX_EDESTADDRREQ;
    case WSAEMSGSIZE: return LX_EMSGSIZE;
    case WSAEPROTOTYPE: return LX_EPROTOTYPE;
    case WSAENOPROTOOPT: return LX_ENOPROTOOPT;
    case WSAEPROTONOSUPPORT: return LX_EPROTONOSUPPORT;
    case WSAEOPNOTSUPP: return LX_EOPNOTSUPP;
    case WSAEAFNOSUPPORT: return LX_EAFNOSUPPORT;
    case WSAEADDRINUSE: return LX_EADDRINUSE;
    case WSAEADDRNOTAVAIL: return LX_EADDRNOTAVAIL;
    case WSAENETDOWN: return LX_ENETDOWN;
    case WSAENETUNREACH: return LX_ENETUNREACH;
    case WSAECONNABORTED: return LX_ECONNABORTED;
    case WSAECONNRESET: return LX_ECONNRESET;
    case WSAENOBUFS: return LX_ENOBUFS;
    case WSAEISCONN: return LX_EISCONN;
    case WSAENOTCONN: return LX_ENOTCONN;
    case WSAETIMEDOUT: return LX_ETIMEDOUT;
    case WSAECONNREFUSED: return LX_ECONNREFUSED;
    case WSAEHOSTUNREACH: return LX_EHOSTUNREACH;
    case WSAEINVAL: return LX_EINVAL;
    case WSAEBADF: return LX_EBADF;
    case WSAEACCES: return LX_EACCES;
    case WSAEINTR: return LX_EINTR;
    case WSAEMFILE: return LX_EMFILE;
    default: return LX_EIO;
    }
}

const char *lx_strerror(int e) {
    static const struct { int e; const char *s; } k[] = {
        {0, "Success"}, {LX_EPERM, "Operation not permitted"}, {LX_ENOENT, "No such file or directory"},
        {LX_EINTR, "Interrupted system call"}, {LX_EIO, "Input/output error"}, {LX_EBADF, "Bad file descriptor"},
        {LX_EAGAIN, "Resource temporarily unavailable"}, {LX_ENOMEM, "Cannot allocate memory"},
        {LX_EACCES, "Permission denied"}, {LX_EEXIST, "File exists"}, {LX_ENOTDIR, "Not a directory"},
        {LX_EISDIR, "Is a directory"}, {LX_EINVAL, "Invalid argument"}, {LX_ENOSPC, "No space left on device"},
        {LX_EPIPE, "Broken pipe"}, {LX_ERANGE, "Numerical result out of range"}, {LX_ENOSYS, "Function not implemented"},
        {LX_ENOTEMPTY, "Directory not empty"}, {LX_ETIMEDOUT, "Connection timed out"},
        {LX_ECONNREFUSED, "Connection refused"}, {LX_ECONNRESET, "Connection reset by peer"},
        {LX_EINPROGRESS, "Operation now in progress"}, {LX_ENOTCONN, "Transport endpoint is not connected"},
        {LX_ENOTTY, "Inappropriate ioctl for device"}, {LX_ENODEV, "No such device"},
    };
    for (size_t i = 0; i < ARRAY_LEN(k); i++) if (k[i].e == e) return k[i].s;
    static __declspec(thread) char buf[32];
    snprintf(buf, sizeof buf, "Unknown error %d", e);
    return buf;
}

static SYSV char *sh_strerror(int e) { return (char *)lx_strerror(e); }

/* ================= memory ================= */
/* The game's heap (gameheap.c), which a checkpoint copies whole. Everything
 * handed to the game that it may free() comes from it. */
static SYSV void *sh_malloc(size_t n) {
    void *p = gh_malloc(n);
    if (!p) lx_errno = LX_ENOMEM;
    return p;
}
static SYSV void sh_free(void *p) {
    if (!p) return;
    if (gh_owns(p)) gh_free(p);
    else {
        static int told;
        if (told++ < 3) {
            char where[256];
            elf_describe_addr((uintptr_t)__builtin_return_address(0), where, sizeof where);
            LOGW("free(%p) from %s: not from the game's heap, ignored", p, where);
        }
    }
}
static SYSV void *sh_calloc(size_t a, size_t b) {
    size_t n = a * b;
    if (b && n / b != a) { lx_errno = LX_ENOMEM; return NULL; }
    void *p = gh_calloc(a, b);
    if (!p) lx_errno = LX_ENOMEM;
    return p;
}
static SYSV void *sh_realloc(void *p, size_t n) {
    if (!p) return sh_malloc(n);
    if (!n) { sh_free(p); return NULL; }
    void *q = gh_realloc(p, n);
    if (!q) lx_errno = LX_ENOMEM;
    return q;
}
static SYSV void *sh_aligned_alloc(size_t align, size_t n) { return gh_memalign(align, n); }
static SYSV void *sh_memalign(size_t align, size_t n) { return gh_memalign(align, n); }
static SYSV int sh_posix_memalign(void **out, size_t align, size_t n) {
    void *p = gh_memalign(align, n);
    if (!p) return LX_ENOMEM;
    *out = p;
    return 0;
}
static SYSV size_t sh_malloc_usable_size(void *p) { return p ? gh_usable_size(p) : 0; }

/* ================= environment ================= */
char **g_lx_environ;
static size_t g_env_n, g_env_cap;
static SRWLOCK g_env_lock = SRWLOCK_INIT;

static void env_put(const char *kv) {
    size_t klen = strcspn(kv, "=");
    for (size_t i = 0; i < g_env_n; i++) {
        if (!strncmp(g_lx_environ[i], kv, klen) && g_lx_environ[i][klen] == '=') {
            g_lx_environ[i] = _strdup(kv);
            return;
        }
    }
    if (g_env_n + 2 > g_env_cap) {
        g_env_cap = g_env_cap ? g_env_cap * 2 : 32;
        g_lx_environ = realloc(g_lx_environ, g_env_cap * sizeof *g_lx_environ);
    }
    g_lx_environ[g_env_n++] = _strdup(kv);
    g_lx_environ[g_env_n] = NULL;
}

void lx_env_init(void) {
    /* A clean cabinet-like environment, not the Windows one. */
    env_put("PATH=/usr/local/bin:/bin:/usr/X11R6/bin:/usr/sbin:/sbin:/usr/bin");
    env_put("HOME=/home/pmlinux64");
    env_put("USER=pmlinux64");
    env_put("DISPLAY=:0");
    env_put("LANG=C");
    env_put("PWD=/pm/g7/halo");
    env_put("SHELL=/bin/sh");
}

static SYSV char *sh_getenv(const char *name) {
    size_t n = strlen(name);
    char *r = NULL;
    AcquireSRWLockShared(&g_env_lock);
    for (size_t i = 0; i < g_env_n; i++)
        if (!strncmp(g_lx_environ[i], name, n) && g_lx_environ[i][n] == '=') { r = g_lx_environ[i] + n + 1; break; }
    ReleaseSRWLockShared(&g_env_lock);
    LOGT("getenv(%s) = %s", name, r ? r : "(null)");
    return r;
}

static SYSV int sh_setenv(const char *name, const char *value, int overwrite) {
    if (!overwrite && sh_getenv(name)) return 0;
    size_t n = strlen(name) + strlen(value) + 2;
    char *kv = malloc(n);
    snprintf(kv, n, "%s=%s", name, value);
    AcquireSRWLockExclusive(&g_env_lock);
    env_put(kv);
    ReleaseSRWLockExclusive(&g_env_lock);
    free(kv);
    return 0;
}

static SYSV int sh_unsetenv(const char *name) {
    size_t n = strlen(name);
    AcquireSRWLockExclusive(&g_env_lock);
    for (size_t i = 0; i < g_env_n; i++) {
        if (!strncmp(g_lx_environ[i], name, n) && g_lx_environ[i][n] == '=') {
            memmove(&g_lx_environ[i], &g_lx_environ[i + 1], (g_env_n - i) * sizeof(char *));
            g_env_n--;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_env_lock);
    return 0;
}

/* ================= time ================= */
/* While the settings overlay pauses the game, the game's wall and monotonic
 * clocks stand still, and afterwards they run behind the real ones by the
 * time spent paused, so the game never sees the pause as one long frame.
 * `lag` is that difference in QueryPerformanceCounter ticks. */
static SRWLOCK g_clock_lock = SRWLOCK_INIT;
static int64_t g_paused_total, g_paused_since;

static int64_t qpc_freq(void) {
    static LARGE_INTEGER freq;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    return freq.QuadPart;
}

static int64_t qpc_now(void) {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return c.QuadPart;
}

static int64_t clock_lag(int64_t now) {
    AcquireSRWLockShared(&g_clock_lock);
    int64_t lag = g_paused_total + (g_paused_since ? now - g_paused_since : 0);
    ReleaseSRWLockShared(&g_clock_lock);
    return lag;
}

void lx_clock_pause(bool on) {
    int64_t now = qpc_now();
    AcquireSRWLockExclusive(&g_clock_lock);
    if (on && !g_paused_since) g_paused_since = now ? now : 1;
    else if (!on && g_paused_since) {
        g_paused_total += now - g_paused_since;
        g_paused_since = 0;
    }
    ReleaseSRWLockExclusive(&g_clock_lock);
}

/* Checkpoints: the game's monotonic clock now (in QPC ticks), and setting
 * the lag so that it reads `game_now` again (a load puts the game back in
 * time: it must not see the time between the save and the load). */
int64_t lx_clock_game_ticks(void) {
    int64_t now = qpc_now();
    return now - clock_lag(now);
}
void lx_clock_set_game_ticks(int64_t game_now) {
    int64_t now = qpc_now();
    AcquireSRWLockExclusive(&g_clock_lock);
    int64_t paused = g_paused_since ? now - g_paused_since : 0;
    g_paused_total = now - game_now - paused;
    ReleaseSRWLockExclusive(&g_clock_lock);
}

int64_t lx_realtime_ns(void) {
    if (g_det) return DET_EPOCH_NS + det_time_ns();
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    int64_t lag = clock_lag(qpc_now());
    int64_t f = qpc_freq();
    int64_t lag_ns = lag / f * 1000000000LL + lag % f * 1000000000LL / f;
    return ft_to_unix_sec(ft) * 1000000000LL + ft_to_unix_nsec(ft) - lag_ns;
}

/* Deterministic test mode: the game's time is the frame number (det.c). */
static void now_timespec(lx_timespec *ts) {
    int64_t ns = g_det ? DET_EPOCH_NS + det_time_ns() : lx_realtime_ns();
    ts->tv_sec = ns / 1000000000LL;
    ts->tv_nsec = ns % 1000000000LL;
}

static void mono_timespec(lx_timespec *ts) {
    if (g_det) {
        int64_t ns = DET_MONO_NS + det_time_ns();
        ts->tv_sec = ns / 1000000000LL;
        ts->tv_nsec = ns % 1000000000LL;
        return;
    }
    int64_t f = qpc_freq(), now = qpc_now();
    int64_t c = now - clock_lag(now);
    ts->tv_sec = c / f;
    ts->tv_nsec = (int64_t)((c % f) * 1000000000LL / f);
}

/* Deterministic test mode diagnostics: a caller that keeps reading the
 * clock (or sleeping) while no new frame comes is waiting for time that only
 * frames advance. Each such caller is logged once. */
static void det_note(void *ret, void **slot, const char *what) {
    static SRWLOCK lock = SRWLOCK_INIT;
    static uint64_t frame = ~0ull;
    static struct { void *ret; const char *what; uint32_t n; bool told; } t[32];
    AcquireSRWLockExclusive(&lock);
    uint64_t f = (uint64_t)det_time_ns();
    if (f != frame) {
        frame = f;
        for (int i = 0; i < 32; i++) t[i].n = 0;
    }
    int i;
    for (i = 0; i < 32 && t[i].ret && (t[i].ret != ret || t[i].what != what); i++) {}
    if (i < 32) {
        if (!t[i].ret) { t[i].ret = ret; t[i].what = what; }
        if (++t[i].n == 20000 && !t[i].told) {
            t[i].told = true;
            char desc[256];
            elf_describe_addr((uintptr_t)ret, desc, sizeof desc);
            LOGW("det: %s called 20000 times on frame %llu from %s (thread %lu)", what, (unsigned long long)f, desc, GetCurrentThreadId());
            /* the callers above it: game code addresses on the stack */
            int shown = 0;
            for (int k = 1; k < 96 && shown < 8; k++) {
                uintptr_t v = (uintptr_t)slot[k];
                if (v >= 0x400000 && v < 0x1137590 && elf_module_for_addr(v)) {
                    elf_describe_addr(v, desc, sizeof desc);
                    LOGW("det:   stack+%d %s", k * 8, desc);
                    shown++;
                }
            }
        }
    }
    ReleaseSRWLockExclusive(&lock);
}
#define DET_NOTE(what) do { if (g_det) det_note(__builtin_return_address(0), (void **)_AddressOfReturnAddress(), what); } while (0)

static SYSV int64_t sh_time(int64_t *t) {
    DET_NOTE("time");
    lx_timespec ts;
    now_timespec(&ts);
    if (t) *t = ts.tv_sec;
    return ts.tv_sec;
}

static SYSV int sh_gettimeofday(lx_timeval *tv, void *tz) {
    DET_NOTE("gettimeofday");
    det_polled();
    lx_timespec ts;
    now_timespec(&ts);
    if (tv) { tv->tv_sec = ts.tv_sec; tv->tv_usec = ts.tv_nsec / 1000; }
    if (tz) memset(tz, 0, 8);
    return 0;
}

static SYSV int sh_settimeofday(const lx_timeval *tv, const void *tz) { return lx_fail(LX_EPERM); }

/* CPU-time clocks: a checkpoint load must not let them jump, and a thread
 * moved onto a new Windows thread starts that one's count from zero. */
static int64_t g_cpu_proc_adjust;
int64_t lx_cpu_thread(lx_thread *t) {
    FILETIME c, e, k, u;
    if (!t->os || !GetThreadTimes(t->os, &c, &e, &k, &u)) return t->cpu_adjust;
    return (int64_t)(ft_to_u64(k) + ft_to_u64(u)) + t->cpu_adjust;
}
int64_t lx_cpu_process(void) {
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    return (int64_t)(ft_to_u64(k) + ft_to_u64(u)) + g_cpu_proc_adjust;
}
void lx_cpu_process_set(int64_t v) { g_cpu_proc_adjust += v - lx_cpu_process(); }

static SYSV int sh_clock_gettime(int clk, lx_timespec *ts) {
    DET_NOTE("clock_gettime");
    det_polled();
    switch (clk) {
    case 0: case 5: /* REALTIME(_COARSE) */
        now_timespec(ts);
        return 0;
    case 1: case 4: case 6: case 7: /* MONOTONIC, _RAW, _COARSE, BOOTTIME */
        mono_timespec(ts);
        return 0;
    case 2: case 3: { /* PROCESS/THREAD CPU time */
        int64_t t = clk == 2 ? lx_cpu_process() : lx_cpu_thread(lx_self());
        if (t < 0) t = 0;
        ts->tv_sec = t / 10000000;
        ts->tv_nsec = (t % 10000000) * 100;
        return 0;
    }
    default:
        return lx_fail(LX_EINVAL);
    }
}

static SYSV int sh_clock_getres(int clk, lx_timespec *ts) {
    if (ts) { ts->tv_sec = 0; ts->tv_nsec = clk == 0 ? 100 : 1; }
    return 0;
}

static SYSV int sh_timespec_get(lx_timespec *ts, int base) {
    if (base != 1) return 0;
    now_timespec(ts);
    return base;
}

static SYSV int64_t sh_clock(void) {
    /* Linux CLOCKS_PER_SEC is 1,000,000 (process CPU time). */
    lx_timespec ts;
    sh_clock_gettime(2, &ts);
    return ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

/* High-resolution sleep: waitable timer, falling back to Sleep. */
static void sleep_ns(int64_t ns) {
    det_slept(ns);
    if (ns <= 0) { SwitchToThread(); return; }
    static __declspec(thread) HANDLE timer;
    if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    lx_safe_begin();  /* a checkpoint may stop and restore this thread while it sleeps */
    if (timer) {
        LARGE_INTEGER due = {.QuadPart = -(ns / 100 ? ns / 100 : 1)};
        if (SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) {
            WaitForSingleObject(timer, INFINITE);
            lx_safe_end();
            return;
        }
    }
    Sleep((DWORD)((ns + 999999) / 1000000));
    lx_safe_end();
}

static SYSV int sh_nanosleep(const lx_timespec *req, lx_timespec *rem) {
    DET_NOTE("nanosleep");
    sleep_ns(req->tv_sec * 1000000000LL + req->tv_nsec);
    if (rem) rem->tv_sec = rem->tv_nsec = 0;
    return 0;
}
static SYSV int sh_usleep(uint32_t us) { DET_NOTE("usleep"); sleep_ns((int64_t)us * 1000); return 0; }
static SYSV unsigned sh_sleep(unsigned s) { sleep_ns((int64_t)s * 1000000000LL); return 0; }

/* struct tm: Linux adds tm_gmtoff (long) and tm_zone (char*) after the 9 ints. */
typedef struct {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
    int pad;
    int64_t tm_gmtoff;
    const char *tm_zone;
} lx_tm;
_Static_assert(sizeof(lx_tm) == 56, "lx_tm layout");

static void tm_from_ms(lx_tm *o, const struct tm *t, int64_t gmtoff, const char *zone) {
    o->tm_sec = t->tm_sec; o->tm_min = t->tm_min; o->tm_hour = t->tm_hour;
    o->tm_mday = t->tm_mday; o->tm_mon = t->tm_mon; o->tm_year = t->tm_year;
    o->tm_wday = t->tm_wday; o->tm_yday = t->tm_yday; o->tm_isdst = t->tm_isdst;
    o->pad = 0; o->tm_gmtoff = gmtoff; o->tm_zone = zone;
}
static void tm_to_ms(struct tm *t, const lx_tm *i) {
    t->tm_sec = i->tm_sec; t->tm_min = i->tm_min; t->tm_hour = i->tm_hour;
    t->tm_mday = i->tm_mday; t->tm_mon = i->tm_mon; t->tm_year = i->tm_year;
    t->tm_wday = i->tm_wday; t->tm_yday = i->tm_yday; t->tm_isdst = i->tm_isdst;
}

static SYSV lx_tm *sh_gmtime_r(const int64_t *t, lx_tm *out) {
    struct tm m;
    if (_gmtime64_s(&m, t)) return NULL;
    tm_from_ms(out, &m, 0, "GMT");
    return out;
}
static SYSV lx_tm *sh_localtime_r(const int64_t *t, lx_tm *out) {
    struct tm m;
    if (_localtime64_s(&m, t)) return NULL;
    long tz = 0;
    _get_timezone(&tz);
    tm_from_ms(out, &m, -(int64_t)tz + (m.tm_isdst > 0 ? 3600 : 0), _tzname[m.tm_isdst > 0]);
    return out;
}
static SYSV lx_tm *sh_gmtime(const int64_t *t) { static __declspec(thread) lx_tm r; return sh_gmtime_r(t, &r); }
static SYSV lx_tm *sh_localtime(const int64_t *t) { static __declspec(thread) lx_tm r; return sh_localtime_r(t, &r); }
static SYSV int64_t sh_mktime(lx_tm *i) {
    struct tm m;
    tm_to_ms(&m, i);
    int64_t r = _mktime64(&m);
    lx_tm o;
    tm_from_ms(&o, &m, i->tm_gmtoff, i->tm_zone);
    *i = o;
    return r;
}
static SYSV size_t sh_strftime(char *s, size_t max, const char *fmt, const lx_tm *i) {
    struct tm m;
    tm_to_ms(&m, i);
    return strftime(s, max, fmt, &m);
}
static SYSV char *sh_asctime_r(const lx_tm *i, char *buf) {
    struct tm m;
    tm_to_ms(&m, i);
    asctime_s(buf, 26, &m);
    return buf;
}
static SYSV void sh_tzset(void) { _tzset(); }

/* ================= process info ================= */
static SYSV int sh_getpid(void) { return (int)GetCurrentProcessId(); }
static SYSV int sh_getppid(void) { return 1; }
static SYSV unsigned sh_getuid(void) { return 1000; }
static SYSV unsigned sh_geteuid(void) { return 1000; }
static SYSV unsigned sh_getgid(void) { return 1000; }
static SYSV int sh_getlogin_r(char *buf, size_t n) { snprintf(buf, n, "pmlinux64"); return 0; }

typedef struct {
    char *pw_name, *pw_passwd;
    unsigned pw_uid, pw_gid;
    char *pw_gecos, *pw_dir, *pw_shell;
} lx_passwd;
static lx_passwd g_pw = {"pmlinux64", "x", 1000, 1000, "pmlinux64", "/home/pmlinux64", "/bin/sh"};
static SYSV lx_passwd *sh_getpwuid(unsigned uid) { return &g_pw; }
static SYSV int sh_getpwuid_r(unsigned uid, lx_passwd *pw, char *buf, size_t n, lx_passwd **res) {
    *pw = g_pw;
    *res = pw;
    return 0;
}

static SYSV int sh_gethostname(char *name, size_t len) {
    snprintf(name, len, "pmlinux64");
    return 0;
}

typedef struct { char sysname[65], nodename[65], release[65], version[65], machine[65], domainname[65]; } lx_utsname;
static SYSV int sh_uname(lx_utsname *u) {
    memset(u, 0, sizeof *u);
    strcpy(u->sysname, "Linux");
    strcpy(u->nodename, "pmlinux64");
    strcpy(u->release, "4.15.0-generic");
    strcpy(u->version, "#1 SMP");
    strcpy(u->machine, "x86_64");
    strcpy(u->domainname, "(none)");
    return 0;
}

static SYSV lx_long sh_sysconf(int name) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    switch (name) {
    case 2: return 100;                               /* _SC_CLK_TCK */
    case 4: return LX_MAX_FDS;                        /* _SC_OPEN_MAX */
    case 30: return 4096;                             /* _SC_PAGESIZE */
    case 83: case 84: return si.dwNumberOfProcessors; /* _SC_NPROCESSORS_CONF/ONLN */
    case 85: case 86: {                               /* _SC_PHYS_PAGES / _SC_AVPHYS_PAGES */
        MEMORYSTATUSEX ms = {sizeof ms};
        GlobalMemoryStatusEx(&ms);
        return (lx_long)((name == 85 ? ms.ullTotalPhys : ms.ullAvailPhys) / 4096);
    }
    default:
        LOGD("sysconf(%d) unknown", name);
        return lx_fail(LX_EINVAL);
    }
}

static SYSV int sh_sched_getaffinity(int pid, size_t sz, uint8_t *mask) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    memset(mask, 0, sz);
    for (DWORD i = 0; i < si.dwNumberOfProcessors && i / 8 < sz; i++) mask[i / 8] |= 1 << (i % 8);
    return 0;
}
static SYSV int sh_sched_setaffinity(int pid, size_t sz, const uint8_t *mask) { return 0; }
static SYSV int sh_sched_yield(void) { SwitchToThread(); return 0; }
static SYSV int sh_setpriority(int which, int who, int prio) { return 0; }
static SYSV int sh_nice(int inc) { return 0; }
static SYSV int sh_setrlimit(int res, const void *rl) { return 0; }
static SYSV int sh_prctl(int op, uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
    if (op == 15 /* PR_SET_NAME */) LOGD("prctl(PR_SET_NAME, %s)", (const char *)a);
    return 0;
}
static SYSV lx_long sh_ptrace(int req, int pid, void *addr, void *data) {
    /* Anti-debugger probe (PTRACE_TRACEME): report "not being traced". */
    return 0;
}
static SYSV char *sh_setlocale(int cat, const char *loc) { return "C"; }

/* ================= exit / atexit ================= */
typedef struct { SYSV void (*fn)(void *); void *arg; void *dso; } exit_handler;
static exit_handler g_exit_handlers[256];
static int g_nexit;
static SRWLOCK g_exit_lock = SRWLOCK_INIT;

static SYSV int sh___cxa_atexit(SYSV void (*fn)(void *), void *arg, void *dso) {
    AcquireSRWLockExclusive(&g_exit_lock);
    int ok = g_nexit < (int)ARRAY_LEN(g_exit_handlers);
    if (ok) g_exit_handlers[g_nexit++] = (exit_handler){fn, arg, dso};
    ReleaseSRWLockExclusive(&g_exit_lock);
    return ok ? 0 : -1;
}
static SYSV void sh___cxa_finalize(void *dso) {}

void lx_run_exit_handlers(void) {
    for (;;) {
        AcquireSRWLockExclusive(&g_exit_lock);
        exit_handler h = g_nexit ? g_exit_handlers[--g_nexit] : (exit_handler){0};
        ReleaseSRWLockExclusive(&g_exit_lock);
        if (!h.fn) break;
        h.fn(h.arg);
    }
}

SYSV void sh_exit(int code) {
    LOGI("game called exit(%d)", code);
    static volatile LONG exiting;
    if (InterlockedExchange(&exiting, 1) == 0) lx_run_exit_handlers();
    fflush(NULL);
    ExitProcess((UINT)code);
}
static SYSV void sh__exit(int code) {
    LOGI("game called _exit(%d)", code);
    fflush(NULL);
    TerminateProcess(GetCurrentProcess(), (UINT)code);
}
static SYSV void sh_abort(void) { fatal("game called abort()"); }
static SYSV void sh___assert_fail(const char *expr, const char *file, unsigned line, const char *fn) {
    fatal("assertion failed: %s (%s:%u, %s)", expr, file, line, fn);
}
static SYSV void sh___stack_chk_fail(void) { fatal("stack smashing detected (__stack_chk_fail)"); }
static SYSV void sh___chk_fail(void) { fatal("buffer overflow detected (__chk_fail)"); }

/* ================= child processes (not supported) ================= */
static SYSV int sh_fork(void) { STUB_ONCE("fork"); return lx_fail(LX_EAGAIN); }
static SYSV int sh_execlp(const char *f, ...) { STUB_ONCE("execlp(%s)", f); return lx_fail(LX_ENOENT); }
static SYSV int sh_waitpid(int pid, int *st, int opt) { return lx_fail(LX_ECHILD); }
static SYSV int sh_system(const char *cmd) {
    LOGI("system(\"%s\") ignored", cmd ? cmd : "");
    return cmd ? 0 : 1;
}
static SYSV int sh_kill(int pid, int sig) {
    if (sig == 0) return 0;
    LOGW("kill(%d, %d) ignored", pid, sig);
    return 0;
}

/* ================= signals (recorded, never delivered) ================= */
static SYSV void *sh_signal(int sig, void *h) { return NULL; }
static SYSV int sh_sigaction(int sig, const void *act, void *old) {
    if (old) memset(old, 0, 152);
    return 0;
}
static SYSV int sh_sigemptyset(uint64_t *set) { memset(set, 0, 128); return 0; }
static SYSV int sh_sigfillset(uint64_t *set) { memset(set, 0xFF, 128); return 0; }
static SYSV int sh_sigaddset(uint64_t *set, int s) { if (s < 1 || s > 64) return lx_fail(LX_EINVAL); set[0] |= 1ull << (s - 1); return 0; }
static SYSV int sh_sigdelset(uint64_t *set, int s) { if (s < 1 || s > 64) return lx_fail(LX_EINVAL); set[0] &= ~(1ull << (s - 1)); return 0; }
static SYSV int sh_sigqueue(int pid, int sig, void *val) { return 0; }
static SYSV int sh___libc_current_sigrtmin(void) { return 34; }

/* ================= misc ================= */
static SYSV lx_long sh_syscall(lx_long n, lx_long a, lx_long b, lx_long c, lx_long d, lx_long e) {
    switch (n) {
    case 186: return (lx_long)lx_gettid();  /* SYS_gettid */
    case 39: return (lx_long)GetCurrentProcessId();  /* SYS_getpid */
    default:
        LOGW("syscall(%lld) not supported", n);
        return lx_fail(LX_ENOSYS);
    }
}

static SYSV int sh_backtrace(void **buf, int n) { return 0; }
static SYSV char **sh_backtrace_symbols(void *const *buf, int n) { return gh_calloc(n ? n : 1, sizeof(char *)); }

static SYSV unsigned sh_gnu_dev_major(uint64_t d) { return (unsigned)(((d >> 32) & 0xfffff000) | ((d >> 8) & 0xfff)); }
static SYSV unsigned sh_gnu_dev_minor(uint64_t d) { return (unsigned)(((d >> 12) & 0xffffff00) | (d & 0xff)); }
static SYSV uint64_t sh_gnu_dev_makedev(unsigned ma, unsigned mi) {
    return ((uint64_t)(ma & 0xfffff000) << 32) | ((ma & 0xfff) << 8) | ((uint64_t)(mi & 0xffffff00) << 12) | (mi & 0xff);
}

/* glibc's TYPE_3 additive-feedback rand(), so RAND_MAX = 2^31-1 matches. */
static int32_t g_rtab[34 + 310];
static int g_rinit, g_ri;
static SRWLOCK g_rand_lock = SRWLOCK_INIT;
static void rand_seed(unsigned seed) {
    int32_t *r = g_rtab;
    r[0] = (int32_t)(seed ? seed : 1);
    for (int i = 1; i < 31; i++) {
        int64_t hi = r[i - 1] / 127773, lo = r[i - 1] % 127773;
        int64_t word = 16807 * lo - 2836 * hi;
        if (word < 0) word += 2147483647;
        r[i] = (int32_t)word;
    }
    for (int i = 31; i < 34; i++) r[i] = r[i - 31];
    g_ri = 34;
    for (int i = 0; i < 310; i++) {  /* discard first 310 outputs */
        r[(g_ri) % 344] = r[(g_ri - 31) % 344] + r[(g_ri - 3) % 344];
        g_ri++;
    }
    g_rinit = 1;
}
static SYSV void sh_srand(unsigned s) { AcquireSRWLockExclusive(&g_rand_lock); rand_seed(s); ReleaseSRWLockExclusive(&g_rand_lock); }
static SYSV int sh_rand(void) {
    AcquireSRWLockExclusive(&g_rand_lock);
    if (!g_rinit) rand_seed(1);
    int32_t v = g_rtab[(g_ri - 31) % 344] + g_rtab[(g_ri - 3) % 344];
    g_rtab[g_ri % 344] = v;
    g_ri++;
    if (g_ri >= 344 * 1000) g_ri = g_ri % 344 + 344;
    ReleaseSRWLockExclusive(&g_rand_lock);
    return (int)((uint32_t)v >> 1);
}
static SYSV int sh_rand_r(unsigned *seed) {
    unsigned next = *seed;
    int result;
    next *= 1103515245; next += 12345; result = (unsigned)(next / 65536) % 2048;
    next *= 1103515245; next += 12345; result <<= 10; result ^= (unsigned)(next / 65536) % 1024;
    next *= 1103515245; next += 12345; result <<= 10; result ^= (unsigned)(next / 65536) % 1024;
    *seed = next;
    return result;
}

/* ================= setjmp / longjmp =================
 * jmp_buf (x86-64): rbx, rbp, r12, r13, r14, r15, rsp, rip. We own both
 * sides, so glibc's pointer mangling is unnecessary. */
NAKED SYSV int sh__setjmp(void *env) {
    __asm__ volatile(
        "movq %%rbx, 0x00(%%rdi)\n\t"
        "movq %%rbp, 0x08(%%rdi)\n\t"
        "movq %%r12, 0x10(%%rdi)\n\t"
        "movq %%r13, 0x18(%%rdi)\n\t"
        "movq %%r14, 0x20(%%rdi)\n\t"
        "movq %%r15, 0x28(%%rdi)\n\t"
        "leaq 8(%%rsp), %%rdx\n\t"
        "movq %%rdx, 0x30(%%rdi)\n\t"
        "movq (%%rsp), %%rdx\n\t"
        "movq %%rdx, 0x38(%%rdi)\n\t"
        "xorl %%eax, %%eax\n\t"
        "ret" ::: "memory");
}

NAKED SYSV void sh_longjmp(void *env, int val) {
    __asm__ volatile(
        "movl %%esi, %%eax\n\t"
        "testl %%eax, %%eax\n\t"
        "jnz 1f\n\t"
        "incl %%eax\n"
        "1:\n\t"
        "movq 0x00(%%rdi), %%rbx\n\t"
        "movq 0x08(%%rdi), %%rbp\n\t"
        "movq 0x10(%%rdi), %%r12\n\t"
        "movq 0x18(%%rdi), %%r13\n\t"
        "movq 0x20(%%rdi), %%r14\n\t"
        "movq 0x28(%%rdi), %%r15\n\t"
        "movq 0x30(%%rdi), %%rsp\n\t"
        "jmpq *0x38(%%rdi)" ::: "memory");
}

/* ================= ucontext =================
 * Only our own get/make/swapcontext touch these, so we store state in the
 * uc_mcontext area (offset 40) using our own layout:
 *   +0 rbx +8 rbp +16 r12 +24 r13 +32 r14 +40 r15 +48 rsp +56 rip
 *   +64 rdi +72 rsi +80 rdx +88 rcx +96 r8 +104 r9 +112 mxcsr/fpucw
 * uc_link is at offset 8; uc_stack {ss_sp @16, ss_flags @24, ss_size @32}. */
NAKED SYSV int sh_getcontext(void *ucp) {
    __asm__ volatile(
        "movq %%rbx, 40(%%rdi)\n\t"
        "movq %%rbp, 48(%%rdi)\n\t"
        "movq %%r12, 56(%%rdi)\n\t"
        "movq %%r13, 64(%%rdi)\n\t"
        "movq %%r14, 72(%%rdi)\n\t"
        "movq %%r15, 80(%%rdi)\n\t"
        "leaq 8(%%rsp), %%rdx\n\t"
        "movq %%rdx, 88(%%rdi)\n\t"
        "movq (%%rsp), %%rdx\n\t"
        "movq %%rdx, 96(%%rdi)\n\t"
        "stmxcsr 152(%%rdi)\n\t"
        "fnstcw  156(%%rdi)\n\t"
        "xorl %%eax, %%eax\n\t"
        "ret" ::: "memory");
}

/* Load context in rdi; never returns. */
__attribute__((used)) NAKED static SYSV void ctx_load(void *ucp) {
    __asm__ volatile(
        "movq 40(%%rdi), %%rbx\n\t"
        "movq 48(%%rdi), %%rbp\n\t"
        "movq 56(%%rdi), %%r12\n\t"
        "movq 64(%%rdi), %%r13\n\t"
        "movq 72(%%rdi), %%r14\n\t"
        "movq 80(%%rdi), %%r15\n\t"
        "movq 88(%%rdi), %%rsp\n\t"
        "ldmxcsr 152(%%rdi)\n\t"
        "fldcw   156(%%rdi)\n\t"
        "pushq 96(%%rdi)\n\t"           /* rip */
        "movq 112(%%rdi), %%rsi\n\t"
        "movq 120(%%rdi), %%rdx\n\t"
        "movq 128(%%rdi), %%rcx\n\t"
        "movq 136(%%rdi), %%r8\n\t"
        "movq 144(%%rdi), %%r9\n\t"
        "movq 104(%%rdi), %%rdi\n\t"
        "xorl %%eax, %%eax\n\t"
        "ret" ::: "memory");
}

NAKED SYSV int sh_setcontext(const void *ucp) {
    __asm__ volatile("jmp ctx_load" ::: "memory");
}

NAKED SYSV int sh_swapcontext(void *oucp, const void *ucp) {
    __asm__ volatile(
        "movq %%rbx, 40(%%rdi)\n\t"
        "movq %%rbp, 48(%%rdi)\n\t"
        "movq %%r12, 56(%%rdi)\n\t"
        "movq %%r13, 64(%%rdi)\n\t"
        "movq %%r14, 72(%%rdi)\n\t"
        "movq %%r15, 80(%%rdi)\n\t"
        "leaq 8(%%rsp), %%rdx\n\t"
        "movq %%rdx, 88(%%rdi)\n\t"
        "movq (%%rsp), %%rdx\n\t"
        "movq %%rdx, 96(%%rdi)\n\t"
        "stmxcsr 152(%%rdi)\n\t"
        "fnstcw  156(%%rdi)\n\t"
        "movq %%rsi, %%rdi\n\t"
        "jmp ctx_load" ::: "memory");
}

/* Where a makecontext() function returns to: resume uc_link (kept in rbx). */
NAKED static SYSV void ctx_trampoline(void) {
    __asm__ volatile(
        "testq %%rbx, %%rbx\n\t"
        "jz 1f\n\t"
        "movq %%rbx, %%rdi\n\t"
        "jmp ctx_load\n"
        "1:\n\t"
        "xorl %%edi, %%edi\n\t"
        "andq $-16, %%rsp\n\t"
        "call sh_exit" ::: "memory");
}

__attribute__((used)) static SYSV void makecontext_impl(sysv_va *ap) {
    uint8_t *ucp = va_ptr(ap);
    uint64_t fn = va_gp(ap);
    int argc = va_int(ap);
    uint8_t *sp = *(uint8_t **)(ucp + 16);
    size_t ss = *(size_t *)(ucp + 32);
    uint64_t top = ((uint64_t)(sp + ss)) & ~15ull;
    top -= 8;
    *(uint64_t *)top = (uint64_t)(void *)ctx_trampoline;
    uint64_t *regs = (uint64_t *)(ucp + 40);
    memset(regs, 0, 15 * 8);
    regs[0] = *(uint64_t *)(ucp + 8);  /* rbx = uc_link */
    regs[6] = top;                    /* rsp */
    regs[7] = fn;                     /* rip */
    for (int i = 0; i < argc && i < 6; i++) regs[8 + i] = va_gp(ap);
    if (argc > 6) LOGW("makecontext with %d args; only 6 supported", argc);
    *(uint32_t *)(ucp + 152) = 0x1F80;  /* default MXCSR */
    *(uint16_t *)(ucp + 156) = 0x037F;  /* default x87 control word */
}
SYSV_VARIADIC(sh_makecontext, makecontext_impl)

/* glibc printf extensions (libquadmath registers %Q at load time; failure
 * just means quadmath values aren't printable through printf). */
static SYSV int sh_register_printf_type(void *fn) { return -1; }
static SYSV int sh_register_printf_modifier(const void *s) { return -1; }
static SYSV int sh_register_printf_specifier(int spec, void *fn, void *arginfo) { return -1; }

static const shim_entry k_misc[] = {
    SHIM(register_printf_type), SHIM(register_printf_modifier), SHIM(register_printf_specifier),
    SHIM(__errno_location), SHIM(__h_errno_location), SHIM(strerror),
    SHIM(malloc), SHIM(free), SHIM(calloc), SHIM(realloc), SHIM(aligned_alloc), SHIM(memalign),
    SHIM(posix_memalign), SHIM(malloc_usable_size),
    SHIM(getenv), SHIM_AS("secure_getenv", sh_getenv), SHIM(setenv), SHIM(unsetenv),
    SHIM(time), SHIM(gettimeofday), SHIM(settimeofday), SHIM(clock_gettime), SHIM(clock_getres),
    SHIM(timespec_get), SHIM(clock), SHIM(nanosleep), SHIM(usleep), SHIM(sleep),
    SHIM(gmtime_r), SHIM(localtime_r), SHIM(gmtime), SHIM(localtime), SHIM(mktime), SHIM(strftime),
    SHIM(asctime_r), SHIM(tzset),
    SHIM(getpid), SHIM(getppid), SHIM(getuid), SHIM(geteuid), SHIM(getgid), SHIM(getlogin_r),
    SHIM(getpwuid), SHIM(getpwuid_r), SHIM(gethostname), SHIM(uname), SHIM(sysconf),
    SHIM(sched_getaffinity), SHIM(sched_setaffinity), SHIM(sched_yield), SHIM(setpriority), SHIM(nice),
    SHIM(setrlimit), SHIM(prctl), SHIM(ptrace), SHIM(setlocale),
    SHIM(__cxa_atexit), SHIM(__cxa_finalize), SHIM(exit), SHIM(_exit), SHIM(abort), SHIM(__assert_fail),
    SHIM(__stack_chk_fail), SHIM(__chk_fail),
    SHIM(fork), SHIM(execlp), SHIM(waitpid), SHIM(system), SHIM(kill),
    SHIM(signal), SHIM(sigaction), SHIM(sigemptyset), SHIM(sigfillset), SHIM(sigaddset), SHIM(sigdelset),
    SHIM(sigqueue), SHIM(__libc_current_sigrtmin),
    SHIM(syscall), SHIM(backtrace), SHIM(backtrace_symbols),
    SHIM(gnu_dev_major), SHIM(gnu_dev_minor), SHIM(gnu_dev_makedev),
    SHIM(srand), SHIM(rand), SHIM(rand_r),
    SHIM(_setjmp), SHIM_AS("setjmp", sh__setjmp), SHIM(longjmp), SHIM_AS("__longjmp_chk", sh_longjmp),
    SHIM_AS("_longjmp", sh_longjmp),
    SHIM(getcontext), SHIM(setcontext), SHIM(swapcontext), SHIM(makecontext),
};

SHIM_TABLE(misc) { REGISTER_TABLE(k_misc); }
