#pragma once
#include "elf.h"

void game_fix_imports(elf_module *game);
void game_install_hasp_hooks(elf_module *game, elf_module *halo);
void game_install_sdl_hooks(elf_module *game);
/* Redirect the game function at `at` to `target` (5-byte jump via a trampoline). */
void game_hook(uint64_t at, void *target);
void game_find_entry(elf_module *game, uintptr_t *main_fn, uintptr_t *init_fn);
