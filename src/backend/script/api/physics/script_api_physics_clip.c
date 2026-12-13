/* Public world queries share trace results, ignore lists and mask parsing. */
#include "physics.h"

static void bounds(lua_State *L, int arg, const char *call, ph_query *q)
{
    sh_script_api_check_vec(L,arg,call,"minimum bounds",q->bounds);
    sh_script_api_check_vec(L,arg+1,call,"maximum bounds",q->bounds+3);
    for (int i=0;i<3;i++) if (q->bounds[i]>q->bounds[i+3])
        sh_script_refuse(L,"\"%s\" needs ordered bounds",call);
    q->box=1;
}

static int query(lua_State *L, const char *call, int mode)
{
    ph_query q={0};
    ph_trace t={0};
    int opts=mode==2 ? 2 : mode==3 ? 3 : 5;
    int have=1;
    q.mask=mode>=2 ? UINT32_MAX : 0x103085;
    q.rotate=mode==1;
    q.contents=mode>=2;
    ph_options(L,opts,call,q.rotate ? "ignore mask mins maxs angles" : mode==0 ? "ignore mask angles" : "ignore mask");
    if (mode==3) {
        bounds(L,1,call,&q);
        for (int i=0;i<3;i++) {
            q.start[i]=(q.bounds[i]+q.bounds[i+3])*0.5f;
            q.bounds[i]-=q.start[i];
            q.bounds[i+3]-=q.start[i];
        }
    } else have=sh_script_api_check_point(L,1,call,"a position",q.start);
    if (!mode) {
        have &= sh_script_api_check_point(L,2,call,"the end",q.end);
        bounds(L,3,call,&q);
    } else if (q.rotate) {
        ph_read_rotation(L,2,call,&q.rotation);
        if (lua_istable(L,opts)) {
            lua_getfield(L,opts,"mins"); lua_getfield(L,opts,"maxs");
            if (!lua_isnil(L,-2) || !lua_isnil(L,-1)) bounds(L,-2,call,&q);
            lua_pop(L,2);
        }
    }
    if (!have) return sh_script_gone(L,0);
    ph_query_options(L,opts,call,&q);
    if (!q.contents && lua_istable(L,opts)) {
        float a[3];
        lua_getfield(L,opts,"angles");
        if (!lua_isnil(L,-1)) { ph_angles(L,-1,call,a); ph_axis(a,q.axis); }
        lua_pop(L,1);
    }
    t.fraction=1;
    if (!ph_host || !ph_host->trace || !ph_host->trace(&q,&t)) return sh_script_gone(L,0);
    if (!q.contents) return ph_push_trace(L,&t);
    lua_pushinteger(L,t.contact.contents);
    return 1;
}
static int l_trace_box(lua_State *L) { return query(L,"trace_box",0); }
static int l_sweep_rotation(lua_State *L) { return query(L,"sweep_rotation",1); }
static int l_point_contents(lua_State *L) { return query(L,"point_contents",2); }
static int l_box_contents(lua_State *L) { return query(L,"box_contents",3); }

static int l_in_pvs(lua_State *L)
{
    float p[3];
    int r;
    if (!sh_script_api_check_point(L,1,"in_pvs","a point",p) || !ph_host || !ph_host->pvs ||
        (r=ph_host->pvs(p))<0) return sh_script_gone(L,0);
    lua_pushboolean(L,r);
    return 1;
}

static int l_material_surface(lua_State *L)
{
    ph_surface v;
    const char *name=sh_script_api_check_text(L,1,"material_surface","a material name",1023);
    if (!ph_host || !ph_host->material || !ph_host->material(name,&v)) return sh_script_gone(L,0);
    lua_createtable(L,0,3);
    lua_pushinteger(L,v.type); lua_setfield(L,-2,"surface_type");
    lua_pushinteger(L,v.flags); lua_setfield(L,-2,"surface_flags");
    lua_pushinteger(L,v.contents); lua_setfield(L,-2,"content_flags");
    return 1;
}

static int l_world(lua_State *L)
{
    const char *path=sh_script_api_check_text(L,1,"world","a clip or pvs field path",1023);
    if (strncmp(path,"clip.",5) && strncmp(path,"pvs.",4))
        return sh_script_refuse(L,"\"world\" needs a path beginning with clip. or pvs.");
    if (!ph_host || !ph_host->world) return sh_script_gone(L,0);
    return ph_host->world(L,path);
}

static int surface_count(void *model)
{
    /* The index table and the name table have separate counts. */
    const void *blob=PH_AT(void *,model,0xa0);
    int n=PH_SIMPLE(model,25,uint16_t)(model);
    return !blob ? 0 : n<PH_AT(uint16_t,blob,0x24) ? n : PH_AT(uint16_t,blob,0x24);
}

static const char *material_name(void *model, int index)
{
    const void *blob=PH_AT(void *,model,0xa0);
    if (!blob || index<0 || index>=PH_AT(uint16_t,blob,0x24)) return NULL;
    return (const char *)blob+PH_AT(uint16_t,blob,0x38)+PH_AT(int,blob,PH_AT(uint16_t,blob,0x36)+index*4);
}

static void push_bounds(lua_State *L, const float *bounds, const char *name)
{
    lua_createtable(L,0,2);
    sh_script_api_push_vec(L,bounds); lua_setfield(L,-2,"mins");
    sh_script_api_push_vec(L,bounds+3); lua_setfield(L,-2,"maxs");
    lua_setfield(L,-2,name);
}

void ph_push_model(lua_State *L, void *clip)
{
    void *model;
    if (!clip) { lua_pushnil(L); return; }
    lua_createtable(L,0,10);
    lua_pushboolean(L,PH_AT(unsigned char,clip,8)); lua_setfield(L,-2,"enabled");
    lua_pushinteger(L,PH_AT(uint32_t,clip,0x10)); lua_setfield(L,-2,"content_flags");
    lua_pushinteger(L,PH_AT(int,clip,0xd0)); lua_setfield(L,-2,"trace_models");
    push_bounds(L,&PH_AT(float,clip,0x18),"world_bounds");
    push_bounds(L,&PH_AT(float,clip,0x30),"bounds");
    model=PH_AT(void *,clip,0x60);
    if (model) {
        float box[6];
        uint32_t flags;
        int n=surface_count(model);
        lua_pushinteger(L,PH_SIMPLE(model,16,int)(model)); lua_setfield(L,-2,"type");
        if (PH_VIRTUAL(model,17,unsigned char,float *)(model,box)) push_bounds(L,box,"model_bounds");
        if (PH_VIRTUAL(model,19,unsigned char,uint32_t *)(model,&flags)) {
            lua_pushinteger(L,flags); lua_setfield(L,-2,"model_contents");
        }
        lua_createtable(L,n,0);
        for (int i=0;i<n;i++) {
            uint16_t surface=0;
            PH_VIRTUAL(model,26,uint16_t *,uint16_t *,int)(model,&surface,i);
            lua_createtable(L,0,2);
            lua_pushinteger(L,surface); lua_setfield(L,-2,"surface");
            lua_pushstring(L,material_name(model,i)); lua_setfield(L,-2,"material");
            lua_rawseti(L,-2,i+1);
        }
        lua_setfield(L,-2,"surfaces");
    }
}

/* contactInfo_t carries feature indices, never an idMaterial pointer. */
typedef struct {
    const void *const *vt;
    int count;
    int pad0;
    float (*points)[5];
    int capacity;
    int pad1;
} ph_winding;

static void *ph_winding_dtor(void *self, unsigned flags) { (void)flags; return self; }
static void ph_winding_clear(void *self) { ((ph_winding *)self)->count = 0; }
static unsigned char ph_winding_realloc(void *self, int n, unsigned char keep)
{
    (void)self; (void)n; (void)keep;
    return 0;
}
static const void *const k_ph_winding_vt[3] = {
    (const void *)ph_winding_dtor,
    (const void *)ph_winding_clear,
    (const void *)ph_winding_realloc
};

/* idCollisionModelLocal::GetPolygon (slot 22, VK 0x1418e4f00 / GL 0x1418db160) invokes winding->Clear() (slot 1)
 * on entry before appending up to 255 face vertices; capacity 255 keeps AddPoint non-allocating. */
int sh_physics_clip_read_polygon(void *model, int feature, float (*out)[5], int cap)
{
    ph_winding winding = { k_ph_winding_vt, 0, 0, out, cap, 0 };
    if (!model || !out || cap <= 0) return 0;
    return PH_VIRTUAL(model, 22, unsigned char, int, void *)(model, feature, &winding) ? winding.count : 0;
}

#ifndef SH_SCRIPT_PURE
#include "../../../entity.h"
#include "../../script_api_reflect.h"
#include "../../script_hook_sites.h"

static void *native_physics(void *ent, const char **type)
{
    void *p=PH_AT(void *,ent,0x808);
    if (!p) return NULL;
    if (!sh_rtti_classes()) {
        const uint8_t *base=(const uint8_t *)GetModuleHandleW(NULL);
        if (!sh_rtti_build(base,(uintptr_t)base)) return NULL;
    }
    *type=sh_rtti_class_of(*(const void *const **)p);
    return *type && sh_rtti_is_a(*type,"idPhysics") ? p : NULL;
}

static int native_world(lua_State *L, const char *path)
{
    void *game=sh_entity_gamemgr();
    if (!game) return sh_script_gone(L,0);
    return sh_script_reflect_get(L,game,"idGameLocal",path,"physics.world",NULL);
}

static int native_pvs(const float *point)
{
    typedef unsigned char (*player_fn)(void *,const int *,int);
    typedef unsigned char (*current_fn)(void *,uint64_t,const int *,int);
    player_fn player=(player_fn)sh_sig_address(SH_SIG_InPlayerPVS);
    current_fn current=(current_fn)sh_sig_address(SH_SIG_PVSInCurrentPVS);
    void *game=sh_entity_gamemgr();
    if (!game || !player || !current) return -1;
    __try {
        void *render=PH_AT(void *,game,0x285bf0);
        void *pvs=PH_AT(void *,game,0x285bc8);
        uint64_t handle=PH_AT(uint64_t,game,0x29a1d8);
        int area;
        if (!render || !pvs) return -1;
        area=PH_VIRTUAL(render,74,int,const float *)(render,point);
        if (area<0) return 0;
        return (uint32_t)handle>7 ? player(game,&area,1) : current(pvs,handle,&area,1);
    } __except(PH_FAULT) { return -1; }
}

static int native_material(const char *name, ph_surface *surface)
{
    typedef int (*get_fn)(void *,void *,uint64_t);
    get_fn get=(get_fn)sh_sig_address(SH_SIG_PhysicsParmInteger);
    static const char *const keys[]={"contentFlags","surfaceFlags","surfaceType"};
    const sh_script_engine *e=sh_script_api_engine();
    void *material;
    int values[3];
    if (!get || !e || !e->decl || !(material=e->decl("material",name))) return 0;
    __try {
        for (int i=0;i<3;i++) {
            void *p=e->decl("renderParm",keys[i]);
            if (!p || PH_AT(int,p,0x6c)) return 0;
            values[i]=get((unsigned char *)material+0x70,p,0);
        }
    } __except(PH_FAULT) { return 0; }
    surface->contents=(uint32_t)values[0];
    surface->flags=(uint32_t)values[1];
    surface->type=values[2];
    return 1;
}

/* Resolve unambiguous names only. Geometry is local to the collision model. */
static void native_feature(lua_State *L, const ph_contact *c, void *ent)
{
    int top=lua_gettop(L);
    __try {
        void *world=(unsigned char *)sh_entity_gamemgr()+0xe0878;
        void *clip=NULL,*model=NULL;
        const char *name=NULL;
        if (ent) {
            const char *type=NULL;
            void *p=native_physics(ent,&type);
            if (p) {
                int n=(!strcmp(type,"idPhysics_AF") || !strcmp(type,"idPhysics_StaticMulti")) ?
                    PH_SIMPLE(p,3,int)(p) : PH_SIMPLE(p,3,unsigned char)(p);
                for (int i=0;i<n;i++) {
                    void *candidate=ph_clip(p,i);
                    if (candidate && (PH_AT(int,candidate,0x54)==c->body || n==1)) { clip=candidate; break; }
                }
            }
        } else if (c->spawn_id==SH_SCRIPT_SPAWN_ID_WORLD || c->spawn_id==SH_SCRIPT_SPAWN_ID_NONE)
            clip=PH_AT(void *,world,0);
        if (!clip) return;
        model=PH_AT(void *,clip,0x60);
        if (!model && PH_AT(int,clip,0xd0)==1) {
            void *cache=PH_AT(void *,PH_AT(void *,clip,0x70),0x400e0);
            int index=*PH_AT(int *,clip,0xc8);
            if (cache && index>=0 && index<PH_AT(int,cache,0x58)) {
                void *entry=PH_AT(void **,cache,0x50)[index];
                void *material=PH_AT(void *,entry,0x40);
                if (material) name=PH_AT(const char *,material,8);
                model=PH_AT(void *,entry,0x48);
            }
        }
        if (!name && model) {
            int n=surface_count(model);
            for (int i=0;i<n;i++) {
                const char *s=material_name(model,i);
                ph_surface surface;
                if (!s || (n>1 && (!native_material(s,&surface) || surface.type!=c->surface_type ||
                    surface.flags!=c->surface_flags))) continue;
                if (name && strcmp(name,s)) { name=NULL; break; }
                name=s;
            }
        }
        if (name) { lua_pushstring(L,name); lua_setfield(L,-2,"material"); }
        if (model && c->feature>=0 && ((c->feature>>16)&0x1fff)<PH_AT(int,model,0x84)) {
            float v[255][5];
            int n=0;
            if (c->type==1 && PH_VIRTUAL(model,21,unsigned char,int,float *,float *)(model,c->feature,v[0],v[1])) n=2;
            if (c->type==2 && PH_VIRTUAL(model,20,unsigned char,int,float *)(model,c->feature,v[0])) n=1;
            if (c->type==3) n=sh_physics_clip_read_polygon(model,c->feature,v,255);
            if (n>0 && n<=255) {
                lua_createtable(L,n,0);
                for (int i=0;i<n;i++) { sh_script_api_push_vec(L,v[i]); lua_rawseti(L,-2,i+1); }
                lua_setfield(L,-2,"feature");
            }
        }
    } __except(PH_FAULT) { lua_settop(L,top); }
}


typedef void *(*trace_fn)(void *,uint64_t *,ph_trace *,const float *,const void *,void *,const float *,
                          uint32_t,uint32_t,int,const char *,uint32_t);
typedef void *(*contents_fn)(void *,uint64_t *,ph_trace *,const float *,void *,const float *,uint32_t,uint32_t,const char *);
typedef int (*gather_fn)(void *,float *,float *,float *,int,uint32_t,uint32_t,uint32_t,int,int,void *,int);
typedef void (*box_fn)(void *,const float *);
typedef void *(*sweep_fn)(void *,uint64_t *,ph_trace *,const float *,const void *,float *,void **,int,
                          const float *,uint32_t,void *,int,const char *,uint32_t);
typedef void *(*test_fn)(void *,uint64_t *,ph_trace *,const float *,float *,void **,int,const float *,uint32_t,
                         void *,int,const char *);

static int filtered(const ph_query *q, ph_trace *t, void *clip, uint32_t pass)
{
    /* The immediate clip path uses a private list of 0x58 byte entries.
     * Compact the copy before narrow phase. No live clip is ever unlinked. */
    unsigned char *call=(unsigned char *)sh_sig_address(SH_SIG_PhysicsContentsImmediate);
    unsigned char *load=(unsigned char *)sh_sig_address(SH_SIG_ClipTranslationModel);
    __declspec(align(16)) unsigned char box[1536]={0}, entries[128][0x58];
    float bounds[6],zero[3]={0},radius=0;
    uint64_t handle=0;
    void *shape=NULL,*manager;
    gather_fn gather;
    int n,keep=0;
    if (!call || !load) return 0;
    call+=0x203;
    load+=0x2b2;
    if (*call!=0xe8 || memcmp(load,"\x48\x8b\x0d",3)) return 0;
    gather=(gather_fn)(call+5+PH_AT(int,call,1));
    manager=PH_AT(void *,load,7+PH_AT(int,load,3));
    if (!manager) return 0;
    if (q->box) {
        box_fn setup=(box_fn)sh_sig_address(SH_SIG_PhysicsSetupBox);
        if (!setup) return 0;
        setup(box,q->bounds);
        shape=box;
    }
    /* A sphere about the pivot encloses every intermediate orientation. */
    for (int i=0;i<3;i++) {
        float d=fmaxf(fabsf(q->bounds[i]),fabsf(q->bounds[i+3]));
        if (q->rotate) d+=fabsf(q->start[i]-q->rotation.origin[i]);
        radius=hypotf(radius,d);
    }
    for (int i=0;i<3;i++) {
        float a=q->rotate ? q->rotation.origin[i] : q->start[i];
        float z=q->rotate || q->contents ? a : q->end[i];
        bounds[i]=fminf(a,z)-radius-1;
        bounds[i+3]=fmaxf(a,z)+radius+1;
    }
    n=gather(clip,bounds,bounds+3,zero,0,q->mask,pass,SH_SCRIPT_SPAWN_ID_NONE,-1,0,entries,128);
    if (n<0 || n>128) return 0;
    for (int i=0;i<n;i++) {
        if (ph_ignored(q,PH_AT(uint32_t,entries[i],0x40))) continue;
        if (i!=keep) memcpy(entries[keep],entries[i],0x58);
        keep++;
    }
    if (q->contents) {
        test_fn test=(test_fn)sh_sig_address(SH_SIG_PhysicsContents);
        if (!test) return 0;
        test(manager,&handle,t,q->start,bounds,&shape,1,q->axis,q->mask,entries,keep,"physics");
    } else {
        sweep_fn run=(sweep_fn)sh_sig_address(q->rotate ? SH_SIG_PhysicsRotate : SH_SIG_PhysicsTranslate);
        if (!run) return 0;
        run(manager,&handle,t,q->start,q->rotate ? (const void *)&q->rotation : (const void *)q->end,
            bounds,&shape,1,q->axis,q->mask,entries,keep,"physics",SH_SCRIPT_SPAWN_ID_NONE);
    }
    return 1;
}

static int native_trace(const ph_query *q, ph_trace *t)
{
    unsigned char *game=sh_entity_gamemgr();
    uint64_t handle=0;
    uint32_t pass=q->count ? q->ignore[0] : SH_SCRIPT_SPAWN_ID_NONE;
    void *clip;
    if (!game) return 0;
    clip=game+0xe0878;
    __try {
        if (q->box || q->count>1) return filtered(q,t,clip,pass);
        if (q->contents) {
            contents_fn test=(contents_fn)sh_sig_address(SH_SIG_ClipContents);
            if (!test) return 0;
            test(clip,&handle,t,q->start,NULL,q->axis,q->mask,pass,"physics");
        } else {
            trace_fn run=(trace_fn)sh_sig_address(q->rotate ? SH_SIG_ClipRotation : SH_SIG_ScriptTraceQuery);
            if (!run) return 0;
            run(clip,&handle,t,q->start,q->rotate ? (const void *)&q->rotation : (const void *)q->end,
                NULL,q->axis,q->mask,pass,0,"physics",SH_SCRIPT_SPAWN_ID_NONE);
        }
    } __except(PH_FAULT) { return 0; }
    return 1;
}

const ph_engine ph_native={native_physics,native_trace,native_material,native_pvs,native_world,native_feature};
#endif

#include "script_api_physics_clip.gen.h"
void ph_register_clip(void)
{
    sh_script_api_add_rows(k_api_physics_clip,K_API_PHYSICS_CLIP_COUNT);
}

