#include "common.h"
#include <stdarg.h>
#include <windows.h>

int g_log_level = LOG_INFO;
static FILE *g_log_file;
static SRWLOCK g_log_lock = SRWLOCK_INIT;
static const char *const k_level[] = {"ERR", "WRN", "INF", "DBG", "TRC"};

void log_init(const wchar_t *path) {
    g_log_file = _wfopen(path, L"w");
}

static void log_v(int level, const char *fmt, va_list ap) {
    char buf[2048];
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    if (n < 0) return;
    AcquireSRWLockExclusive(&g_log_lock);
    DWORD tid = GetCurrentThreadId();
    fprintf(stderr, "[%s %5lu] %s\n", k_level[level], tid, buf);
    if (g_log_file) {
        fprintf(g_log_file, "[%s %5lu] %s\n", k_level[level], tid, buf);
        fflush(g_log_file);
    }
    ReleaseSRWLockExclusive(&g_log_lock);
}

void log_msg(int level, const char *fmt, ...) {
    if (level > g_log_level) return;
    va_list ap;
    va_start(ap, fmt);
    log_v(level, fmt, ap);
    va_end(ap);
}

void fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char msg[2048];
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    log_msg(LOG_ERR, "%s", msg);
    if (g_log_file) fflush(g_log_file);
    /* Without a console window (the online player closes it): say why
     * instead of just disappearing. */
    if (!GetConsoleWindow()) MessageBoxA(NULL, msg, "Raven Claw", MB_OK | MB_ICONERROR);
    TerminateProcess(GetCurrentProcess(), 3);
    for (;;) {}
}
