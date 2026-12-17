/* modui.h -- the WebView Mods tab's presentation and action adapter (the `mods` interface slot): one JSON
 * document (payload v4, docs/webview-ui.md) of the store's mod rows and the open map's manifest rows, plus the
 * tab's actions and the `sh_mods` console verbs. Non-UI runtime lifecycle (hub launch state machine, map-scope
 * hooks, Play-view narrowing, main-thread polling, scripted-maps policy) lives in modscope.h. */
#ifndef SNAPMAP_PLUS_MODUI_H
#define SNAPMAP_PLUS_MODUI_H

#include <stddef.h>
#include "modscope.h"

#ifdef __cplusplus
extern "C" {
#endif

struct sh_iface;
struct sh_mods_call;

typedef sh_modscope_line_fn     sh_modui_line_fn;
typedef sh_modscope_name_fn     sh_modui_name_fn;
typedef sh_modscope_script_info sh_modui_script_info;
typedef sh_modscope_engine      sh_modui_engine;
typedef sh_modscope_map_info    sh_modui_map_info;
typedef sh_modscope_view_fn     sh_modui_view_fn;

#define SH_MODUI_SCRIPT_NONE        SH_MODSCOPE_SCRIPT_NONE
#define SH_MODUI_SCRIPT_RUNNING     SH_MODSCOPE_SCRIPT_RUNNING
#define SH_MODUI_SCRIPT_STOPPED     SH_MODSCOPE_SCRIPT_STOPPED
#define SH_MODUI_SCRIPT_ENDED       SH_MODSCOPE_SCRIPT_ENDED
#define SH_MODUI_SCRIPT_WAITING     SH_MODSCOPE_SCRIPT_WAITING

#define SH_MODUI_SCRIPTS_OFF        SH_MODSCOPE_SCRIPTS_OFF
#define SH_MODUI_SCRIPTS_OFF_PREFAB SH_MODSCOPE_SCRIPTS_OFF_PREFAB

/* Attach the Mods tab's tick, action, command and doctor handlers to modscope (called by iface_engine.c and
 * sh_modui_bind). Idempotent. */
void sh_modui_attach(void);

/* Bind the engine operations via sh_modscope_bind and attach the Mods tab's handlers. */
void sh_modui_bind(const sh_modui_engine *engine);

/* The Workshop's Mods tab requests (modworkshop.h sh_ws_ui), bound at install; without it they are refused. */
typedef int (*sh_modui_workshop_fn)(int kind, const char *arg, char **message, char **members, int *changed);
void sh_modui_set_workshop(sh_modui_workshop_fn fn);
/* Refresh's game part now (the rescan, then the refresh), for a Workshop swap at a safe point. Main thread: the
 * mods in use, -1 off it or when the folder cannot be read. */
int  sh_modui_refresh_now(void);
/* Safe-point callback for sh_ws_poll. Builds the index on a background
 * lane and commits it on a later safe frame. */
int  sh_modui_workshop_poll(void);

/* Build the document into the shared buffer. Returns its length, or -1 when
 * refused (off the main thread) or out of memory. */
int  sh_modui_list(void);

/* Run one action (SH_MODS_ACT_*), keeping its result document {"action","ok","message",...} in the shared buffer.
 * `arg` is a folder for INSTALL (absolute; several separated by newlines) or a row's key (its folder name under
 * mods\) for UNINSTALL and the map actions. File actions may run off the main thread; their result carries
 * "apply": true until SH_MODS_ACT_APPLY finishes it. The WebView uses the slot's capture callback for these
 * steps and for Uninstall's initial native edit. Returns the result length, or -1 when refused first. */
int  sh_modui_run(int action, const char *arg);

/* The console verbs sharing the tab's dry runs and actions (argv[0] is the verb; lines start "MODS: "):
 *   map                         the open map: details, then each mod it uses
 *   map add "<mod>"             use the mod in the whole open map (its row names the map root)
 *   map remove "<mod>" [--yes]  the dry run; with --yes it is performed
 *   uninstall "<mod>" [--yes]   the dry run; with --yes it is performed
 * Returns 1 when the verb was handled, 0 for another verb, -1 off the main thread. */
int  sh_modui_command(int argc, const char *const *argv, sh_modui_line_fn line, void *context);

/* `sh_mods doctor [verify]`: every mod folder with its state and its plain cause, conflicts with their winners,
 * the game files mods replace, and with `verify` a check of every mod's files. Each line starts "MODS: doctor:".
 * Returns 1, or -1 off the main thread or out of memory. */
int  sh_modui_doctor(int verify, sh_modui_line_fn line, void *context);

/* Copy the shared buffer. Returns 1 copied, -1 when out is NULL or too small
 * (*needed set), 0 when nothing has been built. */
int  sh_modui_fetch(char *out, int out_cap, int *needed, unsigned *generation);

/* The script log op (SH_MODS_SCRIPTS), any thread, read only: copies into out {"mods":[{"salt","status","stop",
 * "lines"}],"salt","total","full","log":[...]}, the log being `salt`'s last SH_MODUI_SCRIPT_TAIL lines (all with
 * the SH_MODS_SCRIPTS_FULL prefix). Returns 1 copied, -1 when out is NULL or too small (*needed set), 0 when out of
 * memory; it never touches the shared buffer. */
#define SH_MODUI_SCRIPT_TAIL  1000
int  sh_modui_scripts(const char *salt, char *out, int out_cap, int *needed);

/* The interface slot body (see snapmap_plus_iface.h, `mods`). */
int  sh_modui_slot(struct sh_iface *self, struct sh_mods_call *call);

/* Compatibility aliases for modscope.h entry points used by existing Mods-tab tests. */
#define sh_modui_poll_due             sh_modscope_poll_due
#define sh_modui_poll_main            sh_modscope_poll_main
#define sh_modui_placed_names         sh_modscope_placed_names
#define sh_modui_scope_launch         sh_modscope_launch
#define sh_modui_scope_launch_refused sh_modscope_launch_refused
#define sh_modui_editor_shows_map     sh_modscope_editor_shows_map
#define sh_modui_game_busy            sh_modscope_game_busy
#define sh_modui_generation           sh_modscope_generation
#define sh_modui_note_changed         sh_modscope_note_changed
#define sh_modui_set_key              sh_modscope_set_key
#define sh_modui_set_view_source      sh_modscope_set_view_source
#define sh_modui_scope_refresh        sh_modscope_refresh
#define sh_modui_prefab_finished      sh_modscope_prefab_finished
#define sh_modui_scripted_maps_allowed sh_modscope_scripted_maps_allowed

#ifdef SH_MODUI_TESTING
#define sh_modui_test_launch_state    sh_modscope_test_launch_state
/* Wait for the current catalog's tree notification without refreshing the catalog. */
int sh_modui_test_wait_for_change(unsigned timeout_ms);
/* The Mods tab's sentence for a build or store cause (malloc'd; NULL for none). */
char *sh_modui_test_plain_cause(const char *cause);
struct sh_modserve_diff;
char *sh_modui_test_workshop_sentence(const struct sh_modserve_refresh *rf,
                                       const struct sh_modserve_diff *diff, int editor);
#endif

#ifdef __cplusplus
}
#endif

#endif /* SNAPMAP_PLUS_MODUI_H */
