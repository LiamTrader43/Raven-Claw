/* Halo: Fireteam Raven 3.11 specifics.
 *
 * The cabinet executable was wrapped in a Sentinel HASP envelope. The dump
 * in `game` is the decrypted program with the envelope's loader still
 * attached:
 *  - The program's real imports are not in its dynamic section. They are in
 *    a table of 36-byte records the envelope uses to fill the original GOT:
 *      +0 u32 name offset, +4 u32 version offset (into ENV_STRINGS),
 *      +8 u64 GOT slot address, +32 u32 type (6 = data, 7 = function).
 *    The GOT in the dump still holds addresses from the cabinet it was
 *    dumped on, so every slot must be rewritten.
 *  - HASP API calls inside the game are redirected to halo.so's emulated
 *    hasp_* functions (the dump's own dongle emulation, which reads the key
 *    data in pm/g7/dump), exactly as halo.so's initialize() does on Linux.
 *  - SDL 2.0.3 is linked in statically with X11 as its only real video
 *    backend. The SDL functions the game's own code calls are redirected to
 *    the SDL2.dll bridge (sdl.c). The addresses below were found by listing
 *    every call from outside SDL's code block (0x639ec0-0x6fd220) into it and
 *    matching each target against SDL 2.0.3's source (tools/xref.py).
 */
#include "game.h"
#include "registry.h"
#include "sdl.h"
#include <windows.h>

#define ENV_IMPORTS 0x1f4d938ull
#define ENV_STRINGS 0x1f492ccull

static const struct { uint64_t addr; const char *fn; } k_hasp_hooks[] = {
    {0xb2e1aa, "hasp_encrypt"},
    {0xb2d630, "hasp_login"},
    {0xb2dd48, "hasp_logout"},
    {0xb2fd63, "hasp_read"},
    {0xb2fe60, "hasp_write"},
    {0xb2e391, "hasp_free"},
    {0xb2f5ac, "hasp_get_sessioninfo"},
};

static const struct { uint64_t addr; const char *fn; } k_sdl_hooks[] = {
    {0x639ed0, "SDL_InitSubSystem"},
    {0x63a0a0, "SDL_Init"},
    {0x63a4a0, "SDL_WasInit"},
    {0x63a500, "SDL_Quit"},
    {0x63c480, "SDL_IsGameController"},
    {0x63c500, "SDL_GameControllerOpen"},
    {0x63c7a0, "SDL_GameControllerGetAttached"},
    {0x63c970, "SDL_GameControllerClose"},
    {0x63cd40, "SDL_NumJoysticks"},
    {0x63cd90, "SDL_JoystickOpen"},
    {0x63d310, "SDL_JoystickGetAttached"},
    {0x63d350, "SDL_JoystickInstanceID"},
    {0x63d3d0, "SDL_JoystickClose"},
    {0x642b70, "SDL_GetWindowSize"},
    {0x644850, "SDL_GL_SetAttribute"},
    {0x644e90, "SDL_GL_CreateContext"},
    {0x645e40, "SDL_CreateWindow"},
    {0x6463a0, "SDL_GL_SetSwapInterval"},
    {0x646470, "SDL_GL_SwapWindow"},
    {0x646570, "SDL_GetWindowWMInfo"},
    {0x65b800, "SDL_ShowCursor"},
    {0x65c860, "SDL_PollEvent"},
    {0x65d6a0, "SDL_EventState"},
};

/* Redirect the function at `at` to `target`: a 5-byte `jmp rel32` to a
 * 14-byte absolute jump placed in the low area past the image (which is
 * within 2 GiB of all game code). 5 bytes fits even the smallest functions. */
void game_hook(uint64_t at, void *target) {
    static uint8_t *next;
    if (!next) next = g_low_area + 0x100;  /* the canary lives at offset 0 */
    uint8_t *tramp = next;
    next += 16;
    tramp[0] = 0xFF; tramp[1] = 0x25;      /* jmp qword ptr [rip+0] */
    memset(tramp + 2, 0, 4);
    memcpy(tramp + 6, &target, 8);
    int64_t rel = (int64_t)(tramp - (uint8_t *)(at + 5));
    if (rel != (int32_t)rel) fatal("hook at %#llx: trampoline out of range", (unsigned long long)at);
    uint8_t *p = (uint8_t *)at;
    int32_t rel32 = (int32_t)rel;
    p[0] = 0xE9;
    memcpy(p + 1, &rel32, 4);
}

/* Weak references glibc programs carry that must stay NULL. */
static bool is_weak_null(const char *n) {
    return !strcmp(n, "__gmon_start__") || !strcmp(n, "_ITM_registerTMCloneTable") ||
           !strcmp(n, "_ITM_deregisterTMCloneTable") || !strcmp(n, "_Jv_RegisterClasses");
}

void game_fix_imports(elf_module *game) {
    const uint8_t *p = (const uint8_t *)ENV_IMPORTS;
    const char *strs = (const char *)ENV_STRINGS;
    size_t n = 0, missing = 0;
    for (;; p += 0x24) {
        uint32_t name_off, ver_off, type;
        uint64_t slot;
        memcpy(&name_off, p, 4);
        memcpy(&ver_off, p + 4, 4);
        memcpy(&slot, p + 8, 8);
        memcpy(&type, p + 0x20, 4);
        if (type != 6 && type != 7) break;
        const char *name = strs + name_off;
        if (slot < game->lo || slot + 8 > game->hi) fatal("import table entry %zu (%s) points outside the game image", n, name);
        void *addr = NULL;
        if (!is_weak_null(name)) {
            addr = elf_resolve_global(name, game, false);
            if (!addr) {
                addr = registry_trap(name);
                missing++;
                LOGD("game import %s@%s -> trap", name, strs + ver_off);
            }
        }
        *(uint64_t *)slot = (uint64_t)addr;
        n++;
    }
    if (n < 600) fatal("expected ~654 imports in the envelope table, found %zu: is this game version 3.11?", n);
    LOGI("game: rebuilt %zu imports from the envelope table (%zu not implemented yet, they trap when called)", n, missing);
}

void game_install_hasp_hooks(elf_module *game, elf_module *halo) {
    for (size_t i = 0; i < ARRAY_LEN(k_hasp_hooks); i++) {
        void *target = elf_sym(halo, k_hasp_hooks[i].fn);
        if (!target) fatal("halo.so does not export %s", k_hasp_hooks[i].fn);
        game_hook(k_hasp_hooks[i].addr, target);
    }
    FlushInstructionCache(GetCurrentProcess(), NULL, 0);
    LOGI("game: redirected %zu HASP calls to halo.so", ARRAY_LEN(k_hasp_hooks));
}

void game_install_sdl_hooks(elf_module *game) {
    for (size_t i = 0; i < ARRAY_LEN(k_sdl_hooks); i++) {
        void *target = sdl_bridge_find(k_sdl_hooks[i].fn);
        if (!target) fatal("SDL bridge has no wrapper for %s", k_sdl_hooks[i].fn);
        game_hook(k_sdl_hooks[i].addr, target);
    }
    FlushInstructionCache(GetCurrentProcess(), NULL, 0);
    LOGI("game: redirected %zu SDL functions to SDL2.dll", ARRAY_LEN(k_sdl_hooks));
}

/* _start is glibc's standard sequence:
 *   mov $__libc_csu_fini,%r8 ; mov $__libc_csu_init,%rcx ; mov $main,%rdi ; call __libc_start_main */
void game_find_entry(elf_module *game, uintptr_t *main_fn, uintptr_t *init_fn) {
    const uint8_t *c = (const uint8_t *)game->entry;
    *main_fn = *init_fn = 0;
    for (int i = 0; i < 48; i++) {
        if (c[i] == 0x48 && c[i + 1] == 0xC7 && c[i + 2] == 0xC7) *main_fn = *(const uint32_t *)(c + i + 3);
        if (c[i] == 0x48 && c[i + 1] == 0xC7 && c[i + 2] == 0xC1) *init_fn = *(const uint32_t *)(c + i + 3);
    }
    if (!*main_fn || !*init_fn) fatal("could not decode _start at %#llx", (unsigned long long)game->entry);
    LOGI("game: main at %#llx, __libc_csu_init at %#llx", (unsigned long long)*main_fn, (unsigned long long)*init_fn);
}
