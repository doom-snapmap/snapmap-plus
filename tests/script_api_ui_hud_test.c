// run-tests: ..\src\backend\script\api\player\script_api_player_camera.c
/* The UI suites exercise actual Lua rows with a local player and a second,
 * non-local entity. Native operations are supplied by each suite. */
#include "heap_out.h"
#include "typeinfo.h"

/* The stock clip adapter resolves fields only in the live engine. */
int sh_typeinfo_class_field(const char *type, uint32_t index, sh_ti_field *out)
{
    (void)type; (void)index; (void)out;
    return 0;
}
#include "script/api/ui/script_ui.h"
#include "script/api/ui/script_api_hud.h"
#include "script/script_hooks.h"
static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)
#define SALT "uitest01"

static const char *g_second;
static char g_text[16384];
static int src_list(void *ctx, const char *salt, sh_script_file_fn fn, void *fnctx)
{
    (void)ctx;
    if (strcmp(salt, SALT) && (!g_second || strcmp(salt,"weap0001"))) return 0;
    fn(fnctx, "huds/main.lua");
    return 1;
}
static int src_read(void *ctx, const char *salt, const char *rel, char **text, size_t *len)
{
    (void)ctx;
    const char *body = !strcmp(salt,SALT) ? g_text : !strcmp(salt,"weap0001") ? g_second : NULL;
    if (!body || _stricmp(rel, "huds/main.lua")) return 0;
    *len = strlen(body);
    *text = (char *)malloc(*len + 1);
    memcpy(*text, body, *len + 1);
    return 1;
}
static void src_release(void *ctx, char *text) { (void)ctx; free(text); }
static const sh_script_source g_src = { NULL, src_list, src_read, src_release };

/* ---- the world ---- */
#define ID_OWN   0x10000u
#define ID_OTHER 77u
static unsigned char g_own[0x48000], g_other[0x48000];
static char g_events[8192];
static sh_script_engine g_engine_fake;
static void *local = g_own;
static void *f_player(void) { return local; }
static void *f_resolve(uint32_t id) { return id == ID_OWN ? (void *)&g_own : id == ID_OTHER ? (void *)&g_other : NULL; }
static uint32_t f_spawn_id(void *ent) { return ent == &g_own ? ID_OWN : ent == &g_other ? ID_OTHER : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_slots(void) { return 2; }
static uint32_t f_slot_spawn_id(int n) { return n == 0 ? ID_OWN : n == 1 ? ID_OTHER : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_kind(void *ent) { (void)ent; return SH_SCRIPT_KIND_PLAYER; }
static int t_ent(lua_State *L)
{
    uint32_t id = luaL_checkinteger(L, 1) ? ID_OTHER : ID_OWN;
    sh_script_handle h = sh_script_handles_find(id, NULL);
    if (!h) h = sh_script_handles_ref(id);
    sh_script_push_entity(L, h);
    return 1;
}

static char g_log[65536];
static void log_cat(void *ctx, const char *line)
{
    (void)ctx;
    if (strlen(g_log) + strlen(line) + 2 < sizeof g_log) { strcat_s(g_log, sizeof g_log, line); strcat_s(g_log, sizeof g_log, "\n"); }
}
static const char *log_now(void)
{
    g_log[0] = 0;
    sh_script_log_read(SALT, log_cat, NULL);
    return g_log;
}
static char g_stop[4096];
static const char *stop_now(void)
{
    g_stop[0] = 0;
    HOS(g_stop, sh_script_stop_line_dup(SALT));
    return g_stop;
}
static int has(const char *hay, const char *needle)
{
    int ok = strstr(hay, needle) != NULL;
    if (!ok) printf("  missing \"%s\" in:\n%s\n", needle, hay);
    return ok;
}

static void run(const char *body)
{
    sh_script_mod_desc d;
    const char *names[1];
    sh_script_map_end();
    memset(&g_own, 0, sizeof g_own);
    memset(&g_other, 0, sizeof g_other);
    g_events[0] = 0;
    strcpy_s(g_text, sizeof g_text, body);
    d.salt = SALT;
    d.name = "Game Test";
    sh_script_map_start(&d, 1, &g_src, 3, 5.0);
    names[0] = "mods/" SALT "/ai/tyrant";
    sh_script_hooks_record(ID_OWN, names, 1, NULL);
    names[0] = "ai/demon/imp";
    sh_script_hooks_record(ID_OTHER, names, 1, NULL);
    sh_script_api_frame();
    sh_script_tick(5.0, 0.016);
}

static void refused(const char *body, const char *want)
{
    run(body);
    CHECK(sh_script_status(SALT) == SH_SCRIPT_STOPPED);
    CHECK(has(stop_now(), want));
}


static void setup_ui(void)
{
    g_engine_fake.resolve = f_resolve;
    g_engine_fake.spawn_id = f_spawn_id;
    g_engine_fake.slots = f_slots;
    g_engine_fake.slot_spawn_id = f_slot_spawn_id;
    g_engine_fake.kind = f_kind;
    g_engine_fake.local_player = f_player;
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "ent", t_ent);
    sh_script_api_set_engine(&g_engine_fake);
    sh_script_api_install(NULL, 0, NULL);
    sh_script_handles_set_resolver(f_resolve);
    sh_script_hud_register();
}

static int finish_ui(void)
{
    if (sh_script_status(SALT) == SH_SCRIPT_STOPPED) {
        printf("Unexpected Lua stop: %s\n", stop_now());
        CHECK(0);
    }
    sh_script_map_end();
    CHECK(sh_script_bytes_in_use() == 0);
    return g_fail;
}

#ifndef SH_UI_FIXTURE_ONLY
static int f_hud_kind(void *ent) { return ent == &g_own ? SH_SCRIPT_KIND_PLAYER : SH_SCRIPT_KIND_AI; }
static int g_hud_available = 1;

static int f_hud_text(void *ent, const char *name, int slot, const char *text, const float rgba[4])
{
    char line[256];
    CHECK(ent == local);
    if (ent != &g_own || !g_hud_available) return 0;
    if (text[0]) sprintf_s(line, sizeof line, "show %s %d '%s' %g,%g,%g,%g;", name, slot, text,
                           rgba[0], rgba[1], rgba[2], rgba[3]);
    else sprintf_s(line, sizeof line, "hide %s;", name);
    strcat_s(g_events, sizeof g_events, line);
    return 1;
}

static void test_hud_text(void)
{
    g_engine_fake.kind = f_hud_kind;
    g_engine_fake.hud_text = f_hud_text;
    sh_script_api_set_engine(&g_engine_fake);
    run("api = 1\n"
        "print('placed', ui.show_text(ent(0), 'bottom', 'First', nil, 8))\n"
        "print('updated', ui.show_text(ent(0), 'bottom', 'Second', {0.2, 0.5, 1}, 1))\n"
        "print('stays', ui.show_text(ent(0), 'top right', 'Right'))\n"
        "ui.show_text(ent(0), 'top left', 'Short', nil, 5)\n"
        "print('cleared', ui.show_text(ent(0), 'top left', ''))\n");
    CHECK(has(log_now(), "placed\ttrue") && has(log_now(), "updated\ttrue") && has(log_now(), "stays\ttrue"));
    CHECK(has(g_events, "show smp_" SALT "_text_2 2 'Second' 0.2,0.5,1,1;"));
    CHECK(has(log_now(), "cleared\ttrue") && has(g_events, "hide smp_" SALT "_text_0;"));
    g_events[0] = 0;
    sh_script_tick(10, 0.1);
    CHECK(has(g_events, "hide smp_" SALT "_text_2;"));
    CHECK(!strstr(g_events, "_text_1"));
    g_events[0] = 0;
    sh_script_map_end();
    CHECK(has(g_events, "hide smp_" SALT "_text_1;"));
    CHECK(!strstr(g_events, "_text_2"));
    g_hud_available = 0;
    run("api = 1\nprint('occupied', ui.show_text(ent(0), 'bottom', 'First'))\n");
    CHECK(has(log_now(), "occupied\tfalse") && !g_events[0]);
    sh_script_map_end();
    CHECK(!g_events[0]);
    g_hud_available = 1;
    refused("api = 1\nui.show_text(ent(1), 'bottom', 'Hello')\n", "needs a player as its first value");
    g_engine_fake.kind = f_kind;
    sh_script_api_set_engine(&g_engine_fake);
    sh_script_set_realm(SH_API_REALM_CLIENT);
    run("api=1\nassert(not ui.show_text(ent(1),'bottom','remote'))\n"
        "assert(ui.show_text(ent(0),'bottom','brief',nil,1))");
    CHECK(sh_script_status(SALT) != SH_SCRIPT_STOPPED);
    local = g_other;
    sh_script_tick(7.0, .016);
    CHECK(!strstr(g_events, "hide "));
    local = g_own;
    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);
}


static int loads, restores;

static void *load_font(void *list, const char *family, int make_default, int quiet)
{
    CHECK(list == &loads && make_default == 1 && quiet == 0);
    CHECK(!strcmp(family,"tt supermolot bold") || !strcmp(family,"tt supermolot") ||
          !strcmp(family,"eurostileconreg"));
    ++loads;
    return (void *)family;
}

static void restore(void *hud)
{
    CHECK(hud == g_own + SH_HUD_PLAYER_HUD_OFF);
    ++restores;
}

static void test_stock_restore(void)
{
    unsigned char *hud = g_own + SH_HUD_PLAYER_HUD_OFF;
    uint32_t *el = &UI_FIELD(hud, SH_HUD_PLAYER_ELEMENTS_OFF, uint32_t);
    uint32_t *sp = &UI_FIELD(hud, SH_HUD_PLAYER_SPECIAL_OFF, uint32_t);
    const char *body = "api=1\nassert(ui.set_stock_mask({hide_mask=9,show_mask=2,special_hide=4,special_show=8}))";
    run(body);
    *el = 1; *sp = 4;
    sh_script_hud_test_update(hud, restore, 0);
    sh_script_hud_test_update(hud, restore, 0);
    CHECK(*el == 2 && *sp == 8);
    *el |= 16;
    sh_script_hud_clear_owner(SALT);
    CHECK(restores == 1 && *el == 17 && *sp == 4);
    sh_script_hud_reset();
    CHECK(restores == 1);
    run(body);
    *el = 9; *sp = 4;
    sh_script_hud_test_update(hud, restore, 0);
    sh_script_hud_test_update(hud, restore, 1);
    CHECK(restores == 2 && *el == 9 && *sp == 4);
    sh_script_hud_test_update(hud, restore, 0);
    sh_script_hud_reset();
    CHECK(restores == 3 && *el == 9 && *sp == 4);
    run(body);
    *el = 9;
    sh_script_hud_test_update(hud, restore, 0);
    local = NULL;
    sh_script_hud_clear_owner(SALT);
    CHECK(*el == 2 && restores == 3);
    local = g_own;
    sh_script_hud_test_update(hud, restore, 0);
    CHECK(*el == 9 && restores == 4);
    run(body);
    sh_script_hud_test_update(hud, restore, 0);
    local = g_other;
    sh_script_hud_reset();
    CHECK(!UI_FIELD(g_other + SH_HUD_PLAYER_HUD_OFF, SH_HUD_PLAYER_ELEMENTS_OFF, uint32_t));
    CHECK(restores == 4);
    local = g_own;
    for (int i = 0; i < 5; ++i) {
        run(body);
        *el = 9;
        sh_script_hud_test_update(hud, restore, 0);
        CHECK(*el == 2);
        sh_script_hud_test_world(i == 0, i == 1 ? 2 : 3, i == 2, i != 3, i != 4);
        sh_script_hud_clear_owner(SALT);
        CHECK(*el == 2 && restores == 4);
        *el = 32;
        sh_script_hud_test_world(0, 3, 0, 1, 1);
        sh_script_hud_test_update(hud, restore, 1);
        CHECK(*el == 32 && restores == 4);
        sh_script_hud_reset();
    }
    /* Spawn-intro state 4 (0x00021520) transitioning to active gameplay state 0xd (0x1d0b37ff)
     * must not clobber the gameplay mask when a spawn-applied HUD theme later resets. */
    run("api=1\nassert(ui.set_stock_mask({hide_mask=0x04ca3dff}))");
    UI_FIELD(hud, SH_HUD_PLAYER_APPLIED_STATE_OFF, int32_t) = 4;
    *el = 0x00021520u;
    sh_script_hud_test_update(hud, restore, 0);
    CHECK(*el == 0u);
    UI_FIELD(hud, SH_HUD_PLAYER_APPLIED_STATE_OFF, int32_t) = 0xd;
    *el = 0x1d0b37ffu;
    sh_script_hud_test_update(hud, restore, 0);
    CHECK(*el == 0x19010200u);
    sh_script_hud_clear_owner(SALT);
    CHECK(*el == 0x1d0b37ffu && restores == 5);
    UI_FIELD(hud, SH_HUD_PLAYER_APPLIED_STATE_OFF, int32_t) = 0;
    sh_script_hud_reset();
}

/* Stock choices also run on a map with zero mod scripts. */
static void test_builtin_hud(void)
{
    sh_player_hud_config cfg = {{{"minimal","dot","default"}},"",0};
    sh_hud_op ops[3] = {0};
    uint32_t hide, show, sp_hide, sp_show;
    sh_script_hud_set_screen_size(1280,720);
    sh_script_hud_test_config(&cfg);
    sh_script_hud_tick();
    sh_script_hud_stock_masks(&hide,&show,&sp_hide,&sp_show);
    CHECK((hide & 8) && !(hide & 3));
    CHECK(sh_script_hud_copy_ops(ops,3)==1 && ops[0].kind==SH_HUD_OP_RECT &&
          ops[0].x==638 && ops[0].y==358);
    const char *keys[] = {"cross","circle","chevron","mods/aiming00/crosshairs/ring","hidden"};
    const int counts[] = {2,1,2,1,0};
    const int kinds[] = {SH_HUD_OP_RECT,SH_HUD_OP_CIRCLE,SH_HUD_OP_LINE,SH_HUD_OP_IMAGE,0};
    for (int i = 0; i < 5; i++) {
        strcpy_s(cfg.keys.value[HUD_CROSS],SH_HUD_KEY_CAP,keys[i]);
        cfg.material = "mods/aiming00/mark";
        cfg.size = 48;
        sh_script_hud_tick();
        CHECK(sh_script_hud_copy_ops(ops,3)==counts[i]);
        if (counts[i]) CHECK(ops[0].kind==kinds[i]);
        if (i==3) CHECK(!strcmp(ops[0].text,cfg.material) && ops[0].w==48 && ops[0].x==616);
    }
    strcpy_s(cfg.keys.value[HUD_THEME],SH_HUD_KEY_CAP,"hidden");
    sh_script_hud_tick();
    sh_script_hud_stock_masks(&hide,&show,&sp_hide,&sp_show);
    CHECK(hide==0x7fffffff && sp_hide==0x7ff);
    sh_script_hud_test_config(NULL);
    sh_script_hud_tick();
    sh_script_hud_stock_masks(&hide,&show,&sp_hide,&sp_show);
    CHECK(!hide && !sp_hide);
    sh_script_hud_reset();
}

static void test_snapshot(void)
{
    static sh_hud_state state;
    run("api = 1\nassert(ui.hud_state()==nil)\n"
        "assert(ui.hud_material('Icons/Test')=='mods/uitest01/icons/test')\n"
        "assert(ui.hud_material(native('_white'))=='_white')\n"
        "assert(not pcall(ui.hud_material,'../bad') and not pcall(ui.hud_material,{}))\n"
        "local n=0; on.hud_event('hits',function(ev) n=n+1;assert(ev.kind=='damage_taken' and ev.ouch) end)\n"
        "on.hud_collect('x',function(salt,p) assert(p({abc=42})) end)\n"
        "on.hud_paint('check',function(h) local s=ui.hud_state(); if not s then return end\n"
        "assert(n==2 and s.vitals.health==77 and #s.vitals.damage_indicators==2)\n"
        "s.vitals.health=0;assert(ui.hud_state().vitals.health==77 and h.layers[1].abc==42);print('sampled') end)");
    state.time_ms = 100;
    state.vitals.health = 77;
    sh_script_hud_set_test_state(&state);
    sh_hud_event hit = {"damage_taken"};
    hit.damage.ouch = 1;
    sh_script_hud_push_test_event(&hit);
    sh_script_hud_push_test_event(&hit);
    sh_script_tick(5.1, .016);
    CHECK(has(log_now(), "sampled"));
    CHECK(sh_hud_current() != NULL);
    local = NULL;
    CHECK(!sh_hud_current());
    local = g_own;
    sh_script_map_end();
}

/* Check even the branches that usually have no rows in a solo match. */
static void test_snapshot_shape(void)
{
    static sh_hud_state state;
    state.vitals.n_powerups = 1;
    state.vitals.powerups[0].icon[0] = 'x';
    state.vitals.equipment.decl[0] = 'x';
    state.vitals.equipment.name[0] = 'x';
    state.vitals.equipment.icon[0] = 'x';
    state.vitals.equipment.quick_icon[0] = 'x';
    state.vitals.hazards.active_type[0] = 'x';
    state.vitals.n_damage_indicators = 1;
    state.stock_weapon.decl[0] = 'x';
    state.stock_weapon.title[0] = 'x';
    state.stock_weapon.icon[0] = 'x';
    state.stock_weapon.mod_decl[0] = 'x';
    state.stock_weapon.mod_name[0] = 'x';
    state.stock_weapon.mod_icon[0] = 'x';
    state.stock_weapon.n_slots = 1;
    state.stock_weapon.slots[0].decl[0] = 'x';
    state.stock_weapon.slots[0].icon[0] = 'x';
    state.stock_weapon.wheel.hovered_decl[0] = 'x';
    state.stock_weapon.wheel.n_wedges = 1;
    state.stock_weapon.wheel.wedges[0].decl[0] = 'x';
    state.stock_weapon.wheel.wedges[0].icon[0] = 'x';
    state.stock_weapon.ammo_pools.n_list = 1;
    state.stock_weapon.ammo_pools.list[0].label[0] = 'x';
    state.match.state[0] = 'x';
    state.match.corners.top_left.has_numeric = 1;
    state.match.corners.top_right.has_numeric = 1;
    state.match.corners.bottom.has_numeric = 1;
    state.match.countdown.kind[0] = 'x';
    state.objectives.n_items = 1;
    state.objectives.items[0].icon_material[0] = 'x';
    state.objectives.items[0].has_current = 1;
    state.objectives.items[0].has_goal = 1;
    state.objectives.items[0].has_remaining_ms = 1;
    state.objectives.items[0].formatted_value[0] = 'x';
    state.objectives.n_subs = 1;
    state.n_pois = 1;
    state.pois[0].icon_material[0] = 'x';
    state.pois[0].has_occluded = 1;
    state.comms.n_speakers = 1;
    state.comms.speakers[0].emblem[0] = 'x';
    state.comms.speakers[0].sound[0] = 'x';
    state.comms.speakers[0].subtitle[0] = 'x';
    state.comms.voice_comm.speaker[0] = 'x';
    state.comms.voice_comm.sound[0] = 'x';
    state.comms.codex_banner.image[0] = 'x';
    state.comms.n_ticker = 1;
    state.comms.n_pickups = 1;
    state.comms.pickups[0].item_decl[0] = 'x';
    state.comms.pickups[0].icon[0] = 'x';
    state.comms.n_kills = 1;
    run("api=1\n"
        "local function check(t,kind,names)\n"
        "  for k in names:gmatch('%S+') do assert(type(t[k])==kind,k) end\n"
        "end\n"
        "on.hud_paint('shape',function() local s=ui.hud_state(); if not s then return end\n"
        "check(s.vitals.powerups[1],'string','decl name icon')\n"
        "check(s.vitals.powerups[1],'boolean','is_powerup indefinite paused')\n"
        "check(s.vitals.powerups[1],'number','remaining_ms duration_ms fraction')\n"
        "check(s.vitals.keys.cards,'number','red green blue yellow gray')\n"
        "check(s.vitals.keys.skulls,'number','red green blue yellow gray')\n"
        "check(s.vitals.keys.security,'boolean','blue red yellow automap show')\n"
        "check(s.vitals.keys,'number','classic_flags')\n"
        "check(s.vitals.equipment,'boolean','available ready')\n"
        "check(s.vitals.equipment,'string','decl name icon quick_icon')\n"
        "check(s.vitals.equipment,'number','charges max_charges progress')\n"
        "check(s.vitals.hazards.channels.fire,'number','warning damage')\n"
        "check(s.vitals.hazards.channels.radiation,'number','warning damage')\n"
        "check(s.vitals.hazards.channels.lava,'number','warning damage')\n"
        "check(s.vitals.hazards.channels.bio,'number','warning damage')\n"
        "check(s.vitals.hazards.channels.xenon,'number','warning damage')\n"
        "check(s.vitals.hazards,'boolean','active')\n"
        "check(s.vitals.hazards,'string','active_type')\n"
        "check(s.vitals.hazards,'number','warning damage')\n"
        "check(s.vitals.damage_indicators[1],'number','seq hp_loss armor_loss yaw_deg age_ms alpha')\n"
        "check(s.vitals.damage_indicators[1],'boolean','ouch blocked self_damage has_yaw')\n"
        "check(s.vitals.hit_confirm,'boolean','active critical weakspot headshot')\n"
        "check(s.vitals.hit_confirm,'number','age_ms alpha')\n"
        "check(s.vitals,'number','health max_health armor max_armor stamina jump_count max_jumps glide_frac invulnerable_ms attack_held_s')\n"
        "check(s.vitals,'boolean','alive sprinting stamina_recharging jumping gliding invulnerable god_mode infinite_health')\n"
        "check(s.stock_weapon.slots[1],'number','slot count')\n"
        "check(s.stock_weapon.slots[1],'string','decl icon')\n"
        "check(s.stock_weapon.slots[1],'boolean','uses_ammo low empty owned equipped')\n"
        "check(s.stock_weapon.wheel.wedges[1],'number','index ammo')\n"
        "check(s.stock_weapon.wheel.wedges[1],'string','decl icon')\n"
        "check(s.stock_weapon.wheel.wedges[1],'boolean','owned active selected')\n"
        "check(s.stock_weapon.wheel,'boolean','open')\n"
        "check(s.stock_weapon.wheel,'number','page hovered_index')\n"
        "check(s.stock_weapon.wheel,'string','hovered_decl')\n"
        "check(s.stock_weapon.ammo_pools.bullets,'number','count max')\n"
        "check(s.stock_weapon.ammo_pools.bullets,'boolean','owned')\n"
        "check(s.stock_weapon.ammo_pools.shells,'number','count max')\n"
        "check(s.stock_weapon.ammo_pools.shells,'boolean','owned')\n"
        "check(s.stock_weapon.ammo_pools.rockets,'number','count max')\n"
        "check(s.stock_weapon.ammo_pools.rockets,'boolean','owned')\n"
        "check(s.stock_weapon.ammo_pools.cells,'number','count max')\n"
        "check(s.stock_weapon.ammo_pools.cells,'boolean','owned')\n"
        "check(s.stock_weapon.ammo_pools.bfg,'number','count max')\n"
        "check(s.stock_weapon.ammo_pools.bfg,'boolean','owned')\n"
        "check(s.stock_weapon.ammo_pools.fuel,'number','count max')\n"
        "check(s.stock_weapon.ammo_pools.fuel,'boolean','owned')\n"
        "check(s.stock_weapon.ammo_pools.list[1],'string','decl label')\n"
        "check(s.stock_weapon.ammo_pools.list[1],'number','count max')\n"
        "check(s.stock_weapon,'string','decl title icon mod_decl mod_name mod_icon')\n"
        "check(s.stock_weapon,'number','count max zoom spread lock_frac heat cooling_frac charge_frac gauge_count gauge_max special_mask')\n"
        "check(s.stock_weapon,'boolean','low uses_ammo insufficient empty no_reserve infinite reloading hostile_target lock_target')\n"
        "check(s.match.corners.top_left,'boolean','active')\n"
        "check(s.match.corners.top_left,'number','kind numeric')\n"
        "check(s.match.corners.top_left,'string','kind_name label value')\n"
        "check(s.match.corners.top_left,'table','color')\n"
        "check(s.match.corners.top_right,'boolean','active')\n"
        "check(s.match.corners.top_right,'number','kind numeric')\n"
        "check(s.match.corners.top_right,'string','kind_name label value')\n"
        "check(s.match.corners.top_right,'table','color')\n"
        "check(s.match.corners.bottom,'boolean','active')\n"
        "check(s.match.corners.bottom,'number','kind numeric')\n"
        "check(s.match.corners.bottom,'string','kind_name label value')\n"
        "check(s.match.corners.bottom,'table','color')\n"
        "check(s.match.countdown,'boolean','active')\n"
        "check(s.match.countdown,'string','kind')\n"
        "check(s.match.countdown,'number','remaining_ms')\n"
        "check(s.match,'string','state')\n"
        "check(s.match,'number','play_time_ms par_time_ms')\n"
        "check(s.match,'boolean','waiting over_par')\n"
        "check(s.objectives.items[1],'number','id icon progress current goal remaining_ms')\n"
        "check(s.objectives.items[1],'string','mode text sub_text icon_material formatted_value')\n"
        "check(s.objectives.items[1],'table','color')\n"
        "check(s.objectives.items[1],'boolean','has_bar center_bar')\n"
        "check(s.objectives.main,'boolean','active')\n"
        "check(s.objectives.main,'number','id sub_count')\n"
        "check(s.objectives.main,'string','title sub_text')\n"
        "check(s.objectives.subs[1],'number','id current goal progress')\n"
        "check(s.objectives.subs[1],'string','text')\n"
        "check(s.objectives.subs[1],'boolean','completed')\n"
        "check(s.objectives.capture,'boolean','active contested')\n"
        "check(s.objectives.capture,'number','progress owner_team capturing_team')\n"
        "check(s.pois[1],'number','id x y z icon distance_m alpha')\n"
        "check(s.pois[1],'string','icon_material label')\n"
        "check(s.pois[1],'table','color')\n"
        "check(s.pois[1],'boolean','show_distance show_offscreen visible_only show_compass occluded')\n"
        "check(s.comms.speakers[1],'number','entity_index elapsed_ms')\n"
        "check(s.comms.speakers[1],'string','kind label emblem sound subtitle')\n"
        "check(s.comms.speakers[1],'boolean','is_global')\n"
        "check(s.comms.voice_comm,'boolean','active')\n"
        "check(s.comms.voice_comm,'string','speaker sound')\n"
        "check(s.comms.voice_comm,'number','face')\n"
        "check(s.comms.popup,'boolean','active')\n"
        "check(s.comms.popup,'string','message')\n"
        "check(s.comms.popup,'number','elapsed_ms remaining_ms duration_ms')\n"
        "check(s.comms.transmission,'boolean','active incoming_intro encrypted')\n"
        "check(s.comms.transmission,'string','speaker face_name message decryption_mode')\n"
        "check(s.comms.transmission,'number','face elapsed_ms remaining_ms duration_ms')\n"
        "check(s.comms.codex_banner,'boolean','active modal_open')\n"
        "check(s.comms.codex_banner,'string','header title subtitle image')\n"
        "check(s.comms.codex_banner,'number','remaining_ms')\n"
        "check(s.comms.callout,'boolean','active')\n"
        "check(s.comms.callout,'string','header subheader text')\n"
        "check(s.comms.callout,'table','color')\n"
        "check(s.comms.callout,'number','remaining_ms')\n"
        "check(s.comms.ticker[1],'string','text')\n"
        "check(s.comms.ticker[1],'number','remaining_ms')\n"
        "check(s.comms.ticker[1],'boolean','self')\n"
        "check(s.comms.pickups[1],'string','text item_decl icon')\n"
        "check(s.comms.pickups[1],'number','amount age_ms')\n"
        "check(s.comms.kills[1],'string','victim')\n"
        "check(s.comms.kills[1],'number','points xp age_ms')\n"
        "check(s,'number','frame time_ms')\n"
        "check(s,'table','active_hud')\n"
        "print('all branches') end)");
    sh_script_hud_set_test_state(&state);
    sh_script_tick(5.1, .016);
    if (sh_script_status(SALT) == SH_SCRIPT_STOPPED) printf("%s\n",stop_now());
    CHECK(has(log_now(), "all branches"));
    sh_script_map_end();
}

static void test_impulses(void)
{
    static sh_hud_state state;
    static const sh_hud_event events[] = {
        {.kind="damage_taken", .damage={.seq=42,.hp_loss=21,.has_yaw=1,.yaw_deg=-45}},
        {.kind="hit_confirmed", .decl="gun",.flash_ms=200,.hit={.headshot=1}},
        {.kind="kill_feed", .kill={.victim="imp",.points=50,.xp=3}},
        {.kind="pickup", .is_weapon=1,.pickup={.amount=2,.item_decl="rifle"}},
        {.kind="weapon_pickup", .pickup={.item_decl="rifle",.icon="gun"}},
        {.kind="notification", .type_mask=256,.pickup={.text="key"}},
        {.kind="speaker_start", .speaker={.entity_index=12,.kind="vega",.sound="intro"}},
        {.kind="speaker_stop", .speaker={.entity_index=12,.kind="vega",.sound="intro"}},
        {.kind="popup_message", .popup={.active=1,.message="go",.duration_ms=400}},
        {.kind="transmission", .transmission={.active=1,.face_name="vega",.encrypted=1,.duration_ms=600}},
        {.kind="codex_notify", .show_type=2,.codex={.active=1,.header="page",.remaining_ms=800}},
        {.kind="callout", .callout={.active=1,.header="zone",.color={1,.5f,0,1},.remaining_ms=700}}
    };
    run("api=1\n"
        "local n=0; local order={'damage_taken','hit_confirmed','kill_feed','pickup','weapon_pickup',"
        "'notification','speaker_start','speaker_stop','popup_message','transmission','codex_notify','callout'}\n"
        "on.hud_event('all',function(e) n=n+1; assert(e.kind==order[n] and e.time_ms==0)\n"
        "if n==1 then assert(e.seq==42 and e.hp_loss==21 and e.yaw_deg==-45)\n"
        "elseif n==2 then assert(e.headshot and e.decl=='gun')\n"
        "elseif n==3 then assert(e.points==50 and e.victim=='imp' and e.xp==3)\n"
        "elseif n==4 then assert(e.amount==2 and e.is_weapon)\n"
        "elseif n==5 then assert(e.icon=='gun' and e.item_decl=='rifle')\n"
        "elseif n==6 then assert(e.type_mask==256 and e.text=='key')\n"
        "elseif n<=8 then assert(e.kind_name=='vega' and e.sound=='intro')\n"
        "elseif n==9 then assert(e.message=='go' and e.duration_ms==400)\n"
        "elseif n==10 then assert(e.encrypted and e.face_name=='vega')\n"
        "elseif n==11 then assert(e.header=='page' and e.show_type==2)\n"
        "else assert(e.header=='zone' and e.color[2]==.5) end end)\n"
        "on.hud_paint('after',function() local s=ui.hud_state(); if not s then return end\n"
        "local c=s.comms; assert(n==12 and c.codex_banner.modal_open and #c.speakers==0)\n"
        "if s.time_ms==100 then assert(c.popup.remaining_ms==300 and c.transmission.remaining_ms==500"
        " and #c.kills==1 and #c.pickups==1 and s.vitals.hit_confirm.headshot and s.vitals.hit_confirm.alpha==.5)\n"
        "else assert(not c.popup.active and #c.kills==0 and not s.vitals.hit_confirm.active); print('expired') end end)");
    state.time_ms=100;
    state.comms.codex_banner.modal_open=1;
    sh_script_hud_set_test_state(&state);
    for (int i=0; i<_countof(events); ++i) sh_script_hud_push_test_event(&events[i]);
    sh_script_tick(5.1,.016);
    state.time_ms=5000;
    sh_script_hud_set_test_state(&state);
    sh_script_tick(5.2,.016);
    CHECK(has(log_now(),"expired"));
    sh_script_map_end();
}

static int hud_origin(void *ent, float xyz[3])
{
    xyz[0]=xyz[2]=0;
    xyz[1]=ent==g_other ? 10.f : 0;
    return 1;
}

static void test_hit_and_ring(void)
{
    static sh_hud_state state;
    sh_hud_hit_scope first={0}, child={0}, block={0};
    run("api=1\nlocal n=0; on.hud_event('hit',function(e) n=n+1\n"
        "if n==1 then assert(e.self_damage and e.hp_loss==5 and not e.has_yaw)\n"
        "elseif n==2 then assert(e.ouch and e.hp_loss==20 and e.armor_loss==4 and e.yaw_deg==90)\n"
        "else assert(e.blocked); print('nested damage') end end)");
    g_engine_fake.origin=hud_origin;
    sh_script_api_set_engine(&g_engine_fake);
    UI_FIELD(g_own,0x27658,float)=1;
    UI_FIELD(g_own,0x43bd4,float)=100;
    UI_FIELD(g_own,0x43c20,float)=10;
    UI_FIELD(g_other,0x43bd4,float)=95;
    sh_hud_hit_begin(&block,g_other,g_own,NULL);
    UI_FIELD(g_other,0x43bd4,float)=85;
    sh_hud_hit_end(&block,g_other,1);
    sh_hud_hit_begin(&first,g_own,g_other,NULL);
    sh_hud_hit_begin(&child,g_own,g_own,NULL);
    UI_FIELD(g_own,0x43bd4,float)=95;
    sh_hud_hit_end(&child,g_own,1);
    UI_FIELD(g_own,0x43bd4,float)=75;
    UI_FIELD(g_own,0x43c20,float)=6;
    sh_hud_hit_end(&first,g_own,1);
    sh_hud_hit_begin(&block,g_own,NULL,NULL);
    sh_hud_hit_end(&block,g_own,1);
    sh_script_hud_set_test_state(&state);
    sh_script_tick(5.1,.016);
    g_engine_fake.origin=NULL;
    sh_script_api_set_engine(&g_engine_fake);
    CHECK(has(log_now(),"nested damage"));
    long epoch=sh_hud_generation();
    run("api=1\nlocal n=0; on.hud_event('ring',function(e) n=n+1; assert(n+4==e.amount) end)\n"
        "on.hud_paint('drain',function() if ui.hud_state() then assert(n==256); print('drained') end end)");
    sh_script_hud_set_test_state(&state);
    sh_hud_event e={.kind="notification"};
    for (int i=1;i<=260;i++) {
        e.pickup.amount=i;
        sh_script_hud_push_test_event(&e);
    }
    e.pickup.amount=-1;
    sh_hud_enqueue(&e,ID_OWN,epoch);
    sh_script_tick(5.1,.016);
    sh_script_tick(5.2,.016);
    CHECK(has(log_now(),"drained"));
    sh_script_map_end();
}

static void test_minimal_snapshot(void)
{
    static sh_hud_state state;
    sh_player_hud_config cfg = {{{"minimal","default","default"}},"",0};
    sh_hud_op ops[2];
    uint32_t hide;
    sh_script_hud_test_config(&cfg);
    state.vitals.health=76;
    state.vitals.armor=30;
    state.stock_weapon.uses_ammo=1;
    state.stock_weapon.count=16;
    sh_script_hud_set_test_state(&state);
    sh_script_hud_tick();
    sh_script_hud_stock_masks(&hide,NULL,NULL,NULL);
    CHECK((hide&3)==3 && !(hide&(8|0x8000|0x80000)) && (hide&0x100));
    CHECK(sh_script_hud_copy_ops(ops,2)==2 && !strcmp(ops[0].text,"76  30") && !strcmp(ops[1].text,"16"));
    sh_script_hud_set_test_state(NULL);
    sh_script_hud_tick();
    sh_script_hud_stock_masks(&hide,NULL,NULL,NULL);
    CHECK(!(hide&3) && !sh_script_hud_op_count());
    sh_script_hud_test_config(NULL);
    sh_script_hud_reset();
}

static void test_cross_mod(void)
{
    static sh_hud_state state;
    sh_script_mod_desc mods[] = {{.salt=SALT,.name="Visor"}, {.salt="weap0001",.name="Weapon"}};
    sh_player_hud_config cfg = {{{"mods/" SALT "/player_huds/visor","default","default"}},"",0};
    sh_hud_op ops[4];
    sh_script_map_end();
    sh_script_hud_test_config(&cfg);
    strcpy_s(g_text,sizeof g_text,
        "api=1\nlocal kit=require('sdk.hud'); assert(kit==require('hud'))\n"
        "kit.register_theme('visor',{slots={weapon=function(c,s)\n"
        "assert(s.weapon.clip==8 and s.weapon.is_custom and #s.abilities==1)\n"
        "c:image(0,0,12,12,s.weapon.icon); c:image(12,0,12,12,s.abilities[1].icon) end}})");
    g_second =
        "api=1\nlocal kit=require('hud')\n"
        "kit.publish_weapon({['weapon/rifle']={}}, {sync=false,state=function()\n"
        "return {mode='magazine',clip=8,clip_size=20,icon='materials/hud/Thompson_icon'} end})\n"
        "kit.register_ability('chain',function() return {icon='spear',ready=true} end)";
    sh_script_map_start(mods,2,&g_src,3,5.0);
    sh_script_api_frame();
    sh_script_tick(5,.016);
    strcpy_s(state.stock_weapon.decl,sizeof state.stock_weapon.decl,"mods/weap0001/weapon/rifle");
    sh_script_hud_set_screen_size(1280,720);
    sh_script_hud_set_test_state(&state);
    sh_script_tick(5.1,.016);
    for (int i=0;i<2;i++) if (sh_script_status(mods[i].salt)==SH_SCRIPT_STOPPED) {
        HOS(g_stop,sh_script_stop_line_dup(mods[i].salt));
        printf("HUD %s: %s\n",mods[i].name,g_stop);
        CHECK(0);
    }
    CHECK(sh_script_hud_copy_ops(ops,4)>=2 && ops[0].kind==SH_HUD_OP_IMAGE &&
          !strcmp(ops[0].text,"mods/weap0001/materials/hud/thompson_icon") &&
          !strcmp(ops[1].text,"mods/weap0001/spear"));
    sh_script_map_end();
    sh_script_hud_test_config(NULL);
    g_second=NULL;
}

static void test_custom_hud(void)
{
    sh_font_glyph glyphs[] = {{65,0,0,1,1,6,10,0,2,7},{233,0,0,1,1,5,10,0,2,6}};
    sh_font_pair kern = { ((uint64_t)65 << 32) | 233, -1 };
    sh_custom_font font = {"mods/" SALT "/fonts/pixel","atlas",16,12,4,glyphs,&kern,2,1};
    sh_script_hud_register_test_custom_font(&font);
    sh_player_hud_config cfg = {{{"mods/other123/player_huds/visor","default","mods/" SALT "/fonts/pixel"}},"",0};
    sh_script_hud_test_config(&cfg);
    run("api=1\n"
        "assert(ui.active_player_hud().theme=='visor' and ui.player_hud().theme_salt=='other123')\n"
        "assert(ui.player_hud().font=='pixel' and ui.player_hud().font_key=='mods/uitest01/fonts/pixel')\n"
        "on.player_hud_changed('watch',function(c) print('change '..c.font) end)\n"
        "local w,h=ui.measure_text('A\\xc3\\xa9\\nA',{font='other',tracking=2,scale=2}); assert(w==32 and h==64)\n"
        "assert(ui.measure_text('A',{font='pixel',allow_override=false})==7)\n"
        "assert(ui.measure_text('A',{font='mods/uitest01/fonts/pixel',allow_override=false})==7)\n"
        "assert(ui.measure_text('A',{font='missing',allow_override=false})==8)\n"
        "on.hud_paint('plates',function(hud)\n"
        " local p={1,0,10,0,9,6,0,6}\n"
        " assert(hud.quad(p) and hud.quad(p,nil,{material='plate',uv={0.25,0.5,1,1}}))\n"
        " assert(hud.quad(p,nil,{material=native('_white'),uv={0,0,1,0,1,1,0,0.75}}))\n"
        " assert(not pcall(hud.quad,{1}) and not pcall(hud.quad,p,nil,{uv={1}}))\n"
        " assert(not pcall(hud.quad,p,nil,{typo=1}) and not pcall(hud.quad,p,nil,{material='../x'}))\n"
        " assert(not pcall(hud.text,0,0,'A',{shadow='bad'}))\n"
        " assert(hud.text(10,20,'A',{shear_x=0.5,shear_y=-0.25,tracking=1,shadow=true}))\n"
        " assert(hud.text(0,0,'A',{shadow={x=4,y=-2,color={1,0,0,0.5}}})) end)");
    if (sh_script_status(SALT) == SH_SCRIPT_STOPPED) printf("HUD: %s\n",stop_now());
    CHECK(has(log_now(),"change pixel"));
    sh_hud_op ops[10] = {0};
    CHECK(sh_script_hud_copy_ops(ops,10) == 7);
    CHECK(ops[0].kind == SH_HUD_OP_QUAD && !*ops[0].text && ops[0].quad[2][0] == 9);
    CHECK(!strcmp(ops[1].text,"mods/" SALT "/plate") && ops[1].quad[3][2] == 0.25f);
    CHECK(!strcmp(ops[2].text,"_white") && ops[2].quad[3][3] == 0.75f);
    CHECK(ops[3].x == 11.5f && ops[3].y == 21.5f && ops[3].rgba[3] == 0.65f);
    CHECK(ops[4].custom == &font && ops[4].tracking == 1 && ops[4].x == 10);
    CHECK(ops[5].x == 4 && ops[5].y == -2 && ops[5].rgba[3] == 0.5f && ops[5].rgba[0] == 1);
    float q[4][4];
    sh_script_hud_test_glyph(ops+4,10,32,10,22,8,10,q);
    CHECK(q[0][0]==15 && q[0][1]==22 && q[2][0]==18 && q[2][1]==30);
    sh_script_hud_test_config(NULL);
    sh_script_tick(5.1,0.1);
    CHECK(has(log_now(),"change default"));
    sh_script_hud_register_test_custom_font(NULL);
    sh_script_map_end();
}

static void test_default_hud_invariant(void)
{
    static sh_hud_state state;
    sh_script_mod_desc mods[] = {{.salt=SALT,.name="WarlordHud"}, {.salt="weap0001",.name="Gameplay"}};
    sh_player_hud_config themed_cfg = {{{"mods/" SALT "/player_huds/warlord","default","default"}},"",0};
    sh_hud_op ops[8];
    uint32_t hide = 0;
    float d_hp = 0, d_frac = 0, d_timer = 0, eq_prog = 0;
    int d_visor = 0, eq_ready = 0;
    char d_title[128] = {0}, eq_icon[256] = {0};

    sh_script_map_end();
    sh_script_hud_test_config(NULL); /* Default HUD (no Player HUD logic node) */
    sh_script_hud_test_native_visor(1);
    strcpy_s(g_text, sizeof g_text,
        "api=1\nlocal kit=require('hud')\n"
        "kit.register_theme('warlord',{slots={\n"
        " vitals=function(c,s) if s.demon then c:rect(0,0,100,20,{1,0,0,1}); c:image(0,20,16,16,s.demon.icon) end end,\n"
        " abilities=function(c,s) if s.equipment then c:image(20,20,16,16,s.equipment.icon) end end,\n"
        " crosshair=function(c) c:line(635,360,645,360,2,{1,1,1,1}) end\n"
        "}})\n");
    g_second =
        "api=1\nlocal kit=require('hud')\n"
        "kit.publish_demon('marauder',{sync=false,title='Marauder',icon='icons/marauder',state=function()\n"
        " return {health=450,health_max=600,armor=100,armor_max=200,timer_remaining=30,timer_duration=45,\n"
        "  abilities={{id='axe',label='AXE WAVE',icon='icons/axe',ready=true,progress=1}}}\n"
        "end})\n"
        "kit.publish_equipment('belch',{sync=false,label='FLAME BELCH',icon='icons/belch',slot='shoulder',state=function()\n"
        " return {charges=0,max_charges=1,progress=0.4,ready=false}\n"
        "end})\n";
    sh_script_map_start(mods, 2, &g_src, 3, 5.0);
    sh_script_api_frame();
    sh_script_tick(5.0, 0.016);
    memset(&state, 0, sizeof state);
    state.time_ms = 5100;
    state.vitals.health = 100;
    state.vitals.alive = 1;
    strcpy_s(state.stock_weapon.decl, sizeof state.stock_weapon.decl, "weapon/player/shotgun");
    sh_script_hud_set_screen_size(1280, 720);
    sh_script_hud_set_test_state(&state);
    sh_script_tick(5.1, 0.016);
    for (int i = 0; i < 2; i++) if (sh_script_status(mods[i].salt) == SH_SCRIPT_STOPPED) {
        HOS(g_stop, sh_script_stop_line_dup(mods[i].salt));
        printf("Default HUD invariant %s: %s\n", mods[i].name, g_stop);
        CHECK(0);
    }
    /* Default HUD invariant: zero queued 2D ops, zero suppressed stock masks, native drivers active. */
    sh_script_hud_stock_masks(&hide, NULL, NULL, NULL);
    CHECK(sh_script_hud_op_count() == 0 && hide == 0);
    CHECK(sh_script_hud_test_native_demon_state(&d_hp, &d_frac, &d_timer, &d_visor, d_title, sizeof d_title) == 1);
    CHECK(d_hp == 450.0f && fabsf(d_frac - 0.75f) < 1e-4f && fabsf(d_timer - 30.0f) < 1e-4f && d_visor == 1);
    CHECK(strstr(d_title, "Marauder") != NULL && strstr(d_title, "AXE WAVE") != NULL);
    CHECK(sh_script_hud_test_native_equipment_state(&eq_prog, &eq_ready, eq_icon, sizeof eq_icon) == 1);
    CHECK(fabsf(eq_prog - 0.4f) < 1e-4f && eq_ready == 0 && !strcmp(eq_icon, "mods/weap0001/icons/belch"));

    /* Player HUD node selects 'warlord' theme: native overrides release, custom theme renders imported art. */
    sh_script_hud_test_config(&themed_cfg);
    sh_script_tick(5.2, 0.016);
    sh_script_hud_stock_masks(&hide, NULL, NULL, NULL);
    CHECK(sh_script_hud_test_native_demon_state(NULL, NULL, NULL, NULL, NULL, 0) == 0);
    CHECK(sh_script_hud_test_native_equipment_state(NULL, NULL, NULL, 0) == 0);
    CHECK((hide & (1u | 8u | 0x4000u)) == (1u | 8u | 0x4000u));
    CHECK(sh_script_hud_copy_ops(ops, 8) >= 4);

    /* Switching back to Default HUD immediately clears 2D ops & stock masks and resumes native 3D drivers. */
    sh_script_hud_test_config(NULL);
    sh_script_tick(5.3, 0.016);
    sh_script_hud_stock_masks(&hide, NULL, NULL, NULL);
    CHECK(sh_script_hud_op_count() == 0 && hide == 0);
    CHECK(sh_script_hud_test_native_demon_state(NULL, NULL, NULL, NULL, NULL, 0) == 1);
    CHECK(sh_script_hud_test_native_equipment_state(NULL, NULL, NULL, 0) == 1);

    sh_script_map_end();
    CHECK(sh_script_hud_test_native_demon_state(NULL, NULL, NULL, NULL, NULL, 0) == 0);
    CHECK(sh_script_hud_test_native_equipment_state(NULL, NULL, NULL, 0) == 0);
    sh_script_hud_test_native_visor(0);
    sh_script_hud_set_test_state(NULL);
    g_second = NULL;
}

int main(void)
{
    setup_ui();
    test_hud_text();
    test_stock_restore();
    run("api=1\n"
        "local kit=require('hud')\n"
        "assert(kit.suppress('panel',{'ammo','reticle'}))\n"
        "assert(kit.suppress('weapon',{'WEAPONINFO','crosshair'}))\n"
        "kit.unsuppress('panel'); assert(ui.stock_mask()==10)\n"
        "kit.unsuppress('weapon','ammo'); assert(ui.stock_mask()==8)\n"
        "kit.unsuppress('weapon'); assert(ui.stock_mask()==0)\n"
        "print('claims released')\n");
    CHECK(has(log_now(), "claims released"));
    sh_script_hud_test_font(&loads, load_font);
    test_builtin_hud();
    test_snapshot();
    test_snapshot_shape();
    test_impulses();
    test_cross_mod();
    test_default_hud_invariant();
    test_hit_and_ring();
    test_minimal_snapshot();
    test_custom_hud();
    refused("api=1\nui.measure_text('x',2,true)", "options");
    refused("api=1\nui.set_native_demon_hud({bad_opt=1})", "bad_opt");
    refused("api=1\nui.set_native_equipment_hud({bad_opt=1})", "bad_opt");
    refused("api=1\nui.set_native_prompt_hud({bad_opt=1})", "bad_opt");
    refused("api=1\nui.queue_native_transmission({bad_opt=1})", "bad_opt");
    refused("api=1\nui.queue_native_transmission({text='Hi',face='badface'})", "face");
    refused("api=1\nui.queue_native_transmission({text='Hi',duration=0.05})", "duration");
    refused("api=1\nui.set_native_demon_hud({icon='../bad'})", "usable name");
    refused("api=1\nui.set_native_equipment_hud({icon='../bad'})", "usable name");
    run("api=1\n"
        "assert(show_text==nil and ui.set_stock_mask({hide_mask=1}) and ui.stock_mask()==1)\n"
        "assert(ui.hide_widget('reticle') and ui.stock_mask()==9 and not ui.hide_widget('bad'))\n"
        "assert(ui.set_cursor(true) and select(3,ui.cursor()))\n"
        "local w,h=ui.measure_text('ABC',{scale=2,font='tt_supermolot_bold'}); assert(w>0 and h>0)\n"
        "assert(ui.world_to_screen({1,0,0})==nil)\n"
        "assert(not ui.set_native_weapon_hud({title='PPSh-41',primary_text='71 / 355',bar_pct=100}) and ui.set_native_weapon_hud(nil))\n"
        "assert(not ui.set_native_demon_hud({health=600,max_health=600,title='Marauder',primary_text='READY'}) and ui.set_native_demon_hud(nil))\n"
        "assert(not ui.set_native_equipment_hud({label='Flame Belch',progress=0.5,ready=false}) and ui.set_native_equipment_hud(nil))\n"
        "assert(not ui.set_native_prompt_hud({text='Activate Relay',bind_text='[E]',progress=0.5}) and ui.set_native_prompt_hud(nil))\n"
        "assert(not ui.queue_native_transmission({speaker='VEGA',text='Booting',duration=2.0}))\n"
        "on.hud_paint('draw',function(hud)\n"
        " assert(hud.rect(1,2,3,4) and hud.outline(1,2,3,4,1))\n"
        " assert(hud.bar(1,2,3,4,0.5) and hud.image(1,2,3,4,'pic'))\n"
        " assert(hud.image_rot(1,2,3,4,45,'pic') and hud.line(0,1,2,3,1))\n"
        " assert(hud.circle(10,10,6,{filled=true,segments=12}) and hud.arc(10,10,8,0,90,{thickness=2}))\n"
        " assert(hud.text(1,2,'OK',{scale=2,color={1,0,0,1},align='center',font='korataki_rg'}))\n"
        " assert(not hud.text(0,0,'') and not pcall(hud.text,0,0,'x',{invalid=true}))\n"
        " saved=hud; print('paint ok') end)\n"
        "after(0.05,function() if saved then assert(not saved.rect(1,1,1,1)) end end)");
    sh_script_tick(5.1, 0.1);
    CHECK(has(log_now(), "paint ok") && loads >= 2);
    sh_hud_op ops[64];
    int count = sh_script_hud_copy_ops(ops, 64);
    CHECK(count >= 9);
    if (count) {
        sh_hud_op *last = &ops[count - 1];
        CHECK(last->align == 2 && last->scale == 2 && last->font && !strcmp(last->font,"tt supermolot bold"));
    }
    sh_script_hud_test_native_visor(1);
    run("api=1\n"
        "assert(ui.set_native_weapon_hud({title='PPSh-41',primary_text='71 / 355',bar_pct=100,icon='icons/ppsh'}))\n"
        "assert(ui.set_native_weapon_hud(nil))\n"
        "assert(ui.set_native_demon_hud({health=500,max_health=600,armor=100,max_armor=200,timer_remaining=12,timer_duration=45,meter=0.8,title='Marauder',primary_text='READY',bar_pct=100,show_visor=true,icon='icons/marauder'}))\n"
        "assert(ui.set_native_equipment_hud({label='Flame Belch',progress=0.75,charges=0,max_charges=1,ready=false,icon='icons/belch'}))\n"
        "assert(ui.set_native_prompt_hud({text='Open Armory',bind_text='[E]',progress=0.6}))\n"
        "assert(ui.queue_native_transmission({speaker='VEGA',text='Demonic presence unsafe.',duration=3.5}))\n");
    {
        char p_txt[128] = {0}, p_bind[32] = {0}, t_spk[64] = {0}, t_txt[128] = {0};
        float p_prog = -1.0f, t_dur = 0.0f;
        int t_face = -1;
        CHECK(sh_script_hud_test_native_prompt_state(p_txt, sizeof p_txt, p_bind, sizeof p_bind, &p_prog) == 1);
        CHECK(!strcmp(p_txt, "Open Armory") && !strcmp(p_bind, "[E]") && fabsf(p_prog - 0.6f) < 1e-4f);
        CHECK(sh_script_hud_test_native_transmission_state(t_spk, sizeof t_spk, t_txt, sizeof t_txt, &t_face, &t_dur) >= 1);
        CHECK(!strcmp(t_spk, "VEGA") && !strcmp(t_txt, "Demonic presence unsafe.") && t_face == 2 && fabsf(t_dur - 3.5f) < 1e-4f);
    }
    CHECK(sh_script_hud_test_native_demon_state(NULL, NULL, NULL, NULL, NULL, 0) == 1);
    CHECK(sh_script_hud_test_native_equipment_state(NULL, NULL, NULL, 0) == 1);
    sh_script_hud_clear_owner("other_mod");
    CHECK(sh_script_hud_test_native_demon_state(NULL, NULL, NULL, NULL, NULL, 0) == 1);
    CHECK(sh_script_hud_test_native_equipment_state(NULL, NULL, NULL, 0) == 1);
    CHECK(sh_script_hud_test_native_prompt_state(NULL, 0, NULL, 0, NULL) == 1);
    sh_script_hud_clear_owner(SALT);
    CHECK(sh_script_hud_test_native_demon_state(NULL, NULL, NULL, NULL, NULL, 0) == 0);
    CHECK(sh_script_hud_test_native_equipment_state(NULL, NULL, NULL, 0) == 0);
    CHECK(sh_script_hud_test_native_prompt_state(NULL, 0, NULL, 0, NULL) == 0);
    run("api=1\n"
        "assert(ui.set_native_demon_hud({health=600,max_health=600}) and ui.set_native_demon_hud(nil))\n"
        "assert(ui.set_native_equipment_hud({label='Belch',progress=1,ready=true}) and ui.set_native_equipment_hud(nil))\n"
        "assert(ui.set_native_prompt_hud({text='Use'}) and ui.set_native_prompt_hud(nil))\n");
    sh_script_hud_test_native_visor(0);
    int result = finish_ui();
    CHECK(!sh_script_hud_cursor_enabled());
    return result || g_fail;
}
#endif
