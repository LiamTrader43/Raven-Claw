/* printf/scanf engines that consume a System V va_list.
 *
 * Each conversion is parsed here and handed to the Microsoft CRT one at a
 * time, with Linux sizes translated: Linux `long` is 64-bit, wchar_t is
 * UTF-32, and %p/%m follow glibc's output. */
#include "lx.h"

/* ---------------- UTF-32 helpers ---------------- */
size_t lxw_len(const lx_wchar *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

size_t utf8_put_ext(char *o, uint32_t c) {
    if (c < 0x80) { o[0] = (char)c; return 1; }
    if (c < 0x800) { o[0] = (char)(0xC0 | c >> 6); o[1] = (char)(0x80 | (c & 0x3F)); return 2; }
    if (c < 0x10000) { o[0] = (char)(0xE0 | c >> 12); o[1] = (char)(0x80 | (c >> 6 & 0x3F)); o[2] = (char)(0x80 | (c & 0x3F)); return 3; }
    o[0] = (char)(0xF0 | c >> 18); o[1] = (char)(0x80 | (c >> 12 & 0x3F));
    o[2] = (char)(0x80 | (c >> 6 & 0x3F)); o[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

char *lxw_to_utf8(const lx_wchar *s, size_t n) {
    if (n == SIZE_MAX) n = lxw_len(s);
    char *out = malloc(n * 4 + 1), *o = out;
    for (size_t i = 0; i < n && s[i]; i++) o += utf8_put_ext(o, s[i]);
    *o = 0;
    return out;
}

lx_wchar *utf8_to_lxw(const char *s, size_t *outlen) {
    size_t n = strlen(s);
    lx_wchar *out = malloc((n + 1) * sizeof *out);
    size_t k = 0;
    const uint8_t *p = (const uint8_t *)s;
    while (*p) {
        uint32_t c = *p++;
        int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (extra) c &= 0x3F >> extra;
        for (int i = 0; i < extra && (*p & 0xC0) == 0x80; i++) c = c << 6 | (*p++ & 0x3F);
        out[k++] = c;
    }
    out[k] = 0;
    if (outlen) *outlen = k;
    return out;
}

/* ---------------- output sink ---------------- */
static void sink_put(fmt_sink *o, const char *s, size_t n) {
    if (o->fixed) {
        if (o->cap && o->len < o->cap - 1) {
            size_t room = o->cap - 1 - o->len;
            memcpy(o->buf + o->len, s, n < room ? n : room);
        }
        o->len += n;
        return;
    }
    if (o->len + n + 1 > o->cap) {
        size_t c = o->cap ? o->cap : 256;
        while (c < o->len + n + 1) c *= 2;
        o->buf = realloc(o->buf, c);
        o->cap = c;
    }
    memcpy(o->buf + o->len, s, n);
    o->len += n;
}

static void sink_pad(fmt_sink *o, char c, int n) {
    char pad[64];
    memset(pad, c, sizeof pad);
    while (n > 0) { int k = n < 64 ? n : 64; sink_put(o, pad, k); n -= k; }
}

/* Emit a string with printf width/precision/left-justify semantics. */
static void put_padded(fmt_sink *o, const char *s, size_t len, int width, bool left) {
    int pad = width > (int)len ? width - (int)len : 0;
    if (!left) sink_pad(o, ' ', pad);
    sink_put(o, s, len);
    if (left) sink_pad(o, ' ', pad);
}

int fmt_format(fmt_sink *o, const char *f, sysv_va *ap) {
    while (*f) {
        if (*f != '%') {
            const char *s = f;
            while (*f && *f != '%') f++;
            sink_put(o, s, f - s);
            continue;
        }
        const char *spec_start = f++;
        if (*f == '%') { sink_put(o, "%", 1); f++; continue; }

        char flags[8]; int nflags = 0;
        bool left = false;
        while (strchr("-+ #0'", *f) && *f) {
            if (*f == '-') left = true;
            if (*f != '\'' && nflags < 7) flags[nflags++] = *f;
            f++;
        }
        flags[nflags] = 0;
        int width = -1, prec = -1;
        if (*f == '*') { width = va_int(ap); f++; if (width < 0) { left = true; width = -width; } }
        else if (*f >= '0' && *f <= '9') { width = 0; while (*f >= '0' && *f <= '9') width = width * 10 + (*f++ - '0'); }
        if (*f == '.') {
            f++;
            prec = 0;
            if (*f == '*') { prec = va_int(ap); f++; }
            else while (*f >= '0' && *f <= '9') prec = prec * 10 + (*f++ - '0');
        }
        /* length modifier */
        int len = 0; /* 0 none, 1 hh, 2 h, 3 l, 4 ll/q/j/z/t, 5 L */
        if (*f == 'h') { f++; len = 2; if (*f == 'h') { f++; len = 1; } }
        else if (*f == 'l') { f++; len = 3; if (*f == 'l') { f++; len = 4; } }
        else if (*f == 'q' || *f == 'j' || *f == 'z' || *f == 't') { f++; len = 4; }
        else if (*f == 'L') { f++; len = 5; }
        char conv = *f ? *f++ : 0;

        /* Rebuild a CRT-safe spec: flags, width, precision (already fetched). */
        char ms[64];
        int msn = snprintf(ms, sizeof ms, "%%%s", flags);
        if (width >= 0) msn += snprintf(ms + msn, sizeof ms - msn, "%d", left && !strchr(flags, '-') ? -width : width);
        if (prec >= 0) msn += snprintf(ms + msn, sizeof ms - msn, ".%d", prec);

        char tmp[512];
        int n = 0;
        switch (conv) {
        case 'd': case 'i': {
            int64_t v = (int64_t)va_gp(ap);
            if (len == 0) v = (int32_t)v; else if (len == 1) v = (int8_t)v; else if (len == 2) v = (int16_t)v;
            snprintf(ms + msn, sizeof ms - msn, "lld");
            n = snprintf(tmp, sizeof tmp, ms, (long long)v);
            break;
        }
        case 'u': case 'o': case 'x': case 'X': {
            uint64_t v = va_gp(ap);
            if (len == 0) v = (uint32_t)v; else if (len == 1) v = (uint8_t)v; else if (len == 2) v = (uint16_t)v;
            snprintf(ms + msn, sizeof ms - msn, "ll%c", conv);
            n = snprintf(tmp, sizeof tmp, ms, (unsigned long long)v);
            break;
        }
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
            double v = len == 5 ? va_ld(ap) : va_fp(ap);
            snprintf(ms + msn, sizeof ms - msn, "%c", conv);
            n = snprintf(tmp, sizeof tmp, ms, v);
            break;
        }
        case 'c': {
            uint32_t c = (uint32_t)va_gp(ap);
            char u[4];
            size_t k = len >= 3 ? utf8_put_ext(u, c) : (u[0] = (char)c, 1);
            put_padded(o, u, k, width, left);
            continue;
        }
        case 's': {
            void *p = va_ptr(ap);
            if (!p) { put_padded(o, "(null)", prec >= 0 && prec < 6 ? 0 : 6, width, left); continue; }
            if (len >= 3) {
                char *u = lxw_to_utf8(p, prec >= 0 ? (size_t)prec : SIZE_MAX);
                put_padded(o, u, strlen(u), width, left);
                free(u);
            } else {
                const char *s = p;
                size_t sl = prec >= 0 ? strnlen(s, prec) : strlen(s);
                put_padded(o, s, sl, width, left);
            }
            continue;
        }
        case 'p': {
            void *p = va_ptr(ap);
            if (!p) { put_padded(o, "(nil)", 5, width, left); continue; }
            n = snprintf(tmp, sizeof tmp, "0x%llx", (unsigned long long)(uintptr_t)p);
            put_padded(o, tmp, n, width, left);
            continue;
        }
        case 'n': {
            void *p = va_ptr(ap);
            if (len == 1) *(int8_t *)p = (int8_t)o->len;
            else if (len == 2) *(int16_t *)p = (int16_t)o->len;
            else if (len >= 3) *(int64_t *)p = (int64_t)o->len;
            else *(int32_t *)p = (int32_t)o->len;
            continue;
        }
        case 'm': {
            const char *s = lx_strerror(lx_errno);
            put_padded(o, s, strlen(s), width, left);
            continue;
        }
        default:
            /* Unknown conversion: print it literally, like glibc does. */
            sink_put(o, spec_start, f - spec_start);
            continue;
        }
        if (n < 0) continue;
        if (n >= (int)sizeof tmp) {
            char *big = malloc(n + 1);
            /* Re-run with the same spec; only numeric conversions reach here. */
            if (conv == 'd' || conv == 'i' || conv == 'u' || conv == 'o' || conv == 'x' || conv == 'X') {
                /* value no longer available; fall back to truncated output */
                free(big);
                sink_put(o, tmp, sizeof tmp - 1);
                continue;
            }
            free(big);
            sink_put(o, tmp, sizeof tmp - 1);
            continue;
        }
        sink_put(o, tmp, n);
    }
    return (int)o->len;
}

int fmt_vsnprintf(char *dst, size_t n, const char *fmt, sysv_va *ap) {
    fmt_sink o = {.buf = dst, .cap = n, .fixed = true};
    int r = fmt_format(&o, fmt, ap);
    if (n) dst[o.len < n ? o.len : n - 1] = 0;
    return r;
}

char *fmt_vasprintf(const char *fmt, sysv_va *ap) {
    fmt_sink o = {0};
    fmt_format(&o, fmt, ap);
    sink_put(&o, "", 0);
    if (!o.buf) o.buf = calloc(1, 1);
    o.buf[o.len] = 0;
    return o.buf;
}

int fmt_vfprintf(FILE *f, const char *fmt, sysv_va *ap) {
    fmt_sink o = {0};
    int r = fmt_format(&o, fmt, ap);
    if (o.len) fwrite(o.buf, 1, o.len, f);
    if (f == g_lx_stderr) fflush(f);
    free(o.buf);
    return r;
}

/* ---------------- scanf ---------------- */
typedef struct {
    const char *str;  /* string source */
    size_t pos;
    FILE *file;       /* or stream source */
} scan_src;

static int src_peek(scan_src *s) {
    if (s->file) { int c = fgetc(s->file); if (c != EOF) ungetc(c, s->file); return c; }
    return s->str[s->pos] ? (uint8_t)s->str[s->pos] : EOF;
}
static void src_skip(scan_src *s) {
    if (s->file) fgetc(s->file); else s->pos++;
}

/* Run one CRT scanf directive; returns CRT result and sets *consumed. */
static int src_scan(scan_src *s, const char *spec, void *ptr, int *consumed) {
    *consumed = -1;
    int r;
    if (s->file) r = ptr ? fscanf(s->file, spec, ptr, consumed) : fscanf(s->file, spec, consumed);
    else r = ptr ? sscanf(s->str + s->pos, spec, ptr, consumed) : sscanf(s->str + s->pos, spec, consumed);
    if (!s->file && *consumed > 0) s->pos += *consumed;
    return r;
}

static int scan_engine(scan_src *src, const char *f, sysv_va *ap) {
    int assigned = 0;
    bool any_input = false;
    while (*f) {
        if (isspace((uint8_t)*f)) {
            while (isspace((uint8_t)*f)) f++;
            while (src_peek(src) != EOF && isspace(src_peek(src))) src_skip(src);
            continue;
        }
        if (*f != '%' || f[1] == '%') {
            char want = *f == '%' ? (f += 2, '%') : *f++;
            int c = src_peek(src);
            if (c == EOF) return assigned || any_input ? assigned : -1;
            if (c != (uint8_t)want) return assigned;
            src_skip(src);
            any_input = true;
            continue;
        }
        f++;
        bool suppress = false;
        if (*f == '*') { suppress = true; f++; }
        int width = 0;
        while (*f >= '0' && *f <= '9') width = width * 10 + (*f++ - '0');
        int len = 0;
        if (*f == 'h') { f++; len = 2; if (*f == 'h') { f++; len = 1; } }
        else if (*f == 'l') { f++; len = 3; if (*f == 'l') { f++; len = 4; } }
        else if (*f == 'q' || *f == 'j' || *f == 'z' || *f == 't') { f++; len = 4; }
        else if (*f == 'L') { f++; len = 5; }
        char conv = *f ? *f++ : 0;
        char set[300] = "";
        if (conv == '[') {
            const char *e = f;
            if (*e == '^') e++;
            if (*e == ']') e++;
            while (*e && *e != ']') e++;
            size_t sl = (size_t)(e - f);
            if (sl > sizeof set - 3) sl = sizeof set - 3;
            set[0] = '[';
            memcpy(set + 1, f, sl);
            set[sl + 1] = ']';
            set[sl + 2] = 0;
            f = *e ? e + 1 : e;
        }
        if (conv == 'n') {
            if (!suppress) {
                int64_t pos = src->file ? 0 : (int64_t)src->pos;
                void *p = va_ptr(ap);
                if (len >= 3) *(int64_t *)p = pos; else *(int32_t *)p = (int32_t)pos;
            }
            continue;
        }
        if (src_peek(src) == EOF) return assigned || any_input ? assigned : -1;

        char spec[340];
        int k = snprintf(spec, sizeof spec, "%%%s", suppress ? "*" : "");
        if (width) k += snprintf(spec + k, sizeof spec - k, "%d", width);
        bool is_int = strchr("diuoxXp", conv) != NULL;
        bool is_flt = strchr("feEgGaA", conv) != NULL;
        bool wide_str = len >= 3 && (conv == 's' || conv == 'c' || conv == '[');
        const char *ml = "";
        if (is_int) ml = conv == 'p' ? "" : len == 1 ? "hh" : len == 2 ? "h" : len >= 3 ? "ll" : "";
        else if (is_flt) ml = len >= 3 ? "l" : "";
        snprintf(spec + k, sizeof spec - k, "%s%s%%n", ml, conv == '[' ? set : (char[]){conv, 0});

        void *dst = suppress ? NULL : va_ptr(ap);
        int consumed, r;
        if (wide_str && dst) {
            char tmp[4096];
            r = src_scan(src, spec, tmp, &consumed);
            if (r == 1) {
                size_t wl;
                lx_wchar *w = utf8_to_lxw(tmp, &wl);
                memcpy(dst, w, (wl + (conv != 'c')) * sizeof *w);
                free(w);
            }
        } else if (len == 5 && is_flt && dst) {
            double d;
            spec[strlen(spec) - 3] = 0;  /* drop "%n" then re-add after 'lf' */
            snprintf(spec, sizeof spec, "%%%dlf%%n", width ? width : 0);
            if (!width) snprintf(spec, sizeof spec, "%%lf%%n");
            r = src_scan(src, spec, &d, &consumed);
            if (r == 1) { /* store as x87 extended: rare; store double in low bytes */
                memset(dst, 0, 16); memcpy(dst, &d, 8);
                LOGW("scanf %%Lf stored as double");
            }
        } else {
            r = src_scan(src, spec, dst, &consumed);
        }
        if (r == EOF) return assigned || any_input ? assigned : -1;
        if (consumed < 0) return assigned;  /* matching failure */
        any_input = true;
        if (!suppress) assigned++;
    }
    return assigned;
}

int fmt_vsscanf(const char *in, const char *fmt, sysv_va *ap) {
    scan_src s = {.str = in};
    return scan_engine(&s, fmt, ap);
}

int fmt_vfscanf(FILE *f, const char *fmt, sysv_va *ap) {
    scan_src s = {.file = f};
    return scan_engine(&s, fmt, ap);
}
