/* Frame-local lookup of already held declarations. The catalog owns the
 * names. Only the current pass may refer to the manager and its rows. */
#ifndef SH_MODMATERIAL_H
#define SH_MODMATERIAL_H

#include <stdint.h>
#include <string.h>

static inline char sh_material_fold(char c)
{
    if (c == '-') return '_';
    if (c == '\\') return '/';
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static inline int sh_material_equal(const char *a, const char *b)
{
    if (!a || !b) return 0;
    for (; *a && *b; ++a, ++b)
        if (sh_material_fold(*a) != sh_material_fold(*b)) return 0;
    return !*a && !*b;
}

static inline uint32_t sh_material_hash(const char *name)
{
    uint32_t h = 2166136261u;
    while (*name) h = (h ^ (unsigned char)sh_material_fold(*name++)) * 16777619u;
    return h;
}

typedef struct sh_material_query {
    const char *type, *name;
    uint32_t hash;
    struct sh_material_query *next;
    const void *manager;
    const void *entries;
    int count, row;
    void *object;
} sh_material_query;

/* Scratch buckets belong to the caller. Walk in manager order, retaining
 * the first match even if it is unparsed. Several requests may fold alike. */
static inline int sh_material_index(sh_material_query *queries, int n, const void *manager,
                                    const void *entries, int count, sh_material_query **buckets)
{
    int wanted = 0;
    memset(buckets, 0, sizeof *buckets * (size_t)n);
    for (int i = 0; i < n; ++i) {
        sh_material_query *q = &queries[i];
        if (!q->name || q->manager != manager) continue;
        uint32_t k = q->hash % (uint32_t)n;
        q->entries = entries;
        q->count = count;
        q->row = -1;
        q->object = NULL;
        q->next = buckets[k];
        buckets[k] = q;
        ++wanted;
    }
    return wanted;
}

static inline int sh_material_match(sh_material_query **buckets, int n, int row, void *obj, const char *name)
{
    uint32_t hash = sh_material_hash(name);
    int hits = 0;
    for (sh_material_query *q = buckets[hash % (uint32_t)n]; q; q = q->next) {
        if (q->row < 0 && hash == q->hash && sh_material_equal(q->name, name)) {
            q->row = row;
            q->object = obj;
            ++hits;
        }
    }
    return hits;
}

/* A changed list or reused slot requires the ordinary lookup. */
static inline int sh_material_current(const sh_material_query *q, const void *manager,
                                      const void *entries, int count, const void *obj, const char *name)
{
    if (q->manager != manager || q->entries != entries || q->count != count) return 0;
    return q->row < 0 || (q->row < count && obj && obj == q->object && sh_material_equal(name, q->name));
}

#endif
