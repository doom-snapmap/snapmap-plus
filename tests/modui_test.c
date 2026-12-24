/* modui_test.c -- tests for the Mods tab backend (modui.c) against the real store, serving index and map
 * manifest in a temporary folder: the document shape, the tab actions and console verbs, the attention
 * sentences, the player vocabulary rule and that every key the page fixture uses is one the backend writes.
 *
 *   modui_test.exe <tests\fixtures\mods\alex.r2-imp> <tests\fixtures\mods_tab_payload_v4.json>
 */
#include "heap_out.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "snapmap_plus_iface.h"
#include "modui.h"
#include "sdk.h"
#include "saved_maps.h"
#include "modlibrary.h"
#include "modserve.h"
#include "modmanifest.h"
#include "modregistry.h"
#include "mod_test_util.h"
#include "editor_delete.h"
#include "modzip.h"
#include "map_carrier.h"

static int failures, checks;
#define CHECK(expr) do { checks++; if (!(expr)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); failures++; } } while (0)

static int g_echo;
static char g_logbuf[1 << 16];   /* every backend line since the last clear */
static size_t g_logat;
void backend_log(const char *message)
{
    size_t n;
    if (g_echo && message) printf("    %s\n", message);
    if (!message) return;
    n = strlen(message);
    if (g_logat + n + 2 >= sizeof g_logbuf) g_logat = 0;
    memcpy(g_logbuf + g_logat, message, n);
    g_logat += n;
    g_logbuf[g_logat++] = '\n';
    g_logbuf[g_logat] = 0;
}
static void log_clear(void) { g_logat = 0; g_logbuf[0] = 0; }

/* Link stubs for the map-content cache (modcache.c is not in this test's sources). */
#include "modcache.h"
static char *g_raw_fixture;
static DWORD g_raw_thread;
static int g_raw_reads;
size_t sh_cache_each_rawmap(sh_cache_rawmap_fn visit, void *ctx)
{
    g_raw_thread = GetCurrentThreadId();
    g_raw_reads++;
    if (g_raw_fixture) {
        visit(ctx, "rawmaps\\Zoo.json", g_raw_fixture, strlen(g_raw_fixture));
        visit(ctx, "rawmaps\\Arena.json", g_raw_fixture, strlen(g_raw_fixture));
        visit(ctx, "rawmaps\\Zoo.json", g_raw_fixture, strlen(g_raw_fixture));
        visit(ctx, "rawmaps\\Other.json", "{}", 2);
    }
    return 0;
}
int sh_cache_each_prefab(sh_cache_prefab_fn visit, void *ctx)
{
    sh_modmanifest_list rows = {0};
    if (g_raw_fixture) {
        sh_modmanifest_read(g_raw_fixture, strlen(g_raw_fixture), &rows, NULL);
        visit(ctx, "Kit\\Door.json", &rows);
        sh_modmanifest_list_free(&rows);
    }
    return 1;
}

static sh_cache_sweep_stats g_sweep_stats;
static int g_sweeps_sync, g_last_drop_played;
int sh_cache_sweep(int drop_played, const char *const *held, size_t held_count, sh_cache_sweep_stats *out)
{
    (void)held;
    (void)held_count;
    g_sweeps_sync++;
    g_last_drop_played = drop_played;
    if (out) *out = g_sweep_stats;
    return 1;
}
/* The content report: the test sets the lines and their row tokens (a NULL row is the storage line's). */
static const char *g_cache_line[4];
static const char *g_cache_row[4];
static int g_cache_lines_n;
void sh_cache_preview_clear(sh_cache_sweep_stats *out)
{
    memset(out, 0, sizeof *out);
    out->bytes_removed = 4294967300ull;
    out->bytes_kept = 123456;
}
int sh_cache_report(sh_cache_line_fn fn, void *context)
{
    int i;
    for (i = 0; i < g_cache_lines_n; i++) fn(context, g_cache_line[i], g_cache_row[i]);
    return g_cache_lines_n;
}
/* modpin.c is not linked: whether the installed version would change what the pinned row serves (modpin.h). */
#include "modpin.h"
static int g_row_differs;
int sh_modpin_row_differs(const struct sh_modmanifest_row *row) { (void)row; return g_row_differs; }
/* A publish's pin step (modpublish.c sh_modpublish_pin_save): every local row of the save pinned to one unit. */
static int g_pins;
static int t_publish_pin(sh_modmanifest_list *rows, const char *json, size_t length)
{
    static const char UNIT[] = "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd";
    const char *roots[1] = { "entities/imp_copy" }, *units[1] = { UNIT };
    size_t i;
    (void)json; (void)length;
    g_pins++;
    for (i = 0; i < rows->count; i++)
        if (!rows->rows[i].pinned && !sh_modmanifest_row_pin(&rows->rows[i], roots, units, 1)) return 0;
    return 1;
}
char *sh_cache_storage_line(void) { return _strdup("Map content: 0 KB for 0 maps."); }
int sh_cache_sweep_kept(int drop_played, sh_cache_sweep_stats *out) { return sh_cache_sweep(drop_played, NULL, 0, out); }
static int g_sweeps_async;
static int g_sweeps_before_refusal;
void sh_cache_sweep_async(void) { g_sweeps_async++; }

/* The map manifest's load step activates bundles through the serving layer's
 * engine half; the tab only reads the record it keeps. */
static int g_activations;
static char g_act_last[8][65];   /* the last activation's builds */
static int g_act_last_n;
int modserve_activate_bundles(const char *const *bundle_hashes, int n)
{
    int i;
    if (n > 0) g_activations++;
    g_act_last_n = n;
    for (i = 0; i < n && i < 8; i++) strcpy_s(g_act_last[i], sizeof g_act_last[i], bundle_hashes[i]);
    return 0;
}

static const char *const STOCK[] = {
    "generated/decls/snapeditorentitydef/demons/demon_base.decl",
    "generated/decls/material/textures/guis/snapmaps/entity_icons/demons/imp_enc.decl",
    "generated/decls/entitydef/ai/demon/imp_coop.decl",
    "generated/decls/entitydef/ai/conductor/coop/snapmap_default.decl",   /* an extends target */
    "generated/decls/entitydef/snapmaps/placeablesnapaiencounter/imp.decl",
    "generated/decls/renderprog/skinvmtr.decl",
    "cooked/anim/md6/characters/monsters/imp/base/motion/combat/rage_taunt.bmd6anim",
    "cooked/anim/md6/characters/monsters/imp/base/motion/combat/meleeforward01.bmd6anim",
    "cooked/anim/md6/characters/monsters/imp/base/motion/combat/meleeforward02.bmd6anim",
    "cooked/anim/md6/characters/monsters/imp/base/motion/combat/idle.bmd6anim",
    "generated/decls/entitydef/monster/imp.decl",
    "generated/image/textures/test_clash.bimage",
    /* what New mod's example crate names: the game's SnapMap crate */
    "cooked/model/models/snapmaps/props/new/crate01.bmodel",
    "generated/decls/material/textures/guis/snapmaps/entity_icons/prop/crate01.decl",
    "generated/decls/snapeditorentitydef/prop/prop_base.decl",
    NULL
};
static int fake_stock(const char *request)
{
    int i;
    for (i = 0; STOCK[i]; i++) if (!strcmp(STOCK[i], request)) return 1;
    return 0;
}
static int stock_cb(void *context, const char *request) { (void)context; return fake_stock(request); }

static char g_root[MAX_PATH];
static int g_rescans;
static int fake_rescan(void) { g_rescans++; return sh_modserve_index_build(g_root); }

static int g_palette_result = 1, g_palette_calls;
static int fake_palette(void) { g_palette_calls++; return g_palette_result; }

static int g_main = 1;
static int fake_on_main(void) { return g_main; }
static int captures;
static int capture_map(sh_main_call_fn fn, void *context)
{
    int r;
    CHECK(!g_main);
    g_main = 1;
    captures++;
    sh_modui_note_changed();
    r = fn(context);
    g_main = 0;
    return r;
}

static const char *g_placed[8];
static int g_placed_count = -1;   /* -1: no editor map */
static int g_undo_mod;
static int fake_history(sh_modui_name_fn emit, void *context)
{
    if (g_undo_mod > 0) emit(context, "mods/alexrimp/imp_copy");
    return g_undo_mod;
}
static int fake_placed(sh_modui_name_fn emit, void *context)
{
    int i;
    if (g_placed_count < 0) return -1;
    for (i = 0; i < g_placed_count; i++) {
        emit(context, g_placed[i]);
        emit(context, g_placed[i]);   /* duplicates collapse */
    }
    return g_placed_count;
}



/* The refresh after a rescan (sh_modserve_refresh_after_rescan): what it
 * reports, and how often it ran. Mode 0 nothing changed, 1 applied, 2 deferred. */
static int g_refresh_mode, g_refreshes;
static int fake_refresh(sh_modserve_refresh *out)
{
    CHECK(g_main);
    g_refreshes++;
    memset(out, 0, sizeof *out);
    if (g_refresh_mode == 1) {
        out->reparsed = 3; out->reloaded = 1; out->needs_map_reload = 2; out->needs_restart = 1;
        strcpy_s(out->note, sizeof out->note, "3 decl(s) re-parsed, 1 model(s) and image(s) reloaded");
    } else if (g_refresh_mode == 2) {
        out->pending = 4;
        strcpy_s(out->note, sizeof out->note, "4 change(s) apply at the next editor pass or map load (Play is running)");
    } else strcpy_s(out->note, sizeof out->note, "no served file changed");
    return g_refresh_mode;
}

/* The open map as the editor would serialize it: entities by uniqueId, wires
 * and one Timeline's entity reference. A delete releases entities the way the
 * native Delete Selection does (their wires and references go with them). */
typedef struct fake_ent { int uid; const char *inherit, *cls, *label; int alive; } fake_ent;
static fake_ent g_ents[8];
static int g_ent_n, g_map_on, g_map_unreadable;
static int g_wire_src[8], g_wire_dst[8], g_wire_n;
static int g_tl_uid = -1, g_tl_ref = -1;      /* the Timeline and the entity it references */
static int g_module_mod;                      /* 1: an instance whose moduleName the imp mod provides */

static int ent_alive(int uid)
{
    int i;
    for (i = 0; i < g_ent_n; i++) if (g_ents[i].uid == uid) return g_ents[i].alive;
    return 0;
}

static char *map_text(size_t *len)
{
    static char t[8192];
    size_t at = 0;
    int i, first = 1, max = -1;
#define PUT(...) at += (size_t)_snprintf_s(t + at, sizeof t - at, _TRUNCATE, __VA_ARGS__)
    PUT("{\"entities\":[");
    for (i = 0; i < g_ent_n; i++) {
        if (!g_ents[i].alive) continue;
        if (g_ents[i].uid > max) max = g_ents[i].uid;
        PUT("%s{\"displayName\":\"%s\",\"entityDef\":{\"className\":\"%s\",\"inherit\":\"%s\",\"name\":\"\","
            "\"state\":{\"edit\":{\"spawnPosition\":{\"x\":1}}}},\"uniqueId\":%d}", first ? "" : ",", g_ents[i].label,
            g_ents[i].cls, g_ents[i].inherit, g_ents[i].uid);
        first = 0;
    }
    PUT("],\"instances\":[{\"moduleName\":\"%s\"}],\"targets\":{\"connections\":[",
        g_module_mod ? "mods/alexrimp/imp_copy" : "maps/modules/stock/room_a");
    for (i = 0, first = 1; i < g_wire_n; i++) {
        if (!ent_alive(g_wire_src[i]) || !ent_alive(g_wire_dst[i])) continue;
        PUT("%s%d,%d", first ? "" : ",", -(g_wire_src[i] + 1), g_wire_dst[i]);
        first = 0;
    }
    PUT("]},\"references\":{\"entityEntRefs\":{\"keyValues\":[0");
    for (i = 0; i <= (max > g_tl_uid ? max : g_tl_uid); i++) PUT(",%d", i >= g_tl_uid && g_tl_uid >= 0 && ent_alive(g_tl_uid) ? 1 : 0);
    PUT("],\"values\":[");
    if (g_tl_uid >= 0 && ent_alive(g_tl_uid)) PUT("%d", ent_alive(g_tl_ref) ? g_tl_ref : -1);
    PUT("]}},\"variables\":{\"allocCount\":[0,0,0,0,0],\"string\":[]}}");
#undef PUT
    *len = at;
    return t;
}

static int fake_map_json(char **out, size_t *len)
{
    char *t, *copy;
    if (!g_map_on && g_placed_count < 0) return 0;   /* confirmed no editor map */
    if (!g_map_on || g_map_unreadable) return -1;   /* the tab falls back to the placed names */
    t = map_text(len);
    copy = (char *)HeapAlloc(GetProcessHeap(), 0, *len + 1);
    if (!copy) return -1;
    memcpy(copy, t, *len + 1);
    *out = copy;
    return 1;
}

static int g_tagged = 1;
static const char *g_opened_from;   /* a rawmap the swap opened, not saved yet (sh_rawmap_open_unsaved) */
static int fake_map_info(sh_modui_map_info *out)
{
    if (!g_map_on) return 0;
    memset(out, 0, sizeof *out);
    /* After a rawmap open the edit still holds the borrowed saved map's ids. */
    strcpy_s(out->local_id, sizeof out->local_id, "ABCDEF0123456789ABCD");
    strcpy_s(out->cloud_id, sizeof out->cloud_id, "6ae40b378bf5037d3d63bd23");
    out->tagged = g_tagged;
    if (g_opened_from) strcpy_s(out->opened_from, sizeof out->opened_from, g_opened_from);
    return 1;
}

/* g_delete_keeps: the delete dispatches but its objects are back by the commit (an editor that did not
 * finish it, or a Ctrl+Z before the row would go). */
static int g_delete_status = SH_EDITOR_DELETE_DISPATCHED, g_delete_calls, g_deleted[16], g_deleted_n, g_delete_keeps;
static int fake_delete(const int *ids, int count)
{
    int i, k;
    CHECK(g_main);
    g_delete_calls++;
    if (g_delete_status != SH_EDITOR_DELETE_DISPATCHED) return g_delete_status;
    for (i = 0; i < count; i++) {
        if (g_deleted_n < 16) g_deleted[g_deleted_n++] = ids[i];
        for (k = 0; k < g_ent_n && !g_delete_keeps; k++) if (g_ents[k].uid == ids[i]) g_ents[k].alive = 0;
    }
    return SH_EDITOR_DELETE_DISPATCHED;
}

/* Whether the open map's list of mods (the current manifest) has a row of `salt`. */
static int current_has(const char *salt)
{
    sh_modmanifest_list rows;
    size_t i;
    int hit = 0;
    if (!sh_modmanifest_current(&rows)) return 0;
    for (i = 0; i < rows.count; i++) hit |= !_stricmp(rows.rows[i].salt, salt);
    sh_modmanifest_list_free(&rows);
    return hit;
}

static int g_tag_removals;
static int fake_remove_tag(const char *tag)
{
    if (strcmp(tag, "mods")) return -1;
    g_tag_removals++;
    if (!g_tagged) return 0;
    g_tagged = 0;
    return 1;
}

static char g_toast[600], g_print[600];
static int g_toasts;
/* The game's string table, as the test has it: one template name, in the game's language. */
static int g_labels_on;
static char *fake_label(const char *tag)
{
    if (!g_labels_on || !tag) return NULL;
    if (!strcmp(tag, "#str_snapmap_template_basic")) return _strdup("^fTemplate: ^7Basic");
    if (!strcmp(tag, "#str_only_colours")) return _strdup("^7 ^1");
    if (!strcmp(tag, "#str_names_itself")) return _strdup("#str_names_itself");
    return NULL;
}

static void fake_toast(const char *title, const char *text) { g_toasts++; _snprintf_s(g_toast, sizeof g_toast, _TRUNCATE, "%s: %s", title, text); }
static void fake_print(const char *line) { strncpy_s(g_print, sizeof g_print, line, _TRUNCATE); }

/* The undo clear (editor_undo.h): available while a map is open, how often
 * it ran, and the editor's pending delete commit the tick waits for. */
static int g_undo_clears, g_undo_available = 1, g_undo_pending;
static int fake_clear_undo(int probe)
{
    CHECK(g_main);
    if (!g_map_on) return 0;
    if (!g_undo_available) return -1;
    if (!probe) g_undo_clears++;
    return 1;
}
static int fake_undo_pending(void) { return g_undo_pending; }

/* The editor's dirty mark (editor_undo.h sh_editor_mark_modified): how often, and the last label. */
static int g_marks;
static char g_mark_label[64];
static int fake_mark_modified(const char *label)
{
    g_marks++;
    strncpy_s(g_mark_label, sizeof g_mark_label, label ? label : "", _TRUNCATE);
    return g_map_on ? 1 : 0;
}

/* The map scope's game-side apply (sh_modserve_scope_apply): how often, and the last phase. */
static int g_scope_applies;
static char g_scope_phase[64];
static int fake_scope_apply(const char *phase)
{
    g_scope_applies++;
    strncpy_s(g_scope_phase, sizeof g_scope_phase, phase ? phase : "", _TRUNCATE);
    return 1;
}

/* The activation for an author's change (sh_modserve_scope_activate). */
static int g_scope_activates;
static int fake_scope_activate(const char *phase)
{
    g_scope_activates++;
    return fake_scope_apply(phase);
}

/* modui.h map_left while the editor screen is down: 1 left (hub), 0 a menu over the map, -1 unknown. */
static int g_map_left = 1;
static int fake_map_left(void) { return g_map_left; }

static const char *g_busy;
static int fake_busy(char *cause, size_t cap)
{
    if (!g_busy) return 0;
    strcpy_s(cause, cap, g_busy);
    return 1;
}

/* The map the tests open: a vanilla start, two entities of the imp mod
 * (one named by the author), a relay wired to both, and a Timeline that
 * references the second. */
static void open_test_map(void)
{
    static const fake_ent ents[] = {
        { 0, "player/coop/player_start", "idSnapMapGameEntity_ComboStart", "", 1 },
        { 1, "mods/alexrimp/imp_copy", "idSnapEntity", "", 1 },
        { 2, "mods/alexrimp/imp_copy", "idSnapEntity", "Gate imp", 1 },
        { 3, "snapmaps/logic/relay", "idSnapEntity", "Relay", 1 },
        { 4, "snapmaps/unknown", "idTarget_Timeline", "Wave 2", 1 },
    };
    memcpy(g_ents, ents, sizeof ents);
    g_ent_n = 5;
    g_wire_n = 2;
    g_wire_src[0] = 3; g_wire_dst[0] = 1;   /* relay -> imp */
    g_wire_src[1] = 2; g_wire_dst[1] = 3;   /* gate imp -> relay */
    g_tl_uid = 4;
    g_tl_ref = 2;
    g_module_mod = 0;
    g_map_on = 1;
}

/* A hub launch's pre-load pass (modserve.h sh_modserve_launch_preload):
 * when it ran, and what the launch had set by then. */
static int g_preloads, g_preload_mode = -1;
static char g_preload_state[16], g_preload_why[40];
static int fake_preload(const char *why)
{
    g_preloads++;
    g_preload_mode = sh_modserve_scope_mode_get();
    strcpy_s(g_preload_state, sizeof g_preload_state, sh_modui_test_launch_state());
    strncpy_s(g_preload_why, sizeof g_preload_why, why ? why : "", _TRUNCATE);
    return 0;
}

/* Mod scripts: the builder's compile check (script_compile.c in the product)
 * fails a text holding BROKEN at line 4 as Lua would say it; the runtime's
 * state, log and the sound banks a restart brings in are the test's. */
static int fake_script_check(const char *file, int entry, const char *text, size_t len, int *line, char **what, char **todo)
{
    (void)file; (void)entry; (void)len;
    if (!strstr(text, "BROKEN")) return 1;
    *line = 4;
    ho_set(what, "\"end\" expected to close \"function\" on line 2");
    ho_set(todo, "correct it, then press Refresh");
    return 0;
}
static int g_script_on;                 /* the runtime knows g_script_salt */
static char g_script_salt[16];
static sh_modui_script_info g_script;
static int fake_script_info(const char *salt, sh_modui_script_info *out)
{
    if (!g_script_on || _stricmp(salt, g_script_salt)) return 0;
    *out = g_script;
    out->stop = g_script.stop ? _strdup(g_script.stop) : NULL;   /* the reader frees its copy */
    return 1;
}
static int fake_script_log(const char *salt, sh_modui_line_fn fn, void *context)
{
    if (!g_script_on || _stricmp(salt, g_script_salt)) return 0;
    fn(context, "door: switch 1 of 3");
    fn(context, "a line with \"quotes\" and a \\ backslash");
    if (g_script.stop) fn(context, g_script.stop);
    return g_script.stop ? 3 : 2;
}
static int fake_script_mods(sh_modui_name_fn fn, void *context)
{
    if (!g_script_on) return 0;
    fn(context, g_script_salt);
    return 1;
}
static char g_bank[64], g_bank_owner[16];
static int fake_restart_banks(void (*fn)(void *context, const char *bank, const char *owner), void *context)
{
    if (!g_bank[0]) return 0;
    if (fn) fn(context, g_bank, g_bank_owner);
    return 1;
}

static void bind_fakes(void)
{
    sh_modui_engine e;
    memset(&e, 0, sizeof e);
    e.script_info = fake_script_info;
    e.script_log = fake_script_log;
    e.script_mods = fake_script_mods;
    e.restart_banks = fake_restart_banks;
    e.map_json = fake_map_json;
    e.map_info = fake_map_info;
    e.delete_entities = fake_delete;
    e.remove_tag = fake_remove_tag;
    e.busy = fake_busy;
    e.toast = fake_toast;
    e.print = fake_print;
    e.on_main_thread = fake_on_main;
    e.placed_names = fake_placed;
    e.rescan = fake_rescan;
    e.refresh = fake_refresh;
    e.palette_rebuild = fake_palette;
    e.stock_exists = fake_stock;
    e.scope_apply = fake_scope_apply;
    e.scope_activate = fake_scope_activate;
    e.map_left = fake_map_left;
    e.clear_undo = fake_clear_undo;
    e.mark_modified = fake_mark_modified;
    e.undo_pending = fake_undo_pending;
    e.launch_preload = fake_preload;
    e.label = fake_label;
    sh_modui_bind(&e);
}

/* An editor load of the open test map with rows of `salts` at `builds`
 * (map-level), named `names`. */
static int load_rows(const char *const *salts, const char *const *builds, const char *const *names, int n)
{
    sh_modmanifest_list rows;
    char err[256], *text;
    size_t len = 0, tl = 0;
    const char *map;
    int i;
    memset(&rows, 0, sizeof rows);
    for (i = 0; i < n; i++) {
        sh_modmanifest_row row;
        memset(&row, 0, sizeof row);
        strcpy_s(row.salt, sizeof row.salt, salts[i]);
        strcpy_s(row.build, sizeof row.build, builds[i]);
        sh_modmanifest_row_set_name(&row, names[i]);
        row.size = 10;
        row.uses_map = 1;
        if (!sh_modmanifest_list_add(&rows, &row)) return 0;
    }
    map = map_text(&len);
    text = sh_modmanifest_write(map, len, &rows, &tl, err, sizeof err);
    sh_modmanifest_list_free(&rows);
    if (!text) { printf("    write: %s\n", err); return 0; }
    sh_modmanifest_set_editor_load(1);
    sh_modmanifest_prepare_load(text, tl);
    sh_modmanifest_set_editor_load(0);
    HeapFree(GetProcessHeap(), 0, text);
    return 1;
}

/* sh_modui_doctor's lines, one per line. */
static char g_doctor[1 << 16];
static void doctor_line(void *context, const char *line)
{
    size_t at = strlen(g_doctor), n = strlen(line);
    (void)context;
    if (g_echo) printf("    %s\n", line);
    if (at + n + 2 < sizeof g_doctor) { memcpy(g_doctor + at, line, n); g_doctor[at + n] = '\n'; g_doctor[at + n + 1] = 0; }
}
static const char *doctor(int verify)
{
    g_doctor[0] = 0;
    return sh_modui_doctor(verify, doctor_line, NULL) == 1 ? g_doctor : NULL;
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

static char *list_doc(void)
{
    if (sh_modui_list() < 0) return NULL;
    return fetch();
}

/* Another program holds the record open without read sharing for `ms`. */
typedef struct ui_hold { char path[MAX_PATH]; DWORD ms; HANDLE taken; } ui_hold;
static DWORD WINAPI ui_hold_thread(LPVOID p)
{
    ui_hold *r = (ui_hold *)p;
    HANDLE h = CreateFileA(r->path, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    SetEvent(r->taken);
    Sleep(r->ms);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    free(r);
    return 0;
}
static HANDLE ui_hold_record(const char *path, DWORD ms)
{
    ui_hold *r = (ui_hold *)calloc(1, sizeof *r);
    HANDLE t, taken;
    if (!r) return NULL;
    strncpy_s(r->path, sizeof r->path, path, _TRUNCATE);
    r->ms = ms;
    r->taken = taken = CreateEventA(NULL, TRUE, FALSE, NULL);
    t = CreateThread(NULL, 0, ui_hold_thread, r, 0, NULL);
    WaitForSingleObject(taken, 5000);
    CloseHandle(taken);
    return t;
}

/* The WebView slot dispatches a native edit and/or apply while the worker
 * still owns its request. Interrupt a specific step or insert a store
 * operation in the handoff to prove the failure paths. */
static int g_step, g_timeout_step, g_store_change_step;
static int g_publish_races, g_worker_builds;
static const char *g_replace_folder;
static void count_worker_build(void) { CHECK(!g_main); ++g_worker_builds; }
static int capture_step(sh_main_call_fn fn, void *context)
{
    CHECK(!g_main);
    if (++g_step == g_timeout_step) return 0;
    if (g_publish_races > 0) {
        --g_publish_races;
        CHECK(sh_modserve_index_build(g_root) >= 0);
    }
    int ran = capture_map(fn, context);
    if (g_step == 1 && g_replace_folder) {
        char previous[MAX_PATH * 2];
        _snprintf_s(previous, sizeof previous, _TRUNCATE, "%s.replaced", g_replace_folder);
        CHECK(MoveFileA(g_replace_folder, previous));
        CHECK(CreateDirectoryA(g_replace_folder, NULL));
        mt_remove_tree(previous);
    }
    if (g_step == g_store_change_step) {
        modlibrary_lock();
        modlibrary_unlock();
    }
    return ran;
}

static char *worker_doc(int action, const char *arg, int timeout, int store_change, int expected_steps)
{
    sh_mods_call call = {0};
    call.op = SH_MODS_RUN;
    call.action = action;
    call.arg = arg;
    call.capture = capture_step;
    g_step = 0;
    g_timeout_step = timeout;
    g_store_change_step = store_change;
    g_main = 0;
    int rc = sh_modui_slot(NULL, &call);
    if (g_step != expected_steps)
        fprintf(stderr, "worker action %d (%s): %d callbacks, expected %d, rc %d, busy %d\n",
                action, arg ? arg : "", g_step, expected_steps, rc, call.busy);
    CHECK(g_step == expected_steps && !g_main);
    g_main = 1;
    if (action == SH_MODS_ACT_UNINSTALL && timeout == 1) {
        CHECK(rc == -1 && !call.busy);
        return NULL;
    }
    /* Switches report a failed action after rolling back a timed out apply. */
    CHECK(rc == 1 && call.busy == (timeout != 0 && action != SH_MODS_ACT_DISABLE && action != SH_MODS_ACT_ENABLE));
    return fetch();
}

static char *run_doc(int action, const char *arg)
{
    sh_mods_call call = {0};
    call.op = SH_MODS_RUN;
    call.action = action;
    call.arg = arg;
    if (sh_modui_slot(NULL, &call) != 1) return NULL;
    return fetch();
}

/* The WebView uses short-lived worker threads. Preparation may have completed on a thread
 * that no longer exists when the game sees RUN or the next list request. */
static DWORD WINAPI prepare_thread(LPVOID data)
{
    sh_mods_call *call = data;
    return sh_modui_slot(NULL, call);
}

static void prepare_map(int action, const char *arg)
{
    sh_mods_call call = {0};
    DWORD result = 0;
    HANDLE thread;
    call.op = SH_MODS_PREPARE_MAP;
    call.action = action;
    call.arg = arg;
    g_main = 0;
    thread = CreateThread(NULL, 0, prepare_thread, &call, 0, NULL);
    CHECK(thread != NULL);
    if (thread) {
        CHECK(WaitForSingleObject(thread, INFINITE) == WAIT_OBJECT_0);
        CHECK(GetExitCodeThread(thread, &result) && result == 1 && !call.out);
        CloseHandle(thread);
    }
    g_main = 1;
}

/* A fixture write can signal more than one watch, even after the first
 * worker has refreshed the catalog. Only repeat preparation for an actual
 * notification. Start counting warm reads after a quiet watch and never
 * retry a measured list or game-thread action. */
static void prepare_warm_map(int action, const char *arg)
{
    for (int attempt = 0; attempt < 5; ++attempt) {
        prepare_map(action, arg);
        if (!sh_modui_test_wait_for_change(50)) return;
    }
    CHECK(0 && "catalog watch did not settle");
}

static int has(const char *doc, const char *needle) { return doc && strstr(doc, needle) != NULL; }

/* A string field of the row whose key is `key`, the JSON escapes undone. */
static int row_str(const char *doc, const char *key, const char *field, char *out, size_t cap)
{
    char k[256], f[64];
    const char *at;
    size_t n = 0;
    if (!doc || !cap) return 0;
    _snprintf_s(k, sizeof k, _TRUNCATE, "{\"key\":\"%s\"", key);
    _snprintf_s(f, sizeof f, _TRUNCATE, "\"%s\":\"", field);
    at = strstr(doc, k);
    if (!at || !(at = strstr(at, f))) return 0;
    for (at += strlen(f); *at && *at != '"' && n + 1 < cap; at++) {
        if (*at == '\\' && at[1]) at++;
        out[n++] = *at;
    }
    out[n] = 0;
    return *at == '"';
}

/* The JSON object of the row whose key is `key` inside doc's "mods". */
static int bundle_has(const char *doc, const char *key, const char *needle)
{
    char k[256];
    const char *at, *end;
    if (!doc) return 0;
    _snprintf_s(k, sizeof k, _TRUNCATE, "{\"key\":\"%s\"", key);
    at = strstr(doc, k);
    if (!at) return 0;
    end = strchr(at, '}');
    if (!end) return 0;
    {
        size_t n = (size_t)(end - at);
        char *one = (char *)malloc(n + 1);
        int r;
        if (!one) return 0;
        memcpy(one, at, n);
        one[n] = 0;
        r = strstr(one, needle) != NULL;
        free(one);
        return r;
    }
}

/* `needle` anywhere in the row of `key`, nested objects included (up to the next row). */
static int row_has(const char *doc, const char *key, const char *needle)
{
    char k[256];
    const char *at, *next, *hit;
    if (!doc) return 0;
    _snprintf_s(k, sizeof k, _TRUNCATE, "{\"key\":\"%s\"", key);
    if (!(at = strstr(doc, k))) return 0;
    next = strstr(at + 1, "{\"key\":\"");
    hit = strstr(at, needle);
    return hit && (!next || hit < next);
}

static unsigned count_of(const char *doc, const char *needle)
{
    unsigned n = 0;
    const char *p = doc;
    size_t len = strlen(needle);
    while (p && (p = strstr(p, needle)) != NULL) { n++; p += len; }
    return n;
}

/* The documents the fixture's keys are checked against: one document cannot
 * show every state at once (two builds of a key, a map with a product
 * version), so the test keeps the ones that do. */
static char *g_union;
static size_t g_union_len;
static void union_add(const char *doc)
{
    size_t n = doc ? strlen(doc) : 0;
    char *g = n ? (char *)realloc(g_union, g_union_len + n + 2) : NULL;
    if (!g) return;
    g_union = g;
    memcpy(g_union + g_union_len, doc, n);
    g_union_len += n;
    g_union[g_union_len++] = '\n';
    g_union[g_union_len] = 0;
}

/* Every "key": the page's fixture uses must be written by the backend. Members of "registries" and
 * "requirements" (a mod's own data) and of shapes this store does not make (built by modserve_test,
 * modregistry_test and modsound_test) are skipped, though their own key is checked. */
static void keys_match_fixture(const char *fixture_path, const char *doc)
{
    size_t len = 0;
    unsigned char *text = sh_mb_read_file(fixture_path, 1u << 20, &len);
    const char *p;
    unsigned seen = 0, missing = 0;
    CHECK(text != NULL);
    if (!text) return;
    for (p = (const char *)text; (p = strchr(p, '"')) != NULL;) {
        const char *q = strchr(p + 1, '"');
        char key[80];
        size_t n;
        if (!q) break;
        n = (size_t)(q - p - 1);
        if (q[1] == ':' && n > 0 && n < sizeof key - 3) {
            char probe[90];
            memcpy(key, p + 1, n);
            key[n] = 0;
            _snprintf_s(probe, sizeof probe, _TRUNCATE, "\"%s\":", key);
            seen++;
            /* stockBanks is written only for a mod whose registries name a game sound bank (modsound_test) */
            if (strcmp(key, "stockBanks") && !strstr(doc, probe)) {
                fprintf(stderr, "  fixture key %s is not in the backend document\n", key);
                missing++;
            }
            if (!strcmp(key, "registries") || !strcmp(key, "requirements") || !strcmp(key, "stockBanks") ||
                !strcmp(key, "registryClashes") || !strcmp(key, "edits") || !strcmp(key, "replacements")) {
                /* skip the value's members */
                const char *o = q + 2;
                int depth = 0;
                while (*o == ' ') o++;
                if (*o == '{' || *o == '[') {
                    for (; *o; o++) {
                        if (*o == '{' || *o == '[') depth++;
                        else if ((*o == '}' || *o == ']') && --depth == 0) break;
                    }
                    if (*o) { p = o + 1; continue; }
                }
            }
        }
        p = q + 1;
    }
    printf("  fixture keys checked: %u, missing: %u\n", seen, missing);
    CHECK(seen > 25 && missing == 0);
    free(text);
}

/* A local save's map.decl as the game writes it: a 4-byte checksum, then a
 * zlib stream (here stored blocks) of the map text. */
static void put_saved_decl(const char *dir, const char *text, size_t n)
{
    char path[MAX_PATH * 2];
    FILE *fp;
    unsigned a = 1, b = 0;
    size_t i, at = 0;
    unsigned char head[6] = { 0x52, 0xA9, 0x05, 0xD8, 0x78, 0x01 }, tail[4];
    for (i = 0; i < n; i++) { a = (a + (unsigned char)text[i]) % 65521; b = (b + a) % 65521; }
    tail[0] = (unsigned char)(b >> 8); tail[1] = (unsigned char)b; tail[2] = (unsigned char)(a >> 8); tail[3] = (unsigned char)a;
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\map.decl", dir);
    if (fopen_s(&fp, path, "wb") || !fp) { CHECK(0); return; }
    fwrite(head, 1, sizeof head, fp);
    do {
        size_t len = n - at > 65535 ? 65535 : n - at;
        unsigned char bh[5];
        bh[0] = at + len == n ? 1 : 0;
        bh[1] = (unsigned char)len; bh[2] = (unsigned char)(len >> 8);
        bh[3] = (unsigned char)~len; bh[4] = (unsigned char)(~len >> 8);
        fwrite(bh, 1, sizeof bh, fp);
        fwrite(text + at, 1, len, fp);
        at += len;
    } while (at < n);
    fwrite(tail, 1, sizeof tail, fp);
    fclose(fp);
}

#define VAR(name, value) \
    "{\"info\":{\"customIcon\":{\"targetType\":\"idDeclSnapCustomIcon\",\"value\":null,\"~type\":\"|pointer\"}," \
    "\"name\":\"" name "\",\"~type\":\"snapVarInfo_t\"},\"initialValue\":\"" value "\",\"~type\":\"snapVarString_t\"}"

static const char MAP[] =
    "{\"entities\":[{\"entityDef\":{\"className\":\"idSnapEntity\",\"inherit\":\"mods/alexrimp/imp_copy\","
    "\"name\":\"\",\"state\":{}}}],"
    "\"variables\":{\"allocCount\":[0,0,0,0,1],\"string\":[" VAR("door_label", "Open") "]}}";

/* Load a map whose manifest names `salt` at `build` (an installed build or not). */
static void load_map_naming(const char *salt, const char *build, const char *name, const char *placed)
{
    sh_modmanifest_list rows;
    sh_modmanifest_row row;
    char err[256], *text;
    size_t tl = 0;
    memset(&rows, 0, sizeof rows);
    memset(&row, 0, sizeof row);
    strcpy_s(row.salt, sizeof row.salt, salt);
    strcpy_s(row.build, sizeof row.build, build);
    sh_modmanifest_row_set_name(&row, name);
    row.size = 1234;
    CHECK(sh_modmanifest_row_add_name(&row, placed ? placed : "mods/alexrimp/imp_copy"));
    CHECK(sh_modmanifest_list_add(&rows, &row));
    sh_modmanifest_row_free(&row);
    text = sh_modmanifest_write(MAP, sizeof MAP - 1, &rows, &tl, err, sizeof err);
    CHECK(text != NULL);
    if (text) {
        sh_modmanifest_prepare_load(text, tl);
        HeapFree(GetProcessHeap(), 0, text);
    }
    sh_modmanifest_list_free(&rows);
}

/* A hand-made mod folder (no builder block): one entity decl; the first Refresh gives the folder its salt. */
static void put_fresh_mod(const char *folder, const char *name, const char *leaf, const char *body)
{
    char desc[512];
    /* Twin A exercises a whole-map rule. Its sibling has only an asset. */
    _snprintf_s(desc, sizeof desc, _TRUNCATE, "{\"name\":\"%s\",\"version\":\"1.0.0\",\"author\":\"tester\","
                "%s\"description\":\"A test mod.\",\"tags\":[\" Prop SET \",\"props\",\"prop_set\"]}", name,
                !strcmp(leaf, "twin_a") ? "\"requirements\":{\"cvars\":{\"g_useImageBlackList\":\"0\"}}," : "");
    CreateDirectoryA(folder, NULL);
    mt_write(folder, "mod.json", desc);
    mt_write(folder, "entities\\twin.decl", body);
}

/* A ZIP at `path` holding `n` entries (name, text). */
static int put_zip(const char *path, const char *const *names, const char *const *texts, int n)
{
    sh_zip_writer w;
    wchar_t wpath[MAX_PATH * 2];
    int i, ok;
    memset(&w, 0, sizeof w);
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, MAX_PATH * 2) || !sh_zip_writer_open(&w, wpath)) return 0;
    for (i = 0; i < n; i++) sh_zip_writer_add(&w, names[i], texts[i], strlen(texts[i]));
    ok = sh_zip_writer_finish(&w);
    sh_zip_writer_free(&w);
    return ok;
}

/* The game's text of the decl the edits case copies (a fake installed-content reader). */
static const char IMP_STOCK[] = "{\r\n\tinherit = \"ai/demon/imp\";\r\n}";
static int imp_identify(void *c, const char *source, char sha[SH_MB_HASH_HEX + 1], unsigned long long *size)
{
    (void)c;
    if (_stricmp(source, "generated/decls/entitydef/monster/imp.decl") &&
        _stricmp(source, "generated/image/textures/test_clash.bimage")) return SH_MB_STOCK_ABSENT;
    sh_mb_sha256_hex(IMP_STOCK, strlen(IMP_STOCK), sha);
    *size = strlen(IMP_STOCK);
    return SH_MB_STOCK_OK;
}
static int imp_read(void *c, const char *source, const char *sha, unsigned char **bytes, size_t *len)
{
    (void)c; (void)sha;
    if (_stricmp(source, "generated/decls/entitydef/monster/imp.decl") &&
        _stricmp(source, "generated/image/textures/test_clash.bimage")) return SH_MB_STOCK_ABSENT;
    *len = strlen(IMP_STOCK);
    *bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, *len);
    if (!*bytes) return SH_MB_STOCK_UNAVAILABLE;
    memcpy(*bytes, IMP_STOCK, *len);
    return SH_MB_STOCK_OK;
}
static const sh_mb_stock_ops g_imp_ops = { NULL, NULL, imp_identify, NULL, imp_read };

/* The Files view's reader: the same game decl, verified, and the archive that holds it. */
static int files_verify(void *c, const char *source, const char *sha, unsigned long long *size)
{
    char want[SH_MB_HASH_HEX + 1];
    (void)c;
    if (_stricmp(source, "generated/decls/entitydef/monster/imp.decl") &&
        _stricmp(source, "generated/image/textures/test_clash.bimage")) return SH_MB_STOCK_ABSENT;
    sh_mb_sha256_hex(IMP_STOCK, strlen(IMP_STOCK), want);
    if (_stricmp(sha, want)) return SH_MB_STOCK_MISMATCH;
    if (size) *size = strlen(IMP_STOCK);
    return SH_MB_STOCK_OK;
}
static int files_container(void *c, const char *source, const char *sha, char *out, size_t cap)
{
    (void)c; (void)sha;
    if (_stricmp(source, "generated/decls/entitydef/monster/imp.decl") &&
        _stricmp(source, "generated/image/textures/test_clash.bimage")) return SH_MB_STOCK_ABSENT;
    strcpy_s(out, cap, "gameresources");
    return SH_MB_STOCK_OK;
}
static const sh_mb_stock_ops g_files_ops = { NULL, NULL, imp_identify, files_verify, imp_read, files_container };

/* Every sentence a player reads: no salt, no hash, none of the internal
 * words. `salts` are the store's salts this run made. */
static const char *g_salts[16];
static int g_salt_n;
static void note_salt(const char *s) { if (s && s[0] && g_salt_n < 16) g_salts[g_salt_n++] = _strdup(s); }
static int prose_ok(const char *text)
{
    static const char *const words[] = { "bundle", "pointer", "surface", "legacy", "migrat", " key", "key ", "salt", NULL };
    char low[4096];
    size_t i, n = text ? strlen(text) : 0, run = 0;
    int k;
    if (!text) return 1;
    for (i = 0; i < n && i + 1 < sizeof low; i++) low[i] = (char)tolower((unsigned char)text[i]);
    low[i] = 0;
    for (k = 0; words[k]; k++) if (strstr(low, words[k])) { printf("    vocabulary: \"%s\" in: %s\n", words[k], text); return 0; }
    for (i = 0; i < n; i++) {
        run = isxdigit((unsigned char)text[i]) ? run + 1 : 0;
        if (run >= 16) { printf("    vocabulary: a hash in: %s\n", text); return 0; }
    }
    for (k = 0; k < g_salt_n; k++) if (strstr(text, g_salts[k])) { printf("    vocabulary: salt %s in: %s\n", g_salts[k], text); return 0; }
    return 1;
}
/* Every "message", "cause" and warning string of a document. */
static int doc_prose_ok(const char *doc)
{
    static const char *const fields[] = { "\"message\":\"", "\"cause\":\"", NULL };
    int k, ok = 1;
    for (k = 0; fields[k] && doc; k++) {
        const char *p = doc;
        while ((p = strstr(p, fields[k])) != NULL) {
            char one[2048];
            size_t n = 0;
            for (p += strlen(fields[k]); *p && *p != '"' && n + 1 < sizeof one; p++) {
                if (*p == '\\' && p[1]) p++;
                one[n++] = *p;
            }
            one[n] = 0;
            ok &= prose_ok(one);
        }
    }
    {
        const char *w = doc ? strstr(doc, "\"warnings\":[") : NULL;
        while (w) {
            const char *end = strchr(w, ']');
            char one[2048];
            size_t n = end ? (size_t)(end - w) : 0;
            if (n >= sizeof one) n = sizeof one - 1;
            memcpy(one, w, n);
            one[n] = 0;
            ok &= prose_ok(one + 12);
            w = strstr(w + 1, "\"warnings\":[");
        }
    }
    return ok;
}
/* The doctor's and the console's own lines (the serving index's scope and
 * registry reports are modserve.c's, outside this suite's vocabulary). */
static int lines_prose_ok(const char *lines)
{
    const char *p = lines;
    int ok = 1;
    while (p && *p) {
        const char *end = strchr(p, '\n');
        char one[2048];
        size_t n = end ? (size_t)(end - p) : strlen(p);
        if (n >= sizeof one) n = sizeof one - 1;
        memcpy(one, p, n);
        one[n] = 0;
        if (!strstr(one, ": scope:") && !strstr(one, "registry") && !strstr(one, "requirements") && !strstr(one, "map: scope") &&
            !strstr(one, "serving:") && !strstr(one, "cvar")) ok &= prose_ok(one + (strncmp(one, "MODS: ", 6) ? 0 : 6));
        p = end ? end + 1 : NULL;
    }
    return ok;
}

/* The salt the document gives the row of `key`. */
static void row_salt(const char *doc, const char *key, char *out, size_t cap)
{
    out[0] = 0;
    (void)row_str(doc, key, "salt", out, cap);
}
static void row_build(const char *key, char *out, size_t cap)
{
    sh_ms_list l;
    size_t i;
    out[0] = 0;
    if (!sh_ms_enumerate(&l)) return;
    for (i = 0; i < l.count; i++)
        if (!strcmp(l.items[i].name, key) && l.items[i].loaded) strncpy_s(out, cap, l.items[i].bundle.hash, _TRUNCATE);
    sh_ms_list_free(&l);
}

int main(int argc, char **argv)
{
    char fixture[MAX_PATH], payload[MAX_PATH], tmp[MAX_PATH], src[MAX_PATH], path[MAX_PATH * 2], saves[MAX_PATH * 2];
    char other[MAX_PATH * 2];
    char salt1[16] = "", hash1[80] = "", salt_a[16] = "", salt_b[16] = "";
    char *doc;
    const char *dr;

    if (!GetFullPathNameA(argc > 1 ? argv[1] : "fixtures\\mods\\alex.r2-imp", sizeof fixture, fixture, NULL)) return 2;
    if (!GetFullPathNameA(argc > 2 ? argv[2] : "fixtures\\mods_tab_payload_v4.json", sizeof payload, payload, NULL)) return 2;
    g_echo = GetEnvironmentVariableA("SH_MODUI_ECHO", NULL, 0) > 0;
    if (!mt_temp_dir("modui", tmp, sizeof tmp)) { fprintf(stderr, "no temp dir\n"); return 2; }
    _snprintf_s(g_root, sizeof g_root, _TRUNCATE, "%s\\store\\mods", tmp);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\store", tmp);
    CreateDirectoryA(path, NULL);
    /* The replacement root must already be quiet when its first worker
     * registers the recursive watch. Only the second write tests an edit. */
    _snprintf_s(other, sizeof other, _TRUNCATE, "%s\\store\\other", tmp);
    CHECK(CreateDirectoryA(other, NULL));
    mt_write(other, "nested\\single\\mod.json", "{\"name\":\"One\"}");
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\authoring", tmp);
    CreateDirectoryA(path, NULL);
    _snprintf_s(src, sizeof src, _TRUNCATE, "%s\\authoring\\alex.r2-imp", tmp);
    CHECK(mt_copy_tree(fixture, src));
    CHECK(sh_ms_set_root(g_root));
    bind_fakes();
    sh_mb_set_script_check(fake_script_check);
    sh_mb_set_sdk_compiler(sh_sdk_build_compile);
    note_salt("alexrimp");

    printf("-- an empty store: payload v4, every section present and empty, no migration state\n");
    CHECK(sh_modserve_index_build(g_root) == 0);
    doc = list_doc();
    CHECK(doc != NULL);
    CHECK(has(doc, "{\"v\":4,\"gen\":"));
    CHECK(has(doc, "\"storeReadable\":true"));
    CHECK(has(doc, "\"mods\":[]"));
    CHECK(!has(doc, "\"migrate\""));
    CHECK(has(doc, "\"map\":{\"entities\":-1,\"session\":") && has(doc, ",\"names\":0,\"rows\":[],\"placed\":[]}"));
    CHECK(has(doc, "\"root\":\"") && has(doc, "store\\\\mods\""));
    free(doc);
    dr = doctor(0);
    CHECK(has(dr, "MODS: doctor: mods folder ") && has(dr, ": 0 mod folder(s); all listed in the Mods tab"));
    CHECK(!has(dr, "migration"));
    CHECK(has(dr, "MODS: doctor: 0 conflict(s), 0 replaced game file(s), 0 edited copy(ies) of 0 game file(s)"));
    CHECK(has(dr, "MODS: doctor: done\n"));

    printf("-- the main thread only: refused elsewhere, the previous document kept\n");
    g_main = 0;
    CHECK(sh_modui_list() == -1);
    CHECK(sh_modui_run(SH_MODS_ACT_MAP_ADD, "x") == -1);
    CHECK(sh_modui_run(SH_MODS_ACT_UNINSTALL, "x") == -1);
    CHECK(sh_modui_doctor(0, doctor_line, NULL) == -1);
    {
        sh_mods_call call;
        memset(&call, 0, sizeof call);
        call.op = SH_MODS_LIST;
        CHECK(sh_modui_slot(NULL, &call) == 0);
        call.op = SH_MODS_FETCH;
        CHECK(sh_modui_slot(NULL, &call) == 1 && call.out && call.out[0]);   /* the previous document remains */
        sh_iface_text_free(call.out);
        call.out = NULL;
        call.op = SH_MODS_GENERATION;
        CHECK(sh_modui_slot(NULL, &call) == 1 && call.generation != 0 && !call.out);
        {
            unsigned gen = call.generation;
            call.op = SH_MODS_LIST_VIEW;
            call.capture = capture_map;
            CHECK(sh_modui_slot(NULL, &call) == 1 && captures == 1 && !g_main);
            CHECK(call.out && has(call.out, "\"mods\":[") && has(call.out, "\"map\":{"));
            CHECK(call.generation == gen && sh_modui_generation() != gen);
            sh_iface_text_free(call.out);
        }
        call.op = 5;                                                   /* the WAIT op is unknown */
        CHECK(sh_modui_slot(NULL, &call) == 0);
    }
    g_main = 1;

    printf("-- Workshop: quiet in menus, deferred editor changes, restart advice only when required\n");
    {
        sh_modserve_refresh rf = {0};
        sh_modserve_diff diff = {0};
        char *msg;
        rf.state = 2;
        rf.pending = 1;
        CHECK(!sh_modui_test_workshop_sentence(&rf, &diff, 0));
        msg = sh_modui_test_workshop_sentence(&rf, &diff, 1);
        CHECK(msg && strstr(msg, "Reopen"));
        free(msg);
        rf.state = 1;
        rf.pending = 0;
        CHECK(!sh_modui_test_workshop_sentence(&rf, &diff, 1));
        diff.gone_names = 1;
        diff.gone_rows = 1;
        msg = sh_modui_test_workshop_sentence(&rf, &diff, 1);
        CHECK(msg && strstr(msg, "removed") && !strstr(msg, "restart"));
        free(msg);
        diff.gone_names = 0;
        msg = sh_modui_test_workshop_sentence(&rf, &diff, 1);
        CHECK(msg && strstr(msg, "Toybox"));
        free(msg);
        rf.palette = 1;
        CHECK(!sh_modui_test_workshop_sentence(&rf, &diff, 1));
        rf.needs_restart = 1;
        msg = sh_modui_test_workshop_sentence(&rf, &diff, 0);
        CHECK(msg && strstr(msg, "restart DOOM"));
        free(msg);
    }

    printf("-- Refresh: always says what a change still needs (a restart, the next map open), else nothing\n");
    g_refresh_mode = 1;
    g_refreshes = 0;
    doc = run_doc(SH_MODS_ACT_RESCAN, NULL);
    CHECK(g_refreshes == 1);
    CHECK(has(doc, "\"action\":\"rescan\",\"ok\":true,\"message\":\"Some of the changes take effect only after you restart DOOM.\""));
    CHECK(has(doc, "\"refresh\":{\"reparsed\":3,\"reloaded\":1,\"needsMapReload\":2,\"needsRestart\":1,"));
    CHECK(!has(doc, "decl(s)") && !has(doc, "\"note\"") && doc_prose_ok(doc));
    free(doc);
    g_refresh_mode = 2;
    doc = run_doc(SH_MODS_ACT_RESCAN, NULL);
    CHECK(has(doc, "\"message\":\"Some of the changes take effect when you are back in the editor.\""));
    free(doc);
    g_refresh_mode = 0;
    doc = run_doc(SH_MODS_ACT_RESCAN, NULL);
    CHECK(has(doc, "\"action\":\"rescan\",\"ok\":true,\"message\":\"\"") && doc_prose_ok(doc));
    free(doc);

    printf("-- off the main thread: the file work runs there with no time limit, the game's part waits for APPLY\n");
    g_main = 0;
    g_refreshes = 0;
    g_refresh_mode = 1;
    doc = run_doc(SH_MODS_ACT_RESCAN, NULL);
    CHECK(has(doc, "\"action\":\"rescan\",\"ok\":true,\"message\":\"\"") && has(doc, "\"apply\":true"));
    CHECK(g_refreshes == 0 && !has(doc, "\"refresh\""));
    free(doc);
    CHECK(sh_modui_run(SH_MODS_ACT_APPLY, NULL) == -1);   /* the game's part is the main thread's */
    g_main = 1;
    doc = run_doc(SH_MODS_ACT_APPLY, NULL);
    CHECK(g_refreshes == 1);
    CHECK(has(doc, "\"action\":\"rescan\",\"ok\":true,\"message\":\"Some of the changes take effect only after you restart DOOM.\""));
    CHECK(has(doc, "\"refresh\":{") && !has(doc, "\"apply\""));
    free(doc);
    doc = run_doc(SH_MODS_ACT_APPLY, NULL);   /* nothing owed */
    CHECK(has(doc, "\"action\":\"apply\",\"ok\":true") && g_refreshes == 1);
    free(doc);
    g_refresh_mode = 0;
    {
        sh_modui_engine e;
        printf("-- captured Refresh: unchanged index, timeout and recovery without replaying another job\n");
        memset(&e, 0, sizeof e);
        e.on_main_thread = fake_on_main;
        e.rescan = sh_modserve_index_rescan;
        e.refresh = fake_refresh;
        sh_modui_bind(&e);
        g_refreshes = 0;
        sh_modserve_set_blob_source(NULL, count_worker_build);
        g_worker_builds = 0;
        doc = worker_doc(SH_MODS_ACT_RESCAN, NULL, 0, 0, 1);
        CHECK(g_worker_builds == 1);
        CHECK(!has(doc, "\"apply\"") && has(doc, "\"refresh\":{") && has(doc, "\"ok\":true") && !g_refreshes);
        free(doc);
        g_publish_races = 1;
        doc = worker_doc(SH_MODS_ACT_RESCAN, NULL, 0, 0, 2);
        CHECK(has(doc, "\"ok\":true") && !g_refreshes && g_worker_builds == 4);
        free(doc);
        g_publish_races = 3;
        doc = worker_doc(SH_MODS_ACT_RESCAN, NULL, 0, 0, 3);
        CHECK(has(doc, "\"ok\":false") && has(doc, "Press Refresh") && !g_refreshes);
        free(doc);
        doc = worker_doc(SH_MODS_ACT_RESCAN, NULL, 1, 0, 1);
        CHECK(has(doc, "\"ok\":false") && !has(doc, "\"refresh\""));
        free(doc);
        doc = run_doc(SH_MODS_ACT_APPLY, NULL);
        CHECK(has(doc, "\"action\":\"apply\"") && !g_refreshes);
        free(doc);
        printf("-- installed and removed on the worker, one native delete with undo deferred to its tick\n");
        bind_fakes();
        e = *sh_modscope_engine_get();
        e.rescan = sh_modserve_index_rescan;
        sh_modui_bind(&e);
        g_worker_builds = 0;
        doc = worker_doc(SH_MODS_ACT_INSTALL, src, 0, 0, 1);
        CHECK(has(doc, "\"ok\":true") && has(doc, "\"key\":\"alex.r2-imp\"") && g_refreshes == 1 && g_worker_builds == 1);
        free(doc);
        row_build("alex.r2-imp", hash1, sizeof hash1);
        open_test_map();
        load_map_naming("alexrimp", hash1, "R2 Imp copy", NULL);
        sh_mods_call prep = {0};
        prep.op = SH_MODS_PREPARE_MAP;
        prep.action = SH_MODS_ACT_UNINSTALL;
        prep.arg = "alex.r2-imp";
        g_main = 0;
        CHECK(sh_modui_slot(NULL, &prep) == 1);
        g_main = 1;
        g_undo_pending = 1;
        doc = worker_doc(SH_MODS_ACT_UNINSTALL, "alex.r2-imp", 0, 0, 2);
        CHECK(has(doc, "\"ok\":true") && has(doc, "removed it from the open map"));
        CHECK(g_worker_builds == 2 && g_refreshes == 2 && g_sweeps_async == 1);
        CHECK(g_delete_calls == 1 && !ent_alive(1) && !ent_alive(2));
        CHECK(current_has("alexrimp") && g_tagged && !g_undo_clears);
        free(doc);
        g_undo_pending = 0;
        (void)sh_modui_poll_main(NULL);
        CHECK(!current_has("alexrimp") && !g_tagged && g_undo_clears == 1);
        sh_modserve_set_blob_source(NULL, NULL);
        g_map_on = 0;
        g_tagged = 1;
        sh_modmanifest_reset();
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\late", g_root);
        CHECK(CreateDirectoryA(path, NULL));
        /* This case times out the second callback, after removal. Observe the
         * new folder and prepare the action just as the WebView does. */
        CHECK(sh_modui_test_wait_for_change(5000));
        prepare_warm_map(SH_MODS_ACT_UNINSTALL, "late");
        doc = worker_doc(SH_MODS_ACT_UNINSTALL, "late", 2, 0, 2);
        if (!has(doc, "\"ok\":true")) fprintf(stderr, "late uninstall: %s\n", doc ? doc : "(no response)");
        CHECK(has(doc, "\"ok\":true") && !mt_exists(path) && !has(doc, "\"refresh\"") && g_sweeps_async == 2);
        free(doc);
        /* A different map can open without an intervening tick in the
         * menus. Neither the row drop nor the undo clear belongs to it. */
        doc = worker_doc(SH_MODS_ACT_INSTALL, src, 0, 0, 1);
        CHECK(has(doc, "\"ok\":true"));
        free(doc);
        row_build("alex.r2-imp", hash1, sizeof hash1);
        open_test_map();
        load_map_naming("alexrimp", hash1, "R2 Imp copy", NULL);
        unsigned session = sh_modscope_map_session();
        int clears = g_undo_clears;
        g_undo_pending = 1;
        prepare_map(SH_MODS_ACT_UNINSTALL, "alex.r2-imp");
        doc = worker_doc(SH_MODS_ACT_UNINSTALL, "alex.r2-imp", 0, 0, 2);
        CHECK(has(doc, "\"ok\":true") && sh_modui_poll_due());
        free(doc);
        open_test_map();
        load_map_naming("alexrimp", hash1, "Next map", NULL);
        CHECK(sh_modscope_map_session() != session);
        g_undo_pending = 0;
        (void)sh_modui_poll_main(NULL);
        CHECK(g_undo_clears == clears && g_tagged && current_has("alexrimp"));
        g_map_on = 0;
        sh_modmanifest_reset();
        memset(&e, 0, sizeof e);
        e.on_main_thread = fake_on_main;
        sh_modui_bind(&e);   /* no rescan bound in a SH_MODUI_PURE build */
        g_refreshes = 0;
        doc = run_doc(SH_MODS_ACT_RESCAN, NULL);
        CHECK(has(doc, "\"ok\":false,\"message\":\"The game cannot read the mods folder again from here.\""));
        CHECK(!has(doc, "\"refresh\"") && g_refreshes == 0);
        free(doc);
        bind_fakes();
    }
    /* the removed action numbers (verify, prune, remove, migrate, the recycle bin's) are unknown */
    {
        static const int retired[] = { 2, 5, 6, 7, 8, 9, 14, 15, 17, 19 };
        int r;
        for (r = 0; r < (int)(sizeof retired / sizeof retired[0]); r++) {
            doc = run_doc(retired[r], NULL);
            CHECK(has(doc, "\"ok\":false,\"message\":\"Unknown action.\""));
            free(doc);
        }
    }
    g_rescans = 0;

    printf("-- install through the tab: named by the mod, ready, its rows in the palette\n");
    doc = run_doc(SH_MODS_ACT_INSTALL, "relative\\folder");
    CHECK(has(doc, "\"action\":\"install\",\"ok\":false,\"message\":\"Choose a mod folder or a mod ZIP to install.\""));
    free(doc);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\authoring", tmp);
    {
        char empty[MAX_PATH * 2];
        _snprintf_s(empty, sizeof empty, _TRUNCATE, "%s\\authoring\\empty", tmp);
        CreateDirectoryA(empty, NULL);
        doc = run_doc(SH_MODS_ACT_INSTALL, empty);
        CHECK(has(doc, "\"ok\":false,\"message\":\"That folder holds no mod: a mod folder has a mod.json; choose one, or a "
                       "folder of mod folders.\""));
        free(doc);
    }
    doc = run_doc(SH_MODS_ACT_INSTALL, src);
    if (!has(doc, "\"ok\":true")) printf("    %s\n", doc ? doc : "(null)");
    CHECK(has(doc, "\"action\":\"install\",\"ok\":true,\"message\":\"Installed R2 Imp copy; its Toybox rows are in the palette.\""));
    CHECK(has(doc, "\"key\":\"alex.r2-imp\""));
    CHECK(has(doc, "\"editorRows\":2"));
    CHECK(!has(doc, "\"bundle\"") && !has(doc, "\"id\":") && doc_prose_ok(doc));
    CHECK(g_rescans == 1);
    free(doc);
    {
        printf("-- local library switch: worker admission, stable id, races, active map and rollback\n");
        sh_modui_engine e = *sh_modscope_engine_get();
        e.rescan = sh_modserve_index_rescan;
        e.history_names = fake_history;
        sh_modui_bind(&e);
        g_placed_count = -1;
        g_map_on = 0;
        doc = worker_doc(SH_MODS_ACT_DISABLE, "alexrimp", 0, 0, 2);
        CHECK(has(doc, "\"action\":\"disableMod\",\"ok\":true") && sh_ms_disabled("alexrimp"));
        free(doc);
        CHECK(sh_modserve_salt_area("alexrimp") == 0 && sh_modserve_salt_installed("alexrimp") == SH_MODMANIFEST_LOCAL_DISABLED);
        CHECK(sh_ms_set_root(g_root) && sh_ms_disabled("alexrimp")); /* reload from disk */
        CHECK(sh_modserve_index_rescan() == 0 && !sh_modserve_salt_area("alexrimp"));
        doc = list_doc();
        CHECK(row_has(doc, "alex.r2-imp", "\"disabled\":true") && row_has(doc, "alex.r2-imp", "\"placeable\":true,\"mapWide\":false"));
        free(doc);
        doc = worker_doc(SH_MODS_ACT_ENABLE, "alexrimp", 0, 0, 2);
        CHECK(has(doc, "\"action\":\"enableMod\",\"ok\":true") && !sh_ms_disabled("alexrimp"));
        free(doc);
        CHECK(sh_modserve_salt_area("alexrimp") == SH_MODSERVE_AREA_MODS);
        g_placed[0] = "mods/alexrimp/imp_copy";
        g_placed_count = 1;
        doc = worker_doc(SH_MODS_ACT_DISABLE, "alexrimp", 0, 0, 1);
        CHECK(has(doc, "\"ok\":false") && has(doc, "Close the map") && !sh_ms_disabled("alexrimp"));
        free(doc);
        g_placed_count = 0;
        g_undo_mod = 1;
        doc = worker_doc(SH_MODS_ACT_DISABLE, "alexrimp", 0, 0, 1);
        CHECK(has(doc, "\"ok\":false") && has(doc, "Close the map") && !sh_ms_disabled("alexrimp"));
        free(doc);
        g_undo_mod = -1;
        doc = worker_doc(SH_MODS_ACT_DISABLE, "alexrimp", 0, 0, 1);
        CHECK(has(doc, "\"ok\":false") && has(doc, "could not be checked") && !sh_ms_disabled("alexrimp"));
        free(doc);
        g_undo_mod = 0;
        g_placed_count = -1;
        doc = worker_doc(SH_MODS_ACT_DISABLE, "alexrimp", 2, 0, 2);
        CHECK(has(doc, "\"ok\":false") && !sh_ms_disabled("alexrimp"));
        CHECK(sh_modserve_salt_area("alexrimp") == SH_MODSERVE_AREA_MODS);
        free(doc);
        doc = worker_doc(SH_MODS_ACT_DISABLE, "alexrimp", 0, 0, 2);
        free(doc);
        CHECK(sh_ms_disabled("alexrimp"));
        doc = worker_doc(SH_MODS_ACT_ENABLE, "alexrimp", 0, 0, 2);
        free(doc);
        CHECK(!sh_ms_disabled("alexrimp"));
        bind_fakes();
    }
    {
        static const char stock[] = "{\"entities\":[],\"variables\":{}}";
        sh_modmanifest_list rows = {0};
        size_t len = 0;
        char *saved, *label;
        CHECK(sh_modserve_index_build(g_root) == 1);
        int scans = sh_ms_test_enumerations();
        saved = sh_modmanifest_on_save(stock, strlen(stock), &len);
        CHECK(!saved && sh_ms_test_enumerations() == scans);
        if (saved) HeapFree(GetProcessHeap(), 0, saved);
        saved = sh_modmanifest_on_save(MAP, strlen(MAP), &len);
        CHECK(saved && sh_modmanifest_read(saved, len, &rows, NULL) == 1);
        label = rows.count ? sh_modmanifest_row_label(&rows.rows[0], "mods/alexrimp/imp_copy") : NULL;
        CHECK(label && !strcmp(label, "imp_copy") && sh_ms_test_enumerations() == scans);
        free(label);
        if (saved) HeapFree(GetProcessHeap(), 0, saved);
        sh_modmanifest_list_free(&rows);
        printf("  first stock and modded saves after reindex: %d library enumerations\n", sh_ms_test_enumerations() - scans);
    }
    doc = list_doc();
    row_salt(doc, "alex.r2-imp", salt1, sizeof salt1);
    CHECK(!strcmp(salt1, "alexrimp"));
    CHECK(bundle_has(doc, "alex.r2-imp", "\"salt\":\"alexrimp\",\"name\":\"R2 Imp copy\",\"author\":\"alex\""));
    CHECK(bundle_has(doc, "alex.r2-imp", "\"state\":\"ready\",\"cause\":\"\",\"editorRows\":2,\"folder\":\"alex.r2-imp\","
                                         "\"group\":\"\""));
    CHECK(row_has(doc, "alex.r2-imp", "\"tiles\":[{"));
    CHECK(row_has(doc, "alex.r2-imp", "\"previewImage\":\"materials/imp_icon\""));
    CHECK(row_has(doc, "alex.r2-imp", "\"category\":\"demons\""));
    CHECK(row_has(doc, "alex.r2-imp", "\"editorRowNames\":[") && row_has(doc, "alex.r2-imp", "\"facts\":{\"adds\":"));
    CHECK(row_has(doc, "alex.r2-imp", "\"borrows\":{\"paths\":["));
    CHECK(!row_has(doc, "alex.r2-imp", "\"sameFilesAs\""));
    CHECK(!has(doc, "\"bundle\"") && !has(doc, "\"builtAt\"") && !has(doc, "\"origin\"") && !has(doc, "\"duplicateId\""));
    CHECK(doc_prose_ok(doc));
    union_add(doc);
    free(doc);
    row_build("alex.r2-imp", hash1, sizeof hash1);
    CHECK(strlen(hash1) == 64);
    printf("-- installed catalog: warm reads, same-size external edits, and replacement roots\n");
    {
        int scans;
        CHECK(sh_ms_set_root(other));
        scans = sh_ms_test_enumerations();
        prepare_warm_map(SH_MODS_ACT_MAP_ADD, "nested\\single");
        CHECK(sh_ms_test_enumerations() > scans);
        scans = sh_ms_test_enumerations();
        doc = list_doc();
        CHECK(has(doc, "\"name\":\"One\"") && !has(doc, "\"key\":\"alex.r2-imp\""));
        free(doc);
        CHECK(sh_ms_test_enumerations() == scans);
        sh_modui_note_changed();
        free(list_doc());
        CHECK(sh_ms_test_enumerations() == scans);
        mt_write(other, "nested\\single\\mod.json", "{\"name\":\"Two\"}");
        CHECK(sh_modui_test_wait_for_change(5000));
        prepare_warm_map(SH_MODS_ACT_MAP_UPDATE, "nested\\single");
        CHECK(sh_ms_test_enumerations() > scans);
        scans = sh_ms_test_enumerations();
        doc = list_doc();
        CHECK(has(doc, "\"name\":\"Two\"") && !has(doc, "\"name\":\"One\""));
        free(doc);
        CHECK(sh_ms_test_enumerations() == scans);
        CHECK(sh_ms_set_root(g_root));
        prepare_warm_map(SH_MODS_ACT_MAP_ADD, "alex.r2-imp");
        CHECK(sh_ms_test_enumerations() > scans);
        scans = sh_ms_test_enumerations();
        doc = list_doc();
        CHECK(row_has(doc, "alex.r2-imp", "\"state\":\"ready\"") && !has(doc, "\"name\":\"Two\""));
        free(doc);
        CHECK(sh_ms_test_enumerations() == scans);
    }
    /* Installing it again: already installed. */
    doc = run_doc(SH_MODS_ACT_INSTALL, src);
    CHECK(has(doc, "\"ok\":true") && (has(doc, "R2 Imp copy is already installed.") || has(doc, "Installed R2 Imp copy")));
    CHECK(doc_prose_ok(doc));
    free(doc);

    printf("-- install a ZIP: its mods are unpacked and installed; a ZIP without a mod or not a ZIP says so\n");
    {
        char zip[MAX_PATH * 2];
        static const char *const names[] = { "zipped/mod.json", "zipped/entities/zipped.decl",
                                             "readme.txt" };
        static const char *const texts[] = { "{\"name\":\"Zipped\",\"author\":\"tester\"}",
                                             "{\r\n\tinherit = \"ai/demon/imp_coop\";\r\n\tzipped = 1;\r\n}\r\n", "hello" };
        _snprintf_s(zip, sizeof zip, _TRUNCATE, "%s\\authoring\\zipped.zip", tmp);
        CHECK(put_zip(zip, names, texts, 3));
        g_main = 0;   /* the window's worker */
        doc = run_doc(SH_MODS_ACT_INSTALL, zip);
        CHECK(has(doc, "\"action\":\"install\",\"ok\":true,\"message\":\"Installed Zipped.\"") && has(doc, "\"apply\":true"));
        free(doc);
        g_main = 1;
        free(run_doc(SH_MODS_ACT_APPLY, NULL));
        doc = list_doc();
        CHECK(bundle_has(doc, "zipped", "\"state\":\"ready\""));
        {
            char s[16] = "";
            row_salt(doc, "zipped", s, sizeof s);
            note_salt(s);
        }
        free(doc);
        free(run_doc(SH_MODS_ACT_UNINSTALL, "zipped"));
        /* mod.json at the ZIP's root (a Workshop download): the folder is named from its "name", never from the
         * temporary folder it was unpacked into */
        {
            static const char *const rnames[] = { "mod.json", "entities/rooted.decl" };
            static const char *const rtexts[] = { "{\"name\":\"Rooted: Demons?\",\"author\":\"tester\"}",
                                                  "{\r\n\tinherit = \"ai/demon/imp_coop\";\r\n\trooted = 1;\r\n}\r\n" };
            char probe[MAX_PATH * 2];
            _snprintf_s(zip, sizeof zip, _TRUNCATE, "%s\\authoring\\rooted.zip", tmp);
            CHECK(put_zip(zip, rnames, rtexts, 2));
            doc = run_doc(SH_MODS_ACT_INSTALL, zip);
            CHECK(has(doc, "\"ok\":true") && !has(doc, "snapmap-plus-zip-"));
            free(doc);
            free(run_doc(SH_MODS_ACT_APPLY, NULL));
            _snprintf_s(probe, sizeof probe, _TRUNCATE, "%s\\Rooted Demons\\mod.json", g_root);
            CHECK(GetFileAttributesA(probe) != INVALID_FILE_ATTRIBUTES);
            doc = list_doc();
            CHECK(!has(doc, "snapmap-plus-zip-"));
            free(doc);
            free(run_doc(SH_MODS_ACT_UNINSTALL, "Rooted Demons"));
        }
        /* reserved Windows device name, path traversal, and punctuation-only name at ZIP root */
        {
            static const char *const cnames[] = { "mod.json", "entities/dev.decl" };
            static const char *const ctexts[] = { "{\"name\":\"CON\",\"author\":\"tester\"}",
                                                  "{\r\n\tinherit = \"ai/demon/imp_coop\";\r\n\tdev = 1;\r\n}\r\n" };
            static const char *const ttexts[] = { "{\"name\":\"../../evil/mod..\",\"author\":\"tester\"}",
                                                  "{\r\n\tinherit = \"ai/demon/imp_coop\";\r\n\tdev = 2;\r\n}\r\n" };
            static const char *const etexts[] = { "{\"name\":\"...\",\"author\":\"tester\"}",
                                                  "{\r\n\tinherit = \"ai/demon/imp_coop\";\r\n\tdev = 3;\r\n}\r\n" };
            char probe[MAX_PATH * 2];
            _snprintf_s(zip, sizeof zip, _TRUNCATE, "%s\\authoring\\con_mod.zip", tmp);
            CHECK(put_zip(zip, cnames, ctexts, 2));
            doc = run_doc(SH_MODS_ACT_INSTALL, zip);
            CHECK(has(doc, "\"ok\":true") && !has(doc, "snapmap-plus-zip-"));
            free(doc);
            free(run_doc(SH_MODS_ACT_APPLY, NULL));
            _snprintf_s(probe, sizeof probe, _TRUNCATE, "%s\\CON_\\mod.json", g_root);
            CHECK(GetFileAttributesA(probe) != INVALID_FILE_ATTRIBUTES);
            free(run_doc(SH_MODS_ACT_UNINSTALL, "CON_"));

            _snprintf_s(zip, sizeof zip, _TRUNCATE, "%s\\authoring\\trav_mod.zip", tmp);
            CHECK(put_zip(zip, cnames, ttexts, 2));
            doc = run_doc(SH_MODS_ACT_INSTALL, zip);
            CHECK(has(doc, "\"ok\":true") && !has(doc, "snapmap-plus-zip-"));
            free(doc);
            free(run_doc(SH_MODS_ACT_APPLY, NULL));
            _snprintf_s(probe, sizeof probe, _TRUNCATE, "%s\\evil mod\\mod.json", g_root);
            CHECK(GetFileAttributesA(probe) != INVALID_FILE_ATTRIBUTES);
            free(run_doc(SH_MODS_ACT_UNINSTALL, "evil mod"));

            _snprintf_s(zip, sizeof zip, _TRUNCATE, "%s\\authoring\\FallbackPack.zip", tmp);
            CHECK(put_zip(zip, cnames, etexts, 2));
            doc = run_doc(SH_MODS_ACT_INSTALL, zip);
            CHECK(has(doc, "\"ok\":true") && !has(doc, "snapmap-plus-zip-"));
            free(doc);
            free(run_doc(SH_MODS_ACT_APPLY, NULL));
            _snprintf_s(probe, sizeof probe, _TRUNCATE, "%s\\FallbackPack\\mod.json", g_root);
            CHECK(GetFileAttributesA(probe) != INVALID_FILE_ATTRIBUTES);
            free(run_doc(SH_MODS_ACT_UNINSTALL, "FallbackPack"));
        }
        _snprintf_s(zip, sizeof zip, _TRUNCATE, "%s\\authoring\\empty.zip", tmp);
        CHECK(put_zip(zip, names + 2, texts + 2, 1));
        doc = run_doc(SH_MODS_ACT_INSTALL, zip);
        CHECK(has(doc, "\"ok\":false,\"message\":\"That ZIP was not installed: it holds no mod: a mod is a folder with a "
                       "mod.json.\""));
        free(doc);
        _snprintf_s(zip, sizeof zip, _TRUNCATE, "%s\\authoring\\fake.zip", tmp);
        mt_write(tmp, "authoring\\fake.zip", "not a zip");
        doc = run_doc(SH_MODS_ACT_INSTALL, zip);
        CHECK(has(doc, "\"ok\":false,\"message\":\"That ZIP was not installed: it cannot be read as a ZIP"));
        free(doc);
    }

    printf("-- a hand-made folder is a new mod at Refresh; two with the same files carry the hint, both serve\n");
    {
        char a[MAX_PATH * 2], b[MAX_PATH * 2];
        static const char BODY[] = "{\r\n\tinherit = \"ai/demon/imp_coop\";\r\n}\r\n";
        _snprintf_s(a, sizeof a, _TRUNCATE, "%s\\twin_a", g_root);
        _snprintf_s(b, sizeof b, _TRUNCATE, "%s\\twin_b", g_root);
        put_fresh_mod(a, "Twin A", "twin_a", BODY);
        put_fresh_mod(b, "Twin B", "twin_b", BODY);
        doc = list_doc();   /* before the scan: not built yet, said plainly */
        CHECK(bundle_has(doc, "twin_a", "\"state\":\"attention\",\"cause\":\"This mod has not been built yet; press Refresh to build it.\""));
        CHECK(bundle_has(doc, "twin_a", "\"name\":\"Twin A\""));
        CHECK(bundle_has(doc, "twin_a", "\"tags\":[]"));
        free(doc);
        doc = run_doc(SH_MODS_ACT_RESCAN, NULL);
        free(doc);
        doc = list_doc();
        CHECK(bundle_has(doc, "twin_a", "\"tags\":[\"prop-set\",\"props\"]"));
        row_salt(doc, "twin_a", salt_a, sizeof salt_a);
        row_salt(doc, "twin_b", salt_b, sizeof salt_b);
        note_salt(salt_a);
        note_salt(salt_b);
        CHECK(sh_salt_valid(salt_a, strlen(salt_a)) && sh_salt_valid(salt_b, strlen(salt_b)) && strcmp(salt_a, salt_b));
        CHECK(bundle_has(doc, "twin_a", "\"state\":\"ready\"") && bundle_has(doc, "twin_b", "\"state\":\"ready\""));
        CHECK(row_has(doc, "twin_a", "\"sameFilesAs\":{\"name\":\"Twin B\",\"folder\":\"twin_b\",\"count\":1}"));
        CHECK(row_has(doc, "twin_b", "\"sameFilesAs\":{\"name\":\"Twin A\",\"folder\":\"twin_a\",\"count\":1}"));
        CHECK(!row_has(doc, "alex.r2-imp", "\"sameFilesAs\""));
        CHECK(doc_prose_ok(doc));
        union_add(doc);
        free(doc);
        /* The files stay where the author put them; the folder kept its name. */
        CHECK(mt_has(a, "entities\\twin.decl"));
        dr = doctor(0);
        CHECK(has(dr, "MODS: doctor: mod mods\\twin_a (Twin A): ready\n"));
        CHECK(has(dr, "MODS: doctor: mod mods\\twin_a: carries 1 of the same files as mods\\twin_b; both are mods of their own\n"));
        CHECK(lines_prose_ok(dr));
    }

    printf("-- attention: a failed build, earlier shapes, each cause one plain sentence with the next step\n");
    {
        char bad[MAX_PATH * 2], old[MAX_PATH * 2], pkg[MAX_PATH * 2], cause[600];
        _snprintf_s(bad, sizeof bad, _TRUNCATE, "%s\\broken", g_root);
        put_fresh_mod(bad, "Broken", "broken", "{\r\n\tinherit = \"ai/demon/imp_coop\";\r\n");   /* unbalanced */
        _snprintf_s(old, sizeof old, _TRUNCATE, "%s\\old_shape", g_root);
        CreateDirectoryA(old, NULL);
        mt_write(old, "mod.json", "{\"id\":\"alex.old\",\"name\":\"Old\",\"version\":\"1.0.0\"}");
        mt_write(old, "entities\\x.decl", "{\r\n}\r\n");
        _snprintf_s(pkg, sizeof pkg, _TRUNCATE, "%s\\packaged", g_root);
        CreateDirectoryA(pkg, NULL);
        mt_write(pkg, "package.json", "{\"id\":\"alex.pkg\",\"version\":\"1.0.0\"}");
        doc = run_doc(SH_MODS_ACT_RESCAN, NULL);
        free(doc);
        doc = list_doc();
        CHECK(bundle_has(doc, "broken", "\"state\":\"attention\""));
        CHECK(row_str(doc, "broken", "cause", cause, sizeof cause) && !strncmp(cause, "This mod could not be built: ", 29));
        if (cause[0]) printf("    broken: %s\n", cause);
        /* A mod in an older shape gets the one sentence, never advice to edit mod.json by hand. */
        CHECK(row_str(doc, "old_shape", "cause", cause, sizeof cause) &&
              !strcmp(cause, "Run the Snapmap+ installer to update this mod from an earlier version."));
        if (cause[0]) printf("    old_shape: %s\n", cause);
        CHECK(row_str(doc, "packaged", "cause", cause, sizeof cause) &&
              !strcmp(cause, "Run the Snapmap+ installer to update this mod from an earlier version."));
        /* A folder refused before anything was built carries no built file, which the page says as "Not built";
         * it can still be opened and removed (the dry run and the Recycle Bin), though nothing of it serves. */
        CHECK(row_has(doc, "old_shape", "\"size\":0,\"files\":0") && bundle_has(doc, "old_shape", "\"state\":\"attention\""));
        CHECK(row_has(doc, "packaged", "\"size\":0,\"files\":0") && row_has(doc, "broken", "\"size\":0,\"files\":0"));
        {
            char empty[MAX_PATH * 2], deep[MAX_PATH * 2], *pv;
            /* A folder with no mod.json and no file at any depth is listed as what it is. */
            _snprintf_s(empty, sizeof empty, _TRUNCATE, "%s\\leftover", g_root);
            _snprintf_s(deep, sizeof deep, _TRUNCATE, "%s\\inner", empty);
            CreateDirectoryA(empty, NULL);
            CreateDirectoryA(deep, NULL);
            CHECK(sh_modui_test_wait_for_change(5000));
            free(doc);
            doc = list_doc();
            CHECK(row_str(doc, "leftover", "cause", cause, sizeof cause) && !strcmp(cause, "This folder is empty."));
            CHECK(bundle_has(doc, "leftover", "\"state\":\"attention\"") && row_has(doc, "leftover", "\"size\":0,\"files\":0") &&
                  row_has(doc, "leftover", "\"salt\":\"\""));
            pv = run_doc(SH_MODS_ACT_UNINSTALL_PREVIEW, "leftover");
            CHECK(has(pv, "\"ok\":true") && has(pv, "\"folder\":\"leftover\",\"disposition\":\"recycle\"") && doc_prose_ok(pv));
            free(pv);
            int swept = g_sweeps_async;
            CHECK(!worker_doc(SH_MODS_ACT_UNINSTALL, "leftover", 1, 0, 1));
            pv = worker_doc(SH_MODS_ACT_UNINSTALL, "leftover", 0, 1, 1);
            CHECK(has(pv, "\"ok\":false") && has(pv, "the mods folder changed") && mt_exists(empty));
            CHECK(g_sweeps_async == swept);
            free(pv);
            g_replace_folder = empty;
            pv = worker_doc(SH_MODS_ACT_UNINSTALL, "leftover", 0, 0, 1);
            g_replace_folder = NULL;
            CHECK(has(pv, "\"ok\":false") && has(pv, "the mods folder changed") && mt_exists(empty));
            CHECK(g_sweeps_async == swept);
            free(pv);
            pv = worker_doc(SH_MODS_ACT_UNINSTALL, "leftover", 0, 0, 2);
            CHECK(g_sweeps_async == swept + 1);
            CHECK(has(pv, "\"ok\":true") && GetFileAttributesA(empty) == INVALID_FILE_ATTRIBUTES && doc_prose_ok(pv));
            /* a folder that served nothing is removed, never "uninstalled" */
            CHECK(has(pv, "\"message\":\"Removed leftover from this computer. Its folder was moved to the Recycle Bin") &&
                  !has(pv, "ninstalled"));
            free(pv);
            prepare_map(SH_MODS_ACT_UNINSTALL_PREVIEW, "packaged");
            pv = run_doc(SH_MODS_ACT_UNINSTALL_PREVIEW, "packaged");
            CHECK(has(pv, "\"ok\":true") && has(pv, "\"folder\":\"packaged\",\"disposition\":\"recycle\""));
            free(pv);
            /* A write between preflight and RUN refuses without rescanning on the game thread. */
            prepare_map(SH_MODS_ACT_UNINSTALL, "packaged");
            int scans = sh_ms_test_enumerations();
            mt_write(pkg, "notes.txt", "new author file");
            pv = run_doc(SH_MODS_ACT_UNINSTALL, "packaged");
            CHECK(has(pv, "\"ok\":false") && mt_exists(pkg) && sh_ms_test_enumerations() == scans);
            free(pv);
            prepare_map(SH_MODS_ACT_UNINSTALL_PREVIEW, "packaged");
            free(run_doc(SH_MODS_ACT_UNINSTALL_PREVIEW, "packaged"));
            /* Replace the entire folder under the same name before confirming. */
            mt_remove_tree(pkg);
            mt_write(pkg, "package.json", "{\"id\":\"new.pkg\",\"version\":\"1.0.0\"}");
            prepare_map(SH_MODS_ACT_UNINSTALL, "packaged");
            pv = run_doc(SH_MODS_ACT_UNINSTALL, "packaged");
            CHECK(has(pv, "\"ok\":false") && has(pv, "Review the removal") && mt_exists(pkg));
            free(pv);
            prepare_map(SH_MODS_ACT_UNINSTALL_PREVIEW, "packaged");
            free(run_doc(SH_MODS_ACT_UNINSTALL_PREVIEW, "packaged"));
            prepare_map(SH_MODS_ACT_UNINSTALL, "packaged");
            pv = run_doc(SH_MODS_ACT_UNINSTALL, "packaged");
            CHECK(has(pv, "\"ok\":true") && GetFileAttributesA(pkg) == INVALID_FILE_ATTRIBUTES);
            CHECK(has(pv, " from this computer. Its folder was moved to the Recycle Bin") && has(pv, "\"message\":\"Removed ") &&
                  !has(pv, "ninstalled"));
            free(pv);
            free(doc);
            doc = list_doc();
            CHECK(!has(doc, "\"key\":\"leftover\"") && !has(doc, "\"key\":\"packaged\"") && has(doc, "\"key\":\"old_shape\""));
        }
        {
            /* An older builder part gets the same sentence. */
            char older[MAX_PATH * 2];
            _snprintf_s(older, sizeof older, _TRUNCATE, "%s\\older_block", g_root);
            CreateDirectoryA(older, NULL);
            mt_write(older, "mod.json", "{\"name\":\"Older\",\"snapmap-plus\":{\"format\":1,\"bundle\":\"x\"}}");
            free(run_doc(SH_MODS_ACT_RESCAN, NULL));
            free(doc);
            doc = list_doc();
            CHECK(row_str(doc, "older_block", "cause", cause, sizeof cause) &&
                  !strcmp(cause, "Run the Snapmap+ installer to update this mod from an earlier version."));
            if (cause[0]) printf("    older_block: %s\n", cause);
            mt_remove_tree(older);
        }
        CHECK(doc_prose_ok(doc));
        union_add(doc);
        free(doc);
        /* The Files view names the cause too, plainly. */
        doc = run_doc(SH_MODS_ACT_FILES, "broken");
        CHECK(has(doc, "\"ok\":true") && has(doc, "\"cause\":\"This mod could not be built: ") && doc_prose_ok(doc));
        free(doc);
        mt_remove_tree(bad);
        mt_remove_tree(old);
        mt_remove_tree(pkg);
        doc = run_doc(SH_MODS_ACT_RESCAN, NULL);
        free(doc);
    }

    printf("-- the causes the builder and the store raise today, each one plain sentence with its next step\n");
    {
        static const struct { const char *cause, *want; } C[] = {
            { "mod.json was edited after its last build; press Refresh in the Mods tab to build it again",
              "Its mod.json was changed after it was last built; press Refresh to build it again." },
            { "assets/generated/decls/entitydef/mods/abcdefgh/imp.decl is missing or unreadable",
              "assets/generated/decls/entitydef/mods/abcdefgh/imp.decl changed or went away after the mod was built; press "
              "Refresh to build it again." },
            { "assets/x.decl does not match mod.json (damaged or edited)",
              "assets/x.decl changed or went away after the mod was built; press Refresh to build it again." },
            { "mod.json: unexpected '}' at byte 12",
              "Its mod.json is not valid JSON (unexpected '}' at byte 12); fix it in a text editor and press Refresh." },
            { "cannot read mod.json", "Its mod.json could not be read; close any program that has it open and press Refresh." },
        };
        size_t i;
        for (i = 0; i < sizeof C / sizeof C[0]; i++) {
            char *got = sh_modui_test_plain_cause(C[i].cause);
            CHECK(got && !strcmp(got, C[i].want));
            if (got && strcmp(got, C[i].want)) printf("    got: %s\n", got);
            CHECK(got && !strstr(got, "could not be built"));
            free(got);
        }
    }

    printf("-- the plain words: salts, hashes and the internal words never reach a sentence\n");
    {
        CHECK(prose_ok("Install a folder."));
        CHECK(!prose_ok("the bundle 0123456789abcdef0123 is gone"));
    }

    printf("-- the content answer and Clear cache: storage, lines, cleared totals, and honest unreadable failures\n");
    {
        g_cache_line[0] = "Imp Arena: R2 Imp copy, 2 objects, 1.2 MB";
        g_cache_row[0] = "00aa11bb22cc33dd44ee55ff66778899";
        g_cache_line[1] = "Solo Arena: Solo, 0.4 MB";
        g_cache_row[1] = "99887766ff55ee44dd33cc22bb11aa00";
        g_cache_line[2] = "Map content: 1.6 MB for 2 maps.";
        g_cache_row[2] = NULL;
        g_cache_line[3] = "Part of another mod is here.";
        g_cache_row[3] = "";
        g_cache_lines_n = 4;
        doc = run_doc(SH_MODS_ACT_CONTENT, NULL);
        CHECK(has(doc, "\"lines\":[\"Imp Arena: R2 Imp copy, 2 objects, 1.2 MB\",\"Solo Arena: Solo, 0.4 MB\","
                       "\"Map content: 1.6 MB for 2 maps.\",\"Part of another mod is here.\"]"));
        CHECK(has(doc, "\"rows\":[\"00aa11bb22cc33dd44ee55ff66778899\",\"99887766ff55ee44dd33cc22bb11aa00\",\"\",null]"));
        CHECK(has(doc, "\"storage\":\"Map content: 1.6 MB for 2 maps.\""));
        CHECK(has(doc, "\"evictableBytes\":4294967300,\"retainedBytes\":123456,\"unreadable\":0"));
        free(doc);

        memset(&g_sweep_stats, 0, sizeof g_sweep_stats);
        g_sweep_stats.bytes_removed = (unsigned long long)(1.9 * 1024.0 * 1024.0 * 1024.0);
        g_sweeps_sync = 0;
        g_cache_lines_n = 0;
        doc = run_doc(SH_MODS_ACT_CONTENT, "removePlayed");
        CHECK(g_sweeps_sync == 1 && g_last_drop_played == 1);
        CHECK(has(doc, "\"ok\":true,\"message\":\"Cleared 1.9 GB of cached map content.\"") && doc_prose_ok(doc));
        free(doc);

        memset(&g_sweep_stats, 0, sizeof g_sweep_stats);
        doc = run_doc(SH_MODS_ACT_CONTENT, "removePlayed");
        CHECK(has(doc, "The cache changed.") && !has(doc, "No cached map content to clear"));
        free(doc);
        g_sweep_stats.unreadable = 2;
        doc = run_doc(SH_MODS_ACT_CONTENT, "removePlayed");
        CHECK(has(doc, "\"ok\":false,\"message\":\"Could not clear cached map content because 2 saved maps or prefabs could not be read.\""));
        CHECK(doc_prose_ok(doc));
        free(doc);
        memset(&g_sweep_stats, 0, sizeof g_sweep_stats);

        /* Action 24 (retired addToMine) is unassigned and answers Unknown action. */
        doc = run_doc(24, "00aa11bb22cc33dd44ee55ff66778899");
        CHECK(has(doc, "\"action\":\"unknown\",\"ok\":false,\"message\":\"Unknown action.\""));
        free(doc);
    }

    printf("-- the open map: rows by salt, the asset rule's states, plain causes\n");
    load_map_naming("alexrimp", hash1, "R2 Imp copy", NULL);
    CHECK(g_activations >= 1);
    g_placed[0] = "mods/alexrimp/imp_copy";
    g_placed[1] = "snapmaps/visblockers/industrial/cap_01";
    g_placed_count = 2;
    doc = list_doc();
    CHECK(has(doc, "\"map\":{\"entities\":2,\"session\":") && has(doc, ",\"names\":2,\"rows\":["));
    CHECK(has(doc, "\"rows\":[{\"salt\":\"alexrimp\",\"name\":\"R2 Imp copy\""));
    CHECK(has(doc, "\"state\":\"active\",\"cause\":\"\",\"key\":\"alex.r2-imp\""));
    CHECK(has(doc, "\"placed\":[{\"salt\":\"alexrimp\""));
    CHECK(doc_prose_ok(doc));
    free(doc);
    load_map_naming("zzothers", "00000000000000000000000000000000000000000000000000000000000000bb", "Hell Guards", "mods/zzothers/x");
    doc = list_doc();
    CHECK(has(doc, "\"state\":\"missing\",\"cause\":\"This map uses Hell Guards, which is not installed.\",\"key\":\"\""));
    CHECK(doc_prose_ok(doc));
    free(doc);
    sh_modmanifest_reset();
    g_placed_count = -1;

    printf("-- Update: a map's pinned row of an installed mod moves to the installed version (D23), or is refused (D23a)\n");
    {
        static const char UNIT[] = "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc";
        sh_modmanifest_list prow;
        sh_modmanifest_row pr;
        const char *roots[1] = { "entities/imp_copy" }, *units[1] = { UNIT };
        char err[256], *ptext;
        size_t ptl = 0;
        sh_modmanifest_list now;
        int marks;
        memset(&prow, 0, sizeof prow);
        memset(&pr, 0, sizeof pr);
        strcpy_s(pr.salt, sizeof pr.salt, "alexrimp");
        sh_modmanifest_row_set_name(&pr, "R2 Imp copy");
        pr.size = 42;
        CHECK(sh_modmanifest_row_pin(&pr, roots, units, 1));
        CHECK(sh_modmanifest_list_add(&prow, &pr));
        ptext = sh_modmanifest_write(MAP, sizeof MAP - 1, &prow, &ptl, err, sizeof err);
        CHECK(ptext != NULL);
        sh_modmanifest_row_free(&pr);
        sh_modmanifest_list_free(&prow);
        if (ptext) {
            g_placed[0] = "mods/alexrimp/imp_copy";
            g_placed_count = 1;
            g_map_on = 1;
            open_test_map();
            sh_modmanifest_prepare_load(ptext, ptl);
            memset(&now, 0, sizeof now);
            CHECK(sh_modmanifest_current(&now) == 1 && now.rows[0].pinned);
            sh_modmanifest_list_free(&now);
            /* The row is pinned and the installed version serves the same bytes (modpin: 0): no Update is offered,
             * and the action finds nothing to update. */
            g_row_differs = 0;
            doc = list_doc();
            CHECK(!has(doc, "\"update\":\"This map uses another version"));
            free(doc);
            doc = run_doc(SH_MODS_ACT_MAP_UPDATE, "alexrimp");
            CHECK(has(doc, "\"ok\":false,\"message\":\"This map has no other version of that mod to update.\""));
            free(doc);
            /* The same for a row the installed folder cannot be compared with (-1). */
            g_row_differs = -1;
            doc = list_doc();
            CHECK(!has(doc, "\"update\":\"This map uses another version"));
            free(doc);
            /* The installed version would change what the row serves: the map row offers the update. */
            g_row_differs = 1;
            doc = list_doc();
            CHECK(!has(doc, "\"update\":\"This map uses another version of R2 Imp copy than the one you have.\""));
            CHECK(doc_prose_ok(doc));
            free(doc);
            /* The installed version lacks an object the map places: refused, nothing moves. */
            g_placed[0] = "mods/alexrimp/imp_copy";
            g_placed[1] = "mods/alexrimp/no_such_object";
            g_placed_count = 2;
            doc = run_doc(SH_MODS_ACT_MAP_UPDATE, "alexrimp");
            CHECK(has(doc, "\"ok\":false,\"message\":\"R2 Imp copy was not updated: no_such_object is not in the version "
                           "you have installed.\""));
            free(doc);
            memset(&now, 0, sizeof now);
            CHECK(sh_modmanifest_current(&now) == 1 && now.rows[0].pinned);
            sh_modmanifest_list_free(&now);
            /* Nothing to update for a salt the map does not hold pinned, or with no salt. */
            doc = run_doc(SH_MODS_ACT_MAP_UPDATE, "zzothers");
            CHECK(has(doc, "\"ok\":false,\"message\":\"This map has no other version of that mod to update.\""));
            free(doc);
            doc = run_doc(SH_MODS_ACT_MAP_UPDATE, "");
            CHECK(has(doc, "\"ok\":false,\"message\":\"Select a mod first.\""));
            free(doc);
            /* The map places none of the mod's objects: the row moves, and the sentence names no object count. */
            g_placed_count = 0;
            marks = g_marks;
            doc = run_doc(SH_MODS_ACT_MAP_UPDATE, "alexrimp");
            CHECK(has(doc, "\"ok\":true,\"message\":\"This map now uses the version of R2 Imp copy you have installed.\""));
            CHECK(!has(doc, "all 0 of its objects"));
            free(doc);
            CHECK(g_marks == marks + 1);
            memset(&now, 0, sizeof now);
            CHECK(sh_modmanifest_current(&now) == 1 && !now.rows[0].pinned && !strcmp(now.rows[0].build, hash1));
            sh_modmanifest_list_free(&now);
            /* Pin the row again (the map is loaded afresh). */
            sh_modmanifest_prepare_load(ptext, ptl);
            memset(&now, 0, sizeof now);
            CHECK(sh_modmanifest_current(&now) == 1 && now.rows[0].pinned);
            sh_modmanifest_list_free(&now);
            /* The installed version carries everything the map places: the row becomes local, the map is marked
             * modified, and the sentence says so. */
            g_placed[0] = "mods/alexrimp/imp_copy";
            g_placed_count = 1;
            marks = g_marks;
            doc = run_doc(SH_MODS_ACT_MAP_UPDATE, "alexrimp");
            CHECK(has(doc, "\"ok\":true,\"message\":\"This map now uses the version of R2 Imp copy you have installed for "
                           "its object.\""));
            free(doc);
            CHECK(g_marks == marks + 1);
            memset(&now, 0, sizeof now);
            CHECK(sh_modmanifest_current(&now) == 1 && !now.rows[0].pinned && !strcmp(now.rows[0].build, hash1));
            sh_modmanifest_list_free(&now);
            doc = list_doc();
            CHECK(!has(doc, "\"update\":\"This map uses another version"));   /* nothing left to update */
            free(doc);

            /* The author publishes the map in this session: the publish's save pins a copy of its rows for the
             * published copy alone, so the open map never says it uses another version of the author's own mod. */
            {
                char *saved;
                size_t sl = 0;
                g_row_differs = 1;
                sh_modmanifest_set_pin(t_publish_pin);
                saved = sh_modmanifest_on_save(MAP, sizeof MAP - 1, &sl);
                sh_modmanifest_set_pin(NULL);
                CHECK(saved != NULL && g_pins == 1);
                CHECK(saved && strstr(saved, "\"local\":true") && !strstr(saved, "\"units\""));
                memset(&now, 0, sizeof now);
                CHECK(sh_modmanifest_current(&now) == 1 && !now.rows[0].pinned);
                sh_modmanifest_list_free(&now);
                doc = list_doc();
                CHECK(!has(doc, "\"update\":\"This map uses another version"));
                free(doc);
                g_row_differs = 0;
                if (saved) HeapFree(GetProcessHeap(), 0, saved);
            }
            HeapFree(GetProcessHeap(), 0, ptext);
        }
        g_placed_count = -1;
        g_map_on = 0;
        sh_modmanifest_reset();
    }

    printf("-- Use in this map, Remove from map, Uninstall: dry runs drive the confirmations\n");
    _snprintf_s(saves, sizeof saves, _TRUNCATE, "%s\\saves", tmp);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\76561198000000000\\SNAPMAPSABCDEF0123456789ABCD", saves);
    mt_write(path, "game.details", "checksum=1\r\nitemId=6ae40b378bf5037d3d63bd23\r\nmetadata={\"localId\":\"ABCDEF0123456789ABCD\","
                                   "\"name\":\"Imp Arena\",\"lastModified\":1793364363900,\"tags\":[\"mods\"]}\r\nmodified=1793364363900\r\n");
    sh_saved_maps_set_root(saves);
    {
        char claims[400];
        /* A claim names the namespaces (salts) of the published map's units; no secret is stored. */
        _snprintf_s(claims, sizeof claims, _TRUNCATE, "{\"item123\":{\"mods\":[\"alexrimp\"],\"at\":1793164663}}");
        CHECK(sh_mb_record_put(g_root, "map-claims", claims));
        CHECK(sh_mb_record_put(g_root, "links", "{\"item123\":{\"cloud\":\"6ae40b378bf5037d3d63bd23\","
                                                "\"local\":\"ABCDEF0123456789ABCD\",\"at\":1793164563}}"));
    }
    {
        /* One saved map carries a row of the imp mod. */
        sh_modmanifest_list rows;
        sh_modmanifest_row row;
        char err[256], *text;
        size_t tl = 0;
        memset(&rows, 0, sizeof rows);
        memset(&row, 0, sizeof row);
        strcpy_s(row.salt, sizeof row.salt, "alexrimp");
        strcpy_s(row.build, sizeof row.build, hash1);
        sh_modmanifest_row_set_name(&row, "R2 Imp copy");
        CHECK(sh_modmanifest_list_add(&rows, &row));
        text = sh_modmanifest_write(MAP, sizeof MAP - 1, &rows, &tl, err, sizeof err);
        CHECK(text != NULL);
        if (text) {
            char slot[MAX_PATH * 2];
            put_saved_decl(path, text, tl);
            g_raw_fixture = _strdup(text);
            _snprintf_s(slot, sizeof slot, _TRUNCATE, "%s\\76561198000000000\\SNAPMAPSCROSSING", saves);
            mt_write(slot, "game.details", "metadata={\"name\":\" ^1Crossing^7 \"}\n");
            put_saved_decl(slot, text, tl);
            _snprintf_s(slot, sizeof slot, _TRUNCATE, "%s\\76561198000000000\\SNAPMAPSZZZ", saves);
            mt_write(slot, "game.details", "metadata={}\n");
            put_saved_decl(slot, text, tl);
            {
                const char *start = strchr(text, '{');
                char *named = malloc(tl + 64);
                CHECK(start && named);
                if (start && named) {
                    sprintf_s(named, tl + 64, "{\"name\":\"Depot\",%s", start + 1);
                    _snprintf_s(slot, sizeof slot, _TRUNCATE, "%s\\76561198000000000\\SNAPMAPSDEPOT", saves);
                    mt_write(slot, "game.details", "metadata={}\n");
                    put_saved_decl(slot, named, strlen(named));
                }
                free(named);
            }
            HeapFree(GetProcessHeap(), 0, text);
        }
        sh_modmanifest_list_free(&rows);
    }
    open_test_map();
    g_tagged = 1;
    load_map_naming("alexrimp", hash1, "R2 Imp copy", NULL);
    doc = list_doc();
    CHECK(has(doc, "\"name\":\"Imp Arena\",\"saved\":"));
    CHECK(has(doc, "\"published\":{\"state\":\"published\",\"at\":1793164563},\"uploaded\":{\"claimed\":true,"));
    CHECK(bundle_has(doc, "alex.r2-imp", "\"state\":\"ready\"") && row_has(doc, "alex.r2-imp", "\"publishedMaps\":1"));
    CHECK(has(doc, "\"mods\":[{\"key\":\"alex.r2-imp\",\"salt\":\"alexrimp\",\"name\":\"R2 Imp copy\","
                   "\"state\":\"installed\",\"placedEntities\":["));
    CHECK(has(doc, "\"placedCount\":2,"));
    CHECK(has(doc, "\"vanilla\":false,\"audience\":\"snapmapplus\",\"uses\":[],\"notice\":\"Needs Snapmap+: snapmapplus.com\",\"noticeRoom\":96"));
    CHECK(doc_prose_ok(doc));
    union_add(doc);
    free(doc);
    /* Use in this map: twin_a, nothing placed. */
    int map_scans = sh_ms_test_enumerations();
    g_marks = 0;
    prepare_map(SH_MODS_ACT_MAP_ADD, "twin_a");
    doc = run_doc(SH_MODS_ACT_MAP_ADD, "twin_a");
    CHECK(has(doc, "\"ok\":true,\"message\":\"Twin A is now used by the whole of Imp Arena; save the map to keep it.\""));
    CHECK(g_marks == 1 && doc_prose_ok(doc));
    free(doc);
    doc = run_doc(SH_MODS_ACT_MAP_ADD, "twin_a");
    CHECK(has(doc, "\"ok\":true,\"message\":\"Twin A is already used by the whole of Imp Arena.\""));
    free(doc);
    {
        /* A map DOOM names by a string tag (a template) is named by the game's own text for it; a tag the string
         * table does not hold, or whose text is a tag, is no name: "this map", and no tag in any sentence. A name
         * is said as DOOM draws it: the game's text for the Basic template is "^fTemplate: ^7Basic" (read live), and
         * a typed name's colour escapes go the same way; a caret that is no escape stays. */
        static const struct { const char *saved; int labels; const char *name_key, *where; } T[] = {
            { "#str_snapmap_template_basic", 1, "\"name\":\"Template: Basic\",\"saved\":", "Template: Basic" },
            { "^1Red ^7Keep^", 0, "\"name\":\"Red Keep^\",\"saved\":", "Red Keep^" },
            { " ^3 Up ^ Down ", 0, "\"name\":\"Up ^ Down\",\"saved\":", "Up ^ Down" },
            { "#str_only_colours", 1, NULL, "this map" },
            { "^4", 0, NULL, "this map" },
            { "#str_snapmap_template_basic", 0, NULL, "this map" },
            { "#str_names_itself", 1, NULL, "this map" },
            { "#str_not_in_the_table", 1, NULL, "this map" },
        };
        size_t t;
        for (t = 0; t < sizeof T / sizeof T[0]; t++) {
            char details[600], want[200];
            _snprintf_s(details, sizeof details, _TRUNCATE,
                        "checksum=1\r\nitemId=6ae40b378bf5037d3d63bd23\r\nmetadata={\"localId\":\"ABCDEF0123456789ABCD\","
                        "\"name\":\"%s\",\"lastModified\":1793364363900,\"tags\":[\"mods\"]}\r\nmodified=1793364363900\r\n", T[t].saved);
            mt_write(path, "game.details", details);
            g_labels_on = T[t].labels;
            doc = run_doc(SH_MODS_ACT_MAP_ADD, "twin_a");
            _snprintf_s(want, sizeof want, _TRUNCATE, "\"message\":\"Twin A is already used by the whole of %s.\"", T[t].where);
            CHECK(has(doc, want) && !has(doc, "#str_") && doc_prose_ok(doc));
            free(doc);
            doc = list_doc();
            CHECK(!has(doc, "#str_") && has(doc, T[t].name_key ? T[t].name_key : "\"name\":\"\",\"saved\":"));
            if (!T[t].name_key) CHECK(!has(doc, "Template: Basic"));
            CHECK(!has(doc, "^f") && !has(doc, "^7") && !has(doc, "^1") && !has(doc, "^3") && !has(doc, "^4"));
            free(doc);
        }
        g_labels_on = 0;
        mt_write(path, "game.details", "checksum=1\r\nitemId=6ae40b378bf5037d3d63bd23\r\nmetadata={\"localId\":\"ABCDEF0123456789ABCD\","
                                       "\"name\":\"Imp Arena\",\"lastModified\":1793364363900,\"tags\":[\"mods\"]}\r\nmodified=1793364363900\r\n");
    }
    doc = list_doc();
    CHECK(has(doc, "\"key\":\"twin_a\",\"salt\":\"") && has(doc, "\"usesMap\":true,\"nothingPlaced\":true"));
    union_add(doc);
    free(doc);
    prepare_map(SH_MODS_ACT_MAP_REMOVE_PREVIEW, "twin_a");
    doc = run_doc(SH_MODS_ACT_MAP_REMOVE_PREVIEW, "twin_a");
    CHECK(has(doc, "\"preview\":{\"action\":\"mapRemoveMod\",\"key\":\"twin_a\",\"name\":\"Twin A\""));
    CHECK(has(doc, "\"entityCount\":0,") && has(doc, "\"manifestRow\":true"));
    free(doc);
    prepare_map(SH_MODS_ACT_MAP_REMOVE, "twin_a");
    doc = run_doc(SH_MODS_ACT_MAP_REMOVE, "twin_a");
    CHECK(has(doc, "\"ok\":true,\"message\":\"Removed Twin A from Imp Arena; nothing placed used it.\""));
    free(doc);
    free(run_doc(SH_MODS_ACT_MAP_UPDATE, "alexrimp"));
    CHECK(sh_ms_test_enumerations() == map_scans);
    doc = list_doc();
    CHECK(!has(doc, "\"rules\":") && !has(doc, "\"namedRules\":"));
    free(doc);
    doc = run_doc(SH_MODS_ACT_MAP_ADD, "alex.r2-imp");
    CHECK(has(doc, "\"ok\":false") && has(doc, "Place an object"));
    free(doc);
    /* Remove from map never leaves objects without a row: the row goes once the delete has committed and
     * the map holds none of the mod's objects; objects still there keep it. */
    g_delete_keeps = 1;
    g_undo_pending = 1;
    log_clear();
    doc = run_doc(SH_MODS_ACT_MAP_REMOVE, "alex.r2-imp");
    CHECK(has(doc, "\"ok\":true") && current_has("alexrimp"));
    free(doc);
    CHECK(sh_modui_poll_due() == 1);
    (void)sh_modui_poll_main(NULL);
    CHECK(current_has("alexrimp"));                 /* not committed yet: nothing dropped */
    doc = run_doc(SH_MODS_ACT_MAP_REMOVE, "alex.r2-imp");
    CHECK(has(doc, "\"ok\":false") && has(doc, "finishing a delete"));
    free(doc);
    g_undo_pending = 0;
    (void)sh_modui_poll_main(NULL);
    CHECK(current_has("alexrimp") && has(g_logbuf, "of its objects are still in the map, so its row stays"));
    CHECK(ent_alive(1) && ent_alive(2) && g_tagged == 1);
    g_delete_keeps = 0;
    g_deleted_n = 0;
    {
        int deletes = g_delete_calls;
        free(run_doc(SH_MODS_ACT_MAP_REMOVE_PREVIEW, "alex.r2-imp"));
        g_ents[1].alive = 0;
        doc = run_doc(SH_MODS_ACT_MAP_REMOVE, "alex.r2-imp");
        CHECK(has(doc, "\"ok\":false") && has(doc, "Review the removal"));
        CHECK(g_delete_calls == deletes && current_has("alexrimp") && ent_alive(2));
        free(doc);
        g_ents[1].alive = 1;
        free(run_doc(SH_MODS_ACT_MAP_REMOVE_PREVIEW, "alex.r2-imp"));
        g_wire_dst[0] = 2;
        doc = run_doc(SH_MODS_ACT_MAP_REMOVE, "alex.r2-imp");
        CHECK(has(doc, "\"ok\":false") && g_delete_calls == deletes && ent_alive(1) && ent_alive(2));
        free(doc);
        g_wire_dst[0] = 1;
    }
    /* The imp mod: the dry run of Remove from map and of Uninstall. */
    doc = run_doc(SH_MODS_ACT_MAP_REMOVE_PREVIEW, "alex.r2-imp");
    CHECK(has(doc, "\"entityCount\":2,") && has(doc, "\"tagRemoved\":true,\"vanillaAfter\":true"));
    CHECK(!has(doc, "\"usesMap\":true"));
    free(doc);
    int walks = g_raw_reads;
    prepare_map(SH_MODS_ACT_UNINSTALL_PREVIEW, "alex.r2-imp");
    /* A prefab's direct Use in this map must leave the WebView's prepared
     * uninstall intact. A second scan here would run on the game thread. */
    CHECK(sh_modscope_run_action(SH_MODS_ACT_MAP_ADD, "alex.r2-imp") >= 0);
    doc = run_doc(SH_MODS_ACT_UNINSTALL_PREVIEW, "alex.r2-imp");
    CHECK(g_raw_reads == walks + 1 && g_raw_thread != GetCurrentThreadId());
    CHECK(sh_ms_test_enumerations() == map_scans);
    printf("  warm list, add, update, previews, map removal and commit: %d library enumerations\n",
           sh_ms_test_enumerations() - map_scans);
    CHECK(has(doc, "\"install\":{\"folder\":\"alex.r2-imp\",\"disposition\":\"recycle\",\"savedMaps\":4,"));
    CHECK(has(doc, "\"savedMapNames\":[\"Crossing\",\"Depot\",\"Imp Arena\",\"ZZZ\"]"));
    CHECK(has(doc, "\"rawmaps\":[\"rawmaps\\\\Arena.json\",\"rawmaps\\\\Zoo.json\"]"));
    CHECK(has(doc, "\"prefabs\":[\"Kit\\\\Door.json\"],\"undoCleared\":true"));
    {
        const char *args[] = {"uninstall", "alex.r2-imp"};
        g_doctor[0] = 0;
        CHECK(sh_modui_command(2, args, doctor_line, NULL) == 1);
        CHECK(has(g_doctor, "saved map: Imp Arena") && has(g_doctor, "rawmap: rawmaps\\Zoo.json") &&
              has(g_doctor, "prefab: Kit\\Door.json"));
    }
    free(g_raw_fixture);
    g_raw_fixture = NULL;
    CHECK(has(doc, "\"editorRows\":[") && doc_prose_ok(doc));
    free(doc);
    prepare_map(SH_MODS_ACT_UNINSTALL, "alex.r2-imp");
    doc = run_doc(SH_MODS_ACT_UNINSTALL, "alex.r2-imp");
    CHECK(has(doc, "\"ok\":false") && has(doc, "Review the removal") && ent_alive(1) && ent_alive(2));
    free(doc);
    /* A missing committed snapshot is not proof that no map is open.
     * Neither a failed fallback nor an incomplete list can authorize removal. */
    g_map_unreadable = 1;
    for (int fallback = -1; fallback <= 0; ++fallback) {
        int clears = g_undo_clears, deletes = g_delete_calls, swept = g_sweeps_async;
        g_placed_count = fallback;
        prepare_map(SH_MODS_ACT_UNINSTALL, "alex.r2-imp");
        doc = worker_doc(SH_MODS_ACT_UNINSTALL, "alex.r2-imp", 0, 0, 1);
        CHECK(has(doc, "\"ok\":false") && has(doc, "could not check every object"));
        CHECK(clears == g_undo_clears && deletes == g_delete_calls && swept == g_sweeps_async);
        free(doc);
    }
    g_placed_count = -1;
    g_map_unreadable = 0;
    free(run_doc(SH_MODS_ACT_UNINSTALL_PREVIEW, "alex.r2-imp"));
    g_undo_available = 0;
    g_sweeps_before_refusal = g_sweeps_async;
    doc = run_doc(SH_MODS_ACT_UNINSTALL, "alex.r2-imp");
    CHECK(has(doc, "\"ok\":false,\"message\":\"R2 Imp copy was not uninstalled: the editor's undo history cannot be "
                   "cleared on this build. Close the map, then uninstall it.\""));
    free(doc);
    g_undo_available = 1;
    g_delete_status = SH_EDITOR_DELETE_BUSY;
    doc = worker_doc(SH_MODS_ACT_UNINSTALL, "alex.r2-imp", 0, 0, 1);
    CHECK(has(doc, "\"ok\":false,\"message\":\"R2 Imp copy was not uninstalled: the editor is busy"));
    free(doc);
    g_delete_status = SH_EDITOR_DELETE_DISPATCHED;
    CHECK(g_sweeps_async == g_sweeps_before_refusal);   /* uninstalls that removed nothing sweep nothing */
    CHECK(ent_alive(1) && ent_alive(2));

    printf("-- the console verbs share the dry runs and actions in the same words; --yes performs them\n");
    {
        const char *map_argv[] = { "map" };
        const char *rm_argv[] = { "map", "remove", "alex.r2-imp" };
        const char *un_yes[] = { "uninstall", "alex.r2-imp", "--yes" };
        const char *bad[] = { "map", "frob" };
        g_doctor[0] = 0;
        CHECK(sh_modui_command(1, map_argv, doctor_line, NULL) == 1);
        CHECK(has(g_doctor, "MODS: map: Imp Arena, 5 entities, last saved "));
        CHECK(has(g_doctor, "MODS: map: mod R2 Imp copy (mods\\alex.r2-imp, ready): 2 placed entities, 3 wire or "
                            "timeline reference(s)\n"));
        CHECK(has(g_doctor, "MODS: map:   entity Gate imp #2\n"));
        CHECK(lines_prose_ok(g_doctor));
        g_doctor[0] = 0;
        CHECK(sh_modui_command(3, rm_argv, doctor_line, NULL) == 1);
        CHECK(has(g_doctor, "MODS: map remove: deletes 2 placed entities from Imp Arena (one undo step)\n"));
        CHECK(has(g_doctor, "MODS: map remove alex.r2-imp: dry run; add --yes to do it\n"));
        CHECK(lines_prose_ok(g_doctor));
        g_doctor[0] = 0;
        CHECK(sh_modui_command(2, bad, doctor_line, NULL) == 1 && has(g_doctor, "usage: sh_mods map"));
        g_doctor[0] = 0;
        g_deleted_n = 0;
        g_undo_pending = 1;
        g_sweeps_before_refusal = g_sweeps_async;
        CHECK(sh_modui_command(3, un_yes, doctor_line, NULL) == 1);
        CHECK(g_sweeps_async == g_sweeps_before_refusal + 1);   /* the folder went: one sweep */
        CHECK(has(g_doctor, "MODS: uninstall alex.r2-imp: Uninstalled R2 Imp copy and removed it from the open map."));
        CHECK(lines_prose_ok(g_doctor));
        CHECK(g_deleted_n == 2 && !ent_alive(1) && !ent_alive(2));
        CHECK(current_has("alexrimp") && g_tagged == 1);   /* the delete has not committed: the row and the tag stay */
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\alex.r2-imp", g_root);
        CHECK(!mt_exists(path));
        /* Even after another disk edit the commit uses only the fresh map, never its old catalog. */
        mt_write(g_root, "twin_a\\notes.txt", "changed between dispatch and commit");
        map_scans = sh_ms_test_enumerations();
        /* The row, the tag and the undo history go once the delete committed. */
        g_undo_clears = 0;
        g_undo_pending = 0;
        CHECK(sh_modui_poll_due() == 1);
        g_map_unreadable = 1;
        (void)sh_modui_poll_main(NULL);
        CHECK(current_has("alexrimp") && g_tagged == 1 && sh_modui_poll_due());
        g_map_unreadable = 0;
        (void)sh_modui_poll_main(NULL);
        CHECK(g_undo_clears == 1 && !current_has("alexrimp") && g_tagged == 0);
        CHECK(sh_ms_test_enumerations() == map_scans);
    }
    {
        /* Missing whole-map mods have neither a folder nor a saved name. */
        sh_modmanifest_row missing = {0};
        strcpy_s(missing.salt, sizeof missing.salt, "absent01");
        missing.uses_map = 1;
        CHECK(sh_modmanifest_current_add_row(&missing) == 1);
        strcpy_s(missing.salt, sizeof missing.salt, "absent02");
        CHECK(sh_modmanifest_current_add_row(&missing) == 1);
        doc = list_doc();
        CHECK(has(doc, "\"key\":\"\",\"salt\":\"absent01\"") && has(doc, "\"key\":\"\",\"salt\":\"absent02\""));
        CHECK(has(doc, "\"usesMap\":true,\"nothingPlaced\":true"));
        free(doc);
        doc = run_doc(SH_MODS_ACT_MAP_REMOVE_PREVIEW, "absent01");
        CHECK(has(doc, "\"ok\":true") && has(doc, "\"vanillaAfter\":false"));
        free(doc);
        doc = run_doc(SH_MODS_ACT_MAP_REMOVE, "absent01");
        CHECK(has(doc, "\"ok\":true") && !current_has("absent01") && current_has("absent02"));
        free(doc);
        sh_modmanifest_row_free(&missing);
    }
    g_map_on = 0;
    sh_modmanifest_reset();
    sh_saved_maps_set_root(NULL);

    printf("-- the Files view: the folder's files, mod.json without the part Snapmap+ writes\n");
    {
        char arg[200];
        int scans = sh_ms_test_enumerations();
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\twin_a\\empty", g_root);
        CreateDirectoryA(path, NULL);
        doc = run_doc(SH_MODS_ACT_FILES, "twin_a");
        CHECK(has(doc, "\"ok\":true") && has(doc, "\"key\":\"twin_a\",\"name\":\"Twin A\",\"cause\":\"\""));
        CHECK(has(doc, "\"path\":\"mod.json\"") && has(doc, "\"class\":\"descriptor\""));
        CHECK(has(doc, "\"path\":\"entities/twin.decl\""));   /* the Files view's paths are the author's: no salt */
        CHECK(!has(doc, "\"whyKnown\"") && !has(doc, "\"why\":{"));
        CHECK(has(doc, "\"emptyDirs\":[\"empty\"]") && !has(doc, ".build/"));
        CHECK(has(doc, "\"assetType\":\"entityDef\"") && !has(doc, "\"inFolder\":false"));
        RemoveDirectoryA(path);
        free(doc);
        _snprintf_s(arg, sizeof arg, _TRUNCATE, "twin_a\tmod.json");
        doc = run_doc(SH_MODS_ACT_FILE_TEXT, arg);
        CHECK(has(doc, "\"ok\":true") && has(doc, "\"productBlock\":true") && !has(doc, "snapmap-plus"));
        free(doc);
        doc = run_doc(SH_MODS_ACT_FILE_TEXT, "twin_a\t..\\x.json");
        CHECK(has(doc, "\"ok\":false,\"message\":\"That file is not inside the mod's folder.\""));
        free(doc);
        doc = run_doc(SH_MODS_ACT_FILE_TEXT, "twin_a\\..\\twin_b\tmod.json");
        CHECK(has(doc, "\"ok\":false"));
        free(doc);
        doc = run_doc(SH_MODS_ACT_FILES, "twin_a\\entities");
        CHECK(has(doc, "\"ok\":false"));
        free(doc);
        CHECK(sh_ms_test_enumerations() == scans);
        printf("  Files list and text reads: %d library enumerations\n", sh_ms_test_enumerations() - scans);
    }

    doc = run_doc(SH_MODS_ACT_EDITOR_IDS, "unknown/unknown");
    CHECK(has(doc, "\"action\":\"editorIds\"") && has(doc, "\"tile\":\"unknown/unknown\"") && has(doc, "\"sheets\":["));
    free(doc);
    doc = run_doc(SH_MODS_ACT_EDITOR_IDS, "../missing");
    CHECK(has(doc, "\"ok\":false") && has(doc, "\"sheets\":[]"));
    free(doc);
    printf("-- New mod: a folder named after it, built at once, and Refresh named as the way to pick up edits\n");
    {
        char want[600];
        doc = run_doc(SH_MODS_ACT_NEW_MOD, "Crate Pack");
        if (!has(doc, "\"ok\":true")) printf("    %s\n", doc ? doc : "(null)");
        CHECK(has(doc, "\"ok\":true,\"message\":\"Created Crate Pack in your mods folder, as Crate Pack. Its Example crate is in the "
                       "Toybox. After you change its files, press Refresh to see the change.\""));
        CHECK(has(doc, "\"key\":\"Crate Pack\""));
        CHECK(has(doc, "\"file\":\"entities/example_crate.decl\""));
        CHECK(doc_prose_ok(doc));
        free(doc);
        doc = list_doc();
        CHECK(bundle_has(doc, "Crate Pack", "\"name\":\"Crate Pack\"") && bundle_has(doc, "Crate Pack", "\"state\":\"ready\""));
        _snprintf_s(want, sizeof want, _TRUNCATE, "\"editorRowNames\":[\"Example crate\"]");
        CHECK(row_has(doc, "Crate Pack", want));
        CHECK(row_has(doc, "Crate Pack", "\"file\":\"entities/example_crate.decl\""));
        CHECK(row_has(doc, "Crate Pack", "\"category\":\"Examples\""));
        {
            char s[16];
            row_salt(doc, "Crate Pack", s, sizeof s);
            note_salt(s);
        }
        union_add(doc);
        free(doc);
        doc = run_doc(SH_MODS_ACT_NEW_MOD, "   ");
        CHECK(has(doc, "\"ok\":false,\"message\":\"No mod was created: "));
        free(doc);
        /* Off the main thread (the window's worker): made and built there, finished by APPLY. */
        g_main = 0;
        doc = run_doc(SH_MODS_ACT_NEW_MOD, "Later");
        CHECK(has(doc, "\"ok\":true,\"message\":\"Created Later in your mods folder, as Later.") && has(doc, "\"apply\":true"));
        free(doc);
        g_main = 1;
        doc = run_doc(SH_MODS_ACT_APPLY, NULL);
        CHECK(has(doc, "\"action\":\"newMod\",\"ok\":true,\"message\":\"Created Later in your mods folder, as Later.") &&
              has(doc, "\"key\":\"Later\"") && !has(doc, "\"apply\""));
        free(doc);
    }


    printf("-- an organizing folder: its mods name it as their group\n");
    {
        char grp[MAX_PATH * 2];
        _snprintf_s(grp, sizeof grp, _TRUNCATE, "%s\\Packs\\twin_c", g_root);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\Packs", g_root);
        CreateDirectoryA(path, NULL);
        put_fresh_mod(grp, "Twin C", "twin_c", "{\r\n\tinherit = \"ai/demon/imp_coop\";\r\n\tsize = 2;\r\n}\r\n");
        doc = run_doc(SH_MODS_ACT_RESCAN, NULL);
        free(doc);
        doc = list_doc();
        CHECK(bundle_has(doc, "Packs\\\\twin_c", "\"folder\":\"twin_c\",\"group\":\"Packs\""));
        union_add(doc);
        free(doc);
        doc = run_doc(SH_MODS_ACT_FILES, "Packs\\twin_c");
        CHECK(has(doc, "\"path\":\"entities/twin.decl\""));
        free(doc);
        doc = run_doc(SH_MODS_ACT_FILE_TEXT, "Packs\\twin_c\tmod.json");
        CHECK(has(doc, "\"ok\":true") && has(doc, "Twin C"));
        free(doc);
        mt_write(grp, "notes.txt", "first read");
        mt_write(grp, ".git\\config", "internal");
        mt_write(grp, ".editorconfig", "root = true");
        doc = list_doc();
        CHECK(row_has(doc, "Packs\\\\twin_c", "\"folderFiles\":4,"));
        free(doc);
        doc = run_doc(SH_MODS_ACT_FILES, "Packs\\twin_c");
        CHECK(has(doc, "\"path\":\"notes.txt\"") && has(doc, "\"path\":\".editorconfig\""));
        CHECK(!has(doc, ".git/") && !has(doc, ".build/") && !has(doc, "\"inFolder\":false"));
        free(doc);
        doc = run_doc(SH_MODS_ACT_FILE_TEXT, "Packs\\twin_c\tnotes.txt");
        CHECK(has(doc, "\"text\":\"first read\""));
        free(doc);
        mt_write(grp, "notes.txt", "external edit");
        doc = run_doc(SH_MODS_ACT_FILE_TEXT, "Packs\\twin_c\tnotes.txt");
        CHECK(has(doc, "\"text\":\"external edit\""));
        free(doc);
    }

    printf("-- an unnamed mod is named by its folder, never by its salt\n");
    {
        char nn[MAX_PATH * 2], s[16] = "";
        _snprintf_s(nn, sizeof nn, _TRUNCATE, "%s\\noname", g_root);
        CreateDirectoryA(nn, NULL);
        mt_write(nn, "mod.json", "{\"name\":\"\"}");
        mt_write(nn, "entities\\nn.decl", "{\r\n\tinherit = \"ai/demon/imp_coop\";\r\n}\r\n");
        mt_write(nn, "meshes\\props\\crate.bmodel", "mesh");
        doc = run_doc(SH_MODS_ACT_FILES, "noname");
        CHECK(has(doc, "\"path\":\"meshes/props/crate.bmodel\"") && !has(doc, "\"modelName\":"));
        free(doc);
        free(run_doc(SH_MODS_ACT_RESCAN, NULL));
        doc = list_doc();
        row_salt(doc, "noname", s, sizeof s);
        note_salt(s);
        free(doc);
        dr = doctor(0);
        CHECK(has(dr, "MODS: doctor: mod mods\\noname (noname)"));
        CHECK(lines_prose_ok(dr));
        mt_write(nn, "mod.json", "{\"name\":\"Crate models\"}");
        free(run_doc(SH_MODS_ACT_RESCAN, NULL));
        doc = list_doc();
        row_salt(doc, "noname", s, sizeof s);
        note_salt(s);
        free(doc);
        doc = run_doc(SH_MODS_ACT_FILES, "noname");
        char model_row[192];
        snprintf(model_row, sizeof model_row, "\"path\":\"meshes/props/crate.bmodel\","
                 "\"modelName\":\"cooked/model/mods/%s/props/crate.bmodel\"", s);
        CHECK(has(doc, model_row));
        free(doc);
        /* A local extraction is recognizable from its flat leaf and SHA prefix.
         * Preview and execution each inspect usage. Nothing can overwrite a copy. */
        #define MESH_LEAF "panel_d30ca7a7a32bf5772dc5eb2a.bmodel"
        #define MESH_OP(cmd) cmd "\tnoname\tmeshes/" MESH_LEAF
        #define MESH_RESTORE "restore\tnoname\t.archived-meshes/" MESH_LEAF
        char mesh_saves[MAX_PATH * 2], mesh_save[MAX_PATH * 2];
        _snprintf_s(mesh_saves, sizeof mesh_saves, _TRUNCATE, "%s\\mesh-saves", tmp);
        _snprintf_s(mesh_save, sizeof mesh_save, _TRUNCATE, "%s\\76561198000000000\\SNAPMAPS00001", mesh_saves);
        mt_write(mesh_save, "game.details", "checksum=1\r\n");
        sh_saved_maps_set_root(mesh_saves);
        mt_write(nn, "meshes\\" MESH_LEAF, "mesh");
        free(run_doc(SH_MODS_ACT_RESCAN, NULL));
        doc = run_doc(SH_MODS_ACT_FILES, "noname");
        CHECK(has(doc, "\"extracted\":true"));
        free(doc);
        doc = run_doc(SH_MODS_ACT_MESH, "archive\tnoname\tmeshes/props/crate.bmodel");
        CHECK(has(doc, "\"ok\":false") && mt_has(nn, "meshes\\props\\crate.bmodel"));
        free(doc);
        doc = run_doc(SH_MODS_ACT_MESH, "archive\tnoname\tmeshes/../" MESH_LEAF);
        CHECK(has(doc, "\"ok\":false")); free(doc);
        doc = worker_doc(SH_MODS_ACT_MESH, MESH_OP("check"), 0, 0, 1);
        CHECK(has(doc, "\"canArchive\":true")); free(doc);
        g_map_on = 1;
        g_ent_n = 1;
        g_ents[0] = (fake_ent){0, "mods/fixture/" MESH_LEAF, "idProp_Coop", "", 1};
        doc = run_doc(SH_MODS_ACT_MESH, MESH_OP("archive"));
        CHECK(has(doc, "open map uses") && mt_has(nn, "meshes\\" MESH_LEAF)); free(doc);
        g_map_on = g_ent_n = 0;
        g_raw_fixture = "{\"asset\":\"" MESH_LEAF "\"}";
        doc = run_doc(SH_MODS_ACT_MESH, MESH_OP("archive"));
        CHECK(has(doc, "local rawmap uses") && mt_has(nn, "meshes\\" MESH_LEAF)); free(doc);
        put_saved_decl(mesh_save, g_raw_fixture, strlen(g_raw_fixture));
        g_raw_fixture = NULL;
        doc = run_doc(SH_MODS_ACT_MESH, MESH_OP("archive"));
        CHECK(has(doc, "saved map uses") && mt_has(nn, "meshes\\" MESH_LEAF)); free(doc);
        mt_delete(mesh_save, "map.decl");
        mt_write(nn, "entities\\uses_panel.decl",
                 "{ class = \"idProp_Coop\"; edit = { renderModelInfo = { model = \"meshes/" MESH_LEAF "\"; } } }");
        free(run_doc(SH_MODS_ACT_RESCAN, NULL));
        doc = run_doc(SH_MODS_ACT_MESH, MESH_OP("check"));
        CHECK(has(doc, "entities/uses_panel.decl") && !has(doc, "\"canArchive\":true")); free(doc);
        mt_delete(nn, "entities\\uses_panel.decl");
        mt_delete(nn, "entities\\nn.decl");
        mt_delete(nn, "meshes\\props\\crate.bmodel");
        free(run_doc(SH_MODS_ACT_RESCAN, NULL));
        doc = worker_doc(SH_MODS_ACT_MESH, MESH_OP("archive"), 0, 0, 2);
        CHECK(has(doc, "\"ok\":true") && mt_has(nn, ".archived-meshes\\" MESH_LEAF) &&
              !mt_has(nn, "meshes\\" MESH_LEAF)); free(doc);
        doc = run_doc(SH_MODS_ACT_FILES, "noname");
        CHECK(has(doc, "\"archived\":true") && !has(doc, "\"extracted\":true")); free(doc);
        mt_write(nn, "meshes\\" MESH_LEAF, "edited");
        doc = run_doc(SH_MODS_ACT_MESH, MESH_RESTORE);
        CHECK(has(doc, "\"ok\":false") && mt_has(nn, ".archived-meshes\\" MESH_LEAF)); free(doc);
        mt_delete(nn, "meshes\\" MESH_LEAF);
        doc = run_doc(SH_MODS_ACT_MESH, MESH_RESTORE);
        CHECK(has(doc, "\"ok\":true") && mt_has(nn, "meshes\\" MESH_LEAF)); free(doc);
        mt_write(nn, "meshes\\" MESH_LEAF, "edit");
        doc = run_doc(SH_MODS_ACT_MESH, MESH_OP("archive"));
        CHECK(has(doc, "\"ok\":false") && mt_has(nn, "meshes\\" MESH_LEAF)); free(doc);
        sh_saved_maps_set_root(NULL);
        #undef MESH_LEAF
        #undef MESH_OP
        #undef MESH_RESTORE
        mt_remove_tree(nn);
        free(run_doc(SH_MODS_ACT_RESCAN, NULL));
    }

    printf("-- the doctor: every folder, plainly\n");
    dr = doctor(1);
    CHECK(has(dr, "MODS: doctor: mod mods\\twin_b (Twin B): ready\n"));
    {
        /* A mod with console settings and commands: the document carries them as the builder wrote them. */
        char req[MAX_PATH * 2];
        _snprintf_s(req, sizeof req, _TRUNCATE, "%s\\gates", g_root);
        put_fresh_mod(req, "Gates", "gates", "{\r\n\tinherit = \"ai/demon/imp_coop\";\r\n\tgates = 1;\r\n}\r\n");
        mt_write(req, "mod.json", "{\"name\":\"Gates\",\"version\":\"0.3.0\",\"requirements\":{\"cvars\":"
                                  "{\"g_useImageBlackList\":\"0\"},\"commands\":{\"activate\":[\"echo gates on\"],"
                                  "\"deactivate\":[\"echo gates off\"]}}}");
        doc = run_doc(SH_MODS_ACT_RESCAN, NULL);
        free(doc);
        doc = list_doc();
        CHECK(row_has(doc, "gates", "\"requirements\":{\"commands\":{\"activate\":[\"echo gates on\"],\"deactivate\":"
                                    "[\"echo gates off\"]},\"cvars\":{\"g_useImageBlackList\":\"0\"}}"));
        union_add(doc);
        free(doc);
    }
    CHECK(has(dr, "MODS: doctor: verify: "));
    CHECK(lines_prose_ok(dr));

    printf("-- mod scripts: what they drive in the row, their text and errors in the Files view, their log and state\n");
    {
        char sm[MAX_PATH * 2], s[16] = "", lua[400], *p;
        static const char DOOR[] =
            "api = 1\r\nlocal on_count = 0\r\non.input(\"switch_used\", function(switch_node, activator)\r\n"
            "  on_count = on_count + 1\r\n  if on_count == 3 then snapmap.node(\"open_door\"):fire(activator) end\r\nend)\r\n"
            "on.think(\"pickups/spin\", function(self, dt) self:set_yaw(self:yaw() + 90 * dt) end)\r\n"
            "on.spawn(\"pickups/spin\", function(self) end)\r\n"
            "local which = \"pickups/spin\"\r\non.damage(which, function(self, hit) end)\r\n";   /* a name set while running */
        _snprintf_s(sm, sizeof sm, _TRUNCATE, "%s\\doorlogic", g_root);
        put_fresh_mod(sm, "Door Logic", "doorlogic", "{\r\n\tinherit = \"ai/demon/imp_coop\";\r\n\tdoor = 1;\r\n}\r\n");
        mt_write(sm, "entities\\pickups\\spin.decl",
                 "{\r\n\tinherit = \"ai/demon/imp_coop\";\r\n\tspin = 1;\r\n}\r\n");
        mt_write(sm, "scripts\\door.lua", DOOR);
        free(run_doc(SH_MODS_ACT_RESCAN, NULL));
        doc = list_doc();
        row_salt(doc, "doorlogic", s, sizeof s);
        note_salt(s);
        if (!row_has(doc, "doorlogic", "\"scripts\":{")) printf("    %s\n", doc ? doc : "(null)");
        /* the block's member as built: the static pass's names, no salt */
        CHECK(row_has(doc, "doorlogic", "\"state\":\"ready\""));
        CHECK(row_has(doc, "doorlogic", "\"scripts\":{\"dynamic\":1,\"entities\":[{\"events\":[\"spawn\",\"think\"],"
                                        "\"name\":\"pickups/spin\"}],\"files\":1,\"inputs\":[\"switch_used\"],\"node\":true,\"outputs\":[\"open_door\"]}"));
        CHECK(!row_has(doc, "doorlogic", "\"scriptRun\""));   /* no Play has run them */
        CHECK(!row_has(doc, "doorlogic", "\"restartBanks\":[\""));
        CHECK(doc_prose_ok(doc));
        free(doc);

        /* The Files view: the script is text, its path under the salt; its text reads. */
        doc = run_doc(SH_MODS_ACT_FILES, "doorlogic");
        _snprintf_s(lua, sizeof lua, _TRUNCATE, "\"path\":\"scripts/door.lua\",%s", "");
        p = doc ? strstr(doc, lua) : NULL;
        CHECK(p != NULL);
        CHECK(p && !strncmp(strstr(p, "\"kind\":"), "\"kind\":\"text\"", 13));
        free(doc);
        _snprintf_s(lua, sizeof lua, _TRUNCATE, "doorlogic\tscripts/door.lua%s", "");
        doc = run_doc(SH_MODS_ACT_FILE_TEXT, lua);
        CHECK(has(doc, "\"ok\":true") && has(doc, "on.input(\\\"switch_used\\\"") && has(doc, "\"cause\":\"\""));
        free(doc);

        /* A syntax error: the row's cause is the script's own sentence with file and line, and the
         * Files view puts it on that file. */
        _snprintf_s(lua, sizeof lua, _TRUNCATE, "scripts\\door.lua%s", "");
        mt_write(sm, lua, "api = 1\r\non.input(\"switch_used\", function()\r\n  BROKEN\r\n");
        free(run_doc(SH_MODS_ACT_RESCAN, NULL));
        doc = list_doc();
        if (!row_has(doc, "doorlogic", "\"cause\":\"scripts\\\\door.lua line 4:")) printf("    %s\n", doc ? doc : "(null)");
        CHECK(row_has(doc, "doorlogic", "\"state\":\"attention\",\"cause\":\"scripts\\\\door.lua line 4: \\\"end\\\" expected to "
                                        "close \\\"function\\\" on line 2. Correct it, then press Refresh.\""));
        CHECK(doc_prose_ok(doc));
        free(doc);
        doc = run_doc(SH_MODS_ACT_FILES, "doorlogic");
        _snprintf_s(lua, sizeof lua, _TRUNCATE, "\"path\":\"scripts/door.lua\",%s", "");
        p = doc ? strstr(doc, lua) : NULL;
        CHECK(p && strstr(p, "\"cause\":\"scripts\\\\door.lua line 4: ") && strstr(p, "\"cause\":\"scripts") < strstr(p, "}"));
        free(doc);
        _snprintf_s(lua, sizeof lua, _TRUNCATE, "doorlogic\tscripts/door.lua%s", "");
        doc = run_doc(SH_MODS_ACT_FILE_TEXT, lua);
        CHECK(has(doc, "\"cause\":\"scripts\\\\door.lua line 4: "));
        free(doc);
        _snprintf_s(lua, sizeof lua, _TRUNCATE, "scripts\\door.lua%s", "");
        mt_write(sm, lua, DOOR);
        free(run_doc(SH_MODS_ACT_RESCAN, NULL));

        /* A Play stopped the scripts: the row carries the stop line until the next Play. */
        g_script_on = 1;
        strcpy_s(g_script_salt, sizeof g_script_salt, s);
        memset(&g_script, 0, sizeof g_script);
        g_script.status = SH_MODUI_SCRIPT_STOPPED;
        g_script.lines = 3;
        g_script.stop = "Script stopped: Door Logic, scripts\\door.lua line 5: \"open_door\" is "
                        "nothing here. Check the name you pass.";
        doc = list_doc();
        CHECK(row_has(doc, "doorlogic", "\"scriptRun\":{\"status\":\"stopped\",\"stop\":\"Script stopped: Door Logic, "
                                        "scripts\\\\door.lua line 5: \\\"open_door\\\" is nothing here. Check the name you pass.\","
                                        "\"lines\":3}"));
        CHECK(row_has(doc, "doorlogic", "\"state\":\"ready\""));   /* still usable: the stop is the Play's */
        CHECK(doc_prose_ok(doc));
        union_add(doc);
        free(doc);
        g_script.status = SH_MODUI_SCRIPT_RUNNING;
        doc = list_doc();
        CHECK(row_has(doc, "doorlogic", "\"scriptRun\":{\"status\":\"running\",\"stop\":\"\",\"lines\":3}"));
        free(doc);

        /* The script log op: any thread, its own owned text. */
        {
            sh_mods_call call;
            char *out;
            g_script.status = SH_MODUI_SCRIPT_STOPPED;
            g_main = 0;
            memset(&call, 0, sizeof call);
            call.op = SH_MODS_SCRIPTS;
            call.arg = s;
            CHECK(sh_modui_slot(NULL, &call) == 1);
            out = call.out;
            CHECK(out);
            _snprintf_s(lua, sizeof lua, _TRUNCATE, "{\"mods\":[{\"salt\":\"%s\",\"status\":\"stopped\",\"stop\":\"Script stopped: Door "
                        "Logic, scripts\\\\door.lua line 5:", s);
            CHECK(out && !strncmp(out, lua, strlen(lua)));
            CHECK(has(out, "\"log\":[\"door: switch 1 of 3\",\"a line with \\\"quotes\\\" and a \\\\ backslash\","
                           "\"Script stopped: Door Logic,"));
            sh_iface_text_free(out);
            /* no salt: every mod's state, no log; a salt the runtime does not know: an empty log */
            memset(&call, 0, sizeof call);
            call.op = SH_MODS_SCRIPTS;
            call.arg = "";
            CHECK(sh_modui_slot(NULL, &call) == 1);
            out = call.out;
            CHECK(out && has(out, "\"salt\":\"\",\"total\":0,\"full\":false,\"log\":[]}"));
            sh_iface_text_free(out);
            /* the tail the window shows, and the whole log Copy log asks for */
            {
                char full[64];
                memset(&call, 0, sizeof call);
                call.op = SH_MODS_SCRIPTS;
                call.arg = s;
                CHECK(sh_modui_slot(NULL, &call) == 1);
                out = call.out;
                CHECK(out && has(out, "\"total\":3,\"full\":false,\"log\":["));
                sh_iface_text_free(out);
                _snprintf_s(full, sizeof full, _TRUNCATE, "%s%s", SH_MODS_SCRIPTS_FULL, s);
                memset(&call, 0, sizeof call);
                call.op = SH_MODS_SCRIPTS;
                call.arg = full;
                CHECK(sh_modui_slot(NULL, &call) == 1);
                out = call.out;
                CHECK(out && has(out, "\"total\":3,\"full\":true,\"log\":[\"door: switch 1 of 3\""));
                sh_iface_text_free(out);
            }
            g_script_on = 0;
            {
                memset(&call, 0, sizeof call);
                call.op = SH_MODS_SCRIPTS;
                call.arg = s;
                CHECK(sh_modui_slot(NULL, &call) == 1 && has(call.out, "{\"mods\":[],") && has(call.out, "\"log\":[]}"));
                sh_iface_text_free(call.out);
            }
            g_main = 1;
        }
        doc = list_doc();
        CHECK(!row_has(doc, "doorlogic", "\"scriptRun\""));
        free(doc);

        /* A sound bank the game loaded before a change: the row says it, and the Refresh that brought
         * the change says it once. */
        strcpy_s(g_bank, sizeof g_bank, "doorlogic_sfx.bnk");
        strcpy_s(g_bank_owner, sizeof g_bank_owner, s);
        doc = run_doc(SH_MODS_ACT_RESCAN, NULL);
        CHECK(has(doc, "\"action\":\"rescan\",\"ok\":true,\"message\":\"Restart DOOM to hear the new doorlogic_sfx.bnk.\""));
        free(doc);
        doc = run_doc(SH_MODS_ACT_RESCAN, NULL);
        CHECK(has(doc, "\"action\":\"rescan\",\"ok\":true,\"message\":\"\""));   /* already said */
        free(doc);
        doc = list_doc();
        CHECK(row_has(doc, "doorlogic", "\"restartBanks\":[\"doorlogic_sfx.bnk\"]"));
        CHECK(row_has(doc, "gates", "\"restartBanks\":[]"));   /* another mod's bank is not its line */
        union_add(doc);
        free(doc);
        g_bank[0] = 0;

        CHECK(prose_ok(SH_MODUI_SCRIPTS_OFF));
        mt_remove_tree(sm);
        free(run_doc(SH_MODS_ACT_RESCAN, NULL));
    }

    printf("-- choices between a placed mod and a whole-map mod\n");
    {
        char a[MAX_PATH * 2], b[MAX_PATH * 2], sa[16] = "", sb[16] = "", want[600], arg[200];
        static const char *const files[] = { "entitydef/monster/imp/inherit", "binary/generated/image/textures/test_clash.bimage" };
        char placed[96];
        static const char BODY[] = "{\r\n\tinherit = \"ai/demon/imp_coop\";\r\n}\r\n";
        _snprintf_s(a, sizeof a, _TRUNCATE, "%s\\clash_a", g_root);
        _snprintf_s(b, sizeof b, _TRUNCATE, "%s\\clash_b", g_root);
        put_fresh_mod(a, "Clash A", "clash_a", BODY);
        put_fresh_mod(b, "Clash B", "clash_b", BODY);
        mt_write(a, "mod.json", "{\"name\":\"Clash A\",\"requirements\":{\"cvars\":{\"com_showFPS\":\"60\",\"g_same\":\"1\"}}}");
        mt_write(b, "mod.json", "{\"name\":\"Clash B\",\"requirements\":{\"cvars\":{\"com_showFPS\":\"30\",\"g_same\":\"1\"}}}");
        mt_write(a, "scripts\\cam.lua", "api = 1\non.camera('a', function() end)\non.hud_paint('a', function() end)\n");
        mt_write(b, "scripts\\cam.lua", "api = 1\non.camera('b', function() end)\non.hud_paint('b', function() end)\n");
        sh_mb_set_stock_ops(&g_files_ops);
        mt_write(a, "decls\\snapeditorentitydef\\twin_row.decl",
                 "{ edit = { entityDef = \"entities/twin\"; } }");
        mt_write(a, "native\\generated\\decls\\entitydef\\monster\\imp.decl", BODY);
        mt_write(b, "native\\generated\\decls\\entitydef\\monster\\imp.decl", "{ inherit = \"ai/demon/imp_alt\"; }");
        mt_write(a, "native\\generated\\image\\textures\\test_clash.bimage", "image A");
        mt_write(b, "native\\generated\\image\\textures\\test_clash.bimage", "image B");
        free(run_doc(SH_MODS_ACT_RESCAN, NULL));
        doc = list_doc();
        row_salt(doc, "clash_a", sa, sizeof sa);
        row_salt(doc, "clash_b", sb, sizeof sb);
        note_salt(sa);
        note_salt(sb);
        CHECK(bundle_has(doc, "clash_a", "\"state\":\"ready\"") && bundle_has(doc, "clash_b", "\"state\":\"ready\""));
        if (!bundle_has(doc, "clash_a", "\"state\":\"ready\"") || !bundle_has(doc, "clash_b", "\"state\":\"ready\""))
            printf("clash build: %.600s\n", strstr(doc, "\"key\":\"clash_a\"") ? strstr(doc, "\"key\":\"clash_a\"") : "-");
        free(doc);
        open_test_map();
        sh_modserve_scope_enable(1);   /* a choice names a mod the open map lists */
        _snprintf_s(placed, sizeof placed, _TRUNCATE, "mods/%s/twin", sa);
        g_ents[1].inherit = placed;
        g_ents[2].alive = 0;
        g_placed[0] = placed;
        g_placed_count = 1;
        doc = run_doc(SH_MODS_ACT_MAP_ADD, "clash_a");
        CHECK(has(doc, "\"ok\":false") && has(doc, "Place an object"));
        free(doc);
        /* The existing placed row has priority over the newly enabled mod. */
        {
            sh_modmanifest_list prior;
            CHECK(sh_modmanifest_rows_for(g_placed, 1, &prior) == 1);
            if (prior.count == 1) CHECK(sh_modmanifest_current_add_row(&prior.rows[0]) == 1);
            sh_modmanifest_list_free(&prior);
        }
        free(run_doc(SH_MODS_ACT_MAP_ADD, "clash_b"));
        {
            /* the serving index lists the map's two rows, as a map's load sets them */
            sh_modmanifest_list now;
            const char *list[2];
            CHECK(sh_modmanifest_rows_for(g_placed, 1, &now) == 2);
            CHECK(now.count == 2 && !now.rows[0].uses_map && now.rows[1].uses_map);
            if (now.count == 2) {
                list[0] = now.rows[0].build;
                list[1] = now.rows[1].build;
                (void)sh_modserve_scope_set(list, 2, 1);
            }
            sh_modmanifest_list_free(&now);
        }
        doc = list_doc();
        /* each is a row of the conflicts with its kind, what it is about and the mods in the map's order; a value
         * both ask alike and a hook every handler hears are no conflict */
        map_scans = sh_ms_test_enumerations();
        _snprintf_s(want, sizeof want, _TRUNCATE, "{\"slot\":\"cvar/com_showFPS\",\"kind\":\"cvar\",\"what\":\"com_showFPS\","
                    "\"providers\":[{\"id\":\"%s\",\"name\":\"Clash A\",\"value\":\"60\"},{\"id\":\"%s\",\"name\":\"Clash B\","
                    "\"value\":\"30\"}],\"chosen\":\"\",\"serving\":\"%s\"}", sa, sb, sa);
        CHECK(has(doc, want));
        if (!has(doc, want)) printf("    want %s\n", want);
        _snprintf_s(want, sizeof want, _TRUNCATE, "{\"slot\":\"hook/camera\",\"kind\":\"hook\",\"what\":\"camera\","
                    "\"providers\":[{\"id\":\"%s\",\"name\":\"Clash A\"},{\"id\":\"%s\",\"name\":\"Clash B\"}],"
                    "\"chosen\":\"\",\"serving\":\"%s\"}", sa, sb, sa);
        CHECK(has(doc, want));
        if (!has(doc, want)) printf("    want %s\n", want);
        CHECK(!has(doc, "cvar/g_same") && !has(doc, "hook/hud_paint"));
        if (!has(doc, files[0]) || !has(doc, files[1])) {
            const char *s = strstr(doc, "\"registryClashes\"");
            printf("clashes: %.1100s\n", s ? s : "-");
        }
        for (int i = 0; i < 2; i++) {
            CHECK(has(doc, files[i]));
            _snprintf_s(arg, sizeof arg, _TRUNCATE, "%s\t%s", files[i], sb);
            char *choice = run_doc(SH_MODS_ACT_CHOOSE, arg);
            CHECK(has(choice, "\"ok\":true"));
            free(choice);
        }
        free(doc);
        /* the map chooses, by the same action a field's choice takes, and each kind says what changed */
        _snprintf_s(arg, sizeof arg, _TRUNCATE, "cvar/com_showFPS\t%s", sb);
        /* The choice result already has its display name. Even an
         * invalidated catalog cannot trigger a scan inside RUN. */
        prepare_map(SH_MODS_ACT_CHOOSE, arg);
        mt_write(b, "notes.txt", "changed between PREPARE_MAP and RUN");
        /* The write can return before Windows signals the watcher. Require a
         * stale catalog at RUN and let the next worker consume that change. */
        CHECK(sh_modui_test_wait_for_change(5000));
        doc = run_doc(SH_MODS_ACT_CHOOSE, arg);
        CHECK(sh_ms_test_enumerations() == map_scans);
        CHECK(has(doc, "\"ok\":true,\"message\":\"This map now sets com_showFPS as Clash B asks; save the map to keep it.\""));
        if (!has(doc, "\"ok\":true")) printf("    %.300s\n", doc ? doc : "(null)");
        CHECK(doc_prose_ok(doc));
        free(doc);
        _snprintf_s(arg, sizeof arg, _TRUNCATE, "hook/camera\t%s", sb);
        prepare_warm_map(SH_MODS_ACT_CHOOSE, arg);
        CHECK(sh_ms_test_enumerations() > map_scans);
        map_scans = sh_ms_test_enumerations();
        doc = run_doc(SH_MODS_ACT_CHOOSE, arg);
        CHECK(sh_ms_test_enumerations() == map_scans);
        CHECK(has(doc, "\"ok\":true,\"message\":\"Clash B now answers on.camera first in this map; save the map to keep it.\""));
        CHECK(doc_prose_ok(doc));
        free(doc);
        doc = list_doc();
        _snprintf_s(want, sizeof want, _TRUNCATE, "\"chosen\":\"%s\",\"serving\":\"%s\"}", sb, sb);
        {
            const char *cv = doc ? strstr(doc, "{\"slot\":\"cvar/com_showFPS\"") : NULL, *hk = doc ? strstr(doc, "{\"slot\":\"hook/camera\"") : NULL;
            const char *cve = cv ? strchr(strstr(cv, "\"chosen\""), '}') : NULL, *hke = hk ? strchr(strstr(hk, "\"chosen\""), '}') : NULL;
            CHECK(cv && cve && strstr(cv, want) && strstr(cv, want) < cve + 1);
            CHECK(hk && hke && strstr(hk, want) && strstr(hk, want) < hke + 1);
            for (int i = 0; i < 2; i++) {
                const char *file = strstr(doc, files[i]), *chosen = file ? strstr(file, "\"chosen\"") : NULL;
                CHECK(chosen && !strncmp(chosen, want, strlen(want)));
            }
        }
        free(doc);
        doc = run_doc(SH_MODS_ACT_CHOOSE, "hook/camera\t");
        CHECK(has(doc, "\"ok\":true,\"message\":\"The choice for camera is cleared; the first mod the map lists decides it.\""));
        free(doc);
        free(run_doc(SH_MODS_ACT_CHOOSE, "cvar/com_showFPS\t"));
        g_placed_count = 0;
        g_ents[1].alive = 0;
        doc = list_doc();
        CHECK(has(doc, "\"registryClashes\":[]"));
        CHECK(sh_ms_test_enumerations() == map_scans);
        free(doc);
        g_placed_count = -1;
        sh_mb_set_stock_ops(NULL);
        free(run_doc(SH_MODS_ACT_MAP_REMOVE, "clash_b"));
        g_map_on = 0;
        sh_modmanifest_reset();
        (void)sh_modserve_scope_set(NULL, 0, 0);
        sh_modserve_scope_enable(0);
        mt_remove_tree(a);
        mt_remove_tree(b);
        free(run_doc(SH_MODS_ACT_RESCAN, NULL));
    }

    printf("-- the page's fixture keys are the backend's\n");
    keys_match_fixture(payload, g_union ? g_union : "");
    free(g_union);
    g_union = NULL;

    printf("modui_test: %d check(s), %d failure(s)\n", checks, failures);
    return failures ? 1 : 0;
}
