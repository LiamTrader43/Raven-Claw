#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The game's heap (gameheap.c): all memory the game allocates, in one range
 * a checkpoint can copy. Memory handed to the game that it may free() must
 * come from here. */
void *gh_malloc(size_t n);
void gh_free(void *p);
void *gh_calloc(size_t a, size_t b);
void *gh_realloc(void *p, size_t n);
void *gh_memalign(size_t align, size_t n);
size_t gh_usable_size(const void *p);
char *gh_strdup(const char *s);
bool gh_owns(const void *p);
void gh_range(uint8_t **base, uint8_t **brk);

#ifdef __cplusplus
}
#endif
