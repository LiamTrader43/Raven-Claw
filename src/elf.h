/* Minimal ELF64 x86-64 loader for running Linux code inside a Windows process. */
#pragma once
#include "common.h"

typedef struct {
    uint32_t p_type, p_flags;
    uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
} Elf64_Phdr;

typedef struct {
    uint32_t st_name;
    uint8_t  st_info, st_other;
    uint16_t st_shndx;
    uint64_t st_value, st_size;
} Elf64_Sym;

typedef struct {
    uint64_t r_offset, r_info;
    int64_t  r_addend;
} Elf64_Rela;

typedef struct elf_symref {
    const char *name;
    uint32_t index;
} elf_symref;

typedef struct elf_module {
    char       name[64];          /* soname used for dlopen/dladdr */
    wchar_t    path[1024];
    bool       is_exec;           /* ET_EXEC: fixed addresses, bias 0 */
    uintptr_t  entry;             /* e_entry (runtime address) */
    uint8_t   *map;               /* start of the reserved mapping */
    size_t     map_size;
    intptr_t   bias;              /* runtime address = vaddr + bias */
    uintptr_t  lo, hi;            /* runtime address range */
    const Elf64_Phdr *phdr;       /* program headers in mapped memory */
    uint16_t   phnum;

    /* dynamic section */
    const Elf64_Sym *symtab;
    const char *strtab;
    uint32_t    nsyms;
    const uint16_t *versym;
    Elf64_Rela *rela;     size_t nrela;
    Elf64_Rela *jmprel;   size_t njmprel;
    uintptr_t   init, fini;
    uintptr_t  *init_array; size_t ninit_array;
    uintptr_t  *fini_array; size_t nfini_array;
    const char *needed[16]; int nneeded;

    /* exported-symbol hash table (defined symbols only) */
    elf_symref *exports; uint32_t export_cap;

    /* thread-local storage */
    size_t     tls_modid;         /* 0 = module has no PT_TLS */
    const uint8_t *tls_image;
    size_t     tls_filesz, tls_memsz, tls_align;
    unsigned long tls_slot;       /* Windows TlsAlloc index */

    bool       relocated, initialized;
} elf_module;

/* Map an ELF file. `fixed_ok` allows ET_EXEC images at their link address. */
elf_module *elf_load(const wchar_t *path, const char *name);

/* Apply relocations using the global symbol scope. */
void elf_relocate(elf_module *m);

/* Rewrite every `op reg, %fs:0x28` (stack-protector canary read) so it reads
 * an absolute address below 2 GiB instead. Windows has no usable %fs base. */
size_t elf_patch_stack_guard(elf_module *m, uint64_t canary_addr);

/* Run DT_INIT and DT_INIT_ARRAY (shared objects only; the executable's
 * constructors run from its own __libc_csu_init). */
void elf_run_init(elf_module *m, int argc, char **argv, char **envp);

/* Look up a symbol defined by `m` (NULL if absent). */
void *elf_sym(const elf_module *m, const char *name);
const Elf64_Sym *elf_sym_info(const elf_module *m, const char *name);

/* Global symbol scope: game executable first, then shims, then the other
 * modules in load order (mirrors ld.so's interposition rules). */
void *elf_resolve_global(const char *name, const elf_module *requester, bool for_copy);

/* Module list access. */
int         elf_module_count(void);
elf_module *elf_module_at(int i);
elf_module *elf_find_module(const char *name);
elf_module *elf_module_for_addr(uintptr_t addr);

/* Best-effort "module+offset (nearest symbol)" description of an address. */
void elf_describe_addr(uintptr_t addr, char *out, size_t outsz);

/* Fixed-address region just past the game image, below 2 GiB, used for the
 * stack canary and other data that patched code addresses absolutely. */
extern uint8_t *g_low_area;
