/* Generic events, declarations, SnapMap signals and map-scoped console operations. */
#ifndef SH_SCRIPT_API_GAME_H
#define SH_SCRIPT_API_GAME_H

#include "script_api_common.h"

typedef struct sh_script_game_ops {
    /* The name of a decl; NULL when unreadable. */
    const char *(*decl_name)(void *decl);
    /* A SnapMap event's number from its key (lower case, without snap_event_), -1 when the game has none. */
    int (*signal_number)(const char *event);
    /* Fire it on the entity; 1 when the game ran it. */
    int (*signal_fire)(void *ent, int number, void *activator);
    /* A cvar's value as text (malloc'd, any length), or NULL when the game has no such cvar. */
    char *(*cvar_get)(const char *name);
    /* Set it: 1 set, 0 no such cvar, -1 it cannot be changed while the game runs, -2 the game refused. */
    int (*cvar_set)(const char *name, const char *value);
    /* The decl of that type and full name, NULL when the game has none. */
    void *(*decl)(const char *type, const char *name);
    /* The class that describes decls of that type, NULL when the game describes none. */
    const char *(*decl_class)(const char *type);
    /* The game persists this cvar in either of its configuration files. */
    int (*cvar_archived)(const char *name); /* 1 saved, 0 session only, -1 unknown */
    /* Keep the outstanding cvar restores where the next start finds them,
     * or forget them (NULL: none outstanding). */
    int (*cvar_journal)(const char *json);
    int (*map_setting)(const char *salt, const char *key);
    void *(*create)(const char *type, const char *name, const char *text);
    int (*add_command)(const char *name, const char *help);
    int (*run_command)(const char *text);
    void (*print)(const char *line);
    /* Visit loaded names with the resource list locked. Stop on a zero
     * return. The visitor must copy borrowed names and must not call Lua. */
    int (*each_decl)(const char *type, int (*visit)(void *context, const char *name), void *context);
} sh_script_game_ops;

int sh_script_decl_created(const void *decl);
void sh_script_command_dispatch(int argc, const char *const *argv);
int sh_script_bound_call(lua_State *L, const sh_api_binding *b);

/* The engine's operations, or a test's (NULL turns the calls off). */
void sh_script_api_game_set(const sh_script_game_ops *ops);

/* Register the calls (once). */
void sh_script_api_game_register(void);

/* Restore archived cvars that still hold the value a map set before quitting. */
int sh_script_game_cvar_recover(const char *journal);

/* Map-scoped rollback for idTarget_Cvar and idTarget_Command CVar mutations. */
char *sh_script_game_cvar_read(const char *name);
int   sh_script_game_target_cvar_note(const char *name, const char *before, const char *after);
int   sh_script_game_target_cvars_running(void);
void  sh_script_game_map_cvars_end(void);

#ifndef SH_SCRIPT_PURE
/* Once per process, on the main thread after the game read its settings (the frame poll): recover from the journal
 * a quit or crash left, then forget it. */
void sh_script_game_cvar_recover_poll(void);
#endif
int sh_script_game_requirement_allowed(const char *name, const char *value);

/* The SnapMap event number of `key` (lower case, without snap_event_), -1 when the game has none, -2 when SnapMap's
 * events cannot be reached. */
char *sh_script_signal_key(const char *name);
int sh_script_game_signal_number(const char *key);
/* Fires event `number` on `ent` with `activator` (may be NULL): 1 when it ran. */
int sh_script_game_signal_fire(void *ent, int number, void *activator);
/* 1 when the map's setting `key` is on for the mod with `salt`, 0 when off; -1 when map settings cannot be reached. */
int sh_script_game_map_setting(const char *salt, const char *key);

/* The detour's report, and a test's: `ent` fired SnapMap event `number`. */
void sh_script_game_signal_seen(void *ent, const char *event, void *activator);

#ifndef SH_SCRIPT_PURE
/* Bind to the game (after the script API and the Script node resolved). */
int sh_script_api_game_install(const sig_result *results, size_t count, const uint8_t *module_base);
#endif

#endif
