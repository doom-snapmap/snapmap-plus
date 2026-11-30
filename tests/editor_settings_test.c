#include "../src/backend/editor_settings.h"
#include "../src/backend/editor_panel_schema.h"
#include "../src/backend/settings_tab.h"
#include "../src/backend/modserve.h"
#include <assert.h>
#include <math.h>

static sh_settings_group groups[2];
static int ng, dirty, config_writes, map_writes, row_count, *draft, *base, listed = 1;
static const char *expect_name;
static sh_json_object mock_map_values = {0};
static char mock_editor_prefs[1024] = "{}";
static const char * const extra = "{\"editor\":{\"settings\":{"
    "\"night\":{\"scope\":\"map\",\"title\":\"night_name\",\"description\":\"help\",\"default\":true},"
    "\"waves\":{\"scope\":\"map\",\"title\":\"waves_name\",\"type\":\"int\",\"min\":1,\"max\":20,\"step\":1,\"default\":5},"
    "\"scale\":{\"scope\":\"map\",\"title\":\"scale_name\",\"type\":\"float\",\"min\":0.25,\"max\":4,\"step\":0.25,\"default\":1.5},"
    "\"banner\":{\"scope\":\"map\",\"title\":\"banner_name\",\"type\":\"string\",\"default\":\"Survive\"},"
    "\"preset\":{\"scope\":\"map\",\"title\":\"preset_name\",\"type\":\"enum\",\"options\":[{\"value\":\"normal\",\"label\":\"Normal\"},{\"value\":\"hard\",\"label\":\"Hard\"}],\"default\":\"normal\"},"
    "\"wind\":{\"scope\":\"map\",\"title\":\"wind_name\",\"type\":\"vec3\",\"default\":{\"x\":0,\"y\":1,\"z\":0}},"
    "\"tint\":{\"scope\":\"map\",\"title\":\"tint_name\",\"type\":\"color\",\"default\":{\"r\":0.2,\"g\":0.5,\"b\":1,\"a\":1}},"
    "\"sky\":{\"scope\":\"map\",\"title\":\"sky_name\",\"type\":\"decl\",\"assetKind\":\"material\",\"default\":\"textures/sky/default\"},"
    "\"guides\":{\"scope\":\"editor\",\"title\":\"guide_name\"},"
    "\"grid_step\":{\"scope\":\"editor\",\"title\":\"grid_name\",\"type\":\"int\",\"min\":4,\"max\":64,\"step\":4,\"default\":16}}},"
    "\"strings\":{\"en\":{\"aaaaaaaa_night_name\":\"Night mode\",\"aaaaaaaa_guide_name\":\"Guides\","
    "\"aaaaaaaa_waves_name\":\"Wave count\",\"aaaaaaaa_grid_name\":\"Grid step\"},"
    "\"it\":{\"aaaaaaaa_guide_name\":\"Guide\"}}}";

void backend_log(const char *msg) { puts(msg); }
int sh_editor_mark_modified_no_undo(void) { ++dirty; return 1; }
int sh_modserve_scope_enabled(void) { return 1; }
int sh_modserve_bundle_scope(const char *hash, sh_modserve_scope_info *out)
{
    (void)hash;
    memset(out, 0, sizeof *out);
    out->listed = listed;
    return 1;
}
static int refreshes;
int sh_modserve_editor_preferences_changed(void) { assert(config_writes); return 1; }
int sh_modserve_refresh_after_rescan(sh_modserve_refresh *out) { (void)out; ++refreshes; return 1; }
void sh_editor_sheets_set_preferences(char *(*read)(void)) { char *p = read(); assert(p && !strcmp(p, "{}")); free(p); }
const char *sh_strids_locale(void) { return "it"; }
char *sh_strids_label(const char *tag) { (void)tag; return NULL; }
int sh_settings_tab_register_group(const sh_settings_group *group)
{
    assert(ng < 2);
    groups[ng++] = *group;
    return 1;
}
int sh_modserve_each_local_editor(sh_modserve_extra_fn cb, void *ctx)
{
    cb(ctx, "aaaaaaaa", "unused", 0, extra);
    cb(ctx, "bbbbbbbb", "ignored", 1, extra);
    return 1;
}
int sh_config_get_json(const char *key, char *out, int cap, unsigned int *flags)
{
    int n = (int)strlen(mock_editor_prefs);
    (void)flags;
    assert(!strcmp(key, "editor.settings"));
    if (out && cap > n) memcpy(out, mock_editor_prefs, (size_t)n + 1);
    return n;
}
int sh_map_settings_bool(const char *salt, const char *key, int def)
{
    assert(!strcmp(salt,"aaaaaaaa") && !strcmp(key,"night"));
    return def;
}
int sh_map_settings_get_value(const char *salt, const char *key, sh_setting_type type,
                              const sh_setting_range *range,
                              const sh_setting_option *options, size_t option_count,
                              const sh_setting_value *default_value, sh_setting_value *out)
{
    char full[128];
    const char *raw;
    sh_setting_value_init(out, type);
    if (default_value && default_value->type == type) (void)sh_setting_value_copy(out, default_value);
    snprintf(full, sizeof full, "%s/%s", salt, key);
    raw = sh_json_object_get(&mock_map_values, full);
    if (raw && sh_setting_value_parse_json(type, raw, strlen(raw), range, options, option_count, out)) return 1;
    return 0;
}
int sh_map_settings_apply_values(const sh_json_object *updates)
{
    size_t i;
    for (i = 0; i < updates->count; ++i) {
        if (!sh_json_object_set_n(&mock_map_values, updates->members[i].key,
                                  updates->members[i].key_length, updates->members[i].value_json, 8)) return 0;
    }
    ++map_writes;
    return 1;
}
int sh_map_settings_apply_bools(const sh_json_object *updates)
{
    assert(updates->count == 1 && !strcmp(sh_json_object_get(updates,"aaaaaaaa/night"),"false"));
    return sh_map_settings_apply_values(updates);
}
int sh_config_apply_editor_settings(const sh_json_object *updates)
{
    sh_json_object cur = {0};
    size_t i;
    char *ser;
    assert(sh_json_parse_object(mock_editor_prefs, strlen(mock_editor_prefs), 8, &cur));
    for (i = 0; i < updates->count; ++i) {
        assert(sh_json_object_set_n(&cur, updates->members[i].key, updates->members[i].key_length,
                                    updates->members[i].value_json, 8));
    }
    ser = sh_json_serialize_object(&cur, 0, NULL);
    sh_json_object_free(&cur);
    assert(ser && strlen(ser) < sizeof mock_editor_prefs);
    strcpy(mock_editor_prefs, ser);
    free(ser);
    ++config_writes;
    return 1;
}
int sh_settings_tab_add_bool(sh_settings_rows *unused, const sh_settings_bool *r, int *d, int *b)
{
    (void)unused;
    assert(!strcmp(expect_name, r->name) && !strncmp(r->label, "#str_aaaaaaaa_", 14));
    assert(!strncmp(r->help, "#str_aaaaaaaa_", 14));
    draft = d;
    base = b;
    ++row_count;
    return 1;
}
int main(void)
{
    char cause[160];
    int i;
    sh_editor_settings_prepare();
    assert(sh_editor_settings_register() && ng == 2);
    /* Native panel only adds bool toggle rows (non-bool typed settings are skipped cleanly). */
    for (i = 0; i < ng; ++i) {
        sh_settings_group *g = &groups[i];
        expect_name = i ? "Night mode" : "Guide";
        assert(g->begin(g->user, NULL, NULL));
        g->populate(NULL, g->user);
        assert(*draft == i && *base == i);
        *draft = !i;
        g->end(g->user);
        assert(config_writes + map_writes == i);
        assert(g->begin(g->user, NULL, NULL));
        g->populate(NULL, g->user);
        assert(*draft == i);
        *draft = !i;
        assert(g->commit(g->user, NULL));
        assert(dirty == i);
        g->end(g->user);
    }
    listed = 0;
    assert(!groups[1].begin(groups[1].user, NULL, NULL));
    assert(groups[0].begin(groups[0].user, NULL, NULL));
    groups[0].end(groups[0].user);
    assert(map_writes == 1 && config_writes == 1 && row_count == 4 && !refreshes);
    sh_editor_settings_after_close();
    sh_editor_settings_after_close();
    assert(refreshes == 1);

    /* Legacy bool-only validator stays strict on bad scope / non-bool default. */
    assert(!sh_editor_settings_validate("{\"bad\":{\"title\":\"name\",\"scope\":\"user\"}}", cause, sizeof cause));
    assert(!sh_editor_settings_validate("{\"bad\":{\"title\":\"name\",\"scope\":\"map\",\"default\":1}}", cause, sizeof cause));

    /* Extended typed schema validator: accepts all 8 types and rejects malformed definitions. */
    {
        static const char valid_schema[] =
            "{"
            "\"b\":{\"scope\":\"map\",\"title\":\"b_lbl\",\"default\":true},"
            "\"i\":{\"scope\":\"map\",\"title\":\"i_lbl\",\"type\":\"int\",\"min\":1,\"max\":10,\"step\":1,\"default\":4},"
            "\"f\":{\"scope\":\"map\",\"title\":\"f_lbl\",\"type\":\"float\",\"min\":0.5,\"max\":2.5,\"step\":0.1,\"default\":1.2},"
            "\"s\":{\"scope\":\"editor\",\"title\":\"s_lbl\",\"type\":\"string\",\"default\":\"hi\",\"group\":\"General\"},"
            "\"e\":{\"scope\":\"map\",\"title\":\"e_lbl\",\"type\":\"enum\",\"options\":[{\"value\":\"a\",\"label\":\"Alpha\"},\"b\"],\"default\":\"b\"},"
            "\"v\":{\"scope\":\"map\",\"title\":\"v_lbl\",\"type\":\"vec3\",\"default\":{\"x\":1,\"y\":2,\"z\":3}},"
            "\"c\":{\"scope\":\"map\",\"title\":\"c_lbl\",\"type\":\"color\",\"default\":{\"r\":0.5,\"g\":0.25,\"b\":1,\"a\":0.8}},"
            "\"d\":{\"scope\":\"map\",\"title\":\"d_lbl\",\"type\":\"decl\",\"assetKind\":\"material\",\"default\":\"textures/sky/mars\"}"
            "}";
        assert(sh_editor_settings_validate_schema(valid_schema, cause, sizeof cause));
        /* Omitted type defaults to bool: non-bool default is still rejected! */
        assert(!sh_editor_settings_validate_schema("{\"bad\":{\"title\":\"name\",\"scope\":\"map\",\"default\":1}}", cause, sizeof cause));
        /* Inverted min > max rejected. */
        assert(!sh_editor_settings_validate_schema("{\"bad\":{\"title\":\"name\",\"scope\":\"map\",\"type\":\"int\",\"min\":10,\"max\":5}}", cause, sizeof cause));
        /* Non-positive step rejected. */
        assert(!sh_editor_settings_validate_schema("{\"bad\":{\"title\":\"name\",\"scope\":\"map\",\"type\":\"float\",\"step\":0}}", cause, sizeof cause));
        /* Range on string rejected. */
        assert(!sh_editor_settings_validate_schema("{\"bad\":{\"title\":\"name\",\"scope\":\"map\",\"type\":\"string\",\"min\":1}}", cause, sizeof cause));
        /* Enum missing options or invalid default rejected. */
        assert(!sh_editor_settings_validate_schema("{\"bad\":{\"title\":\"name\",\"scope\":\"map\",\"type\":\"enum\"}}", cause, sizeof cause));
        assert(!sh_editor_settings_validate_schema("{\"bad\":{\"title\":\"name\",\"scope\":\"map\",\"type\":\"enum\",\"options\":[\"a\"],\"default\":\"z\"}}", cause, sizeof cause));
        /* Out-of-range int default rejected. */
        assert(!sh_editor_settings_validate_schema("{\"bad\":{\"title\":\"name\",\"scope\":\"map\",\"type\":\"int\",\"min\":1,\"max\":5,\"default\":9}}", cause, sizeof cause));
        /* assetKind on non-decl rejected. */
        assert(!sh_editor_settings_validate_schema("{\"bad\":{\"title\":\"name\",\"scope\":\"map\",\"type\":\"string\",\"assetKind\":\"material\"}}", cause, sizeof cause));
    }

    /* Typed collection, JSON snapshot, typed apply, and typed read for both scopes. */
    {
        sh_editor_setting_list list = {0};
        sh_json_object changes = {0};
        sh_setting_value def, got;
        char *snap;
        size_t snap_len = 0;

        listed = 1;
        assert(sh_editor_settings_collect_typed(1, &list));
        assert(list.count == 8);
        sh_editor_setting_list_free(&list);

        assert(sh_json_object_set(&changes, "aaaaaaaa/waves", "14", 4));
        assert(sh_json_object_set(&changes, "aaaaaaaa/preset", "\"hard\"", 4));
        assert(sh_json_object_set(&changes, "aaaaaaaa/wind", "{\"x\":3,\"y\":4,\"z\":5}", 4));
        assert(sh_editor_settings_apply_typed(1, &changes));
        sh_json_object_free(&changes);

        snap = sh_editor_settings_snapshot_json(1, &snap_len);
        assert(snap && snap_len == strlen(snap));
        assert(strstr(snap, "\"type\":\"vec3\"") && strstr(snap, "\"type\":\"color\"") && strstr(snap, "\"type\":\"decl\""));
        assert(strstr(snap, "\"value\":14") && strstr(snap, "\"value\":\"hard\""));
        free(snap);

        assert(sh_json_object_set(&changes, "aaaaaaaa/grid_step", "32", 4));
        assert(sh_editor_settings_apply_typed(0, &changes));
        sh_json_object_free(&changes);

        sh_setting_value_init(&def, SH_SETTING_INT); def.i = 16;
        sh_setting_value_init(&got, SH_SETTING_INT);
        assert(sh_editor_settings_get_typed("aaaaaaaa", "grid_step", SH_SETTING_INT, NULL, NULL, 0, &def, &got) == 1);
        assert(got.i == 32);
        sh_setting_value_free(&got);

        snap = sh_editor_settings_snapshot_json(0, &snap_len);
        assert(snap && strstr(snap, "\"id\":\"grid_step\"") && strstr(snap, "\"value\":32"));
        free(snap);
    }

    sh_json_object_free(&mock_map_values);
    puts("editor_settings_test passed");
    return 0;
}
