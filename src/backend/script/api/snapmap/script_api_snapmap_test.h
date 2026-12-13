/* In-memory map, one mod and a small synthetic entity table. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/script_api_game.h"
#include "script/script_policy.h"
#include "script/api/snapmap/script_api_snapmap.h"
#include "script/api/snapmap/script_node.h"

static int fail;
#define CHECK(v) do { if (!(v)) { puts("failed " #v); fail = 1; } } while (0)
#define SALT "snaptest"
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


static int ents[6];
static void *resolve(uint32_t id) { return id >= 1 && id <= 5 ? &ents[id] : NULL; }
static uint32_t sid(void *p) { return (uint32_t)((int *)p - ents); }
static int kind(void *p) { return p == &ents[2] ? SH_SCRIPT_KIND_AI : SH_SCRIPT_KIND_OTHER; }
static int ent(lua_State *L)
{
    sh_script_api_push_engine_entity(L, resolve((uint32_t)lua_tointeger(L, 1)));
    return 1;
}

static int fake_kind(uint64_t h)
{
    switch (sh_script_handle_spawn_id((sh_script_handle)h)) {
    case 2: return SH_API_KIND_AI;
    case 3: return SH_API_KIND_TIMELINE;
    default: return SH_API_KIND_ENTITY;
    }
}

static sh_script_engine test_engine;
static void start(const char *body)
{
    sh_script_mod_desc mod = {0};
    sh_script_engine e = test_engine;
    e.resolve = resolve;
    e.spawn_id = sid;
    e.kind = kind;
    sh_script_handles_set_resolver(resolve);
    sh_script_api_set_engine(&e);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "ent", ent);
    sh_script_api_register();
    sh_script_node_api_register();
    sh_script_snapmap_register();
    sh_script_api_game_register();
    sh_script_set_kind_ops(fake_kind, NULL);
    mod.salt = SALT;
    mod.name = "Test";
    strcpy_s(g_text, sizeof g_text, body);
    CHECK(sh_script_map_start(&mod, 1, &g_src, 1, 0) == 1);
    sh_script_api_frame();
    sh_script_tick(0, 0.016);
}

static void running(void)
{
    if (sh_script_status(SALT) != SH_SCRIPT_RUNNING) {
        char *why = sh_script_stop_line_dup(SALT);
        printf("stopped %s\n", why ? why : "");
        free(why);
        fail = 1;
    }
}
