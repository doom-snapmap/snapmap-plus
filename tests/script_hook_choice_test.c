/* script_hook_choice_test.c -- which mod answers a hook only one handler can (script_runtime.h
 * sh_script_hook_dispatch): the mods of a map in the order the map lists them, the mod the map chose first
 * (sh_script_set_hook_choice); and uses(), which a script may call anywhere and which does nothing.
 *
 *   script_hook_choice_test.exe
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/script_handles.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

static void *f_resolve(uint32_t id) { (void)id; return NULL; }
static uint32_t f_spawn_id(void *ent) { (void)ent; return SH_SCRIPT_SPAWN_ID_NONE; }
static int f_kind(void *ent) { (void)ent; return SH_SCRIPT_KIND_GONE; }
static int f_slots(void) { return 0; }
static uint32_t f_slot_sid(int n) { (void)n; return SH_SCRIPT_SPAWN_ID_NONE; }

/* Each mod's one script answers the camera hook with its own number; "quiet" registers and answers nothing. */
static int src_list(void *ctx, const char *salt, sh_script_file_fn fn, void *fctx)
{
    (void)ctx; (void)salt;
    fn(fctx, "main.lua");
    return 1;
}
static int src_read(void *ctx, const char *salt, const char *rel, char **out, size_t *len)
{
    const char *text;
    (void)ctx;
    if (!rel || strcmp(rel, "main.lua") != 0) return 0;
    text = !strcmp(salt, "modaaaa1") ? "api = 1\nassert(uses(\"effects/boss_\") == nil)\nassert(select('#', uses('sounds/')) == 0)\n"
                                       "on.camera('a', function() return 1 end)\n"
         : !strcmp(salt, "modbbbb2") ? "api = 1\non.camera('b', function() return 2 end)\n"
                                     : "api = 1\non.camera('q', function() return nil end)\n";
    *out = _strdup(text);
    *len = strlen(text);
    return 1;
}
static void src_release(void *ctx, char *p) { (void)ctx; free(p); }

typedef struct answer { int calls, value; } answer;
static int push_none(lua_State *L, void *raw) { (void)L; (void)raw; return 0; }
static int take_number(lua_State *L, int base, int nret, void *raw)
{
    answer *a = (answer *)raw;
    a->calls++;
    if (nret <= 0 || !lua_isnumber(L, base)) return 0;      /* nil: the next mod is asked */
    a->value = (int)lua_tointeger(L, base);
    return 1;
}

static int who_answers(void)
{
    answer a = { 0, 0 };
    return sh_script_hook_dispatch(SH_SCRIPT_HOOK_CAMERA, push_none, take_number, &a) ? a.value : 0;
}

/* The map's choice: `g_chosen` for the camera hook, none for any other. */
static const char *g_chosen;
static long g_revision;
static int choice(const char *hook, char *salt, size_t cap, long *revision)
{
    if (revision) *revision = g_revision;
    if (!hook || strcmp(hook, "camera") || !g_chosen) return 0;
    strncpy_s(salt, cap, g_chosen, _TRUNCATE);
    return 1;
}

int main(void)
{
    sh_script_engine eng = {0};
    sh_script_source src = { NULL, src_list, src_read, src_release };
    sh_script_mod_desc ab[3] = { { "modaaaa1", "A" }, { "modbbbb2", "B" }, { "modquiet", "Quiet" } };
    sh_script_mod_desc ba[3] = { { "modquiet", "Quiet" }, { "modbbbb2", "B" }, { "modaaaa1", "A" } };

    eng.resolve = f_resolve;
    eng.spawn_id = f_spawn_id;
    eng.kind = f_kind;
    eng.slots = f_slots;
    eng.slot_spawn_id = f_slot_sid;
    sh_script_api_set_engine(&eng);
    sh_script_handles_set_resolver(f_resolve);

    /* the map lists A, B, Quiet: A answers (and its uses() calls did nothing) */
    CHECK(sh_script_map_start(ab, 3, &src, 42, 0.0) == 3);
    sh_script_tick(0.016, 0.016);
    CHECK(sh_script_status("modaaaa1") == SH_SCRIPT_RUNNING);
    CHECK(who_answers() == 1);
    /* the map chose B: B answers first; the choice cleared, A again */
    sh_script_set_hook_choice(choice);
    g_chosen = "MODBBBB2";
    g_revision = 1;
    CHECK(who_answers() == 2);
    g_chosen = NULL;
    g_revision = 2;
    CHECK(who_answers() == 1);
    /* a chosen mod that answers nothing leaves the answer to the rows, and one the map does not use changes nothing */
    g_chosen = "modquiet";
    g_revision = 3;
    CHECK(who_answers() == 1);
    g_chosen = "modother";
    g_revision = 4;
    CHECK(who_answers() == 1);
    sh_script_map_end();

    /* another map lists Quiet, B, A: the order of its rows decides, whatever order the mods were first seen in */
    g_chosen = NULL;
    g_revision = 5;
    CHECK(sh_script_map_start(ba, 3, &src, 42, 0.0) == 3);
    sh_script_tick(0.016, 0.016);
    CHECK(who_answers() == 2);
    g_chosen = "modaaaa1";
    g_revision = 6;
    CHECK(who_answers() == 1);
    sh_script_map_end();
    sh_script_set_hook_choice(NULL);

    if (g_fail) return 1;
    printf("script_hook_choice_test: ok\n");
    return 0;
}
