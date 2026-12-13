#define PHYSICS_FIXTURE
#include "script_api_physics_math_test.c"

static void *slots[85], *joints[1], *bodies[2], *joint_slots[6];
static unsigned char physics[0x500], model[0x118], joint[0x180], limbs[2][0x300];
static int active=1, forces, actions;
static float mass=5, pos[3], vel[3], axes[9]={1,0,0,0,1,0,0,0,1};
static ph_contact contact;
static int mover(void *ent, const char *cls)
{
    return ent==g_ents+3 && (!strcmp(cls,"idMover") || !strcmp(cls,"idAnimatedEntity") || !strcmp(cls,"idEntity"));
}
static void *lookup(void *ent, const char **type)
{
    *type=active==2 ? "idPhysics_AF" : "idPhysics_RigidBody";
    return ent==g_ents+3 ? physics : NULL;
}
static int body_count(void *p) { (void)p; return active; }
static void *clip(void *p, int i) { (void)p; (void)i; return model; }
static float get_mass(void *p,int i) { (void)p; if (active!=2) return mass;
    if (i<0) return PH_AT(float,limbs[0],0x58)+PH_AT(float,limbs[1],0x58);
    return PH_AT(float,limbs[i],0x58); }
static void set_mass(void *p,float m,int i) { (void)p; (void)i; if (active==1) mass=m; }
static void vector(void *p,const float *v,int i) { (void)p; (void)i; memcpy(vel,v,12); }
static void position(void *p,const float *v,int i) { (void)p; (void)i; memcpy(pos,v,12); }
static void orientation(void *p,const float *a,int i) { (void)p; (void)i; memcpy(axes,a,36); }
static float *get_vector(void *p,float *v,int i) { (void)p; (void)i; memcpy(v,vel,12); return v; }
static const float *get_position(void *p,int i) { (void)p; (void)i; return pos; }
static const float *get_axis(void *p,int i) { (void)p; (void)i; return axes; }
static void rotate(void *p, const ph_rotation *r,int i) { (void)p; (void)i; CHECK(r->degrees==45 && r->axis[2]==1); }
static void impact(void *p,int i,const float *x,float *o) { (void)p; (void)i; (void)x; o[0]=0.5f; o[15]=7; }
static void apply(void *p,int i,const float *x,const float *v)
{ (void)p; CHECK(i>=0 && x[0]==0 && v[2]==1); ++forces; }
static void change(void *p) { (void)p; ++actions; }
static int yes(void *p) { (void)p; return 1; }
static void cast_body(void *p,ph_trace *t,void *d,void *other,uint32_t pass)
{ (void)p; (void)d; (void)other; CHECK(pass==SH_SCRIPT_SPAWN_ID_NONE); t->fraction=0.5f; t->contact=contact; }
static uint32_t contents(void *p,void *other,uint32_t mask) { (void)p; CHECK(other==model); return mask; }
static void off(void *p) { (void)p; model[8]=0; }
static void enable(void *p) { (void)p; model[8]=1; }
static void *get_contact(void *p,int i) { (void)p; CHECK(!i); return &contact; }
static void *resting(void *p,int i) { CHECK(!i); PH_AT(uint32_t,p,0x10)=g_ents[3].id; return p; }
static int ground(void *p,uint32_t other,int i) { (void)p; return other==g_ents[0].id && i<1; }
static uint32_t *blocked(void *p,uint32_t *sid) { (void)p; *sid=g_ents[0].id; return sid; }
static void friction(void *p,float a,float b,float c)
{ PH_AT(float,p,0xe8)=a; PH_AT(float,p,0xec)=b; PH_AT(float,p,0xf0)=c; }
static void bounce(void *p,float x) { PH_AT(float,p,0xfc)=x; }
static void inertia(void *p,const float *v) { memcpy(&PH_AT(float,p,0x100),v,12); }
static void suppress(void *p,int x) { PH_AT(unsigned char,p,0x16c)=(unsigned char)(4*x); }
static void endpoint1(void *p,void *v) { PH_AT(void *,p,0x18)=v; }
static void endpoint2(void *p,void *v) { PH_AT(void *,p,0x20)=v; }
static void center(void *p,float *v) { (void)p; v[2]=12; }
static int remove_body(lua_State *L) { (void)L; active=0; return 0; }

int main(void)
{
    static const ph_engine adapter={lookup};
    sh_script_engine e=k_engine;
    e.is_class=mover;
    start_physics(&e);
    ph_host=&adapter;
    sh_script_api_add(SH_SCRIPT_API_GLOBAL,"remove_body",remove_body);
    PH_AT(void **,physics,0)=slots;
    slots[2]=clip; slots[3]=body_count; slots[4]=set_mass; slots[5]=get_mass;
    slots[12]=position; slots[13]=orientation; slots[15]=rotate;
    slots[16]=get_position; slots[17]=get_axis; slots[19]=slots[20]=vector; slots[21]=slots[22]=get_vector;
    slots[31]=impact; slots[32]=slots[33]=apply; slots[34]=slots[35]=slots[59]=slots[83]=change;
    slots[37]=slots[52]=slots[57]=slots[60]=slots[84]=yes;
    slots[42]=slots[43]=cast_body; slots[44]=contents; slots[45]=off; slots[46]=enable;
    slots[53]=get_contact; slots[58]=resting; slots[61]=slots[62]=ground; slots[70]=blocked;
    slots[78]=friction; slots[79]=bounce; slots[80]=inertia; slots[82]=suppress;
    model[8]=1;
    contact.surface_type=6;
    verify("local b=e:physics_body(); assert(b:exists() and b==e:physics_body(0) and b:owner()==e)\n"
           "assert(e:body_count()==1 and not e:physics_body(1) and b:body_index()==0 and not b:body_name())\n"
           "assert(b:mass()==5 and e:set_mass(12) and b:set_mass(8) and e:mass()==8)\n"
           "assert(b:set_position(u) and b:position()==u and b:set_velocity(u) and b:velocity()==u)\n"
           "assert(b:set_angular_velocity(z) and b:angular_velocity()==z)\n"
           "assert(b:set_angles({pitch=0,yaw=90,roll=0}) and math.abs(e:angles().yaw-90)<0.01)\n"
           "assert(b:rotate(z,u,45) and e:impact_info(z).velocity.z==7)\n"
           "assert(e:apply_impulse(u,z) and b:add_force(u) and e:wake_physics() and b:sleep_physics())\n"
           "assert(e:is_pushable() and e:drop_to_floor() and e:is_outside_world())\n"
           "assert(e:sweep(u,b).fraction==0.5 and e:sweep_rotation(z,u,15).surface_type==6)\n"
           "assert(e:touching_contents(7,b)==7 and e:collision_model().enabled)\n"
           "assert(e:contacts()[1].surface_type==6 and e:resting_entities()[1]==e and e:wake_resting())\n"
           "assert(b:is_on_ground() and physics.is_on_ground(e) and physics.is_on_ground(e,ent(0)) and not physics.is_on_ground(e,ent(0),2))\n"
           "assert(e:blocked_by()==ent(0))\n"
           "assert(e:is_solid() and e:set_solid(false) and not e:is_solid())\n"
           "assert(e:set_friction(0.25,0.5,1)); local x,y,c=e:friction(); assert(x==0.25 and y==0.5 and c==1)\n"
           "assert(e:set_bounce(0.5) and e:bounce()==0.5 and e:set_no_impact(true) and e:no_impact())\n"
           "assert(e:set_inertia_scale(v(1,2,3)) and e:inertia_scale().z==3)\n"
           "assert(not pcall(function() e:set_bounce(2) end) and not pcall(function() b:set_mass(0) end))\n"
           "assert(not pcall(function() e:physics_body(-1) end) and not pcall(function() e:set_solid(1) end))");
    sh_script_map_end();
    CHECK(mass==5 && model[8] && !physics[0x16c] && !PH_AT(float,physics,0xfc));
    CHECK(forces==2 && actions==4);

    {
        site_physics_physics_update step={physics,16,5000,1,0};
        void *cb[2]={NULL,g_ents+3};
        float incoming[]={1,2,3};
        ph_trace hit={0};
        site_physics_collide collision={cb,42,&hit,incoming,0,0};
        run("api = 1\n"
            "on.physics_update('body_step',function(x,dt,t,changed)\n"
            " assert(x==ent(3) and dt==0.016 and t==5 and changed); print('step ok') end)\n"
            "on.collide('body_contact',function(x,id,h,v)\n"
            " assert(x==ent(3) and id==42 and h.fraction==0.5 and v:dot(v)==14); print('collision ok') end)\n");
        PH_AT(uint32_t,physics,0x10)=g_ents[3].id;
        hit.fraction=0.5f;
        sh_script_hook_dispatch(SH_SCRIPT_HOOK_PHYSICS_UPDATE,ph_push_physics_update,NULL,&step);
        sh_script_hook_dispatch(SH_SCRIPT_HOOK_COLLIDE,ph_push_collide,NULL,&collision);
        CHECK(has(log_now(),"step ok") && has(g_log,"collision ok"));
        sh_script_map_end();
    }
    active=2;
    PH_AT(void **,physics,0xf8)=bodies; PH_AT(void **,physics,0x110)=joints; PH_AT(int,physics,0x118)=1;
    bodies[0]=limbs[0]; bodies[1]=limbs[1]; joints[0]=joint;
    PH_AT(float,limbs[0],0x58)=3;
    PH_AT(float,limbs[1],0x58)=3;
    PH_AT(float,limbs[1],0x6c)=4;
    PH_AT(const char *,limbs[1],8)="arm";
    PH_AT(void **,joint,0)=joint_slots; PH_AT(const char *,joint,0x10)="elbow";
    joint_slots[1]=endpoint1; joint_slots[2]=endpoint2; joint_slots[5]=center;
    endpoint1(joint,bodies[0]); endpoint2(joint,bodies[1]);
    verify("local a,b,c=e:joint_bodies('elbow'); assert(a:body_index()==0 and b:body_name()=='arm' and c.z==12)\n"
           "assert(e:mass()==6 and e:set_mass(12) and b:set_mass(6) and b:mass()==6 and not e:set_joint_bodies('elbow',a,a))\n"
           "assert(not pcall(function() e:set_joint_bodies('elbow',e,a) end))\n"
           "assert(b:set_friction(0.5,0.75,1) and b:friction()==0.5 and b:set_bounce(0.25) and b:bounce()==0.25)\n"
           "assert(e:set_joint_bodies('elbow',b,a) and e:joint_bodies('elbow')==b)");
    CHECK(PH_AT(void *,joint,0x18)==bodies[1] && PH_AT(float,limbs[1],0x6c)==8);
    sh_script_map_end();
    CHECK(PH_AT(void *,joint,0x18)==bodies[0] && PH_AT(float,limbs[1],0x58)==3);
    verify("local b=e:physics_body(1); remove_body(); assert(not b:exists() and b:mass()==nil and b:set_mass(3)==false)");
    sh_script_map_end();
    return g_fail;
}
