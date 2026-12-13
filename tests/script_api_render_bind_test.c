// run-tests: ..\src\backend\script\api\ai\script_api_ai_summon.c ..\src\backend\script\api\physics\script_api_physics_bind.c ..\src\backend\script\script_api_reflect.c ..\src\backend\script\script_reflect.c
#define SH_RENDER_FIXTURE_ONLY
#include "script_api_render_combat_test.c"

static int opacity(void *ent, float a) { return ent && a == .5f; }
static int set_vec(void *ent, const char *name, const float *v)
{
    return ent && !strcmp(name, "color") && v[0] == .5f && v[1] == .25f && v[2] == 0 && v[3] == 1;
}
int main(void)
{
    sh_render_engine render = {0};
    sh_script_bind_engine bind = {0};
    bind.set_opacity = opacity;
    bind.set_render_parm = set_vec;
    setup_render(&k_engine, &k_combat, &render);
    sh_script_bind_set_engine(&bind);
    sh_script_bind_register();
    checked_run(
        "assert(e:set_opacity(.5) and e:set_render_parm('color',{.5,.25,0}))\n"
        "assert(e:set_render_parm('color',.5,{y=.25,z=0,w=1}) and not e:set_render_parm(-1,1))\n"
        "assert(not pcall(function() e:set_render_parm('color',false) end))\n"
        "assert(not pcall(function() e:set_opacity(false) end))\n"
        "assert(not pcall(function() e:mirror_parent_looks(0) end))\n");
    return finish_render();
}
