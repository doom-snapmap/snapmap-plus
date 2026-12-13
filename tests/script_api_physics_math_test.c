/* Use the same Lua sandbox and fake entities as the common API suite. */
#define main common_api_suite
#include "script_api_test.c"
#undef main
#include "script/api/physics/physics.h"

static void start_physics(const sh_script_engine *engine)
{
    sh_script_api_add(SH_SCRIPT_API_GLOBAL,"ent",t_ent);
    sh_script_api_set_engine(engine);
    sh_script_ai_set_engine(&k_ai_engine);
    sh_script_api_install(NULL,0,NULL);
    sh_script_api_register();
    sh_script_handles_set_resolver(h_resolve);
    ph_register_math();
    ph_register_body();
    ph_register_clip();
}

static void verify(const char *code)
{
    char script[8192];
    sprintf_s(script,sizeof script,"api = 1\non.map_start(function()\n"
              "local e=ent(3); local v=physics.vec3; local z=v(0,0,0); local u=v(0,0,1)\n"
              "%s\nprint('passed')\nend)\n",code);
    run(script);
    if (!has(log_now(),"passed")) printf("log %s stop %s\n",g_log,stop_now());
    CHECK(has(g_log,"passed"));
}

#ifndef PHYSICS_FIXTURE
int main(void)
{
    start_physics(&k_engine);
    verify("local a=physics.vec3(3,4,0); local b=ent(3):position()\n"
           "assert(a:length()==5 and b:length()==50 and b:distance(a)==45)\n"
           "assert(a:dot(u)==0 and a:cross(u)==v(4,-3,0))\n"
           "assert(-a+a==z and 2*a-a==a and a*2/2==a and math.abs(a:normalized():length()-1)<0.0001)\n"
           "local f,r,up=physics.angle_vectors({pitch=0,yaw=90,roll=0})\n"
           "assert(math.abs(f.y-1)<0.001 and r.x>0.99 and up.z==1)\n"
           "assert(math.abs(physics.to_angles(f).yaw-90)<0.01)\n"
           "local mid=physics.slerp({pitch=0,yaw=170,roll=0},{pitch=0,yaw=-170,roll=0},0.5)\n"
           "assert(math.abs(math.abs(mid.yaw)-180)<0.01)\n"
           "assert(physics.box_contains(z,a,a) and physics.boxes_intersect(z,a,a,b))\n"
           "assert(not physics.boxes_intersect(z,a,b,b))\n"
           "assert(e:to_world(z)==b and e:to_local(b)==z and e:to_local(a,true)==a)\n"
           "assert(not pcall(function() return a/0 end))\n"
           "assert(not pcall(physics.to_angles,z) and not pcall(physics.box_contains,a,z,u))\n"
           "assert(not pcall(physics.vec3,1,2,'3'))");
    sh_script_map_end();
    return g_fail;
}
#endif
