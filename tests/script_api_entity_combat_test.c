// run-tests: ..\src\backend\script\api\render\script_api_render_combat.c ..\src\backend\script\api\ai\script_api_ai_summon.c
#define main shared_combat_cases
#include "script_api_combat_test.c"
#undef main

static int push_hit(lua_State *L, void *victim)
{
    sh_script_api_push_engine_entity(L, victim);
    lua_newtable(L);
    lua_pushnumber(L, .75);
    lua_setfield(L, -2, "scale");
    return 2;
}

static int deny_hit(lua_State *L, int base, int count, void *victim)
{
    return count == 1 && lua_isboolean(L, base) && !lua_toboolean(L, base);
}

static void combat_hooks(void)
{
    float pos[3] = { 1, 2, 3 };
    sh_script_event ev = { 0 };
    run("api=1\n"
        "on.before_damage('deny',function(v,h) assert(v==ent(1) and h.scale==.75); print('filter hit'); return false end)\n"
        "on.after_damage('after',function(v,h) assert(v==ent(1) and h.scale==.75); print('after hit') end)\n"
        "on.kill('once',function(v,i) assert(v==ent(1) and i.damage_types==16); print('kill hit') end)\n");
    CHECK(sh_script_hook_dispatch_on(SH_SCRIPT_HOOK_BEFORE_DAMAGE, g_ents + 1, push_hit, deny_hit, g_ents + 1) == 1);
    CHECK(has(log_now(), "filter hit"));
    CHECK(sh_script_hook_dispatch_on(SH_SCRIPT_HOOK_AFTER_DAMAGE, g_ents + 1, push_hit, NULL, g_ents + 1) == 0);
    CHECK(has(log_now(), "after hit"));
    ev.kind = SH_SCRIPT_EV_KILL;
    ev.self = sh_script_api_handle_of(g_ents + 1);
    ev.text = "damage/rock";
    ev.extra[0] = 16;
    ev.flags = SH_SCRIPT_EVF_VEC;
    memcpy(ev.vec, pos, sizeof pos);
    CHECK(sh_script_combat_first_death(ev.self));
    CHECK(sh_script_hook_post(SH_SCRIPT_HOOK_KILL, &ev));
    CHECK(!sh_script_combat_first_death(ev.self));
    frame();
    CHECK(has(log_now(), "kill hit"));
}

int main(void)
{
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "ent", t_ent);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "add_projectile", t_add_projectile);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "put", t_put);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "post_credited", post_credited);
    sh_script_api_set_engine(&k_engine);
    sh_script_api_install(NULL, 0, NULL);
    sh_script_combat_set_engine(&k_combat);
    sh_script_combat_register();
    sh_script_handles_set_resolver(h_resolve);
    combat_hooks();
    test_damage();
    test_actor_damage();
    test_damage_landed();
    test_damage_hit_and_combat_sdk();
    test_client_realm_combat_refusals();
    test_hook_records();
    test_death_before_removal();
    run("api=1\non.map_start(function()\n"
        " local a=ent(1) assert(a:remove())\n"
        " assert(not a:damage('damage/rock'))\n"
        " assert(not a:damage_hit({amount=2,archetype='shotgun'})) end)");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    sh_script_map_end();
    CHECK(!sh_script_bytes_in_use());
    return g_fail;
}
