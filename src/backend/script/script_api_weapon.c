/* script_api_weapon.c -- Scripted Weapon (SWEP) hooks and inventory control.
 * Pure half builds standalone under SH_SCRIPT_PURE. */
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include "script_api_weapon.h"
#include "script_api_common.h"

#ifndef SH_SCRIPT_PURE
#include "../backend_log.h"
#include "../hook.h"
#include "script_api_reflect.h"
#endif

static const sh_script_weapon_engine *g_we;
static int g_weap_registered;

void sh_script_weapon_set_engine(const sh_script_weapon_engine *engine) { g_we = engine; }

static void *check_player_weap(lua_State *L, int arg, const char *call)
{
    void *ent = sh_script_api_entity(L, arg, call, NULL);
    if (!ent || sh_script_api_kind(ent) != SH_SCRIPT_KIND_PLAYER) return NULL;
    return ent;
}

static int l_active_weapon(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "active_weapon");
    char name[256];
    if (!ply || !g_we || !g_we->active_weapon || !g_we->active_weapon(ply, name, sizeof name) || !name[0]) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushstring(L, name);
    return 1;
}

static int l_give_weapon(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "give_weapon");
    int is_game = 0;
    const char *def = sh_script_check_name(L, 2, "give_weapon", 1, &is_game);
    (void)is_game;
    lua_pushboolean(L, (ply && g_we && g_we->give_weapon) ? g_we->give_weapon(ply, def) : 0);
    return 1;
}

static int l_select_weapon(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "select_weapon");
    int is_game = 0;
    const char *def = sh_script_check_name(L, 2, "select_weapon", 1, &is_game);
    (void)is_game;
    lua_pushboolean(L, (ply && g_we && g_we->select_weapon) ? g_we->select_weapon(ply, def) : 0);
    return 1;
}

typedef struct weap_hook_ctx {
    sh_script_handle ply_h;
    const char *wep1;
    const char *wep2;
    int suppress;
} weap_hook_ctx;

static int push_fire(lua_State *L, void *raw)
{
    weap_hook_ctx *c = (weap_hook_ctx *)raw;
    const char *wname = c->wep1 ? c->wep1 : "";
    sh_script_push_entity(L, c->ply_h);
    lua_pushstring(L, wname);
    lua_createtable(L, 0, 1);
    lua_pushstring(L, wname);
    lua_setfield(L, -2, "weapon");
    return 3;
}

static int consume_fire(lua_State *L, int base, int nret, void *raw)
{
    if (nret > 0 && lua_type(L, base) == LUA_TBOOLEAN && !lua_toboolean(L, base)) {
        ((weap_hook_ctx *)raw)->suppress = 1;
        return 1;
    }
    return 0;
}

int sh_script_weapon_fire_check(uint64_t ply_h, const char *weapon_decl)
{
    weap_hook_ctx ctx;
    if (!ply_h || !weapon_decl || !weapon_decl[0]) return 1;
    if (!sh_script_hook_active(SH_SCRIPT_HOOK_WEAPON_FIRE)) return 1;
    ctx.ply_h = (sh_script_handle)ply_h;
    ctx.wep1 = weapon_decl;
    ctx.wep2 = NULL;
    ctx.suppress = 0;
    if (sh_script_hook_dispatch(SH_SCRIPT_HOOK_WEAPON_FIRE, push_fire, consume_fire, &ctx) && ctx.suppress)
        return 0;
    return 1;
}

void sh_script_weapon_register(void)
{
    if (g_weap_registered) return;
    g_weap_registered = 1;
    sh_script_api_add(SH_SCRIPT_API_METHOD, "active_weapon", l_active_weapon);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "give_weapon", l_give_weapon);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "select_weapon", l_select_weapon);
}

/* ============================================================ engine side */
#ifndef SH_SCRIPT_PURE

typedef void (*select_weap_fn)(void *player, void *cur_wep, void *new_wep, unsigned char instant);
typedef void (*resolve_fire_fn)(void *weapon, void *parms, void *a3, void *a4);

static select_weap_fn  g_fn_select;
static resolve_fire_fn g_fn_resolve_fire;
static void *g_tramp_select;
static void *g_tramp_resolve_fire;
static int   g_select_hooked;
static int   g_fire_hooked;

static int av_only(unsigned long code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

static int weapon_decl_name(const void *wep, char *out, size_t cap)
{
    const char *s = NULL;
    const sh_script_engine *e = sh_script_api_engine();
    if (!out || !cap) return 0;
    out[0] = 0;
    if (!wep) return 0;
    __try {
        const void *decl = *(const void *const *)((const uint8_t *)wep + 0x30u);
        if (decl) s = sh_script_reflect_name_of(decl);
        if (s && s[0]) strncpy_s(out, cap, s, _TRUNCATE);
    } __except (av_only(GetExceptionCode())) {
        out[0] = 0;
    }
    if (!out[0] && e && e->def_name) {
        (void)e->def_name((void *)wep, out, cap);
    }
    return out[0] != 0;
}

static void *player_equipped_weapon(void *player)
{
    void *wep = NULL;
    if (!player) return NULL;
    __try {
        void **vt = *(void ***)player;
        typedef int (*get_slot_fn)(void *);
        typedef void *(*get_eq_fn)(void *, int);
        get_slot_fn get_slot = (get_slot_fn)vt[0xB20u / sizeof(void *)];
        get_eq_fn get_eq = (get_eq_fn)vt[0x678u / sizeof(void *)];
        int slot = get_slot ? get_slot(player) : 0;
        if (get_eq) wep = get_eq(player, slot);
    } __except (av_only(GetExceptionCode())) {
        wep = NULL;
    }
    return wep;
}

static int we_active_weapon(void *player, char *out, size_t cap)
{
    void *wep = player_equipped_weapon(player);
    return wep ? weapon_decl_name(wep, out, cap) : 0;
}

static int we_give_weapon(void *player, const char *decl_name)
{
    const sh_script_engine *e = sh_script_api_engine();
    void *decl;
    sh_script_earg a[2] = {0};
    if (!player || !decl_name || !e || !e->decl) return 0;
    decl = e->decl("entityDef", decl_name);
    if (!decl) decl = e->decl("weapon", decl_name);
    if (!decl) return 0;
    a[0].type = 'd'; a[0].p = decl;
    a[1] = sh_script_earg_int(1);
    return sh_script_api_event(player, "giveItem", a, 2, NULL) ||
           sh_script_api_event(player, "giveInventoryItem", a, 1, NULL);
}

static int we_select_weapon(void *player, const char *decl_name)
{
    sh_script_earg a = sh_script_earg_text('s', decl_name ? decl_name : "");
    if (!player || !decl_name || !decl_name[0]) return 0;
    return sh_script_api_event(player, "selectWeapon", &a, 1, NULL);
}

static sh_script_handle handle_for_weap_ply(void *player)
{
    const sh_script_engine *e = sh_script_api_engine();
    uint32_t sid;
    sh_script_handle h;
    if (!player || !e || !e->spawn_id) return 0;
    sid = e->spawn_id(player);
    if (sid == SH_SCRIPT_SPAWN_ID_NONE) return 0;
    h = sh_script_handles_find(sid, NULL);
    return h ? h : sh_script_handles_ref(sid);
}

static int push_holster(lua_State *L, void *raw)
{
    weap_hook_ctx *c = (weap_hook_ctx *)raw;
    sh_script_push_entity(L, c->ply_h);
    lua_pushstring(L, c->wep1 ? c->wep1 : "");
    lua_pushstring(L, c->wep2 ? c->wep2 : "");
    return 3;
}

static int consume_holster(lua_State *L, int base, int nret, void *raw)
{
    if (nret > 0 && lua_type(L, base) == LUA_TBOOLEAN && !lua_toboolean(L, base)) {
        ((weap_hook_ctx *)raw)->suppress = 1;
        return 1;
    }
    return 0;
}

static int push_deploy(lua_State *L, void *raw)
{
    weap_hook_ctx *c = (weap_hook_ctx *)raw;
    sh_script_push_entity(L, c->ply_h);
    lua_pushstring(L, c->wep1 ? c->wep1 : "");
    return 2;
}

static void detour_select_weapon(void *player, void *cur_wep, void *new_wep, unsigned char instant)
{
    select_weap_fn orig = (select_weap_fn)g_tramp_select;
    char old_name[256] = "", new_name[256] = "";
    int want_holster = sh_script_hook_active(SH_SCRIPT_HOOK_WEAPON_HOLSTER);
    int want_deploy = sh_script_hook_active(SH_SCRIPT_HOOK_WEAPON_DEPLOY);
    if (!want_holster && !want_deploy) { orig(player, cur_wep, new_wep, instant); return; }
    weapon_decl_name(cur_wep, old_name, sizeof old_name);
    weapon_decl_name(new_wep, new_name, sizeof new_name);
    if (want_holster && old_name[0]) {
        weap_hook_ctx ctx = { handle_for_weap_ply(player), old_name, new_name, 0 };
        if (ctx.ply_h && sh_script_hook_dispatch(SH_SCRIPT_HOOK_WEAPON_HOLSTER, push_holster, consume_holster, &ctx) && ctx.suppress)
            return;
    }
    orig(player, cur_wep, new_wep, instant);
    if (want_deploy && new_name[0]) {
        weap_hook_ctx ctx = { handle_for_weap_ply(player), new_name, NULL, 0 };
        if (ctx.ply_h) sh_script_hook_dispatch(SH_SCRIPT_HOOK_WEAPON_DEPLOY, push_deploy, NULL, &ctx);
    }
}

static void detour_resolve_fire(void *weapon, void *parms, void *a3, void *a4)
{
    resolve_fire_fn orig = (resolve_fire_fn)g_tramp_resolve_fire;
    if (weapon && sh_script_hook_active(SH_SCRIPT_HOOK_WEAPON_FIRE)) {
        char wname[256] = "";
        if (weapon_decl_name(weapon, wname, sizeof wname)) {
            /* Find owning player via weapon owner managed ptr or active player check */
            const sh_script_engine *e = sh_script_api_engine();
            void *owner = NULL;
            if (e && e->slots && e->slot_spawn_id && e->resolve) {
                int i, n = e->slots();
                if (n > 64) n = 64;
                for (i = 0; i < n; i++) {
                    uint32_t sid = e->slot_spawn_id(i);
                    void *p = (sid != SH_SCRIPT_SPAWN_ID_NONE) ? e->resolve(sid) : NULL;
                    if (p && sh_script_api_kind(p) == SH_SCRIPT_KIND_PLAYER && player_equipped_weapon(p) == weapon) {
                        owner = p;
                        break;
                    }
                }
            }
            if (owner && !sh_script_weapon_fire_check(handle_for_weap_ply(owner), wname))
                return;
        }
    }
    orig(weapon, parms, a3, a4);
}

static void want_select_hook(void)
{
    if (g_select_hooked || !g_fn_select) return;
    g_tramp_select = hook_prepare((void *)g_fn_select, (void *)detour_select_weapon, SH_WEAP_SELECT_STOLEN);
    if (g_tramp_select && hook_commit(g_tramp_select) == B2_PATCH_OK) {
        g_select_hooked = 1;
        backend_log("SCRIPTS: weapon select/deploy/holster hook installed");
    } else if (g_tramp_select) {
        hook_unpatch(g_tramp_select);
        g_tramp_select = NULL;
    }
}

static void want_fire_hook(void)
{
    if (g_fire_hooked || !g_fn_resolve_fire) return;
    g_tramp_resolve_fire = hook_prepare((void *)g_fn_resolve_fire, (void *)detour_resolve_fire, SH_WEAP_RESOLVE_FIRE_STOLEN);
    if (g_tramp_resolve_fire && hook_commit(g_tramp_resolve_fire) == B2_PATCH_OK) {
        g_fire_hooked = 1;
        backend_log("SCRIPTS: weapon ResolveFire hook installed");
    } else if (g_tramp_resolve_fire) {
        hook_unpatch(g_tramp_resolve_fire);
        g_tramp_resolve_fire = NULL;
    }
}

static const sh_script_weapon_engine k_weap_engine = {
    we_active_weapon, we_give_weapon, we_select_weapon
};

int sh_script_weapon_install(const uint8_t *module_base)
{
    sig_result r;
    if (!module_base) return 0;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_SELECT_WEAPON], &r) == SIG_OK)
        g_fn_select = (select_weap_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_RESOLVE_FIRE], &r) == SIG_OK)
        g_fn_resolve_fire = (resolve_fire_fn)r.addr;
    sh_script_weapon_set_engine(&k_weap_engine);
    sh_script_weapon_register();
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_WEAPON_DEPLOY, want_select_hook);
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_WEAPON_HOLSTER, want_select_hook);
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_WEAPON_FIRE, want_fire_hook);
    return (g_fn_select && g_fn_resolve_fire) ? 1 : 0;
}

#endif /* SH_SCRIPT_PURE */
