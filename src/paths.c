/* Linux path -> Windows path translation.
 *
 * The cabinet layout is reproduced under the dump folder:
 *   /pm/...      -> <root>\pm\...
 *   /tmp/...     -> <root>\pm\g7\halo\env\tmp\...   (TeknoParrot used the same place)
 *   /home/...    -> <root>\pm\g7\halo\env\home\...
 *   /dev/null    -> NUL
 * Other /dev, /proc and /sys paths have no file equivalent (NULL). */
#include "lx.h"

static wchar_t g_tmp[1024], g_home[1024];

void paths_init(void) {
    swprintf(g_tmp, ARRAY_LEN(g_tmp), L"%ls\\env\\tmp", g_cfg.halo);
    swprintf(g_home, ARRAY_LEN(g_home), L"%ls\\env\\home", g_cfg.halo);
    wchar_t env[1024];
    swprintf(env, ARRAY_LEN(env), L"%ls\\env", g_cfg.halo);
    CreateDirectoryW(env, NULL);
    CreateDirectoryW(g_tmp, NULL);
    CreateDirectoryW(g_home, NULL);
}

bool lx_path_is(const char *p, const char *prefix) {
    size_t n = strlen(prefix);
    return !strncmp(p, prefix, n) && (p[n] == 0 || p[n] == '/');
}

static wchar_t *join(const wchar_t *base, const char *rest) {
    wchar_t *w = utf8_to_wide(rest);
    size_t n = wcslen(base) + wcslen(w) + 2;
    wchar_t *out = malloc(n * sizeof *out);
    swprintf(out, n, L"%ls%ls", base, w);
    free(w);
    for (wchar_t *c = out; *c; c++) if (*c == L'/') *c = L'\\';
    /* Collapse "\\\\" runs (other than a leading UNC prefix) and strip a trailing "\\.". */
    wchar_t *r = out, *wr = out;
    while (*r) {
        if (r != out && *r == L'\\' && wr > out && wr[-1] == L'\\') { r++; continue; }
        *wr++ = *r++;
    }
    *wr = 0;
    size_t len = wcslen(out);
    while (len > 3 && out[len - 1] == L'\\') out[--len] = 0;
    return out;
}

wchar_t *lx_path(const char *p) {
    if (!p) return NULL;
    if (p[0] != '/') return join(L"", p);  /* relative to cwd (the halo folder) */
    if (!strcmp(p, "/dev/null")) return _wcsdup(L"NUL");
    if (lx_path_is(p, "/proc") || lx_path_is(p, "/sys") || lx_path_is(p, "/dev")) return NULL;
    if (lx_path_is(p, "/tmp")) return join(g_tmp, p + 4);
    if (lx_path_is(p, "/home")) return join(g_home, p + 5);
    return join(g_cfg.root, p);
}

char *lx_path_from_win(const wchar_t *w) {
    size_t rl = wcslen(g_cfg.root);
    char *u;
    if (!_wcsnicmp(w, g_cfg.root, rl) && (w[rl] == L'\\' || w[rl] == 0)) {
        u = wide_to_utf8(w + rl);
        if (!*u) { free(u); u = _strdup("/"); }
    } else {
        u = wide_to_utf8(w);
    }
    for (char *c = u; *c; c++) if (*c == '\\') *c = '/';
    return u;
}
