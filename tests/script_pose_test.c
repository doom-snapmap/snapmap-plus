/* Shared in-process Lua fixture for the script_api_anim_* tests.
 * One live, mod-owned skeletal entity with a two-joint published pose. */
#include "heap_out.h"
#include <stdio.h>
#include "script/script_hooks.h"
#include "script/api/anim/script_anim.h"
#include "script/api/anim/script_api_body.h"
#include "script/animation_sample.h"

#define SALT "anim1"
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failed = 1; } } while (0)
#define BIND(id, fn) sh_sig_set_result(SH_SIG_##id, SIG_OK, (uintptr_t)(fn))
static int failed, alive, now, peers;
static uint32_t spawn_id = 0x1000011;
static uint8_t actor[0x3dc0], tree[0xf08], md6[0x2c0], model[0x148], skel[0x48], data[72];
static sh_script_engine engine;
static sh_anim_host host;
static void (*on_remove)(void);
static const char *source;
static int list(void *ctx, const char *salt, sh_script_file_fn fn, void *arg)
{
    (void)ctx; (void)salt;
    fn(arg, "main.lua");
    return 1;
}
static int read_source(void *ctx, const char *salt, const char *file, char **text, size_t *len)
{
    (void)ctx; (void)salt; (void)file;
    *text = _strdup(source);
    *len = strlen(source);
    return 1;
}
static void release(void *ctx, char *text) { (void)ctx; free(text); }
static void log_line(void *ctx, const char *line) { (void)ctx; puts(line); }
static void *resolve(uint32_t id) { return id == spawn_id && alive ? actor : NULL; }
static uint32_t spawn(void *p) { return p == actor ? spawn_id : SH_SCRIPT_SPAWN_ID_NONE; }
static int is_class(void *p, const char *name)
{
    return p == actor && (!strcmp(name, "idAnimatedEntity") || !strcmp(name, "idEntity"));
}
static int remote(void) { return peers; }
static int game_time(int *t) { *t = now; return 1; }
static int origin(void *p, float *xyz)
{
    xyz[0] = 10; xyz[1] = 20; xyz[2] = 30;
    return p == actor;
}
static int axis(void *p, float *f)
{
    const float rotation[] = {0,1,0,-1,0,0,0,0,1};
    memcpy(f, rotation, sizeof rotation);
    return p == actor;
}
static int snapshot(void *p, const int *ids, size_t n, float *out, int *tick)
{
    static const float matrices[][12] = {
        {0,-2,0,2, 1,0,0,3, 0,0,1,4},
        {0,-2,0,-4, 1,0,0,5, 0,0,1,8}
    };
    for (size_t i = 0; i < n; ++i) {
        if ((unsigned)ids[i] >= 2) return 0;
        memcpy(out + i*12, matrices[ids[i]], sizeof matrices[0]);
    }
    *tick = now;
    return p == actor;
}
static int handle_event(void *p, const char *name, const sh_script_earg *a, int n, sh_script_earg *r, int post)
{
    if (p != actor || post || n != 1 || !r || strcmp(name, "getJointHandle")) return 0;
    r->type = 'i';
    r->i = !strcmp(a->s,"origin") ? 0 : !strcmp(a->s,"jaw") ? 1 : -1;
    return 1;
}
static int ent(lua_State *L)
{
    sh_script_handle h = sh_script_handles_find(spawn_id, NULL);
    sh_script_push_entity(L, h ? h : sh_script_handles_ref(spawn_id));
    return 1;
}
static int remove_actor(lua_State *L)
{
    (void)L;
    if (on_remove) on_remove();
    alive = 0;
    return 0;
}
static void setup(void)
{
    ANIM_PTR(actor, 0x3db0) = tree;
    ANIM_PTR(tree, 0xe90) = md6;
    ANIM_PTR(tree, 0xe98) = model;
    ANIM_PTR(md6, 0x60) = model;
    ANIM_PTR(model, 0x138) = skel;
    ANIM_PTR(skel, 0x40) = data;
    ANIM_PTR(skel, 8) = "test.skel";
    ANIM_AT(uint16_t, data, 0) = sizeof data;
    ANIM_AT(uint16_t, data, 2) = 2;
    ANIM_AT(uint16_t, data, 12) = 64;
    ANIM_AT(int16_t, data, 64) = -1;
    ANIM_AT(int16_t, data, 66) = 0;
    engine.resolve = resolve;
    engine.spawn_id = spawn;
    engine.is_class = is_class;
    engine.game_time_ms = game_time;
    engine.axis = axis;
    engine.origin = origin;
    engine.joint_snapshot = snapshot;
    engine.event = handle_event;
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "ent", ent);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "remove_actor", remove_actor);
    sh_script_api_set_engine(&engine);
    sh_script_api_install(NULL, 0, NULL);
    sh_script_api_body_register();
    sh_anim_register(&host);
    sh_script_handles_set_resolver(resolve);
    sh_script_set_remote_peers(remote);
}
static void running(void)
{
    if (sh_script_status(SALT) != SH_SCRIPT_RUNNING) {
        puts(source);
        sh_script_log_read(SALT, log_line, NULL);
        CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    }
}
static void run(const char *lua)
{
    static const sh_script_source src = {NULL, list, read_source, release};
    sh_script_mod_desc d = {0};
    const char *names[] = {"mods/" SALT "/test"};
    sh_script_map_end();
    now = 5000;
    alive = 1;
    source = lua;
    d.name = "Animation";
    d.salt = SALT;
    sh_script_map_start(&d, 1, &src, 3, 5.0);
    sh_script_hooks_record(spawn_id, names, 1, NULL);
    sh_script_api_frame();
    sh_script_tick(5.0, 0.016);
    running();
}
static int finish(void)
{
    sh_script_map_end();
    CHECK(sh_script_bytes_in_use() == 0);
    return failed;
}
