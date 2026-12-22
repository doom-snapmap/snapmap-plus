/* Run the generated rows against synthetic native records, and the embedded
 * Lua library against a deterministic pair of host and presentation realms. */
#include "script/api/snapmap/script_api_snapmap_test.h"
#include "script/api/physics/physics.h"
#include "script/api/audio/script_api_audio.h"
#include "script/world_modules_registry.h"
#include "script/script_sdk.h"
#include "../src/third_party/lua/lualib.h"

#define AT(t,p,o) (*(t *)((unsigned char *)(p)+(o)))
static unsigned char mover[0x5100], clip[0xf0], sound[0x140];
static void *vtable[72];
static float pos[3], facing[9]={1,0,0,0,1,0,0,0,1}, vel[3];
static float view[3]={20,45,5};
static int blocked, reject, writes, gone, done, ended, reloaded;
static lua_Integer generation;
static int actor_kind(void *p) { return p==&ents[4] ? SH_SCRIPT_KIND_PLAYER : kind(p); }
static uint32_t actor_id(void *p) { return p==mover ? 1 : sid(p); }
static int get_velocity(void *p,float *v) { (void)p; memcpy(v,vel,sizeof vel); return 1; }
static int set_velocity(void *p,const float *v)
{
    (void)p;
    if (reject && v[0]==10) return 0;
    memcpy(vel,v,sizeof vel);
    return 1;
}
static void *live(uint32_t id) { return id==1 ? (gone ? NULL : mover) : resolve(id); }
static int slots(void) { return 2; }
static uint32_t slot(int n) { return n==1 ? 1 : SH_SCRIPT_SPAWN_ID_NONE; }
static int isa(void *p,const char *cls) { return p==mover && !strcmp(cls,"idMover"); }
static int def(void *p,char *out,size_t cap) { return p==mover && !strcpy_s(out,cap,"func/mover"); }
static int origin(void *p,float *v) { (void)p; memcpy(v,pos,sizeof pos); return 1; }
static int axis(void *p,float *v) { (void)p; memcpy(v,facing,sizeof facing); return 1; }
static int place(void *p,const float *v,const float *a)
{
    (void)p; writes++; memcpy(pos,v,sizeof pos);
    if (a) memcpy(facing,a,sizeof facing);
    return 1;
}
static int hp(void *p,float *v,float *m) { (void)p; *v=*m=100; return 1; }
static int sweep(void *p,const float *to,sh_script_trace *hit)
{
    (void)p;(void)to; hit->fraction=blocked ? .5f : 1; return 1;
}
static uint32_t *blocker(void *p,uint32_t *id) { (void)p; *id=SH_SCRIPT_SPAWN_ID_NONE; return id; }
static int event(void *p,const char *name,const sh_script_earg *a,int n,sh_script_earg *r,int post)
{
    (void)p;(void)n;(void)post;
    if (!strcmp(name,"getPlayerHealth") || !strcmp(name,"getPlayerMaxHealth")) *r=sh_script_earg_int(100);
    else if (!strcmp(name,"getViewAngles")) *r=sh_script_earg_vec(view);
    else if (!strcmp(name,"setViewAngles")) {
        CHECK(a->type=='a');
        memcpy(view,a->v,sizeof view);
    } else if (!strcmp(name,"getLinearVelocity")) *r=sh_script_earg_vec(vel);
    else if (!strcmp(name,"setLinearVelocity")) {
        if (reject && a->v[0]==7) return 0;
        memcpy(vel,a->v,sizeof vel);
    } else if (!strcmp(name,"isMoving") || !strcmp(name,"isRotating")) *r=sh_script_earg_int(0);
    else return 0;
    return 1;
}

static int control(lua_State *L)
{
    switch ((int)lua_tointeger(L,1)) {
    case 1: blocked=1; break;
    case 2: CHECK(!writes); blocked=0; reject=1; break;
    case 3: CHECK(pos[0]==0 && facing[0]==1 && vel[0]==0); reject=0; break;
    case 4: CHECK(pos[0]==4 && facing[1]>.99 && vel[0]==7); done++; break;
    case 5: ended++; break;
    case 6: sh_audio_world_fixture(NULL); break;
    case 7: reject=1; break;
    case 8: CHECK(pos[0]==4 && vel[0]==7 && view[0]==20 && view[1]==45 && view[2]==5); reject=0; break;
    case 9: CHECK(pos[0]==8 && vel[0]==10 && view[0]==20 && view[1]==180 && view[2]==5); break;
    case 10: generation=luaL_checkinteger(L,2); break;
    case 11: CHECK(luaL_checkinteger(L,2)>generation); reloaded++; break;
    }
    return 0;
}

static void snapshot(int status)
{
    static const int pairs[8][2]={{1,2},{-2,1},{-1,-2},{2,-1},{-1,2},{2,1},{1,-2},{-2,-1}};
    unsigned char edit[0x780]={0},rows[9][0x98]={0},decl[0x100]={0},entry[0x180]={0};
    unsigned char build[0x80]={0},mods[9][0x40]={0},file[0x60]={0},out[0x30]={0};
    void *wrapper=decl,*records[]={entry},*emitted[]={NULL,out,out};
    const char *source[]={NULL,"lift"},*result[]={NULL,"0_short/func/mover_7"};
    int offsets[11]={0,1,1,1,1,1,1,1,1,1,2},index[]={0,0};
    AT(void *,edit,0x750)=rows; AT(int,edit,0x758)=9;
    AT(void *,edit,0x720)=offsets; AT(int,edit,0x728)=11;
    AT(void *,edit,0x708)=index; AT(int,edit,0x710)=2;
    AT(void *,edit,0x6a0)=records; AT(int,edit,0x6a8)=1;
    AT(void *,entry,0x158)=source; AT(int,entry,0x16c)=7;
    AT(char *,decl,8)="maps/modules/mods/snaptest/test.decl";
    float box[]={-1,-2,-3,1,2,3};
    memcpy(decl+0xa0,box,sizeof box);
    for (int i=0;i<8;i++) {
        AT(void *,rows[i],0)=&wrapper; rows[i][0x30]=1;
        AT(float,rows[i],12)=100.f*i; AT(int,rows[i],24)=i;
        float x=(float)abs(pairs[i][0]),y=(float)abs(pairs[i][1]);
        float bounds[]={100.f*i-x,-y,-3,100.f*i+x,y,3};
        memcpy(mods[i],bounds,sizeof bounds);
    }
    AT(void *,build,0)=file; AT(void *,build,0x58)=mods; AT(int,build,0x60)=9;
    AT(void *,file,0x48)=emitted; AT(int,file,0x50)=3;
    AT(void *,out,0x20)=result;
    sh_world_capture(edit);
    memset(rows,0,sizeof rows);
    sh_world_finish(build,status);
}

static void sound_tree(void)
{
    static float plane[]={1,0,0,0};
    static uint16_t nodes[]={0,0,0,0,0,0,0xffff,0};
    static uint16_t areas[]={0,0,0,0,0,0,0,3};
    AT(void *,sound,8)=plane; AT(int,sound,16)=AT(int,sound,20)=1;
    AT(void *,sound,0x98)=nodes; AT(int,sound,0xa0)=AT(int,sound,0xa4)=2;
    AT(void *,sound,0x80)=areas; AT(int,sound,0x88)=AT(int,sound,0x8c)=2;
    AT(int,sound,0xb0)=4;
    sh_audio_world_fixture(sound);
}

static int vector(lua_State *L)
{
    float v[3];
    for (int i=0;i<3;i++) v[i]=(float)luaL_checknumber(L,i+1);
    sh_script_api_push_vec(L,v);
    return 1;
}

static void run_sdk(const char *path)
{
    lua_State *L=luaL_newstate();
    const sh_script_sdk_lib *sdk=sh_script_sdk_find("world");
    luaL_requiref(L,"_G",luaopen_base,1);
    luaL_requiref(L,"math",luaopen_math,1);
    luaL_requiref(L,"string",luaopen_string,1);
    luaL_requiref(L,"table",luaopen_table,1);
    lua_register(L,"vector",vector);
    if (luaL_loadfile(L,path) || luaL_loadbuffer(L,sdk->text,sdk->length,"@world.lua") || lua_pcall(L,1,0,0)) {
        puts(lua_tostring(L,-1)); fail=1;
    }
    lua_close(L);
}

int main(int argc,char **argv)
{
    sh_script_mod_desc mod={0};
    mod.salt=SALT; mod.name="World";
    test_engine.resolve=live; test_engine.spawn_id=actor_id; test_engine.kind=actor_kind;
    sh_script_api_set_player_velocity(get_velocity,set_velocity);
    test_engine.slots=slots; test_engine.slot_spawn_id=slot; test_engine.is_class=isa; test_engine.def_name=def;
    test_engine.origin=origin; test_engine.axis=axis; test_engine.body_axis=axis; test_engine.place=place;
    test_engine.ai_health=hp; test_engine.event=event; test_engine.landing=sweep;
    sh_script_handles_set_resolver(live);
    sh_script_api_set_engine(&test_engine);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL,"ent",ent);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL,"control",control);
    sh_script_api_register(); ph_register_math(); sh_script_snapmap_register(); sh_audio_world_register();
    sh_script_set_kind_ops(fake_kind,NULL);
    vtable[70]=blocker;
    AT(void *,mover,0x808)=mover+0x4290; AT(void *,mover,0x4290)=vtable;
    AT(void *,mover,0x388)="0_short/func/mover_7";
    AT(void *,mover,0x4290+0x8c0)=clip;
    mover[0x4290+0x8b8]=mover[0x4c0c]=clip[8]=clip[16]=clip[0xd0]=1;
    sound_tree();
    strcpy_s(g_text,sizeof g_text,
        "api=1\nassert(#snapmap.modules()==0)\n"
        "on.modules_ready('rooms',function(m)\n"
        "control(10,m[1].generation)\n"
        "assert(#m==8 and #snapmap.modules('test')==8 and #snapmap.modules('map-modules/test.decl')==8)\n"
        "assert(#snapmap.modules(m[1].name)==8 and #snapmap.modules('absent')==0)\n"
        "for i,r in ipairs(m) do assert(r.index==i-1 and r.mirrored==(i>4) and r.bounds_max.z==3) end\n"
        "assert(#snapmap.module_entities(1)==0 and #snapmap.module_entities(9)==0)\n"
        "local e=snapmap.module_entities(0,{name='lift',id=7,def='func/mover',class='idMover'})[1]\n"
        "assert(e and not snapmap.module_entities(0,{generation=m[1].generation+1}))\n"
        "local info=physics.mover_info(e) assert(info.has_clip and info.synchronized and not info.no_push and not info.moving)\n"
        "local a=ent(2) assert(physics.mover_info(a)==nil and not physics.try_travel(e,{0,0,0}))\n"
        "local opts={yaw=90,velocity={7,8,9}}\n"
        "control(1) local ok,why=physics.try_travel(a,{4,5,6},opts) assert(not ok and why=='blocked')\n"
        "control(2) assert(not physics.try_travel(a,{4,5,6},opts))\n"
        "control(3) assert(physics.try_travel(a,{4,5,6},opts))\n"
        "local area,group=audio.sound_area({0,0,0}) assert(area==1 and group==3)\n"
        "assert(audio.sound_area({-1,0,0})==0) control(6) assert(audio.sound_area({0,0,0})==nil) control(4)\n"
        "local ply=ent(4) control(7)\n"
        "assert(not physics.try_travel(ply,{8,0,0},{angles={1,2,3},velocity={10,0,0}})) control(8)\n"
        "assert(physics.try_travel(ply,{8,0,0},{yaw=180,velocity={10,0,0}})) control(9)\n"
        "assert(#require('world').modules('test')==8)\n"
        "end)\n"
        "on.modules_end('rooms',function() assert(#snapmap.modules()==8 and #snapmap.module_entities(0)==0) control(5) end)\n");
    CHECK(sh_script_map_prepare(&mod,1,&g_src,1)==1);
    snapshot(0);
    sh_script_tick(0,0); running(); CHECK(done==1);
    gone=1; sh_script_tick(.1,.1);
    gone=0; sh_script_handles_ref(1); sh_script_tick(.2,.1); running();
    sh_script_module_reload(1);
    sh_script_map_end(); CHECK(ended==1 && done==1);
    strcpy_s(g_text,sizeof g_text,
        "api=1\nassert(#snapmap.modules()==0)\n"
        "on.modules_ready('reload',function(m)\n"
        "assert(#m==8 and #snapmap.module_entities(0)==1) control(11,m[1].generation) end)\n");
    CHECK(sh_script_map_prepare(&mod,1,&g_src,1)==1);
    sh_script_tick(0,0); running(); CHECK(reloaded==1);
    sh_script_map_end();
    CHECK(sh_script_map_prepare(&mod,1,&g_src,1)==1);
    snapshot(4); sh_script_tick(0,0); running(); sh_script_map_end();
    CHECK(ended==1 && done==1 && reloaded==1);
    CHECK(argc==2);
    if (argc==2) run_sdk(argv[1]);
    return fail;
}
