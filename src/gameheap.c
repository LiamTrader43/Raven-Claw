/* The game's heap: every malloc() the game (and its Linux libraries) makes.
 *
 * It lives in one address range reserved up front, so a checkpoint
 * (snapshot.c) can copy it whole: the range from its start to the current
 * break holds every block and all of the allocator's bookkeeping. The
 * allocator is Doug Lea's dlmalloc (third_party/dlmalloc, MIT-0), growing the
 * range like sbrk() and never giving memory back.
 *
 * dlmalloc's own globals (its malloc_state, parameters and lock) and the
 * break are placed in the sections .ghd/.ghb, and its code in .ghc, so the
 * snapshot can include them and knows a thread stopped inside the allocator
 * is in a consistent place (all of its state is copied with it). Its lock is
 * a plain spin lock with no owner, so it too is just a word in that state. */
#include "gameheap.h"
#include <windows.h>

#define GH_RESERVE (64ull << 30) /* address space only; committed as the heap grows */
#define GH_COMMIT_STEP (16u << 20)

#pragma clang section bss = ".ghb" data = ".ghd" text = ".ghc"

static uint8_t *g_base, *g_brk, *g_committed;

static void *gh_morecore(intptr_t inc) {
    if (!g_base) {
        /* write watch: a checkpoint saves and restores only the pages written since */
        g_base = VirtualAlloc(NULL, GH_RESERVE, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE);
        if (!g_base) return (void *)-1;
        g_brk = g_committed = g_base;
    }
    uint8_t *old = g_brk;
    if (inc <= 0) return old;  /* never trimmed (MORECORE_CANNOT_TRIM) */
    uint8_t *want = g_brk + inc;
    if (want > g_base + GH_RESERVE) return (void *)-1;
    if (want > g_committed) {
        size_t n = (size_t)(want - g_committed + GH_COMMIT_STEP - 1) / GH_COMMIT_STEP * GH_COMMIT_STEP;
        if (g_committed + n > g_base + GH_RESERVE) n = (size_t)(g_base + GH_RESERVE - g_committed);
        if (!VirtualAlloc(g_committed, n, MEM_COMMIT, PAGE_READWRITE)) return (void *)-1;
        g_committed += n;
    }
    g_brk = want;
    return old;
}

#define USE_DL_PREFIX 1
#define HAVE_MMAP 0
#define HAVE_MREMAP 0
#define HAVE_MORECORE 1
#define MORECORE gh_morecore
#define MORECORE_CONTIGUOUS 1
#define MORECORE_CANNOT_TRIM 1
#define USE_LOCKS 1
#define USE_SPIN_LOCKS 1
#define SLEEP_EX_DURATION 0
#define DEFAULT_GRANULARITY (1u << 20)
#define MALLOC_ALIGNMENT 16
#define NO_MALLINFO 1
#define NO_MALLOC_STATS 1
#define LACKS_TIME_H 1
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#endif
#include "../third_party/dlmalloc/malloc.c"
#ifdef __clang__
#pragma clang diagnostic pop
#endif

void *gh_malloc(size_t n) { return dlmalloc(n ? n : 1); }
void gh_free(void *p) { dlfree(p); }
void *gh_calloc(size_t a, size_t b) { return dlcalloc(a, b); }
void *gh_realloc(void *p, size_t n) { return dlrealloc(p, n); }
void *gh_memalign(size_t align, size_t n) { return dlmemalign(align < 16 ? 16 : align, n ? n : 1); }
size_t gh_usable_size(const void *p) { return dlmalloc_usable_size((void *)p); }

#pragma clang section bss = "" data = "" text = ""

bool gh_owns(const void *p) { return g_base && (const uint8_t *)p >= g_base && (const uint8_t *)p < g_brk; }

void gh_range(uint8_t **base, uint8_t **brk) {
    *base = g_base;
    *brk = g_brk;
}

char *gh_strdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *d = gh_malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}
