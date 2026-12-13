/* Unit tests for generic per-entity native Object Properties schema, strict scoping, and sh_props decl patching. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/backend/entity_properties.h"
#include "../src/backend/editor_panel_schema.h"
#include "../src/backend/script/api/snapmap/script_node.h"

static int g_fail = 0;
#define CHECK(expr) do { \
    if (!(expr)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        g_fail = 1; \
    } \
} while (0)

static void test_schema_validation(void)
{
    char why[256] = {0};
    const char *good =
        "{"
        "  \"play_pickup_animation\": {\"type\": \"bool\", \"title\": \"prop_intro\", \"description\": \"prop_intro_desc\", \"default\": false},"
        "  \"enable_mod_switching\": {\"type\": \"bool\", \"title\": \"prop_swap\", \"default\": true},"
        "  \"ammo_count\": {\"type\": \"int\", \"title\": \"prop_ammo\", \"default\": 20, \"min\": 0, \"max\": 100, \"step\": 1}"
        "}";
    const char *missing_title = "{\"x\": {\"type\": \"bool\", \"default\": true}}";
    const char *bad_default = "{\"x\": {\"type\": \"bool\", \"title\": \"t\", \"default\": 123}}";
    const char *bad_type = "{\"x\": {\"type\": \"banana\", \"title\": \"t\"}}";

    CHECK(sh_editor_entity_props_validate(good, why, sizeof why) == 1);
    CHECK(sh_editor_entity_props_validate(missing_title, why, sizeof why) == 0);
    CHECK(sh_editor_entity_props_validate(bad_default, why, sizeof why) == 0);
    CHECK(sh_editor_entity_props_validate(bad_type, why, sizeof why) == 0);
}

static void test_target_resolution_and_strict_scoping(void)
{
    sh_entity_prop_catalog cat = {0};
    char out[256] = {0};
    size_t idx[8];
    const char *editor_json =
        "{"
        "  \"entity_properties\": {"
        "    \"weapons/custom_shotgun\": {"
        "      \"play_pickup_animation\": {\"type\": \"bool\", \"title\": \"prop_intro\", \"description\": \"prop_intro_desc\", \"default\": false},"
        "      \"enable_mod_switching\": {\"type\": \"bool\", \"title\": \"prop_swap\", \"default\": true}"
        "    },"
        "    \"native:weapons/stock_special\": {"
        "      \"special_flag\": {\"type\": \"bool\", \"title\": \"prop_spec\", \"default\": false}"
        "    }"
        "  }"
        "}";

    CHECK(sh_entity_prop_resolve_target("abcd1234", "weapons/custom_shotgun", out, sizeof out) == 1);
    CHECK(strcmp(out, "mods/abcd1234/weapons/custom_shotgun") == 0);
    CHECK(sh_entity_prop_resolve_target("abcd1234", "native:weapons/combat_shotgun", out, sizeof out) == 1);
    CHECK(strcmp(out, "weapons/combat_shotgun") == 0);

    CHECK(sh_entity_prop_catalog_add_editor_json(&cat, "abcd1234", editor_json) == 3);

    /* Strict scoping: matches ONLY exact resolved entityDef. */
    CHECK(sh_entity_prop_catalog_find(&cat, "mods/abcd1234/weapons/custom_shotgun", idx, 8) == 2);
    CHECK(strcmp(cat.items[idx[0]].key, "play_pickup_animation") == 0);
    CHECK(cat.items[idx[0]].default_bool == 0);
    CHECK(strcmp(cat.items[idx[0]].title_tag, "#str_abcd1234_prop_intro") == 0);
    CHECK(strcmp(cat.items[idx[1]].key, "enable_mod_switching") == 0);
    CHECK(cat.items[idx[1]].default_bool == 1);

    /* Never leaks to unrelated stock weapons or other modded weapons or variants. */
    CHECK(sh_entity_prop_catalog_find(&cat, "weapons/combat_shotgun", idx, 8) == 0);
    CHECK(sh_entity_prop_catalog_find(&cat, "weapons/custom_shotgun", idx, 8) == 0);
    CHECK(sh_entity_prop_catalog_find(&cat, "mods/abcd1234/weapons/custom_shotgun_sticky", idx, 8) == 0);
    CHECK(sh_entity_prop_catalog_find(&cat, "mods/99999999/weapons/custom_shotgun", idx, 8) == 0);

    /* Native target matches only exact stock decl. */
    CHECK(sh_entity_prop_catalog_find(&cat, "weapons/stock_special", idx, 8) == 1);
    CHECK(strcmp(cat.items[idx[0]].key, "special_flag") == 0);

    sh_entity_prop_catalog_free(&cat);
}

static void test_decl_patching_and_roundtrip(void)
{
    const char *base_decl =
        "{\n"
        "\tinherit = \"mods/abcd1234/snapmaps/pickups/weapons/custom_shotgun\";\n"
        "\tedit = {\n"
        "\t\tuseableComponentDecl = \"mods/abcd1234/weapon/coop/custom_shotgun_sticky\";\n"
        "\t\tspawnOnStart = true;\n"
        "\t}\n"
        "}\n";
    sh_node_prop_bag bag = {0}, parsed = {0};
    char *p1, *p2, *p3;
    int b1 = -1, b2 = -1, iv = -1;

    /* 1. Add sh_props to decl without one, preserving native fields. */
    CHECK(sh_entity_props_bag_set_bool(&bag, "play_pickup_animation", 1));
    CHECK(sh_entity_props_bag_set_bool(&bag, "enable_mod_switching", 0));
    CHECK(sh_entity_props_bag_set_int(&bag, "starting_ammo", 12));

    p1 = sh_entity_props_patch_decl(base_decl, &bag);
    CHECK(p1 != NULL);
    CHECK(strstr(p1, "useableComponentDecl = \"mods/abcd1234/weapon/coop/custom_shotgun_sticky\";") != NULL);
    CHECK(strstr(p1, "spawnOnStart = true;") != NULL);
    CHECK(sh_script_node_parse_props_decl(p1, strlen(p1), &parsed) == 3);
    CHECK(sh_node_prop_get_bool(&parsed, "play_pickup_animation", &b1) == 1 && b1 == 1);
    CHECK(sh_node_prop_get_bool(&parsed, "enable_mod_switching", &b2) == 1 && b2 == 0);
    CHECK(sh_node_prop_get_int(&parsed, "starting_ammo", &iv) == 1 && iv == 12);
    sh_node_prop_bag_free(&parsed);

    /* 2. Update one key while preserving unrelated keys (starting_ammo). */
    CHECK(sh_entity_props_bag_set_bool(&bag, "enable_mod_switching", 1));
    p2 = sh_entity_props_patch_decl(p1, &bag);
    CHECK(p2 != NULL);
    CHECK(sh_script_node_parse_props_decl(p2, strlen(p2), &parsed) == 3);
    CHECK(sh_node_prop_get_bool(&parsed, "play_pickup_animation", &b1) == 1 && b1 == 1);
    CHECK(sh_node_prop_get_bool(&parsed, "enable_mod_switching", &b2) == 1 && b2 == 1);
    CHECK(sh_node_prop_get_int(&parsed, "starting_ammo", &iv) == 1 && iv == 12);
    sh_node_prop_bag_free(&parsed);

    /* 3. Revert to empty bag removes sh_props while keeping native fields intact. */
    p3 = sh_entity_props_patch_decl(p2, NULL);
    CHECK(p3 != NULL);
    CHECK(strstr(p3, "sh_props") == NULL);
    CHECK(strstr(p3, "useableComponentDecl = \"mods/abcd1234/weapon/coop/custom_shotgun_sticky\";") != NULL);
    CHECK(strstr(p3, "spawnOnStart = true;") != NULL);

    free(p1);
    free(p2);
    free(p3);
    sh_node_prop_bag_free(&bag);
}

static void test_native_editor_source(void)
{
    const char *native =
        "edit = {\r\n"
        "\tspawnPosition = { x = -1480; y = 1000; z = 0.3; }\r\n"
        "\tspawnEditable = { useableComponentDecl = \"mods/test/selected\"; }\r\n"
        "}\r\n"
        "mapField = \"a } remains in its string\";\r\n";
    sh_node_prop_bag bag = {0}, parsed = {0};
    char *changed, *reverted;
    int enabled = -1;

    CHECK(sh_entity_props_bag_set_bool(&bag, "enabled", 0));
    changed = sh_entity_props_patch_decl(native, &bag);
    CHECK(changed && !strncmp(changed, "edit = {", 8));
    CHECK(changed && strstr(changed, "spawnPosition = { x = -1480; y = 1000; z = 0.3; }"));
    CHECK(changed && strstr(changed, "spawnEditable = { useableComponentDecl = \"mods/test/selected\"; }"));
    CHECK(changed && strstr(changed, "mapField = \"a } remains in its string\";"));
    if (changed) {
        CHECK(sh_script_node_parse_props_decl(changed, strlen(changed), &parsed) == 1);
        CHECK(sh_node_prop_get_bool(&parsed, "enabled", &enabled) && !enabled);
        reverted = sh_entity_props_patch_decl(changed, NULL);
        CHECK(reverted && !strcmp(reverted, native));
        free(reverted);
    }
    free(changed);
    CHECK(sh_entity_props_patch_decl("edit = { spawnPosition = { x = 1; }", &bag) == NULL);
    CHECK(sh_entity_props_patch_decl("{ edit = { }", &bag) == NULL);
    CHECK(sh_entity_props_patch_decl("edit = { } /* unfinished", &bag) == NULL);

    changed = sh_entity_props_patch_decl("name = \"Placed\"; // empty state", &bag);
    CHECK(changed && strstr(changed, "name = \"Placed\"; // empty state\nedit = {"));
    free(changed);
    changed = sh_entity_props_patch_decl("", &bag);
    CHECK(changed && !strncmp(changed, "edit = {", 8));
    free(changed);
    sh_node_prop_bag_free(&parsed);
    sh_node_prop_bag_free(&bag);
}

static void test_field_overrides_and_value_resolution(void)
{
    char why[256] = {0};
    char out[256] = {0};
    sh_entity_prop_catalog cat = {0};
    size_t idx[4];
    const char *good_ov =
        "{"
        "  \"visual_mode\": {"
        "    \"type\": \"bool\","
        "    \"title\": \"prop_vis\","
        "    \"default\": false,"
        "    \"when_true\": {"
        "      \"renderModelToUse\": \"meshes/objects/test/alt.lwo\","
        "      \"spawnerEntityPair.entityStatic\": \"entities/coop/pickup/alt_one_use\""
        "    },"
        "    \"when_false\": {"
        "      \"renderModelToUse\": \"meshes/objects/test/base.lwo\","
        "      \"spawnerEntityPair.entityStatic\": \"entities/coop/pickup/base_one_use\""
        "    }"
        "  }"
        "}";
    const char *bad_ov_type = "{\"x\": {\"type\": \"int\", \"title\": \"t\", \"when_true\": {\"a\": \"b\"}}}";
    const char *bad_ov_val  = "{\"x\": {\"type\": \"bool\", \"title\": \"t\", \"when_true\": {\"a\": 123}}}";
    const char *editor_json =
        "{"
        "  \"entity_properties\": {"
        "    \"weapons/test_item\": {"
        "      \"visual_mode\": {"
        "        \"type\": \"bool\","
        "        \"title\": \"prop_vis\","
        "        \"default\": false,"
        "        \"when_true\": {"
        "          \"renderModelToUse\": \"meshes/objects/test/alt.lwo\","
        "          \"spawnerEntityPair.entityStatic\": \"entities/coop/pickup/alt_one_use\","
        "          \"fxDecl\": \"native:fx/coop/pickup/weapon\""
        "        },"
        "        \"when_false\": {"
        "          \"renderModelToUse\": \"meshes/objects/test/base.lwo\""
        "        }"
        "      }"
        "    }"
        "  }"
        "}";

    CHECK(sh_editor_entity_props_validate(good_ov, why, sizeof why) == 1);
    CHECK(sh_editor_entity_props_validate(bad_ov_type, why, sizeof why) == 0);
    CHECK(sh_editor_entity_props_validate(bad_ov_val, why, sizeof why) == 0);

    CHECK(sh_entity_prop_resolve_value("abcd1234", "meshes/a/b.lwo", out, sizeof out) == 1);
    CHECK(strcmp(out, "mods/abcd1234/a/b.lwo") == 0);
    CHECK(sh_entity_prop_resolve_value("abcd1234", "meshes/a/b.md6mesh", out, sizeof out) == 1);
    CHECK(strcmp(out, "md6/mods/abcd1234/a/b.md6mesh") == 0);
    CHECK(sh_entity_prop_resolve_value("abcd1234", "entities/coop/x", out, sizeof out) == 1);
    CHECK(strcmp(out, "mods/abcd1234/coop/x") == 0);
    CHECK(sh_entity_prop_resolve_value("abcd1234", "native:fx/coop/pickup/weapon", out, sizeof out) == 1);
    CHECK(strcmp(out, "fx/coop/pickup/weapon") == 0);
    CHECK(sh_entity_prop_resolve_value("abcd1234", "literal_value", out, sizeof out) == 1);
    CHECK(strcmp(out, "literal_value") == 0);

    CHECK(sh_entity_prop_catalog_add_editor_json(&cat, "abcd1234", editor_json) == 1);
    CHECK(sh_entity_prop_catalog_find(&cat, "mods/abcd1234/weapons/test_item", idx, 4) == 1);
    CHECK(cat.items[idx[0]].when_true_count == 3);
    CHECK(strcmp(cat.items[idx[0]].when_true[0].path, "renderModelToUse") == 0);
    CHECK(strcmp(cat.items[idx[0]].when_true[0].value, "mods/abcd1234/objects/test/alt.lwo") == 0);
    CHECK(strcmp(cat.items[idx[0]].when_true[1].path, "spawnerEntityPair.entityStatic") == 0);
    CHECK(strcmp(cat.items[idx[0]].when_true[1].value, "mods/abcd1234/coop/pickup/alt_one_use") == 0);
    CHECK(strcmp(cat.items[idx[0]].when_true[2].path, "fxDecl") == 0);
    CHECK(strcmp(cat.items[idx[0]].when_true[2].value, "fx/coop/pickup/weapon") == 0);
    CHECK(cat.items[idx[0]].when_false_count == 1);
    CHECK(strcmp(cat.items[idx[0]].when_false[0].value, "mods/abcd1234/objects/test/base.lwo") == 0);
    sh_entity_prop_catalog_free(&cat);
}

/* Layout of both native inspectors on build 13954591. The list can include
 * new mod rows and the fallback is whatever currently occupies row zero. */
static void test_decal_properties(void)
{
    void *pe[3] = {0}, *inspector[0x618 / 8] = {0}, *widget[0xe0 / 8] = {0};
    void *picker[4] = {0}, *list[12] = {0}, *material[2] = {0}, *all[] = {inspector};
    const char *authored = "decals/signs/uac02_01";
    pe[1] = all;
    *(int *)&pe[2] = 1;
    inspector[0] = pe;
    inspector[1 + 0x568 / 8] = widget;
    inspector[1 + 0x608 / 8] = material;
    widget[0xd8 / 8] = picker;
    picker[2] = list;
    *(int *)&picker[3] = 2;
    list[2] = "stock/first";
    list[8] = "stock/second";
    material[1] = (void *)authored;
    CHECK(!sh_entity_props_decal_original(pe, widget, NULL));
    CHECK(sh_entity_props_decal_original(pe, pe, NULL) == material);
    CHECK(sh_entity_props_decal_original(pe, pe, list) == material);
    CHECK(!sh_entity_props_decal_original(pe, pe, widget)); /* confirmed first row */
    *(int *)&picker[1] = 1;
    CHECK(!sh_entity_props_decal_original(pe, pe, NULL)); /* a new selection */
    *(int *)&picker[1] = 0;
    material[1] = "STOCK/second";
    CHECK(!sh_entity_props_decal_original(pe, pe, NULL));
    material[1] = list[2];
    CHECK(!sh_entity_props_decal_original(pe, pe, NULL));
}

int main(void)
{
    test_decal_properties();
    test_schema_validation();
    test_target_resolution_and_strict_scoping();
    test_decl_patching_and_roundtrip();
    test_native_editor_source();
    test_field_overrides_and_value_resolution();
    if (!g_fail) printf("entity_properties_test: PASS\n");
    return g_fail ? 1 : 0;
}
