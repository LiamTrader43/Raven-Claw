/* libm. Pure pass-throughs: the wrappers exist only to translate the calling
 * convention (floating-point arguments travel in different registers). */
#include "lx.h"
#include "registry.h"
#include <math.h>
#include <float.h>

#define F1(name) static SYSV double sh_##name(double x) { return name(x); }
#define F1F(name) static SYSV float sh_##name(float x) { return name(x); }
#define F2(name) static SYSV double sh_##name(double x, double y) { return name(x, y); }
#define F2F(name) static SYSV float sh_##name(float x, float y) { return name(x, y); }

F1(sin) F1(cos) F1(tan) F1(asin) F1(acos) F1(atan) F1(exp) F1(log) F1(log10) F1(sqrt)
F1(ceil) F1(floor) F1(trunc) F1(rint)
F1F(sinf) F1F(cosf) F1F(tanf) F1F(asinf) F1F(acosf) F1F(atanf) F1F(expf) F1F(logf) F1F(sqrtf)
F1F(ceilf) F1F(floorf) F1F(roundf)
F2(atan2) F2(pow) F2(fmod)
F2F(atan2f) F2F(powf) F2F(fmodf)

static SYSV double sh_modf(double x, double *ip) { return modf(x, ip); }
static SYSV float sh_modff(float x, float *ip) { return modff(x, ip); }
static SYSV double sh_scalbn(double x, int n) { return scalbn(x, n); }
static SYSV void sh_sincos(double x, double *s, double *c) { *s = sin(x); *c = cos(x); }
static SYSV void sh_sincosf(float x, float *s, float *c) { *s = sinf(x); *c = cosf(x); }

/* glibc classification: FP_NAN 0, FP_INFINITE 1, FP_ZERO 2, FP_SUBNORMAL 3, FP_NORMAL 4 */
static SYSV int sh___fpclassify(double x) {
    switch (fpclassify(x)) {
    case FP_NAN: return 0;
    case FP_INFINITE: return 1;
    case FP_ZERO: return 2;
    case FP_SUBNORMAL: return 3;
    default: return 4;
    }
}
static SYSV int sh___isinf(double x) { return isinf(x) ? (x > 0 ? 1 : -1) : 0; }
static SYSV int sh___isnan(double x) { return isnan(x) != 0; }

/* libgcc helper: x raised to an integer power. */
static SYSV double sh___powidf2(double x, int n) {
    unsigned u = n < 0 ? 0u - (unsigned)n : (unsigned)n;
    double r = (u & 1) ? x : 1.0;
    while (u >>= 1) { x *= x; if (u & 1) r *= x; }
    return n < 0 ? 1.0 / r : r;
}

static const shim_entry k_math[] = {
    SHIM(sin), SHIM(cos), SHIM(tan), SHIM(asin), SHIM(acos), SHIM(atan), SHIM(exp), SHIM(log), SHIM(log10),
    SHIM(sqrt), SHIM(ceil), SHIM(floor), SHIM(trunc), SHIM(rint),
    SHIM(sinf), SHIM(cosf), SHIM(tanf), SHIM(asinf), SHIM(acosf), SHIM(atanf), SHIM(expf), SHIM(logf), SHIM(sqrtf),
    SHIM(ceilf), SHIM(floorf), SHIM(roundf),
    SHIM(atan2), SHIM(pow), SHIM(fmod), SHIM(atan2f), SHIM(powf), SHIM(fmodf),
    SHIM(modf), SHIM(modff), SHIM(scalbn), SHIM(sincos), SHIM(sincosf),
    SHIM(__fpclassify), SHIM(__isinf), SHIM(__isnan), SHIM(__powidf2),
};

SHIM_TABLE(math) { REGISTER_TABLE(k_math); }
