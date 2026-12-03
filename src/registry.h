/* Name -> address table of everything we provide to the Linux code:
 * libc/libm/libpthread/libdl replacements, OpenGL and FMOD bridges, and
 * data objects such as stdout. Lookups that miss fall through to the
 * loaded ELF modules, then to a trap stub that reports the missing name. */
#pragma once
#include "common.h"

typedef struct {
    const char *name;
    void *addr;
} shim_entry;

void  registry_add(const char *name, void *addr);
void  registry_add_table(const shim_entry *t, size_t n);
void *registry_find(const char *name);
const char *registry_name_of(void *addr);  /* reverse lookup, slow (debugging) */

/* A per-name stub that logs "unimplemented: <name>" and terminates. */
void *registry_trap(const char *name);

/* Allocate executable memory for generated stubs. */
void *exec_alloc(size_t size);

/* Each shim file exposes one of these; main.c calls them all at startup. */
#define SHIM_TABLE(group) void shims_register_##group(void)
#define SHIM(name) { #name, (void *)sh_##name }
#define SHIM_AS(name, fn) { name, (void *)(fn) }
#define REGISTER_TABLE(t) registry_add_table((t), ARRAY_LEN(t))

SHIM_TABLE(string);
SHIM_TABLE(locale);
SHIM_TABLE(stdio);
SHIM_TABLE(fs);
SHIM_TABLE(misc);
SHIM_TABLE(math);
SHIM_TABLE(pthread);
SHIM_TABLE(net);
SHIM_TABLE(dl);
SHIM_TABLE(gl);
SHIM_TABLE(fmod);
SHIM_TABLE(udev);
