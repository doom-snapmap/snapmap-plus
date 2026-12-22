/* One game-thread copy per Play. idSnapGameModule loses the decl and frame,
 * so keep them before conversion, then zip the filtered groups to the map
 * file's actual names. Neither a name prefix nor a spatial hit proves ownership. */
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../world_modules_registry.h"
#include "../../script_api_common.h"
#include "../render/script_api_combat.h"
#ifndef SH_SCRIPT_PURE
#include "../../../backend_log.h"
#endif

typedef const unsigned char *bytes;
#define READ(t,p,o) (*(t const *)((bytes)(p) + (o)))
typedef struct member {
    char *name, *emitted;
    unsigned id;
    sh_script_handle handle;
} member;

typedef struct placement {
    char *name;
    int rotation, first, count;
    float origin[3], local[6], bounds[6];
} placement;

static struct {
    placement *rooms;
    member *members;
    int count, total, built, ready;
} map;
static unsigned generation;
static const int xy[8][4] = {
    {1,0,0,1}, {0,-1,1,0}, {-1,0,0,-1}, {0,1,-1,0},
    {-1,0,0,1}, {0,1,1,0}, {1,0,0,-1}, {0,-1,-1,0}
};
static const int yaw[8] = {0,90,180,270,180,90,0,270};

static void sh_world_clear(void)
{
    for (int i=0; i<map.count; ++i) free(map.rooms[i].name);
    for (int i=0; i<map.total; ++i) {
        free(map.members[i].name);
        free(map.members[i].emitted);
    }
    free(map.members);
    free(map.rooms);
    memset(&map,0,sizeof map);
}

static void discard(void)
{
    sh_world_clear();
#ifndef SH_SCRIPT_PURE
    backend_log("SCRIPTS: Play module data did not match the build. Room scripts cannot start on this map.");
#endif
}

static int frame(placement *r, bytes record)
{
    bytes decl = READ(bytes, READ(bytes,record,0), 0);
    const char *name = READ(const char *,decl,8);
    if (!name || !*name || !(r->name=_strdup(name))) return 0;
    r->rotation = READ(int,record,0x18);
    if ((unsigned)r->rotation >= 8) return 0;
    memcpy(r->origin,record+0xc,sizeof r->origin);
    memcpy(r->local,decl+0xa0,sizeof r->local);
    const int *m = xy[r->rotation];
    for (int i=0;i<3;i++) {
        if (!isfinite(r->origin[i]) || !isfinite(r->local[i]) ||
            !isfinite(r->local[i+3]) || r->local[i]>r->local[i+3]) return 0;
    }
    /* Each output axis uses exactly one signed local axis. */
    for (int i=0;i<3;i++) {
        int j = i==2 ? 2 : (m[2*i]==0);
        int s = i==2 ? 1 : m[2*i+j];
        r->bounds[i] = r->origin[i]+s*r->local[j+(s<0 ? 3 : 0)];
        r->bounds[i+3] = r->origin[i]+s*r->local[j+(s<0 ? 0 : 3)];
        if (!isfinite(r->bounds[i]) || !isfinite(r->bounds[i+3])) return 0;
    }
    return 1;
}

static int capture(bytes edit)
{
    int n = READ(int,edit,0x758), slots = READ(int,edit,0x6a8), ids = READ(int,edit,0x710);
    bytes records = READ(bytes,edit,0x750);
    const int *offset = READ(const int *,edit,0x720), *index = READ(const int *,edit,0x708);
    const bytes *entities = READ(const bytes *,edit,0x6a0);
    if ((unsigned)n>1000000 || (unsigned)slots>1000000 || (unsigned)ids>1000000 ||
        READ(int,edit,0x728)<n+2 || !offset || offset[0]!=0 || offset[n+1]!=ids) return 0;
    if (!(map.rooms=calloc(n+1,sizeof *map.rooms))) return 0;
    map.count=n;
    if (!(map.members=calloc(ids+1,sizeof *map.members))) return 0;
    map.total=ids;
    for (int i=0;i<n;i++) {
        placement *r = map.rooms+i;
        bytes row = records + (size_t)i*0x98;
        if (offset[i+1]<offset[i] || offset[i+1]>ids) return 0;
        if (!row[0x30]) continue;
        if (!frame(r,row)) return 0;
        r->first=offset[i];
        r->count=offset[i+1]-r->first;
        for (int j=r->first;j<offset[i+1];j++) {
            int slot=index[j];
            if ((unsigned)slot>=(unsigned)slots || !entities[slot]) return 0;
            bytes entry=entities[slot]+8;
            bytes def=READ(bytes,entry,0x150);
            const char *local=def ? READ(const char *,def,8) : NULL;
            map.members[j].id=READ(unsigned,entry,0x164);
            if (local && !(map.members[j].name=_strdup(local))) return 0;
        }
    }
    return 1;
}

void sh_world_capture(const void *edit)
{
    sh_world_clear();
    if (!edit) return;
    __try { if (!capture(edit)) discard(); }
    __except(EXCEPTION_EXECUTE_HANDLER) { discard(); }
}

static int by_id(const void *a, const void *b)
{
    const member *x=a, *y=b;
    return x->id!=y->id ? (x->id>y->id ? 1 : -1) : _stricmp(x->emitted,y->emitted);
}

static int finish(bytes build)
{
    bytes file=READ(bytes,build,0), modules=READ(bytes,build,0x58);
    if (!file || READ(int,build,0x60)!=map.count || READ(int,file,0x50)!=map.total+1) return 0;
    const bytes *rows=READ(const bytes *,file,0x48);
    for (int i=0;i<map.count;i++) {
        placement *r=map.rooms+i;
        if (!r->name) continue;
        for (int k=0;k<6;k++) {
            float v=READ(float,modules,(size_t)i*0x40+k*4);
            if (!isfinite(v) || fabsf(v-r->bounds[k])>0.05f) return 0;
        }
        for (int j=r->first;j<r->first+r->count;j++) {
            /* BuildMapFile emits worldspawn, each group in order, then globals. */
            bytes def=READ(bytes,rows[j+1],0x20);
            const char *name=READ(const char *,def,8);
            if (!name || !*name || !(map.members[j].emitted=_strdup(name))) return 0;
        }
        qsort(map.members+r->first,r->count,sizeof(member),by_id);
    }
    return 1;
}

void sh_world_finish(const void *build, int status)
{
    if (status || !build) { sh_world_clear(); return; }
    if (!map.rooms) return;
    __try { if (finish(build)) map.built=1; else discard(); }
    __except(EXCEPTION_EXECUTE_HANDLER) { discard(); }
}

static int by_name(const void *a, const void *b)
{
    return _stricmp((*(member *const *)a)->emitted,(*(member *const *)b)->emitted);
}

static int bind_entities(void)
{
    const sh_script_engine *e=sh_script_api_engine();
    if (!map.total || sh_script_realm()==SH_API_REALM_CLIENT) return 1;
    if (!e || !e->slots || !e->slot_spawn_id || !e->resolve) return 0;
    member **items=malloc(map.total*sizeof *items);
    int n=0, slots=e->slots(), ok=1;
    if (!items) return 0;
    for (int i=0;i<map.total;i++) if (map.members[i].emitted) items[n++]=map.members+i;
    qsort(items,n,sizeof *items,by_name);
    for (int i=1;i<n;i++) if (!by_name(items+i-1,items+i)) ok=0;
    __try {
        for (int i=0;ok && i<slots;i++) {
            uint32_t id=e->slot_spawn_id(i);
            if (id==SH_SCRIPT_SPAWN_ID_NONE || id==SH_SCRIPT_SPAWN_ID_WORLD) continue;
            void *ent=e->resolve(id);
            if (!ent) continue;
            member key={0}, *p=&key;
            key.emitted=READ(char *,ent,SH_COMBAT_ENT_NAME);
            if (!key.emitted || !*key.emitted) continue;
            member **hit=bsearch(&p,items,n,sizeof *items,by_name);
            if (hit) {
                if ((*hit)->handle || !((*hit)->handle=sh_script_handles_ref(id))) ok=0;
            }
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { ok=0; }
    free(items);
    return ok;
}

static int matches(const char *name, const char *key, const char *salt)
{
    if (!key) return 1;
    if (!_strnicmp(key,"maps/modules/",13)) return !_stricmp(key,name);
    if (!_strnicmp(key,"map-modules/",12)) key+=12;
    size_t n=strlen(salt);
    if (_strnicmp(name,"maps/modules/mods/",18) || _strnicmp(name+18,salt,n) || name[18+n]!='/') return 0;
    name+=19+n;
    n=strlen(key);
    return ! _strnicmp(name,key,n) && (!name[n] || !_stricmp(name+n,".decl"));
}

static void vec(lua_State *L, const char *key, const float *v)
{
    sh_script_api_push_vec(L,v);
    lua_setfield(L,-2,key);
}

static int placements(lua_State *L, void *filter)
{
    int at=0;
    lua_newtable(L);
    for (int i=0;map.ready && i<map.count;i++) {
        const placement *r=map.rooms+i;
        if (!r->name || !matches(r->name,filter,sh_script_salt(L))) continue;
        int rotation=r->rotation;
        lua_createtable(L,0,14);
        lua_pushinteger(L,i); lua_setfield(L,-2,"index");
        lua_pushinteger(L,generation); lua_setfield(L,-2,"generation");
        lua_pushfstring(L,"%I/%d",(lua_Integer)generation,i); lua_setfield(L,-2,"instance_id");
        lua_pushstring(L,r->name); lua_setfield(L,-2,"name");
        lua_pushinteger(L,rotation); lua_setfield(L,-2,"rotation");
        lua_pushinteger(L,yaw[rotation]); lua_setfield(L,-2,"yaw");
        lua_pushboolean(L,rotation>=4); lua_setfield(L,-2,"mirrored");
        vec(L,"origin",r->origin);
        vec(L,"local_min",r->local); vec(L,"local_max",r->local+3);
        vec(L,"bounds_min",r->bounds); vec(L,"bounds_max",r->bounds+3);
        lua_createtable(L,3,0);
        for (int k=0;k<3;k++) {
            const int *m=xy[rotation];
            float v[3]={k==2 ? 0.f : (float)m[k],k==2 ? 0.f : (float)m[k+2],k==2 ? 1.f : 0.f};
            sh_script_api_push_vec(L,v); lua_rawseti(L,-2,k+1);
        }
        lua_setfield(L,-2,"basis");
        lua_rawseti(L,-2,++at);
    }
    return 1;
}

static int l_modules(lua_State *L)
{
    const char *key=NULL;
    if (!lua_isnoneornil(L,1)) {
        key=sh_script_api_check_text(L,1,"snapmap.modules","a module name",SH_SCRIPT_TEXT_ANY);
        if (strchr(key,'\\')) {
            luaL_gsub(L,key,"\\","/");
            key=lua_tostring(L,-1);
        }
        if (*key=='/' || strstr(key,"..") || strstr(key,"//"))
            return sh_script_refuse(L,"Use a module path without empty or parent components");
    }
    return placements(L,(void *)key);
}

static const char *field(lua_State *L,const char *key)
{
    lua_getfield(L,2,key);
    return lua_isnil(L,-1) ? NULL : sh_script_api_check_text(L,-1,"snapmap.module_entities",key,SH_SCRIPT_TEXT_ANY);
}

static int l_module_entities(lua_State *L)
{
    lua_Integer index=luaL_checkinteger(L,1), id=-1;
    const char *cls=NULL,*def=NULL,*name=NULL;
    const sh_script_engine *e=sh_script_api_engine();
    int at=0;
    if (!lua_isnoneornil(L,2)) {
        if (lua_type(L,2)==LUA_TSTRING) name=sh_script_api_check_text(L,2,"snapmap.module_entities","a name",SH_SCRIPT_TEXT_ANY);
        else {
            luaL_checktype(L,2,LUA_TTABLE);
            cls=field(L,"class"); def=field(L,"def"); name=field(L,"name");
            lua_getfield(L,2,"id");
            if (!lua_isnil(L,-1)) id=luaL_checkinteger(L,-1);
            lua_getfield(L,2,"generation");
            if (!lua_isnil(L,-1) && luaL_checkinteger(L,-1)!=generation) {
                lua_pushnil(L); lua_pushliteral(L,"stale_room"); return 2;
            }
        }
    }
    lua_newtable(L);
    if (!map.ready || index<0 || index>=map.count || !e) return 1;
    const placement *r=map.rooms+index;
    for (int i=r->first;i<r->first+r->count;i++) {
        member *m=map.members+i;
        if (id!=-1 && id!=m->id) continue;
        if (name && (!m->name || _stricmp(m->name,name)) && _stricmp(m->emitted,name)) continue;
        void *ent=sh_script_handle_entity(m->handle);
        if (!ent || (cls && (!e->is_class || e->is_class(ent,cls)!=1))) continue;
        if (def) {
            char buf[1024];
            if (!e->def_name || !e->def_name(ent,buf,sizeof buf) || _stricmp(def,buf)) continue;
        }
        sh_script_push_entity(L,m->handle);
        lua_rawseti(L,-2,++at);
    }
    return 1;
}

static void ready(void)
{
    if (!map.built || map.ready) return;
    if (!bind_entities()) { discard(); return; }
    ++generation;
    map.ready=1;
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_MODULES_READY,placements,NULL,NULL);
}

static void end(int notify, int reload)
{
    if (map.ready && notify) sh_script_hook_dispatch(SH_SCRIPT_HOOK_MODULES_END,NULL,NULL,NULL);
    if (reload) {
        map.ready=0;
        for (int i=0;i<map.total;i++) map.members[i].handle=0;
    } else sh_world_clear();
}

#include "script_api_snapmap_world.gen.h"
void sh_world_register(void)
{
    sh_script_api_add_rows(k_api_snapmap_world,K_API_SNAPMAP_WORLD_COUNT);
    sh_script_module_events(ready,end);
}
