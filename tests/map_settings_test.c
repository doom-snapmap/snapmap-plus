/* The open map's settings (map_settings.h): read from the map's member at load, written into the member at save, held
 * between. Settings named in author variables are not read (map_carrier_test refuses such maps). */
#include <windows.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../src/backend/map_settings.h"
#include "../src/backend/map_shards.h"

#include "map_carrier.h"
#include "config_json.h"

static void prepare_map_settings(const char *json, size_t len)
{
    sh_carrier_view view;
    sh_carrier_view_read(json, len, &view);
    sh_map_settings_prepare_load(view.settings.present ? json + view.settings.from : NULL, view.settings.to - view.settings.from);
}

static int logs;
void backend_log(const char *s) { (void)s; logs++; }

/* A string variable as the engine spells it. */
#define VAR(name, value)                                                                     \
    "{\"info\":{\"customIcon\":{\"targetType\":\"idDeclSnapCustomIcon\",\"value\":null,"    \
    "\"~type\":\"|pointer\"},\"name\":\"" name "\",\"~type\":\"snapVarInfo_t\"},"           \
    "\"initialValue\":\"" value "\",\"~type\":\"snapVarString_t\"}"
#define MAPM(alloc, strings, member)                                                         \
    "{\"entities\":[],\"variables\":{\"allocCount\":[0,0,0,0," alloc ",0,0,0,0,0],"          \
    "\"boolean\":[],\"string\":[" strings "],\"~type\":\"idSnapVariables\"},\"version\":111" member "}"
#define MAP(alloc, strings) MAPM(alloc, strings, "")
/* The member as a save writes it (map_carrier.h). */
#define SET(body) ",\"snapmap-plus\":{\"format\":3,\"settings\":{" body "}}"
#define BOTH SET("\"render\":\"4;0\",\"bounds\":\"1;32671\"")

static void on_both(sh_map_settings *s)
{
    sh_map_settings_default(s);
    sh_map_render_from_toggle(1, &s->render);
    sh_map_bounds_from_toggle(1, &s->bounds);
}

static int valid(const char *json)
{
    sh_shard_doc d;
    int ok = sh_shard_doc_build(json, strlen(json), &d);
    sh_shard_doc_free(&d);
    return ok && !strstr(json, ",,") && !strstr(json, ",]") && !strstr(json, "[,");
}

static char *put(const char *json, const sh_map_settings *s, sh_map_settings_report *r)
{
    size_t n = 0;
    char *out = sh_map_settings_put(json, strlen(json), s, &n, r);
    if (out) assert(n == strlen(out) && valid(out));
    return out;
}

static void read_settings(const char *json, sh_map_settings *s, sh_map_settings_report *r)
{
    sh_carrier_view view;
    sh_carrier_view_read(json, strlen(json), &view);
    sh_map_settings_read(view.settings.present ? json + view.settings.from : NULL, view.settings.to - view.settings.from, s, r);
}

int main(void)
{
    sh_map_settings s, on, off;
    sh_map_settings_report r;
    char *b;
    on_both(&on);
    sh_map_settings_default(&off);

    /* Both on: the save writes the member and leaves the author's variables
     * alone; the member reads back as the same settings. */
    {
        static const char bare[] = MAP("1", VAR("String 1", "hello"));
        static const char member[] = MAPM("1", VAR("String 1", "hello"), BOTH);
        b = put(bare, &on, &r);
        assert(b && !strcmp(b, member) && r.written == 2 && !r.failed);
        HeapFree(GetProcessHeap(), 0, b);
        read_settings(member, &s, &r);
        assert(r.member && !r.refused && !r.failed);
        assert(sh_map_render_unlocked(&s.render) && sh_map_bounds_overrides(&s.bounds) && s.bounds.limit == SH_BOUNDS_CEILING);
        /* Putting what the member already says changes nothing. */
        assert(!put(member, &s, &r) && !r.failed);
        /* Both off: nothing is written, and an existing member part goes. */
        assert(!put(bare, &off, &r) && !r.written && !r.failed);
        b = put(member, &off, &r);
        assert(b && !strcmp(b, bare));
        HeapFree(GetProcessHeap(), 0, b);
        /* One on: only its key. */
        sh_map_settings_default(&s);
        sh_map_render_from_toggle(1, &s.render);
        b = put(bare, &s, &r);
        assert(b && !strcmp(b, MAPM("1", VAR("String 1", "hello"), SET("\"render\":\"4;0\""))));
        HeapFree(GetProcessHeap(), 0, b);
    }

    /* The member's values: one that does not read is off; a member without a
     * settings part, or a malformed one, is both off. */
    {
        read_settings(MAPM("0", "", SET("\"render\":\"garbage\",\"bounds\":\"1;20000\"")), &s, &r);
        assert(r.member && r.refused == 2 && !sh_map_render_unlocked(&s.render) && s.bounds.limit == 0);
        read_settings(MAPM("0", "", ",\"snapmap-plus\":{\"format\":3,\"mods\":[]}"), &s, &r);
        assert(!r.member && !sh_map_render_unlocked(&s.render) && !sh_map_bounds_overrides(&s.bounds));
        read_settings(MAPM("0", "", ",\"snapmap-plus\":{\"format\":3,\"settings\":[]}"), &s, &r);
        assert(!r.member && !sh_map_render_unlocked(&s.render));
        /* A variable named like a setting is the author's text here: nothing reads it. */
        s = on;
        read_settings(MAP("1", VAR("smp.render.v1", "4;0")), &s, &r);
        assert(!r.member && !sh_map_render_unlocked(&s.render) && !sh_map_bounds_overrides(&s.bounds));
    }

    /* A map with neither stays byte-identical both ways. */
    {
        static const char plain[] = MAP("1", VAR("String 1", "hello"));
        static const char empty[] = MAP("0", "");
        s = on;
        read_settings(plain, &s, &r);
        assert(!r.failed && !r.member && !sh_map_render_unlocked(&s.render) && !sh_map_bounds_overrides(&s.bounds));
        assert(!put(plain, &off, &r) && !r.failed);
        b = put(empty, &on, &r);
        assert(b && !strcmp(b, MAPM("0", "", BOTH)));
        HeapFree(GetProcessHeap(), 0, b);
        /* A root with no member at all gains one without a leading comma. */
        b = put("{}", &on, &r);
        assert(b && !strcmp(b, "{\"snapmap-plus\":{\"format\":3,\"settings\":{\"render\":\"4;0\",\"bounds\":\"1;32671\"}}}"));
        HeapFree(GetProcessHeap(), 0, b);
    }

    /* Pretty-printed text: the member is read and written in it. */
    {
        static const char pretty[] =
            "{\n  \"variables\": {\n    \"allocCount\": [0, 0, 0, 0, 1],\n    \"string\": [\n"
            "      {\"info\": {\"name\": \"String 1\", \"~type\": \"snapVarInfo_t\"}, \"initialValue\": \"x\"}\n"
            "    ]\n  }\n}\n";
        sh_map_settings_default(&s);
        sh_map_render_from_toggle(1, &s.render);
        b = put(pretty, &s, &r);
        assert(b && !strcmp(b,
            "{\n  \"variables\": {\n    \"allocCount\": [0, 0, 0, 0, 1],\n    \"string\": [\n"
            "      {\"info\": {\"name\": \"String 1\", \"~type\": \"snapVarInfo_t\"}, \"initialValue\": \"x\"}\n"
            "    ]\n  },\"snapmap-plus\":{\"format\":3,\"settings\":{\"render\":\"4;0\"}}\n}\n"));
        read_settings(b, &s, &r);
        assert(r.member && sh_map_render_unlocked(&s.render));
        HeapFree(GetProcessHeap(), 0, b);
    }

    /* Text that does not read is left alone. */
    assert(!put("not a map", &on, &r) && r.failed);

    /* The open map: a parse makes its settings current, a failed parse keeps
     * the current map's, a refused launch restores the editor map's, and a
     * closed map leaves both off. */
    {
        size_t n;
        sh_map_settings cur;
        sh_map_render render;
        static const char rendered[] = MAPM("0", "", SET("\"render\":\"4;0\""));
        sh_map_settings_reset();
        prepare_map_settings(rendered, strlen(rendered));
        sh_map_settings_current(&cur);
        assert(!sh_map_render_unlocked(&cur.render));     /* not until the parse succeeded */
        sh_map_settings_loaded(1);
        sh_map_settings_current(&cur);
        assert(sh_map_render_unlocked(&cur.render) && !sh_map_bounds_overrides(&cur.bounds));
        /* The editor's Apply. */
        sh_map_settings_set_bounds(&on.bounds);
        b = sh_map_settings_on_save(MAP("0", ""), strlen(MAP("0", "")), &n);
        assert(b && !strcmp(b, MAPM("0", "", BOTH)) && n == strlen(b));
        HeapFree(GetProcessHeap(), 0, b);
        /* A member-carrying map loads the same way; its member stays for the
         * carrier strip that runs last. */
        prepare_map_settings(MAPM("0", "", BOTH), strlen(MAPM("0", "", BOTH)));
        sh_map_settings_loaded(1);
        sh_map_settings_current(&cur);
        assert(sh_map_render_unlocked(&cur.render) && sh_map_bounds_overrides(&cur.bounds));
        /* A failed parse of another map. */
        prepare_map_settings(MAP("0", ""), strlen(MAP("0", "")));
        sh_map_settings_loaded(0);
        sh_map_settings_current(&cur);
        assert(sh_map_render_unlocked(&cur.render) && sh_map_bounds_overrides(&cur.bounds));
        /* A vanilla map never inherits them, and saves as the engine wrote it. */
        prepare_map_settings(MAP("0", ""), strlen(MAP("0", "")));
        sh_map_settings_loaded(1);
        sh_map_settings_current(&cur);
        assert(!sh_map_render_unlocked(&cur.render) && !sh_map_bounds_overrides(&cur.bounds));
        assert(!sh_map_settings_on_save(MAP("0", ""), strlen(MAP("0", "")), &n));
        /* That launch was refused: the editor map's come back, once. */
        assert(sh_map_settings_restore_previous());
        sh_map_settings_current(&cur);
        assert(sh_map_render_unlocked(&cur.render) && sh_map_bounds_overrides(&cur.bounds));
        assert(!sh_map_settings_restore_previous());
        /* Invalid values are refused. */
        render.unlocked = 5;
        sh_map_settings_set_render(&render);
        sh_map_settings_current(&cur);
        assert(cur.render.unlocked == 1);
        sh_map_settings_reset();
        sh_map_settings_current(&cur);
        assert(!sh_map_render_unlocked(&cur.render) && !sh_map_bounds_overrides(&cur.bounds));
        assert(!sh_map_settings_restore_previous());
    }
    {
        const char bare[] = MAP("0", ""), incoming[] = MAPM("0","",SET("\"values\":{\"aaaaaaaa/night\":false}"));
        sh_json_object changes = {0};
        size_t len, n;
        char *saved;
        prepare_map_settings(incoming, strlen(incoming));
        sh_map_settings_loaded(1);
        assert(!sh_map_settings_bool("aaaaaaaa", "night", 1));
        assert(sh_map_settings_bool("bbbbbbbb", "night", 1));
        assert(sh_json_object_set(&changes, "bbbbbbbb/other", "true", 2));
        assert(sh_map_settings_apply_bools(&changes));
        sh_json_object_free(&changes);
        saved = sh_map_settings_on_save(bare, strlen(bare), &len);
        assert(saved && valid(saved) && len == strlen(saved));
        assert(strstr(saved, "aaaaaaaa/night") && strstr(saved, "bbbbbbbb/other") && !strstr(saved, "\"mods\""));
        prepare_map_settings(bare, strlen(bare));
        sh_map_settings_loaded(0);
        assert(sh_map_settings_bool("bbbbbbbb","other", 0));
        sh_map_settings_loaded(1);
        assert(!sh_map_settings_bool("bbbbbbbb", "other", 0));
        assert(sh_map_settings_restore_previous() && sh_map_settings_bool("bbbbbbbb","other",0));
        sh_map_settings_reset();
        assert(!sh_map_settings_bool("bbbbbbbb", "other", 0));
        prepare_map_settings(saved, len);
        sh_map_settings_loaded(1);
        assert(sh_map_settings_bool("bbbbbbbb","other",0) && !sh_map_settings_bool("aaaaaaaa","night",1));
        b = sh_map_settings_put(saved, len, &on, &n, &r);
        assert(b && strstr(b, "bbbbbbbb/other") && strstr(b, "\"render\""));
        HeapFree(GetProcessHeap(), 0, b);
        HeapFree(GetProcessHeap(), 0, saved);
    }

    /* Non-boolean typed map settings: all 8 types round-trip through save/load,
     * typed getters, snapshot JSON, and null reset-to-default. */
    {
        const char bare[] = MAP("0", "");
        sh_json_object changes = {0};
        sh_setting_vec3 def_v3 = {1.0, 2.0, 3.0}, got_v3;
        sh_setting_color def_col = {0.1, 0.2, 0.3, 1.0}, got_col;
        char *saved, *str, *snap, *raw;
        size_t len = 0, snap_len = 0;

        sh_map_settings_reset();
        assert(sh_json_object_set(&changes, "cccccccc/enabled", "true", 4));
        assert(sh_json_object_set(&changes, "cccccccc/waves", "12", 4));
        assert(sh_json_object_set(&changes, "cccccccc/damage", "1.75", 4));
        assert(sh_json_object_set(&changes, "cccccccc/banner", "\"Arena \\\"One\\\"\"", 4));
        assert(sh_json_object_set(&changes, "cccccccc/mode", "\"hard\"", 4));
        assert(sh_json_object_set(&changes, "cccccccc/wind", "{\"x\":10,\"y\":-5.5,\"z\":2}", 4));
        assert(sh_json_object_set(&changes, "cccccccc/tint", "{\"r\":0.8,\"g\":0.4,\"b\":0.2,\"a\":0.9}", 4));
        assert(sh_json_object_set(&changes, "cccccccc/sky", "\"textures/sky/mars\"", 4));
        assert(sh_map_settings_apply_values(&changes));
        sh_json_object_free(&changes);

        assert(sh_map_settings_bool("cccccccc", "enabled", 0) == 1);
        assert(sh_map_settings_int("cccccccc", "waves", 3) == 12);
        assert(sh_map_settings_float("cccccccc", "damage", 1.0) > 1.74 && sh_map_settings_float("cccccccc", "damage", 1.0) < 1.76);
        str = sh_map_settings_string("cccccccc", "banner", "default");
        assert(str && !strcmp(str, "Arena \"One\""));
        free(str);
        str = sh_map_settings_string("cccccccc", "mode", "normal");
        assert(str && !strcmp(str, "hard"));
        free(str);
        str = sh_map_settings_string("cccccccc", "sky", "");
        assert(str && !strcmp(str, "textures/sky/mars"));
        free(str);
        assert(sh_map_settings_vec3("cccccccc", "wind", def_v3, &got_v3) == 1);
        assert(got_v3.x == 10.0 && got_v3.y == -5.5 && got_v3.z == 2.0);
        assert(sh_map_settings_color("cccccccc", "tint", def_col, &got_col) == 1);
        assert(got_col.r > 0.79 && got_col.g > 0.39 && got_col.b > 0.19 && got_col.a > 0.89);
        /* Wrong type falls back cleanly to default. */
        assert(sh_map_settings_int("cccccccc", "banner", 99) == 99);
        assert(sh_map_settings_vec3("cccccccc", "missing", def_v3, &got_v3) == 0 && got_v3.z == 3.0);

        snap = sh_map_settings_snapshot_json(&snap_len);
        assert(snap && snap_len == strlen(snap) && strstr(snap, "cccccccc/wind") && strstr(snap, "cccccccc/tint"));
        free(snap);

        saved = sh_map_settings_on_save(bare, strlen(bare), &len);
        assert(saved && valid(saved) && len == strlen(saved));
        sh_map_settings_reset();
        assert(sh_map_settings_int("cccccccc", "waves", 3) == 3);

        prepare_map_settings(saved, len);
        sh_map_settings_loaded(1);
        assert(sh_map_settings_bool("cccccccc", "enabled", 0) == 1);
        assert(sh_map_settings_int("cccccccc", "waves", 3) == 12);
        assert(sh_map_settings_vec3("cccccccc", "wind", def_v3, &got_v3) == 1 && got_v3.y == -5.5);
        assert(sh_map_settings_color("cccccccc", "tint", def_col, &got_col) == 1 && got_col.a > 0.89);
        raw = sh_map_settings_get_json("cccccccc", "sky");
        assert(raw && !strcmp(raw, "\"textures/sky/mars\""));
        free(raw);

        /* Null removes a key back to its default without disturbing siblings. */
        assert(sh_json_object_set(&changes, "cccccccc/waves", "null", 4));
        assert(sh_map_settings_apply_values(&changes));
        sh_json_object_free(&changes);
        assert(sh_map_settings_int("cccccccc", "waves", 3) == 3);
        assert(sh_map_settings_bool("cccccccc", "enabled", 0) == 1);

        HeapFree(GetProcessHeap(), 0, saved);
        sh_map_settings_reset();
    }

    /* Per-entity declaration comments persist inside the snapmap-plus settings carrier
     * without affecting vanilla maps when absent. */
    {
        static const char bare[] = MAP("0", "");
        sh_json_object cchanges = {0};
        char *saved, *snap;
        size_t len = 0, slen = 0;

        sh_map_settings_reset();
        snap = sh_map_settings_decl_comments_json(&slen);
        assert(snap && !strcmp(snap, "{}") && slen == 2);
        free(snap);

        assert(sh_json_object_set(&cchanges, "0_room/snapmaps/logic/relay_63",
                                  "[{\"kind\":\"before\",\"path\":\"edit.onlyFireOnce\",\"text\":\"// phase 2\"}]", 16));
        assert(sh_map_settings_apply_decl_comments(&cchanges));
        sh_json_object_free(&cchanges);

        saved = sh_map_settings_on_save(bare, strlen(bare), &len);
        assert(saved && valid(saved) && strstr(saved, "\"declComments\"") && strstr(saved, "phase 2"));

        sh_map_settings_reset();
        snap = sh_map_settings_decl_comments_json(&slen);
        assert(snap && !strcmp(snap, "{}"));
        free(snap);

        prepare_map_settings(saved, len);
        sh_map_settings_loaded(1);
        snap = sh_map_settings_decl_comments_json(&slen);
        assert(snap && strstr(snap, "0_room/snapmaps/logic/relay_63") && strstr(snap, "phase 2"));
        free(snap);

        /* Removing the last entity's comment returns the saved map to bare vanilla JSON. */
        assert(sh_json_object_set(&cchanges, "0_room/snapmaps/logic/relay_63", "null", 16));
        assert(sh_map_settings_apply_decl_comments(&cchanges));
        sh_json_object_free(&cchanges);
        HeapFree(GetProcessHeap(), 0, saved);

        saved = sh_map_settings_on_save(bare, strlen(bare), &len);
        assert(!saved);
        sh_map_settings_reset();
    }
    puts("map_settings_test: passed");
    return 0;
}
