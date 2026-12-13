/* modscope.h -- non-UI mod runtime lifecycle: engine callback binding, the 6-state hub launch state machine,
 * map-scope lifecycle hooks (load, save, Play, rescan, editor exit), Play-view narrowing, main-thread polling,
 * scripted-maps policy, and shared change-generation counter.
 *
 * Non-UI backend modules depend on this header (never modui.h). The WebView Mods tab adapter (modui.c) sits
 * above modscope and registers its UI tick/action/command/doctor hooks downward via sh_modscope_set_*_hooks. */
#ifndef SNAPMAP_PLUS_MODSCOPE_H
#define SNAPMAP_PLUS_MODSCOPE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

struct sh_modserve_refresh;
struct sh_modmanifest_row;
struct sh_mb_bundle;
struct sh_unit_reason;

/* One console line (no newline). */
typedef void (*sh_modscope_line_fn)(void *context, const char *line);

/* Called once per placed name the open map holds (duplicates allowed). */
typedef void (*sh_modscope_name_fn)(void *context, const char *name);

/* A mod's scripts in the current or last Play (script_runtime.h sh_script_mod_info_get). */
#define SH_MODSCOPE_SCRIPT_NONE     0   /* no Play has run them yet */
#define SH_MODSCOPE_SCRIPT_RUNNING  1
#define SH_MODSCOPE_SCRIPT_STOPPED  2   /* stopped by an error: `stop` is the line */
#define SH_MODSCOPE_SCRIPT_ENDED    3   /* the last Play ended with them running */
#define SH_MODSCOPE_SCRIPT_WAITING  4   /* prepared for this map, waiting for Play */
typedef struct sh_modscope_script_info {
    int  status;          /* SH_MODSCOPE_SCRIPT_* */
    int  lines;           /* lines in its log */
    char *stop;           /* the stop line while status is STOPPED (malloc'd, whole; the reader frees it), else NULL */
} sh_modscope_script_info;

typedef struct sh_modscope_map_info {
    char local_id[64];     /* the saved-map id, "" before the first save */
    char cloud_id[64];     /* its cloud-saved item id, "" when none */
    int  tagged;           /* the search tag "mods": 1, 0, or -1 unknown */
    /* The rawmap file the open map was opened from while no save has named it (sh_rawmap_open_unsaved), else "";
     * the edit's ids then name the saved map the reload borrowed, not the open map's. */
    char opened_from[260];
} sh_modscope_map_info;

/* Game-lobby state read by modscope (sh_modlobby_scope_state in the product). */
#define SH_MODSCOPE_LOBBY_UNKNOWN    (-1)  /* unbound or unreadable */
#define SH_MODSCOPE_LOBBY_NONE         0   /* settled outside any game lobby or match */
#define SH_MODSCOPE_LOBBY_ACTIVE       1   /* inside a game lobby (host or peer) or its match */
#define SH_MODSCOPE_LOBBY_TRANSITION   2   /* connecting, searching, or session-busy transition */

/* Engine operations, bound by iface_engine.c and by fakes in tests. A NULL member takes the product default where
 * there is one (rescan, palette rebuild, stock reader; none in a SH_MODSCOPE_PURE / SH_MODUI_PURE build), else
 * the matching operation is omitted or refused. */
typedef struct sh_modscope_engine {
    int (*on_main_thread)(void);        /* 1 main, 0 other, negative unknown */
    /* Emit every committed name of the open editor map (module names, entity inherits and their decl text's string values).
     * Returns the entities read, or -1 when no editor map is open. Main thread only. */
    int (*placed_names)(sh_modscope_name_fn emit, void *context);
    /* Emit the names only the open map's undo and redo history holds (editor_placed_names.h
     * sh_editor_history_names). The live listing declares the DOOM names among them with the placed names; a
     * save, a publish and the Mods tab read the placed names alone. Main thread only. */
    int (*history_names)(sh_modscope_name_fn emit, void *context);
    /* Current committed snapshot and edit revision, or NULL when native edit notifications are unavailable. */
    const void *(*placement_revision)(unsigned long *revision);
    int (*rescan)(void);                /* sh_modserve_index_rescan */
    /* Propagate the rescan's changes into the running game (sh_modserve_refresh_after_rescan): 0 nothing changed,
     * 1 applied, 2 deferred. Main thread, after rescan. */
    int (*refresh)(struct sh_modserve_refresh *out);
    int (*palette_rebuild)(void);       /* modserve_palette_rebuild_requested: 1 ran, 0 refused */
    /* An installed game resource: 1 present, 0 absent, -1 reader unavailable. */
    int (*stock_exists)(const char *request);
    /* The open editor map serialized as a save would, in a process-heap buffer the caller frees with HeapFree.
     * 1 with *out, 0 no editor map, -1 failed. Main thread only. */
    int (*map_json)(char **out, size_t *len);
    /* The open map's saved-map ids and search tag (what the next local save writes). 1 when a map is open;
     * tagged is 1, 0, or -1 unknown. Main thread only. */
    int (*map_info)(sh_modscope_map_info *out);
    /* Delete editor entities (uniqueIds) through DOOM's own Delete Selection in one undo step
     * (sh_editor_delete_batch); returns SH_EDITOR_DELETE_* (1 dispatched). Main thread only. */
    int (*delete_entities)(const int *ids, int count);
    /* Remove `tag` from the open map's tags. 1 removed, 0 absent, -1 failed. */
    int (*remove_tag)(const char *tag);
    /* 1 with the cause when the game cannot take a change (Play is running, a map is loading), else 0. */
    int (*busy)(char *cause, size_t cap);
    /* The editor toast with a title and literal text; nothing outside the editor. */
    void (*toast)(const char *title, const char *text);
    /* One line in the game console (no newline). */
    void (*print)(const char *line);
    /* Bring a map-scope change into the running game (sh_modserve_scope_apply): 1 applied, 0 nothing pending,
     * -1 refused. Main thread. */
    int (*scope_apply)(const char *phase);
    /* The same for a declared set the author changed (map add, upgrade): the declared builds' decls are registered
     * first, as a map load does (sh_modserve_scope_activate). Unbound: scope_apply. */
    int (*scope_activate)(const char *phase);
    /* 1 when a listed build has had no activation (sh_modserve_scope_activation_owed). Unbound: never. */
    int (*activation_owed)(void);
    /* Asked when the editor screen is down (map_info 0): 1 the editor has left the map (no editor state runs),
     * 0 a menu screen is over the open map (the Start menu's Settings), -1 unknown. The map scope's exit waits for
     * 1 (or -1, or no op bound). Main thread. */
    int (*map_left)(void);
    /* Empty the open map's undo and redo history to the current state (sh_editor_undo_clear). probe 1: 1 possible,
     * 0 no editor map, -1 unavailable; probe 0: 1 cleared, 0 no editor map, -1 failed. Main thread. */
    int (*clear_undo)(int probe);
    /* Mark the open map modified as a placed entity does: one undo step named `label` through the editor's own
     * commit (sh_editor_mark_modified). 1 marked, 0 no editor map, -1 unavailable. Main thread. */
    int (*mark_modified)(const char *label);
    /* 1 while a native editor action has not committed yet (sh_editor_delete_native_pending): the Uninstall's undo
     * clear waits for the delete's own commit. */
    int (*undo_pending)(void);
    /* A hub launch's pre-load pass (sh_modserve_launch_preload), called once per launch by sh_modscope_launch
     * while the game is still at the hub. Unbound: nothing. */
    int (*launch_preload)(const char *why);
    /* Mod scripts (script_runtime.h; none in a pure build). Any thread. script_info: 1 with *out when `salt` has
     * scripts in the current or last Play, else 0. script_log: each line of `salt`'s log, oldest first; returns the
     * count. script_mods: each salt with a log or a state, once; returns the count. */
    int (*script_info)(const char *salt, sh_modscope_script_info *out);
    int (*script_log)(const char *salt, sh_modscope_line_fn fn, void *context);
    int (*script_mods)(sh_modscope_name_fn fn, void *context);
    /* The sound banks whose file changed after the game loaded them (sh_modsound_restart_banks): fn(context, bank
     * file name, owner salt) once each; returns the count. Any thread. */
    int (*restart_banks)(void (*fn)(void *context, const char *bank, const char *owner), void *context);
    void (*finish_prefab_actors)(const char *json, size_t len);
    /* The game lobby's state (SH_MODSCOPE_LOBBY_*; sh_modlobby_scope_state in the product). Unbound: UNKNOWN.
     * Main thread. */
    int (*lobby_state)(void);
    int (*lobby_replay)(void);   /* the active lobby still owns this published map and revision */
    /* DOOM's own text for a "#str_..." tag in the game's language (sh_strids_label): an owned copy the caller
     * frees, or NULL when the game's string table has no such tag. Unbound: NULL. Any thread. */
    char *(*label)(const char *tag);
} sh_modscope_engine;

/* Case-insensitive deduplicated name set shared by modscope and modui. */
typedef struct sh_modscope_names {
    char **items;
    size_t count, cap;
    unsigned *slots;          /* open addressing: index + 1, 0 empty */
    size_t mask;
    int oom;
} sh_modscope_names;

unsigned sh_modscope_hash_ci(const char *s);
void     sh_modscope_names_add(void *context, const char *name);
void     sh_modscope_names_free(sh_modscope_names *n);

/* Bind the engine operations and wire the manifest/serving scope hooks. NULL binds only product defaults. */
void sh_modscope_bind(const sh_modscope_engine *engine);
const sh_modscope_engine *sh_modscope_engine_get(void);
int  sh_modscope_on_main(void);
int  sh_modscope_busy(char *cause, size_t cap);
void sh_modscope_mark_modified(const char *label);

/* Bumped by every scope transition, store change, or UI action that changes the Mods tab document. Any thread. */
unsigned sh_modscope_generation(void);
void     sh_modscope_note_changed(void);
/* The open map's turn: bumped when a map is loaded and when the scope closes the map it held, so two documents with
 * one value describe the same opening of the same map (the Mods tab drops a notice about the map before). Any thread. */
unsigned sh_modscope_map_session(void);

/* The main-thread tick after each native frame: sh_modscope_poll_due is cheap (0 when nothing is owed or under
 * 250 ms since the last map-scope tick; every frame while an urgent UI tick is owed). When it returns 1 the
 * caller runs sh_modscope_poll_main inside the process heap scope its main-thread calls use. */
int  sh_modscope_poll_due(void);
int  sh_modscope_poll_main(void *context);
void sh_modscope_poll_now(void);

/* The names the open editor map places now (live, not its last save): *names malloc'd, each freed with free(), as
 * sh_modmanifest_names_free does. The count, -1 outside the editor or on failure. Main thread. */
int  sh_modscope_placed_names(char ***names, size_t *count);
/* The names the open map's live listing is made from: the placed names, then the DOOM names its undo and redo
 * history holds. Same contract as sh_modscope_placed_names. */
int  sh_modscope_live_names(char ***names, size_t *count);

/* A hub launch (a My Maps play, a published launch) passed its gate: the map scope declares exactly the launched
 * map's rows in Play, including between matches while the lobby holds that revision.
 * Main thread. Returns the builds whose serving changed. */
int  sh_modscope_launch(const char *why);

/* A hub launch the published-map gate refused: nothing was launched, so its parse's rows are not declared. A
 * map still showing in the editor gets its rows back (sh_modmanifest_current_restore_previous); elsewhere the
 * current manifest is closed. The serving mode returns to EDITOR. Main thread. Returns the bundles whose serving
 * changed. */
int  sh_modscope_launch_refused(const char *why);
/* At idle, withdraw an aborted launch or check the destination of a normally ended match. */
void sh_modscope_map_cancel(int aborting);

/* 1 from a hub launch's gate until the tick clears it once its Play has run and ended (launched, loading, playing or
 * running): the Play running now, if any, is that launch's. Any thread. */
int  sh_modscope_launch_active(void);

/* What the tick reads: 1 while the editor shows a map (map_info), 0 not, -1 unbound; and 1 while the game is
 * busy (a map loads or Play runs), else 0. Main thread. */
int  sh_modscope_editor_shows_map(void);
int  sh_modscope_game_busy(void);

/* Refresh the listing and register its current declarations and palette rows before a prefab is placed.
 * Main thread: 1 if the listing changed, 0 if it stayed the same, -1 off the main thread. */
int  sh_modscope_refresh(const char *why);
void sh_modscope_prefab_finished(void);

/* Immediate scope application helpers used by modui actions (map remove, map add, update, choose). Main thread. */
int  sh_modscope_apply(const char *phase);
int  sh_modscope_now(const char *phase);
int  sh_modscope_now_declared(const char *phase);
int  sh_modscope_apply_current(const char *phase);
int  sh_modscope_row_served_by(const struct sh_modmanifest_row *row, char *out, size_t cap);

/* Where a Play entry finds the view of a local row (modserve.h sh_modserve_view): the product binds
 * sh_modpin_row_view (modpin.h). Unbound, a local row serves its whole folder in Play as it does in the editor. */
typedef int (*sh_modscope_view_fn)(const struct sh_modmanifest_row *row, const char *build, char ***off,
                                   size_t *count, char **why);
void sh_modscope_set_view_source(sh_modscope_view_fn source, void (*release)(char **off, size_t count));
/* Where every listing of an open map finds the rule view of a local row (modserve.h sh_modserve_view rule_off): the
 * product binds sh_modpin_row_rule_view (modpin.h), released as the view source releases. Unbound, a local row serves
 * its rule content whether the map turns its rules on or not. */
void sh_modscope_set_rule_view_source(sh_modscope_view_fn source);

/* Where the Files view finds why each file of a mod travels with a map (modunit.h sh_unit_reasons): the product
 * binds sh_unit_reasons and sh_unit_reasons_free. Unbound, the view says nothing of it. */
typedef int (*sh_modscope_reasons_fn)(const struct sh_mb_bundle *bundle, const char *folder,
                                      struct sh_unit_reason **out, char **why);
void sh_modscope_set_reason_source(sh_modscope_reasons_fn source,
                                   void (*release)(struct sh_unit_reason *reasons, size_t count));
void sh_modscope_get_reason_source(sh_modscope_reasons_fn *source,
                                   void (**release)(struct sh_unit_reason *reasons, size_t count));
/* Where the Mods tab finds a mod's map rules (modunit.h sh_unit_rules): the product binds sh_unit_rules and
 * sh_unit_rules_free. Unbound, the tab shows no rule. */
struct sh_unit_rule;
typedef int (*sh_modscope_rules_fn)(const struct sh_mb_bundle *bundle, const char *folder, struct sh_unit_rule **out,
                                    size_t *count, char **why);
void sh_modscope_set_rules_source(sh_modscope_rules_fn source, void (*release)(struct sh_unit_rule *rules, size_t count));
void sh_modscope_get_rules_source(sh_modscope_rules_fn *source, void (**release)(struct sh_unit_rule *rules, size_t count));

/* The publishing key's Settings requests (SH_MODS_ACT_KEY) and its state in the list document ("publishingKey"),
 * modclaim.h modclaim_key_action and modclaim_key_status_json: each answer malloc'd. Unbound, neither is offered. */
void sh_modscope_set_key(char *(*action)(const char *arg), char *(*status)(void));
void sh_modscope_get_key(char *(**action)(const char *arg), char *(**status)(void));

/* Downward hooks registered by modui.c so modscope ticks pending UI deletes/undo clears and backend callers
 * (modcmd, prefab_mods) can invoke map actions and console verbs without depending on modui.h. */
typedef struct sh_modscope_tick_hooks {
    int  (*urgent)(void);
    void (*on_map_left)(void);
    void (*on_editor_tick)(void);
} sh_modscope_tick_hooks;

void sh_modscope_set_tick_hooks(const sh_modscope_tick_hooks *hooks);

typedef struct sh_modscope_ui_hooks {
    int (*run)(int action, const char *arg);
    int (*command)(int argc, const char *const *argv, sh_modscope_line_fn line, void *context);
    int (*doctor)(int verify, sh_modscope_line_fn line, void *context);
} sh_modscope_ui_hooks;

void sh_modscope_set_ui_hooks(const sh_modscope_ui_hooks *hooks);
int  sh_modscope_run_action(int action, const char *arg);
int  sh_modscope_command(int argc, const char *const *argv, sh_modscope_line_fn line, void *context);
int  sh_modscope_doctor(int verify, sh_modscope_line_fn line, void *context);

/* The player's setting "mods.scripted_maps" (on by default): while sh_modscope_scripted_maps_allowed() is 0, a map
 * whose served content carries scripts is not played, and a rawmap or prefab ZIP import whose mods carry scripts
 * is refused and installs nothing, both with SH_MODSCOPE_SCRIPTS_OFF. */
#define SH_MODSCOPE_SCRIPTS_OFF \
    "This map's mods include scripts, which you turned off. To play it, turn on " \
    "\"Play Maps Whose Mods Include Scripts\" in the Settings menu of the Snapmap+ window."
/* The same refusal of a prefab's .zip import whose content carries scripts. */
#define SH_MODSCOPE_SCRIPTS_OFF_PREFAB \
    "This prefab's mods include scripts, which you turned off. To use it, turn on " \
    "\"Play Maps Whose Mods Include Scripts\" in the Settings menu of the Snapmap+ window."
int  sh_modscope_scripted_maps_allowed(void);

#if defined(SH_MODSCOPE_TESTING) || defined(SH_MODUI_TESTING)
/* The hub launch state machine: "none", "launched", "loading", "playing", "running" or "ended". */
const char *sh_modscope_test_launch_state(void);
/* 1 when the current hub launch has been observed inside a game lobby. */
int sh_modscope_test_launch_lobby(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* SNAPMAP_PLUS_MODSCOPE_H */
