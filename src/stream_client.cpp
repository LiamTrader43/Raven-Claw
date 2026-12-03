// Online play, guest side: a window that shows the host's stream, plays its
// sound and sends this PC's gun and buttons back (as player 2 on the host).
// Runs without the game (fireteam.exe --join [code]).
//
// Threads:
//   main      window, menu, drawing the newest decoded picture, sending input
//   network   handshake, video reassembly and decoding, sound, pings
// If the host's router drops this PC's packets, a reply code (this PC's public
// address, from STUN) is shown after a few seconds; once the host pastes it,
// the host sends to this PC too and both routers let the other side in.
// Lost video packets: frames after a gap are not decoded (they reference the
// lost one) until a keyframe arrives; the host is asked for one right away.

#include <windows.h>
#include <objbase.h>
#include <winsock2.h>
#include <GL/gl.h>
#include <atomic>
#include <mutex>
#include <vector>
#include <string>

extern "C" {
#include "stream.h"
#include "netplay.h"
#include "mfcodec.h"
#include "sdl.h"
#include "vfb.h"
#include "input.h"
#include "overlay.h"
}

static bool g_client;
extern "C" bool stream_client_mode(void) { return g_client; }

static std::mutex g_lock;
static client_state g_state = CLIENT_IDLE;
static char g_detail[256];
static std::atomic<bool> g_run;
static HANDLE g_thread;
static std::string g_code;
static char g_reply[32];       // reply code (g_lock)
static bool g_show_reply;      // connecting is taking a while: show it (g_lock)

static np_addr g_host;
static uint32_t g_session;
static std::atomic<bool> g_connected;
static std::atomic<int> g_rtt{-1};
static int g_w = 1280, g_h = 720;

// newest decoded picture (BGRA, top row first)
static std::mutex g_pic_lock;
static std::vector<uint8_t> g_pic;
static int g_pic_w, g_pic_h;
static uint64_t g_pic_seq;

static std::atomic<uint32_t> g_sent_xy, g_sent_b;  // the input last sent (for the log)

static void set_state(client_state s, const char *detail) {
    std::lock_guard<std::mutex> l(g_lock);
    g_state = s;
    snprintf(g_detail, sizeof g_detail, "%s", detail);
}

extern "C" client_state stream_client_state(char *detail, size_t n) {
    std::lock_guard<std::mutex> l(g_lock);
    if (detail) {
        if (g_state == CLIENT_CONNECTED && g_rtt >= 0) snprintf(detail, n, "%s Ping %d ms.", g_detail, g_rtt.load());
        else snprintf(detail, n, "%s", g_detail);
    }
    return g_state;
}

static void header(uint8_t *p, int type) {
    st_header h = {ST_MAGIC, (uint8_t)type, 0, g_session};
    memcpy(p, &h, sizeof h);
}

// ------------------------------------------------------------------ video

static inline uint8_t clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

static void on_picture(void *, const uint8_t *y, const uint8_t *uv, int pitch, int w, int h) {
    std::lock_guard<std::mutex> l(g_pic_lock);
    g_pic.resize((size_t)w * h * 4);
    g_pic_w = w; g_pic_h = h;
    for (int j = 0; j < h; j++) {
        const uint8_t *yr = y + (size_t)j * pitch, *uvr = uv + (size_t)(j / 2) * pitch;
        uint8_t *o = g_pic.data() + (size_t)j * w * 4;
        for (int i = 0; i < w; i++) {
            int c = (yr[i] - 16) * 298, d = uvr[i & ~1] - 128, e = uvr[(i & ~1) + 1] - 128;  // BT.601 limited range
            o[i * 4 + 0] = clamp8((c + 516 * d + 128) >> 8);
            o[i * 4 + 1] = clamp8((c - 100 * d - 208 * e + 128) >> 8);
            o[i * 4 + 2] = clamp8((c + 409 * e + 128) >> 8);
            o[i * 4 + 3] = 255;
        }
    }
    g_pic_seq++;
}

struct reassembly {
    uint32_t frame = 0;
    uint16_t nfrags = 0, got = 0;
    bool key = false, active = false;
    size_t size = 0;
    std::vector<uint8_t> data;
    std::vector<uint8_t> have;
};

// ------------------------------------------------------------------ network

static DWORD WINAPI net_thread(void *) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    np_code code;
    if (!np_code_parse(g_code.c_str(), &code)) {
        np_reply r;
        set_state(CLIENT_FAILED, np_reply_parse(g_code.c_str(), &r)
                                     ? "That's a reply code: it goes to the host. Enter the host's join code (8 groups of 4)."
                                     : "That code isn't valid: check it was copied completely.");
        return 0;
    }
    if (!np_open(0)) { set_state(CLIENT_FAILED, "Could not open a network port."); return 0; }
    set_state(CLIENT_CONNECTING, "Connecting...");
    // The host's address stays out of the log and console (players share them).
    LOGI("stream: joining the host (the code has %s)", code.pub.ip && code.lan.ip ? "its internet and LAN addresses"
                                                        : code.pub.ip             ? "its internet address only"
                                                                                  : "its LAN address only");

    // This PC's public address for a reply code (only useful for a host on the internet).
    bool have_reply = false;
    if (code.pub.ip) {
        np_reply rep = {};
        int same = -1;
        if (np_stun2(&rep.pub, &same)) {
            memcpy(rep.tie, code.token, 2);
            char rc[32];
            np_reply_format(&rep, rc, sizeof rc);
            {
                std::lock_guard<std::mutex> l(g_lock);
                snprintf(g_reply, sizeof g_reply, "%s", rc);
            }
            have_reply = true;
            LOGI("stream: reply code ready (this PC's public address %s)", np_addr_str(&rep.pub));
            char path[600];
            if (GetEnvironmentVariableA("FIRETEAM_REPLY_FILE", path, sizeof path)) {  // testing
                FILE *f = fopen(path, "w");
                if (f) { fputs(rc, f); fclose(f); }
            }
        } else {
            LOGW("stream: no reply code: this PC's public address wasn't found");
        }
    }
    // Without a reply code give up after 15 s; with one, leave time for it to be sent and pasted.
    const DWORD give_up = have_reply ? 300000 : 15000;
    bool asked_reply = false, heard_punch = false;

    uint8_t p[2048];
    DWORD start = GetTickCount(), last_hello = 0, last_heard = GetTickCount(), last_ping = 0, last_keyreq = 0;
    mf_decoder *dec = nullptr;
    reassembly ra;
    bool need_key = true;
    uint32_t last_done = 0;
    bool audio_started = false;
    int audio_rate = 48000;
    uint32_t stat_frames = 0, stat_skipped = 0, stat_audio = 0;
    DWORD last_stat = 0;
    while (g_run) {
        DWORD now = GetTickCount();
        if (!g_connected) {
            if (now - start > give_up) {
                LOGW("stream: no answer from the host after %u s; gave up", (unsigned)((now - start) / 1000));
                set_state(CLIENT_FAILED, have_reply
                    ? "No answer from the host. Check the code and that they're still hosting. If they pasted your reply "
                      "code and it still fails, the host needs to forward UDP port 47300 in their router."
                    : "No answer from the host. Check the code, and that the host is still hosting. "
                      "If it still fails, the host may need to forward UDP port 47300 in their router.");
                {
                    std::lock_guard<std::mutex> l(g_lock);
                    g_show_reply = false;
                }
                break;
            }
            if (have_reply && !asked_reply && now - start > 3000) {
                asked_reply = true;
                LOGI("stream: no answer from the host yet: showing the reply code");
                {
                    std::lock_guard<std::mutex> l(g_lock);
                    g_show_reply = true;
                }
                set_state(CLIENT_CONNECTING, "No answer from the host yet: their router may be blocking you. Send them the "
                                             "reply code below; they paste it in their Online tab (F1). This keeps trying "
                                             "for 5 minutes.");
            }
            if (now - last_hello > 250) {
                last_hello = now;
                header(p, ST_HELLO);
                memcpy(p + 8, code.token, 6);
                uint16_t v = ST_VERSION;
                memcpy(p + 14, &v, 2);
                if (code.lan.ip) np_send(&code.lan, p, 16);
                if (code.pub.ip && (code.pub.ip != code.lan.ip || code.pub.port != code.lan.port)) np_send(&code.pub, p, 16);
            }
        } else {
            if (now - last_heard > 5000) { set_state(CLIENT_FAILED, "Lost the connection to the host."); break; }
            if (now - last_ping > 1000) {
                last_ping = now;
                header(p, ST_PING);
                uint64_t t = GetTickCount64();
                memcpy(p + 8, &t, 8);
                np_send(&g_host, p, 16);
            }
        }
        if (g_connected && now - last_stat > 10000) {
            if (last_stat)
                LOGI("stream: decoded %.0f fps, %u frames skipped after losses, %u sound packets, ping %d ms, sending aim %.2f,%.2f buttons %#x",
                     stat_frames / ((now - last_stat) / 1000.f), stat_skipped, stat_audio, g_rtt.load(),
                     (g_sent_xy & 0xFFFF) / 1000.f, (g_sent_xy >> 16) / 1000.f, g_sent_b.load());
            stat_frames = stat_skipped = stat_audio = 0;
            last_stat = now;
        }
        np_addr from;
        int n = np_recv(p, sizeof p, &from, 5);
        if (n < (int)sizeof(st_header)) continue;
        st_header h;
        memcpy(&h, p, sizeof h);
        if (h.magic != ST_MAGIC) continue;
        if (!g_connected) {
            if (h.type == ST_PUNCH) {
                if (!heard_punch) LOGI("stream: the host is sending to this PC (reply code)");
                heard_punch = true;
                continue;
            }
            if (h.type == ST_FULL) { set_state(CLIENT_FAILED, "The host already has a second player."); break; }
            if (h.type != ST_WELCOME || n < 19) continue;
            g_host = from;
            g_session = h.session;
            uint16_t w, hh;
            memcpy(&w, p + 8, 2);
            memcpy(&hh, p + 10, 2);
            uint32_t rate;
            memcpy(&rate, p + 14, 4);
            g_w = w; g_h = hh;
            audio_rate = (int)rate;
            vfb_set_aspect(g_w, g_h);
            g_connected = true;
            last_heard = now;
            {
                std::lock_guard<std::mutex> l(g_lock);
                g_show_reply = false;
            }
            const char *via = from.ip == code.lan.ip && from.port == code.lan.port ? "its LAN address"
                            : from.ip == code.pub.ip && from.port == code.pub.port ? "its internet address"
                                                                                   : "an address not in the code";
            LOGI("stream: connected to the host through %s, %dx%d, sound %d Hz", via, w, hh, audio_rate);
            set_state(CLIENT_CONNECTED, "Connected: you are player 2.");
            dec = mf_decoder_create();
            if (!dec) { set_state(CLIENT_FAILED, "This PC has no H.264 video decoder."); break; }
            audio_started = sdl_audio_open(audio_rate);
            continue;
        }
        if (from.ip != g_host.ip || from.port != g_host.port || h.session != g_session) continue;
        last_heard = now;
        switch (h.type) {
        case ST_VIDEO: {
            if (n < 20) break;
            uint32_t frame;
            uint16_t frag, nfr;
            memcpy(&frame, p + 8, 4);
            memcpy(&frag, p + 12, 2);
            memcpy(&nfr, p + 14, 2);
            bool key = p[16] != 0;
            if (!nfr || frag >= nfr) break;
            if (ra.active && frame != ra.frame) {
                if ((int32_t)(frame - ra.frame) < 0) break;  // late fragment of an older frame
                need_key = true;                           // the previous frame never completed
                ra.active = false;
            }
            if (!ra.active) {
                if (last_done && frame != last_done + 1 && !key) need_key = true;
                ra.frame = frame;
                ra.nfrags = nfr;
                ra.got = 0;
                ra.key = key;
                ra.size = 0;
                ra.data.assign((size_t)nfr * ST_FRAG_PAYLOAD, 0);
                ra.have.assign(nfr, 0);
                ra.active = true;
            }
            if (nfr != ra.nfrags || ra.have[frag]) break;
            size_t len = (size_t)(n - 20);
            memcpy(ra.data.data() + (size_t)frag * ST_FRAG_PAYLOAD, p + 20, len);
            ra.have[frag] = 1;
            ra.got++;
            if (frag == nfr - 1) ra.size = (size_t)frag * ST_FRAG_PAYLOAD + len;
            if (ra.got == ra.nfrags && ra.size) {
                ra.active = false;
                last_done = ra.frame;
                if (ra.key) need_key = false;
                if (!need_key) {
                    if (!mf_decoder_decode(dec, ra.data.data(), ra.size, on_picture, nullptr)) need_key = true;
                    else stat_frames++;
                } else stat_skipped++;
            }
            if (need_key && now - last_keyreq > 250) {
                last_keyreq = now;
                uint8_t r[8];
                header(r, ST_KEYREQ);
                np_send(&g_host, r, 8);
            }
            break;
        }
        case ST_AUDIO: {
            if (n < 16) break;
            if (!audio_started) { stat_audio++; break; }
            uint16_t frames;
            memcpy(&frames, p + 12, 2);
            if (n < 16 + frames * 4) break;
            // jitter buffer: aim for ~60 ms queued; drop audio if it piles up
            uint32_t queued = sdl_audio_queued(), per_ms = (uint32_t)audio_rate * 4 / 1000;
            if (queued > 200 * per_ms) sdl_audio_clear();
            sdl_audio_queue(p + 16, frames * 4u);
            stat_audio++;
            break;
        }
        case ST_PING: {
            p[2] = ST_PONG;
            np_send(&g_host, p, n);
            break;
        }
        case ST_PONG: {
            uint64_t t;
            memcpy(&t, p + 8, 8);
            g_rtt = (int)(GetTickCount64() - t);
            break;
        }
        case ST_BYE:
            set_state(CLIENT_FAILED, "The host stopped hosting.");
            g_run = false;
            break;
        }
    }
    if (g_connected) {
        uint8_t r[8];
        header(r, ST_BYE);
        for (int i = 0; i < 3; i++) np_send(&g_host, r, 8);
    }
    g_connected = false;
    mf_decoder_destroy(dec);
    np_close();
    return 0;
}

extern "C" bool stream_client_reply(char *code, size_t n) {
    std::lock_guard<std::mutex> l(g_lock);
    if (!g_show_reply || !g_reply[0] || g_state != CLIENT_CONNECTING) return false;
    snprintf(code, n, "%s", g_reply);
    return true;
}

extern "C" void stream_client_join(const char *code) {
    stream_client_leave();
    {
        std::lock_guard<std::mutex> l(g_lock);
        g_reply[0] = 0;
        g_show_reply = false;
    }
    g_code = code ? code : "";
    g_session = 0;
    g_rtt = -1;
    g_run = true;
    set_state(CLIENT_CONNECTING, "Connecting...");
    g_thread = CreateThread(nullptr, 0, net_thread, nullptr, 0, nullptr);
}

extern "C" void stream_client_leave(void) {
    if (g_thread) {
        g_run = false;
        WaitForSingleObject(g_thread, 3000);
        CloseHandle(g_thread);
        g_thread = nullptr;
    }
    g_connected = false;
    std::lock_guard<std::mutex> l(g_lock);
    if (g_state != CLIENT_FAILED) { g_state = CLIENT_IDLE; g_detail[0] = 0; }
}

// ------------------------------------------------------------------ drawing

typedef void(APIENTRY *PFN_GenFB)(GLsizei, GLuint *);
typedef void(APIENTRY *PFN_BindFB)(GLenum, GLuint);
typedef void(APIENTRY *PFN_FBTex)(GLenum, GLenum, GLenum, GLuint, GLint);
typedef void(APIENTRY *PFN_Blit)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);

static void draw_picture(void) {
    static PFN_GenFB gen_fb;
    static PFN_BindFB bind_fb;
    static PFN_FBTex fb_tex;
    static PFN_Blit blit;
    static GLuint tex, fb;
    static int tw, th;
    static uint64_t seq_shown;
    if (!gen_fb) {
        gen_fb = (PFN_GenFB)wglGetProcAddress("glGenFramebuffers");
        bind_fb = (PFN_BindFB)wglGetProcAddress("glBindFramebuffer");
        fb_tex = (PFN_FBTex)wglGetProcAddress("glFramebufferTexture2D");
        blit = (PFN_Blit)wglGetProcAddress("glBlitFramebuffer");
    }
    int ww, wh;
    sdl_client_size(&ww, &wh);
    glViewport(0, 0, ww, wh);
    glClearColor(0.05f, 0.06f, 0.08f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!gen_fb || !bind_fb || !fb_tex || !blit) return;
    {
        std::lock_guard<std::mutex> l(g_pic_lock);
        if (g_pic_seq && g_pic_seq != seq_shown) {
            if (!tex) {
                glGenTextures(1, &tex);
                gen_fb(1, &fb);
            }
            glBindTexture(GL_TEXTURE_2D, tex);
            if (tw != g_pic_w || th != g_pic_h) {
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, g_pic_w, g_pic_h, 0, 0x80E1 /* GL_BGRA */, GL_UNSIGNED_BYTE, nullptr);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                tw = g_pic_w; th = g_pic_h;
                bind_fb(0x8CA8 /* GL_READ_FRAMEBUFFER */, fb);
                fb_tex(0x8CA8, 0x8CE0 /* GL_COLOR_ATTACHMENT0 */, GL_TEXTURE_2D, tex, 0);
                bind_fb(0x8CA8, 0);
            }
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, g_pic_w, g_pic_h, 0x80E1, GL_UNSIGNED_BYTE, g_pic.data());
            seq_shown = g_pic_seq;
        }
    }
    if (!tex || !g_connected) return;
    int x, y, w, h;
    vfb_rect(ww, wh, &x, &y, &w, &h);
    bind_fb(0x8CA8, fb);
    bind_fb(0x8CA9 /* GL_DRAW_FRAMEBUFFER */, 0);
    // the picture's rows are top first: flip while scaling
    blit(0, 0, tw, th, x, y + h, x + w, y, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    bind_fb(0x8CA8, 0);
}

static void send_input(float ms) {
    if (!g_connected) return;
    static uint32_t seq;
    float x, y;
    input_client_aim(ms, &x, &y);
    uint32_t b = input_client_buttons();
    g_sent_xy = (uint32_t)(x * 1000) | ((uint32_t)(y * 1000) << 16);
    g_sent_b = b;
    uint8_t p[20];
    header(p, ST_INPUT);
    uint32_t s = ++seq;
    uint16_t ux = (uint16_t)(x * 65535.f), uy = (uint16_t)(y * 65535.f);
    memcpy(p + 8, &s, 4);
    memcpy(p + 12, &ux, 2);
    memcpy(p + 14, &uy, 2);
    memcpy(p + 16, &b, 4);
    np_send(&g_host, p, 20);
}

extern "C" int stream_client_main(const char *code) {
    g_client = true;
    vfb_set_aspect(16, 9);
    if (!sdl_client_open()) return 1;
    input_client_init();
    // The menu shows how joining is going (and the reply code if one is needed);
    // it closes by itself once connected.
    if (code && *code) stream_client_join(code);
    overlay_show_online();
    bool was_connected = false;
    LARGE_INTEGER freq, last, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&last);
    while (sdl_client_pump()) {
        QueryPerformanceCounter(&now);
        float ms = (float)((now.QuadPart - last.QuadPart) * 1000.0 / freq.QuadPart);
        last = now;
        if (g_connected && !was_connected) overlay_hide();
        was_connected = g_connected;
        send_input(ms);
        draw_picture();
        sdl_client_present();
    }
    stream_client_leave();
    return 0;
}
