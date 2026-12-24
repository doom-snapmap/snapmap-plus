/* script_runtime.h -- one sandboxed Lua 5.4 state per scripted mod per map. The serving layer supplies
 * scripts\*.lua entry files and scripts\lib\*.lua libraries. Solo and host scripts run in the server realm.
 * A joiner with scripts enabled runs the client presentation realm with its own API and hook permissions. */
/* sh_script_map_open prepares the mods at the Play gate. The first tick runs their entry files in byte-wise
 * name order, then on.map_start. Synchronous hooks can enter Lua between ticks on the main game thread.
 * Workers post notifications to the mod's queue (script_queue.h) for delivery on a later tick. */
/* The sandbox (script_lib_base.c) offers base (no dofile, loadfile, load, require, collectgarbage except "count"),
 * string (no dump), table, math (no randomseed), utf8 and coroutine; no io, os, debug or package. Chunks load as
 * text only, and require(name) loads scripts\lib\<name>.lua of the same mod once. */
/* Bounds. A mod's Lua state may hold at most SH_SCRIPT_MEM_LIMIT bytes: an allocation past it fails, Lua collects
 * and retries once, and a second failure stops the mod (ran out of memory). A single delivery still running after
 * SH_SCRIPT_WALL_MS of wall time is stopped; pcall, xpcall and coroutine.resume and close cannot catch either stop.
 * The clock is read every SH_SCRIPT_HOOK_STRIDE VM instructions, every 1024 pattern steps, and before library calls
 * the hook cannot see (sorting, table moves). A frame delivers each mod's queue in at most SH_SCRIPT_PASSES passes;
 * later records wait for the next frame. Each mod's script time per frame is measured (sh_script_mod_info), not
 * limited. Work, timers, files, log lines and script size have no limits of their own. */
/* Any error, the wall-clock stop, running out of memory or a refused call stops that mod's scripts for the rest of
 * the map (state closed, bindings withdrawn, queue refused) and writes one line:
 *   Script stopped: <mod name>, scripts\<file>.lua line <n>: <what>. <what to do>.
 * That line, prints and warnings form the mod's script log, kept until its next map start. Other mods keep running. */
/* The main game thread owns Lua execution, including sh_script_hook_dispatch. A reentrant map end waits
 * for the running call and a nested tick is skipped. sh_script_binds, sh_script_entity_owner and log queries
 * are any-thread. SH_SCRIPT_PURE builds without the backend log. */
#ifndef SH_SCRIPT_RUNTIME_H
#define SH_SCRIPT_RUNTIME_H

#include <stddef.h>
#include <stdint.h>

#include "../../third_party/lua/lua.h"
#include "script_queue.h"     /* the records hooks post: SH_SCRIPT_EV_*, sh_script_queue_post */
#include "script_handles.h"   /* entity handles: sh_script_handle */
#include "script_api_table.gen.h"   /* the API table's handle kinds, namespaces and hooks */

#ifdef __cplusplus
extern "C" {
#endif

/* Entry scripts all declare api = 1. */
#define SH_SCRIPT_API_VERSION   1
#define SH_SCRIPT_SALT_CAP      16

#define SH_SCRIPT_HOOK_STRIDE   1000       /* VM instructions between clock reads */
#define SH_SCRIPT_WALL_MS       5000       /* wall time one delivery may run before it is stopped */
#define SH_SCRIPT_MEM_LIMIT     ((size_t)64u << 20)   /* bytes one mod's Lua state may hold (64 MiB) */
#define SH_SCRIPT_PASSES        4          /* queue passes per tick; later records wait for the next frame */
#define SH_SCRIPT_CONSOLE_LINES 64         /* lines per mod per frame mirrored to the console; the log keeps all */

/* ------------------------------------------------------------ file access */

/* How the runtime reads a mod's scripts, supplied by the serving layer; relpath is relative to
 * mods/<salt>/scripts/, '/'-separated ("door.lua", "lib/fsm.lua"). Called only from sh_script_map_start and require.
 *   list: calls fn once per file the build of `salt` carries; returns the count, or -1 when unreadable.
 *   read: 1 with the bytes in *text (released with release), 0 when there is no such file, -1 when unreadable. */
typedef void (*sh_script_file_fn)(void *fn_context, const char *relpath);
typedef struct sh_script_source {
    void *context;
    int  (*list)(void *context, const char *salt, sh_script_file_fn fn, void *fn_context);
    int  (*read)(void *context, const char *salt, const char *relpath, char **text, size_t *len);
    void (*release)(void *context, char *text);
    /* Relative to the package root. Same ownership as read, never a host path. */
    int  (*read_data)(void *context, const char *salt, const char *path, char **bytes, size_t *len);
} sh_script_source;

/* Machine-local presentation services. A label is an owned copy, or NULL for a missing key. */
void sh_script_set_platform(const char *renderer, const char *build, const char *(*language)(void),
                            char *(*label)(const char *key));

/* --------------------------------------------------------------- the map */

typedef struct sh_script_mod_desc {
    const char *salt;        /* the mod's identity, mods/<salt>/ */
    const char *name;        /* the author's display name, for the log and the stop line */
} sh_script_mod_desc;

/* Prepare scripts for a map: end the last map's scripts (with end handlers), empty the hooks' mod table and the
 * handle table, then register each mod with an entry file via sh_script_hooks_mod_add. No script code runs;
 * `seed` seeds math.random. Returns the mods prepared. Main thread. */
int sh_script_map_prepare(const sh_script_mod_desc *mods, int n, const sh_script_source *source,
                          uint64_t seed);

/* Where sh_script_map_open finds the map's mods: fill out[] (up to cap) with the served mods that carry scripts,
 * set *source and *seed, and return the count (-1 when unreadable: nothing runs). The strings live until return. */
typedef int (*sh_script_map_mods_fn)(void *context, sh_script_mod_desc *out, int cap,
                                     const sh_script_source **source, uint64_t *seed);
void sh_script_set_map_provider(sh_script_map_mods_fn fn, void *context);

/* The hooks' Play gate (script_hooks.h): prepare the mods the provider names. Returns the mods prepared, 0 when
 * none carries scripts, -1 when unreadable (logged). Main thread. */
int sh_script_map_open(void);

/* Prepare and start at once, with `now` as the game time (tests). Returns the mods whose scripts are running. */
int sh_script_map_start(const sh_script_mod_desc *mods, int n, const sh_script_source *source,
                        uint64_t seed, double now);

/* One Play frame on the main game thread in either realm; `now` and `dt` are seconds. The first frame opens each prepared mod's
 * state and runs its files and map_start; each frame delivers handle-table spawns and removals, then per mod its
 * queued records, think(self, dt), timers and coroutines, in up to SH_SCRIPT_PASSES passes. */
void sh_script_tick(double now, double dt);
/* Once after initial handle delivery and once before any mod closes. */
void sh_script_module_events(void (*ready)(void), void (*end)(int, int));
void sh_script_module_reload(int preserve);

/* The map ended: run each running mod's on.map_end handlers when run_end_handlers is 1 and the scripts had
 * started, then close every state and queue and free every timer, binding and file list. The logs stay readable;
 * called while Lua runs, it waits for the running call to return. */
void sh_script_map_close(int run_end_handlers);

/* sh_script_map_close(1). */
void sh_script_map_end(void);

/* 1 between a map start that opened at least one state and its map end. */
int sh_script_active(void);

/* 1 once the prepared mods of this map have started (the first tick). */
int sh_script_started(void);

/* Active execution realm for mod scripts: SH_API_REALM_SERVER (default, solo or co-op host)
 * or SH_API_REALM_CLIENT (co-op remote peer presentation realm). */
void sh_script_set_realm(int realm);
int  sh_script_realm(void);

/* How many other machines are in this session now (co-op peers this one talks to): the net module answers once it
 * binds the lobby (sh_script_set_remote_peers); unset (solo, a test), 0. Any thread. */
void sh_script_set_remote_peers(int (*count)(void));
int  sh_script_remote_peers(void);
/* 1 once the net module has bound the query: until then "no peers" is not known (sh_scripts realm refuses). */
int  sh_script_remote_peers_known(void);
/* Development tools require a solo host. Recheck when queued work executes. */
int  sh_script_dev_locked(void);

/* ----------------------------------------------------------- touch pairs */

/* startTouch and untouch are paired in the engine: the trigger-touch routine (VK 0x140a91ab0 / GL 0x140a90d60) records
 * a touch whatever its startTouch delivery did, then sends touch while the pair stays in contact and untouch (VK
 * 0x140a91870 / GL 0x140a91040) when it parts, and a gravity volume's untouch undoes what its startTouch applied. So
 * a startTouch a script stopped must leave no trace: the event route records the pair here and drops that pair's
 * touch and untouch until it parts; a later contact is a new startTouch. Pairs are spawn ids: the trigger is the
 * event's receiver, the toucher its first argument. Any thread. The ledger outlives a script reload (the engine's
 * records do) and is cleared when the map's entities go (sh_script_touch_reset). */
#define SH_SCRIPT_TOUCH_START   0
#define SH_SCRIPT_TOUCH_TOUCH   1
#define SH_SCRIPT_TOUCH_UNTOUCH 2
#define SH_SCRIPT_TOUCH_CAP     512

/* A startTouch was stopped: 1 when the pair is recorded (or already was); 0 when it cannot be (a spawn id is none, or
 * the ledger is full of pairs whose entities all remain), and the caller then delivers the startTouch after all. */
int  sh_script_touch_stopped(uint32_t trigger, uint32_t toucher);
/* Before delivering event `which` (SH_SCRIPT_TOUCH_*) of a pair: 1 to drop it. A recorded pair's touch is dropped, its
 * untouch is dropped and ends the record, and its startTouch (the engine lost the contact without an untouch) ends the
 * record and is delivered. 0 at once when no pair is recorded. */
int  sh_script_touch_swallow(int which, uint32_t trigger, uint32_t toucher);
/* Pairs recorded now (0 is the event route's fast path); startTouches delivered because the ledger was full. */
int  sh_script_touch_pairs(void);
int  sh_script_touch_overflows(void);
/* The map's entities are gone (a map gate, the end of Play): forget every pair. */
void sh_script_touch_reset(void);
/* The engine side: 1 while a spawn id names an entity. A full ledger first drops each pair with a gone entity (the
 * engine removed it without an untouch). Unset, none is dropped. */
void sh_script_touch_set_alive(int (*alive)(uint32_t spawn_id));

/* ---------------------------------------------------------------- events */

/* Records arrive through the mod's queue (script_queue.h), posted by the engine hooks with handle-table handles:
 *   SH_SCRIPT_EV_DAMAGE  self, other = attacker, third = inflictor, amount, text = damage decl, text2 = location
 *   SH_SCRIPT_EV_DEATH   self, other = attacker, third = inflictor, text = damage decl
 *   SH_SCRIPT_EV_ANIM    self, text = the ae_notify string; on.animation handlers get it whole, and a text
 *                        "<command>:<a>:<b>" also reaches on.frame_event(name, command, fn(self, args))
 *                        with args = { a, b } (a piece that reads as a number is a number)
 *   SH_SCRIPT_EV_INPUT   self = the Script node, other = activator, text = the node's name
 *   SH_SCRIPT_EV_PAIN    self, other = attacker, text = the pain reaction, text2 = damage decl:
 *                        on.pain(name, fn(self, reaction, damage, attacker))
 *   SH_SCRIPT_EV_SIGNAL  self fired a SnapMap event, other = activator, text = the event
 *                        (lower case, without SNAP_EVENT_): on.signal(event, fn(entity, activator)),
 *                        for any entity of the map
 *   SH_SCRIPT_EV_PROJECTILE self, other = the projectile, text = its decl, vec = origin and direction:
 *                        on.projectile(name, fn(self, p, decl, origin, dir))
 *   SH_SCRIPT_EV_WEAPON_PROJECTILE self = player, other = projectile, text = its mod-relative decl:
 *                        on.weapon_projectile(key, fn(player, projectile, decl)) for the decl's mod only
 * A damage record's vec is the hit direction. A record for an entity the mod does not drive is dropped at
 * delivery; spawns and removals are the handle table's (sh_script_handles_sweep). */

/* What the running mods bind: 1 when a running mod registered a handler for the full entityDef name, with its
 * salt in salt_out and the kinds bound (SH_SCRIPT_BIND_ bits) in *kinds. Any thread. */
#define SH_SCRIPT_BIND_SPAWN  0x01u
#define SH_SCRIPT_BIND_THINK  0x02u
#define SH_SCRIPT_BIND_REMOVE 0x04u
#define SH_SCRIPT_BIND_DAMAGE 0x08u
#define SH_SCRIPT_BIND_DEATH  0x10u
#define SH_SCRIPT_BIND_ANIM   0x20u
#define SH_SCRIPT_BIND_PAIN   0x40u
#define SH_SCRIPT_BIND_PROJECTILE 0x80u
#define SH_SCRIPT_BIND_FRAME  0x100u
#define SH_SCRIPT_BIND_SIGNAL 0x200u   /* bound as "signal:<event>" */
#define SH_SCRIPT_BIND_HIT    0x400u
#define SH_SCRIPT_BIND_WOUND  0x800u
/* Hook slot of a subscribed attacker, or -1. Only owned actors can receive outgoing hits. */
int sh_script_hit_recipient(uint32_t spawn_id, sh_script_handle *attacker);
int sh_script_wound_recipient(uint32_t spawn_id, sh_script_handle *owner);
void sh_script_set_wound_observer(int (*enable)(void));
int sh_script_binds(const char *full_name, char *salt_out, size_t cap, unsigned *kinds);

/* Read a bound actor's own served AI behavior at map start. Scan existing actors after registration. */
void sh_script_set_enemy_ops(char *(*behavior_of)(const char *salt, const char *entitydef), void (*scan)(void));
int sh_script_enemy_bindings_ready(void);
sh_script_handle sh_script_enemy_record(uint32_t spawn_id, const char *behavior, int *full);
sh_script_handle sh_script_record_actor(void *entity, uint32_t spawn_id, const char *const *mod_chain,
                                       int count, const char *(*behavior_of)(void *), int *full);

/* 1 when `handle` is an entity of a running mod (recorded in the handle table under it, not yet removed), with
 * its salt in salt_out. Any thread. */
int sh_script_entity_owner(uint64_t handle, char *salt_out, size_t cap);

/* --------------------------------------------------------------- engine */

/* Where a mod's log lines also go: the engine console, set by sh_script_api_install. Every line goes to the backend
 * log and the mod's log; the console gets the first SH_SCRIPT_CONSOLE_LINES of each mod per frame, then one line
 * saying the rest is in the log. A line is "Script (<mod>): <text>" for a print, "Script (<mod>): Warning: ..." for
 * a warning, the stop line whole for a stop, and the teardown census lines (sh_script_teardown_owner). `level` is
 * SH_SCRIPT_LINE_*. NULL for none. Lines arrive on the thread that ran the script (the game thread). */
#define SH_SCRIPT_LINE_PRINT   0
#define SH_SCRIPT_LINE_WARNING 1
#define SH_SCRIPT_LINE_STOP    2
#define SH_SCRIPT_LINE_CENSUS  3
typedef void (*sh_script_line_fn)(void *context, const char *line);
typedef void (*sh_script_console_fn)(void *context, int level, const char *line);
void sh_script_set_console(sh_script_console_fn fn, void *context);

/* ------------------------------------------------------------- API seam */

/* The script API table: one row per call a script can make, from src/sdk/api/<module>/<part>.json. tools/gen_script_api.js
 * writes each part's rows into script_api_<module>[_<part>].gen.h over that part's own static functions, and the handle
 * kinds, namespaces and hooks into script_api_table.gen.h. Nothing else registers a call. */
#define SH_SCRIPT_API_GLOBAL 1   /* a global function */
#define SH_SCRIPT_API_METHOD 2   /* a call on an entity handle of the kind `where`, or of a kind descending from it */
#define SH_SCRIPT_API_FIELD  3   /* a function of the namespace `where` */
#define SH_API_NO_UPVALUE    (-1)
typedef struct sh_script_api_row {
    const char   *name;
    lua_CFunction fn;
    unsigned char form;            /* SH_SCRIPT_API_GLOBAL, _METHOD or _FIELD */
    unsigned char where;           /* SH_API_KIND_* of a method, SH_API_NS_* of a field */
    unsigned char realm;           /* SH_API_REALM_* */
    unsigned char teardown;        /* SH_API_TEARDOWN_* */
    short         upvalue;         /* the whole number the function closes over, or SH_API_NO_UPVALUE */
    unsigned char client_callable; /* 1 when callable in SH_API_REALM_CLIENT (client/shared or opt-in server row) */
    /* Optional (zero: none). The generated rows leave these zero and the runtime reads them from the table's index
     * (SH_API_ROWS, by form, where, name); a row added from elsewhere (a test, a host) states them here. */
    const char   *returns;         /* its first return type ("" for none), for the stale rule; NULL: the row's own check */
    const sh_sig_id *needs;        /* the signatures it needs, SH_SIG_NONE-terminated, or NULL */
} sh_script_api_row;

/* Add a module's rows to every state opened afterwards. Call before sh_script_map_start, from one thread; the rows
 * must outlive the runtime, and a table added twice is added once. 0 when out of memory. */
int sh_script_api_add_rows(const sh_script_api_row *rows, size_t count);

/* One call outside the table, for a test or a host: a global, or a method every handle has. A name added twice
 * keeps the later function. 0 when the name is unusable or memory ran out. */
int sh_script_api_add(int form, const char *name, lua_CFunction fn);

/* Set every function of the namespace `ns` (SH_API_NS_*) on the table at the top of the stack: how a module
 * builds the object it hands a script (the drawing surface of on.hud_paint, a decl's methods). */
void sh_script_api_fill(lua_State *L, int ns);

/* Typed handles. An entity object looks a method up in its handle's kind: `kind_of` answers the SH_API_KIND_* of
 * a handle's entity, or -1 while the game cannot say (the entity is gone, or has no readable class); the kind is
 * then asked again at the next call and the object meanwhile has every method, each with its own check.
 * `class_of` names the entity's engine class for the sentence a call on the wrong kind raises (NULL when
 * unreadable). Unset (a test without an engine), no handle is typed. */
void sh_script_set_kind_ops(int (*kind_of)(uint64_t handle), const char *(*class_of)(uint64_t handle));

/* A function that sets up what a module keeps in every state opened after the call (the metatable of an object it
 * hands out); it runs inside the state's protected open, after the table's global functions and before its
 * namespaces. Same rules as sh_script_api_add_rows; once per function. */
typedef void (*sh_script_opener_fn)(lua_State *L);
int sh_script_api_add_opener(sh_script_opener_fn fn);

/* SnapMap events: `known` answers 1 for an event name the game has (lower case, without SNAP_EVENT_; NULL accepts
 * any); `wanted` runs when a script registers on.signal, so the engine side installs its hook then. */
void sh_script_set_signal_ops(int (*known)(const char *event, const char **why), void (*wanted)(void));
/* fsm.condition / snippet / transition / state (kind SH_FSM_*): registers the mod's state-machine class. A
 * script call; the ai module's fsm rows call it (script_api_ai_fsm.c). */
int sh_script_fsm_register_rows(void);
int sh_script_fsm_register(lua_State *L, int kind);
/* Queue a SnapMap event for every running mod that handles it: the number of
 * mods it reached. Any thread. */
int sh_script_signal_post(const char *event, sh_script_handle self, sh_script_handle activator);

/* Engine-wide named/entity-keyed hooks (short-circuit override bus): enum sh_script_hook_kind, one
 * SH_SCRIPT_HOOK_<NAME> per hook row on the engine bus (script_api_table.gen.h).
 * Each hook kind keeps an atomic subscriber count so engine detours bypass with zero cost
 * when no active mod in this map registered it; counts reset automatically on mod stop / map end. */

/* 1 when at least one running mod in the current map has a handler for `kind`. Any thread. */
int sh_script_hook_active(int kind);
/* The same check for one mod's hooks slot. Any thread. */
int sh_script_hook_subscribed(int kind, int slot);

/* Register an optional lazy-install callback invoked the first time a script adds a hook of `kind`. */
void sh_script_set_hook_wanted(int kind, void (*wanted)(void));

/* Register a callback invoked when the last handler of hook `kind` goes (removed, its entity gone, its mod closed or
 * the map ended), so the hook's site can stand down (a vslot's slots go back). On the thread that removed it: the
 * script thread, or the map's end. */
void sh_script_set_hook_idle(int kind, void (*idle)(void));

/* The engine side a hook needs before a handler can fire (a hook site, script_hook_sites.h). `place(kind)` runs
 * before each registration of a handler on hook `kind` (on.<hook>, on.add), after its arguments and options are
 * checked and before anything is registered: it places the site if it is not yet placed and returns NULL when the
 * hook can fire, or the sentence why it cannot, which the registration raises as "on.<hook>" is not available in
 * this game build: <why> (on.add names the hook the same way), so a mod never keeps a handler that would silently
 * never run. It must be cheap after the first call (a site keeps its answer). NULL (the default) asks nothing. Set
 * at install, before any map runs. */
typedef const char *(*sh_script_hook_place_fn)(int kind);
void sh_script_set_hook_place(int kind, sh_script_hook_place_fn place);

/* The map's choice of the mod that answers an exclusive hook first (the Mods tab's choices between mods): 1 with the
 * chosen mod's salt for `hook`, 0 when the map chose none. With `hook` NULL it only gives, in *revision, a number
 * that changes whenever the choices do. NULL (the default): no choice. */
typedef int (*sh_script_hook_choice_fn)(const char *hook, char *salt, size_t cap, long *revision);
void sh_script_set_hook_choice(sh_script_hook_choice_fn fn);

/* Synchronously invoke the running mods' handlers for `kind`: for an exclusive hook the mod the map chose first,
 * then each mod in the order the map lists it, so every player of the map gets the same answer. The hook's compose
 * mode (SH_SCRIPT_HOOKS[kind].compose, docs/engine-api.md) says how they combine:
 *   notify     every handler runs; consume_result is not called and the dispatch returns 0;
 *   filter     consume_result applies each handler's transform to ctx (which the next handler's push_args shows)
 *              and returns 0, or returns non-zero to cancel: the handlers after it do not run;
 *   exclusive  the first handler whose consume_result returns non-zero (an answer) is the last asked.
 * `push_args(L, ctx)` pushes arguments and returns nargs.
 * Returns 1 if a handler stopped the chain (a cancel or an answer), 0 otherwise. Off-thread dispatch returns 0 without entering Lua.
 * Nested calls have a depth limit. */
typedef int (*sh_script_hook_push_fn)(lua_State *L, void *ctx);
typedef int (*sh_script_hook_result_fn)(lua_State *L, int first_ret, int nret, void *ctx);
int sh_script_hook_dispatch(int kind, sh_script_hook_push_fn push_args,
                            sh_script_hook_result_fn consume_result, void *ctx);
/* The compose rule alone: 1 when a handler whose consume_result returned `answered` stops the chain. */
int sh_script_hook_compose_stops(int compose, int answered);

/* Registration options: on.<hook>(key, fn, { priority = n, class = "...", def = "..." }).
 *   priority  a whole number from SH_SCRIPT_HOOK_PRIORITY_MIN to _MAX, default 0; an exclusive hook refuses it (the
 *             map's choice orders it).
 *   class     a kind name ("ai") or an engine class name ("idAI2"): the handler runs only for a dispatch whose subject
 *             is of that class or descends from it.
 *   def       an entityDef name: the handler runs only for a dispatch whose subject's entityDef is that one or
 *             inherits it (the name as written, or this mod's "mods/<salt>/<name>").
 * An entity as the key runs the handler only for a dispatch whose subject is that entity (and is removed with it); a
 * dispatch without a subject runs it with the entity as its first argument. A filtered registration
 * never runs for a dispatch without a subject. An unknown option key raises. */
#define SH_SCRIPT_HOOK_PRIORITY_MIN (-100)
#define SH_SCRIPT_HOOK_PRIORITY_MAX 100

/* What the dispatcher asks the engine about a dispatch's subject, an engine entity pointer. Each answers 0 when it
 * cannot read the entity; unset, class and def registrations never match and entity keys match no subject. */
typedef struct sh_script_subject_ops {
    int      (*is_a)(void *ent, const char *engine_class);   /* 1 when its class is engine_class or descends from it */
    int      (*def_is)(void *ent, const char *def);          /* 1 when its entityDef is def or inherits it */
    uint64_t (*handle_of)(void *ent);                        /* its handle when it has one (records none), else 0 */
    void    *(*entity_of)(uint64_t handle);                  /* the live or same-frame entity of a handle, else NULL */
} sh_script_subject_ops;
void sh_script_set_subject_ops(const sh_script_subject_ops *ops);

/* sh_script_hook_dispatch about one entity: `subject` (an engine entity pointer; NULL for none) is what entity-key,
 * class and def registrations are matched against. The order is: priority, highest first; within one priority, for
 * an exclusive hook the mod the map chose, then the map's mod order; within one mod, registration order.
 * sh_script_hook_dispatch(kind, ...) is sh_script_hook_dispatch_on(kind, NULL, ...). */
int sh_script_hook_dispatch_on(int kind, void *subject, sh_script_hook_push_fn push_args,
                               sh_script_hook_result_fn consume_result, void *ctx);

/* Every engine-bus registration of the running mods, for sh_scripts hooks: fn once per registration, hook by hook in
 * table order and, within a hook, in dispatch order (position counts from 1). Strings live until fn returns. Returns
 * the count. Any thread (it reads the runtime's own copy under its lock, never a Lua state). */
typedef struct sh_script_hook_reg {
    const char *mod;          /* the mod's display name */
    const char *salt;
    const char *hook;         /* the hook's name (SH_SCRIPT_HOOKS) */
    const char *key;          /* the key: the name the mod gave, or "entity <handle>" */
    int         priority;
    int         position;
    const char *class_name;   /* NULL for none */
    const char *def;          /* NULL for none */
} sh_script_hook_reg;
typedef void (*sh_script_hook_reg_fn)(void *context, const sh_script_hook_reg *reg);
int sh_script_hooks_list(sh_script_hook_reg_fn fn, void *context);

/* --------------------------------------------------------- teardown journal */

/* What a call leaves in the game for the map's end to undo is in one of the teardown classes SH_API_TEARDOWN_*
 * (script_api_table.gen.h, from schema.json; SH_API_TEARDOWN_NONE is no class). Each undoable effect is either an
 * entry in its mod's journal (sh_script_teardown_track) or kept by its class's one owner (sh_script_teardown_owner).
 * When a mod's scripts close (a stop, or the map's end) its journal is undone newest first and each owner's
 * close_mod runs for it; at the map's end, after every mod closed, each owner's close_all runs, then the census is
 * logged (backend log and console), one line per mod that ran and per class, zeros included:
 *   Script teardown left <n> <class> objects (<mod>)
 * n is the mod's entries whose undo failed plus what the class's owner still counts for it (live). Then one line per
 * class for the whole map, from each owner's census (the sum of the mods' counts for a class whose owner has none):
 *   Script teardown left <n> <class> objects (all mods)
 * <mod> is the mod's display name, as in "Script (<mod>):" lines; <class> is SH_API_TEARDOWN_NAMES. Game thread. */
typedef int (*sh_script_undo_fn)(void *object);   /* 1 when undone; 0 when it could not be (the census counts it) */

/* Record one effect of `salt`'s call: returns the entry's id (never 0), or 0 when the class or salt is not one of
 * this map's running mods or memory ran out (the caller then undoes the effect at once and refuses). */
unsigned sh_script_teardown_track(int teardown_class, const char *salt, sh_script_undo_fn undo, void *object);

/* The effect ended before teardown (the mod undid it itself, or the game did): drop the entry without undoing it.
 * 1 when it was open. */
int sh_script_teardown_done(unsigned id);

/* Entries of `teardown_class` open for `salt` (-1 for every class). */
int sh_script_teardown_open(int teardown_class, const char *salt);

/* A class's owner. Each function may be NULL. */
typedef struct sh_script_teardown_ops {
    int  (*live)(const char *salt);       /* what of salt's effects of the class remains in the game */
    int  (*census)(void);                 /* what differs from the baseline taken at map_start, every mod */
    void (*map_start)(void);              /* take that baseline: the first frame of a map with scripts */
    void (*close_mod)(const char *salt);  /* undo one mod's effects: its scripts stopped or the map ended */
    void (*close_all)(void);              /* undo what remains of every mod's, at the map's end */
} sh_script_teardown_ops;

/* Make `ops` (kept, not copied) the owner of `teardown_class`. 1 when it is the owner now (registering the same ops
 * again is a no-op); 0 when the class has a different owner or is not a class. */
int sh_script_teardown_owner(int teardown_class, const sh_script_teardown_ops *ops);

/* 1 when `teardown_class` has an owner. */
int sh_script_teardown_has_owner(int teardown_class);

/* The last census: counts[c] for every class c of `salt` (NULL: the whole map). 1 when that mod ran in the map the
 * census was taken for. Any thread. */
int sh_script_teardown_census(const char *salt, int counts[SH_API_TEARDOWN_COUNT]);

/* ------------------------------------------------------------ availability */

/* Per-row availability. A row that needs engine signatures (its `needs`) is in a state only when every one resolved
 * in this game build; any other use raises "\"x\" is not available in this game build: <signature> was not found".
 * A row's needs are signature ids (the table's SH_API_NEEDS, or an added row's own list). `available(id)` answers 1
 * when the signature resolved (sh_sig_available) and `name_of(id)` names it for the sentence (sh_sig_name); with
 * `available` unset (a test without an engine) every one has. */
void sh_script_set_signature_check(int (*available)(sh_sig_id id), const char *(*name_of)(sh_sig_id id));

/* The entry declaration for this state. */
int sh_script_state_api(lua_State *L);

/* 1 when the API row form/where/name exists and every signature it needs resolved; else 0 with,
 * in *why (may be NULL), the sentence a script would get (static storage, until the next call). */
int sh_script_api_row_available(int form, int where, const char *name, const char **why);

/* ---------------------------------------------------------------- handles */

/* 1 while `handle` names an entity of this map that has not been reported removed (the check every method call
 * makes; a handle never resolves to a later entity, because the engine's spawn id carries a spawn count). Any
 * thread. The stale rule every row keeps (docs/engine-api.md): a query on a gone handle returns nil, an action
 * returns false, h:exists() returns false. */
int sh_script_handle_valid(uint64_t handle);

/* Push the stale-rule answer for a gone receiver: nil for a query, false for an action; returns 1 (the count). */
#define SH_SCRIPT_GONE_QUERY  0
#define SH_SCRIPT_GONE_ACTION 1
int sh_script_gone(lua_State *L, int what);

/* Handles of a kind that is not an entity (a singleton, a peer, a sound): the kind and a 64-bit key its owner chose
 * (a lobby slot and generation, a playing id, 0 for a singleton). One object per kind and key per state while a
 * script holds it, so == compares handles. A method resolves on the handle's kind and its ancestors as an entity's
 * does, with the same api, availability and stale rules; h:exists() is true while `object` finds the engine object.
 * The owner of a kind (the module that declares it in src/sdk/api/kinds) registers its ops once, before a map; a kind
 * without ops is never stale. */
typedef struct sh_script_handle_ops {
    /* The engine object behind the handle and its reflected class (leave *class_name for the kind's class), or NULL
     * while it is gone. Game thread. */
    void *(*object)(int kind, uint64_t key, const char **class_name);
} sh_script_handle_ops;
int  sh_script_handle_kind_ops(int kind, const sh_script_handle_ops *ops);   /* 0 for an entity kind */
void sh_script_push_handle(lua_State *L, int kind, uint64_t key);
/* The handle at `arg`, which must be of `kind` or a kind descending from it (else the call raises its sentence): its
 * key in *key and its engine object (NULL when gone, the stale case). */
void *sh_script_check_handle(lua_State *L, int arg, int kind, const char *call, uint64_t *key);
/* What the value at `arg` is: 1 an entity (*key its handle, *kind its kind or SH_API_KIND_ENTITY while untyped), 2 a
 * handle of another kind, 0 not a handle. */
int sh_script_handle_at(lua_State *L, int arg, int *kind, uint64_t *key);
/* The engine object behind a handle of a kind that is not an entity, by its owner's ops (NULL when gone). */
void *sh_script_handle_object(int kind, uint64_t key, const char **class_name);

/* Singleton kinds: an engine object that is not an entity and that the game has one of (the AI manager, the sound
 * world). A kind declares "singleton" in src/sdk/api/kinds/<module>.json; the generator writes one entry each and
 * an accessor row (sh_script_singleton_get, upvalue the kind) in the module's namespace. The object is found again at
 * every call, never kept: the global (an engine global of the signature tables, resolved on both renderers), the
 * pointer it holds when deref is 1, its class checked by reflection, then the reflected members of `path`. A handle
 * whose object is not there now (no map, the game tearing down) is stale: queries answer nil, actions false. */
int  sh_script_add_singletons(const sh_script_singleton *singletons, size_t count);
/* The engine side: the object a singleton names now and its class, or NULL. Unset (a test without an engine), no
 * singleton resolves. */
void sh_script_set_singleton_resolver(void *(*resolve)(const sh_script_singleton *s, const char **class_name));
/* The accessor row's function (upvalue 1: the kind): the kind's handle while its object is there, else nil. */
int  sh_script_singleton_get(lua_State *L);
/* h:exists() for every kind (entity or not): the generator's row for each root kind. */
int  sh_script_handle_exists(lua_State *L);

/* Queue one event record to every running mod that registered at least one handler for engine-bus hook `kind`.
 * Thread-safe (safe to call from engine detours on worker threads). Returns the number of mods queued. */
int sh_script_hook_post(int kind, const sh_script_event *ev);

/* Dispatch a player shot only to its declaring mod, or defer if Lua is busy. */
int sh_script_weapon_projectile(int slot, sh_script_handle player, sh_script_handle shot, const char *decl);

/* Thread ID of the main game thread that owns the active Play script session, or 0 when inactive. Any thread. */
uint32_t sh_script_owner_thread(void);
/* True only for the calling thread that opened this Play on DOOM's main thread. */
int sh_script_on_owner_thread(void);

/* Run a protected C job on one specific live mod state on the owning script thread (handling both top-level and
 * nested re-entrant calls cleanly without deadlocking g_run). Returns 1 if the job ran without error, 0 otherwise. */
int sh_script_call_on_state(lua_State *L, lua_CFunction job, void *ud);

/* Event registrations participate in on.list and on.unhook("event", name, key).
 * Removal returns -1 for malformed arguments, 0 for absent and 1 for removed. */
void sh_script_set_event_list(void (*fn)(lua_State *L, int out, int n));
void sh_script_set_event_unhook(int (*fn)(lua_State *L, int idx));

/* A function run at every map end, after every state closed (a module undoes
 * what its calls changed in the game for the map). Adding one twice adds it
 * once. */
typedef void (*sh_script_closer_fn)(void);
int sh_script_api_add_closer(sh_script_closer_fn fn);
/* A function run whenever one mod's script state closes (error, stop, or map
 * end), given that mod's salt so per-owner state can be released cleanly. */
typedef void (*sh_script_mod_closer_fn)(const char *salt);
int sh_script_api_add_mod_closer(sh_script_mod_closer_fn fn);
/* Register a per-frame game-thread callback run after sh_script_tick (e.g. HUD/draw3d flush). */
int sh_script_api_add_ticker(sh_script_closer_fn fn);
/* Run fn for every spawned entity of a mod before its spawn handler, to give it what the game's spawn left out.
 * Up to 4; idempotent. */
void sh_script_api_on_spawn(void (*fn)(void *ent));

/* The mod a state (or any of its coroutines) belongs to. */
const char *sh_script_salt(lua_State *L);
const char *sh_script_mod_name(lua_State *L);

/* Push the Lua object for an entity handle: the same object per handle within a state, with its own e.state table. */
void sh_script_push_entity(lua_State *L, uint64_t handle);

/* The handle of the entity object at `arg`, or 0 when it was removed. Raises a plain error naming `call` when the
 * value is not an entity. */
uint64_t sh_script_check_entity(lua_State *L, int arg, const char *call);

/* 1 when the entity is this mod's: recorded in the handle table under it and not yet removed. */
int sh_script_owns_entity(lua_State *L, uint64_t handle);

/* The mod-relative naming rule: resolve the name at `arg` to its full name, valid for the next seven resolutions of
 * this state: "ai/tyrant" -> "mods/<salt>/ai/tyrant"; this mod's own "mods/<salt>/..." is accepted, any other
 * "mods/..." refused. A native("...") reference gives DOOM's name when allow_game (*is_game = 1), else is refused;
 * a refusal raises a plain error naming `call`. */
const char *sh_script_check_name(lua_State *L, int arg, const char *call, int allow_game, int *is_game);
/* The same for a sound decl: a short name's last part ends in the namespace ("a/roar" -> "mods/<salt>/a/roar_<salt>",
 * modauthor.h SH_MA_SOUND_NAME). */
const char *sh_script_check_sound_name(lua_State *L, int arg, const char *call, int allow_game, int *is_game);

/* Raise a plain error at the calling script line; `fmt` is the one sentence the stop line shows. Never returns. */
int sh_script_refuse(lua_State *L, const char *fmt, ...);

/* The script line at `level` (luaL_where's level): its whole file name in *file (malloc'd; NULL when it is not a
 * script line) and its line; luaL_where cuts the name to LUA_IDSIZE. */
void sh_script_where_line(lua_State *L, int level, char **file, int *line);

/* ------------------------------------------------------------ UI queries */

#define SH_SCRIPT_NONE    0      /* no scripts for this mod in the current or last map */
#define SH_SCRIPT_RUNNING 1
#define SH_SCRIPT_STOPPED 2
#define SH_SCRIPT_ENDED   3      /* the map ended with the scripts running */
int sh_script_status(const char *salt);

/* The stop line of `salt`, whole, malloc'd (the caller frees it), when its
 * scripts stopped in the current or last map; else NULL. Any thread. */
char *sh_script_stop_line_dup(const char *salt);

/* Call fn for each line of `salt`'s script log, oldest first (prints,
 * warnings, the stop line). Returns the line count. Any thread; fn runs under
 * the log lock and must not call back into the runtime. */
int sh_script_log_read(const char *salt, sh_script_line_fn fn, void *context);

/* Call fn(context, salt, name) for every mod with a log from the current or
 * last map. Returns the count. Any thread. */
typedef void (*sh_script_mod_fn)(void *context, const char *salt, const char *name);
int sh_script_mods(sh_script_mod_fn fn, void *context);

/* One mod's state for the console and the UI: 1 when `salt` has scripts in
 * the current or last map. Any thread. */
typedef struct sh_script_mod_info {
    char salt[SH_SCRIPT_SALT_CAP];
    char *name;              /* malloc'd, any length: sh_script_mod_info_free */
    int  status;             /* SH_SCRIPT_NONE .. SH_SCRIPT_ENDED */
    int  waiting;            /* prepared for this map, not started yet (waiting for Play) */
    int  files;              /* entry files found for the map */
    int  files_run;          /* entry files that ran */
    int  handlers;           /* handlers registered (on.*) */
    int  entities;           /* entities its scripts drive now */
    int  log_lines;
    int  stopped_line;       /* a stop line is kept: sh_script_stop_line_dup gives it whole */
    int  api;                /* the api its files declare (0 until they were read) */
    size_t memory;           /* bytes its Lua state holds now (limit SH_SCRIPT_MEM_LIMIT) */
    double frame_ms;         /* its script time in the last frame, milliseconds */
    double frame_ms_peak;    /* the most of any frame of this map */
} sh_script_mod_info;
int sh_script_mod_info_get(const char *salt, sh_script_mod_info *out);
void sh_script_mod_info_free(sh_script_mod_info *info);

/* Compile every script file of `salt` without running anything (the console's reload outside Play): fn gets one
 * line per file that fails, worded as the stop line. Returns the files that compiled, or -1 when unlistable. */
int sh_script_check_files(const char *salt, const char *name, const sh_script_source *source,
                          sh_script_line_fn fn, void *context);

/* ------------------------------------------------------------ for tests */

/* Bytes the runtime holds: every state's allocator count plus queues, timers, bindings and entity tables (not the
 * logs); 0 after sh_script_map_end. */
size_t sh_script_bytes_in_use(void);

/* The wall-clock stop (0: none) and the memory limit (0: SH_SCRIPT_MEM_LIMIT), adjustable for a test;
 * sh_script_limits_reset restores them. */
typedef struct sh_script_limits {
    unsigned wall_ms;
    size_t   mem_bytes;
} sh_script_limits;
void sh_script_limits_set(const sh_script_limits *limits);
void sh_script_limits_reset(void);

#ifdef __cplusplus
}
#endif
#endif
