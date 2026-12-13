// run-tests: ..\src\backend\mp_json.c ..\src\backend\modmap.c
#include "script/api/snapmap/script_api_snapmap_test.h"

static int elapsed, inputs, hooks, signals;
static void *target;
static int link_ai(void *ai, void *enc) { return ai == &ents[2] && enc == &ents[1]; }
static int play(void *tl, void *by) { elapsed = 0; return tl == &ents[3]; }
static int stop(void *tl) { elapsed = -1; return 1; }
static int pause_tl(void *tl) { return elapsed >= 0; }
static int seek(void *tl, int ms) { elapsed = ms; return 1; }
static int time_ms(void *tl) { return elapsed; }
static void *spawn(const char *def, const float *p, float yaw, const char **why)
{
    CHECK(!strcmp(def, "snapmaps/action/logic/fire"));
    return &ents[4];
}
static int is_class(void *ent, const char *cls) { return ent == &ents[4] && !strcmp(cls,"idSnapMapAction"); }
static int wired(void *action, const char *def, void *ent) { return action == &ents[4] && ent == target; }
static void add_target(void *action, void *ent) { CHECK(!target); target = ent; }
static int slots(void) { return 5; }
static uint32_t id_at(int i) { return i + 1; }
static void deliver(void *action, void *by) { CHECK(target == &ents[1] && by == &ents[2]); ++inputs; }
static int mark(lua_State *L) { ++hooks; return 0; }
static const char *typed[] = { "ai_killed", "ai_hurt", "player_killed", "player_revived", "player_hurt",
                            "demon_player_killed", "droppable_pickup", "droppable_drop", "player_incapacitated" };
static int number(const char *name)
{
    static const int numbers[] = { 2, 3, 18, 20, 25, 28, 37, 38, 21 };
    for (int i = 0; i < 9; ++i) if (!strcmp(name, typed[i])) return numbers[i];
    return !strcmp(name, "logic_fired") ? 8 : -1;
}
static int hidden, removed;
static int post(void *ent, const char *name, const sh_script_earg *args, int n, sh_script_earg *ret, int queued)
{
    CHECK(ent == &ents[4] && queued);
    if (!strcmp(name, "hide")) ++hidden;
    else if (!strcmp(name, "remove")) ++removed;
    else CHECK(0);
    return 1;
}
static int signal_fire(void *ent, int n, void *by) { ++signals; return n == 8; }
static int player(lua_State *L, void *ctx) { sh_script_api_push_engine_entity(L, &ents[2]); return 1; }

int main(void)
{
    sh_script_snapmap_engine sm = { link_ai, play, stop, pause_tl, pause_tl, seek, time_ms, wired, add_target, deliver };
    sh_script_game_ops game = {0};
    char def[128];
    const char *why;
    for (int i = 0; i < 9; ++i) {
        CHECK(sh_policy_signal_allows(typed[i], SH_POLICY_WANT_OBSERVE, &why));
        CHECK(!sh_policy_signal_allows(typed[i], SH_POLICY_WANT_RUN, &why));
    }
    /* A convenience wrapper in another module must not take a stock
     * action out of the input policy. The two unusable editor rows stay out. */
    {
        const char *pins[] = { "snapmaps/action/audio/play", "snapmaps/action/light/turn_on",
                               "snapmaps/action/filters/filter", "snapmaps/editor_only/placeholder_input" };
        for (int i = 0; i < 4; ++i) {
            const sh_api_event_policy *rule = sh_policy_find(sh_policy_table_of(SH_POLICY_NODE), pins[i]);
            CHECK(rule && (i < 2 ? (rule->call & SH_API_CALL_RUN) : (!rule->call && rule->reason)));
        }
    }
    CHECK(sh_script_snapmap_pin("action/player/save_player_restore_point", def, sizeof def));
    CHECK(!strcmp(def, "snapmaps/action/player/save_restore_point"));
    CHECK(sh_script_snapmap_pin("listener/world/matchl_started", def, sizeof def));
    CHECK(!strcmp(def, "snapmaps/listener/world/match_started"));
    sh_script_snapmap_set_engine(&sm);
    game.signal_number = number;
    game.signal_fire = signal_fire;
    sh_script_api_game_set(&game);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "mark", mark);
    test_engine.spawn = spawn;
    test_engine.event = post;
    test_engine.is_class = is_class;
    test_engine.slots = slots;
    test_engine.slot_spawn_id = id_at;
    start("api = 1\n"
          "on.before_snapmap_action('stop',function(a,b,i) mark() return false end)\n"
          "on.wire('wire',function(a,b) assert(a==ent(1) and b==ent(2)) mark() end)\n"
          "on.save('save',function(p) assert(p==ent(2)) mark() end)\n"
          "on.restore('restore',function(p) assert(p==ent(2)) mark() end)\n"
          "for _,k in ipairs({'ai_killed','ai_hurt','player_killed','player_revived','player_hurt',"
          "'demon_player_killed','droppable_pickup','droppable_drop','player_incapacitated'}) do\n"
          "on.signal(k,function(e,a) assert(e==ent(1) and a==ent(2)) mark() end) end\n"
          "on.map_start(function()\n"
          "local e,a,t=ent(1),ent(2),ent(3)\n"
          "assert(a:link_encounter(e)) assert(t:timeline_play(a) and t:timeline_pause() and t:timeline_resume())\n"
          "assert(t:timeline_seek(150) and t:timeline_elapsed()==150 and t:timeline_stop())\n"
          "assert(e:signal('logic_fired',a) and not pcall(function() e:signal('ai_killed') end))\n"
          "local ok,why=pcall(function() e:input('editor_only/placeholder_input') end)\n"
          "assert(not ok and why:find('editor%-only pin'))\n"
          "assert(not pcall(function() e:input('action/missing') end))\n"
          "assert(e:input('action/logic/fire',a) and e:input('snapmaps/action/logic/fire',a)) end)\n");
    running();
    CHECK(inputs == 2 && signals == 1 && hidden == 1);
    CHECK(!sh_script_snapmap_action_check(1, 2, "def", "idSnapMapAction", ""));
    sh_script_snapmap_wire(&ents[1], &ents[2]);
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_SAVE, player, NULL, NULL);
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_RESTORE, player, NULL, NULL);
    running();
    CHECK(hooks == 4);
    for (int i = 0; i < 9; ++i) sh_script_game_signal_seen(&ents[1], typed[i], &ents[2]);
    sh_script_api_frame();
    sh_script_tick(0.016, 0.016);
    running();
    CHECK(hooks == 13 && removed == 0);
    sh_script_map_end();
    CHECK(removed == 1);
    return fail;
}
