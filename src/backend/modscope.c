/* modscope.c -- see modscope.h. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "../common/text.h"
#include "modscope.h"
#include "modmanifest.h"
#include "modserve.h"
#include "modunit.h"
#include "backend_log.h"
#if !defined(SH_MODSCOPE_PURE) && !defined(SH_MODUI_PURE)
#include "overrides.h"
#include "modstock.h"
#include "editor_undo.h"
#include "editor_delete.h"
#include "map_settings.h"
#include "config.h"
#include "modsound.h"
#include "modvt.h"
#include "modlobby.h"
#include "modpublished.h"
#include "strids.h"
#include "script/script_runtime.h"
#endif

/* A stock resource every 13954591 SnapMap install ships (as modcmd.c probes):
 * reading it proves the installed-resource reader works before its answers
 * are trusted. */
#define MS_STOCK_PROBE "generated/decls/md6def/zion/characters/monsters/imp/base/imp_snapeditor.md6.decl"

/* ------------------------------------------------------------------ state */

static volatile LONG g_gen = 1;
static volatile LONG g_map_session = 1;
static sh_modscope_engine g_engine;
static int g_engine_bound;

static char *(*g_key_action)(const char *arg);
static char *(*g_key_status)(void);

static sh_modscope_tick_hooks g_tick_hooks;
static sh_modscope_ui_hooks   g_ui_hooks;

static void ms_scope_log(const char *fmt, ...)
{
    char *body, *line;
    va_list ap;
    va_start(ap, fmt);
    body = sh_vtextf(fmt, ap);
    va_end(ap);
    line = sh_textf("MODS: ui %s", body ? body : "(out of memory)");
    free(body);
    backend_log(line ? line : "MODS: ui (out of memory)");
    free(line);
}

/* ------------------------------------------------------------------ name set */

unsigned sh_modscope_hash_ci(const char *s)
{
    unsigned h = 2166136261u;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
        h = (h ^ c) * 16777619u;
    }
    return h;
}

void sh_modscope_names_add(void *context, const char *name)
{
    sh_modscope_names *n = (sh_modscope_names *)context;
    size_t len, at;
    char *copy;
    if (!n || n->oom || !name || !name[0]) return;
    len = strlen(name);
    if (!n->slots || (n->count + 1) * 2 > n->mask + 1) {
        size_t size = n->slots ? (n->mask + 1) * 2 : 256, i;
        unsigned *ns = (unsigned *)calloc(size, sizeof *ns);
        if (!ns) { n->oom = 1; return; }
        for (i = 0; i < n->count; i++) {
            size_t p = sh_modscope_hash_ci(n->items[i]) & (size - 1);
            while (ns[p]) p = (p + 1) & (size - 1);
            ns[p] = (unsigned)i + 1;
        }
        free(n->slots);
        n->slots = ns;
        n->mask = size - 1;
    }
    at = sh_modscope_hash_ci(name) & n->mask;
    while (n->slots[at]) {
        if (!_stricmp(n->items[n->slots[at] - 1], name)) return;
        at = (at + 1) & n->mask;
    }
    if (n->count == n->cap) {
        size_t nc = n->cap ? n->cap * 2 : 256;
        char **ni = (char **)realloc(n->items, nc * sizeof *ni);
        if (!ni) { n->oom = 1; return; }
        n->items = ni;
        n->cap = nc;
    }
    copy = (char *)malloc(len + 1);
    if (!copy) { n->oom = 1; return; }
    memcpy(copy, name, len + 1);
    n->items[n->count] = copy;
    n->slots[at] = (unsigned)n->count + 1;
    n->count++;
}

void sh_modscope_names_free(sh_modscope_names *n)
{
    size_t i;
    for (i = 0; i < n->count; i++) free(n->items[i]);
    free(n->items);
    free(n->slots);
    memset(n, 0, sizeof *n);
}

/* ------------------------------------------------------------------ product defaults */

#if !defined(SH_MODSCOPE_PURE) && !defined(SH_MODUI_PURE)
static int ms_default_stock(const char *request)
{
    static int probed;   /* 0 unprobed, 1 ok, -1 unavailable */
    unsigned char *body = NULL;
    size_t len = 0;
    /* Off the main thread (a build the window runs on its worker) only the
     * installed archives answer: the engine's provider is the main thread's. */
    if (!sh_modscope_on_main()) return sh_modstock_exists(request);
    if (probed == 0) {
        __try { body = sh_overrides_read_engine_resource(MS_STOCK_PROBE, &len); }
        __except (EXCEPTION_EXECUTE_HANDLER) { body = NULL; }
        probed = body ? 1 : -1;
        if (body) HeapFree(GetProcessHeap(), 0, body);
        body = NULL;
    }
    /* The installed archives themselves answer what the engine provider
     * cannot see (campaign-only content in gameresources). */
    if (probed < 0) return sh_modstock_exists(request);
    __try { body = sh_overrides_read_engine_resource(request, &len); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return sh_modstock_exists(request); }
    if (!body) return sh_modstock_exists(request) == 1 ? 1 : 0;
    HeapFree(GetProcessHeap(), 0, body);
    return 1;
}

/* The open map's settings (map_settings.h) follow its manifest: they go when
 * the map closes and come back when a launch over the editor is refused. */
static void ms_settings_close(void)
{
    sh_map_settings_reset();
    sh_map_render_loaded(NULL);
    sh_map_bounds_loaded(NULL);
}
static void ms_settings_restore(void)
{
    sh_map_settings s;
    if (!sh_map_settings_restore_previous()) return;
    /* The refused map's parse selected its own; the editor map's come back. */
    sh_map_settings_current(&s);
    sh_map_render_select(&s.render);
    sh_map_bounds_select(&s.bounds);
}

/* The product's script runtime, as the tab reads it (any thread). */
static int ms_default_script_info(const char *salt, sh_modscope_script_info *out)
{
    sh_script_mod_info i;
    if (!out || !sh_script_mod_info_get(salt, &i)) return 0;
    memset(out, 0, sizeof *out);
    out->status = i.status == SH_SCRIPT_STOPPED ? SH_MODSCOPE_SCRIPT_STOPPED
                : i.waiting ? SH_MODSCOPE_SCRIPT_WAITING
                : i.status == SH_SCRIPT_RUNNING ? SH_MODSCOPE_SCRIPT_RUNNING
                : i.status == SH_SCRIPT_ENDED ? SH_MODSCOPE_SCRIPT_ENDED : SH_MODSCOPE_SCRIPT_NONE;
    out->lines = i.log_lines;
    out->stop = i.stopped_line ? sh_script_stop_line_dup(salt) : NULL;
    sh_script_mod_info_free(&i);
    return 1;
}
static int ms_default_script_log(const char *salt, sh_modscope_line_fn fn, void *context)
{
    return sh_script_log_read(salt, (sh_script_line_fn)fn, context);
}
typedef struct ms_salt_visit { sh_modscope_name_fn fn; void *context; } ms_salt_visit;
static void ms_salt_visit_one(void *context, const char *salt, const char *name)
{
    ms_salt_visit *v = (ms_salt_visit *)context;
    (void)name;
    v->fn(v->context, salt);
}
static int ms_default_script_mods(sh_modscope_name_fn fn, void *context)
{
    ms_salt_visit v;
    v.fn = fn;
    v.context = context;
    return sh_script_mods(ms_salt_visit_one, &v);
}

int sh_modscope_scripted_maps_allowed(void)
{
    int on = 1;
    if (sh_config_get_bool("mods.scripted_maps", &on, NULL) != 1) return 1;
    return on != 0;
}
#else
static void ms_settings_close(void) {}
static void ms_settings_restore(void) {}
#endif

static void ms_defaults(sh_modscope_engine *e)
{
    memset(e, 0, sizeof *e);
#if !defined(SH_MODSCOPE_PURE) && !defined(SH_MODUI_PURE)
    e->finish_prefab_actors = sh_modserve_finish_prefab_actors;
    e->script_info = ms_default_script_info;
    e->script_log = ms_default_script_log;
    e->script_mods = ms_default_script_mods;
    e->restart_banks = sh_modsound_restart_banks;
    e->rescan = sh_modserve_index_rescan;
    e->refresh = sh_modserve_refresh_after_rescan;
    e->palette_rebuild = modserve_palette_rebuild_requested;
    e->stock_exists = ms_default_stock;
    e->scope_apply = sh_modserve_scope_apply;
    e->scope_activate = sh_modserve_scope_activate;
    e->activation_owed = sh_modserve_scope_activation_owed;
    e->clear_undo = sh_editor_undo_clear;
    e->mark_modified = sh_editor_mark_modified;
    e->undo_pending = sh_editor_delete_native_pending;
    e->launch_preload = sh_modserve_launch_preload;
    e->lobby_state = sh_modlobby_scope_state;
    e->lobby_replay = sh_modpub_lobby_replay;
    e->label = sh_strids_label;
#endif
}

static void ms_scope_hook(const sh_modmanifest_list *rows, const char *const *names, size_t name_count, int when);
static int  ms_scope_armed(void);
static int  ms_scope_source(int when);
static int  ms_resolve_row(const char *build, const char *salt, sh_modmanifest_row *out);
static int  ms_scope_listed(char (*out)[SH_MODMANIFEST_HASH_CAP], int cap);

void sh_modscope_bind(const sh_modscope_engine *engine)
{
    ms_defaults(&g_engine);
    if (engine) {
        if (engine->on_main_thread) g_engine.on_main_thread = engine->on_main_thread;
        if (engine->placed_names) g_engine.placed_names = engine->placed_names;
        if (engine->history_names) g_engine.history_names = engine->history_names;
        if (engine->placement_revision) g_engine.placement_revision = engine->placement_revision;
        if (engine->preview_tick) g_engine.preview_tick = engine->preview_tick;
        if (engine->rescan) g_engine.rescan = engine->rescan;
        if (engine->refresh) g_engine.refresh = engine->refresh;
        if (engine->palette_rebuild) g_engine.palette_rebuild = engine->palette_rebuild;
        if (engine->stock_exists) g_engine.stock_exists = engine->stock_exists;
        if (engine->finish_prefab_actors) g_engine.finish_prefab_actors = engine->finish_prefab_actors;
        if (engine->map_json) g_engine.map_json = engine->map_json;
        if (engine->map_info) g_engine.map_info = engine->map_info;
        if (engine->delete_entities) g_engine.delete_entities = engine->delete_entities;
        if (engine->remove_tag) g_engine.remove_tag = engine->remove_tag;
        if (engine->busy) g_engine.busy = engine->busy;
        if (engine->toast) g_engine.toast = engine->toast;
        if (engine->print) g_engine.print = engine->print;
        if (engine->scope_apply) g_engine.scope_apply = engine->scope_apply;
        if (engine->scope_activate) g_engine.scope_activate = engine->scope_activate;
        if (engine->activation_owed) g_engine.activation_owed = engine->activation_owed;
        if (engine->map_left) g_engine.map_left = engine->map_left;
        if (engine->clear_undo) g_engine.clear_undo = engine->clear_undo;
        if (engine->mark_modified) g_engine.mark_modified = engine->mark_modified;
        if (engine->undo_pending) g_engine.undo_pending = engine->undo_pending;
        if (engine->launch_preload) g_engine.launch_preload = engine->launch_preload;
        if (engine->script_info) g_engine.script_info = engine->script_info;
        if (engine->script_log) g_engine.script_log = engine->script_log;
        if (engine->script_mods) g_engine.script_mods = engine->script_mods;
        if (engine->restart_banks) g_engine.restart_banks = engine->restart_banks;
        if (engine->lobby_state) g_engine.lobby_state = engine->lobby_state;
        if (engine->lobby_replay) g_engine.lobby_replay = engine->lobby_replay;
        if (engine->label) g_engine.label = engine->label;
    }
    g_engine_bound = 1;
    /* The map scope: what the open map lists, and the build a row using its mod map-wide names. */
    sh_modmanifest_set_scope(ms_scope_hook, ms_scope_armed);
    sh_modmanifest_set_resolver(ms_resolve_row);
    sh_modmanifest_set_listed(ms_scope_listed);
    sh_modmanifest_set_labeler(sh_modserve_placed_labels);
    sh_modserve_set_scope_source(ms_scope_source);
}

const sh_modscope_engine *sh_modscope_engine_get(void)
{
    if (!g_engine_bound) sh_modscope_bind(NULL);
    return &g_engine;
}

int sh_modscope_on_main(void)
{
    const sh_modscope_engine *e = sh_modscope_engine_get();
    return !e->on_main_thread || e->on_main_thread() == 1;
}

int sh_modscope_busy(char *cause, size_t cap)
{
    const sh_modscope_engine *e = sh_modscope_engine_get();
    if (cause && cap) cause[0] = 0;
    return e->busy && e->busy(cause, cap) == 1;
}

void sh_modscope_mark_modified(const char *label)
{
    const sh_modscope_engine *e = sh_modscope_engine_get();
    int r = e->mark_modified ? e->mark_modified(label) : -1;
    if (r < 0)
        ms_scope_log("%s: the open map could not be marked modified; save it from the editor's menu to keep the change",
                     label);
}

unsigned sh_modscope_generation(void) { return (unsigned)g_gen; }
unsigned sh_modscope_map_session(void) { return (unsigned)g_map_session; }
/* The scope lets go of the map it held (the editor left it, a launched Play ended, a launch was refused). */
static void ms_map_closed(void)
{
    InterlockedIncrement(&g_map_session);
    sh_modmanifest_current_close();
}
void sh_modscope_note_changed(void) { InterlockedIncrement(&g_gen); }

void sh_modscope_set_key(char *(*action)(const char *arg), char *(*status)(void))
{
    g_key_action = action;
    g_key_status = status;
}

void sh_modscope_get_key(char *(**action)(const char *arg), char *(**status)(void))
{
    if (action) *action = g_key_action;
    if (status) *status = g_key_status;
}

void sh_modscope_set_tick_hooks(const sh_modscope_tick_hooks *hooks)
{
    if (hooks) g_tick_hooks = *hooks;
    else memset(&g_tick_hooks, 0, sizeof g_tick_hooks);
}

void sh_modscope_set_ui_hooks(const sh_modscope_ui_hooks *hooks)
{
    if (hooks) g_ui_hooks = *hooks;
    else memset(&g_ui_hooks, 0, sizeof g_ui_hooks);
}

int sh_modscope_run_action(int action, const char *arg)
{
    return g_ui_hooks.run ? g_ui_hooks.run(action, arg) : -1;
}

int sh_modscope_command(int argc, const char *const *argv, sh_modscope_line_fn line, void *context)
{
    return g_ui_hooks.command ? g_ui_hooks.command(argc, argv, line, context) : 0;
}

int sh_modscope_doctor(int verify, sh_modscope_line_fn line, void *context)
{
    return g_ui_hooks.doctor ? g_ui_hooks.doctor(verify, line, context) : -1;
}

/* ------------------------------------------------------------------ map scope */

static ULONGLONG g_poll_next;

/* A save changed the listing (applied on the next editor tick), and whether
 * the editor has shown the map loaded last (the tick clears the listing once
 * that editor is gone). */
static volatile LONG g_scope_owed;
static volatile LONG g_scope_editor;
static volatile LONG g_scope_has_local;
static volatile LONG g_scope_rescan_owed;
static volatile LONG g_placed_reset = 1;
static volatile LONG g_saved_listing;
static volatile LONG g_edit_waits;      /* an editor edit was refused its refresh while a Play was entered or ran */

void sh_modscope_poll_now(void) { g_poll_next = 0; }

/* A hub launch's listing and what the product has seen of its Play, so an idle poll between the gate and the level
 * load is not taken for the end of the Play. NONE -> LAUNCHED (the gate passed; its rows are declared) -> LOADING
 * (busy seen) -> PLAYING (the Play-begin gate ran: sh_modserve_play_begin asks ms_scope_source at AT_PLAY) -> RUNNING
 * (busy seen after the Play began) -> ENDED (idle outside the lobby that can replay the map: the tick clears the listing and the
 * rows, back to NONE). A LAUNCHED or LOADING launch that was observed inside a game lobby (g_launch_lobby) and later
 * settles idle outside any game lobby or match (kicked or left before Play began) also transitions to ENDED and clears
 * back to NONE. An aborted load and direct editor return withdraw the launched listing at idle. A refused launch
 * (sh_modscope_launch_refused) clears or restores at once. */
enum { MS_LAUNCH_NONE, MS_LAUNCH_LAUNCHED, MS_LAUNCH_LOADING, MS_LAUNCH_PLAYING, MS_LAUNCH_RUNNING, MS_LAUNCH_ENDED };
enum { MS_IDLE_NONE = 0, MS_IDLE_PLAY_ENDED = 1, MS_IDLE_LOBBY_EXIT = 2 };
static volatile LONG g_launch;
static volatile LONG g_launch_lobby;
static unsigned g_launch_session;

void sh_modscope_map_cancel(int aborting)
{
    LONG launch = InterlockedCompareExchange(&g_launch, 0, 0);
    if (launch == MS_LAUNCH_NONE) return;
    /* A normal match end can return to its own lobby. Let the next idle poll
     * read the settled destination. Never reparse while CancelMapChange runs. */
    if (aborting || launch != MS_LAUNCH_RUNNING) InterlockedExchange(&g_launch, MS_LAUNCH_ENDED);
    sh_modscope_poll_now();
}

#if defined(SH_MODSCOPE_TESTING) || defined(SH_MODUI_TESTING)
static const char *ms_launch_name(LONG state)
{
    switch (state) {
    case MS_LAUNCH_LAUNCHED: return "launched";
    case MS_LAUNCH_LOADING: return "loading";
    case MS_LAUNCH_PLAYING: return "playing";
    case MS_LAUNCH_RUNNING: return "running";
    case MS_LAUNCH_ENDED: return "ended";
    default: return "none";
    }
}
const char *sh_modscope_test_launch_state(void)
{
    return ms_launch_name(InterlockedCompareExchange(&g_launch, 0, 0));
}
int sh_modscope_test_launch_lobby(void)
{
    return InterlockedCompareExchange(&g_launch_lobby, 0, 0) != 0;
}
#endif

int sh_modscope_launch_active(void)
{
    LONG at = InterlockedCompareExchange(&g_launch, 0, 0);
    return at == MS_LAUNCH_LAUNCHED || at == MS_LAUNCH_LOADING || at == MS_LAUNCH_PLAYING || at == MS_LAUNCH_RUNNING;
}

unsigned sh_modscope_editor_session(void)
{
    return InterlockedCompareExchange(&g_scope_editor, 0, 0) && !sh_modscope_launch_active() ?
           sh_modscope_map_session() : 0;
}

static int ms_lobby_state(void)
{
    const sh_modscope_engine *e = sh_modscope_engine_get();
    return e->lobby_state ? e->lobby_state() : SH_MODSCOPE_LOBBY_UNKNOWN;
}

static void ms_launch_note_lobby(void)
{
    LONG at = InterlockedCompareExchange(&g_launch, 0, 0);
    if ((at == MS_LAUNCH_LAUNCHED || at == MS_LAUNCH_LOADING) &&
        ms_lobby_state() == SH_MODSCOPE_LOBBY_ACTIVE)
        InterlockedExchange(&g_launch_lobby, 1);
}

/* The busy callback answered 1 (Play or a load) while a launch listing holds. */
static void ms_launch_busy(void)
{
    LONG at = InterlockedCompareExchange(&g_launch, 0, 0);
    if (at == MS_LAUNCH_LAUNCHED) InterlockedCompareExchange(&g_launch, MS_LAUNCH_LOADING, MS_LAUNCH_LAUNCHED);
    else if (at == MS_LAUNCH_PLAYING) InterlockedCompareExchange(&g_launch, MS_LAUNCH_RUNNING, MS_LAUNCH_PLAYING);
    ms_launch_note_lobby();
}

/* The Play-begin gate ran: the launched map's Play is being built. */
static void ms_launch_play_begin(void)
{
    LONG at = InterlockedCompareExchange(&g_launch, 0, 0);
    if ((at == MS_LAUNCH_LAUNCHED || at == MS_LAUNCH_LOADING) &&
        InterlockedCompareExchange(&g_launch, MS_LAUNCH_PLAYING, at) == at) {
        InterlockedExchange(&g_launch_lobby, 0);
        ms_scope_log("scope: the launched map's Play began; its rows hold until that Play is over");
    }
}

/* An idle poll away from the editor:
 *   MS_IDLE_PLAY_ENDED when the launched Play ran and is over (RUNNING -> ENDED);
 *   MS_IDLE_LOBBY_EXIT when a LAUNCHED/LOADING launch was seen inside a game lobby and the session has since
 *                      settled outside any game lobby or match (kicked or left before Play began);
 *   MS_IDLE_NONE otherwise (including the brief transition gap before entering a lobby, or a host migration). */
static int ms_launch_idle(void)
{
    LONG at;
    if (InterlockedCompareExchange(&g_launch, 0, 0) == MS_LAUNCH_RUNNING) {
        const sh_modscope_engine *e = sh_modscope_engine_get();
        int ls = ms_lobby_state();
        if (ls == SH_MODSCOPE_LOBBY_TRANSITION ||
            (ls == SH_MODSCOPE_LOBBY_ACTIVE && e->lobby_replay && e->lobby_replay())) return MS_IDLE_NONE;
        if (InterlockedCompareExchange(&g_launch, MS_LAUNCH_ENDED, MS_LAUNCH_RUNNING) != MS_LAUNCH_RUNNING)
            return MS_IDLE_NONE;
        InterlockedExchange(&g_launch_lobby, 0);
        return MS_IDLE_PLAY_ENDED;
    }
    at = InterlockedCompareExchange(&g_launch, 0, 0);
    if (at == MS_LAUNCH_LAUNCHED || at == MS_LAUNCH_LOADING) {
        int ls = ms_lobby_state();
        if (ls == SH_MODSCOPE_LOBBY_ACTIVE) {
            InterlockedExchange(&g_launch_lobby, 1);
        } else if (ls == SH_MODSCOPE_LOBBY_NONE && InterlockedCompareExchange(&g_launch_lobby, 0, 0)) {
            if (InterlockedCompareExchange(&g_launch, MS_LAUNCH_ENDED, at) == at) {
                InterlockedExchange(&g_launch_lobby, 0);
                return MS_IDLE_LOBBY_EXIT;
            }
        }
    }
    return MS_IDLE_NONE;
}

/* The build the row resolver (sh_modserve_row_build) names for
 * `row` when it is not the row's own: 1 with its hash in `out`. */
int sh_modscope_row_served_by(const sh_modmanifest_row *row, char *out, size_t cap)
{
    sh_modserve_bundle_ref ref;
    int other;
    memset(&ref, 0, sizeof ref);
    other = sh_modserve_row_build(row, &ref) && strlen(ref.hash) == SH_MODSERVE_HASH_HEX &&
            _stricmp(ref.hash, row->build) && strlen(ref.hash) < cap;
    if (other) strcpy_s(out, cap, ref.hash);
    sh_modserve_bundle_ref_free(&ref);
    return other;
}

/* A Play entry narrows each local row to its view (modserve.h): what a published copy of the map would carry. Every
 * listing of an open map, in the editor too, withdraws the rule content the map does not turn on (its rule view). */
static sh_modscope_view_fn g_view_source, g_rule_view_source;
static void (*g_view_release)(char **off, size_t count);
static int g_views_play;   /* the listing being set is a Play's (main thread) */

/* A lookup may run in a worker or under a provider lock. Only copy its
 * selection here. Resolve the latest one at the next idle editor tick. */
static SRWLOCK g_preview_lock = SRWLOCK_INIT;
static char *g_preview_root;
static ULONGLONG g_preview_until;
static volatile LONG g_preview_changed;

void sh_modscope_vt_preview(const char *root)
{
    if (root && (_strnicmp(root, "mods/", 5) || strlen(root) <= 6 + SH_MODMANIFEST_SALT_LEN ||
                 root[5 + SH_MODMANIFEST_SALT_LEN] != '/')) return;
    AcquireSRWLockExclusive(&g_preview_lock);
    if (root ? !g_preview_root || _stricmp(root, g_preview_root) : g_preview_root != NULL) {
        free(g_preview_root);
        g_preview_root = root ? _strdup(root) : NULL;
        InterlockedExchange(&g_preview_changed, 1);
    }
    g_preview_until = root ? GetTickCount64() + 10000 : 0; /* lost selection-end event */
    ReleaseSRWLockExclusive(&g_preview_lock);
}

/* Return true when retiring a board so the committed placement can
 * claim it in this poll, before EndFrame releases the preview. */
static int ms_preview_tick(void)
{
    sh_modmanifest_row row = {0};
    sh_modserve_bundle_ref ref = {0};
    sh_modserve_view view = {0};
    char **off = NULL, *root, *why = NULL;
    int ready = 0;
#if !defined(SH_MODSCOPE_PURE) && !defined(SH_MODUI_PURE)
    /* Keep the last selection through this poll's placement check. */
    static int release_sound;
    if (release_sound) { sh_modsound_prepare_unit(NULL, NULL); release_sound = 0; }
#endif
    AcquireSRWLockExclusive(&g_preview_lock);
    if (g_preview_root && GetTickCount64() >= g_preview_until) {
        free(g_preview_root);
        g_preview_root = NULL;
        InterlockedExchange(&g_preview_changed, 1);
    }
    if (!InterlockedExchange(&g_preview_changed, 0)) { ReleaseSRWLockExclusive(&g_preview_lock); return 0; }
    root = g_preview_root ? _strdup(g_preview_root) : NULL;
    ReleaseSRWLockExclusive(&g_preview_lock);
    int local = 0;
    if (root && g_view_source && sh_modserve_scope_map_open()) {
        memcpy(row.salt, root + 5, SH_MODMANIFEST_SALT_LEN);
        row.names = &root;
        row.name_count = 1;
        local = sh_modserve_row_build(&row, &ref) && !ref.place[0];
    }
#if !defined(SH_MODSCOPE_PURE) && !defined(SH_MODUI_PURE)
    if (local) sh_modsound_prepare_unit(ref.hash, root);
    else release_sound = 1;
#endif
    if (local && sh_modserve_has_boards(ref.hash)) {
        strcpy_s(row.build, sizeof row.build, ref.hash);
        ready = g_view_source(&row, ref.hash, &off, &view.noff, &why);
        view.off = (const char *const *)off;
        view.hash = ref.hash;
    }
    int changed = sh_modserve_vt_preview(ready ? &view : NULL);
    if (changed) {
#if !defined(SH_MODSCOPE_PURE) && !defined(SH_MODUI_PURE)
        sh_modvt_request_sync();
#endif
    }
    if (off && g_view_release) g_view_release(off, view.noff);
    sh_modserve_bundle_ref_free(&ref);
    free(why);
    free(root);
    return changed && !ready;
}

void sh_modscope_set_view_source(sh_modscope_view_fn source, void (*release)(char **off, size_t count))
{
    g_view_source = source;
    g_view_release = release;
}

void sh_modscope_set_rule_view_source(sh_modscope_view_fn source)
{
    g_rule_view_source = source;
}

static void ms_miss_heard(void) { InterlockedIncrement(&g_gen); }

static void ms_views_set(const sh_modmanifest_list *rows)
{
    sh_modscope_view_fn source = g_view_source, rules = g_rule_view_source;
    sh_modserve_view *views = NULL;
    char ***offs = NULL, ***roffs = NULL, (*hashes)[SH_MODSERVE_HASH_HEX + 1] = NULL;
    size_t *counts = NULL, *rcounts = NULL, i;
    int n = 0, k;
    if ((!source && !rules) || !rows || !rows->count) { sh_modserve_scope_views(NULL, 0); return; }
    views = (sh_modserve_view *)calloc(rows->count, sizeof *views);
    offs = (char ***)calloc(rows->count, sizeof *offs);
    roffs = (char ***)calloc(rows->count, sizeof *roffs);
    counts = (size_t *)calloc(rows->count, sizeof *counts);
    rcounts = (size_t *)calloc(rows->count, sizeof *rcounts);
    hashes = calloc(rows->count, sizeof *hashes);
    for (i = 0; views && offs && roffs && counts && rcounts && hashes && i < rows->count; i++) {
        const sh_modmanifest_row *row = &rows->rows[i];
        sh_modserve_bundle_ref ref;
        const char *label;
        char *why = NULL;
        int have = 0;
        if (row->pinned || !strcmp(row->salt, SH_MODMANIFEST_PRODUCT)) continue;
        memset(&ref, 0, sizeof ref);
        if (!sh_modserve_row_build(row, &ref) || (ref.place && ref.place[0]) ||
            strlen(ref.hash) != SH_MODSERVE_HASH_HEX) {
            sh_modserve_bundle_ref_free(&ref);
            continue;   /* no folder here serves the row: its stand-ins do */
        }
        label = ref.name && ref.name[0] ? ref.name : row->salt;
        /* sh_unit_rules_off has an empty result for every placeable
         * build. The published index already classified this exact row. */
        if (rules && !ref.placeable) {
            if (rules(row, ref.hash, &roffs[n], &rcounts[n], &why)) {
                have = 1;
                if (rcounts[n])
                    ms_scope_log("scope: %s: %s: %zu whole-map files held until selected",
                                 g_views_play ? "play" : "editor", label, rcounts[n]);
            } else ms_scope_log("scope: %s: whole-map files of %s could not be traced (%s); serving the full build",
                                g_views_play ? "play" : "editor", label, why ? why : "out of memory");
            free(why);
            why = NULL;
        }
        if (source && (g_views_play || sh_modserve_has_boards(ref.hash))) {
            if (source(row, ref.hash, &offs[n], &counts[n], &why)) {
                have = 1;
                views[n].play = g_views_play;
                if (g_views_play) ms_scope_log("scope: play: %s serves what this map places of it: %zu of its files stay out, as in a published copy",
                             label, counts[n]);
            } else {
                ms_scope_log("scope: %s: %s serves its whole folder: what the map places of it could not be traced (%s)",
                             g_views_play ? "play" : "editor", label, why ? why : "out of memory");
            }
            free(why);
        }
        if (have) {
            strcpy_s(hashes[n], sizeof hashes[n], ref.hash);
            views[n].hash = hashes[n];
            views[n].off = (const char *const *)offs[n];
            views[n].noff = counts[n];
            views[n].rule_off = (const char *const *)roffs[n];
            views[n].nrule_off = rcounts[n];
            n++;
        }
        sh_modserve_bundle_ref_free(&ref);
    }
    if (source && g_views_play) sh_modserve_set_miss_listener(ms_miss_heard);
    sh_modserve_scope_views(views, views ? n : 0);
    for (k = 0; offs && roffs && k < n; k++) {
        if (g_view_release && offs[k]) g_view_release(offs[k], counts[k]);
        if (g_view_release && roffs[k]) g_view_release(roffs[k], rcounts[k]);
    }
    free(views);
    free(offs);
    free(roffs);
    free(counts);
    free(rcounts);
    free(hashes);
}

/* Only non-placeable mods have a map switch. */
static void ms_rules_set(const sh_modmanifest_list *rows)
{
    const char **salts = NULL, **rules = NULL;
    size_t i;
    int n = 0;
    if (rows && rows->count) {
        salts = (const char **)calloc(rows->count, sizeof *salts);
        rules = (const char **)calloc(rows->count, sizeof *rules);
    }
    for (i = 0; salts && rules && i < rows->count; i++) {
        const sh_modmanifest_row *row = &rows->rows[i];
        if (!row->uses_map) continue;
        salts[n] = row->salt;
        rules[n++] = SH_UNIT_ROOT_MAP "\n";
    }
    (void)sh_modserve_scope_set_rules(salts, rules, n, 0);
    free((void *)salts);
    free((void *)rules);
}

/* The listing from manifest rows and placed names (modmanifest.h sh_modmanifest_listing, the one rule every mode
 * declares by), set on the serving layer. Returns the bundles that changed. */
static int ms_listing_set(const sh_modmanifest_list *rows, const char *const *names, size_t name_count, int map_open)
{
    char (*hashes)[SH_MODMANIFEST_HASH_CAP] = NULL;
    const char **list = NULL;
    int n = sh_modmanifest_listing(rows, names, name_count, &hashes), i, changed;
    int local = 0;
    sh_modmanifest_list placed = {0};
    size_t r;
    if (n < 0 || (n > 0 && !(list = (const char **)malloc((size_t)n * sizeof *list)))) {
        free(hashes);
        ms_scope_log("scope: the map's listing could not be computed (out of memory); the listing in force is kept");
        return -1;
    }
    for (i = 0; i < n; i++) list[i] = hashes[i];
    /* Older maps can carry placements without manifest rows. Reuse the
     * same inferred rows for unit filtering and sound selection. */
    if (map_open && name_count && (!rows || !rows->count) &&
        sh_modmanifest_rows_for(names, name_count, &placed) >= 0) rows = &placed;
    ms_rules_set(map_open ? rows : NULL);
    ms_views_set(map_open ? rows : NULL);
    changed = sh_modserve_scope_set(list, n, map_open);
    for (r = 0; rows && r < rows->count && !local; ++r)
        local = !rows->rows[r].pinned && strcmp(rows->rows[r].salt, SH_MODMANIFEST_PRODUCT);
    InterlockedExchange(&g_scope_has_local, local);
#if !defined(SH_MODSCOPE_PURE) && !defined(SH_MODUI_PURE)
    {
        int sound_changed = sh_modsound_note_rows(map_open ? rows : NULL);
        if (!changed && sound_changed) changed = sh_modsound_apply_rows();
    }
#endif
    sh_modmanifest_list_free(&placed);
    free((void *)list);
    free(hashes);
    return changed;
}

/* The editor uses the same rows its next save would write, and declares what its undo history holds with them
 * (ms_live_names): the first `own` names are the map's, which alone move a pinned row (a save's rule). */
static int ms_listing_placed(const sh_modscope_names *placed, size_t own)
{
    const char *const *names = (const char *const *)placed->items;
    sh_modmanifest_list rows;
    int changed;
    if (sh_modmanifest_version_rule(names, own < placed->count ? own : placed->count) > 0)
        InterlockedIncrement(&g_gen);
    if (sh_modmanifest_rows_for(names, placed->count, &rows) < 0) return -1;
    changed = ms_listing_set(&rows, NULL, 0, 1);
    sh_modmanifest_list_free(&rows);
    return changed;
}

/* The names the live listing is made from: what the map places, then the DOOM names its undo and redo history
 * holds. An entity one undo or redo brings back reads its definition again after a purge (Play and back) while
 * it is still only in the history, and is drawn the moment it returns, before any poll. Campaign content is
 * registered and loaded for the map alone, so it has to stay declared through both, or the entity comes back
 * with no model and the engine throws. A mod's resources are held for the session and its names stay out (the
 * map declares a mod by what it places). A history that cannot be read leaves the placed names. */
typedef struct ms_history_filter { sh_modscope_name_fn emit; void *context; } ms_history_filter;

static void ms_history_stock(void *context, const char *name)
{
    const ms_history_filter *f = (const ms_history_filter *)context;
    if (!name || !*name) return;
    /* Generated names can carry the mod namespace several components in. */
    for (const char *p = name; p;) {
        if (!_strnicmp(p, "mods", 4) && (p[4] == '/' || p[4] == '\\')) return;
        p = strpbrk(p, "/\\");
        if (p) p++;
    }
    f->emit(f->context, name);
}

static int ms_live_names(sh_modscope_name_fn placed, sh_modscope_name_fn history, void *context,
                         const sh_modscope_names *names, size_t *own)
{
    const sh_modscope_engine *e = sh_modscope_engine_get();
    int r;
    if (own) *own = 0;
    if (!e->placed_names) return -1;
    r = e->placed_names(placed, context);
    if (own && names) *own = names->count;
    if (r >= 0 && e->history_names) {
        ms_history_filter f = { history, context };
        (void)e->history_names(ms_history_stock, &f);
    }
    return r;
}

static int ms_listing_live_for_edit(int placement)
{
    sh_modscope_names placed = {0};
    size_t own = 0;
    int changed = -1;
    if (ms_live_names(sh_modscope_names_add, sh_modscope_names_add, &placed, &placed, &own) >= 0 && !placed.oom)
        changed = ms_listing_placed(&placed, own);
    /* A failed listing still needs a balanced scope. Use the full plan
     * without inheriting or ending a surrounding placement. */
    if (placement)
        (void)sh_modserve_placement_begin((const char *const *)placed.items, changed < 0 ? 0 : own);
    sh_modscope_names_free(&placed);
    return changed > 0 ? changed : 0;
}

static int ms_listing_live(void)
{
    return ms_listing_live_for_edit(0);
}

int sh_modscope_apply(const char *phase)
{
    const sh_modscope_engine *e = sh_modscope_engine_get();
    InterlockedExchange(&g_scope_owed, 0);
    return e->scope_apply ? e->scope_apply(phase) : 0;
}

static void ms_scope_activate(const char *phase)
{
    const sh_modscope_engine *e = sh_modscope_engine_get();
    if (e->scope_activate) {
        InterlockedExchange(&g_scope_owed, 0);
        (void)e->scope_activate(phase);
    } else (void)sh_modscope_apply(phase);
}

/* After a Mods tab or console change to the open map: applied at once. */
int sh_modscope_now(const char *phase)
{
    int changed;
    if (!sh_modserve_scope_enabled()) return 0;
    changed = ms_listing_live();
    if (changed) (void)sh_modscope_apply(phase);
    return changed;
}

/* A mod the author added to the open map: its decls are
 * registered and its registries served at once, as a load would. */
int sh_modscope_now_declared(const char *phase)
{
    int changed;
    if (!sh_modserve_scope_enabled()) return 0;
    /* The previous listing was restored before this call. Resolve the
     * actual edit again on both commit and cancel, never the hand's names. */
    int placement = phase && !strcmp(phase, "prefab placement") &&
                    sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_EDITOR;
    changed = ms_listing_live_for_edit(placement);
    /* A composition can become ready while the map still lists the same bundle. */
    __try { ms_scope_activate(phase); }
    __finally { if (placement) sh_modserve_placement_end(); }
    return changed;
}

/* After changing a pinned row in g_current (Workshop Keep or Use in this map):
 * compose the updated composition, switch the active scope to g_current so placed-name attribution
 * resolves to the new composition hash, then re-declare live rows and activate. */
int sh_modscope_apply_current(const char *phase)
{
    sh_modmanifest_list cur;
    int changed = 0;
    if (!sh_modserve_scope_enabled()) return 0;
    memset(&cur, 0, sizeof cur);
    if (sh_modmanifest_current(&cur) > 0) {
        const sh_modscope_engine *e = sh_modscope_engine_get();
        char *map = NULL;
        size_t map_len = 0;
        int have_map = e->map_json && e->map_json(&map, &map_len) > 0;
        sh_modmanifest_content_for(have_map ? map : NULL, have_map ? map_len : 0, &cur);
        if (map) HeapFree(GetProcessHeap(), 0, map);
        (void)ms_listing_set(&cur, NULL, 0, 1);
    }
    sh_modmanifest_list_free(&cur);
    changed = ms_listing_live();
    ms_scope_activate(phase);
    return changed;
}

/* An edit of the editor's map can land while a Play is entered or runs (a console command, or an operation queued
 * the frame the Play was asked for). The game copied the map when the Play was asked for and the level loads the
 * copy, which the edit is not in: the listing stays the Play's (ms_scope_source), and the placement poll reads
 * the editor's map again when the editor is back. */
int sh_modscope_refresh(const char *why)
{
    char cause[200];
    if (!sh_modscope_on_main()) return -1;
    if (sh_modscope_busy(cause, sizeof cause)) {
        InterlockedExchange(&g_placed_reset, 1);
        InterlockedExchange(&g_edit_waits, 1);
        return 0;
    }
    return sh_modscope_now_declared(why);
}

void sh_modscope_prefab_finished(void)
{
    const sh_modscope_engine *e = sh_modscope_engine_get();
    int actors = sh_modserve_actor_prefab_pending();
    if (!actors && !sh_modserve_prefab_pending()) return;
    {
        /* Place in map listed its paste's builds in place of the map's (modserve.h sh_modserve_scope_prefab_keep).
         * The map's listing is set again before the live one is computed, so a mod the map pins is read from its
         * pinned units and the version rule says when the placed object moved it; a cancelled paste leaves the map
         * on the version it had. During a Play or a load the listing is that one's and stays. */
        char cause[200];
        (void)sh_modserve_scope_prefab_restore(sh_modscope_on_main() && !sh_modscope_busy(cause, sizeof cause));
    }
    (void)sh_modscope_refresh("prefab placement");
    (void)sh_modserve_prefab_files(NULL, 0);
    if (actors && e->finish_prefab_actors) {
        char *map = NULL;
        size_t len = 0;
        int placed = e->map_json && e->map_json(&map, &len) > 0;
        e->finish_prefab_actors(placed ? map : NULL, placed ? len : 0);
        if (map) HeapFree(GetProcessHeap(), 0, map);
    }
}

static int ms_scope_armed(void) { return sh_modserve_scope_relevant(); }

/* The listing a load's hook just set, for that load's activation
 * (modmanifest.h sh_modmanifest_set_listed); with the scope off, none. */
static int ms_scope_listed(char (*out)[SH_MODMANIFEST_HASH_CAP], int cap)
{
    if (!sh_modserve_scope_enabled()) return 0;
    return sh_modserve_scope_hashes(out, cap);
}

/* The manifest's hook: a load applies at once (before activation), a save on
 * the next editor tick. */
static void ms_scope_hook(const sh_modmanifest_list *rows, const char *const *names, size_t name_count, int when)
{
    int changed;
    /* A map is opened: an open Mods tab gets a fresh document (the window's pushed refresh). */
    if (when == SH_MODSERVE_AT_LOAD) {
        sh_modscope_vt_preview(NULL);
        (void)sh_modserve_vt_preview(NULL);
        sh_modserve_cancel_mesh();
        InterlockedExchange(&g_saved_listing, 0);
        InterlockedExchange(&g_scope_rescan_owed, 0);
        (void)sh_modserve_prefab_files(NULL, 0);
        (void)sh_modserve_scope_prefab_restore(0);      /* another map: the listing a paste replaced was the last one's */
        InterlockedIncrement(&g_gen);
        InterlockedIncrement(&g_map_session);
        InterlockedExchange(&g_placed_reset, 1);
    }
    if (!sh_modserve_scope_enabled()) return;
    if (when == SH_MODSERVE_AT_LOAD) InterlockedExchange(&g_scope_editor, 0);
    /* The serializer already wrote the authoritative rows. The editor
     * needs a different listing (including undo), so avoid installing the
     * save's rows and immediately replacing them. Coalesce repeated saves
     * at the next live poll. Play takes its own live reading at entry. */
    const sh_modscope_engine *e = sh_modscope_engine_get();
    if (when == SH_MODSERVE_AT_SAVE && g_scope_editor && sh_modscope_on_main() &&
        e->placed_names && e->history_names && (sh_modserve_active() || sh_modmanifest_stock_bound())) {
        InterlockedExchange(&g_saved_listing, 1);
        return;
    }
    changed = ms_listing_set(rows, names, name_count, 1);
    if (when == SH_MODSERVE_AT_LOAD && changed >= 0 && sh_modscope_on_main()) {
        int local = 1;
        for (size_t i = 0; rows && i < rows->count; ++i)
            if (rows->rows[i].pinned || rows->rows[i].uses_map) { local = 0; break; }
        if (local) {
            sh_modserve_prepare_mesh(names, name_count);
            sh_modserve_map_preview_roots(names, name_count);
        } else sh_modserve_map_preview_roots(NULL, 0);
    }
    if (when == SH_MODSERVE_AT_SAVE && changed >= 0 && e->history_names)
        InterlockedExchange(&g_placed_reset, 1);
    if (changed <= 0) return;
    if (when == SH_MODSERVE_AT_LOAD && sh_modscope_on_main()) (void)sh_modscope_apply("map load");
    else InterlockedExchange(&g_scope_owed, 1);
}

/* The serving layer's source at the Play entry: only the editor's Play reads the open map live; a hub launch keeps
 * the listing its gate set (sh_modscope_launch), since the editor's entities and manifest are not the launched
 * map's. */
static int ms_scope_source(int when)
{
    if (!sh_modserve_scope_enabled() || !sh_modscope_on_main()) return 0;
    if (when == SH_MODSERVE_AT_RESCAN) {
        InterlockedExchange(&g_preview_changed, 1);
        if (!sh_modserve_scope_map_open() || !InterlockedCompareExchange(&g_scope_has_local, 0, 0)) return 0;
        if (sh_modserve_scope_mode_get() != SH_MODSERVE_MODE_EDITOR || sh_modscope_editor_shows_map() != 1) {
            InterlockedExchange(&g_scope_rescan_owed, 1);
            return 0;
        }
        InterlockedExchange(&g_scope_rescan_owed, 0);
        return ms_listing_live();
    }
    if (when == SH_MODSERVE_AT_PLAY) {
        sh_modscope_vt_preview(NULL);
        (void)sh_modserve_vt_preview(NULL);
        ms_launch_play_begin();
    }
    if (when == SH_MODSERVE_AT_PLAY) sh_modserve_cancel_mesh();
    if (!InterlockedCompareExchange(&g_scope_editor, 0, 0)) return 0;
    /* The editor's map was edited after this Play was asked for (sh_modscope_refresh): what is declared is what
     * the map held then, which is the map being played. */
    if (when == SH_MODSERVE_AT_PLAY && InterlockedExchange(&g_edit_waits, 0)) return 0;
    {
        /* the editor's Play: each local row narrows to what the map places of it */
        int changed;
        g_views_play = when == SH_MODSERVE_AT_PLAY;
        changed = ms_listing_live();
        g_views_play = 0;
        return changed;
    }
}

int sh_modscope_placed_names(char ***names, size_t *count)
{
    const sh_modscope_engine *e = sh_modscope_engine_get();
    sh_modscope_names placed;
    if (!names || !count) return -1;
    *names = NULL;
    *count = 0;
    if (!sh_modscope_on_main() || !e->placed_names) return -1;
    memset(&placed, 0, sizeof placed);
    if (e->placed_names(sh_modscope_names_add, &placed) < 0 || placed.oom) {
        sh_modscope_names_free(&placed);
        return -1;
    }
    /* The serialized edit fields also identify the type of a bare asset name shared with a native placement. */
    if (e->map_json && sh_modmanifest_stock_bound()) {
        char *map = NULL, **typed = NULL;
        size_t len = 0, n = 0;
        int failed = 0, got = e->map_json(&map, &len);
        if (got > 0) n = sh_modmanifest_placed_names(map, len, &typed, &failed);
        if (map) HeapFree(GetProcessHeap(), 0, map);
        for (size_t i = 0; i < n; i++) sh_modscope_names_add(&placed, typed[i]);
        sh_modmanifest_names_free(typed, n);
        if (got < 0 || failed || placed.oom) {
            sh_modscope_names_free(&placed);
            return -1;
        }
    }
    free(placed.slots);
    *names = placed.items;
    *count = placed.count;
    return (int)placed.count;
}

int sh_modscope_live_names(char ***names, size_t *count)
{
    sh_modscope_names live;
    if (!names || !count) return -1;
    *names = NULL;
    *count = 0;
    if (!sh_modscope_on_main()) return -1;
    memset(&live, 0, sizeof live);
    if (ms_live_names(sh_modscope_names_add, sh_modscope_names_add, &live, NULL, NULL) < 0 || live.oom) {
        sh_modscope_names_free(&live);
        return -1;
    }
    free(live.slots);
    *names = live.items;
    *count = live.count;
    return (int)live.count;
}

int sh_modscope_launch(const char *why)
{
    const sh_modscope_engine *e = sh_modscope_engine_get();
    sh_modmanifest_list rows;
    int changed = 0, moved;
    const char *at = why && why[0] ? why : "launch";
    if (!sh_modscope_on_main()) return 0;
    /* Once per launch, at the gate, before anything else of it is set: the decls the level load would parse are parsed
     * here at the hub, in editor mode, as an editor entry parses them. A second boundary of the same launch
     * (launched or loading) does not repeat it. */
    if (e->launch_preload && InterlockedCompareExchange(&g_launch, 0, 0) != MS_LAUNCH_LAUNCHED &&
        InterlockedCompareExchange(&g_launch, 0, 0) != MS_LAUNCH_LOADING) {
        int r = e->launch_preload(at);
        if (r < 0) ms_scope_log("scope: %s: the pre-load pass was refused; the level load parses the mods' decls", at);
    }
    if (!sh_modserve_scope_enabled()) {
        if (sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) > 0) (void)sh_modscope_apply(at);
        return 0;
    }
    InterlockedExchange(&g_scope_editor, 0);
    g_launch_session = sh_modscope_map_session();
    InterlockedExchange(&g_launch, MS_LAUNCH_LAUNCHED);
    InterlockedExchange(&g_launch_lobby, ms_lobby_state() == SH_MODSCOPE_LOBBY_ACTIVE ? 1 : 0);
    (void)sh_modmanifest_current(&rows);
    /* The rows alone: a launched map declares what it carries rows for. A local row of it serves its view. */
    g_views_play = 1;
    changed = ms_listing_set(&rows, NULL, 0, 1);
    g_views_play = 0;
    if (changed < 0) changed = 0;
    moved = sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) > 0;
    ms_scope_log("scope: %s: the launched map declares %zu row(s)%s; they hold until its Play has run and ended", at,
                 rows.count, rows.count ? "; nothing else serves in its Play" : "; no mod serves in its Play");
    sh_modmanifest_list_free(&rows);
    if (changed || moved) (void)sh_modscope_apply(at);
    return changed;
}

int sh_modscope_editor_shows_map(void)
{
    const sh_modscope_engine *e = sh_modscope_engine_get();
    sh_modscope_map_info info;
    if (!e->map_info) return -1;
    return e->map_info(&info) == 1;
}

int sh_modscope_game_busy(void)
{
    char cause[200];
    return sh_modscope_busy(cause, sizeof cause);
}

int sh_modscope_launch_refused(const char *why)
{
    const sh_modscope_engine *e = sh_modscope_engine_get();
    sh_modscope_map_info info;
    const char *at = why && why[0] ? why : "launch";
    int editor, changed = 0, moved;
    if (!sh_modscope_on_main()) return 0;
    InterlockedExchange(&g_launch, MS_LAUNCH_NONE);
    InterlockedExchange(&g_launch_lobby, 0);
    moved = sh_modserve_scope_mode_get() != SH_MODSERVE_MODE_EDITOR &&
            sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR) > 0;
    if (!sh_modserve_scope_enabled()) {
        if (moved) (void)sh_modscope_apply("launch refused");
        return 0;
    }
    /* The editor still shows its map (the launch was asked over it): that map's rows, which the launched map's parse
     * replaced, come back. Elsewhere (the browser, the hub) nothing was launched, so nothing is declared. */
    editor = e->map_info && e->map_info(&info) == 1;
    if (editor && sh_modmanifest_current_restore_previous() >= 0) {
        ms_settings_restore();
        InterlockedExchange(&g_scope_editor, 1);
        changed = ms_listing_live();
        ms_scope_log("scope: %s was refused; nothing was launched, so the editor map's rows are declared again", at);
    } else {
        ms_map_closed();
        ms_settings_close();
        InterlockedExchange(&g_scope_editor, 0);
        changed = ms_listing_set(NULL, NULL, 0, 0);
        if (changed < 0) changed = 0;
        ms_scope_log("scope: %s was refused; nothing was launched, so nothing is declared", at);
    }
    if (changed || moved) (void)sh_modscope_apply("launch refused");
    return changed;
}

/* The build that serves a row at save (modmanifest.h
 * sh_modmanifest_set_resolver): the one sh_modserve_row_build names in the
 * open map's context. */
static int ms_resolve_row(const char *build, const char *salt, sh_modmanifest_row *out)
{
    sh_modserve_bundle_ref ref;
    sh_modmanifest_row probe;
    int ok;
    /* A salt and a build hash have one width each (modmanifest.h). */
    if (!out || !salt || !build || strlen(salt) >= sizeof probe.salt || strlen(build) >= sizeof probe.build) return 0;
    memset(&probe, 0, sizeof probe);
    memset(&ref, 0, sizeof ref);
    strcpy_s(probe.salt, sizeof probe.salt, salt);
    strcpy_s(probe.build, sizeof probe.build, build);
    ok = sh_modserve_row_build(&probe, &ref) && !ref.place[0] &&
         strlen(ref.id) < sizeof out->salt && strlen(ref.hash) < sizeof out->build;
    if (ok) {
        strcpy_s(out->salt, sizeof out->salt, ref.id);
        strcpy_s(out->build, sizeof out->build, ref.hash);
        ok = sh_modmanifest_row_set_name(out, ref.name);
        out->size = ref.size;
    }
    sh_modserve_bundle_ref_free(&ref);
    return ok;
}

static void ms_end_launch(int ended)
{
    int cleared, moved, was_play;
    InterlockedExchange(&g_launch, MS_LAUNCH_NONE);
    InterlockedExchange(&g_launch_lobby, 0);
    InterlockedExchange(&g_placed_reset, 1);
    InterlockedIncrement(&g_gen);
    ms_map_closed();
    ms_settings_close();
    cleared = ms_listing_set(NULL, NULL, 0, 0) > 0;
    was_play = sh_modserve_scope_mode_get() != SH_MODSERVE_MODE_EDITOR;
    moved = was_play && sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR) > 0;
    if (ended == MS_IDLE_LOBBY_EXIT)
        ms_scope_log("scope: left the lobby before Play began; nothing is declared at the hub");
    else if (cleared || moved)
        ms_scope_log("scope: the launched map's Play is over; its rows are withdrawn");
    if (cleared || moved)
        (void)sh_modscope_apply(ended == MS_IDLE_LOBBY_EXIT ? "lobby exit" : "hub");
}

/* The tick's part: in the editor, a save's change is applied and an editor map without a listing gets one; once the
 * editor has left the map (the hub or the browser) its listing goes. A menu screen over the open map also takes the
 * editor screen down, so the exit waits for map_left. */
static void ms_scope_tick(int editor_map)
{
    const sh_modscope_engine *e = sh_modscope_engine_get();
    LONG launch = InterlockedCompareExchange(&g_launch, 0, 0);
    if (!sh_modserve_scope_enabled()) return;
    if (launch == MS_LAUNCH_ENDED || (editor_map && launch != MS_LAUNCH_NONE)) {
        /* A new editor parse can arrive before the first idle poll. In that
         * case its listing has already replaced the one being retired. */
        if (g_launch_session == sh_modscope_map_session()) ms_end_launch(MS_IDLE_PLAY_ENDED);
        else {
            InterlockedExchange(&g_launch, MS_LAUNCH_NONE);
            InterlockedExchange(&g_launch_lobby, 0);
        }
    }
    if (!editor_map) {
        if (InterlockedCompareExchange(&g_scope_editor, 0, 0) && sh_modserve_scope_map_open() &&
            !(e->map_left && e->map_left() == 0)) {
            /* The rows go with the listing: a hub launch or a Play entry must
             * not read the editor map's manifest as its own. */
            InterlockedExchange(&g_scope_editor, 0);
            InterlockedExchange(&g_placed_reset, 1);
            InterlockedIncrement(&g_gen);
            ms_map_closed();
            ms_settings_close();
            if (ms_listing_set(NULL, NULL, 0, 0) > 0) {
                ms_scope_log("scope: the editor left the map; its mods' rows, shadows and requirements are withdrawn");
                (void)sh_modscope_apply("map exit");
            }
        } else {
            int ended = ms_launch_idle();
            if (ended != MS_IDLE_NONE) ms_end_launch(ended);
        }
        return;
    }
    InterlockedExchange(&g_launch, MS_LAUNCH_NONE);
    InterlockedExchange(&g_launch_lobby, 0);
    InterlockedExchange(&g_scope_editor, 1);
    /* Back in the editor (after Play): undeclared bundles offer their names again. */
    if (sh_modserve_scope_mode_get() != SH_MODSERVE_MODE_EDITOR && sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR))
        (void)sh_modscope_apply("editor");
    if (InterlockedExchange(&g_scope_rescan_owed, 0) && sh_modserve_scope_map_open()) {
        if (ms_listing_live()) ms_scope_activate("folder rebuild");
    } else if (!sh_modserve_scope_map_open() && sh_modserve_scope_relevant()) {
        if (ms_listing_live()) ms_scope_activate("editor");
    } else if (InterlockedCompareExchange(&g_scope_owed, 0, 0)) (void)sh_modscope_apply("save");
}

typedef struct ms_placements {
    sh_modscope_names names;
    unsigned long long unique, references;
} ms_placements;

/* A name only the undo history holds: it changes the listing, not what the map references. */
static void ms_history_name(void *context, const char *name)
{
    ms_placements *p = (ms_placements *)context;
    size_t before = p->names.count;
    sh_modscope_names_add(&p->names, name);
    if (name && name[0] && p->names.count != before)
        p->unique += (unsigned long long)sh_modscope_hash_ci(name) * 2654435761ull + 1;
}

static void ms_placement_name(void *context, const char *name)
{
    ms_placements *p = (ms_placements *)context;
    size_t before = p->names.count;
    sh_modscope_names_add(&p->names, name);
    if (name && name[0]) {
        unsigned long long key = (unsigned long long)sh_modscope_hash_ci(name) * 2654435761ull + 1;
        p->references += key;
        if (p->names.count != before) p->unique += key;
    }
}

int sh_modscope_poll_due(void)
{
    ULONGLONG now;
    /* Urgent UI ticks (e.g. an owed undo clear or row drop) check after every native frame: an undo clear must
     * land before the next frame's input can step the history back. */
    if (g_tick_hooks.urgent && g_tick_hooks.urgent()) return 1;
    if (!(sh_modserve_scope_enabled() && (InterlockedCompareExchange(&g_scope_owed, 0, 0) ||
                                          InterlockedCompareExchange(&g_launch, 0, 0) != MS_LAUNCH_NONE ||
                                          sh_modserve_scope_map_open() || sh_modserve_scope_relevant())))
        return 0;
    now = GetTickCount64();
    if (now < g_poll_next) return 0;
    g_poll_next = now + 250;
    return 1;
}

int sh_modscope_poll_main(void *context)
{
    const sh_modscope_engine *e = sh_modscope_engine_get();
    sh_modscope_map_info info;
    char cause[200];
    (void)context;
    if (!sh_modscope_on_main()) return 0;
    if (sh_modscope_busy(cause, sizeof cause)) {                     /* Play or a load: later */
        ms_launch_busy();
        return 0;
    }
    if (!e->map_info || e->map_info(&info) != 1) {                  /* the editor, with a map */
        sh_modscope_vt_preview(NULL);
        ms_preview_tick();
        if (g_tick_hooks.on_map_left) g_tick_hooks.on_map_left();
        ms_scope_tick(0);
        return 0;
    }
    if (g_tick_hooks.on_editor_tick) g_tick_hooks.on_editor_tick();
    if (e->preview_tick && sh_modserve_active()) e->preview_tick();
    ms_scope_tick(1);
    int preview_ended = ms_preview_tick();
    if (e->palette_rebuild && sh_modserve_retired_rows() && !(e->undo_pending && e->undo_pending()))
        (void)e->palette_rebuild();
    {
        /* Native placement, deletion and undo change scope independently of saves and the Mods tab.
         * Any changed set of placed names (mod or campaign stock) refreshes its manifest closure and engine requirements. */
        static ULONGLONG next;
        static const void *last_snapshot;
        static unsigned long last_revision;
        static const void *warm_snapshot;
        static unsigned long warm_revision;
        static unsigned long long last, last_references;
        static int known;
        ULONGLONG now = GetTickCount64();
        if (preview_ended) next = 0;
        if (InterlockedExchange(&g_placed_reset, 0)) {
            known = 0;
            next = 0;
            warm_snapshot = NULL;
            sh_modserve_cancel_mesh();
        }
        InterlockedExchange(&g_edit_waits, 0);      /* the editor's map is read now: no edit waits */
        /* A revision hint can warm bytes, but never advance the listing.
         * Read live names again at the normal deadline, even on a hit. */
        if (known && now < next && e->placement_revision && e->placed_names && sh_modserve_active()) {
            unsigned long revision = 0;
            const void *snapshot = e->placement_revision(&revision);
            if (snapshot && (snapshot != last_snapshot || revision != last_revision) &&
                (snapshot != warm_snapshot || revision != warm_revision)) {
                sh_modscope_names warm = {0};
                warm_snapshot = snapshot;
                warm_revision = revision;
                if (e->placed_names(sh_modscope_names_add, &warm) >= 0 && !warm.oom)
                    sh_modserve_prepare_mesh((const char *const *)warm.items, warm.count);
                sh_modscope_names_free(&warm);
            }
        }
        /* With no mod installed nothing serves yet, and a placed DOOM name the campaign holds is still content
         * to list (its stock unit), so the poll runs whenever that step is bound. */
        if (e->placed_names && (sh_modserve_active() || sh_modmanifest_stock_bound()) && (now >= next || g_saved_listing)) {
            int saved = InterlockedExchange(&g_saved_listing, 0);
            ms_placements placed = {0};
            sh_modscope_names *nm = &placed.names;
            int r;
            unsigned long revision = 0;
            const void *snapshot = e->placement_revision ? e->placement_revision(&revision) : NULL;
            next = now + 1000;
            if (!saved && known && snapshot && snapshot == last_snapshot && revision == last_revision) return 1;
            size_t own = 0;
            r = ms_live_names(ms_placement_name, ms_history_name, &placed, nm, &own);
            if (r >= 0 && !nm->oom) {
                if (saved || placed.unique != (known ? last : 0)) {
                    int changed = sh_modserve_scope_enabled() ? ms_listing_placed(nm, own) : 0;
                    if (changed < 0) {
                        if (saved) InterlockedExchange(&g_saved_listing, 1);
                        sh_modscope_names_free(nm);
                        return 1;
                    }
                    /* A listed build may still be waiting for activation. */
                    int work = sh_modserve_placement_begin((const char *const *)nm->items, own);
                    __try {
                        if (changed > 0 || work || (changed == 0 && e->activation_owed && e->activation_owed()))
                            ms_scope_activate("editor placement");
                    } __finally {
                        sh_modserve_placement_end();
                        sh_modserve_cancel_mesh();
                    }
                }
                if (placed.references != (known ? last_references : 0) || placed.unique != (known ? last : 0))
                    InterlockedIncrement(&g_gen);
                last_references = placed.references;
                last_snapshot = snapshot;
                last_revision = revision;
                warm_snapshot = snapshot;
                warm_revision = revision;
                last = placed.unique;
                known = 1;
            } else if (saved) InterlockedExchange(&g_saved_listing, 1);
            sh_modscope_names_free(nm);
        }
    }
    return 1;
}
