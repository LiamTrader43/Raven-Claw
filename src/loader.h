/* Loading Linux shared libraries on demand (startup and dlopen). */
#pragma once
#include "elf.h"

/* Address (below 2 GiB) of the stack-protector canary all modules read. */
extern uint64_t g_canary_addr;

/* Is this soname provided by our own shims rather than a real .so? */
bool lib_is_emulated(const char *soname);

/* Load (or return the already-loaded) Linux library: searches the game
 * folder, then the TeknoParrot libs folder, accepting versioned file names
 * (libstdc++.so.6 -> libstdc++.so.6.0.25). Dependencies are loaded first;
 * the module is relocated, patched and initialised before returning. */
elf_module *lib_load(const char *soname);

/* Hand the main game arguments to library constructors. */
void lib_set_args(int argc, char **argv, char **envp);
