/* Exercise the component callbacks with in-memory actors, decls and managed handles. */
#define SH_CAMPAIGN_BOSS_COMPAT_TEST
#include "../src/backend/campaign_boss_compat.c"
#include <stdio.h>
#include <math.h>

static int failed;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); failed++; } } while (0)
#define AT(type, p, offset) (*(type *)((unsigned char *)(p) + (offset)))

static unsigned char actor[0x2ce00], other[0x2ce00];
static unsigned char guard[0x288], cyber[0x500], spider[0x4d38], pillar[0xe58];
static unsigned char config[0x2c0], stock[0x2c0];
static void *vt[0x828 / sizeof(void *) + 1];
static float maximum, hit_amount, threshold, recovery;
static uint32_t spawn;
static int calls, hp_reads, group, nested, expect_mod, comparisons;
static sh_script_engine engine;

const sh_script_engine *sh_script_api_engine(void) { return &engine; }
static uint32_t spawn_id(void *entity) { CHECK(entity == actor); return spawn; }
static float read_max(void *entity) { CHECK(entity == actor); ++hp_reads; return maximum; }
static void called(void *c) { CHECK(c != NULL); ++calls; }
static void *partner(void *c) { CHECK(c == guard); return other; }

static void bind_actor(unsigned char *c, void *decl)
{
    AT(void *, c, 8) = actor;
    AT(void *, c, 0x10) = decl;
}

static void recover(void *c)
{
    CHECK(AT(void *, c, 8) == actor);
    recovery = AT(float, AT(void *, c, 0x10), 0x110);
}

static unsigned char equal_name(const char *name, const void *expected)
{
    ++comparisons;
    return !strcmp(name, expected);
}

static void check_arc(int owned)
{
    const char *sp = "damage/zion/firearm/sp/bfg_charge_sphere_arc";
    int before = comparisons;
    CHECK(campaign_arc(sp, sp));
    CHECK(campaign_arc("damage/player/mp/power/bfg_tendril", sp) == owned);
    CHECK(campaign_arc("damage/player/coop/loadout/bfg_mp_base_tendril", sp) == owned);
    CHECK(!campaign_arc("damage/player/mp/power/bfg", sp));
    CHECK(!campaign_arc("damage/player/coop/loadout/bfg_mp_base", sp));
    CHECK(!campaign_arc("damage/player/mp/power/bfg_tendril_custom", sp));
    CHECK(!campaign_arc("mods/a/damage/player/mp/power/bfg_tendril", sp));
    CHECK(!campaign_arc("unrelated", sp));
    CHECK(campaign_arc("unrelated", "unrelated"));
    CHECK(comparisons == before + (owned ? 7 : 9));
}

static void hit(void *c, float amount, uintptr_t a, uintptr_t b, void *damage, uintptr_t d,
                uintptr_t e, void *location, int count, void *wounds)
{
    unsigned char *decl = AT(void *, c, 0x10);
    CHECK(a == 1 && b == 2 && damage == actor && d == 4 && e == 5);
    CHECK(location == other && count == 7 && wounds == config);
    check_arc(expect_mod);
    if (nested && c == guard) {
        expect_mod = 0;
        cyber_damage(cyber, 100, 1, 2, actor, 4, 5, other, 7, config);
        expect_mod = 1;
        check_arc(1);
    }
    hit_amount = amount;
    threshold = AT(float, decl, c == spider ? 0x1dc : 0x10c);
    if (c == spider) group = AT(int, spider, 0x2b30);
}

static void strike(damage_fn fn, void *c, int owned)
{
    void *original = AT(void *, c, 0x10);
    expect_mod = owned;
    hit_amount = -1;
    fn(c, 100, 1, 2, actor, 4, 5, other, 7, config);
    CHECK(hit_amount > 0 && !g_mod_damage && AT(void *, c, 0x10) == original);
}

static void test_ownership(void)
{
    static const struct { damage_fn fn; void *component; } bosses[] = {
        { cyber_damage, cyber }, { guard_damage, guard }, { spider_damage, spider }
    };
    check_arc(0);
    for (int i = 0; i < _countof(bosses); ++i) {
        unsigned char *c = bosses[i].component;
        bind_actor(c, stock);
        strike(bosses[i].fn, c, 0);
        CHECK(hit_amount == 100);
        bind_actor(c, config);
        strike(bosses[i].fn, c, 1);
        AT(void *, c, 8) = NULL;
        strike(bosses[i].fn, c, 0);
        bind_actor(c, config);
    }
    bind_actor(cyber, stock);
    nested = 1;
    strike(guard_damage, guard, 1);
    nested = 0;
    bind_actor(cyber, config);
}

static float factor(void *owner)
{
    CHECK(owner == actor);
    return .65f;
}

static void capture(int slot, void *c)
{
    AT(void *, actor, 0x2cce8 + slot * 8) = c;
    CHECK(spawn_factor(actor) == .65f);
    AT(void *, actor, 0x2cce8 + slot * 8) = NULL;
}

static void test_caches(void)
{
    hp_reads = calls = 0;
    bind_actor(cyber, NULL);
    bind_actor(spider, stock);
    AT(int, cyber, 0x230) = 50500;
    AT(int, spider, 0x2b40) = 40500;
    capture(7, cyber);
    capture(19, spider);
    cyber_breakpoints(cyber);
    spider_update(spider);
    CHECK(calls == 2 && !hp_reads);
    bind_actor(cyber, config);
    bind_actor(spider, config);
    maximum = 50500;
    capture(7, cyber);
    maximum = 0;
    cyber_breakpoints(cyber);
    spider_update(spider);
    CHECK(AT(int, cyber, 0x230) == 50500 && AT(int, spider, 0x2b40) == 40500);
    maximum = 25250;
    cyber_breakpoints(cyber);
    ++spawn;
    maximum = 40500;
    capture(19, spider);
    maximum = 20250;
    spider_update(spider);
    CHECK(AT(int, cyber, 0x230) == 25250 && AT(int, spider, 0x2b40) == 20250);
    CHECK(calls == 6 && hp_reads == 6);
    ++spawn;
}

static void test_scales(void)
{
    static const float scales[] = { .1f, .5f, 1, 2 };
    static const float overrides[] = { .25f, .12f, 1, 0, -.5f, 1.1f };
    AT(float, config, 0x10c) = 800;
    AT(float, config, 0x110) = 5000;
    AT(float, config, 0x1dc) = .01f;
    maximum = 12000;
    hp_reads = 0;
    capture(17, guard);
    CHECK(hp_reads == 1);
    for (int i = 0; i < _countof(scales); ++i) {
        float scale = scales[i];
        maximum = 12000 * scale;
        capture(17, guard); /* A repeated callback must not replace the base. */
        actor[0xc2b0] = 1;
        actor[0xbf88] = 3;
        strike(guard_damage, guard, 1);
        CHECK(hit_amount == 100 / scale && threshold == 800);
        actor[0xbf88] |= 0x20;
        for (int j = 0; j < _countof(overrides); ++j) {
            float fraction = overrides[j];
            int valid = fraction > 0 && fraction <= 1;
            AT(float, actor, 0xc2b4) = fraction;
            strike(guard_damage, guard, 1);
            CHECK(hit_amount == 100 && threshold == (valid ? maximum * fraction : 800 * scale));
            strike(spider_damage, spider, 1);
            CHECK(threshold == (valid ? fraction : .01f));
        }
        actor[0xc2b0] = 0;
        AT(float, actor, 0xc2b4) = .25f;
        strike(guard_damage, guard, 1);
        CHECK(threshold == -1);
        strike(spider_damage, spider, 1);
        CHECK(threshold == -1);
        guard_recover(guard);
        CHECK(recovery == 5000 * scale);
        CHECK(AT(float, config, 0x10c) == 800 && AT(float, config, 0x110) == 5000);
        CHECK(AT(float, config, 0x1dc) == .01f);
    }
    AT(float, actor, 0xc2b4) = 0;
    actor[0xc2b0] = 1;
}

static void unchanged(void)
{
    actor[0xbf88] = 0;
    strike(guard_damage, guard, 1);
    CHECK(hit_amount == 100);
    actor[0xbf88] = 0x20;
    strike(guard_damage, guard, 1);
    CHECK(threshold == 800);
    guard_recover(guard);
    CHECK(recovery == 5000);
}

static void test_lifetimes(void)
{

    maximum = 0;
    unchanged();
    maximum = -100;
    unchanged();
    maximum = NAN;
    unchanged();
    maximum = 8000;
    AT(void **, other, 0) = vt;
    AT(void *, guard, 8) = other;
    strike(guard_damage, guard, 1);
    CHECK(hit_amount == 100);
    bind_actor(guard, config);
    ++spawn;
    unchanged();
    capture(17, guard);
    maximum = 4000;
    guard_recover(guard);
    CHECK(recovery == 2500);
    guard_destroy(guard);
    unchanged();
    maximum = 20000;
    capture(17, guard);
    maximum = 4000;
    guard_recover(guard);
    CHECK(recovery == 1000);
    ++spawn;
    maximum = 0;
    capture(17, guard);
    maximum = 4000;
    unchanged();
    spawn = SH_SCRIPT_SPAWN_ID_NONE;
    capture(17, guard);
    maximum = 10000;
    unchanged();
    spawn = 77;
    capture(17, guard);
    maximum = 5000;
    engine.spawn_id = NULL;
    unchanged();
    engine.spawn_id = spawn_id;
    AT(unsigned, actor, SH_SCRIPT_ENT_NUMBER) = SH_SCRIPT_ENT_NUMBER_WORLD;
    unchanged();
    AT(unsigned, actor, SH_SCRIPT_ENT_NUMBER) = 0;
}

static unsigned char alive(void *p);

static void test_teams(void)
{
    vt[219] = alive;
    AT(void **, other, 0) = vt;
    AT(float, other, 0x2b2ac) = 100;
    guard[0x1fd] = 1;
    actor[0xbf88] = 3;
    CHECK(guard_partner(guard) == other);
    strike(guard_damage, guard, 1);
    CHECK(actor[0xbf88] == 3 && hit_amount == 200);
    AT(int, other, 0xb7c) = 4;
    CHECK(!guard_partner(guard));
    strike(guard_damage, guard, 1);
    CHECK(actor[0xbf88] == 0x23 && hit_amount == 100);
    bind_actor(guard, stock);
    CHECK(guard_partner(guard) == other);
    actor[0xbf88] = 3;
    strike(guard_damage, guard, 0);
    CHECK(actor[0xbf88] == 3 && hit_amount == 100);
    guard_recover(guard);
    CHECK(recovery == 0);
    bind_actor(guard, config);
}

static int traces;
int sh_script_api_world_trace(const float from[3], const float to[3], float end[3], float normal[3])
{
    CHECK(from[0] == traces && from[1] == -traces && from[2] == 64);
    CHECK(to[0] == from[0] && to[1] == from[1] && to[2] == -496);
    ++traces;
    normal[2] = from[0] == 2 ? .699f : .7f;
    end[2] = from[0] == 1 ? -64.0f : 0;
    return from[0] != 3;
}

static void test_spider(void)
{
    float groups[2][0x28 / sizeof(float)] = {{0}};
    float neighbor[2][0x28 / sizeof(float)] = {{0}};
    AT(void *, actor, 0xb670) = groups;
    AT(int, actor, 0xb678) = AT(int, actor, 0xb67c) = 2;
    AT(void *, other, 0xb670) = neighbor;
    AT(int, other, 0xb678) = AT(int, other, 0xb67c) = 2;
    groups[0][2] = groups[1][2] = neighbor[0][2] = neighbor[1][2] = .01f;
    for (int i = 0; i < 100; ++i) {
        float *p = (float *)(spider + 0x3338 + 0x38 * i);
        p[0] = (float)i;
        p[1] = (float)-i;
        p[2] = 16;
    }
    bind_actor(spider, stock);
    spider_spawn(spider);
    CHECK(!traces);
    CHECK(groups[0][2] == .01f && groups[1][2] == .01f);
    bind_actor(spider, config);
    AT(float, actor, 0xc2b4) = .5f;
    spider_spawn(spider);
    CHECK(traces == 100);
    CHECK(groups[0][2] == 1e-6f && groups[1][2] == 1e-6f);
    AT(int, spider, 0x2b30) = 1;
    spider_update(spider);
    CHECK(groups[0][2] == 1e-6f && groups[1][2] == 1e-6f);
    AT(int, spider, 0x2b30) = 2;
    spider_update(spider);
    CHECK(groups[0][2] == 1.0f && groups[1][2] == 1.0f);
    AT(int, spider, 0x2b30) = 0;
    spider_update(spider);
    CHECK(groups[0][2] == 1e-6f && groups[1][2] == 1e-6f);
    for (int i = 0; i < 100; ++i)
        CHECK(AT(float, spider, 0x3340 + i * 0x38) == (i == 1 ? -64 : i == 2 || i == 3 ? 16 : 0));
    strike(spider_damage, spider, 1);
    CHECK(group == 0);
    AT(float, config, 0x1d0) = -1;
    strike(spider_damage, spider, 1);
    CHECK(group == 1 && AT(int, spider, 0x2b30) == 0);
    actor[0xc2b0] = actor[0xbf88] = 0;
    spider[0x4982] = 1;
    strike(spider_damage, spider, 1);
    CHECK(group == 0 && threshold == -1 && actor[0xbf88] == 0x20);
    CHECK(groups[0][2] == 1.0f && groups[1][2] == 1.0f);
    CHECK(neighbor[0][2] == .01f && neighbor[1][2] == .01f);
    AT(void *, actor, 0xb670) = AT(void *, other, 0xb670) = NULL;
}

static unsigned char helpers[8][0x3e0];
static int retired, lookups;

static void retire(void *entity)
{
    CHECK(!AT(unsigned char, entity, 0x3dc));
    AT(unsigned char, entity, 0x3dc) = 1;
    ++retired;
}

static void *resolve(uint32_t id)
{
    ++lookups;
    return id >= 100 && id < 108 ? helpers[id - 100] : NULL;
}

static void managed(unsigned char *p, int i)
{
    AT(unsigned, p, 4) = 100 + i;
    if (i % 2 == 0) {
        AT(unsigned, p, 0) = 100 + i;
        AT(void *, p, 8) = helpers[i];
    }
}

static void test_retirement(void)
{
    static const int offsets[] = { 0x2a48, 0x32e0, 0x4938, 0x4d08 };
    unsigned char rows[4][144] = {0};
    unsigned char stale[32] = {0};
    vt[0x58 / sizeof(void *)] = (void *)retire;
    for (int i = 0; i < _countof(helpers); ++i) AT(void **, helpers[i], 0) = vt;
    engine.resolve = resolve;
    managed(stale, 0);
    AT(unsigned, stale, 4) = 99;
    retire_helper(stale, actor);
    CHECK(!retired && lookups == 1);
    AT(unsigned, stale, 4) = SH_SCRIPT_SPAWN_ID_NONE;
    retire_helper(stale, actor);
    AT(unsigned, stale, 4) = SH_SCRIPT_SPAWN_ID_WORLD;
    retire_helper(stale, actor);
    AT(unsigned, stale, 4) = 100;
    AT(void *, stale, 8) = actor;
    retire_helper(stale, actor);
    CHECK(!retired && lookups == 1);

    managed(guard + 0x200, 0);
    managed(spider + 0x2f10, 1);
    for (int i = 0; i < _countof(offsets); ++i) {
        unsigned char *list = spider + offsets[i];
        AT(void *, list, 0) = rows[i];
        AT(int, list, 8) = AT(int, list, 12) = 2;
        AT(unsigned, rows[i], 4) = SH_SCRIPT_SPAWN_ID_NONE;
        managed(rows[i] + (offsets[i] == 0x4938 ? 72 : 32), i + 2);
    }
    managed(pillar + 0xe20, 7);
    bind_actor(guard, stock);
    bind_actor(spider, stock);
    AT(void *, pillar, 0x6d0) = stock;
    calls = 0;
    guard_destroy(guard);
    spider_destroy(spider);
    pillar_destroy(pillar);
    CHECK(!retired && calls == 3 && lookups == 1);
    bind_actor(guard, config);
    bind_actor(spider, config);
    AT(void *, pillar, 0x6d0) = config;
    for (int i = 0; i < 2; ++i) {
        guard_destroy(guard);
        spider_destroy(spider);
        pillar_destroy(pillar);
        CHECK(retired == 7);
    }
    for (int i = 0; i < _countof(helpers); ++i) CHECK(helpers[i][0x3dc] == (i != 6));
    CHECK(calls == 9 && lookups == 9);
}

static unsigned char client[0x46000], wave[0x2ce00], rows[3][SH_AI_REL_SIZE];
static int sight, confirmed, promoted, cleared, ticks, missing, missiles;
static unsigned char alive(void *p) { return !((unsigned char *)p)[0xb281]; }
static unsigned char enemy_team(void *ai, void *p) { (void)ai; (void)p; return 1; }
static uint32_t target_id(void *p)
{
    return p == actor ? spawn : p == client ? 101u : p == other ? 102u :
           p == wave ? 103u : SH_SCRIPT_SPAWN_ID_NONE;
}
static void *lookup(uint32_t id)
{
    if (id == spawn) return actor;
    if (id == 101) return client;
    if (id == 102 && !missing) return other;
    if (id == 103) return wave;
    return NULL;
}
static int kind(void *p, const char *name)
{
    return !strcmp(name, p == client ? "idPlayer" : "idAI2");
}
static void assign(void *ref, void *p) { AT(uint32_t, ref, 0) = p ? target_id(p) : SH_AI_REL_NO_ENTITY; }
static void *get_ref(void *ref) { return lookup(AT(uint32_t, ref, 0)); }
static int origin(void *p, float out[3])
{
    out[0] = p == actor ? 0 : p == client ? 10.0f : -60.0f;
    out[1] = out[2] = 0;
    return 1;
}
static int ray(const float *a, const float *b, uint32_t ignore, sh_script_trace *out)
{
    CHECK(ignore == spawn && a[0] == 0 && b[0] != 0);
    out->fraction = sight ? 1.0f : 0.2f;
    out->hit_spawn_id = SH_SCRIPT_SPAWN_ID_NONE;
    return 1;
}
static int aware(void *s, void *p)
{
    CHECK(s == actor + SH_AI_OFF_PERCEPTION);
    return p == client || confirmed ? 3 : 2;
}
static unsigned char perceive(void *s, void *p, int a, int b, int c, const float *pos, int t, unsigned char force)
{
    CHECK(s == actor + SH_AI_OFF_PERCEPTION && a == 2 && b == 3 && c == 4);
    CHECK(t == 123 && force && pos[0] == (p == client ? 10 : -60));
    ++promoted;
    confirmed = 1;
    return 1;
}
static void clear_path(void *move, int code) { CHECK(move == actor && !code); ++cleared; }
static void think(void *p, const int *time) { CHECK(p == actor && *time == 123); ++ticks; }
static void managed_target(void *handle, void *p) { assign((unsigned char *)handle + 4, p); }
static void fly(void *entity) { CHECK(entity == wave); }
static void shoot(void *p, void *who) { CHECK(p == wave && who == other); ++missiles; }
static void gather(void *s, float range, int a, int b, int c, int d, void *out)
{
    CHECK(s == actor + SH_AI_OFF_PERCEPTION && range == 10000 && !a && b == 6 && c == 4 && d == 8);
    memcpy(AT(void *, out, 0), rows, sizeof rows);
    AT(int, out, 8) = 2;
}
static void *local_client(void *game) { CHECK(game == config); return client; }

static void test_targeting(void)
{
    static unsigned char shooter[0x2900], frame[0x160], scratch[sizeof rows];
    unsigned char *s = actor + SH_AI_OFF_PERCEPTION;
    struct { void *list; int count; } copy = { scratch, 0 };
    void *game = config, *table[102] = {0};
    int now = 123;
    memset(actor, 0, sizeof actor);
    memset(other, 0, sizeof other);
    engine.spawn_id = target_id; engine.resolve = lookup; engine.is_class = kind;
    engine.origin = origin; engine.trace = ray;
    g_get = get_ref; g_assign = assign; g_awareness = aware; g_percept = perceive;
    g_clear_move = clear_path; g_think = think; g_missile = shoot; g_gather = gather;
    g_game = &game;
    g_swarm = fly; g_managed = managed_target;
    table[101] = local_client;
    AT(void **, config, 0) = table;
    AT(void **, actor, 0) = AT(void **, other, 0) = AT(void **, wave, 0) = AT(void **, client, 0) = vt;
    vt[189] = enemy_team;
    AT(unsigned, actor, 8) = 16;
    AT(unsigned, client, 8) = 1;
    AT(float, actor, 0x2b2ac) = AT(float, other, 0x2b2ac) = AT(float, wave, 0x2b2ac) = 100;
    AT(float, client, 0x43bd4) = 100;
    AT(int, client, 0xb7c) = AT(int, other, 0xb7c) = AT(int, wave, 0xb7c) = 1;
    AT(void *, actor, 0x2cce8 + 7*8) = cyber;
    AT(void *, actor, SH_AI_OFF_MOVE_FSM) = actor;
    AT(void *, s, 8) = actor;
    AT(void *, s, SH_AI_REL_ROWS) = rows;
    AT(int, s, SH_AI_REL_COUNT) = 2;
    AT(int, rows[0], 8) = AT(int, rows[1], 8) = AT(int, rows[2], 8) = 5;
    assign(rows[0]+16, client); assign(rows[1]+16, other); assign(rows[2]+16, wave);
    bind_actor(cyber, stock);
    boss_think(actor, &now);
    CHECK(actor_point(game, actor) == client && !chosen_target(actor));
    bind_actor(cyber, config);
    boss_think(actor, &now);
    CHECK(chosen_target(actor) == client && get_ref(actor + SH_AI_ACTION_TARGET) == client);
    assign(actor + 0xdfe0, client);
    assign(actor + SH_AI_OFF_ACTION_ENTITY, client);
    assign(actor + SH_AI_PENDING_TARGET, client);
    actor[0xdfe0+0xebb] = 1;
    client[0xce46] = 0x40;
    sight = 1;
    boss_think(actor, &now);
    CHECK(chosen_target(actor) == other && get_ref(actor + SH_AI_OFF_ENEMY) == other);
    CHECK(promoted == 1 && cleared == 1 && !get_ref(actor + SH_AI_OFF_ACTION_ENTITY));
    CHECK(!get_ref(actor + SH_AI_PENDING_TARGET) && get_ref(actor + 0xdfe0) == other && !actor[0xdfe0+0xebb]);
    AT(uint32_t, rows[1], 0) = SH_AI_REL_NO_ENTITY;
    boss_relations(s, 10000, 0, 6, 4, 8, &copy);
    CHECK(AT(uint32_t, scratch, 0) == 102 && AT(uint32_t, rows[1], 0) == SH_AI_REL_NO_ENTITY);
    CHECK(copy.count == 1 && get_ref(scratch+16) == other && get_ref(rows[0]+16) == client);
    AT(uint32_t, shooter, 0x28e4) = spawn;
    aim_missile(wave, client, NULL, shooter);
    CHECK(missiles == 1 && damage_target(cyber, NULL) == other);
    AT(uint32_t, wave, 0x14f0c) = spawn;
    AT(uint32_t, wave, 0x14eec) = 101;
    swarm_update(wave);
    CHECK(AT(uint32_t, wave, 0x14eec) == 102);
    CHECK(advance_target(rows[0]+16, NULL, NULL, actor) == other);
    CHECK(opponent_origin(actor + SH_AI_OFF_ENEMY) == other);
    CHECK(!beam_hit(cyber, frame));
    AT(uint32_t, frame, 0x15c) = 102;
    CHECK(beam_hit(cyber, frame) == other);
    client[0xce46] = 0;
    AT(int, client, SH_AI_PLAYER_LIFE)++;
    sight = 0;
    assign(actor + SH_AI_OFF_ENEMY, client);
    boss_think(actor, &now);
    CHECK(chosen_target(actor) == other && get_ref(actor + SH_AI_OFF_ENEMY) == other);
    missing = 1;
    boss_think(actor, &now);
    CHECK(!chosen_target(actor) && !damage_target(cyber, NULL) && component_point(game, cyber) == actor);
    CHECK(AT(uint32_t, actor, SH_AI_ACTION_TARGET) == SH_AI_REL_NO_ENTITY && cleared == 2);
    aim_missile(wave, client, NULL, shooter);
    CHECK(missiles == 1);
    swarm_update(wave);
    CHECK(AT(uint32_t, wave, 0x14eec) == SH_SCRIPT_SPAWN_ID_NONE);
    CHECK(!advance_target(rows[0]+16, NULL, NULL, actor));
    CHECK(opponent_origin(actor + SH_AI_OFF_ENEMY) == actor);
    AT(int, s, SH_AI_REL_COUNT) = 3;
    confirmed = 0; sight = 1; client[0xb282] = 1;
    boss_think(actor, &now);
    CHECK(chosen_target(actor) == wave && promoted == 2);
    AT(int, wave, 0xb7c) = 0;
    CHECK(!component_target(game, cyber));
    boss_think(actor, &now);
    CHECK(!chosen_target(actor));
    client[0xb282] = 0;
    boss_think(actor, &now);
    CHECK(chosen_target(actor) == client);
    AT(int, actor, 0xb7c) = 1;
    AT(float, wave, 0x2b2ac) = 0;
    boss_think(actor, &now);
    CHECK(!chosen_target(actor) && ticks == 9);
    for (size_t i = 0; i < 6; ++i) {
        static const unsigned offsets[] = {0x3dc,0x3ea,0xb281,0xb283,0xce46,SH_PLAYER_CHEAT_FLAGS_OFF};
        client[offsets[i]] = i >= 4 ? 32 : 1;
        CHECK(!sh_ai_target_live(client, 1));
        client[offsets[i]] = 0;
    }
    ++spawn;
    CHECK(!choice_for(actor)->engaged && !choice_for(actor)->known);
    g_game = NULL;
}

int main(void)
{
    AT(void **, actor, 0) = vt;
    vt[0x828 / sizeof(void *)] = (void *)read_max;
    spawn = 42;
    engine.spawn_id = spawn_id;
    AT(const char *, config, 8) = "mods/test/component";
    AT(const char *, stock, 8) = "aicomponent/stock";
    g_spawn_factor = factor;
    g_guard_destroy = g_breakpoints = called;
    g_spider_spawn = g_spider_update = g_spider_destroy = g_pillar_destroy = called;
    g_guard_damage = g_cyber_damage = g_spider_damage = hit;
    g_guard_partner = partner;
    g_guard_recover = recover;
    g_damage_equal = equal_name;
    test_ownership();
    test_caches();
    test_scales();
    test_lifetimes();
    test_teams();
    test_spider();
    test_retirement();
    test_targeting();
    printf("campaign_boss_compat_test: %s\n", failed ? "FAIL" : "PASS");
    return failed != 0;
}
