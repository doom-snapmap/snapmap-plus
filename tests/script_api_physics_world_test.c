#define PHYSICS_WORLD
#include "script_api_physics_clip_test.c"

int main(void)
{
    static const ph_engine adapter={NULL,cast,material,visible,global_field,feature};
    start_physics(&k_engine);
    test_world();
    test_spatial_queries();
    test_ground_and_difficulty();
    test_trace_as_demon();
    ph_host=&adapter;
    verify("assert(physics.MASK_SHOT==0x103085 and physics.CONTENTS_WATER==4)\n"
           "assert(not pcall(function() physics.MASK_SHOT=0 end))\n"
           "local t=physics.trace(e,u,{ignore={e,ent(1)},mins=-u,maxs=u})\n"
           "assert(t.pos==e:position()*0.75+u*0.25 and t.model_feature==2 and t.surface_flags==1)\n"
           "assert(physics.trace(e,u).model_feature==1 and physics.mask('CONTENTS_WATER')==4)\n"
           "assert(physics.ground_below(z,{raise=8,depth=90})==u*8)\n"
           "assert(not pcall(physics.trace,z,u,{radius=1,mins=z,maxs=u}))\n"
           "assert(not pcall(physics.trace,z,u,{mask='missing'}))\n"
           "assert(not pcall(physics.trace,z,u,{samples=1.5}))\n"
           "assert(not pcall(physics.ground_below,z,{depth=-1}))\n"
           "assert(#physics.entities_near(e,60)>0)\n"
           "assert(not pcall(function() physics.overlap_box(z,-u) end))\n"
           "assert(not pcall(function() physics.overlap_sphere(z,-1) end))\n"
           "assert(not pcall(function() physics.sweep_capsule(z,u,-1) end))\n"
           "e:sweep_body(u); physics.note('probe'); assert(type(physics.noting())=='boolean')");
    sh_script_map_end();
    return g_fail;
}
