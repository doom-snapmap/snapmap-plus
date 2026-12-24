// run-tests: ..\src\backend\config_json.c ..\src\backend\script\script_api_game.c ..\src\backend\script\api\player\script_api_player.c ..\src\backend\script\api\player\script_api_player_camera.c ..\src\backend\script\api\ui\script_api_ui_hud.c ..\src\backend\script\api\render\script_api_render_combat.c ..\src\backend\script\api\ai\script_api_ai_summon.c
/* Use the existing player fixture and real Lua runtime with separate object lists. */
#define main hands_suite
#include "script_weapon_hands_test.c"
#undef main
#include "script/api/weapon/weapon_objects.h"
#include "script/script_api_game.h"
#include "script/script_api_reflect.h"
#include "script/script_policy.h"

static union { fake_ent player; unsigned char bytes[0x29000]; } owner;
static unsigned char gun[0x1c00], ammo[504], effect[1000];
static void *slots[10], *items[2], *gun_vt[141], *effect_vt[14];
static struct { void **data; int count; } inv = {items, 2};
static int activated, forced;

static void *resolve_owner(uint32_t sid) { return sid == 1 ? (owner.player.alive ? &owner : NULL) : f_resolve(sid); }
static const char *object_class(void *o)
{
    if (o == gun) return "idWeapon";
    if (o == ammo) return "idAmmo";
    if (o == effect) return "idStatusEffect";
    if (o == owner.bytes + SH_PLAYER_HANDS_OFF) return "idHands";
    return f_class_name(o);
}
static int is_object(void *o, const char *cls)
{
    if (o == &owner || o == &g_ents[1] || o == &g_ents[2]) return f_is_class(o, cls);
    return o && !strcmp(object_class(o), cls);
}
static const char *decl_name_of(const void *p) { return p; }
static void *test_decl(const char *type, const char *name)
{
    if (!strcmp(type, "statusEffect") && !strcmp(name, "haste")) return "haste";
    if (!strcmp(type, "upgrade") && !strcmp(name, "scope")) return "scope";
    return NULL;
}
static void *inventory(void *p) { return p == &owner ? &inv : NULL; }
static void *get_item(void *p, int i) { return p == &inv ? items[i] : NULL; }
static void *current(void *p) { return p == &owner ? gun : NULL; }
static int mode_set(void *w, unsigned m, unsigned char force)
{
    CHECK(w == gun);
    forced = force;
    *(int *)(gun + SH_WEAPON_FIRE_MODE_OFF) = m;
    return 1;
}
static void charge_set(void *w, float f) { CHECK(w == gun); *(float *)(gun + 0x1768) = f; }
static void full(void *w) { charge_set(w, 1); }
static void discharge(void *w, unsigned char force) { forced = force; charge_set(w, 0); }
static unsigned char can_fire(void *w, int mode) { return w == gun && mode == 1; }
static unsigned char can_current(void *w) { return can_fire(w, *(int *)(gun + SH_WEAPON_FIRE_MODE_OFF)); }
static void activate(void *w, void *p, void *d) { CHECK(w == gun && p == &owner && !strcmp(d, "scope")); activated++; }
static void deactivate(void *w, void *p, void *d) { CHECK(w == gun && p == &owner && !strcmp(d, "scope")); activated--; }
static int add_effect(void *comp, void *decl, int slot, unsigned char apply)
{
    CHECK(comp == owner.bytes + 0x28a20 && apply);
    if (slot < 0) slot = 2;
    slots[slot] = effect;
    *(void **)(effect + 0x398) = decl;
    return slot;
}
static void refresh_effect(void *comp, void *decl) { add_effect(comp, decl, -1, 1); }
static void remove_effect(void *o) { CHECK(o == effect); memset(slots, 0, sizeof slots); }
static int burning(void *o, float *v, float *rate, void **source)
{
    if (v) *v = 0.5f;
    if (rate) *rate = -1;
    if (source) *source = &owner;
    return o == &owner;
}
static int render_parm(void *p, int slot, const char *name, const float v[4])
{
    return p == &owner && slot == SH_HANDS_SLOT_LEFT && !strcmp(name, "tint") && v[0] == 1 && v[1] == 2 && v[3] == 1;
}
static int retime(void *p, int a, int b) { return p == &owner && a == 5 && b == 10; }
static int invalidate(lua_State *L)
{
    if (lua_toboolean(L, 1)) owner.player.alive = 0;
    else { items[0] = NULL; *(void **)(ammo + 0x30) = "new"; }
    return 0;
}

static uint8_t parms[0x620], trace[0x80], shot[584];
static uint64_t current_view;
static int received, queued;

static int obj_size(void *ctx, const char *cls, uint32_t *size)
{
    (void)ctx; (void)cls;
    *size = 100;
    return 1;
}
static const char *obj_super(void *ctx, const char *cls)
{
    (void)ctx;
    if (!strcmp(cls, "idWeapon") || !strcmp(cls, "idAmmo")) return "idInventoryItem";
    if (!strcmp(cls, "idInventoryItem") || !strcmp(cls, "idHands") || !strcmp(cls, "idStatusEffect"))
        return "idEventReceiver";
    return NULL;
}
static int obj_field(void *ctx, const char *cls, uint32_t index, sh_rf_field *out)
{
    static const sh_rf_field f = { "int", "", "value", 0x44, 4 };
    (void)ctx;
    if (index || (!strcmp(cls, "idEventReceiver"))) return 0;
    *out = f;
    return 1;
}
static int obj_read(void *ctx, const void *addr, void *out, size_t n)
{
    (void)ctx;
    memcpy(out, addr, n);
    return 1;
}
static int obj_write(void *ctx, void *addr, const void *in, size_t n)
{
    (void)ctx;
    memcpy(addr, in, n);
    return 1;
}
static int obj_format(const char *name, char *fmt, size_t cap)
{
    if (strcmp(name, "inspectItem") || !cap) return 0;
    *fmt = 0;
    return 1;
}
static int obj_event(void *obj, const char *name, const sh_script_earg *args, int n,
                     sh_script_earg *ret, int post)
{
    (void)args;
    if (strcmp(name, "inspectItem")) return 0;
    CHECK(n == 0);
    CHECK(obj == gun || obj == ammo || obj == owner.bytes + SH_PLAYER_HANDS_OFF);
    if (post) ++queued;
    else { ++received; ret->type = 'i'; ret->i = 33; }
    return 1;
}

static int view_test(lua_State *L)
{
    if (lua_toboolean(L, 1)) {
        sh_weapon_damage_end(current_view);
        return 0;
    }
    *(int *)(trace + 0x74) = 17;
    current_view = sh_weapon_damage_begin(parms, trace);
    lua_newtable(L);
    sh_weapon_damage_fields(L, current_view);
    return 1;
}

int main(void)
{
    sh_script_engine eng = {0};
    sh_script_weapon_engine weng = {0};
    sh_script_source src = { NULL, src_list, src_read, src_rel };
    sh_script_mod_desc mod = { "objects", "Inventory" };
    sh_weapon_objects objects = {inventory, get_item, current, decl_name_of, mode_set, charge_set,
        full, discharge, add_effect, refresh_effect, burning};
    init_fake_world();
    owner.player = g_ents[0];
    g_fake_local_ply = &owner;
    eng.local_player = f_local_player;
    *(void ***)(owner.bytes + 0x28a40) = slots;
    *(int *)(owner.bytes + 0x28a48) = 10;
    *(void ***)(gun) = gun_vt;
    gun_vt[82] = activate; gun_vt[83] = deactivate; gun_vt[139] = can_fire; gun_vt[140] = can_current;
    *(void ***)(effect) = effect_vt;
    effect_vt[13] = remove_effect;
    *(void **)(gun + 0x30) = "gun";
    *(int *)(gun + 0x40) = 5;
    *(void **)(ammo + 0x30) = "ammo";
    items[0] = gun; items[1] = ammo;
    sh_rf_host host = {NULL, obj_size, obj_super, obj_field, NULL, NULL, obj_read};
    sh_script_reflect_ops reflect = {NULL, NULL, obj_write};
    static const sh_api_event_policy policy[] = {{"inspectItem", SH_API_CALL_BOTH, 1, 1}};
    static const sh_api_field_policy fields[] = {{"idWeapon.value", SH_API_ACCESS_WRITE}};
    sh_policy_override(SH_POLICY_FIELD, fields, 1);
    sh_policy_override(SH_POLICY_EVENT, policy, 1);
    eng.event_format = obj_format; eng.event = obj_event;
    eng.resolve = resolve_owner; eng.spawn_id = f_spawn_id; eng.kind = f_kind;
    eng.is_class = is_object; eng.class_name = object_class; eng.decl = test_decl;
    eng.slots = f_slots; eng.slot_spawn_id = f_slot_sid;
    weng.active_weapon = w_active; weng.give_weapon = w_give; weng.select_weapon = w_select;
    weng.hands_play_action = w_hands_play; weng.hands_state = w_hands_state; weng.weapon_set_submesh = w_set_submesh;
    weng.weapon_ammo = w_ammo; weng.weapon_magazine = w_magazine; weng.set_weapon_ammo = w_set_ammo;
    weng.swap_weapon_variant = w_swap_variant; weng.weapon_muzzle_pos = w_muzzle; weng.weapon_state = w_weapon_state;
    weng.remove_weapon = w_remove_weapon; weng.has_weapon = w_has_weapon; weng.weapons = w_weapons;
    weng.has_perk = w_has_perk; weng.perk_active = w_perk_active;
    weng.weapon_spin_impulse = w_weapon_spin_impulse; weng.weapon_set_render_parm = render_parm;
    weng.retime_weapon_zoom = retime;
    sh_script_api_set_engine(&eng);
    sh_script_handles_set_resolver(resolve_owner);
    sh_script_weapon_set_engine(&weng);
    sh_weapon_objects_bind(&objects);
    sh_script_api_register();
    sh_script_api_reflect_register();
    sh_script_api_reflect_set(&host, &reflect);
    sh_script_api_game_register();
    sh_script_player_register();
    sh_script_weapon_register();
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "invalidate", invalidate);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "view_test", view_test);
    g_src = "api=1\n"
        "on.before_hitscan('shot',function(a,w,p,s) if s.seed==9 then return false end; "
        "assert(w=='gun' and p=='slug'); return {range=44,scale=2,spread=0.25,direction={x=0,y=0,z=3}} end)\n"
        "on.hitscan_shot('shot',function(a,w,p,s) assert(s.count==3 and s.direction.z==1 and s.range==44) end)\n"
        "on.map_start(function()\n"
        "local hit=view_test(); assert(hit.parms:exists() and hit.parms:location()==17 and hit.location==17)\n"
        "assert(hit.parms:class()=='idDamageParms' and hit.parms:get('value')==0 and not pcall(hit.parms.set,hit.parms,'value',5))\n"
        "view_test(true); assert(not hit.parms:exists() and hit.parms:location()==nil)\n"
        "local newer=view_test(); assert(not hit.parms:exists() and newer.parms:exists()); view_test(true)\n"
        "local p=assert(player.all()[1]); local w=assert(p:weapon()); local t=p:items(); local h=p:hands()\n"
        "assert(w:class()=='idWeapon' and h:class()=='idHands' and t[2]:class()=='idAmmo')\n"
        "for _,obj in ipairs({w,t[2],h}) do assert(obj:run_event('inspectItem')==33 and obj:queue_event('inspectItem')) end\n"
        "assert(#w:fields()>0 and w:set('value',7) and w:get('value')==7 and h:get('value')==0)\n"
        "assert(#t==2 and t[1]==w and w==p:weapon(5) and p:weapon(4)==nil and w==p:item(native('gun')))\n"
        "assert(t[2]:decl()=='ammo' and t[2]:owner()==p and w:decl()=='gun' and w:owner()==p)\n"
        "assert(h:owner()==p and h:exists() and p:hands()==h and w:exists())\n"
        "assert(p:set_weapon_fire_mode(1,{force=true}) and w:weapon_fire_mode()==1 and p:weapon_fire_mode()==1)\n"
        "assert(w:weapon_can_fire() and p:weapon_can_fire(1) and not w:weapon_can_fire(0))\n"
        "assert(not pcall(w.set_weapon_fire_mode,w,2) and not pcall(p.set_weapon_charge,p,-1))\n"
        "assert(w:set_weapon_charge(0.25) and p:weapon_charge()==0.25 and p:set_weapon_charge(1) and w:weapon_charge()==1)\n"
        "assert(w:discharge_weapon_charge({force=true}) and p:weapon_charge()==0)\n"
        "assert(not p:set_weapon_mod(native('absent')) and w:set_weapon_mod(native('scope')) and p:weapon_mod()=='scope')\n"
        "assert(p:set_weapon_mod(nil) and w:weapon_mod()==nil and p:is_burning() and p:burn().attacker==p)\n"
        "local f=assert(p:add_status_effect(native('haste'),{slot=2})); assert(p:status_effects()[1]==f and f:decl()=='haste')\n"
        "assert(f:owner()==p and not p:add_status_effect(native('haste'),{slot=2}))\n"
        "assert(not pcall(p.add_status_effect,p,native('haste'),{slot=10}) and f:remove() and not f:exists() and not f:remove())\n"
        "local g=p:add_status_effect(native('haste'),{refresh=true}); assert(g~=f and g:exists())\n"
        "assert(weapon.set_weapon_spread_response('gun',2,123) and weapon.weapon_spread_response('gun').crouch_recovery_ticks==123)\n"
        "assert(weapon.set_first_person_weapon_tracers('gun',false) and not weapon.first_person_weapon_tracers('gun'))\n"
        "assert(p:active_weapon() and p:give_weapon('extra') and p:has_weapon('extra') and #p:weapons()>0)\n"
        "assert(p:select_weapon('extra') and p:swap_weapon_variant('other',{give=true}) and p:take_weapon('extra'))\n"
        "assert(not p:has_perk('absent') and not p:perk_active('absent'))\n"
        "assert(p:hands_play_action('reload') and p:hands_state() and p:weapon_set_submesh('mod_scope',true))\n"
        "assert(p:set_weapon_ammo(8) and p:weapon_ammo()==8 and p:weapon_magazine()==8)\n"
        "assert(p:retime_weapon_zoom(5,10) and p:weapon_muzzle_pos() and p:weapon_state())\n"
        "assert(p:weapon_prop('absent')==nil and type(p:weapon_props())=='table' and p:weapon_spin_impulse(120))\n"
        "assert(p:weapon_set_render_parm('tint',{1,2,3},{slot='left'}))\n"
        "assert(not pcall(p.weapon_set_render_parm,p,'tint',{1,2,3},{slot='bad'}))\n"
        "invalidate(false); assert(not w:exists() and w:decl()==nil and not w:set_weapon_charge(1) and not t[2]:exists())\n"
        "invalidate(true); assert(not h:exists() and not g:exists() and h:owner()==nil and p:items()==nil)\nend)\n";
    CHECK(sh_script_map_start(&mod, 1, &src, 100, 0.0) == 1);
    sh_script_tick(1, 0.016);
    CHECK(sh_weapon_shot(NULL, "gun", "slug", shot, -1));
    CHECK(*(float *)(shot + 0x20c) == 44 && *(float *)(shot + 0x1e4) == 2);
    CHECK(*(float *)(shot + 0x204) == 0.25f && *(float *)(shot + 0x11c) == 1);
    CHECK(*(float *)(shot + 0x12c) == -1);
    CHECK(sh_weapon_shot(NULL, "gun", "slug", shot, 3));
    *(int *)(shot + 0x240) = 9;
    CHECK(!sh_weapon_shot(NULL, "gun", "slug", shot, -1));
    if (sh_script_status("objects") != SH_SCRIPT_RUNNING) {
        char *line = sh_script_stop_line_dup("objects");
        printf("Inventory: %s\n", line ? line : "not running");
        free(line);
        g_fail = 1;
    }
    CHECK(received == 3 && queued == 3);
    CHECK(!activated && forced && !owner.player.alive);
    sh_script_map_end();
    CHECK(!sh_script_bytes_in_use());
    return g_fail;
}
