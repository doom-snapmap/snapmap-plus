/* Raw Mega2 header results for one editor layout. No native object or
 * serving stream is owned by the cache. Game thread only. */
#ifndef SH_MODVT_HEADER_H
#define SH_MODVT_HEADER_H

#include <stdlib.h>
#include <string.h>
#include "modvt.h"

#define SH_VT_HEADER_BYTES 0x50
#define SH_VT_HEADER_LIMIT (SH_MODVT_SLOTS * 16)

typedef struct sh_vt_layout {
    uint64_t member[32];          /* zero for a missing square or quarter */
    uint8_t levels[32][12 * 24];  /* dense, in slot order, after remapping */
} sh_vt_layout;

typedef struct sh_vt_header {
    size_t length;
    unsigned char bytes[SH_VT_HEADER_BYTES];
    unsigned char key[];
} sh_vt_header;

typedef struct sh_vt_headers {
    sh_vt_header *items[SH_VT_HEADER_LIMIT];
    unsigned next, session;
} sh_vt_headers;

/* The cell and page tables are immutable for a given stream. Placement
 * changes the level descriptors, including their coarse mip coordinates.
 * Include the actual slots of both groups, not the requested member mask. */
static inline size_t sh_vt_layout_key(sh_vt_layout *key, const uint8_t *reader,
                                      uint64_t (*serial)(const void *))
{
    int used = 0;
    if (!sh_modvt_mega_ok(reader)) return 0;
    memset(key->member, 0, sizeof key->member);
    for (int i = 0; i < 32; ++i) {
        const uint8_t *slot = reader + SH_VT_M2_SLOTS + (i / 16) * SH_VT_M2_COUNT + (i % 16) * SH_VT_M2_SLOT;
        void *file, *pages, *cells;
        memcpy(&file, slot + SH_VT_M2_READER, sizeof file);
        memcpy(&pages, slot + SH_VT_M2_PAGES, sizeof pages);
        memcpy(&cells, slot + SH_VT_M2_CELLS, sizeof cells);
        if (!file && !pages && !cells) continue;
        if (!file || !pages || !cells || !(key->member[i] = serial(file))) return 0;
        memcpy(key->levels[used++], slot + SH_VT_M2_LEVELS, sizeof key->levels[0]);
    }
    return used ? offsetof(sh_vt_layout, levels) + used * sizeof key->levels[0] : 0;
}

static inline void sh_vt_headers_clear(sh_vt_headers *cache)
{
    for (int i = 0; i < SH_VT_HEADER_LIMIT; ++i) free(cache->items[i]);
    memset(cache, 0, sizeof *cache);
}

static inline const sh_vt_header *sh_vt_headers_find(const sh_vt_headers *cache,
                                                      const sh_vt_layout *key, size_t length)
{
    if (!length || length > sizeof *key) return NULL;
    for (int i = 0; i < SH_VT_HEADER_LIMIT && cache->items[i]; ++i) {
        const sh_vt_header *h = cache->items[i];
        if (h->length == length && !memcmp(h->key, key, length)) return h;
    }
    return NULL;
}

static inline void sh_vt_headers_put(sh_vt_headers *cache, const sh_vt_layout *key, size_t length, const void *out)
{
    if (!length || length > sizeof *key) return;
    sh_vt_header *h = malloc(sizeof *h + length);
    if (!h) return;
    h->length = length;
    memcpy(h->bytes, out, sizeof h->bytes);
    memcpy(h->key, key, length);
    free(cache->items[cache->next]);
    cache->items[cache->next] = h;
    cache->next = (cache->next + 1) % SH_VT_HEADER_LIMIT;
}

#endif
