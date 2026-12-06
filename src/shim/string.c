/* libc: memory/string functions, ctype tables, conversions, UTF-32 wide strings. */
#include "lx.h"
#include "registry.h"
#include <errno.h>

/* ---- straight pass-throughs (identical semantics, only the ABI differs) ---- */
#define PASS(ret, name, params, args) static SYSV ret sh_##name params { return name args; }
PASS(void *, memcpy, (void *d, const void *s, size_t n), (d, s, n))
PASS(void *, memmove, (void *d, const void *s, size_t n), (d, s, n))
PASS(void *, memset, (void *d, int c, size_t n), (d, c, n))
PASS(int, memcmp, (const void *a, const void *b, size_t n), (a, b, n))
PASS(void *, memchr, (const void *s, int c, size_t n), ((void *)s, c, n))
PASS(size_t, strlen, (const char *s), (s))
PASS(size_t, strnlen, (const char *s, size_t n), (s, n))
PASS(char *, strcpy, (char *d, const char *s), (d, s))
PASS(char *, strncpy, (char *d, const char *s, size_t n), (d, s, n))
PASS(char *, strcat, (char *d, const char *s), (d, s))
PASS(char *, strncat, (char *d, const char *s, size_t n), (d, s, n))
PASS(int, strcmp, (const char *a, const char *b), (a, b))
PASS(int, strncmp, (const char *a, const char *b, size_t n), (a, b, n))
PASS(char *, strchr, (const char *s, int c), ((char *)s, c))
PASS(char *, strrchr, (const char *s, int c), ((char *)s, c))
PASS(char *, strstr, (const char *a, const char *b), ((char *)a, b))
PASS(char *, strpbrk, (const char *a, const char *b), ((char *)a, b))
PASS(int, tolower, (int c), (c))
PASS(int, toupper, (int c), (c))
#undef PASS

static SYSV int sh_strcasecmp(const char *a, const char *b) { return _stricmp(a, b); }
static SYSV int sh_strncasecmp(const char *a, const char *b, size_t n) { return _strnicmp(a, b, n); }
static SYSV char *sh_strdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *d = gh_malloc(n);
    memcpy(d, s, n);
    return d;
}
static SYSV char *sh_stpcpy(char *d, const char *s) {
    size_t n = strlen(s);
    memcpy(d, s, n + 1);
    return d + n;
}
static SYSV char *sh_strcasestr(const char *h, const char *n) {
    size_t nl = strlen(n);
    for (; *h; h++) if (!_strnicmp(h, n, nl)) return (char *)h;
    return nl ? NULL : (char *)h;
}
static SYSV char *sh_strtok_r(char *s, const char *delim, char **save) { return strtok_s(s, delim, save); }
static SYSV char *sh_strtok(char *s, const char *delim) {
    static __declspec(thread) char *save;
    return strtok_s(s, delim, &save);
}

/* _FORTIFY_SOURCE variants: the destination-size check is dropped. */
static SYSV void *sh___memcpy_chk(void *d, const void *s, size_t n, size_t dl) { return memcpy(d, s, n); }
static SYSV void *sh___memmove_chk(void *d, const void *s, size_t n, size_t dl) { return memmove(d, s, n); }
static SYSV void *sh___memset_chk(void *d, int c, size_t n, size_t dl) { return memset(d, c, n); }
static SYSV char *sh___strcpy_chk(char *d, const char *s, size_t dl) { return strcpy(d, s); }
static SYSV char *sh___strcat_chk(char *d, const char *s, size_t dl) { return strcat(d, s); }
static SYSV char *sh___strncpy_chk(char *d, const char *s, size_t n, size_t dl) { return strncpy(d, s, n); }
static SYSV char *sh___strncat_chk(char *d, const char *s, size_t n, size_t dl) { return strncat(d, s, n); }
static SYSV char *sh___stpcpy_chk(char *d, const char *s, size_t dl) { return sh_stpcpy(d, s); }
static SYSV lx_long sh___fdelt_chk(lx_long d) { return d / 64; }

/* ---- number conversions (Linux long is 64-bit) ---- */
static int crt_errno_out(void) { int e = errno; return e ? lx_errno_from_crt(e) : 0; }
#define CONV(ret, name, crt, ...)                                         \
    static SYSV ret sh_##name(const char *s, char **end, int base) {      \
        errno = 0;                                                        \
        ret r = (ret)crt(s, end, base);                                   \
        if (errno) lx_errno = crt_errno_out();                            \
        return r;                                                         \
    }
CONV(int64_t, strtol, _strtoi64)
CONV(int64_t, strtoll, _strtoi64)
CONV(uint64_t, strtoul, _strtoui64)
CONV(uint64_t, strtoull, _strtoui64)
#undef CONV
static SYSV double sh_strtod(const char *s, char **end) {
    errno = 0;
    double r = strtod(s, end);
    if (errno) lx_errno = crt_errno_out();
    return r;
}
static SYSV int64_t sh_atol(const char *s) { return _atoi64(s); }
static SYSV int sh_atoi(const char *s) { return atoi(s); }
static SYSV double sh_atof(const char *s) { return atof(s); }

/* ---- qsort with a System V comparator ---- */
typedef SYSV int (*sysv_cmp)(const void *, const void *);
static int __cdecl qsort_bridge(void *ctx, const void *a, const void *b) { return ((sysv_cmp)ctx)(a, b); }
static SYSV void sh_qsort(void *base, size_t n, size_t sz, sysv_cmp cmp) { qsort_s(base, n, sz, qsort_bridge, (void *)cmp); }

/* ---- ctype tables in glibc's format ---- */
static uint16_t g_ctype_b[384];
static int32_t g_ctype_lower[384], g_ctype_upper[384];
static const uint16_t *g_ctype_b_ptr = g_ctype_b + 128;
static const int32_t *g_ctype_lower_ptr = g_ctype_lower + 128;
static const int32_t *g_ctype_upper_ptr = g_ctype_upper + 128;

static void ctype_init(void) {
    for (int i = -128; i < 256; i++) {
        int c = i & 0xFF;
        uint16_t f = 0;
        if (i >= 0 && i < 128) {
            if (isupper(c)) f |= 0x0100;
            if (islower(c)) f |= 0x0200;
            if (isalpha(c)) f |= 0x0400;
            if (isdigit(c)) f |= 0x0800;
            if (isxdigit(c)) f |= 0x1000;
            if (isspace(c)) f |= 0x2000;
            if (isprint(c)) f |= 0x4000;
            if (isgraph(c)) f |= 0x8000;
            if (c == ' ' || c == '\t') f |= 0x0001;
            if (iscntrl(c)) f |= 0x0002;
            if (ispunct(c)) f |= 0x0004;
            if (isalnum(c)) f |= 0x0008;
        }
        g_ctype_b[i + 128] = f;
        g_ctype_lower[i + 128] = (i >= 0 && i < 128) ? tolower(c) : i;
        g_ctype_upper[i + 128] = (i >= 0 && i < 128) ? toupper(c) : i;
    }
}
static SYSV const uint16_t **sh___ctype_b_loc(void) { return &g_ctype_b_ptr; }
static SYSV const int32_t **sh___ctype_tolower_loc(void) { return &g_ctype_lower_ptr; }
static SYSV const int32_t **sh___ctype_toupper_loc(void) { return &g_ctype_upper_ptr; }

/* ---- UTF-32 wide strings ---- */
static SYSV size_t sh_wcslen(const lx_wchar *s) { return lxw_len(s); }
static SYSV lx_wchar *sh_wcscpy(lx_wchar *d, const lx_wchar *s) {
    lx_wchar *r = d;
    while ((*d++ = *s++)) {}
    return r;
}
static SYSV lx_wchar *sh_wcsncpy(lx_wchar *d, const lx_wchar *s, size_t n) {
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}
static SYSV lx_wchar *sh_wcscat(lx_wchar *d, const lx_wchar *s) { sh_wcscpy(d + lxw_len(d), s); return d; }
static SYSV lx_wchar *sh_wcsncat(lx_wchar *d, const lx_wchar *s, size_t n) {
    lx_wchar *e = d + lxw_len(d);
    size_t i = 0;
    for (; i < n && s[i]; i++) e[i] = s[i];
    e[i] = 0;
    return d;
}
static SYSV int sh_wcscmp(const lx_wchar *a, const lx_wchar *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a < *b ? -1 : *a > *b;
}
static SYSV int sh_wcsncmp(const lx_wchar *a, const lx_wchar *b, size_t n) {
    for (; n; n--, a++, b++) {
        if (*a != *b) return *a < *b ? -1 : 1;
        if (!*a) return 0;
    }
    return 0;
}
static uint32_t lxw_lower(uint32_t c) { return c < 0x10000 ? (uint32_t)towlower((wchar_t)c) : c; }
static uint32_t lxw_upper(uint32_t c) { return c < 0x10000 ? (uint32_t)towupper((wchar_t)c) : c; }
static SYSV int sh_wcscasecmp(const lx_wchar *a, const lx_wchar *b) {
    while (*a && lxw_lower(*a) == lxw_lower(*b)) { a++; b++; }
    uint32_t x = lxw_lower(*a), y = lxw_lower(*b);
    return x < y ? -1 : x > y;
}
static SYSV lx_wchar *sh_wcschr(const lx_wchar *s, lx_wchar c) {
    for (;; s++) { if (*s == c) return (lx_wchar *)s; if (!*s) return NULL; }
}
static SYSV lx_wchar *sh_wcsstr(const lx_wchar *h, const lx_wchar *n) {
    size_t nl = lxw_len(n);
    if (!nl) return (lx_wchar *)h;
    for (; *h; h++) if (!memcmp(h, n, nl * sizeof *n)) return (lx_wchar *)h;
    return NULL;
}
static SYSV lx_wchar *sh_wcstok(lx_wchar *s, const lx_wchar *delim, lx_wchar **save) {
    if (!s) s = *save;
    while (*s && sh_wcschr(delim, *s)) s++;
    if (!*s) { *save = s; return NULL; }
    lx_wchar *tok = s;
    while (*s && !sh_wcschr(delim, *s)) s++;
    if (*s) *s++ = 0;
    *save = s;
    return tok;
}
static SYSV uint32_t sh_towlower(uint32_t c) { return lxw_lower(c); }
static SYSV uint32_t sh_towupper(uint32_t c) { return lxw_upper(c); }
static SYSV int sh_iswalpha(uint32_t c) { return c < 0x10000 ? iswalpha((wchar_t)c) : 1; }
static SYSV int sh_iswdigit(uint32_t c) { return c >= '0' && c <= '9'; }

/* Numeric parsing of UTF-32: narrow the leading ASCII run, parse, map end. */
static char *narrow_prefix(const lx_wchar *s, size_t *n) {
    size_t k = 0;
    while (s[k] && s[k] < 128) k++;
    char *b = malloc(k + 1);
    for (size_t i = 0; i < k; i++) b[i] = (char)s[i];
    b[k] = 0;
    *n = k;
    return b;
}
#define WCONV(ret, name, crt)                                                  \
    static SYSV ret sh_##name(const lx_wchar *s, lx_wchar **end, int base) {   \
        size_t n; char *b = narrow_prefix(s, &n), *e;                          \
        ret r = (ret)crt(b, &e, base);                                         \
        if (end) *end = (lx_wchar *)s + (e - b);                               \
        free(b);                                                               \
        return r;                                                              \
    }
WCONV(int64_t, wcstol, _strtoi64)
WCONV(int64_t, wcstoll, _strtoi64)
WCONV(uint64_t, wcstoul, _strtoui64)
WCONV(uint64_t, wcstoull, _strtoui64)
#undef WCONV
static SYSV double sh_wcstod(const lx_wchar *s, lx_wchar **end) {
    size_t n; char *b = narrow_prefix(s, &n), *e;
    double r = strtod(b, &e);
    if (end) *end = (lx_wchar *)s + (e - b);
    free(b);
    return r;
}

/* Multibyte conversions assume UTF-8 locale data. */
static SYSV size_t sh_mbstowcs(lx_wchar *d, const char *s, size_t n) {
    size_t len;
    lx_wchar *w = utf8_to_lxw(s, &len);
    if (d) {
        size_t k = len < n ? len : n;
        memcpy(d, w, k * sizeof *w);
        if (k < n) d[k] = 0;
        len = k;
    }
    free(w);
    return len;
}
static SYSV size_t sh_wcstombs(char *d, const lx_wchar *s, size_t n) {
    char *u = lxw_to_utf8(s, SIZE_MAX);
    size_t len = strlen(u);
    if (d) {
        size_t k = len < n ? len : n;
        memcpy(d, u, k);
        if (k < n) d[k] = 0;
        len = k;
    }
    free(u);
    return len;
}

static SYSV lx_wchar *sh___wcscpy_chk(lx_wchar *d, const lx_wchar *s, size_t dl) { return sh_wcscpy(d, s); }
static SYSV lx_wchar *sh___wcscat_chk(lx_wchar *d, const lx_wchar *s, size_t dl) { return sh_wcscat(d, s); }
static SYSV lx_wchar *sh___wcsncat_chk(lx_wchar *d, const lx_wchar *s, size_t n, size_t dl) { return sh_wcsncat(d, s, n); }

/* ---- iconv: UTF-8 / Latin-1 / ASCII <-> UTF-32 (WCHAR_T) ---- */
typedef struct { int from, to; } iconv_state;  /* 0 utf8, 1 utf32le, 2 latin1 */
static int enc_id(const char *e) {
    if (!_stricmp(e, "WCHAR_T") || !_strnicmp(e, "UTF-32", 6) || !_strnicmp(e, "UCS-4", 5) || !_stricmp(e, "UTF32")) return 1;
    if (!_strnicmp(e, "ISO-8859-1", 10) || !_stricmp(e, "LATIN1") || !_stricmp(e, "ASCII") || !_stricmp(e, "US-ASCII")) return 2;
    if (!_strnicmp(e, "UTF-8", 5) || !_stricmp(e, "UTF8")) return 0;
    return -1;
}
static SYSV void *sh_iconv_open(const char *to, const char *from) {
    int t = enc_id(to), f = enc_id(from);
    if (t < 0 || f < 0) { LOGW("iconv_open(%s <- %s) unsupported", to, from); lx_errno = LX_EINVAL; return (void *)-1; }
    iconv_state *s = gh_malloc(sizeof *s);  /* game heap: checkpoints restore it */
    s->from = f; s->to = t;
    return s;
}
static SYSV int sh_iconv_close(void *cd) { gh_free(cd); return 0; }
static SYSV size_t sh_iconv(iconv_state *cd, char **in, size_t *inleft, char **out, size_t *outleft) {
    if (!in || !*in) return 0;
    size_t count = 0;
    while (*inleft) {
        uint32_t c;
        size_t used;
        const uint8_t *p = (const uint8_t *)*in;
        if (cd->from == 1) {
            if (*inleft < 4) return lx_fail(LX_EINVAL);
            memcpy(&c, p, 4); used = 4;
        } else if (cd->from == 2) {
            c = p[0]; used = 1;
        } else {
            c = p[0]; used = 1;
            int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
            if (extra) {
                if (*inleft < (size_t)extra + 1) return lx_fail(LX_EINVAL);
                c &= 0x3F >> extra;
                for (int i = 1; i <= extra; i++) c = c << 6 | (p[i] & 0x3F);
                used += extra;
            }
        }
        char tmp[4];
        size_t olen;
        if (cd->to == 1) { memcpy(tmp, &c, 4); olen = 4; }
        else if (cd->to == 2) { if (c > 0xFF) { lx_errno = LX_EILSEQ; return (size_t)-1; } tmp[0] = (char)c; olen = 1; }
        else olen = utf8_put_ext(tmp, c);
        if (*outleft < olen) { lx_errno = 7; /* E2BIG */ return (size_t)-1; }
        memcpy(*out, tmp, olen);
        *out += olen; *outleft -= olen;
        *in += used; *inleft -= used;
        count++;
    }
    return 0;
}

static const shim_entry k_string[] = {
    SHIM(memcpy), SHIM(memmove), SHIM(memset), SHIM(memcmp), SHIM(memchr),
    SHIM(strlen), SHIM(strnlen), SHIM(strcpy), SHIM(strncpy), SHIM(strcat), SHIM(strncat),
    SHIM(strcmp), SHIM(strncmp), SHIM(strchr), SHIM(strrchr), SHIM(strstr), SHIM(strpbrk),
    SHIM(strcasecmp), SHIM(strncasecmp), SHIM(strdup), SHIM(stpcpy), SHIM(strcasestr),
    SHIM(strtok_r), SHIM_AS("__strtok_r", sh_strtok_r), SHIM(strtok),
    SHIM(tolower), SHIM(toupper),
    SHIM(__memcpy_chk), SHIM(__memmove_chk), SHIM(__memset_chk), SHIM(__strcpy_chk), SHIM(__strcat_chk),
    SHIM(__strncpy_chk), SHIM(__strncat_chk), SHIM(__stpcpy_chk), SHIM(__fdelt_chk),
    SHIM(strtol), SHIM(strtoll), SHIM(strtoul), SHIM(strtoull), SHIM(strtod), SHIM(atol), SHIM(atoi), SHIM(atof),
    SHIM_AS("__isoc23_strtol", sh_strtol), SHIM_AS("__isoc23_strtoul", sh_strtoul),
    SHIM(qsort),
    SHIM(__ctype_b_loc), SHIM(__ctype_tolower_loc), SHIM(__ctype_toupper_loc),
    SHIM(wcslen), SHIM(wcscpy), SHIM(wcsncpy), SHIM(wcscat), SHIM(wcsncat), SHIM(wcscmp), SHIM(wcsncmp),
    SHIM(wcscasecmp), SHIM(wcschr), SHIM(wcsstr), SHIM(wcstok), SHIM(towlower), SHIM(towupper),
    SHIM(iswalpha), SHIM(iswdigit), SHIM(wcstol), SHIM(wcstoll), SHIM(wcstoul), SHIM(wcstoull), SHIM(wcstod),
    SHIM(mbstowcs), SHIM(wcstombs), SHIM(__wcscpy_chk), SHIM(__wcscat_chk), SHIM(__wcsncat_chk),
    SHIM(iconv_open), SHIM(iconv_close), SHIM(iconv),
};

SHIM_TABLE(string) {
    ctype_init();
    REGISTER_TABLE(k_string);
}
