#pragma once
#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Online play transport (netplay.c): one UDP socket, the PC's addresses, and
 * join codes. Addresses and ports are in network byte order throughout. */

typedef struct {
    uint32_t ip;    /* network order */
    uint16_t port;  /* network order */
} np_addr;

/* What a join code carries: where the host can be reached (public address
 * as seen from the internet, and its LAN address for players on the same
 * network) and a secret only people with the code know. */
typedef struct {
    np_addr pub, lan;
    uint8_t token[6];
} np_code;

bool np_open(uint16_t port);                 /* bind a UDP socket (0 = any port) */
void np_close(void);
bool np_is_open(void);
uint16_t np_local_port(void);                /* network order */
uint32_t np_lan_ip(void);                    /* this PC's LAN IPv4, network order (0 if none) */
/* Public address of the socket, from a STUN server (blocks up to ~2 s). */
bool np_stun(np_addr *pub);
/* Asks two STUN servers; same_port is 1 when both saw the same public
 * address (the router keeps one public port per socket, which connecting with
 * a reply code needs), 0 when they differ, -1 when only one answered. */
bool np_stun2(np_addr *pub, int *same_port);
/* Ask the router (UPnP IGD) to forward the socket's port; returns the
 * router's external address on success. Blocks up to ~3 s. */
bool np_upnp_map(np_addr *ext);
void np_upnp_unmap(void);

bool np_send(const np_addr *to, const void *buf, int len);
/* Non-blocking unless timeout_ms > 0. Returns the length, 0 if nothing came. */
int np_recv(void *buf, int cap, np_addr *from, int timeout_ms);

/* A reply code (guest -> host) when the host's router drops the guest's
 * packets: the guest's public address, so the host sends to it too. */
typedef struct {
    np_addr pub;
    uint8_t tie[2];  /* the first 2 bytes of the host's token */
} np_reply;

void np_code_format(const np_code *c, char *out, size_t n);  /* "XXXX-XXXX-..." */
bool np_code_parse(const char *s, np_code *c);
void np_reply_format(const np_reply *r, char *out, size_t n);  /* "XXXX-XXXX-XXXX-XXXX" */
bool np_reply_parse(const char *s, np_reply *r);
void np_random(void *buf, size_t n);
const char *np_addr_str(const np_addr *a);
bool np_is_private(uint32_t ip);             /* a LAN address (10/8, 172.16/12, 192.168/16, 169.254/16, 127/8) */   /* "1.2.3.4:5678" (static buffer per thread) */

#ifdef __cplusplus
}
#endif
