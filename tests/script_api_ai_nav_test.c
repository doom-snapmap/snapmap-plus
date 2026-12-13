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

static uint8_t actor[0x30000];
static void *actor_vt[347];
static void *resolve_actor(uint32_t id) { return id == 1 ? actor : fake_resolve(id); }
static uint32_t actor_id(void *d) { return d == actor ? 1 : c_spawn_id(d); }
static int actor_kind(void *d) { return d == actor ? SH_SCRIPT_KIND_AI : SH_SCRIPT_KIND_PLAYER; }
static int actor_origin(void *d, float pos[3])
{
    pos[0] = d == actor ? 0 : 100;
    pos[1] = 0;
    pos[2] = 12;
    return 1;
}
static void setup(sh_script_engine *e)
{
    *(void ***)actor = actor_vt;
    e->resolve = resolve_actor;
    e->spawn_id = actor_id;
    e->kind = actor_kind;
    e->origin = actor_origin;
}

static uint8_t store[24], file[0x500], record[32];
static void *vt[57];
static short bounds[6] = {-10, -10, 0, 10, 10, 24};
static int calls;
static void *nav(void *d) { return d == actor ? store : NULL; }
static int count(void *s) { CHECK(s == store); return 3; }
static int locate(void *s, int tree, const float *p, unsigned short flags, unsigned exclude)
{
    CHECK(s == store && tree == 0 && flags == 65535 && !exclude);
    return p[0] < 10 ? 1 : 2;
}
static void *area(void *s, int id) { CHECK(s == store && id > 0 && id < 3); return record; }
static unsigned short flags(void *s, int id) { CHECK(s == store); return (unsigned short)id; }
static void *box(void *s, int id) { CHECK(s == store && id < 3); return bounds; }
static int route(void *s, int src, const float *a, int dst, const float *b, unsigned travel, unsigned short user,
                 int mask, int *time, int *reach, uint8_t use_budget, int *budget)
{
    CHECK(s == store && src == 1 && a[2] == 12 && b[2] == 12 && travel == 7 && user == 65535 && !mask);
    CHECK(!use_budget && !*budget);
    *time = 9; *reach = -1;
    return dst == 1 ? 0 : 1;
}
static float fraction(void *s, const float *p, int id, const float *q, unsigned mask)
{
    CHECK(s == store && p[0] == 0 && id == 1 && q[0] == 100 && mask == 7);
    ++calls;
    return 0.5f;
}
static uint8_t floor_point(void *s, float *t, const float *p, int id, const float *q, unsigned mask,
                           uint8_t same, uint8_t flat, uint8_t clip)
{
    CHECK(s == store && p[2] == 12 && id == 1 && q[0] == 100 && mask == 7 && !same && !flat && clip);
    t[0] = 1; t[1] = q[0]; ((int *)t)[4] = 2;
    return 1;
}
static uint8_t floor_area(void *s, float *t, const float *p, int id, const float *q, int goal, unsigned mask,
                          uint8_t same, uint8_t flat, uint8_t clip)
{
    CHECK(goal == 2);
    return floor_point(s,t,p,id,q,mask,same,flat,clip);
}
static int load_store(lua_State *L)
{
    *(void **)(store + 8) = file;
    *(int *)(file + 0x2d0) = (int)luaL_checkinteger(L, 1);
    return 0;
}

int main(void)
{
    sh_script_engine e = g_common;
    setup(&e);
    actor_vt[229] = nav;
    *(unsigned *)(actor + 0xdfd0) = 7;
    *(void ***)store = vt;
    vt[11] = locate; vt[22] = floor_area; vt[23] = floor_point; vt[24] = fraction;
    vt[28] = count; vt[29] = box; vt[32] = flags; vt[39] = route;
    vt[51] = count; vt[54] = area;
    *(void **)(file + 0x238) = *(void **)(file + 0x2c8) = *(void **)(file + 0x448) = record;
    *(int *)(file + 0x240) = 1;
    *(unsigned *)record = 7;
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "load_store", load_store);
    sh_ai_nav_register();
    exercise(&e, "api = 1\non.think('ai/brute',function(d) local p=ent(2); local v={x=0,y=0,z=90}\n"
        "assert(d:nav_trace_fraction(v)==nil and d:nav_trace(p)==nil); load_store(2)\n"
        "assert(d:nav_area()==nil and d:nav_trace_fraction(p)==nil); load_store(3)\n"
        "assert(d:nav_trace_fraction(v)==1 and d:nav_trace_fraction(p)==0.5)\n"
        "local a=d:nav_area(); assert(a.number==1 and a.center.z==12 and a.travel_flags==7)\n"
        "assert(#d:nav_areas()==2 and #d:nav_areas({limit=0})==0 and #d:nav_areas({area_flags=2})==1)\n"
        "assert(d:nav_route(1).travel_time==9 and not d:nav_route(p).reachable and not d:nav_route(3))\n"
        "assert(d:nav_trace_to_area(p).area==2 and d:nav_trace_to_area(p,2).reached)\n"
        "assert(d:nav_trace(p).position.x==100 and d:nav_trace_to_area(p,3)==nil)\n"
        "assert(not pcall(function() d:nav_areas({limit=-1}) end)); print('passed') end)\n");
    CHECK(calls == 1);
    return g_fail;
}
