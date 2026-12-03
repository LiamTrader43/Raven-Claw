// Online play, host side: accepts one guest (player 2), streams the game's
// picture and sound to it and takes its input.
//
// Threads:
//   game thread   stream_host_frame(): reads the game's frame (scaled to the
//                 stream size) into a one-slot mailbox when the encoder is free
//   encoder       BGRA -> NV12 -> H.264 (mfcodec) -> VIDEO packets
//   network       receives HELLO/INPUT/KEYREQ/PING/BYE, sends audio, times
//                 the guest out
//   FMOD mixer    stream_host_audio(): the final mix into a ring buffer
// Starting a host (port, router mapping, public address) runs on its own
// thread so the menu stays responsive.
// When the host's router drops packets from the guest (no forwarded port), the
// host pastes the guest's reply code: the network thread then sends PUNCH
// packets to the guest's public address, which makes the host's router let the
// guest's HELLOs in (and the guest's router already lets the host's packets in,
// since the guest has been sending to the host).

#include <windows.h>
#include <objbase.h>
#include <winsock2.h>
#include <atomic>
#include <mutex>
#include <vector>

extern "C" {
#include "stream.h"
#include "netplay.h"
#include "mfcodec.h"
#include "vfb.h"
}

extern "C" bool fmod_capture(bool on);  // shim/fmod.c

#define HOST_PORT 47300
#define STREAM_W 1280
#define STREAM_H 720
#define STREAM_FPS 60
#define STREAM_BITRATE 10000000

static std::mutex g_lock;  // the fields below that the menu reads
static host_state g_state = HOST_OFF;
static char g_code[64], g_detail[256];
static uint8_t g_token[6];

static std::atomic<bool> g_run;
static HANDLE g_net_thread, g_enc_thread, g_frame_ready;
static np_addr g_guest;
static std::atomic<bool> g_have_guest;
static uint32_t g_session;
static std::atomic<DWORD> g_last_heard;
static std::atomic<bool> g_force_key;
static std::atomic<int> g_rtt_ms{-1};

// reply code: where to send PUNCH packets, and until when (0 = not punching)
static std::mutex g_punch_lock;
static np_addr g_punch;
static DWORD g_punch_until;

// guest input
static std::atomic<uint32_t> g_in_buttons, g_in_xy;
static std::atomic<DWORD> g_in_tick;
static uint32_t g_in_seq;

// frame mailbox: game thread fills it when the encoder is idle
static std::vector<uint8_t> g_frame(STREAM_W * STREAM_H * 4);
static std::atomic<bool> g_frame_busy;

// audio ring (stereo s16): FMOD mixer writes, network thread reads
#define RING_FRAMES 32768
static int16_t g_ring[RING_FRAMES * 2];
static std::atomic<uint32_t> g_ring_w, g_ring_r;
static std::atomic<int> g_audio_rate{48000};

static void set_state(host_state s, const char *detail) {
    std::lock_guard<std::mutex> l(g_lock);
    g_state = s;
    if (detail) snprintf(g_detail, sizeof g_detail, "%s", detail);
}

extern "C" host_state stream_host_state(char *code, size_t ncode, char *detail, size_t ndetail) {
    std::lock_guard<std::mutex> l(g_lock);
    if (code) snprintf(code, ncode, "%s", g_code);
    if (detail) {
        if (g_state == HOST_CONNECTED && g_rtt_ms >= 0)
            snprintf(detail, ndetail, "%s Ping %d ms.", g_detail, g_rtt_ms.load());
        else
            snprintf(detail, ndetail, "%s", g_detail);
    }
    return g_state;
}

static void put_header(uint8_t *p, int type) {
    st_header h = {ST_MAGIC, (uint8_t)type, 0, g_session};
    memcpy(p, &h, sizeof h);
}

static void send_to_guest(const uint8_t *p, int len) {
    if (g_have_guest) np_send(&g_guest, p, len);
}

// ------------------------------------------------------------------ input

extern "C" bool stream_remote_input(float *x, float *y, uint32_t *buttons) {
    if (!g_have_guest || GetTickCount() - g_in_tick > 1000) return false;
    uint32_t xy = g_in_xy;
    *x = (float)(xy & 0xFFFF) / 65535.0f;
    *y = (float)(xy >> 16) / 65535.0f;
    *buttons = g_in_buttons;
    return true;
}

// ------------------------------------------------------------------ audio

extern "C" void stream_host_audio(const float *pcm, int frames, int channels, int rate) {
    if (!g_have_guest) return;
    g_audio_rate = rate;
    uint32_t w = g_ring_w.load(std::memory_order_relaxed), r = g_ring_r.load(std::memory_order_acquire);
    for (int i = 0; i < frames; i++) {
        if (w - r >= RING_FRAMES) break;  // guest side too slow: drop
        const float *f = pcm + (size_t)i * channels;
        float l, rr;
        if (channels == 1) l = rr = f[0];
        else {
            l = f[0];
            rr = f[1];
            // 5.1 / 7.1: FL FR C LFE SL SR (BL BR)
            if (channels >= 6) {
                l += 0.707f * f[2] + 0.707f * f[4];
                rr += 0.707f * f[2] + 0.707f * f[5];
            }
            if (channels >= 8) { l += 0.5f * f[6]; rr += 0.5f * f[7]; }
        }
        auto s16 = [](float v) { v = v > 1.f ? 1.f : v < -1.f ? -1.f : v; return (int16_t)(v * 32767.f); };
        g_ring[(w % RING_FRAMES) * 2] = s16(l);
        g_ring[(w % RING_FRAMES) * 2 + 1] = s16(rr);
        w++;
    }
    g_ring_w.store(w, std::memory_order_release);
}

static void send_audio(void) {
    static uint32_t seq;
    const int chunk = 240;  // 5 ms at 48 kHz, 960 bytes
    for (;;) {
        uint32_t w = g_ring_w.load(std::memory_order_acquire), r = g_ring_r.load(std::memory_order_relaxed);
        if (w - r < (uint32_t)chunk) return;
        uint8_t p[ST_MAX_PACKET];
        put_header(p, ST_AUDIO);
        uint32_t s = seq++;
        uint16_t n = chunk, pad = 0;
        memcpy(p + 8, &s, 4);
        memcpy(p + 12, &n, 2);
        memcpy(p + 14, &pad, 2);
        for (int i = 0; i < chunk; i++) memcpy(p + 16 + i * 4, &g_ring[((r + i) % RING_FRAMES) * 2], 4);
        g_ring_r.store(r + chunk, std::memory_order_release);
        send_to_guest(p, 16 + chunk * 4);
    }
}

// ------------------------------------------------------------------ video

static void bgra_to_nv12(const uint8_t *src, uint8_t *dst, int w, int h) {
    uint8_t *yp = dst, *uvp = dst + w * h;
    for (int y = 0; y < h; y += 2) {
        const uint8_t *r0 = src + (size_t)y * w * 4, *r1 = r0 + w * 4;
        uint8_t *y0 = yp + (size_t)y * w, *y1 = y0 + w, *uv = uvp + (size_t)(y / 2) * w;
        for (int x = 0; x < w; x += 2) {
            int sb = 0, sg = 0, sr = 0;
            const uint8_t *px[4] = {r0 + x * 4, r0 + x * 4 + 4, r1 + x * 4, r1 + x * 4 + 4};
            uint8_t *yo[4] = {y0 + x, y0 + x + 1, y1 + x, y1 + x + 1};
            for (int k = 0; k < 4; k++) {
                int b = px[k][0], g = px[k][1], r = px[k][2];
                *yo[k] = (uint8_t)(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
                sb += b; sg += g; sr += r;
            }
            sb >>= 2; sg >>= 2; sr >>= 2;
            uv[x] = (uint8_t)(((-38 * sr - 74 * sg + 112 * sb + 128) >> 8) + 128);
            uv[x + 1] = (uint8_t)(((112 * sr - 94 * sg - 18 * sb + 128) >> 8) + 128);
        }
    }
}

static uint32_t g_frame_no;
static std::atomic<uint64_t> g_stat_bytes, g_stat_frames, g_stat_keys, g_stat_keyreqs;

static void on_packet(void *ctx, const uint8_t *data, size_t size, bool key) {
    uint32_t frame = g_frame_no++;
    g_stat_bytes += size;
    g_stat_frames++;
    if (key) g_stat_keys++;
    uint16_t nfr = (uint16_t)((size + ST_FRAG_PAYLOAD - 1) / ST_FRAG_PAYLOAD);
    for (uint16_t i = 0; i < nfr; i++) {
        uint8_t p[ST_MAX_PACKET];
        put_header(p, ST_VIDEO);
        size_t off = (size_t)i * ST_FRAG_PAYLOAD, len = size - off < ST_FRAG_PAYLOAD ? size - off : ST_FRAG_PAYLOAD;
        memcpy(p + 8, &frame, 4);
        memcpy(p + 12, &i, 2);
        memcpy(p + 14, &nfr, 2);
        p[16] = key ? 1 : 0;
        p[17] = p[18] = p[19] = 0;
        memcpy(p + 20, data + off, len);
        send_to_guest(p, (int)(20 + len));
        // Pace big frames (keyframes) a little so router queues don't overflow.
        if (i % 64 == 63) Sleep(1);
    }
}

static DWORD WINAPI encoder_thread(void *) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    mf_encoder *enc = nullptr;
    std::vector<uint8_t> nv12(STREAM_W * STREAM_H * 3 / 2);
    while (g_run) {
        if (WaitForSingleObject(g_frame_ready, 200) != WAIT_OBJECT_0) continue;
        if (!g_have_guest) { g_frame_busy = false; continue; }
        if (!enc) {
            enc = mf_encoder_create(STREAM_W, STREAM_H, STREAM_FPS, STREAM_BITRATE);
            if (!enc) { set_state(HOST_FAILED, "This PC has no usable H.264 video encoder."); g_frame_busy = false; break; }
        }
        bgra_to_nv12(g_frame.data(), nv12.data(), STREAM_W, STREAM_H);
        g_frame_busy = false;
        bool key = g_force_key.exchange(false);
        if (!mf_encoder_encode(enc, nv12.data(), key, on_packet, nullptr)) {
            mf_encoder_destroy(enc);
            enc = nullptr;
            g_force_key = true;
        }
    }
    mf_encoder_destroy(enc);
    return 0;
}

extern "C" void stream_host_frame(void) {
    if (!g_have_guest || g_frame_busy) return;
    if (!vfb_read_scaled(g_frame.data(), STREAM_W, STREAM_H)) return;
    g_frame_busy = true;
    SetEvent(g_frame_ready);
}

// ------------------------------------------------------------------ network

static void stop_punching(void) {
    std::lock_guard<std::mutex> l(g_punch_lock);
    g_punch_until = 0;
}

extern "C" bool stream_host_reply(const char *code, char *msg, size_t n) {
    if (!g_run || !np_is_open() || !g_net_thread) { snprintf(msg, n, "Start hosting first."); return false; }
    if (g_have_guest) { snprintf(msg, n, "Player 2 is already connected."); return false; }
    np_reply r;
    if (!np_reply_parse(code, &r)) {
        np_code c;
        if (np_code_parse(code, &c)) snprintf(msg, n, "That's a join code. Paste the reply code your friend's game shows (4 groups of 4).");
        else snprintf(msg, n, "That reply code isn't valid: check it was copied completely.");
        return false;
    }
    if (memcmp(r.tie, g_token, 2)) {
        snprintf(msg, n, "That reply code goes with a different join code. Your friend needs to join with your current code, then send the new reply code.");
        return false;
    }
    if (!r.pub.ip || !r.pub.port) { snprintf(msg, n, "That reply code has no address in it."); return false; }
    {
        std::lock_guard<std::mutex> l(g_punch_lock);
        g_punch = r.pub;
        g_punch_until = (GetTickCount() + 120000) | 1;
    }
    LOGI("stream: reply code: reaching player 2");  // (their address stays out of the log and console)
    set_state(HOST_WAITING, "Reaching your friend... They connect in a few seconds if their game is still trying to join.");
    snprintf(msg, n, "Reaching your friend...");
    return true;
}

static void punch(DWORD now) {
    static DWORD last;
    np_addr to;
    DWORD until;
    {
        std::lock_guard<std::mutex> l(g_punch_lock);
        to = g_punch;
        until = g_punch_until;
    }
    if (!until) return;
    if ((int)(until - now) <= 0) {
        stop_punching();
        LOGI("stream: reply code: no answer from player 2");
        set_state(HOST_WAITING, "Your friend's game didn't answer. Ask them to join with your code again and send the new "
                                "reply code. If it still fails, forward UDP port 47300 to this PC in your router.");
        return;
    }
    if (now - last < 200) return;
    last = now;
    uint8_t r[8];
    st_header h = {ST_MAGIC, ST_PUNCH, 0, 0};
    memcpy(r, &h, sizeof h);
    np_send(&to, r, sizeof r);
}

// testing: FIRETEAM_HOST_REPLYFILE names a file to take a reply code from
static void reply_file(DWORD now) {
    static int have = -1;
    static char path[600];
    static DWORD last;
    if (have < 0) have = GetEnvironmentVariableA("FIRETEAM_HOST_REPLYFILE", path, sizeof path) ? 1 : 0;
    if (!have || now - last < 500) return;
    last = now;
    FILE *f = fopen(path, "r");
    if (!f) return;
    char code[64] = {0};
    fgets(code, sizeof code, f);
    fclose(f);
    remove(path);
    char msg[200];
    stream_host_reply(code, msg, sizeof msg);
    LOGI("stream: test reply file: %s", msg);
}

static void drop_guest(const char *why) {
    if (!g_have_guest) return;
    g_have_guest = false;
    LOGI("stream: player 2 left (%s)", why);
    char d[200];
    snprintf(d, sizeof d, "Player 2 left (%s). Waiting for a player: share the code.", why);
    set_state(HOST_WAITING, d);
}

static DWORD WINAPI net_thread(void *) {
    uint8_t p[2048];
    while (g_run) {
        np_addr from;
        int n = np_recv(p, sizeof p, &from, 4);
        DWORD now = GetTickCount();
        if (n >= (int)sizeof(st_header)) {
            st_header h;
            memcpy(&h, p, sizeof h);
            bool from_guest = g_have_guest && from.ip == g_guest.ip && from.port == g_guest.port;
            if (h.magic != ST_MAGIC) {
            } else if (h.type == ST_HELLO && n >= 16) {
                if (memcmp(p + 8, g_token, 6)) continue;  // wrong code
                if (g_have_guest && !from_guest) {
                    uint8_t r[8];
                    st_header f = {ST_MAGIC, ST_FULL, 0, 0};
                    memcpy(r, &f, 8);
                    np_send(&from, r, 8);
                    continue;
                }
                if (!g_have_guest) {
                    np_random(&g_session, 4);
                    g_session |= 1;
                    g_guest = from;
                    g_ring_r = g_ring_w.load();
                    g_in_seq = 0;
                    g_have_guest = true;
                    g_force_key = true;
                    stop_punching();
                    LOGI("stream: player 2 connected from %s", np_is_private(from.ip) ? "this network" : "the internet");
                    set_state(HOST_CONNECTED, "Player 2 is connected.");
                }
                g_last_heard = now;
                uint8_t r[32];
                put_header(r, ST_WELCOME);
                uint16_t w = STREAM_W, hh = STREAM_H, fps = STREAM_FPS;
                uint32_t rate = (uint32_t)g_audio_rate;
                memcpy(r + 8, &w, 2);
                memcpy(r + 10, &hh, 2);
                memcpy(r + 12, &fps, 2);
                memcpy(r + 14, &rate, 4);
                r[18] = 2;
                np_send(&from, r, 19);
            } else if (from_guest && h.session == g_session) {
                g_last_heard = now;
                if (h.type == ST_INPUT && n >= 20) {
                    uint32_t seq, xy, b;
                    uint16_t x, y;
                    memcpy(&seq, p + 8, 4);
                    memcpy(&x, p + 12, 2);
                    memcpy(&y, p + 14, 2);
                    memcpy(&b, p + 16, 4);
                    if ((int32_t)(seq - g_in_seq) > 0 || !g_in_seq) {
                        g_in_seq = seq;
                        xy = x | ((uint32_t)y << 16);
                        g_in_xy = xy;
                        g_in_buttons = b;
                        g_in_tick = now;
                    }
                } else if (h.type == ST_KEYREQ) {
                    g_force_key = true;
                    g_stat_keyreqs++;
                } else if (h.type == ST_PING && n >= 16) {
                    p[2] = ST_PONG;
                    np_send(&from, p, 16);
                } else if (h.type == ST_PONG && n >= 16) {
                    uint64_t t;
                    memcpy(&t, p + 8, 8);
                    g_rtt_ms = (int)(GetTickCount64() - t);
                } else if (h.type == ST_BYE) {
                    drop_guest("they left");
                }
            }
        }
        if (!g_have_guest) {
            punch(now);
            reply_file(now);
        }
        if (g_have_guest) {
            send_audio();
            static DWORD last_ping;
            if (now - last_ping > 1000) {
                last_ping = now;
                uint8_t r[16];
                put_header(r, ST_PING);
                uint64_t t = GetTickCount64();
                memcpy(r + 8, &t, 8);
                send_to_guest(r, 16);
            }
            if (now - g_last_heard > 6000) drop_guest("connection lost");
            static DWORD last_stat;
            if (now - last_stat > 10000) {
                if (last_stat) {
                    float s = (now - last_stat) / 1000.f;
                    uint32_t xy = g_in_xy;
                    LOGI("stream: %.0f fps, %.1f Mbit/s, %llu keyframes, %llu keyframe requests, ping %d ms, P2 at %.2f,%.2f buttons %#x",
                         g_stat_frames / s, g_stat_bytes * 8 / s / 1e6, (unsigned long long)g_stat_keys.load(),
                         (unsigned long long)g_stat_keyreqs.load(), g_rtt_ms.load(), (xy & 0xFFFF) / 65535.f, (xy >> 16) / 65535.f,
                         g_in_buttons.load());
                }
                g_stat_frames = 0; g_stat_bytes = 0; g_stat_keys = 0; g_stat_keyreqs = 0;
                last_stat = now;
            }
        }
    }
    return 0;
}

// ------------------------------------------------------------------ start / stop

static DWORD WINAPI start_thread(void *) {
    if (!np_open(htons(HOST_PORT)) && !np_open(0)) {
        set_state(HOST_FAILED, "Could not open a network port.");
        return 0;
    }
    np_code c = {};
    c.lan.ip = np_lan_ip();
    c.lan.port = np_local_port();
    np_random(g_token, sizeof g_token);
    memcpy(c.token, g_token, 6);
    const char *how;
    np_addr pub = {};
    bool lan_only = GetEnvironmentVariableA("FIRETEAM_LANONLY", nullptr, 0) != 0;  // testing: no router or STUN
    if (lan_only) {
        how = "(Testing: local network only.)";
    } else if (!GetEnvironmentVariableA("FIRETEAM_NOUPNP", nullptr, 0) && np_upnp_map(&pub)) {  // testing: leave the router alone
        c.pub = pub;
        how = "Your router forwards the game's port, so players anywhere can join.";
    } else if (int same; np_stun2(&pub, &same)) {
        c.pub = pub;
        how = same == 0 ? "Your router didn't open a port automatically, and it may block players from outside. If your friend "
                          "can't connect, paste the reply code their game shows below, or forward UDP port 47300 to this PC "
                          "in your router."
                        : "Your router didn't open a port automatically. If your friend can't connect, their game shows a "
                          "reply code: paste it below.";
    } else {
        how = "No internet address was found: only players on your network can join.";
    }
    if (GetEnvironmentVariableA("FIRETEAM_NOLAN", nullptr, 0)) c.lan = {};  // testing: internet address only
    char code[64];
    np_code_format(&c, code, sizeof code);
    {
        std::lock_guard<std::mutex> l(g_lock);
        snprintf(g_code, sizeof g_code, "%s", code);
    }
    LOGI("stream: hosting, LAN %s, code ready", np_addr_str(&c.lan));
    char path[600];
    if (GetEnvironmentVariableA("FIRETEAM_HOST_CODEFILE", path, sizeof path)) {  // testing
        FILE *f = fopen(path, "w");
        if (f) { fputs(code, f); fclose(f); }
    }
    char d[300];
    snprintf(d, sizeof d, "Waiting for a player: share the code. %s", how);
    set_state(HOST_WAITING, d);
    g_net_thread = CreateThread(nullptr, 0, net_thread, nullptr, 0, nullptr);
    g_enc_thread = CreateThread(nullptr, 0, encoder_thread, nullptr, 0, nullptr);
    return 0;
}

extern "C" void stream_host_start(void) {
    if (g_run) return;
    if (!g_frame_ready) g_frame_ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_run = true;
    {
        std::lock_guard<std::mutex> l(g_lock);
        g_code[0] = 0;
    }
    set_state(HOST_STARTING, "Setting up: opening a port and finding your internet address...");
    fmod_capture(true);
    CloseHandle(CreateThread(nullptr, 0, start_thread, nullptr, 0, nullptr));
}

extern "C" void stream_host_stop(void) {
    if (!g_run) return;
    if (g_have_guest) {
        uint8_t r[8];
        put_header(r, ST_BYE);
        for (int i = 0; i < 3; i++) send_to_guest(r, 8);
    }
    g_have_guest = false;
    g_run = false;
    stop_punching();
    HANDLE threads[2] = {g_net_thread, g_enc_thread};
    for (HANDLE t : threads)
        if (t) { WaitForSingleObject(t, 2000); CloseHandle(t); }
    g_net_thread = g_enc_thread = nullptr;
    fmod_capture(false);
    np_upnp_unmap();
    np_close();
    g_frame_busy = false;
    set_state(HOST_OFF, "");
    LOGI("stream: stopped hosting");
}
