/* Linux x86-64 ABI constants, structures and the emulated process state
 * (errno, file descriptors, paths) shared by the shim files. */
#pragma once
#include "common.h"
#include "gameheap.h"
#include <winsock2.h>
#include <windows.h>

/* ---- errno (Linux numbering) ---- */
enum {
    LX_EPERM = 1, LX_ENOENT = 2, LX_ESRCH = 3, LX_EINTR = 4, LX_EIO = 5, LX_ENXIO = 6,
    LX_E2BIG = 7, LX_ENOEXEC = 8, LX_EBADF = 9, LX_ECHILD = 10, LX_EAGAIN = 11, LX_ENOMEM = 12,
    LX_EACCES = 13, LX_EFAULT = 14, LX_EBUSY = 16, LX_EEXIST = 17, LX_EXDEV = 18, LX_ENODEV = 19,
    LX_ENOTDIR = 20, LX_EISDIR = 21, LX_EINVAL = 22, LX_ENFILE = 23, LX_EMFILE = 24, LX_ENOTTY = 25,
    LX_EFBIG = 27, LX_ENOSPC = 28, LX_ESPIPE = 29, LX_EROFS = 30, LX_EMLINK = 31, LX_EPIPE = 32,
    LX_EDOM = 33, LX_ERANGE = 34, LX_EDEADLK = 35, LX_ENAMETOOLONG = 36, LX_ENOLCK = 37,
    LX_ENOSYS = 38, LX_ENOTEMPTY = 39, LX_ELOOP = 40, LX_ENOMSG = 42, LX_EILSEQ = 84,
    LX_ENOTSOCK = 88, LX_EDESTADDRREQ = 89, LX_EMSGSIZE = 90, LX_EPROTOTYPE = 91, LX_ENOPROTOOPT = 92,
    LX_EPROTONOSUPPORT = 93, LX_EOPNOTSUPP = 95, LX_EAFNOSUPPORT = 97, LX_EADDRINUSE = 98,
    LX_EADDRNOTAVAIL = 99, LX_ENETDOWN = 100, LX_ENETUNREACH = 101, LX_ECONNABORTED = 103,
    LX_ECONNRESET = 104, LX_ENOBUFS = 105, LX_EISCONN = 106, LX_ENOTCONN = 107, LX_ETIMEDOUT = 110,
    LX_ECONNREFUSED = 111, LX_EHOSTUNREACH = 113, LX_EALREADY = 114, LX_EINPROGRESS = 115,
};
int  *lx_errno_ptr(void);
#define lx_errno (*lx_errno_ptr())
int   lx_errno_from_crt(int e);
int   lx_errno_from_win32(DWORD e);
int   lx_errno_from_wsa(int e);
const char *lx_strerror(int e);
/* Set errno and return -1, the usual Linux failure convention. */
static inline int lx_fail(int e) { lx_errno = e; return -1; }

/* ---- file descriptors ---- */
typedef enum { FDK_FREE, FDK_FILE, FDK_CONSOLE, FDK_NULL, FDK_SOCKET, FDK_PIPE, FDK_DIRFD, FDK_EVENT, FDK_RANDOM } fd_kind;
typedef struct {
    fd_kind kind;
    HANDLE  h;          /* files, pipes, console */
    SOCKET  s;          /* sockets */
    int     oflags;     /* Linux O_* flags as opened (O_NONBLOCK, O_APPEND...) */
    int     fdflags;    /* FD_CLOEXEC */
    char   *lxpath;     /* path as the game wrote it (for diagnostics) */
} fd_entry;

#define LX_MAX_FDS 1024
int       fd_alloc(fd_kind kind);
fd_entry *fd_get(int fd);
void      fd_release(int fd);
void      fd_init_std(void);
int       fd_from_crt_file(FILE *f);  /* fileno() bridge */

/* ---- open(2) flags ---- */
#define LX_O_ACCMODE   03
#define LX_O_RDONLY    00
#define LX_O_WRONLY    01
#define LX_O_RDWR      02
#define LX_O_CREAT     0100
#define LX_O_EXCL      0200
#define LX_O_NOCTTY    0400
#define LX_O_TRUNC     01000
#define LX_O_APPEND    02000
#define LX_O_NONBLOCK  04000
#define LX_O_DIRECTORY 0200000
#define LX_O_CLOEXEC   02000000

/* ---- paths ---- */
/* Translate a Linux path to a Windows path (malloc'd, UTF-16).
 * Returns NULL for paths that have no Windows equivalent (/proc, /sys, most of /dev). */
wchar_t *lx_path(const char *p);
/* Translate a Windows path inside the game tree back to a Linux path. */
char    *lx_path_from_win(const wchar_t *w);
bool     lx_path_is(const char *p, const char *prefix);
void     paths_init(void);

/* ---- synthesised /proc, /sys, /dev files (vfs.c) ---- */
char  *vfs_read(const char *path, size_t *len);  /* malloc'd contents or NULL */
bool   vfs_is_random(const char *path);
void   vfs_random(void *buf, size_t n);
HANDLE vfs_open_handle(const char *path);        /* temp file with the contents */
HANDLE vfs_handle_from_data(const char *data, size_t len);
char  *vfs_command_output(const char *cmd, size_t *len, int *status);  /* popen() emulation */

/* ---- struct stat (x86-64; stat64 is identical) ---- */
typedef struct {
    uint64_t st_dev, st_ino, st_nlink;
    uint32_t st_mode, st_uid, st_gid, pad0;
    uint64_t st_rdev;
    int64_t  st_size, st_blksize, st_blocks;
    int64_t  st_atime_, st_atime_ns, st_mtime_, st_mtime_ns, st_ctime_, st_ctime_ns;
    int64_t  reserved[3];
} lx_stat;
_Static_assert(sizeof(lx_stat) == 144, "lx_stat layout");
#define LX_S_IFMT   0170000
#define LX_S_IFDIR  0040000
#define LX_S_IFCHR  0020000
#define LX_S_IFIFO  0010000
#define LX_S_IFREG  0100000
#define LX_S_IFSOCK 0140000

typedef struct { int64_t tv_sec, tv_nsec; } lx_timespec;
typedef struct { int64_t tv_sec, tv_usec; } lx_timeval;

/* FILETIME (100ns since 1601) <-> Unix time. */
#define FT_UNIX_EPOCH 116444736000000000ULL
static inline uint64_t ft_to_u64(FILETIME ft) { return ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime; }
static inline int64_t  ft_to_unix_sec(FILETIME ft) { return (int64_t)((ft_to_u64(ft) - FT_UNIX_EPOCH) / 10000000ULL); }
static inline int64_t  ft_to_unix_nsec(FILETIME ft) { return (int64_t)((ft_to_u64(ft) - FT_UNIX_EPOCH) % 10000000ULL) * 100; }

/* ---- stdio bridge: FILE* given to Linux code is the CRT FILE* ---- */
extern FILE *g_lx_stdin, *g_lx_stdout, *g_lx_stderr;

/* ---- printf / scanf engines (fmt.c) ---- */
#include "sysv_va.h"
typedef struct fmt_sink {
    char  *buf;       /* growable or fixed output */
    size_t len, cap;
    bool   fixed;     /* true: never grow, truncate silently */
    FILE  *file;      /* if set, flushed to this stream */
} fmt_sink;
int  fmt_format(fmt_sink *out, const char *fmt, sysv_va *ap);
int  fmt_vsnprintf(char *dst, size_t n, const char *fmt, sysv_va *ap);
int  fmt_vfprintf(FILE *f, const char *fmt, sysv_va *ap);
char *fmt_vasprintf(const char *fmt, sysv_va *ap);  /* malloc'd */
int  fmt_vsscanf(const char *in, const char *fmt, sysv_va *ap);
int  fmt_vfscanf(FILE *f, const char *fmt, sysv_va *ap);

/* UTF-32 (Linux wchar_t) helpers */
size_t   lxw_len(const lx_wchar *s);
size_t   utf8_put_ext(char *o, uint32_t c);  /* encode one code point, returns bytes */
char    *lxw_to_utf8(const lx_wchar *s, size_t n);   /* malloc'd; n = SIZE_MAX for NUL-terminated */
lx_wchar *utf8_to_lxw(const char *s, size_t *outlen); /* malloc'd */

/* Process environment as the Linux code sees it (misc.c). */
extern char **g_lx_environ;
void lx_env_init(void);

/* atexit / __cxa_atexit handlers (misc.c) */
void lx_run_exit_handlers(void);
NORETURN SYSV void sh_exit(int code);
