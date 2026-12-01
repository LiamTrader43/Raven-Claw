/* glibc locale API (used by libstdc++'s "gnu" locale model), multibyte and
 * wide-character conversions, wide stdio and gettext.
 *
 * Only the "C" locale with UTF-8 multibyte conversions is provided.
 * libstdc++ reads the ctype tables straight out of the locale object, so it
 * must have glibc's layout:
 *   struct __locale_struct {
 *     struct __locale_data *__locales[13];     +0
 *     const unsigned short *__ctype_b;         +104
 *     const int *__ctype_tolower;              +112
 *     const int *__ctype_toupper;              +120
 *     const char *__names[13];                 +128
 *   };
 */
#include "lx.h"
#include "registry.h"
#include <math.h>

typedef struct {
    void *locales[13];
    const uint16_t *ctype_b;
    const int32_t *ctype_tolower;
    const int32_t *ctype_toupper;
    const char *names[13];
} lx_locale;
_Static_assert(sizeof(lx_locale) == 232, "lx_locale layout");

static lx_locale g_c_locale;
static __declspec(thread) lx_locale *t_uselocale = (lx_locale *)-1;  /* LC_GLOBAL_LOCALE */

/* ctype tables live in string.c; fetch them through its exported getters. */
typedef SYSV const void **(*loc_fn)(void);

static void c_locale_init(void) {
    g_c_locale.ctype_b = *((loc_fn)registry_find("__ctype_b_loc"))();
    g_c_locale.ctype_tolower = *((loc_fn)registry_find("__ctype_tolower_loc"))();
    g_c_locale.ctype_toupper = *((loc_fn)registry_find("__ctype_toupper_loc"))();
    for (int i = 0; i < 13; i++) g_c_locale.names[i] = "C";
}

static SYSV lx_locale *sh___newlocale(int mask, const char *name, lx_locale *base) {
    if (name && *name && strcmp(name, "C") && strcmp(name, "POSIX"))
        LOGD("newlocale(%s): using the C locale", name);
    return &g_c_locale;
}
static SYSV void sh___freelocale(lx_locale *l) {}
static SYSV lx_locale *sh___duplocale(lx_locale *l) { return &g_c_locale; }
static SYSV lx_locale *sh___uselocale(lx_locale *l) {
    lx_locale *old = t_uselocale;
    if (l) t_uselocale = l;
    return old;
}

static const char *const k_abday[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
static const char *const k_day[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
static const char *const k_abmon[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
static const char *const k_mon[] = {"January", "February", "March", "April", "May", "June", "July",
                                    "August", "September", "October", "November", "December"};

static SYSV const char *sh___nl_langinfo_l(int item, lx_locale *l) {
    if (item >= 0x20000 && item < 0x20007) return k_abday[item - 0x20000];
    if (item >= 0x20007 && item < 0x2000E) return k_day[item - 0x20007];
    if (item >= 0x2000E && item < 0x2001A) return k_abmon[item - 0x2000E];
    if (item >= 0x2001A && item < 0x20026) return k_mon[item - 0x2001A];
    switch (item) {
    case 14: return "UTF-8";                  /* CODESET */
    case 0x10000: return ".";                 /* RADIXCHAR / DECIMAL_POINT */
    case 0x10001: return "";                  /* THOUSEP */
    case 0x10002: return "";                  /* GROUPING */
    case 0x20026: return "AM";
    case 0x20027: return "PM";
    case 0x20028: return "%a %b %e %H:%M:%S %Y";  /* D_T_FMT */
    case 0x20029: return "%m/%d/%y";              /* D_FMT */
    case 0x2002A: return "%H:%M:%S";              /* T_FMT */
    case 0x2002B: return "%I:%M:%S %p";           /* T_FMT_AMPM */
    case 0x2002C: return "";                      /* ERA */
    default: return "";
    }
}
static SYSV const char *sh_nl_langinfo(int item) { return sh___nl_langinfo_l(item, NULL); }

static SYSV int sh___strcoll_l(const char *a, const char *b, lx_locale *l) { return strcmp(a, b); }
static SYSV size_t sh___strxfrm_l(char *d, const char *s, size_t n, lx_locale *l) {
    size_t len = strlen(s);
    if (n) { size_t k = len < n ? len + 1 : n; memcpy(d, s, k); if (k == n) d[n - 1] = 0; }
    return len;
}
static SYSV int sh___wcscoll_l(const lx_wchar *a, const lx_wchar *b, lx_locale *l) {
    while (*a && *a == *b) { a++; b++; }
    return *a < *b ? -1 : *a > *b;
}
static SYSV size_t sh___wcsxfrm_l(lx_wchar *d, const lx_wchar *s, size_t n, lx_locale *l) {
    size_t len = lxw_len(s);
    if (n) { size_t k = len < n ? len + 1 : n; memcpy(d, s, k * sizeof *s); if (k == n) d[n - 1] = 0; }
    return len;
}

typedef SYSV size_t (*strftime_fn)(char *, size_t, const char *, const void *);
static SYSV size_t sh___strftime_l(char *s, size_t max, const char *fmt, const void *tm, lx_locale *l) {
    return ((strftime_fn)registry_find("strftime"))(s, max, fmt, tm);
}
static SYSV size_t sh___wcsftime_l(lx_wchar *s, size_t max, const lx_wchar *fmt, const void *tm, lx_locale *l) {
    char *f8 = lxw_to_utf8(fmt, SIZE_MAX);
    char buf[1024];
    size_t n = ((strftime_fn)registry_find("strftime"))(buf, sizeof buf, f8, tm);
    free(f8);
    if (!n) return 0;
    size_t wl;
    lx_wchar *w = utf8_to_lxw(buf, &wl);
    if (wl + 1 > max) { free(w); return 0; }
    memcpy(s, w, (wl + 1) * sizeof *w);
    free(w);
    return wl;
}

static SYSV double sh___strtod_l(const char *s, char **end, lx_locale *l) { return strtod(s, end); }
static SYSV float sh___strtof_l(const char *s, char **end, lx_locale *l) { return strtof(s, end); }

/* long double is the x87 80-bit type on Linux and comes back in st(0).
 * Parse as double, then return it through the x87 stack. */
__attribute__((used)) static SYSV double strtold_helper(const char *s, char **end) { return strtod(s, end); }
NAKED static SYSV void sh_strtold_l(void) {
    __asm__ volatile(
        "subq $24, %%rsp\n\t"
        "call strtold_helper\n\t"
        "movsd %%xmm0, (%%rsp)\n\t"
        "fldl (%%rsp)\n\t"
        "addq $24, %%rsp\n\t"
        "ret" ::: "memory");
}
/* frexpl(long double x, int *e): x is passed in memory at 8(%rsp). */
__attribute__((used)) static SYSV double frexp_helper(double x, int *e) { return frexp(x, e); }
NAKED static SYSV void sh_frexpl(void) {
    __asm__ volatile(
        "subq $24, %%rsp\n\t"
        "fldt 32(%%rsp)\n\t"
        "fstpl (%%rsp)\n\t"
        "movsd (%%rsp), %%xmm0\n\t"
        "call frexp_helper\n\t"
        "movsd %%xmm0, (%%rsp)\n\t"
        "fldl (%%rsp)\n\t"
        "addq $24, %%rsp\n\t"
        "ret" ::: "memory");
}

/* ---- wide character classification ---- */
static SYSV uint32_t sh___towupper_l(uint32_t c, lx_locale *l) { return c < 0x10000 ? (uint32_t)towupper((wchar_t)c) : c; }
static SYSV uint32_t sh___towlower_l(uint32_t c, lx_locale *l) { return c < 0x10000 ? (uint32_t)towlower((wchar_t)c) : c; }

static const char *const k_wctype[] = {"", "alnum", "alpha", "blank", "cntrl", "digit", "graph",
                                       "lower", "print", "punct", "space", "upper", "xdigit"};
static SYSV uint64_t sh___wctype_l(const char *name, lx_locale *l) {
    for (int i = 1; i < (int)ARRAY_LEN(k_wctype); i++) if (!strcmp(name, k_wctype[i])) return i;
    return 0;
}
static SYSV int sh___iswctype_l(uint32_t c, uint64_t t, lx_locale *l) {
    if (c >= 0x10000) return t == 2 || t == 1 || t == 6 || t == 8;  /* treat astral chars as letters */
    wchar_t w = (wchar_t)c;
    switch (t) {
    case 1: return iswalnum(w); case 2: return iswalpha(w); case 3: return w == L' ' || w == L'\t';
    case 4: return iswcntrl(w); case 5: return iswdigit(w); case 6: return iswgraph(w);
    case 7: return iswlower(w); case 8: return iswprint(w); case 9: return iswpunct(w);
    case 10: return iswspace(w); case 11: return iswupper(w); case 12: return iswxdigit(w);
    default: return 0;
    }
}

/* ---- multibyte <-> wide (UTF-8 <-> UTF-32) ---- */
#define LX_WEOF 0xFFFFFFFFu
static SYSV uint32_t sh_btowc(int c) { return (c >= 0 && c < 0x80) ? (uint32_t)c : LX_WEOF; }
static SYSV int sh_wctob(uint32_t c) { return c < 0x80 ? (int)c : -1; }
static SYSV size_t sh___ctype_get_mb_cur_max(void) { return 6; }

/* Decode one UTF-8 sequence; returns bytes used, 0 for NUL, -1 invalid, -2 incomplete. */
static intptr_t utf8_decode(const uint8_t *s, size_t n, uint32_t *out) {
    if (!n) return -2;
    uint32_t c = s[0];
    if (c < 0x80) { *out = c; return c ? 1 : 0; }
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : -1;
    if (extra < 0) return -1;
    if (n < (size_t)extra + 1) return -2;
    c &= 0x3F >> extra;
    for (int i = 1; i <= extra; i++) {
        if ((s[i] & 0xC0) != 0x80) return -1;
        c = c << 6 | (s[i] & 0x3F);
    }
    *out = c;
    return extra + 1;
}

static SYSV size_t sh_mbrtowc(lx_wchar *pwc, const char *s, size_t n, void *ps) {
    if (!s) return 0;
    uint32_t c;
    intptr_t r = utf8_decode((const uint8_t *)s, n, &c);
    if (r == -1) { lx_errno = LX_EILSEQ; return (size_t)-1; }
    if (r == -2) return (size_t)-2;
    if (pwc) *pwc = c;
    return (size_t)r;
}
static SYSV size_t sh_wcrtomb(char *s, lx_wchar wc, void *ps) {
    if (!s) return 1;
    return utf8_put_ext(s, wc);
}
static SYSV size_t sh_mbsnrtowcs(lx_wchar *dst, const char **src, size_t nms, size_t len, void *ps) {
    const uint8_t *s = (const uint8_t *)*src;
    size_t count = 0, used = 0;
    while (used < nms && (!dst || count < len)) {
        uint32_t c;
        intptr_t r = utf8_decode(s + used, nms - used, &c);
        if (r == -1) { lx_errno = LX_EILSEQ; if (dst) *src = (const char *)(s + used); return (size_t)-1; }
        if (r == -2) break;
        if (dst) dst[count] = c;
        if (r == 0) { if (dst) *src = NULL; return count; }
        used += r;
        count++;
    }
    if (dst) *src = (const char *)(s + used);
    return count;
}
static SYSV size_t sh_mbsrtowcs(lx_wchar *dst, const char **src, size_t len, void *ps) {
    return sh_mbsnrtowcs(dst, src, SIZE_MAX / 2, len, ps);
}
static SYSV size_t sh_wcsnrtombs(char *dst, const lx_wchar **src, size_t nwc, size_t len, void *ps) {
    const lx_wchar *s = *src;
    size_t out = 0;
    for (size_t i = 0; i < nwc; i++) {
        char tmp[4];
        size_t k = utf8_put_ext(tmp, s[i]);
        if (!s[i]) { if (dst) { if (out < len) dst[out] = 0; *src = NULL; } return out; }
        if (dst) {
            if (out + k > len) { *src = s + i; return out; }
            memcpy(dst + out, tmp, k);
        }
        out += k;
    }
    if (dst) *src = s + nwc;
    return out;
}

/* ---- wide memory functions (UTF-32) ---- */
static SYSV lx_wchar *sh_wmemcpy(lx_wchar *d, const lx_wchar *s, size_t n) { return memcpy(d, s, n * 4); }
static SYSV lx_wchar *sh_wmemmove(lx_wchar *d, const lx_wchar *s, size_t n) { return memmove(d, s, n * 4); }
static SYSV lx_wchar *sh_wmemset(lx_wchar *d, lx_wchar c, size_t n) { for (size_t i = 0; i < n; i++) d[i] = c; return d; }
static SYSV int sh_wmemcmp(const lx_wchar *a, const lx_wchar *b, size_t n) {
    for (size_t i = 0; i < n; i++) if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}
static SYSV lx_wchar *sh_wmemchr(const lx_wchar *s, lx_wchar c, size_t n) {
    for (size_t i = 0; i < n; i++) if (s[i] == c) return (lx_wchar *)s + i;
    return NULL;
}

/* ---- wide stdio: UTF-8 on the byte stream ---- */
static SYSV uint32_t sh_getwc(FILE *f) {
    uint8_t b[4];
    int c = fgetc(f);
    if (c == EOF) return LX_WEOF;
    b[0] = (uint8_t)c;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    for (int i = 1; i <= extra; i++) { int d = fgetc(f); if (d == EOF) return LX_WEOF; b[i] = (uint8_t)d; }
    uint32_t w;
    return utf8_decode(b, extra + 1, &w) > 0 ? w : (c == 0 ? 0 : LX_WEOF);
}
static SYSV uint32_t sh_putwc(uint32_t wc, FILE *f) {
    char tmp[4];
    size_t k = utf8_put_ext(tmp, wc);
    return fwrite(tmp, 1, k, f) == k ? wc : LX_WEOF;
}
static SYSV uint32_t sh_ungetwc(uint32_t wc, FILE *f) {
    if (wc >= 0x80) return LX_WEOF;  /* only single-byte pushback is supported */
    return ungetc((int)wc, f) == EOF ? LX_WEOF : wc;
}

/* ---- gettext: untranslated ---- */
static SYSV char *sh_gettext(const char *m) { return (char *)m; }
static SYSV char *sh_dgettext(const char *d, const char *m) { return (char *)m; }
static SYSV char *sh_bindtextdomain(const char *d, const char *dir) { return (char *)dir; }
static SYSV char *sh_bind_textdomain_codeset(const char *d, const char *cs) { return (char *)cs; }

static SYSV int sh_get_nprocs(void) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return (int)si.dwNumberOfProcessors;
}
static SYSV int sh_isspace(int c) { return c >= 0 && c < 256 && isspace(c); }

static const shim_entry k_locale[] = {
    SHIM(__newlocale), SHIM_AS("newlocale", sh___newlocale), SHIM(__freelocale), SHIM_AS("freelocale", sh___freelocale),
    SHIM(__duplocale), SHIM_AS("duplocale", sh___duplocale), SHIM(__uselocale), SHIM_AS("uselocale", sh___uselocale),
    SHIM(__nl_langinfo_l), SHIM(nl_langinfo), SHIM(__strcoll_l), SHIM(__strxfrm_l), SHIM(__wcscoll_l), SHIM(__wcsxfrm_l),
    SHIM(__strftime_l), SHIM(__wcsftime_l), SHIM(__strtod_l), SHIM(__strtof_l), SHIM(strtold_l),
    SHIM_AS("__strtold_l", sh_strtold_l), SHIM(frexpl),
    SHIM(__towupper_l), SHIM(__towlower_l), SHIM(__wctype_l), SHIM(__iswctype_l),
    SHIM(btowc), SHIM(wctob), SHIM(__ctype_get_mb_cur_max), SHIM(mbrtowc), SHIM(wcrtomb),
    SHIM(mbsnrtowcs), SHIM(mbsrtowcs), SHIM(wcsnrtombs),
    SHIM(wmemcpy), SHIM(wmemmove), SHIM(wmemset), SHIM(wmemcmp), SHIM(wmemchr),
    SHIM(getwc), SHIM(putwc), SHIM(ungetwc),
    SHIM(gettext), SHIM(dgettext), SHIM(bindtextdomain), SHIM(bind_textdomain_codeset),
    SHIM(get_nprocs), SHIM(isspace),
};

SHIM_TABLE(locale) {
    REGISTER_TABLE(k_locale);
    c_locale_init();  /* needs string.c's ctype tables registered first */
}
