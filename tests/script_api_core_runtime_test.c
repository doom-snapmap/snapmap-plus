/* script_api_core_runtime_test.c -- the runtime's own rules (script_runtime.h): per-row availability by signature id
 * and the api a state declares.
 *
 *   script_api_core_runtime_test.exe
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/script_handles.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

static int object, alive = 1;
static void *f_resolve(uint32_t id) { return alive && id == 321 ? &object : NULL; }
static uint32_t f_spawn_id(void *ent) { return ent == &object ? 321 : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_kind(void *ent) { return ent == &object ? SH_SCRIPT_KIND_AI : SH_SCRIPT_KIND_GONE; }
static int test_entity(lua_State *L) { sh_script_api_push_engine_entity(L, &object); return 1; }
static int test_remove(lua_State *L)
{
    sh_script_handle_change change;
    (void)L;
    alive = 0;
    CHECK(sh_script_handles_sweep(&change, 1) == 1);
    return 0;
}
static int f_slots(void) { return 0; }
static uint32_t f_slot_sid(int n) { (void)n; return SH_SCRIPT_SPAWN_ID_NONE; }

static int src_list(void *ctx, const char *salt, sh_script_file_fn fn, void *fctx)
{
    (void)ctx; (void)salt;
    fn(fctx, "main.lua");
    return 1;
}
static int src_read(void *ctx, const char *salt, const char *rel, char **out, size_t *len)
{
    const char *text = (const char *)ctx;
    (void)salt;
    if (!rel || strcmp(rel, "main.lua") != 0 || !text) return 0;
    *out = _strdup(text);
    *len = strlen(text);
    return 1;
}
static void src_release(void *ctx, char *p) { (void)ctx; free(p); }

/* ---- availability: two signatures, the second missing in this "game build" */
#define SIG_HELD    SH_SIG_AddCommand
#define SIG_MISSING SH_SIG_AddDialogWrapper
static int g_asked;
static int sig_available(sh_sig_id id) { g_asked++; return id != SIG_MISSING; }
static const char *sig_name(sh_sig_id id)
{
    return id == SIG_HELD ? "HeldSignature" : id == SIG_MISSING ? "MissingSignature" : NULL;
}
static int l_seven(lua_State *L) { lua_pushinteger(L, 7); return 1; }
static int l_state_api(lua_State *L) { lua_pushinteger(L, sh_script_state_api(L)); return 1; }

static const sh_sig_id k_needs_held[] = { SIG_HELD, SH_SIG_NONE };
static const sh_sig_id k_needs_missing[] = { SIG_HELD, SIG_MISSING, SH_SIG_NONE };
static const sh_script_api_row k_rows[] = {
    { "test_need_held", l_seven, SH_SCRIPT_API_GLOBAL, 0, SH_API_REALM_SERVER, SH_API_TEARDOWN_NONE,
      SH_API_NO_UPVALUE, 0, "integer", k_needs_held },
    { "test_need_missing", l_seven, SH_SCRIPT_API_GLOBAL, 0, SH_API_REALM_SERVER, SH_API_TEARDOWN_NONE,
      SH_API_NO_UPVALUE, 0, "integer", k_needs_missing },
    { "test_state_api", l_state_api, SH_SCRIPT_API_GLOBAL, 0, SH_API_REALM_SERVER, SH_API_TEARDOWN_NONE,
      SH_API_NO_UPVALUE, 0, "integer", NULL },
};

static char *behavior(const char *salt, const char *full)
{
    CHECK(!strcmp(salt, "modneeds"));
    return !strcmp(full, "mods/modneeds/ai/imp") ? _strdup("mods/modneeds/behavior/imp") : NULL;
}
static int starts, ends;
static void output(void *ctx, int level, const char *line)
{
    (void)ctx; (void)level;
    if (strstr(line, "map began")) starts++;
    if (strstr(line, "map ended")) ends++;
}

static void test_availability(void)
{
    sh_script_mod_desc one[1] = { { "modneeds", "Needs" } };
    static const char LUA[] =
        "api = 1\n"
        "assert(test_need_held() == 7)\n"
        "local ok, e = pcall(function() return test_need_missing() end)\n"
        "assert(not ok, 'a row whose signature is missing is not in the state')\n"
        "assert(e:find('\"test_need_missing\" is not available in this game build: MissingSignature was not found', 1,"
        " true), e)\n"
        "assert(test_state_api() == 1)\n"
        "local e = test_entity(); assert(e:exists())\n"
        "e:data().tag = 18; assert(e:data().tag == 18)\n"
        "assert(not pcall(function() e:next_think(-1) end))\n"
        "assert(not pcall(function() e:next_think(0.25) end))\n"
        "local before = #on.list()\n"
        "assert(on.add('hud_paint', 'paint', function() end, {priority=5}))\n"
        "local found; for _,r in ipairs(on.list()) do if r.key=='paint' then found=r.priority end end; assert(found==5, tostring(found))\n"
        "assert(on.unhook('hud_paint','paint') and not on.unhook('hud_paint','paint') and #on.list()==before)\n"
        "assert(not pcall(on.add,'not_a_hook','paint',print) and not pcall(on.unhook,'bad','k'))\n"
        "on.map_start(function() print('map began') end); on.map_end(function() print('map ended') end)\n"
        "on.input('node', print); on.signal('ai_killed',print)\n"
        "assert(not pcall(on.map_start,false) and not pcall(on.map_end,1))\n"
        "assert(not pcall(on.input,'',print) and not pcall(on.input,'node',false))\n"
        "assert(not pcall(on.signal,'',print) and not pcall(on.signal,'ai_killed',{}))\n"
        "local b,ok=on.enemy('ai/imp'); assert(ok and b~=on and #on.list()==before)\n"
        "b.spawn('ai/imp',print); assert(not pcall(b.spawn,'ai/other',print))\n"
        "local plain,bound=on.enemy('ai/other'); assert(plain==on and bound==false)\n"
        "assert(not pcall(on.enemy,native('ai/imp')))\n"
        "test_remove(); assert(not e:exists() and e:data() == nil and not e:next_think(0))\n";
    sh_script_source src = { (void *)LUA, src_list, src_read, src_release };
    const char *why = NULL;

    /* Unset, every signature counts as resolved. */
    sh_script_set_signature_check(NULL, NULL);
    CHECK(sh_script_api_row_available(SH_SCRIPT_API_GLOBAL, 0, "test_need_missing", &why) == 1 && !why);

    sh_script_set_signature_check(sig_available, sig_name);
    CHECK(sh_script_api_row_available(SH_SCRIPT_API_GLOBAL, 0, "test_need_held", &why) == 1 && !why);
    CHECK(sh_script_api_row_available(SH_SCRIPT_API_GLOBAL, 0, "test_need_missing", &why) == 0);
    CHECK(why && !strcmp(why, "\"test_need_missing\" is not available in this game build: MissingSignature was not "
                              "found"));
    CHECK(g_asked > 0);

    /* A name the check cannot give still makes one sentence. */
    sh_script_set_signature_check(sig_available, NULL);
    CHECK(sh_script_api_row_available(SH_SCRIPT_API_GLOBAL, 0, "test_need_missing", &why) == 0);
    CHECK(why && strstr(why, "is not available in this game build: an engine signature it needs was not found"));

    sh_script_set_signature_check(sig_available, sig_name);
    sh_script_set_console(output, NULL);
    sh_script_set_enemy_ops(behavior, NULL);
    CHECK(sh_script_map_start(one, 1, &src, 51, 0.0) == 1);
    sh_script_tick(0.016, 0.016);
    CHECK(sh_script_status("modneeds") == SH_SCRIPT_RUNNING);
    {
        char *line = sh_script_stop_line_dup("modneeds");
        if (line) { printf("  stop line: %s\n", line); free(line); }
    }
    sh_script_map_end();
    CHECK(starts == 1 && ends == 1);
    sh_script_set_signature_check(NULL, NULL);
}

int main(void)
{
    sh_script_engine eng = {0};
    eng.resolve = f_resolve;
    eng.spawn_id = f_spawn_id;
    eng.kind = f_kind;
    eng.slots = f_slots;
    eng.slot_spawn_id = f_slot_sid;
    sh_script_api_set_engine(&eng);
    sh_script_handles_set_resolver(f_resolve);
    CHECK(sh_script_api_add_rows(k_rows, sizeof k_rows / sizeof k_rows[0]));

    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "test_entity", test_entity);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "test_remove", test_remove);
    test_availability();
    sh_script_touch_reset();
    CHECK(sh_script_touch_stopped(12, 30) && sh_script_touch_stopped(12, 30));
    CHECK(sh_script_touch_pairs() == 1);
    CHECK(!sh_script_touch_swallow(SH_SCRIPT_TOUCH_TOUCH, 12, 31));
    CHECK(sh_script_touch_swallow(SH_SCRIPT_TOUCH_TOUCH, 12, 30));
    CHECK(sh_script_touch_swallow(SH_SCRIPT_TOUCH_UNTOUCH, 12, 30));
    CHECK(!sh_script_touch_pairs() && !sh_script_touch_swallow(SH_SCRIPT_TOUCH_UNTOUCH, 12, 30));
    CHECK(sh_script_touch_stopped(12, 30));
    CHECK(!sh_script_touch_swallow(SH_SCRIPT_TOUCH_START, 12, 30) && !sh_script_touch_pairs());

    if (g_fail) return 1;
    printf("script_api_core_runtime_test: ok\n");
    return 0;
}
