// run-tests: ..\src\backend\script\api\ui\script_api_ui_hud.c ..\src\backend\script\api\player\script_api_player_camera.c ..\src\backend\script\api\ai\script_api_ai_summon.c ..\src\backend\script\api\physics\script_api_physics_bind.c ..\src\backend\script\script_api_reflect.c ..\src\backend\script\script_reflect.c
#define SH_UI_FIXTURE_ONLY
#include "script_api_ui_hud_test.c"

int main(void)
{
    setup_ui();
    run("api=1\nlocal a,b={0,0,0},{2,3,4}\n"
        "assert(not draw3d.line(a,b) and not draw3d.box(a,b) and not draw3d.sphere(a,1) and not draw3d.arrow(a,b))\n"
        "on.hud_paint('shape',function(hud)\n"
        " assert(draw3d.line(a,b,nil,false) and draw3d.box(a,b))\n"
        " assert(draw3d.sphere(a,1,{segments=8,depth_test=false,color={1,0,0}}))\n"
        " assert(draw3d.arrow(a,b) and not draw3d.sphere(a,0))\n"
        " assert(not pcall(draw3d.sphere,a,1,{unknown=1}))\n"
        " print('3D paint') end)");
    CHECK(has(log_now(), "3D paint"));
    CHECK(sh_script_draw3d_line_count() >= 40);
    CHECK(sh_script_draw3d_line_depth(0) == 0 && sh_script_draw3d_line_depth(1) == 1);
    CHECK(sh_script_draw3d_line_depth(13) == 0);
    return finish_ui();
}
