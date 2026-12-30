/* script_api_game_test.c -- the calls that reach the whole game (src/backend/script/script_api_game.c) against a
 * fake engine: engine and SnapMap events, cvars and decls set and put back at map end, and each refusal's sentence. */
#include "map_cvars.h"
#include "heap_out.h"
#include <windows.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script/script_runtime.h"
#include "script/script_hooks.h"
#include "script/script_api_common.h"
#include "script/script_policy.h"
#include "script/script_event_bus.h"
#include "script/script_api_reflect.h"
#include "script/script_api_game.h"
#include "script/api/snapmap/script_api_snapmap.h"
#include "reflect_fake.h"

static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)
#define SALT "gametst1"

static char g_text[16384];
static int src_list(void *ctx, const char *salt, sh_script_file_fn fn, void *fnctx)
{
    (void)ctx;
    if (strcmp(salt, SALT)) return 0;
    fn(fnctx, "main.lua");
    return 1;
}
static int src_read(void *ctx, const char *salt, const char *rel, char **text, size_t *len)
{
    (void)ctx;
    if (strcmp(salt, SALT) || _stricmp(rel, "main.lua")) return 0;
    *len = strlen(g_text);
    *text = (char *)malloc(*len + 1);
    memcpy(*text, g_text, *len + 1);
    return 1;
}
static void src_release(void *ctx, char *text) { (void)ctx; free(text); }
static const sh_script_source g_src = { NULL, src_list, src_read, src_release };

/* ---- the world ---- */
#define ID_OWN   0x10000u
#define ID_OTHER 77u
static union { demon ent; unsigned char bytes[0x1C000]; } player;
#define g_own player.ent
static demon g_other;
static void *hands_target;
static decl g_enc = { NULL, "mods/" SALT "/enc/tyrant", 9 }, g_enc2 = { NULL, "enc/baron", 4 };
static char g_events[8192];

static void *f_resolve(uint32_t id) { return id == ID_OWN ? (void *)&g_own : id == ID_OTHER ? (void *)&g_other : NULL; }
static uint32_t f_spawn_id(void *ent) { return ent == &g_own ? ID_OWN : ent == &g_other ? ID_OTHER : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_slots(void) { return 2; }
static uint32_t f_slot_spawn_id(int n) { return n == 0 ? ID_OWN : n == 1 ? ID_OTHER : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_kind(void *ent) { (void)ent; return SH_SCRIPT_KIND_AI; }
static const struct { const char *name, *format; } k_formats[] = {
    { "setOrigin", "v" }, { "activate", "e" }, { "damage", "daffeb" }, { "getHealth", "" }, { "getName", "" },
    { "getEnemy", "" }, { "getDamageDecl", "" }, { "getAngles", "" }, { "ae_sound", "4d" }, { "setColor", "c" },
    { "notice_hit", "ri" }, { "ae_playAnim", "41s2" }, { "notice_PlayerDeath", "riii7" }, { "isOn", "" },
};
static int f_event_format(const char *name, char *format, size_t cap)
{
    size_t i;
    for (i = 0; i < sizeof k_formats / sizeof k_formats[0]; i++)
        if (!strcmp(k_formats[i].name, name)) { strcpy_s(format, cap, k_formats[i].format); return 1; }
    return 0;
}
static int f_event(void *ent, const char *name, const sh_script_earg *a, int n, sh_script_earg *ret, int post)
{
    char line[512];
    hands_target = ent;
    size_t off = (size_t)_snprintf_s(line, sizeof line, _TRUNCATE, "%s%s@%s(", post ? "post " : "", name,
                                     ent == &g_own ? "own" : "other");
    int i;
    for (i = 0; i < n && off < sizeof line; i++) {
        const char *sep = i ? "," : "";
        switch (a[i].type) {
        case 'i': off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%s%d", sep, a[i].i); break;
        case 'f': off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%s%g", sep, a[i].f); break;
        case 'v': case 'a':
            off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%s%c%g %g %g", sep, a[i].type, a[i].v[0], a[i].v[1], a[i].v[2]);
            break;
        case 'c':
            off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%sc%g %g %g %g", sep, a[i].v[0], a[i].v[1], a[i].v[2], a[i].w);
            break;
        case 's': case '1': case '2':
            off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%s%c'%s'", sep, a[i].type, a[i].s);
            break;
        case 'E': case 'r':
            off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%s%c:%s", sep, a[i].type,
                               a[i].p == &g_own ? "own" : a[i].p == &g_other ? "other" : "none");
            break;
        case 'd': off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%sd:%s", sep, a[i].p ? ((decl *)a[i].p)->name : "none"); break;
        case '4': off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%s-", sep); break;
        default: off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%s?", sep); break;
        }
    }
    strcat_s(g_events, sizeof g_events, line);
    strcat_s(g_events, sizeof g_events, ");");
    if (ret) {
        memset(ret, 0, sizeof *ret);
        if (!strcmp(name, "getHealth")) { ret->type = 'f'; ret->f = 75.5f; }
        else if (!strcmp(name, "getName")) { ret->type = 's'; ret->s = "boss"; }
        else if (!strcmp(name, "getEnemy")) { ret->type = 'e'; ret->i = (int)ID_OTHER; }
        else if (!strcmp(name, "getDamageDecl")) { ret->type = 'd'; ret->p = &g_enc2; }
        else if (!strcmp(name, "getAngles")) { ret->type = 'a'; ret->v[0] = 1; ret->v[1] = 90; ret->v[2] = 0; }
        else if (!strcmp(name, "isOn")) { ret->type = 'i'; ret->i = 1; }
    }
    return 1;
}
static sh_script_engine g_engine_fake;

/* ---- reflection, for decls ---- */
static int o_write(void *c, void *addr, const void *in, size_t n) { (void)c; memcpy(addr, in, n); return 1; }
static const char *o_class(void *c, void *ent) { (void)c; (void)ent; return "idAI2"; }
static const char *o_res_name(void *c, const void *object) { (void)c; return ((const decl *)object)->name; }
static void *o_res_find(void *c, const char *cls, const char *name);
static const sh_script_reflect_ops k_rops = { NULL, o_class, o_write, NULL, NULL, o_res_name, o_res_find, NULL, NULL, NULL };

/* ---- the game ---- */
static char g_signals[1024];
static struct { const char *name; char value[64]; int locked; const char *def; } g_cvars_fake[] = {
    { "g_gravity", "1066", 0, "1066" }, { "ai_name", "doom", 0, "" }, { "g_scale", "0.5", 0, "0.5" },
    { "g_locked", "1", 1, "1" }, { "fs_basepath", "D:", 1, "D:" }, { "logFile", "0", 0, "0" },
};
static char g_journal[4096];
static int g_journaled;
static const char *g_decl_name_of(void *d) { return ((decl *)d)->name; }
static int g_signal_number(const char *event)
{
    return !strcmp(event, "ai_killed") ? 2 : !strcmp(event, "trigger_touched") ? 53 : -1;
}
static int g_signal_fire(void *ent, int number, void *activator)
{
    char line[96];
    sprintf_s(line, sizeof line, "%s:%d:%s;", ent == &g_own ? "own" : "other", number,
              activator == &g_own ? "own" : activator == &g_other ? "other" : "none");
    strcat_s(g_signals, sizeof g_signals, line);
    return 1;
}
static char *g_cvar_get(const char *name)
{
    size_t i;
    for (i = 0; i < sizeof g_cvars_fake / sizeof g_cvars_fake[0]; i++)
        if (!strcmp(g_cvars_fake[i].name, name)) return _strdup(g_cvars_fake[i].value);
    return NULL;
}
static int g_archived;
static int g_cvar_archived(const char *name)
{
    if (g_archived < 0) return -1;
    return g_archived && (!strcmp(name, "g_gravity") || !strcmp(name, "ai_name"));
}
static int g_cvar_journal(const char *json)
{
    g_journaled++;
    strcpy_s(g_journal, sizeof g_journal, json ? json : "");
    return 1;
}
static void cvar_put(const char *name, const char *value)
{
    size_t i;
    for (i = 0; i < sizeof g_cvars_fake / sizeof g_cvars_fake[0]; i++)
        if (!strcmp(g_cvars_fake[i].name, name)) strcpy_s(g_cvars_fake[i].value, sizeof g_cvars_fake[i].value, value);
}
static int g_cvar_set(const char *name, const char *value)
{
    size_t i;
    for (i = 0; i < sizeof g_cvars_fake / sizeof g_cvars_fake[0]; i++)
        if (!strcmp(g_cvars_fake[i].name, name)) {
            if (g_cvars_fake[i].locked) return -1;
            strcpy_s(g_cvars_fake[i].value, sizeof g_cvars_fake[i].value, value);
            return 1;
        }
    return 0;
}
static decl g_made = { NULL, "mods/" SALT "/enc/new", 0 };
static int creates, adds;
static char inactive[160];
static void *fake_create(const char *type, const char *name, const char *text)
{
    CHECK(!strcmp(type, "snapAIEncounter") && !strcmp(name, g_made.name) && strstr(text, "value"));
    ++creates;
    return &g_made;
}
static int fake_add(const char *name, const char *help)
{
    if (!strcmp(name, SALT "_hello")) CHECK(!strcmp(help, "Print arguments"));
    else if (!strcmp(name, SALT "_rate")) CHECK(!strcmp(help, "Steps per tick"));
    else CHECK(!strcmp(name, SALT "_title") || !strcmp(name, SALT "_enabled"));
    ++adds;
    return 1;
}
static int commands;
static int fake_run(const char *text)
{
    if (!strcmp(text, SALT "_hello user\n")) return 1;
    commands++;
    return 1;
}
static void fake_print(const char *text) { strcpy_s(inactive, sizeof inactive, text); }
static int one_remote(void) { return 1; }
static int replaced;
static int replace_decl(lua_State *L) { (void)L; replaced = 1; return 0; }
static void *g_decl(const char *type, const char *name)
{
    if (creates && !strcmp(name, g_made.name)) return &g_made;
    if (strcmp(type, "snapAIEncounter") && strcmp(type, "weird")) return NULL;
    return !strcmp(name, g_enc.name) ? (replaced ? &g_made : &g_enc) : !strcmp(name, g_enc2.name) ? &g_enc2 : NULL;
}
static const char *g_decl_class(const char *type) { return !strcmp(type, "snapAIEncounter") ? "idDeclSnapAIEncounter" : NULL; }
static int g_map_setting(const char *salt, const char *key)
{
    CHECK(!strcmp(salt, SALT));
    return !strcmp(key, "other");
}
static int fake_each(const char *type, int (*visit)(void *, const char *), void *ctx)
{
    return !strcmp(type, "snapAIEncounter") && visit(ctx, g_enc.name) && visit(ctx, g_enc2.name);
}
static const sh_script_game_ops k_gops = { g_decl_name_of, g_signal_number, g_signal_fire, g_cvar_get, g_cvar_set, g_decl,
                                           g_decl_class, g_cvar_archived, g_cvar_journal, g_map_setting, fake_create, fake_add, fake_run, fake_print, fake_each };

/* Invoke the real Lua entry for every command, including the refused entries. */
static int command_policy(lua_State *L)
{
    int i, allowed = 0;
    lua_getglobal(L, "console");
    for (i = 0; i < SH_API_COMMAND_POLICY_COUNT; i++) {
        const sh_api_command_policy *p = &SH_API_COMMAND_POLICY[i];
        int before = commands, ok;
        lua_getfield(L, -1, "run");
        lua_pushstring(L, p->name);
        ok = lua_pcall(L, 1, 1, 0) == LUA_OK;
        if (ok != p->run || commands - before != p->run) printf("command mismatch: %s\n", p->name);
        CHECK(ok == p->run && commands - before == p->run);
        if (ok) { CHECK(lua_toboolean(L, -1)); allowed++; }
        lua_pop(L, 1);
    }
    CHECK(allowed == 40);
    return 0;
}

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
    g_signals[0] = 0;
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

static void test_events(void)
{
    run("api = 1\n"
        "local d, o = ent(0), ent(1)\n"
        "d:run_event('setOrigin', { x = 1, y = 2, z = 3 })\n"
        "o:run_event('activate', d)\n"
        "o:run_event('activate', nil)\n"
        "o:run_event('damage', decl('snapAIEncounter', native('enc/baron')), { pitch = 0, yaw = 90, roll = 0 }, 12.5, 2, d, true)\n"
        "d:run_event('ae_sound', decl('snapAIEncounter', 'enc/tyrant'))\n"
        "d:run_event('ae_sound', nil)\n"
        "d:run_event('setColor', { r = 1, g = 0.5, b = 0 })\n"
        "d:run_event('setColor', { 0, 0, 1, 0.25 })\n"
        "d:run_event('notice_hit', o, 7)\n"
        "d:run_event('ae_playAnim', 'combat/attack', 'go', 'hand_r')\n"
        "print('posted', d:queue_event('activate', o))\n"
        "print('health', d:run_event('getHealth'))\n"
        "print('name', d:run_event('getName'))\n"
        "print('enemy', d:run_event('getEnemy') == o)\n"
        "print('decl', d:run_event('getDamageDecl'))\n"
        "local a = d:run_event('getAngles') print('angles', a.pitch, a.yaw, a.roll)\n"
        "print('on', d:run_event('isOn'))\n"
        "print('nothing', d:run_event('setOrigin', { 0, 0, 0 }))\n"
        "local function kinds(n) local k = {} for i,a in ipairs(events.info(n).args) do k[i]=a.type end return table.concat(k, ',') end\n"
        "print('args', kinds('damage'), #events.info('getHealth').args, kinds('ae_sound'), events.info('nope'))\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(g_events, "setOrigin@own(v1 2 3);"));
    CHECK(has(g_events, "activate@other(E:own);activate@other(E:none);"));
    CHECK(has(g_events, "damage@other(d:enc/baron,a0 90 0,12.5,2,E:own,1);"));
    CHECK(has(g_events, "ae_sound@own(-,d:mods/" SALT "/enc/tyrant);ae_sound@own(-,d:none);"));
    CHECK(has(g_events, "setColor@own(c1 0.5 0 1);setColor@own(c0 0 1 0.25);"));
    CHECK(has(g_events, "notice_hit@own(r:other,7);"));
    CHECK(has(g_events, "ae_playAnim@own(-,1'combat/attack',s'go',2'hand_r');"));
    CHECK(has(g_events, "post activate@own(E:other);"));
    CHECK(has(log_now(), "posted\ttrue"));
    CHECK(has(g_log, "health\t75.5"));
    CHECK(has(g_log, "name\tboss"));
    CHECK(has(g_log, "enemy\ttrue"));
    CHECK(has(g_log, "decl\tenc/baron"));
    CHECK(has(g_log, "angles\t1.0\t90.0\t0.0"));
    CHECK(has(g_log, "on\t1"));
    CHECK(has(g_log, "nothing\ttrue"));
    CHECK(has(g_log, "args\tdecl:idDecl,angles,number,number,entity,boolean\t0\tdecl:idDecl\tnil"));

    refused("api = 1\nent(0):run_event('explodeNow')\n", "\"run_event\" found no event named explodeNow in the game");
    refused("api = 1\nent(0):run_event('setOrigin')\n", "\"run_event\" got 0 values for setOrigin, which takes 1 (position)");
    refused("api = 1\nent(0):run_event('getHealth', 1, 2)\n", "\"run_event\" got 2 values for getHealth, which takes 0 (nothing)");
    refused("api = 1\nent(0):run_event('setOrigin', 'here')\n", "\"run_event\" needs a position as value 1 of setOrigin, got text");
    refused("api = 1\nent(0):run_event('activate', 5)\n", "\"run_event\" needs an entity as value 1 of activate, got a number");
    refused("api = 1\nent(0):run_event('notice_hit', nil, 1)\n",
            "\"run_event\" needs an entity that is still in the map as value 1 of notice_hit");
    refused("api = 1\nent(0):run_event('notice_hit', ent(1), 1.5)\n",
            "\"run_event\" needs a whole number as value 2 of notice_hit, got a number");
    refused("api = 1\nent(0):run_event('ae_sound', 'snd')\n", "\"run_event\" needs a decl as value 1 of ae_sound, got text");
    refused("api = 1\nent(0):queue_event('notice_PlayerDeath', ent(1), 1, 2, 3, 4)\n",
            "\"queue_event\" cannot send notice_PlayerDeath: value 5 is of a kind only the game makes");
}

static void test_signals(void)
{
    run("api = 1\n"
        "local d, o = ent(0), ent(1)\n"
        "print(d:signal('ai_killed', o), o:signal('SNAP_EVENT_TRIGGER_TOUCHED'))\n"
        "on.signal('AI_Killed', function(e, by) print('killed', e == d, by == o) end)\n"
        "on.signal('snap_event_trigger_touched', function(e, by) print('touched', e == o, by) end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "true\ttrue"));
    CHECK(has(g_signals, "own:2:other;other:53:none;"));
    sh_script_game_signal_seen(&g_own, "ai_killed", &g_other);
    sh_script_game_signal_seen(&g_other, "trigger_touched", NULL);
    sh_script_game_signal_seen(&g_other, "map_start", NULL);        /* nobody handles it */
    sh_script_api_frame();
    sh_script_tick(5.016, 0.016);
    CHECK(has(log_now(), "killed\ttrue\ttrue"));
    CHECK(has(g_log, "touched\ttrue\tnil"));

    refused("api = 1\nent(0):signal('door_opened')\n", "\"signal\" cannot send door_opened: the signal list");
    refused("api = 1\non.signal('door_opened', function() end)\n",
            "\"on.signal\" cannot observe door_opened: the signal list");
    refused("api = 1\non.signal('ai_killed')\n", "\"on.signal\" needs a function as its second value, got nothing");
    refused("api = 1\nent(0):signal('ai_killed', 'me')\n", "\"signal\" needs the activator as an entity, got string");

    /* the exports the snapmap module calls */
    CHECK(sh_script_game_signal_number("trigger_touched") == 53);
    CHECK(sh_script_game_signal_number("door_opened") == -1);
    CHECK(sh_script_game_signal_number(NULL) == -2);
    g_signals[0] = 0;
    CHECK(sh_script_game_signal_fire(&g_other, 2, &g_own) == 1 && has(g_signals, "other:2:own;"));
    CHECK(sh_script_game_signal_fire(NULL, 2, NULL) == 0 && sh_script_game_signal_fire(&g_own, -1, NULL) == 0);
    CHECK(sh_script_game_map_setting(SALT, "other") == 1 && sh_script_game_map_setting(SALT, "night") == 0);
    CHECK(sh_script_game_map_setting(NULL, "other") == -1);
    sh_script_api_game_set(NULL);
    CHECK(sh_script_game_signal_number("ai_killed") == -2 && sh_script_game_map_setting(SALT, "other") == -1);
    CHECK(sh_script_game_signal_fire(&g_own, 2, NULL) == 0);
    sh_script_api_game_set(&k_gops);
}

static int req_set(void *context, const char *name, const char *value)
{
    (void)context;
    return g_cvar_set(name, value);
}

static void require_value(const char *name, const char *value)
{
    char *before = g_cvar_get(name);
    CHECK(before && sh_map_cvar_hold(SH_CVAR_REQUIREMENT, name, before, value, req_set, NULL) == 1);
    free(before);
    sh_map_cvars_flush();
}

static void test_cvars(void)
{
    run("api = 1\nprint('map values', game.map_setting('night'), game.map_setting('other'), game.map_setting('unset'))\n");
    CHECK(has(log_now(), "map values\tfalse\ttrue\tfalse"));
    run("api = 1\n"
        "print('read', console.get('g_gravity'), console.get('ai_name'), console.get('g_scale'), math.type(console.get('g_gravity')))\n"
        "print('set', console.set('g_gravity', 400), console.set('ai_name', 'tyrant'), console.set('g_scale', true))\n"
        "console.set('g_gravity', 300)\n"
        "print('now', console.get('g_gravity'), console.get('ai_name'), console.get('g_scale'))\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "read\t1066\tdoom\t0.5\tinteger"));
    CHECK(has(g_log, "set\ttrue\ttrue\ttrue"));
    CHECK(has(g_log, "now\t300\ttyrant\t1"));
    CHECK(!strcmp(g_cvars_fake[0].value, "300"));
    sh_script_map_end();                                 /* put back as they were before the map */
    CHECK(!strcmp(g_cvars_fake[0].value, "1066") && !strcmp(g_cvars_fake[1].value, "doom") && !strcmp(g_cvars_fake[2].value, "0.5"));

    /* a cvar the player, the console or a mod's requirement changed after the script's set stays theirs; one still at
     * the script's value is put back */
    run("api = 1\nconsole.set('g_gravity', 400) console.set('ai_name', 'tyrant')\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(strstr(g_journal, "g_gravity") && strstr(g_journal, "ai_name"));
    cvar_put("g_gravity", "800");                        /* the player's own change, after the script's */
    sh_script_map_end();
    CHECK(!strcmp(g_cvars_fake[0].value, "800") && !strcmp(g_cvars_fake[1].value, "doom"));
    CHECK(g_journal[0] == 0);                            /* nothing owed once the map ended */
    cvar_put("g_gravity", "1066");

    /* Transient mod requirements restore on exit without a disk write.
     * An unknown setting must stay in the journal, but cannot be applied
     * during recovery without confirmation that the game saves it. */
    int writes = g_journaled;
    require_value("g_gravity", "500");
    CHECK(!strcmp(g_cvars_fake[0].value, "500") && g_journaled == writes && !g_journal[0]);
    sh_map_cvars_end(SH_CVAR_REQUIREMENT, g_cvar_get, req_set, NULL);
    CHECK(!strcmp(g_cvars_fake[0].value, "1066") && g_journaled == writes);
    g_archived = -1;
    require_value("g_gravity", "500");
    CHECK(strstr(g_journal, "g_gravity") && sh_script_game_cvar_recover(g_journal) == 0);
    sh_map_cvars_end(SH_CVAR_REQUIREMENT, g_cvar_get, req_set, NULL);
    CHECK(!strcmp(g_cvars_fake[0].value, "1066") && !g_journal[0]);

    /* Saved settings are never held by scripts. Requirement journal recovery
     * still owns archived cvars and preserves later player changes. */
    g_archived = 1;
    refused("api = 1\nconsole.set('g_gravity', 1)\n", "the game saves this setting");
    require_value("g_gravity", "500");
    CHECK(strstr(g_journal, "\"was\":\"1066\",\"set\":\"500\""));
    writes = g_journaled;
    require_value("g_scale", "2");
    CHECK(g_journaled == writes && !strstr(g_journal, "g_scale") && strstr(g_journal, "g_gravity"));
    cvar_put("g_gravity", "800");
    CHECK(sh_script_game_cvar_recover(g_journal) == 0);
    sh_map_cvars_end(SH_CVAR_REQUIREMENT, g_cvar_get, req_set, NULL);
    CHECK(!strcmp(g_cvars_fake[0].value, "800") && !g_journal[0]);
    cvar_put("g_gravity", "1066");

    require_value("ai_name", "quoted}\"value");
    CHECK(sh_script_game_cvar_recover(g_journal) == 1 && !strcmp(g_cvars_fake[1].value, "doom"));
    sh_map_cvars_end(SH_CVAR_REQUIREMENT, g_cvar_get, req_set, NULL);

    /* DOOM omits an archived value equal to its default when writing the cfg. */
    cvar_put("g_gravity", "900");
    require_value("g_gravity", "1066");
    CHECK(sh_script_game_cvar_recover(g_journal) == 1 && !strcmp(g_cvars_fake[0].value, "900"));
    sh_map_cvars_end(SH_CVAR_REQUIREMENT, g_cvar_get, req_set, NULL);
    cvar_put("g_gravity", "1066");
    cvar_put("g_scale", "2");
    CHECK(sh_script_game_cvar_recover("{\"format\":1,\"cvars\":[{\"name\":\"g_scale\",\"was\":\"1\",\"set\":\"2\"}]}") == 0);
    cvar_put("g_scale", "0.5");

    /* a name of any length is the game's to look up (no cap of the product's own) */
    {
        char body[1200];
        char longname[1000];
        memset(longname, 'x', sizeof longname - 1);
        longname[sizeof longname - 1] = 0;
        _snprintf_s(body, sizeof body, _TRUNCATE, "api = 1\nassert(console.get('%s') == nil)\n", longname);
        run(body); CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    }

    /* a quit or crash mid-map: the journal puts back what the game kept in its saved settings (a non-default value) */
    cvar_put("g_gravity", "400");                        /* saved settings: the script's value came back with the game */
    cvar_put("g_scale", "0.5");                          /* not saved: back at its default, not the script's 2 */
    CHECK(sh_script_game_cvar_recover("{\"format\":1,\"cvars\":[{\"name\":\"g_gravity\",\"was\":\"900\",\"set\":\"400\"},"
                                      "{\"name\":\"g_scale\",\"was\":\"0.25\",\"set\":\"2\"},"
                                      "{\"name\":\"g_nope\",\"was\":\"1\",\"set\":\"2\"}]}") == 1);
    CHECK(!strcmp(g_cvars_fake[0].value, "900") && !strcmp(g_cvars_fake[2].value, "0.5"));
    CHECK(sh_script_game_cvar_recover(NULL) == 0 && sh_script_game_cvar_recover("not json") == 0);
    cvar_put("g_gravity", "1066");

    g_archived = 0;
    run("api = 1\nassert(console.get('g_nope') == nil and console.get('fs_basepath') == nil)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    refused("api = 1\nconsole.set('g_locked', '2')\n", "\"console.set\" cannot set g_locked: the game only takes it when it starts");
    refused("api = 1\nconsole.set('logFile', '2')\n", "console.set cannot change logFile");
    refused("api = 1\nconsole.set('g_gravity', {})\n", "\"console.set\" needs the value as a number, true or false, or text, got a table");
    sh_script_map_end();

    /* Map-authored idTarget_Cvar and idTarget_Command CVar mutations on a
     * scriptless map restore to the player's pre-map settings on mid-map exit
     * (even when the map's own reset node later wrote a hardcoded default),
     * preserve manual player console edits, and flush archived settings to the
     * startup crash journal. */
    g_archived = 1;
    cvar_put("g_gravity", "110");
    cvar_put("g_scale", "0.75");
    CHECK(!sh_script_game_target_cvars_running());
    {
        char *b_grav = sh_script_game_cvar_read("g_gravity");
        char *b_scale = sh_script_game_cvar_read("g_scale");
        CHECK(b_grav && !strcmp(b_grav, "110") && b_scale && !strcmp(b_scale, "0.75"));
        cvar_put("g_gravity", "70");
        cvar_put("g_scale", "0.25");
        CHECK(sh_script_game_target_cvar_note("g_gravity", b_grav, "70") == 1);
        CHECK(sh_script_game_target_cvar_note("g_scale", b_scale, "0.25") == 1);
        sh_map_cvars_flush();
        free(b_grav);
        free(b_scale);
    }
    CHECK(sh_script_game_target_cvars_running());
    CHECK(strstr(g_journal, "\"name\":\"g_gravity\",\"was\":\"110\",\"set\":\"70\""));
    /* Map's own cleanup node writes hardcoded stock default "80" instead of player's "110". */
    cvar_put("g_gravity", "80");
    CHECK(sh_script_game_target_cvar_note("g_gravity", "70", "80") == 1);
    sh_map_cvars_flush();
    CHECK(strstr(g_journal, "\"name\":\"g_gravity\",\"was\":\"110\",\"set\":\"80\""));
    /* Player manually edits g_scale in the console mid-map; map teardown keeps player's edit
     * while restoring g_gravity back to 110. */
    cvar_put("g_scale", "1.25");
    sh_script_game_map_cvars_end();
    CHECK(!sh_script_game_target_cvars_running());
    CHECK(!strcmp(g_cvars_fake[0].value, "110") && !strcmp(g_cvars_fake[2].value, "1.25"));
    CHECK(!g_journal[0]);
    g_archived = 0;
    cvar_put("g_gravity", "1066");
    cvar_put("g_scale", "0.5");
}

static void test_decls(void)
{
    run("api = 1\n"
        "local mine, stock = decl('snapAIEncounter', 'enc/tyrant'), decl('snapAIEncounter', native('enc/baron'))\n"
        "print('names', mine:name(), stock:name(), mine:type())\n"
        "print('values', mine:get('value'), stock:get('value'), mine:get().value, #mine:fields())\n"
        "print('same', mine == decl('snapAIEncounter', 'enc/tyrant'), mine == stock)\n"
        "mine:set('value', 20) stock:set('value', 30) stock:set('value', 31)\n"
        "print('after', mine:get('value'), stock:get('value'))\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "names\tmods/" SALT "/enc/tyrant\tenc/baron\tsnapAIEncounter"));
    CHECK(has(g_log, "values\t9\t4\t9\t2"));
    CHECK(has(g_log, "same\ttrue\tfalse"));
    CHECK(has(g_log, "after\t20\t31"));
    CHECK(g_enc.value == 20 && g_enc2.value == 31);
    sh_script_map_end();                                 /* a decl outlives the map: put back */
    CHECK(g_enc.value == 9 && g_enc2.value == 4);

    refused("api = 1\ndecl('snapAIEncounter', 'enc/none')\n",
            "\"decl\" found no snapAIEncounter decl \"enc/none\" in this mod; a decl of the game is decl(type, native(name))");
    refused("api = 1\ndecl('snapAIEncounter', native('enc/none'))\n", "\"decl\" found no snapAIEncounter decl named enc/none in the game");
    refused("api = 1\ndecl('weird', native('enc/baron')):get('value')\n",
            "\"get\" cannot look inside a weird decl: the game does not describe that type");
    refused("api = 1\ndecl('snapAIEncounter', 'enc/tyrant'):set('valu', 1)\n",
            "\"set\" could not write \"valu\": idDeclSnapAIEncounter has no field named valu");
    CHECK(g_enc.value == 9);
}

/* The restore finds a decl again by its class and name. */
static void *o_res_find(void *c, const char *cls, const char *name)
{
    (void)c;
    if (strcmp(cls, "idDeclSnapAIEncounter")) return NULL;
    return !strcmp(name, g_enc.name) ? (void *)&g_enc : !strcmp(name, g_enc2.name) ? (void *)&g_enc2 : NULL;
}

static void *h_resolve(uint32_t id) { return f_resolve(id); }

static int bound_event(lua_State *L)
{
    static const sh_api_binding b = { SH_API_BIND_EVENT, 0, SH_API_FORM_METHOD, 0, "read_health", "getHealth" };
    return sh_script_bound_call(L, &b);
}
static int bound_field(lua_State *L)
{
    static const sh_api_binding b = { SH_API_BIND_FIELD, 0, SH_API_FORM_METHOD, 0, "spawned", "idAI2.spawned" };
    return sh_script_bound_call(L, &b);
}
static int bound_cvar(lua_State *L)
{
    static const sh_api_binding b = { SH_API_BIND_CVAR, 0, SH_API_FORM_GLOBAL, 0, "gravity", "g_gravity" };
    return sh_script_bound_call(L, &b);
}
static const void *typed_def(const char *name)
{
    static const sh_evbus_def def = { "activate", "e", "idPlayer*;", "activator;", NULL, 0, {0}, 1 };
    return !strcmp(name, def.name) ? &def : NULL;
}
static const char *hands_class(const void *obj)
{
    return obj == player.bytes + 0x17078 ? "idHands" : "idPlayer";
}
static int is_player(void *obj, const char *cls)
{
    return obj == &g_own && !strcmp(cls, "idPlayer");
}
static int answers(const void *obj, const void *def)
{
    return def && obj == player.bytes + 0x17078;
}
static void test_services(void)
{
    const char *argv[] = { SALT "_hello", "one", "two" };
    sh_script_event_bus_ops typed = {0};
    run("api = 1\n"
        "assert(bound_event(ent(0)) == 75.5 and bound_field(ent(0)) == false and bound_cvar() == 1066)\n"
        "local d = create_decl('snapAIEncounter', 'enc/new', { value = 12 }); assert(d:name() and d:exists() and d:class() == 'idDeclSnapAIEncounter')\n"
        "assert(console.command('hello', function(a) print('args', a[1], a[2]) end, 'Print arguments'))\n"
        "assert(console.run('" SALT "_hello user'))\n"
        "assert(not pcall(console.run, 'missing') and not pcall(console.run, 'bad; bad'))\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    if (sh_script_status(SALT) != SH_SCRIPT_RUNNING) printf("%s\n", stop_now());
    CHECK(creates == 1 && adds == 1 && sh_script_decl_created(&g_made));
    sh_script_command_dispatch(3, argv);
    sh_script_tick(5.016, 0.016);
    CHECK(has(log_now(), "args\tone\ttwo"));
    sh_script_set_remote_peers(one_remote);
    CHECK(sh_script_remote_peers_known() && sh_script_api_spawn_refusal(&g_made) && !sh_script_api_spawn_refusal(&g_enc));
    sh_script_set_remote_peers(NULL);
    sh_script_map_end();
    sh_script_command_dispatch(3, argv);
    CHECK(!strcmp(inactive, SALT "_hello belongs to a mod that is not in this map"));
    run("api = 1\nassert(create_decl('snapAIEncounter', 'enc/new', '{}'))\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING && creates == 1);
    refused("api = 1\ncreate_decl('weird', 'test', '{}')\n", "cannot create weird");
    sh_script_set_realm(SH_API_REALM_CLIENT);
    refused("api = 1\nconsole.run('killMonsters')\n", "cannot run an engine command on a client");
    refused("api = 1\nconsole.set('g_scale',2)\n", "in this shared session");
    refused("api = 1\nconsole.set('g_gravity',0)\n", "in this shared session");
    CHECK(!sh_script_game_requirement_allowed("g_scale", "1") && sh_script_game_requirement_allowed("ai_name", "doom"));
    CHECK(sh_script_game_requirement_allowed("g_useResourceBlackList", "0"));
    CHECK(!sh_script_game_requirement_allowed("g_useResourceBlackList", "1"));
    sh_script_set_realm(SH_API_REALM_SERVER);
    cvar_put("g_scale", "0.5");
    run("api = 1\nassert(console.set('g_scale',2))\n");
    CHECK(!strcmp(g_cvars_fake[2].value, "2"));
    sh_script_set_remote_peers(one_remote);
    sh_script_tick(5.016, 0.016);
    CHECK(!strcmp(g_cvars_fake[2].value, "0.5"));
    refused("api = 1\nconsole.set('g_scale',2)\n", "in this shared session");
    refused("api = 1\nconsole.run('killMonsters')\n", "in a shared session");
    sh_script_set_remote_peers(NULL);
    sh_script_set_realm(SH_API_REALM_SERVER);
    typed.find_def = typed_def;
    sh_script_event_bus_set_ops(&typed);
    run("api = 1\nlocal v = events.info('activate'); assert(v.args[1].class == 'idPlayer' and v.call == 'both')\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    refused("api = 1\nent(0):run_event('activate', ent(1))\n", "needs a idPlayer");
    {
        unsigned char *hands = player.bytes + 0x17078;
        void *owner = &g_own;
        uint32_t id = ID_OWN;
        memcpy(hands + SH_EVBUS_HANDS_OWNER, &owner, sizeof owner);
        typed.object_class = hands_class;
        typed.responds_to = answers;
        g_engine_fake.is_class = is_player;
        sh_script_api_set_engine(&g_engine_fake);
        sh_script_event_bus_set_ops(&typed);
        run("api = 1\nassert(ent(0):run_event('activate', ent(0)))\n");
        CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING && hands_target == hands);
        CHECK(sh_script_event_bus_subject(hands, "idHands") == owner);
        memcpy(hands + SH_EVBUS_DEMON_HANDS_OWNER, &id, sizeof id);
        memcpy(hands + SH_EVBUS_DEMON_HANDS_OWNER + 8, &owner, sizeof owner);
        memcpy(hands + SH_EVBUS_DEMON_HORNS_OWNER, &id, sizeof id);
        memcpy(hands + SH_EVBUS_DEMON_HORNS_OWNER + 8, &owner, sizeof owner);
        CHECK(sh_script_event_bus_subject(hands, "idDemonPlayerHands") == owner);
        CHECK(sh_script_event_bus_subject(hands, "idDemonPlayerHorns") == owner);
        g_engine_fake.is_class = NULL;
        sh_script_api_set_engine(&g_engine_fake);
    }
    sh_script_event_bus_set_ops(NULL);
    run("api = 1\non.think('ai/tyrant', function(self,dt)\n"
        "  local d=self:data(); d.n=(d.n or 0)+1; print('think',d.n); assert(self:next_think(1))\nend)\n");
    sh_script_tick(5.1, 0.1);
    sh_script_tick(5.2, 0.1);
    CHECK(has(log_now(), "think\t1") && !strstr(g_log, "think\t2"));
    sh_script_tick(6.3, 1.1);
    CHECK(has(log_now(), "think\t2"));
    sh_policy_override(SH_POLICY_EVENT, NULL, 0);
    refused("api = 1\nent(0):run_event('notice_hit', ent(1), 1)\n", "cannot send notice_hit");
}

static void test_variables(void)
{
    const char *set[] = { SALT "_rate", "7" };
    const char *bad[] = { SALT "_rate", "12" };
    const char *flag[] = { SALT "_enabled", "1" };
    run("api = 1\n"
        "command_policy()\n"
        "assert(console.variable('rate', 3, {type='integer',min=1,max=9,description='Steps per tick'}))\n"
        "assert(console.variable('enabled',false) and console.variable('title','Alpha'))\n"
        "assert(console.get('rate')==3 and console.set('" SALT "_rate', 5) and console.get('rate')==5)\n"
        "assert(console.set('title','A B') and console.get('title')=='A B')\n"
        "assert(not pcall(console.set,'enabled',0) and not pcall(console.set,'rate',1.5))\n"
        "assert(not pcall(console.set,'rate',0) and not pcall(console.set,'rate',10))\n"
        "assert(not pcall(console.variable,'rate',1) and not pcall(console.command,'rate',print))\n"
        "assert(not pcall(console.variable,'g_gravity',0) and not pcall(console.variable,'bad name',0))\n"
        "assert(not pcall(console.variable,'bad',1,{min=2}) and not pcall(console.variable,'bad',1,{x=2}))\n"
        "assert(not pcall(console.variable,'bad',true,{type='number'}) and not pcall(console.variable,'bad',{}))\n"
        "run(function() assert(console.get('rate')==5); wait(0.03); print('vars',console.get('rate'),console.get('enabled')) end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    if (sh_script_status(SALT) != SH_SCRIPT_RUNNING) printf("%s\n", stop_now());
    sh_script_command_dispatch(2, flag);
    sh_script_command_dispatch(2, set);
    sh_script_tick(5.016, 0.016);
    CHECK(!strcmp(inactive, SALT "_rate = 7"));
    sh_script_command_dispatch(2, bad);
    sh_script_tick(5.032, 0.016);
    CHECK(strstr(inactive, "needs one value") && has(log_now(), "vars\t7\ttrue"));
    sh_script_command_dispatch(1, set);
    sh_script_tick(5.048, 0.016);
    CHECK(!strcmp(inactive, SALT "_rate = 7"));
    sh_script_map_end();
    sh_script_command_dispatch(2, set);
    CHECK(strstr(inactive, "not in this map"));
    run("api = 1\nassert(not pcall(console.run,'" SALT "_rate 4'))\n"
        "assert(console.variable('rate',2) and console.get('rate')==2)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING && adds == 4);
    sh_script_set_realm(SH_API_REALM_CLIENT);
    refused("api = 1\nconsole.variable('rate', 1)\n", "runs on the host");
    sh_script_set_realm(SH_API_REALM_SERVER);
}

static int both_list(void *ctx, const char *salt, sh_script_file_fn fn, void *fnctx)
{
    (void)ctx; (void)salt;
    fn(fnctx, "main.lua");
    return 1;
}
static int both_read(void *ctx, const char *salt, const char *path, char **out, size_t *len)
{
    (void)ctx; (void)path;
    *out = _strdup(!strcmp(salt, SALT)
        ? "api = 1\nassert(console.variable('rate',3))\n"
          "after(0,function() assert(console.get('rate')==3) end)\n"
        : "api = 1\nafter(0,function()\n"
          "assert(console.get('" SALT "_rate')==nil)\n"
          "assert(not pcall(console.set,'" SALT "_rate',7) and not pcall(console.run,'" SALT "_rate 7'))\n"
          "print('private') end)\n");
    *len = strlen(*out);
    return 1;
}
static void test_variable_ownership(void)
{
    sh_script_mod_desc mods[] = { { SALT, "Owner" }, { "peer0001", "Other" } };
    sh_script_source src = { NULL, both_list, both_read, src_release };
    sh_script_map_end();
    CHECK(sh_script_map_start(mods, 2, &src, 1, 0.0) == 2);
    sh_script_tick(0.016, 0.016);
    sh_script_tick(0.032, 0.016);
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING && sh_script_status("peer0001") == SH_SCRIPT_RUNNING);
    g_log[0] = 0;
    sh_script_log_read("peer0001", log_cat, NULL);
    CHECK(has(g_log, "private"));
    sh_script_map_end();
}

/* l_decl_list and l_decl_precache share the same read policy as decl(). */
static void test_decl_catalog(void)
{
    run("api = 1\n"
        "local t='snapAIEncounter'; local all=decl.list(t); assert(#all==2 and all[1]=='enc/baron')\n"
        "local own=decl.list(t,{mod=true,prefix='MODS/'}); assert(#own==1 and own[1]==all[2])\n"
        "assert(#decl.list(t,'enc/')==1 and #decl.list(t,{mod='other'})==0)\n"
        "assert(not pcall(decl.list,t,{mod='../'}) and not pcall(decl.list,t,{unknown=true}))\n"
        "assert(not pcall(decl.list,'unlisted') and not pcall(decl.precache,'unlisted','x'))\n"
        "assert(decl.precache(t,'enc/tyrant') and decl.precache(t,native(all[1])))\n"
        "assert(not decl.precache(t,'missing') and not pcall(decl.precache,t,'mods/other/x'))\n"
        "local d=decl(t,own[1]); assert(d:exists() and #decl:list(t)==2 and d:precache(t,'enc/tyrant'))\n"
        "replace_decl(); assert(not d:exists() and d:name()==nil and not pcall(d.get,d,'value'))\n"
        "assert(not pcall(d.set,d,'value',1) and not pcall(d.fields,d))\n");
    replaced = 0;
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    if (sh_script_status(SALT) != SH_SCRIPT_RUNNING) printf("%s\n", stop_now());
}

int main(void)
{
    static const sh_api_event_policy events[] = {
        { "activate", SH_API_CALL_BOTH, 1, 1 },
        { "ae_playAnim", SH_API_CALL_BOTH, 1, 1 },
        { "ae_sound", SH_API_CALL_BOTH, 1, 1 },
        { "damage", SH_API_CALL_BOTH, 1, 1 },
        { "getAngles", SH_API_CALL_BOTH, 1, 1 },
        { "getDamageDecl", SH_API_CALL_BOTH, 1, 1 },
        { "getEnemy", SH_API_CALL_BOTH, 1, 1 },
        { "getHealth", SH_API_CALL_BOTH, 1, 1 },
        { "getName", SH_API_CALL_BOTH, 1, 1 },
        { "isOn", SH_API_CALL_BOTH, 1, 1 },
        { "notice_PlayerDeath", SH_API_CALL_BOTH, 1, 1 },
        { "notice_hit", SH_API_CALL_BOTH, 1, 1 },
        { "setColor", SH_API_CALL_BOTH, 1, 1 },
        { "setOrigin", SH_API_CALL_BOTH, 1, 1 },
    };
    static const sh_api_event_policy signals[] = {
        { "ai_killed", SH_API_CALL_BOTH, 1 }, { "trigger_touched", SH_API_CALL_BOTH, 1 }
    };
    static const sh_api_decl_policy decls[] = { { "snapAIEncounter", 1, 1, 1 }, { "weird", 1 } };
    static const sh_api_field_policy fields[] = { { "snapAIEncounter", SH_API_ACCESS_WRITE_RESTORE } };
    static const sh_api_cvar_policy cvars[] = {
        { "ai_name", SH_API_ACCESS_WRITE_RESTORE, SH_API_REALM_CLIENT }, { "g_gravity", SH_API_ACCESS_WRITE_RESTORE },
        { "g_locked", SH_API_ACCESS_WRITE_RESTORE }, { "g_scale", SH_API_ACCESS_WRITE_RESTORE, SH_API_REALM_SHARED }
    };
    sh_policy_override(SH_POLICY_SIGNAL, signals, 2);
    sh_policy_override(SH_POLICY_DECL, decls, 2);
    sh_policy_override(SH_POLICY_DECL_FIELD, fields, 1);
    sh_policy_override(SH_POLICY_CVAR, cvars, 4);
    sh_policy_override(SH_POLICY_EVENT, events, sizeof events / sizeof *events);

    g_engine_fake.resolve = f_resolve;
    g_engine_fake.spawn_id = f_spawn_id;
    g_engine_fake.slots = f_slots;
    g_engine_fake.slot_spawn_id = f_slot_spawn_id;
    g_engine_fake.kind = f_kind;
    g_engine_fake.event = f_event;
    g_engine_fake.event_format = f_event_format;
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "ent", t_ent);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "command_policy", command_policy);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "replace_decl", replace_decl);
    sh_script_api_set_engine(&g_engine_fake);
    sh_script_api_install(NULL, 0, NULL);
    sh_script_api_reflect_register();
    sh_script_api_reflect_set(&H, &k_rops);
    sh_script_api_game_register();
    sh_script_snapmap_register();
    sh_script_api_game_set(&k_gops);
    sh_script_handles_set_resolver(h_resolve);

    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "bound_event", bound_event);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "bound_field", bound_field);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "bound_cvar", bound_cvar);
    test_events();
    test_signals();
    test_cvars();
    test_services();
    test_variables();
    test_variable_ownership();
    test_decl_catalog();
    test_decls();
    sh_script_map_end();
    CHECK(sh_script_bytes_in_use() == 0);
    printf(g_fail ? "script_api_game_test: FAILED\n" : "script_api_game_test: ok\n");
    return g_fail;
}
