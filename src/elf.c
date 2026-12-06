#include "elf.h"
#include "gameheap.h"
#include "registry.h"
#include <windows.h>

#define PT_LOAD 1
#define PT_DYNAMIC 2
#define PT_PHDR 6
#define PT_TLS 7

#define DT_NULL 0
#define DT_NEEDED 1
#define DT_PLTRELSZ 2
#define DT_HASH 4
#define DT_STRTAB 5
#define DT_SYMTAB 6
#define DT_RELA 7
#define DT_RELASZ 8
#define DT_INIT 12
#define DT_FINI 13
#define DT_JMPREL 23
#define DT_INIT_ARRAY 25
#define DT_FINI_ARRAY 26
#define DT_INIT_ARRAYSZ 27
#define DT_FINI_ARRAYSZ 28
#define DT_GNU_HASH 0x6ffffef5
#define DT_VERSYM 0x6ffffff0

#define R_X86_64_NONE 0
#define R_X86_64_64 1
#define R_X86_64_COPY 5
#define R_X86_64_GLOB_DAT 6
#define R_X86_64_JUMP_SLOT 7
#define R_X86_64_RELATIVE 8
#define R_X86_64_DTPMOD64 16
#define R_X86_64_DTPOFF64 17
#define R_X86_64_TPOFF64 18
#define R_X86_64_IRELATIVE 37

#define STB_LOCAL 0
#define STT_TLS 6
#define STT_GNU_IFUNC 10

#define MAX_MODULES 32
static elf_module *g_mods[MAX_MODULES];
static int g_nmods;
static size_t g_next_tls_modid = 1;
uint8_t *g_low_area;

int elf_module_count(void) { return g_nmods; }
elf_module *elf_module_at(int i) { return g_mods[i]; }

elf_module *elf_find_module(const char *name) {
    for (int i = 0; i < g_nmods; i++)
        if (!strcmp(g_mods[i]->name, name)) return g_mods[i];
    return NULL;
}

elf_module *elf_module_for_addr(uintptr_t a) {
    for (int i = 0; i < g_nmods; i++)
        if (a >= g_mods[i]->lo && a < g_mods[i]->hi) return g_mods[i];
    return NULL;
}

static uint8_t *read_file(const wchar_t *path, size_t *size) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    GetFileSizeEx(h, &sz);
    uint8_t *buf = malloc((size_t)sz.QuadPart);
    DWORD got = 0;
    size_t done = 0;
    while (done < (size_t)sz.QuadPart) {
        DWORD chunk = (DWORD)min((size_t)sz.QuadPart - done, (size_t)1 << 30);
        if (!ReadFile(h, buf + done, chunk, &got, NULL) || !got) break;
        done += got;
    }
    CloseHandle(h);
    if (done != (size_t)sz.QuadPart) { free(buf); return NULL; }
    *size = done;
    return buf;
}

/* ---- exported-symbol table ---- */
static uint32_t str_hash(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}

static void build_exports(elf_module *m) {
    m->export_cap = 16;
    while (m->export_cap < m->nsyms * 2) m->export_cap <<= 1;
    m->exports = calloc(m->export_cap, sizeof *m->exports);
    for (uint32_t i = 1; i < m->nsyms; i++) {
        const Elf64_Sym *s = &m->symtab[i];
        if (s->st_shndx == 0 || (s->st_info >> 4) == STB_LOCAL || !s->st_name) continue;
        const char *name = m->strtab + s->st_name;
        bool hidden = m->versym && (m->versym[i] & 0x8000);
        for (uint32_t j = str_hash(name) & (m->export_cap - 1);; j = (j + 1) & (m->export_cap - 1)) {
            elf_symref *e = &m->exports[j];
            if (!e->name) { e->name = name; e->index = i; break; }
            if (!strcmp(e->name, name)) {
                /* Prefer the default (non-hidden) version of a versioned symbol. */
                bool e_hidden = m->versym && (m->versym[e->index] & 0x8000);
                if (e_hidden && !hidden) e->index = i;
                break;
            }
        }
    }
}

const Elf64_Sym *elf_sym_info(const elf_module *m, const char *name) {
    if (!m->exports) return NULL;
    for (uint32_t j = str_hash(name) & (m->export_cap - 1);; j = (j + 1) & (m->export_cap - 1)) {
        const elf_symref *e = &m->exports[j];
        if (!e->name) return NULL;
        if (!strcmp(e->name, name)) return &m->symtab[e->index];
    }
}

static void *sym_addr(const elf_module *m, const Elf64_Sym *s) {
    uintptr_t a = (uintptr_t)(s->st_value + m->bias);
    if ((s->st_info & 0xF) == STT_GNU_IFUNC) {
        typedef SYSV void *(*ifunc_fn)(void);
        a = (uintptr_t)((ifunc_fn)a)();
    }
    return (void *)a;
}

void *elf_sym(const elf_module *m, const char *name) {
    const Elf64_Sym *s = elf_sym_info(m, name);
    return s ? sym_addr(m, s) : NULL;
}

/* Symbol count: DT_HASH gives it directly; DT_GNU_HASH needs a walk. */
static uint32_t count_syms(const uint32_t *hash, const uint32_t *gnu) {
    if (hash) return hash[1];
    if (!gnu) return 0;
    uint32_t nbuckets = gnu[0], symoffset = gnu[1], bloom_size = gnu[2];
    const uint32_t *buckets = (const uint32_t *)((const uint64_t *)(gnu + 4) + bloom_size);
    const uint32_t *chain = buckets + nbuckets;
    uint32_t last = 0;
    for (uint32_t i = 0; i < nbuckets; i++)
        if (buckets[i] > last) last = buckets[i];
    if (last < symoffset) return symoffset;
    while (!(chain[last - symoffset] & 1)) last++;
    return last + 1;
}

elf_module *elf_load(const wchar_t *path, const char *name) {
    size_t size;
    uint8_t *file = read_file(path, &size);
    if (!file) { LOGE("cannot read %ls", path); return NULL; }
    if (size < 64 || memcmp(file, "\x7f" "ELF\x02\x01", 6)) {
        LOGE("%ls: not a 64-bit little-endian ELF", path);
        free(file);
        return NULL;
    }
    uint16_t e_type = *(uint16_t *)(file + 16), e_machine = *(uint16_t *)(file + 18);
    uint64_t e_phoff = *(uint64_t *)(file + 32);
    uint16_t e_phnum = *(uint16_t *)(file + 56);
    if (e_machine != 62) { LOGE("%ls: not x86-64", path); free(file); return NULL; }

    const Elf64_Phdr *ph = (const Elf64_Phdr *)(file + e_phoff);
    uint64_t vlo = UINT64_MAX, vhi = 0;
    for (int i = 0; i < e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD) continue;
        vlo = min(vlo, ph[i].p_vaddr & ~0xFFFull);
        vhi = max(vhi, (ph[i].p_vaddr + ph[i].p_memsz + 0xFFF) & ~0xFFFull);
    }

    elf_module *m = calloc(1, sizeof *m);
    snprintf(m->name, sizeof m->name, "%s", name);
    wcsncpy(m->path, path, ARRAY_LEN(m->path) - 1);
    m->is_exec = (e_type == 2);
    m->map_size = (size_t)(vhi - vlo);
    if (m->is_exec) {
        /* Non-PIE executable: must live at its link address. Reserve a little
         * more past the end for the low area (canary etc.). */
        m->map = VirtualAlloc((void *)vlo, m->map_size + 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        /* The launcher process may have reserved the range for us already
         * (see main.c); then committing inside the reservation is enough. */
        if (!m->map) m->map = VirtualAlloc((void *)vlo, m->map_size + 0x10000, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (!m->map) {
            DWORD err = GetLastError();
            /* Report what is occupying the range to make this diagnosable. */
            uint8_t *a = (uint8_t *)vlo;
            MEMORY_BASIC_INFORMATION mbi;
            while (a < (uint8_t *)vhi + 0x10000 && VirtualQuery(a, &mbi, sizeof mbi)) {
                if (mbi.State != MEM_FREE)
                    LOGE("  in use: %p-%p state=%#lx type=%#lx alloc_base=%p", mbi.BaseAddress,
                         (uint8_t *)mbi.BaseAddress + mbi.RegionSize, mbi.State, mbi.Type, mbi.AllocationBase);
                a = (uint8_t *)mbi.BaseAddress + mbi.RegionSize;
            }
            fatal("cannot map %s at %#llx (error %lu): address range in use", name, vlo, err);
        }
        m->bias = 0;
        g_low_area = m->map + m->map_size;
    } else {
        m->map = VirtualAlloc(NULL, m->map_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (!m->map) fatal("cannot map %s", name);
        m->bias = (intptr_t)m->map - (intptr_t)vlo;
    }
    m->lo = (uintptr_t)(vlo + m->bias);
    m->hi = (uintptr_t)(vhi + m->bias);
    m->entry = (uintptr_t)(*(uint64_t *)(file + 24) + m->bias);

    const Elf64_Phdr *dyn_ph = NULL;
    for (int i = 0; i < e_phnum; i++) {
        const Elf64_Phdr *p = &ph[i];
        if (p->p_type == PT_LOAD) {
            if (p->p_offset + p->p_filesz > size) fatal("%s: segment %d past end of file", name, i);
            memcpy((void *)(p->p_vaddr + m->bias), file + p->p_offset, p->p_filesz);
        } else if (p->p_type == PT_DYNAMIC) {
            dyn_ph = p;
        } else if (p->p_type == PT_TLS) {
            m->tls_modid = g_next_tls_modid++;
            m->tls_image = (const uint8_t *)(p->p_vaddr + m->bias);
            m->tls_filesz = p->p_filesz;
            m->tls_memsz = p->p_memsz;
            m->tls_align = p->p_align ? p->p_align : 1;
            m->tls_slot = TlsAlloc();
        }
    }
    /* Program headers as mapped (needed by dl_iterate_phdr / unwinder). */
    m->phdr = (const Elf64_Phdr *)(vlo + m->bias + e_phoff);
    if ((uintptr_t)m->phdr + e_phnum * sizeof(Elf64_Phdr) > m->hi) {
        Elf64_Phdr *copy = malloc(e_phnum * sizeof *copy);
        memcpy(copy, ph, e_phnum * sizeof *copy);
        m->phdr = copy;
    }
    m->phnum = e_phnum;

    if (dyn_ph) {
        const int64_t *d = (const int64_t *)(dyn_ph->p_vaddr + m->bias);
        const uint32_t *hash = NULL, *gnu = NULL;
        uint64_t relasz = 0, pltrelsz = 0, init_sz = 0, fini_sz = 0;
        uint64_t needed_off[16]; int nneeded = 0;
        for (; d[0] != DT_NULL; d += 2) {
            uint64_t v = (uint64_t)d[1];
            switch (d[0]) {
            case DT_NEEDED: if (nneeded < 16) needed_off[nneeded++] = v; break;
            case DT_HASH: hash = (const uint32_t *)(v + m->bias); break;
            case DT_GNU_HASH: gnu = (const uint32_t *)(v + m->bias); break;
            case DT_STRTAB: m->strtab = (const char *)(v + m->bias); break;
            case DT_SYMTAB: m->symtab = (const Elf64_Sym *)(v + m->bias); break;
            case DT_VERSYM: m->versym = (const uint16_t *)(v + m->bias); break;
            case DT_RELA: m->rela = (Elf64_Rela *)(v + m->bias); break;
            case DT_RELASZ: relasz = v; break;
            case DT_JMPREL: m->jmprel = (Elf64_Rela *)(v + m->bias); break;
            case DT_PLTRELSZ: pltrelsz = v; break;
            case DT_INIT: m->init = (uintptr_t)(v + m->bias); break;
            case DT_FINI: m->fini = (uintptr_t)(v + m->bias); break;
            case DT_INIT_ARRAY: m->init_array = (uintptr_t *)(v + m->bias); break;
            case DT_INIT_ARRAYSZ: init_sz = v; break;
            case DT_FINI_ARRAY: m->fini_array = (uintptr_t *)(v + m->bias); break;
            case DT_FINI_ARRAYSZ: fini_sz = v; break;
            }
        }
        m->nrela = relasz / sizeof(Elf64_Rela);
        m->njmprel = pltrelsz / sizeof(Elf64_Rela);
        m->ninit_array = init_sz / 8;
        m->nfini_array = fini_sz / 8;
        m->nsyms = count_syms(hash, gnu);
        for (int i = 0; i < nneeded; i++) m->needed[i] = m->strtab + needed_off[i];
        m->nneeded = nneeded;
        build_exports(m);
    }
    free(file);

    if (g_nmods >= MAX_MODULES) fatal("too many ELF modules");
    g_mods[g_nmods++] = m;
    LOGI("loaded %-22s at %#llx-%#llx (%u symbols, %zu+%zu relocs%s)", m->name,
         (unsigned long long)m->lo, (unsigned long long)m->hi, m->nsyms, m->nrela, m->njmprel,
         m->tls_modid ? ", TLS" : "");
    return m;
}

/* ---- symbol resolution ---- */
void *elf_resolve_global(const char *name, const elf_module *requester, bool for_copy) {
    /* COPY relocations take the initial value from a *shared* definition. */
    if (!for_copy && g_nmods && g_mods[0]->is_exec) {
        void *p = elf_sym(g_mods[0], name);
        if (p) return p;
    }
    void *p = registry_find(name);
    if (p) return p;
    for (int i = 0; i < g_nmods; i++) {
        if (g_mods[i] == requester && for_copy) continue;
        if (g_mods[i]->is_exec) continue;
        p = elf_sym(g_mods[i], name);
        if (p) return p;
    }
    return NULL;
}

static size_t g_unresolved;

static void apply_rela(elf_module *m, const Elf64_Rela *r) {
    uint32_t type = (uint32_t)r->r_info, symi = (uint32_t)(r->r_info >> 32);
    uint64_t *where = (uint64_t *)(r->r_offset + m->bias);
    const Elf64_Sym *sym = symi ? &m->symtab[symi] : NULL;
    const char *name = sym && sym->st_name ? m->strtab + sym->st_name : "";

    switch (type) {
    case R_X86_64_NONE:
        return;
    case R_X86_64_RELATIVE:
        *where = (uint64_t)(m->bias + r->r_addend);
        return;
    case R_X86_64_IRELATIVE: {
        typedef SYSV void *(*ifunc_fn)(void);
        *where = (uint64_t)((ifunc_fn)(m->bias + r->r_addend))();
        return;
    }
    case R_X86_64_DTPMOD64:
        /* Local-dynamic or self references use this module's TLS id. */
        *where = m->tls_modid;
        return;
    case R_X86_64_DTPOFF64:
        *where = (sym ? sym->st_value : 0) + r->r_addend;
        return;
    case R_X86_64_TPOFF64:
        fatal("%s: initial-exec TLS relocation for '%s' is not supported", m->name, name);
    }

    /* Symbol-based relocations. */
    void *s = NULL;
    if (sym && sym->st_shndx != 0 && (sym->st_info >> 4) == STB_LOCAL)
        s = sym_addr(m, sym);
    else if (type == R_X86_64_COPY)
        s = elf_resolve_global(name, m, true);
    else
        s = elf_resolve_global(name, m, false);

    if (!s) {
        if (sym && (sym->st_info >> 4) == 2 /* WEAK */) {
            s = NULL;  /* unresolved weak reference stays 0 */
        } else if (type == R_X86_64_JUMP_SLOT || type == R_X86_64_GLOB_DAT) {
            s = registry_trap(name);
            g_unresolved++;
            LOGD("%s: unresolved '%s' -> trap", m->name, name);
        } else {
            LOGW("%s: unresolved data symbol '%s' (reloc type %u)", m->name, name, type);
            g_unresolved++;
            return;
        }
    }

    switch (type) {
    case R_X86_64_64:
        *where = (uint64_t)s + r->r_addend;
        break;
    case R_X86_64_GLOB_DAT:
    case R_X86_64_JUMP_SLOT:
        *where = (uint64_t)s;
        break;
    case R_X86_64_COPY:
        if (s) memcpy(where, s, sym->st_size);
        break;
    default:
        fatal("%s: unsupported relocation type %u for '%s'", m->name, type, name);
    }
}

void elf_relocate(elf_module *m) {
    if (m->relocated) return;
    g_unresolved = 0;
    for (size_t i = 0; i < m->nrela; i++) apply_rela(m, &m->rela[i]);
    for (size_t i = 0; i < m->njmprel; i++) apply_rela(m, &m->jmprel[i]);
    m->relocated = true;
    if (g_unresolved) LOGI("%s: %zu imports have no implementation yet (trap on call)", m->name, g_unresolved);
}

/* ---- stack protector ---- */
size_t elf_patch_stack_guard(elf_module *m, uint64_t canary_addr) {
    if (canary_addr >= 0x80000000ull) fatal("canary must live below 2 GiB");
    size_t patched = 0, other_fs = 0;
    for (int i = 0; i < m->phnum; i++) {
        const Elf64_Phdr *p = &m->phdr[i];
        if (p->p_type != PT_LOAD || !(p->p_flags & 1 /* PF_X */)) continue;
        uint8_t *c = (uint8_t *)(p->p_vaddr + m->bias), *end = c + p->p_filesz - 9;
        for (; c < end; c++) {
            if (c[0] != 0x64) continue;
            /* fs: REX.W(48|4C) op(8B mov|33 xor|2B sub|3B cmp) modrm(mod=00,rm=100) sib(25) disp32=0x28 */
            if ((c[1] == 0x48 || c[1] == 0x4C) &&
                (c[2] == 0x8B || c[2] == 0x33 || c[2] == 0x2B || c[2] == 0x3B) &&
                (c[3] & 0xC7) == 0x04 && c[4] == 0x25) {
                uint32_t disp;
                memcpy(&disp, c + 5, 4);
                if (disp == 0x28) {
                    uint32_t abs32 = (uint32_t)canary_addr;
                    c[0] = c[1]; c[1] = c[2]; c[2] = c[3]; c[3] = 0x25;
                    memcpy(c + 4, &abs32, 4);
                    c[8] = 0x90;
                    patched++;
                    c += 8;
                } else {
                    other_fs++;
                }
            }
        }
    }
    LOGI("%s: patched %zu stack-guard reads%s", m->name, patched, other_fs ? " (other %fs uses remain!)" : "");
    if (other_fs) LOGW("%s: %zu other %%fs-relative accesses were not patched", m->name, other_fs);
    return patched;
}

/* ---- constructors ---- */
void elf_run_init(elf_module *m, int argc, char **argv, char **envp) {
    if (m->initialized) return;
    m->initialized = true;
    typedef SYSV void (*init_fn)(int, char **, char **);
    if (m->init) ((init_fn)m->init)(argc, argv, envp);
    for (size_t i = 0; i < m->ninit_array; i++) {
        uintptr_t f = m->init_array[i];
        if (f && f != (uintptr_t)-1) ((init_fn)f)(argc, argv, envp);
    }
}

/* ---- TLS: __tls_get_addr ---- */
typedef struct { uint64_t module, offset; } tls_index;

static SYSV void *sh___tls_get_addr(tls_index *ti) {
    for (int i = 0; i < g_nmods; i++) {
        elf_module *m = g_mods[i];
        if (m->tls_modid != ti->module) continue;
        uint8_t *block = TlsGetValue(m->tls_slot);
        if (!block) {
            block = gh_memalign(m->tls_align < 16 ? 16 : m->tls_align, m->tls_memsz ? m->tls_memsz : 1);
            memcpy(block, m->tls_image, m->tls_filesz);
            memset(block + m->tls_filesz, 0, m->tls_memsz - m->tls_filesz);
            TlsSetValue(m->tls_slot, block);
        }
        return block + ti->offset;
    }
    fatal("__tls_get_addr: unknown TLS module %llu", ti->module);
}

/* ---- dl_iterate_phdr (used by libgcc's unwinder to find .eh_frame_hdr) ---- */
typedef struct {
    uint64_t dlpi_addr;
    const char *dlpi_name;
    const Elf64_Phdr *dlpi_phdr;
    uint16_t dlpi_phnum;
    uint64_t dlpi_adds, dlpi_subs;
    size_t dlpi_tls_modid;
    void *dlpi_tls_data;
} dl_phdr_info;

typedef SYSV int (*phdr_cb)(dl_phdr_info *, size_t, void *);

static SYSV int sh_dl_iterate_phdr(phdr_cb cb, void *data) {
    for (int i = 0; i < g_nmods; i++) {
        elf_module *m = g_mods[i];
        dl_phdr_info info = {
            .dlpi_addr = (uint64_t)m->bias,
            .dlpi_name = m->is_exec ? "" : m->name,
            .dlpi_phdr = m->phdr,
            .dlpi_phnum = m->phnum,
            .dlpi_adds = (uint64_t)g_nmods,
            .dlpi_subs = 0,
            .dlpi_tls_modid = m->tls_modid,
        };
        int r = cb(&info, sizeof info, data);
        if (r) return r;
    }
    return 0;
}

/* ---- address description for crash reports and dladdr ---- */
void elf_describe_addr(uintptr_t a, char *out, size_t outsz) {
    elf_module *m = elf_module_for_addr(a);
    if (!m) { snprintf(out, outsz, "%#llx", (unsigned long long)a); return; }
    const Elf64_Sym *best = NULL;
    uintptr_t best_addr = 0;
    for (uint32_t i = 1; i < m->nsyms; i++) {
        const Elf64_Sym *s = &m->symtab[i];
        if (!s->st_shndx || !s->st_name) continue;
        uintptr_t sa = (uintptr_t)(s->st_value + m->bias);
        if (sa <= a && sa > best_addr) { best = s; best_addr = sa; }
    }
    if (best && (a - best_addr) < 0x10000)
        snprintf(out, outsz, "%s!%s+%#llx (%#llx)", m->name, m->strtab + best->st_name,
                 (unsigned long long)(a - best_addr), (unsigned long long)(a - m->bias));
    else
        snprintf(out, outsz, "%s+%#llx", m->name, (unsigned long long)(a - m->bias));
}

typedef struct {
    const char *dli_fname;
    void *dli_fbase;
    const char *dli_sname;
    void *dli_saddr;
} Dl_info;

static SYSV int sh_dladdr(const void *addr, Dl_info *info) {
    elf_module *m = elf_module_for_addr((uintptr_t)addr);
    if (!m) return 0;
    info->dli_fname = m->name;
    info->dli_fbase = (void *)m->lo;
    info->dli_sname = NULL;
    info->dli_saddr = NULL;
    uintptr_t best = 0;
    for (uint32_t i = 1; i < m->nsyms; i++) {
        const Elf64_Sym *s = &m->symtab[i];
        if (!s->st_shndx || !s->st_name) continue;
        uintptr_t sa = (uintptr_t)(s->st_value + m->bias);
        if (sa <= (uintptr_t)addr && sa > best) {
            best = sa;
            info->dli_sname = m->strtab + s->st_name;
            info->dli_saddr = (void *)sa;
        }
    }
    return 1;
}

static const shim_entry k_elf_shims[] = {
    SHIM(__tls_get_addr),
    SHIM(dl_iterate_phdr),
    SHIM(dladdr),
};

void elf_register_shims(void) { REGISTER_TABLE(k_elf_shims); }
