#define main phase_suite
#include "script_phase1_test.c"
#undef main

static int one_peer(void) { return 1; }

int main(void)
{
    sh_script_engine eng = {0};
    sh_script_bind_engine beng = {
        b_bind, b_bind_joint, b_bind_tag, b_unbind, b_parent, b_children,
        b_set_opacity, b_set_render_parm, b_render_model, b_ensure_hooks
    };
    sh_script_source src = { NULL, src_list, src_read, src_release };
    sh_script_mod_desc mod = { "testmod1", "Test Mod" };
    sh_script_handle h_parent, h_child;

    eng.resolve = f_resolve;
    eng.spawn_id = f_spawn_id;
    eng.kind = f_kind;
    eng.slots = f_slots;
    eng.slot_spawn_id = f_slot_sid;
    eng.event = f_event;
    sh_script_api_set_engine(&eng);
    sh_script_handles_set_resolver(f_resolve);
    sh_script_api_entity_register();
    sh_script_bind_set_engine(&beng);
    sh_script_bind_register();

    memset(g_ents, 0, sizeof g_ents);
    g_ents[0].id = 101; g_ents[0].alive = 1; g_ents[0].kind = SH_SCRIPT_KIND_AI; g_ents[0].model = (void *)0x12340000;
    g_ents[1].id = 102; g_ents[1].alive = 1; g_ents[1].kind = SH_SCRIPT_KIND_OTHER; g_ents[1].model = (void *)0x56780000;
    g_ents[2].id = 103; g_ents[2].alive = 1; g_ents[2].kind = SH_SCRIPT_KIND_PLAYER; g_ents[2].model = (void *)0x9ABC0000;


    g_test_src =
        "api = 1\n"
        "local master\n"
        "on.spawn('parent',function(p) master=p end)\n"
        "on.spawn('child',function(c)\n"
        " assert(c:bind(master,false) and c:parent()==master and master:children()[1]==c)\n"
        " assert(c:unbind() and not c:parent())\n"
        " assert(c:bind_to_joint(master,'head') and c:unbind())\n"
        " assert(not pcall(function() c:bind_to_tag(master,'foo',7) end))\n"
        " assert(c:bind_to_tag(master,'socket',true))\n"
        "end)\n";
    CHECK(sh_script_map_start(&mod,1,&src,42,0)==1);
    h_parent=sh_script_handles_add_named(0,101,"mods/testmod1/parent",NULL);
    h_child=sh_script_handles_add_named(0,102,"mods/testmod1/child",NULL);
    CHECK(h_parent && h_child);
    sh_script_tick(0.016,0.016);
    CHECK(!strcmp(g_ents[1].bound_tag,"socket"));
    CHECK(g_ents[1].master==g_ents && g_ents[1].oriented);
    sh_script_map_end();
    CHECK(!sh_script_dev_locked());
    sh_script_set_realm(SH_API_REALM_CLIENT);
    CHECK(sh_script_dev_locked());
    sh_script_set_realm(SH_API_REALM_SERVER);
    sh_script_set_remote_peers(one_peer);
    CHECK(sh_script_dev_locked());
    g_ents[1].id = 0x1000066;
    sh_script_earg a = sh_script_earg_entity(g_ents);
    CHECK(!sh_script_api_shared_actor(g_ents));
    CHECK(sh_script_api_shared_actor(g_ents + 1));
    CHECK(!sh_script_api_can_reference(g_ents + 1, g_ents));
    CHECK(sh_script_api_can_reference(g_ents, g_ents + 1));
    CHECK(!sh_script_api_event(g_ents + 1, "setOwner", &a, 1, NULL));
    CHECK(!sh_script_api_post(g_ents + 1, "bindToJointFlags", &a, 1));
    g_ents[1].master = NULL;
    g_test_src =
        "api = 1\n"
        "local m\n"
        "on.spawn('parent',function(p) m=p end)\n"
        "on.spawn('child',function(c)\n"
        " assert(m and not c:bind(m) and not c:bind_to_joint(m,'head') and not c:bind_to_tag(m,'socket'))\n"
        "end)\n";
    CHECK(sh_script_map_start(&mod,1,&src,43,0)==1);
    CHECK(sh_script_handles_add_named(0,101,"mods/testmod1/parent",NULL));
    CHECK(sh_script_handles_add_named(0,0x1000066,"mods/testmod1/child",NULL));
    sh_script_tick(0.016,0.016);
    CHECK(!g_ents[1].master);
    sh_script_map_end();
    sh_script_set_remote_peers(NULL);
    return g_fail;
}
