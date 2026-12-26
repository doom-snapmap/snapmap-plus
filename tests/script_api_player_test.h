/* A live player, another entity and a camera in the pure script VM. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script/script_api_common.h"
#include "script/api/player/script_api_camera.h"
#include "script/api/player/script_api_player.h"

static int failures, objects[4], present = 1, camera_present = 1, demon_present = 0;
static const char *source;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); failures++; } } while (0)

static void *resolve(uint32_t id)
{
    if ((id == 1 && !present) || (id == 3 && !camera_present) || (id == 4 && !demon_present)) return NULL;
    return id >= 1 && id <= 4 ? objects + id - 1 : NULL;
}
static int local_index = 1, second_player;
static void *local(void) { return resolve(local_index); }
static int slots(void) { return demon_present ? 4 : 3; }
static uint32_t slot_id(int n) { return n + 1; }
static uint32_t spawn_id(void *e) { return (uint32_t)((int *)e - objects + 1); }
static int kind(void *e)
{
    if (e == objects + 3 && demon_present) return SH_SCRIPT_KIND_DEMON_PLAYER;
    return e == objects || (second_player && e == objects+1) ? SH_SCRIPT_KIND_PLAYER : SH_SCRIPT_KIND_OTHER;
}
static int is_class(void *e, const char *cls)
{
    if (!strcmp(cls, "idEntity")) return 1;
    if (e == objects + 3 && demon_present)
        return !strcmp(cls, "idDemonPlayer") || !strcmp(cls, "idActor");
    return !strcmp(cls, kind(e)==SH_SCRIPT_KIND_PLAYER ? "idPlayer" : e == objects+2 ? "idCamera" : "idProp");
}
static int now(int *out) { *out = 100; return 1; }
static int list(void *c, const char *s, sh_script_file_fn fn, void *fc) { (void)c; (void)s; fn(fc, "main.lua"); return 1; }
static int load(void *c, const char *s, const char *r, char **out, size_t *len)
{
    (void)c; (void)s;
    if (strcmp(r, "main.lua")) return 0;
    *out = _strdup(source); *len = strlen(source);
    return 1;
}
static void release(void *c, char *ptr) { (void)c; free(ptr); }
static void running(void)
{
    if (sh_script_status("p1test") != SH_SCRIPT_RUNNING) {
        char *message = sh_script_stop_line_dup("p1test");
        printf("%s\n", message ? message : "not running");
        free(message);
        failures++;
    }
}
static void start(const char *script, sh_script_engine *e)
{
    sh_script_source src = { NULL, list, load, release };
    sh_script_mod_desc mod = { "p1test", "Player API" };
    e->resolve = resolve; e->local_player = local; e->kind = kind; e->is_class = is_class;
    e->slots = slots; e->slot_spawn_id = slot_id; e->spawn_id = spawn_id; e->game_time_ms = now;
    sh_script_api_set_engine(e);
    sh_script_handles_set_resolver(resolve);
    sh_script_api_register();
    sh_script_player_register();
    sh_script_camera_register();
    source = script;
    CHECK(sh_script_map_start(&mod, 1, &src, 101, 2.0) == 1);
    sh_script_tick(2.0, 0.016);
    running();
}
