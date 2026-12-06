/* libc: file descriptors, files, directories, stat, mmap, shm, termios. */
#include "lx.h"
#include "registry.h"
#include "../snapshot.h"
#include <io.h>

/* ================= descriptor table ================= */
static fd_entry g_fds[LX_MAX_FDS];
static SRWLOCK g_fd_lock = SRWLOCK_INIT;
/* checkpoints: like streams (stdio.c), files open at the last save stay
 * open when closed, and a load puts each file's position back */
static bool g_fd_closed[LX_MAX_FDS], g_fd_in_save[LX_MAX_FDS];
static int64_t g_fd_pos[LX_MAX_FDS];

static void fd_close_now(int fd) {
    fd_entry *e = &g_fds[fd];
    if (e->fdflags != -1 && e->h != INVALID_HANDLE_VALUE) CloseHandle(e->h);
    fd_release(fd);
}
void fs_snapshot_save(void) {
    for (int i = 3; i < LX_MAX_FDS; i++) {
        /* (a descriptor borrowed from a stdio stream, fdflags -1, shares its
         * handle: the stream's position, which counts its read-ahead, is
         * what's restored, by stdio.c) */
        g_fd_in_save[i] = g_fds[i].kind == FDK_FILE && !g_fd_closed[i] && g_fds[i].fdflags != -1;
        LARGE_INTEGER zero = {0}, cur = {0};
        if (g_fd_in_save[i] && SetFilePointerEx(g_fds[i].h, zero, &cur, FILE_CURRENT)) g_fd_pos[i] = cur.QuadPart;
    }
}
void fs_snapshot_saved(void) {
    AcquireSRWLockExclusive(&g_fd_lock);
    for (int i = 3; i < LX_MAX_FDS; i++)
        if (g_fds[i].kind == FDK_FILE && g_fd_closed[i]) fd_close_now(i);
    ReleaseSRWLockExclusive(&g_fd_lock);
}
void fs_snapshot_load(void) {
    for (int i = 3; i < LX_MAX_FDS; i++) {
        if (g_fds[i].kind != FDK_FILE || g_fds[i].fdflags == -1) continue;
        if (!g_fd_in_save[i]) { fd_close_now(i); continue; }
        g_fd_closed[i] = false;
        LARGE_INTEGER pos = {.QuadPart = g_fd_pos[i]};
        SetFilePointerEx(g_fds[i].h, pos, NULL, FILE_BEGIN);
    }
}

int fd_alloc(fd_kind kind) {
    AcquireSRWLockExclusive(&g_fd_lock);
    for (int i = 0; i < LX_MAX_FDS; i++) {
        if (g_fds[i].kind == FDK_FREE) {
            memset(&g_fds[i], 0, sizeof g_fds[i]);
            g_fd_closed[i] = g_fd_in_save[i] = false;
            g_fds[i].kind = kind;
            g_fds[i].h = INVALID_HANDLE_VALUE;
            g_fds[i].s = INVALID_SOCKET;
            ReleaseSRWLockExclusive(&g_fd_lock);
            return i;
        }
    }
    ReleaseSRWLockExclusive(&g_fd_lock);
    return lx_fail(LX_EMFILE);
}

fd_entry *fd_get(int fd) {
    if (fd < 0 || fd >= LX_MAX_FDS || g_fds[fd].kind == FDK_FREE) return NULL;
    return &g_fds[fd];
}

void fd_release(int fd) {
    if (fd < 0 || fd >= LX_MAX_FDS) return;
    free(g_fds[fd].lxpath);
    memset(&g_fds[fd], 0, sizeof g_fds[fd]);
}

void fd_init_std(void) {
    const DWORD std[3] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    for (int i = 0; i < 3; i++) {
        g_fds[i].kind = FDK_CONSOLE;
        g_fds[i].h = GetStdHandle(std[i]);
        g_fds[i].s = INVALID_SOCKET;
        g_fds[i].oflags = i == 0 ? LX_O_RDONLY : LX_O_WRONLY;
    }
}

int fd_from_crt_file(FILE *f) {
    if (f == g_lx_stdin) return 0;
    if (f == g_lx_stdout) return 1;
    if (f == g_lx_stderr) return 2;
    /* Give the stream a descriptor that shares its OS handle. */
    HANDLE h = (HANDLE)_get_osfhandle(_fileno(f));
    for (int i = 3; i < LX_MAX_FDS; i++)
        if (g_fds[i].kind == FDK_FILE && g_fds[i].h == h && g_fds[i].fdflags == -1) return i;
    int fd = fd_alloc(FDK_FILE);
    if (fd < 0) return -1;
    g_fds[fd].h = h;
    g_fds[fd].fdflags = -1;  /* borrowed: close() must not close the handle */
    return fd;
}

/* ================= open / close / read / write ================= */
static SYSV int sh_open(const char *path, int flags, int mode) {
    wchar_t *w = lx_path(path);
    if (!w) {
        if (vfs_is_random(path)) {
            int fd = fd_alloc(FDK_RANDOM);
            if (fd >= 0) g_fds[fd].lxpath = _strdup(path);
            return fd;
        }
        HANDLE vh = vfs_open_handle(path);
        if (vh != INVALID_HANDLE_VALUE) {
            int fd = fd_alloc(FDK_FILE);
            if (fd < 0) { CloseHandle(vh); return -1; }
            g_fds[fd].h = vh;
            g_fds[fd].oflags = flags;
            g_fds[fd].lxpath = _strdup(path);
            LOGD("open(%s) = %d (synthesised)", path, fd);
            return fd;
        }
        LOGD("open(%s): no Windows equivalent", path);
        return lx_fail(LX_ENOENT);
    }
    DWORD access = 0;
    switch (flags & LX_O_ACCMODE) {
    case LX_O_RDONLY: access = GENERIC_READ; break;
    case LX_O_WRONLY: access = GENERIC_WRITE; break;
    default: access = GENERIC_READ | GENERIC_WRITE; break;
    }
    DWORD disp;
    if (flags & LX_O_CREAT) {
        if (flags & LX_O_EXCL) disp = CREATE_NEW;
        else if (flags & LX_O_TRUNC) disp = CREATE_ALWAYS;
        else disp = OPEN_ALWAYS;
    } else {
        disp = (flags & LX_O_TRUNC) ? TRUNCATE_EXISTING : OPEN_EXISTING;
    }
    DWORD attr = GetFileAttributesW(w);
    bool is_dir = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
    if ((flags & LX_O_DIRECTORY) && !is_dir) { free(w); return lx_fail(attr == INVALID_FILE_ATTRIBUTES ? LX_ENOENT : LX_ENOTDIR); }
    HANDLE h = CreateFileW(w, is_dir ? GENERIC_READ : access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, is_dir ? OPEN_EXISTING : disp, is_dir ? FILE_FLAG_BACKUP_SEMANTICS : FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) {
        int e = lx_errno_from_win32(GetLastError());
        LOGD("open(%s, %#x) failed: %s", path, flags, lx_strerror(e));
        return lx_fail(e);
    }
    int fd = fd_alloc(is_dir ? FDK_DIRFD : FDK_FILE);
    if (fd < 0) { CloseHandle(h); return -1; }
    g_fds[fd].h = h;
    g_fds[fd].oflags = flags;
    g_fds[fd].lxpath = _strdup(path);
    LOGD("open(%s, %#x) = %d", path, flags, fd);
    return fd;
}
__attribute__((used)) static SYSV int open_impl(sysv_va *ap) {
    const char *path = va_ptr(ap);
    int flags = va_int(ap);
    int mode = (flags & LX_O_CREAT) ? va_int(ap) : 0;
    return sh_open(path, flags, mode);
}
SYSV_VARIADIC(sh_open_va, open_impl)
static SYSV int sh___open_2(const char *path, int flags) { return sh_open(path, flags, 0); }

int net_close_socket(fd_entry *e);  /* net.c */

static SYSV int sh_close(int fd) {
    fd_entry *e = fd_get(fd);
    if (!e) return lx_fail(LX_EBADF);
    if (fd < 3) return 0;
    if (e->kind == FDK_FILE && snapshot_exists() && g_fd_in_save[fd]) {  /* the checkpoint may still use it */
        g_fd_closed[fd] = true;
        return 0;
    }
    switch (e->kind) {
    case FDK_SOCKET: net_close_socket(e); break;
    case FDK_FILE: case FDK_PIPE: case FDK_DIRFD: case FDK_EVENT:
        if (e->fdflags != -1 && e->h != INVALID_HANDLE_VALUE) CloseHandle(e->h);
        break;
    default: break;
    }
    fd_release(fd);
    return 0;
}

lx_ssize_t net_recv_fd(fd_entry *e, void *buf, size_t n, int flags);  /* net.c */
lx_ssize_t net_send_fd(fd_entry *e, const void *buf, size_t n, int flags);

static SYSV lx_ssize_t sh_read(int fd, void *buf, size_t n) {
    fd_entry *e = fd_get(fd);
    if (!e) return lx_fail(LX_EBADF);
    if (e->kind == FDK_SOCKET) return net_recv_fd(e, buf, n, 0);
    if (e->kind == FDK_NULL) return 0;
    if (e->kind == FDK_RANDOM) { vfs_random(buf, n); return (lx_ssize_t)n; }
    if (e->kind == FDK_DIRFD) return lx_fail(LX_EISDIR);
    if (e->kind == FDK_PIPE && (e->oflags & LX_O_NONBLOCK)) {
        DWORD avail = 0;
        if (!PeekNamedPipe(e->h, NULL, 0, NULL, &avail, NULL)) return 0;
        if (!avail) return lx_fail(LX_EAGAIN);
        if (n > avail) n = avail;
    }
    DWORD got = 0;
    if (!ReadFile(e->h, buf, (DWORD)min(n, (size_t)0x7FFFFFFF), &got, NULL)) {
        DWORD err = GetLastError();
        if (err == ERROR_BROKEN_PIPE || err == ERROR_HANDLE_EOF) return 0;
        return lx_fail(lx_errno_from_win32(err));
    }
    return got;
}

static SYSV lx_ssize_t sh_write(int fd, const void *buf, size_t n) {
    fd_entry *e = fd_get(fd);
    if (!e) return lx_fail(LX_EBADF);
    if (e->kind == FDK_SOCKET) return net_send_fd(e, buf, n, 0);
    if (e->kind == FDK_NULL) return (lx_ssize_t)n;
    if (e->kind == FDK_CONSOLE) {
        fwrite(buf, 1, n, fd == 2 ? stderr : stdout);
        return (lx_ssize_t)n;
    }
    if (e->oflags & LX_O_APPEND) {
        LARGE_INTEGER z = {0};
        SetFilePointerEx(e->h, z, NULL, FILE_END);
    }
    DWORD put = 0;
    if (!WriteFile(e->h, buf, (DWORD)min(n, (size_t)0x7FFFFFFF), &put, NULL))
        return lx_fail(lx_errno_from_win32(GetLastError()));
    return put;
}

typedef struct { void *base; size_t len; } lx_iovec;
static SYSV lx_ssize_t sh_writev(int fd, const lx_iovec *iov, int n) {
    lx_ssize_t total = 0;
    for (int i = 0; i < n; i++) {
        lx_ssize_t r = sh_write(fd, iov[i].base, iov[i].len);
        if (r < 0) return total ? total : r;
        total += r;
        if ((size_t)r < iov[i].len) break;
    }
    return total;
}

static SYSV int64_t sh_lseek(int fd, int64_t off, int whence) {
    fd_entry *e = fd_get(fd);
    if (!e) return lx_fail(LX_EBADF);
    if (e->kind != FDK_FILE) return lx_fail(LX_ESPIPE);
    LARGE_INTEGER d = {.QuadPart = off}, np;
    if (!SetFilePointerEx(e->h, d, &np, whence == 0 ? FILE_BEGIN : whence == 1 ? FILE_CURRENT : FILE_END))
        return lx_fail(lx_errno_from_win32(GetLastError()));
    return np.QuadPart;
}

static SYSV int sh_ftruncate(int fd, int64_t len) {
    fd_entry *e = fd_get(fd);
    if (!e || e->kind != FDK_FILE) return lx_fail(LX_EBADF);
    FILE_END_OF_FILE_INFO info = {.EndOfFile.QuadPart = len};
    if (!SetFileInformationByHandle(e->h, FileEndOfFileInfo, &info, sizeof info))
        return lx_fail(lx_errno_from_win32(GetLastError()));
    return 0;
}

static SYSV int sh_fdatasync(int fd) {
    fd_entry *e = fd_get(fd);
    if (!e) return lx_fail(LX_EBADF);
    if (e->kind == FDK_FILE) FlushFileBuffers(e->h);
    return 0;
}
static SYSV void sh_sync(void) {}
static SYSV int sh_flock(int fd, int op) { return fd_get(fd) ? 0 : lx_fail(LX_EBADF); }

static SYSV int sh_dup(int fd) {
    fd_entry *e = fd_get(fd);
    if (!e) return lx_fail(LX_EBADF);
    int n = fd_alloc(e->kind);
    if (n < 0) return -1;
    g_fds[n] = *e;
    g_fds[n].lxpath = e->lxpath ? _strdup(e->lxpath) : NULL;
    if (e->h != INVALID_HANDLE_VALUE && e->fdflags != -1)
        DuplicateHandle(GetCurrentProcess(), e->h, GetCurrentProcess(), &g_fds[n].h, 0, FALSE, DUPLICATE_SAME_ACCESS);
    if (e->kind == FDK_SOCKET) {
        LOGW("dup() of a socket shares the SOCKET; closing either closes both");
        g_fds[n].fdflags = -1;
    }
    return n;
}

static SYSV int sh_pipe(int fds[2]) {
    HANDLE r, w;
    if (!CreatePipe(&r, &w, NULL, 1 << 16)) return lx_fail(LX_EMFILE);
    int a = fd_alloc(FDK_PIPE), b = fd_alloc(FDK_PIPE);
    if (a < 0 || b < 0) { CloseHandle(r); CloseHandle(w); return lx_fail(LX_EMFILE); }
    g_fds[a].h = r; g_fds[a].oflags = LX_O_RDONLY;
    g_fds[b].h = w; g_fds[b].oflags = LX_O_WRONLY;
    fds[0] = a;
    fds[1] = b;
    return 0;
}

int net_set_nonblock(fd_entry *e, bool on);  /* net.c */
int net_ioctl(fd_entry *e, unsigned long req, void *arg);

__attribute__((used)) static SYSV int fcntl_impl(sysv_va *ap) {
    int fd = va_int(ap), cmd = va_int(ap);
    uint64_t arg = va_gp(ap);
    fd_entry *e = fd_get(fd);
    if (!e) return lx_fail(LX_EBADF);
    switch (cmd) {
    case 0: case 1030: /* F_DUPFD, F_DUPFD_CLOEXEC */ return sh_dup(fd);
    case 1: return e->fdflags == -1 ? 0 : e->fdflags;  /* F_GETFD */
    case 2: if (e->fdflags != -1) e->fdflags = (int)arg; return 0;  /* F_SETFD */
    case 3: return e->oflags;  /* F_GETFL */
    case 4: /* F_SETFL */
        if (e->kind == FDK_SOCKET) net_set_nonblock(e, (arg & LX_O_NONBLOCK) != 0);
        e->oflags = (e->oflags & LX_O_ACCMODE) | ((int)arg & ~LX_O_ACCMODE);
        return 0;
    case 5: case 6: case 7: return 0;  /* F_GETLK / F_SETLK / F_SETLKW */
    default:
        LOGW("fcntl(%d, %d) unsupported", fd, cmd);
        return lx_fail(LX_EINVAL);
    }
}
SYSV_VARIADIC(sh_fcntl, fcntl_impl)

__attribute__((used)) static SYSV int ioctl_impl(sysv_va *ap) {
    int fd = va_int(ap);
    unsigned long req = (unsigned long)va_gp(ap);
    void *arg = va_ptr(ap);
    fd_entry *e = fd_get(fd);
    if (!e) return lx_fail(LX_EBADF);
    if (e->kind == FDK_SOCKET) return net_ioctl(e, req, arg);
    LOGD("ioctl(%d '%s', %#lx) not supported", fd, e->lxpath ? e->lxpath : "?", req);
    return lx_fail(LX_ENOTTY);
}
SYSV_VARIADIC(sh_ioctl, ioctl_impl)

/* ================= stat ================= */
static void fill_stat(lx_stat *st, DWORD attrs, uint64_t size, FILETIME atime, FILETIME mtime, FILETIME ctime, uint64_t ino) {
    memset(st, 0, sizeof *st);
    st->st_dev = 0x801;
    st->st_ino = ino;
    st->st_nlink = 1;
    st->st_mode = (attrs & FILE_ATTRIBUTE_DIRECTORY) ? (LX_S_IFDIR | 0755)
                : (LX_S_IFREG | ((attrs & FILE_ATTRIBUTE_READONLY) ? 0555 : 0755));
    st->st_uid = st->st_gid = 1000;
    st->st_size = (int64_t)size;
    st->st_blksize = 4096;
    st->st_blocks = (int64_t)((size + 511) / 512);
    st->st_atime_ = ft_to_unix_sec(atime); st->st_atime_ns = ft_to_unix_nsec(atime);
    st->st_mtime_ = ft_to_unix_sec(mtime); st->st_mtime_ns = ft_to_unix_nsec(mtime);
    st->st_ctime_ = ft_to_unix_sec(ctime); st->st_ctime_ns = ft_to_unix_nsec(ctime);
}

static int stat_path(const char *path, lx_stat *st) {
    if (!strcmp(path, "/dev/null")) {
        memset(st, 0, sizeof *st);
        st->st_mode = LX_S_IFCHR | 0666;
        st->st_rdev = 0x103;
        return 0;
    }
    wchar_t *w = lx_path(path);
    if (!w) {
        size_t len;
        char *v = vfs_read(path, &len);
        if (!v && !vfs_is_random(path)) return lx_fail(LX_ENOENT);
        free(v);
        memset(st, 0, sizeof *st);
        st->st_mode = v ? (LX_S_IFREG | 0444) : (LX_S_IFCHR | 0666);
        st->st_blksize = 4096;
        return 0;
    }
    WIN32_FILE_ATTRIBUTE_DATA d;
    BOOL ok = GetFileAttributesExW(w, GetFileExInfoStandard, &d);
    free(w);
    if (!ok) {
        int e = lx_errno_from_win32(GetLastError());
        LOGT("stat(%s) failed: %s", path, lx_strerror(e));
        return lx_fail(e);
    }
    uint64_t size = ((uint64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow;
    uint64_t ino = 0;
    for (const char *c = path; *c; c++) ino = ino * 131 + (uint8_t)*c;  /* stable fake inode */
    fill_stat(st, d.dwFileAttributes, size, d.ftLastAccessTime, d.ftLastWriteTime, d.ftCreationTime, ino);
    return 0;
}

static int stat_fd(int fd, lx_stat *st) {
    fd_entry *e = fd_get(fd);
    if (!e) return lx_fail(LX_EBADF);
    if (e->kind == FDK_FILE || e->kind == FDK_DIRFD) {
        BY_HANDLE_FILE_INFORMATION i;
        if (!GetFileInformationByHandle(e->h, &i)) return lx_fail(LX_EBADF);
        fill_stat(st, i.dwFileAttributes, ((uint64_t)i.nFileSizeHigh << 32) | i.nFileSizeLow, i.ftLastAccessTime,
                  i.ftLastWriteTime, i.ftCreationTime, ((uint64_t)i.nFileIndexHigh << 32) | i.nFileIndexLow);
        return 0;
    }
    memset(st, 0, sizeof *st);
    st->st_mode = e->kind == FDK_SOCKET ? (LX_S_IFSOCK | 0777) : e->kind == FDK_PIPE ? (LX_S_IFIFO | 0600) : (LX_S_IFCHR | 0620);
    st->st_blksize = 4096;
    return 0;
}

static SYSV int sh___xstat(int ver, const char *path, lx_stat *st) { return stat_path(path, st); }
static SYSV int sh___fxstat(int ver, int fd, lx_stat *st) { return stat_fd(fd, st); }
static SYSV int sh_stat(const char *path, lx_stat *st) { return stat_path(path, st); }
static SYSV int sh_fstat(int fd, lx_stat *st) { return stat_fd(fd, st); }

/* struct statvfs (x86-64): 11 unsigned longs + int spare[6] = 112 bytes */
typedef struct {
    uint64_t f_bsize, f_frsize, f_blocks, f_bfree, f_bavail, f_files, f_ffree, f_favail, f_fsid, f_flag, f_namemax;
    int spare[6];
} lx_statvfs;
static SYSV int sh_statvfs64(const char *path, lx_statvfs *s) {
    wchar_t *w = lx_path(path);
    ULARGE_INTEGER avail, total, freeb;
    BOOL ok = w && GetDiskFreeSpaceExW(w, &avail, &total, &freeb);
    free(w);
    if (!ok) return lx_fail(LX_ENOENT);
    memset(s, 0, sizeof *s);
    s->f_bsize = s->f_frsize = 4096;
    s->f_blocks = total.QuadPart / 4096;
    s->f_bfree = freeb.QuadPart / 4096;
    s->f_bavail = avail.QuadPart / 4096;
    s->f_files = s->f_ffree = s->f_favail = 1000000;
    s->f_namemax = 255;
    return 0;
}

/* ================= path operations ================= */
static SYSV int sh_access(const char *path, int mode) {
    if (!strcmp(path, "/dev/null")) return 0;
    wchar_t *w = lx_path(path);
    if (!w) {
        size_t len;
        char *v = vfs_read(path, &len);
        if (v || vfs_is_random(path)) { free(v); return 0; }
        LOGD("access(%s): no", path);
        return lx_fail(LX_ENOENT);
    }
    DWORD a = GetFileAttributesW(w);
    free(w);
    LOGT("access(%s, %d) = %s", path, mode, a == INVALID_FILE_ATTRIBUTES ? "ENOENT" : "ok");
    if (a == INVALID_FILE_ATTRIBUTES) return lx_fail(LX_ENOENT);
    if ((mode & 2) && (a & FILE_ATTRIBUTE_READONLY) && !(a & FILE_ATTRIBUTE_DIRECTORY)) return lx_fail(LX_EACCES);
    return 0;
}

#define PATH_OP(name, expr)                                    \
    static SYSV int sh_##name(const char *path) {              \
        wchar_t *w = lx_path(path);                            \
        if (!w) return lx_fail(LX_ENOENT);                     \
        BOOL ok = expr;                                        \
        DWORD err = GetLastError();                            \
        free(w);                                               \
        return ok ? 0 : lx_fail(lx_errno_from_win32(err));     \
    }
PATH_OP(rmdir, RemoveDirectoryW(w))
PATH_OP(unlink, DeleteFileW(w))
PATH_OP(chdir, SetCurrentDirectoryW(w))
#undef PATH_OP

static SYSV int sh_mkdir(const char *path, unsigned mode) {
    wchar_t *w = lx_path(path);
    if (!w) return lx_fail(LX_ENOENT);
    BOOL ok = CreateDirectoryW(w, NULL);
    DWORD err = GetLastError();
    free(w);
    return ok ? 0 : lx_fail(lx_errno_from_win32(err));
}

static SYSV int sh_rename(const char *a, const char *b) {
    wchar_t *wa = lx_path(a), *wb = lx_path(b);
    BOOL ok = wa && wb && MoveFileExW(wa, wb, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED);
    DWORD err = GetLastError();
    free(wa);
    free(wb);
    return ok ? 0 : lx_fail(lx_errno_from_win32(err));
}

static SYSV int sh_symlink(const char *target, const char *link) {
    LOGW("symlink(%s -> %s) not supported", link, target);
    return lx_fail(LX_EPERM);
}

static SYSV lx_ssize_t sh_readlink(const char *path, char *buf, size_t n) {
    const char *r = NULL;
    if (!strcmp(path, "/proc/self/exe")) r = "/pm/g7/halo/game2";
    if (!r) return lx_fail(LX_EINVAL);
    size_t l = strlen(r);
    if (l > n) l = n;
    memcpy(buf, r, l);
    return (lx_ssize_t)l;
}

static SYSV char *sh_getcwd(char *buf, size_t n) {
    wchar_t w[1024];
    GetCurrentDirectoryW(ARRAY_LEN(w), w);
    char *p = lx_path_from_win(w);
    size_t l = strlen(p);
    if (!buf) {
        buf = gh_malloc(n > l ? n : l + 1);
        n = n > l ? n : l + 1;
    }
    if (l + 1 > n) { free(p); lx_errno = LX_ERANGE; return NULL; }
    memcpy(buf, p, l + 1);
    free(p);
    return buf;
}

static SYSV char *sh_realpath(const char *path, char *out) {
    wchar_t *w = lx_path(path);
    if (!w) { lx_errno = LX_ENOENT; return NULL; }
    wchar_t full[1024];
    DWORD n = GetFullPathNameW(w, ARRAY_LEN(full), full, NULL);
    DWORD a = GetFileAttributesW(full);
    free(w);
    if (!n || a == INVALID_FILE_ATTRIBUTES) { lx_errno = LX_ENOENT; return NULL; }
    char *p = lx_path_from_win(full);
    if (!out) out = gh_malloc(4096);
    snprintf(out, 4096, "%s", p);
    free(p);
    return out;
}
static SYSV char *sh___realpath_chk(const char *path, char *out, size_t n) { return sh_realpath(path, out); }

static SYSV unsigned sh_umask(unsigned m) { return 022; }

/* ================= directories ================= */
typedef struct {
    HANDLE find;
    WIN32_FIND_DATAW data;
    bool first, done;
    uint8_t ent[280];  /* struct dirent64: d_ino, d_off, d_reclen, d_type, d_name[256] */
    int64_t off;
} lx_dir;

static SYSV lx_dir *sh_opendir(const char *path) {
    wchar_t *w = lx_path(path);
    if (!w) { lx_errno = LX_ENOENT; return NULL; }
    size_t n = wcslen(w) + 3;
    wchar_t *pat = malloc(n * sizeof *pat);
    swprintf(pat, n, L"%ls\\*", w);
    free(w);
    lx_dir *d = gh_calloc(1, sizeof *d);  /* game heap: checkpoints restore it */
    d->find = FindFirstFileW(pat, &d->data);
    free(pat);
    if (d->find == INVALID_HANDLE_VALUE) {
        lx_errno = lx_errno_from_win32(GetLastError());
        gh_free(d);
        return NULL;
    }
    d->first = true;
    return d;
}

static SYSV void *sh_readdir(lx_dir *d) {
    if (d->done) return NULL;
    if (!d->first && !FindNextFileW(d->find, &d->data)) { d->done = true; return NULL; }
    d->first = false;
    memset(d->ent, 0, sizeof d->ent);
    uint64_t ino = ++d->off;
    memcpy(d->ent + 0, &ino, 8);
    memcpy(d->ent + 8, &d->off, 8);
    uint16_t reclen = sizeof d->ent;
    memcpy(d->ent + 16, &reclen, 2);
    d->ent[18] = (d->data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 4 /* DT_DIR */ : 8 /* DT_REG */;
    WideCharToMultiByte(CP_UTF8, 0, d->data.cFileName, -1, (char *)d->ent + 19, 256, NULL, NULL);
    return d->ent;
}

static SYSV int sh_closedir(lx_dir *d) {
    if (!d) return lx_fail(LX_EBADF);
    FindClose(d->find);
    gh_free(d);
    return 0;
}

/* ================= mmap ================= */
#define LX_MAP_SHARED 0x01
#define LX_MAP_PRIVATE 0x02
#define LX_MAP_FIXED 0x10
#define LX_MAP_ANONYMOUS 0x20

static DWORD prot_to_page(int prot) {
    switch (prot & 7) {
    case 0: return PAGE_NOACCESS;
    case 1: return PAGE_READONLY;
    case 3: return PAGE_READWRITE;
    case 4: return PAGE_EXECUTE;
    case 5: return PAGE_EXECUTE_READ;
    default: return PAGE_EXECUTE_READWRITE;
    }
}

/* Live mappings, for checkpoints (snapshot.c): their contents are part of
 * the game's state. While a checkpoint exists, unmapping only forgets a
 * mapping (a load may bring back the game's pointers into it); the memory
 * is released at the next save, and mappings made after a save are released
 * by a load. */
typedef struct { uint8_t *addr; size_t len; bool live, born; } lx_map;
static lx_map *g_maps;
static size_t g_nmaps, g_capmaps;
static SRWLOCK g_map_lock = SRWLOCK_INIT;

static void map_add(void *p, size_t len) {
    AcquireSRWLockExclusive(&g_map_lock);
    if (g_nmaps == g_capmaps) {
        g_capmaps = g_capmaps ? g_capmaps * 2 : 64;
        g_maps = realloc(g_maps, g_capmaps * sizeof *g_maps);
    }
    g_maps[g_nmaps++] = (lx_map){p, len, true, snapshot_exists()};
    ReleaseSRWLockExclusive(&g_map_lock);
}

typedef struct { int key; size_t size; void *mem; int attach; } shm_seg;
static shm_seg g_shm[32];

/* Each live mapping and shared memory segment, for the snapshot to copy. */
void fs_maps_each(void (*fn)(void *ctx, uint8_t *addr, size_t len), void *ctx) {
    AcquireSRWLockShared(&g_map_lock);
    for (size_t i = 0; i < g_nmaps; i++)
        if (g_maps[i].live) fn(ctx, g_maps[i].addr, g_maps[i].len);
    ReleaseSRWLockShared(&g_map_lock);
    for (int i = 0; i < 32; i++)
        if (g_shm[i].mem) fn(ctx, g_shm[i].mem, g_shm[i].size ? g_shm[i].size : 4096);
}
static void map_release(lx_map *m) {
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(m->addr, &mbi, sizeof mbi) && mbi.AllocationBase == m->addr) VirtualFree(m->addr, 0, MEM_RELEASE);
    else VirtualFree(m->addr, m->len, MEM_DECOMMIT);
}
/* After a save: unmapped ones go now; after a load: ones made since the save
 * go, and the unmapped ones are live again. */
void fs_maps_saved(void) {
    AcquireSRWLockExclusive(&g_map_lock);
    size_t k = 0;
    for (size_t i = 0; i < g_nmaps; i++) {
        if (!g_maps[i].live) { map_release(&g_maps[i]); continue; }
        g_maps[i].born = false;
        g_maps[k++] = g_maps[i];
    }
    g_nmaps = k;
    ReleaseSRWLockExclusive(&g_map_lock);
}
void fs_maps_loaded(void) {
    AcquireSRWLockExclusive(&g_map_lock);
    size_t k = 0;
    for (size_t i = 0; i < g_nmaps; i++) {
        if (g_maps[i].born) { map_release(&g_maps[i]); continue; }
        g_maps[i].live = true;
        g_maps[k++] = g_maps[i];
    }
    g_nmaps = k;
    ReleaseSRWLockExclusive(&g_map_lock);
}

static SYSV void *sh_mmap64(void *addr, size_t len, int prot, int flags, int fd, int64_t off) {
    void *p = VirtualAlloc((flags & LX_MAP_FIXED) ? addr : NULL, len, MEM_RESERVE | MEM_COMMIT,
                           prot ? PAGE_EXECUTE_READWRITE : PAGE_NOACCESS);
    if (!p) { lx_errno = LX_ENOMEM; return (void *)-1; }
    LOGD("mmap(%zu bytes, prot %d, flags %#x) = %p", len, prot, flags, p);
    if (prot) map_add(p, len);
    if (!(flags & LX_MAP_ANONYMOUS)) {
        /* File mapping: copy the contents (private snapshot). */
        fd_entry *e = fd_get(fd);
        if (!e || e->kind != FDK_FILE) { VirtualFree(p, 0, MEM_RELEASE); lx_errno = LX_EBADF; return (void *)-1; }
        if (flags & LX_MAP_SHARED) LOGW("mmap(MAP_SHARED) of '%s' is a private copy", e->lxpath ? e->lxpath : "?");
        OVERLAPPED ov = {.Offset = (DWORD)off, .OffsetHigh = (DWORD)(off >> 32)};
        DWORD got;
        ReadFile(e->h, p, (DWORD)len, &got, &ov);
    }
    return p;
}
static SYSV int sh_munmap(void *addr, size_t len) {
    AcquireSRWLockExclusive(&g_map_lock);
    lx_map *m = NULL;
    for (size_t i = 0; i < g_nmaps && !m; i++)
        if (g_maps[i].live && g_maps[i].addr == addr) m = &g_maps[i];
    if (m && snapshot_exists() && !m->born) {  /* keep it for the checkpoint */
        m->live = false;
        ReleaseSRWLockExclusive(&g_map_lock);
        return 0;
    }
    if (m) *m = g_maps[--g_nmaps];
    ReleaseSRWLockExclusive(&g_map_lock);
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(addr, &mbi, sizeof mbi) && mbi.AllocationBase == addr) VirtualFree(addr, 0, MEM_RELEASE);
    else VirtualFree(addr, len, MEM_DECOMMIT);
    return 0;
}
static SYSV int sh_mprotect(void *addr, size_t len, int prot) {
    DWORD old;
    return VirtualProtect(addr, len, prot_to_page(prot), &old) ? 0 : lx_fail(LX_EINVAL);
}

/* ================= System V shared memory (in-process only) ================= */
static SYSV int sh_shmget(int key, size_t size, int flags) {
    for (int i = 0; i < 32; i++)
        if (g_shm[i].mem && key != 0 && g_shm[i].key == key) return i;
    for (int i = 0; i < 32; i++) {
        if (!g_shm[i].mem) {
            g_shm[i].key = key;
            g_shm[i].size = size;
            g_shm[i].mem = VirtualAlloc(NULL, size ? size : 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            LOGD("shmget(key %#x, %zu bytes) = %d at %p", key, size, i, g_shm[i].mem);
            return i;
        }
    }
    return lx_fail(LX_ENOSPC);
}
static SYSV void *sh_shmat(int id, const void *addr, int flags) {
    if (id < 0 || id >= 32 || !g_shm[id].mem) { lx_errno = LX_EINVAL; return (void *)-1; }
    g_shm[id].attach++;
    return g_shm[id].mem;
}
static SYSV int sh_shmdt(const void *addr) { return 0; }
static SYSV int sh_shmctl(int id, int cmd, void *buf) {
    if (cmd == 0 /* IPC_RMID */ && id >= 0 && id < 32) return 0;
    if (buf) memset(buf, 0, 112);
    return 0;
}

/* ================= termios (no serial ports: report "not a tty") ================= */
static SYSV int sh_tcgetattr(int fd, void *t) { return lx_fail(LX_ENOTTY); }
static SYSV int sh_tcsetattr(int fd, int act, const void *t) { return lx_fail(LX_ENOTTY); }
static SYSV int sh_tcflush(int fd, int q) { return lx_fail(LX_ENOTTY); }
static SYSV int sh_tcdrain(int fd) { return lx_fail(LX_ENOTTY); }
static SYSV int sh_cfsetispeed(void *t, unsigned s) { return 0; }
static SYSV int sh_cfsetospeed(void *t, unsigned s) { return 0; }
static SYSV unsigned sh_cfgetispeed(const void *t) { return 0; }
static SYSV int sh_ttyname_r(int fd, char *buf, size_t n) { return LX_ENOTTY; }

/* ================= mount table / utmp (empty) ================= */
static SYSV void *sh_setmntent(const char *f, const char *m) { return NULL; }
static SYSV void *sh_getmntent(void *f) { return NULL; }
static SYSV int sh_endmntent(void *f) { return 1; }
static SYSV void sh_setutent(void) {}
static SYSV void sh_endutent(void) {}
static SYSV int sh_getutent_r(void *buf, void **res) { *res = NULL; return -1; }

/* ================= timerfd (not supported) ================= */
static SYSV int sh_timerfd_create(int clk, int flags) { STUB_ONCE("timerfd_create"); return lx_fail(LX_ENOSYS); }
static SYSV int sh_timerfd_settime(int fd, int flags, const void *n, void *o) { return lx_fail(LX_EBADF); }

static const shim_entry k_fs[] = {
    SHIM_AS("open", sh_open_va), SHIM_AS("open64", sh_open_va), SHIM(__open_2), SHIM_AS("__open64_2", sh___open_2),
    SHIM(close), SHIM(read), SHIM(write), SHIM(writev), SHIM(lseek), SHIM_AS("lseek64", sh_lseek), SHIM(ftruncate),
    SHIM_AS("ftruncate64", sh_ftruncate), SHIM(fdatasync), SHIM_AS("fsync", sh_fdatasync), SHIM(sync), SHIM(flock),
    SHIM(dup), SHIM(pipe), SHIM(fcntl), SHIM(ioctl),
    SHIM(__xstat), SHIM_AS("__xstat64", sh___xstat), SHIM_AS("__lxstat", sh___xstat), SHIM_AS("__lxstat64", sh___xstat),
    SHIM(__fxstat), SHIM_AS("__fxstat64", sh___fxstat), SHIM(stat), SHIM_AS("lstat", sh_stat), SHIM(fstat),
    SHIM(statvfs64), SHIM_AS("statvfs", sh_statvfs64),
    SHIM(access), SHIM(rmdir), SHIM(unlink), SHIM(chdir), SHIM(mkdir), SHIM(rename), SHIM(symlink), SHIM(readlink),
    SHIM(getcwd), SHIM(realpath), SHIM(__realpath_chk), SHIM(umask),
    SHIM(opendir), SHIM(readdir), SHIM_AS("readdir64", sh_readdir), SHIM(closedir),
    SHIM(mmap64), SHIM_AS("mmap", sh_mmap64), SHIM(munmap), SHIM(mprotect),
    SHIM(shmget), SHIM(shmat), SHIM(shmdt), SHIM(shmctl),
    SHIM(tcgetattr), SHIM(tcsetattr), SHIM(tcflush), SHIM(tcdrain), SHIM(cfsetispeed), SHIM(cfsetospeed),
    SHIM(cfgetispeed), SHIM(ttyname_r),
    SHIM(setmntent), SHIM(getmntent), SHIM(endmntent), SHIM(setutent), SHIM(endutent), SHIM(getutent_r),
    SHIM(timerfd_create), SHIM(timerfd_settime),
};

SHIM_TABLE(fs) {
    fd_init_std();
    REGISTER_TABLE(k_fs);
}
