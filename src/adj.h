#pragma once
#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { const char *group, *name; } adj_item;
typedef struct {
    int value;
    bool has_def;
    int def, min, max, step;
    uint32_t raw[8];   /* definition record +0x48.. (debugging) */
} adj_info;

int  adj_list(adj_item *out, int max);   /* sorted by group, name */
bool adj_get(const char *group, const char *name, adj_info *info);
bool adj_set(const char *group, const char *name, int value);  /* and save */
void adj_debug_dump(void);

#ifdef __cplusplus
}
#endif
