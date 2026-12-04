/* Wii Remotes as light guns.
 *
 * A remote is a Bluetooth HID device (Nintendo, product 0x0306, or 0x0330 for
 * the Wii Remote Plus). Paired with Windows, or through a DolphinBar in its
 * Wii Remote mode, it shows up as a HID device that takes output reports and
 * sends input reports, as documented on WiiBrew:
 *   - 0x11 sets the four player lights; 0x15 asks for a status report (0x20,
 *     with the battery level), after which the reporting mode must be set again;
 *   - 0x13 and 0x1A switch the IR camera on, 0x16 writes its registers
 *     (sensitivity, and mode 3: "extended", 3 bytes per dot);
 *   - 0x12 sets the reporting mode: 0x33 = buttons, accelerometer and 4 IR dots.
 * The camera sees the sensor bar's two IR lights as up to 4 dots, 0..1023 x
 * 0..767. Where their midpoint is gives where the remote points; the angle
 * between them gives how far the remote is rolled, which is undone first.
 * A two-point calibration (aim at two targets in the F1 menu) maps that to the
 * picture.
 *
 * Writing to a remote: the Microsoft Bluetooth stack takes WriteFile for some
 * remotes and only HidD_SetOutputReport for others, so each remote uses
 * whichever worked first. One thread looks for remotes every few seconds;
 * each remote has its own reading thread. */
#include "wiimote.h"
#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <math.h>
#pragma comment(lib, "setupapi")
#pragma comment(lib, "hid")

#define CAM_W 1024.0f
#define CAM_H 768.0f
#define PI_F 3.14159265f

/* ---- turning IR dots into a pointer (no hardware involved: see the self-test) ---- */

typedef struct {
    bool have;            /* two dots seen at least once */
    float ax, ay, bx, by; /* the last two dots, a left of b */
} ir_track;

/* Extended IR data (12 bytes, 4 dots of 3 bytes) -> the pointer, 0..1 each way,
 * roll undone. False if the sensor bar isn't in view. */
static bool ir_pointer(ir_track *t, const uint8_t ir[12], float *u, float *v) {
    float dx[4], dy[4];
    int size[4], n = 0;
    for (int i = 0; i < 4; i++) {
        const uint8_t *d = ir + 3 * i;
        if (d[0] == 0xFF && d[1] == 0xFF && d[2] == 0xFF) continue;  /* no dot */
        dx[n] = (float)(d[0] | ((d[2] >> 4) & 3) << 8);
        dy[n] = (float)(d[1] | ((d[2] >> 6) & 3) << 8);
        size[n] = d[2] & 0x0F;
        n++;
    }
    float mx, my, ang;
    if (n >= 2) {
        /* the sensor bar's two lights: the two biggest dots */
        int a = 0, b = 1;
        if (size[b] > size[a]) { a = 1; b = 0; }
        for (int i = 2; i < n; i++) {
            if (size[i] > size[a]) { b = a; a = i; }
            else if (size[i] > size[b]) b = i;
        }
        if (dx[a] > dx[b]) { int s = a; a = b; b = s; }
        t->ax = dx[a]; t->ay = dy[a]; t->bx = dx[b]; t->by = dy[b];
        t->have = true;
    } else if (n == 1 && t->have) {
        /* one light out of view: move the last pair so the nearer dot is on it */
        float da = (dx[0] - t->ax) * (dx[0] - t->ax) + (dy[0] - t->ay) * (dy[0] - t->ay);
        float db = (dx[0] - t->bx) * (dx[0] - t->bx) + (dy[0] - t->by) * (dy[0] - t->by);
        float ox = da < db ? dx[0] - t->ax : dx[0] - t->bx, oy = da < db ? dy[0] - t->ay : dy[0] - t->by;
        t->ax += ox; t->ay += oy; t->bx += ox; t->by += oy;
    } else {
        return false;
    }
    mx = (t->ax + t->bx) * 0.5f;
    my = (t->ay + t->by) * 0.5f;
    ang = atan2f(t->by - t->ay, t->bx - t->ax);
    /* undo the roll: turn the midpoint back around the camera's centre */
    float cx = mx - CAM_W / 2, cy = my - CAM_H / 2, c = cosf(-ang), s = sinf(-ang);
    float rx = cx * c - cy * s + CAM_W / 2, ry = cx * s + cy * c + CAM_H / 2;
    /* The camera sees the world turned around: pointing right moves the
     * lights left in its picture, pointing up moves them down. */
    *u = 1.0f - rx / CAM_W;
    *v = 1.0f - ry / CAM_H;
    return true;
}

/* The pointer -> the aim on the picture: a calibration says where the pointer
 * was when aiming at (0.1, 0.1) and at (0.9, 0.9). */
static void calibrate(const float cal[4], bool have, float u, float v, float *x, float *y) {
    if (!have || fabsf(cal[2] - cal[0]) < 1e-3f || fabsf(cal[3] - cal[1]) < 1e-3f) { *x = u; *y = v; return; }
    *x = 0.1f + (u - cal[0]) * 0.8f / (cal[2] - cal[0]);
    *y = 0.1f + (v - cal[1]) * 0.8f / (cal[3] - cal[1]);
}

/* ---- remotes ---- */

typedef struct {
    HANDLE h, thread;
    wchar_t path[512];
    int out_len, in_len;
    int write_mode;  /* 0 not known yet, 1 WriteFile, 2 HidD_SetOutputReport */
    OVERLAPPED wov;
    SRWLOCK wlock;
    volatile bool stop;
    /* state, under g_lock */
    bool connected, pointing, aim_valid;
    float raw_x, raw_y, x, y;
    uint16_t buttons;
    int battery;
    DWORD last_ir;
    int dots;             /* IR dots in the last camera report */
    ir_track track;
    /* for the log: what has been said about this connection */
    bool told_write_fail, told_ir, told_bar, told_status;
    DWORD last_debug;
} remote;

static remote g_rm[WIIMOTE_MAX];
static SRWLOCK g_lock = SRWLOCK_INIT;
static float g_cal[WIIMOTE_MAX][4];
static bool g_cal_have[WIIMOTE_MAX];
static bool g_started;

static bool rm_write(remote *r, const uint8_t *data, int len) {
    uint8_t buf[64] = {0};
    int size = r->out_len > len ? r->out_len : len;
    if (size > (int)sizeof buf) size = sizeof buf;
    memcpy(buf, data, (size_t)len);
    AcquireSRWLockExclusive(&r->wlock);
    bool ok = false;
    if (r->write_mode != 2) {
        DWORD done = 0;
        ResetEvent(r->wov.hEvent);
        if (WriteFile(r->h, buf, (DWORD)size, NULL, &r->wov) || GetLastError() == ERROR_IO_PENDING) {
            if (WaitForSingleObject(r->wov.hEvent, 300) == WAIT_OBJECT_0 && GetOverlappedResult(r->h, &r->wov, &done, FALSE) && done)
                ok = true;
            else
                CancelIoEx(r->h, &r->wov);
        }
        if (ok && !r->write_mode) {
            r->write_mode = 1;
            LOGI("wiimote: player %d's remote takes commands with WriteFile", (int)(r - g_rm) + 1);
        }
    }
    if (!ok && r->write_mode != 1) {
        ok = HidD_SetOutputReport(r->h, buf, (ULONG)size) != 0;
        if (ok && !r->write_mode) {
            r->write_mode = 2;
            LOGI("wiimote: player %d's remote takes commands with HidD_SetOutputReport", (int)(r - g_rm) + 1);
        }
    }
    DWORD err = ok ? 0 : GetLastError();
    bool tell = !ok && !r->told_write_fail;
    if (tell) r->told_write_fail = true;
    ReleaseSRWLockExclusive(&r->wlock);
    if (tell)
        LOGW("wiimote: couldn't send command 0x%02X to player %d's remote (error %lu)", data[0], (int)(r - g_rm) + 1, err);
    return ok;
}

static void write_reg(remote *r, uint32_t addr, const uint8_t *data, int n) {
    uint8_t p[22] = {0x16, 0x04, (uint8_t)(addr >> 16), (uint8_t)(addr >> 8), (uint8_t)addr, (uint8_t)n};
    memcpy(p + 6, data, (size_t)n);
    rm_write(r, p, sizeof p);
    Sleep(50);
}

static void set_reporting(remote *r) {
    const uint8_t p[] = {0x12, 0x04, 0x33};  /* continuous: buttons, accelerometer, extended IR */
    rm_write(r, p, sizeof p);
}

static void ir_on(remote *r) {
    static const uint8_t cam1[] = {0x13, 0x04}, cam2[] = {0x1A, 0x04};
    static const uint8_t one = 0x08, mode = 0x03;
    static const uint8_t sens1[9] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x90, 0x00, 0xC0}, sens2[2] = {0x40, 0x00};
    rm_write(r, cam1, sizeof cam1);
    Sleep(50);
    rm_write(r, cam2, sizeof cam2);
    Sleep(50);
    write_reg(r, 0xB00030, &one, 1);
    write_reg(r, 0xB00000, sens1, sizeof sens1);
    write_reg(r, 0xB0001A, sens2, sizeof sens2);
    write_reg(r, 0xB00033, &mode, 1);
    write_reg(r, 0xB00030, &one, 1);
    set_reporting(r);
}

static int ir_dots(const uint8_t ir[12]) {
    int n = 0;
    for (int i = 0; i < 4; i++)
        if (!(ir[3 * i] == 0xFF && ir[3 * i + 1] == 0xFF && ir[3 * i + 2] == 0xFF)) n++;
    return n;
}

/* One input report from remote i (also fed by the self-test, with no handle). */
static void on_report(int i, const uint8_t *p, int n) {
    remote *r = &g_rm[i];
    if (n < 3) return;
    uint16_t buttons = (uint16_t)(((p[1] & 0x1F) << 8) | (p[2] & 0x9F));
    bool first_ir = false, first_bar = false, first_status = false, debug = false;
    AcquireSRWLockExclusive(&g_lock);
    r->buttons = buttons;
    if (p[0] == 0x20 && n >= 7) {
        r->battery = p[6] >= 200 ? 100 : p[6] * 100 / 200;
        first_status = !r->told_status;
        r->told_status = true;
    }
    if (p[0] == 0x33 && n >= 18) {
        float u, v;
        r->dots = ir_dots(p + 6);
        first_ir = !r->told_ir;
        r->told_ir = true;
        if (r->dots && !r->told_bar) first_bar = r->told_bar = true;
        if (ir_pointer(&r->track, p + 6, &u, &v)) {
            float x, y;
            calibrate(g_cal[i], g_cal_have[i], u, v, &x, &y);
            if (!r->aim_valid) { r->x = x; r->y = y; }
            r->x += (x - r->x) * 0.6f;  /* a little smoothing against jitter */
            r->y += (y - r->y) * 0.6f;
            r->raw_x = u;
            r->raw_y = v;
            r->pointing = r->aim_valid = true;
            r->last_ir = GetTickCount();
            if (g_log_level >= LOG_DEBUG && GetTickCount() - r->last_debug >= 1000) {
                r->last_debug = GetTickCount();
                debug = true;
            }
        } else if (GetTickCount() - r->last_ir > 150) {
            r->pointing = false;
        }
    }
    int dots = r->dots, battery = r->battery;
    float rx = r->raw_x, ry = r->raw_y, ax = r->x, ay = r->y;
    ReleaseSRWLockExclusive(&g_lock);
    if (!r->h) return;  /* the self-test: nothing to log or send */
    if (first_status) LOGI("wiimote: player %d's remote: battery %d%%", i + 1, battery);
    if (first_ir) LOGI("wiimote: player %d's remote: camera on", i + 1);
    if (first_bar) LOGI("wiimote: player %d's remote sees the sensor bar (%d light%s)", i + 1, dots, dots == 1 ? "" : "s");
    if (debug)
        LOGD("wiimote: player %d: %d light%s, pointer %.3f %.3f, aim %.3f %.3f, buttons %04X", i + 1, dots,
             dots == 1 ? "" : "s", rx, ry, ax, ay, buttons);
    if (p[0] == 0x22 && n >= 5 && p[4])  /* a command the remote didn't accept */
        LOGW("wiimote: player %d's remote refused command 0x%02X (error %d)", i + 1, p[3], p[4]);
    if (p[0] == 0x20) set_reporting(r);  /* a status report ends the reporting mode */
}

static void rm_close(int i) {
    remote *r = &g_rm[i];
    AcquireSRWLockExclusive(&g_lock);
    r->connected = r->pointing = r->aim_valid = false;
    r->buttons = 0;
    ReleaseSRWLockExclusive(&g_lock);
    if (r->h) CloseHandle(r->h);
    if (r->wov.hEvent) CloseHandle(r->wov.hEvent);
    r->h = NULL;
    r->wov.hEvent = NULL;
    r->path[0] = 0;
}

static DWORD WINAPI reader(void *arg) {
    int i = (int)(intptr_t)arg;
    remote *r = &g_rm[i];
    const uint8_t leds[] = {0x11, (uint8_t)(0x10 << i)};  /* light 1 for player 1, light 2 for player 2 */
    rm_write(r, leds, sizeof leds);
    ir_on(r);
    const uint8_t status[] = {0x15, 0x00};
    rm_write(r, status, sizeof status);
    OVERLAPPED ov = {0};
    ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    uint8_t buf[64];
    DWORD last_status = GetTickCount(), since = GetTickCount();
    int setups = 1;
    while (!r->stop) {
        /* No camera reports yet: the setup didn't take (the remote may have
         * missed a command while it was still connecting). Try again. */
        if (!r->told_ir && setups < 3 && GetTickCount() - since > 4000) {
            LOGW("wiimote: player %d's remote isn't sending camera reports yet; setting the camera up again", i + 1);
            ir_on(r);
            setups++;
            since = GetTickCount();
        }
        DWORD got = 0;
        ResetEvent(ov.hEvent);
        if (!ReadFile(r->h, buf, (DWORD)(r->in_len < (int)sizeof buf ? r->in_len : (int)sizeof buf), NULL, &ov) &&
            GetLastError() != ERROR_IO_PENDING)
            break;
        DWORD w = WaitForSingleObject(ov.hEvent, 1000);
        if (w != WAIT_OBJECT_0) { CancelIoEx(r->h, &ov); GetOverlappedResult(r->h, &ov, &got, TRUE); continue; }
        if (!GetOverlappedResult(r->h, &ov, &got, FALSE)) break;
        on_report(i, buf, (int)got);
        if (GetTickCount() - last_status > 60000) {  /* the battery level, now and then */
            last_status = GetTickCount();
            rm_write(r, status, sizeof status);
        }
    }
    LOGI("wiimote: player %d's remote disconnected", i + 1);
    CloseHandle(ov.hEvent);
    rm_close(i);
    return 0;
}

/* Is this HID device a Wii Remote? If so, open it for reading and writing. */
static HANDLE open_remote(const wchar_t *path, int *in_len, int *out_len) {
    HANDLE q = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (q == INVALID_HANDLE_VALUE) return NULL;
    HIDD_ATTRIBUTES a = {sizeof a};
    bool is = HidD_GetAttributes(q, &a) && a.VendorID == 0x057E && (a.ProductID == 0x0306 || a.ProductID == 0x0330);
    CloseHandle(q);
    if (!is) return NULL;
    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    PHIDP_PREPARSED_DATA pp;
    *in_len = 22;
    *out_len = 22;
    if (HidD_GetPreparsedData(h, &pp)) {
        HIDP_CAPS caps;
        if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS) {
            if (caps.InputReportByteLength) *in_len = caps.InputReportByteLength;
            if (caps.OutputReportByteLength) *out_len = caps.OutputReportByteLength;
        }
        HidD_FreePreparsedData(pp);
    }
    return h;
}

static void scan(void) {
    GUID hid;
    HidD_GetHidGuid(&hid);
    HDEVINFO set = SetupDiGetClassDevsW(&hid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return;
    SP_DEVICE_INTERFACE_DATA ifd = {sizeof ifd};
    for (DWORD k = 0; SetupDiEnumDeviceInterfaces(set, NULL, &hid, k, &ifd); k++) {
        int slot = -1;
        for (int i = 0; i < WIIMOTE_MAX && slot < 0; i++)
            if (!g_rm[i].h) slot = i;
        if (slot < 0) break;
        union { SP_DEVICE_INTERFACE_DETAIL_DATA_W d; char raw[sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W) + 1024]; } det;
        det.d.cbSize = sizeof det.d;
        if (!SetupDiGetDeviceInterfaceDetailW(set, &ifd, &det.d, sizeof det, NULL, NULL)) continue;
        bool open = false;
        for (int i = 0; i < WIIMOTE_MAX; i++)
            if (g_rm[i].h && !_wcsicmp(g_rm[i].path, det.d.DevicePath)) open = true;
        if (open) continue;
        int in_len, out_len;
        HANDLE h = open_remote(det.d.DevicePath, &in_len, &out_len);
        if (!h) continue;
        remote *r = &g_rm[slot];
        if (r->thread) { WaitForSingleObject(r->thread, 2000); CloseHandle(r->thread); r->thread = NULL; }
        memset(&r->wov, 0, sizeof r->wov);
        r->wov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        InitializeSRWLock(&r->wlock);
        r->h = h;
        wcsncpy(r->path, det.d.DevicePath, ARRAY_LEN(r->path) - 1);
        r->in_len = in_len;
        r->out_len = out_len;
        r->write_mode = 0;
        r->stop = false;
        AcquireSRWLockExclusive(&g_lock);
        r->connected = true;
        r->pointing = r->aim_valid = false;
        r->battery = -1;
        r->buttons = 0;
        r->dots = 0;
        r->told_write_fail = r->told_ir = r->told_bar = r->told_status = false;
        memset(&r->track, 0, sizeof r->track);
        ReleaseSRWLockExclusive(&g_lock);
        LOGI("wiimote: player %d's remote connected (reports %d/%d bytes)", slot + 1, in_len, out_len);
        r->thread = CreateThread(NULL, 0, reader, (void *)(intptr_t)slot, 0, NULL);
    }
    SetupDiDestroyDeviceInfoList(set);
}

static DWORD WINAPI scanner(void *arg) {
    (void)arg;
    for (;;) {
        bool room = false;
        for (int i = 0; i < WIIMOTE_MAX; i++)
            if (!g_rm[i].h) room = true;
        if (room) scan();
        Sleep(3000);
    }
    return 0;
}

void wiimote_start(void) {
    if (g_started) return;
    g_started = true;
    CloseHandle(CreateThread(NULL, 0, scanner, NULL, 0, NULL));
}

bool wiimote_get(int i, wiimote_info *out) {
    if (i < 0 || i >= WIIMOTE_MAX) return false;
    remote *r = &g_rm[i];
    AcquireSRWLockShared(&g_lock);
    bool c = r->connected;
    if (out) {
        out->connected = c;
        out->pointing = c && r->pointing && GetTickCount() - r->last_ir < 150;
        out->aim_valid = c && r->aim_valid;
        out->x = r->x;
        out->y = r->y;
        out->raw_x = r->raw_x;
        out->raw_y = r->raw_y;
        out->buttons = c ? r->buttons : 0;
        out->battery = r->battery;
        out->dots = out->pointing ? r->dots : 0;
        out->calibrated = g_cal_have[i];
    }
    ReleaseSRWLockShared(&g_lock);
    return c;
}

void wiimote_set_calibration(int i, const float cal[4]) {
    if (i < 0 || i >= WIIMOTE_MAX) return;
    AcquireSRWLockExclusive(&g_lock);
    g_cal_have[i] = cal != NULL;
    if (cal) memcpy(g_cal[i], cal, sizeof g_cal[i]);
    g_rm[i].aim_valid = false;  /* start the smoothed aim over in the new mapping */
    ReleaseSRWLockExclusive(&g_lock);
}

/* ---- self-test (no remote needed) ---- */

/* Extended IR bytes for up to 4 dots (x, y, size; x < 0 = no dot). */
static void make_ir(uint8_t ir[12], const float d[4][3]) {
    for (int i = 0; i < 4; i++) {
        uint8_t *o = ir + 3 * i;
        if (d[i][0] < 0) { o[0] = o[1] = o[2] = 0xFF; continue; }
        int x = (int)lroundf(d[i][0]), y = (int)lroundf(d[i][1]), s = (int)d[i][2];
        o[0] = (uint8_t)x;
        o[1] = (uint8_t)y;
        o[2] = (uint8_t)(((y >> 8) & 3) << 6 | ((x >> 8) & 3) << 4 | (s & 0x0F));
    }
}

static int check(const char *what, float got, float want, int *fails) {
    bool ok = fabsf(got - want) < 0.01f;
    printf("  %-58s %7.3f (want %.3f) %s\n", what, got, want, ok ? "ok" : "FAIL");
    if (!ok) (*fails)++;
    return ok;
}

/* A rolled remote: the camera's picture turns around its centre. */
static void roll(float *x, float *y, float deg) {
    float a = deg * PI_F / 180.0f, cx = *x - CAM_W / 2, cy = *y - CAM_H / 2;
    *x = cx * cosf(a) - cy * sinf(a) + CAM_W / 2;
    *y = cx * sinf(a) + cy * cosf(a) + CAM_H / 2;
}

int wiimote_selftest(void) {
    int fails = 0;
    uint8_t ir[12];
    float u, v;
    printf("Wii Remote self-test\n");

    ir_track t = {0};
    float centred[4][3] = {{412, 384, 3}, {612, 384, 3}, {-1}, {-1}};
    make_ir(ir, centred);
    ir_pointer(&t, ir, &u, &v);
    check("sensor bar in the middle of the view: pointer x", u, 0.5f, &fails);
    check("sensor bar in the middle of the view: pointer y", v, 0.5f, &fails);

    /* bar centred at camera (600, 300): pointer 1 - 600/1024, 1 - 300/768 */
    float want_u = 1.0f - 600.0f / CAM_W, want_v = 1.0f - 300.0f / CAM_H;
    float off[4][3] = {{500, 300, 3}, {700, 300, 3}, {-1}, {-1}};
    t = (ir_track){0};
    make_ir(ir, off);
    ir_pointer(&t, ir, &u, &v);
    check("bar up and to the right in view: pointer x", u, want_u, &fails);
    check("bar up and to the right in view: pointer y", v, want_v, &fails);

    /* the same aim with the remote rolled 45 degrees: the roll is undone */
    float rolled[4][3] = {{500, 300, 3}, {700, 300, 3}, {-1}, {-1}};
    roll(&rolled[0][0], &rolled[0][1], 45);
    roll(&rolled[1][0], &rolled[1][1], 45);
    t = (ir_track){0};
    make_ir(ir, rolled);
    ir_pointer(&t, ir, &u, &v);
    check("same aim, remote rolled 45 degrees: pointer x", u, want_u, &fails);
    check("same aim, remote rolled 45 degrees: pointer y", v, want_v, &fails);

    /* a smaller reflection besides the two lights is ignored */
    float extra[4][3] = {{500, 300, 4}, {100, 700, 1}, {700, 300, 4}, {-1}};
    t = (ir_track){0};
    make_ir(ir, extra);
    ir_pointer(&t, ir, &u, &v);
    check("plus a small stray reflection: pointer x", u, want_u, &fails);

    /* one light leaves the view: the pointer keeps following the other */
    float pair[4][3] = {{500, 300, 3}, {700, 300, 3}, {-1}, {-1}};
    t = (ir_track){0};
    make_ir(ir, pair);
    ir_pointer(&t, ir, &u, &v);
    float right_only[4][3] = {{760, 320, 3}, {-1}, {-1}, {-1}};  /* the right light moved by (60, 20) */
    make_ir(ir, right_only);
    ir_pointer(&t, ir, &u, &v);
    check("one light out of view, moved by (60, 20): pointer x", u, 1.0f - 660.0f / CAM_W, &fails);
    check("one light out of view, moved by (60, 20): pointer y", v, 1.0f - 320.0f / CAM_H, &fails);

    float none[4][3] = {{-1}, {-1}, {-1}, {-1}};
    make_ir(ir, none);
    bool seen = ir_pointer(&t, ir, &u, &v);
    check("no lights in view: pointing (0 = no)", seen ? 1.0f : 0.0f, 0.0f, &fails);

    /* calibration: pointer 0.3 at the top-left target, 0.7 at the bottom-right one */
    float cal[4] = {0.3f, 0.35f, 0.7f, 0.75f}, x, y;
    calibrate(cal, true, 0.3f, 0.35f, &x, &y);
    check("calibrated: aiming at the top-left target gives x", x, 0.1f, &fails);
    check("calibrated: aiming at the top-left target gives y", y, 0.1f, &fails);
    calibrate(cal, true, 0.5f, 0.55f, &x, &y);
    check("calibrated: halfway between the targets gives x", x, 0.5f, &fails);
    check("calibrated: halfway between the targets gives y", y, 0.5f, &fails);

    /* a whole input report: buttons B and Plus held, bar in the middle */
    uint8_t rep[22] = {0x33, 0x10, 0x04, 0x80, 0x80, 0x80};
    make_ir(rep + 6, centred);
    g_rm[0].connected = true;
    on_report(0, rep, sizeof rep);
    wiimote_info wi;
    wiimote_get(0, &wi);
    check("report 0x33: B held (1 = yes)", (wi.buttons & WM_B) ? 1.0f : 0.0f, 1.0f, &fails);
    check("report 0x33: Plus held (1 = yes)", (wi.buttons & WM_PLUS) ? 1.0f : 0.0f, 1.0f, &fails);
    check("report 0x33: A not held (0 = no)", (wi.buttons & WM_A) ? 1.0f : 0.0f, 0.0f, &fails);
    check("report 0x33: aim x", wi.x, 0.5f, &fails);
    uint8_t st[7] = {0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x64};
    on_report(0, st, sizeof st);
    wiimote_get(0, &wi);
    check("status report: battery percent", (float)wi.battery, 50.0f, &fails);
    memset(&g_rm[0], 0, sizeof g_rm[0]);

    printf("%s (%d failed)\n", fails ? "FAILED" : "passed", fails);
    return fails ? 1 : 0;
}
