// run-tests: ..\src\backend\script\script_api_reflect.c ..\src\backend\script\script_reflect.c

/* Reuse the articulated figure and sync participant reflection fixture. */
#define main legacy_body_suite
#include "script_api_body_test.c"
#undef main
#include "mod_anim_events.h"

static int remove_body(lua_State *L)
{
    (void)L;
    g_body_removed = 1;
    return 0;
}

static void test_authored_events(void)
{
    static const char *const cases[] = {
        "events { anim \"idle\" { event \"ae_cameraCVarFloat\" { } } }",
        "event AE_CameraCVarString { }",
        "/* marker */ event \"ae_setAchievement\" { }",
        "event \"ae_setAchievementExtra\" {} // ae_cameraCVarFloat\n"
        "/* ae_cameraCVarString */ event \"ae_playSound\" { }"
    };
    const char *expect[] = {"ae_cameraCVarFloat", "ae_cameraCVarString", "ae_setAchievement", NULL};
    for (int i = 0; i < 4; ++i) {
        const char *found = mb_forbidden_anim_event(cases[i], strlen(cases[i]));
        CHECK(expect[i] ? found && !strcmp(found, expect[i]) : !found);
    }
}

int main(void)
{
    test_authored_events();
    g_engine_fake.resolve = f_resolve;
    g_engine_fake.spawn_id = f_spawn_id;
    g_engine_fake.slots = f_slots;
    g_engine_fake.slot_spawn_id = f_slot_spawn_id;
    g_engine_fake.kind = f_kind;
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "ent", t_ent);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "remove_body", remove_body);
    sh_script_api_set_engine(&g_engine_fake);
    sh_script_api_install(NULL, 0, NULL);
    sh_script_api_reflect_register();
    sh_script_api_reflect_set(&k_host, &k_ops);
    sh_script_api_body_register();
    sh_script_api_body_set_delete(fake_delete);
    sh_script_api_body_set_gravity(fake_gravity);
    sh_script_handles_set_resolver(h_resolve);
    run("api = 1\nlocal b=ent(0); local d,i,s=b:sync_partner()\n"
        "assert(d==ent(1) and i==ent(2) and s==ent(3) and ent(4):sync_partner()==nil)\n"
        "assert(b:ragdoll_gravity_factor()==1 and b:ragdoll_gravity(0.5))\n"
        "assert(b:ragdoll_gravity_factor()==0.5 and not ent(4):ragdoll_gravity(1))\n"
        "local names=b:ragdoll_constraints(); assert(#names==3 and names[2]=='cshead_head_part01_md')\n"
        "assert(not ent(4):ragdoll_constraints() and b:break_constraint(names[2]) and #b:ragdoll_constraints()==2)\n"
        "assert(not b:break_constraint('cshead_head_part01_md'))\n"
        "remove_body(); assert(b:sync_partner()==nil and not b:break_constraint('x'))\n"
        "assert(not b:ragdoll_constraints() and not b:ragdoll_gravity(1) and b:ragdoll_gravity_factor()==nil)\n", 1);
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    if (g_fail) puts(log_now());
    CHECK(g_delete_runs == 1);
    sh_script_map_end();
    CHECK(!sh_script_bytes_in_use());
    return g_fail;
}
