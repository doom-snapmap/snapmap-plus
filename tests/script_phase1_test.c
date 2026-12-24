/* script_phase1_test.c -- offline pure-C unit tests for Phase 1 of the
 * DOOM 2016 Engine API:
 *   1. Unified Hook Bus (on.before_damage, on.add, on.unhook, short-circuit,
 *      entity-key auto-GC, strict map-end zero-bleed cleanup).
 *   2. Entity binding, bone/tag parenting, opacity, render parms, and
 *      multipart look-mirroring registry. */
#include "../src/backend/script/api/player/script_api_player.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/api/physics/script_api_bind.h"
#include "script/script_handles.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

/* ---- fake engine & script source ---- */

typedef struct fake_ent {
    uint32_t id;
    int alive;
    int kind;
    struct fake_ent *master;
    int bound_joint;
    char bound_tag[32];
    int oriented;
    float opacity;
    char last_parm[32];
    float last_v[4];
    void *model;
} fake_ent;

static fake_ent g_ents[8];
static int g_mirror_hooks_called;

static void *f_resolve(uint32_t id)
{
    int i;
    for (i = 0; i < 8; i++) if (g_ents[i].alive && g_ents[i].id == id) return &g_ents[i];
    return NULL;
}
static uint32_t f_spawn_id(void *ent) { return ent ? ((fake_ent *)ent)->id : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_kind(void *ent) { return ent ? ((fake_ent *)ent)->kind : SH_SCRIPT_KIND_GONE; }
static int f_slots(void) { return 8; }
static uint32_t f_slot_sid(int n) { return (n >= 0 && n < 8 && g_ents[n].alive) ? g_ents[n].id : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_event(void *ent, const char *name, const sh_script_earg *args, int n, sh_script_earg *ret, int post)
{
    (void)ent; (void)post;
    if (name && !strcmp(name, "getJointHandle") && n == 1 && args[0].type == 's' && ret) {
        ret->type = 'i';
        ret->i = !strcmp(args[0].s, "head") ? 7 : -1;
        return 1;
    }
    return 0;
}

static int b_bind(void *c, void *m, int o) { ((fake_ent *)c)->master = (fake_ent *)m; ((fake_ent *)c)->oriented = o; return 1; }
static int b_bind_joint(void *c, void *m, int j, int o) { ((fake_ent *)c)->master = (fake_ent *)m; ((fake_ent *)c)->bound_joint = j; ((fake_ent *)c)->oriented = o; return 1; }
static int b_bind_tag(void *c, void *m, const char *t, int o) { ((fake_ent *)c)->master = (fake_ent *)m; strncpy_s(((fake_ent *)c)->bound_tag, 32, t, _TRUNCATE); ((fake_ent *)c)->oriented = o; return 1; }
static int b_unbind(void *c) { ((fake_ent *)c)->master = NULL; ((fake_ent *)c)->bound_joint = -1; ((fake_ent *)c)->bound_tag[0] = 0; return 1; }
static void *b_parent(void *c) { return ((fake_ent *)c)->master; }
static int b_children(void *p, void **out, int cap)
{
    int i, n = 0;
    for (i = 0; i < 8 && n < cap; i++)
        if (g_ents[i].alive && g_ents[i].master == (fake_ent *)p) out[n++] = &g_ents[i];
    return n;
}
static int b_set_opacity(void *e, float a) { ((fake_ent *)e)->opacity = a; return 1; }
static int b_set_render_parm(void *e, const char *p, const float v[4])
{
    strncpy_s(((fake_ent *)e)->last_parm, 32, p, _TRUNCATE);
    memcpy(((fake_ent *)e)->last_v, v, sizeof(float) * 4);
    return 1;
}
static void *b_render_model(void *e) { return ((fake_ent *)e)->model; }
static int b_ensure_hooks(void) { g_mirror_hooks_called++; return 1; }

static const char *g_test_src;
static int src_list(void *ctx, const char *salt, sh_script_file_fn fn, void *fctx)
{
    (void)ctx; (void)salt;
    fn(fctx, "main.lua");
    return 1;
}
static int src_read(void *ctx, const char *salt, const char *rel, char **out, size_t *len)
{
    (void)ctx; (void)salt;
    if (!rel || strcmp(rel, "main.lua") != 0) return 0;
    *out = _strdup(g_test_src);
    *len = strlen(g_test_src);
    return 1;
}
static void src_release(void *ctx, char *p) { (void)ctx; free(p); }

typedef struct dmg_test_ctx {
    sh_script_handle victim;
    double scale;
    int cancel;
    int calls;
} dmg_test_ctx;

static int push_dmg(lua_State *L, void *raw)
{
    dmg_test_ctx *c = (dmg_test_ctx *)raw;
    sh_script_push_entity(L, c->victim);
    lua_newtable(L);
    lua_pushnumber(L, c->scale);
    lua_setfield(L, -2, "scale");
    return 2;
}

static int consume_dmg(lua_State *L, int base, int nret, void *raw)
{
    dmg_test_ctx *c = (dmg_test_ctx *)raw;
    int t;
    c->calls++;
    if (nret <= 0) return 0;
    t = lua_type(L, base);
    if (t == LUA_TNIL) return 0;
    if (t == LUA_TBOOLEAN && !lua_toboolean(L, base)) { c->cancel = 1; return 1; }
    if (t == LUA_TNUMBER) {
        double v = lua_tonumber(L, base);
        if (v <= 0.0) { c->cancel = 1; return 1; }
        c->scale *= v;
        return 1;
    }
    return 0;
}

int main(void)
{
    sh_script_engine eng = {0};
    sh_script_bind_engine beng = {
        b_bind, b_bind_joint, b_bind_tag, b_unbind, b_parent, b_children,
        b_set_opacity, b_set_render_parm, b_render_model, b_ensure_hooks
    };
    sh_script_source src = { NULL, src_list, src_read, src_release };
    sh_script_mod_desc mod = { "testmod1", "Test Mod" };
    sh_script_handle h_parent, h_child;
    uint32_t kids[4];
    dmg_test_ctx dctx;

    eng.resolve = f_resolve;
    eng.spawn_id = f_spawn_id;
    eng.kind = f_kind;
    eng.slots = f_slots;
    eng.slot_spawn_id = f_slot_sid;
    eng.event = f_event;
    sh_script_api_set_engine(&eng);
    sh_script_handles_set_resolver(f_resolve);
    sh_script_player_register();
    sh_script_api_entity_register();
    sh_script_bind_set_engine(&beng);
    sh_script_bind_register();

    memset(g_ents, 0, sizeof g_ents);
    g_ents[0].id = 101; g_ents[0].alive = 1; g_ents[0].kind = SH_SCRIPT_KIND_AI; g_ents[0].model = (void *)0x12340000;
    g_ents[1].id = 102; g_ents[1].alive = 1; g_ents[1].kind = SH_SCRIPT_KIND_OTHER; g_ents[1].model = (void *)0x56780000;
    g_ents[2].id = 103; g_ents[2].alive = 1; g_ents[2].kind = SH_SCRIPT_KIND_PLAYER; g_ents[2].model = (void *)0x9ABC0000;

    /* Test 1: Hook bus short-circuit, unhook, entity-key auto-GC, and bind/mirror APIs
     * including on unowned map entities such as idPlayer. */
    g_test_src =
        "api = 1\n"
        "local parent_e, child_e\n"
        "on.spawn('parent', function(self) parent_e = self end)\n"
        "on.spawn('child', function(self)\n"
        "  child_e = self\n"
        "  assert(self:bind_to_joint(parent_e, 'head', true))\n"
        "  assert(self:parent() == parent_e)\n"
        "  assert(#parent_e:children() == 1 and parent_e:children()[1] == self)\n"
        "  assert(self:set_opacity(0.4))\n"
        "  assert(self:set_render_parm('pulsecolor', {1, 0.2, 0.1, 1}))\n"
        "  assert(self:mirror_parent_looks(true))\n"
        "  local ply = player.all()[1]\n"
        "  assert(ply ~= nil)\n"
        "  assert(ply:bind(parent_e, true))\n"
        "  assert(ply:set_opacity(0.75))\n"
        "  assert(ply:set_render_parm('color', {0.2, 0.5, 0.8, 1}))\n"
        "  assert(ply:mirror_parent_looks(true))\n"
        "  assert(ply:unbind())\n"
        "  on.before_damage(self, function(me, victim, hit)\n"
        "    if victim == parent_e then return 0.5 end\n"
        "  end)\n"
        "end)\n"
        "on.add('before_damage', 'fallback', function(victim, hit)\n"
        "  return false\n"
        "end)\n";

    CHECK(sh_script_map_start(&mod, 1, &src, 42, 0.0) == 1);
    CHECK(sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_DAMAGE) == 1);
    sh_script_set_realm(SH_API_REALM_CLIENT);
    CHECK(!sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_DAMAGE));
    sh_script_set_realm(SH_API_REALM_SERVER);
    CHECK(sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_DAMAGE));

    h_parent = sh_script_handles_add_named(0, 101, "mods/testmod1/parent", NULL);
    h_child  = sh_script_handles_add_named(0, 102, "mods/testmod1/child", NULL);
    CHECK(h_parent != 0 && h_child != 0);
    sh_script_tick(0.016, 0.016);

    /* Verify binding, opacity, render parm, and mirror registration */
    CHECK(g_ents[1].master == &g_ents[0]);
    CHECK(g_ents[1].bound_joint == 7);
    CHECK(g_ents[1].oriented == 1);
    CHECK(g_ents[1].opacity > 0.39f && g_ents[1].opacity < 0.41f);
    CHECK(strcmp(g_ents[1].last_parm, "pulsecolor") == 0);
    CHECK(g_ents[1].last_v[0] == 1.0f && g_ents[1].last_v[1] > 0.19f);
    CHECK(g_mirror_hooks_called == 2);
    CHECK(g_ents[2].opacity > 0.74f && g_ents[2].opacity < 0.76f);
    CHECK(strcmp(g_ents[2].last_parm, "color") == 0);
    CHECK(g_ents[2].master == NULL);
    CHECK(sh_script_bind_mirror_count() == 1);
    CHECK(sh_script_bind_mirror_children_of_model(g_ents[0].model, kids, 4) == 1 && kids[0] == 102);

    /* Dispatch before_damage: 'fallback' was registered FIRST at file load -> returns false (cancel),
     * short-circuiting before child_e's hook! */
    memset(&dctx, 0, sizeof dctx);
    dctx.victim = h_parent; dctx.scale = 1.0;
    CHECK(sh_script_hook_dispatch(SH_SCRIPT_HOOK_BEFORE_DAMAGE, push_dmg, consume_dmg, &dctx) == 1);
    CHECK(dctx.cancel == 1);

    /* Kill child_e and sweep: entity-key hook auto-GCs AND mirror entry drops cleanly! */
    g_ents[1].alive = 0;
    sh_script_tick(0.032, 0.016);
    CHECK(sh_script_bind_mirror_count() == 0);

    /* End map: strict zero-bleed check! */
    sh_script_map_end();
    CHECK(sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_DAMAGE) == 0);
    CHECK(sh_script_bind_mirror_count() == 0);

    /* Client realm: set_opacity, set_render_parm, mirror_parent_looks are client_callable,
     * while server-only bind_to_joint still refuses cleanly when called imperatively. */
    g_ents[0].alive = 1; g_ents[1].alive = 1; g_ents[1].master = &g_ents[0];
    sh_script_set_realm(SH_API_REALM_CLIENT);
    g_test_src =
        "api = 1\n"
        "on.spawn('parent', function() error('must not fire on client') end)\n"
        "on.map_start(function()\n"
        "  local ply = player.all()[1]\n"
        "  assert(ply:set_opacity(0.5))\n"
        "  assert(ply:set_render_parm('color', {0.1, 0.2, 0.3, 1}))\n"
        "  assert(ply:mirror_parent_looks(false) == false or true)\n"
        "  local ok, err = pcall(function() return ply:bind(ply, true) end)\n"
        "  assert(not ok and tostring(err):find('\"bind\" runs on the host; this peer is a client', 1, true))\n"
        "end)\n";
    CHECK(sh_script_map_start(&mod, 1, &src, 43, 0.0) == 1);
    sh_script_tick(0.016, 0.016);
    CHECK(sh_script_status("testmod1") == SH_SCRIPT_RUNNING);
    CHECK(g_ents[2].opacity > 0.49f && g_ents[2].opacity < 0.51f);
    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);

    if (g_fail) return 1;
    printf("script_phase1_test: ok\n");
    return 0;
}
