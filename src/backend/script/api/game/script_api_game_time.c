/* The clocks are per machine. Only the host changes simulation time. */
#include <windows.h>
#include <float.h>
#include <math.h>
#include "game.h"

enum { PAUSE = 5, RESUME = 6, PAUSED = 7, FRAME = 24, SECONDS = 28,
       FRAME_TIME = 33, REAL_TIME = 35, TICK_RATE = 23, GAME_GROUP = 1, FIXED_GROUP = 2 };

typedef int (*counter_fn)(void *);
typedef int (*frequency_fn)(void *, int);
typedef unsigned char (*paused_fn)(void *);
typedef void (*pause_fn)(void *);
typedef float (*seconds_fn)(void *, int);
typedef float (*real_time_fn)(void *);
typedef struct { float ease_in, duration, ease_out, scale; void *table; } slowmo_params;

static int scale_changed, pause_changed;

/* idGameLocal owns this embedded manager throughout the map. */
static unsigned char *manager(unsigned char *world)
{
    return world ? world + 0x49d210 : NULL;
}

static int clock_value(unsigned char *world, unsigned slot, double *value)
{
    unsigned char *m = manager(world);
    __try {
        void *fn = game_slot(m, slot);
        if (!fn) return 0;
        switch (slot) {
        case FRAME: *value = ((counter_fn)fn)(m); break;
        /* Only group 2 keeps its fixed frequency when com_fixedTic is off.
         * Elapsed time and the frame step still follow the game group. */
        case TICK_RATE: *value = ((frequency_fn)fn)(m, FIXED_GROUP); break;
        case PAUSED: *value = ((paused_fn)fn)(m) != 0; break;
        case REAL_TIME: *value = ((real_time_fn)fn)(m); break;
        case SECONDS: case FRAME_TIME: *value = ((seconds_fn)fn)(m, GAME_GROUP); break;
        default: return 0;
        }
        return isfinite(*value);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static int read_clock(lua_State *L, unsigned slot)
{
    double value;
    if (lua_gettop(L)) return sh_script_refuse(L, "Call the game clock without arguments");
    if (!clock_value(game_local(), slot, &value)) lua_pushnil(L);
    else if (slot == FRAME || slot == TICK_RATE) lua_pushinteger(L, (lua_Integer)value);
    else if (slot == PAUSED) lua_pushboolean(L, value != 0);
    else lua_pushnumber(L, value);
    return 1;
}

static int l_frame(lua_State *L)      { return read_clock(L, FRAME); }
static int l_tick_rate(lua_State *L)  { return read_clock(L, TICK_RATE); }
static int l_frame_time(lua_State *L) { return read_clock(L, FRAME_TIME); }
static int l_real_time(lua_State *L)  { return read_clock(L, REAL_TIME); }
static int l_is_paused(lua_State *L)  { return read_clock(L, PAUSED); }

static int push_tick(lua_State *L, void *ctx)
{
    const double *sample = ctx;
    lua_pushnumber(L, sample[0]);
    lua_pushnumber(L, sample[1]);
    return 2;
}

void sh_game_tick(unsigned char *world, int kind)
{
    double sample[2];
    if (kind == SH_SCRIPT_HOOK_TICK) sh_game_poll_state(world);
    if (sh_script_hook_active(kind) && sh_script_on_owner_thread() &&
        clock_value(world, FRAME_TIME, &sample[0]) && clock_value(world, SECONDS, &sample[1]))
        sh_script_hook_dispatch(kind, push_tick, NULL, sample);
}

/* The SuperScript tick is inside RunFrame after entity think. Dispatch here
 * while the game still publishes the current world for singleton lookups. */
static void post_tick(void)
{
    if (sh_script_hook_active(SH_SCRIPT_HOOK_TICK) || sh_script_hook_active(SH_SCRIPT_HOOK_GAME_STATE))
        sh_game_tick(game_local(), SH_SCRIPT_HOOK_TICK);
}

static int change_pause(int paused)
{
    unsigned char *m = manager(game_local());
    __try {
        pause_fn change = (pause_fn)game_slot(m, paused ? PAUSE : RESUME);
        paused_fn read = (paused_fn)game_slot(m, PAUSED);
        if (!change || !read || !game_slot(m, RESUME)) return 0;
        if (!!read(m) == paused) return 1;
        change(m);
        if (!!read(m) != paused) return 0;
        pause_changed = paused;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static int l_set_paused(lua_State *L)
{
    if (lua_gettop(L) != 1 || !lua_isboolean(L, 1))
        return sh_script_refuse(L, "game.set_paused needs true or false");
    if (lua_toboolean(L, 1) && sh_script_remote_peers() > 0) return game_answer(L, 0);
    return game_answer(L, change_pause(lua_toboolean(L, 1)));
}

void sh_script_time_changed(void) { scale_changed = 1; }

static int reset_scale(void)
{
    const sh_script_engine *e = sh_script_api_engine();
    if (!e) return 0;
    if (e->time_reset) return e->time_reset();
    if (e->time_exit_slowmo) (void)e->time_exit_slowmo();
    return e->time_set_scale && e->time_set_scale(1.0f);
}

void sh_script_time_reset(void)
{
    if (pause_changed) (void)change_pause(0);
    if (scale_changed) (void)reset_scale();
    pause_changed = scale_changed = 0;
}

static float check_scale(lua_State *L, const char *call)
{
    double v = sh_script_api_check_number(L, 1, call, "the time scale");
    if (!(v >= 0.01 && v <= 10))
        sh_script_refuse(L, "%s needs a scale between 0.01 and 10", call);
    return (float)v;
}

static int l_time_scale(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    float value;
    if (lua_gettop(L)) return sh_script_refuse(L, "Use game.set_time_scale(scale) to change the scale");
    if (e && e->time_get_scale && e->time_get_scale(&value)) lua_pushnumber(L, value);
    else lua_pushnil(L);
    return 1;
}

static int l_set_time_scale(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    float scale = check_scale(L, "game.set_time_scale");
    int ok;
    if (lua_gettop(L) != 1) return sh_script_refuse(L, "game.set_time_scale takes one scale");
    ok = e && e->time_set_scale && e->time_set_scale(scale);
    if (ok) sh_script_time_changed();
    return game_answer(L, ok);
}

static float seconds_option(lua_State *L, const char *field)
{
    double v = 0;
    lua_getfield(L, 2, field);
    if (!lua_isnil(L, -1)) {
        v = sh_script_api_check_number(L, -1, "game.start_slow_motion", field);
        if (!(v >= 0 && v <= FLT_MAX))
            sh_script_refuse(L, "game.start_slow_motion needs finite nonnegative seconds for %s", field);
    }
    lua_pop(L, 1);
    return (float)v;
}

/* The common time seam handles linear ramps. Slot 47 also accepts a
 * loaded table, which the native manager samples throughout the effect. */
static int start_curve(slowmo_params *p)
{
    typedef void (*start_fn)(void *, const slowmo_params *);
    unsigned char *m = manager(game_local());
    __try {
        start_fn fn = (start_fn)game_slot(m, 47);
        if (!fn || (void *)fn != (void *)sh_sig_address(SH_SIG_ScriptTimeStartSlowMotion)) return 0;
        fn(m, p);
        return m[0x12a] != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static int l_start_slow_motion(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    slowmo_params p = {0};
    int ok;
    p.scale = check_scale(L, "game.start_slow_motion");
    if (lua_gettop(L) > 2 || (!lua_isnoneornil(L, 2) && !lua_istable(L, 2)))
        return sh_script_refuse(L, "game.start_slow_motion takes a scale and optional table");
    if (lua_istable(L, 2)) {
        p.ease_in = seconds_option(L, "ease_in");
        p.duration = seconds_option(L, "duration");
        p.ease_out = seconds_option(L, "ease_out");
        lua_getfield(L, 2, "curve");
        if (!lua_isnil(L, -1)) {
            const char *name = sh_script_check_name(L, -1, "game.start_slow_motion", 1, NULL);
            p.table = sh_script_decl_find("table", name);
            if (!p.table) return game_answer(L, 0);
        }
    }
    ok = p.table ? start_curve(&p) : e && e->time_start_slowmo &&
         e->time_start_slowmo(p.scale, p.ease_in, p.duration, p.ease_out);
    if (ok) sh_script_time_changed();
    return game_answer(L, ok);
}

static int l_stop_slow_motion(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    int ok;
    if (lua_gettop(L) > 1 || (!lua_isnoneornil(L, 1) && !lua_isboolean(L, 1)))
        return sh_script_refuse(L, "game.stop_slow_motion takes an optional immediate boolean");
    if (lua_toboolean(L, 1)) {
        ok = reset_scale();
        if (ok) scale_changed = 0;
    } else {
        ok = e && e->time_exit_slowmo && e->time_exit_slowmo();
        if (ok) sh_script_time_changed();
    }
    return game_answer(L, ok);
}

#include "script_api_game_time.gen.h"

void sh_game_time_register(void)
{
    sh_script_api_add_rows(k_api_game_time, K_API_GAME_TIME_COUNT);
    sh_script_api_add_closer(sh_script_time_reset);
    sh_script_api_add_ticker(post_tick);
}
