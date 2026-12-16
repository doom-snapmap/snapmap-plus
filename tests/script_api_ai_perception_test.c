/* Reuse the two-mod script harness, including the real entity resolver. */
#define main legacy_ai_suite
#include "script_api_ai_test.c"
#undef main
#include "script/api/ai/script_api_ai_internal.h"

static void exercise(sh_script_engine *e, const char *source)
{
    const char *log;
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "ent", t_ent);
    sh_script_api_set_engine(e);
    sh_script_api_register();
    sh_script_handles_set_resolver(e->resolve);
    CHECK(start(source));
    tick();
    log = log_of("aaaaaaaa");
    if (!strstr(log, "passed")) { printf("%s\n", log); CHECK(0); }
    sh_script_map_end();
    files_clear();
}

static uint8_t actor[0x30000], target_player[0x46000], target_ally[0x46000];
static uint8_t faction_demon, faction_player, faction_ally;
static void *actor_vt[347], *target_vt[224];
static void *resolve_actor(uint32_t id)
{
    if (id == 1) return actor;
    if (id == 2) return target_player;
    if (id == 3) return target_ally;
    return fake_resolve(id);
}
static uint32_t actor_id(void *d)
{
    if (d == actor) return 1;
    if (d == target_player) return 2;
    if (d == target_ally) return 3;
    return c_spawn_id(d);
}
static int actor_kind(void *d) { return d == actor ? SH_SCRIPT_KIND_AI : SH_SCRIPT_KIND_PLAYER; }
static int actor_origin(void *d, float pos[3])
{
    pos[0] = d == actor ? 0 : 100;
    pos[1] = 0;
    pos[2] = 12;
    return 1;
}
static void *actor_faction(void *d)
{
    if (d == actor) return &faction_demon;
    if (d == target_player) return &faction_player;
    if (d == target_ally) return &faction_ally;
    return NULL;
}
static int faction_rel(void *f1, void *f2)
{
    if (f1 == &faction_demon && f2 == &faction_player) return 1;
    if (f1 == &faction_demon && f2 == &faction_ally) return 4;
    return 3;
}
static void setup(sh_script_engine *e)
{
    *(void ***)actor = actor_vt;
    *(void ***)target_player = target_vt;
    *(void ***)target_ally = target_vt;
    e->resolve = resolve_actor;
    e->spawn_id = actor_id;
    e->kind = actor_kind;
    e->origin = actor_origin;
}

static uint8_t game_mem[0x29a200], decl[256], event[128], machine[0x6c00], active[64], data[96];
static void *machines[1], *actions[1];
static uint8_t action_machine[0x6c00];
static int queued[1], creates, removes;
static void *game_ptr(void) { return game_mem; }
static int now_ms(int *ms) { *ms = 77; return 1; }
static void *lookup(const char *type, const char *name)
{
    return !strcmp(type,"aiEvent") && !strcmp(name,"base/misc/sound_512_1_1") ? decl : NULL;
}
static int *create_event(void *m, int *id, void *def, int now, void *src, void *inst, const float *pos, int delay)
{
    CHECK(m == game_mem + 0x29a1e0 && def == decl && now == 77 && !delay);
    CHECK(src == inst && pos[0] == 100);
    *id = ++creates;
    *(int *)(event + 0x74) = *id;
    return id;
}
static uint8_t *resolve_event(void *m, const int *id) { return m && *id == creates ? event : NULL; }
static void remove_event(void *m, const int *id) { CHECK(m && *id == 2); ++removes; }
static void receive(void *d, void *ev)
{
    CHECK(d == actor && ev == event && *(float *)(event + 0x64) == 100);
    if (creates == 1) { queued[0] = creates; *(int *)(actor + 0x22298) = 1; }
}
static float *eyes(void *d, float *out) { CHECK(d == actor); out[0] = out[1] = 0; out[2] = 49; return out; }
static uint8_t target_alive(void *actor) { return actor != NULL; }
static uint8_t enemy(void *d, void *p) { return d == actor && p == target_player; }

int sh_ai_push_enemy(lua_State *L, void *raw);
int sh_ai_push_alert(lua_State *L, void *raw);
int sh_ai_push_transition(lua_State *L, void *raw);
int sh_ai_push_stimulus(lua_State *L, void *raw);

static int check_frames(lua_State *L)
{
    site_ai_enemy enemy_frame = {actor, target_player, 3, 1, 0};
    site_ai_alert alert_frame = {actor, 4, 0};
    site_ai_transition transition_frame = {machine};
    site_ai_stimulus stimulus_frame = {actor, event, 0};
    uint8_t manager[128] = {0};
    *(uint32_t *)(actor + SH_AI_OFF_ENEMY) = 4;
    CHECK(sh_ai_push_enemy(L, &enemy_frame) == 5);
    CHECK(sh_script_api_entity(L, 1, "probe", NULL) == actor);
    CHECK(sh_script_api_entity(L, 2, "probe", NULL) == target_player);
    CHECK(sh_script_api_entity(L, 3, "probe", NULL) == fake_resolve(4));
    CHECK(lua_tointeger(L, 4) == 3 && lua_toboolean(L, 5));
    lua_settop(L, 0);
    CHECK(sh_ai_push_alert(L, &alert_frame) == 4);
    CHECK(!strcmp(lua_tostring(L, 2), "alert_cycle"));
    CHECK(!strcmp(lua_tostring(L, 3), "PAIN") && !strcmp(lua_tostring(L, 4), "COMBAT"));
    lua_settop(L, 0);
    *(void **)(machine + 0x30) = manager;
    *(void **)(manager + 0x38) = actor;
    CHECK(sh_ai_push_transition(L, &transition_frame) == 4);
    CHECK(sh_script_api_entity(L, 1, "probe", NULL) == actor && !strcmp(lua_tostring(L, 2), "behavior"));
    CHECK(!strcmp(lua_tostring(L, 3), "Run") && lua_isnil(L, 4));
    *(void **)(machine + 0x30) = NULL;
    lua_settop(L, 0);
    *(void **)(event + 8) = decl;
    *(const char **)(decl + 8) = "test_sound";
    *(uint32_t *)(event + 0x18) = 2;
    CHECK(sh_ai_push_stimulus(L, &stimulus_frame) == 5);
    CHECK(!strcmp(lua_tostring(L, 2), "test_sound"));
    CHECK(sh_script_api_entity(L, 4, "probe", NULL) == target_player);
    CHECK(lua_isnil(L, 5));
    return 0;
}

int main(void)
{
    sh_ai_event_host ops = {game_ptr, create_event, resolve_event, remove_event, faction_rel};
    sh_script_engine e = g_common;
    setup(&e);
    e.decl = lookup; e.game_time_ms = now_ms;
    actor_vt[189] = enemy; actor_vt[222] = actor_faction; actor_vt[346] = eyes; actor_vt[215] = receive;
    target_vt[222] = actor_faction;
    target_vt[219] = target_alive;
    *(float *)(target_player + 0x43bd4) = *(float *)(target_ally + 0x43bd4) = 100;
    target_player[0xce46] = 0x40; /* positive health and downed */
    *(int **)(actor + 0x22290) = queued;
    *(int *)(actor + 0x2229c) = 1;
    *(int *)(actor + 0x21958) = 3;
    *(void ***)(actor + 0x12408) = machines;
    *(int *)(actor + 0x12410) = *(int *)(actor + 0x12414) = 1;
    machines[0] = machine;
    *(void ***)(actor + 0x12480) = actions;
    *(int *)(actor + 0x12488) = *(int *)(actor + 0x1248c) = 1;
    actions[0] = action_machine;
    *(const char **)(action_machine + 0x58) = "action";
    *(void **)(action_machine + 0x60) = active;
    *(const char **)(machine + 0x58) = "behavior";
    *(void **)(machine + 0x60) = active;
    *(void **)(active + 0x30) = data;
    *(const char **)(data + 0x50) = "Run";
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "check_frames", check_frames);
    sh_ai_event_set_host(&ops);
    sh_ai_perception_register(NULL);
    exercise(&e, "api = 1\non.think('ai/brute',function(d) local p,a=ent(2),ent(3); check_frames()\n"
        "d.state.value=17; local t=d:state(); assert(t.alert_cycle=='COMBAT' and t.action=='Run' and t.behavior=='Run')\n"
        "assert(d:state('action')=='Run' and not d:state('missing') and d.state.value==17)\n"
        "assert(d:eye_position().z==49)\n"
        "local r,b,live=d:disposition(p); assert(r=='hostile' and b==true and live==false)\n"
        "local r2,b2,live2=d:disposition(a); assert(r2=='friendly' and b2==false and live2==true)\n"
        "assert(not pcall(function() d:send_stimulus({radius=-1}) end))\n"
        "assert(not d:send_stimulus('missing') and not d:send_stimulus({source=p,radius=10}))\n"
        "assert(d:send_stimulus('sound',{source=p,radius=50,volume=2}))\n"
        "assert(not d:send_stimulus({kind='sound',source=p})); print('passed') end)\n");
    CHECK(creates == 2 && removes == 1 && queued[0] == 1);
    return g_fail;
}
