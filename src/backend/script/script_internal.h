/* script_internal.h -- what script_runtime.c, script_lib_base.c and
 * script_lstrlib.c share. Not for other modules: they use script_runtime.h. */
#ifndef SH_SCRIPT_INTERNAL_H
#define SH_SCRIPT_INTERNAL_H

#include "script_runtime.h"
#include "../../third_party/lua/lauxlib.h"

/* Registry keys of a state's own tables. */
#define SHS_REG_HANDLERS "snapmap-plus.handlers"   /* kind -> name -> {fn...} */
#define SHS_REG_HOOKS    "snapmap-plus.hooks"      /* kind_idx -> { order = {key...}, fns = {[key]=fn} } */
#define SHS_REG_ENTS     "snapmap-plus.entities"   /* handle -> object, for the map */
#define SHS_REG_LIVE     "snapmap-plus.live"       /* handle -> object, bound and alive */
#define SHS_REG_TIMERS   "snapmap-plus.timers"     /* timer id -> function or coroutine */
#define SHS_REG_RUNS     "snapmap-plus.runs"       /* coroutine -> true, weak keys */
#define SHS_REG_LOADED   "snapmap-plus.loaded"     /* require name -> value */
#define SHS_REG_NAMES    "snapmap-plus.names"      /* the last names sh_script_check_name resolved */
#define SHS_REG_HANDLES  "snapmap-plus.handles"    /* kind + 1 -> weak {key -> handle object}: other handle kinds */
#define SHS_NAME_SLOTS   8

#define SHS_MT_ENTITY "entity"
#define SHS_MT_HANDLE "handle"
#define SHS_MT_TIMER  "timer"
#define SHS_MT_GAME   "game name"

typedef struct shs_ent {
    uint64_t handle;
    char    *chain;          /* malloc'd: the entityDef names, '\n' between, most derived first */
    double   next_think;     /* game time of its next think (self:next_think); 0: every frame */
    double   last_think;     /* game time of its last think, or of its spawn: think's dt */
} shs_ent;

/* One undoable effect in a mod's teardown journal (sh_script_teardown_track). */
typedef struct shs_tear {
    unsigned id;
    int      cls;            /* SH_API_TEARDOWN_* */
    int    (*undo)(void *object);
    void    *object;
} shs_tear;

/* One engine-bus registration, as the runtime keeps it beside the Lua state (dispatch order, on.list, sh_scripts
 * hooks). */
typedef struct shs_hookreg {
    int       kind;          /* SH_SCRIPT_HOOK_* */
    char     *key;           /* malloc'd: the name, or NULL for an entity key */
    uint64_t  ent;           /* the entity key's handle, 0 for a name */
    int       priority;
    char     *cls;           /* malloc'd engine class to match, or NULL */
    char     *def;           /* malloc'd entityDef to match, or NULL */
    unsigned  seq;           /* registration order within the mod */
} shs_hookreg;

typedef struct shs_bind {
    char    *name;           /* malloc'd, a full entityDef name of any length */
    char    *behavior;       /* the map-local Enemy SDK route, when this binding supplies one */
    unsigned kinds;
} shs_bind;

#define SHS_TIMER_AFTER 1
#define SHS_TIMER_EVERY 2
#define SHS_TIMER_RUN   3

typedef struct shs_timer {
    int    id;
    int    kind;
    double due;
    double period;
} shs_timer;

typedef struct shs_mod {
    char salt[SH_SCRIPT_SALT_CAP];
    char *name;              /* the mod's display name, malloc'd, any length */
    int  status;             /* SH_SCRIPT_NONE .. SH_SCRIPT_ENDED */
    int  in_map;             /* listed by the current map */
    int  row;                /* where the map lists it: the order its hooks answer in */
    lua_State *L;

    /* bounds */
    size_t    mem;
    int       stop;          /* SH_SCRIPT_STOP_ code once a bound is crossed, else -1 */
    int       charging;      /* inside a delivery */
    long long pattern_steps; /* pattern steps since the clock was last read */
    long long clock_start;   /* state origin, independent of the per-delivery budget */
    long long wall_start;    /* QueryPerformanceCounter at the delivery's start */
    char     *last_src;      /* the file of the last line the clock hook saw, malloc'd, NULL for none */
    int       last_line;
    char     *err_file;      /* where the current error was raised, by the message handler; malloc'd or NULL */
    int       err_line;
    /* the API guard: the name an unknown-call stop reports, and the last unset global read (chunk and line) */
    char      stop_call[96];
    char      miss_name[96];
    const char *miss_src;
    int       miss_line;

    /* this map: the hooks' slot (its queue and its handles), the entry files */
    int       hook;          /* sh_script_hooks_mod_add slot, -1 when none */
    int       prepared;      /* registered for this map; its state opens at the first tick */
    char    **files;         /* entry files, sorted, malloc'd */
    int       nfiles;
    int       files_found;   /* entry files listed for this map (kept after the list is freed) */
    int       files_run;
    unsigned  name_slot;     /* the next of the SHS_NAME_SLOTS resolved names to reuse */
    int       handlers;
    uint64_t  seed;

    /* driven entities, bindings, timers: game thread */
    shs_ent  *ents;
    int       nents, cents;
    shs_bind *binds;         /* guarded by the runtime's lock */
    int       nbinds, cbinds;
    unsigned  routed_events;
    int       hook_counts[SH_SCRIPT_HOOK_COUNT];
    shs_timer *timers;
    int       ntimers, ctimers, next_timer;

    /* load */
    const sh_script_source *source;
    int       api;           /* the api its files declare; 0 until they were read */
    char     *api_file;      /* the file that declared it first ("scripts\\x.lua"), malloc'd */
    int       opened;        /* its state was opened in this map (the census reports it) */

    /* teardown: the journal, and what the last census counted (guarded by the runtime's lock) */
    shs_tear *tear;
    int       ntear, ctear;
    int       tear_failed[SH_API_TEARDOWN_COUNT];
    int       census[SH_API_TEARDOWN_COUNT];
    int       census_taken;

    /* engine-bus registrations (guarded by the runtime's lock for any-thread readers) */
    shs_hookreg *regs;
    int       nregs, cregs;
    unsigned  reg_seq;

    /* the console's budget, and script time per frame */
    unsigned  console_frame;
    int       console_lines;
    long long frame_ticks;   /* QueryPerformanceCounter ticks spent in this frame's tick */
    double    frame_ms, frame_ms_peak;

    /* the API guard's sentence for an unknown method, when the runtime words it (else NULL), malloc'd */
    char     *stop_text;

    /* log: every line of the map, whole; guarded by the runtime's lock */
    char    **log;
    int       nlog, clog;
    char     *stop_line;     /* the stop line, whole (malloc'd), or NULL */
} shs_mod;

/* The mod of a state or coroutine. */
shs_mod *shs_mod_of(lua_State *L);
const sh_script_limits *shs_limits(void);
double shs_now(void);
double shs_clock(shs_mod *m);
int shs_after(lua_State *L, double seconds, int callback);
void shs_cancel_timer(lua_State *L, int id);

/* Read the clock before C work the clock hook cannot see (a sort); past the wall-clock stop the mod is
 * marked stopped and an error is raised at the calling line. */
void shs_check_clock(lua_State *L);
/* Raise the error of a marked stop (never returns). */
int  shs_raise_stop(lua_State *L, int level);
/* The API guard: stop the mod for a call to the missing `name` (stop: SH_SCRIPT_STOP_UNKNOWN_CALL for a
 * global, _METHOD for an entity's) at script line `level` up the stack; a pcall cannot catch it. */
int  shs_stop_unknown_call(lua_State *L, int stop, const char *name, int level);
/* The unset global the script last read at the line `level` up the stack, else NULL (the guard's pcall
 * check). */
const char *shs_missing_global_here(lua_State *L, int level);
/* One pattern step (script_lstrlib.c). */
void shs_match_step(lua_State *L);

/* Append a line to the mod's log (and the console). */
void shs_log(shs_mod *m, const char *line);

/* Open the sandboxed libraries into a new state (script_lib_base.c). */
void shs_open_libs(lua_State *L, uint64_t seed);
/* Add the rows of src/sdk/api/core/base.json (the clock, timers and native) to the API table (script_lib_base.c). */
void shs_api_register_base(void);
/* Load scripts/<relpath> of the mod as a text chunk and push the function;
 * on failure push the error message and return the Lua status. */
int  shs_load_file(lua_State *L, shs_mod *m, const char *relpath);

/* Timers and coroutines (script_lib_base.c). */
void shs_timers_run(shs_mod *m);
void shs_timers_free(shs_mod *m);

/* Run the C job `job` with light userdata `ud` as one protected delivery: 1 when it returned, 0 when the
 * mod stopped (stop line written, state closed). Top level only, never from inside Lua. */
int  shs_run_job(shs_mod *m, lua_CFunction job, void *ud);
/* Inside a job: call the function below `nargs` values as one handler call
 * (the per-call bounds start again). Errors propagate to the job. */
void shs_call_handler(lua_State *L, int nargs);
/* Reset the per-call bounds (before a coroutine resume). */
void shs_call_reset(shs_mod *m);
/* Record the innermost script line on L's stack, from `first` up, as where the current error was raised
 * (unless one is recorded already). */
void shs_where_from(shs_mod *m, lua_State *L, int first);
/* m->err_file from a Lua message's "scripts\x.lua:N:" when it names the file whole. */
void shs_where_msg(shs_mod *m, const char *msg);


#endif
