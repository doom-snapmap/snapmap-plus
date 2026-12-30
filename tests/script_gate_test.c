/* script_gate_test.c -- the engine side of the mod-script gates (script_hooks.c and the serving provider of
 * script_source.c, built without SH_SCRIPT_PURE) against a faked engine: main-thread id, load screen, editor
 * singleton and frame prologue are test memory, the hook layer and serving index are stand-ins, the runtime is real.
 * A map with no mods or only unscripted mods does nothing and prepares no frame hook; a scripted mod's Play gate
 * prepares its scripts and installs the frame hook once, the next map gate ends them, and a plain map then does nothing. */
#undef SH_SCRIPT_PURE
#include "../src/backend/script/script_hooks.c"
#include "../src/backend/script/script_source.c"

int sh_skin_install(const uint8_t *base) { (void)base; return 1; }
static int skin_active, skin_frames, net_drains, net_resets, cancel_selection;
int sh_skin_running(void) { return skin_active; }
void sh_skin_frame(void)
{
    if (!skin_active) return;
    skin_frames++;
    if (cancel_selection) {
        sh_script_hooks_map_cancel(1);
        cancel_selection = skin_active;
    }
}
void sh_skin_map_end(void) { skin_active = 0; }
void sh_script_net_drain(void) { net_drains++; }
void sh_script_net_reset(void) { net_resets++; }
int sh_player_hud_running(void) { return 0; }
void sh_player_hud_frame(void) {}
void sh_player_hud_map_end(void) {}
void sh_player_hud_install(void) {}
void sh_script_hud_tick(void) {}
static int target_cvars_active, target_cvars_ends, target_cmd_clears;
void sh_cmd_map_target_clear(void) { target_cmd_clears++; }
int sh_script_game_target_cvars_running(void) { return target_cvars_active; }
void sh_script_game_map_cvars_end(void) { target_cvars_active = 0; target_cvars_ends++; }
static int hud_depth, hud_hits;
void sh_hud_hit_begin(sh_hud_hit_scope *h, void *p, void *a, void *i)
{ (void)h; (void)p; (void)a; (void)i; hud_depth++; }
void sh_hud_hit_end(sh_hud_hit_scope *h, void *p, int ok)
{ (void)h; (void)p; hud_depth--; hud_hits += ok; }

/* The gate fixture links the script runtime without the weapon bindings. */
uint64_t sh_weapon_damage_begin(void *parms, const void *trace)
{
    (void)parms; (void)trace;
    return 0;
}
void sh_weapon_damage_fields(lua_State *L, uint64_t key) { (void)L; (void)key; }
void sh_weapon_damage_end(uint64_t key) { (void)key; }

int sh_modserve_each_bundle_extra(sh_modserve_extra_fn callback, void *context)
{
    (void)callback;
    (void)context;
    return 0;
}

static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

/* ---- log ----------------------------------------------------------------- */

static char g_logbuf[16384];
void backend_log(const char *message)
{
    size_t n = strlen(g_logbuf);
    _snprintf_s(g_logbuf + n, sizeof g_logbuf - n, _TRUNCATE, "%s\n", message ? message : "");
}
static int log_has(const char *s) { return strstr(g_logbuf, s) != NULL; }

static int g_console, g_hud, g_hidden, g_ready, g_joiner;
static int scripts_off(void) { return 0; }
static unsigned char client_role(void *gm) { (void)gm; return (unsigned char)g_joiner; }
void *sh_script_api_local_player(void) { return g_ready ? &g_ready : NULL; }
void sh_printf(const char *fmt, ...)
{
    va_list ap;
    char message[256];
    va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    CHECK(strstr(message, "Mod scripts are off") && strstr(message, "host's mod scripts"));
    g_console++;
}
int sh_script_hud_text(void *player, const char *name, int slot, const char *text, const float rgba[4])
{
    if (!player) return 0;
    CHECK(slot == 2 && !strcmp(name, "snapmapPlusScriptsOff"));
    if (*text) { CHECK(rgba && strstr(text, "Mod scripts are off")); g_hud++; }
    else g_hidden++;
    return 1;
}

/* ---- the hook layer -------------------------------------------------------- */

static int g_prepared, g_committed;
static uint8_t g_tramp[64];
void *hook_prepare(void *target, void *detour, size_t stolen)
{ (void)target; (void)detour; (void)stolen; g_prepared++; return g_tramp; }
void *hook_prepare_rip_load(void *target, void *detour, size_t stolen, size_t load_offset)
{ (void)target; (void)detour; (void)stolen; (void)load_offset; g_prepared++; return g_tramp; }
int hook_commit(void *trampoline) { (void)trampoline; g_committed++; return B2_PATCH_OK; }
int hook_unpatch(void *trampoline) { (void)trampoline; return 1; }
int hook_is_installed(void *trampoline) { return trampoline == g_tramp && g_committed > 0; }
const char *hook_last_failure(void) { return ""; }
sig_status sh_sig_resolve_id(const uint8_t *module_base, sh_sig_id id, sig_result *out)
{ (void)module_base; (void)id; memset(out, 0, sizeof *out); out->status = SIG_NOT_FOUND; return SIG_NOT_FOUND; }
const char *sh_sig_name(sh_sig_id id) { (void)id; return "(stub)"; }
uintptr_t glb_resolve(const uint8_t *base, const char *name, glb_status *status)
{ (void)base; (void)name; if (status) *status = GLB_UNKNOWN_NAME; return 0; }
void sh_feature_off(const char *feature, const char *why) { (void)feature; (void)why; }
int sh_rtti_build(const uint8_t *image, uintptr_t pointer_base) { (void)image; (void)pointer_base; return 0; }
const void *const *sh_rtti_vtable(const char *cls) { (void)cls; return NULL; }
int sh_site_patch_vslot(sh_site_patch *p, const char *cls, unsigned slot, int subtree, const char *const *except,
                        void *trampoline)
{ (void)p; (void)cls; (void)slot; (void)subtree; (void)except; (void)trampoline; return 0; }
void sh_site_patch_restore(sh_site_patch *p) { (void)p; }
void *sh_site_patch_original(const sh_site_patch *p, const void *object) { (void)p; (void)object; return NULL; }

/* ---- the rest of the engine side the gates never reach -------------------- */

static uint8_t *g_test_game;
void *sh_entity_gamemgr(void) { return g_test_game; }
int sh_companions_def_chain(void *entity, const char **names, int cap) { (void)entity; (void)names; (void)cap; return 0; }
const char *sh_script_ai_behavior(void *entity) { (void)entity; return NULL; }
char *sh_modserve_enemy_behavior(const char *salt, const char *entitydef) { (void)salt; (void)entitydef; return NULL; }
int sh_companions_spawn_ready(void) { return 0; }
void sh_companions_set_spawn_subscriber(sh_spawn_subscriber_fn fn, sh_spawn_wanted_fn wanted) { (void)fn; (void)wanted; }
int sh_load_screen_stop_add_map_end(sh_map_end_fn fn) { (void)fn; return 1; }
int sh_script_api_install(const sig_result *results, size_t count, const uint8_t *module_base)
{ (void)results; (void)count; (void)module_base; return 0; }
int sh_script_combat_install(const sig_result *results, size_t count, const uint8_t *module_base)
{ (void)results; (void)count; (void)module_base; return 0; }
void sh_script_api_body_set_gravity(sh_body_gravity_fn fn) { (void)fn; }
void sh_script_body_af_started(void *figure) { (void)figure; }
void sh_script_api_frame(void) {}
int sh_script_combat_parse_collision(const uint8_t *collision, sh_proj_collision_info *out)
{ (void)collision; if (out) memset(out, 0, sizeof *out); return 0; }
int sh_script_combat_post_proj_impact(sh_script_handle projectile, const char *decl, sh_script_handle owner,
                                      sh_script_handle victim, const sh_proj_collision_info *col)
{ (void)projectile; (void)decl; (void)owner; (void)victim; (void)col; return 0; }
int sh_script_api_now_ms(int *ms) { if (ms) *ms = 0; return 0; }
const sh_script_engine *sh_script_api_engine(void) { return NULL; }
static void *test_player;
int sh_script_api_kind(void *entity)
{
    return entity && entity == test_player ? SH_SCRIPT_KIND_PLAYER : SH_SCRIPT_KIND_GONE;
}
int sh_script_combat_ragdolls_pending(void) { return 0; }
int sh_script_combat_ragdoll_armed(sh_script_handle owner, int arm)
{ (void)owner; (void)arm; return 0; }
int sh_script_combat_ragdoll_hit(sh_script_handle owner, int result, int on_host)
{ (void)owner; (void)result; (void)on_host; return 0; }
const char *sh_script_combat_pain_name(int reaction) { (void)reaction; return ""; }
static int player_launch_slot;
static sh_script_handle player_launch_owner;
int sh_script_combat_launched(uint32_t id, int *mod, sh_script_handle *owner)
{ (void)id; (void)mod; (void)owner; return 0; }
sh_script_handle sh_script_combat_launch(uint32_t id, sh_script_handle owner, int mod)
{
    player_launch_slot = mod;
    player_launch_owner = owner;
    return handle_for_id(id);
}
int sh_script_combat_launch_from(sh_script_handle owner, void *actor, void *projectile, int *mod, float origin[3], float axis[9])
{ (void)owner; (void)actor; (void)projectile; (void)mod; (void)origin; (void)axis; return 0; }
void sh_script_combat_note_hit(sh_script_handle victim, const char *decl, sh_script_handle attacker, float damage)
{ (void)victim; (void)decl; (void)attacker; (void)damage; }
int sh_script_combat_resolve_ai_shot_trace(void *victim, void *ignore_ent, const float point[3], int have_from,
                                           const float dir_or_from[3], const void *parms, uint8_t out_trace[0x80])
{ (void)victim; (void)ignore_ent; (void)point; (void)have_from; (void)dir_or_from; (void)parms; (void)out_trace; return 0; }
const char *sh_script_reflect_class_of(const void *obj) { (void)obj; return NULL; }
int sh_script_reflect_is_a(const char *cls, const char *ancestor) { (void)cls; (void)ancestor; return 0; }
int sh_script_combat_last_hit(sh_script_handle victim, char **decl, sh_script_handle *attacker)
{ (void)victim; if (decl) *decl = NULL; if (attacker) *attacker = 0; return 0; }
int sh_script_combat_first_death(sh_script_handle victim) { (void)victim; return 0; }
static int g_combat_resets;
void sh_script_combat_reset(void) { g_combat_resets++; }
static int g_destructible_resets;
void sh_ai_destructible_reset(void) { g_destructible_resets++; }

static int health_part_size(void *ctx, const char *name, uint32_t *size)
{
    (void)ctx;
    if (strcmp(name, "Part")) return 0;
    *size = 16;
    return 1;
}
const sh_rf_host *sh_script_reflect_host(void)
{
    static const sh_rf_host host = {NULL, health_part_size};
    return &host;
}
int sh_rf_find_field(const sh_rf_host *h, const char *cls, const char *name, sh_rf_field *out)
{
    static const sh_rf_field fields[] = {
        {"Health", "", "playerHealth", 24, 40}, {"Part", "[2]", "components", 0, 32}, {"float", "", "cur", 8, 4}
    };
    const char *const owners[] = {"idPlayer", "Health", "Part"};
    (void)h;
    for (int i = 0; i < 3; i++) {
        if (!strcmp(cls, owners[i]) && !strcmp(name, fields[i].name)) { *out = fields[i]; return 1; }
    }
    return 0;
}

/* ---- the serving index: one map's mods ------------------------------------ */

#define SALT "gatemod1"
#define HASH "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define PIN "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
static const char k_script[] = "api = 1\non.think(\"gate/thing\", function(self, dt) end)\n"
                              "on.enemy('gate/thing').hit('gate/thing', function() end)\n"
                              "local landing,after,blocked=0,0,0\n"
                              "on.before_damage('player',function(v,hit)\n"
                              " if hit.fall then assert(hit.fall.height==96 and hit.fall.velocity.z==-350); blocked=blocked+1; return false end\n"
                              " if hit.scale==7 then assert(landing==1); return false end\n"
                              " if hit.scale==8 then return false end\n"
                              " if hit.scale==9 then return {scale=3} end end)\n"
                              "on.after_damage('player',function(v,hit)\n"
                              " after=after+1; if hit.scale==2 then assert(hit.health==-30 and hit.killed and hit.dealt==90) end end)\n"
                              "on.player_land('player',function(v,x) landing=landing+1; assert(landing==1 and blocked==1 and after==4)\n"
                              " assert(x.velocity.z==-350 and x.height==96) end)\n"
                              "on.kill('player',function(v,hit) end)\n"
                              "on.weapon_projectile('player',function(p,q,decl) end)\n";
static int g_map_mods;      /* rows of the open map: 0 or 1 */
static int g_map_scripts;   /* the mod's scripts: 0 or 1 */
static int g_pinned;

int sh_modserve_scope_hashes(char (*out)[SH_MODSERVE_HASH_HEX + 1], int cap)
{
    if (out && cap >= 1 && g_map_mods) strcpy_s(out[0], SH_MODSERVE_HASH_HEX + 1, g_pinned ? PIN : HASH);
    return g_map_mods;
}
void sh_modserve_each_bundle(sh_modserve_bundle_fn fn, void *context)
{
    if (g_map_mods) fn(context, SALT, HASH, 1, NULL, 1, 0);
    if (g_pinned) fn(context, SALT, PIN, 1, NULL, 1, 1);
}
int sh_modserve_script_files(const char *salt, sh_modserve_script_fn fn, void *context)
{
    if (!g_map_scripts || _stricmp(salt, SALT)) return 0;
    if (fn) fn(context, "main.lua", "mods/" SALT "/scripts/main.lua", sizeof k_script - 1, "sum", g_pinned ? PIN : HASH);
    return 1;
}
/* A local row's folder that is here but cannot be used (modserve.h): none here. */
int sh_modserve_salt_installed(const char *salt) { (void)salt; return 0; }
int sh_modserve_refusal_version(void) { return 0; }
int sh_modserve_root_lacks(const char *salt, const char *name) { (void)salt; (void)name; return 0; }
char *sh_modserve_bundle_name(const char *hash)
{
    return _strdup(!strcmp(hash, PIN) ? "Published Gate Mod" : "Gate Mod");
}
int sh_modserve_open(const char *request, unsigned char **bytes, size_t *length)
{
    (void)request;
    *bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, sizeof k_script - 1);
    memcpy(*bytes, k_script, sizeof k_script - 1);
    *length = sizeof k_script - 1;
    return 1;
}
int sh_modserve_open_disk(const char *request, unsigned char **bytes, size_t *length)
{
    return sh_modserve_open(request, bytes, length);
}
void sh_mb_sha256_hex(const void *data, size_t len, char out[SH_MB_HASH_HEX + 1])
{ (void)data; (void)len; strcpy_s(out, SH_MB_HASH_HEX + 1, "sum"); }

/* ---- the faked engine ------------------------------------------------------ */

static uint32_t g_main_id;
static const uint8_t *g_no_thread;        /* the load screen draws nothing */
static uint8_t g_editor_bytes[0x40];
static uint8_t g_tick_bytes[SH_SCRIPT_TICK_STOLEN];

static void fake_install(void)
{
    g_main_id = GetCurrentThreadId();
    memcpy(g_tick_bytes, k_script_tick_prologue, sizeof g_tick_bytes);
    g_tick_target = g_tick_bytes;
    g_main_tid = &g_main_id;
    g_load_screen = (const uint8_t *)&g_no_thread;
    g_editor = g_editor_bytes;
    sh_script_source_install(NULL);
    g_resolved = 1;
}

/* One gate; a fault is a failure of the gate, not of the test. */
static int gate(int which)
{
    __try { sh_script_hooks_gate(which); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return 1;
}

static void map(int mods, int scripts)
{
    g_map_mods = mods;
    g_map_scripts = scripts;
    g_logbuf[0] = 0;
}

static void native_damage_notice(void *player, uint32_t attacker, float amount)
{
    (void)player; (void)attacker; (void)amount;
}

static float native_player_hit(void *player, void *inflictor, void *attacker, void *parms, float scale,
                              const float *dir, void *hit)
{
    uint8_t *p = player;
    (void)inflictor; (void)parms; (void)dir; (void)hit;
    if (scale == 0) return 0;
    *(float *)(p + g_player_armor) -= 10;
    if (scale == 2) *(float *)(p + g_player_health) -= 80;
    on_damage_detour(player, spawn_id_of(attacker), 100);
    return scale == 2 ? 90.0f : 10.0f;
}

static float native_demon_hit(void *player, void *inflictor, void *attacker, void *parms, float scale,
                              const float *dir, void *hit)
{
    (void)player; (void)inflictor; (void)attacker; (void)parms; (void)dir; (void)hit;
    return scale;
}

static int land_calls, deaths;
static void native_landing(void *player, const float *origin, const float *velocity)
{
    uint8_t *p = player;
    (void)origin;
    if (++land_calls != 2) return;
    p[0x14d98] = p[0x16990] = 1;
    CHECK(player_damage_detour(player, NULL, NULL, NULL, 1, velocity, NULL) == 0);
}

static void native_death(void *player, void *inflictor, void *attacker, void *parms, uint64_t detail)
{
    (void)player; (void)inflictor; (void)attacker; (void)parms;
    CHECK(detail == 42);
    deaths++;
}

static void forwarded_player_death(void *player, void *inflictor, void *attacker, void *parms, uint64_t detail)
{
    (void)player;
    player_killed_detour(test_player, inflictor, attacker, parms, detail);
}

static int launch_calls;
static void native_launch(void *shot, void *owner, const float *origin, const float *axis, void *decl,
                          uint64_t a6, uint64_t a7, uint64_t a8)
{
    (void)owner; (void)origin; (void)axis; (void)a6; (void)a7; (void)a8;
    ++launch_calls;
    *(void **)((uint8_t *)shot + SH_COMBAT_PROJ_DECL) = decl;
}

static void test_player_launch(int slot, void *player)
{
    uint8_t shot[SH_COMBAT_PROJ_DECL + sizeof(void *)] = {0}, decl[32] = {0};
    sh_script_event ev;
    uint8_t foreign[64] = {0};
    const char *other[] = { "mods/foreign1/projectile" };
    int other_slot = sh_script_hooks_mod_add("foreign1", "Other");
    *(int *)(shot + SH_SCRIPT_ENT_NUMBER) = 2;
    *(int *)(foreign + SH_SCRIPT_ENT_NUMBER) = 3;
    g_ch[CH_LAUNCH].tramp = native_launch;
    player_launch_slot = -1;
    CHECK(other_slot >= 0 && !sh_script_hook_subscribed(SH_SCRIPT_HOOK_WEAPON_PROJECTILE, other_slot));
    *(const char **)(decl + SH_COMBAT_DECL_NAME) = "projectile/stock";
    launch_detour(shot, player, NULL, NULL, decl, 0, 0, 0);
    *(const char **)(decl + SH_COMBAT_DECL_NAME) = "mods/foreign1/rocket";
    launch_detour(shot, player, NULL, NULL, decl, 0, 0, 0);
    *(const char **)(decl + SH_COMBAT_DECL_NAME) = "mods/" SALT "/bullets/rocket";
    launch_detour(shot, foreign, NULL, NULL, decl, 0, 0, 0);
    sh_script_set_realm(SH_API_REALM_CLIENT);
    launch_detour(shot, player, NULL, NULL, decl, 0, 0, 0);
    sh_script_set_realm(SH_API_REALM_SERVER);
    CHECK(player_launch_slot == -1 && !sh_script_queue_pending(slot) && !sh_script_queue_pending(other_slot));
    launch_detour(shot, player, NULL, NULL, decl, 0, 0, 0);
    CHECK(launch_calls == 5 && player_launch_slot == slot && player_launch_owner == handle_for(player));
    CHECK(sh_script_handle_mod(player_launch_owner) == SH_SCRIPT_HANDLE_FOREIGN);
    CHECK(sh_script_queue_pending(slot) == 1 && !sh_script_queue_pending(other_slot));
    if (sh_script_queue_drain(slot, &ev, 1) == 1) {
        CHECK(ev.kind == SH_SCRIPT_EV_WEAPON_PROJECTILE && ev.self == player_launch_owner);
        CHECK(ev.other == handle_for(shot) && !strcmp(ev.text, "bullets/rocket"));
        sh_script_event_release(&ev);
    } else CHECK(0);
    CHECK(sh_script_hooks_record(302, other, 1, NULL));
    player_launch_slot = -1;
    launch_detour(shot, player, NULL, NULL, decl, 0, 0, 0);
    CHECK(launch_calls == 6 && player_launch_slot == -1 && !sh_script_queue_pending(slot));
}

static void test_player_hit(void)
{
    static uint8_t player[0x17000];
    uint8_t actor[64] = {0}, projectile[64] = {0};
    float incoming[] = { 0, 0, -350 };
    sh_script_event kills[3];
    uint8_t parms[SH_COMBAT_PARMS_DECL + sizeof(void *)] = {0}, decl[32] = {0};
    float direction[] = {1,0,0};
    const char *chain[] = {"mods/" SALT "/gate/thing"};
    int slot = sh_script_hooks_mod_find(SALT);
    sh_script_handle owner;
    sh_script_event ev;
    g_test_game = calloc(1, SH_SCRIPT_GAME_SPAWN_IDS + 4 * sizeof(uint32_t));
    CHECK(g_test_game != NULL);
    if (!g_test_game) return;
    *(uint32_t *)(g_test_game + SH_SCRIPT_GAME_SPAWN_IDS) = 300;
    *(uint32_t *)(g_test_game + SH_SCRIPT_GAME_SPAWN_IDS + 4) = 301;
    *(uint32_t *)(g_test_game + SH_SCRIPT_GAME_SPAWN_IDS + 8) = 302;
    *(uint32_t *)(g_test_game + SH_SCRIPT_GAME_SPAWN_IDS + 12) = 303;
    *(int *)(actor + SH_SCRIPT_ENT_NUMBER) = 1;
    *(int *)(projectile + SH_SCRIPT_ENT_NUMBER) = 2;
    *(const char **)(decl + SH_COMBAT_DECL_NAME) = "mods/" SALT "/fireball";
    *(void **)(parms + SH_COMBAT_PARMS_DECL) = decl;
    CHECK(player_vitals_layout() && g_player_health == 32 && g_player_armor == 48);
    *(float *)(player + g_player_health) = 50;
    *(float *)(player + g_player_armor) = 30;
    sh_script_tick(1, .1);
    owner = sh_script_hooks_record(301, chain, 1, NULL);
    CHECK(slot >= 0 && owner);
    test_player = player;
    g_ch[CH_PLAYER_DAMAGE].tramp = native_player_hit;
    g_ch[CH_ON_DAMAGE].tramp = native_damage_notice;
    player_damage_detour(player, projectile, actor, parms, 0, direction, NULL);
    CHECK(sh_script_queue_drain(slot, &ev, 1) == 0);
    player_damage_detour(player, projectile, actor, parms, 1, direction, NULL);
    if (sh_script_queue_drain(slot, &ev, 1) == 1) {
        CHECK(ev.kind == SH_SCRIPT_EV_HIT && ev.self == owner && ev.amount == 10);
        CHECK(ev.other == handle_for(player) && ev.third == handle_for(projectile));
        CHECK(!strcmp(ev.text, "fireball") && (ev.flags & SH_SCRIPT_EVF_VEC) && ev.vec[0] == 1);
        sh_script_event_release(&ev);
    } else CHECK(0);
    player_damage_detour(player, projectile, actor, parms, 2, direction, NULL);
    if (sh_script_queue_drain(slot, &ev, 1) == 1) {
        CHECK(ev.amount == 60); /* 50 health and 10 armor */
        sh_script_event_release(&ev);
    } else CHECK(0);
    player_damage_detour(player, projectile, projectile, parms, 1, direction, NULL);
    CHECK(sh_script_queue_drain(slot, &ev, 1) == 0);
    /* The demon slot shares the filter. Its component layout is different. */
    g_ch[CH_DEMON_DAMAGE].tramp = native_demon_hit;
    CHECK(demon_damage_detour(actor, NULL, NULL, parms, 8, direction, NULL) == 0);
    CHECK(demon_damage_detour(actor, NULL, NULL, parms, 9, direction, NULL) == 3);

    /* One airborne step, contact with a cancelled fall hit, then an ordinary grounded step. */
    g_ch[CH_LANDING].tramp = native_landing;
    *(float *)(player + 0x14d90) = 100;
    *(float *)(player + 0x14e58 + SH_PHYS_ORIGIN_OFF + 8) = 20;
    for (int i = 0; i < 3; ++i) landing_detour(player, direction, incoming);
    CHECK(land_calls == 3 && !t_fall && *(float *)(player + g_player_armor) == 0);
    CHECK(demon_damage_detour(actor, NULL, NULL, parms, 7, direction, NULL) == 0);

    /* Forwarding through the human implementation queues one death. A later human death still counts. */
    g_ch[CH_PLAYER_DEATH].tramp = native_death;
    g_ch[CH_DEMON_DEATH].tramp = forwarded_player_death;
    *(int *)(parms + SH_COMBAT_PARMS_TYPES) = 16;
    demon_killed_detour(actor, projectile, player, parms, 42);
    player_killed_detour(player, projectile, actor, parms, 42);
    CHECK(deaths == 2 && !t_forwarded_death);
    int n = sh_script_queue_drain(slot, kills, 3);
    CHECK(n == 2);
    for (int i = 0; i < n; ++i) {
        CHECK(kills[i].kind == SH_SCRIPT_EV_KILL && kills[i].extra[0] == 16);
        CHECK(kills[i].self == handle_for(i ? player : actor) && kills[i].other == handle_for(i ? actor : player));
        CHECK(kills[i].third == handle_for(projectile) && kills[i].text && strstr(kills[i].text, "fireball"));
        sh_script_event_release(kills + i);
    }
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    test_player_launch(slot, player);
    test_player = NULL;
    free(g_test_game);
    g_test_game = NULL;
}

int main(void)
{
    fake_install();

    /* A plain map is the first map of the session: nothing has been logged. */
    CHECK(g_log_last == NULL);
    map(0, 0);
    CHECK(gate(SH_SCRIPT_GATE_MAP_LOAD));
    CHECK(gate(SH_SCRIPT_GATE_PLAY));
    CHECK(!sh_script_hooks_open() && !g_prepared && !g_committed && !g_routing);
    CHECK(!log_has("SCRIPTS") && !log_has("Mod scripts"));
    CHECK(gate(SH_SCRIPT_GATE_MAP_LOAD));   /* and the next map */

    /* A map whose mod has no scripts. */
    map(1, 0);
    CHECK(gate(SH_SCRIPT_GATE_MAP_LOAD));
    CHECK(gate(SH_SCRIPT_GATE_PLAY));
    CHECK(!sh_script_hooks_open() && !g_prepared && !g_routing);
    CHECK(!log_has("SCRIPTS") && !log_has("Mod scripts"));

    /* A map with a scripted mod: prepared at Play, the frame hook installed once. */
    map(1, 1);
    {
        sh_script_mod_desc source;
        g_pinned = 1;
        CHECK(sh_script_source_map_mods(&source, 1) == 1 && !strcmp(source.name, "Published Gate Mod"));
        g_pinned = 0;
        CHECK(sh_script_source_map_mods(&source, 1) == 1 && !strcmp(source.name, "Gate Mod"));
    }
    CHECK(gate(SH_SCRIPT_GATE_MAP_LOAD));
    CHECK(!sh_script_hooks_open() && !g_prepared);
    CHECK(gate(SH_SCRIPT_GATE_PLAY));
    CHECK(sh_script_hooks_open() && g_prepared == 1 && g_committed == 1 && g_routing);
    test_player_hit();
    CHECK(hud_hits && hud_depth == 0);
    CHECK(log_has("SCRIPTS: 1 mod(s) with scripts prepared at the Play build"));
    CHECK(gate(SH_SCRIPT_GATE_PLAY));        /* a second Play reuses the hook */
    CHECK(sh_script_hooks_open() && g_prepared == 1);
    /* The same line at the next map is said again: each map's log is whole. The map's destructibles are
     * forgotten with it (the next map's scripts name their own). */
    g_logbuf[0] = 0;
    {
        int dbefore = g_destructible_resets;
        CHECK(gate(SH_SCRIPT_GATE_MAP_LOAD));
        CHECK(g_destructible_resets > dbefore);
    }
    CHECK(!sh_script_hooks_open() && !g_routing);
    CHECK(gate(SH_SCRIPT_GATE_PLAY));
    CHECK(log_has("SCRIPTS: 1 mod(s) with scripts prepared at the Play build"));

    /* A plain map after it: the scripts end and nothing opens. */
    map(0, 0);
    CHECK(gate(SH_SCRIPT_GATE_MAP_LOAD));
    CHECK(!sh_script_hooks_open() && !g_routing);
    CHECK(gate(SH_SCRIPT_GATE_PLAY));
    CHECK(!sh_script_hooks_open() && g_prepared == 1);

    /* A joiner with no remaining Lua states still gets one message. A
     * missing HUD delays the banner without repeating the console line. */
    g_test_game = g_editor_bytes;
    g_is_client = client_role;
    sh_script_source_set_policy(scripts_off);
    g_pinned = 1;
    map(1, 0);
    CHECK(gate(SH_SCRIPT_GATE_PLAY) && !g_script_warning);
    map(1, 1);
    CHECK(gate(SH_SCRIPT_GATE_PLAY) && !sh_script_hooks_open() && g_script_warning);
    run_tick();
    CHECK(!g_console && !g_hud);
    g_joiner = 1;
    run_tick();
    CHECK(g_console == 1 && !g_hud);
    g_ready = 1;
    run_tick();
    run_tick();
    CHECK(g_console == 1 && g_hud == 1 && !g_hidden);
    g_warning_until = 1;
    run_tick();
    CHECK(!g_script_warning && g_hidden == 1);
    /* Skin-only Play receives snapshots and drains reliable frames even
     * with no Lua VM or selected HUD. The next map clears the session. */
    CHECK(sh_script_player_start_tick());
    skin_active = 1;
    run_tick();
    CHECK(skin_frames == 1 && net_drains == 1);
    CHECK(gate(SH_SCRIPT_GATE_PLAY) && g_script_warning);
    CHECK(!skin_active && net_resets == 1);
    skin_active = cancel_selection = 1;
    run_tick();
    CHECK(cancel_selection && !skin_active && net_resets == 2);
    sh_script_hooks_map_cancel(1);
    CHECK(!g_script_warning);
    /* Vanilla map target cvars close on load screen / editor transition with zero Lua VMs and zero net drains. */
    map(0, 0);
    CHECK(gate(SH_SCRIPT_GATE_PLAY) && !sh_script_hooks_open());
    target_cvars_active = 1;
    target_cvars_ends = target_cmd_clears = 0;
    net_drains = net_resets = 0;
    run_tick();
    CHECK(target_cvars_active == 1 && target_cvars_ends == 0 && net_drains == 0);
    g_editor_bytes[EDITOR_ACTIVE_BYTE] = 1;
    run_tick();
    g_editor_bytes[EDITOR_ACTIVE_BYTE] = 0;
    CHECK(target_cvars_active == 0 && target_cvars_ends == 1 && target_cmd_clears == 1 && net_resets == 0);
    sh_script_source_set_policy(NULL);
    g_pinned = 0;
    g_test_game = NULL;

    /* Another thread's call is ignored. */
    g_main_id = GetCurrentThreadId() + 1;
    map(1, 1);
    CHECK(gate(SH_SCRIPT_GATE_PLAY));
    CHECK(!sh_script_hooks_open());

    printf(g_fail ? "script_gate_test: FAILED\n" : "script_gate_test: all checks passed\n");
    return g_fail;
}
