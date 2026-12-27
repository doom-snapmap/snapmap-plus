/* coop_model_sync_test.c -- unit test for dynamic co-op render-model hydration. */
#define SH_COOP_MODEL_SYNC_TESTING
#include "../src/backend/coop_model_sync.h"
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct fake_res {
    uint64_t pad;
    const char *name;
} fake_res;

static int g_on_model_calls;
static int g_set_model_calls;
static void *g_last_model;
static void *g_model_slot;
static char g_last_requested[256];
static fake_res g_md6_res = { 0, "zion/weapons/cyberdemon_burst_rocket.md6" };
static fake_res g_prt_res = { 0, "fx/weapons/muzzle_flash" };
static int g_fake_model_obj = 42;

static void **__fastcall fake_get_model(void *entity)
{
    (void)entity;
    return &g_model_slot;
}

static void __fastcall fake_on_model_changed(void *entity, void *model)
{
    (void)entity;
    g_on_model_calls++;
    g_last_model = model;
    g_model_slot = model;
}

static void __fastcall fake_set_model(void *entity, void *model, uint8_t force)
{
    (void)entity; (void)force;
    g_set_model_calls++;
    g_last_model = model;
    g_model_slot = model;
}

static void *__fastcall fake_find_md6(void *mgr, uint32_t res_id)
{
    (void)mgr;
    return res_id == 77u ? &g_md6_res : NULL;
}

static void *__fastcall fake_find_prt(void *mgr, uint32_t res_id)
{
    (void)mgr;
    return res_id == 88u ? &g_prt_res : NULL;
}

static void *__fastcall fake_find_model(void *game_local, const char *name, uint8_t load)
{
    (void)game_local;
    if (!load || !name || !name[0]) return NULL;
    strncpy_s(g_last_requested, sizeof g_last_requested, name, _TRUNCATE);
    return &g_fake_model_obj;
}

static void *g_fake_vt[64];

static int check(int cond, const char *label)
{
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", label);
        return 1;
    }
    return 0;
}

int main(void)
{
    static uint8_t ent[0xC00];
    uint8_t ser_read = 0;
    uint8_t ser_write = 1;
    uint32_t my_tid = GetCurrentThreadId();
    int bad = 0;
    int fake_game = 1;

    memset(g_fake_vt, 0, sizeof g_fake_vt);
    g_fake_vt[0xE0 / 8] = (void *)&fake_get_model;
    g_fake_vt[0x108 / 8] = (void *)&fake_on_model_changed;
    g_fake_vt[0x190 / 8] = (void *)&fake_set_model;

    /* 1. MD6 hydration on main thread during client read succeeds. */
    memset(ent, 0, sizeof ent);
    *(void ***)ent = g_fake_vt;
    ent[0x985] = 1;
    *(uint32_t *)(ent + 0x988) = 0xDu;
    *(uint32_t *)(ent + 0x98C) = 77u;
    g_on_model_calls = g_set_model_calls = 0;
    g_model_slot = g_last_model = NULL;
    g_last_requested[0] = '\0';
    bad += check(sh_coop_model_sync_recover_test(ent, &ser_read, my_tid, &fake_game,
                                                 &fake_game, fake_find_md6,
                                                 &fake_game, fake_find_prt,
                                                 fake_find_model) == 1,
                 "MD6 main-thread hydration returns 1");
    bad += check(strcmp((const char *)(ent + 0x990), g_md6_res.name) == 0,
                 "MD6 name copied into entity+0x990");
    bad += check(strcmp(g_last_requested, g_md6_res.name) == 0,
                 "FindOrLoadRenderModel called with MD6 name");
    bad += check(g_on_model_calls == 1 && g_model_slot == &g_fake_model_obj,
                 "OnModelChanged called and populated model slot");
    bad += check(g_set_model_calls == 0,
                 "SetRenderModel fallback skipped when OnModelChanged populated slot");

    /* 2. Particle hydration succeeds. */
    g_on_model_calls = 0;
    g_model_slot = NULL;
    *(uint32_t *)(ent + 0x988) = 0xEu;
    *(uint32_t *)(ent + 0x98C) = 88u;
    bad += check(sh_coop_model_sync_recover_test(ent, &ser_read, my_tid, &fake_game,
                                                 &fake_game, fake_find_md6,
                                                 &fake_game, fake_find_prt,
                                                 fake_find_model) == 1,
                 "PRT main-thread hydration returns 1");
    bad += check(strcmp((const char *)(ent + 0x990), g_prt_res.name) == 0,
                 "PRT name copied into entity+0x990");

    /* 3. Worker thread is refused (falls back to Error6). */
    g_on_model_calls = 0;
    g_model_slot = NULL;
    bad += check(sh_coop_model_sync_recover_test(ent, &ser_read, my_tid + 1u, &fake_game,
                                                 &fake_game, fake_find_md6,
                                                 &fake_game, fake_find_prt,
                                                 fake_find_model) == 0,
                 "worker thread refused");
    bad += check(g_on_model_calls == 0, "no model call on worker thread");

    /* 4. Server write is refused. */
    bad += check(sh_coop_model_sync_recover_test(ent, &ser_write, my_tid, &fake_game,
                                                 &fake_game, fake_find_md6,
                                                 &fake_game, fake_find_prt,
                                                 fake_find_model) == 0,
                 "server write refused");

    /* 5. Inline string model (type 0) hydrates directly. */
    g_on_model_calls = 0;
    g_model_slot = NULL;
    *(uint32_t *)(ent + 0x988) = 0u;
    strcpy_s((char *)(ent + 0x990), 256, "models/custom/crate.bmodel");
    bad += check(sh_coop_model_sync_recover_test(ent, &ser_read, my_tid, &fake_game,
                                                 &fake_game, fake_find_md6,
                                                 &fake_game, fake_find_prt,
                                                 fake_find_model) == 1,
                 "inline model string hydration returns 1");

    /* 6. Unresolved resource id returns 0 cleanly. */
    *(uint32_t *)(ent + 0x988) = 0xDu;
    *(uint32_t *)(ent + 0x98C) = 9999u;
    bad += check(sh_coop_model_sync_recover_test(ent, &ser_read, my_tid, &fake_game,
                                                 &fake_game, fake_find_md6,
                                                 &fake_game, fake_find_prt,
                                                 fake_find_model) == 0,
                 "unknown MD6 id returns 0");

    if (bad) return 1;
    printf("coop_model_sync_test: PASS (6/6)\n");
    return 0;
}
