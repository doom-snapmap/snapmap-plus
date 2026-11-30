/* script_api_bind.c -- entity binding, bone/tag parenting, generic render-parm
 * setters, and automatic multipart render-parm mirroring.
 * Pure half compiles standalone under SH_SCRIPT_PURE for unit tests. */
#include <windows.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "script_api_bind.h"
#include "script_api_common.h"

#ifndef SH_SCRIPT_PURE
#include "../backend_log.h"
#include "../hook.h"
#endif

/* ---- mirror table (pure + map-scoped, cleared at every map end) ---- */

#define SH_BIND_MIRROR_MAX 128

typedef struct mirror_entry {
    uint32_t child_id;
    uint32_t parent_id;
    void    *parent_model;
} mirror_entry;

static mirror_entry  g_mirrors[SH_BIND_MIRROR_MAX];
static int           g_nmirrors;
static volatile LONG g_mirror_count;
static SRWLOCK       g_mirror_lock = SRWLOCK_INIT;

static const sh_script_bind_engine *g_bind_eng;
static int g_bind_registered;

void sh_script_bind_set_engine(const sh_script_bind_engine *engine)
{
    g_bind_eng = engine;
}

void sh_script_bind_reset(void)
{
    AcquireSRWLockExclusive(&g_mirror_lock);
    g_nmirrors = 0;
    InterlockedExchange(&g_mirror_count, 0);
    ReleaseSRWLockExclusive(&g_mirror_lock);
}

int sh_script_bind_mirror_count(void)
{
    return (int)InterlockedCompareExchange(&g_mirror_count, 0, 0);
}

int sh_script_bind_mirror_set(uint32_t child_id, uint32_t parent_id, void *parent_model, int enable)
{
    int i, ok = 1;
    if (child_id == SH_SCRIPT_SPAWN_ID_NONE) return 0;
    AcquireSRWLockExclusive(&g_mirror_lock);
    for (i = 0; i < g_nmirrors; i++) {
        if (g_mirrors[i].child_id == child_id) break;
    }
    if (!enable) {
        if (i < g_nmirrors) {
            g_mirrors[i] = g_mirrors[g_nmirrors - 1];
            g_nmirrors--;
            InterlockedExchange(&g_mirror_count, g_nmirrors);
        }
    } else {
        if (parent_id == SH_SCRIPT_SPAWN_ID_NONE) {
            ok = 0;
        } else if (i < g_nmirrors) {
            g_mirrors[i].parent_id = parent_id;
            g_mirrors[i].parent_model = parent_model;
        } else if (g_nmirrors < SH_BIND_MIRROR_MAX) {
            g_mirrors[g_nmirrors].child_id = child_id;
            g_mirrors[g_nmirrors].parent_id = parent_id;
            g_mirrors[g_nmirrors].parent_model = parent_model;
            g_nmirrors++;
            InterlockedExchange(&g_mirror_count, g_nmirrors);
        } else {
            ok = 0;
        }
    }
    ReleaseSRWLockExclusive(&g_mirror_lock);
    return ok;
}

int sh_script_bind_mirror_children_of_model(void *parent_model, uint32_t *out_ids, int cap)
{
    int i, n = 0;
    if (!parent_model || !out_ids || cap <= 0) return 0;
    if (InterlockedCompareExchange(&g_mirror_count, 0, 0) <= 0) return 0;
    AcquireSRWLockShared(&g_mirror_lock);
    for (i = 0; i < g_nmirrors && n < cap; i++) {
        if (g_mirrors[i].parent_model == parent_model) out_ids[n++] = g_mirrors[i].child_id;
    }
    ReleaseSRWLockShared(&g_mirror_lock);
    return n;
}

int sh_script_bind_mirror_children_of_parent(uint32_t parent_id, uint32_t *out_ids, int cap)
{
    int i, n = 0;
    if (parent_id == SH_SCRIPT_SPAWN_ID_NONE || !out_ids || cap <= 0) return 0;
    if (InterlockedCompareExchange(&g_mirror_count, 0, 0) <= 0) return 0;
    AcquireSRWLockShared(&g_mirror_lock);
    for (i = 0; i < g_nmirrors && n < cap; i++) {
        if (g_mirrors[i].parent_id == parent_id) out_ids[n++] = g_mirrors[i].child_id;
    }
    ReleaseSRWLockShared(&g_mirror_lock);
    return n;
}

static void refresh_parent_model(uint32_t parent_id, void *parent_model)
{
    int i;
    if (!parent_model || parent_id == SH_SCRIPT_SPAWN_ID_NONE) return;
    AcquireSRWLockExclusive(&g_mirror_lock);
    for (i = 0; i < g_nmirrors; i++) {
        if (g_mirrors[i].parent_id == parent_id) g_mirrors[i].parent_model = parent_model;
    }
    ReleaseSRWLockExclusive(&g_mirror_lock);
}

/* ---- Lua helpers ---- */

static int opt_oriented(lua_State *L, int idx, const char *call)
{
    if (lua_isnoneornil(L, idx)) return 1;
    if (!lua_isboolean(L, idx))
        sh_script_refuse(L, "\"%s\" needs true or false for oriented", call);
    return lua_toboolean(L, idx);
}

static int l_bind(lua_State *L)
{
    sh_script_handle ch = 0, mh = 0;
    void *child = sh_script_api_entity(L, 1, "bind", &ch);
    void *master = sh_script_api_entity(L, 2, "bind", &mh);
    int oriented = opt_oriented(L, 3, "bind");
    int ok = 0;
    if (!child || !master || child == master || !g_bind_eng || !g_bind_eng->bind) {
        lua_pushboolean(L, 0);
        return 1;
    }
    if (!sh_script_api_owns(L, ch))
        return sh_script_refuse(L, "\"bind\" can only bind an entity belonging to this mod");
    ok = g_bind_eng->bind(child, master, oriented);
    lua_pushboolean(L, ok != 0);
    return 1;
}

static int l_bind_to_joint(lua_State *L)
{
    sh_script_handle ch = 0, mh = 0;
    void *child = sh_script_api_entity(L, 1, "bind_to_joint", &ch);
    void *master = sh_script_api_entity(L, 2, "bind_to_joint", &mh);
    int joint = -1, oriented;
    int ok = 0;
    if (lua_type(L, 3) == LUA_TNUMBER) {
        joint = (int)lua_tointeger(L, 3);
    } else if (lua_type(L, 3) == LUA_TSTRING) {
        const char *jname = lua_tostring(L, 3);
        sh_script_earg a = sh_script_earg_text('s', jname ? jname : ""), r = {0};
        if (master && jname && jname[0] && sh_script_api_event(master, "getJointHandle", &a, 1, &r) && r.type == 'i')
            joint = r.i;
    } else {
        sh_script_refuse(L, "\"bind_to_joint\" needs a joint name or index as its second value");
    }
    oriented = opt_oriented(L, 4, "bind_to_joint");
    if (!child || !master || child == master || joint < 0 || !g_bind_eng || !g_bind_eng->bind_to_joint) {
        lua_pushboolean(L, 0);
        return 1;
    }
    if (!sh_script_api_owns(L, ch))
        return sh_script_refuse(L, "\"bind_to_joint\" can only bind an entity belonging to this mod");
    ok = g_bind_eng->bind_to_joint(child, master, joint, oriented);
    lua_pushboolean(L, ok != 0);
    return 1;
}

static int l_bind_to_tag(lua_State *L)
{
    sh_script_handle ch = 0, mh = 0;
    void *child = sh_script_api_entity(L, 1, "bind_to_tag", &ch);
    void *master = sh_script_api_entity(L, 2, "bind_to_tag", &mh);
    const char *tag = sh_script_api_check_text(L, 3, "bind_to_tag", "a tag name", SH_SCRIPT_TEXT_ANY);
    int oriented = opt_oriented(L, 4, "bind_to_tag");
    int ok = 0;
    if (!child || !master || child == master || !g_bind_eng || !g_bind_eng->bind_to_tag) {
        lua_pushboolean(L, 0);
        return 1;
    }
    if (!sh_script_api_owns(L, ch))
        return sh_script_refuse(L, "\"bind_to_tag\" can only bind an entity belonging to this mod");
    ok = g_bind_eng->bind_to_tag(child, master, tag, oriented);
    lua_pushboolean(L, ok != 0);
    return 1;
}

static int l_unbind(lua_State *L)
{
    sh_script_handle ch = 0;
    void *child = sh_script_api_entity(L, 1, "unbind", &ch);
    const sh_script_engine *e = sh_script_api_engine();
    int ok = 0;
    if (!child || !g_bind_eng || !g_bind_eng->unbind) {
        lua_pushboolean(L, 0);
        return 1;
    }
    if (!sh_script_api_owns(L, ch))
        return sh_script_refuse(L, "\"unbind\" can only unbind an entity belonging to this mod");
    if (e && e->spawn_id) sh_script_bind_mirror_set(e->spawn_id(child), SH_SCRIPT_SPAWN_ID_NONE, NULL, 0);
    ok = g_bind_eng->unbind(child);
    lua_pushboolean(L, ok != 0);
    return 1;
}

static int l_parent(lua_State *L)
{
    sh_script_handle ch = 0;
    void *child = sh_script_api_entity(L, 1, "parent", &ch);
    const sh_script_engine *e = sh_script_api_engine();
    void *master;
    uint32_t sid;
    sh_script_handle mh;
    if (!child || !g_bind_eng || !g_bind_eng->parent || !e || !e->spawn_id) {
        lua_pushnil(L);
        return 1;
    }
    master = g_bind_eng->parent(child);
    if (!master) { lua_pushnil(L); return 1; }
    sid = e->spawn_id(master);
    if (sid == SH_SCRIPT_SPAWN_ID_NONE) { lua_pushnil(L); return 1; }
    mh = sh_script_handles_find(sid, NULL);
    if (!mh) mh = sh_script_handles_ref(sid);
    sh_script_push_entity(L, mh);
    return 1;
}

static int l_children(lua_State *L)
{
    sh_script_handle ph = 0;
    void *parent = sh_script_api_entity(L, 1, "children", &ph);
    const sh_script_engine *e = sh_script_api_engine();
    void *list[64];
    int i, n = 0, out_i = 0;
    lua_newtable(L);
    if (!parent || !g_bind_eng || !g_bind_eng->children || !e || !e->spawn_id) return 1;
    n = g_bind_eng->children(parent, list, 64);
    for (i = 0; i < n; i++) {
        uint32_t sid = e->spawn_id(list[i]);
        sh_script_handle h;
        if (sid == SH_SCRIPT_SPAWN_ID_NONE) continue;
        h = sh_script_handles_find(sid, NULL);
        if (!h) h = sh_script_handles_ref(sid);
        if (!h) continue;
        sh_script_push_entity(L, h);
        lua_rawseti(L, -2, ++out_i);
    }
    return 1;
}

static int l_set_opacity(lua_State *L)
{
    sh_script_handle h = 0;
    void *ent = sh_script_api_entity(L, 1, "set_opacity", &h);
    double alpha = sh_script_api_check_number(L, 2, "set_opacity", "opacity");
    int ok = 0;
    if (alpha < 0.0) alpha = 0.0;
    if (alpha > 1.0) alpha = 1.0;
    if (!ent || !g_bind_eng || !g_bind_eng->set_opacity) {
        lua_pushboolean(L, 0);
        return 1;
    }
    if (!sh_script_api_owns(L, h))
        return sh_script_refuse(L, "\"set_opacity\" can only change an entity belonging to this mod");
    ok = g_bind_eng->set_opacity(ent, (float)alpha);
    lua_pushboolean(L, ok != 0);
    return 1;
}

static int l_set_render_parm(lua_State *L)
{
    sh_script_handle h = 0;
    void *ent = sh_script_api_entity(L, 1, "set_render_parm", &h);
    const char *parm = sh_script_api_check_text(L, 2, "set_render_parm", "a renderParm name", SH_SCRIPT_TEXT_ANY);
    float v[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    int ok = 0;
    if (lua_type(L, 3) == LUA_TTABLE) {
        int i;
        for (i = 0; i < 4; i++) {
            lua_rawgeti(L, 3, i + 1);
            if (lua_type(L, -1) == LUA_TNUMBER) {
                double x = lua_tonumber(L, -1);
                if (x == x && isfinite(x)) v[i] = (float)x;
            }
            lua_pop(L, 1);
        }
    } else if (lua_type(L, 3) == LUA_TNUMBER) {
        v[0] = (float)sh_script_api_check_number(L, 3, "set_render_parm", "x");
        v[1] = lua_isnoneornil(L, 4) ? v[0] : (float)sh_script_api_check_number(L, 4, "set_render_parm", "y");
        v[2] = lua_isnoneornil(L, 5) ? v[0] : (float)sh_script_api_check_number(L, 5, "set_render_parm", "z");
        v[3] = lua_isnoneornil(L, 6) ? 1.0f : (float)sh_script_api_check_number(L, 6, "set_render_parm", "w");
    } else {
        sh_script_refuse(L, "\"set_render_parm\" needs numbers or a {x,y,z,w} table");
    }
    if (!ent || !g_bind_eng || !g_bind_eng->set_render_parm) {
        lua_pushboolean(L, 0);
        return 1;
    }
    if (!sh_script_api_owns(L, h))
        return sh_script_refuse(L, "\"set_render_parm\" can only change an entity belonging to this mod");
    ok = g_bind_eng->set_render_parm(ent, parm, v);
    lua_pushboolean(L, ok != 0);
    return 1;
}

static int l_mirror_parent_looks(lua_State *L)
{
    sh_script_handle ch = 0;
    void *child = sh_script_api_entity(L, 1, "mirror_parent_looks", &ch);
    const sh_script_engine *e = sh_script_api_engine();
    int enable;
    uint32_t cid, pid = SH_SCRIPT_SPAWN_ID_NONE;
    void *parent = NULL, *pmodel = NULL;
    int ok = 0;
    if (!lua_isboolean(L, 2))
        sh_script_refuse(L, "\"mirror_parent_looks\" needs true or false");
    enable = lua_toboolean(L, 2);
    if (!child || !e || !e->spawn_id || !g_bind_eng || !g_bind_eng->parent) {
        lua_pushboolean(L, 0);
        return 1;
    }
    if (!sh_script_api_owns(L, ch))
        return sh_script_refuse(L, "\"mirror_parent_looks\" can only be set on an entity belonging to this mod");
    cid = e->spawn_id(child);
    if (!enable) {
        ok = sh_script_bind_mirror_set(cid, SH_SCRIPT_SPAWN_ID_NONE, NULL, 0);
        lua_pushboolean(L, ok != 0);
        return 1;
    }
    parent = g_bind_eng->parent(child);
    if (!parent) { lua_pushboolean(L, 0); return 1; }
    pid = e->spawn_id(parent);
    pmodel = g_bind_eng->render_model ? g_bind_eng->render_model(parent) : NULL;
    if (g_bind_eng->ensure_mirror_hooks && !g_bind_eng->ensure_mirror_hooks()) {
        lua_pushboolean(L, 0);
        return 1;
    }
    ok = sh_script_bind_mirror_set(cid, pid, pmodel, 1);
    lua_pushboolean(L, ok != 0);
    return 1;
}

static void on_bind_entity_gone(sh_script_handle h, uint32_t spawn_id)
{
    (void)h;
    if (InterlockedCompareExchange(&g_mirror_count, 0, 0) > 0)
        sh_script_bind_mirror_set(spawn_id, SH_SCRIPT_SPAWN_ID_NONE, NULL, 0);
}

void sh_script_bind_register(void)
{
    if (g_bind_registered) return;
    g_bind_registered = 1;
    sh_script_api_add(SH_SCRIPT_API_METHOD, "bind", l_bind);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "bind_to_joint", l_bind_to_joint);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "bind_to_tag", l_bind_to_tag);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "unbind", l_unbind);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "parent", l_parent);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "children", l_children);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "set_opacity", l_set_opacity);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "set_render_parm", l_set_render_parm);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "mirror_parent_looks", l_mirror_parent_looks);
    sh_script_api_add_closer(sh_script_bind_reset);
    sh_script_handles_on_gone(on_bind_entity_gone);
}

/* ============================================================ engine side */
#ifndef SH_SCRIPT_PURE

typedef void (*bind_fn)(void *child, void *master, int flags);
typedef void (*bind_joint_fn)(void *child, void *master, short joint, int flags);
typedef void (*bind_tag_fn)(void *child, void *master, const void *tag_data, int flags);
typedef void (*unbind_fn)(void *child);
typedef void (*set_opacity_fn)(void *ent, float alpha);
typedef void (*model_vec4_fn)(void *model, void *parm, const float v[4]);
typedef void (*model_dirty_fn)(void *model);

static bind_fn        g_fn_bind;
static bind_joint_fn  g_fn_bind_joint;
static bind_tag_fn    g_fn_bind_tag;
static unbind_fn      g_fn_unbind;
static set_opacity_fn g_fn_set_opacity;
static model_vec4_fn  g_fn_model_vec4;
static model_dirty_fn g_fn_model_dirty;

static void *g_tramp_opacity;
static void *g_tramp_vec4;
static int   g_mirror_hooks_installed;
static __declspec(thread) int t_mirror_busy;

static int av_only(unsigned long code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

static void *eng_render_model(void *ent)
{
    void *model = NULL;
    if (!ent) return NULL;
    __try {
        void **vt = *(void ***)ent;
        typedef void **(*get_rm_fn)(void *);
        get_rm_fn fn = (get_rm_fn)vt[SH_BIND_ENT_GET_MODEL_VOFF / sizeof(void *)];
        void **slot = fn ? fn(ent) : NULL;
        if (slot) model = *slot;
    } __except (av_only(GetExceptionCode())) {
        model = NULL;
    }
    return model;
}

static void *eng_parent(void *child)
{
    void *master = NULL;
    if (!child) return NULL;
    __try {
        master = *(void *const *)((const uint8_t *)child + SH_BIND_ENT_MASTER_OFF);
    } __except (av_only(GetExceptionCode())) {
        master = NULL;
    }
    return master;
}

static int eng_children(void *parent, void **out, int cap)
{
    int n = 0, steps = 0;
    void *cur = NULL;
    if (!parent || !out || cap <= 0) return 0;
    __try {
        cur = *(void *const *)((const uint8_t *)parent + SH_BIND_ENT_TEAM_CHAIN_OFF);
        while (cur && n < cap && steps++ < 256) {
            void *bm = *(void *const *)((const uint8_t *)cur + SH_BIND_ENT_MASTER_OFF);
            if (bm == parent) out[n++] = cur;
            cur = *(void *const *)((const uint8_t *)cur + SH_BIND_ENT_TEAM_CHAIN_OFF);
        }
    } __except (av_only(GetExceptionCode())) {
        /* return what we gathered */
    }
    return n;
}

static int eng_bind(void *child, void *master, int oriented)
{
    if (!g_fn_bind) return 0;
    __try {
        g_fn_bind(child, master, oriented ? 1 : 0);
        return 1;
    } __except (av_only(GetExceptionCode())) {
        return 0;
    }
}

static int eng_bind_to_joint(void *child, void *master, int joint, int oriented)
{
    if (!g_fn_bind_joint || joint < 0 || joint > 32767) return 0;
    __try {
        g_fn_bind_joint(child, master, (short)joint, oriented ? 1 : 0);
        return 1;
    } __except (av_only(GetExceptionCode())) {
        return 0;
    }
}

static int eng_bind_to_tag(void *child, void *master, const char *tag_name, int oriented)
{
    const sh_script_engine *e = sh_script_api_engine();
    float pos[3], axis[9];
    int parent_joint = -1;
    if (!tag_name || !tag_name[0]) return 0;
    /* Place child at tag world pose first, then bind to the tag's parent joint with
     * BIND_ORIENTED so the tag's exact local offset and rotation follow the bone cleanly. */
    if (e && e->tag_pose && e->place && e->tag_pose(master, tag_name, pos, axis, &parent_joint) == 1 && parent_joint >= 0) {
        if (!e->place(child, pos, oriented ? axis : NULL)) return 0;
        return eng_bind_to_joint(child, master, parent_joint, oriented);
    }
    return 0;
}

static int eng_unbind(void *child)
{
    if (!g_fn_unbind) return 0;
    __try {
        g_fn_unbind(child);
        return 1;
    } __except (av_only(GetExceptionCode())) {
        return 0;
    }
}

static int eng_set_opacity(void *ent, float alpha)
{
    if (!g_fn_set_opacity) return 0;
    __try {
        g_fn_set_opacity(ent, alpha);
        return 1;
    } __except (av_only(GetExceptionCode())) {
        return 0;
    }
}

static int eng_set_render_parm(void *ent, const char *parm_name, const float v[4])
{
    const sh_script_engine *e = sh_script_api_engine();
    void *parm, *model;
    if (!e || !e->decl || !g_fn_model_vec4 || !g_fn_model_dirty) return 0;
    parm = e->decl("renderParm", parm_name);
    model = eng_render_model(ent);
    if (!parm || !model) return 0;
    __try {
        g_fn_model_vec4(model, parm, v);
        g_fn_model_dirty(model);
        return 1;
    } __except (av_only(GetExceptionCode())) {
        return 0;
    }
}

static void detour_model_vec4(void *model, void *parm, const float v[4])
{
    model_vec4_fn orig = (model_vec4_fn)g_tramp_vec4;
    orig(model, parm, v);
    if (InterlockedCompareExchange(&g_mirror_count, 0, 0) <= 0 || t_mirror_busy || !model) return;
    {
        uint32_t kids[16];
        int i, n = sh_script_bind_mirror_children_of_model(model, kids, 16);
        const sh_script_engine *e;
        if (n <= 0) return;
        e = sh_script_api_engine();
        if (!e || !e->resolve) return;
        t_mirror_busy = 1;
        for (i = 0; i < n; i++) {
            void *child = e->resolve(kids[i]);
            void *cm = child ? eng_render_model(child) : NULL;
            if (!cm || cm == model) continue;
            __try {
                orig(cm, parm, v);
                if (g_fn_model_dirty) g_fn_model_dirty(cm);
            } __except (av_only(GetExceptionCode())) {
                /* ignore gone child */
            }
        }
        t_mirror_busy = 0;
    }
}

static void detour_set_opacity(void *ent, float alpha)
{
    set_opacity_fn orig = (set_opacity_fn)g_tramp_opacity;
    orig(ent, alpha);
    if (InterlockedCompareExchange(&g_mirror_count, 0, 0) <= 0 || t_mirror_busy || !ent) return;
    {
        const sh_script_engine *e = sh_script_api_engine();
        uint32_t pid, kids[16];
        int i, n;
        if (!e || !e->spawn_id || !e->resolve) return;
        pid = e->spawn_id(ent);
        n = sh_script_bind_mirror_children_of_parent(pid, kids, 16);
        if (n <= 0) return;
        refresh_parent_model(pid, eng_render_model(ent));
        t_mirror_busy = 1;
        for (i = 0; i < n; i++) {
            void *child = e->resolve(kids[i]);
            if (!child || child == ent) continue;
            __try {
                orig(child, alpha);
            } __except (av_only(GetExceptionCode())) {
                /* ignore gone child */
            }
        }
        t_mirror_busy = 0;
    }
}

static int eng_ensure_mirror_hooks(void)
{
    if (g_mirror_hooks_installed) return 1;
    if (!g_fn_model_vec4 || !g_fn_set_opacity) return 0;
    g_tramp_vec4 = hook_prepare_rip_load((void *)g_fn_model_vec4, (void *)detour_model_vec4,
                                         SH_BIND_MODEL_VEC4_STOLEN, SH_BIND_MODEL_VEC4_RIP_LOAD);
    if (!g_tramp_vec4 || hook_commit(g_tramp_vec4) != B2_PATCH_OK) {
        if (g_tramp_vec4) { hook_unpatch(g_tramp_vec4); g_tramp_vec4 = NULL; }
        backend_log("SCRIPTS: render-parm mirroring hook failed to install");
        return 0;
    }
    g_tramp_opacity = hook_prepare((void *)g_fn_set_opacity, (void *)detour_set_opacity,
                                   SH_BIND_SET_OPACITY_STOLEN);
    if (!g_tramp_opacity || hook_commit(g_tramp_opacity) != B2_PATCH_OK) {
        if (g_tramp_opacity) { hook_unpatch(g_tramp_opacity); g_tramp_opacity = NULL; }
        backend_log("SCRIPTS: opacity mirroring hook failed to install");
        return 0;
    }
    g_mirror_hooks_installed = 1;
    backend_log("SCRIPTS: multipart render-parm and opacity mirroring hooks installed");
    return 1;
}

static const sh_script_bind_engine k_bind_engine = {
    eng_bind, eng_bind_to_joint, eng_bind_to_tag, eng_unbind,
    eng_parent, eng_children, eng_set_opacity, eng_set_render_parm,
    eng_render_model, eng_ensure_mirror_hooks
};

int sh_script_bind_install(const uint8_t *module_base)
{
    sig_result r;
    if (!module_base) return 0;
    if (sig_resolve_one(module_base, &SH_BIND_SIGNATURES[SH_BIND_SIG_BIND], &r) == SIG_OK)
        g_fn_bind = (bind_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_BIND_SIGNATURES[SH_BIND_SIG_BIND_JOINT], &r) == SIG_OK)
        g_fn_bind_joint = (bind_joint_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_BIND_SIGNATURES[SH_BIND_SIG_BIND_TAG], &r) == SIG_OK)
        g_fn_bind_tag = (bind_tag_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_BIND_SIGNATURES[SH_BIND_SIG_UNBIND], &r) == SIG_OK)
        g_fn_unbind = (unbind_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_BIND_SIGNATURES[SH_BIND_SIG_SET_OPACITY], &r) == SIG_OK)
        g_fn_set_opacity = (set_opacity_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_BIND_SIGNATURES[SH_BIND_SIG_MODEL_SET_VEC4], &r) == SIG_OK)
        g_fn_model_vec4 = (model_vec4_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_BIND_SIGNATURES[SH_BIND_SIG_MODEL_MARK_DIRTY], &r) == SIG_OK)
        g_fn_model_dirty = (model_dirty_fn)r.addr;
    sh_script_bind_set_engine(&k_bind_engine);
    sh_script_bind_register();
    return (g_fn_bind && g_fn_bind_joint && g_fn_unbind && g_fn_set_opacity && g_fn_model_vec4 && g_fn_model_dirty) ? 1 : 0;
}

#endif /* SH_SCRIPT_PURE */
