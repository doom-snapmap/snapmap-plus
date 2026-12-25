/* play_view_test.c -- the Play view of a local row (modserve.h): in Play a map's own mod serves exactly what a
 * published copy of the map would carry, and a file the game asks for outside that is served all the same and
 * reported as a closure miss.
 *
 * One mod with two objects and a file nothing reaches, in a store; a map that places one of the objects.
 *   1. the view by hand: the row's view from the pin module, set on the serving index, Play;
 *   2. the same map pinned and composed (as a publish and a download do): the composition serves the same paths;
 *   3. the editor's Play entry sets the view by itself, and the Mods tab's document lists the misses.
 *
 *   play_view_test.exe
 */
#include "cache_paths.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "snapmap_plus_iface.h"
#include "modui.h"
#include "modscope.h"
#include "saved_maps.h"
#include "modlibrary.h"
#include "modserve.h"
#include "modmanifest.h"
#include "modbundle.h"
#include "modunit.h"
#include "modcache.h"
#include "modpin.h"
#include "mod_test_util.h"
#include "text.h"

#define SALT "pk7salt1"

static int failures, checks;
#define CHECK(expr) do { checks++; if (!(expr)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); failures++; } } while (0)

static char g_log[32768];
static size_t g_log_n;
void backend_log(const char *message)
{
    size_t n = message ? strlen(message) : 0;
    if (!n || g_log_n + n + 2 > sizeof g_log) return;
    memcpy(g_log + g_log_n, message, n);
    g_log_n += n;
    g_log[g_log_n++] = '\n';
    g_log[g_log_n] = 0;
}
static size_t count_of(const char *hay, const char *needle)
{
    size_t n = 0, l = strlen(needle);
    for (const char *p = hay; (p = strstr(p, needle)) != NULL; p += l) n++;
    return n;
}

int modserve_activate_bundles(const char *const *bundle_hashes, int n) { (void)bundle_hashes; (void)n; return 0; }

/* ---- the game and the editor, as far as this test needs them ---- */

static char g_root[MAX_PATH];
static int g_map_on;
static const char *g_placed[4];
static int g_placed_n;

static int game_exists(void *ctx, const char *request) { (void)ctx; return strstr(request, "mods/") ? 0 : 1; }
static sh_mb_resolver g_game = { game_exists, NULL };
static int game_where(void *ctx, const char *request, char sha[SH_MB_HASH_HEX + 1], char *source, size_t cap)
{
    (void)ctx;
    if (strstr(request, "mods/")) return 0;
    memset(sha, 'a', SH_MB_HASH_HEX);
    sha[SH_MB_HASH_HEX] = 0;
    strcpy_s(source, cap, "snap_gameresources");
    return 1;
}
static int script_ok(const char *file, int entry, const char *text, size_t len, int *line, char **what, char **todo)
{
    (void)file; (void)entry; (void)text; (void)len; (void)line; (void)what; (void)todo;
    return 1;
}

static int fake_stock(const char *request) { return strstr(request, "mods/") ? 0 : 1; }
static int fake_rescan(void) { return sh_modserve_index_build(g_root); }
static int fake_on_main(void) { return 1; }
static int fake_palette(void) { return 1; }
static int fake_refresh(sh_modserve_refresh *out) { if (out) memset(out, 0, sizeof *out); return 0; }
static int fake_map_json(char **out, size_t *len) { (void)out; (void)len; return 0; }
static const void *fake_placement_revision(unsigned long *revision) { *revision = 1; return NULL; }
static int fake_placed(sh_modui_name_fn emit, void *context)
{
    int i;
    if (!g_map_on) return -1;
    for (i = 0; i < g_placed_n; i++) emit(context, g_placed[i]);
    return g_placed_n;
}
static int fake_map_info(sh_modui_map_info *out)
{
    if (!g_map_on) return 0;
    memset(out, 0, sizeof *out);
    strcpy_s(out->local_id, sizeof out->local_id, "ABCDEF0123456789ABCD");
    out->tagged = 1;
    return 1;
}
static int fake_delete(const int *ids, int count) { (void)ids; return count; }
static int fake_remove_tag(const char *tag) { (void)tag; return 1; }
static int fake_busy(char *cause, size_t cap) { (void)cause; (void)cap; return 0; }
static void fake_toast(const char *title, const char *text) { (void)title; (void)text; }
static void fake_print(const char *line) { (void)line; }
static int fake_scope_apply(const char *phase) { (void)phase; return 1; }
static int fake_map_left(void) { return 1; }
static int fake_clear_undo(int probe) { (void)probe; return 1; }
static int fake_undo_pending(void) { return 0; }
static int fake_mark_modified(const char *label) { (void)label; return 1; }
static int fake_preload(const char *why) { (void)why; return 0; }

static void bind_fakes(void)
{
    sh_modui_engine e;
    memset(&e, 0, sizeof e);
    e.map_json = fake_map_json;
    e.map_info = fake_map_info;
    e.delete_entities = fake_delete;
    e.remove_tag = fake_remove_tag;
    e.busy = fake_busy;
    e.toast = fake_toast;
    e.print = fake_print;
    e.on_main_thread = fake_on_main;
    e.placed_names = fake_placed;
    e.placement_revision = fake_placement_revision;
    e.rescan = fake_rescan;
    e.refresh = fake_refresh;
    e.palette_rebuild = fake_palette;
    e.stock_exists = fake_stock;
    e.scope_apply = fake_scope_apply;
    e.scope_activate = fake_scope_apply;
    e.map_left = fake_map_left;
    e.clear_undo = fake_clear_undo;
    e.mark_modified = fake_mark_modified;
    e.undo_pending = fake_undo_pending;
    e.launch_preload = fake_preload;
    sh_modui_bind(&e);
}

static char *fetch(void)
{
    int needed = 0;
    unsigned gen = 0;
    char *buf;
    if (sh_modui_fetch(NULL, 0, &needed, &gen) != -1 || needed <= 0) return NULL;
    buf = (char *)malloc((size_t)needed + 1);
    if (!buf) return NULL;
    if (sh_modui_fetch(buf, needed + 1, &needed, &gen) != 1) { free(buf); return NULL; }
    return buf;
}
static char *list_doc(void) { return sh_modui_list() < 0 ? NULL : fetch(); }

/* ---- the mod ---- */

static void put_binary(const char *folder, const char *rel, const char *name, size_t pad, unsigned seed)
{
    char path[MAX_PATH * 2];
    FILE *f = NULL;
    size_t i;
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", folder, rel);
    mt_mkdirs_for(path);
    if (fopen_s(&f, path, "wb") || !f) return;
    for (i = 0; i < pad; i++) fputc((int)((i * 7 + seed) % 251), f);
    if (name) { fputc(0, f); fwrite(name, 1, strlen(name), f); fputc(0, f); }
    for (i = 0; i < 64; i++) fputc(0, f);
    fclose(f);
}

/* An object: entityDef -> model (a binary naming its material) -> material -> image, and its Toybox row. */
static void add_object(const char *folder, const char *n, size_t pad)
{
    char rel[MAX_PATH], text[1024], spell[128];
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "entities\\%s.decl", n);
    _snprintf_s(text, sizeof text, _TRUNCATE,
                "{\n\tinherit = \"snapmaps/props/crate\";\n\tedit = {\n\t\trenderModelInfo = {\n"
                "\t\t\tmodel = \"mods/" SALT "/models/%s.lwo\";\n\t\t}\n\t}\n}\n", n);
    mt_write(folder, rel, text);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "meshes\\models\\%s.bmodel", n);
    _snprintf_s(spell, sizeof spell, _TRUNCATE, "mods/" SALT "/%s_skin", n);
    put_binary(folder, rel, spell, pad, 1);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "materials\\%s_skin.decl", n);
    _snprintf_s(text, sizeof text, _TRUNCATE, "{\ndiffusemap\t\"mods/" SALT "/%s_d.tga\"\n}\n", n);
    mt_write(folder, rel, text);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "images\\%s_d.bimage", n);
    put_binary(folder, rel, NULL, pad, 3);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "decls\\snapeditorentitydef\\%s_row.decl", n);
    _snprintf_s(text, sizeof text, _TRUNCATE,
                "{\n\tinherit = \"action/door/open\";\n\tedit = {\n\t\tentityDef = \"mods/" SALT "/%s\";\n"
                "\t\tname = \"#str_%s_name\";\n\t}\n}\n", n, n);
    mt_write(folder, rel, text);
}

#define LOOSE_FILE    "materials/loose.decl"
#define LOOSE_REQUEST "generated/decls/material/mods/" SALT "/loose.decl"
#define CRATE_REQUEST "generated/decls/entitydef/mods/" SALT "/crate.decl"
#define BARREL_REQUEST "generated/decls/entitydef/mods/" SALT "/barrel.decl"

static int served(const char *request, const char *by)
{
    sh_modserve_hit hit;
    memset(&hit, 0, sizeof hit);
    if (!sh_modserve_lookup(request, &hit)) return 0;
    return !by || (hit.bundle_hash && !_stricmp(hit.bundle_hash, by));
}

typedef struct seen_misses { int n; int loose, barrel; char fix[96]; } seen_misses;
static void miss_row(void *context, const sh_modserve_miss *m)
{
    seen_misses *s = (seen_misses *)context;
    s->n++;
    if (!strcmp(m->file, LOOSE_FILE) && !strcmp(m->request, LOOSE_REQUEST) && !strcmp(m->salt, SALT)) {
        char *fix = sh_modserve_closure_fix(m->file);
        s->loose++;
        strncpy_s(s->fix, sizeof s->fix, fix ? fix : "", _TRUNCATE);
        free(fix);
    }
    if (!strcmp(m->file, "entities/barrel.decl")) s->barrel++;
}

static int opens(const char *request)
{
    unsigned char *bytes = NULL;
    size_t len = 0;
    int r = sh_modserve_open(request, &bytes, &len);
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    return r == 1 && len > 0;
}

#define BODY_SALT "hands123"
#define BODY_DEF "mods/" BODY_SALT "/player_tp_body_bare"
#define BODY_MODEL "mods/" BODY_SALT "/tp_body_bare.md6"
#define BODY_PARENT "generated/decls/md6def/player/mp/parent.md6.decl"
#define BODY_INIT "{\n init {\n mesh \"md6/campaign/body.md6mesh\"\n skeleton \"md6/campaign/rig.md6skl\"\n" \
                  " anim \"md6/campaign/idle.md6anim\"\n }\n}\n"
static const char *const body_assets[] = {
    "generated/basemodel/md6/campaign/body.bmd6model",
    "generated/skeleton/md6/campaign/rig.bmd6skl",
    "cooked/anim/md6/campaign/idle.bmd6anim"
};

static const char *body_stock(void *ctx, const char *request)
{
    if (!_stricmp(request, SH_MB_REGISTRY_PLAYER))
        return *(int *)ctx ? "{ edit = { handsModelMPUseDoomHands = \"player/old.md6\"; } }" :
                             "{ edit = { thirdPersonBodyMPUseDoomHands = \"player/body\"; } }";
    if (!_stricmp(request, BODY_PARENT)) return BODY_INIT;
    for (size_t i = 0; i < 3; i++) if (!_stricmp(request, body_assets[i])) return body_assets[i];
    return NULL;
}

static int body_identify(void *ctx, const char *request, char *sha, unsigned long long *size)
{
    const char *s = body_stock(ctx, request);
    if (!s) return SH_MB_STOCK_ABSENT;
    *size = strlen(s);
    sh_mb_sha256_hex(s, strlen(s), sha);
    return SH_MB_STOCK_OK;
}

static int body_read(void *ctx, const char *request, const char *sha, unsigned char **bytes, size_t *len)
{
    const char *s = body_stock(ctx, request);
    (void)sha;
    if (!s) return SH_MB_STOCK_ABSENT;
    *len = strlen(s);
    *bytes = HeapAlloc(GetProcessHeap(), 0, *len + 1);
    if (!*bytes) return SH_MB_STOCK_UNAVAILABLE;
    memcpy(*bytes, s, *len + 1);
    return SH_MB_STOCK_OK;
}

static int body_container(void *ctx, const char *request, const char *sha, char *out, size_t cap)
{
    (void)sha;
    if (!body_stock(ctx, request)) return SH_MB_STOCK_ABSENT;
    strcpy_s(out, cap, !_stricmp(request, SH_MB_REGISTRY_PLAYER) || !_stricmp(request, BODY_PARENT)
                       ? "snap_gameresources" : "gameresources");
    return SH_MB_STOCK_OK;
}

/* Exercise the same shared files with a card and without one. */
static void test_membership(int placeable)
{
    static const char empty[] = "{\"entities\":[]}";
    static const char placed[] = "{\"entities\":[{\"entityDef\":{\"className\":\"idSnapEntity\",\"inherit\":\"mods/ruleonly/piece\"}}]}";
    static const char legacy[] = "{\"entities\":[],\"snapmap-plus\":{\"format\":3,\"mods\":[{\"mod\":\"ruleonly\","
        "\"local\":true,\"name\":\"Shared\",\"size\":5,\"roots\":[\"rule/lost\",\"map\",\"mods/ruleonly/piece\"]}]}}";
    static const char piece[] = "generated/decls/entitydef/mods/ruleonly/piece.decl";
    static const char card[] = "generated/decls/snapeditorentitydef/mods/ruleonly/piece_row.decl";
    static const char script[] = "mods/ruleonly/scripts/global.lua";
    int mixed = 0, complete = 0;
    sh_mb_stock_ops stock = { &mixed, NULL, body_identify, NULL, body_read, body_container };
    char folder[MAX_PATH * 2], content[MAX_PATH * 2], *why = NULL;
    sh_mb_bundle b = {0};
    sh_modmanifest_row row = {0};
    sh_modmanifest_list pin = {0};
    sh_modpin_result pr = {0};
    const char *map = placeable ? placed : empty;
    size_t len = 0;
    unsigned rejected = 0;
    printf("-- Editor, Play, save and cached Play for %s\n", placeable ? "a placed mod" : "a whole-map mod");
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\ruleset", g_root);
    _snprintf_s(content, sizeof content, _TRUNCATE, "%s\\content", mt_cache_dir(g_root));
    mt_write(folder, "mod.json", "{\"name\":\"Shared\",\"requirements\":{\"cvars\":{\"g_gravity\":\"300\"}},"
             "\"strings\":{\"en\":{\"piece_name\":\"Piece\"}}}");
    if (placeable) {
        mt_write(folder, "entities\\piece.decl", "{ edit = {} }");
        mt_write(folder, "materials\\tint.decl", "{\n}\n");
        mt_write(folder, "decls\\snapeditorentitydef\\piece_row.decl",
                 "{ edit = { entityDef = \"mods/ruleonly/piece\"; name = \"#str_piece_name\"; } }");
    }
    mt_write(folder, "native\\generated\\decls\\entitydef\\player\\coop.decl",
             "{ edit = { thirdPersonBodyMPUseDoomHands = \"player/new\"; } }");
    mt_write(folder, "scripts\\global.lua", "api = 1\nlocal height = 1\n");
    sh_mb_set_stock_ops(&stock);
    CHECK(sh_mb_build(folder, "ruleonly", &g_game, &b) && !b.errors);
    if (b.errors) { fprintf(stderr, "shared: %s\n", sh_mb_first_cause(&b)); goto done; }
    CHECK(sh_mb_placeable(&b) == placeable);
    CHECK(sh_mb_write(&b, folder, &why));
    CHECK(sh_modserve_index_build(g_root) >= 0);
    sh_modscope_set_rule_view_source(sh_modpin_row_rule_view);
    sh_modmanifest_set_carries(sh_modserve_root_carries);
    strcpy_s(row.salt, sizeof row.salt, "ruleonly");
    strcpy_s(row.build, sizeof row.build, b.hash);
    CHECK(sh_modmanifest_row_set_name(&row, "Shared"));
    CHECK(sh_modserve_root_carries(row.salt, "map") == !placeable);
    CHECK(sh_modserve_root_carries("absent01", "map") == -1);
    g_placed[0] = "mods/ruleonly/piece";
    g_map_on = 1;
    sh_modmanifest_reset();
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    {
        char **off = NULL;
        size_t count = 0;
        int held_script = 0, held_player = 0;
        CHECK(sh_modpin_row_rule_view(&row, b.hash, &off, &count, &why));
        for (size_t i = 0; i < count; i++) {
            held_script |= !_stricmp(off[i], script);
            held_player |= !_stricmp(off[i], SH_MB_REGISTRY_PLAYER);
        }
        CHECK(held_script == !placeable && held_player == !placeable);
        sh_modpin_view_free(off, count);
    }
    if (placeable) {
        static const char tint[] = "generated/decls/material/mods/ruleonly/tint.decl";
        sh_modmanifest_list assets = {0};
        g_placed[0] = "mods/ruleonly/tint";
        g_placed_n = 1;
        (void)sh_modscope_now_declared("material referenced");
        CHECK(sh_modmanifest_rows_for(g_placed, 1, &assets) == 1 && !assets.rows[0].uses_map);
        sh_modmanifest_list_free(&assets);
        (void)sh_modserve_scope_source(SH_MODSERVE_AT_PLAY);
        CHECK(served(tint, b.hash) && !served(piece, b.hash) && served(script, b.hash));
        CHECK(sh_modserve_requirements() > 0 && opens(SH_MB_REGISTRY_PLAYER));
        (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
        g_placed[0] = "mods/ruleonly/piece";
    }
    for (int step = 0; step < 4; step++) {
        sh_modmanifest_list active = {0};
        int on = step & 1;
        g_placed_n = placeable && on;
        if (placeable && step == 1) sh_modmanifest_prepare_load(legacy, sizeof legacy - 1);
        if (!placeable && on) CHECK(sh_modmanifest_current_use_map(&row) == 1);
        if (!placeable && step == 2) CHECK(sh_modmanifest_current_remove_mod(row.salt) == 1);
        (void)sh_modscope_now_declared("membership changed");
        CHECK(sh_modmanifest_rows_for(g_placed, g_placed_n, &active) == on && active.count == (size_t)on);
        if (active.count) CHECK(active.rows[0].name_count == (size_t)g_placed_n && active.rows[0].uses_map == !placeable);
        sh_modmanifest_list_free(&active);
        if (placeable) CHECK(served(piece, b.hash) && served(card, b.hash));
        CHECK(served(script, b.hash) == on);
        CHECK(sh_modserve_rule_withdrawn(b.hash, script) == !on);
        CHECK((sh_modserve_requirements() > 0) == on);
        CHECK(opens(SH_MB_REGISTRY_PLAYER) == on);
        (void)sh_modserve_scope_source(SH_MODSERVE_AT_PLAY);
        CHECK(served(piece, b.hash) == g_placed_n);
        CHECK(sh_modserve_script_files(row.salt, NULL, NULL) == on && served(script, b.hash) == on);
        CHECK((sh_modserve_requirements() > 0) == on);
        CHECK(opens(SH_MB_REGISTRY_PLAYER) == on);
        (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
        (void)sh_modscope_now_declared("back in editor");
        if (!on) {
            char *saved = sh_modmanifest_on_save(empty, sizeof empty - 1, &len);
            CHECK(!saved && !sh_modmanifest_current(NULL));
            if (saved) HeapFree(GetProcessHeap(), 0, saved);
        }
    }
    char *saved = sh_modmanifest_on_save(map, strlen(map), &len);
    CHECK(saved && !strstr(saved, "rule/") && sh_modmanifest_read(saved, len, &pin, &rejected) == 1 && !rejected);
    if (saved) HeapFree(GetProcessHeap(), 0, saved);
    CHECK(sh_modpin_rows(&pin, map, strlen(map), content, &pr) == 1 && pin.count == 1);
    if (pin.count == 1) {
        sh_modmanifest_row *r = &pin.rows[0];
        int shared = 0;
        CHECK(r->pinned && !r->missing_count && r->uses_map == !placeable);
        for (size_t i = 0; i < r->unit_count; i++)
            if (!strcmp(r->roots[i], placeable ? "support" : "map")) shared++;
        CHECK(shared == 1 && r->unit_count == (size_t)(1 + placeable));
        char *names[] = { "mods/ruleonly/piece" };
        sh_cache_on_load(&pin, names, g_placed_n);
        CHECK(sh_cache_composed(r->build, &complete) && complete);
        CHECK(sh_modserve_index_build(g_root) >= 0);
        const char *hashes[] = {r->build};
        sh_modserve_scope_views(NULL, 0);
        (void)sh_modserve_scope_set(hashes, 1, 1);
        (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
        CHECK(served(piece, r->build) == placeable && served(script, r->build));
        CHECK(sh_modserve_requirements() > 0 && opens(SH_MB_REGISTRY_PLAYER));
    }
done:
    g_placed_n = 0;
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    sh_modmanifest_reset();
    (void)sh_modscope_now_declared("removed");
    sh_modpin_result_free(&pr);
    sh_modmanifest_list_free(&pin);
    sh_modmanifest_row_free(&row);
    sh_modmanifest_set_carries(NULL);
    sh_modscope_set_rule_view_source(NULL);
    sh_mb_free(&b);
    sh_mb_set_stock_ops(NULL);
    free(why);
}

/* A whole-map player edit keeps its referenced helper. */

static void test_body_edit(int mixed)
{
    sh_mb_stock_ops stock = { &mixed, NULL, body_identify, NULL, body_read, body_container };
    char folder[MAX_PATH * 2], content[MAX_PATH * 2], **off = NULL, *why = NULL;
    sh_mb_bundle b = {0};
    sh_modmanifest_list pin = {0};
    sh_modmanifest_row row = {0};
    sh_modpin_result result = {0};
    sh_unit_env env = { game_where, NULL };
    sh_unit map = {0}, support = {0};
    size_t n = 0;
    sh_unit *owner = &map, *other = &support;
    int pinned = 0;
    printf("-- player edit keeps its helper and %s campaign files in Play and Publish\n", mixed ? "inherited" : "direct");
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\hands", g_root);
    /* No editor JSON tiles. The builder assembles an empty editor list. */
    mt_write(folder, "mod.json", "{\"name\":\"Bare Hands\"}");
    mt_write(folder, "native\\generated\\decls\\entitydef\\player\\coop.decl",
             mixed ? "{ edit = { handsModelMPUseDoomHands = \"player/new.md6\"; "
                     "thirdPersonBodyMPUseDoomHands = \"" BODY_DEF "\"; } }" :
             "{ edit = { thirdPersonBodyMPUseDoomHands = \"" BODY_DEF "\"; } }");
    mt_write(folder, "entities\\player_tp_body_bare.decl",
             "{ edit = { renderModelInfo = { model = \"" BODY_MODEL "\"; } } }");
    mt_write(folder, "meshes\\tp_body_bare.md6.decl",
             mixed ? "{\n init {\n inherit \"player/mp/parent.md6\"\n }\n}\n" : BODY_INIT);
    mt_write(folder, "entities\\unplaced.decl", "{ edit = {} }");
    sh_mb_set_stock_ops(&stock);
    CHECK(sh_mb_build(folder, BODY_SALT, &g_game, &b) && !b.errors);
    if (b.errors) { fprintf(stderr, "body: %s\n", sh_mb_first_cause(&b)); goto done; }
    CHECK(b.file_count == 7 && b.scope_rule == 1 + (unsigned)mixed && !b.scope_support);
    CHECK(sh_mb_write(&b, folder, &why));
    CHECK(sh_modserve_index_build(g_root) >= 0);
    if (mixed) {
        /* Selecting banks must work without a stock reader. Its reduced
         * model edges cannot hide inherited campaign files from the next
         * Play view or publication in the same process. */
        sh_unit trace = {0};
        sh_unit_forget();
        sh_mb_set_stock_ops(NULL);
        sh_unit_bank_reader *reader = sh_unit_bank_open(&b, folder);
        CHECK(reader && sh_unit_bank_trace(reader, SH_UNIT_ROOT_MAP, &trace, &why));
        sh_unit_bank_close(reader);
        CHECK(!trace.manifest && !trace.hash[0]);
        sh_unit_free(&trace);
        sh_mb_set_stock_ops(&stock);
    }
    strcpy_s(row.salt, sizeof row.salt, BODY_SALT);
    strcpy_s(row.build, sizeof row.build, b.hash);
    row.uses_map = 1;
    CHECK(sh_modpin_row_view(&row, b.hash, &off, &n, &why));
    CHECK(n == 1 && !strcmp(off[0], "generated/decls/entitydef/mods/" BODY_SALT "/unplaced.decl"));
    CHECK(sh_unit_of(&b, folder, SH_UNIT_ROOT_SUPPORT, &env, &support, &why));
    CHECK(sh_unit_of(&b, folder, SH_UNIT_ROOT_MAP, &env, &map, &why));
    for (size_t i = 0; i < b.file_count; i++) {
        const sh_mb_file *f = &b.files[i];
        CHECK(other->keep && !other->keep[i]);
        CHECK(owner->keep && owner->keep[i] == (strcmp(f->path, "entities/unplaced.decl") != 0));
        if (!strcmp(f->request, SH_MB_REGISTRY_PLAYER)) CHECK(f->edited && f->cls == SH_MB_CLASS_REPLACE);
    }
    for (size_t i = 0; i < 3; i++) CHECK(owner->manifest && strstr(owner->manifest, body_assets[i]));
    CHECK(sh_modmanifest_list_add(&pin, &row));
    _snprintf_s(content, sizeof content, _TRUNCATE, "%s\\content", mt_cache_dir(g_root));
    CHECK(sh_modpin_rows(&pin, "{}", 2, content, &result) >= 0 && pin.count == 1 && pin.rows[0].pinned);
    for (size_t i = 0; pin.count && i < pin.rows[0].unit_count; i++)
        if (!strcmp(pin.rows[0].roots[i], SH_UNIT_ROOT_MAP))
            pinned = !strcmp(pin.rows[0].units[i], owner->hash);
    CHECK(pinned);
done:
    if (why) fprintf(stderr, "body: %s\n", why);
    free(why);
    sh_modpin_view_free(off, n);
    sh_unit_free(&support);
    sh_unit_free(&map);
    sh_modpin_result_free(&result);
    sh_modmanifest_list_free(&pin);
    sh_mb_free(&b);
    sh_mb_set_stock_ops(NULL);
}

static void test_editor_boards(void)
{
    char folder[MAX_PATH * 2], *why = NULL;
    sh_mb_bundle b = {0};
    const char *square1 = "virtualtextures/mods/vtlocal0/board_sq1.mega2";
    const char *square6 = "virtualtextures/mods/vtlocal0/board_sq6.mega2";
    const char *square11 = "virtualtextures/mods/vtlocal0/board_sq11.mega2";
    const char *second = "generated/decls/material/mods/vtlocal0/second.decl";
    printf("-- editor boards follow placements plus the current preview, independent of catalog visibility\n");
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\vtlocal0", g_root);
    mt_write(folder, "mod.json", "{\"name\":\"Two materials\"}");
    mt_write(folder, "materials\\first.decl",
             "{\nlandpagefile \"mods/vtlocal0/board\"\nvirtualmapping { 0.25, 0.25, 0.0, 0.0 }\n}\n");
    mt_write(folder, "materials\\second.decl",
             "{\nlandpagefile \"mods/vtlocal0/board\"\nvirtualmapping { 0.25, 0.25, 0.25, 0.25 }\n}\n");
    put_binary(folder, "virtual-textures\\board_sq1.mega2", NULL, 100, 1);
    put_binary(folder, "virtual-textures\\board_sq6.mega2", NULL, 100, 2);
    put_binary(folder, "virtual-textures\\board_sq11.mega2", NULL, 100, 3);
    CHECK(sh_mb_build(folder, "vtlocal0", &g_game, &b) && !b.errors);
    CHECK(sh_mb_write(&b, folder, &why));
    CHECK(sh_modserve_index_build(g_root) >= 0);
    g_map_on = 1;
    g_placed_n = 0;
    sh_modmanifest_reset();
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    (void)sh_modscope_now_declared("empty editor");
    CHECK(served(second, b.hash) && !served(square1, NULL) && !served(square6, NULL));
    sh_modscope_vt_preview("mods/vtlocal0/second");
    (void)sh_modscope_poll_main(NULL);
    CHECK(served(square1, b.hash) && served(square6, b.hash) && !served(square11, NULL));
    CHECK(sh_modserve_vt_preview_only(b.hash, square1) && sh_modserve_scope_hashes(NULL, 0) == 0);
    sh_modscope_vt_preview(NULL);
    (void)sh_modscope_poll_main(NULL);
    CHECK(!served(square1, NULL) && !served(square6, NULL));
    g_placed[0] = "mods/vtlocal0/first";
    g_placed_n = 1;
    (void)sh_modscope_now_declared("one placed");
    CHECK(served(square1, b.hash) && !served(square6, NULL) && served(second, b.hash));
    sh_modscope_vt_preview("mods/vtlocal0/second");
    (void)sh_modscope_poll_main(NULL);
    CHECK(!sh_modserve_vt_preview_only(b.hash, square1) && sh_modserve_vt_preview_only(b.hash, square6));
    (void)sh_modserve_scope_source(SH_MODSERVE_AT_PLAY);
    CHECK(served(square1, b.hash) && !opens(square6) && !opens(square11));
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    (void)sh_modscope_now_declared("back in editor");
    (void)sh_modscope_poll_main(NULL);
    CHECK(served(square1, b.hash) && !served(square6, NULL) && served(second, b.hash));
    g_placed_n = 0;
    (void)sh_modscope_now_declared("last removed");
    CHECK(!served(square1, NULL) && !served(square6, NULL) && served(second, b.hash));
    free(why);
    sh_mb_free(&b);
}

int main(void)
{
    char tmp[MAX_PATH], dir[MAX_PATH * 2], folder[MAX_PATH * 2], content[MAX_PATH * 2], local_hash[SH_MB_HASH_HEX + 1];
    sh_mb_bundle b;
    sh_modmanifest_list rows;
    sh_modmanifest_row row;
    unsigned char *in_local = NULL, *in_pinned = NULL;
    char **off = NULL, *why = NULL, *cause = NULL;
    const char *hashes[1];
    size_t noff = 0, i, differ = 0, local_count = 0;

    if (!mt_temp_dir("playview", tmp, sizeof tmp)) { fprintf(stderr, "no temp dir\n"); return 2; }
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\store", tmp);
    CreateDirectoryA(dir, NULL);
    _snprintf_s(g_root, sizeof g_root, _TRUNCATE, "%s\\store\\mods", tmp);
    CreateDirectoryA(g_root, NULL);
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\saves", tmp);
    CreateDirectoryA(dir, NULL);
    sh_saved_maps_set_root(dir);
    CHECK(sh_ms_set_root(g_root));
    sh_mb_set_script_check(script_ok);
    bind_fakes();
    sh_modpin_set_game(game_where, NULL);
    sh_cache_set_resolver(&g_game);
    sh_cache_set_mods_root(g_root);
    sh_modserve_set_blob_source(sh_cache_file_source, sh_cache_local_changed);
    sh_modui_set_view_source(sh_modpin_row_view, sh_modpin_view_free);

    /* the mod: a crate and a barrel, and a material nothing names */
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\props", g_root);
    mt_write(folder, "mod.json",
             "{\n  \"name\": \"Props\",\n  \"strings\": { \"en\": { \"crate_name\": \"Crate\", \"barrel_name\": \"Barrel\" } }\n}\n");
    add_object(folder, "crate", 200);
    add_object(folder, "barrel", 3000);
    mt_write(folder, "materials\\loose.decl", "{\ndiffusemap\t\"textures/stock/rust.tga\"\n}\n");
    memset(&b, 0, sizeof b);
    CHECK(sh_mb_build(folder, SALT, &g_game, &b) && !b.errors);
    if (b.errors) { fprintf(stderr, "build: %s\n", sh_mb_first_cause(&b)); return 1; }
    CHECK(sh_mb_write(&b, folder, &cause));
    free(cause);
    strcpy_s(local_hash, sizeof local_hash, b.hash);
    CHECK(sh_modserve_index_build(g_root) >= 0);
    sh_modserve_scope_enable(1);

    /* the map's row of the mod: local, placing the crate */
    memset(&rows, 0, sizeof rows);
    memset(&row, 0, sizeof row);
    strcpy_s(row.salt, sizeof row.salt, SALT);
    strcpy_s(row.build, sizeof row.build, local_hash);
    CHECK(sh_modmanifest_list_add(&rows, &row) && sh_modmanifest_row_add_name(&rows.rows[0], "mods/" SALT "/crate"));

    printf("-- in the editor a local row serves its whole folder\n");
    hashes[0] = local_hash;
    (void)sh_modserve_scope_set(hashes, 1, 1);
    CHECK(served(CRATE_REQUEST, local_hash) && served(BARREL_REQUEST, local_hash) && served(LOOSE_REQUEST, local_hash));

    printf("-- in Play it serves what the map places of it, and the mod's support unit\n");
    CHECK(sh_modpin_row_view(&rows.rows[0], local_hash, &off, &noff, &why) && noff > 0);
    if (why) fprintf(stderr, "view: %s\n", why);
    free(why);
    {
        sh_modserve_view view;
        memset(&view, 0, sizeof view);
        view.play = 1;
        view.hash = local_hash;
        view.off = (const char *const *)off;
        view.noff = noff;
        sh_modserve_scope_views(&view, 1);
    }
    /* the editor still serves it whole: a view is a Play's */
    (void)sh_modserve_scope_set(hashes, 1, 1);
    CHECK(served(BARREL_REQUEST, local_hash) && served(LOOSE_REQUEST, local_hash));
    CHECK(!sh_modserve_level_hides("mods/" SALT "/barrel"));
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
    CHECK(!sh_modserve_level_hides("mods/" SALT "/crate"));
    CHECK(sh_modserve_level_hides("mods/" SALT "/barrel"));
    CHECK(served(CRATE_REQUEST, local_hash));
    CHECK(served("generated/decls/material/mods/" SALT "/crate_skin.decl", local_hash));
    CHECK(!served(BARREL_REQUEST, NULL) && !served(LOOSE_REQUEST, NULL));
    CHECK(!served("generated/decls/material/mods/" SALT "/barrel_skin.decl", NULL));
    in_local = (unsigned char *)calloc(b.file_count + 1, 1);
    in_pinned = (unsigned char *)calloc(b.file_count + 1, 1);
    if (!in_local || !in_pinned) return 2;
    for (i = 0; i < b.file_count; i++) { in_local[i] = (unsigned char)served(b.files[i].request, NULL); local_count += in_local[i]; }
    CHECK(local_count > 0 && local_count < b.file_count);

    printf("-- a closure miss: the game asks for a file outside the view; it is served and recorded\n");
    {
        seen_misses s;
        g_log_n = 0;
        g_log[0] = 0;
        CHECK(opens(LOOSE_REQUEST));
        CHECK(count_of(g_log, "MODS: closure miss: Props: the game read " LOOSE_FILE) == 1);
        CHECK(strstr(g_log, "uses(\"materials/loose\")") != NULL);
        CHECK(opens(LOOSE_REQUEST) && count_of(g_log, "closure miss") == 1);   /* once per file */
        CHECK(opens(BARREL_REQUEST) && count_of(g_log, "closure miss") == 2);
        CHECK(opens(CRATE_REQUEST) && count_of(g_log, "closure miss") == 2);    /* in the view: no miss */
        CHECK(!opens("generated/decls/material/mods/" SALT "/nothing.decl") && count_of(g_log, "closure miss") == 2);
        CHECK(!served(LOOSE_REQUEST, NULL));   /* a miss changes no listing */
        memset(&s, 0, sizeof s);
        CHECK(sh_modserve_closure_misses(SALT, miss_row, &s) == 2 && s.n == 2 && s.loose == 1 && s.barrel == 1);
        CHECK(!strcmp(s.fix, "uses(\"materials/loose\")"));
        memset(&s, 0, sizeof s);
        CHECK(sh_modserve_closure_misses("othersal", miss_row, &s) == 0);
    }

    printf("-- the same map pinned and composed serves the same paths\n");
    {
        sh_modmanifest_list pin;
        sh_modpin_result pr;
        sh_modserve_bundle_ref ref;
        char *placed[1] = { "mods/" SALT "/crate" };
        int complete = 0;
        memset(&pin, 0, sizeof pin);
        memset(&pr, 0, sizeof pr);
        memset(&ref, 0, sizeof ref);
        CHECK(sh_modmanifest_list_add(&pin, &rows.rows[0]));
        _snprintf_s(content, sizeof content, _TRUNCATE, "%s\\content", mt_cache_dir(g_root));
        CHECK(sh_modpin_rows(&pin, "{}", 2, content, &pr) >= 0 && pin.count == 1 && pin.rows[0].pinned);
        if (pr.count && pr.rows[0].why) fprintf(stderr, "pin: %s\n", pr.rows[0].why);
        sh_cache_on_load(&pin, placed, 1);
        CHECK(sh_cache_composed(pin.rows[0].build, &complete) && complete);
        CHECK(sh_modserve_index_build(g_root) >= 0);
        CHECK(sh_modserve_row_build(&pin.rows[0], &ref) && ref.place && !strcmp(ref.place, SH_MODSERVE_CONTENT));
        sh_modserve_scope_views(NULL, 0);
        hashes[0] = ref.hash;
        (void)sh_modserve_scope_set(hashes, 1, 1);
        (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
        CHECK(served(CRATE_REQUEST, ref.hash) && !served(BARREL_REQUEST, NULL) && !served(LOOSE_REQUEST, NULL));
        CHECK(!sh_modserve_level_hides("mods/" SALT "/crate"));
        CHECK(sh_modserve_level_hides("mods/" SALT "/barrel"));
        {
            /* the composition is a view: its files are read where the content cache or the local mod holds them,
             * and nothing was copied or linked for it */
            sh_modserve_hit hit;
            char cache_files[MAX_PATH * 2], served_dir[MAX_PATH * 2], pattern[MAX_PATH * 2];
            WIN32_FIND_DATAA fd;
            HANDLE h;
            int folders = 0;
            memset(&hit, 0, sizeof hit);
            _snprintf_s(cache_files, sizeof cache_files, _TRUNCATE, "%s\\content\\files\\", mt_cache_dir(g_root));
            CHECK(sh_modserve_lookup(CRATE_REQUEST, &hit) && hit.disk_path && hit.file_hash);
            if (hit.disk_path && hit.file_hash) {
                char *source = sh_cache_file_source(hit.file_hash, hit.size);
                CHECK(source && !_stricmp(hit.disk_path, source));
                CHECK(strstr(hit.disk_path, folder) && !strstr(hit.disk_path, cache_files));
                free(source);
            }
            CHECK(opens(CRATE_REQUEST));
            _snprintf_s(served_dir, sizeof served_dir, _TRUNCATE, "%s\\content\\served", mt_cache_dir(g_root));
            CHECK(hit.disk_path && _strnicmp(hit.disk_path, served_dir, strlen(served_dir)) != 0);
            _snprintf_s(pattern, sizeof pattern, _TRUNCATE, "%s\\*", served_dir);
            h = FindFirstFileA(pattern, &fd);
            while (h != INVALID_HANDLE_VALUE) {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && strstr(fd.cFileName, ".tmp-")) folders++;
                if (!FindNextFileA(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
            }
            CHECK(folders == 0);
            CHECK(mt_view(g_root, pin.rows[0].build)[0]);
        }
        for (i = 0; i < b.file_count; i++) {
            in_pinned[i] = (unsigned char)served(b.files[i].request, NULL);
            if (in_pinned[i] != in_local[i]) {
                differ++;
                fprintf(stderr, "  %s: local %d, pinned %d\n", b.files[i].request, in_local[i], in_pinned[i]);
            }
        }
        CHECK(differ == 0);
        /* An edit cannot satisfy the pin. Restoring the one missing blob recovers published bytes. */
        {
            unsigned char *before = NULL, *after = NULL;
            size_t nb = 0, na = 0;
            char *own, sha[65];
            int damaged = 0;
            CHECK(sh_modserve_open(CRATE_REQUEST, &before, &nb) == 1 && nb > 0);
            own = before ? (char *)calloc(nb + 1, 1) : NULL;
            if (own) memcpy(own, before, nb);
            mt_write(folder, "entities\\crate.decl", "{\n\tinherit = \"snapmaps/props/barrel\";\n}\n");
            CHECK(sh_cache_composed(pin.rows[0].build, &complete) && !complete);
            CHECK(sh_modserve_open_disk(CRATE_REQUEST, &after, &na) == -1 && !after && !na);
            sh_mb_sha256_hex(before, nb, sha);
            CHECK(before && sh_cache_import_blob(sha, before, nb, &damaged) && !damaged);
            CHECK(sh_cache_composed(pin.rows[0].build, &complete) && complete);
            CHECK(sh_modserve_index_build(g_root) >= 0);
            (void)sh_modserve_scope_set(hashes, 1, 1);
            (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
            CHECK(sh_modserve_open(CRATE_REQUEST, &after, &na) == 1 && na == nb && before && after && !memcmp(before, after, nb));
            if (before) HeapFree(GetProcessHeap(), 0, before);
            if (after) HeapFree(GetProcessHeap(), 0, after);
            /* (the folder as it was built, for what follows) */
            if (own) mt_write(folder, "entities\\crate.decl", own);
            free(own);
            CHECK(sh_modserve_index_build(g_root) >= 0);
            (void)sh_modserve_scope_set(hashes, 1, 1);
            (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
        }
        /* outside its composition the pinned row has nothing to miss */
        g_log_n = 0;
        g_log[0] = 0;
        CHECK(!opens(LOOSE_REQUEST) && !strstr(g_log, "closure miss"));
        sh_modserve_bundle_ref_free(&ref);
        sh_modpin_result_free(&pr);
        sh_modmanifest_list_free(&pin);
    }

    printf("-- the editor's Play entry narrows the row by itself, and the Mods tab lists what Play missed\n");
    {
        char *doc;
        (void)sh_modserve_scope_set(NULL, 0, 0);
        g_placed[0] = "player/coop/player_start";
        g_placed[1] = "mods/" SALT "/crate";
        g_placed_n = 2;
        g_map_on = 1;
        (void)sh_modui_poll_main(NULL);
        CHECK(sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_EDITOR);
        CHECK(served(CRATE_REQUEST, local_hash) && served(BARREL_REQUEST, local_hash) && served(LOOSE_REQUEST, local_hash));
        g_log_n = 0;
        g_log[0] = 0;
        (void)sh_modserve_scope_source(SH_MODSERVE_AT_PLAY);
        CHECK(sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY);
        CHECK(strstr(g_log, "serves what this map places of it") != NULL);
        CHECK(served(CRATE_REQUEST, local_hash) && !served(BARREL_REQUEST, NULL) && !served(LOOSE_REQUEST, NULL));
        for (i = 0, differ = 0; i < b.file_count; i++) differ += (unsigned char)served(b.files[i].request, NULL) != in_local[i];
        CHECK(differ == 0);
        doc = list_doc();
        CHECK(doc && strstr(doc, "\"closureMisses\":[]"));   /* a new Play: the last one's misses are forgotten */
        free(doc);
        CHECK(opens(LOOSE_REQUEST));
        doc = list_doc();
        CHECK(doc && strstr(doc, "\"closureMisses\":[{\"file\":\"" LOOSE_FILE "\",\"request\":\"" LOOSE_REQUEST "\","
                                 "\"fix\":\"uses(\\\"materials/loose\\\")\"}]"));
        if (failures && doc) printf("%s\n", doc);
        free(doc);
        /* back in the editor the folder serves whole again; the misses stay for the author to read */
        (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
        (void)sh_modui_poll_main(NULL);
        CHECK(served(BARREL_REQUEST, local_hash) && served(LOOSE_REQUEST, local_hash));
        doc = list_doc();
        CHECK(doc && strstr(doc, "\"file\":\"" LOOSE_FILE "\""));
        free(doc);
    }

    sh_modpin_view_free(off, noff);
    free(in_local);
    free(in_pinned);
    sh_modmanifest_list_free(&rows);
    sh_mb_free(&b);
    test_membership(0);
    test_membership(1);
    test_body_edit(0);
    test_body_edit(1);
    test_editor_boards();
    sh_unit_forget();
    mt_remove_tree(tmp);
    if (failures) { fprintf(stderr, "play_view_test: %d of %d checks failed\n", failures, checks); return 1; }
    printf("play_view_test: %d checks passed\n", checks);
    return 0;
}
