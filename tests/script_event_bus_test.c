/* script_event_bus_test.c -- offline pure-C unit tests and micro-benchmark for
 * Phase 2 Lane K0: Universal O(1) Event Receive Bus (on.event).
 *
 * Covers:
 *   1. Zero-hook fast-path (bitmask clear, orig called directly)
 *   2. Filtered dispatch: wildcard (nil), entity handle, class/subclass string,
 *      entityDef string, and non-entity idClass* receiver (passes nil)
 *   3. Argument decoding: int, bool, float, vec3, angles, color, entity ('e'/'r'),
 *      string ('s'/'1'/'2'), decl ('d'), safe nil for '4'/'7'
 *   4. Filter / suppression semantics: return false suppresses orig (zeroes and
 *      returns retbuf) & short-circuits later handlers; nil/true lets orig run
 *   5. Multi-mod filter chaining + single-mod error isolation (__gc cleanup)
 *   6. Unhooking via handle:remove(), on.unhook(handle), on.unhook("event", handle)
 *   7. Loud Lua error on unknown event_name and invalid arguments
 *   8. Re-entrancy: nested different event dispatches cleanly; self-recursion on
 *      same (self, evnum) breaks cleanly; mutual recursion bounded by MAX_DEPTH
 *   9. Main-thread safety: background Win32 thread safely bypasses Lua -> orig
 *  10. Mandatory map_end teardown: zeroes g_evbus_any, 512-byte bitmask, and Lua heap
 *  11. Micro-benchmark: zero-hook and 50-hook unfiltered overhead */
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/script_event_bus.h"
#include "script/script_handles.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

typedef struct fake_ent {
    uint32_t    id;
    int         alive;
    int         kind;
    const char *cls;
    const char *def;
} fake_ent;

/* A non-entity idClass whose bytes mimic an entity number to test round-trip verification. */
typedef struct fake_non_entity {
    void    *vtable;
    uint32_t bogus_id; /* intentionally matches g_ents[0].id */
} fake_non_entity;

typedef struct fake_decl {
    void       *vtable;
    const char *name;
} fake_decl;

static fake_ent g_ents[4];
static fake_non_entity g_non_ent = { NULL, 1u };
static fake_decl g_damage_decl = { NULL, "damage/fire/bfg" };

/* Fake event registry (60 events so we can register 50 hooks in the micro-benchmark). */
static sh_evbus_def g_evdefs[64];
static char g_evnames[64][32];
static int g_nevdefs = 0;

static void add_evdef(uint32_t num, const char *name, const char *fmt)
{
    sh_evbus_def *d = &g_evdefs[g_nevdefs];
    memset(d, 0, sizeof *d);
    strncpy_s(g_evnames[g_nevdefs], sizeof g_evnames[0], name, _TRUNCATE);
    d->name = g_evnames[g_nevdefs];
    d->format_spec = fmt;
    d->numargs = (int32_t)strlen(fmt);
    d->eventnum = num;
    g_nevdefs++;
}

static sh_evbus_def *evdef_by_name(const char *name)
{
    int i;
    for (i = 0; i < g_nevdefs; i++)
        if (_stricmp(g_evdefs[i].name, name) == 0) return &g_evdefs[i];
    return NULL;
}

static int f_resolve_event(const char *name, uint32_t *out_evnum, const char **out_canonical)
{
    sh_evbus_def *d = evdef_by_name(name);
    if (!d) return 0;
    if (out_evnum) *out_evnum = d->eventnum;
    if (out_canonical) *out_canonical = d->name;
    return 1;
}

static const char *f_decl_name(const void *decl)
{
    return decl ? ((const fake_decl *)decl)->name : NULL;
}

static void *f_resolve(uint32_t id)
{
    int i;
    for (i = 0; i < 4; i++)
        if (g_ents[i].alive && g_ents[i].id == id) return &g_ents[i];
    return NULL;
}

static uint32_t f_spawn_id(void *ent)
{
    if (!ent) return SH_SCRIPT_SPAWN_ID_NONE;
    if (ent == (void *)&g_non_ent) return g_non_ent.bogus_id; /* mimics entity 0's id! */
    return ((fake_ent *)ent)->id;
}

static int f_kind(void *ent) { return ent ? ((fake_ent *)ent)->kind : SH_SCRIPT_KIND_GONE; }
static int f_slots(void) { return 4; }
static uint32_t f_slot_sid(int n) { return (n >= 0 && n < 4 && g_ents[n].alive) ? g_ents[n].id : SH_SCRIPT_SPAWN_ID_NONE; }
static const char *f_class_name(void *ent) { return ent ? ((fake_ent *)ent)->cls : NULL; }
static int f_is_class(void *ent, const char *cls)
{
    const char *own = ent ? ((fake_ent *)ent)->cls : NULL;
    if (!own || !cls) return 0;
    if (!_stricmp(own, cls) || !_stricmp(cls, "idEntity")) return 1;
    if (!_stricmp(own, "idAI2") && !_stricmp(cls, "idActor")) return 1;
    return 0;
}
static int f_def_name(void *ent, char *out, size_t cap)
{
    const char *def = ent ? ((fake_ent *)ent)->def : NULL;
    if (!def || !out || !cap) return 0;
    strncpy_s(out, cap, def, _TRUNCATE);
    return 1;
}

static volatile LONG g_orig_calls = 0;
static void *fake_orig(void *self, void *retbuf, const void *ev, const void *args)
{
    (void)self; (void)ev; (void)args;
    InterlockedIncrement(&g_orig_calls);
    if (retbuf) {
        sh_evbus_arg *r = (sh_evbus_arg *)retbuf;
        r->type = 'i';
        r->value = 777;
    }
    return retbuf;
}

/* Lua helper: fire_ev(ent_or_nil, ev_name) invokes sh_script_event_bus_intercept synchronously
 * to test re-entrancy (a Lua handler calling back into ProcessEventArgPtr). */
static int l_test_fire(lua_State *L)
{
    void *target = NULL;
    const char *name;
    sh_evbus_def *d;
    sh_evbus_arg ret;
    if (!lua_isnil(L, 1)) target = sh_script_api_entity(L, 1, "fire_ev", NULL);
    name = luaL_checkstring(L, 2);
    d = evdef_by_name(name);
    if (!d) return luaL_error(L, "unknown test event %s", name);
    memset(&ret, 0, sizeof ret);
    sh_script_event_bus_intercept(target, &ret, d, NULL, fake_orig);
    lua_pushinteger(L, ret.type == 'i' ? (lua_Integer)ret.value : 0);
    return 1;
}

static int l_test_ent(lua_State *L)
{
    int idx = (int)luaL_checkinteger(L, 1);
    if (idx < 0 || idx >= 4 || !g_ents[idx].alive) { lua_pushnil(L); return 1; }
    sh_script_api_push_engine_entity(L, &g_ents[idx]);
    return 1;
}

/* Multi-mod script source */
static const char *g_src_a = NULL;
static const char *g_src_b = NULL;

static int src_list(void *c, const char *salt, sh_script_file_fn fn, void *fc)
{
    (void)c;
    if (!strcmp(salt, "moda") && g_src_a) { fn(fc, "main.lua"); return 1; }
    if (!strcmp(salt, "modb") && g_src_b) { fn(fc, "main.lua"); return 1; }
    return 0;
}
static int src_read(void *c, const char *salt, const char *rel, char **out, size_t *len)
{
    const char *s = !strcmp(salt, "moda") ? g_src_a : (!strcmp(salt, "modb") ? g_src_b : NULL);
    (void)c;
    if (!s || strcmp(rel, "main.lua")) return 0;
    *len = strlen(s);
    *out = _strdup(s);
    return 1;
}
static void src_rel(void *c, char *p) { (void)c; free(p); }
static const sh_script_source g_src = { NULL, src_list, src_read, src_rel };

static char g_log_buf[32768];
static void log_cb(void *ctx, const char *line)
{
    (void)ctx;
    if (strlen(g_log_buf) + strlen(line) + 2 < sizeof g_log_buf) {
        strcat_s(g_log_buf, sizeof g_log_buf, line);
        strcat_s(g_log_buf, sizeof g_log_buf, "\n");
    }
}
static const char *read_log(const char *salt)
{
    g_log_buf[0] = 0;
    sh_script_log_read(salt, log_cb, NULL);
    return g_log_buf;
}

static void start_one(const char *script)
{
    sh_script_mod_desc m = { "moda", "Mod A" };
    sh_script_map_end();
    g_src_a = script;
    g_src_b = NULL;
    g_orig_calls = 0;
    CHECK(sh_script_map_start(&m, 1, &g_src, 1, 0.0) == 1);
}

static void start_two(const char *sa, const char *sb)
{
    sh_script_mod_desc m[2] = { { "moda", "Mod A" }, { "modb", "Mod B" } };
    sh_script_map_end();
    g_src_a = sa;
    g_src_b = sb;
    g_orig_calls = 0;
    CHECK(sh_script_map_start(m, 2, &g_src, 1, 0.0) == 2);
}

static int bitmask_all_zero(void)
{
    const uint8_t *m = sh_script_event_bus_mask();
    size_t i;
    for (i = 0; i < SH_EVBUS_MASK_BYTES; i++)
        if (m[i] != 0) return 0;
    return 1;
}

/* ---- 1. Zero-hook fast-path -------------------------------------------- */
static void test_zero_hook_fast_path(void)
{
    sh_evbus_def *act = evdef_by_name("activate");
    sh_evbus_arg ret;
    sh_script_map_end();
    CHECK(!sh_script_event_bus_active());
    CHECK(bitmask_all_zero());
    g_orig_calls = 0;
    memset(&ret, 0, sizeof ret);
    CHECK(sh_script_event_bus_intercept(&g_ents[0], &ret, act, NULL, fake_orig) == &ret);
    CHECK(g_orig_calls == 1);
    CHECK(ret.type == 'i' && ret.value == 777);
}

/* ---- 2. Filtering: nil wildcard, entity handle, class, def, non-entity - */
static void test_filtering_and_non_entity(void)
{
    sh_evbus_def *act = evdef_by_name("activate");
    sh_evbus_def *unsub = evdef_by_name("setOrigin");
    sh_evbus_arg ret;

    start_one(
        "api = 1\n"
        "local p, imp, baron = test_ent(0), test_ent(1), test_ent(2)\n"
        "on.event(nil, 'Activate', function(e, args, name)\n"
        "    print('ANY', e == p, e == imp, e == nil, name)\n"
        "end)\n"
        "on.event(imp, 'activate', function(e, args, name)\n"
        "    print('ENT_IMP', e == imp, name)\n"
        "end)\n"
        "on.event('idActor', 'activate', function(e, args, name)\n"
        "    print('CLS_ACTOR', e == imp, e == baron)\n"
        "end)\n"
        "on.event('ai/demon/baron', 'activate', function(e, args, name)\n"
        "    print('DEF_BARON', e == baron)\n"
        "end)\n"
    );
    CHECK(sh_script_status("moda") == SH_SCRIPT_RUNNING);
    CHECK(sh_script_event_bus_active());
    CHECK(sh_script_event_bus_bit_set(act->eventnum));
    CHECK(!sh_script_event_bus_bit_set(unsub->eventnum));

    /* Unsubscribed event takes bitmask miss -> orig directly */
    sh_script_event_bus_intercept(&g_ents[0], &ret, unsub, NULL, fake_orig);
    CHECK(g_orig_calls == 1);

    /* Fire on Player (ents[0]): only ANY matches */
    sh_script_event_bus_intercept(&g_ents[0], &ret, act, NULL, fake_orig);
    CHECK(g_orig_calls == 2);

    /* Fire on Imp (ents[1], class idAI2 < idActor): ANY, ENT_IMP, CLS_ACTOR match */
    sh_script_event_bus_intercept(&g_ents[1], &ret, act, NULL, fake_orig);
    CHECK(g_orig_calls == 3);

    /* Fire on Baron (ents[2], class idAI2, def ai/demon/baron): ANY, CLS_ACTOR, DEF_BARON match */
    sh_script_event_bus_intercept(&g_ents[2], &ret, act, NULL, fake_orig);
    CHECK(g_orig_calls == 4);

    /* Fire on non-entity idClass whose +0x08 mimics entity 0: round-trip fails, passes nil! */
    sh_script_event_bus_intercept(&g_non_ent, &ret, act, NULL, fake_orig);
    CHECK(g_orig_calls == 5);

    {
        const char *log = read_log("moda");
        CHECK(strstr(log, "ANY\ttrue\tfalse\tfalse\tactivate") != NULL);
        CHECK(strstr(log, "ANY\tfalse\ttrue\tfalse\tactivate") != NULL);
        CHECK(strstr(log, "ENT_IMP\ttrue\tactivate") != NULL);
        CHECK(strstr(log, "CLS_ACTOR\ttrue\tfalse") != NULL);
        CHECK(strstr(log, "CLS_ACTOR\tfalse\ttrue") != NULL);
        CHECK(strstr(log, "DEF_BARON\ttrue") != NULL);
        CHECK(strstr(log, "ANY\tfalse\tfalse\ttrue\tactivate") != NULL);
    }
}

/* ---- 3. Full argument decoding ----------------------------------------- */
static void test_arg_decoding(void)
{
    sh_evbus_def *ev = evdef_by_name("fullArgs");
    sh_evbus_def *ev2 = evdef_by_name("extraArgs");
    sh_evbus_arg args[8], args2[4], ret;
    float vec[3] = { 10.5f, -20.25f, 30.0f };
    float ang[3] = { 15.0f, 90.0f, -5.0f };
    float col[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
    float fval = 3.5f;
    uint32_t fbits = 0;

    start_one(
        "api = 1\n"
        "local imp = test_ent(1)\n"
        "on.event(nil, 'fullArgs', function(e, a, name)\n"
        "    assert(a[1] == -42, 'int')\n"
        "    assert(a[2] == true, 'bool-from-i')\n"
        "    assert(math.abs(a[3] - 3.5) < 0.001, 'float')\n"
        "    assert(a[4].x == 10.5 and a[4].y == -20.25 and a[4].z == 30.0, 'vec3')\n"
        "    assert(a[5] == imp, 'entity-e')\n"
        "    assert(a[6] == 'hello_doom', 'string')\n"
        "    assert(a[7] == 'damage/fire/bfg', 'decl')\n"
        "    assert(a[8].r == 0.25 and a[8].g == 0.5 and a[8].b == 0.75 and a[8].a == 1.0, 'color')\n"
        "    print('FULL_ARGS_OK')\n"
        "end)\n"
        "on.event(nil, 'extraArgs', function(e, a, name)\n"
        "    assert(a[1].pitch == 15 and a[1].yaw == 90 and a[1].roll == -5, 'angles')\n"
        "    assert(a[2] == imp, 'entity-r')\n"
        "    assert(a[3] == nil, 'anim-4-nil')\n"
        "    assert(a[4] == 'hand_r', 'joint-2')\n"
        "    print('EXTRA_ARGS_OK')\n"
        "end)\n"
    );

    memset(args, 0, sizeof args);
    /* fullArgs format: "ibfvesdc" */
    args[0].type = 'i'; { int32_t v = -42; memcpy(&args[0].value, &v, 4); }
    args[1].type = 'i'; { int32_t v = 1;   memcpy(&args[1].value, &v, 4); }
    args[2].type = 'f'; memcpy(&fbits, &fval, 4); args[2].value = fbits;
    args[3].type = 'v'; memcpy(&args[3].value, vec, sizeof vec);
    args[4].type = 'e'; args[4].value = g_ents[1].id;
    args[5].type = 's'; args[5].value = (uint64_t)(uintptr_t)"hello_doom";
    args[6].type = 'd'; args[6].value = (uint64_t)(uintptr_t)&g_damage_decl;
    args[7].type = 'c'; memcpy(&args[7].value, col, sizeof col);

    sh_script_event_bus_intercept(&g_ents[0], &ret, ev, args, fake_orig);

    memset(args2, 0, sizeof args2);
    /* extraArgs format: "ar42" */
    args2[0].type = 'a'; memcpy(&args2[0].value, ang, sizeof ang);
    args2[1].type = 'r'; args2[1].value = (uint64_t)(uintptr_t)&g_ents[1];
    args2[2].type = '4'; args2[2].value = 0xDEADBEEFull;
    args2[3].type = '2'; args2[3].value = (uint64_t)(uintptr_t)"hand_r";

    sh_script_event_bus_intercept(&g_ents[0], &ret, ev2, args2, fake_orig);

    CHECK(sh_script_status("moda") == SH_SCRIPT_RUNNING);
    CHECK(strstr(read_log("moda"), "FULL_ARGS_OK") != NULL);
    CHECK(strstr(read_log("moda"), "EXTRA_ARGS_OK") != NULL);
}

/* ---- 4. Suppression (return false) & filter short-circuiting ----------- */
static void test_suppression_and_filter_chaining(void)
{
    sh_evbus_def *dmg = evdef_by_name("damage");
    sh_evbus_arg ret;

    start_two(
        "api = 1\n"
        "on.event(nil, 'damage', function(e, args, name)\n"
        "    print('MODA_1')\n"
        "    return true\n"
        "end)\n"
        "on.event(nil, 'damage', function(e, args, name)\n"
        "    print('MODA_2_BLOCK')\n"
        "    return false\n"
        "end)\n",
        "api = 1\n"
        "on.event(nil, 'damage', function(e, args, name)\n"
        "    print('MODB_SHOULD_NOT_RUN')\n"
        "end)\n"
    );

    /* Pre-fill ret with non-zero bytes to verify suppression zeroes all 0x18 bytes */
    memset(&ret, 0xAA, sizeof ret);
    CHECK(sh_script_event_bus_intercept(&g_ents[0], &ret, dmg, NULL, fake_orig) == &ret);
    CHECK(g_orig_calls == 0);
    CHECK(ret.type == 0 && ret.value == 0 && ret.extra == 0);
    CHECK(strstr(read_log("moda"), "MODA_1\nMODA_2_BLOCK\n") != NULL);
    CHECK(strstr(read_log("modb"), "MODB_SHOULD_NOT_RUN") == NULL);

    /* Now test returning nil / true lets orig run and both mods run */
    start_two(
        "api = 1\n"
        "on.event(nil, 'damage', function() print('A_PASS') end)\n",
        "api = 1\n"
        "on.event(nil, 'damage', function() print('B_PASS'); return true end)\n"
    );
    memset(&ret, 0, sizeof ret);
    CHECK(sh_script_event_bus_intercept(&g_ents[0], &ret, dmg, NULL, fake_orig) == &ret);
    CHECK(g_orig_calls == 1);
    CHECK(ret.type == 'i' && ret.value == 777);
    CHECK(strstr(read_log("moda"), "A_PASS") != NULL);
    CHECK(strstr(read_log("modb"), "B_PASS") != NULL);
}

/* ---- 5. Single-mod error isolation (__gc cleans up stopped mod) -------- */
static void test_single_mod_stop_isolation(void)
{
    sh_evbus_def *act = evdef_by_name("activate");
    sh_evbus_arg ret;

    start_two(
        "api = 1\n"
        "on.event(nil, 'activate', function()\n"
        "    error('boom in mod A')\n"
        "end)\n",
        "api = 1\n"
        "local count = 0\n"
        "on.event(nil, 'activate', function()\n"
        "    count = count + 1\n"
        "    print('MODB_COUNT', count)\n"
        "end)\n"
    );

    /* First fire: Mod A errors and stops; Mod B still runs! */
    sh_script_event_bus_intercept(&g_ents[0], &ret, act, NULL, fake_orig);
    CHECK(sh_script_status("moda") == SH_SCRIPT_STOPPED);
    CHECK(sh_script_status("modb") == SH_SCRIPT_RUNNING);
    CHECK(strstr(read_log("modb"), "MODB_COUNT\t1") != NULL);
    CHECK(sh_script_event_bus_active());
    CHECK(sh_script_event_bus_bit_set(act->eventnum));

    /* Second fire: Mod A is gone (cleaned by __gc), Mod B runs cleanly */
    sh_script_event_bus_intercept(&g_ents[0], &ret, act, NULL, fake_orig);
    CHECK(strstr(read_log("modb"), "MODB_COUNT\t2") != NULL);
}

/* ---- 6. Unhooking: h:remove(), on.unhook(h), on.unhook('event', h) ----- */
static void test_unhook_and_bitmask_clearing(void)
{
    sh_evbus_def *act = evdef_by_name("activate");
    sh_evbus_def *dmg = evdef_by_name("damage");
    sh_evbus_def *col = evdef_by_name("setColor");
    sh_evbus_arg ret;

    start_one(
        "api = 1\n"
        "local h1 = on.event(nil, 'activate', function() print('H1') end)\n"
        "local h2 = on.event(nil, 'damage',   function() print('H2') end)\n"
        "local h3 = on.event(nil, 'setColor', function() print('H3') end)\n"
        "h1:remove()\n"
        "h1:remove()\n" /* idempotent double-remove */
        "on.unhook(h2)\n"
        "on.unhook('event', h3)\n"
    );
    CHECK(sh_script_status("moda") == SH_SCRIPT_RUNNING);
    CHECK(!sh_script_event_bus_active());
    CHECK(!sh_script_event_bus_bit_set(act->eventnum));
    CHECK(!sh_script_event_bus_bit_set(dmg->eventnum));
    CHECK(!sh_script_event_bus_bit_set(col->eventnum));
    CHECK(bitmask_all_zero());

    sh_script_event_bus_intercept(&g_ents[0], &ret, act, NULL, fake_orig);
    CHECK(g_orig_calls == 1);
    CHECK(strstr(read_log("moda"), "H1") == NULL);
}

/* ---- 7. Loud errors on unknown event name / bad arguments -------------- */
static void test_error_refusals(void)
{
    sh_script_mod_desc m = { "moda", "Mod A" };
    char *stop;

    /* Unknown event name */
    sh_script_map_end();
    g_src_a = "api = 1\non.event(nil, 'NoSuchEventXYZ', function() end)\n";
    g_src_b = NULL;
    sh_script_map_start(&m, 1, &g_src, 1, 0.0);
    CHECK(sh_script_status("moda") == SH_SCRIPT_STOPPED);
    stop = sh_script_stop_line_dup("moda");
    CHECK(stop && strstr(stop, "found no engine event named NoSuchEventXYZ") != NULL);
    free(stop);
    CHECK(!sh_script_event_bus_active());
    CHECK(bitmask_all_zero());

    /* Non-function handler */
    sh_script_map_end();
    g_src_a = "api = 1\non.event(nil, 'activate', 123)\n";
    sh_script_map_start(&m, 1, &g_src, 1, 0.0);
    CHECK(sh_script_status("moda") == SH_SCRIPT_STOPPED);
    stop = sh_script_stop_line_dup("moda");
    CHECK(stop && strstr(stop, "needs a function as its third value") != NULL);
    free(stop);

    /* Invalid target type */
    sh_script_map_end();
    g_src_a = "api = 1\non.event(42, 'activate', function() end)\n";
    sh_script_map_start(&m, 1, &g_src, 1, 0.0);
    CHECK(sh_script_status("moda") == SH_SCRIPT_STOPPED);
    stop = sh_script_stop_line_dup("moda");
    CHECK(stop && strstr(stop, "needs nil, an entity, or a class/entityDef name") != NULL);
    free(stop);
}

/* ---- 8. Re-entrancy: nested different event, self-recursion, mutual ---- */
static void test_reentrancy(void)
{
    sh_evbus_def *act = evdef_by_name("activate");
    sh_evbus_def *ping = evdef_by_name("ping");
    sh_evbus_arg ret;

    start_one(
        "api = 1\n"
        "local p = test_ent(0)\n"
        "local self_hits = 0\n"
        "on.event(nil, 'activate', function(e)\n"
        "    self_hits = self_hits + 1\n"
        "    print('ACT_ENTER', self_hits)\n"
        "    -- Different event MUST dispatch cleanly while inside Activate:\n"
        "    local r1 = test_fire(e, 'setColor')\n"
        "    print('SETCOLOR_RET', r1)\n"
        "    -- Same (self, activate) MUST NOT infinitely recurse; orig runs directly:\n"
        "    local r2 = test_fire(e, 'activate')\n"
        "    print('SELF_REC_RET', r2, self_hits)\n"
        "end)\n"
        "on.event(nil, 'setColor', function(e)\n"
        "    print('SETCOLOR_HANDLED')\n"
        "    return false\n" /* suppress inner setColor -> r1 == 0 */
        "end)\n"
        "local ping_hits = 0\n"
        "on.event(nil, 'ping', function(e)\n"
        "    ping_hits = ping_hits + 1\n"
        "    test_fire(test_ent(1), 'pong')\n"
        "    print('PING_DONE', ping_hits)\n"
        "end)\n"
        "on.event(nil, 'pong', function(e)\n"
        "    test_fire(test_ent(0), 'ping')\n"
        "end)\n"
    );

    sh_script_event_bus_intercept(&g_ents[0], &ret, act, NULL, fake_orig);
    CHECK(sh_script_status("moda") == SH_SCRIPT_RUNNING);
    {
        const char *log = read_log("moda");
        CHECK(strstr(log, "ACT_ENTER\t1") != NULL);
        CHECK(strstr(log, "SETCOLOR_HANDLED") != NULL);
        CHECK(strstr(log, "SETCOLOR_RET\t0") != NULL);
        CHECK(strstr(log, "SELF_REC_RET\t777\t1") != NULL);
    }

    /* Mutual recursion ping -> pong -> ping is broken by (self, evnum) cycle guard */
    sh_script_event_bus_intercept(&g_ents[0], &ret, ping, NULL, fake_orig);
    CHECK(sh_script_status("moda") == SH_SCRIPT_RUNNING);
    CHECK(strstr(read_log("moda"), "PING_DONE\t1") != NULL);

    /* Listener registered from a coroutine that exits and is collected must still run on main_L safely */
    start_one(
        "api = 1\n"
        "local co = coroutine.create(function()\n"
        "    on.event(nil, 'activate', function(e)\n"
        "        print('CORO_LISTENER_FIRED')\n"
        "        return false\n"
        "    end)\n"
        "end)\n"
        "coroutine.resume(co)\n"
        "co = nil\n"
        "local junk = {} for i = 1, 2000 do junk[i] = string.rep('x', 128) end\n"
    );
    CHECK(sh_script_status("moda") == SH_SCRIPT_RUNNING);
    memset(&ret, 0, sizeof ret);
    sh_script_event_bus_intercept(&g_ents[0], &ret, act, NULL, fake_orig);
    CHECK(sh_script_status("moda") == SH_SCRIPT_RUNNING);
    CHECK(strstr(read_log("moda"), "CORO_LISTENER_FIRED") != NULL);
}

/* ---- 9. Main-thread safety (worker thread must bypass Lua -> orig) ----- */
static DWORD WINAPI worker_thread_fn(LPVOID param)
{
    sh_evbus_def *ev = (sh_evbus_def *)param;
    sh_evbus_arg ret;
    int i;
    for (i = 0; i < 100; i++) {
        memset(&ret, 0, sizeof ret);
        sh_script_event_bus_intercept(&g_ents[0], &ret, ev, NULL, fake_orig);
        if (ret.type != 'i' || ret.value != 777) return 1;
    }
    return 0;
}

static void test_main_thread_safety(void)
{
    sh_evbus_def *act = evdef_by_name("activate");
    HANDLE th;
    DWORD exit_code = 1;

    start_one(
        "api = 1\n"
        "on.event(nil, 'activate', function()\n"
        "    print('WORKER_SHOULD_NOT_CALL_LUA')\n"
        "    return false\n"
        "end)\n"
    );

    g_orig_calls = 0;
    th = CreateThread(NULL, 0, worker_thread_fn, act, 0, NULL);
    CHECK(th != NULL);
    if (th) {
        WaitForSingleObject(th, 5000);
        GetExitCodeThread(th, &exit_code);
        CloseHandle(th);
    }
    CHECK(exit_code == 0);
    CHECK(g_orig_calls == 100);
    CHECK(strstr(read_log("moda"), "WORKER_SHOULD_NOT_CALL_LUA") == NULL);
}

/* ---- 10. Mandatory map_end teardown & zero cross-map bleed ------------- */
static void test_map_end_teardown(void)
{
    sh_evbus_def *act = evdef_by_name("activate");
    sh_evbus_arg ret;

    start_one(
        "api = 1\n"
        "on.event(nil, 'activate', function() return false end)\n"
    );
    CHECK(sh_script_event_bus_active());
    CHECK(sh_script_event_bus_bit_set(act->eventnum));

    sh_script_map_end();
    CHECK(!sh_script_event_bus_active());
    CHECK(!sh_script_event_bus_bit_set(act->eventnum));
    CHECK(bitmask_all_zero());
    CHECK(sh_script_bytes_in_use() == 0);
    CHECK(sh_script_owner_thread() == 0);

    /* Next map (Vanilla Play / no hooks) must call orig directly with zero bleed */
    g_orig_calls = 0;
    memset(&ret, 0, sizeof ret);
    sh_script_event_bus_intercept(&g_ents[0], &ret, act, NULL, fake_orig);
    CHECK(g_orig_calls == 1);
    CHECK(ret.type == 'i' && ret.value == 777);
}

/* ---- 11. Micro-benchmark: zero-hook and 50-hook unfiltered overhead ---- */
static void *bench_orig(void *self, void *retbuf, const void *ev, const void *args)
{
    (void)self; (void)ev; (void)args;
    return retbuf;
}

static void test_microbenchmark(void)
{
    enum { ITERS = 1000000 };
    LARGE_INTEGER freq, t0, t1;
    double ns_zero, ns_fifty;
    sh_evbus_def *unsub = evdef_by_name("setOrigin");
    sh_evbus_arg ret;
    char script[4096];
    size_t off = 0;
    int i;

    QueryPerformanceFrequency(&freq);

    /* Case A: 0 hooks registered */
    sh_script_map_end();
    CHECK(!sh_script_event_bus_active());
    QueryPerformanceCounter(&t0);
    for (i = 0; i < ITERS; i++)
        sh_script_event_bus_intercept(&g_ents[0], &ret, unsub, NULL, bench_orig);
    QueryPerformanceCounter(&t1);
    ns_zero = (double)(t1.QuadPart - t0.QuadPart) * 1e9 / ((double)freq.QuadPart * ITERS);

    /* Case B: 50 hooks registered on bench_0..bench_49, firing unfiltered setOrigin */
    off += (size_t)_snprintf_s(script + off, sizeof script - off, _TRUNCATE, "api = 1\nlocal f = function() end\n");
    for (i = 0; i < 50; i++)
        off += (size_t)_snprintf_s(script + off, sizeof script - off, _TRUNCATE, "on.event(nil, 'bench_%d', f)\n", i);
    start_one(script);
    CHECK(sh_script_status("moda") == SH_SCRIPT_RUNNING);
    CHECK(sh_script_event_bus_active());
    CHECK(!sh_script_event_bus_bit_set(unsub->eventnum));

    QueryPerformanceCounter(&t0);
    for (i = 0; i < ITERS; i++)
        sh_script_event_bus_intercept(&g_ents[0], &ret, unsub, NULL, bench_orig);
    QueryPerformanceCounter(&t1);
    ns_fifty = (double)(t1.QuadPart - t0.QuadPart) * 1e9 / ((double)freq.QuadPart * ITERS);

    printf("  microbench (%d iters): 0-hook = %.2f ns/call, 50-hook miss = %.2f ns/call\n",
           ITERS, ns_zero, ns_fifty);
    /* Generous CI ceiling (< 100 ns/call; expected ~1-5 ns/call on x64). */
    CHECK(ns_zero < 100.0);
    CHECK(ns_fifty < 100.0);

    sh_script_map_end();
    CHECK(!sh_script_event_bus_active());
    CHECK(bitmask_all_zero());
}

static void test_client_realm_event_noop(void)
{
    sh_script_mod_desc m = { "moda", "Mod A" };
    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_CLIENT);
    g_src_a =
        "api = 1\n"
        "local h1 = on.event(nil, 'activate', function() error('must not fire on client') end)\n"
        "local h2 = on.event('idPlayer', 'NoSuchEventOnClientAllowed', function() end)\n"
        "assert(h1 ~= nil and h2 ~= nil)\n"
        "h1:remove()\n"
        "h1:remove()\n"
        "on.unhook(h2)\n"
        "on.unhook('event', h1)\n";
    g_src_b = NULL;
    CHECK(sh_script_map_start(&m, 1, &g_src, 1, 0.0) == 1);
    CHECK(sh_script_status("moda") == SH_SCRIPT_RUNNING);
    CHECK(!sh_script_event_bus_active());
    CHECK(bitmask_all_zero());
    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);
}

int main(void)
{
    sh_script_engine eng;
    sh_script_event_bus_ops ebops;
    int i;

    /* Populate fake event registry */
    add_evdef(162, "activate",  "e");
    add_evdef(193, "setColor",  "fff");
    add_evdef(209, "setOrigin", "v");
    add_evdef(244, "damage",    "daffeb");
    add_evdef(500, "fullArgs",  "ibfvesdc");
    add_evdef(501, "extraArgs", "ar42");
    add_evdef(502, "ping",      "");
    add_evdef(503, "pong",      "");
    for (i = 0; i < 50; i++) {
        char nm[32];
        _snprintf_s(nm, sizeof nm, _TRUNCATE, "bench_%d", i);
        add_evdef(1000u + (uint32_t)i, nm, "");
    }

    /* Populate fake entities */
    memset(g_ents, 0, sizeof g_ents);
    g_ents[0].id = 1; g_ents[0].alive = 1; g_ents[0].kind = SH_SCRIPT_KIND_PLAYER; g_ents[0].cls = "idPlayer"; g_ents[0].def = "player/sp";
    g_ents[1].id = 2; g_ents[1].alive = 1; g_ents[1].kind = SH_SCRIPT_KIND_AI;     g_ents[1].cls = "idAI2";    g_ents[1].def = "ai/demon/imp";
    g_ents[2].id = 3; g_ents[2].alive = 1; g_ents[2].kind = SH_SCRIPT_KIND_AI;     g_ents[2].cls = "idAI2";    g_ents[2].def = "ai/demon/baron";

    memset(&eng, 0, sizeof eng);
    eng.resolve = f_resolve;
    eng.spawn_id = f_spawn_id;
    eng.kind = f_kind;
    eng.slots = f_slots;
    eng.slot_spawn_id = f_slot_sid;
    eng.class_name = f_class_name;
    eng.is_class = f_is_class;
    eng.def_name = f_def_name;

    memset(&ebops, 0, sizeof ebops);
    ebops.resolve_event = f_resolve_event;
    ebops.decl_name = f_decl_name;

    sh_script_api_set_engine(&eng);
    sh_script_handles_set_resolver(f_resolve);
    sh_script_api_register();
    sh_script_event_bus_set_ops(&ebops);
    sh_script_event_bus_register();
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "test_ent", l_test_ent);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "test_fire", l_test_fire);

    test_zero_hook_fast_path();
    test_filtering_and_non_entity();
    test_arg_decoding();
    test_suppression_and_filter_chaining();
    test_single_mod_stop_isolation();
    test_unhook_and_bitmask_clearing();
    test_error_refusals();
    test_reentrancy();
    test_main_thread_safety();
    test_map_end_teardown();
    test_microbenchmark();
    test_client_realm_event_noop();

    if (g_fail) return 1;
    printf("script_event_bus_test: ok\n");
    return 0;
}
