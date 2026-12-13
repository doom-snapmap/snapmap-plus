// run-tests: ..\src\backend\script\script_api_reflect.c ..\src\backend\script\script_reflect.c
// run-tests: ..\src\backend\script\api\render\script_api_render_combat.c ..\src\backend\script\api\ai\script_api_ai_summon.c
#include "script_pose_test.c"
#include "script/api/render/script_api_combat.h"

static int tag(void *p, const char *name, float *pos, float *axes)
{
    return !strcmp(name, "socket") && origin(p, pos) && axis(p, axes);
}

int main(void)
{
    engine.tag = tag;
    setup();
    sh_script_combat_register();
    run("api = 1\nlocal e=ent(); local p,f=e:tag('socket'); local q,x,y,z=e:tag_frame('socket')\n"
        "assert(p.x==10 and q.y==20 and f.y==1 and x.y==1 and y.x==-1 and z.z==1)\n"
        "assert(e:tag('missing')==nil and e:tag_frame('missing')==nil)\n"
        "remove_actor(); assert(e:tag('socket')==nil and e:tag_frame('socket')==nil)\n");
    return finish();
}
