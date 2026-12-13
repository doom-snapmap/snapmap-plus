/* idPhysics uses zero-based body ids. Only spawn id and index survive a Lua call. */
#include "physics.h"
#include <float.h>
#include <stdlib.h>

typedef struct body {
    void *p;
    const char *type;
    uint32_t owner;
    int index;
} body;

static int is(const body *b, const char *type) { return !strcmp(b->type,type); }
static int rigid(const body *b) { return is(b,"idPhysics_RigidBody") || is(b,"idPhysics_Slide"); }
static int reduced(const body *b) { return is(b,"idPhysics_RigidBody3DOF"); }
static int af(const body *b) { return is(b,"idPhysics_AF"); }
static int actor(const body *b) { return is(b,"idPhysics_AI") || is(b,"idPhysics_Player"); }
static int dynamic_body(const body *b) { return rigid(b) || reduced(b) || af(b) || actor(b); }
static int parametric(const body *b) { return is(b,"idPhysics_Parametric") || is(b,"idPhysics_ParametricMM"); }

static int count(const body *b)
{
    if (af(b) || is(b,"idPhysics_StaticMulti")) return PH_SIMPLE(b->p,3,int)(b->p);
    return PH_SIMPLE(b->p,3,unsigned char)(b->p);
}

void *ph_clip(void *p, int index)
{
    return PH_VIRTUAL(p,2,void *,int)(p,index);
}

static int identify(body *b, void *ent, int index)
{
    if (!ent || !ph_host || !ph_host->physics) return 0;
    __try {
        b->p = ph_host->physics(ent,&b->type);
        b->index = index;
        return b->p && b->type && index >= 0 && index < count(b);
    } __except(PH_FAULT) { return 0; }
}

static int resolve(body *b, uint64_t key)
{
    const sh_script_engine *e = sh_script_api_engine();
    b->owner = (uint32_t)(key >> 32);
    return e && e->resolve && identify(b,e->resolve(b->owner),(int)(uint32_t)key);
}

static void *object(int kind, uint64_t key, const char **cls)
{
    body b;
    (void)kind;
    if (!resolve(&b,key)) return NULL;
    if (cls) *cls = b.type;
    return b.p;
}

static uint64_t body_key(uint32_t owner, int index) { return ((uint64_t)owner<<32) | (uint32_t)index; }

static int receiver(lua_State *L, int arg, const char *call, body *b)
{
    int kind;
    uint64_t key;
    void *ent;
    if (sh_script_handle_at(L,arg,&kind,&key)==2 && kind==SH_API_KIND_PHYSICS_BODY) return resolve(b,key);
    ent = sh_script_api_entity(L,arg,call,NULL);
    if (!identify(b,ent,0)) return 0;
    b->owner = sh_script_api_engine()->spawn_id(ent);
    return 1;
}

static int index_arg(lua_State *L, int arg)
{
    lua_Integer n = luaL_optinteger(L,arg,0);
    if (n < 0 || n > INT_MAX) luaL_argerror(L,arg,"expected a nonnegative body index");
    return (int)n;
}

static int l_body_count(lua_State *L)
{
    body b;
    void *ent = sh_script_api_entity(L,1,"body_count",NULL);
    if (!ent) return sh_script_gone(L,0);
    lua_pushinteger(L,identify(&b,ent,0) ? count(&b) : 0);
    return 1;
}

static void push_body(lua_State *L, const body *b, int index)
{
    if (index<0 || index>=count(b)) lua_pushnil(L);
    else sh_script_push_handle(L,SH_API_KIND_PHYSICS_BODY,body_key(b->owner,index));
}

static int l_physics_body(lua_State *L)
{
    int n = index_arg(L,2);
    body b;
    if (!receiver(L,1,"physics_body",&b)) return sh_script_gone(L,0);
    push_body(L,&b,n);
    return 1;
}

static int l_body_index(lua_State *L)
{
    body b;
    if (!receiver(L,1,"body_index",&b)) return sh_script_gone(L,0);
    lua_pushinteger(L,b.index);
    return 1;
}

static int l_owner(lua_State *L)
{
    body b;
    if (!receiver(L,1,"owner",&b)) return sh_script_gone(L,0);
    sh_script_api_push_engine_entity(L,sh_script_api_engine()->resolve(b.owner));
    return 1;
}

static void *af_body(const body *b, int i)
{
    if (!af(b) || i<0 || i>=count(b)) return NULL;
    return PH_AT(void **,b->p,0xf8)[i];
}

static int l_body_name(lua_State *L)
{
    body b;
    void *a;
    if (!receiver(L,1,"body_name",&b) || !(a=af_body(&b,b.index))) return sh_script_gone(L,0);
    lua_pushstring(L,PH_AT(const char *,a,8));
    return 1;
}

/* Persistent tuning and AF rewiring are undone in reverse order while the owner
 * still resolves to the original physics instance. Never dereference a saved pointer. */
enum property { MASS, SOLID, FRICTION, BOUNCE, INERTIA, NO_IMPACT, JOINT };
typedef struct previous {
    struct previous *next;
    uint64_t key;
    void *physics, *target, *first, *second;
    int prop;
    float value[3];
} previous;
static previous *changes;

static int read_property(const body *b, int prop, float *v)
{
    void *p=b->p;
    int off=reduced(b) ? 0xf0 : 0xe8;
    switch (prop) {
    case MASS:
        v[0]=PH_VIRTUAL(p,5,float,int)(p,b->index);
        return 1;
    case SOLID:
        p=ph_clip(p,b->index);
        if (!p) return 0;
        v[0]=(float)PH_AT(unsigned char,p,8);
        return 1;
    case FRICTION:
        if (af(b)) {
            memcpy(v,&PH_AT(float,af_body(b,b->index),0x28),12);
            return 1;
        }
        if (!rigid(b) && !reduced(b)) return 0;
        memcpy(v,&PH_AT(float,p,off),12);
        return 1;
    case BOUNCE:
        if (af(b)) {
            v[0]=PH_AT(float,af_body(b,b->index),0x34);
            return 1;
        }
        if (!rigid(b) && !reduced(b)) return 0;
        v[0]=PH_AT(float,p,off+20);
        return 1;
    case INERTIA:
        if (!rigid(b)) return 0;
        memcpy(v,&PH_AT(float,p,0x100),12);
        return 1;
    case NO_IMPACT:
        if (rigid(b)) v[0]=(float)!!(PH_AT(unsigned char,p,0x16c)&4);
        else if (reduced(b)) v[0]=(float)!!(PH_AT(unsigned char,p,0x264)&16);
        else if (af(b)) v[0]=(float)PH_AT(unsigned char,p,0x473);
        else if (is(b,"idPhysics_AI")) v[0]=(float)PH_AT(unsigned char,p,0x1c2c);
        else return 0;
        return 1;
    }
    return 0;
}

static int write_property(const body *b, int prop, const float *v)
{
    void *p=b->p;
    switch (prop) {
    case MASS:
        if (!dynamic_body(b)) return 0;
        if (af(b)) {
            /* AF slot 4 just invalidates the solver. Scale both tensors with
             * the body mass and invalidate GetMass(-1)'s aggregate cache. */
            void *a=af_body(b,b->index);
            float old=PH_AT(float,a,0x58);
            if (!(old>0)) return 0;
            for (int i=0;i<9;i++) {
                PH_AT(float,a,0x6c+i*4) *= v[0]/old;
                PH_AT(float,a,0x90+i*4) *= old/v[0];
            }
            PH_AT(float,a,0x58)=v[0];
            PH_AT(float,a,0x5c)=1/v[0];
            PH_AT(float,p,0x2e4)=-1;
        }
        PH_VIRTUAL(p,4,void,float,int)(p,v[0],b->index);
        break;
    case SOLID: PH_SIMPLE(p,v[0] ? 46 : 45,void)(p); break;
    case FRICTION:
        if (af(b)) memcpy(&PH_AT(float,af_body(b,b->index),0x28),v,12);
        else PH_VIRTUAL(p,78,void,float,float,float)(p,v[0],v[1],v[2]);
        break;
    case BOUNCE:
        if (af(b)) PH_AT(float,af_body(b,b->index),0x34)=v[0];
        else PH_VIRTUAL(p,79,void,float)(p,v[0]);
        break;
    case INERTIA: PH_VIRTUAL(p,80,void,const float *)(p,v); break;
    case NO_IMPACT: PH_VIRTUAL(p,82,void,int)(p,(int)v[0]); break;
    default: return 0;
    }
    return 1;
}

static previous *remember(const body *b, int prop, void *target)
{
    uint64_t key=body_key(b->owner,b->index);
    previous *s;
    for (s=changes;s;s=s->next)
        if (s->key==key && s->physics==b->p && s->prop==prop && s->target==target) return s;
    s=calloc(1,sizeof *s);
    if (!s) return NULL;
    s->key=key;
    s->physics=b->p;
    s->prop=prop;
    s->target=target;
    if (prop==JOINT) {
        s->first=PH_AT(void *,target,0x18);
        s->second=PH_AT(void *,target,0x20);
    } else if (!read_property(b,prop,s->value)) {
        free(s);
        return NULL;
    }
    s->next=changes;
    changes=s;
    return s;
}

static int af_index(const body *b, void *a)
{
    if (a) for (int i=0;i<count(b);i++) if (af_body(b,i)==a) return i;
    return -1;
}

static void connect_joint(void *joint, void *a, void *b)
{
    PH_VIRTUAL(joint,1,void,void *)(joint,a);
    PH_VIRTUAL(joint,2,void,void *)(joint,b);
}

static void restore(void)
{
    while (changes) {
        previous *s=changes;
        body b;
        changes=s->next;
        __try {
            if (resolve(&b,s->key) && b.p==s->physics) {
                if (s->prop==JOINT && af(&b)) {
                    for (int i=0;i<PH_AT(int,b.p,0x118);i++) {
                        void *j=PH_AT(void **,b.p,0x110)[i];
                        if (j==s->target && af_index(&b,s->first)>=0 &&
                            (!s->second || af_index(&b,s->second)>=0)) connect_joint(j,s->first,s->second);
                    }
                } else if (s->target && s->target==ph_clip(b.p,b.index)) {
                    if (s->prop==SOLID && count(&b)>1)
                        PH_AT(unsigned char,s->target,8)=(unsigned char)s->value[0];
                    else write_property(&b,s->prop,s->value);
                }
            }
        } __except(PH_FAULT) { /* teardown already discarded this object */ }
        free(s);
    }
}

/* The entity mass is the total. Preserve each limb's share, even if another
 * property has already been changed on that limb. Record all before writing. */
static int whole(body b, int prop, const float *v)
{
    int n=count(&b);
    float total=0;
    for (int i=0;i<n;i++) {
        void *clip=ph_clip(b.p,i);
        b.index=i;
        if (!clip || !remember(&b,prop,clip)) return 0;
        if (prop==MASS) {
            float m=PH_VIRTUAL(b.p,5,float,int)(b.p,i);
            if (!(m>0)) return 0;
            total+=m;
        }
    }
    if (prop==SOLID) return write_property(&b,prop,v);
    if (prop==MASS) for (int i=0;i<n;i++) {
        double m=(double)v[0]*PH_VIRTUAL(b.p,5,float,int)(b.p,i)/total;
        if (!(m>=FLT_MIN && m<=FLT_MAX)) return 0;
    }
    for (int i=0;i<n;i++) {
        float value=v[0];
        b.index=i;
        if (prop==MASS) {
            value=(float)((double)v[0]*PH_VIRTUAL(b.p,5,float,int)(b.p,i)/total);
        }
        if (!write_property(&b,prop,prop==MASS ? &value : v)) return 0;
    }
    return 1;
}

static int property(lua_State *L, const char *call, int prop, int write)
{
    body b;
    float v[3]={0};
    int n=prop==FRICTION ? 3 : 1;
    if (write) {
        if (prop==NO_IMPACT || prop==SOLID) {
            luaL_checktype(L,2,LUA_TBOOLEAN);
            v[0]=(float)lua_toboolean(L,2);
        } else if (prop==INERTIA) {
            sh_script_api_check_vec(L,2,call,"positive inertia scales",v);
            if (!(v[0]>0 && v[1]>0 && v[2]>0)) return sh_script_refuse(L,"\"%s\" needs positive scales",call);
        } else for (int i=0;i<n;i++) {
            double x=sh_script_api_check_number(L,i+2,call,"a number");
            if (prop==MASS ? x<FLT_MIN || x>FLT_MAX : x<0 || x>1)
                return sh_script_refuse(L,"\"%s\" needs %s",call,prop==MASS ? "a positive mass" : "values from 0 to 1");
            v[i]=(float)x;
        }
    }
    if (!receiver(L,1,call,&b)) return sh_script_gone(L,write);
    __try {
        if (write) {
            int kind;
            uint64_t key;
            int all=sh_script_handle_at(L,1,&kind,&key)==1 &&
                    ((af(&b) && (prop==MASS || prop==FRICTION || prop==BOUNCE)) || prop==SOLID);
            int ok=all ? whole(b,prop,v) : (remember(&b,prop,ph_clip(b.p,b.index)) && write_property(&b,prop,v));
            lua_pushboolean(L,ok);
            return 1;
        }
        if (!read_property(&b,prop,v)) return sh_script_gone(L,0);
        if (prop==MASS && af(&b) && luaL_testudata(L,1,"entity"))
            v[0]=PH_VIRTUAL(b.p,5,float,int)(b.p,-1);
    } __except(PH_FAULT) { return sh_script_gone(L,write); }
    if (prop==SOLID || prop==NO_IMPACT) lua_pushboolean(L,v[0]!=0);
    else if (prop==INERTIA) sh_script_api_push_vec(L,v);
    else for (int i=0;i<n;i++) lua_pushnumber(L,v[i]);
    return n;
}
static int l_mass(lua_State *L) { return property(L,"mass",MASS,0); }
static int l_set_mass(lua_State *L) { return property(L,"set_mass",MASS,1); }
static int l_is_solid(lua_State *L) { return property(L,"is_solid",SOLID,0); }
static int l_set_solid(lua_State *L) { return property(L,"set_solid",SOLID,1); }
static int l_friction(lua_State *L) { return property(L,"friction",FRICTION,0); }
static int l_set_friction(lua_State *L) { return property(L,"set_friction",FRICTION,1); }
static int l_bounce(lua_State *L) { return property(L,"bounce",BOUNCE,0); }
static int l_set_bounce(lua_State *L) { return property(L,"set_bounce",BOUNCE,1); }
static int l_inertia_scale(lua_State *L) { return property(L,"inertia_scale",INERTIA,0); }
static int l_set_inertia_scale(lua_State *L) { return property(L,"set_inertia_scale",INERTIA,1); }
static int l_no_impact(lua_State *L) { return property(L,"no_impact",NO_IMPACT,0); }
static int l_set_no_impact(lua_State *L) { return property(L,"set_no_impact",NO_IMPACT,1); }

static int transform(lua_State *L, const char *call, int slot)
{
    body b;
    ph_rotation r;
    float v[9]={0}, a[3];
    int write=slot==12 || slot==13 || slot==15 || slot==19 || slot==20;
    if (slot==15) ph_read_rotation(L,2,call,&r);
    else if (slot==13) { ph_angles(L,2,call,a); ph_axis(a,v); }
    else if (write) sh_script_api_check_vec(L,2,call,"a vector",v);
    if (!receiver(L,1,call,&b)) return sh_script_gone(L,write);
    __try {
        if (write) {
            if ((slot>=19 && !dynamic_body(&b) && !parametric(&b)) ||
                (slot==20 && actor(&b)) || (slot==15 && parametric(&b))) return sh_script_gone(L,1);
            PH_VIRTUAL(b.p,slot,void,const void *,int)(b.p,slot==15 ? (const void *)&r : (const void *)v,b.index);
            lua_pushboolean(L,1);
        } else {
            if (slot>=21) PH_VIRTUAL(b.p,slot,float *,float *,int)(b.p,v,b.index);
            else memcpy(v,PH_VIRTUAL(b.p,slot,const float *,int)(b.p,b.index),slot==16 ? 12 : 36);
            if (slot==17) ph_push_angles(L,v);
            else sh_script_api_push_vec(L,v);
        }
    } __except(PH_FAULT) { return sh_script_gone(L,write); }
    return 1;
}
static int l_position(lua_State *L) { return transform(L,"position",16); }
static int l_set_position(lua_State *L) { return transform(L,"set_position",12); }
static int l_angles(lua_State *L) { return transform(L,"angles",17); }
static int l_set_angles(lua_State *L) { return transform(L,"set_angles",13); }
static int l_rotate(lua_State *L) { return transform(L,"rotate",15); }
static int l_velocity(lua_State *L) { return transform(L,"velocity",21); }
static int l_set_velocity(lua_State *L) { return transform(L,"set_velocity",19); }
static int l_angular_velocity(lua_State *L) { return transform(L,"angular_velocity",22); }
static int l_set_angular_velocity(lua_State *L) { return transform(L,"set_angular_velocity",20); }

static int l_impact_info(lua_State *L)
{
    body b;
    float point[3], data[16]={0};
    sh_script_api_check_vec(L,2,"impact_info","a world point",point);
    if (!receiver(L,1,"impact_info",&b)) return sh_script_gone(L,0);
    __try {
        PH_VIRTUAL(b.p,31,void,int,const float *,float *)(b.p,b.index,point,data);
    } __except(PH_FAULT) { return sh_script_gone(L,0); }
    lua_createtable(L,0,4);
    lua_pushnumber(L,data[0]); lua_setfield(L,-2,"inverse_mass");
    lua_createtable(L,3,0);
    for (int i=0;i<3;i++) { sh_script_api_push_vec(L,data+1+3*i); lua_rawseti(L,-2,i+1); }
    lua_setfield(L,-2,"inverse_inertia");
    sh_script_api_push_vec(L,data+10); lua_setfield(L,-2,"position");
    sh_script_api_push_vec(L,data+13); lua_setfield(L,-2,"velocity");
    return 1;
}

/* The callback forwards to the owning entity, which calls the active
 * physics once. Explicit body calls address the solver directly. */
static int action(lua_State *L, int slot, const char *call)
{
    body b;
    int kind;
    uint64_t key;
    int entity=sh_script_handle_at(L,1,&kind,&key)==1;
    float point[3], v[3];
    if (slot<=33) {
        sh_script_api_check_vec(L,2,call,"a vector",v);
        if (!lua_isnoneornil(L,3)) sh_script_api_check_vec(L,3,call,"a world point",point);
    }
    if (!receiver(L,1,call,&b)) return sh_script_gone(L,1);
    __try {
        void *cb=entity ? PH_AT(void *,b.p,0x28) : NULL;
        int id=PH_AT(int,b.p,0xc);
        if (slot<=33) {
            if (!(rigid(&b) || reduced(&b) || af(&b) || (slot==32 && is(&b,"idPhysics_Player"))))
                return sh_script_gone(L,1);
            if (lua_isnoneornil(L,3))
                memcpy(point,PH_VIRTUAL(b.p,16,const float *,int)(b.p,b.index),sizeof point);
            if (cb) PH_VIRTUAL(cb,slot-27,void,int,int,float *,float *)(cb,id,b.index,point,v);
            else PH_VIRTUAL(b.p,slot,void,int,float *,float *)(b.p,b.index,point,v);
        } else {
            if ((!dynamic_body(&b) && !parametric(&b)) || is(&b,"idPhysics_Player")) return sh_script_gone(L,1);
            if (cb && slot!=59) PH_VIRTUAL(cb,slot-25,void,int)(cb,id);
            else PH_SIMPLE(b.p,slot,void)(b.p);
        }
    } __except(PH_FAULT) { return sh_script_gone(L,1); }
    lua_pushboolean(L,1);
    return 1;
}

static int l_apply_impulse(lua_State *L) { return action(L,32,"apply_impulse"); }
static int l_add_force(lua_State *L) { return action(L,33,"add_force"); }
static int l_wake_physics(lua_State *L) { return action(L,34,"wake_physics"); }
static int l_sleep_physics(lua_State *L) { return action(L,35,"sleep_physics"); }
static int l_wake_resting(lua_State *L) { return action(L,59,"wake_resting"); }

static int l_drop_to_floor(lua_State *L)
{
    body b;
    int on=1;
    if (!lua_isnoneornil(L,2)) { luaL_checktype(L,2,LUA_TBOOLEAN); on=lua_toboolean(L,2); }
    if (!receiver(L,1,"drop_to_floor",&b) || !(rigid(&b) || reduced(&b))) return sh_script_gone(L,1);
    PH_VIRTUAL(b.p,83,void,int)(b.p,on);
    lua_pushboolean(L,1);
    return 1;
}

static int l_is_pushable(lua_State *L)
{
    body b;
    uint32_t mask=lua_isnoneornil(L,2) ? 0 : ph_mask(L,2,"is_pushable");
    if (!receiver(L,1,"is_pushable",&b)) return sh_script_gone(L,0);
    lua_pushboolean(L,PH_VIRTUAL(b.p,37,unsigned char,uint32_t)(b.p,mask));
    return 1;
}

static int l_is_outside_world(lua_State *L)
{
    body b;
    if (!receiver(L,1,"is_outside_world",&b) || (!dynamic_body(&b) && !parametric(&b))) return sh_script_gone(L,0);
    lua_pushboolean(L,PH_SIMPLE(b.p,84,unsigned char)(b.p));
    return 1;
}

static int l_is_on_ground(lua_State *L)
{
    body b;
    void *other=lua_isnoneornil(L,2) ? NULL : sh_script_api_entity(L,2,"is_on_ground",NULL);
    int clip=lua_isnoneornil(L,3) ? -1 : index_arg(L,3);
    int result;
    if (clip>=0 && lua_isnoneornil(L,2)) return sh_script_refuse(L,"\"is_on_ground\" needs an entity for a clip index");
    if (!receiver(L,1,"is_on_ground",&b) || (!other && !lua_isnoneornil(L,2))) return sh_script_gone(L,0);
    if (!other) result=PH_SIMPLE(b.p,60,unsigned char)(b.p);
    else {
        uint32_t sid=sh_script_api_engine()->spawn_id(other);
        result=PH_VIRTUAL(b.p,clip<0 ? 61 : 62,unsigned char,uint32_t,int)(b.p,sid,clip);
    }
    lua_pushboolean(L,result);
    return 1;
}

static int l_body_is_on_ground(lua_State *L) { return l_is_on_ground(L); }
static int l_body_friction(lua_State *L) { return l_friction(L); }
static int l_body_set_friction(lua_State *L) { return l_set_friction(L); }
static int l_body_bounce(lua_State *L) { return l_bounce(L); }
static int l_body_set_bounce(lua_State *L) { return l_set_bounce(L); }

static int push_owner(lua_State *L, uint32_t sid)
{
    void *ent=sh_script_api_engine()->resolve(sid);
    if (ent) sh_script_api_push_engine_entity(L,ent);
    else lua_pushnil(L);
    return 1;
}

static int l_blocked_by(lua_State *L)
{
    body b;
    uint32_t sid=SH_SCRIPT_SPAWN_ID_NONE;
    if (!receiver(L,1,"blocked_by",&b)) return sh_script_gone(L,0);
    PH_VIRTUAL(b.p,70,uint32_t *,uint32_t *)(b.p,&sid);
    return push_owner(L,sid);
}

static int contact_list(lua_State *L, int entities)
{
    body b;
    int at=0;
    if (!receiver(L,1,entities ? "resting_entities" : "contacts",&b)) return sh_script_gone(L,0);
    __try {
        int n=PH_SIMPLE(b.p,entities ? 57 : 52,int)(b.p);
        lua_createtable(L,n,0);
        for (int i=0;i<n;i++) {
            void *item=PH_VIRTUAL(b.p,entities ? 58 : 53,void *,int)(b.p,i);
            if (!item) continue;
            if (entities) {
                push_owner(L,PH_AT(uint32_t,item,0x10));
                if (lua_isnil(L,-1)) { lua_pop(L,1); continue; }
            } else {
                ph_contact c=*(const ph_contact *)item;
                lua_createtable(L,0,18);
                ph_push_contact(L,&c);
            }
            lua_rawseti(L,-2,++at);
        }
    } __except(PH_FAULT) { return sh_script_gone(L,0); }
    return 1;
}
static int l_contacts(lua_State *L) { return contact_list(L,0); }
static int l_resting_entities(lua_State *L) { return contact_list(L,1); }

static int sweep(lua_State *L, const char *call, int slot)
{
    body b, other;
    void *model=NULL;
    int against=slot==43 ? 5 : 3;
    uint32_t mask=0;
    ph_trace t={0};
    ph_rotation r;
    float delta[3];
    if (slot==43) ph_read_rotation(L,2,call,&r);
    else if (slot==42) sh_script_api_check_vec(L,2,call,"a displacement",delta);
    else if (!lua_isnoneornil(L,2)) mask=ph_mask(L,2,call);
    if (!receiver(L,1,call,&b)) return sh_script_gone(L,0);
    if (!lua_isnoneornil(L,against)) {
        if (!receiver(L,against,call,&other) || !(model=ph_clip(other.p,other.index))) return sh_script_gone(L,0);
    }
    if (parametric(&b) || (slot!=44 && is(&b,"idPhysics_StaticMulti"))) return sh_script_gone(L,0);
    __try {
        if (slot==44) {
            lua_pushinteger(L,PH_VIRTUAL(b.p,44,uint32_t,void *,uint32_t)(b.p,model,mask));
            return 1;
        }
        t.fraction=1;
        PH_VIRTUAL(b.p,slot,void,ph_trace *,void *,void *,uint32_t)(b.p,&t,
            slot==42 ? (void *)delta : (void *)&r,model,SH_SCRIPT_SPAWN_ID_NONE);
    } __except(PH_FAULT) { return sh_script_gone(L,0); }
    return ph_push_trace(L,&t);
}

static int l_sweep(lua_State *L) { return sweep(L,"sweep",42); }
static int l_sweep_rotation(lua_State *L) { return sweep(L,"sweep_rotation",43); }
static int l_touching_contents(lua_State *L) { return sweep(L,"touching_contents",44); }

static int l_collision_model(lua_State *L)
{
    body b;
    if (!receiver(L,1,"collision_model",&b)) return sh_script_gone(L,0);
    __try { ph_push_model(L,ph_clip(b.p,b.index)); }
    __except(PH_FAULT) { return sh_script_gone(L,0); }
    return 1;
}

static int constraint(lua_State *L, int write)
{
    const char *call=write ? "set_joint_bodies" : "joint_bodies";
    body b, first, second;
    const char *name=sh_script_api_check_text(L,2,call,"a constraint name",1023);
    void *a=NULL,*z=NULL;
    if (!receiver(L,1,call,&b) || !af(&b)) return sh_script_gone(L,write);
    if (write) {
        uint64_t key;
        if (!sh_script_check_handle(L,3,SH_API_KIND_PHYSICS_BODY,call,&key) ||
            !resolve(&first,key) || first.p!=b.p) return sh_script_gone(L,1);
        a=af_body(&first,first.index);
        if (!lua_isnoneornil(L,4)) {
            if (!sh_script_check_handle(L,4,SH_API_KIND_PHYSICS_BODY,call,&key) ||
                !resolve(&second,key) || second.p!=b.p) return sh_script_gone(L,1);
            z=af_body(&second,second.index);
        }
        if (!a || a==z) return sh_script_gone(L,1);
    }
    __try {
        for (int i=0;i<PH_AT(int,b.p,0x118);i++) {
            void *j=PH_AT(void **,b.p,0x110)[i];
            const char *s=j ? PH_AT(const char *,j,0x10) : NULL;
            float center[3]={0};
            if (!s || _stricmp(s,name)) continue;
            if (write) {
                if (!remember(&b,JOINT,j)) return sh_script_gone(L,1);
                connect_joint(j,a,z);
                lua_pushboolean(L,1);
                return 1;
            }
            PH_VIRTUAL(j,5,void,float *)(j,center);
            push_body(L,&b,af_index(&b,PH_AT(void *,j,0x18)));
            push_body(L,&b,af_index(&b,PH_AT(void *,j,0x20)));
            sh_script_api_push_vec(L,center);
            return 3;
        }
    } __except(PH_FAULT) { return sh_script_gone(L,write); }
    return sh_script_gone(L,write);
}

static int l_joint_bodies(lua_State *L) { return constraint(L,0); }
static int l_set_joint_bodies(lua_State *L) { return constraint(L,1); }

static int l_body_mass(lua_State *L) { return l_mass(L); }
static int l_body_set_mass(lua_State *L) { return l_set_mass(L); }
static int l_body_angles(lua_State *L) { return l_angles(L); }
static int l_body_set_angles(lua_State *L) { return l_set_angles(L); }
static int l_body_rotate(lua_State *L) { return l_rotate(L); }
static int l_body_impact_info(lua_State *L) { return l_impact_info(L); }
static int l_body_apply_impulse(lua_State *L) { return l_apply_impulse(L); }
static int l_body_add_force(lua_State *L) { return l_add_force(L); }
static int l_body_wake_physics(lua_State *L) { return l_wake_physics(L); }
static int l_body_sleep_physics(lua_State *L) { return l_sleep_physics(L); }
static int l_body_collision_model(lua_State *L) { return l_collision_model(L); }

#include "script_api_physics_body.gen.h"

void ph_register_body(void)
{
    static const sh_script_handle_ops ops={object};
    sh_script_handle_kind_ops(SH_API_KIND_PHYSICS_BODY,&ops);
    sh_script_api_add_closer(restore);
    sh_script_api_add_rows(k_api_physics_body,K_API_PHYSICS_BODY_COUNT);
}


#ifndef SH_SCRIPT_PURE
#include "../../script_hook_sites.h"
#endif

int ph_push_physics_update(lua_State *L, void *raw)
{
    site_physics_physics_update *f=raw;
    push_owner(L,PH_AT(uint32_t,f->p0,0x10));
    lua_pushnumber(L,f->p1*0.001);
    lua_pushnumber(L,f->p2*0.001);
    lua_pushboolean(L,f->ret);
    return 4;
}

int ph_push_collide(lua_State *L, void *raw)
{
    site_physics_collide *f=raw;
    ph_trace hit=*(ph_trace *)f->p2;
    float velocity[3];
    void *owner=NULL;
    memcpy(velocity,f->p3,sizeof velocity);
#ifndef SH_SCRIPT_PURE
    {
        const char *name=sh_rtti_class_of(*(const void *const **)f->p0);
        if (name && !strcmp(name,"idEntityPhysicsCallbacks")) owner=PH_AT(void *,f->p0,8);
        else if (name && sh_rtti_is_a(name,"idAnimatedEntityPhysicsCallbacks"))
            owner=sh_script_api_engine()->resolve(PH_AT(uint32_t,f->p0,8));
    }
#else
    owner=PH_AT(void *,f->p0,8);
#endif
    if (owner) sh_script_api_push_engine_entity(L,owner);
    else lua_pushnil(L);
    lua_pushinteger(L,f->p1);
    ph_push_trace(L,&hit);
    sh_script_api_push_vec(L,velocity);
    return 4;
}

