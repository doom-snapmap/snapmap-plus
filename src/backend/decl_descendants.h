#ifndef SH_DECL_DESCENDANTS_H
#define SH_DECL_DESCENDANTS_H

#include <stdint.h>
#include <stdlib.h>

typedef struct sh_decl_parent_row {
    const void *resource, *parent;
} sh_decl_parent_row;

typedef struct sh_decl_walk_slot {
    const void *key;
    size_t row_plus_one;
    unsigned char changed;
} sh_decl_walk_slot;

typedef struct sh_decl_walk_node {
    unsigned char state, changed, propagates;
} sh_decl_walk_node;

/* The table is at most half full. A zero key is the vacant slot. */
static sh_decl_walk_slot *sh_decl_walk_find(sh_decl_walk_slot *table, size_t mask, const void *key)
{
    uint64_t h = (uint64_t)(uintptr_t)key;
    h ^= h >> 33;
    h *= UINT64_C(0xff51afd7ed558ccd);
    h ^= h >> 33;
    size_t i = (size_t)h & mask;
    while (table[i].key && table[i].key != key) i = (i + 1) & mask;
    return &table[i];
}

/* Reload exactly the represented descendants of a changed root, ancestors first.
 * A changed root is reloaded here only when it also descends from another root.
 * A root may be outside the snapshot. A missing parent ends the chain.
 * Cycles and the rows inheriting from them have no valid order and are skipped.
 * Null rows/roots are ignored. Duplicate non-null row identities or allocation
 * failures return 0 before the first callback. The snapshot stays immutable. */
static int sh_decl_reload_descendants(const sh_decl_parent_row *rows, size_t row_count,
                                      const void *const *roots, size_t root_count,
                                      void (*reload)(void *context, size_t child_index), void *context)
{
    enum { UNSEEN, VISITING, DONE, BLOCKED };
    sh_decl_walk_slot *table = NULL;
    sh_decl_walk_node *nodes = NULL;
    size_t *path = NULL;
    size_t cap = 1;
    int ok = 0;
    if ((row_count && !rows) || (root_count && !roots) || !reload) return 0;
    if (!row_count || !root_count) return 1;
    if (row_count > SIZE_MAX - root_count) return 0;
    while (cap / 2 < row_count + root_count) {
        if (cap > SIZE_MAX / 2) return 0;
        cap *= 2;
    }
    if (cap > SIZE_MAX / sizeof *table || row_count > SIZE_MAX / sizeof *path ||
        row_count > SIZE_MAX / sizeof *nodes) return 0;
    table = (sh_decl_walk_slot *)calloc(cap, sizeof *table);
    nodes = (sh_decl_walk_node *)calloc(row_count, sizeof *nodes);
    path = (size_t *)malloc(row_count * sizeof *path);
    if (!table || !nodes || !path) goto done;
    for (size_t i = 0; i < root_count; ++i) {
        if (!roots[i]) continue;
        sh_decl_walk_slot *slot = sh_decl_walk_find(table, cap - 1, roots[i]);
        slot->key = roots[i];
        slot->changed = 1;
    }
    for (size_t i = 0; i < row_count; ++i) {
        if (!rows[i].resource) continue;
        sh_decl_walk_slot *slot = sh_decl_walk_find(table, cap - 1, rows[i].resource);
        if (slot->row_plus_one) goto done;
        slot->key = rows[i].resource;
        slot->row_plus_one = i + 1;
        nodes[i].changed = slot->changed;
    }
    for (size_t i = 0; i < row_count; ++i) {
        if (!rows[i].resource || nodes[i].state != UNSEEN) continue;
        size_t at = i, depth = 0;
        int inherits = 0, blocked = 0;
        while (nodes[at].state == UNSEEN) {
            nodes[at].state = VISITING;
            path[depth++] = at;
            if (!rows[at].parent) break;
            const sh_decl_walk_slot *parent = sh_decl_walk_find(table, cap - 1, rows[at].parent);
            if (!parent->row_plus_one) {
                inherits = parent->changed;
                break;
            }
            at = parent->row_plus_one - 1;
            if (nodes[at].state != UNSEEN) {
                blocked = nodes[at].state != DONE;
                inherits = nodes[at].propagates;
                break;
            }
        }
        while (depth) {
            size_t child = path[--depth];
            if (blocked) {
                nodes[child].state = BLOCKED;
                continue;
            }
            if (inherits) reload(context, child);
            inherits = inherits || nodes[child].changed;
            nodes[child].propagates = (unsigned char)inherits;
            nodes[child].state = DONE;
        }
    }
    ok = 1;
done:
    free(path);
    free(nodes);
    free(table);
    return ok;
}

#endif
