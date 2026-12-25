/* Native Toybox placement can have an inherit before it has resolved decl text; built-in global filters (ids 0..55),
 * room-module SNAP_MODULE_AUTO_VIEW visual clutter, and unpartitioned free slots (-1) stay out just as DOOM's
 * EditorMapToJson strips them before SerializeToJson. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../src/backend/editor_placed_names.h"
#include "../src/backend/editor_undo.h"

#define TEST_SLOT_SHARED   (ENT_SERIALIZED_FIRST + 0u)
#define TEST_SLOT_PLACED   (ENT_SERIALIZED_FIRST + 1u)
#define TEST_SLOT_PREVIEW  (ENT_SERIALIZED_FIRST + 2u)
#define TEST_SLOT_VIEW     (ENT_SERIALIZED_FIRST + 3u)
#define TEST_SLOT_GAME     (ENT_SERIALIZED_FIRST + 4u)
#define TEST_SLOT_COUNT    (ENT_SERIALIZED_FIRST + 5u)

static const char *entity = "mods/s4msvbiz/interact_chaingun_pickup", *room = "maps/modules/mods/testroom/module.decl", *fx = "mods/testfx/glow";
static const char *world_model = "maps/game/sp/intro/intro/_combo/_world.bmodel";
static const char *view_light = "models/mapobjects/lights/bc_track_light.lwo";
static const char *view_dust = "env/misc/dust_motes_a";
static const char *filter_ent = "mods/filter/never_serialized";
static const char *module_door = "mods/testroom/door_frame";
static int entities, rooms, effects, worlds, view_lights, view_dusts, filters, doors, skies;

static void collect(void *ctx, const char *s)
{
    (void)ctx;
    entities += !strcmp(s, entity);
    rooms += !strcmp(s, room);
    effects += !strcmp(s, fx);
    skies += !strcmp(s, "mods/amber000/night");
    worlds += !strcmp(s, world_model);
    view_lights += !strcmp(s, view_light);
    view_dusts += !strcmp(s, view_dust);
    filters += !strcmp(s, filter_ent);
    doors += !strcmp(s, module_door);
}

int main(void)
{
    static uint8_t map[LM_INSTANCES_CNT_OFF + 8], stock[sizeof map], editor[ED_LIVE_MAP_OFF + 8], history[0x20];
    static uint8_t sedef_none[SEDEF_AUTO_OFF + 8], sedef_view[SEDEF_AUTO_OFF + 8], sedef_game[SEDEF_AUTO_OFF + 8];
    void *snapshots[] = { stock, map };
    uint8_t ent[ENT_DEFSUB_OFF + 8] = {0}, def[DEFSUB_INHERIT_OFF + 8] = {0};
    uint8_t filter_slot[ENT_DEFSUB_OFF + 8] = {0}, filter_def[DEFSUB_INHERIT_OFF + 8] = {0};
    uint8_t view_slot[ENT_DEFSUB_OFF + 8] = {0}, view_def[DEFSUB_INHERIT_OFF + 8] = {0};
    static char long_decl[18000];
    uint8_t record[MOD_STRIDE] = {0}, module[MOD_NAME_OFF + 8] = {0};
    void *entities_by_id[TEST_SLOT_COUNT] = {0};
    *(int32_t *)(sedef_none + SEDEF_AUTO_OFF) = 0;                     /* SNAP_MODULE_AUTO_NONE */
    *(int32_t *)(sedef_game + SEDEF_AUTO_OFF) = 2;                     /* SNAP_MODULE_AUTO_GAME */
    *(int32_t *)(sedef_view + SEDEF_AUTO_OFF) = SNAP_MODULE_AUTO_VIEW; /* 3: room visual clutter */

    /* Built-in global filter singletons occupy slots 0..55, and room modules populate SNAP_MODULE_AUTO_VIEW props
     * (like bc_track_light.lwo and env/misc/dust_motes_a on Template: Basic). Neither is serialized into map.decl. */
    *(void **)(filter_slot + ENT_VALID_OFF) = sedef_none;
    *(void **)(filter_slot + ENT_DEFSUB_OFF) = filter_def;
    *(const char **)(filter_def + DEFSUB_INHERIT_OFF) = filter_ent;
    entities_by_id[0] = filter_slot;
    entities_by_id[ENT_SERIALIZED_FIRST - 1u] = filter_slot;

    *(void **)(view_slot + ENT_VALID_OFF) = sedef_view;
    *(void **)(view_slot + ENT_DEFSUB_OFF) = view_def;
    *(const char **)(view_def + DEFSUB_INHERIT_OFF) = view_light;
    *(const char **)(view_def + DECL_BLOB_B_OFF) = "particle = \"env/misc/dust_motes_a\";";
    entities_by_id[TEST_SLOT_VIEW] = view_slot;

    entities_by_id[TEST_SLOT_PLACED] = ent;

    *(void **)(editor + ED_LIVE_MAP_OFF) = map;
    *(void **)(editor + SH_EDITOR_UNDO_LIST_OFF) = history;
    *(void ***)history = snapshots;
    *(int *)(history + SH_EDITOR_UNDO_COUNT_OFF) = 2;
    *(int *)(history + SH_EDITOR_UNDO_CAP_OFF) = 2;
    *(void ***)(history + SH_EDITOR_UNDO_CURSOR_OFF) = &snapshots[0];
    *(void **)(map + ARR_ENT_ARRAY_OFF) = entities_by_id;
    *(uint32_t *)(map + ARR_ENT_COUNT_OFF) = TEST_SLOT_COUNT;
    *(void **)(map + LM_MODTABLE_OFF) = record;
    *(int *)(map + LM_INSTANCES_CNT_OFF) = 1;
    *(void **)record = module;
    const char *decl[2] = {NULL, room};
    *(const char ***)module = decl;
    *(const char **)(module + MOD_NAME_OFF) = "module";
    assert(!strcmp(sh_editor_module_name(record, 0), "module"));
    assert(sh_editor_module_decl_name(record, 0) == room);
    record[0x30] = 1;
    *(void **)(ent + ENT_VALID_OFF) = sedef_none;
    *(void **)(ent + ENT_DEFSUB_OFF) = def;
    *(const char **)(def + DEFSUB_INHERIT_OFF) = entity;

    /* The live map contains the picker entity and room. Cursor changes and cancel leave the stock snapshot selected. */
    char preview[256];
    assert(sh_editor_preview_root(editor, preview, sizeof preview) && !strcmp(preview, entity));
    assert(!sh_editor_preview_root(editor, preview, 4));
    assert(sh_editor_placed_names(editor, collect, NULL) == 0 && entities == 0 && rooms == 0 &&
           view_lights == 0 && view_dusts == 0 && filters == 0);
    *(const char **)(def + DEFSUB_INHERIT_OFF) = fx;
    assert(sh_editor_placed_names(editor, collect, NULL) == 0 && effects == 0);
    *(void **)(editor + ED_LIVE_MAP_OFF) = stock;
    assert(!sh_editor_preview_root(editor, preview, sizeof preview));
    assert(sh_editor_placed_names(editor, collect, NULL) == 0 && entities == 0 && rooms == 0);

    /* Space commits this map, then the picker can immediately create and retype another preview. Built-in filter
     * slots 0..55 and SNAP_MODULE_AUTO_VIEW room props remain excluded. */
    *(const char **)(def + DEFSUB_INHERIT_OFF) = entity;
    *(void ***)(history + SH_EDITOR_UNDO_CURSOR_OFF) = &snapshots[1];
    assert(!sh_editor_preview_root(editor, preview, sizeof preview));
    assert(sh_editor_placed_names(editor, collect, NULL) == 1 && entities == 1 && rooms == 1 && !effects &&
           view_lights == 0 && view_dusts == 0 && filters == 0);
    *(void ***)(history + SH_EDITOR_UNDO_CURSOR_OFF) = &snapshots[0];  /* Undo */
    assert(sh_editor_placed_names(editor, collect, NULL) == 0 && entities == 1 && rooms == 1 &&
           view_lights == 0 && view_dusts == 0 && filters == 0);
    *(void ***)(history + SH_EDITOR_UNDO_CURSOR_OFF) = &snapshots[1];  /* Redo */
    *(const char **)(def + DECL_BLOB_B_OFF) = "effect = \"mods/testfx/glow\"; "
        "renderModelInfo = { customMaterial = \"mods/amber000/night\"; }";
    assert(sh_editor_placed_names(editor, collect, NULL) == 1 && entities == 2 && rooms == 2 && effects == 1 && skies == 1 &&
           view_lights == 0 && view_dusts == 0 && filters == 0);
    memset(long_decl, ' ', sizeof long_decl - 50);
    strcpy_s(long_decl + sizeof long_decl - 50, 50, "effect = \"mods/testfx/glow\";");
    *(const char **)(def + DECL_BLOB_B_OFF) = long_decl;
    assert(sh_editor_placed_names(editor, collect, NULL) == 1 && entities == 3 && rooms == 3 && effects == 2);

    /* Copy-on-write deshare on a committed entity slot in the live map is visible immediately, while an uncommitted
     * Toybox picker entity at a new or empty live slot stays excluded. */
    {
        uint8_t live_copy[LM_INSTANCES_CNT_OFF + 8] = {0};
        uint8_t deshared_ent[ENT_DEFSUB_OFF + 8] = {0}, deshared_def[DEFSUB_INHERIT_OFF + 8] = {0};
        uint8_t preview_ent[ENT_DEFSUB_OFF + 8] = {0}, preview_def[DEFSUB_INHERIT_OFF + 8] = {0};
        void *live_entities[TEST_SLOT_COUNT] = {0};
        *(void **)(deshared_ent + ENT_VALID_OFF) = sedef_none;
        *(void **)(deshared_ent + ENT_DEFSUB_OFF) = deshared_def;
        *(const char **)(deshared_def + DEFSUB_INHERIT_OFF) = entity;
        *(const char **)(deshared_def + DECL_BLOB_B_OFF) = "model = \"maps/game/sp/intro/intro/_combo/_world.bmodel\";";
        *(void **)(preview_ent + ENT_VALID_OFF) = sedef_none;
        *(void **)(preview_ent + ENT_DEFSUB_OFF) = preview_def;
        *(const char **)(preview_def + DEFSUB_INHERIT_OFF) = fx;
        live_entities[TEST_SLOT_PLACED] = deshared_ent;
        live_entities[TEST_SLOT_PREVIEW] = preview_ent;
        *(void **)(live_copy + ARR_ENT_ARRAY_OFF) = live_entities;
        *(uint32_t *)(live_copy + ARR_ENT_COUNT_OFF) = TEST_SLOT_COUNT;
        *(void **)(editor + ED_LIVE_MAP_OFF) = live_copy;
        assert(sh_editor_placed_names(editor, collect, NULL) == 1 && entities == 4 && rooms == 4 && effects == 2 && worlds == 1);
        *(void **)(editor + ED_LIVE_MAP_OFF) = stock;
    }

    /* Non-AUTO_VIEW module gameplay entities (SNAP_MODULE_AUTO_GAME = 2) ARE serialized by EditorMapToJson and read,
     * while unpartitioned free slots (-1 in LM_ENTINST_ARR_OFF) are skipped. */
    {
        uint8_t door_ent[ENT_DEFSUB_OFF + 8] = {0}, door_def[DEFSUB_INHERIT_OFF + 8] = {0};
        int32_t buckets[TEST_SLOT_COUNT];
        uint32_t k;
        int e0 = entities, r0 = rooms, f0 = effects, w0 = worlds;
        for (k = 0; k < TEST_SLOT_COUNT; k++) buckets[k] = 0;
        *(void **)(door_ent + ENT_VALID_OFF) = sedef_game;
        *(void **)(door_ent + ENT_DEFSUB_OFF) = door_def;
        *(const char **)(door_def + DEFSUB_INHERIT_OFF) = module_door;
        entities_by_id[TEST_SLOT_GAME] = door_ent;
        *(void **)(map + LM_ENTINST_ARR_OFF) = buckets;
        *(uint32_t *)(map + LM_ENTINST_CNT_OFF) = TEST_SLOT_COUNT;
        assert(sh_editor_placed_names(editor, collect, NULL) == 2 && doors == 1 && view_lights == 0 && view_dusts == 0);
        buckets[TEST_SLOT_GAME] = -1;
        assert(sh_editor_placed_names(editor, collect, NULL) == 1 && doors == 1);
        entities_by_id[TEST_SLOT_GAME] = NULL;
        *(void **)(map + LM_ENTINST_ARR_OFF) = NULL;
        *(uint32_t *)(map + LM_ENTINST_CNT_OFF) = 0;
        doors = 0;
        entities = e0; rooms = r0; effects = f0; worlds = w0;
    }

    /* A 100% stock starting template (such as Template: Basic) with room modules, 56 filter singletons, and hundreds
     * of SNAP_MODULE_AUTO_VIEW room decorations emits only the module names and zero AUTO_VIEW entity names. */
    {
        void *template_entities[TEST_SLOT_COUNT] = {0};
        int e0 = entities, r0 = rooms, f0 = effects, w0 = worlds;
        template_entities[0] = filter_slot;
        template_entities[ENT_SERIALIZED_FIRST - 1u] = filter_slot;
        template_entities[TEST_SLOT_VIEW] = view_slot;
        *(void **)(map + ARR_ENT_ARRAY_OFF) = template_entities;
        assert(sh_editor_placed_names(editor, collect, NULL) == 0 && rooms == r0 + 1 &&
               entities == e0 && view_lights == 0 && view_dusts == 0 && filters == 0);
        *(void **)(map + ARR_ENT_ARRAY_OFF) = entities_by_id;
        rooms = r0;
    }

    /* The history: with the cursor on the snapshot that holds the entity nothing else is held; undone, the entity
     * and its room are what only the history holds (still excluding 0..55 filters and AUTO_VIEW clutter), and an
     * entity both snapshots share is read once. */
    {
        uint8_t shared[ENT_DEFSUB_OFF + 8] = {0}, shared_def[DEFSUB_INHERIT_OFF + 8] = {0};
        void *stock_entities[TEST_SLOT_COUNT] = {0}, *map_entities[TEST_SLOT_COUNT] = {0};
        int e0 = entities, r0 = rooms, f0 = effects, w0 = worlds;
        *(void **)(shared + ENT_VALID_OFF) = sedef_none;
        *(void **)(shared + ENT_DEFSUB_OFF) = shared_def;
        *(const char **)(shared_def + DEFSUB_INHERIT_OFF) = world_model;
        stock_entities[0] = filter_slot;
        stock_entities[TEST_SLOT_SHARED] = shared;
        map_entities[0] = filter_slot;
        map_entities[TEST_SLOT_SHARED] = shared;
        map_entities[TEST_SLOT_PLACED] = ent;
        map_entities[TEST_SLOT_VIEW] = view_slot;
        *(void **)(stock + ARR_ENT_ARRAY_OFF) = stock_entities;
        *(uint32_t *)(stock + ARR_ENT_COUNT_OFF) = TEST_SLOT_COUNT;
        *(void **)(map + ARR_ENT_ARRAY_OFF) = map_entities;
        assert(sh_editor_history_names(editor, collect, NULL) == 0 && entities == e0 && rooms == r0 && worlds == w0 &&
               view_lights == 0 && view_dusts == 0 && filters == 0);
        *(void ***)(history + SH_EDITOR_UNDO_CURSOR_OFF) = &snapshots[0];  /* Undo */
        assert(sh_editor_placed_names(editor, collect, NULL) == 1 && worlds == w0 + 1 && entities == e0 &&
               view_lights == 0 && filters == 0);
        assert(sh_editor_history_names(editor, collect, NULL) == 1 && entities == e0 + 1 && rooms == r0 + 1 &&
               effects == f0 + 1 && worlds == w0 + 1 && view_lights == 0 && view_dusts == 0 && filters == 0);
        *(void ***)(history + SH_EDITOR_UNDO_CURSOR_OFF) = &snapshots[1];  /* Redo */
        *(void **)(stock + ARR_ENT_ARRAY_OFF) = NULL;
        *(uint32_t *)(stock + ARR_ENT_COUNT_OFF) = 0;
        *(void **)(map + ARR_ENT_ARRAY_OFF) = entities_by_id;
        entities = e0; rooms = r0; effects = f0; worlds = w0;
    }

    record[0x30] = 0;
    *(void **)(ent + ENT_VALID_OFF) = NULL;
    assert(sh_editor_placed_names(editor, collect, NULL) == 0 && entities == 4 && rooms == 4 && effects == 2 && worlds == 1);
    *(void **)(ent + ENT_VALID_OFF) = (void *)1;
    assert(sh_editor_placed_names(editor, collect, NULL) == -1);
    *(void **)(ent + ENT_VALID_OFF) = sedef_none;
    *(const char **)(def + DEFSUB_INHERIT_OFF) = (const char *)1;
    assert(sh_editor_placed_names(editor, collect, NULL) == -1);
    /* an unreadable entity the history alone holds fails that reading, and one the map holds is not its to read */
    assert(sh_editor_history_names(editor, collect, NULL) == 0);
    *(void ***)(history + SH_EDITOR_UNDO_CURSOR_OFF) = &snapshots[0];
    assert(sh_editor_history_names(editor, collect, NULL) == -1);
    *(void ***)(history + SH_EDITOR_UNDO_CURSOR_OFF) = &snapshots[2];
    assert(sh_editor_placed_names(editor, collect, NULL) == -1);
    *(int *)(history + SH_EDITOR_UNDO_COUNT_OFF) = 0;
    assert(sh_editor_placed_names(editor, collect, NULL) == -1);
    puts("editor_placed_names_test: native previews, commits, undo, redo, history names, AUTO_VIEW/filter exclusion, long decls and failed reads passed");
    return 0;
}
