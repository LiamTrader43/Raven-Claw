/* System V variadic arguments on a Windows host.
 *
 * Clang refuses va_start() inside a sysv_abi function when targeting Windows,
 * so variadic entry points are written as a tiny naked stub instead. The stub
 * spills all six integer argument registers and the eight vector registers
 * into a System V register save area, builds a System V va_list that points at
 * them with gp_offset = 0 (so *every* argument, fixed ones included, is read
 * through the va_list), and calls `impl(&va_list)`.
 *
 * The same va_list structure is what Linux code passes to vprintf-style
 * functions, so one implementation serves both printf() and vprintf().
 */
#pragma once
#include "common.h"

typedef struct sysv_va {
    uint32_t gp_offset;        /* bytes consumed from the 48-byte GP save area */
    uint32_t fp_offset;        /* 48 + bytes consumed from the 128-byte XMM save area */
    uint8_t *overflow_arg_area;
    uint8_t *reg_save_area;
} sysv_va;

static inline uint64_t va_gp(sysv_va *ap) {
    uint64_t v;
    if (ap->gp_offset < 48) {
        v = *(uint64_t *)(ap->reg_save_area + ap->gp_offset);
        ap->gp_offset += 8;
    } else {
        v = *(uint64_t *)ap->overflow_arg_area;
        ap->overflow_arg_area += 8;
    }
    return v;
}

static inline double va_fp(sysv_va *ap) {
    double v;
    if (ap->fp_offset < 176) {
        v = *(double *)(ap->reg_save_area + ap->fp_offset);
        ap->fp_offset += 16;
    } else {
        v = *(double *)ap->overflow_arg_area;
        ap->overflow_arg_area += 8;
    }
    return v;
}

/* x87 80-bit long double: always passed in memory, 16-byte aligned. */
double x87_to_double(const uint8_t *p);
static inline double va_ld(sysv_va *ap) {
    uintptr_t a = ((uintptr_t)ap->overflow_arg_area + 15) & ~(uintptr_t)15;
    double v = x87_to_double((const uint8_t *)a);
    ap->overflow_arg_area = (uint8_t *)a + 16;
    return v;
}

#define va_ptr(ap) ((void *)(uintptr_t)va_gp(ap))
#define va_int(ap) ((int)va_gp(ap))

/* Define a System V variadic entry point `name` that forwards to
 * `SYSV <ret> impl(sysv_va *ap)`. Integer and pointer results come back in
 * rax and floating-point results in xmm0, both untouched by the stub. */
#define SYSV_VARIADIC(name, impl)                                              \
    NAKED SYSV void name(void) {                                               \
        __asm__ volatile(                                                      \
            "subq   $0xd8, %%rsp\n\t"           /* 0xb0 save area + va_list */ \
            "movq   %%rdi, 0x00(%%rsp)\n\t"                                    \
            "movq   %%rsi, 0x08(%%rsp)\n\t"                                    \
            "movq   %%rdx, 0x10(%%rsp)\n\t"                                    \
            "movq   %%rcx, 0x18(%%rsp)\n\t"                                    \
            "movq   %%r8,  0x20(%%rsp)\n\t"                                    \
            "movq   %%r9,  0x28(%%rsp)\n\t"                                    \
            "movaps %%xmm0, 0x30(%%rsp)\n\t"                                   \
            "movaps %%xmm1, 0x40(%%rsp)\n\t"                                   \
            "movaps %%xmm2, 0x50(%%rsp)\n\t"                                   \
            "movaps %%xmm3, 0x60(%%rsp)\n\t"                                   \
            "movaps %%xmm4, 0x70(%%rsp)\n\t"                                   \
            "movaps %%xmm5, 0x80(%%rsp)\n\t"                                   \
            "movaps %%xmm6, 0x90(%%rsp)\n\t"                                   \
            "movaps %%xmm7, 0xa0(%%rsp)\n\t"                                   \
            "movl   $0,  0xb0(%%rsp)\n\t"       /* gp_offset */                \
            "movl   $48, 0xb4(%%rsp)\n\t"       /* fp_offset */                \
            "leaq   0xe0(%%rsp), %%rax\n\t"     /* caller's stack args */      \
            "movq   %%rax, 0xb8(%%rsp)\n\t"                                    \
            "movq   %%rsp, 0xc0(%%rsp)\n\t"     /* reg_save_area */            \
            "leaq   0xb0(%%rsp), %%rdi\n\t"                                    \
            "call   " #impl "\n\t"                                             \
            "addq   $0xd8, %%rsp\n\t"                                          \
            "ret" ::: "memory");                                               \
    }
