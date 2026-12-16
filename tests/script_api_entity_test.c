#ifdef CONTACT_FIXTURE
static void start_contacts(void)
{
    start_one("api=1\n"
        "local function see(e,other,clip) assert(other==test_ent(1) and clip==7) print('contact') return false end\n"
        "on.start_touch('in',see,{priority=5,class='player'})\n"
        "on.touch('stay',see,{def='player/sp'})\n"
        "on.untouch(test_ent(0),see)\n"
        "on.activate('switch',function(e,other) assert(other==test_ent(1)) print('activated') end)\n"
        "on.touch('delete',function() error('removed') end) on.touch('delete',nil)\n");
}
#else
/* The actors suite runs this fixture and the entity binding checks together. */
#define main original_entity_cases
#include "script_api_test.c"
#undef main

extern void sh_script_entity_combat_register(void);
static void *tables[4][285];
static int team_value, calls[285], enabled;

static int entity_class(void *p, const char *cls)
{
    int k = f_kind(p);
    if (!strcmp(cls, "idEntity")) return 1;
    if (!strcmp(cls, "idTrigger")) return p == g_ents + 3;
    if (!strcmp(cls, "idAnimatedEntity") || !strcmp(cls, "idActor"))
        return k == SH_SCRIPT_KIND_AI || k == SH_SCRIPT_KIND_PLAYER;
    return (k == SH_SCRIPT_KIND_PLAYER && !strcmp(cls, "idPlayer")) ||
           (k == SH_SCRIPT_KIND_AI && !strcmp(cls, "idAI2"));
}
static void *entity_vt(void *p)
{
    return tables[p == g_ents + 3 ? 0 : f_kind(p)];
}
static int entity_format(const char *s, char *fmt, size_t n)
{
    strcpy_s(fmt, n, "e");
    return !strcmp(s, "activate");
}
static unsigned char responds(void *p, void *def)
{
    return p && def && !strcmp(def, "activate");
}
static unsigned char parent_response(void *p, void *def)
{
    ++calls[5];
    return 0;
}
static void change_team(void *p, int n) { ++calls[45]; team_value = n; }
static int read_team(void *p) { return team_value; }
static int push_departing(lua_State *L, void *p)
{
    sh_script_api_push_engine_entity(L, p);
    return 1;
}
static int trigger_event(void *p, const char *s, const sh_script_earg *a, int n, sh_script_earg *ret, int post)
{
    if (!strcmp(s, "enable") || !strcmp(s, "disable")) enabled = !strcmp(s, "enable");
    if (!strcmp(s, "getContents") && ret) {
        *ret = sh_script_earg_int(enabled ? 0x4004 : 4);
        return 1;
    }
    if (!strcmp(s, "remove"))
        sh_script_hook_dispatch_on(SH_SCRIPT_HOOK_ENTITY_REMOVED, p, push_departing, NULL, p);
    return f_event(p, s, a, n, ret, post);
}
static void add_force(void *p, void *src, int body, const float *at, const float *f)
{
    CHECK(p == g_ents && f[2] == 7);
    if (calls[117]++) CHECK(src == g_ents + 2 && body == 3 && at[0] == 5);
    else CHECK(!src && body == 0 && at[0] == 0);
}
static void wake(void *p) { ++calls[120]; }
static void rest(void *p) { ++calls[121]; }
static int use_state(void *p, void *by, const void *trace) { return trace && by == g_ents + 2 ? 15 : 0; }
static unsigned char can_use(void *p, void *by, const void *trace, int state, void *info)
{
    CHECK(p && trace && info && state == 15 && by == g_ents + 2);
    ++calls[181];
    return 1;
}
static unsigned char direct_use(void *p, void *by) { ++calls[188]; return by == g_ents + 2; }
static unsigned char default_use(void *p, void *by) { ++calls[189]; return by == g_ents + 2; }
static unsigned char try_use(void *p, void *by, int state) { ++calls[201]; return state == 15; }

static void entity_setup(void)
{
    sh_script_engine e = k_engine;
    for (int i = 0; i < 4; i++) {
        void **v = tables[i];
        v[5] = parent_response; v[6] = responds;
        v[45] = change_team; v[46] = read_team;
        v[117] = add_force; v[120] = wake; v[121] = rest;
        v[180] = use_state; v[181] = can_use; v[183] = parent_response;
        v[188] = direct_use; v[189] = default_use; v[201] = try_use;
    }
    e.event_format = entity_format;
    e.is_class = entity_class;
    e.vtable_of = entity_vt;
    e.event = trigger_event;
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "ent", t_ent);
    sh_script_api_set_engine(&e);
    sh_script_ai_set_engine(&k_ai_engine);
    sh_script_api_install(NULL, 0, NULL);
    sh_script_entity_combat_register();
    sh_script_player_register();
    sh_script_api_register();
    sh_script_handles_set_resolver(h_resolve);
}

static void entity_cases(void)
{
    run("api=1\n"
        "on.entity_created('initial',function(e) print('creation',e:definition()) end,{class='ai',priority=2})\n"
        "on.entity_removed('gone',function(e) print('removal',e:definition()) end)\n"
        "on.map_start(function()\n"
        " local a,p,t=ent(0),ent(2),ent(3)\n"
        " assert(#entity.all()==6 and #entity.all('actor')==3 and #entity.all({class='ai',def='ai/demon/imp'})==1)\n"
        " assert(#entity.all({tag='missing'})==0 and #entity.all('missing')==0)\n"
        " assert(a:responds_to('activate') and not a:responds_to('unknown') and not a:responds_to('activate',true))\n"
        " assert(a:set_team('TEAM_FOUR') and a:team()=='TEAM_FOUR' and a:set_team(0) and a:team()=='TEAM_ONE')\n"
        " assert(t:set_enabled(true) and t:is_enabled() and t:set_enabled(false) and not t:is_enabled())\n"
        " assert(a:add_force({0,0,7}) and a:add_force({0,0,7},{5,1,2},{source=p,body=3}))\n"
        " assert(a:sleep_physics() and a:wake_physics())\n"
        " assert(t:is_usable(p) and not t:is_usable(a) and t:use(p) and t:use({activator=p,mode='default'}))\n"
        " assert(t:use(p,{mode='try'}) and not t:use(p,{mode='purchase'}))\n"
        " assert(a:alive() and not a:is_player() and p:is_player() and a:max_health()==150)\n"
        " local props=a:sh_props(); props.changed=true; assert(next(a:sh_props())==nil)\n"
        " local pid,owned=p:spawn_id(); assert(type(pid)=='number' and not owned)\n"
        " assert(a:set_health(80) and a:health()==80 and a:distance(p)==200)\n"
        " assert(a:set_velocity({1,2,3}) and a:velocity().z==3 and a:set_position({0,2,3}) and a:position().y==2)\n"
        " assert(a:set_yaw(90) and math.abs(a:yaw()-90)<.01 and a:axis().forward.y>.99)\n"
        " assert(p:view_angle_to(a) and a:current_animation() and a:animation_state('melee'))\n"
        " assert(a:force_animation('idle',.02) and not a:animation_finished() and not a:animation_event('FINISHED'))\n"
        " local b=assert(entity.spawn('props/crate',{0,0,0},35,{angles={30,90,10},args={}}))\n"
        " local id,mine=b:spawn_id(); assert(mine and id~=pid and id==b:spawn_id())\n"
        " assert(math.abs(b:axis().forward.z+.5)<.001 and b:remove() and not b:remove())\n"
        " assert(not b:team() and not b:set_team(0) and not b:responds_to('activate') and not b:is_usable(p))\n"
        " assert(not b:use(p) and not b:wake_physics() and not b:sleep_physics() and not b:add_force({0,0,1}))\n"
        " assert(not b:set_yaw(0) and not b:set_position({1,2,3}) and not b:set_velocity({1,0,0}))\n"
        " assert(not b:set_health(1) and not b:animation_state('a') and not b:force_animation('b'))\n"
        " print('checked') end)\n");
    frame(16);
    if (!has(log_now(), "checked")) printf("%s\n%s\n", stop_now(), g_log);
    CHECK(has(g_log, "checked"));
    CHECK(has(g_log, "removal\tprops/crate"));
    CHECK(has(g_log, "creation\tai/brute") && has(g_log, "creation\tai/demon/imp"));
    CHECK(!strstr(g_log, "creation\tplayer/sp"));
    const char *first = strstr(g_log, "creation\tai/brute");
    CHECK(first && !strstr(first + 1, "creation\tai/brute"));
    CHECK(calls[5] == 1 && calls[45] == 2 && calls[117] == 2 && calls[120] == 1 && calls[121] == 1);
    CHECK(calls[181] == 2 && calls[188] == 1 && calls[189] == 1 && calls[201] == 1);
    refused("api=1\non.map_start(function() ent(0):set_team(6) end)", "2", "gameTeam_t");
    refused("api=1\non.map_start(function() ent(0):use({mode='bad'}) end)", "2", "mode");
    refused("api=1\non.map_start(function() entity.all({typo=1}) end)", "2", "typo");
    refused("api=1\non.map_start(function() entity.spawn('props/crate',{0,0,0},{scale=-1}) end)", "2", "scale");
    refused("api=1\non.map_start(function() entity.spawn('props/crate',{0,0,0},{args=4}) end)", "2", "args");
    run("api=1\non.map_start(function() local e=ent(3)\n"
        " assert(e:remove() and not e:face_body(ent(1)) and not e:tint(1,1,1) and not e:glow(1,1,1)) end)");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    sh_script_api_set_engine(&k_engine);
    test_reads();
    test_writes();
    test_animation();
    test_view_angle();
    test_face_body();
    test_tint();
}

#endif
