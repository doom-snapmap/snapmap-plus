#include <windows.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "snapmap_plus_iface.h"

SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, config_get_json) == 0x110);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, config_set_json) == 0x118);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, manipulation_in_progress) == 0x120);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, get_preview) == 0x128);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, request_preview) == 0x130);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, list_assets) == 0x138);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, material_rect) == 0x140);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, sound_preview) == 0x148);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, sound_session) == 0x150);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, request_prefab_mesh) == 0x158);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, get_prefab_mesh) == 0x160);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, resolve_prefab_defaults) == 0x168);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, rawmap_status) == 0x170);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, rawmap_configure) == 0x178);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, rawmap_load_now) == 0x180);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, navmesh_view) == 0x188);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, run_on_main) == 0x190);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, delete_entities) == 0x198);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, prefab_grab_status) == 0x1A0);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, module_prefab) == 0x1A8);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, budget) == 0x1B0);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, mods) == 0x1B8);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, prefab_watch) == 0x1C0);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, features_off) == 0x1C8);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, preview_failure) == 0x1D0);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, sound_refusal) == 0x1D8);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, free_text) == 0x1E0);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, settings) == 0x1E8);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, assets) == 0x1F0);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, sound_params) == 0x1F8);
SH_STATIC_ASSERT(offsetof(sh_iface_vtbl, preview_event) == 0x200);
SH_STATIC_ASSERT(sizeof(sh_iface_vtbl) == 0x208);
SH_STATIC_ASSERT(sizeof(sh_prefab_watch) == 24);
SH_STATIC_ASSERT(sizeof(sh_prefab_grab_info) == 16);
SH_STATIC_ASSERT(sizeof(sh_delete_result) == 40);
SH_STATIC_ASSERT(offsetof(sh_iface, sub) == 0x58);
SH_STATIC_ASSERT(sizeof(sh_iface) == 0x60);

static int stub_get(sh_iface *self, const char *key, char **out_json, unsigned int *out_flags)
{
    (void)self;
    (void)key;
    if (out_flags) *out_flags = SH_CONFIG_STATUS_REPAIRED;
    *out_json = sh_iface_text("\"dark\"");
    return 6;
}

static int stub_delete(sh_iface *self, const int *ids, int count, sh_delete_result *out)
{
    (void)self; (void)ids;
    if (out) { memset(out, 0, sizeof *out); out->status = SH_DELETE_DISPATCHED; out->released = count; }
    return SH_DELETE_DISPATCHED;
}

static int stub_grab_status(sh_iface *self, sh_prefab_grab_info *out)
{
    (void)self;
    if (out) { out->status = 2; out->native_distance = -2.95e10f; out->distance = 128.0f; out->outside = 9.0f; }
    return 2;
}

static int stub_module_prefab(sh_iface *self, sh_module_prefab_call *call)
{
    (void)self;
    if (!call) return 0;
    if (call->op == SH_MODULE_PREFAB_STATE) { call->blueprint = 1; call->entity_mode = 0; return 1; }
    return -1;
}
static int stub_budget(sh_iface *self, sh_budget_call *call)
{
    (void)self;
    if (!call || call->op != SH_BUDGET_TABLE) return 0;
    call->generation = 4;
    call->out = sh_iface_text("{\"gen\":4}");
    return 1;
}
/* The Mods tab's document, of any length: 4 MiB of it here. */
#define STUB_DOC_BYTES (4u * 1024u * 1024u)
static int stub_mods(sh_iface *self, sh_mods_call *call)
{
    (void)self;
    if (!call || call->op != SH_MODS_FETCH) return 0;
    call->generation = 2;
    call->out = (char *)HeapAlloc(GetProcessHeap(), 0, STUB_DOC_BYTES + 1);
    if (!call->out) return 0;
    memset(call->out, 'm', STUB_DOC_BYTES);
    call->out[STUB_DOC_BYTES] = 0;
    return 1;
}
static int stub_prefab_watch(sh_iface *self, sh_prefab_watch *out)
{
    (void)self;
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    out->modules_selected = 2;
    out->held = SH_PREFAB_HELD_OBJECTS;
    out->place_seq = 5;
    out->place_result = SH_PREFAB_PLACE_STAGED;
    out->place_reason = sh_iface_text("the editor is not in Object mode");
    return 1;
}
/* A frontend must never read a slot the backend's vtable does not have. */
static int check_vtable_size_contract(sh_iface *iface)
{
    static sh_iface legacy;                     /* an older backend leaves +0x08 zero */
    static unsigned char old_vtbl[sizeof(sh_iface_vtbl)];
    memset(&legacy, 0, sizeof legacy);
    memset(old_vtbl, 0xCC, sizeof old_vtbl);    /* bytes past an old table are not callbacks */
    legacy.vtbl = (const sh_iface_vtbl *)(const void *)old_vtbl;
    if (sh_iface_vtbl_bytes(&legacy) != 0) return 0;
    if (SH_IFACE_HAS_SLOT(&legacy, delete_entities)) return 0;
    if (SH_IFACE_HAS_SLOT(&legacy, prefab_grab_status)) return 0;
    if (SH_IFACE_HAS_SLOT(&legacy, module_prefab)) return 0;
    if (SH_IFACE_HAS_SLOT(&legacy, budget)) return 0;
    if (SH_IFACE_HAS_SLOT(&legacy, mods)) return 0;
    if (SH_IFACE_HAS_SLOT(&legacy, prefab_watch)) return 0;
    if (SH_IFACE_HAS_SLOT(&legacy, run_on_main)) return 0;
    {
        /* A pre-compaction backend with the old "SHVT" marker is rejected even if its table is larger. */
        static sh_iface old_mark;
        uint32_t *cell = (uint32_t *)(void *)old_mark.mtx;
        memset(&old_mark, 0, sizeof old_mark);
        old_mark.vtbl = (const sh_iface_vtbl *)(const void *)old_vtbl;
        cell[0] = 0x53485654u; cell[1] = 0x3C0u;
        if (sh_iface_vtbl_bytes(&old_mark) != 0) return 0;
        if (SH_IFACE_HAS_SLOT(&old_mark, mods) || SH_IFACE_HAS_SLOT(&old_mark, free_text)) return 0;
    }
    {
        /* A mismatched compacted table size (shorter or longer) is refused across every slot. */
        static sh_iface wrong_size;
        uint32_t *cell = (uint32_t *)(void *)wrong_size.mtx;
        memset(&wrong_size, 0, sizeof wrong_size);
        wrong_size.vtbl = (const sh_iface_vtbl *)(const void *)old_vtbl;
        cell[0] = SH_IFACE_VTBL_MARK; cell[1] = (uint32_t)sizeof(sh_iface_vtbl) - 8u;
        if (SH_IFACE_HAS_SLOT(&wrong_size, mods) || SH_IFACE_HAS_SLOT(&wrong_size, sound_params)) return 0;
        if (sh_iface_vtbl_bytes(&wrong_size) == (uint32_t)sizeof(sh_iface_vtbl)) return 0;
        cell[1] = (uint32_t)sizeof(sh_iface_vtbl) + 8u;
        if (SH_IFACE_HAS_SLOT(&wrong_size, mods) || SH_IFACE_HAS_SLOT(&wrong_size, free_text)) return 0;
    }
    if (sh_iface_vtbl_bytes(NULL) != 0) return 0;
    if (sh_iface_vtbl_bytes(iface) != (uint32_t)sizeof(sh_iface_vtbl)) return 0;
    /* free_text is bound by sh_iface_create itself, before any engine slot. */
    if (!SH_IFACE_HAS_SLOT(iface, free_text)) return 0;
    return 1;
}

static int stub_set(sh_iface *self, const char *key, const char *value_json)
{
    (void)self;
    return key && value_json ? SH_CONFIG_SET_PERSISTED : SH_CONFIG_SET_REJECTED;
}

int main(void)
{
    sh_iface_config_slots slots;
    sh_iface_engine_slots engine_slots;
    sh_iface *iface;
    char *value = NULL;
    unsigned int flags = 0;

    memset(&slots, 0, sizeof(slots));
    slots.config_get_json = stub_get;
    slots.config_set_json = stub_set;

    iface = sh_iface_create();
    if (!iface || !iface->vtbl) {
        fprintf(stderr, "iface_config_test: interface creation failed\n");
        return 1;
    }
    sh_iface_bind_config_slots(&slots);
    memset(&engine_slots, 0, sizeof(engine_slots));
    sh_iface_bind_engine_slots(&engine_slots);
    if (iface->vtbl->config_get_json != stub_get ||
        iface->vtbl->config_set_json != stub_set) {
        fprintf(stderr, "iface_config_test: config callbacks were not preserved\n");
        return 1;
    }
    if (iface->vtbl->config_get_json(iface, "theme", &value, &flags) != 6 ||
        !value || strcmp(value, "\"dark\"") != 0 ||
        flags != SH_CONFIG_STATUS_REPAIRED) {
        fprintf(stderr, "iface_config_test: getter callback contract failed\n");
        return 1;
    }
    iface->vtbl->free_text(iface, value);
    iface->vtbl->free_text(iface, NULL);   /* nothing to release is fine */
    {
        /* The backend's text helpers: process-heap strings sized to what they hold. */
        char *a = sh_iface_textf("%s-%d", "slot", 39), *b = NULL;
        if (!a || strcmp(a, "slot-39") != 0 || !sh_iface_text_set(&b, "x") || !b || strcmp(b, "x") != 0 ||
            !sh_iface_text_set(&b, NULL) || b != NULL) {
            fprintf(stderr, "iface_config_test: owned text helpers failed\n");
            return 1;
        }
        iface->vtbl->free_text(iface, a);
    }
    if (iface->vtbl->config_set_json(iface, "theme", "\"light\"") !=
        SH_CONFIG_SET_PERSISTED) {
        fprintf(stderr, "iface_config_test: setter callback contract failed\n");
        return 1;
    }

    if (!check_vtable_size_contract(iface)) {
        fprintf(stderr, "iface_config_test: vtable size marker contract failed\n");
        return 1;
    }
    if (SH_IFACE_HAS_SLOT(iface, delete_entities)) {
        fprintf(stderr, "iface_config_test: unbound delete slot reported present\n");
        return 1;
    }
    engine_slots.delete_entities = stub_delete;
    sh_iface_bind_engine_slots(&engine_slots);
    {
        sh_delete_result r;
        int ids[2] = { 4, 5 };
        if (!SH_IFACE_HAS_SLOT(iface, delete_entities) ||
            iface->vtbl->delete_entities(iface, ids, 2, &r) != SH_DELETE_DISPATCHED ||
            r.released != 2) {
            fprintf(stderr, "iface_config_test: delete slot was not bound\n");
            return 1;
        }
    }

    if (SH_IFACE_HAS_SLOT(iface, prefab_grab_status)) {
        fprintf(stderr, "iface_config_test: unbound grab-status slot reported present\n");
        return 1;
    }
    engine_slots.prefab_grab_status = stub_grab_status;
    sh_iface_bind_engine_slots(&engine_slots);
    {
        sh_prefab_grab_info info;
        if (!SH_IFACE_HAS_SLOT(iface, prefab_grab_status) ||
            iface->vtbl->prefab_grab_status(iface, &info) != 2 || info.distance != 128.0f) {
            fprintf(stderr, "iface_config_test: grab-status slot was not bound\n");
            return 1;
        }
    }

    if (SH_IFACE_HAS_SLOT(iface, module_prefab)) {
        fprintf(stderr, "iface_config_test: unbound module-prefab slot reported present\n");
        return 1;
    }
    engine_slots.module_prefab = stub_module_prefab;
    sh_iface_bind_engine_slots(&engine_slots);
    {
        sh_module_prefab_call call;
        memset(&call, 0, sizeof call);
        call.op = SH_MODULE_PREFAB_STATE;
        if (!SH_IFACE_HAS_SLOT(iface, module_prefab) ||
            iface->vtbl->module_prefab(iface, &call) != 1 || call.blueprint != 1) {
            fprintf(stderr, "iface_config_test: module-prefab slot was not bound\n");
            return 1;
        }
    }

    if (SH_IFACE_HAS_SLOT(iface, budget)) {
        fprintf(stderr, "iface_config_test: unbound budget slot reported present\n");
        return 1;
    }
    engine_slots.budget = stub_budget;
    sh_iface_bind_engine_slots(&engine_slots);
    {
        sh_budget_call call;
        memset(&call, 0, sizeof call);
        call.op = SH_BUDGET_TABLE;
        if (!SH_IFACE_HAS_SLOT(iface, budget) || iface->vtbl->budget(iface, &call) != 1 || call.generation != 4 ||
            !call.out || strcmp(call.out, "{\"gen\":4}") != 0) {
            fprintf(stderr, "iface_config_test: budget slot was not bound\n");
            return 1;
        }
        iface->vtbl->free_text(iface, call.out);
    }

    if (SH_IFACE_HAS_SLOT(iface, mods)) {
        fprintf(stderr, "iface_config_test: unbound mods slot reported present\n");
        return 1;
    }
    engine_slots.mods = stub_mods;
    sh_iface_bind_engine_slots(&engine_slots);
    {
        sh_mods_call call;
        memset(&call, 0, sizeof call);
        call.op = SH_MODS_FETCH;
        if (!SH_IFACE_HAS_SLOT(iface, mods) || iface->vtbl->mods(iface, &call) != 1 || call.generation != 2 ||
            !call.out || strlen(call.out) != STUB_DOC_BYTES) {
            fprintf(stderr, "iface_config_test: mods slot did not carry its whole document\n");
            return 1;
        }
        iface->vtbl->free_text(iface, call.out);
    }

    if (SH_IFACE_HAS_SLOT(iface, prefab_watch)) {
        fprintf(stderr, "iface_config_test: unbound prefab_watch slot reported present\n");
        return 1;
    }
    engine_slots.prefab_watch = stub_prefab_watch;
    sh_iface_bind_engine_slots(&engine_slots);
    {
        sh_prefab_watch w;
        memset(&w, 0xCC, sizeof w);
        if (!SH_IFACE_HAS_SLOT(iface, prefab_watch) || iface->vtbl->prefab_watch(iface, &w) != 1 ||
            w.modules_selected != 2 || w.held != SH_PREFAB_HELD_OBJECTS || w.place_seq != 5 ||
            w.place_result != SH_PREFAB_PLACE_STAGED || !w.place_reason ||
            strcmp(w.place_reason, "the editor is not in Object mode") != 0) {
            fprintf(stderr, "iface_config_test: prefab_watch slot was not bound\n");
            return 1;
        }
    }

    puts("iface_config_test: OK");
    return 0;
}
