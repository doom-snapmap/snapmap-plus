/* A script owns its channel, never the web or another animator's clock. */
#include "script_anim.h"
#include "../net/script_api_net.h"
#include <float.h>

typedef void *(*get_fn)(void *);
typedef int (*ticks_fn)(void *);
typedef void (*destroy_fn)(void *, unsigned);
typedef void (*unregister_fn)(void *, void *, unsigned char);
typedef unsigned char (*register_fn)(void *, void *, void *);
typedef unsigned char (*play_fn)(void *, void *, const void *, int, float, int, int,
                                 const void *, int, void **, unsigned char);
typedef void (*seek_fn)(void *, int, int, float);
typedef void (*active_fn)(void *, unsigned);
typedef void (*delta_fn)(const void *, float *, float *);
static sh_anim_host host;

typedef struct clip {
    const void *resource;
    int frames, fps;
} clip;

typedef struct options {
    int loop, group, blend, filter, origin, fade_ms;
    float rate, weight, phase, blend_in;
} options;

typedef struct layer {
    struct layer *next;
    sh_anim_model model;
    clip asset;
    char *salt;
    unsigned journal;
    uint32_t spawn;
    void *stack, *leaf;
    int fade_ms, stopping, deadline, hz, in_graph;
    /* Caller-owned idAnimator_Channel. The stack's allocator owns the nodes. */
    uint64_t native[0xf8/8];
} layer;
static layer *layers;

/* Alias names and clip references are atomic strings. Search the parent
 * declarations like the engine, using the first loaded compatible variant
 * so clip_info and play_animation agree even for a multi-clip alias. */
static int compatible(const sh_anim_model *m, const void *asset, clip *out)
{
    if (!asset || !m->skel) return 0;
    void *data = ANIM_PTR(asset, 0x58);
    if (!data) return 0;
    const char *a = ANIM_PTR(asset, 0x50), *b = ANIM_PTR(m->skel, 8);
    int match = a && b && !_stricmp(a, b);
    void **mapped = ANIM_PTR(asset, 0x38);
    for (int i = 0; !match && mapped && i < ANIM_AT(int, asset, 0x40); i++)
        match = mapped[i] == m->skel;
    if (!match) return 0;
    out->resource = asset;
    out->frames = ANIM_AT(uint16_t, data, 0x10);
    out->fps = ANIM_AT(uint16_t, data, 0x12);
    return out->frames > 0 && out->fps > 0;
}

static int lookup(const sh_anim_model *m, const char *name, clip *out)
{
    if (!host.clip) return 0;
    __try {
        void *slow = m->decl, *fast = m->decl;
        for (void *d = m->decl; d; d = ANIM_PTR(d, 0x98)) {
            uint8_t *aliases = ANIM_PTR(d, 0x2a8);
            for (int i = 0; aliases && i < ANIM_AT(int, d, 0x2b0); i++) {
                void *row = aliases + (size_t)i * 40;
                const char *alias = ANIM_PTR(row, 0);
                if (!alias || _stricmp(alias, name)) continue;
                const char **refs = ANIM_PTR(row, 0x10);
                for (int j = 0; refs && j < ANIM_AT(int, row, 0x18); j++)
                    if (refs[j] && compatible(m, host.clip(refs[j]), out)) return 1;
                return 0;
            }
            slow = ANIM_PTR(slow, 0x98);
            if (fast) fast = ANIM_PTR(fast, 0x98);
            if (fast) fast = ANIM_PTR(fast, 0x98);
            if (fast && fast == slow) return 0;
        }
        return compatible(m, host.clip(name), out);
    } __except (ANIM_AV) { return 0; }
}

static void *stack_of(void *entity)
{
    return ((get_fn)sh_anim_slot(entity, 0x290))(entity);
}

/* WRAP_REPEAT belongs to the playing leaf, not to the clip file. Walk only genuine child-node fields per
 * idMD6Node::nodeType_t (0 branch, 1..2 leaf, 3..4 blend branch with animationList at +0x58, 5 bestLeaf, 6 tagFilter). */
static int repeating(void *node, const void *asset, int depth)
{
    if (!node || depth >= 128) return 0;
    int type = ANIM_AT(uint8_t, node, 8);
    if (type == 1 || type == 2)
        return ANIM_PTR(node, 0x10) == asset && ANIM_AT(uint8_t, node, 0x1d) == 1;
    if (type == 0)
        return repeating(ANIM_PTR(node, 0x10), asset, depth+1) || repeating(ANIM_PTR(node, 0x18), asset, depth+1);
    if (type == 3 || type == 4) {
        if (repeating(ANIM_PTR(node, 0x10), asset, depth+1) || repeating(ANIM_PTR(node, 0x18), asset, depth+1))
            return 1;
        if (type == 4 && repeating(ANIM_PTR(node, 0x78), asset, depth+1)) return 1;
        void **children = ANIM_PTR(node, 0x58);
        int n = ANIM_AT(int, node, 0x60);
        for (int i = 0; children && i < n && i < 256; i++)
            if (repeating(children[i], asset, depth+1)) return 1;
        return 0;
    }
    if (type == 5) {
        int i = ANIM_AT(uint16_t, node, 0x94);
        void **children = ANIM_PTR(node, 0x10);
        return children && i < ANIM_AT(int, node, 0x18) && repeating(children[i], asset, depth+1);
    }
    return 0;
}

static int has_leaf(void *node, const void *leaf, int depth)
{
    if (!node || depth >= 128) return 0;
    if (node == leaf) return 1;
    int type = ANIM_AT(uint8_t, node, 8);
    if (type == 0)
        return has_leaf(ANIM_PTR(node, 0x10), leaf, depth+1) || has_leaf(ANIM_PTR(node, 0x18), leaf, depth+1);
    if (type == 3 || type == 4) {
        if (has_leaf(ANIM_PTR(node, 0x10), leaf, depth+1) || has_leaf(ANIM_PTR(node, 0x18), leaf, depth+1))
            return 1;
        if (type == 4 && has_leaf(ANIM_PTR(node, 0x78), leaf, depth+1)) return 1;
        void **children = ANIM_PTR(node, 0x58);
        int n = ANIM_AT(int, node, 0x60);
        for (int i = 0; children && i < n && i < 256; i++)
            if (has_leaf(children[i], leaf, depth+1)) return 1;
        return 0;
    }
    if (type == 5) {
        int i = ANIM_AT(uint16_t, node, 0x94);
        void **children = ANIM_PTR(node, 0x10);
        return children && i < ANIM_AT(int, node, 0x18) && has_leaf(children[i], leaf, depth+1);
    }
    return 0;
}

static void number(lua_State *L, const char *key, double value)
{
    lua_pushnumber(L, value);
    lua_setfield(L, -2, key);
}

static int l_clip_info(lua_State *L)
{
    const char *want = sh_script_api_check_text(L, 2, "clip_info", "a clip or alias", SH_SCRIPT_TEXT_ANY);
    sh_anim_model m;
    clip a;
    float delta[3], axis[9];
    int looped = 0, ok = 0;
    if (!sh_anim_model_of(L, "clip_info", &m) || !lookup(&m, want, &a))
        return sh_anim_fail(L, 0, "choose a loaded clip or alias for this skeleton");
    __try {
        ANIM_FN(AiAnimDelta, delta_fn)(a.resource, delta, axis);
        void *stack = stack_of(m.entity);
        looped = stack && repeating(ANIM_PTR(stack, 0x29d0), a.resource, 0);
        for (layer *l = layers; l && !looped; l = l->next)
            if (l->model.handle == m.handle && l->stack == stack && l->asset.resource == a.resource &&
                ANIM_PTR(l->native, 0x60) && has_leaf(ANIM_PTR(l->native, 0x60), l->leaf, 0))
                looped = repeating(l->leaf, a.resource, 0);
        ok = 1;
    } __except (ANIM_AV) { ok = 0; }
    if (!ok) return sh_anim_fail(L, 0, "the clip has no readable root motion");
    const double degrees = 180.0 / 3.14159265358979323846;
    double planar = hypot(axis[0], axis[1]);
    lua_createtable(L, 0, 6);
    lua_pushinteger(L, a.frames); lua_setfield(L, -2, "frames");
    lua_pushinteger(L, a.fps); lua_setfield(L, -2, "fps");
    number(L, "duration", (double)(a.frames-1) / a.fps);
    sh_script_api_push_vec(L, delta); lua_setfield(L, -2, "root_translation");
    lua_createtable(L, 0, 3);
    number(L, "pitch", atan2(-axis[2], planar) * degrees);
    number(L, "yaw", (planar > 1e-6 ? atan2(axis[1], axis[0]) : atan2(-axis[3], axis[4])) * degrees);
    number(L, "roll", planar > 1e-6 ? atan2(axis[5], axis[8]) * degrees : 0);
    lua_setfield(L, -2, "root_rotation");
    lua_pushboolean(L, looped); lua_setfield(L, -2, "looped");
    return 1;
}

static int linked(layer *l)
{
    void **slots = ANIM_PTR(l->stack, 0x2988);
    for (int i = 0; slots && i < ANIM_AT(int, l->stack, 0x2990); i++)
        if (slots[i] == l->native) return 1;
    return 0;
}

static int retire(void *object)
{
    layer *l = object, **link = &layers;
    const sh_script_engine *e = sh_script_api_engine();
    while (*link && *link != l) link = &(*link)->next;
    if (!*link) return 0;
    /* Sweep runs after the engine removed the entity. Never follow a dead
     * spawn's stack (or the same address reused for a different spawn). */
    __try {
        if (l->stack && e && e->resolve && e->resolve(l->spawn) == l->model.entity &&
            stack_of(l->model.entity) == l->stack && linked(l)) {
            /* keepSlot=false releases all six nodes, clears flags, shifts
             * both lists and invalidates the stack's cached graph. */
            ANIM_FN(AnimUnregister, unregister_fn)(l->native, l->stack, 0);
            if (linked(l)) return 0;
        }
        if (l->native[0]) ((destroy_fn)sh_anim_slot(l->native, 0))(l->native, 0);
    } __except (ANIM_AV) { return 0; } /* Never free a possibly linked channel. */
    *link = l->next;
    free(l->salt);
    free(l);
    return 1;
}

static int discard(layer *l)
{
    unsigned id = l->journal;
    if (!retire(l)) return 0;
    sh_script_teardown_done(id);
    return 1;
}

void sh_anim_channel_gone(sh_script_handle handle)
{
    for (layer *l = layers, *next; l; l = next) {
        next = l->next;
        if (l->model.handle == handle) discard(l);
    }
}

static int must_stop(uint32_t id)
{
    return SH_NET_IS_NETWORKED(id) && sh_script_remote_peers() > 0;
}

static int playing(layer *l)
{
    if (!sh_anim_current(&l->model)) return 0;
    __try {
        if (stack_of(l->model.entity) != l->stack || !linked(l)) return 0;
        void *branch = ANIM_PTR(l->native, 0x60);
        return branch && l->leaf && has_leaf(branch, l->leaf, 0) &&
               ANIM_PTR(l->leaf, 0x10) == l->asset.resource;
    } __except (ANIM_AV) { return 0; }
}

static int timebase(layer *l);
static void sync_timebase(layer *l, int now);

static void channel_frame(void)
{
    int now = 0;
    if (!layers) return;
    int timed = sh_script_api_now_ms(&now);
    for (layer *l = layers, *next; l; l = next) {
        next = l->next;
        if (must_stop(l->spawn) || !playing(l) ||
            (l->stopping && timed && (int32_t)((unsigned)now - (unsigned)l->deadline) >= 0))
            discard(l);
        else if (timed)
            sync_timebase(l, now);
    }
}

static layer *owned(lua_State *L, sh_script_handle handle)
{
    for (layer *l = layers; l; l = l->next)
        if (l->model.handle == handle && !strcmp(sh_script_salt(L), l->salt)) return l;
    return NULL;
}

static int enum_field(lua_State *L, const char *key, const char *const *names, int def)
{
    lua_pushstring(L, key); lua_rawget(L, 3);
    if (lua_isnil(L, -1)) { lua_pop(L, 1); return def; }
    const char *name = sh_script_api_check_text(L, -1, "play_animation", key, SH_SCRIPT_TEXT_ANY);
    for (int i = 0; names[i]; i++) {
        const char *short_name = names[i];
        if (!_strnicmp(short_name, "MD6_WEIGHTGROUP_", 16)) short_name += 16;
        if (!_stricmp(name, names[i]) || !_stricmp(name, short_name)) { lua_pop(L, 1); return i; }
    }
    return luaL_error(L, "play_animation has no %s named %s", key, name);
}

static int fade_time(lua_State *L, int index, const char *call, int def)
{
    return (int)lround(sh_anim_number(L, index, call, "blend_out", def / 1000.0, INT16_MAX / 1000.0) * 1000);
}

static void parse_options(lua_State *L, options *o)
{
    static const char *const keys[] = { "loop", "blend_in", "blend_out", "weight", "rate", "start_phase",
                                        "joint_group", "filter_group", "blend", "origin_blend", NULL };
    static const char *const groups[] = { "MD6_WEIGHTGROUP_ALL", "MD6_WEIGHTGROUP_LEGS", "MD6_WEIGHTGROUP_TORSO",
        "MD6_WEIGHTGROUP_HEAD", "MD6_WEIGHTGROUP_FACE", "MD6_WEIGHTGROUP_MOUTH", "MD6_WEIGHTGROUP_EYELIDS",
        "MD6_WEIGHTGROUP_USER0", NULL };
    static const char *const ops[] = { "BOP_NO", "BOP_LERP", "BOP_REF_LERP", "BOP_ADD_LEFT", "BOP_ADD_RIGHT",
                                       "BOP_SUB_LEFT", "BOP_SUB_RIGHT", "BOP_BLEND", "BOP_BLENDA", NULL };
    static const char *const origins[] = { "branch", "left", "right", NULL };
    const char *call = "play_animation";
    sh_anim_options(L, 3, call, keys);
    lua_pushliteral(L, "loop"); lua_rawget(L, 3);
    if (!lua_isnil(L, -1)) luaL_checktype(L, -1, LUA_TBOOLEAN);
    o->loop = lua_toboolean(L, -1); lua_pop(L, 1);
    o->group = enum_field(L, "joint_group", groups, 0);
    o->filter = enum_field(L, "filter_group", groups, 0);
    o->blend = enum_field(L, "blend", ops, 1);
    o->origin = enum_field(L, "origin_blend", origins, 0);
    o->weight = (float)sh_anim_number(L, 3, call, "weight", 1, 1);
    o->phase = (float)sh_anim_number(L, 3, call, "start_phase", 0, 1);
    o->rate = (float)sh_anim_number(L, 3, call, "rate", 1, FLT_MAX);
    if (!(o->rate > 0)) luaL_error(L, "play_animation needs a positive playback rate");
    o->blend_in = (float)sh_anim_number(L, 3, call, "blend_in", 0.2, INT16_MAX / 1000.0);
    o->fade_ms = fade_time(L, 3, call, 200);
}

static int timebase(layer *l)
{
    void *mgr = ANIM_PTR(l->native, 8);
    return ((ticks_fn)sh_anim_slot(mgr, 0x138))(mgr);
}

static int start(layer *l, const options *o, int now)
{
    uint64_t parms[0x60/8] = {0}, blend[40/8] = {0};
    __try {
        void *game = host.game ? host.game() : NULL;
        void *mgr = game ? ((get_fn)sh_anim_slot(game, 0x1f0))(game) : NULL;
        l->stack = stack_of(l->model.entity);
        if (!mgr || !l->stack || ANIM_PTR(l->stack, 8) != l->model.tree) return 0;
        /* The parms constructor supplies RTTI for the engine's downcast
         * and an empty inline idStr. Registration allocates the leaf pool. */
        ANIM_FN(AnimChannelParms, get_fn)(parms);
        ANIM_PTR(parms, 8) = l->stack;
        ANIM_AT(int, parms, 0x40) = o->blend;
        ANIM_AT(int, parms, 0x44) = o->origin;
        ANIM_AT(int, parms, 0x48) = o->group;
        ANIM_AT(int, parms, 0x4c) = o->filter;
        ANIM_AT(float, parms, 0x50) = o->weight;
        ANIM_AT(float, parms, 0x58) = o->weight;
        ANIM_FN(AnimChannelInit, get_fn)(l->native);
        if (!ANIM_FN(AnimRegister, register_fn)(l->native, mgr, parms) || !linked(l)) return 0;
        int hz = timebase(l);
        if (hz <= 0 || (double)l->asset.frames * hz / l->asset.fps / o->rate >= INT_MAX) return 0;
        /* The native blend duration is in 30 Hz frames. The channel's
         * short fade duration is milliseconds; repeat needs -1 or it
         * immediately starts fading out at full weight. */
        ANIM_AT(int16_t, blend, 0x1e) = (int16_t)lround(o->blend_in * 30);
        ANIM_AT(uint8_t, blend, 0x21) = (uint8_t)o->origin;
        if (!ANIM_FN(AnimChannelPlay, play_fn)(l->native, l->model.tree, l->asset.resource, now,
                o->rate, o->blend, o->loop, blend, o->loop ? -1 : o->fade_ms, &l->leaf, 0) || !l->leaf) return 0;
        /* Pooled idMD6LeafPlay nodes retain prior idAnimWeb sync-group bytes (+0x34, +0x40, +0x41);
         * clear them so idAnimStack::Evaluate never phase-locks a script layer to the base web. */
        ANIM_AT(int32_t, l->leaf, 0x34) = -1;
        ANIM_AT(uint8_t, l->leaf, 0x40) = 0;
        ANIM_AT(uint8_t, l->leaf, 0x41) = 0;
        if (o->phase > 0) ANIM_FN(SetNormalizedPhase, seek_fn)(l->leaf, now, hz, o->phase);
        l->hz = hz;
        l->in_graph = has_leaf(ANIM_PTR(l->stack, 0x29d0), l->leaf, 0);
        ANIM_FN(EntityBecomeActive, active_fn)(l->model.entity, 4);
        return 1;
    } __except (ANIM_AV) { return 0; }
}

static int l_play_animation(lua_State *L)
{
    sh_anim_model m;
    options o;
    clip a;
    int now;
    const char *name = sh_script_api_check_text(L, 2, "play_animation", "a clip or alias", SH_SCRIPT_TEXT_ANY);
    parse_options(L, &o);
    if (!sh_anim_model_of(L, "play_animation", &m) || !sh_script_api_now_ms(&now))
        return sh_anim_fail(L, 1, "the entity has no available animation stack or clock");
    uint32_t spawn = sh_script_handle_spawn_id(m.handle);
    if (spawn == SH_SCRIPT_SPAWN_ID_NONE) return sh_anim_fail(L, 1, "the entity has no live spawn identity");
    if (must_stop(spawn))
        return sh_anim_fail(L, 1, "Use a local entity while peers are connected because a replicated animation layer shifts client slots without supplying playable nodes.");
    if (!lookup(&m, name, &a)) return sh_anim_fail(L, 1, "choose a loaded clip or alias for this skeleton");
    layer *previous = owned(L, m.handle);
    layer *l = calloc(1, sizeof *l);
    if (!l || !(l->salt = _strdup(sh_script_salt(L)))) {
        free(l);
        return sh_anim_fail(L, 1, "there is no memory for another animation");
    }
    l->model = m;
    l->spawn = spawn;
    l->asset = a;
    l->fade_ms = o.fade_ms;
    l->journal = sh_script_teardown_track(SH_API_TEARDOWN_ENTITY, l->salt, retire, l);
    if (!l->journal) {
        free(l->salt); free(l);
        return sh_anim_fail(L, 1, "the animation could not be recorded for cleanup");
    }
    l->next = layers;
    layers = l;
    /* Retire before replacing. Never register an initialized object twice. */
    if ((previous && !discard(previous)) || !start(l, &o, now)) {
        discard(l);
        return sh_anim_fail(L, 1, "the entity could not start this clip on its animation stack");
    }
    return sh_anim_ok(L);
}

static int fade(layer *l, int now, int ms)
{
    __try {
        void *branch = ANIM_PTR(l->native, 0x60);
        ANIM_AT(int16_t, l->native, 0xa0) = -1;
        ANIM_AT(float, branch, 0x30) = 0;
        ANIM_AT(float, branch, 0x34) = ANIM_AT(float, branch, 0x2c) * timebase(l) / ms;
        l->deadline = (int)((unsigned)now + (unsigned)ms);
        l->stopping = 1;
        return 1;
    } __except (ANIM_AV) { return 0; }
}

static int l_stop_animation(lua_State *L)
{
    static const char *const keys[] = { "blend_out", NULL };
    sh_script_handle h;
    int now;
    sh_anim_options(L, 2, "stop_animation", keys);
    if (!sh_script_api_entity(L, 1, "stop_animation", &h)) return sh_script_gone(L, SH_SCRIPT_GONE_ACTION);
    layer *l = owned(L, h);
    int ms = fade_time(L, 2, "stop_animation", l ? l->fade_ms : 0);
    if (!l) return sh_anim_fail(L, 1, "this mod has no animation on the entity");
    if (ms && !must_stop(l->spawn) && playing(l) && sh_script_api_now_ms(&now) && fade(l, now, ms))
        return sh_anim_ok(L);
    return discard(l) ? sh_anim_ok(L) : sh_anim_fail(L, 1, "the animation could not be removed from the stack");
}

static int leaf_phase(const layer *l, int now, int hz, double *value)
{
    /* Inverse of SetNormalizedPhase. Negative startTimeFraction
     * selects integer ticks, rounded up when seeking. */
    float fraction = ANIM_AT(float, l->leaf, 0x2c);
    float speed = ANIM_AT(float, l->leaf, 0x30);
    int elapsed = (int)((unsigned)now - ANIM_AT(unsigned, l->leaf, 0x28));
    double t;
    if (hz <= 0 || l->asset.frames <= 0) return 0;
    t = (elapsed + (fraction > 0 ? (double)fraction : 0)) * speed * l->asset.fps /
        ((double)hz * l->asset.frames);
    if (!isfinite(t)) return 0;
    if (ANIM_AT(uint8_t, l->leaf, 0x1d)) t -= floor(t);
    *value = t < 0 ? 0 : t > 1 ? 1 : t;
    return 1;
}

static void sync_timebase(layer *l, int now)
{
    __try {
        int cur_hz = timebase(l);
        if (cur_hz <= 0) return;
        if (l->hz > 0 && cur_hz != l->hz && !l->in_graph) {
            double t = 0;
            if (leaf_phase(l, now, l->hz, &t))
                ANIM_FN(SetNormalizedPhase, seek_fn)(l->leaf, now, cur_hz, (float)t);
        }
        l->hz = cur_hz;
        l->in_graph = has_leaf(ANIM_PTR(l->stack, 0x29d0), l->leaf, 0);
    } __except (ANIM_AV) {}
}

static int phase(layer *l, int now, int write, double *value)
{
    __try {
        int hz = timebase(l);
        if (hz <= 0) return 0;
        if (write) {
            ANIM_FN(SetNormalizedPhase, seek_fn)(l->leaf, now, hz, (float)*value);
            l->hz = hz;
            l->in_graph = has_leaf(ANIM_PTR(l->stack, 0x29d0), l->leaf, 0);
        } else {
            sync_timebase(l, now);
            hz = l->hz > 0 ? l->hz : hz;
            if (!leaf_phase(l, now, hz, value)) return 0;
        }
        return 1;
    } __except (ANIM_AV) { return 0; }
}

static int animation_phase(lua_State *L, int write)
{
    const char *call = write ? "set_animation_phase" : "animation_phase";
    sh_script_handle h;
    int now;
    double value = write ? sh_script_api_check_number(L, 2, call, "a fraction") : 0;
    if (!(value >= 0 && value <= 1)) return luaL_error(L, "set_animation_phase needs a fraction from zero to one");
    if (!sh_script_api_entity(L, 1, call, &h)) return sh_anim_fail(L, write, "the entity is gone");
    layer *l = owned(L, h);
    if (!l || must_stop(l->spawn) || !playing(l) || !sh_script_api_now_ms(&now) || !phase(l, now, write, &value))
        return sh_anim_fail(L, write, "play an animation on this entity first");
    if (write) return sh_anim_ok(L);
    lua_pushnumber(L, value);
    return 1;
}

static int l_animation_phase(lua_State *L) { return animation_phase(L, 0); }
static int l_set_animation_phase(lua_State *L) { return animation_phase(L, 1); }

#include "script_api_anim_channel.gen.h"

void sh_anim_channel_register(const sh_anim_host *ops)
{
    host = *ops;
    sh_script_api_add_rows(k_api_anim_channel, K_API_ANIM_CHANNEL_COUNT);
    sh_script_api_on_frame(channel_frame);
}
