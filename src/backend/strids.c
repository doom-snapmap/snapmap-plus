/* Injects bundle and baked #str_ mappings, then sorts the live dictionary by hash; install injects, the sort
 * hook is a fallback. Native 32-byte record: +0x00 lowercased FNV-1a hash, +0x08 interned key handle,
 * +0x10 interned value handle, value lengths at +0x18/+0x1c; the engine owns the string pool and list. */
#include "rip_slot.h"
#include "safe_read.h"
#include <windows.h>
#include <ctype.h>
#include <stdint.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "strids.h"
#include "strcatalog.h"
#include "player_skin_def.h"
#include "../common/text.h"
#include "strids_baked.h"   /* the compiled-in canonical #str_ set (baked strids) */
#include "hook.h"
#include "backend_log.h"
#include "config_json.h"
#include "editor_ids.h"
#include "modserve.h"   /* sh_modserve_each_bundle_extra: the bundle string layer */
#include "strkeys.h"    /* string edits: keys the game or the product defines */
#include "process_heap_scope.h"   /* a runtime pass grows the table in the process heap */

/* StridsSortBody prologue steal window: mov [rsp+0x18],rbx; push rbp/rsi/rdi;
 * lea rbp,[rsp-0x7f0] = 16 bytes of whole, rsp-only, position-independent instructions (no RIP-rel, no rel jmp). */
#define SORT_STOLEN 16

/* Native sort ABI: void sort(ctx, arr, uint32 count, uint32 radix). */
typedef void (*sort_fn_t)(void *ctx, void *arr, uint32_t count, uint32_t radix);

/* The native wrapper sets radix=0x20 before the body, which sorts the 32-bit hash
 * eight bits at a time. */
#define SORT_RADIX 0x20

/* The engine functions the inject calls, all resolved by the signature scanner. */
typedef int   (*insert_fn_t)(void *table_desc, void *record32);   /* idList<StridEntry>::Append */
typedef uint32_t (*hash_fn_t)(const char *s);                     /* idStr::Hash (FNV-1a, lowercased) */
typedef void  (*idstr_ctor_fn_t)(void *out_handle, const char *s);/* *out_handle = pool_intern(s) */

static sort_fn_t       g_sort_orig   = NULL;   /* trampoline -> the real engine sort body */
static void           *g_table_desc  = NULL;   /* the idLangDict table descriptor (.data global) */
static insert_fn_t     g_insert      = NULL;
static hash_fn_t       g_hash        = NULL;
static idstr_ctor_fn_t g_idstr_ctor  = NULL;

static volatile LONG g_refresh_busy;
enum { STRIDS_FULL = 1, STRIDS_SCOPE = 2 };
static volatile LONG g_refresh_pending;
static int g_pass_failed;
static volatile LONG g_injected      = 0;      /* one-shot latch (0 = not yet injected) */
static volatile LONG g_in_sort       = 0;      /* recursion guard (>0 = inside the sort already) */
static volatile LONG g_inject_count  = 0;      /* rows appended (observability) */
static int g_table_changed;                     /* the last pass wrote to the live table */

/* Keys deduplicate case-insensitively within a pass (the native hash lowercases; duplicate rows would make
 * lookup ambiguous): first writer wins, admitted bundles in modserve's order, then baked defaults. */
/* Who supplied a row: a bundle owner is its index in g_bundles (so a conflict can name both sides);
 * the baked backstop never conflict-reports. */
#define STRIDS_OWNER_NONE (-1)

enum { STRIDS_LAYER_BUNDLE, STRIDS_LAYER_BAKED, STRIDS_LAYERS };

typedef struct strids_row {
    const char  *id;          /* valid through this pass */
    unsigned int text_hash;   /* FNV-1a of the text: "same value?" without storing every value */
    int          owner;       /* STRIDS_OWNER_NONE or a bundle of this pass */
    int          layer;       /* STRIDS_LAYER_* */
    int          restore;     /* the fallback lost to a temporarily adopted native row */
} strids_row;

/* The serving index can retire while these are in use. Keep the decoded
 * pairs and derived tab keys, including inactive rows, in bundle order. */
typedef struct strids_tab {
    char *tag;
    const char *label;             /* owned by pairs */
} strids_tab;
typedef struct strids_bundle {
    char *id, *hash;
    sh_json_object pairs;
    sh_json_object i18n_pairs;
    unsigned char *edit;
    int has_edits;
    mpj *player_catalogs;
    strids_tab *tabs;
    size_t ntabs;
} strids_bundle;
static strids_bundle *g_bundles;
static size_t g_bundles_n, g_bundles_capacity;
static int g_bundles_ready;
static size_t g_layer_rows[STRIDS_LAYERS];

static strids_row *g_injected_ids;
static size_t g_injected_n, g_injected_capacity;

typedef struct strids_owned_row {
    char *id;
    void *key_handle;
    void *value_handle;
    unsigned int hash;
    char *text;
    unsigned char original[32]; /* borrowed native pointers, restored on retirement */
    int replaced;
} strids_owned_row;

/* Native sorting moves rows, so retain the interned key, never an array
 * index or pointer. Existing keys update in place during main-thread rearm. */
static strids_owned_row *g_owned_rows;
static size_t g_owned_n, g_owned_capacity;
typedef struct strids_index_row {
    uint32_t hash, index;
    const char *key;
} strids_index_row;
static strids_index_row *g_index;
static size_t g_index_n, g_index_capacity;
static int g_sorted;

/* Independent of the engine hash helper, including for archive readers.
 * The full case-insensitive comparison always resolves collisions. */
static uint32_t strids_id_hash(const char *id)
{
    uint32_t h = 2166136261u;
    for (; *id; ++id) {
        unsigned char c = (unsigned char)*id;
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        else if (c >= 128) c = (unsigned char)tolower(c);
        h = (h ^ c) * 16777619u;
    }
    return h;
}

typedef struct strids_slot { const char *id; size_t index; } strids_slot;
typedef struct strids_map { strids_slot *slots; size_t capacity; } strids_map;
static strids_map g_seen, g_owned;

static strids_slot *strids_find(const strids_map *map, const char *id)
{
    size_t i = strids_id_hash(id) & (map->capacity - 1);
    while (map->slots[i].id && _stricmp(map->slots[i].id, id))
        i = (i + 1) & (map->capacity - 1);
    return &map->slots[i];
}

static int strids_map_add(strids_map *map, const char *id, size_t index)
{
    if (index >= map->capacity / 2) {
        size_t cap = map->capacity ? map->capacity * 2 : 64;
        if (cap <= map->capacity) return 0;
        strids_map next = { calloc(cap, sizeof *next.slots), cap };
        if (!next.slots) return 0;
        for (size_t i = 0; i < map->capacity; ++i)
            if (map->slots[i].id) *strids_find(&next, map->slots[i].id) = map->slots[i];
        free(map->slots);
        *map = next;
    }
    *strids_find(map, id) = (strids_slot){id, index};
    return 1;
}

static void strids_map_clear(strids_map *map)
{
    if (map->capacity) memset(map->slots, 0, map->capacity * sizeof *map->slots);
}

static int strids_reserve(void **rows, size_t *capacity, size_t count, size_t stride)
{
    size_t next;
    void *grown;
    if (count <= *capacity) return 1;
    if (count > SIZE_MAX / stride) return 0;
    next = *capacity ? *capacity : 32;
    while (next < count) {
        if (next > SIZE_MAX / stride / 2) { next = count; break; }
        next *= 2;
    }
    grown = realloc(*rows, next * stride);
    if (!grown) return 0;
    *rows = grown; *capacity = next;
    return 1;
}

/* idList uses signed 32-bit counts and capacity; this is a native layout
 * check, not an application quota. The sort ABI receives the same count. */
static int strids_table(unsigned char **array, uint32_t *count)
{
    uint32_t capacity;
    *array = *(unsigned char **)g_table_desc;
    *count = *(uint32_t *)((unsigned char *)g_table_desc + 8);
    capacity = *(uint32_t *)((unsigned char *)g_table_desc + 12);
    return *count <= capacity && capacity <= INT_MAX && (!*count || *array);
}

static char *label_by_id(uint32_t hash, const char *tag)
{
    unsigned char *base;
    uint32_t count, lo = 0, hi;
    char *text = NULL;
    if (!g_table_desc || !g_hash) return NULL;
    __try {
        if (!strids_table(&base, &count)) return NULL;
        if (tag) hash = g_hash(tag);
        hi = count;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;
            if (*(uint32_t *)(base + (size_t)mid * 32) < hash) lo = mid + 1;
            else hi = mid;
        }
        for (; lo < count; ++lo) {
            const unsigned char *row = base + (size_t)lo * 32;
            const char *key = *(const char *const *)(row + 8), *value = *(const char *const *)(row + 16);
            if (*(const uint32_t *)row != hash) break;
            if (key && value && (!tag || !_stricmp(key, tag))) { text = _strdup(value); break; }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return NULL; }
    return text;
}

char *sh_strids_label(const char *tag) { return tag ? label_by_id(0, tag) : NULL; }
char *sh_strids_label_id(unsigned int id) { return id ? label_by_id(id, NULL) : NULL; }

/* Archive readers run off the game thread. Publish owned strings only after
 * the dictionary is stable, so readers never touch engine pointers or hashes. */
/* The same allocation holds the buckets, chain links and copied strings.
 * All byte offsets fit the snapshot's 64 MiB limit. */
typedef struct { uint32_t bucket, next, tag, label; } label_row;
static SRWLOCK g_labels_lock = SRWLOCK_INIT;
static label_row *g_labels;
static uint32_t g_labels_buckets;

static void publish_labels(void)
{
    label_row *rows = NULL;
    uint32_t n = 0, buckets = 0;
    __try {
        unsigned char *base;
        uint32_t count;
        if (strids_table(&base, &count) && count && count <= 500000) {
            /* Copy once. Integer offsets remain valid if the buffer has
             * to grow. Never borrow the engine's strings across a sort. */
            size_t bytes = (size_t)count * sizeof(label_row);
            size_t cap = bytes + (size_t)count * 96;
            if (cap > 64u * 1024u * 1024u) cap = 64u * 1024u * 1024u;
            if ((rows = malloc(cap)) != NULL) {
                memset(rows, 0, bytes);
                buckets = count;
                for (uint32_t i = 0; i < count; ++i) {
                    /* Prepend in reverse so the first native match wins. */
                    unsigned char *row = base + (size_t)(count - 1 - i) * 32;
                    const char *tag = *(const char **)(row + 8), *label = *(const char **)(row + 16);
                    if (!tag || !label || !*label || (strncmp(tag, "#str_", 5) && _strnicmp(tag, "#str_", 5))) continue;
                    size_t k = strnlen(tag, 512), v = strnlen(label, 4096);
                    if (k == 512 || v == 4096) continue;
                    if (bytes + k + v + 2 > cap) {
                        cap += cap / 2 + 8192;
                        if (cap > 64u * 1024u * 1024u) cap = 64u * 1024u * 1024u;
                        label_row *more = bytes + k + v + 2 <= cap ? realloc(rows, cap) : NULL;
                        if (!more) { free(rows); rows = NULL; buckets = 0; break; }
                        rows = more;
                    }
                    char *dst = (char *)rows + bytes;
                    memcpy(dst, tag, k + 1);
                    memcpy(dst + k + 1, label, v + 1);
                    uint32_t slot = strids_id_hash(dst) % buckets;
                    rows[n].tag = (uint32_t)bytes;
                    rows[n].label = (uint32_t)(bytes + k + 1);
                    rows[n].next = rows[slot].bucket;
                    rows[slot].bucket = ++n;
                    bytes += k + v + 2;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { free(rows); rows = NULL; buckets = 0; }
    AcquireSRWLockExclusive(&g_labels_lock);
    label_row *old = g_labels;
    g_labels = rows;
    g_labels_buckets = buckets;
    ReleaseSRWLockExclusive(&g_labels_lock);
    free(old);
}

char *sh_strids_cached_label(const char *tag)
{
    if (!tag) return NULL;
    uint32_t hash = strids_id_hash(tag);
    char *text = NULL;
    AcquireSRWLockShared(&g_labels_lock);
    for (uint32_t i = g_labels_buckets ? g_labels[hash % g_labels_buckets].bucket : 0; i;
         i = g_labels[i - 1].next) {
        const label_row *row = &g_labels[i - 1];
        if (!_stricmp((const char *)g_labels + row->tag, tag)) {
            text = _strdup((const char *)g_labels + row->label);
            break;
        }
    }
    ReleaseSRWLockShared(&g_labels_lock);
    return text;
}

static int strids_index_compare(const void *a, const void *b)
{
    const strids_index_row *x = a, *y = b;
    return x->hash < y->hash ? -1 : x->hash > y->hash;
}

static int strids_index_begin(void)
{
    unsigned char *array;
    uint32_t count, i;
    uintptr_t cursor, end;
    if (!strids_table(&array, &count) || (size_t)count > SIZE_MAX / 32u) return 0;
    cursor = (uintptr_t)array;
    if ((size_t)count * 32u > UINTPTR_MAX - cursor) return 0;
    end = cursor + (size_t)count * 32u;
    /* A claimed native extent is not proof of an allocated table. Check the
     * entire readable range before indexing any entries. */
    while (cursor < end) {
        MEMORY_BASIC_INFORMATION region;
        uintptr_t next;
        if (!VirtualQuery((void *)cursor, &region, sizeof(region)) || region.State != MEM_COMMIT ||
            (region.Protect & (PAGE_GUARD | PAGE_NOACCESS)) ||
            !(region.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                               PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) ||
            region.RegionSize > UINTPTR_MAX - (uintptr_t)region.BaseAddress) return 0;
        next = (uintptr_t)region.BaseAddress + region.RegionSize;
        if (next <= cursor) return 0;
        cursor = next;
    }
    g_index_n = 0;
    g_sorted = 1;
    for (i = 0; i < count; i++) {
        unsigned char *row = array + (size_t)i * 32u;
        const char *key = *(const char **)(row + 8);
        if (i && *(uint32_t *)(row - 32) > *(uint32_t *)row) g_sorted = 0;
        if (!key) continue;
        if (!strids_reserve((void **)&g_index, &g_index_capacity, g_index_n + 1, sizeof(*g_index))) return 0;
        g_index[g_index_n++] = (strids_index_row){*(uint32_t *)row, i, key};
    }
    if (!g_sorted && g_index_n > 1) qsort(g_index, g_index_n, sizeof(*g_index), strids_index_compare);
    return 1;
}

static size_t strids_index_first(uint32_t hash)
{
    size_t low = 0, high = g_index_n;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        if (g_index[middle].hash < hash) low = middle + 1; else high = middle;
    }
    return low;
}

static strids_owned_row *find_owned(const char *id)
{
    const strids_slot *slot = g_owned_n ? strids_find(&g_owned, id) : NULL;
    return slot && slot->id ? &g_owned_rows[slot->index] : NULL;
}

/* Where an owned row sits in the live table: 1 with its index, 0 when the table no longer holds it (an engine
 * dictionary rebuild drops every injected row), -1 when the table is unreadable or two rows claim it. */
static int find_live_owned(const strids_owned_row *row, uint32_t *at)
{
    unsigned char *array;
    uint32_t count;
    size_t i;
    int found = 0;
    if (!strids_table(&array, &count)) return -1;
    for (i = strids_index_first(row->hash); i < g_index_n && g_index[i].hash == row->hash; i++) {
        if (g_index[i].key == row->key_handle) {
            unsigned char *entry;
            if (g_index[i].index >= count) return -1;
            entry = array + (size_t)g_index[i].index * 32u;
            if (*(unsigned int *)entry != row->hash || *(void **)(entry + 8) != row->key_handle) return -1;
            /* A new native language table can reuse the interned key with a different stock value. */
            if (*(void **)(entry + 16) != row->value_handle) continue;
            if (found) return -1; /* Ambiguous ownership must not touch a row. */
            found = 1;
            *at = g_index[i].index;
        }
    }
    return found;
}

/* An existing game row with `key`: 1 with its index, 0 none, -1 ambiguous or unreadable. Adopting it keeps
 * one row per key, and keeping its original record permits exact restoration (native string assignment and
 * dictionary copies do not transfer ownership of the pool's text). */
static int find_existing_key(unsigned int hash, const char *key, uint32_t *at)
{
    unsigned char *array;
    uint32_t count;
    size_t i;
    int found = 0;
    if (!strids_table(&array, &count)) return -1;
    for (i = strids_index_first(hash); i < g_index_n && g_index[i].hash == hash; i++) {
        if (!_stricmp(g_index[i].key, key)) {
            unsigned char *row;
            if (g_index[i].index >= count) return -1;
            row = array + (size_t)g_index[i].index * 32u;
            if (*(uint32_t *)row != hash || *(const char **)(row + 8) != g_index[i].key) return -1;
            if (found) return -1;
            found = 1;
            *at = g_index[i].index;
        }
    }
    return found;
}

static unsigned int strids_text_hash(const char *text)
{
    unsigned int h = 2166136261u;
    for (; text && *text; text++) { h ^= (unsigned char)*text; h *= 16777619u; }
    return h;
}

static strids_row *find_injected(const char *id)
{
    const strids_slot *slot = g_injected_n ? strids_find(&g_seen, id) : NULL;
    if (!slot || !slot->id || g_injected_ids[slot->index].restore) return NULL;
    return &g_injected_ids[slot->index];
}

static const char *strids_owner_name(int owner)
{
    if (owner >= 0 && (size_t)owner < g_bundles_n) return g_bundles[owner].id;
    return "<baked>";
}

/* One pass gathers every wanted row first (the plan), checks it and allocates its memory, and only then changes
 * the live table; a pass that cannot be planned leaves the table unchanged. */

typedef struct strids_want {
    const char *id;           /* the key without "#str_", or the whole raw key */
    const char *text;
    char *owned_id, *owned_text;  /* allocated before assigning a new native row or value */
    size_t text_len;
    int owner, layer;
    int raw_key;              /* 1: id is the exact dictionary key ("#swf_...", any prefix but "#str_") */
    size_t alias_offset;      /* authored name within id, deferred until all primary keys are known */
    int alias_priority;
    int fallback_only;        /* 1: append only when absent from native dictionary; never adopt */
} strids_want;
static strids_want *g_want;
static size_t g_want_n, g_want_capacity;

static void wants_free(void)
{
    size_t i;
    for (i = 0; i < g_want_n; i++) {
        free(g_want[i].owned_id);
        if (g_want[i].owned_text) HeapFree(GetProcessHeap(), 0, g_want[i].owned_text);
    }
    g_want_n = 0;
}

/* 1 while the rows being added are the authored names of mods' own strings (inject_bundle): two mods naming a
 * string alike is no conflict of theirs, so the first stands without a line. */
static int g_want_quiet;

/* A prepared bundle or baked key already has stable storage. Copy only
 * changes destined for the ownership ledger, and transient callback data. */
static int want_copy(strids_want *w, int copy_id)
{
    if (copy_id && !w->owned_id && !(w->owned_id = _strdup(w->id))) return 0;
    if (!w->owned_text) {
        w->owned_text = HeapAlloc(GetProcessHeap(), 0, w->text_len + 1);
        if (!w->owned_text) return 0;
        memcpy(w->owned_text, w->text, w->text_len + 1);
    }
    if (copy_id) w->id = w->owned_id;
    w->text = w->owned_text;
    return 1;
}

/* Add one row to the pass unless a prior layer or bundle supplied the key (first writer wins). `id` is the key
 * without "#str_" (the row #str_<id>), or a whole key of another prefix, which begins with '#' ("#swf_guis_x",
 * "#dlc_x"); "#str_<name>" is read as <name>, so one row has one id. */
static void want_row(const char *id, const char *text, size_t text_len, int owner, int layer, int fallback)
{
    strids_row *seen;
    strids_want *w;
    size_t id_length;
    if (!_strnicmp(id, "#str_", 5) && id[5]) id += 5;
    seen = find_injected(id);
    id_length = strlen(id);
    if (seen != NULL) {
        /* Two bundles with different text: the first stands and one line names both; equal text composes silently. */
        if (owner != STRIDS_OWNER_NONE && seen->owner != STRIDS_OWNER_NONE && owner != seen->owner && !g_want_quiet &&
            seen->text_hash != strids_text_hash(text)) {
            char line[400];
            _snprintf_s(line, sizeof line, _TRUNCATE,
                        "STRINGS: REFUSED '%s%s' from bundle %s -- bundle %s already defines it with "
                        "different text; the first definition stands",
                        id[0] == '#' ? "" : "#str_", id, strids_owner_name(owner), strids_owner_name(seen->owner));
            backend_log(line);
        }
        return;
    }
    if (!id_length || id_length > INT_MAX - 5u || text_len > INT_MAX || g_injected_n == SIZE_MAX ||
        !strids_reserve((void **)&g_injected_ids, &g_injected_capacity, g_injected_n + 1, sizeof(*g_injected_ids)) ||
        !strids_reserve((void **)&g_want, &g_want_capacity, g_want_n + 1, sizeof(*g_want))) {
        g_pass_failed = 1;
        return;
    }
    w = &g_want[g_want_n];
    memset(w, 0, sizeof *w);
    w->id = id;
    w->text = text;
    w->text_len = text_len;
    w->fallback_only = fallback;
    if ((fallback && !want_copy(w, 1)) || !strids_map_add(&g_seen, w->id, g_injected_n)) {
        free(w->owned_id);
        if (w->owned_text) HeapFree(GetProcessHeap(), 0, w->owned_text);
        g_pass_failed = 1;
        return;
    }
    w->owner = owner;
    w->layer = layer;
    w->raw_key = id[0] == '#';
    g_want_n++;
    g_injected_ids[g_injected_n].id = w->id;
    g_injected_ids[g_injected_n].text_hash = strids_text_hash(text);
    g_injected_ids[g_injected_n].owner = owner;
    g_injected_ids[g_injected_n].layer = layer;
    g_injected_ids[g_injected_n].restore = 0;
    g_injected_n++;
    g_layer_rows[layer]++;
}

enum { STRIDS_KEEP, STRIDS_UPDATE, STRIDS_ADOPT, STRIDS_APPEND, STRIDS_SKIP };

typedef struct strids_step {
    int action;               /* STRIDS_* */
    size_t owned;             /* KEEP, UPDATE: the owned row */
    uint32_t at;              /* UPDATE, ADOPT: the live row's index in the table as read */
    uint32_t hash;            /* ADOPT, APPEND */
} strids_step;

typedef struct strids_retirement {
    uint32_t index;
    size_t owned;
} strids_retirement;

static int retirement_compare(const void *left, const void *right)
{
    const strids_retirement *a = left, *b = right;
    return a->index < b->index ? -1 : a->index > b->index;
}

static void owned_free(strids_owned_row *o)
{
    if (o->text) HeapFree(GetProcessHeap(), 0, o->text);
    free(o->id);
}

/* Bring the live table to exactly the gathered rows (g_want), settling everything that can fail before touching
 * it: an unplannable pass returns 0 with the table unchanged. Once applying, only an engine append can refuse;
 * earlier rows stand, owned, and 0 is returned so the next pass finishes. */
static int strids_commit(void)
{
    unsigned char *array;
    uint32_t count, appends = 0, *live_at = NULL;
    strids_step *steps = NULL;
    strids_retirement *retire = NULL;
    char **keys = NULL;
    size_t i, nretire = 0, nnew = 0, kept;
    int ok = 0, had_appended = 0, kept_appended = 0;

    g_table_changed = 0;
    if (g_pass_failed || !strids_table(&array, &count)) return 0;
    /* An owned row the table no longer holds went with an engine dictionary rebuild: it is forgotten here and
     * added again below if still wanted. */
    if (g_owned_n && !(live_at = (uint32_t *)calloc(g_owned_n, sizeof *live_at))) return 0;
    for (i = 0; i < g_owned_n; i++) {
        uint32_t at = 0;
        int r = find_live_owned(&g_owned_rows[i], &at);
        if (r < 0) { free(live_at); return 0; }
        if (!g_owned_rows[i].replaced) { had_appended = 1; kept_appended |= r; }
        live_at[i] = r ? at : UINT32_MAX;
    }
    /* A later ambiguous row must not leave a half-compacted ledger. */
    for (i = 0, kept = 0; i < g_owned_n; i++) {
        if (live_at[i] == UINT32_MAX) { owned_free(&g_owned_rows[i]); continue; }
        live_at[kept] = live_at[i];
        g_owned_rows[kept++] = g_owned_rows[i];
    }
    /* A full native reload can intern both the same key and the same edited value in a fresh stock row. */
    if (had_appended && !kept_appended) {
        for (i = 0; i < kept; i++) owned_free(&g_owned_rows[i]);
        kept = 0;
    }
    if (kept != g_owned_n) {
        char line[160];
        _snprintf_s(line, sizeof line, _TRUNCATE, "STRINGS: the game rebuilt its string table; %zu of Snapmap+'s rows "
                    "are added again", g_owned_n - kept);
        backend_log(line);
    }
    g_owned_n = kept;
    strids_map_clear(&g_owned);
    for (i = 0; i < kept; ++i)
        if (!strids_map_add(&g_owned, g_owned_rows[i].id, i)) goto out;

    if (g_want_n && (!(steps = (strids_step *)calloc(g_want_n, sizeof *steps)) ||
                     !(keys = (char **)calloc(g_want_n, sizeof *keys))))
        goto out;
    if (g_owned_n && !(retire = (strids_retirement *)calloc(g_owned_n, sizeof *retire))) goto out;
    for (i = 0; i < g_want_n; i++) {
        const strids_want *w = &g_want[i];
        strids_owned_row *o = find_owned(w->id);
        /* Withdrawing a scoped alias exposes the adopted stock row. It
         * still takes precedence over a missing-string fallback. */
        if (o && o->replaced && w->fallback_only) {
            g_injected_ids[i].restore = 1;
            steps[i].action = STRIDS_SKIP;
            continue;
        }
        if (o) {
            size_t k = (size_t)(o - g_owned_rows);
            const unsigned char *live = array + (size_t)live_at[k] * 32u;
            const char *now = *(char *const *)(live + 16);
            steps[i].owned = k;
            steps[i].at = live_at[k];
            steps[i].action = !strcmp(o->text, w->text) && now && !strcmp(now, w->text) ? STRIDS_KEEP : STRIDS_UPDATE;
        } else {
            size_t id_length = strlen(w->id);
            int r;
            if (w->raw_key) {
                if (!(keys[i] = (char *)malloc(id_length + 1))) goto out;
                memcpy(keys[i], w->id, id_length + 1);
            } else {
                if (!(keys[i] = (char *)malloc(id_length + 6))) goto out;
                memcpy(keys[i], "#str_", 5);
                memcpy(keys[i] + 5, w->id, id_length + 1);
            }
            steps[i].hash = g_hash(keys[i]);
            r = find_existing_key(steps[i].hash, keys[i], &steps[i].at);
            if (r < 0) goto out;
            if (w->fallback_only && r) {
                steps[i].action = STRIDS_SKIP;
                continue;
            }
            steps[i].action = r ? STRIDS_ADOPT : STRIDS_APPEND;
            if (!r) appends++;
            nnew++;
        }
        if (steps[i].action != STRIDS_KEEP && !want_copy(&g_want[i], steps[i].action != STRIDS_UPDATE)) goto out;
    }
    /* Owned rows no layer wants retire: an adopted game row gets its original record back, an added one goes. */
    for (i = 0; i < g_owned_n; i++)
        if (!find_injected(g_owned_rows[i].id)) {
            retire[nretire].index = live_at[i];
            retire[nretire++].owned = i;
        }
    if (nretire > 1) {
        qsort(retire, nretire, sizeof *retire, retirement_compare);
        for (i = 1; i < nretire; i++) if (retire[i - 1].index == retire[i].index) goto out;
    }
    if (appends > (uint32_t)INT_MAX - count) goto out;
    if (nnew > SIZE_MAX - g_owned_n ||
        !strids_reserve((void **)&g_owned_rows, &g_owned_capacity, g_owned_n + nnew, sizeof(*g_owned_rows)))
        goto out;

    g_table_changed = 1;
    /* Apply in place first (indexes are of the table as read), then appends, then retirements by those indexes
     * (an append never moves an earlier row's index; the array is re-read after the appends, which may move it). */
    for (i = 0; i < g_want_n; i++) {
        strids_want *w = &g_want[i];
        uint32_t length = (uint32_t)w->text_len;
        unsigned char *live;
        strids_owned_row *o;
        if (steps[i].action != STRIDS_UPDATE && steps[i].action != STRIDS_ADOPT) continue;
        live = array + (size_t)steps[i].at * 32u;
        if (steps[i].action == STRIDS_UPDATE) {
            o = &g_owned_rows[steps[i].owned];
            HeapFree(GetProcessHeap(), 0, o->text);
        } else {
            o = &g_owned_rows[g_owned_n++];
            memset(o, 0, sizeof *o);
            memcpy(o->original, live, sizeof o->original);
            o->key_handle = *(void **)(live + 8);
            o->hash = steps[i].hash;
            o->replaced = 1;
            o->id = w->owned_id;
            w->owned_id = NULL;
        }
        /* AtomicString assignment interns the text and writes its borrowed pointer, without releasing the
         * previous value; dictionary rows own no pool memory. */
        g_idstr_ctor(live + 16, w->text);
        o->value_handle = *(void **)(live + 16);
        memcpy(live + 24, &length, 4);
        memcpy(live + 28, &length, 4);
        o->text = w->owned_text;
        w->owned_text = NULL;
    }
    for (i = 0; i < g_want_n; i++) {
        strids_want *w = &g_want[i];
        uint32_t length = (uint32_t)w->text_len, before;
        unsigned char rec[32] = {0};
        strids_owned_row *o;
        if (steps[i].action != STRIDS_APPEND) continue;
        *(uint32_t *)rec = steps[i].hash;
        g_idstr_ctor(rec + 8, keys[i]);
        g_idstr_ctor(rec + 16, w->text);
        memcpy(rec + 24, &length, 4);
        memcpy(rec + 28, &length, 4);
        before = *(uint32_t *)((unsigned char *)g_table_desc + 8);
        g_sorted = 0;
        g_insert(g_table_desc, rec);
        if (*(uint32_t *)((unsigned char *)g_table_desc + 8) != before + 1u) {
            backend_log("STRINGS: the game refused a new string row; the rows before it stand and the next refresh "
                        "adds the rest");
            goto out;
        }
        InterlockedIncrement(&g_inject_count);
        o = &g_owned_rows[g_owned_n++];
        memset(o, 0, sizeof *o);
        o->id = w->owned_id;
        w->owned_id = NULL;
        o->key_handle = *(void **)(rec + 8);
        o->value_handle = *(void **)(rec + 16);
        o->hash = steps[i].hash;
        o->text = w->owned_text;
        w->owned_text = NULL;
    }
    if (nretire) {
        uint32_t read, written = 0;
        size_t next = 0;
        if (!strids_table(&array, &count)) goto out;
        for (read = 0; read < count; read++) {
            const unsigned char *source = array + (size_t)read * 32u;
            if (next < nretire && retire[next].index == read) {
                const strids_owned_row *owned = &g_owned_rows[retire[next++].owned];
                if (!owned->replaced) continue;
                source = owned->original;
            }
            unsigned char *dst = array + (size_t)written++ * 32u;
            if (dst != source) memmove(dst, source, 32u);
        }
        *(uint32_t *)((unsigned char *)g_table_desc + 8) = written;
        /* Retired rows leave the owned list (only rows before the appended ones retire, so positions are as planned). */
        for (i = 0, kept = 0; i < g_owned_n; i++) {
            if (!find_injected(g_owned_rows[i].id)) { owned_free(&g_owned_rows[i]); continue; }
            g_owned_rows[kept++] = g_owned_rows[i];
        }
        g_owned_n = kept;
    }
    ok = 1;
out:
    for (i = 0; keys && i < g_want_n; i++) free(keys[i]);
    free(keys);
    free(steps);
    free(retire);
    free(live_at);
    return ok;
}

/* Decode the whole flat dictionary before publishing any row, through the shared JSON reader (Unicode escapes,
 * malformed input rejected). Native text is NUL-terminated, so an embedded NUL is refused. Returns 1 with the
 * decoded pairs, or 0 (pairs freed) for a malformed one. */
static int decode_pairs(const char *buf, size_t length, sh_json_object *pairs)
{
    size_t i;
    /* Windows text writers may prefix an otherwise ordinary UTF-8 document. */
    if (buf && length >= 3 && memcmp(buf, "\xef\xbb\xbf", 3) == 0) {
        buf += 3;
        length -= 3;
    }
    if (!buf || !sh_catalog_read(buf, pairs)) goto invalid;
    for (i = 0; i < pairs->count; i++) {
        sh_json_member *member = &pairs->members[i];
        size_t encoded_length = strlen(member->value_json), decoded_length = 0;
        if (!member->key_length || member->key_length > INT_MAX - 5u ||
            strlen(member->key) != member->key_length ||
            !sh_json_decode_string(member->value_json, encoded_length,
                                   member->value_json, encoded_length + 1, &decoded_length) ||
            strlen(member->value_json) != decoded_length || decoded_length > INT_MAX)
            goto invalid;
    }
    return 1;
invalid:
    sh_json_object_free(pairs);
    return 0;
}


/* mod.json is validated at this depth by the serving index (modserve.c). */
#define STRIDS_BUNDLE_JSON_DEPTH 16u

/* Per-bundle supply lines are logged only when this variable is nonzero; pass totals always are. */
#define STRIDS_DEBUG_ENV "SNAPMAP_PLUS_STRIDS_DEBUG"

static int strids_debug(void)
{
    char value[8];
    DWORD n = GetEnvironmentVariableA(STRIDS_DEBUG_ENV, value, sizeof value);
    return n > 0 && n < sizeof value && strcmp(value, "0") != 0;
}

static void free_bundles(void)
{
    for (size_t i = 0; i < g_bundles_n; ++i) {
        strids_bundle *b = &g_bundles[i];
        free(b->id);
        free(b->hash);
        free(b->edit);
        sh_json_object_free(&b->pairs);
        sh_json_object_free(&b->i18n_pairs);
        for (size_t j = 0; j < b->ntabs; ++j) free(b->tabs[j].tag);
        mpj_free(b->player_catalogs);
        free(b->tabs);
    }
    g_bundles_n = 0;
    g_bundles_ready = 0;
}

static char *(*g_read_language)(void);

void sh_strids_set_language_reader(char *(*read_language)(void))
{
    g_read_language = read_language;
}

const char *sh_strids_locale(void)
{
    static const struct { const char *table, *locale; } languages[] = {
        { "english", "en" }, { "french", "fr" }, { "german", "de" }, { "italian", "it" },
        { "spanish", "es" }, { "latin_spanish", "es-419" }, { "portuguese", "pt" }, { "polish", "pl" },
        { "russian", "ru" }, { "japanese", "ja" }, { "chinese", "zh-Hant" }
    };
    char *language = g_read_language ? g_read_language() : NULL;
    const char *locale = "en";
    for (size_t i = 0; language && i < sizeof languages / sizeof languages[0]; i++)
        if (!_stricmp(language, languages[i].table)) { locale = languages[i].locale; break; }
    free(language);
    return locale;
}

/* The bundles with strings, and whether the last pass applied their own keys, their string edits and the authored
 * names of their own keys (sh_strids_scope_check). */
typedef struct strids_scoped { char hash[65]; int own_live, edits_live, named_live; } strids_scoped;
static strids_scoped *g_scoped;   /* grows with the bundles; under g_scoped_lock */
static size_t g_scoped_count;
static SRWLOCK g_scoped_lock = SRWLOCK_INIT;

/* Own keys follow the build supplying the map's names. Literal aliases
 * prefer a listed map mod over an always-active local editor override. */
static void strids_scope(const char *hash, int *own, int *named)
{
    sh_modserve_scope_info si;
    *named = 0;
    *own = !sh_modserve_scope_enabled();
    if (*own || !hash || !sh_modserve_bundle_scope(hash, &si)) return;
    int local = si.scope == SH_MODSERVE_SCOPE_ALWAYS && si.shadows_live;
    *own = si.names_live || local;
    *named = si.listed ? 1 : local ? 2 : 0;
}

static void strids_tab_labels(strids_bundle *b, const sh_json_object *root)
{
    const char *salt = b->id;
    sh_json_object editor = {0}, tabs = {0};
    const char *doc = sh_json_object_get(root, "editor");
    if (!doc || !sh_json_parse_object(doc, strlen(doc), STRIDS_BUNDLE_JSON_DEPTH, &editor)) goto done;
    const char *definitions = sh_json_object_get(&editor, "tabs");
    if (!definitions || !sh_json_parse_object(definitions, strlen(definitions), STRIDS_BUNDLE_JSON_DEPTH, &tabs)) goto done;
    if (tabs.count && !(b->tabs = calloc(tabs.count, sizeof *b->tabs))) {
        g_pass_failed = 1;
        goto done;
    }
    for (size_t i = 0; i < tabs.count; i++) {
        const sh_json_member *m = &tabs.members[i];
        sh_json_object entry = {0};
        if (!sh_json_parse_object(m->value_json, strlen(m->value_json), STRIDS_BUNDLE_JSON_DEPTH, &entry)) continue;
        const char *title = sh_json_object_get(&entry, "title");
        if (title) {
            size_t n = strlen(title) + strlen(salt) + strlen(m->key) + 96;
            char *buf = malloc(n), *tag = malloc(n), *key = malloc(n);
            if (!buf || !tag || !key) g_pass_failed = 1;
            if (buf && tag && key && sh_json_decode_string(title, strlen(title), buf, n, NULL) &&
                sh_editor_tab_tag(salt, m->key, tag, n) && sh_editor_string_tag(salt, buf, key, n)) {
                const char *label = sh_strkey_value(&b->pairs, key + 5);
                if (label) {
                    b->tabs[b->ntabs++] = (strids_tab){tag, label};
                    tag = NULL;
                }
            }
            free(buf); free(tag); free(key);
        }
        sh_json_object_free(&entry);
    }
done:
    sh_json_object_free(&tabs);
    sh_json_object_free(&editor);
}

/* Parse each admitted bundle once on an index or dictionary refresh.
 * A later scope pass reads only our owned data and current scope flags. */
static void prepare_bundle(void *context, const char *id, const char *hash, int place, const char *extra)
{
    sh_json_object root = {0}, pairs = {0};
    const char *strings;
    strids_bundle *b;
    (void)context;
    if (!id) id = "";
    if (!extra || !sh_json_parse_object(extra, strlen(extra), STRIDS_BUNDLE_JSON_DEPTH, &root)) goto done;
    strings = sh_json_object_get(&root, "strings");
    if (!strings && (sh_json_object_get(&root, "player_skins") || hud_has_catalog(extra))) strings = "{}";
    if (!strings) goto done;
    if (!decode_pairs(strings, strlen(strings), &pairs)) {
        char line[256];
        _snprintf_s(line, sizeof line, _TRUNCATE,
                    "STRINGS: REFUSED the strings of bundle %s: expected a JSON "
                    "object of valid text strings and nonempty IDs", id);
        backend_log(line);
        goto done;
    }
    if (g_bundles_n >= INT_MAX ||
        !strids_reserve((void **)&g_bundles, &g_bundles_capacity, g_bundles_n + 1, sizeof *g_bundles)) {
        g_pass_failed = 1;
        goto done;
    }
    b = &g_bundles[g_bundles_n++];
    memset(b, 0, sizeof *b);
    b->id = _strdup(id);
    b->hash = _strdup(hash ? hash : "");
    if (!b->id || !b->hash || (pairs.count && !(b->edit = malloc(pairs.count)))) {
        g_pass_failed = 1;
        goto done;
    }
    b->pairs = pairs;
    memset(&pairs, 0, sizeof pairs);
    {
        const char *locale = sh_strids_locale();
        const char *i18n_doc = (locale && strcmp(locale, "en") != 0) ? sh_json_object_get(&root, "strings_i18n") : NULL;
        if (i18n_doc) {
            sh_json_object i18n_map = {0};
            if (sh_json_parse_object(i18n_doc, strlen(i18n_doc), STRIDS_BUNDLE_JSON_DEPTH, &i18n_map)) {
                const char *loc_table = sh_json_object_get(&i18n_map, locale);
                if (loc_table) (void)decode_pairs(loc_table, strlen(loc_table), &b->i18n_pairs);
            }
            sh_json_object_free(&i18n_map);
        }
    }
    if (!place) strids_tab_labels(b, &root);
    b->player_catalogs = hud_has_catalog(extra) ? hud_extra(extra) : sh_skin_extra(extra);
    for (int k = 0; k <= HUD_KINDS; k++) {
        const char *kind = k == HUD_KINDS ? "player_skins" : hud_catalogs[k];
        const mpj *list = mpj_get(b->player_catalogs, kind);
        if (!list || list->type != MPJ_ARR || !list->n) continue;
        strids_tab *tabs = realloc(b->tabs, (b->ntabs + list->n) * sizeof *tabs);
        if (!tabs) { g_pass_failed = 1; goto done; }
        b->tabs = tabs;
        for (int i = 0; i < list->n; i++) {
            const char *key = hud_string(list->items[i], "id"), *label = hud_string(list->items[i], "name");
            if (!key || !label) continue;
            char *tag = sh_textf("#str_sh_%s_%s_%s", k == HUD_KINDS ? "skin" : kind, id, key);
            if (!tag) { g_pass_failed = 1; goto done; }
            b->tabs[b->ntabs++] = (strids_tab){tag, label};
        }
    }
    for (size_t i = 0; i < b->pairs.count; ++i) {
        const sh_json_member *m = &b->pairs.members[i];
        b->edit[i] = (unsigned char)sh_strkey_is_edit(m->key, m->key_length);
        b->has_edits |= b->edit[i];
    }
done:
    sh_json_object_free(&pairs);
    sh_json_object_free(&root);
}

/* Resolve the active rows in original bundle order. Even an unchanged
 * bundle can win a key when another build becomes inactive. */
static void inject_bundle(int owner, strids_scoped *s, int debug)
{
    const strids_bundle *b = &g_bundles[owner];
    size_t before = g_layer_rows[STRIDS_LAYER_BUNDLE], salt_len = strlen(b->id);
    strncpy_s(s->hash, sizeof s->hash, b->hash, _TRUNCATE);
    strids_scope(b->hash, &s->own_live, &s->named_live);
    s->edits_live = b->has_edits ? sh_modserve_bundle_edits_live(b->hash) : -1;
    for (size_t i = 0; i < b->ntabs; ++i) {
        const strids_tab *t = &b->tabs[i];
        want_row(t->tag + 5, t->label, strlen(t->label), owner, STRIDS_LAYER_BUNDLE, 0);
    }
    for (size_t i = 0; i < b->pairs.count; ++i) {
        const sh_json_member *member = &b->pairs.members[i];
        const char *val = member->value_json;
        size_t at = g_want_n;
        if (b->edit[i] ? !s->edits_live : !s->own_live) continue;
        if (b->i18n_pairs.count) {
            const char *loc_val = sh_strkey_value(&b->i18n_pairs, member->key);
            if (!loc_val && salt_len && member->key_length > salt_len + 1 &&
                !_strnicmp(member->key, b->id, salt_len) && member->key[salt_len] == '_')
                loc_val = sh_strkey_value(&b->i18n_pairs, member->key + salt_len + 1);
            if (loc_val) val = loc_val;
        }
        want_row(member->key, val, strlen(val), owner, STRIDS_LAYER_BUNDLE, 0);
        if (g_want_n > at && !b->edit[i] && s->named_live && salt_len && member->key_length > salt_len + 1 &&
            !_strnicmp(member->key, b->id, salt_len) && member->key[salt_len] == '_') {
            g_want[at].alias_offset = salt_len + 1;
            g_want[at].alias_priority = s->named_live;
        }
    }
    if (debug) {
        char line[256];
        _snprintf_s(line, sizeof line, _TRUNCATE, "STRINGS: bundle %s supplied %zu string(s)", b->id,
                    g_layer_rows[STRIDS_LAYER_BUNDLE] - before);
        backend_log(line);
    }
}

/* "N string entries (bundles B, baked D)": the keys each layer won in the last pass. */
static void layer_summary(char *out, size_t cap)
{
    _snprintf_s(out, cap, _TRUNCATE, "%zu string entries (bundles %zu, baked %zu)",
                g_layer_rows[STRIDS_LAYER_BUNDLE] + g_layer_rows[STRIDS_LAYER_BAKED],
                g_layer_rows[STRIDS_LAYER_BUNDLE], g_layer_rows[STRIDS_LAYER_BAKED]);
}

static sh_strids_vanilla_source_fn g_vanilla_source = NULL;

void sh_strids_set_vanilla_fallback(sh_strids_vanilla_source_fn source)
{
    g_vanilla_source = source;
}

static void inject_vanilla_cb(const char *id, const char *text, int raw_key, void *ctx)
{
    (void)ctx;
    if (!id || !*id || !text) return;
    (void)raw_key;   /* a whole key begins with '#': want_row reads it */
    want_row(id, text, strlen(text), STRIDS_OWNER_NONE, STRIDS_LAYER_BAKED, 1);
}

/* Inject the bundle and baked layers. Return the appended row count. */
static long inject_layers(int scope_only)
{
    if (g_table_desc == NULL || g_insert == NULL || g_hash == NULL || g_idstr_ctor == NULL)
        return 0;

    g_injected_n = 0;   /* fresh dedup set for this inject pass */
    strids_map_clear(&g_seen);
    wants_free();
    memset(g_layer_rows, 0, sizeof g_layer_rows);

    if (!scope_only || !g_bundles_ready) {
        free_bundles();
        if (sh_modserve_each_bundle_extra(prepare_bundle, NULL) < 0) {
            g_pass_failed = 1;
            backend_log("STRINGS: REFUSED: the bundle string layer could not be read (out of memory)");
        }
        if (g_pass_failed) return 0;
        g_bundles_ready = 1;
    }
    strids_scoped *next = NULL;
    if (g_bundles_n && !(next = calloc(g_bundles_n, sizeof *next))) {
        g_pass_failed = 1;
        return 0;
    }
    int debug = strids_debug();
    for (size_t i = 0; i < g_bundles_n; ++i) inject_bundle((int)i, &next[i], debug);

    /* Resolve aliases last so they cannot mask another mod's primary key.
     * want_row may grow g_want. The strings themselves stay allocated. */
    size_t primaries = g_want_n;
    g_want_quiet = 1;
    for (int priority = 1; priority <= 2; priority++)
        for (size_t i = 0; i < primaries; i++) {
            strids_want *w = &g_want[i];
            if (w->alias_priority == priority)
                want_row(w->id + w->alias_offset, w->text, w->text_len, w->owner, STRIDS_LAYER_BUNDLE, 0);
        }
    g_want_quiet = 0;

    /* Baked defaults fill remaining keys. */
    for (size_t bi = 0; bi < B1_STRIDS_BAKED_COUNT; bi++)
        want_row(g_strids_baked[bi].id, g_strids_baked[bi].text, strlen(g_strids_baked[bi].text), STRIDS_OWNER_NONE,
                 STRIDS_LAYER_BAKED, 0);

    /* Lowest-priority built-in vanilla missing-string fallbacks (never override mods, baked, or stock rows). */
    if (g_vanilla_source != NULL)
        g_vanilla_source(inject_vanilla_cb, NULL);

    /* The table changes only here, when the whole pass is planned. */
    if (!strids_commit()) g_pass_failed = 1;
    else {
        AcquireSRWLockExclusive(&g_scoped_lock);
        strids_scoped *old = g_scoped;
        g_scoped = next;
        g_scoped_count = g_bundles_n;
        ReleaseSRWLockExclusive(&g_scoped_lock);
        next = old;
    }
    free(next);
    return (long)InterlockedCompareExchange(&g_inject_count, 0, 0);
}

static long do_inject(int scope_only)
{
    long result = 0;
    g_table_changed = 0;
    g_pass_failed = 0;
    if (!scope_only) g_bundles_ready = 0;
    if (!g_table_desc || !g_insert || !g_hash || !g_idstr_ctor) return 0;
    __try {
        if (strids_index_begin()) result = inject_layers(scope_only);
        else g_pass_failed = 1;
    } __finally {
        free(g_index); g_index = NULL; g_index_n = g_index_capacity = 0;
    }
    return result;
}

/* Re-sort the live table after appending, since native lookup binary-searches the +0x00 hash (Vulkan
 * comparator 0x1a2aa90). Calls the original sort body with radix 0x20 and the descriptor (array +0, count +8) as context. */
static void resort_table(void)
{
    if (g_sort_orig == NULL || g_table_desc == NULL) { g_pass_failed = 1; return; }
    __try {
        unsigned char *live_arr;
        uint32_t live_cnt;
        if (!strids_table(&live_arr, &live_cnt)) {
            g_pass_failed = 1;
            return;
        }
        if (live_arr != NULL && live_cnt > 1)
            g_sort_orig(g_table_desc, live_arr, live_cnt, SORT_RADIX);
        publish_labels();
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_pass_failed = 1; }
}

/* Claim the shared one-shot latch, inject and re-sort. Returns appended rows, or -1 if another path claimed it. */
static long inject_and_resort_once(void)
{
    if (InterlockedCompareExchange(&g_injected, 1, 0) != 0)
        return -1;   /* already injected by the other path -- do nothing, no double rows */
    /* This pass reads the published index; only a later one needs a refresh. */
    InterlockedExchange(&g_refresh_pending, 0);

    long n = do_inject(0);
    resort_table();

    char summary[128], line[160];
    layer_summary(summary, sizeof summary);
    _snprintf_s(line, sizeof line, _TRUNCATE, "STRINGS: injected %s", summary);
    backend_log(line);
    return n;
}

static const sh_process_heap_api *g_heap_api;

/* An engine rebuild of its table (a language load as the editor or a map starts) sorts it and drops every row
 * this injector added, so a later top-level sort re-adds them first, in the process heap where the table lives;
 * when that heap cannot be selected on this thread, the next main-thread pass does it. */
static void reinject_in_sort(void **arr, uint32_t *count)
{
    sh_process_heap_scope heap;
    if (!hook_is_installed((void *)g_sort_orig) || !g_table_desc || !g_insert || !g_hash || !g_idstr_ctor) return;
    /* The native radix sort can call this detour again on a subrange at
     * the same base. Queuing another pass here would refresh forever. */
    if (InterlockedCompareExchange(&g_refresh_busy, 1, 0)) return;
    if (!g_heap_api || !sh_process_heap_enter(g_heap_api, &heap)) {
        InterlockedExchange(&g_refresh_busy, 0);
        sh_strids_request_refresh();
        return;
    }
    __try {
        __try { (void)do_inject(0); } __except (EXCEPTION_EXECUTE_HANDLER) { g_pass_failed = 1; }
        __try {
            uint32_t live = *(uint32_t *)((uint8_t *)g_table_desc + 8);
            void *live_arr = *(void **)g_table_desc;
            if (live_arr) *arr = live_arr;
            if (live) *count = live;
        } __except (EXCEPTION_EXECUTE_HANDLER) { /* keep the engine's arguments */ }
    } __finally {
        if (!sh_process_heap_leave(&heap)) backend_log("STRINGS: the game's heap selection could not be restored");
        InterlockedExchange(&g_refresh_busy, 0);
    }
}

/* Whether a sort orders the game's dictionary: its rows are the descriptor's live array. The engine passes a
 * stack comparator object as the first argument (dictionary parser VK 0x140280920, wrapper 0x140281d50), never
 * the descriptor, so the rows decide, not the context. */
static int sort_is_dictionary(const void *arr)
{
    __try {
        return arr != NULL && arr == *(void *const *)g_table_desc;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

/* Sort detour. Install normally injects first; a later top-level dictionary sort re-adds this injector's rows
 * (reinject_in_sort); recursive sorts and sorts of other lists pass through. */
static void sh_sort_detour(void *ctx, void *arr, uint32_t count, uint32_t radix)
{
    if (g_sort_orig == NULL) return;   /* defensive: never happens once installed */

    LONG depth = InterlockedIncrement(&g_in_sort);
    int dictionary = depth == 1 && g_table_desc && sort_is_dictionary(arr);
    if (dictionary && InterlockedCompareExchange(&g_injected, 0, 0) != 0)
        reinject_in_sort(&arr, &count);
    else if (dictionary && InterlockedCompareExchange(&g_injected, 1, 0) == 0) {
        /* This top-level sort won the latch: append now and let this native sort order the enlarged table. */
        char summary[128], line[160];
        InterlockedExchange(&g_refresh_pending, 0);   /* this pass reads the published index */
        (void)do_inject(0);
        layer_summary(summary, sizeof summary);
        _snprintf_s(line, sizeof line, _TRUNCATE, "STRINGS: injected %s", summary);
        backend_log(line);
        /* The table grew: re-read the live array and count (idList: +0 array, +8 num, +0xc capacity) so the sort
         * orders the full table, not the pre-inject count. */
        __try {
            uint32_t live = *(uint32_t *)((uint8_t *)g_table_desc + 8);
            void    *live_arr = *(void **)g_table_desc;
            if (live_arr) arr = live_arr;
            if (live)     count = live;
        } __except (EXCEPTION_EXECUTE_HANDLER) { /* keep the engine's args on any read fault */ }
    }

    g_sort_orig(ctx, arr, count, radix);
    if (dictionary) publish_labels();
    /* The sort returns void; work after the call clobbers EAX, which the caller does not consume. */
    InterlockedDecrement(&g_in_sort);
}

int sh_strids_install(void *sort_body_fn,
                      void *table_lea_fn, void *insert_fn, void *hash_fn, void *idstr_ctor_fn)
{
    char line[256];

    if (g_sort_orig != NULL) {
        if (hook_is_installed((void *)g_sort_orig)) return 1;
        if (!hook_unpatch((void *)g_sort_orig)) return 0;
        g_sort_orig = NULL;
        g_table_desc = NULL; g_insert = NULL; g_hash = NULL; g_idstr_ctor = NULL;
    }
    if (sort_body_fn == NULL) {
        backend_log("STRINGS: injector SKIPPED -- StridsSortBody not resolved");
        return 0;
    }
    if (table_lea_fn == NULL || insert_fn == NULL || hash_fn == NULL || idstr_ctor_fn == NULL) {
        _snprintf_s(line, sizeof line, _TRUNCATE,
            "STRINGS: injector SKIPPED -- missing engine fn (lea=%p insert=%p hash=%p ctor=%p)",
            table_lea_fn, insert_fn, hash_fn, idstr_ctor_fn);
        backend_log(line);
        return 0;
    }

    g_table_desc = (void *)sh_rip_slot((const uint8_t *)table_lea_fn, SH_RIP_RCX, SH_RIP_LEA);
    if (g_table_desc == NULL) {
        backend_log("STRINGS: injector SKIPPED -- could not decode the table-global LEA "
                    "(StridsTableLea layout shifted?)");
        return 0;
    }
    g_insert     = (insert_fn_t)insert_fn;
    g_hash       = (hash_fn_t)hash_fn;
    g_idstr_ctor = (idstr_ctor_fn_t)idstr_ctor_fn;

    void *tramp = hook_prepare(sort_body_fn, (void *)sh_sort_detour, SORT_STOLEN);
    if (tramp == NULL) {
        backend_log("STRINGS: injector FAIL -- could not prepare the original callback");
        g_table_desc = NULL; g_insert = NULL; g_hash = NULL; g_idstr_ctor = NULL;
        return 0;
    }
    g_sort_orig = (sort_fn_t)tramp;

    InterlockedExchange(&g_injected, 0);
    if (hook_commit(tramp) != B2_PATCH_OK) {
        InterlockedExchange(&g_injected, 1);
        if (hook_unpatch(tramp)) {
            g_sort_orig = NULL;
            g_table_desc = NULL; g_insert = NULL; g_hash = NULL; g_idstr_ctor = NULL;
        }
        backend_log("STRINGS: injector FAIL -- hook commit failed; pending restoration retains the original callback");
        return 0;
    }
    _snprintf_s(line, sizeof line, _TRUNCATE,
        "STRINGS: injector installed at %p (trampoline %p, stolen %d); table=%p",
        sort_body_fn, tramp, SORT_STOLEN, g_table_desc);
    backend_log(line);

    /* Built-in declarations can load at any time, so supply their text immediately. */
    inject_and_resort_once();
    return 1;
}

void sh_strids_set_process_heap(const sh_process_heap_api *api)
{
    g_heap_api = api;
}

static int strids_rearm(int scope_only)
{
    char summary[128], line[192];
    int ok;
    sh_process_heap_scope heap;
    if (!g_sort_orig || !hook_is_installed((void *)g_sort_orig) ||
        !g_table_desc || !g_insert || !g_hash || !g_idstr_ctor) return 0;
    if (InterlockedCompareExchange(&g_refresh_busy, 1, 0)) {
        sh_strids_request_refresh();
        return 0;
    }
    /* An append that grows the table allocates from the main thread's current heap (the list's resize asks for
     * heap -1), which in a map or the editor is the map heap, freed with the map while the game's string lookups
     * still read the table. Every runtime pass therefore runs in the process heap where the table lives, or not at all. */
    if (!g_heap_api || !sh_process_heap_enter(g_heap_api, &heap)) {
        InterlockedExchange(&g_refresh_busy, 0);
        sh_strids_request_refresh();   /* the next pass on the main thread runs it */
        backend_log("STRINGS: runtime refresh waits: the game's process heap could not be selected on this thread");
        return 0;
    }
    g_pass_failed = 0;
    __try {
        __try { do_inject(scope_only); }
        __except (EXCEPTION_EXECUTE_HANDLER) { g_pass_failed = 1; g_table_changed = 1; g_sorted = 0; }
        /* A pass that wrote to the table leaves it sorted, a partial one included; an unplanned pass changes nothing. */
        if (g_table_changed) {
            /* Updates and ordered compaction preserve the native hash order.
             * Appends and unsorted input always require the engine sort. */
            if (scope_only && g_sorted) publish_labels();
            else resort_table();
        }
        ok = !g_pass_failed;
    } __finally {
        if (!sh_process_heap_leave(&heap)) {
            ok = 0;
            backend_log("STRINGS: runtime refresh could not restore the game's heap selection");
        }
        InterlockedExchange(&g_refresh_busy, 0);
    }
    layer_summary(summary, sizeof summary);
    _snprintf_s(line, sizeof line, _TRUNCATE, "STRINGS: runtime refresh %s: %s",
                ok ? "complete" : "FAILED", summary);
    backend_log(line);
    return ok;
}

int sh_strids_rearm(void)
{
    return strids_rearm(0);
}

void sh_strids_request_refresh(void)
{
    InterlockedExchange(&g_refresh_pending, STRIDS_FULL);
}

int sh_strids_scope_check(void)
{
    size_t i;
    int changed = 0;
    AcquireSRWLockShared(&g_scoped_lock);
    for (i = 0; i < g_scoped_count && !changed; i++) {
        int own, named;
        strids_scope(g_scoped[i].hash, &own, &named);
        changed = own != g_scoped[i].own_live || named != g_scoped[i].named_live ||
                  (g_scoped[i].edits_live >= 0 &&
                   sh_modserve_bundle_edits_live(g_scoped[i].hash) != g_scoped[i].edits_live);
    }
    ReleaseSRWLockShared(&g_scoped_lock);
    /* A scope notification must never downgrade a pending index refresh. */
    if (changed) InterlockedCompareExchange(&g_refresh_pending, STRIDS_SCOPE, 0);
    return changed;
}

int sh_strids_refresh_pending(void)
{
    if (!InterlockedCompareExchange(&g_refresh_pending, 0, 0)) return -1;
    /* Before the first injection there is nothing to refresh; that injection reads the published index itself. */
    if (!InterlockedCompareExchange(&g_injected, 0, 0)) return -1;
    if (InterlockedCompareExchange(&g_refresh_busy, 0, 0)) return -1;
    LONG request = InterlockedExchange(&g_refresh_pending, 0);
    if (!request) return -1;
    int ok = strids_rearm(request == STRIDS_SCOPE);
    /* A failed append can follow successful edits. Reconcile those edits
     * even if the map returns to its previous scope before the next pass. */
    if (!ok && request == STRIDS_SCOPE) sh_strids_request_refresh();
    return ok;
}

#ifdef SH_STRIDS_TESTING
/* The table-global decode the install runs, for the image-backed test. */
void *sh_strids_test_decode_table_global(const uint8_t *table_lea_fn)
{
    return (void *)sh_rip_slot(table_lea_fn, SH_RIP_RCX, SH_RIP_LEA);
}

/* Bind doubles for the four native helpers and inspect the rows requested by
 * one injection pass.
 */
int sh_strids_test_inject(void *table_desc, void *insert, void *hash, void *idstr_ctor)
{
    size_t i;
    for (i = 0; i < g_owned_n; i++) {
        if (g_owned_rows[i].text) HeapFree(GetProcessHeap(), 0, g_owned_rows[i].text);
        free(g_owned_rows[i].id);
    }
    free(g_owned_rows); g_owned_rows = NULL; g_owned_capacity = 0;
    wants_free();
    free(g_injected_ids); g_injected_ids = NULL; g_injected_capacity = 0;
    g_owned_n = 0;
    g_pass_failed = 0;
    g_table_desc = table_desc;
    g_insert     = (insert_fn_t)insert;
    g_hash       = (hash_fn_t)hash;
    g_idstr_ctor = (idstr_ctor_fn_t)idstr_ctor;
    InterlockedExchange(&g_inject_count, 0);
    g_injected_n = 0;
    return (int)do_inject(0);
}

void sh_strids_test_set_sort(void *sort)
{
    g_sort_orig = (sort_fn_t)sort;
}

/* How the injector attributed each row this pass: the id, and its owner ("<baked>" for the baked
 * defaults, the salt for a bundle). Returns 0 past the end. */
int sh_strids_test_row(int index, const char **id_out, const char **owner_out)
{
    if (index < 0 || (size_t)index >= g_injected_n) return 0;
    if (id_out)    *id_out    = g_injected_ids[index].id;
    if (owner_out) *owner_out = strids_owner_name(g_injected_ids[index].owner);
    return 1;
}
#endif /* SH_STRIDS_TESTING */
