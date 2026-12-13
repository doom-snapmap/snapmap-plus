#include "../physics/script_api_bind.h"
#include "render_options.h"

static const sh_script_bind_engine **binding;
#define g_bind_eng (*binding)

static int l_set_opacity(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "set_opacity", NULL);
    double alpha = sh_script_api_check_number(L, 2, "set_opacity", "opacity");
    int ok = 0;
    if (alpha < 0.0) alpha = 0.0;
    if (alpha > 1.0) alpha = 1.0;
    if (!ent || !g_bind_eng || !g_bind_eng->set_opacity) {
        lua_pushboolean(L, 0);
        return 1;
    }
    ok = g_bind_eng->set_opacity(ent, (float)alpha);
    lua_pushboolean(L, ok != 0);
    return 1;
}

static const char *slot_name(lua_State *L)
{
    if (lua_type(L, 2) != LUA_TNUMBER)
        return sh_script_api_check_text(L, 2, "set_render_parm", "a renderParm name", SH_SCRIPT_TEXT_ANY);
    lua_Integer index = luaL_checkinteger(L, 2);
    if (index < 0 || index >= 0x940) return NULL;
    const unsigned char *list = sh_script_decl_type_manager("renderParm");
    if (!list) return NULL;
    const unsigned char *const *items = *(const unsigned char *const *const *)(list + 0x20);
    int count = *(const int *)(list + 0x28);
    for (int i = 0; items && i < count; ++i) {
        const unsigned char *d = items[i];
        if (d && !(d[0x2c] & 3) && *(const int *)(d + 0x68) == index && !*(const int *)(d + 0x6c))
            return *(const char *const *)(d + 8);
    }
    return NULL;
}

static int l_set_render_parm(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "set_render_parm", NULL);
    int opts = render_opts(L, 4);
    float v[4] = {0, 0, 0, 1};
    if (lua_istable(L, 3)) {
        size_t n = lua_rawlen(L, 3);
        if (!n || n > 4) return sh_script_refuse(L, "set_render_parm needs one to four numbers");
        for (int i = 0; i < (int)n; ++i) v[i] = render_at(L, 3, i+1);
    } else {
        v[0] = v[1] = v[2] = render_number(L, 3);
    }
    v[1] = render_float(L, opts, "y", v[1]);
    v[2] = render_float(L, opts, "z", v[2]);
    v[3] = render_float(L, opts, "w", v[3]);
    const char *name = slot_name(L);
    lua_pushboolean(L, ent && name && g_bind_eng && g_bind_eng->set_render_parm &&
                       g_bind_eng->set_render_parm(ent, name, v));
    return 1;
}

static int l_mirror_parent_looks(lua_State *L)
{
    void *child = sh_script_api_entity(L, 1, "mirror_parent_looks", NULL);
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

#include "script_api_render_bind.gen.h"

void sh_render_bind_register(const sh_script_bind_engine **engine)
{
    binding = engine;
    sh_script_api_add_rows(k_api_render_bind, K_API_RENDER_BIND_COUNT);
}
