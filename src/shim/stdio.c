/* libc: stdio. The FILE* handed to Linux code is the CRT's FILE*; it is
 * opaque to the game since every stdio entry point goes through here. */
#include "lx.h"
#include "registry.h"
#include "../snapshot.h"
#include <io.h>
#include <fcntl.h>
#include <share.h>

FILE *g_lx_stdin, *g_lx_stdout, *g_lx_stderr;

/* Linux has no text mode: always open binary so bytes are not translated. */
static void lx_mode(const char *in, wchar_t *out, size_t n) {
    size_t k = 0;
    bool has_b = false;
    for (const char *c = in; *c && k + 2 < n; c++) {
        if (*c == 'e' || *c == 'm' || *c == 'c') continue;  /* glibc-only flags */
        if (*c == 'b') has_b = true;
        out[k++] = (wchar_t)*c;
    }
    if (!has_b) out[k++] = L'b';
    out[k] = 0;
}

/* ---- checkpoints: open streams ----
 * A checkpoint records where each open stream is; a load puts them back
 * there. A stream that was open at the last save stays open when the game
 * closes it (a load may bring back the game's use of it); streams opened
 * after the save are closed by a load (the game no longer knows them). */
typedef struct { FILE *f; bool closed, in_save; int64_t pos; char *path; } lx_stream;
static lx_stream *g_streams;
static size_t g_nstreams, g_capstreams;
static SRWLOCK g_stream_lock = SRWLOCK_INIT;

static FILE *stream_add_path(FILE *f, const char *path);
static FILE *stream_add(FILE *f) { return stream_add_path(f, "?"); }
static FILE *stream_add_path(FILE *f, const char *path) {
    if (!f) return f;
    AcquireSRWLockExclusive(&g_stream_lock);
    if (g_nstreams == g_capstreams) {
        g_capstreams = g_capstreams ? g_capstreams * 2 : 64;
        g_streams = realloc(g_streams, g_capstreams * sizeof *g_streams);
    }
    g_streams[g_nstreams++] = (lx_stream){f, false, false, 0, _strdup(path)};
    ReleaseSRWLockExclusive(&g_stream_lock);
    return f;
}
/* the save (game threads stopped): where each open stream is */
void stdio_snapshot_save(void) {
    for (size_t i = 0; i < g_nstreams; i++) {
        lx_stream *s = &g_streams[i];
        s->in_save = !s->closed;
        if (s->in_save) s->pos = _ftelli64_nolock(s->f);
    }
    for (size_t i = 0; i < g_nstreams; i++)
        LOGD("checkpoint: stream %p %s%s at %lld (%s)", (void *)g_streams[i].f, g_streams[i].closed ? "closed " : "",
             g_streams[i].in_save ? "saved" : "not saved", (long long)g_streams[i].pos, g_streams[i].path);
}
/* after the save (game thread): streams the game closed before it can go */
void stdio_snapshot_saved(void) {
    AcquireSRWLockExclusive(&g_stream_lock);
    size_t k = 0;
    for (size_t i = 0; i < g_nstreams; i++) {
        if (g_streams[i].closed) { fclose(g_streams[i].f); continue; }
        g_streams[k++] = g_streams[i];
    }
    g_nstreams = k;
    ReleaseSRWLockExclusive(&g_stream_lock);
}
/* the load (game threads stopped): back to where they were */
void stdio_snapshot_load(void) {
    size_t k = 0;
    for (size_t i = 0; i < g_nstreams; i++) {
        lx_stream *s = &g_streams[i];
        if (!s->in_save) { LOGD("checkpoint: closing stream %p (%s)", (void *)s->f, s->path); _fclose_nolock(s->f); continue; }
        int64_t was = _ftelli64_nolock(s->f);
        s->closed = false;
        int r = _fseeki64_nolock(s->f, s->pos, SEEK_SET);
        LOGD("checkpoint: stream %p back from %lld to %lld = %d (%s)", (void *)s->f, (long long)was, (long long)s->pos, r, s->path);
        g_streams[k++] = *s;
    }
    g_nstreams = k;
}

static SYSV FILE *sh_fopen(const char *path, const char *mode) {
    wchar_t *w = lx_path(path);
    if (!w) {
        HANDLE vh = vfs_open_handle(path);
        if (vh != INVALID_HANDLE_VALUE) {
            int crt = _open_osfhandle((intptr_t)vh, _O_BINARY | _O_RDONLY);
            FILE *vf = crt >= 0 ? _fdopen(crt, "rb") : NULL;
            LOGD("fopen(%s) -> %p (synthesised)", path, (void *)vf);
            return stream_add(vf);
        }
        LOGD("fopen(%s, %s): no Windows equivalent", path, mode);
        lx_errno = LX_ENOENT;
        return NULL;
    }
    wchar_t m[16];
    lx_mode(mode, m, ARRAY_LEN(m));
    FILE *f = _wfsopen(w, m, _SH_DENYNO);
    if (!f) lx_errno = lx_errno_from_crt(errno);
    LOGD("fopen(%s, %s) -> %p", path, mode, (void *)f);
    free(w);
    return stream_add_path(f, path);
}

static SYSV FILE *sh_fdopen(int fd, const char *mode) {
    fd_entry *e = fd_get(fd);
    if (!e || (e->kind != FDK_FILE && e->kind != FDK_PIPE && e->kind != FDK_CONSOLE)) {
        lx_errno = LX_EBADF;
        return NULL;
    }
    HANDLE dup;
    DuplicateHandle(GetCurrentProcess(), e->h, GetCurrentProcess(), &dup, 0, FALSE, DUPLICATE_SAME_ACCESS);
    int crt = _open_osfhandle((intptr_t)dup, _O_BINARY);
    if (crt < 0) { CloseHandle(dup); lx_errno = LX_EBADF; return NULL; }
    char m[8];
    snprintf(m, sizeof m, "%sb", mode[0] == 'r' ? (mode[1] == '+' ? "r+" : "r") : mode[0] == 'a' ? "a" : "w");
    return stream_add(_fdopen(crt, m));
}

static SYSV int sh_fclose(FILE *f) {
    if (f == g_lx_stdout || f == g_lx_stderr || f == g_lx_stdin) return 0;
    AcquireSRWLockExclusive(&g_stream_lock);
    for (size_t i = 0; i < g_nstreams; i++) {
        lx_stream *s = &g_streams[i];
        if (s->f != f || s->closed) continue;
        if (snapshot_exists() && s->in_save) {  /* the checkpoint may still use it */
            s->closed = true;
            ReleaseSRWLockExclusive(&g_stream_lock);
            fflush(f);
            return 0;
        }
        *s = g_streams[--g_nstreams];
        break;
    }
    ReleaseSRWLockExclusive(&g_stream_lock);
    return fclose(f);
}
static SYSV size_t sh_fread(void *p, size_t sz, size_t n, FILE *f) { return fread(p, sz, n, f); }
static SYSV size_t sh___fread_chk(void *p, size_t dl, size_t sz, size_t n, FILE *f) { return fread(p, sz, n, f); }
static SYSV size_t sh_fwrite(const void *p, size_t sz, size_t n, FILE *f) { return fwrite(p, sz, n, f); }
static SYSV char *sh_fgets(char *s, int n, FILE *f) { return fgets(s, n, f); }
static SYSV int sh_fgetc(FILE *f) { return fgetc(f); }
static SYSV int sh_ungetc(int c, FILE *f) { return ungetc(c, f); }
static SYSV int sh_fputc(int c, FILE *f) { return fputc(c, f); }
static SYSV int sh_fputs(const char *s, FILE *f) { return fputs(s, f); }
static SYSV int sh_puts(const char *s) { return puts(s); }
static SYSV int sh_putchar(int c) { return putchar(c); }
static SYSV int sh_fflush(FILE *f) { return fflush(f); }
static SYSV int sh_fseek(FILE *f, int64_t off, int whence) { return _fseeki64(f, off, whence); }
static SYSV int64_t sh_ftell(FILE *f) { return _ftelli64(f); }
static SYSV void sh_rewind(FILE *f) { rewind(f); }
static SYSV int sh_feof(FILE *f) { return feof(f); }
static SYSV int sh_ferror(FILE *f) { return ferror(f); }
static SYSV int sh_fileno(FILE *f) { return fd_from_crt_file(f); }

/* Linux fpos_t is { off_t, mbstate_t } = 16 bytes; store the offset only. */
static SYSV int sh_fgetpos(FILE *f, int64_t *pos) { pos[0] = _ftelli64(f); pos[1] = 0; return pos[0] < 0 ? -1 : 0; }
static SYSV int sh_fsetpos(FILE *f, const int64_t *pos) { return _fseeki64(f, pos[0], SEEK_SET); }

static SYSV int sh_setvbuf(FILE *f, char *buf, int mode, size_t size) {
    /* Linux: _IOFBF 0, _IOLBF 1, _IONBF 2. The CRT has no line buffering for
     * files, so treat it as unbuffered to keep log output timely. */
    int ms = mode == 0 ? _IOFBF : _IONBF;
    if (ms == _IOFBF && (!size || size > INT_MAX)) size = 4096;
    return setvbuf(f, ms == _IONBF ? NULL : buf, ms, ms == _IONBF ? 0 : size);
}

static SYSV lx_ssize_t sh_getline(char **line, size_t *n, FILE *f) {
    if (!*line || !*n) { *n = 128; *line = gh_realloc(*line, *n); }
    size_t len = 0;
    int c;
    while ((c = fgetc(f)) != EOF) {
        if (len + 2 > *n) { *n *= 2; *line = gh_realloc(*line, *n); }
        (*line)[len++] = (char)c;
        if (c == '\n') break;
    }
    if (!len) return -1;
    (*line)[len] = 0;
    return (lx_ssize_t)len;
}

/* popen: the game only reads command output (sha1sum for its file test,
 * udevadm for input devices). The output is produced in-process and served
 * from a temp file; pclose returns the command's exit status. */
#define MAX_POPEN 16
static struct { FILE *f; int status; } g_popen[MAX_POPEN];
static SRWLOCK g_popen_lock = SRWLOCK_INIT;

static SYSV FILE *sh_popen(const char *cmd, const char *mode) {
    if (!cmd || !mode || mode[0] != 'r') {
        LOGI("popen(\"%s\", \"%s\") not supported", cmd ? cmd : "", mode ? mode : "");
        lx_errno = LX_ENOSYS;
        return NULL;
    }
    size_t len;
    int status;
    char *out = vfs_command_output(cmd, &len, &status);
    HANDLE h = vfs_handle_from_data(out, len);
    free(out);
    if (h == INVALID_HANDLE_VALUE) { lx_errno = LX_EMFILE; return NULL; }
    int crt = _open_osfhandle((intptr_t)h, _O_BINARY | _O_RDONLY);
    FILE *f = crt >= 0 ? _fdopen(crt, "rb") : NULL;
    if (!f) { lx_errno = LX_EMFILE; return NULL; }
    AcquireSRWLockExclusive(&g_popen_lock);
    for (int i = 0; i < MAX_POPEN; i++)
        if (!g_popen[i].f) { g_popen[i].f = f; g_popen[i].status = status; break; }
    ReleaseSRWLockExclusive(&g_popen_lock);
    LOGD("popen(\"%s\") -> %zu bytes, status %d", cmd, len, status);
    return f;
}
static SYSV int sh_pclose(FILE *f) {
    int status = 0;
    AcquireSRWLockExclusive(&g_popen_lock);
    for (int i = 0; i < MAX_POPEN; i++)
        if (g_popen[i].f == f) { status = g_popen[i].status; g_popen[i].f = NULL; break; }
    ReleaseSRWLockExclusive(&g_popen_lock);
    fclose(f);
    return status << 8;  /* wait()-style status */
}

static SYSV void sh_perror(const char *s) {
    if (s && *s) fprintf(g_lx_stderr, "%s: %s\n", s, lx_strerror(lx_errno));
    else fprintf(g_lx_stderr, "%s\n", lx_strerror(lx_errno));
    fflush(g_lx_stderr);
}

/* ---- printf family (all funnel into fmt_format) ---- */
__attribute__((used)) static SYSV int printf_impl(sysv_va *ap) {
    const char *fmt = va_ptr(ap);
    return fmt_vfprintf(g_lx_stdout, fmt, ap);
}
__attribute__((used)) static SYSV int printf_chk_impl(sysv_va *ap) {
    va_gp(ap);  /* flag */
    const char *fmt = va_ptr(ap);
    return fmt_vfprintf(g_lx_stdout, fmt, ap);
}
__attribute__((used)) static SYSV int fprintf_impl(sysv_va *ap) {
    FILE *f = va_ptr(ap);
    const char *fmt = va_ptr(ap);
    return fmt_vfprintf(f, fmt, ap);
}
__attribute__((used)) static SYSV int fprintf_chk_impl(sysv_va *ap) {
    FILE *f = va_ptr(ap);
    va_gp(ap);
    const char *fmt = va_ptr(ap);
    return fmt_vfprintf(f, fmt, ap);
}
__attribute__((used)) static SYSV int sprintf_impl(sysv_va *ap) {
    char *s = va_ptr(ap);
    const char *fmt = va_ptr(ap);
    return fmt_vsnprintf(s, (size_t)INT_MAX, fmt, ap);
}
__attribute__((used)) static SYSV int sprintf_chk_impl(sysv_va *ap) {
    char *s = va_ptr(ap);
    va_gp(ap);                       /* flag */
    size_t slen = (size_t)va_gp(ap); /* destination size */
    const char *fmt = va_ptr(ap);
    return fmt_vsnprintf(s, slen, fmt, ap);
}
__attribute__((used)) static SYSV int snprintf_impl(sysv_va *ap) {
    char *s = va_ptr(ap);
    size_t n = (size_t)va_gp(ap);
    const char *fmt = va_ptr(ap);
    return fmt_vsnprintf(s, n, fmt, ap);
}
__attribute__((used)) static SYSV int snprintf_chk_impl(sysv_va *ap) {
    char *s = va_ptr(ap);
    size_t n = (size_t)va_gp(ap);
    va_gp(ap); va_gp(ap);            /* flag, slen */
    const char *fmt = va_ptr(ap);
    return fmt_vsnprintf(s, n, fmt, ap);
}
__attribute__((used)) static SYSV int asprintf_chk_impl(sysv_va *ap) {
    char **out = va_ptr(ap);
    va_gp(ap);
    const char *fmt = va_ptr(ap);
    char *r = fmt_vasprintf(fmt, ap);
    size_t n = strlen(r) + 1;
    *out = gh_malloc(n);  /* caller frees with our free() */
    memcpy(*out, r, n);
    free(r);
    return (int)(n - 1);
}

SYSV_VARIADIC(sh_printf, printf_impl)
SYSV_VARIADIC(sh___printf_chk, printf_chk_impl)
SYSV_VARIADIC(sh_fprintf, fprintf_impl)
SYSV_VARIADIC(sh___fprintf_chk, fprintf_chk_impl)
SYSV_VARIADIC(sh_sprintf, sprintf_impl)
SYSV_VARIADIC(sh___sprintf_chk, sprintf_chk_impl)
SYSV_VARIADIC(sh_snprintf, snprintf_impl)
SYSV_VARIADIC(sh___snprintf_chk, snprintf_chk_impl)
SYSV_VARIADIC(sh___asprintf_chk, asprintf_chk_impl)

/* v* variants receive the System V va_list pointer directly. */
static SYSV int sh_vsnprintf(char *s, size_t n, const char *fmt, sysv_va *ap) {
    sysv_va copy = *ap;
    return fmt_vsnprintf(s, n, fmt, &copy);
}
static SYSV int sh___vsnprintf_chk(char *s, size_t n, int flag, size_t slen, const char *fmt, sysv_va *ap) {
    sysv_va copy = *ap;
    return fmt_vsnprintf(s, n, fmt, &copy);
}
static SYSV int sh___vsprintf_chk(char *s, int flag, size_t slen, const char *fmt, sysv_va *ap) {
    sysv_va copy = *ap;
    return fmt_vsnprintf(s, slen, fmt, &copy);
}
static SYSV int sh_vfprintf(FILE *f, const char *fmt, sysv_va *ap) {
    sysv_va copy = *ap;
    return fmt_vfprintf(f, fmt, &copy);
}
static SYSV int sh___vfprintf_chk(FILE *f, int flag, const char *fmt, sysv_va *ap) {
    sysv_va copy = *ap;
    return fmt_vfprintf(f, fmt, &copy);
}

/* ---- wide printf: format in UTF-8, convert to UTF-32 ---- */
static int wide_vformat(lx_wchar *dst, size_t n, FILE *f, const lx_wchar *wfmt, sysv_va *ap) {
    char *fmt = lxw_to_utf8(wfmt, SIZE_MAX);
    char *s = fmt_vasprintf(fmt, ap);
    free(fmt);
    size_t len;
    lx_wchar *w = utf8_to_lxw(s, &len);
    int r = (int)len;
    if (f) {
        fputs(s, f);
    } else if (dst && n) {
        size_t k = len < n - 1 ? len : n - 1;
        memcpy(dst, w, k * sizeof *w);
        dst[k] = 0;
        if (len >= n) r = -1;  /* swprintf reports truncation as failure */
    }
    free(s);
    free(w);
    return r;
}
__attribute__((used)) static SYSV int fwprintf_impl(sysv_va *ap) {
    FILE *f = va_ptr(ap);
    const lx_wchar *fmt = va_ptr(ap);
    return wide_vformat(NULL, 0, f, fmt, ap);
}
__attribute__((used)) static SYSV int fwprintf_chk_impl(sysv_va *ap) {
    FILE *f = va_ptr(ap);
    va_gp(ap);
    const lx_wchar *fmt = va_ptr(ap);
    return wide_vformat(NULL, 0, f, fmt, ap);
}
__attribute__((used)) static SYSV int swprintf_chk_impl(sysv_va *ap) {
    lx_wchar *s = va_ptr(ap);
    size_t n = (size_t)va_gp(ap);
    va_gp(ap); va_gp(ap);  /* flag, slen */
    const lx_wchar *fmt = va_ptr(ap);
    return wide_vformat(s, n, NULL, fmt, ap);
}
__attribute__((used)) static SYSV int swprintf_impl(sysv_va *ap) {
    lx_wchar *s = va_ptr(ap);
    size_t n = (size_t)va_gp(ap);
    const lx_wchar *fmt = va_ptr(ap);
    return wide_vformat(s, n, NULL, fmt, ap);
}
SYSV_VARIADIC(sh_fwprintf, fwprintf_impl)
SYSV_VARIADIC(sh___fwprintf_chk, fwprintf_chk_impl)
SYSV_VARIADIC(sh___swprintf_chk, swprintf_chk_impl)
SYSV_VARIADIC(sh_swprintf, swprintf_impl)

/* ---- scanf family ---- */
__attribute__((used)) static SYSV int sscanf_impl(sysv_va *ap) {
    const char *in = va_ptr(ap);
    const char *fmt = va_ptr(ap);
    return fmt_vsscanf(in, fmt, ap);
}
__attribute__((used)) static SYSV int fscanf_impl(sysv_va *ap) {
    FILE *f = va_ptr(ap);
    const char *fmt = va_ptr(ap);
    return fmt_vfscanf(f, fmt, ap);
}
__attribute__((used)) static SYSV int swscanf_impl(sysv_va *ap) {
    const lx_wchar *in = va_ptr(ap);
    const lx_wchar *fmt = va_ptr(ap);
    char *in8 = lxw_to_utf8(in, SIZE_MAX), *fmt8 = lxw_to_utf8(fmt, SIZE_MAX);
    int r = fmt_vsscanf(in8, fmt8, ap);
    free(in8);
    free(fmt8);
    return r;
}
SYSV_VARIADIC(sh_sscanf, sscanf_impl)
SYSV_VARIADIC(sh_fscanf, fscanf_impl)
SYSV_VARIADIC(sh_swscanf, swscanf_impl)
static SYSV int sh_vsscanf(const char *in, const char *fmt, sysv_va *ap) {
    sysv_va copy = *ap;
    return fmt_vsscanf(in, fmt, &copy);
}

/* stdin/stdout/stderr data objects; COPY relocations copy these pointers
 * into the game's own variables. */
static FILE *g_stdin_obj, *g_stdout_obj, *g_stderr_obj;

static const shim_entry k_stdio[] = {
    SHIM(fopen), SHIM_AS("fopen64", sh_fopen), SHIM(fdopen), SHIM(fclose), SHIM(fread), SHIM(__fread_chk),
    SHIM(fwrite), SHIM(fgets), SHIM(fgetc), SHIM_AS("getc", sh_fgetc), SHIM_AS("_IO_getc", sh_fgetc),
    SHIM(ungetc), SHIM(fputc), SHIM_AS("putc", sh_fputc), SHIM_AS("_IO_putc", sh_fputc), SHIM(fputs),
    SHIM(puts), SHIM(putchar), SHIM(fflush), SHIM(fseek), SHIM_AS("fseeko", sh_fseek), SHIM_AS("fseeko64", sh_fseek),
    SHIM(ftell), SHIM_AS("ftello", sh_ftell), SHIM_AS("ftello64", sh_ftell), SHIM(rewind), SHIM(feof), SHIM(ferror),
    SHIM(fileno), SHIM(fgetpos), SHIM(fsetpos), SHIM(setvbuf), SHIM(getline), SHIM(popen), SHIM(pclose), SHIM(perror),
    SHIM(printf), SHIM(__printf_chk), SHIM(fprintf), SHIM(__fprintf_chk), SHIM(sprintf), SHIM(__sprintf_chk),
    SHIM(snprintf), SHIM(__snprintf_chk), SHIM(__asprintf_chk),
    SHIM(vsnprintf), SHIM(__vsnprintf_chk), SHIM(__vsprintf_chk), SHIM(vfprintf), SHIM(__vfprintf_chk),
    SHIM(fwprintf), SHIM(__fwprintf_chk), SHIM(__swprintf_chk), SHIM(swprintf),
    SHIM(sscanf), SHIM_AS("__isoc99_sscanf", sh_sscanf), SHIM(fscanf), SHIM_AS("__isoc99_fscanf", sh_fscanf),
    SHIM(swscanf), SHIM_AS("__isoc99_swscanf", sh_swscanf), SHIM(vsscanf), SHIM_AS("__isoc99_vsscanf", sh_vsscanf),
    SHIM_AS("stdin", &g_stdin_obj), SHIM_AS("stdout", &g_stdout_obj), SHIM_AS("stderr", &g_stderr_obj),
};

SHIM_TABLE(stdio) {
    g_lx_stdin = stdin;
    g_lx_stdout = stdout;
    g_lx_stderr = stderr;
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    setvbuf(stdout, NULL, _IONBF, 0);
    g_stdin_obj = g_lx_stdin;
    g_stdout_obj = g_lx_stdout;
    g_stderr_obj = g_lx_stderr;
    REGISTER_TABLE(k_stdio);
}
