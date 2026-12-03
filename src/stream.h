#pragma once
#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Online play by streaming (stream_host.cpp, stream_client.cpp).
 *
 * The host runs the game. When a guest connects, every frame the game draws
 * is scaled to the stream size, encoded to H.264 and sent over UDP together
 * with the game's sound; the guest sends back its gun position and buttons,
 * which the host feeds to the game as player 2. Both ends of a session are
 * fireteam.exe: the guest runs it as a client (--join, or Join in the F1
 * menu), which needs no game files. */

/* ---- packets (all little-endian) ---- */
#define ST_MAGIC 0x5446u       /* "FT" */
#define ST_VERSION 1
#define ST_MAX_PACKET 1200
#define ST_FRAG_PAYLOAD 1120
enum {
    ST_HELLO = 1,    /* guest -> host: token[6], version u16 (repeated until WELCOME) */
    ST_WELCOME,      /* host -> guest: w u16, h u16, fps u16, audio rate u32, channels u8 */
    ST_VIDEO,        /* host -> guest: frame u32, frag u16, nfrags u16, key u8, pad[3], payload */
    ST_AUDIO,        /* host -> guest: seq u32, frames u16, pad u16, s16 stereo PCM */
    ST_INPUT,        /* guest -> host: seq u32, x u16, y u16 (0..65535 across the picture), buttons u32 */
    ST_KEYREQ,       /* guest -> host: a keyframe is needed (packets were lost) */
    ST_PING,         /* either way: t u64; answered with PONG carrying the same t */
    ST_PONG,
    ST_BYE,          /* either way: the session ends */
    ST_FULL,         /* host -> guest: another player is already connected */
    ST_PUNCH,        /* host -> guest's public address (from its reply code): opens the host's
                        router for the guest's HELLOs; the guest ignores it */
};
typedef struct {
    uint16_t magic;
    uint8_t type, flags;
    uint32_t session;  /* chosen by the host in WELCOME; 0 before that */
} st_header;
/* Guest buttons (they are player 2's on the host). */
enum { ST_BTN_TRIGGER = 1, ST_BTN_RELOAD = 2, ST_BTN_GRENADE = 4, ST_BTN_START = 8, ST_BTN_COIN = 16 };

/* ---- host (in the game) ---- */
typedef enum { HOST_OFF, HOST_STARTING, HOST_WAITING, HOST_CONNECTED, HOST_FAILED } host_state;
void stream_host_start(void);                 /* opens the port and makes a join code (in the background) */
void stream_host_stop(void);
host_state stream_host_state(char *code, size_t ncode, char *detail, size_t ndetail);
void stream_host_frame(void);                 /* swap hook: send this frame if a guest is connected */
/* Player 2's input from the guest: position 0..1 across the picture and
 * ST_BTN_* buttons. False when no guest is connected. */
bool stream_remote_input(float *x, float *y, uint32_t *buttons);
/* The guest's reply code, when the host's router drops the guest's packets:
 * the host sends to the guest's address for a while so both routers let the
 * other side in. False (with a message) if the code isn't usable. */
bool stream_host_reply(const char *code, char *msg, size_t n);
/* FMOD's mixer calls this with the final mix (interleaved float). */
void stream_host_audio(const float *pcm, int frames, int channels, int rate);

/* ---- client (guest) ---- */
int stream_client_main(const char *code);     /* --join: runs the client window until it is closed */
typedef enum { CLIENT_IDLE, CLIENT_CONNECTING, CLIENT_CONNECTED, CLIENT_FAILED } client_state;
void stream_client_join(const char *code);    /* from the client's menu */
void stream_client_leave(void);
/* While connecting is taking a while: the reply code for the host to paste. */
bool stream_client_reply(char *code, size_t n);
client_state stream_client_state(char *detail, size_t n);
bool stream_client_mode(void);                /* this process is a client */

#ifdef __cplusplus
}
#endif
