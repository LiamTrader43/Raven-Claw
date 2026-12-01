#include "loader.h"
#include "registry.h"
#include <windows.h>

uint64_t g_canary_addr;
static int g_argc;
static char **g_argv, **g_envp;

void lib_set_args(int argc, char **argv, char **envp) {
    g_argc = argc;
    g_argv = argv;
    g_envp = envp;
}

bool lib_is_emulated(const char *so) {
    static const char *const k[] = {
        "libc.so", "libm.so", "libpthread.so", "libdl.so", "librt.so", "ld-linux-x86-64.so",
        "libGL.so", "libudev.so", "libfmod.so", "libfmodstudio.so", "libiw.so",
    };
    for (size_t i = 0; i < ARRAY_LEN(k); i++)
        if (!strncmp(so, k[i], strlen(k[i]))) return true;
    return false;
}

/* Find <dir>\<soname> or <dir>\<soname>.* */
static bool find_in(const wchar_t *dir, const char *soname, wchar_t *out, size_t n) {
    wchar_t *ws = utf8_to_wide(soname);
    swprintf(out, n, L"%ls\\%ls", dir, ws);
    bool ok = GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES;
    if (!ok) {
        wchar_t pat[1024];
        swprintf(pat, ARRAY_LEN(pat), L"%ls\\%ls.*", dir, ws);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(pat, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            swprintf(out, n, L"%ls\\%ls", dir, fd.cFileName);
            FindClose(h);
            ok = true;
        }
    }
    free(ws);
    return ok;
}

elf_module *lib_load(const char *soname) {
    elf_module *m = elf_find_module(soname);
    if (m) return m;
    wchar_t path[1024];
    if (!find_in(g_cfg.halo, soname, path, ARRAY_LEN(path)) &&
        !(g_cfg.tplibs[0] && find_in(g_cfg.tplibs, soname, path, ARRAY_LEN(path)))) {
        LOGW("library %s not found (looked in the game folder and %ls)", soname, g_cfg.tplibs);
        return NULL;
    }
    m = elf_load(path, soname);
    if (!m) return NULL;
    for (int i = 0; i < m->nneeded; i++) {
        if (lib_is_emulated(m->needed[i])) continue;
        if (!lib_load(m->needed[i])) LOGW("%s: dependency %s missing", soname, m->needed[i]);
    }
    elf_relocate(m);
    elf_patch_stack_guard(m, g_canary_addr);
    elf_run_init(m, g_argc, g_argv, g_envp);
    return m;
}
