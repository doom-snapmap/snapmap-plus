/* entity_relink_test.c -- the rule of entity_relink.h (entity_relink_rule.c) against a model of the engine: pooled
 * resources on lists with levels, a purge that frees one level and reuses the slots, and editor entity blocks that
 * cache resource pointers and read their definitions only when told to. The model reproduces the fault (a block
 * left pointing at a freed slot, or at another resource that took the slot) and the test shows that every kind of
 * entity that names a resource inline is bound to its own resource again after each Play, in the map and in every
 * undo step, and that nothing is kept for a block that is gone. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "entity_relink.h"

static int g_checks, g_failed;
#define CHECK(x) do { g_checks++; if (!(x)) { g_failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

/* ---- the model's resources: a pool whose freed slots are the next ones handed out ---- */

#define RES_BYTES   0x40
#define RES_NAME    0x08
#define RES_LEVEL   0x28
#define POOL        96

static unsigned char g_pool[POOL][RES_BYTES];
static int g_live[POOL];
static int g_free_stack[POOL], g_free_n;
static int g_ever_freed[POOL];

typedef struct fake_list {
    unsigned char raw[0x30];        /* next +0x18, entries +0x20, count +0x28 */
    void *entries[POOL];
    int count;
} fake_list;

static fake_list g_materials, g_images, g_models;
static void *g_head;                /* the head slot: the first list's address */

static void list_sync(fake_list *l, fake_list *next)
{
    void *n = next, *e = l->entries;
    memcpy(l->raw + 0x18, &n, sizeof n);
    memcpy(l->raw + 0x20, &e, sizeof e);
    memcpy(l->raw + 0x28, &l->count, sizeof l->count);
}

static void lists_sync(void)
{
    list_sync(&g_materials, &g_images);
    list_sync(&g_images, &g_models);
    list_sync(&g_models, NULL);
    g_head = &g_materials;
}

static void world_reset(void)
{
    int i;
    memset(g_pool, 0, sizeof g_pool);
    memset(g_live, 0, sizeof g_live);
    memset(g_ever_freed, 0, sizeof g_ever_freed);
    memset(&g_materials, 0, sizeof g_materials);
    memset(&g_images, 0, sizeof g_images);
    memset(&g_models, 0, sizeof g_models);
    g_free_n = 0;
    for (i = POOL - 1; i >= 0; i--) g_free_stack[g_free_n++] = i;
    lists_sync();
}

static int res_slot(const void *res)
{
    const unsigned char *p = (const unsigned char *)res;
    if (p < g_pool[0] || p >= g_pool[0] + sizeof g_pool || (size_t)(p - g_pool[0]) % RES_BYTES) return -1;
    return (int)((size_t)(p - g_pool[0]) / RES_BYTES);
}

static const char *res_name(const void *res)
{
    const char *name;
    memcpy(&name, (const unsigned char *)res + RES_NAME, sizeof name);
    return name;
}

/* The resource of that name on the list, loaded at the level when the list does not hold it (DeclFind). */
static void *res_get(fake_list *l, const char *name, unsigned level)
{
    int i, slot;
    unsigned char *res;
    for (i = 0; i < l->count; i++)
        if (!strcmp(res_name(l->entries[i]), name)) return l->entries[i];
    if (!g_free_n || l->count == POOL) { printf("FAIL the model's pool is full\n"); exit(2); }
    slot = g_free_stack[--g_free_n];
    res = g_pool[slot];
    memset(res, 0, RES_BYTES);
    memcpy(res + RES_NAME, &name, sizeof name);
    memcpy(res + RES_LEVEL, &level, sizeof level);
    g_live[slot] = 1;
    l->entries[l->count++] = res;
    lists_sync();
    return res;
}

/* The engine's purge: every resource of a masked level leaves its list and its slot is poisoned and reusable. */
static unsigned engine_purge(unsigned mask)
{
    fake_list *lists[3] = { &g_materials, &g_images, &g_models };
    unsigned freed = 0;
    int k, i;
    for (k = 0; k < 3; k++) {
        fake_list *l = lists[k];
        int kept = 0;
        for (i = 0; i < l->count; i++) {
            unsigned level;
            int slot = res_slot(l->entries[i]);
            memcpy(&level, (unsigned char *)l->entries[i] + RES_LEVEL, sizeof level);
            if (!(level & mask)) { l->entries[kept++] = l->entries[i]; continue; }
            memset(g_pool[slot], 0xDD, RES_BYTES);
            g_live[slot] = 0;
            g_ever_freed[slot] = 1;
            g_free_stack[g_free_n++] = slot;
            freed++;
        }
        l->count = kept;
    }
    lists_sync();
    return freed;
}

/* A live resource of that name: what a block must point at. */
static int res_is(const void *res, const char *name)
{
    int slot = res_slot(res);
    return slot >= 0 && g_live[slot] && !strcmp(res_name(res), name);
}

/* ---- the model's entity blocks ---- */

#define BLOCK_BYTES     (SH_RELINK_EDIT_OFF + SH_RELINK_EDIT_BYTES)
#define SE_MODEL_OFF    0x330       /* any other cached pointer field: the rule reads every qword of the block */
#define SE_DECAL_OFF    0x408
#define SE_INSTANCE_OFF 0x1c8       /* a decal's instance material */
#define PARM_VALUE_OFF  0x10

typedef struct fake_def {
    const char *custom;             /* customMaterial */
    const char *model;              /* a model resource of the map's level cached in the block */
    const char *stock_model;        /* a permanent model */
    const char *decal;              /* a projected decal's material */
    const char *vm_image;           /* Virtual Mapping: an image reached only through the parm list */
    const char *stock_material;     /* a permanent material in the custom slot */
} fake_def;

static int g_refreshes, g_refresh_saw_freed;

static void *se_of(void *block) { return (unsigned char *)block + SH_RELINK_EDIT_OFF; }
static void *se_ptr(void *block, size_t off)
{
    void *p;
    memcpy(&p, (unsigned char *)se_of(block) + off, sizeof p);
    return p;
}
static void se_set(void *block, size_t off, const void *p) { memcpy((unsigned char *)se_of(block) + off, &p, sizeof p); }

/* GridRefreshEntityFromDef: every cached pointer is resolved from the definition again. It releases the custom
 * material it held, so a freed one there is the fault the caller must have cleared. */
static void block_refresh(void *block)
{
    const fake_def *d = (const fake_def *)se_ptr(block, 0);
    void *held = se_ptr(block, SH_RELINK_CUSTOM_MATERIAL_OFF), *parms = se_ptr(block, SH_RELINK_PARMS_OFF);
    int count = 0;
    g_refreshes++;
    if (held && (res_slot(held) < 0 || !g_live[res_slot(held)])) g_refresh_saw_freed++;
    se_set(block, SH_RELINK_CUSTOM_MATERIAL_OFF, d->custom ? res_get(&g_materials, d->custom, 1)
           : d->stock_material ? res_get(&g_materials, d->stock_material, 4) : NULL);
    se_set(block, SE_MODEL_OFF, d->model ? res_get(&g_models, d->model, 1)
           : d->stock_model ? res_get(&g_models, d->stock_model, 4) : NULL);
    se_set(block, SE_DECAL_OFF, d->decal ? res_get(&g_materials, d->decal, 1) : NULL);
    se_set(block, SE_INSTANCE_OFF, d->decal ? res_get(&g_materials, d->decal, 1) : NULL);
    free(parms);
    parms = NULL;
    if (d->vm_image) {
        void *image = res_get(&g_images, d->vm_image, 1);
        count = 3;
        parms = calloc((size_t)count, SH_RELINK_PARM_STRIDE);
        memcpy((unsigned char *)parms + SH_RELINK_PARM_STRIDE + PARM_VALUE_OFF, &image, sizeof image);
    }
    se_set(block, SH_RELINK_PARMS_OFF, parms);
    memcpy((unsigned char *)se_of(block) + SH_RELINK_PARMS_COUNT_OFF, &count, sizeof count);
}

static void *block_new(const fake_def *d)
{
    void *block = calloc(1, BLOCK_BYTES);
    se_set(block, 0, d);
    block_refresh(block);
    return block;
}

/* An undo step's own version of an entity: a copy of the block with its own parm list (EntityDeshare). */
static void *block_clone(void *from)
{
    void *block = calloc(1, BLOCK_BYTES), *parms = se_ptr(from, SH_RELINK_PARMS_OFF);
    int count;
    memcpy(block, from, BLOCK_BYTES);
    memcpy(&count, (unsigned char *)se_of(from) + SH_RELINK_PARMS_COUNT_OFF, sizeof count);
    if (parms) {
        void *copy = malloc((size_t)count * SH_RELINK_PARM_STRIDE);
        memcpy(copy, parms, (size_t)count * SH_RELINK_PARM_STRIDE);
        se_set(block, SH_RELINK_PARMS_OFF, copy);
    }
    return block;
}

static void block_free(void *block)
{
    free(se_ptr(block, SH_RELINK_PARMS_OFF));
    free(block);
}

/* Every pointer the block caches is the live resource its definition names. */
static int block_intact(void *block)
{
    const fake_def *d = (const fake_def *)se_ptr(block, 0);
    void *parms = se_ptr(block, SH_RELINK_PARMS_OFF), *image = NULL;
    if (d->custom && !res_is(se_ptr(block, SH_RELINK_CUSTOM_MATERIAL_OFF), d->custom)) return 0;
    if (d->stock_material && !res_is(se_ptr(block, SH_RELINK_CUSTOM_MATERIAL_OFF), d->stock_material)) return 0;
    if (d->model && !res_is(se_ptr(block, SE_MODEL_OFF), d->model)) return 0;
    if (d->stock_model && !res_is(se_ptr(block, SE_MODEL_OFF), d->stock_model)) return 0;
    if (d->decal && (!res_is(se_ptr(block, SE_DECAL_OFF), d->decal) ||
                     !res_is(se_ptr(block, SE_INSTANCE_OFF), d->decal))) return 0;
    if (d->vm_image) {
        if (!parms) return 0;
        memcpy(&image, (unsigned char *)parms + SH_RELINK_PARM_STRIDE + PARM_VALUE_OFF, sizeof image);
        if (!res_is(image, d->vm_image)) return 0;
    }
    return 1;
}

/* ---- the model's editor: the open map's table and the tables of its undo steps ---- */

#define TABLE_CAP 16
#define STEPS_CAP 8

static void *g_map[TABLE_CAP];
static uint32_t g_map_count;
static void *g_step[STEPS_CAP][TABLE_CAP];
static uint32_t g_step_count[STEPS_CAP];
static int g_steps, g_map_open;

/* sh_apply_engine_entity_tables: the map's table, then each undo step's. */
static int editor_blocks(sh_relink_set *blocks)
{
    int i, tables = 0;
    memset(blocks, 0, sizeof *blocks);
    if (g_map_open) {
        (void)sh_relink_blocks_add(blocks, g_map, g_map_count);
        tables = 1;
        for (i = 0; i < g_steps; i++, tables++) (void)sh_relink_blocks_add(blocks, g_step[i], g_step_count[i]);
    }
    sh_relink_set_seal(blocks);
    return tables;
}

static sh_relink_pending g_pending;
static CRITICAL_SECTION g_cs;
static void *g_lock = &g_cs;

/* The purge detour: note, then the engine's purge. Returns how many blocks the note named. */
static unsigned play_purge(unsigned mask, unsigned *freed_count)
{
    sh_relink_set blocks, freed;
    unsigned noted = 0;
    if (editor_blocks(&blocks) && blocks.n) {
        memset(&freed, 0, sizeof freed);
        CHECK(sh_relink_collect(&g_head, &g_lock, mask, &freed));
        noted = sh_relink_note_blocks(&g_pending, &freed, &blocks);
        sh_relink_set_free(&freed);
    }
    sh_relink_set_free(&blocks);
    mask = engine_purge(mask);
    if (freed_count) *freed_count = mask;
    return noted;
}

typedef struct relinked { void *block[64]; int custom[64]; int n; } relinked;

static void relink_one(void *block, int custom_freed, void *context)
{
    relinked *r = (relinked *)context;
    if (r->n < 64) { r->block[r->n] = block; r->custom[r->n] = custom_freed; }
    r->n++;
    /* sh_apply_engine_relink_block: a freed custom material is cleared before the definition is read. */
    if (custom_freed) se_set(block, SH_RELINK_CUSTOM_MATERIAL_OFF, NULL);
    block_refresh(block);
}

/* The activation detour. */
static unsigned editor_activate(relinked *r, unsigned *gone)
{
    sh_relink_set blocks;
    unsigned done;
    memset(r, 0, sizeof *r);
    (void)editor_blocks(&blocks);
    done = sh_relink_drain(&g_pending, &blocks, relink_one, r, gone);
    sh_relink_set_free(&blocks);
    return done;
}

static int relinked_has(const relinked *r, const void *block, int custom)
{
    int i;
    for (i = 0; i < r->n && i < 64; i++)
        if (r->block[i] == block) return r->custom[i] == custom;
    return 0;
}

/* ---- tests ---- */

static void test_set(void)
{
    sh_relink_set s;
    memset(&s, 0, sizeof s);
    CHECK(!sh_relink_set_has(&s, 0x1000));              /* unsealed: nothing is in it */
    CHECK(sh_relink_set_add(&s, 0x3000) && sh_relink_set_add(&s, 0x1000) && sh_relink_set_add(&s, 0x3000));
    CHECK(!sh_relink_set_add(&s, 0));
    CHECK(!sh_relink_set_has(&s, 0x1000));
    sh_relink_set_seal(&s);
    CHECK(s.n == 2 && s.sealed);
    CHECK(sh_relink_set_has(&s, 0x1000) && sh_relink_set_has(&s, 0x3000));
    CHECK(!sh_relink_set_has(&s, 0x2000) && !sh_relink_set_has(&s, 0xfff) && !sh_relink_set_has(&s, 0x3001));
    CHECK(!sh_relink_set_has(&s, 0) && !sh_relink_set_has(NULL, 0x1000));
    CHECK(!sh_relink_set_add(&s, 0x5000));              /* sealed */
    sh_relink_set_free(&s);
    CHECK(!s.at && !s.n && !s.sealed);
    sh_relink_set_seal(&s);                             /* an empty sealed set holds nothing */
    CHECK(!sh_relink_set_has(&s, 0x1000));
    sh_relink_set_free(&s);
}

static void test_collect_levels(void)
{
    sh_relink_set s;
    void *l1, *l2, *l4, *l5;
    world_reset();
    l1 = res_get(&g_materials, "map/one", 1);
    l2 = res_get(&g_images, "session/two", 2);
    l4 = res_get(&g_models, "permanent/four", 4);
    l5 = res_get(&g_models, "both/five", 5);
    memset(&s, 0, sizeof s);
    CHECK(sh_relink_collect(&g_head, &g_lock, 1, &s) && s.sealed && s.n == 2);
    CHECK(sh_relink_set_has(&s, (uintptr_t)l1) && sh_relink_set_has(&s, (uintptr_t)l5));
    CHECK(!sh_relink_set_has(&s, (uintptr_t)l2) && !sh_relink_set_has(&s, (uintptr_t)l4));
    CHECK(g_cs.OwningThread == NULL);                   /* the list lock is released */
    sh_relink_set_free(&s);
    CHECK(sh_relink_collect(&g_head, NULL, 6, &s) && s.n == 3 && !sh_relink_set_has(&s, (uintptr_t)l1));
    sh_relink_set_free(&s);
    CHECK(!sh_relink_collect(NULL, NULL, 1, &s));
    /* A list chain that never ends stops at the cap and says so; what was read is still a sealed set. */
    {
        void *self = &g_models;
        memcpy(g_models.raw + 0x18, &self, sizeof self);
        CHECK(!sh_relink_collect(&g_head, &g_lock, 1, &s) && s.sealed && sh_relink_set_has(&s, (uintptr_t)l1));
        CHECK(g_cs.OwningThread == NULL);
        sh_relink_set_free(&s);
        lists_sync();
    }
    /* An unreadable list: no fault, and the walk reports that it was cut short. */
    {
        void *page = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_NOACCESS), *head = page;
        CHECK(page != NULL);
        CHECK(!sh_relink_collect(&head, &g_lock, 1, &s) && s.sealed && !s.n);
        CHECK(g_cs.OwningThread == NULL);
        sh_relink_set_free(&s);
        VirtualFree(page, 0, MEM_RELEASE);
    }
}

static const fake_def D_ACID  = { "textures/water/acid_pool", NULL, NULL, NULL, NULL, NULL };
static const fake_def D_PROP  = { "textures/effects/missions/titan/lava_flow", NULL, "models/stock/crate.lwo", NULL, NULL, NULL };
static const fake_def D_VM    = { NULL, NULL, "models/stock/plane.lwo", NULL, "textures/campaign/wall_a.tga", NULL };
static const fake_def D_DECAL = { NULL, NULL, NULL, "decals/campaign/blood_splat", NULL, NULL };
static const fake_def D_MODEL = { NULL, "models/campaign/bloodfalls.lwo", NULL, NULL, NULL, NULL };
static const fake_def D_STOCK = { NULL, NULL, "models/stock/crate.lwo", NULL, NULL, "textures/stock/metal" };
static const fake_def D_SLIME = { "textures/effects/misc/boneyard_slime", NULL, NULL, NULL, NULL, NULL };

enum { E_ACID = 1, E_PROP, E_VM, E_DECAL, E_MODEL, E_STOCK, E_UNBUILT, E_COUNT };

static void editor_open(void)
{
    static const fake_def *const defs[E_COUNT] = { NULL, &D_ACID, &D_PROP, &D_VM, &D_DECAL, &D_MODEL, &D_STOCK, NULL };
    int i;
    world_reset();
    memset(g_map, 0, sizeof g_map);
    memset(g_step, 0, sizeof g_step);
    memset(g_step_count, 0, sizeof g_step_count);
    g_steps = 0;
    g_refreshes = g_refresh_saw_freed = 0;
    for (i = 1; i < E_COUNT; i++)
        if (defs[i]) g_map[i] = block_new(defs[i]);
    /* An entry the editor reserved and never built: no definition row, whatever else its bytes say. */
    g_map[E_UNBUILT] = calloc(1, BLOCK_BYTES);
    se_set(g_map[E_UNBUILT], SH_RELINK_CUSTOM_MATERIAL_OFF, se_ptr(g_map[E_ACID], SH_RELINK_CUSTOM_MATERIAL_OFF));
    g_map_count = E_COUNT;
    g_map_open = 1;
}

static void editor_close(void)
{
    int s;
    uint32_t i, j;
    /* A block several tables share is freed once. */
    for (s = 0; s < g_steps; s++)
        for (i = 0; i < g_step_count[s]; i++) {
            void *b = g_step[s][i];
            int shared = 0, t;
            if (!b) continue;
            for (j = 0; j < g_map_count; j++) shared |= g_map[j] == b;
            for (t = 0; t < s; t++)
                for (j = 0; j < g_step_count[t]; j++) shared |= g_step[t][j] == b;
            if (!shared) block_free(b);
        }
    for (i = 0; i < g_map_count; i++)
        if (g_map[i]) block_free(g_map[i]);
    memset(g_map, 0, sizeof g_map);
    g_map_count = 0;
    g_steps = 0;
    g_map_open = 0;
}

/* One undo step: the map's table as it is, sharing every block. */
static int editor_snapshot(void)
{
    memcpy(g_step[g_steps], g_map, sizeof g_map);
    g_step_count[g_steps] = g_map_count;
    return g_steps++;
}

static int map_intact(void)
{
    int i, s, ok = 1;
    uint32_t j;
    for (i = 1; i < E_COUNT; i++)
        if (i != E_UNBUILT && g_map[i]) ok &= block_intact(g_map[i]);
    for (j = E_COUNT; j < g_map_count; j++)
        if (g_map[j]) ok &= block_intact(g_map[j]);
    for (s = 0; s < g_steps; s++)
        for (j = 1; j < g_step_count[s]; j++)
            if (g_step[s][j] && j != E_UNBUILT) ok &= block_intact(g_step[s][j]);
    return ok;
}

/* Which entities a purge of the map's level names, and with what. */
static void test_holds(void)
{
    sh_relink_set freed;
    int custom = -1;
    editor_open();
    memset(&freed, 0, sizeof freed);
    CHECK(sh_relink_collect(&g_head, &g_lock, 1, &freed));
    CHECK(sh_relink_entity_holds(&freed, g_map[E_ACID], &custom) && custom == 1);     /* inline customMaterial */
    CHECK(sh_relink_entity_holds(&freed, g_map[E_PROP], &custom) && custom == 1);     /* prop with a custom material */
    CHECK(sh_relink_entity_holds(&freed, g_map[E_VM], &custom) && custom == 0);       /* only through the parm list */
    CHECK(sh_relink_entity_holds(&freed, g_map[E_DECAL], &custom) && custom == 0);    /* projected decal */
    CHECK(sh_relink_entity_holds(&freed, g_map[E_MODEL], &custom) && custom == 0);    /* custom model */
    CHECK(!sh_relink_entity_holds(&freed, g_map[E_STOCK], &custom) && custom == 0);   /* permanent resources only */
    CHECK(!sh_relink_entity_holds(&freed, g_map[E_UNBUILT], &custom) && custom == 0); /* never built */
    CHECK(sh_relink_entity_holds(&freed, g_map[E_ACID], NULL));
    CHECK(!sh_relink_entity_holds(&freed, NULL, &custom) && !sh_relink_entity_holds(NULL, g_map[E_ACID], &custom));
    /* A parm count past the cap or below one is not followed. */
    {
        void *b = block_clone(g_map[E_VM]);
        int bad = SH_RELINK_PARM_CAP + 1;
        memcpy((unsigned char *)se_of(b) + SH_RELINK_PARMS_COUNT_OFF, &bad, sizeof bad);
        CHECK(!sh_relink_entity_holds(&freed, b, NULL));
        bad = -3;
        memcpy((unsigned char *)se_of(b) + SH_RELINK_PARMS_COUNT_OFF, &bad, sizeof bad);
        CHECK(!sh_relink_entity_holds(&freed, b, NULL));
        bad = 3;
        memcpy((unsigned char *)se_of(b) + SH_RELINK_PARMS_COUNT_OFF, &bad, sizeof bad);
        CHECK(sh_relink_entity_holds(&freed, b, NULL));
        block_free(b);
    }
    /* A block or a parm list that cannot be read is not named, and nothing faults. */
    {
        void *page = VirtualAlloc(NULL, 8192, MEM_COMMIT | MEM_RESERVE, PAGE_NOACCESS);
        void *b = block_clone(g_map[E_VM]), *own = se_ptr(b, SH_RELINK_PARMS_OFF);
        CHECK(page != NULL);
        CHECK(!sh_relink_entity_holds(&freed, page, &custom) && custom == 0);
        se_set(b, SH_RELINK_PARMS_OFF, page);
        CHECK(!sh_relink_entity_holds(&freed, b, NULL));
        se_set(b, SH_RELINK_PARMS_OFF, own);
        block_free(b);
        VirtualFree(page, 0, MEM_RELEASE);
    }
    /* With the permanent level in the mask the stock entity is named too. */
    sh_relink_set_free(&freed);
    CHECK(sh_relink_collect(&g_head, &g_lock, 4, &freed));
    CHECK(sh_relink_entity_holds(&freed, g_map[E_STOCK], &custom) && custom == 1);
    CHECK(!sh_relink_entity_holds(&freed, g_map[E_ACID], &custom));
    sh_relink_set_free(&freed);
    editor_close();
}

static void test_tables(void)
{
    sh_relink_set blocks;
    void *table[4] = { NULL, (void *)0x1000, NULL, (void *)0x2000 };
    void *page = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_NOACCESS);
    memset(&blocks, 0, sizeof blocks);
    CHECK(page != NULL);
    CHECK(sh_relink_blocks_add(&blocks, table, 4) == 2);
    CHECK(sh_relink_blocks_add(&blocks, table, 4) == 2);                   /* a second table sharing both */
    CHECK(sh_relink_blocks_add(&blocks, table, 0) == 0 && sh_relink_blocks_add(&blocks, NULL, 4) == 0);
    CHECK(sh_relink_blocks_add(&blocks, table, SH_RELINK_TABLE_CAP + 1) == 0);
    CHECK(sh_relink_blocks_add(&blocks, (void *const *)page, 4) == 0);     /* an unreadable table */
    VirtualFree(page, 0, MEM_RELEASE);
    sh_relink_set_seal(&blocks);
    CHECK(blocks.n == 2 && sh_relink_set_has(&blocks, 0x1000) && sh_relink_set_has(&blocks, 0x2000));
    CHECK(sh_relink_blocks_add(&blocks, table, 4) == 0);                   /* sealed */
    sh_relink_set_free(&blocks);
}

/* The fault itself, with nothing answering the purge: the blocks keep pointing at freed slots, and a resource
 * loaded afterwards takes a slot a block still points at. */
static void test_fault_without_relink(void)
{
    static const char *const browse[] = { "textures/other/a", "textures/other/b", "textures/other/c", "textures/other/d",
                                          "textures/other/e", "textures/other/f", "textures/other/g", "textures/other/h" };
    void *stale, *other = NULL;
    int i;
    editor_open();
    CHECK(map_intact());
    stale = se_ptr(g_map[E_ACID], SH_RELINK_CUSTOM_MATERIAL_OFF);
    (void)engine_purge(1);
    CHECK(!block_intact(g_map[E_ACID]) && !block_intact(g_map[E_PROP]) && !block_intact(g_map[E_VM]));
    CHECK(!block_intact(g_map[E_DECAL]) && !block_intact(g_map[E_MODEL]) && block_intact(g_map[E_STOCK]));
    /* Browsing the Assets tab loads other materials into the freed slots. */
    for (i = 0; i < 8 && other != stale; i++) other = res_get(&g_materials, browse[i], 1);
    CHECK(other == stale);
    CHECK(se_ptr(g_map[E_ACID], SH_RELINK_CUSTOM_MATERIAL_OFF) == other);  /* the "unrelated texture" */
    CHECK(strcmp(res_name(other), D_ACID.custom) != 0);
    sh_relink_pending_clear(&g_pending);
    editor_close();
}

static void test_play_cycles(void)
{
    relinked r;
    unsigned noted, done, gone = 99, freed = 0;
    void *clone, *history_only;
    int step0, step1, cycle, reused = 0, i;

    editor_open();
    step0 = editor_snapshot();                          /* shares every block with the map */
    step1 = editor_snapshot();
    /* The author edits two entities: each undo step past the edit keeps its own version of the block. */
    clone = block_clone(g_map[E_ACID]);
    g_step[step0][E_ACID] = clone;
    history_only = block_clone(g_map[E_VM]);
    g_step[step1][E_VM] = history_only;
    CHECK(map_intact());

    for (cycle = 0; cycle < 3; cycle++) {
        g_refreshes = g_refresh_saw_freed = 0;
        noted = play_purge(1, &freed);
        /* The five entities of the map that hold the map's level, and the two versions only the history holds. */
        CHECK(noted == (unsigned)(7 + cycle) && g_pending.n == noted && freed >= 5);
        CHECK(!map_intact());
        /* Play loads its own resources into the freed slots and leaving it purges again before the editor is
         * active: the blocks point at what this purge frees too, and nothing is named twice. */
        (void)res_get(&g_materials, "play/hud", 1);
        (void)res_get(&g_images, "play/sky", 1);
        (void)res_get(&g_models, "play/imp", 1);
        CHECK(play_purge(1, NULL) > 0);
        CHECK(g_pending.n == noted);
        done = editor_activate(&r, &gone);
        CHECK(done == noted && gone == 0 && r.n == (int)noted && g_pending.n == 0);
        CHECK(g_refreshes == (int)noted && g_refresh_saw_freed == 0);
        CHECK(relinked_has(&r, g_map[E_ACID], 1) && relinked_has(&r, g_map[E_PROP], 1));
        CHECK(relinked_has(&r, g_map[E_VM], 0) && relinked_has(&r, g_map[E_DECAL], 0));
        CHECK(relinked_has(&r, g_map[E_MODEL], 0) && relinked_has(&r, clone, 1) && relinked_has(&r, history_only, 0));
        for (i = 0; i < r.n; i++) CHECK(r.block[i] != g_map[E_STOCK] && r.block[i] != g_map[E_UNBUILT]);
        CHECK(map_intact());
        /* Undo to the step that holds the other version of the acid slab: it is bound to the same material. */
        CHECK(se_ptr(clone, SH_RELINK_CUSTOM_MATERIAL_OFF) == se_ptr(g_map[E_ACID], SH_RELINK_CUSTOM_MATERIAL_OFF));
        reused += g_ever_freed[res_slot(se_ptr(g_map[E_ACID], SH_RELINK_CUSTOM_MATERIAL_OFF))];
        /* A second activation with no purge between has nothing to do. */
        CHECK(editor_activate(&r, &gone) == 0 && r.n == 0 && gone == 0);
        /* Between Plays the author loads other materials and places another campaign slab: slots are taken in a
         * different order each time. */
        (void)res_get(&g_materials, cycle ? "textures/browse/two" : "textures/browse/one", 1);
        if (g_map_count < TABLE_CAP) g_map[g_map_count++] = block_new(&D_SLIME);
        CHECK(map_intact());
    }
    CHECK(reused > 0);                                   /* the model did hand freed slots out again */
    editor_close();
    sh_relink_pending_clear(&g_pending);
}

/* A block named by the purge and gone before the editor is active is dropped without being touched: a deleted
 * entity's block, the block of an undo step the history dropped, every block of a map that was closed. */
static void test_gone_blocks(void)
{
    relinked r;
    unsigned noted, done, gone = 0;
    void *clone, *dropped;
    int step0;

    editor_open();
    step0 = editor_snapshot();
    clone = block_clone(g_map[E_ACID]);
    g_step[step0][E_ACID] = clone;
    noted = play_purge(1, NULL);
    CHECK(noted == 6);
    /* The history drops its step (its own block goes), and the decal's entry leaves the map. */
    g_steps = 0;
    block_free(clone);
    dropped = g_map[E_DECAL];
    g_map[E_DECAL] = NULL;
    g_refreshes = 0;
    done = editor_activate(&r, &gone);
    CHECK(done == 4 && gone == 2 && g_refreshes == 4 && g_pending.n == 0);
    CHECK(!relinked_has(&r, clone, 1) && !relinked_has(&r, clone, 0) && !relinked_has(&r, dropped, 0));
    CHECK(block_intact(g_map[E_ACID]) && block_intact(g_map[E_PROP]) && block_intact(g_map[E_VM]));
    CHECK(block_intact(g_map[E_MODEL]));
    block_free(dropped);

    /* Map close: the purge named the blocks, the map went, and another map is open when the editor is active.
     * Nothing of the closed map is read, and the new map's blocks are not re-read for it. */
    noted = play_purge(1, NULL);
    CHECK(noted == 4 && g_pending.n == 4);
    editor_close();
    g_refreshes = 0;
    done = editor_activate(&r, &gone);
    CHECK(done == 0 && gone == 4 && g_refreshes == 0 && g_pending.n == 0 && r.n == 0);
    editor_open();
    g_refreshes = 0;
    CHECK(editor_activate(&r, &gone) == 0 && g_refreshes == 0);
    CHECK(map_intact());
    /* A purge with no map in the editor names nothing. */
    editor_close();
    CHECK(play_purge(1, NULL) == 0 && g_pending.n == 0);
    sh_relink_pending_free(&g_pending);
    CHECK(!g_pending.row && !g_pending.n);
}

static void test_pending(void)
{
    sh_relink_pending p;
    sh_relink_set blocks;
    relinked r;
    unsigned gone = 7;
    memset(&p, 0, sizeof p);
    memset(&r, 0, sizeof r);
    CHECK(!sh_relink_pending_note(&p, 0, 1) && !sh_relink_pending_note(NULL, 0x1000, 0));
    CHECK(sh_relink_pending_note(&p, 0x1000, 0) && sh_relink_pending_note(&p, 0x2000, 1) && p.n == 2);
    /* Named again: one row, and a freed custom material stays recorded. */
    CHECK(sh_relink_pending_note(&p, 0x1000, 1) && sh_relink_pending_note(&p, 0x2000, 0) && p.n == 2);
    CHECK(p.row[0].custom_freed == 1 && p.row[1].custom_freed == 1);
    /* No reachable set at all drops every row. */
    CHECK(sh_relink_drain(&p, NULL, NULL, NULL, &gone) == 0 && gone == 2 && p.n == 0);
    memset(&blocks, 0, sizeof blocks);
    sh_relink_set_seal(&blocks);
    CHECK(sh_relink_drain(&p, &blocks, NULL, NULL, &gone) == 0 && gone == 0);
    CHECK(sh_relink_drain(NULL, &blocks, NULL, NULL, &gone) == 0 && gone == 0);
    CHECK(sh_relink_note_blocks(&p, &blocks, &blocks) == 0 && sh_relink_note_blocks(&p, NULL, &blocks) == 0);
    sh_relink_set_free(&blocks);
    sh_relink_pending_free(&p);
}

int main(void)
{
    InitializeCriticalSection(&g_cs);
    test_set();
    test_collect_levels();
    test_tables();
    test_holds();
    test_fault_without_relink();
    test_play_cycles();
    test_gone_blocks();
    test_pending();
    DeleteCriticalSection(&g_cs);
    printf("entity_relink_test: %d checks, %d failed\n", g_checks, g_failed);
    printf(g_failed ? "entity_relink_test: FAIL\n" : "entity_relink_test: PASS\n");
    return g_failed ? 1 : 0;
}
