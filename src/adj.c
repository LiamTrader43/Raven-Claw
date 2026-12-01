/* Operator adjustments ("adj"): the game's persistent operator settings.
 *
 * Two hash tables keyed by group then name (e.g. "playerCost"/"freeplay",
 * "sound"/"gameVolume"):
 *   0x1cc3cc0  current values: record +0x50 = int value
 *   0x1cc3e00  definitions:    record +0x50 default, +0x54 min, +0x58 max,
 *                              +0x5c step (see adj_get)
 * Both tables are the game's two-level hash (0x925480): table {+8 buckets,
 * +0x10 bucket count}; node {+8 key, +0x18 value (a sub-table at the first
 * level), +0x28 next}. A changed value is persisted by the game's own
 * 0x540770(group, name), which writes pmuser/adj/save/<group>/<name>.N.txt.
 * Everything here runs on the game thread (from the swap hook). */
#include "adj.h"
#include <windows.h>

#define ADJ_VALUES 0x1cc3cc0ull
#define ADJ_DEFS   0x1cc3e00ull
#define ADJ_SAVE   0x540770ull
#define HASH_FIND  0x925480ull

typedef struct node { uint32_t hash, pad; const char *key; uint32_t keylen, pad2; void *value; uint32_t extra, pad3; struct node *next; } node;
typedef struct { void *unused; node **buckets; uint32_t nbuckets; } table;
typedef SYSV void *(*find_fn)(const void *table, const char *group, const char *name, void *out);
typedef SYSV int (*save_fn)(const char *group, const char *name);

/* The tables exist once the game's Adj_Init has run (early in boot). */
static bool ready(uint64_t t) {
    const table *tb = (const table *)t;
    return tb->buckets && tb->nbuckets;
}

static void *find(uint64_t t, const char *group, const char *name) {
    return ready(t) ? ((find_fn)HASH_FIND)((void *)t, group, name, NULL) : NULL;
}

static int cmp_item(const void *a, const void *b) {
    const adj_item *x = a, *y = b;
    int c = strcmp(x->group, y->group);
    return c ? c : strcmp(x->name, y->name);
}

int adj_list(adj_item *out, int max) {
    const table *t = (const table *)ADJ_VALUES;
    if (!t->buckets || !t->nbuckets) return 0;
    int n = 0;
    for (uint32_t b = 0; b < t->nbuckets; b++)
        for (const node *g = t->buckets[b]; g; g = g->next) {
            const table *sub = g->value;
            if (!sub || !sub->buckets) continue;
            for (uint32_t c = 0; c < sub->nbuckets; c++)
                for (const node *e = sub->buckets[c]; e; e = e->next) {
                    if (n >= max) goto done;
                    out[n].group = g->key;
                    out[n].name = e->key;
                    n++;
                }
        }
done:
    qsort(out, n, sizeof *out, cmp_item);
    return n;
}

bool adj_get(const char *group, const char *name, adj_info *info) {
    uint8_t *v = find(ADJ_VALUES, group, name);
    if (!v) return false;
    memset(info, 0, sizeof *info);
    info->value = *(int32_t *)(v + 0x50);
    uint8_t *d = find(ADJ_DEFS, group, name);
    if (d) {
        info->has_def = true;
        info->def = *(int32_t *)(d + 0x50);
        info->min = *(int32_t *)(d + 0x54);
        info->max = *(int32_t *)(d + 0x58);
        info->step = *(int32_t *)(d + 0x5c);
        memcpy(info->raw, d + 0x48, sizeof info->raw);
    }
    return true;
}

bool adj_set(const char *group, const char *name, int value) {
    uint8_t *v = find(ADJ_VALUES, group, name);
    if (!v) return false;
    *(int32_t *)(v + 0x50) = value;
    int rc = ((save_fn)ADJ_SAVE)(group, name);
    LOGI("adj: %s/%s = %d (save %d)", group, name, value, rc);
    return rc >= 0;
}

void adj_debug_dump(void) {
    static adj_item items[1024];
    int n = adj_list(items, 1024);
    LOGI("adj: %d adjustments", n);
    for (int i = 0; i < n; i++) {
        adj_info in;
        if (!adj_get(items[i].group, items[i].name, &in)) continue;
        LOGI("adj: %s/%s = %d  def %d min %d max %d step %d  raw %08x %08x %08x %08x %08x %08x %08x %08x", items[i].group,
             items[i].name, in.value, in.def, in.min, in.max, in.step, in.raw[0], in.raw[1], in.raw[2], in.raw[3],
             in.raw[4], in.raw[5], in.raw[6], in.raw[7]);
    }
}
