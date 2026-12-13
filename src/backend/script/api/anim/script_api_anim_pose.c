/* Share the owner's articulated pose and cloth state across its render entities. */
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "../../script_api_common.h"
#include "script_pose.h"
#include "script_anim.h"
#include "../../animation_sample.h"
#include "../../pose_layer.h"
#include "cloth/cloth.h"

#define POSE_PROGRAM "snapmap.pose_program"
#define POSE_CONTEXT "snapmap.pose_context"
#define POSE_PHYSICS 4
#define JOINT_EVENT_CAPACITY 128
#define RAD (3.14159265358979323846 / 180.)

typedef struct program {
    df_cloth_program *cloth;
    size_t joints, roles;
    double teleport_distance;
    char **names;
    unsigned char *usage;
    size_t *role_offsets;
    uint16_t *joint_roles;
    unsigned *events_per_role;
} program;

typedef struct {
    uint16_t sources[256];
    size_t joints;
    sh_pose_layer layer;
} role;

typedef struct instance {
    struct instance *next;
    lua_State *L;
    int program_ref;
    program *spec;
    df_cloth_state *cloth;
    void *native_group;
    sh_script_handle *roles;
    void **entities;
    float *frames, *pose, *published;
    float anchor[3];
    float last_origin[3];
    int have_origin;
    unsigned int *input_sources;
    int *input_joints;
    role *models;
    size_t nroles, ninputs;
    int last_ms, published_tick, applied;
} instance;

static instance *active;

static int fail(lua_State *L, const char *why) {
    lua_pushnil(L);
    lua_pushstring(L, why);
    return 2;
}

static void release_program(program *p) {
    size_t i;
    if (p->names) for (i=0; i<p->joints; i++) free(p->names[i]);
    free(p->names);
    free(p->usage);
    free(p->role_offsets);
    free(p->joint_roles);
    free(p->events_per_role);
    df_cloth_unload(p->cloth);
    memset(p,0,sizeof *p);
}

static int gc_program(lua_State *L) {
    release_program(lua_touserdata(L,1));
    return 0;
}

static size_t source_index(lua_State *L, int table, size_t item, size_t limit) {
    lua_Integer value;
    lua_rawgeti(L,table,(lua_Integer)item+1);
    value = lua_isinteger(L,-1) ? lua_tointeger(L,-1) : 0;
    lua_pop(L,1);
    if (value <= 0 || (lua_Unsigned)value > limit)
        luaL_error(L,"pose_program needs a joint index from 1 to the number of source joint names");
    return (size_t)value-1;
}

static int l_program(lua_State *L) {
    size_t count,i,r,roles;
    size_t *next;
    static const char *const keys[] = { "teleport_distance", NULL };
    sh_anim_options(L, 5, "anim.pose_program", keys);
    int top = lua_gettop(L);
    program *p;
    luaL_checktype(L,2,LUA_TTABLE);
    luaL_checktype(L,3,LUA_TTABLE);
    luaL_checktype(L,4,LUA_TTABLE);
    count = lua_rawlen(L,2);
    roles = lua_rawlen(L,4);
    if (!count || count > UINT16_MAX || !roles || roles > SH_SCRIPT_ENGINE_ENTITIES)
        return luaL_error(L,"pose_program needs source joint names and one joint list per render entity");
    p = lua_newuserdatauv(L,sizeof *p,0);
    memset(p,0,sizeof *p);
    luaL_setmetatable(L,POSE_PROGRAM);
    p->joints = count;
    p->roles = roles;
    p->teleport_distance = sh_anim_number(L, 5, "anim.pose_program", "teleport_distance", 150, FLT_MAX);
    if (!lua_isnil(L,1)) {
        size_t len;
        const char *blob = luaL_checklstring(L,1,&len);
        p->cloth = df_cloth_load(blob,len);
        if (!p->cloth || df_cloth_joint_count(p->cloth) != count)
            return luaL_error(L,"pose_program's cloth data must match its source skeleton");
    }
    p->names = calloc(count,sizeof *p->names);
    p->role_offsets = calloc(count+1,sizeof *p->role_offsets);
    p->usage = calloc(count,1);
    p->events_per_role = calloc(roles,sizeof *p->events_per_role);
    if (!p->names || !p->role_offsets || !p->usage || !p->events_per_role)
        return luaL_error(L,"not enough memory for pose_program");
    if (p->cloth) memcpy(p->usage,df_cloth_joint_usage(p->cloth),count);
    for (i=0; i<lua_rawlen(L,3); i++) p->usage[source_index(L,3,i,count)] |= POSE_PHYSICS;
    for (r=0; r<roles; r++) {
        size_t j, length;
        lua_rawgeti(L,4,(lua_Integer)r+1);
        luaL_checktype(L,-1,LUA_TTABLE);
        length=lua_rawlen(L,-1);
        if (!length || length>256) return luaL_error(L,"a render role needs from 1 to 256 model joints");
        for (j=0; j<length; j++) {
            i = source_index(L,lua_gettop(L),j,count);
            p->role_offsets[i+1]++;
            if ((p->usage[i]&DF_CLOTH_OUTPUT) || (r && (p->usage[i]&POSE_PHYSICS)))
                p->events_per_role[r] += 2;
        }
        lua_pop(L,1);
    }
    for (i=1; i<=count; i++) p->role_offsets[i] += p->role_offsets[i-1];
    p->joint_roles = malloc(p->role_offsets[count]*sizeof *p->joint_roles);
    if (!p->joint_roles) return luaL_error(L,"not enough memory for pose_program joint roles");
    next=lua_newuserdatauv(L,count*sizeof *next,0);
    memcpy(next,p->role_offsets,count*sizeof *next);
    for (r=0; r<roles; r++) {
        size_t j;
        lua_rawgeti(L,4,(lua_Integer)r+1);
        for (j=0; j<lua_rawlen(L,-1); j++) {
            i=source_index(L,lua_gettop(L),j,count);
            if (next[i]>p->role_offsets[i] && p->joint_roles[next[i]-1]==r)
                return luaL_error(L,"pose_program has a duplicate joint on one render entity");
            p->joint_roles[next[i]++]=(uint16_t)r;
        }
        lua_pop(L,1);
    }
    lua_pop(L,1);
    for (i=0; i<count; i++) {
        const char *name;
        size_t len;
        if (!p->usage[i]) continue;
        size_t first=p->role_offsets[i];
        if (first==p->role_offsets[i+1] ||
            ((p->usage[i]&(POSE_PHYSICS|DF_CLOTH_INPUT)) && p->joint_roles[first]))
            return luaL_error(L,"pose_program needs every reference and physical joint on its primary actor");
        lua_rawgeti(L,2,(lua_Integer)i+1);
        name = luaL_checklstring(L,-1,&len);
        if (!len || memchr(name,0,len)) return luaL_error(L,"pose_program needs nonempty joint names");
        p->names[i] = malloc(len+1);
        if (!p->names[i]) return luaL_error(L,"not enough memory for pose_program joint names");
        memcpy(p->names[i],name,len+1);
        lua_pop(L,1);
    }
    lua_settop(L,top+1);
    return 1;
}

static int named_joint(void *ent, const char *name) {
    sh_script_earg a = sh_script_earg_text('s',name), result;
    if (!sh_script_api_event(ent,"getJointHandle",&a,1,&result) || result.type!='i') return -1;
    return result.i;
}

static int l_joint_snapshot(lua_State *L) {
    const sh_script_engine *engine = sh_script_api_engine();
    void *ent = sh_script_api_entity(L, 1, "joint_snapshot", NULL);
    int joints[256], ticks;
    size_t count;
    float *matrices;
    luaL_checktype(L, 2, LUA_TTABLE);
    count = lua_rawlen(L, 2);
    if (!count || count > 256) return luaL_error(L, "joint_snapshot needs 1 to 256 joint names");
    if (!ent || !engine || !engine->joint_snapshot) return fail(L, "the entity has no published skeletal pose");
    for (size_t i = 0; i < count; i++) {
        size_t len;
        lua_rawgeti(L, 2, (lua_Integer)i + 1);
        const char *name = luaL_checklstring(L, -1, &len);
        if (!len || memchr(name, 0, len)) return luaL_error(L, "joint_snapshot needs nonempty joint names");
        joints[i] = named_joint(ent, name);
        if (joints[i] < 0) return fail(L, "the model has no joint with that name");
        lua_pop(L, 1);
    }
    matrices = lua_newuserdatauv(L, count * 12 * sizeof(float), 0);
    if (!engine->joint_snapshot(ent, joints, count, matrices, &ticks))
        return fail(L, "the entity has no published skeletal pose");
    lua_createtable(L, (int)count, 0);
    for (size_t i = 0; i < count; i++) {
        lua_createtable(L, 12, 0);
        for (int k = 0; k < 12; k++) {
            lua_pushnumber(L, matrices[i * 12 + k]);
            lua_rawseti(L, -2, k + 1);
        }
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_pushinteger(L, ticks);
    return 2;
}

static void number_field(lua_State *L, const char *name, lua_Number value) {
    lua_pushnumber(L, value);
    lua_setfield(L, -2, name);
}

static int l_animation_snapshot(lua_State *L) {
    const sh_script_engine *engine = sh_script_api_engine();
    void *ent = sh_script_api_entity(L, 1, "animation_snapshot", NULL);
    if (!ent || !engine || !engine->animation_sample) { lua_pushnil(L); return 1; }
    size_t size = engine->animation_sample(ent, NULL, 0);
    if (!size) { lua_pushnil(L); return 1; }
    sh_animation_sample *sample = lua_newuserdatauv(L, size, 0);
    if (engine->animation_sample(ent, sample, size) != size) { lua_pushnil(L); return 1; }
    lua_createtable(L, 0, 6);
    number_field(L, "tick", sample->tick);
    number_field(L, "delta_ticks", sample->delta);
    if (sample->completed_tick >= 0) {
        number_field(L, "completed_tick", sample->completed_tick);
        lua_pushboolean(L, sample->current_uses_completed);
        lua_setfield(L, -2, "current_uses_completed");
        lua_pushboolean(L, sample->history_uses_completed);
        lua_setfield(L, -2, "history_uses_completed");
    }
    lua_createtable(L, sample->count, 0);
    for (int i = 0; i < sample->count; i++) {
        const sh_animation_command *row = sample->commands + i;
        lua_createtable(L, 0, 9);
        lua_pushstring(L, row->op == SH_MD6_BLEND ? "blend" : "leaf");
        lua_setfield(L, -2, "kind");
        number_field(L, "weight", row->weight);
        if (row->op == SH_MD6_BLEND) {
            number_field(L, "operation", row->blend);
            number_field(L, "filter_group", row->filter);
            number_field(L, "origin_blend", row->origin);
        } else {
            if (row->name) {
                lua_pushstring(L, (const char *)sample + row->name);
                lua_setfield(L, -2, "clip");
            }
            if (row->frames) {
                number_field(L, "frame", row->frame + (double)row->fraction);
                number_field(L, "origin_frame", row->origin_frame + (double)row->origin_fraction);
                number_field(L, "frames", row->frames);
                number_field(L, "fps", row->rate);
            }
            number_field(L, "flags", row->flags);
            number_field(L, "weight_group", row->weight_group);
            number_field(L, "joint_overrides", row->joint_mod_bytes / 64);
        }
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "commands");
    return 1;
}

static int read_inputs(instance *s, const sh_script_engine *engine) {
    int tick;
    if (!s->ninputs) return 1;
    if (!engine->joint_snapshot(s->entities[0], s->input_joints, s->ninputs, s->published, &tick))
        return 0; /* The roles still resolve. Wait for the next published sample. */
    if (tick < 0 || tick < s->published_tick) return -1;
    s->published_tick = tick;
    for (size_t j = 0; j < s->ninputs; j++) {
        const float *local = s->published + 12*j;
        const float *owner = s->frames;
        float *pose = s->pose + 12*s->input_sources[j];
        for (int i = 0; i < 3; i++) {
            for (int k = 0; k < 4; k++) {
                float v = owner[i]*local[k] + owner[4+i]*local[4+k] + owner[8+i]*local[8+k];
                if (k == 3) v = (v + owner[4*i+3] - s->anchor[i]) * SH_POSE_METRES_PER_UNIT;
                if (!isfinite(v)) return -1;
                pose[4*i+k] = v;
            }
        }
    }
    return 1;
}

static int receiver_frame(const sh_script_engine *engine, void *entity, float *m) {
    float axis[9], origin[3];
    int i,j;
    int (*read_axis)(void *, float *) = engine ? (engine->body_axis ? engine->body_axis : engine->axis) : NULL;
    if (!engine || !engine->origin || !read_axis || !engine->origin(entity,origin) || !read_axis(entity,axis)) return 0;
    for (i=0; i<3; i++) {
        for (j=0; j<3; j++) m[4*i+j]=axis[3*i+j];
        m[4*i+3]=origin[i];
    }
    return 1;
}

static int set_joint(void *entity, int joint_index, const sh_pose_driver *driver) {
    sh_script_earg args[3];
    float xyz[3]={0}, ang[3]={0};
    int i;
    if (driver) {
        const float *local = driver->matrix;
        double horizontal;
        for (i=0; i<3; i++) xyz[i]=local[4*i+3];
        horizontal=hypot(local[0],local[4]);
        ang[0]=(float)(atan2(-local[8],horizontal)/RAD);
        ang[1]=(float)((horizontal > 1e-6 ? atan2(local[4],local[0]) : atan2(-local[1],local[5]))/RAD);
        ang[2]=horizontal > 1e-6 ? (float)(atan2(local[9],local[10])/RAD) : 0;
    }
    args[0]=sh_script_earg_int(joint_index);
    args[1]=sh_script_earg_int(driver ? 4 : 0);
    args[2]=sh_script_earg_vec(xyz);
    if (!sh_script_api_event(entity,"setJointPos",args,3,NULL)) return 0;
    args[2]=sh_script_earg_vec(ang);
    args[2].type='a';
    return sh_script_api_event(entity,"setJointAngle",args,3,NULL);
}

static void *resolve(sh_script_handle h) {
    void *entity = sh_script_handle_entity(h);
    const sh_script_engine *e = sh_script_api_engine();
    if (!entity && sh_script_handle_known(h) && e && e->resolve)
        entity = e->resolve(sh_script_handle_spawn_id(h));
    return entity;
}

static int has_room(const program *p, void *const *entities, const sh_script_engine *e) {
    size_t r;
    if (!e || !e->synchronous_joint_event_room) return 0;
    for (r=0; r<p->roles; r++) {
        unsigned need=p->events_per_role[r];
        if (need && (!entities[r] || need>JOINT_EVENT_CAPACITY ||
                     e->synchronous_joint_event_room(entities[r])<(int)need)) return 0;
    }
    return 1;
}

static void dispose(instance *s, int unref) {
    size_t i;
    const sh_script_engine *engine=sh_script_api_engine();
    if (s->native_group && engine && engine->pose_unbind) {
        engine->pose_unbind(s->native_group);
    }
    if (s->models) for (i=0; i<s->nroles; i++) {
        role *r=&s->models[i];
        if (!s->native_group && s->applied && engine && engine->synchronous_joint_event_room && r->layer.capacity) {
            void *entity=resolve(s->roles[i]);
            if (entity && engine->synchronous_joint_event_room(entity)>=(int)(r->layer.capacity*2))
                for (size_t j=0; j<r->joints; j++)
                    if (r->sources[j]!=UINT16_MAX) set_joint(entity,(int)j,NULL);
        }
        free(r->layer.drivers);
    }
    if (unref && s->program_ref!=LUA_NOREF) luaL_unref(s->L,LUA_REGISTRYINDEX,s->program_ref);
    df_cloth_destroy(s->cloth);
    free(s->roles);
    free(s->entities);
    free(s->frames);
    free(s->pose);
    free(s->models);
    free(s->input_sources);
    free(s->input_joints);
    free(s->published);
    free(s);
}

static int gc_context(lua_State *L) {
    lua_State *owner = *(lua_State **)lua_touserdata(L,1);
    instance **link = &active;
    while (*link) {
        instance *s = *link;
        if (s->L==owner) {
            *link=s->next;
            dispose(s,0);
        } else link=&s->next;
    }
    return 0;
}

static int reset_cloth_at_owner(instance *s) {
    float rest[12];
    size_t i, r;
    for (i = 0; i < 3; i++) {
        s->anchor[i] = s->frames[i * 4 + 3];
        for (r = 0; r < 3; r++) rest[4 * i + r] = s->frames[4 * r + i];
        rest[4 * i + 3] = 0.f;
    }
    if (!s->spec->cloth) return 1;
    df_cloth_destroy(s->cloth);
    s->cloth = df_cloth_create(s->spec->cloth, rest);
    return s->cloth != NULL;
}

static int publish_pose(instance *s, const sh_script_engine *e, int now) {
    size_t i;
    sh_pose_sample sample = {0};
    sample.owner = s->roles[0];
    sample.tick = now;
    sample.count = s->spec->joints;
    sample.matrix = s->pose;
    memcpy(sample.anchor, s->anchor, sizeof sample.anchor);
    for (i = 0; i < s->nroles; i++) {
        role *r = &s->models[i];
        if (r->joints && !sh_pose_layer_build(&r->layer, &sample, s->roles[0], s->roles[i], now,
                                              r->sources, r->joints, s->frames + 12 * i)) return 0;
    }
    s->applied = 1;
    for (i = 0; i < s->nroles; i++) {
        size_t count;
        const sh_pose_driver *drivers = sh_pose_layer_read(&s->models[i].layer, s->roles[0], s->roles[i], now, &count);
        if (s->native_group) {
            if (!e->pose_publish(s->native_group, i, drivers, count)) return 0;
        } else {
            for (size_t j = 0; j < count; j++) if (!set_joint(s->entities[i], drivers[j].joint, drivers + j)) return 0;
        }
    }
    return 1;
}

static int step(instance *s, int now) {
    const sh_script_engine *e = sh_script_api_engine();
    size_t i;
    float dt;
    for (i=0; i<s->nroles; i++) {
        s->entities[i]=resolve(s->roles[i]);
        if (!s->entities[i] || !receiver_frame(e,s->entities[i],s->frames+12*i)) return 0;
    }
    if (s->have_origin) {
        float dx = s->frames[3] - s->last_origin[0];
        float dy = s->frames[7] - s->last_origin[1];
        float dz = s->frames[11] - s->last_origin[2];
        /* Teleport threshold (~2.85 m in a single tick): re-anchor cloth cleanly so hair never stretches. */
        if (dx*dx + dy*dy + dz*dz > s->spec->teleport_distance * s->spec->teleport_distance) {
            if (!reset_cloth_at_owner(s)) return 0;
        }
    }
    s->last_origin[0] = s->frames[3];
    s->last_origin[1] = s->frames[7];
    s->last_origin[2] = s->frames[11];
    s->have_origin = 1;
    if (now <= s->last_ms) { s->last_ms=now; return 1; }
    if (!s->native_group && !has_room(s->spec,s->entities,e)) return 0;
    dt=(float)((double)now-s->last_ms)*.001f;
    s->last_ms=now;
    int input_state = read_inputs(s, e);
    if (input_state <= 0) return input_state == 0;
    if (s->cloth) {
        if (!df_cloth_step(s->cloth,dt,s->pose,NULL,NULL,NULL,NULL)) return 0;
    }
    return publish_pose(s, e, now);
}

static void frame(void) {
    instance **link=&active;
    int now;
    if (!active || !sh_script_api_now_ms(&now)) return;
    while (*link) {
        instance *s=*link;
        if (step(s,now)) link=&s->next;
        else {
            *link=s->next;
            dispose(s,1);
        }
    }
}

static void open_pose(lua_State *L) {
    lua_State **owner;
    luaL_newmetatable(L,POSE_PROGRAM);
    lua_pushcfunction(L,gc_program);
    lua_setfield(L,-2,"__gc");
    lua_pop(L,1);
    owner=lua_newuserdatauv(L,sizeof *owner,0);
    lua_rawgeti(L,LUA_REGISTRYINDEX,LUA_RIDX_MAINTHREAD);
    *owner=lua_tothread(L,-1);
    lua_pop(L,1);
    luaL_newmetatable(L,POSE_CONTEXT);
    lua_pushcfunction(L,gc_context);
    lua_setfield(L,-2,"__gc");
    lua_setmetatable(L,-2);
    lua_setfield(L,LUA_REGISTRYINDEX,POSE_CONTEXT ".instance");
}

static int prepare(instance *s, const sh_script_engine *e, int use_native) {
    program *p=s->spec;
    size_t i,r;
    s->input_joints=calloc(p->joints,sizeof *s->input_joints);
    s->input_sources=calloc(p->joints,sizeof *s->input_sources);
    s->models=calloc(p->roles,sizeof(role));
    s->frames=calloc(p->roles,12*sizeof(float));
    s->pose=calloc(p->joints,12*sizeof(float));
    if (!s->input_sources || !s->input_joints || !s->models || !s->frames || !s->pose) return 0;
    s->published_tick = -1;
    for (r=0; r<p->roles; r++) {
        role *model=&s->models[r];
        memset(model->sources,0xff,sizeof model->sources);
        model->layer.capacity=p->events_per_role[r]/2;
        if (model->layer.capacity) {
            model->layer.drivers=calloc(model->layer.capacity,sizeof(sh_pose_driver));
            if (!model->layer.drivers) return 0;
        }
        if (!receiver_frame(e,s->entities[r],s->frames+12*r)) return 0;
    }
    s->last_origin[0]=s->frames[3];
    s->last_origin[1]=s->frames[7];
    s->last_origin[2]=s->frames[11];
    s->have_origin=1;
    for (i=0; i<p->joints; i++) {
        size_t member;
        unsigned int flags=p->usage[i];
        if (!flags) continue;
        if (p->role_offsets[i+1]-p->role_offsets[i]==1) flags &= ~POSE_PHYSICS;
        if (!flags) continue;
        for (member=p->role_offsets[i]; member<p->role_offsets[i+1]; member++) {
            r=p->joint_roles[member];
            int handle=named_joint(s->entities[r],p->names[i]);
            if ((unsigned)handle >= 256) return 0;
            if (!r && (flags&(DF_CLOTH_INPUT|POSE_PHYSICS))) {
                s->input_sources[s->ninputs]=(unsigned)i;
                s->input_joints[s->ninputs++]=handle;
            }
            if ((flags&DF_CLOTH_OUTPUT) || (r && (flags&POSE_PHYSICS))) {
                role *model=&s->models[r];
                if (model->sources[handle]!=UINT16_MAX) return 0;
                model->sources[handle]=(uint16_t)i;
                if (model->joints <= (unsigned)handle) model->joints=(size_t)handle+1;
            }
        }
    }
    if (s->ninputs) {
        s->published = calloc(s->ninputs, 12 * sizeof *s->published);
        if (!s->published) return 0;
    }
    if (!sh_script_api_now_ms(&s->last_ms)) return 0;
    if (!reset_cloth_at_owner(s)) return 0;
    if (use_native) {
        s->native_group = e->pose_bind(s->entities, s->nroles);
        if (!s->native_group) return 0;
        /* Seed the initial pose immediately if the owner already has a published frame. */
        if (read_inputs(s, e) > 0) {
            if (!s->cloth || df_cloth_step(s->cloth, 0.001f, s->pose, NULL, NULL, NULL, NULL)) {
                (void)publish_pose(s, e, s->last_ms);
            }
        }
    }
    return 1;
}

static int l_bind(lua_State *L) {
    program *p=luaL_checkudata(L,2,POSE_PROGRAM);
    const sh_script_engine *e=sh_script_api_engine();
    sh_script_handle *handles;
    void **entities;
    size_t i,j;
    instance *s,*old;
    lua_State *main_state;
    int use_native;
    luaL_checktype(L,3,LUA_TTABLE);
    if (lua_rawlen(L,3)+1!=p->roles) return fail(L,"the render entities do not match the program's role list");
    handles=lua_newuserdatauv(L,p->roles*sizeof *handles,0);
    entities=lua_newuserdatauv(L,p->roles*sizeof *entities,0);
    for (i=0; i<p->roles; i++) {
        if (i) lua_rawgeti(L,3,(lua_Integer)i);
        entities[i]=sh_script_api_entity(L,i ? lua_gettop(L) : 1,"bind_pose",handles+i);
        if (i) lua_pop(L,1);
        if (!entities[i] || !sh_script_api_owns(L,handles[i])) return fail(L,"every render entity must belong to this mod");
        for (j=0; j<i; j++) if (handles[j]==handles[i]) return fail(L,"a render entity occurs twice in this pose");
    }
    use_native = (e && e->pose_bind && e->pose_publish && e->pose_unbind) ? 1 : 0;
    if (!use_native) {
        for (i=0; i<p->roles; i++) {
            if (p->events_per_role[i]>JOINT_EVENT_CAPACITY) {
                lua_pushnil(L);
                lua_pushfstring(L,"pose model %d needs %d joint events per frame (engine limit %d)",
                                (int)i+1,(int)p->events_per_role[i],JOINT_EVENT_CAPACITY);
                return 2;
            }
        }
        if (!e || !e->synchronous_joint_event_room)
            return fail(L,"same-frame joint pose publication is unavailable on this engine");
    }
    if (!e || !e->joint_snapshot)
        return fail(L,"published skeletal pose input is unavailable on this engine");
    for (old=active; old; old=old->next) {
        if (old->spec==p && old->nroles==p->roles && !memcmp(old->roles,handles,p->roles*sizeof *handles)) {
            lua_pushboolean(L,1);
            return 1;
        }
        for (i=0; i<old->nroles; i++) for (j=0; j<p->roles; j++)
            if (old->roles[i]==handles[j]) return fail(L,"a render entity is already in a bound pose");
    }
    if (!use_native && !has_room(p,entities,e)) return fail(L,"the model has too few free joint events for this pose");
    lua_rawgeti(L,LUA_REGISTRYINDEX,LUA_RIDX_MAINTHREAD);
    main_state=lua_tothread(L,-1);
    lua_pop(L,1);
    lua_pushvalue(L,2);
    {
        int ref=luaL_ref(L,LUA_REGISTRYINDEX);
        s=calloc(1,sizeof *s);
        if (!s) { luaL_unref(L,LUA_REGISTRYINDEX,ref); return fail(L,"not enough memory for the pose"); }
        s->program_ref=ref;
    }
    s->L=main_state;
    s->spec=p;
    s->nroles=p->roles;
    s->roles=malloc(p->roles*sizeof *handles);
    s->entities=malloc(p->roles*sizeof *entities);
    if (s->roles && s->entities) {
        memcpy(s->roles,handles,p->roles*sizeof *handles);
        memcpy(s->entities,entities,p->roles*sizeof *entities);
        if (prepare(s,sh_script_api_engine(),use_native)) {
            s->next=active;
            active=s;
            lua_pushboolean(L,1);
            return 1;
        }
    }
    dispose(s,1);
    return fail(L,"a render role's model, declared joint, or game clock is unavailable");
}

static int l_is_pose_bound(lua_State *L) {
    sh_script_handle owner;
    if (!sh_script_api_entity(L,1,"is_pose_bound",&owner)) return fail(L,"the entity is gone");
    instance *s=active;
    while (s && s->roles[0]!=owner) s=s->next;
    lua_pushboolean(L,s!=NULL);
    return 1;
}

static int l_unbind(lua_State *L) {
    sh_script_handle owner;
    instance **link=&active;
    if (!sh_script_api_entity(L,1,"unbind_pose",&owner)) return fail(L,"the entity is gone");
    if (!sh_script_api_owns(L,owner)) return fail(L,"the pose must belong to this mod");
    while (*link) {
        instance *s=*link;
        if (s->roles[0]==owner) {
            *link=s->next;
            dispose(s,1);
            break;
        }
        link=&s->next;
    }
    lua_pushboolean(L,1);
    return 1;
}

#include "script_api_anim_pose.gen.h"

void sh_script_pose_register(void) {
    sh_script_api_add_rows(k_api_anim_pose, K_API_ANIM_POSE_COUNT);
    sh_script_api_add_opener(open_pose);
    sh_script_api_on_frame(frame);
}
