/* Exercise the real Lua dispatch and reflection policy against a one-player
 * game. Entity number 3 occupies record zero to catch array-index lookups. */
// run-tests: ..\src\backend\script\script_api_game.c
#define main other_game_tests
#include "script_api_game_test.c"
#undef main
#include "script/api/game/game.h"

#define INT_AT(p,n) (*(int *)((unsigned char *)(p) + (n)))
#define PTR_AT(p,n) (*(void **)((unsigned char *)(p) + (n)))
static unsigned char world[0x520000], challenge[0x8600], record[0x2f0], teams[6][0x58], kit[0x100];
static unsigned char pawn[0x1000];
static void *cv[526], *pv[47], *tv[50];
static int available = 1, profile = 2, accesses, restarts, results, paused, live = 1;

static void *singleton(const sh_script_singleton *s, const char **name)
{
    if (s->kind != SH_API_KIND_GAME_LOCAL || !available) return NULL;
    CHECK(!strcmp(s->global, "game_manager_slot") && s->deref && (!s->path || !s->path[0]));
    if (name) *name = s->root_class;
    return world;
}
static void *resolve(uint32_t id)
{
    if (id == ID_OWN && live) return pawn;
    return id == ID_OTHER ? challenge : NULL;
}
static uint32_t spawn(void *e) { return e == pawn ? ID_OWN : e == challenge ? ID_OTHER : SH_SCRIPT_SPAWN_ID_NONE; }
static void *vtable(void *e) { return PTR_AT(e, 0); }
static int kind(void *e) { return e == pawn ? SH_SCRIPT_KIND_PLAYER : SH_SCRIPT_KIND_OTHER; }
static const char *class_of(void *ctx, void *e) { (void)ctx; return e == pawn ? "idPlayer" : "idGameChallenge_Coop"; }
static int is_a(void *e, const char *type)
{
    return !strcmp(type, class_of(NULL, e)) || !strcmp(type, "idEntity") || (e == pawn && !strcmp(type, "idActor"));
}
static int size_of(void *ctx, const char *type, uint32_t *size)
{
    if (!strcmp(type, "idGameChallenge_Coop")) { if (size) *size = sizeof challenge; return 1; }
    if (!strcmp(type, "idGameLocal")) { if (size) *size = sizeof world; return 1; }
    return h_size(ctx, type, size);
}
static int field(void *ctx, const char *type, uint32_t i, sh_rf_field *out)
{
    static const sh_rf_field level = { "int", "", "difficulty", 0x7b14, 4 };
    static const sh_rf_field match = { "challengeState_t", "", "serverAuthoritativeChallengeState", 0x2980e8, 4 };
    if (!i && !strcmp(type, "idGameChallenge_Coop")) { *out = level; return 1; }
    if (!i && !strcmp(type, "idGameLocal")) { *out = match; return 1; }
    return h_field(ctx, type, i, out);
}
static const struct { const char *type, *name; int value; } members[] = {
    { "challengeState_t", "CHALLENGE_STATE_IN_PROGRESS", 3 },
    { "challengeState_t", "CHALLENGE_STATE_IN_PROGRESS_OVERTIME", 4 },
    { "challengePlayerState_t", "PLAYER_STATE_IN_PROGRESS", 7 },
    { "challengePlayerState_t", "PLAYER_STATE_RESPAWNING", 15 },
    { "gameTeam_t", "TEAM_ONE", 0 }, { "gameTeam_t", "TEAM_TWO", 1 }
};
static const char *enum_name(void *ctx, const char *type, long long value)
{
    for (size_t i = 0; i < _countof(members); ++i)
        if (!strcmp(type, members[i].type) && members[i].value == value) return members[i].name;
    return h_enum_name(ctx, type, value);
}
static int enum_value(void *ctx, const char *type, const char *key, long long *value)
{
    for (size_t i = 0; i < _countof(members); ++i)
        if (!strcmp(type, members[i].type) && (!key || !strcmp(key, members[i].name))) {
            if (value) *value = members[i].value;
            return 1;
        }
    return h_enum_value(ctx, type, key, value);
}
static int difficulty(int *out) { *out = profile; return 1; }
static void *access_rules(void *w) { CHECK(w == world); accesses++; return PTR_AT(w, 0xb4bd0); }
static int queue_map(const char *line) { CHECK(!strcmp(line, "restartmap\n")); restarts++; return 1; }
static void finish(void *c) { CHECK(c == challenge && challenge[0x3540]); results++; }
static void play(void *c, void *data, int state, int ms)
{
    CHECK(c == challenge && data == record);
    INT_AT(data, 0xb0) = state;
    sh_game_player_state(pawn, state, ms);
}
static void change_team(void *c, void *data, int team, unsigned char reset)
{
    CHECK(c == challenge && data == record && !reset);
    INT_AT(data, 0xa4) = INT_AT(pawn, 0xb7c) = team;
}
static int team_of(void *p) { return INT_AT(p, 0xb7c); }
static void award(void *c, int number, int delta)
{
    game_award a = { sh_game_player_for_score(c, number), delta, 0 };
    CHECK(c == challenge && number == 3 && a.player == pawn);
    sh_game_score_event(&a, SH_SCRIPT_HOOK_BEFORE_SCORE);
    if (a.cancelled || !a.delta) return;
    INT_AT(record, 0xa0) += a.delta;
    sh_game_score_event(&a, SH_SCRIPT_HOOK_SCORE);
}
static void set_points(void *c, int number, int value)
{
    CHECK(c == challenge && number == 3);
    INT_AT(record, 0xa0) = value;
}
static void team_set(void *c, int number, int team, int value)
{
    CHECK(c == challenge && number == -1 && team == 1);
    INT_AT(teams[1], 0x48) = value;
}
static void team_add(void *c, int number, int team, int delta)
{
    CHECK(c == challenge && number == 3 && team == 1);
    INT_AT(teams[1], 0x48) += delta;
}
static void *loadout(const char *type, const char *name)
{
    return !strcmp(type, "loadout") && !strcmp(name, "test/kit") ? kit : NULL;
}
static const char *resource(void *ctx, const void *obj) { (void)ctx; return obj == kit ? "test/kit" : NULL; }
static void equip(void *c, void *p, void *obj, const void *list)
{
    CHECK(c == challenge && p == pawn && obj == kit && list == kit + 0x78);
    PTR_AT(record, 0xf0) = obj;
}
static const char *setting(const char *salt, const char *key)
{
    CHECK(!strcmp(salt, SALT));
    if (!strcmp(key, "choice")) return "\"A\\u0020B\"";
    if (!strcmp(key, "n")) return "23";
    if (!strcmp(key, "scale")) return "0.25";
    return !strcmp(key, "yes") ? "true" : NULL;
}
static int drop_player(lua_State *L) { (void)L; live = 0; return 0; }
static int vanish(lua_State *L) { (void)L; available = 0; return 0; }
static int emit_state(lua_State *L) { (void)L; sh_game_state_changed(INT_AT(world, 0x2980e8)); return 0; }
static void pause_world(void *m) { CHECK(m == world + 0x49d210); paused = 1; }
static void resume_world(void *m) { CHECK(m == world + 0x49d210); paused = 0; }
static unsigned char is_paused(void *m) { (void)m; return (unsigned char)paused; }
static int frame(void *m) { (void)m; return 73; }
static int rate(void *m) { (void)m; return 60; }
static float elapsed(void *m, int group) { (void)m; CHECK(group == 1); return 5.5f; }
static float step(void *m, int group) { (void)m; CHECK(group == 1); return 0.125f; }
static float real(void *m) { (void)m; return 9.5f; }

static void setup(void)
{
    sh_rf_host host = H;
    sh_script_reflect_ops ops = k_rops;
    host.class_size = size_of;
    host.class_field = field;
    host.enum_name = enum_name;
    host.enum_value = enum_value;
    ops.entity_class = class_of;
    ops.resource_name = resource;
    g_engine_fake.resolve = resolve;
    g_engine_fake.spawn_id = spawn;
    g_engine_fake.kind = kind;
    g_engine_fake.vtable_of = vtable;
    g_engine_fake.is_class = is_a;
    g_engine_fake.difficulty = difficulty;
    g_engine_fake.decl = loadout;
    sh_script_api_set_engine(&g_engine_fake);
    sh_script_api_install(NULL, 0, NULL);
    sh_script_api_reflect_register();
    sh_script_api_reflect_set(&host, &ops);
    sh_script_api_game_register();
    sh_script_api_game_set(&k_gops);
    sh_script_handles_set_resolver(resolve);
    sh_script_set_singleton_resolver(singleton);
    sh_game_test_host(access_rules, queue_map);
    sh_game_test_settings(setting);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "ent", t_ent);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "drop_player", drop_player);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "vanish", vanish);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "emit_state", emit_state);
    PTR_AT(world, 0x49d210) = tv;
    tv[5] = pause_world; tv[6] = resume_world; tv[7] = is_paused;
    tv[24] = frame; tv[28] = elapsed; tv[33] = step; tv[35] = real; tv[39] = rate;
    PTR_AT(world, 0xb4bd0) = challenge;
    INT_AT(world, 0xb4bc8) = INT_AT(world, 0xb4bcc) = ID_OTHER;
    INT_AT(world, 0x2980e8) = 3;
    PTR_AT(challenge, 0) = cv;
    cv[302] = finish; cv[320] = play; cv[460] = change_team; cv[525] = equip;
    cv[379] = team_add; cv[383] = team_set; cv[380] = award; cv[382] = set_points;
    PTR_AT(challenge, 0x11a0) = record; INT_AT(challenge, 0x11a8) = 1;
    PTR_AT(challenge, 0x3590) = teams; INT_AT(challenge, 0x3598) = 6;
    challenge[0x3570] = 1;
    INT_AT(challenge, 0x7b14) = 1;
    INT_AT(record, 0) = INT_AT(record, 4) = ID_OWN;
    PTR_AT(record, 8) = pawn;
    PTR_AT(pawn, 0) = pv; pv[46] = team_of;
    INT_AT(pawn, 8) = 3;
}

static void exercise(const char *body)
{
    run(body);
    if (sh_script_status(SALT) != SH_SCRIPT_RUNNING) printf("%s\n", stop_now());
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
}

static void test_rules(void)
{
    exercise("api = 1\n"
        "assert(difficulty==nil and map_setting==nil and game.difficulty()==2)\n"
        "assert(game.map_setting('n')==23 and game.map_setting('scale')==0.25)\n"
        "assert(game.map_setting('choice')=='A B' and game.map_setting('yes') and not game.map_setting('unknown'))\n"
        "assert(not pcall(game.map_setting) and not pcall(game.challenge,1))\n"
        "local w=assert(game.world()); assert(w:exists() and #w:fields()>0)\n"
        "assert(w:get('serverAuthoritativeChallengeState')=='CHALLENGE_STATE_IN_PROGRESS' and game.state()=='CHALLENGE_STATE_IN_PROGRESS')\n"
        "local c=assert(game.challenge()); assert(c:get('difficulty')==1)\n"
        "assert(c:set('difficulty',3) and c:get('difficulty')==3 and game.difficulty()==2)\n"
        "assert(not pcall(game.set_state,13) and not pcall(game.set_state,'bogus'))\n"
        "local seen; on.game_state('state',function(s) seen=s end)\n"
        "assert(game.set_state('CHALLENGE_STATE_IN_PROGRESS_OVERTIME')); emit_state(); assert(seen==game.state())\n"
        "assert(not pcall(game.restart_map,1) and not pcall(game.end_game,{failed=0}))\n"
        "assert(game.restart_map() and game.restart_map() and game.end_game({failed=true}))\n"
        "vanish(); assert(not w:exists() and w:get('serverAuthoritativeChallengeState')==nil)\n"
        "assert(game.world()==nil and game.challenge()==nil and not game.set_state(3))\n"
        "assert(not game.restart_map() and not game.end_game())\n");
    CHECK(INT_AT(challenge, 0x7b14) == 3 && profile == 2 && INT_AT(world, 0x2980e8) == 4);
    CHECK(restarts == 0 && results == 1);
    available = 1;
    exercise("api = 1\nassert(game.restart_map() and game.restart_map())\n");
    CHECK(restarts == 1);
    exercise("api = 1\non.map_end(function() game.restart_map() end)\n");
    exercise("api = 1\nassert(game.state())\n");
    CHECK(restarts == 1);
    INT_AT(world, 0xb4bcc) = -1;
    accesses = 0;
    exercise("api = 1\nassert(game.challenge()==nil and game.state()==nil)\n");
    CHECK(accesses == 0);
    INT_AT(world, 0xb4bcc) = ID_OTHER;
}

static void test_match(void)
{
    exercise("api = 1\n"
        "local p=ent(0); local ms,seen; on.player_state('play',function(who,s,t) assert(who==p); ms=t; seen=s end)\n"
        "assert(p:set_play_state('PLAYER_STATE_IN_PROGRESS',{duration_ms=750}))\n"
        "assert(p:play_state()==seen and ms==750 and not pcall(p.set_play_state,p,18))\n"
        "assert(not pcall(p.set_play_state,p,7,{duration_ms=-1}))\n"
        "assert(p:respawn() and seen=='PLAYER_STATE_RESPAWNING' and ms==0)\n"
        "assert(p:set_match_team(0) and p:match_team()=='TEAM_ONE')\n"
        "assert(p:set_team('TEAM_TWO') and p:team()=='TEAM_TWO' and p:match_team()==p:team())\n"
        "assert(not p:set_team('TEAM_SPECTATOR') and not pcall(p.set_match_team,p,6))\n"
        "assert(p:loadout()==nil and not p:set_loadout(native('unknown')))\n"
        "assert(p:set_loadout(native('test/kit')) and p:loadout()=='test/kit')\n"
        "assert(game.set_team_score('TEAM_TWO',10) and game.add_team_score(1,-3,{player=p}))\n"
        "assert(game.team_score(1)==7 and not pcall(game.team_score,-1))\n"
        "assert(p:set_score(20) and p:score()==20 and not pcall(p.add_score,p,0.5))\n"
        "local last; on.before_score('double',function(who,n) assert(who==p); if n<0 then return false end return 2*n end)\n"
        "on.score('result',function(who,n) last=n; assert(who==p and who:score()==26) end)\n"
        "local ok,total=p:add_score(3,{expected_score=20}); assert(ok and total==26 and last==6)\n"
        "assert(not p:add_score(1,{expected_score=20}) and not p:add_score(-2) and p:score()==26)\n"
        "drop_player(); assert(p:score()==nil and not p:add_score(1) and not p:set_score(1))\n"
        "assert(not p:respawn() and p:play_state()==nil and not p:set_play_state(7))\n"
        "assert(p:loadout()==nil and not p:set_loadout(native('test/kit')) and not p:set_match_team(1))\n");
    CHECK(INT_AT(record, 0xb0) == 15 && INT_AT(record, 0xa0) == 26 && INT_AT(record, 0xa4) == 1);
    live = 1;
    challenge[0x3570] = 0;
    exercise("api = 1\nassert(not game.add_team_score(1,2) and not game.set_team_score(1,5) and game.team_score(1)==7)\n");
    INT_AT(challenge, 0x11a8) = 13;
    exercise("api = 1\nassert(not ent(0):respawn() and ent(0):score()==nil)\n");
    INT_AT(challenge, 0x11a8) = 1;
}

static void test_clock(void)
{
    exercise("api = 1\n"
        "assert(game.frame()==73 and game.frame_time()==0.125 and game.real_time()==9.5 and game.tick_rate()==60)\n"
        "assert(not game.is_paused() and game.set_paused(true) and game.is_paused())\n"
        "assert(not pcall(game.frame,1) and not pcall(game.set_paused,1))\n"
        "assert(game.set_paused(false) and not game.is_paused() and game.set_paused(true))\n"
        "local n=0; on.pre_tick('pre',function(dt,t) assert(dt==0.125 and t==5.5); n=n+1 end)\n"
        "on.tick('post',function(dt,t) if n==0 then return end; assert(n==1 and dt==0.125 and t==5.5); print('ticked') end)\n");
    sh_game_tick(world, SH_SCRIPT_HOOK_PRE_TICK);
    sh_script_tick(5.125, 0.125);
    CHECK(paused && has(log_now(), "ticked"));
    sh_script_map_end();
    CHECK(!paused);
    sh_script_set_remote_peers(one_remote);
    exercise("api = 1\nassert(not game.set_paused(true))\n");
    sh_script_set_remote_peers(NULL);
    available = 0;
    exercise("api = 1\nassert(game.frame()==nil and game.is_paused()==nil and not game.set_paused(true))\n");
    available = 1;
}

static const char *const notices[] = {
    "notice_AIResurrectedFromProxy",
    "notice_AISummonAborted",
    "notice_AISummonInitiated",
    "notice_BotRegressionError",
    "notice_CaptureFlag",
    "notice_CollectedSoulDrop",
    "notice_ControlPointEvent",
    "notice_DamageCoopDamageable",
    "notice_DemonPlayerGhostSpawned",
    "notice_DemonPlayerTimeOut",
    "notice_DoCheckpoint",
    "notice_EV_StartGloryDeath",
    "notice_EV_StartGloryKill",
    "notice_End_DynamicChallenge",
    "notice_End_SnapMapChallenge",
    "notice_FrozenPlayerHitKillTrigger",
    "notice_FrozenPlayerPropDestroyed",
    "notice_GameOver",
    "notice_KillingSpree_20",
    "notice_KillingSpree_30",
    "notice_MedalScoredGeneric",
    "notice_PlayAudiolog",
    "notice_PlayerKillAssist",
    "notice_PlayerPointCaptureAssist",
    "notice_PointWarning",
    "notice_PropAvailable",
    "notice_ReturnFlag",
    "notice_SecretFound",
    "notice_StealFlag",
    "notice_SyncGloryKill"
};

static int lookup_notice(const char *name, uint32_t *number, const char **canonical)
{
    for (unsigned i = 0; i < _countof(notices); ++i)
        if (!strcmp(name, notices[i])) {
            *number = 100 + i;
            *canonical = notices[i];
            return 1;
        }
    return 0;
}

static void test_notices(void)
{
    sh_script_event_bus_ops ops = {0};
    char body[8192] = "api = 1\nlocal count=0\n";
    sh_evbus_def def = { "notice", "r", "idEntity*;", "self;", NULL, 0, {0}, 1 };
    def.event_type = SH_EVTYPE_NOTICE;
    ops.resolve_event = lookup_notice;
    sh_script_event_bus_set_ops(&ops);
    sh_script_event_bus_register();
    CHECK(_countof(notices) == 30);
    for (unsigned i = 0; i < _countof(notices); ++i) {
        const sh_api_event_policy *policy = sh_policy_event(notices[i]);
        char line[256];
        CHECK(policy && policy->observe && !policy->cancel && policy->call == SH_API_CALL_NONE);
        sprintf_s(line, sizeof line,
            "assert(on.event('%s','watch',function(e,a) assert(e==ent(0) and a[1]==e); count=count+1 end))\n",
            notices[i]);
        strcat_s(body, sizeof body, line);
    }
    strcat_s(body, sizeof body, "on.tick('done',function() if count==30 then print('observed all') end end)\n");
    exercise(body);
    for (unsigned i = 0; i < _countof(notices); ++i) {
        def.name = notices[i];
        def.eventnum = 100 + i;
        CHECK(sh_script_event_bus_bit_set(def.eventnum));
        sh_script_event_bus_notice(pawn, &def, 0, NULL);
    }
    sh_script_tick(5.125, 0.125);
    CHECK(has(log_now(), "observed all"));
    sh_script_map_end();
    CHECK(!sh_script_event_bus_active());
    sh_script_event_bus_set_ops(NULL);
}

int main(void)
{
    setup();
    test_rules();
    test_match();
    test_clock();
    test_notices();
    sh_script_map_end();
    CHECK(!sh_script_bytes_in_use());
    printf("script_api_game_rules_test: %s\n", g_fail ? "FAILED" : "ok");
    return g_fail;
}
