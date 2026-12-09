/* entity_relink_rule.c -- the walk and the bookkeeping of entity_relink.h, with no engine call in it: the set of
 * addresses a purge frees (read from the resource lists by their layout), the entity blocks the editor's tables
 * hold, the test of a block against the freed set, and the list of blocks that read their definitions again.
 * Every read of engine memory is bounded and fault-protected. */
#include <windows.h>
#include <stdlib.h>
#include <string.h>

#include "entity_relink.h"
#include "safe_read.h"

/* idResourceList and idResource (modserve.h, "Layout read"). */
#define LIST_NEXT_OFF      0x18
#define LIST_ENTRIES_OFF   0x20
#define LIST_COUNT_OFF     0x28
#define RES_LEVEL_OFF      0x28
#define LIST_CAP           8192
#define ENTRY_CAP          (1u << 22)

int sh_relink_set_add(sh_relink_set *set, uintptr_t address)
{
    if (!set || !address || set->sealed) return 0;
    if (set->n == set->cap) {
        size_t cap = set->cap ? set->cap * 2 : 256;
        uintptr_t *at = (uintptr_t *)realloc(set->at, cap * sizeof *at);
        if (!at) return 0;
        set->at = at;
        set->cap = cap;
    }
    set->at[set->n++] = address;
    return 1;
}

static int relink_cmp(const void *a, const void *b)
{
    uintptr_t x = *(const uintptr_t *)a, y = *(const uintptr_t *)b;
    return x < y ? -1 : x > y;
}

void sh_relink_set_seal(sh_relink_set *set)
{
    size_t i, kept = 0;
    if (!set || set->sealed) return;
    if (set->n > 1) qsort(set->at, set->n, sizeof *set->at, relink_cmp);
    for (i = 0; i < set->n; i++)
        if (!kept || set->at[kept - 1] != set->at[i]) set->at[kept++] = set->at[i];
    set->n = kept;
    set->sealed = 1;
}

int sh_relink_set_has(const sh_relink_set *set, uintptr_t address)
{
    size_t lo = 0, hi;
    if (!set || !set->sealed || !set->n || !address) return 0;
    if (address < set->at[0] || address > set->at[set->n - 1]) return 0;
    hi = set->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (set->at[mid] < address) lo = mid + 1;
        else hi = mid;
    }
    return lo < set->n && set->at[lo] == address;
}

void sh_relink_set_free(sh_relink_set *set)
{
    if (!set) return;
    free(set->at);
    memset(set, 0, sizeof *set);
}

static int relink_walk(const void *head_slot, unsigned mask, sh_relink_set *set)
{
    const unsigned char *list;
    unsigned lists = 0;
    int ok = 1;
    __try {
        for (list = *(const unsigned char *const *)head_slot; list;
             list = *(const unsigned char *const *)(list + LIST_NEXT_OFF)) {
            void *const *entries = *(void *const *const *)(list + LIST_ENTRIES_OFF);
            int count = *(const int *)(list + LIST_COUNT_OFF), i;
            if (++lists > LIST_CAP) { ok = 0; break; }
            if (!entries || count <= 0 || (unsigned)count > ENTRY_CAP) continue;
            for (i = 0; i < count; i++) {
                const unsigned char *res = (const unsigned char *)entries[i];
                if (res && (*(const unsigned *)(res + RES_LEVEL_OFF) & mask) &&
                    !sh_relink_set_add(set, (uintptr_t)res))
                    ok = 0;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    return ok;
}

int sh_relink_collect(const void *head_slot, void *lock_slot, unsigned mask, sh_relink_set *set)
{
    CRITICAL_SECTION *cs = NULL;
    int ok;
    if (!head_slot || !set || set->sealed) return 0;
    if (lock_slot && (!sh_read_ptr(lock_slot, (void **)&cs) || !cs)) cs = NULL;
    if (cs) EnterCriticalSection(cs);
    ok = relink_walk(head_slot, mask, set);
    if (cs) LeaveCriticalSection(cs);
    sh_relink_set_seal(set);
    return ok;
}

int sh_relink_block_holds(const sh_relink_set *set, const void *block, size_t bytes)
{
    const unsigned char *b = (const unsigned char *)block;
    size_t off;
    if (!set || !set->sealed || !set->n || !b) return 0;
    for (off = 0; off + sizeof(uintptr_t) <= bytes; off += sizeof(uintptr_t)) {
        uintptr_t word;
        memcpy(&word, b + off, sizeof word);
        if (sh_relink_set_has(set, word)) return 1;
    }
    return 0;
}

int sh_relink_entity_holds(const sh_relink_set *set, const void *block, int *custom_freed)
{
    unsigned char edit[SH_RELINK_EDIT_BYTES];
    unsigned char parms[SH_RELINK_PARM_CAP * SH_RELINK_PARM_STRIDE];
    void *list = NULL, *material = NULL;
    int count = 0, holds;
    if (custom_freed) *custom_freed = 0;
    if (!set || !block || !sh_safe_read((const unsigned char *)block + SH_RELINK_EDIT_OFF, edit, sizeof edit))
        return 0;
    memcpy(&material, edit, sizeof material);
    if (!material) return 0;                    /* no definition row: the entry was never built */
    holds = sh_relink_block_holds(set, edit, sizeof edit);
    memcpy(&material, edit + SH_RELINK_CUSTOM_MATERIAL_OFF, sizeof material);
    if (custom_freed) *custom_freed = sh_relink_set_has(set, (uintptr_t)material);
    memcpy(&list, edit + SH_RELINK_PARMS_OFF, sizeof list);
    memcpy(&count, edit + SH_RELINK_PARMS_COUNT_OFF, sizeof count);
    if (!holds && list && count > 0 && count <= SH_RELINK_PARM_CAP &&
        sh_safe_read(list, parms, (size_t)count * SH_RELINK_PARM_STRIDE))
        holds = sh_relink_block_holds(set, parms, (size_t)count * SH_RELINK_PARM_STRIDE);
    return holds;
}

unsigned sh_relink_blocks_add(sh_relink_set *blocks, void *const *table, uint32_t count)
{
    void **copy;
    unsigned added = 0;
    uint32_t id;
    if (!blocks || blocks->sealed || !table || !count || count > SH_RELINK_TABLE_CAP) return 0;
    copy = (void **)malloc((size_t)count * sizeof *copy);
    if (!copy) return 0;
    if (sh_safe_read(table, copy, (size_t)count * sizeof *copy))
        for (id = 0; id < count; id++)
            if (copy[id] && sh_relink_set_add(blocks, (uintptr_t)copy[id])) added++;
    free(copy);
    return added;
}

int sh_relink_pending_note(sh_relink_pending *pending, uintptr_t block, int custom_freed)
{
    size_t i;
    if (!pending || !block) return 0;
    for (i = 0; i < pending->n; i++) {
        if (pending->row[i].block != block) continue;
        if (custom_freed) pending->row[i].custom_freed = 1;
        return 1;
    }
    if (pending->n == pending->cap) {
        size_t cap = pending->cap ? pending->cap * 2 : 64;
        sh_relink_row *row = (sh_relink_row *)realloc(pending->row, cap * sizeof *row);
        if (!row) return 0;
        pending->row = row;
        pending->cap = cap;
    }
    pending->row[pending->n].block = block;
    pending->row[pending->n].custom_freed = custom_freed ? 1 : 0;
    pending->n++;
    return 1;
}

unsigned sh_relink_note_blocks(sh_relink_pending *pending, const sh_relink_set *freed, const sh_relink_set *blocks)
{
    unsigned noted = 0;
    size_t i;
    if (!pending || !freed || !freed->sealed || !freed->n || !blocks || !blocks->sealed) return 0;
    for (i = 0; i < blocks->n; i++) {
        int custom = 0;
        if (!sh_relink_entity_holds(freed, (const void *)blocks->at[i], &custom)) continue;
        if (sh_relink_pending_note(pending, blocks->at[i], custom)) noted++;
    }
    return noted;
}

unsigned sh_relink_drain(sh_relink_pending *pending, const sh_relink_set *blocks, sh_relink_fn relink,
                         void *context, unsigned *gone)
{
    unsigned done = 0, dropped = 0;
    size_t i;
    if (gone) *gone = 0;
    if (!pending) return 0;
    for (i = 0; i < pending->n; i++) {
        const sh_relink_row *row = &pending->row[i];
        if (!sh_relink_set_has(blocks, row->block)) {
            dropped++;
            continue;
        }
        if (relink) relink((void *)row->block, row->custom_freed, context);
        done++;
    }
    sh_relink_pending_clear(pending);
    if (gone) *gone = dropped;
    return done;
}

void sh_relink_pending_clear(sh_relink_pending *pending)
{
    if (pending) pending->n = 0;
}

void sh_relink_pending_free(sh_relink_pending *pending)
{
    if (!pending) return;
    free(pending->row);
    memset(pending, 0, sizeof *pending);
}
