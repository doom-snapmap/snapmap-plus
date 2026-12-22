// run-tests: ..\src\backend\script\api\ai\script_api_ai_summon.c ..\src\backend\script\api\physics\script_api_physics_bind.c ..\src\backend\script\script_api_reflect.c ..\src\backend\script\script_reflect.c
/* Use the combat suite's Lua runtime, fake entities and declarations. */
#define main original_combat_main
#include "script_api_combat_test.c"
#undef main
#include "script/api/render/render_world.h"
#include "script/api/physics/script_api_bind.h"

static void setup_render(const sh_script_engine *engine, const sh_script_combat_engine *combat,
                         const sh_render_engine *render)
{
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "ent", t_ent);
    sh_script_api_set_engine(engine);
    sh_script_api_install(NULL, 0, NULL);
    sh_script_combat_set_engine(combat);
    sh_script_combat_register();
    sh_script_handles_set_resolver(h_resolve);
    sh_render_register(render);
}

static void checked_run(const char *calls)
{
    char script[8192];
    sprintf_s(script, sizeof script, "api=1\non.map_start(function()\n"
              "local e,other,a,b = ent(0),ent(1),{0,0,0},{0,10,0}\n%s\nprint('render passed') end)", calls);
    run(script);
    if (!has(log_now(), "render passed")) {
        printf("%s\n%s\n", calls, g_log);
        CHECK(0);
    }
}

static int finish_render(void)
{
    sh_script_map_end();
    CHECK(sh_script_bytes_in_use() == 0);
    return g_fail;
}

#ifndef SH_RENDER_FIXTURE_ONLY
static int submissions;
static char ribbon;
static void *lookup(const char *type, const char *name)
{
    if (!strcmp(type, "ribbon") && !strcmp(name, "mods/" SALT "/arc")) return &ribbon;
    return c_decl(type, name);
}
static int view(const float *origin, float *eye)
{
    memcpy(eye, origin, 12);
    eye[2] += 50;
    return 1;
}
static int submit(void *emitter, int ms, const sh_render_path *p)
{
    const sh_ribbon_knot *k = p->knots;
    CHECK(ms >= 0 && p->count == 2 && p->decl == &ribbon && p->strip);
    CHECK(p->uv && k[0].width == 2 && k[1].width == 6);
    CHECK(k[1].u == 3 && k[0].flipbook && p->v[0] == .25f && p->v[1] == .75f);
    CHECK(p->material == c_decl("material", "textures/scorch"));
    if (submissions == 1) CHECK(k[0].rgba[1] == .5f && k[1].rgba[1] == 1);
    CHECK((emitter == NULL) == (submissions == 0));
    ++submissions;
    return 1;
}
static int is_fx(void *ent, const char *name)
{
    return !strcmp(name, "idEntityFx") && strstr(((fent *)ent)->def, "fx/") != NULL;
}
static unsigned char manager[0x338], tree[0xf10], actions[2 * SH_FX_ACTION_SIZE];
static float org[3], axis[9];
static int calls;
static void request(void *m, int i, const float *o, const float *a, int time, int tag, void *update, unsigned char pure)
{
    CHECK(m == manager && i == 1 && o == org && a == axis);
    CHECK(time == 12345 && tag == -1 && update == tree && pure == 1);
    calls++;
}

static void test_request(void)
{
    int *count = (int *)(actions + SH_FX_ACTION_SIZE + SH_FX_ACTION_TAG_COUNT);
    *(void **)(manager + SH_FX_MGR_ACTIONS) = actions;
    *(int *)(manager + SH_FX_MGR_ACTIONS + 8) = 2;
    *(void **)(manager + SH_FX_MGR_ANIMATOR) = tree;
    CHECK(sh_fx_request(request, manager, 1, org, axis, 12345, -1, tree, 1));
    *count = 1;
    CHECK(!sh_fx_request(request, manager, 1, org, axis, 12345, -1, tree, 1));
    *(void **)(tree + SH_FX_ANIMATOR_JOINTS) = tree;
    CHECK(sh_fx_request(request, manager, 1, org, axis, 12345, -1, tree, 1));
    CHECK(!sh_fx_request(request, manager, 2, org, axis, 12345, -1, tree, 1));
    CHECK(calls == 2);
}

int main(void)
{
    test_request();
    sh_script_engine e = k_engine;
    sh_script_combat_engine combat = k_combat;
    sh_render_engine render = {0};
    e.is_class = is_fx;
    combat.decl = lookup;
    combat.view_position = view;
    combat.draw_beam = submit;
    setup_render(&e, &combat, &render);
    checked_run(
        "local o={decl='arc',material='textures/scorch',start_width=2,end_width=6,uv_scale=3,"
        "v_range={.25,.75},flipbook={cell=2,blend=.5},view_offset={origin=a,distance=2}}\n"
        "assert(render.draw_beam(a,b,o))\n"
        "assert(e:draw_ribbon({{pos=a,color={0,.5,1},width=2},{pos=b,u=1}},o))\n"
        "assert(e:draw_ribbon_strip({{a,{1,0,0},0},{b,{1,10,0},1}},{0,1},o))\n"
        "assert(not render.draw_beam(a,b,'missing'))\n"
        "o.flipbook.cell=256; assert(not pcall(render.draw_beam,a,b,o))\n"
        "local fx=assert(render.play_effect('fx/beam_impact',a)); assert(fx:is_spawned_effect())\n"
        "assert(render.move_effect(fx,b)); assert(render.stop_effect(fx))\n"
        "local hits=render.hitscan(nil,a,b,'damage/rock',{range=32,spread=10,count=4})\n"
        "assert(#hits==4 and not pcall(render.hitscan,nil,a,b,'damage/rock',{count=0}))\n"
        "assert(not pcall(function() e:can_see_from(other,'laser_source_1',{mask='unknown'}) end))\n"
        "assert(e:can_see_from(other,'laser_source_1',{target_offset={0,1,2}})~=nil)\n");
    CHECK(submissions == 3);
    return finish_render();
}
#endif
