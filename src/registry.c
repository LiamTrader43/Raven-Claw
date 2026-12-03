#include "registry.h"
#include <windows.h>

/* Open-addressing hash table: the shims plus up to ~3000 OpenGL thunks. */
#define REG_CAP 16384
static shim_entry g_reg[REG_CAP];
static size_t g_reg_count;

static uint32_t hash_name(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}

void registry_add(const char *name, void *addr) {
    if (g_reg_count >= REG_CAP / 2) fatal("shim registry full");
    for (uint32_t i = hash_name(name) & (REG_CAP - 1);; i = (i + 1) & (REG_CAP - 1)) {
        if (!g_reg[i].name) {
            g_reg[i].name = name;
            g_reg[i].addr = addr;
            g_reg_count++;
            return;
        }
        if (!strcmp(g_reg[i].name, name)) {
            g_reg[i].addr = addr;  /* later registration wins */
            return;
        }
    }
}

void registry_add_table(const shim_entry *t, size_t n) {
    for (size_t i = 0; i < n; i++) registry_add(t[i].name, t[i].addr);
}

const char *registry_name_of(void *addr) {
    for (size_t i = 0; i < REG_CAP; i++)
        if (g_reg[i].name && g_reg[i].addr == addr) return g_reg[i].name;
    return NULL;
}

void *registry_find(const char *name) {
    for (uint32_t i = hash_name(name) & (REG_CAP - 1);; i = (i + 1) & (REG_CAP - 1)) {
        if (!g_reg[i].name) return NULL;
        if (!strcmp(g_reg[i].name, name)) return g_reg[i].addr;
    }
}

/* ---- executable stub memory ---- */
static uint8_t *g_exec_cur, *g_exec_end;
static SRWLOCK g_exec_lock = SRWLOCK_INIT;

void *exec_alloc(size_t size) {
    size = (size + 15) & ~(size_t)15;
    AcquireSRWLockExclusive(&g_exec_lock);
    if (!g_exec_cur || g_exec_cur + size > g_exec_end) {
        size_t chunk = size > 0x10000 ? size : 0x10000;
        g_exec_cur = VirtualAlloc(NULL, chunk, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (!g_exec_cur) fatal("exec_alloc: VirtualAlloc failed");
        g_exec_end = g_exec_cur + chunk;
    }
    void *p = g_exec_cur;
    g_exec_cur += size;
    ReleaseSRWLockExclusive(&g_exec_lock);
    return p;
}

/* ---- trap stubs for imports nobody implements yet ---- */
static SYSV NORETURN void trap_hit(const char *name, void *ret) {
    fatal("unimplemented import called: %s (from %p)", name, ret);
}

void *registry_trap(const char *name) {
    /* mov rdi, name ; mov rsi, [rsp] ; mov rax, trap_hit ; jmp rax */
    uint8_t *p = exec_alloc(32);
    uint8_t *c = p;
    *c++ = 0x48; *c++ = 0xBF; memcpy(c, &name, 8); c += 8;
    *c++ = 0x48; *c++ = 0x8B; *c++ = 0x34; *c++ = 0x24;
    void *fn = (void *)trap_hit;
    *c++ = 0x48; *c++ = 0xB8; memcpy(c, &fn, 8); c += 8;
    *c++ = 0xFF; *c++ = 0xE0;
    return p;
}
