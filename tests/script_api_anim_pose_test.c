// run-tests: ..\src\backend\script\script_api_reflect.c ..\src\backend\script\script_reflect.c
#include "script_pose_test.c"

static int bound;
static void *bind_group(void *const *entities, size_t n)
{
    CHECK(!bound && n == 1 && entities[0] == actor);
    ++bound;
    return actor;
}
static void unbind_group(void *group) { CHECK(group == actor && bound == 1); --bound; }
static int publish(void *g, size_t i, const struct sh_pose_driver *d, size_t n)
{
    (void)d; (void)n;
    return g == actor && i == 0;
}
static size_t sample(void *p, sh_animation_sample *s, size_t cap)
{
    size_t n = sizeof *s + sizeof *s->commands + 5;
    if (p != actor) return 0;
    if (s && cap >= n) {
        memset(s, 0, n);
        s->count = 1;
        s->tick = now;
        s->delta = 16;
        s->commands->op = SH_MD6_LEAF;
        s->commands->name = n-5;
        s->commands->weight = 1;
        s->commands->frames = 32;
        s->commands->rate = 30;
        memcpy((char *)s+n-5, "idle", 5);
    }
    return n;
}
int main(void)
{
    engine.animation_sample = sample;
    engine.pose_bind = bind_group;
    engine.pose_unbind = unbind_group;
    engine.pose_publish = publish;
    setup();
    run("api = 1\nlocal e=ent(); local m,t=e:joint_snapshot({'origin','jaw'})\n"
        "assert(t==5000 and #m==2 and m[2][4]==-4 and m[1][8]==3)\n"
        "assert(e:joint_snapshot({'bad'})==nil and not pcall(function() e:joint_snapshot({}) end))\n"
        "local a=e:animation_snapshot(); local c=a.commands[1]\n"
        "assert(a.tick==t and a.delta_ticks==16 and c.clip=='idle' and c.frames==32 and c.fps==30)\n"
        "assert(not pcall(function() anim.pose_program=nil end))\n"
        "assert(not pcall(anim.pose_program,nil,{'jaw'},{},{{1,1}}))\n"
        "assert(not pcall(anim.pose_program,nil,{'jaw'},{},{{1}},{teleport_distance=-1}))\n"
        "local p=anim.pose_program(nil,{'jaw'},{},{{1}},{teleport_distance=5})\n"
        "assert(not e:bind_pose(p,{e})); remove_actor()\n"
        "assert(e:joint_snapshot({'jaw'})==nil and e:animation_snapshot()==nil and not e:bind_pose(p,{}))\n"
        "assert(e:is_pose_bound()==nil and not e:unbind_pose())\n");
    run("api = 1\nlocal p=anim.pose_program(nil,{'jaw'},{},{{1}})\n"
        "on.spawn('test',function(e) assert(e:bind_pose(p,{})); assert(e:bind_pose(p,{}));"
        " assert(e:is_pose_bound() and e:unbind_pose() and not e:is_pose_bound()); assert(e:bind_pose(p,{})) end)\n");
    CHECK(bound == 1);
    sh_script_map_end();
    CHECK(!bound);
    return finish();
}
