/* FMOD 1.10 bridge.
 *
 * The game calls FMOD's C++ API by its Itanium-mangled Linux names (59
 * methods) plus two C functions. TeknoParrot ships the matching Windows
 * build (fmod64.dll / fmodstudio64.dll 1.10.2), which also exports FMOD's C
 * API. Every C++ method is a thin wrapper over a C function with the same
 * arguments (the object handle first), so each import below is a System V
 * wrapper that calls the C function.
 *
 * Differences handled here:
 *  - C++ bool arguments become FMOD_BOOL;
 *  - file names are Linux paths and are translated (sounds, banks);
 *  - callbacks registered by the game are System V functions, so FMOD gets
 *    a Microsoft-convention trampoline that forwards to them;
 *  - FMOD_Memory_Initialize / FMOD_Debug_Initialize are accepted and
 *    ignored (FMOD then uses its own allocator and default logging).
 * ChannelControl methods go through the FMOD_Channel_* functions, which are
 * the same ChannelControl code and accept channel groups too. */
#include "lx.h"
#include "registry.h"
#include "../det.h"
#include "../snapshot.h"
#include <windows.h>

typedef int FRES;
typedef void *H;

#define FMOD_OK 0
#define FMOD_ERR_HEADER_MISMATCH 20
#define FMOD_ERR_FILE_NOTFOUND 18
#define FMOD_OPENUSER 0x00000008u
#define FMOD_OPENMEMORY 0x00000800u
#define FMOD_OPENMEMORY_POINT 0x10000000u
#define FMOD_UNICODE 0x01000000u

/* ---- the DLLs ---- */
static HMODULE g_core, g_studio;

static void *fmod_proc(const char *name) {
    void *p = (void *)GetProcAddress(g_core, name);
    if (!p && g_studio) p = (void *)GetProcAddress(g_studio, name);
    if (!p) fatal("FMOD DLLs do not export %s", name);
    return p;
}

static void fmod_load(void) {
    if (g_core) return;
    wchar_t path[1100];
    swprintf(path, ARRAY_LEN(path), L"%ls\\fmod64.dll", g_cfg.tplibs);
    g_core = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_core) fatal("could not load %ls (error %lu)", path, GetLastError());
    swprintf(path, ARRAY_LEN(path), L"%ls\\fmodstudio64.dll", g_cfg.tplibs);
    g_studio = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_studio) fatal("could not load %ls (error %lu)", path, GetLastError());
    LOGI("FMOD: loaded fmod64.dll and fmodstudio64.dll from %ls", g_cfg.tplibs);
}

/* Resolve each C function once, on first use. */
#define FN(name, ret, params)                                    \
    typedef ret (*name##_t) params;                              \
    static name##_t p_##name(void) {                             \
        static name##_t f;                                       \
        if (!f) { fmod_load(); f = (name##_t)fmod_proc(#name); } \
        return f;                                                \
    }

/* ---- callbacks: Microsoft-convention trampolines into game code ---- */
typedef SYSV FRES (*ev_cb_sysv)(unsigned type, H event, void *params);
typedef SYSV FRES (*cc_cb_sysv)(H cc, int cctype, int cbtype, void *d1, void *d2);
#define CB_SLOTS 16
static ev_cb_sysv g_ev_cb[CB_SLOTS];
static cc_cb_sysv g_cc_cb[CB_SLOTS];
static SRWLOCK g_cb_lock = SRWLOCK_INIT;

/* The callbacks run game code, also on FMOD's own threads: not while a
 * checkpoint is being saved or loaded (snapshot.c). */
#define EV_TRAMP(i)                                                  static FRES ev_tramp_##i(unsigned t, H e, void *p) {                 snapshot_gate_enter();                                           FRES r = g_ev_cb[i](t, e, p);                                    snapshot_gate_leave();                                           return r;                                                    }
#define CC_TRAMP(i)                                                        static FRES cc_tramp_##i(H c, int a, int b, void *d1, void *d2) {         snapshot_gate_enter();                                                 FRES r = g_cc_cb[i](c, a, b, d1, d2);                                  snapshot_gate_leave();                                                 return r;                                                          }
EV_TRAMP(0) EV_TRAMP(1) EV_TRAMP(2) EV_TRAMP(3) EV_TRAMP(4) EV_TRAMP(5) EV_TRAMP(6) EV_TRAMP(7)
EV_TRAMP(8) EV_TRAMP(9) EV_TRAMP(10) EV_TRAMP(11) EV_TRAMP(12) EV_TRAMP(13) EV_TRAMP(14) EV_TRAMP(15)
CC_TRAMP(0) CC_TRAMP(1) CC_TRAMP(2) CC_TRAMP(3) CC_TRAMP(4) CC_TRAMP(5) CC_TRAMP(6) CC_TRAMP(7)
CC_TRAMP(8) CC_TRAMP(9) CC_TRAMP(10) CC_TRAMP(11) CC_TRAMP(12) CC_TRAMP(13) CC_TRAMP(14) CC_TRAMP(15)
static void *const k_ev_tramp[CB_SLOTS] = {
    ev_tramp_0, ev_tramp_1, ev_tramp_2, ev_tramp_3, ev_tramp_4, ev_tramp_5, ev_tramp_6, ev_tramp_7,
    ev_tramp_8, ev_tramp_9, ev_tramp_10, ev_tramp_11, ev_tramp_12, ev_tramp_13, ev_tramp_14, ev_tramp_15,
};
static void *const k_cc_tramp[CB_SLOTS] = {
    cc_tramp_0, cc_tramp_1, cc_tramp_2, cc_tramp_3, cc_tramp_4, cc_tramp_5, cc_tramp_6, cc_tramp_7,
    cc_tramp_8, cc_tramp_9, cc_tramp_10, cc_tramp_11, cc_tramp_12, cc_tramp_13, cc_tramp_14, cc_tramp_15,
};

/* The trampoline for game callback `fn` (one slot per distinct function). */
static void *tramp_for(void **slots, void *const *tramps, void *fn) {
    if (!fn) return NULL;
    void *r = NULL;
    AcquireSRWLockExclusive(&g_cb_lock);
    for (int i = 0; i < CB_SLOTS && !r; i++) {
        if (slots[i] == fn) r = tramps[i];
        else if (!slots[i]) { slots[i] = fn; r = tramps[i]; }
    }
    ReleaseSRWLockExclusive(&g_cb_lock);
    if (!r) fatal("FMOD: more than %d distinct callbacks", CB_SLOTS);
    return r;
}

/* ---- paths ---- */
static char *win_path_utf8(const char *lx) {
    wchar_t *w = lx_path(lx);
    if (!w) return NULL;
    char *u = wide_to_utf8(w);
    free(w);
    return u;
}

/* ---- C functions ---- */
static SYSV FRES sh_FMOD_Memory_Initialize(void *pool, int len, void *a, void *r, void *f, unsigned flags) {
    LOGD("FMOD_Memory_Initialize(pool %p, %d bytes): using FMOD's own allocator", pool, len);
    return FMOD_OK;
}
static SYSV FRES sh_FMOD_Debug_Initialize(unsigned flags, int mode, void *cb, const char *file) { return FMOD_OK; }

/* ---- Studio::System ---- */
FN(FMOD_Studio_System_Create, FRES, (H *, unsigned))
FN(FMOD_Studio_System_Initialize, FRES, (H, int, unsigned, unsigned, void *))
FN(FMOD_Studio_System_Release, FRES, (H))
FN(FMOD_Studio_System_Update, FRES, (H))
FN(FMOD_Studio_System_FlushCommands, FRES, (H))
FN(FMOD_Studio_System_GetLowLevelSystem, FRES, (H, H *))
FN(FMOD_Studio_System_LoadBankFile, FRES, (H, const char *, unsigned, H *))
FN(FMOD_Studio_System_GetBus, FRES, (H, const char *, H *))
FN(FMOD_Studio_System_GetEvent, FRES, (H, const char *, H *))
FN(FMOD_Studio_System_SetListenerAttributes, FRES, (H, int, const void *))

static SYSV FRES studio_create(H *sys, unsigned version) {
    FRES r = p_FMOD_Studio_System_Create()(sys, version);
    if (r == FMOD_ERR_HEADER_MISMATCH) {
        LOGI("FMOD: game headers are %#x, using the DLL's 1.10.02", version);
        r = p_FMOD_Studio_System_Create()(sys, 0x00011002);
    }
    LOGI("FMOD::Studio::System::create = %d", r);
    return r;
}
static H g_studio_sys;  /* the game's Studio system, once initialised */
FN(FMOD_System_SetOutput, FRES, (H, int))
static SYSV FRES studio_initialize(H s, int maxch, unsigned sflags, unsigned flags, void *extra) {
    /* FIRETEAM_NOSOUND=1: no audio device (unattended tests). */
    H core = NULL;
    /* Deterministic test mode: mix only when Studio updates (on the game
     * thread), without a sound device, so sound advances per frame. */
    if (g_det && p_FMOD_Studio_System_GetLowLevelSystem()(s, &core) == FMOD_OK && core) {
        LOGI("FMOD: deterministic test mode, non-realtime mixing = %d", p_FMOD_System_SetOutput()(core, 4 /* FMOD_OUTPUTTYPE_NOSOUND_NRT */));
        sflags |= 0x2;  /* FMOD_STUDIO_INIT_SYNCHRONOUS_UPDATE */
    } else if (GetEnvironmentVariableA("FIRETEAM_NOSOUND", NULL, 0) &&
        p_FMOD_Studio_System_GetLowLevelSystem()(s, &core) == FMOD_OK && core)
        LOGI("FMOD: no sound output (FIRETEAM_NOSOUND) = %d", p_FMOD_System_SetOutput()(core, 2 /* FMOD_OUTPUTTYPE_NOSOUND */));
    FRES r = p_FMOD_Studio_System_Initialize()(s, maxch, sflags, flags, extra);
    LOGI("FMOD::Studio::System::initialize(%d, %#x, %#x) = %d", maxch, sflags, flags, r);
    if (r == FMOD_OK) g_studio_sys = s;
    return r;
}

/* Online play (stream_host.cpp): a DSP at the head of the master channel
 * group hands the final mix to the stream while passing it through
 * unchanged. FMOD 1.10's FMOD_DSP_DESCRIPTION (plugin SDK version 110). */
typedef FRES (__stdcall *dsp_read_fn)(void *state, float *in, float *out, unsigned len, int inch, int *outch);
typedef struct {
    unsigned pluginsdkversion;
    char name[32];
    unsigned version;
    int numinputbuffers, numoutputbuffers;
    void *create, *release, *reset;
    dsp_read_fn read;
    void *process, *setposition;
    int numparameters;
    void *paramdesc;
    void *setfloat, *setint, *setbool, *setdata, *getfloat, *getint, *getbool, *getdata;
    void *shouldiprocess, *userdata, *sys_register, *sys_deregister, *sys_mix;
} fmod_dsp_desc;
FN(FMOD_System_CreateDSP, FRES, (H, const fmod_dsp_desc *, H *))
FN(FMOD_System_GetMasterChannelGroup, FRES, (H, H *))
FN(FMOD_System_GetSoftwareFormat, FRES, (H, int *, int *, int *))
FN(FMOD_ChannelGroup_AddDSP, FRES, (H, int, H))
FN(FMOD_ChannelGroup_RemoveDSP, FRES, (H, H))
FN(FMOD_DSP_Release, FRES, (H))
void stream_host_audio(const float *pcm, int frames, int channels, int rate);
static int g_mix_rate = 48000;
static FRES __stdcall capture_read(void *state, float *in, float *out, unsigned len, int inch, int *outch) {
    if (in && out && inch > 0) {
        memcpy(out, in, (size_t)len * inch * sizeof(float));
        stream_host_audio(in, (int)len, inch, g_mix_rate);
    }
    if (outch) *outch = inch;
    return FMOD_OK;
}
bool fmod_capture(bool on) {
    static H dsp, group;
    if (!g_studio_sys) return false;
    H core = NULL;
    if (p_FMOD_Studio_System_GetLowLevelSystem()(g_studio_sys, &core) != FMOD_OK || !core) return false;
    if (on && !dsp) {
        static fmod_dsp_desc d;
        memset(&d, 0, sizeof d);
        d.pluginsdkversion = 110;
        strcpy(d.name, "Raven Claw capture");
        d.version = 1;
        d.numinputbuffers = 1;
        d.numoutputbuffers = 1;
        d.read = capture_read;
        int rate = 0, mode = 0, raw = 0;
        if (p_FMOD_System_GetSoftwareFormat()(core, &rate, &mode, &raw) == FMOD_OK && rate > 0) g_mix_rate = rate;
        FRES r = p_FMOD_System_CreateDSP()(core, &d, &dsp);
        if (r == FMOD_OK) r = p_FMOD_System_GetMasterChannelGroup()(core, &group);
        if (r == FMOD_OK) r = p_FMOD_ChannelGroup_AddDSP()(group, 0 /* FMOD_CHANNELCONTROL_DSP_HEAD */, dsp);
        LOGI("FMOD: sound capture for streaming %s (%d Hz) = %d", r == FMOD_OK ? "on" : "failed", g_mix_rate, r);
        if (r != FMOD_OK && dsp) { p_FMOD_DSP_Release()(dsp); dsp = NULL; }
        return r == FMOD_OK;
    }
    if (!on && dsp) {
        p_FMOD_ChannelGroup_RemoveDSP()(group, dsp);
        p_FMOD_DSP_Release()(dsp);
        dsp = NULL;
        LOGI("FMOD: sound capture off");
    }
    return true;
}

/* Pausing the game (settings overlay): suspending the mixer stops every
 * sound and Studio's timelines, which are driven by the mix clock. Called on
 * the game thread, which is the only one that calls into FMOD. */
void fmod_pause(bool on) {
    static bool paused;
    if (on == paused || !g_studio_sys) return;
    typedef FRES (*sys_fn)(H);
    sys_fn fn = (sys_fn)GetProcAddress(g_core, on ? "FMOD_System_MixerSuspend" : "FMOD_System_MixerResume");
    H core = NULL;
    FRES r = fn ? p_FMOD_Studio_System_GetLowLevelSystem()(g_studio_sys, &core) : -1;
    if (r == FMOD_OK) r = fn(core);
    if (r == FMOD_OK) paused = on;
    if (r == FMOD_OK) LOGI("FMOD: mixer %s", on ? "suspended" : "resumed");
    else LOGW("FMOD: could not %s the mixer (%d)", on ? "suspend" : "resume", r);
}
static SYSV FRES studio_release(H s) { return p_FMOD_Studio_System_Release()(s); }
static SYSV FRES studio_update(H s) { return p_FMOD_Studio_System_Update()(s); }
static SYSV FRES studio_flush(H s) { return p_FMOD_Studio_System_FlushCommands()(s); }
static SYSV FRES studio_lowlevel(H s, H *o) { return p_FMOD_Studio_System_GetLowLevelSystem()(s, o); }
/* ---- checkpoints: banks, event instances, sounds and channels ----
 * Like GL objects (gl.c): while a checkpoint exists, what the game releases
 * stays until the next save, and what it creates is stopped and released by
 * a load (the game no longer knows about it). */
typedef struct { H *v; size_t n, cap; } h_list;
static h_list g_inst_born, g_inst_dead, g_sound_born, g_sound_dead, g_chan_born, g_bank_born, g_bank_dead;
static SRWLOCK g_track_lock = SRWLOCK_INIT;
static void h_add(h_list *l, H h) {
    AcquireSRWLockExclusive(&g_track_lock);
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 64;
        l->v = realloc(l->v, l->cap * sizeof *l->v);
    }
    l->v[l->n++] = h;
    ReleaseSRWLockExclusive(&g_track_lock);
}
static bool h_take(h_list *l, H h) {
    bool r = false;
    AcquireSRWLockExclusive(&g_track_lock);
    for (size_t i = l->n; i-- > 0 && !r;)
        if (l->v[i] == h) { l->v[i] = l->v[--l->n]; r = true; }
    ReleaseSRWLockExclusive(&g_track_lock);
    return r;
}
/* Released after the save: keep it (true) unless it was also made after it. */
static bool keep_released(h_list *born, h_list *dead, H h) {
    if (!snapshot_exists() || h_take(born, h)) return false;
    h_add(dead, h);
    return true;
}

static SYSV FRES studio_load_bank(H s, const char *file, unsigned flags, H *bank) {
    char *w = win_path_utf8(file);
    FRES r = w ? p_FMOD_Studio_System_LoadBankFile()(s, w, flags, bank) : FMOD_ERR_FILE_NOTFOUND;
    LOGD("FMOD: loadBankFile(%s) = %d", file, r);
    free(w);
    if (r == FMOD_OK && bank && snapshot_exists()) h_add(&g_bank_born, *bank);
    return r;
}
static SYSV FRES studio_get_bus(H s, const char *path, H *bus) { return p_FMOD_Studio_System_GetBus()(s, path, bus); }
static SYSV FRES studio_get_event(H s, const char *path, H *ev) { return p_FMOD_Studio_System_GetEvent()(s, path, ev); }
static SYSV FRES studio_set_listener(H s, int i, const void *attr) { return p_FMOD_Studio_System_SetListenerAttributes()(s, i, attr); }

/* ---- Studio::Bank / Bus ---- */
FN(FMOD_Studio_Bank_Unload, FRES, (H))
FN(FMOD_Studio_Bank_LoadSampleData, FRES, (H))
FN(FMOD_Studio_Bus_GetChannelGroup, FRES, (H, H *))
FN(FMOD_Studio_Bus_StopAllEvents, FRES, (H, int))
FN(FMOD_Studio_Bus_SetMute, FRES, (H, int))
FN(FMOD_Studio_Bus_SetVolume, FRES, (H, float))
static SYSV FRES bank_unload(H b) { return keep_released(&g_bank_born, &g_bank_dead, b) ? FMOD_OK : p_FMOD_Studio_Bank_Unload()(b); }
static SYSV FRES bank_load_samples(H b) { return p_FMOD_Studio_Bank_LoadSampleData()(b); }
static SYSV FRES bus_get_group(H b, H *g) { return p_FMOD_Studio_Bus_GetChannelGroup()(b, g); }
static SYSV FRES bus_stop_all(H b, int mode) { return p_FMOD_Studio_Bus_StopAllEvents()(b, mode); }
static SYSV FRES bus_set_mute(H b, bool m) { return p_FMOD_Studio_Bus_SetMute()(b, m); }
static SYSV FRES bus_set_volume(H b, float v) { return p_FMOD_Studio_Bus_SetVolume()(b, v); }

/* ---- Studio::EventDescription ---- */
FN(FMOD_Studio_EventDescription_GetPath, FRES, (H, char *, int, int *))
FN(FMOD_Studio_EventDescription_GetInstanceList, FRES, (H, H *, int, int *))
FN(FMOD_Studio_EventDescription_GetInstanceCount, FRES, (H, int *))
FN(FMOD_Studio_EventDescription_GetMaximumDistance, FRES, (H, float *))
FN(FMOD_Studio_EventDescription_GetMinimumDistance, FRES, (H, float *))
FN(FMOD_Studio_EventDescription_CreateInstance, FRES, (H, H *))
static SYSV FRES desc_get_path(H d, char *p, int n, int *got) { return p_FMOD_Studio_EventDescription_GetPath()(d, p, n, got); }
static SYSV FRES desc_get_instances(H d, H *a, int n, int *c) { return p_FMOD_Studio_EventDescription_GetInstanceList()(d, a, n, c); }
static SYSV FRES desc_get_count(H d, int *c) { return p_FMOD_Studio_EventDescription_GetInstanceCount()(d, c); }
static SYSV FRES desc_get_max(H d, float *v) { return p_FMOD_Studio_EventDescription_GetMaximumDistance()(d, v); }
static SYSV FRES desc_get_min(H d, float *v) { return p_FMOD_Studio_EventDescription_GetMinimumDistance()(d, v); }
static SYSV FRES desc_create(H d, H *i) {
    FRES r = p_FMOD_Studio_EventDescription_CreateInstance()(d, i);
    if (r == FMOD_OK && snapshot_exists()) h_add(&g_inst_born, *i);
    return r;
}

/* ---- Studio::EventInstance ---- */
FN(FMOD_Studio_EventInstance_GetUserData, FRES, (H, void **))
FN(FMOD_Studio_EventInstance_SetUserData, FRES, (H, void *))
FN(FMOD_Studio_EventInstance_Set3DAttributes, FRES, (H, const void *))
FN(FMOD_Studio_EventInstance_Get3DAttributes, FRES, (H, void *))
FN(FMOD_Studio_EventInstance_Release, FRES, (H))
FN(FMOD_Studio_EventInstance_GetDescription, FRES, (H, H *))
FN(FMOD_Studio_EventInstance_SetCallback, FRES, (H, void *, unsigned))
FN(FMOD_Studio_EventInstance_Stop, FRES, (H, int))
FN(FMOD_Studio_EventInstance_SetParameterValue, FRES, (H, const char *, float))
FN(FMOD_Studio_EventInstance_SetVolume, FRES, (H, float))
FN(FMOD_Studio_EventInstance_Start, FRES, (H))
FN(FMOD_Studio_EventInstance_IsValid, int, (H))
static SYSV FRES inst_get_ud(H i, void **u) { return p_FMOD_Studio_EventInstance_GetUserData()(i, u); }
static SYSV FRES inst_set_ud(H i, void *u) { return p_FMOD_Studio_EventInstance_SetUserData()(i, u); }
static SYSV FRES inst_set_3d(H i, const void *a) { return p_FMOD_Studio_EventInstance_Set3DAttributes()(i, a); }
static SYSV FRES inst_get_3d(H i, void *a) { return p_FMOD_Studio_EventInstance_Get3DAttributes()(i, a); }
static SYSV FRES inst_release(H i) { return keep_released(&g_inst_born, &g_inst_dead, i) ? FMOD_OK : p_FMOD_Studio_EventInstance_Release()(i); }
static SYSV FRES inst_get_desc(H i, H *d) { return p_FMOD_Studio_EventInstance_GetDescription()(i, d); }
static SYSV FRES inst_set_callback(H i, void *cb, unsigned mask) {
    return p_FMOD_Studio_EventInstance_SetCallback()(i, tramp_for((void **)g_ev_cb, k_ev_tramp, cb), mask);
}
static SYSV FRES inst_stop(H i, int mode) { return p_FMOD_Studio_EventInstance_Stop()(i, mode); }
static SYSV FRES inst_set_param(H i, const char *n, float v) { return p_FMOD_Studio_EventInstance_SetParameterValue()(i, n, v); }
static SYSV FRES inst_set_volume(H i, float v) { return p_FMOD_Studio_EventInstance_SetVolume()(i, v); }
static SYSV FRES inst_start(H i) { return p_FMOD_Studio_EventInstance_Start()(i); }
static SYSV bool inst_is_valid(H i) { return p_FMOD_Studio_EventInstance_IsValid()(i) != 0; }

/* ---- core System ---- */
FN(FMOD_System_CreateSound, FRES, (H, const void *, unsigned, void *, H *))
FN(FMOD_System_GetNumDrivers, FRES, (H, int *))
FN(FMOD_System_SetSoftwareFormat, FRES, (H, int, int, int))
FN(FMOD_System_Set3DSettings, FRES, (H, float, float, float))
FN(FMOD_System_Get3DSettings, FRES, (H, float *, float *, float *))
FN(FMOD_System_PlaySound, FRES, (H, H, H, int, H *))
FN(FMOD_System_GetDriverInfo, FRES, (H, int, char *, int, void *, int *, int *, int *))
FN(FMOD_System_SetDriver, FRES, (H, int))
FN(FMOD_System_GetDriver, FRES, (H, int *))

/* FMOD_CREATESOUNDEXINFO callbacks (non-blocking, PCM read/seek, file I/O)
 * would need trampolines; check that the game leaves them unset. */
static void check_exinfo(const uint8_t *ex) {
    if (!ex) return;
    int cbsize;
    memcpy(&cbsize, ex, 4);
    static const int offs[] = {0x30, 0x38, 0x40, 0x88, 0x90, 0x98, 0xa0, 0xa8};
    for (size_t i = 0; i < ARRAY_LEN(offs); i++) {
        void *p;
        if (offs[i] + 8 > cbsize) break;
        memcpy(&p, ex + offs[i], 8);
        if (p) STUB_ONCE("FMOD createSound with callback fields in FMOD_CREATESOUNDEXINFO (offset %#x)", offs[i]);
    }
}

static SYSV FRES sys_create_sound(H s, const char *name, unsigned mode, void *ex, H *snd) {
    check_exinfo(ex);
    if (mode & (FMOD_OPENUSER | FMOD_OPENMEMORY | FMOD_OPENMEMORY_POINT) || !name)
        return p_FMOD_System_CreateSound()(s, name, mode, ex, snd);
    wchar_t *w = lx_path(name);
    if (!w) return FMOD_ERR_FILE_NOTFOUND;
    FRES r = p_FMOD_System_CreateSound()(s, w, mode | FMOD_UNICODE, ex, snd);
    LOGD("FMOD: createSound(%s) = %d", name, r);
    if (r == FMOD_OK && snapshot_exists()) h_add(&g_sound_born, *snd);
    free(w);
    return r;
}
static SYSV FRES sys_num_drivers(H s, int *n) { return p_FMOD_System_GetNumDrivers()(s, n); }
static SYSV FRES sys_set_format(H s, int rate, int mode, int raw) { return p_FMOD_System_SetSoftwareFormat()(s, rate, mode, raw); }
static SYSV FRES sys_set_3d(H s, float a, float b, float c) { return p_FMOD_System_Set3DSettings()(s, a, b, c); }
static SYSV FRES sys_get_3d(H s, float *a, float *b, float *c) { return p_FMOD_System_Get3DSettings()(s, a, b, c); }
static SYSV FRES sys_play(H s, H snd, H group, bool paused, H *ch) {
    FRES r = p_FMOD_System_PlaySound()(s, snd, group, paused, ch);
    if (r == FMOD_OK && ch && snapshot_exists()) h_add(&g_chan_born, *ch);
    return r;
}
static SYSV FRES sys_driver_info(H s, int id, char *name, int n, void *guid, int *rate, int *mode, int *channels) {
    return p_FMOD_System_GetDriverInfo()(s, id, name, n, guid, rate, mode, channels);
}
static SYSV FRES sys_set_driver(H s, int d) { return p_FMOD_System_SetDriver()(s, d); }
static SYSV FRES sys_get_driver(H s, int *d) { return p_FMOD_System_GetDriver()(s, d); }

/* ---- Sound / Channel / ChannelControl / DSP ---- */
FN(FMOD_Sound_Release, FRES, (H))
FN(FMOD_Channel_SetPosition, FRES, (H, unsigned, unsigned))
FN(FMOD_Channel_SetLoopCount, FRES, (H, int))
FN(FMOD_Channel_GetDSP, FRES, (H, int, H *))
FN(FMOD_Channel_SetPaused, FRES, (H, int))
FN(FMOD_Channel_SetCallback, FRES, (H, void *))
FN(FMOD_Channel_Stop, FRES, (H))
FN(FMOD_Channel_SetVolume, FRES, (H, float))
FN(FMOD_Channel_SetUserData, FRES, (H, void *))
FN(FMOD_Channel_GetUserData, FRES, (H, void **))
FN(FMOD_Channel_SetMode, FRES, (H, unsigned))
FN(FMOD_Channel_Set3DAttributes, FRES, (H, const void *, const void *, const void *))
FN(FMOD_Channel_SetPan, FRES, (H, float))
FN(FMOD_DSP_GetMeteringInfo, FRES, (H, void *, void *))
FN(FMOD_DSP_SetMeteringEnabled, FRES, (H, int, int))
static SYSV FRES sound_release(H s) { return keep_released(&g_sound_born, &g_sound_dead, s) ? FMOD_OK : p_FMOD_Sound_Release()(s); }
static SYSV FRES ch_set_position(H c, unsigned pos, unsigned unit) { return p_FMOD_Channel_SetPosition()(c, pos, unit); }
static SYSV FRES ch_set_loop(H c, int n) { return p_FMOD_Channel_SetLoopCount()(c, n); }
static SYSV FRES cc_get_dsp(H c, int i, H *d) { return p_FMOD_Channel_GetDSP()(c, i, d); }
static SYSV FRES cc_set_paused(H c, bool p) { return p_FMOD_Channel_SetPaused()(c, p); }
static SYSV FRES cc_set_callback(H c, void *cb) {
    return p_FMOD_Channel_SetCallback()(c, tramp_for((void **)g_cc_cb, k_cc_tramp, cb));
}
static SYSV FRES cc_stop(H c) { return p_FMOD_Channel_Stop()(c); }
static SYSV FRES cc_set_volume(H c, float v) { return p_FMOD_Channel_SetVolume()(c, v); }
static SYSV FRES cc_set_ud(H c, void *u) { return p_FMOD_Channel_SetUserData()(c, u); }
static SYSV FRES cc_get_ud(H c, void **u) { return p_FMOD_Channel_GetUserData()(c, u); }
static SYSV FRES cc_set_mode(H c, unsigned m) { return p_FMOD_Channel_SetMode()(c, m); }
static SYSV FRES cc_set_3d(H c, const void *p, const void *v, const void *a) { return p_FMOD_Channel_Set3DAttributes()(c, p, v, a); }
static SYSV FRES cc_set_pan(H c, float p) { return p_FMOD_Channel_SetPan()(c, p); }
static SYSV FRES dsp_get_metering(H d, void *in, void *out) { return p_FMOD_DSP_GetMeteringInfo()(d, in, out); }
static SYSV FRES dsp_set_metering(H d, bool in, bool out) { return p_FMOD_DSP_SetMeteringEnabled()(d, in, out); }

static const shim_entry k_fmod[] = {
    SHIM(FMOD_Memory_Initialize),
    SHIM(FMOD_Debug_Initialize),
    /* Studio::System */
    SHIM_AS("_ZN4FMOD6Studio6System6createEPPS1_j", studio_create),
    SHIM_AS("_ZN4FMOD6Studio6System10initializeEijjPv", studio_initialize),
    SHIM_AS("_ZN4FMOD6Studio6System7releaseEv", studio_release),
    SHIM_AS("_ZN4FMOD6Studio6System6updateEv", studio_update),
    SHIM_AS("_ZN4FMOD6Studio6System13flushCommandsEv", studio_flush),
    SHIM_AS("_ZNK4FMOD6Studio6System17getLowLevelSystemEPPNS_6SystemE", studio_lowlevel),
    SHIM_AS("_ZN4FMOD6Studio6System12loadBankFileEPKcjPPNS0_4BankE", studio_load_bank),
    SHIM_AS("_ZNK4FMOD6Studio6System6getBusEPKcPPNS0_3BusE", studio_get_bus),
    SHIM_AS("_ZNK4FMOD6Studio6System8getEventEPKcPPNS0_16EventDescriptionE", studio_get_event),
    SHIM_AS("_ZN4FMOD6Studio6System21setListenerAttributesEiPK18FMOD_3D_ATTRIBUTES", studio_set_listener),
    /* Studio::Bank, Bus */
    SHIM_AS("_ZN4FMOD6Studio4Bank6unloadEv", bank_unload),
    SHIM_AS("_ZN4FMOD6Studio4Bank14loadSampleDataEv", bank_load_samples),
    SHIM_AS("_ZNK4FMOD6Studio3Bus15getChannelGroupEPPNS_12ChannelGroupE", bus_get_group),
    SHIM_AS("_ZN4FMOD6Studio3Bus13stopAllEventsE21FMOD_STUDIO_STOP_MODE", bus_stop_all),
    SHIM_AS("_ZN4FMOD6Studio3Bus7setMuteEb", bus_set_mute),
    SHIM_AS("_ZN4FMOD6Studio3Bus9setVolumeEf", bus_set_volume),
    /* Studio::EventDescription */
    SHIM_AS("_ZNK4FMOD6Studio16EventDescription7getPathEPciPi", desc_get_path),
    SHIM_AS("_ZNK4FMOD6Studio16EventDescription15getInstanceListEPPNS0_13EventInstanceEiPi", desc_get_instances),
    SHIM_AS("_ZNK4FMOD6Studio16EventDescription16getInstanceCountEPi", desc_get_count),
    SHIM_AS("_ZNK4FMOD6Studio16EventDescription18getMaximumDistanceEPf", desc_get_max),
    SHIM_AS("_ZNK4FMOD6Studio16EventDescription18getMinimumDistanceEPf", desc_get_min),
    SHIM_AS("_ZNK4FMOD6Studio16EventDescription14createInstanceEPPNS0_13EventInstanceE", desc_create),
    /* Studio::EventInstance */
    SHIM_AS("_ZNK4FMOD6Studio13EventInstance11getUserDataEPPv", inst_get_ud),
    SHIM_AS("_ZN4FMOD6Studio13EventInstance11setUserDataEPv", inst_set_ud),
    SHIM_AS("_ZN4FMOD6Studio13EventInstance15set3DAttributesEPK18FMOD_3D_ATTRIBUTES", inst_set_3d),
    SHIM_AS("_ZNK4FMOD6Studio13EventInstance15get3DAttributesEP18FMOD_3D_ATTRIBUTES", inst_get_3d),
    SHIM_AS("_ZN4FMOD6Studio13EventInstance7releaseEv", inst_release),
    SHIM_AS("_ZNK4FMOD6Studio13EventInstance14getDescriptionEPPNS0_16EventDescriptionE", inst_get_desc),
    SHIM_AS("_ZN4FMOD6Studio13EventInstance11setCallbackEPF11FMOD_RESULTjP25FMOD_STUDIO_EVENTINSTANCEPvEj", inst_set_callback),
    SHIM_AS("_ZN4FMOD6Studio13EventInstance4stopE21FMOD_STUDIO_STOP_MODE", inst_stop),
    SHIM_AS("_ZN4FMOD6Studio13EventInstance17setParameterValueEPKcf", inst_set_param),
    SHIM_AS("_ZN4FMOD6Studio13EventInstance9setVolumeEf", inst_set_volume),
    SHIM_AS("_ZN4FMOD6Studio13EventInstance5startEv", inst_start),
    SHIM_AS("_ZNK4FMOD6Studio13EventInstance7isValidEv", inst_is_valid),
    /* core System */
    SHIM_AS("_ZN4FMOD6System11createSoundEPKcjP22FMOD_CREATESOUNDEXINFOPPNS_5SoundE", sys_create_sound),
    SHIM_AS("_ZN4FMOD6System13getNumDriversEPi", sys_num_drivers),
    SHIM_AS("_ZN4FMOD6System17setSoftwareFormatEi16FMOD_SPEAKERMODEi", sys_set_format),
    SHIM_AS("_ZN4FMOD6System13set3DSettingsEfff", sys_set_3d),
    SHIM_AS("_ZN4FMOD6System13get3DSettingsEPfS1_S1_", sys_get_3d),
    SHIM_AS("_ZN4FMOD6System9playSoundEPNS_5SoundEPNS_12ChannelGroupEbPPNS_7ChannelE", sys_play),
    SHIM_AS("_ZN4FMOD6System13getDriverInfoEiPciP9FMOD_GUIDPiP16FMOD_SPEAKERMODES4_", sys_driver_info),
    SHIM_AS("_ZN4FMOD6System9setDriverEi", sys_set_driver),
    SHIM_AS("_ZN4FMOD6System9getDriverEPi", sys_get_driver),
    /* Sound, Channel, ChannelControl, DSP */
    SHIM_AS("_ZN4FMOD5Sound7releaseEv", sound_release),
    SHIM_AS("_ZN4FMOD7Channel11setPositionEjj", ch_set_position),
    SHIM_AS("_ZN4FMOD7Channel12setLoopCountEi", ch_set_loop),
    SHIM_AS("_ZN4FMOD14ChannelControl6getDSPEiPPNS_3DSPE", cc_get_dsp),
    SHIM_AS("_ZN4FMOD14ChannelControl9setPausedEb", cc_set_paused),
    SHIM_AS("_ZN4FMOD14ChannelControl11setCallbackEPF11FMOD_RESULTP19FMOD_CHANNELCONTROL24FMOD_CHANNELCONTROL_TYPE33FMOD_CHANNELCONTROL_CALLBACK_TYPEPvS6_E", cc_set_callback),
    SHIM_AS("_ZN4FMOD14ChannelControl4stopEv", cc_stop),
    SHIM_AS("_ZN4FMOD14ChannelControl9setVolumeEf", cc_set_volume),
    SHIM_AS("_ZN4FMOD14ChannelControl11setUserDataEPv", cc_set_ud),
    SHIM_AS("_ZN4FMOD14ChannelControl11getUserDataEPPv", cc_get_ud),
    SHIM_AS("_ZN4FMOD14ChannelControl7setModeEj", cc_set_mode),
    SHIM_AS("_ZN4FMOD14ChannelControl15set3DAttributesEPK11FMOD_VECTORS3_S3_", cc_set_3d),
    SHIM_AS("_ZN4FMOD14ChannelControl6setPanEf", cc_set_pan),
    SHIM_AS("_ZN4FMOD3DSP15getMeteringInfoEP22FMOD_DSP_METERING_INFOS2_", dsp_get_metering),
    SHIM_AS("_ZN4FMOD3DSP18setMeteringEnabledEbb", dsp_set_metering),
};

SHIM_TABLE(fmod) { REGISTER_TABLE(k_fmod); }

/* ---- checkpoints (snapshot.c), on the game thread ---- */
static size_t release_all(h_list *l, FRES (*fn)(H)) {
    AcquireSRWLockExclusive(&g_track_lock);
    size_t n = l->n;
    H *v = l->v;
    l->v = NULL;
    l->n = l->cap = 0;
    ReleaseSRWLockExclusive(&g_track_lock);
    if (fn) for (size_t i = 0; i < n; i++) fn(v[i]);  /* NULL: just forget them */
    free(v);
    return n;
}
static FRES inst_stop_release(H i) {
    p_FMOD_Studio_EventInstance_Stop()(i, 1 /* FMOD_STUDIO_STOP_IMMEDIATE */);
    return p_FMOD_Studio_EventInstance_Release()(i);
}
void fmod_snapshot_saved(void) {
    if (!g_core) return;
    size_t a = release_all(&g_inst_dead, p_FMOD_Studio_EventInstance_Release());
    size_t b = release_all(&g_sound_dead, p_FMOD_Sound_Release());
    release_all(&g_bank_dead, p_FMOD_Studio_Bank_Unload());
    release_all(&g_bank_born, NULL);
    release_all(&g_inst_born, NULL);  /* made before this save: the game knows them */
    release_all(&g_sound_born, NULL);
    release_all(&g_chan_born, NULL);
    LOGD("checkpoint: released %zu event instances and %zu sounds the game had let go of", a, b);
}
void fmod_snapshot_loaded(void) {
    if (!g_core) return;
    size_t c = release_all(&g_chan_born, p_FMOD_Channel_Stop());
    size_t a = release_all(&g_inst_born, inst_stop_release);
    size_t b = release_all(&g_sound_born, p_FMOD_Sound_Release());
    size_t d = release_all(&g_bank_born, p_FMOD_Studio_Bank_Unload());
    AcquireSRWLockExclusive(&g_track_lock);
    g_inst_dead.n = g_sound_dead.n = g_bank_dead.n = 0;
    ReleaseSRWLockExclusive(&g_track_lock);
    LOGI("checkpoint: stopped %zu channels and %zu event instances, released %zu sounds and %zu banks made after the save", c, a, b, d);
}
