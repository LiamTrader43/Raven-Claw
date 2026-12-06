/* BSD sockets on Winsock. Sockets live in the shared descriptor table so
 * read()/write()/close()/poll() work on them like on Linux. */
#include "lx.h"
#include "registry.h"
#include "lxthread.h"
#include <ws2tcpip.h>
#include <iphlpapi.h>

#define LX_AF_INET6 10
#define LX_SOCK_NONBLOCK 04000
#define LX_SOCK_CLOEXEC 02000000
#define LX_MSG_DONTWAIT 0x40
#define LX_MSG_NOSIGNAL 0x4000

static int af_to_win(int af) { return af == LX_AF_INET6 ? AF_INET6 : af; }
static int af_to_lx(int af) { return af == AF_INET6 ? LX_AF_INET6 : af; }

/* sockaddr_in6 has the same layout; only the family value differs. */
static void addr_to_win(const void *in, int len, struct sockaddr_storage *out) {
    memset(out, 0, sizeof *out);
    memcpy(out, in, len < (int)sizeof *out ? len : (int)sizeof *out);
    out->ss_family = (ADDRESS_FAMILY)af_to_win(((const uint16_t *)in)[0]);
}
static void addr_to_lx(struct sockaddr *a) {
    if (a) a->sa_family = (ADDRESS_FAMILY)af_to_lx(a->sa_family);
}

static int sock_fail(void) { return lx_fail(lx_errno_from_wsa(WSAGetLastError())); }

static fd_entry *sock_get(int fd) {
    fd_entry *e = fd_get(fd);
    if (!e) { lx_errno = LX_EBADF; return NULL; }
    if (e->kind != FDK_SOCKET) { lx_errno = LX_ENOTSOCK; return NULL; }
    return e;
}

int net_close_socket(fd_entry *e) {
    if (e->fdflags != -1) closesocket(e->s);
    return 0;
}

int net_set_nonblock(fd_entry *e, bool on) {
    u_long v = on;
    return ioctlsocket(e->s, FIONBIO, &v);
}

int net_ioctl(fd_entry *e, unsigned long req, void *arg) {
    switch (req) {
    case 0x5421: { /* FIONBIO */
        u_long v = *(int *)arg;
        if (ioctlsocket(e->s, FIONBIO, &v)) return sock_fail();
        if (v) e->oflags |= LX_O_NONBLOCK; else e->oflags &= ~LX_O_NONBLOCK;
        return 0;
    }
    case 0x541B: { /* FIONREAD */
        u_long v = 0;
        if (ioctlsocket(e->s, FIONREAD, &v)) return sock_fail();
        *(int *)arg = (int)v;
        return 0;
    }
    default:
        LOGD("socket ioctl %#lx unsupported", req);
        return lx_fail(LX_EINVAL);
    }
}

static int with_dontwait(fd_entry *e, int flags, bool *restore) {
    *restore = false;
    if ((flags & LX_MSG_DONTWAIT) && !(e->oflags & LX_O_NONBLOCK)) {
        net_set_nonblock(e, true);
        *restore = true;
    }
    return flags & ~(LX_MSG_DONTWAIT | LX_MSG_NOSIGNAL);
}

lx_ssize_t net_recv_fd(fd_entry *e, void *buf, size_t n, int flags) {
    bool restore;
    int wf = with_dontwait(e, flags, &restore);
    int r = recv(e->s, buf, (int)n, wf);
    int err = WSAGetLastError();
    if (restore) net_set_nonblock(e, false);
    if (r == SOCKET_ERROR) return lx_fail(lx_errno_from_wsa(err));
    return r;
}

lx_ssize_t net_send_fd(fd_entry *e, const void *buf, size_t n, int flags) {
    bool restore;
    int wf = with_dontwait(e, flags, &restore);
    int r = send(e->s, buf, (int)n, wf);
    int err = WSAGetLastError();
    if (restore) net_set_nonblock(e, false);
    if (r == SOCKET_ERROR) return lx_fail(lx_errno_from_wsa(err));
    return r;
}

static SYSV int sh_socket(int af, int type, int proto) {
    int base = type & 0xF;
    SOCKET s = socket(af_to_win(af), base, proto);
    if (s == INVALID_SOCKET) return sock_fail();
    int fd = fd_alloc(FDK_SOCKET);
    if (fd < 0) { closesocket(s); return -1; }
    fd_entry *e = fd_get(fd);
    e->s = s;
    e->oflags = LX_O_RDWR;
    if (type & LX_SOCK_NONBLOCK) { net_set_nonblock(e, true); e->oflags |= LX_O_NONBLOCK; }
    LOGD("socket(%d, %d, %d) = %d", af, type, proto, fd);
    return fd;
}

static SYSV int sh_bind(int fd, const void *addr, int len) {
    fd_entry *e = sock_get(fd);
    if (!e) return -1;
    struct sockaddr_storage a;
    addr_to_win(addr, len, &a);
    return bind(e->s, (struct sockaddr *)&a, len) ? sock_fail() : 0;
}
static SYSV int sh_connect(int fd, const void *addr, int len) {
    fd_entry *e = sock_get(fd);
    if (!e) return -1;
    struct sockaddr_storage a;
    addr_to_win(addr, len, &a);
    return connect(e->s, (struct sockaddr *)&a, len) ? sock_fail() : 0;
}
static SYSV int sh_listen(int fd, int backlog) {
    fd_entry *e = sock_get(fd);
    if (!e) return -1;
    return listen(e->s, backlog) ? sock_fail() : 0;
}
static SYSV int sh_accept(int fd, struct sockaddr *addr, int *len) {
    fd_entry *e = sock_get(fd);
    if (!e) return -1;
    SOCKET s = accept(e->s, addr, len);
    if (s == INVALID_SOCKET) return sock_fail();
    addr_to_lx(addr);
    int nfd = fd_alloc(FDK_SOCKET);
    if (nfd < 0) { closesocket(s); return -1; }
    fd_get(nfd)->s = s;
    fd_get(nfd)->oflags = LX_O_RDWR;
    return nfd;
}
static SYSV lx_ssize_t sh_send(int fd, const void *b, size_t n, int f) { fd_entry *e = sock_get(fd); return e ? net_send_fd(e, b, n, f) : -1; }
static SYSV lx_ssize_t sh_recv(int fd, void *b, size_t n, int f) { fd_entry *e = sock_get(fd); return e ? net_recv_fd(e, b, n, f) : -1; }
static SYSV lx_ssize_t sh_sendto(int fd, const void *b, size_t n, int f, const void *addr, int len) {
    fd_entry *e = sock_get(fd);
    if (!e) return -1;
    struct sockaddr_storage a;
    if (addr) addr_to_win(addr, len, &a);
    bool restore;
    int wf = with_dontwait(e, f, &restore);
    int r = sendto(e->s, b, (int)n, wf, addr ? (struct sockaddr *)&a : NULL, len);
    int err = WSAGetLastError();
    if (restore) net_set_nonblock(e, false);
    return r == SOCKET_ERROR ? lx_fail(lx_errno_from_wsa(err)) : r;
}
static SYSV lx_ssize_t sh_recvfrom(int fd, void *b, size_t n, int f, struct sockaddr *addr, int *len) {
    fd_entry *e = sock_get(fd);
    if (!e) return -1;
    bool restore;
    int wf = with_dontwait(e, f, &restore);
    int r = recvfrom(e->s, b, (int)n, wf, addr, len);
    int err = WSAGetLastError();
    if (restore) net_set_nonblock(e, false);
    if (r == SOCKET_ERROR) return lx_fail(lx_errno_from_wsa(err));
    addr_to_lx(addr);
    return r;
}
static SYSV int sh_shutdown(int fd, int how) {
    fd_entry *e = sock_get(fd);
    if (!e) return -1;
    return shutdown(e->s, how) ? sock_fail() : 0;
}
static SYSV int sh_getsockname(int fd, struct sockaddr *a, int *len) {
    fd_entry *e = sock_get(fd);
    if (!e) return -1;
    if (getsockname(e->s, a, len)) return sock_fail();
    addr_to_lx(a);
    return 0;
}
static SYSV int sh_getpeername(int fd, struct sockaddr *a, int *len) {
    fd_entry *e = sock_get(fd);
    if (!e) return -1;
    if (getpeername(e->s, a, len)) return sock_fail();
    addr_to_lx(a);
    return 0;
}

/* Linux SOL_SOCKET = 1 with different option numbers. */
static bool sockopt_to_win(int *level, int *opt) {
    if (*level != 1) return true;  /* IPPROTO_* levels and their options mostly match */
    *level = SOL_SOCKET;
    switch (*opt) {
    case 2: *opt = SO_REUSEADDR; return true;
    case 4: *opt = SO_ERROR; return true;
    case 6: *opt = SO_BROADCAST; return true;
    case 7: *opt = SO_SNDBUF; return true;
    case 8: *opt = SO_RCVBUF; return true;
    case 9: *opt = SO_KEEPALIVE; return true;
    case 13: *opt = SO_LINGER; return true;
    case 20: *opt = SO_RCVTIMEO; return true;
    case 21: *opt = SO_SNDTIMEO; return true;
    case 15: return false;  /* SO_REUSEPORT: no equivalent */
    default: return false;
    }
}

static SYSV int sh_setsockopt(int fd, int level, int opt, const void *val, int len) {
    fd_entry *e = sock_get(fd);
    if (!e) return -1;
    int wl = level, wo = opt;
    if (!sockopt_to_win(&wl, &wo)) { LOGD("setsockopt(%d,%d) ignored", level, opt); return 0; }
    if (wo == SO_RCVTIMEO || wo == SO_SNDTIMEO) {
        const lx_timeval *tv = val;
        DWORD ms = (DWORD)(tv->tv_sec * 1000 + tv->tv_usec / 1000);
        return setsockopt(e->s, wl, wo, (const char *)&ms, sizeof ms) ? sock_fail() : 0;
    }
    return setsockopt(e->s, wl, wo, val, len) ? sock_fail() : 0;
}

static SYSV int sh_getsockopt(int fd, int level, int opt, void *val, int *len) {
    fd_entry *e = sock_get(fd);
    if (!e) return -1;
    int wl = level, wo = opt;
    if (!sockopt_to_win(&wl, &wo)) { memset(val, 0, *len); return 0; }
    if (getsockopt(e->s, wl, wo, val, len)) return sock_fail();
    if (wo == SO_ERROR && *len >= 4) *(int *)val = *(int *)val ? lx_errno_from_wsa(*(int *)val) : 0;
    return 0;
}

/* ---- poll / select ---- */
typedef struct { int fd; short events, revents; } lx_pollfd;

static SYSV int sh_poll(lx_pollfd *fds, uint64_t n, int timeout) {
    WSAPOLLFD wp[64];
    int map[64], nw = 0, ready = 0;
    for (uint64_t i = 0; i < n; i++) {
        fds[i].revents = 0;
        fd_entry *e = fd_get(fds[i].fd);
        if (fds[i].fd < 0) continue;
        if (!e) { fds[i].revents = 0x20; ready++; continue; }  /* POLLNVAL */
        if (e->kind == FDK_SOCKET && nw < 64) {
            wp[nw].fd = e->s;
            wp[nw].events = (SHORT)(((fds[i].events & 1) ? POLLRDNORM : 0) | ((fds[i].events & 4) ? POLLWRNORM : 0));
            wp[nw].revents = 0;
            map[nw++] = (int)i;
        } else if (e->kind == FDK_FILE || e->kind == FDK_NULL || e->kind == FDK_CONSOLE) {
            fds[i].revents = fds[i].events & 5;
            if (fds[i].revents) ready++;
        } else if (e->kind == FDK_PIPE) {
            DWORD avail = 0;
            if ((fds[i].events & 1) && PeekNamedPipe(e->h, NULL, 0, NULL, &avail, NULL) && avail) fds[i].revents |= 1;
            if (fds[i].events & 4) fds[i].revents |= 4;
            if (fds[i].revents) ready++;
        }
    }
    if (nw) {
        if (!ready && timeout) lx_safe_begin();  /* a checkpoint may stop and restore this thread here */
        int r = WSAPoll(wp, nw, ready ? 0 : timeout);
        lx_safe_end();
        if (r == SOCKET_ERROR) return sock_fail();
        for (int k = 0; k < nw; k++) {
            short re = 0;
            if (wp[k].revents & (POLLRDNORM | POLLRDBAND)) re |= 1;
            if (wp[k].revents & POLLWRNORM) re |= 4;
            if (wp[k].revents & POLLERR) re |= 8;
            if (wp[k].revents & POLLHUP) re |= 0x10 | 1;
            if (wp[k].revents & POLLNVAL) re |= 0x20;
            fds[map[k]].revents = re;
            if (re) ready++;
        }
    } else if (!ready && timeout != 0) {
        lx_safe_begin();
        Sleep(timeout < 0 ? 100 : (DWORD)timeout);
        lx_safe_end();
    }
    return ready;
}

/* Linux fd_set: 1024-bit bitmap. */
typedef struct { uint64_t bits[16]; } lx_fdset;
#define LXFD_ISSET(s, i) ((s)->bits[(i) / 64] >> ((i) % 64) & 1)
#define LXFD_CLR(s, i) ((s)->bits[(i) / 64] &= ~(1ull << ((i) % 64)))

static SYSV int sh_select(int nfds, lx_fdset *r, lx_fdset *w, lx_fdset *x, lx_timeval *tv) {
    fd_set wr, ww, wx;
    FD_ZERO(&wr); FD_ZERO(&ww); FD_ZERO(&wx);
    int nsock = 0, ready = 0;
    lx_fdset ro = {0}, wo = {0};
    for (int i = 0; i < nfds && i < 1024; i++) {
        fd_entry *e = fd_get(i);
        if (!e) continue;
        bool in_r = r && LXFD_ISSET(r, i), in_w = w && LXFD_ISSET(w, i), in_x = x && LXFD_ISSET(x, i);
        if (e->kind == FDK_SOCKET) {
            if (in_r) FD_SET(e->s, &wr);
            if (in_w) FD_SET(e->s, &ww);
            if (in_x) FD_SET(e->s, &wx);
            if (in_r || in_w || in_x) nsock++;
        } else {
            /* Regular files are always ready; pipes when data is waiting. */
            DWORD avail = 1;
            if (e->kind == FDK_PIPE) PeekNamedPipe(e->h, NULL, 0, NULL, &avail, NULL);
            if (in_r && avail) { ro.bits[i / 64] |= 1ull << (i % 64); ready++; }
            if (in_w) { wo.bits[i / 64] |= 1ull << (i % 64); ready++; }
        }
    }
    DWORD ms = tv ? (DWORD)(tv->tv_sec * 1000 + tv->tv_usec / 1000) : INFINITE;
    if (nsock) {
        TIMEVAL t = {0, 0};
        if (!ready && tv) { t.tv_sec = (long)tv->tv_sec; t.tv_usec = (long)tv->tv_usec; }
        if (!ready) lx_safe_begin();
        int n = select(0, &wr, &ww, &wx, (ready || tv) ? &t : NULL);
        lx_safe_end();
        if (n == SOCKET_ERROR) return sock_fail();
    } else if (!ready) {
        lx_safe_begin();
        Sleep(ms == INFINITE ? 100 : ms);
        lx_safe_end();
    }
    for (int i = 0; i < nfds && i < 1024; i++) {
        fd_entry *e = fd_get(i);
        bool sock = e && e->kind == FDK_SOCKET;
        if (r && LXFD_ISSET(r, i)) { if (sock ? !FD_ISSET(e->s, &wr) : !LXFD_ISSET(&ro, i)) LXFD_CLR(r, i); else if (sock) ready++; }
        if (w && LXFD_ISSET(w, i)) { if (sock ? !FD_ISSET(e->s, &ww) : !LXFD_ISSET(&wo, i)) LXFD_CLR(w, i); else if (sock) ready++; }
        if (x && LXFD_ISSET(x, i)) { if (!sock || !FD_ISSET(e->s, &wx)) LXFD_CLR(x, i); else ready++; }
    }
    return ready;
}

/* ---- name resolution ---- */
/* Linux addrinfo: ai_addrlen is 4 bytes, and ai_addr precedes ai_canonname. */
typedef struct lx_addrinfo {
    int ai_flags, ai_family, ai_socktype, ai_protocol;
    uint32_t ai_addrlen;
    struct sockaddr *ai_addr;
    char *ai_canonname;
    struct lx_addrinfo *ai_next;
} lx_addrinfo;

static int eai_to_lx(int e) {
    switch (e) {
    case 0: return 0;
    case WSAHOST_NOT_FOUND: case WSANO_DATA: return -2;  /* EAI_NONAME */
    case WSATRY_AGAIN: return -3;                         /* EAI_AGAIN */
    case WSANO_RECOVERY: return -4;                       /* EAI_FAIL */
    case WSAEAFNOSUPPORT: return -6;                      /* EAI_FAMILY */
    case WSAESOCKTNOSUPPORT: return -7;                   /* EAI_SOCKTYPE */
    case WSATYPE_NOT_FOUND: return -8;                    /* EAI_SERVICE */
    case WSA_NOT_ENOUGH_MEMORY: return -10;               /* EAI_MEMORY */
    default: return -11;                                  /* EAI_SYSTEM */
    }
}

static SYSV int sh_getaddrinfo(const char *node, const char *svc, const lx_addrinfo *hints, lx_addrinfo **res) {
    struct addrinfo wh = {0}, *wr = NULL;
    if (hints) {
        wh.ai_flags = hints->ai_flags & 0x7;  /* PASSIVE, CANONNAME, NUMERICHOST match */
        if (hints->ai_flags & 0x400) wh.ai_flags |= AI_NUMERICSERV;
        wh.ai_family = af_to_win(hints->ai_family);
        wh.ai_socktype = hints->ai_socktype;
        wh.ai_protocol = hints->ai_protocol;
    }
    int r = getaddrinfo(node, svc, hints ? &wh : NULL, &wr);
    LOGD("getaddrinfo(%s, %s) = %d", node ? node : "(null)", svc ? svc : "(null)", r);
    if (r) return eai_to_lx(r);
    lx_addrinfo *head = NULL, **tail = &head;
    for (struct addrinfo *a = wr; a; a = a->ai_next) {
        lx_addrinfo *l = gh_calloc(1, sizeof *l + a->ai_addrlen);
        l->ai_flags = a->ai_flags;
        l->ai_family = af_to_lx(a->ai_family);
        l->ai_socktype = a->ai_socktype;
        l->ai_protocol = a->ai_protocol;
        l->ai_addrlen = (uint32_t)a->ai_addrlen;
        l->ai_addr = (struct sockaddr *)(l + 1);
        memcpy(l->ai_addr, a->ai_addr, a->ai_addrlen);
        addr_to_lx(l->ai_addr);
        l->ai_canonname = a->ai_canonname ? gh_strdup(a->ai_canonname) : NULL;
        *tail = l;
        tail = &l->ai_next;
    }
    freeaddrinfo(wr);
    *res = head;
    return 0;
}
static SYSV void sh_freeaddrinfo(lx_addrinfo *a) {
    while (a) {
        lx_addrinfo *n = a->ai_next;
        if (a->ai_canonname) gh_free(a->ai_canonname);
        gh_free(a);
        a = n;
    }
}
static SYSV int sh_getnameinfo(const void *sa, int salen, char *host, uint32_t hl, char *serv, uint32_t sl, int flags) {
    struct sockaddr_storage a;
    addr_to_win(sa, salen, &a);
    int r = getnameinfo((struct sockaddr *)&a, salen, host, hl, serv, sl, flags & 0x1F);
    return eai_to_lx(r);
}

/* struct hostent has the same field order; only the address type value differs. */
typedef struct { char *h_name; char **h_aliases; int h_addrtype, h_length; char **h_addr_list; } lx_hostent;
static SYSV lx_hostent *sh_gethostbyname(const char *name) {
    static __declspec(thread) lx_hostent h;
    struct hostent *w = gethostbyname(name);
    if (!w) return NULL;
    h.h_name = w->h_name;
    h.h_aliases = w->h_aliases;
    h.h_addrtype = af_to_lx(w->h_addrtype);
    h.h_length = w->h_length;
    h.h_addr_list = w->h_addr_list;
    return &h;
}
static SYSV int sh_gethostbyname_r(const char *name, lx_hostent *ret, char *buf, size_t bl, lx_hostent **res, int *herr) {
    lx_hostent *h = sh_gethostbyname(name);
    if (!h) { *res = NULL; if (herr) *herr = 1; return LX_ENOENT; }
    *ret = *h;
    *res = ret;
    return 0;
}
typedef struct { char *s_name; char **s_aliases; int s_port; char *s_proto; } lx_servent;
static SYSV lx_servent *sh_getservbyname(const char *name, const char *proto) {
    static __declspec(thread) lx_servent s;
    struct servent *w = getservbyname(name, proto);
    if (!w) return NULL;
    s.s_name = w->s_name; s.s_aliases = w->s_aliases; s.s_port = w->s_port; s.s_proto = w->s_proto;
    return &s;
}

static SYSV uint32_t sh_inet_addr(const char *s) { return inet_addr(s); }
static SYSV char *sh_inet_ntoa(struct in_addr a) { return inet_ntoa(a); }
static SYSV const char *sh_inet_ntop(int af, const void *src, char *dst, uint32_t n) {
    return inet_ntop(af_to_win(af), src, dst, n);
}
static SYSV int sh_inet_pton(int af, const char *src, void *dst) { return inet_pton(af_to_win(af), src, dst); }

/* ---- getifaddrs: IPv4 interfaces from GetAdaptersAddresses ---- */
typedef struct lx_ifaddrs {
    struct lx_ifaddrs *ifa_next;
    char *ifa_name;
    unsigned ifa_flags;
    struct sockaddr *ifa_addr, *ifa_netmask, *ifa_broadaddr;
    void *ifa_data;
} lx_ifaddrs;

static SYSV int sh_getifaddrs(lx_ifaddrs **out) {
    ULONG sz = 16384;
    IP_ADAPTER_ADDRESSES *aa = malloc(sz);
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_SKIP_MULTICAST, NULL, aa, &sz) != NO_ERROR) {
        free(aa);
        *out = NULL;
        return 0;
    }
    lx_ifaddrs *head = NULL, **tail = &head;
    int idx = 0;
    for (IP_ADAPTER_ADDRESSES *a = aa; a; a = a->Next) {
        for (IP_ADAPTER_UNICAST_ADDRESS *u = a->FirstUnicastAddress; u; u = u->Next) {
            lx_ifaddrs *i = gh_calloc(1, sizeof *i + 3 * sizeof(struct sockaddr_in) + 16);
            struct sockaddr_in *addr = (struct sockaddr_in *)(i + 1), *mask = addr + 1, *bcast = addr + 2;
            *addr = *(struct sockaddr_in *)u->Address.lpSockaddr;
            mask->sin_family = AF_INET;
            ConvertLengthToIpv4Mask(u->OnLinkPrefixLength, (PULONG)&mask->sin_addr.s_addr);
            bcast->sin_family = AF_INET;
            bcast->sin_addr.s_addr = addr->sin_addr.s_addr | ~mask->sin_addr.s_addr;
            i->ifa_name = (char *)(bcast + 1);
            snprintf(i->ifa_name, 16, a->IfType == IF_TYPE_SOFTWARE_LOOPBACK ? "lo" : "eth%d", idx);
            i->ifa_flags = 0x1 | 0x40 | (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK ? 0x8 : 0x2);  /* UP|RUNNING|LOOPBACK/BROADCAST */
            i->ifa_addr = (struct sockaddr *)addr;
            i->ifa_netmask = (struct sockaddr *)mask;
            i->ifa_broadaddr = (struct sockaddr *)bcast;
            *tail = i;
            tail = &i->ifa_next;
        }
        if (a->IfType != IF_TYPE_SOFTWARE_LOOPBACK) idx++;
    }
    free(aa);
    *out = head;
    return 0;
}
static SYSV void sh_freeifaddrs(lx_ifaddrs *i) {
    while (i) { lx_ifaddrs *n = i->ifa_next; gh_free(i); i = n; }
}

static uint8_t g_in6addr_any[16];

/* libiw's mode-name table (the game COPY-relocates it). */
static const char *g_iw_operation_mode[8] = {
    "Auto", "Ad-Hoc", "Managed", "Master", "Repeater", "Secondary", "Monitor", "Unknown/bug",
};

/* ---- wireless-tools (libiw): no wireless interfaces ---- */
static SYSV int sh_iw_sockets_open(void) { return sh_socket(2, 2, 0); }
static SYSV int sh_iw_get_basic_config(int s, const char *ifn, void *info) { return -1; }
static SYSV int sh_iw_get_range_info(int s, const char *ifn, void *range) { return -1; }
static SYSV int sh_iw_get_stats(int s, const char *ifn, void *stats, const void *range, int has_range) { return -1; }
static SYSV void sh_iw_init_event_stream(void *st, char *data, int len) { memset(st, 0, 24); }
static SYSV int sh_iw_extract_event_stream(void *st, void *iwe, int we_version) { return 0; }
static SYSV double sh_iw_freq2float(const void *f) { return 0; }
static SYSV int sh_iw_freq_to_channel(double f, const void *range) { return -1; }
static SYSV int sh_iw_channel_to_freq(int ch, double *f, const void *range) { return -1; }
static SYSV void sh_iw_print_bitrate(char *buf, int len, int rate) { snprintf(buf, len, "0 Mb/s"); }
static SYSV char *sh_iw_sawap_ntop(const void *sap, char *buf) { strcpy(buf, "00:00:00:00:00:00"); return buf; }
static SYSV char *sh_iw_ether_ntop(const void *e, char *buf) { strcpy(buf, "00:00:00:00:00:00"); return buf; }
static SYSV int sh_iw_check_mac_addr_type(int s, const char *ifn) { return -1; }

static const shim_entry k_net[] = {
    SHIM(socket), SHIM(bind), SHIM(connect), SHIM(listen), SHIM(accept), SHIM(send), SHIM(recv), SHIM(sendto),
    SHIM(recvfrom), SHIM(shutdown), SHIM(getsockname), SHIM(getpeername), SHIM(setsockopt), SHIM(getsockopt),
    SHIM(poll), SHIM(select),
    SHIM(getaddrinfo), SHIM(freeaddrinfo), SHIM(getnameinfo), SHIM(gethostbyname), SHIM(gethostbyname_r),
    SHIM(getservbyname), SHIM(inet_addr), SHIM(inet_ntoa), SHIM(inet_ntop), SHIM(inet_pton),
    SHIM(getifaddrs), SHIM(freeifaddrs), SHIM_AS("in6addr_any", g_in6addr_any),
    SHIM_AS("iw_operation_mode", g_iw_operation_mode),
    SHIM(iw_sockets_open), SHIM(iw_get_basic_config), SHIM(iw_get_range_info), SHIM(iw_get_stats),
    SHIM(iw_init_event_stream), SHIM(iw_extract_event_stream), SHIM(iw_freq2float), SHIM(iw_freq_to_channel),
    SHIM(iw_channel_to_freq), SHIM(iw_print_bitrate), SHIM(iw_sawap_ntop), SHIM(iw_ether_ntop),
    SHIM(iw_check_mac_addr_type),
};

SHIM_TABLE(net) {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    REGISTER_TABLE(k_net);
}
