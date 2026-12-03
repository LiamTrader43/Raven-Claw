/* Synthesised /proc, /sys and /dev files, generated from the Windows host. */
#include "lx.h"
#include <intrin.h>
#include <bcrypt.h>
#include "det.h"

typedef struct { char *buf; size_t len, cap; } sbuf;
static void sb_printf(sbuf *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = _vscprintf(fmt, ap);
    va_end(ap);
    if (b->len + n + 1 > b->cap) {
        b->cap = (b->len + n + 1) * 2;
        b->buf = realloc(b->buf, b->cap);
    }
    va_start(ap, fmt);
    vsnprintf(b->buf + b->len, n + 1, fmt, ap);
    va_end(ap);
    b->len += n;
}

static void cpu_brand(char out[49]) {
    int r[4];
    memset(out, 0, 49);
    __cpuid(r, 0x80000000);
    if ((unsigned)r[0] >= 0x80000004) {
        for (int i = 0; i < 3; i++) { __cpuid(r, 0x80000002 + i); memcpy(out + 16 * i, r, 16); }
    } else {
        strcpy(out, "Generic x86-64 CPU");
    }
    char *s = out;
    while (*s == ' ') s++;
    memmove(out, s, strlen(s) + 1);
}

static void cpu_flags(sbuf *b) {
    int r1[4], r7[4] = {0}, re[4];
    __cpuid(r1, 1);
    __cpuidex(r7, 7, 0);
    __cpuid(re, 0x80000001);
    struct { int reg; int bit; const char *name; int leaf; } k[] = {
        {3, 0, "fpu", 1}, {3, 4, "tsc", 1}, {3, 8, "cx8", 1}, {3, 15, "cmov", 1}, {3, 23, "mmx", 1},
        {3, 24, "fxsr", 1}, {3, 25, "sse", 1}, {3, 26, "sse2", 1}, {3, 28, "ht", 1},
        {2, 0, "pni", 1}, {2, 1, "pclmulqdq", 1}, {2, 9, "ssse3", 1}, {2, 12, "fma", 1}, {2, 13, "cx16", 1},
        {2, 19, "sse4_1", 1}, {2, 20, "sse4_2", 1}, {2, 22, "movbe", 1}, {2, 23, "popcnt", 1}, {2, 25, "aes", 1},
        {2, 26, "xsave", 1}, {2, 28, "avx", 1}, {2, 29, "f16c", 1}, {2, 30, "rdrand", 1},
        {3, 11, "syscall", 0x80}, {3, 20, "nx", 0x80}, {3, 29, "lm", 0x80}, {2, 0, "lahf_lm", 0x80},
        {1, 3, "bmi1", 7}, {1, 5, "avx2", 7}, {1, 8, "bmi2", 7}, {1, 16, "avx512f", 7},
    };
    sb_printf(b, "flags\t\t:");
    for (size_t i = 0; i < ARRAY_LEN(k); i++) {
        int *r = k[i].leaf == 1 ? r1 : k[i].leaf == 7 ? r7 : re;
        if ((unsigned)r[k[i].reg] >> k[i].bit & 1) sb_printf(b, " %s", k[i].name);
    }
    sb_printf(b, "\n");
}

static void gen_cpuinfo(sbuf *b) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    char brand[49];
    cpu_brand(brand);
    int r[4];
    __cpuid(r, 0);
    char vendor[13] = {0};
    memcpy(vendor, &r[1], 4); memcpy(vendor + 4, &r[3], 4); memcpy(vendor + 8, &r[2], 4);
    __cpuid(r, 1);
    int family = (r[0] >> 8) & 0xF, model = (r[0] >> 4) & 0xF, stepping = r[0] & 0xF;
    if (family == 6 || family == 15) model |= ((r[0] >> 16) & 0xF) << 4;
    if (family == 15) family += (r[0] >> 20) & 0xFF;
    DWORD mhz = 3000, sz = sizeof mhz;
    RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"~MHz",
                 RRF_RT_REG_DWORD, NULL, &mhz, &sz);
    for (DWORD i = 0; i < si.dwNumberOfProcessors; i++) {
        sb_printf(b, "processor\t: %lu\nvendor_id\t: %s\ncpu family\t: %d\nmodel\t\t: %d\nmodel name\t: %s\n"
                     "stepping\t: %d\ncpu MHz\t\t: %lu.000\ncache size\t: 8192 KB\nphysical id\t: 0\n"
                     "siblings\t: %lu\ncore id\t\t: %lu\ncpu cores\t: %lu\nfpu\t\t: yes\n",
                  i, vendor, family, model, brand, stepping, mhz, si.dwNumberOfProcessors, i, si.dwNumberOfProcessors);
        cpu_flags(b);
        sb_printf(b, "bogomips\t: %lu.00\nclflush size\t: 64\ncache_alignment\t: 64\naddress sizes\t: 48 bits physical, 48 bits virtual\n\n", mhz * 2);
    }
}

static void gen_meminfo(sbuf *b) {
    MEMORYSTATUSEX ms = {sizeof ms};
    GlobalMemoryStatusEx(&ms);
    uint64_t tot = ms.ullTotalPhys / 1024, avail = ms.ullAvailPhys / 1024;
    sb_printf(b, "MemTotal:       %llu kB\nMemFree:        %llu kB\nMemAvailable:   %llu kB\n"
                 "Buffers:        0 kB\nCached:         0 kB\nSwapCached:     0 kB\n"
                 "SwapTotal:      0 kB\nSwapFree:       0 kB\n",
              tot, avail, avail);
}

static void gen_boot_id(sbuf *b) {
    static char id[40];
    if (!id[0]) {
        uint8_t r[16];
        if (g_det) det_random(r, sizeof r);
        else BCryptGenRandom(NULL, r, sizeof r, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        snprintf(id, sizeof id, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                 r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12], r[13], r[14], r[15]);
    }
    sb_printf(b, "%s\n", id);
}

/* Returns malloc'd contents for a synthesised file, or NULL if `path` is not one. */
char *vfs_read(const char *path, size_t *len) {
    sbuf b = {0};
    if (!strcmp(path, "/proc/cpuinfo")) gen_cpuinfo(&b);
    else if (!strcmp(path, "/proc/meminfo")) gen_meminfo(&b);
    else if (!strcmp(path, "/proc/sys/kernel/random/boot_id")) gen_boot_id(&b);
    else if (!strcmp(path, "/proc/1/cgroup")) sb_printf(&b, "0::/\n");
    else if (!strcmp(path, "/proc/net/route"))
        sb_printf(&b, "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT\n");
    else if (!strcmp(path, "/sys/class/dmi/id/bios_vendor")) sb_printf(&b, "Fireteam\n");
    else if (!strcmp(path, "/sys/class/dmi/id/bios_version")) sb_printf(&b, "1.0\n");
    else if (!strcmp(path, "/sys/class/dmi/id/bios_date")) sb_printf(&b, "01/01/2018\n");
    else return NULL;
    if (!b.buf) b.buf = calloc(1, 1);
    *len = b.len;
    return b.buf;
}

bool vfs_is_random(const char *path) {
    return !strcmp(path, "/dev/urandom") || !strcmp(path, "/dev/random") || !strcmp(path, "/dev/srandom");
}

void vfs_random(void *buf, size_t n) {
    if (g_det) { det_random(buf, n); return; }
    BCryptGenRandom(NULL, buf, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
}

/* Wrap `data` in a delete-on-close temp file, positioned at the start. */
HANDLE vfs_handle_from_data(const char *data, size_t len) {
    wchar_t dir[1100], name[1200];
    swprintf(dir, ARRAY_LEN(dir), L"%ls\\env\\tmp", g_cfg.halo);
    GetTempFileNameW(dir, L"vfs", 0, name);
    HANDLE h = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD put;
        WriteFile(h, data, (DWORD)len, &put, NULL);
        SetFilePointer(h, 0, NULL, FILE_BEGIN);
    }
    return h;
}

/* Materialise a synthesised file as a delete-on-close temp file. */
HANDLE vfs_open_handle(const char *path) {
    size_t len;
    char *data;
    if (vfs_is_random(path)) {
        len = 1 << 16;
        data = malloc(len);
        vfs_random(data, len);
    } else {
        data = vfs_read(path, &len);
        if (!data) return INVALID_HANDLE_VALUE;
    }
    HANDLE h = vfs_handle_from_data(data, len);
    free(data);
    return h;
}

static bool sha1_file(const wchar_t *path, uint8_t out[20]) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    BCRYPT_HASH_HANDLE hh = NULL;
    bool ok = BCryptCreateHash(BCRYPT_SHA1_ALG_HANDLE, &hh, NULL, 0, NULL, 0, 0) == 0;
    static uint8_t buf[1 << 20];
    DWORD got;
    while (ok && ReadFile(f, buf, sizeof buf, &got, NULL) && got) ok = BCryptHashData(hh, buf, got, 0) == 0;
    if (ok) ok = BCryptFinishHash(hh, out, 20, 0) == 0;
    if (hh) BCryptDestroyHash(hh);
    CloseHandle(f);
    return ok;
}

/* Output of a shell command run through popen(), for the few the game uses.
 * Returns malloc'd text (possibly empty) and the exit status. */
char *vfs_command_output(const char *cmd, size_t *len, int *status) {
    sbuf b = {0};
    *status = 0;
    if (!strncmp(cmd, "sha1sum ", 8)) {
        /* sha1sum "<path>" or sha1sum <path> */
        char path[1024];
        const char *a = cmd + 8;
        while (*a == ' ') a++;
        size_t n = 0;
        if (*a == '"') {
            a++;
            while (*a && *a != '"' && n + 1 < sizeof path) path[n++] = *a++;
        } else {
            while (*a && *a != ' ' && n + 1 < sizeof path) path[n++] = *a++;
        }
        path[n] = 0;
        wchar_t *w = lx_path(path);
        uint8_t h[20];
        if (w && sha1_file(w, h)) {
            for (int i = 0; i < 20; i++) sb_printf(&b, "%02x", h[i]);
            sb_printf(&b, "  %s\n", path);
        } else {
            *status = 1;
        }
        free(w);
    } else {
        /* udevadm, sed, grep pipelines: no output, failure status. */
        LOGI("popen(\"%s\"): no Windows equivalent, returning no output", cmd);
        *status = 1;
    }
    if (!b.buf) b.buf = calloc(1, 1);
    *len = b.len;
    return b.buf;
}
