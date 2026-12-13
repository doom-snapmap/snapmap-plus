// run-tests: ..\src\backend\script\api\render\script_api_render_combat.c ..\src\backend\script\api\ai\script_api_ai_summon.c
// run-tests: ..\src\backend\script\script_event_bus.c
#define main event_bus_cases
#include "script_event_bus_test.c"
#undef main
#define CONTACT_FIXTURE
#include "script_api_entity_test.c"

int main(void)
{
    sh_script_engine eng;
    sh_script_event_bus_ops ebops;


    sh_evbus_arg a[2] = {0}, ret = {0};
    const char *events[] = { "startTouch", "touch", "untouch", "activate" };
    add_evdef(162, "activate", "e");
    add_evdef(790, "startTouch", "ei");
    add_evdef(540, "touch", "ei");
    add_evdef(541, "untouch", "ei");
    /* Populate fake entities */
    memset(g_ents, 0, sizeof g_ents);
    g_ents[0].id = 1; g_ents[0].alive = 1; g_ents[0].kind = SH_SCRIPT_KIND_PLAYER; g_ents[0].cls = "idPlayer"; g_ents[0].def = "player/sp";
    g_ents[1].id = 2; g_ents[1].alive = 1; g_ents[1].kind = SH_SCRIPT_KIND_AI;     g_ents[1].cls = "idAI2";    g_ents[1].def = "ai/demon/imp";
    g_ents[2].id = 3; g_ents[2].alive = 1; g_ents[2].kind = SH_SCRIPT_KIND_AI;     g_ents[2].cls = "idAI2";    g_ents[2].def = "ai/demon/baron";

    memset(&eng, 0, sizeof eng);
    eng.resolve = f_resolve;
    eng.spawn_id = f_spawn_id;
    eng.kind = f_kind;
    eng.slots = f_slots;
    eng.slot_spawn_id = f_slot_sid;
    eng.class_name = f_class_name;
    eng.is_class = f_is_class;
    eng.def_name = f_def_name;

    memset(&ebops, 0, sizeof ebops);
    ebops.resolve_event = f_resolve_event;
    ebops.decl_name = f_decl_name;
    ebops.read = f_read;

    sh_script_api_set_engine(&eng);
    sh_script_handles_set_resolver(f_resolve);
    sh_script_api_register();
    sh_script_event_bus_set_ops(&ebops);
    sh_script_event_bus_register();
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "test_ent", l_test_ent);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "test_fire", l_test_fire);

    start_contacts();
    a[0].type = 'e';
    a[0].value = g_ents[1].id;
    a[1].type = 'i';
    a[1].value = 7;
    for (int i = 0; i < 4; i++)
        sh_script_event_bus_intercept(g_ents, &ret, evdef_by_name(events[i]), a, fake_orig);
    CHECK(g_orig_calls == 4 && !sh_script_touch_pairs());
    {
        const char *log = read_log("moda"), *s = log;
        int n = 0;
        while ((s = strstr(s, "contact")) != NULL) { ++n; s += 7; }
        if (n != 3 || !strstr(log, "activated")) printf("%s\n", log);
        CHECK(n == 3 && strstr(log, "activated"));
    }
    sh_script_map_end();
    CHECK(!sh_script_bytes_in_use());
    return g_fail;
}
