/* Online play transport: a UDP socket, address discovery and join codes.
 *
 * Reaching a host behind a home router without a server of our own:
 *   - UPnP IGD: ask the router to forward the host's UDP port (most home
 *     routers allow it); the join code then carries the router's external
 *     address;
 *   - otherwise STUN (a public server reports the address the socket is seen
 *     from), which works when the router keeps the same public port for the
 *     socket and accepts packets from new senders on it;
 *   - and the LAN address, for players on the same network.
 * When the host's router drops packets from new senders, the guest sends back
 * a reply code (its own public address, from STUN): then both ends send to
 * each other, and each router lets the other side's packets in as replies
 * ("hole punching"). That needs routers that keep one public port per socket.
 * A join code is 20 bytes in Crockford base32: public address, LAN address,
 * a 6-byte secret (so only people with the code can join) and a checksum.
 * A reply code is 10 bytes: the guest's public address, 2 bytes of the
 * host's secret (so it can't be used with a different hosting session) and a
 * checksum. */
#include "netplay.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#include <windows.h>
#include <bcrypt.h>
#include <ctype.h>

static SOCKET g_sock = INVALID_SOCKET;
static bool g_wsa;
static char g_upnp_control[512], g_upnp_service[128];
static uint16_t g_upnp_port;

static void wsa_init(void) {
    if (g_wsa) return;
    WSADATA w;
    g_wsa = WSAStartup(MAKEWORD(2, 2), &w) == 0;
}

void np_random(void *buf, size_t n) { BCryptGenRandom(NULL, buf, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG); }

bool np_is_private(uint32_t ip) {
    uint32_t h = ntohl(ip);
    return (h >> 24) == 10 || (h >> 20) == 0xAC1 || (h >> 16) == 0xC0A8 || (h >> 16) == 0xA9FE || (h >> 24) == 127;
}

const char *np_addr_str(const np_addr *a) {
    static __declspec(thread) char bufs[4][32];
    static __declspec(thread) int next;
    char *s = bufs[next++ & 3];  /* a few at once in one log line */
    const uint8_t *b = (const uint8_t *)&a->ip;
    snprintf(s, 32, "%u.%u.%u.%u:%u", b[0], b[1], b[2], b[3], ntohs(a->port));
    return s;
}

bool np_open(uint16_t port) {
    wsa_init();
    np_close();
    g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_sock == INVALID_SOCKET) return false;
    struct sockaddr_in sa = {0};
    sa.sin_family = AF_INET;
    sa.sin_port = port;
    if (bind(g_sock, (struct sockaddr *)&sa, sizeof sa)) {
        LOGW("net: bind to port %u failed (%d)", ntohs(port), WSAGetLastError());
        np_close();
        return false;
    }
    int big = 4 << 20;
    setsockopt(g_sock, SOL_SOCKET, SO_SNDBUF, (char *)&big, sizeof big);
    setsockopt(g_sock, SOL_SOCKET, SO_RCVBUF, (char *)&big, sizeof big);
    /* A closed peer port makes Windows report WSAECONNRESET on the next
     * recvfrom; that is not an error for a datagram protocol. */
    BOOL off = FALSE;
    DWORD ret;
    WSAIoctl(g_sock, SIO_UDP_CONNRESET, &off, sizeof off, NULL, 0, &ret, NULL, NULL);
    LOGI("net: UDP port %u", ntohs(np_local_port()));
    return true;
}

void np_close(void) {
    if (g_sock != INVALID_SOCKET) closesocket(g_sock);
    g_sock = INVALID_SOCKET;
}

bool np_is_open(void) { return g_sock != INVALID_SOCKET; }

uint16_t np_local_port(void) {
    struct sockaddr_in sa;
    int len = sizeof sa;
    if (g_sock == INVALID_SOCKET || getsockname(g_sock, (struct sockaddr *)&sa, &len)) return 0;
    return sa.sin_port;
}

/* The address of the interface with the default route. */
uint32_t np_lan_ip(void) {
    wsa_init();
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return 0;
    struct sockaddr_in sa = {0};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(53);
    sa.sin_addr.s_addr = inet_addr("8.8.8.8");  /* no packet is sent: connect() only picks a route */
    uint32_t ip = 0;
    if (!connect(s, (struct sockaddr *)&sa, sizeof sa)) {
        struct sockaddr_in me;
        int len = sizeof me;
        if (!getsockname(s, (struct sockaddr *)&me, &len)) ip = me.sin_addr.s_addr;
    }
    closesocket(s);
    return ip;
}

bool np_send(const np_addr *to, const void *buf, int len) {
    if (g_sock == INVALID_SOCKET) return false;
    struct sockaddr_in sa = {0};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = to->ip;
    sa.sin_port = to->port;
    return sendto(g_sock, buf, len, 0, (struct sockaddr *)&sa, sizeof sa) == len;
}

int np_recv(void *buf, int cap, np_addr *from, int timeout_ms) {
    if (g_sock == INVALID_SOCKET) return 0;
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(g_sock, &fds);
    struct timeval tv = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
    if (select(0, &fds, NULL, NULL, &tv) <= 0) return 0;
    struct sockaddr_in sa;
    int len = sizeof sa;
    int n = recvfrom(g_sock, buf, cap, 0, (struct sockaddr *)&sa, &len);
    if (n <= 0) return 0;
    if (from) { from->ip = sa.sin_addr.s_addr; from->port = sa.sin_port; }
    return n;
}

/* ---- STUN (RFC 5389 binding request) ---- */

static bool stun_one(const char *host, const char *port, np_addr *pub) {
    struct addrinfo hints = {0}, *ai = NULL;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, port, &hints, &ai) || !ai) return false;
    np_addr server = {((struct sockaddr_in *)ai->ai_addr)->sin_addr.s_addr, ((struct sockaddr_in *)ai->ai_addr)->sin_port};
    freeaddrinfo(ai);
    uint8_t req[20] = {0x00, 0x01, 0x00, 0x00, 0x21, 0x12, 0xA4, 0x42};
    np_random(req + 8, 12);
    for (int attempt = 0; attempt < 3; attempt++) {
        np_send(&server, req, sizeof req);
        DWORD until = GetTickCount() + 500;
        for (;;) {
            int left = (int)(until - GetTickCount());
            if (left <= 0) break;
            uint8_t r[512];
            np_addr from;
            int n = np_recv(r, sizeof r, &from, left);
            if (n < 20 || from.ip != server.ip || memcmp(r + 8, req + 8, 12) || r[0] != 0x01 || r[1] != 0x01) continue;
            int len = (r[2] << 8) | r[3];
            for (int off = 20; off + 4 <= 20 + len && off + 4 <= n;) {
                int type = (r[off] << 8) | r[off + 1], alen = (r[off + 2] << 8) | r[off + 3];
                const uint8_t *v = r + off + 4;
                if (off + 4 + alen > n) break;
                if ((type == 0x0020 || type == 0x0001) && alen >= 8 && v[1] == 0x01) {
                    uint16_t p = (uint16_t)((v[2] << 8) | v[3]);
                    uint32_t ip = ((uint32_t)v[4] << 24) | (v[5] << 16) | (v[6] << 8) | v[7];
                    if (type == 0x0020) { p ^= 0x2112; ip ^= 0x2112A442; }
                    pub->port = htons(p);
                    pub->ip = htonl(ip);
                    return true;
                }
                off += 4 + ((alen + 3) & ~3);
            }
        }
    }
    return false;
}

bool np_stun2(np_addr *pub, int *same_port) {
    *same_port = -1;
    if (g_sock == INVALID_SOCKET) return false;
    static const char *servers[][2] = {{"stun.l.google.com", "19302"}, {"stun.cloudflare.com", "3478"}};
    np_addr got[2];
    int ngot = 0;
    for (size_t i = 0; i < ARRAY_LEN(servers); i++)
        if (stun_one(servers[i][0], servers[i][1], &got[ngot])) {
            LOGI("net: public address %s (STUN %s)", np_addr_str(&got[ngot]), servers[i][0]);
            ngot++;
        }
    if (!ngot) { LOGW("net: no STUN server answered"); return false; }
    *pub = got[0];
    if (ngot == 2) {
        *same_port = got[0].ip == got[1].ip && got[0].port == got[1].port;
        if (!*same_port)
            LOGW("net: the router gives this PC a different public port for each server it talks to; connecting without a forwarded port may not work");
    }
    return true;
}

bool np_stun(np_addr *pub) {
    int same;
    return np_stun2(pub, &same);
}

/* ---- UPnP IGD port mapping ---- */

/* Minimal HTTP/1.0 over TCP: returns the malloc'd response body or NULL. */
static char *http(const char *url, const char *method, const char *soapaction, const char *body) {
    char host[128], path[384];
    unsigned port = 80;
    if (sscanf(url, "http://%127[^:/]:%u%383s", host, &port, path) < 3 && sscanf(url, "http://%127[^/]%383s", host, path) < 2)
        return NULL;
    struct addrinfo hints = {0}, *ai = NULL;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char ps[8];
    snprintf(ps, sizeof ps, "%u", port);
    if (getaddrinfo(host, ps, &hints, &ai) || !ai) return NULL;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    DWORD to = 2000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char *)&to, sizeof to);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (char *)&to, sizeof to);
    bool ok = s != INVALID_SOCKET && !connect(s, ai->ai_addr, (int)ai->ai_addrlen);
    freeaddrinfo(ai);
    if (!ok) { if (s != INVALID_SOCKET) closesocket(s); return NULL; }
    char head[1024];
    int blen = body ? (int)strlen(body) : 0;
    int hl = snprintf(head, sizeof head,
                      "%s %s HTTP/1.0\r\nHost: %s:%u\r\nConnection: close\r\n%s%s%s%s",
                      method, path, host, port,
                      body ? "Content-Type: text/xml; charset=\"utf-8\"\r\n" : "",
                      soapaction ? "SOAPAction: \"" : "", soapaction ? soapaction : "", soapaction ? "\"\r\n" : "");
    hl += snprintf(head + hl, sizeof head - hl, "Content-Length: %d\r\n\r\n", blen);
    send(s, head, hl, 0);
    if (blen) send(s, body, blen, 0);
    size_t cap = 1 << 16, len = 0;
    char *buf = malloc(cap);
    for (int n; (n = recv(s, buf + len, (int)(cap - len - 1), 0)) > 0;) {
        len += n;
        if (len + 1 >= cap) break;
    }
    closesocket(s);
    buf[len] = 0;
    char *b = strstr(buf, "\r\n\r\n");
    if (!b || !strstr(buf, " 200 ")) { free(buf); return NULL; }
    memmove(buf, b + 4, len - (b + 4 - buf) + 1);
    return buf;
}

static bool xml_value(const char *xml, const char *tag, char *out, size_t n) {
    char open[64];
    snprintf(open, sizeof open, "<%s>", tag);
    const char *a = strstr(xml, open);
    if (!a) return false;
    a += strlen(open);
    const char *b = strstr(a, "</");
    if (!b || (size_t)(b - a) >= n) return false;
    memcpy(out, a, b - a);
    out[b - a] = 0;
    return true;
}

/* SSDP discovery, then the WANIPConnection (or WANPPPConnection) control URL. */
static bool upnp_find(void) {
    if (g_upnp_control[0]) return true;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return false;
    struct sockaddr_in mc = {0};
    mc.sin_family = AF_INET;
    mc.sin_port = htons(1900);
    mc.sin_addr.s_addr = inet_addr("239.255.255.250");
    static const char *targets[] = {"urn:schemas-upnp-org:device:InternetGatewayDevice:1",
                                    "urn:schemas-upnp-org:service:WANIPConnection:1"};
    for (size_t i = 0; i < ARRAY_LEN(targets); i++) {
        char msg[256];
        int n = snprintf(msg, sizeof msg, "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 1\r\nST: %s\r\n\r\n", targets[i]);
        sendto(s, msg, n, 0, (struct sockaddr *)&mc, sizeof mc);
    }
    char location[512] = "";
    DWORD until = GetTickCount() + 1500;
    while (!location[0] && (int)(until - GetTickCount()) > 0) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(s, &fds);
        int left = (int)(until - GetTickCount());
        struct timeval tv = {0, left * 1000};
        if (select(0, &fds, NULL, NULL, &tv) <= 0) break;
        char r[2048];
        int n = recv(s, r, sizeof r - 1, 0);
        if (n <= 0) continue;
        r[n] = 0;
        for (char *line = strtok(r, "\r\n"); line; line = strtok(NULL, "\r\n"))
            if (!_strnicmp(line, "location:", 9)) {
                char *v = line + 9;
                while (*v == ' ') v++;
                snprintf(location, sizeof location, "%s", v);
            }
    }
    closesocket(s);
    if (!location[0]) { LOGI("net: no UPnP router found"); return false; }
    char *desc = http(location, "GET", NULL, NULL);
    if (!desc) return false;
    static const char *services[] = {"urn:schemas-upnp-org:service:WANIPConnection:1", "urn:schemas-upnp-org:service:WANIPConnection:2",
                                     "urn:schemas-upnp-org:service:WANPPPConnection:1"};
    for (size_t i = 0; i < ARRAY_LEN(services) && !g_upnp_control[0]; i++) {
        const char *svc = strstr(desc, services[i]);
        if (!svc) continue;
        char ctl[384];
        if (!xml_value(svc, "controlURL", ctl, sizeof ctl)) continue;
        snprintf(g_upnp_service, sizeof g_upnp_service, "%s", services[i]);
        if (!strncmp(ctl, "http://", 7)) snprintf(g_upnp_control, sizeof g_upnp_control, "%s", ctl);
        else {
            /* relative to the description's host */
            char base[256];
            const char *p = strstr(location + 7, "/");
            size_t bl = p ? (size_t)(p - location) : strlen(location);
            if (bl >= sizeof base) bl = sizeof base - 1;
            memcpy(base, location, bl);
            base[bl] = 0;
            snprintf(g_upnp_control, sizeof g_upnp_control, "%s%s%s", base, ctl[0] == '/' ? "" : "/", ctl);
        }
    }
    free(desc);
    if (!g_upnp_control[0]) LOGI("net: UPnP router has no WAN connection service");
    return g_upnp_control[0] != 0;
}

static char *soap(const char *action, const char *args) {
    char body[2048], sa[256];
    snprintf(body, sizeof body,
             "<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
             "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:%s xmlns:u=\"%s\">%s</u:%s></s:Body></s:Envelope>",
             action, g_upnp_service, args, action);
    snprintf(sa, sizeof sa, "%s#%s", g_upnp_service, action);
    return http(g_upnp_control, "POST", sa, body);
}

bool np_upnp_map(np_addr *ext) {
    if (g_sock == INVALID_SOCKET || !upnp_find()) return false;
    uint32_t lan = np_lan_ip();
    const uint8_t *b = (const uint8_t *)&lan;
    uint16_t port = ntohs(np_local_port());
    char args[1024];
    snprintf(args, sizeof args,
             "<NewRemoteHost></NewRemoteHost><NewExternalPort>%u</NewExternalPort><NewProtocol>UDP</NewProtocol>"
             "<NewInternalPort>%u</NewInternalPort><NewInternalClient>%u.%u.%u.%u</NewInternalClient>"
             "<NewEnabled>1</NewEnabled><NewPortMappingDescription>Raven Claw</NewPortMappingDescription>"
             "<NewLeaseDuration>%u</NewLeaseDuration>",
             port, port, b[0], b[1], b[2], b[3], 4 * 3600u);
    /* A 4-hour lease, so a crash can't leave the port open for good; some
     * routers only take permanent mappings (removed again when hosting stops). */
    char *r = soap("AddPortMapping", args);
    if (!r) {
        char *lease = strstr(args, "<NewLeaseDuration>");
        if (lease) strcpy(lease, "<NewLeaseDuration>0</NewLeaseDuration>");
        r = soap("AddPortMapping", args);
    }
    if (!r) { LOGI("net: the router refused the UPnP port mapping"); return false; }
    free(r);
    g_upnp_port = port;
    char ip[64] = "";
    r = soap("GetExternalIPAddress", "");
    if (r) { xml_value(r, "NewExternalIPAddress", ip, sizeof ip); free(r); }
    ext->ip = ip[0] ? inet_addr(ip) : 0;
    ext->port = htons(port);
    LOGI("net: router forwards UDP port %u (UPnP), external address %s", port, ip[0] ? ip : "unknown");
    return ext->ip != 0;
}

void np_upnp_unmap(void) {
    if (!g_upnp_port) return;
    char args[256];
    snprintf(args, sizeof args, "<NewRemoteHost></NewRemoteHost><NewExternalPort>%u</NewExternalPort><NewProtocol>UDP</NewProtocol>", g_upnp_port);
    char *r = soap("DeletePortMapping", args);
    free(r);
    g_upnp_port = 0;
}

/* ---- join codes ---- */

static const char k_b32[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";  /* Crockford: no I, L, O, U */

static uint16_t crc16(const uint8_t *p, size_t n) {
    uint16_t c = 0xFFFF;
    while (n--) {
        c ^= (uint16_t)*p++ << 8;
        for (int i = 0; i < 8; i++) c = c & 0x8000 ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
    }
    return c;
}

/* n bytes (a multiple of 5 bits: 10 or 20 here) as Crockford base32 in groups of 4. */
static void b32_format(const uint8_t *b, int nbytes, char *out, size_t n) {
    int nchars = nbytes * 8 / 5;
    size_t o = 0;
    for (int i = 0; i < nchars && o + 2 < n; i++) {
        int bit = i * 5, v = 0;
        for (int k = 0; k < 5; k++, bit++) v = (v << 1) | ((b[bit / 8] >> (7 - bit % 8)) & 1);
        if (i && i % 4 == 0) out[o++] = '-';
        out[o++] = k_b32[v];
    }
    out[o] = 0;
}

/* Exactly nbytes, checksum (last 2 bytes) correct. Dashes, spaces and line
 * breaks are ignored, and the letters people mix up (O, I, L) are read as digits. */
static bool b32_parse(const char *s, uint8_t *b, int nbytes) {
    memset(b, 0, (size_t)nbytes);
    int nbits = 0;
    for (; *s; s++) {
        char ch = (char)toupper((unsigned char)*s);
        if (ch == '-' || isspace((unsigned char)ch)) continue;
        if (ch == 'O') ch = '0';
        if (ch == 'I' || ch == 'L') ch = '1';
        const char *p = strchr(k_b32, ch);
        if (!p || nbits + 5 > nbytes * 8) return false;
        int v = (int)(p - k_b32);
        for (int k = 4; k >= 0; k--, nbits++) if ((v >> k) & 1) b[nbits / 8] |= (uint8_t)(0x80 >> (nbits % 8));
    }
    if (nbits != nbytes * 8) return false;
    uint16_t crc = crc16(b, (size_t)nbytes - 2);
    return b[nbytes - 2] == (uint8_t)(crc >> 8) && b[nbytes - 1] == (uint8_t)crc;
}

static void put_crc(uint8_t *b, int nbytes) {
    uint16_t crc = crc16(b, (size_t)nbytes - 2);
    b[nbytes - 2] = (uint8_t)(crc >> 8);
    b[nbytes - 1] = (uint8_t)crc;
}

void np_code_format(const np_code *c, char *out, size_t n) {
    uint8_t b[20];
    memcpy(b, &c->pub.ip, 4);
    memcpy(b + 4, &c->pub.port, 2);
    memcpy(b + 6, &c->lan.ip, 4);
    memcpy(b + 10, &c->lan.port, 2);
    memcpy(b + 12, c->token, 6);
    put_crc(b, 20);
    b32_format(b, 20, out, n);
}

bool np_code_parse(const char *s, np_code *c) {
    uint8_t b[20];
    if (!b32_parse(s, b, 20)) return false;
    memcpy(&c->pub.ip, b, 4);
    memcpy(&c->pub.port, b + 4, 2);
    memcpy(&c->lan.ip, b + 6, 4);
    memcpy(&c->lan.port, b + 10, 2);
    memcpy(c->token, b + 12, 6);
    return true;
}

void np_reply_format(const np_reply *r, char *out, size_t n) {
    uint8_t b[10];
    memcpy(b, &r->pub.ip, 4);
    memcpy(b + 4, &r->pub.port, 2);
    memcpy(b + 6, r->tie, 2);
    put_crc(b, 10);
    b32_format(b, 10, out, n);
}

bool np_reply_parse(const char *s, np_reply *r) {
    uint8_t b[10];
    if (!b32_parse(s, b, 10)) return false;
    memcpy(&r->pub.ip, b, 4);
    memcpy(&r->pub.port, b + 4, 2);
    memcpy(r->tie, b + 6, 2);
    return true;
}
