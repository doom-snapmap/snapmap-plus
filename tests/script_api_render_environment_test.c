// run-tests: ..\src\backend\script\api\ai\script_api_ai_summon.c ..\src\backend\script\api\physics\script_api_physics_bind.c ..\src\backend\script\script_api_reflect.c ..\src\backend\script\script_reflect.c
#define SH_RENDER_FIXTURE_ONLY
#include "script_api_render_combat_test.c"

int main(void)
{
    sh_render_engine render = {0};
    sh_script_sdk_runtime rt = { fake_effect, fake_env, fake_log, fake_add_area, fake_remove_area };
    setup_render(&k_engine, &k_combat, &render);
    sh_script_set_sdk_runtime(&rt);
    checked_run(
        "assert(render.environment()==nil and render.set_environment('hell',{origin={1,2,3},yaw=90}))\n"
        "assert(render.environment()=='hell' and not pcall(render.set_environment,'unknown'))\n"
        "assert(render.clear_environment() and render.environment()==nil)\n"
        "local area=assert(render.environment_area('hell',{1,2,0},{6,5,1}))\n"
        "assert(area:remove() and area:remove())\n"
        "assert(e:recolour({primary={.5,0,0}}))\n");
    CHECK(!active_areas && released_areas == 1);
    sh_script_set_sdk_runtime(NULL);
    return finish_render();
}
