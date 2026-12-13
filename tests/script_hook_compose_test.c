/* script_hook_compose_test.c -- how several mods' handlers of one hook combine (script_runtime.h
 * sh_script_hook_dispatch, the compose column of SH_SCRIPT_HOOKS, docs/engine-api.md "How hooks combine"):
 * notify runs every handler and reads no answer, filter passes each handler's change to the next until one
 * cancels, exclusive stops at the first handler that answers.
 *
 *   script_hook_compose_test.exe
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/script_handles.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

static void *f_resolve(uint32_t id) { (void)id; return NULL; }
static uint32_t f_spawn_id(void *ent) { (void)ent; return SH_SCRIPT_SPAWN_ID_NONE; }
static int f_kind(void *ent) { (void)ent; return SH_SCRIPT_KIND_GONE; }
static int f_slots(void) { return 0; }
static uint32_t f_slot_sid(int n) { (void)n; return SH_SCRIPT_SPAWN_ID_NONE; }

/* Three mods, each with one handler of a notify, a filter and an exclusive hook. The filter (snapmap_action) is
 * given a number: mod A adds 1, mod B multiplies by 10 or cancels (false) from 100 up, mod C adds 5. On the exclusive
 * hook (camera) A answers nothing, B answers 2, C would answer 3. Every hud_paint handler returns true, which a
 * notify hook ignores. */
static int src_list(void *ctx, const char *salt, sh_script_file_fn fn, void *fctx)
{
    (void)ctx; (void)salt;
    fn(fctx, "main.lua");
    return 1;
}
static int src_read(void *ctx, const char *salt, const char *rel, char **out, size_t *len)
{
    const char *text;
    (void)ctx;
    if (!rel || strcmp(rel, "main.lua") != 0) return 0;
    text = !strcmp(salt, "modaaaa1")
        ? "api = 1\n"
          "on.add('hud_paint', 'a', function() return true end)\n"
          "on.add('snapmap_action', 'a', function(v) return v + 1 end)\n"
          "on.camera('a', function() return nil end)\n"
        : !strcmp(salt, "modbbbb2")
        ? "api = 1\n"
          "on.add('hud_paint', 'b', function() return true end)\n"
          "on.add('snapmap_action', 'b', function(v) if v >= 100 then return false end return v * 10 end)\n"
          "on.camera('b', function() return 2 end)\n"
        : "api = 1\n"
          "on.add('hud_paint', 'c', function() return true end)\n"
          "on.add('snapmap_action', 'c', function(v) return v + 5 end)\n"
          "on.camera('c', function() return 3 end)\n";
    *out = _strdup(text);
    *len = strlen(text);
    return 1;
}
static int src_read_literal(void *ctx, const char *salt, const char *rel, char **out, size_t *len)
{
    const char *text = (const char *)ctx;
    (void)salt;
    if (!rel || strcmp(rel, "main.lua") != 0 || !text) return 0;
    *out = _strdup(text);
    *len = strlen(text);
    return 1;
}
static void src_release(void *ctx, char *p) { (void)ctx; free(p); }

typedef struct probe { int pushes, consumes, value; } probe;

static int push_value(lua_State *L, void *raw)
{
    probe *p = (probe *)raw;
    p->pushes++;
    lua_pushinteger(L, p->value);
    return 1;
}
/* The filter's reader: a number is the change (the next handler sees it), false cancels. */
static int take_filter(lua_State *L, int base, int nret, void *raw)
{
    probe *p = (probe *)raw;
    p->consumes++;
    if (nret > 0 && lua_type(L, base) == LUA_TBOOLEAN && !lua_toboolean(L, base)) return 1;
    if (nret > 0 && lua_isinteger(L, base)) p->value = (int)lua_tointeger(L, base);
    return 0;
}
/* The exclusive reader: a number answers. */
static int take_answer(lua_State *L, int base, int nret, void *raw)
{
    probe *p = (probe *)raw;
    p->consumes++;
    if (nret <= 0 || !lua_isnumber(L, base)) return 0;
    p->value = (int)lua_tointeger(L, base);
    return 1;
}

static DWORD WINAPI worker_dispatch(void *raw)
{
    /* A worker arriving between frames cannot claim the VM by calling tick. */
    sh_script_tick(0.032, 0.016);
    return sh_script_hook_dispatch(SH_SCRIPT_HOOK_CAMERA, push_value, take_answer, raw);
}

int main(void)
{
    sh_script_engine eng = {0};
    sh_script_source src = { NULL, src_list, src_read, src_release };
    sh_script_mod_desc mods[3] = { { "modaaaa1", "A" }, { "modbbbb2", "B" }, { "modcccc3", "C" } };
    probe p;

    /* The rule alone. */
    CHECK(!sh_script_hook_compose_stops(SH_API_COMPOSE_NOTIFY, 0));
    CHECK(!sh_script_hook_compose_stops(SH_API_COMPOSE_NOTIFY, 1));
    CHECK(!sh_script_hook_compose_stops(SH_API_COMPOSE_FILTER, 0));
    CHECK(sh_script_hook_compose_stops(SH_API_COMPOSE_FILTER, 1));
    CHECK(!sh_script_hook_compose_stops(SH_API_COMPOSE_EXCLUSIVE, 0));
    CHECK(sh_script_hook_compose_stops(SH_API_COMPOSE_EXCLUSIVE, 1));
    /* The hooks this test drives carry the modes the docs give them. */
    CHECK(SH_SCRIPT_HOOKS[SH_SCRIPT_HOOK_HUD_PAINT].compose == SH_API_COMPOSE_NOTIFY);
    CHECK(SH_SCRIPT_HOOKS[SH_SCRIPT_HOOK_SNAPMAP_ACTION].compose == SH_API_COMPOSE_FILTER);
    CHECK(SH_SCRIPT_HOOKS[SH_SCRIPT_HOOK_BEFORE_DAMAGE].compose == SH_API_COMPOSE_FILTER);
    CHECK(SH_SCRIPT_HOOKS[SH_SCRIPT_HOOK_CAMERA].compose == SH_API_COMPOSE_EXCLUSIVE);

    eng.resolve = f_resolve;
    eng.spawn_id = f_spawn_id;
    eng.kind = f_kind;
    eng.slots = f_slots;
    eng.slot_spawn_id = f_slot_sid;
    sh_script_api_set_engine(&eng);
    sh_script_handles_set_resolver(f_resolve);

    CHECK(sh_script_map_start(mods, 3, &src, 42, 0.0) == 3);
    sh_script_tick(0.016, 0.016);
    CHECK(sh_script_status("modaaaa1") == SH_SCRIPT_RUNNING);
    CHECK(sh_script_status("modbbbb2") == SH_SCRIPT_RUNNING);
    CHECK(sh_script_status("modcccc3") == SH_SCRIPT_RUNNING);

    memset(&p, 0, sizeof p);
    {
        DWORD result = 1;
        HANDLE worker = CreateThread(NULL, 0, worker_dispatch, &p, 0, NULL);
        CHECK(worker != NULL);
        if (worker) {
            CHECK(WaitForSingleObject(worker, INFINITE) == WAIT_OBJECT_0);
            CHECK(GetExitCodeThread(worker, &result) && result == 0);
            CloseHandle(worker);
        }
        CHECK(p.pushes == 0 && p.consumes == 0);
        CHECK(sh_script_owner_thread() == GetCurrentThreadId());
    }

    /* notify: all three run, though each returned true; no answer is read and nothing is handled. */
    memset(&p, 0, sizeof p);
    CHECK(sh_script_hook_dispatch(SH_SCRIPT_HOOK_HUD_PAINT, push_value, take_answer, &p) == 0);
    CHECK(p.pushes == 3 && p.consumes == 0);

    /* filter: each handler sees the one before it changed: (1 + 1) * 10 + 5. */
    memset(&p, 0, sizeof p);
    p.value = 1;
    CHECK(sh_script_hook_dispatch(SH_SCRIPT_HOOK_SNAPMAP_ACTION, push_value, take_filter, &p) == 0);
    CHECK(p.pushes == 3 && p.consumes == 3 && p.value == 25);
    /* filter: B cancels on 100 (99 + 1); C is never asked. */
    memset(&p, 0, sizeof p);
    p.value = 99;
    CHECK(sh_script_hook_dispatch(SH_SCRIPT_HOOK_SNAPMAP_ACTION, push_value, take_filter, &p) == 1);
    CHECK(p.pushes == 2 && p.consumes == 2 && p.value == 100);

    /* exclusive: A answers nothing, B answers, C is never asked. */
    memset(&p, 0, sizeof p);
    CHECK(sh_script_hook_dispatch(SH_SCRIPT_HOOK_CAMERA, push_value, take_answer, &p) == 1);
    CHECK(p.pushes == 2 && p.consumes == 2 && p.value == 2);

    /* The same chains run again unchanged (the handler order was kept). */
    memset(&p, 0, sizeof p);
    p.value = 2;
    CHECK(sh_script_hook_dispatch(SH_SCRIPT_HOOK_SNAPMAP_ACTION, push_value, take_filter, &p) == 0);
    CHECK(p.pushes == 3 && p.value == 35);
    memset(&p, 0, sizeof p);
    CHECK(sh_script_hook_dispatch(SH_SCRIPT_HOOK_HUD_PAINT, push_value, NULL, &p) == 0 && p.pushes == 3);
    sh_script_map_end();

    /* Regression: unhooking handler 'a' then having 'b' register 'c' inside dispatch must never lose 'c' behind a nil hole. */
    {
        sh_script_mod_desc one[1] = { { "modreent", "Reent" } };
        static const char REENT_LUA[] =
            "api = 1\n"
            "local added = false\n"
            "on.add('snapmap_action', 'a', function(v) return v + 1 end)\n"
            "on.add('snapmap_action', 'b', function(v)\n"
            "  if not added then\n"
            "    added = true\n"
            "    on.add('snapmap_action', 'c', function(x) return x + 100 end)\n"
            "  end\n"
            "  return v + 10\n"
            "end)\n"
            "on.unhook('snapmap_action', 'a')\n";
        sh_script_source rsrc = { (void *)REENT_LUA, src_list, src_read_literal, src_release };
        CHECK(sh_script_map_start(one, 1, &rsrc, 43, 0.0) == 1);
        sh_script_tick(0.016, 0.016);
        CHECK(sh_script_status("modreent") == SH_SCRIPT_RUNNING);
        /* First dispatch runs 'b' (+10), which registers 'c' while compacting dead 'a'. */
        memset(&p, 0, sizeof p);
        p.value = 0;
        CHECK(sh_script_hook_dispatch(SH_SCRIPT_HOOK_SNAPMAP_ACTION, push_value, take_filter, &p) == 0);
        CHECK(p.value == 10);
        /* Second dispatch must invoke both 'b' (+10) and newly registered 'c' (+100) = 110. */
        memset(&p, 0, sizeof p);
        p.value = 0;
        CHECK(sh_script_hook_dispatch(SH_SCRIPT_HOOK_SNAPMAP_ACTION, push_value, take_filter, &p) == 0);
        CHECK(p.value == 110);
        sh_script_map_end();
    }
    if (g_fail) return 1;
    printf("script_hook_compose_test: ok\n");
    return 0;
}
