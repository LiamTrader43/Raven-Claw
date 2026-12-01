/* libdl: dlopen/dlsym over our shims and loaded ELF modules. */
#include "lx.h"
#include "registry.h"
#include "loader.h"

typedef enum { H_GLOBAL, H_SHIMS, H_MODULE } handle_kind;
typedef struct { handle_kind kind; elf_module *mod; char name[64]; } dl_handle;

static dl_handle g_global = {H_GLOBAL};
static __declspec(thread) char t_dlerr[256];
static __declspec(thread) bool t_dlerr_set;

static void set_err(const char *fmt, const char *a) {
    snprintf(t_dlerr, sizeof t_dlerr, fmt, a);
    t_dlerr_set = true;
}

/* Libraries the game probes but that have no Windows meaning: SDL's X11 and
 * audio backends. Failing dlopen makes those backends report "unavailable". */
static bool is_absent(const char *so) {
    static const char *const k[] = {"libX", "libasound", "libpulse", "libxcb", "libwayland", "libdbus", "libEGL"};
    for (size_t i = 0; i < ARRAY_LEN(k); i++)
        if (!strncmp(so, k[i], strlen(k[i]))) return true;
    return false;
}

static SYSV dl_handle *sh_dlopen(const char *file, int flags) {
    if (!file) return &g_global;
    const char *base = strrchr(file, '/');
    base = base ? base + 1 : file;
    if (lib_is_emulated(base)) {
        dl_handle *h = calloc(1, sizeof *h);
        h->kind = H_SHIMS;
        snprintf(h->name, sizeof h->name, "%s", base);
        LOGD("dlopen(%s) -> emulated", file);
        return h;
    }
    if (is_absent(base)) {
        LOGD("dlopen(%s) -> not available on Windows", file);
        set_err("%s: cannot open shared object file: No such file or directory", file);
        return NULL;
    }
    elf_module *m = lib_load(base);
    if (!m) {
        LOGI("dlopen(%s) failed", file);
        set_err("%s: cannot open shared object file: No such file or directory", file);
        return NULL;
    }
    dl_handle *h = calloc(1, sizeof *h);
    h->kind = H_MODULE;
    h->mod = m;
    snprintf(h->name, sizeof h->name, "%s", base);
    LOGI("dlopen(%s) -> ELF module", file);
    return h;
}

static SYSV void *sh_dlsym(dl_handle *h, const char *name) {
    void *p = NULL;
    if (!h || (uintptr_t)h == (uintptr_t)-1 || h->kind == H_GLOBAL) p = elf_resolve_global(name, NULL, false);
    else if (h->kind == H_SHIMS) p = registry_find(name);
    else p = elf_sym(h->mod, name);
    if (!p) {
        LOGD("dlsym(%s, %s) -> not found", h && (uintptr_t)h != (uintptr_t)-1 ? h->name : "default", name);
        set_err("undefined symbol: %s", name);
    }
    return p;
}
static SYSV void *sh_dlvsym(dl_handle *h, const char *name, const char *ver) { return sh_dlsym(h, name); }
static SYSV int sh_dlclose(dl_handle *h) { return 0; }
static SYSV char *sh_dlerror(void) {
    if (!t_dlerr_set) return NULL;
    t_dlerr_set = false;
    return t_dlerr;
}

/* Used only by halo.so's own hooking helpers, which this loader never runs. */
static uint8_t g_r_debug[40];
typedef SYSV int (*dladdr_fn)(const void *, void *);
static SYSV int sh_dladdr1(const void *addr, void *info, void **extra, int flags) {
    if (extra) *extra = NULL;
    return ((dladdr_fn)registry_find("dladdr"))(addr, info);
}
static SYSV int sh_dlinfo(dl_handle *h, int req, void *arg) { set_err("dlinfo: %s", "unsupported"); return -1; }
static SYSV int sh_mincore(void *addr, size_t len, uint8_t *vec) {
    memset(vec, 1, (len + 4095) / 4096);
    return 0;
}

static const shim_entry k_dl[] = {
    SHIM(dlopen), SHIM(dlsym), SHIM(dlvsym), SHIM(dlclose), SHIM(dlerror),
    SHIM(dladdr1), SHIM(dlinfo), SHIM(mincore), SHIM_AS("_r_debug", g_r_debug),
};

SHIM_TABLE(dl) { REGISTER_TABLE(k_dl); }
