/* Verify entity bounds through the Lua wrapper and the reflected physics layout. */
// run-tests: ..\src\backend\script\script_reflect.c ..\src\backend\script\script_api_reflect.c
#include "script/script_api_reflect.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/script_handles.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

static int alive = 1;
static float box[6] = {-10,-8,-2,10,8,20};
static float *object = box;
static void *f_resolve(uint32_t id) { return alive && id == 321 ? &object : NULL; }
static uint32_t f_spawn_id(void *ent) { return ent == &object ? 321 : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_kind(void *ent) { return ent == &object ? SH_SCRIPT_KIND_AI : SH_SCRIPT_KIND_GONE; }
static int test_entity(lua_State *L) { sh_script_api_push_engine_entity(L, &object); return 1; }
static int test_remove(lua_State *L)
{
    sh_script_handle_change change;
    (void)L;
    alive = 0;
    CHECK(sh_script_handles_sweep(&change, 1) == 1);
    return 0;
}
static int f_slots(void) { return 0; }
static uint32_t f_slot_sid(int n) { (void)n; return SH_SCRIPT_SPAWN_ID_NONE; }

static int src_list(void *ctx, const char *salt, sh_script_file_fn fn, void *fctx)
{
    (void)ctx; (void)salt;
    fn(fctx, "main.lua");
    return 1;
}
static int src_read(void *ctx, const char *salt, const char *rel, char **out, size_t *len)
{
    const char *text = (const char *)ctx;
    (void)salt;
    if (!rel || strcmp(rel, "main.lua") != 0 || !text) return 0;
    *out = _strdup(text);
    *len = strlen(text);
    return 1;
}
static void src_release(void *ctx, char *p) { (void)ctx; free(p); }

static int field(void *ctx, const char *type, uint32_t index, sh_rf_field *out)
{
    static const sh_rf_field physics = { "idPhysics", "*", "physics", 0, sizeof object };
    static const sh_rf_field bounds = { "idBounds", "", "bounds", 0, sizeof box };
    (void)ctx;
    if (index) return 0;
    if (!strcmp(type, "idEntity")) *out = physics;
    else if (!strcmp(type, "idClipModel")) *out = bounds;
    else return 0;
    return 1;
}
static int copy_bytes(void *ctx, const void *addr, void *out, size_t n)
{
    (void)ctx;
    memcpy(out, addr, n);
    return 1;
}
static const void *clip(void *ctx, const void *physics, uint32_t offset)
{
    (void)ctx;
    return physics == box && !offset ? box : NULL;
}
static int invalidate(lua_State *L) { (void)L; box[0] = 100; return 0; }

int main(void)
{
    static const char script[] =
        "api = 1\n"
        "local e=test_entity(); local lo,hi=e:bounds()\n"
        "assert(lo.x==-10 and lo.y==-8 and lo.z==-2 and hi.x==10 and hi.y==8 and hi.z==20)\n"
        "assert(not pcall(e.bounds,{})); invalidate(); assert(e:bounds()==nil)\n"
        "test_remove(); assert(e:bounds()==nil)\n";
    sh_script_mod_desc mod = { "bounds01", "Bounds" };
    sh_script_source src = { (void *)script, src_list, src_read, src_release };
    sh_rf_host host = {0};
    sh_script_reflect_ops ops = {0};
    sh_script_engine eng = {0};
    eng.resolve = f_resolve;
    eng.spawn_id = f_spawn_id;
    eng.kind = f_kind;
    eng.slots = f_slots;
    eng.slot_spawn_id = f_slot_sid;
    sh_script_api_set_engine(&eng);
    sh_script_handles_set_resolver(f_resolve);
    host.class_field = field;
    host.read = copy_bytes;
    host.body_clip = clip;
    sh_script_api_reflect_set(&host, &ops);
    sh_script_api_reflect_register();
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "test_entity", test_entity);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "test_remove", test_remove);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "invalidate", invalidate);
    CHECK(sh_script_map_start(&mod, 1, &src, 1, 0.0) == 1);
    sh_script_tick(0.016, 0.016);
    CHECK(sh_script_status(mod.salt) == SH_SCRIPT_RUNNING);
    if (g_fail) {
        char *line = sh_script_stop_line_dup(mod.salt);
        if (line) { puts(line); free(line); }
    }
    sh_script_map_end();
    CHECK(sh_script_bytes_in_use() == 0);
    if (!g_fail) puts("script_api_core_reflect_test: ok");
    return g_fail;
}
