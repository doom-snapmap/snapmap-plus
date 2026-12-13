// run-tests: ..\src\backend\script\api\anim\script_api_anim_body.c ..\src\backend\script\script_reflect.c ..\src\backend\script\script_api_reflect.c
#define main legacy_body_suite
#include "script_api_body_test.c"
#undef main
#include "script/api/ai/script_api_ai.h"

static int cache_misses = 19;
static void *resolve_manager(const sh_script_singleton *s, const char **cls)
{
    CHECK(s->kind == SH_API_KIND_AI_MANAGER && !strcmp(s->global, "game_manager_slot"));
    CHECK(s->deref && !strcmp(s->root_class, "idGameLocal") && !strcmp(s->path, "aiManager"));
    if (cls) *cls = "idAIManager";
    return &cache_misses;
}
static int size_of(void *c, const char *type, uint32_t *size)
{
    if (strcmp(type, "idAIManager")) return h_size(c, type, size);
    if (size) *size = sizeof cache_misses;
    return 1;
}
static int field_of(void *c, const char *type, uint32_t index, sh_rf_field *out)
{
    static const sh_rf_field field = { "int", "", "remainingAASCacheMisses", 0, 4 };
    if (strcmp(type, "idAIManager")) return h_field(c, type, index, out);
    if (index) return 0;
    *out = field;
    return 1;
}

int main(void)
{
    sh_rf_host host = k_host;
    host.class_size = size_of;
    host.class_field = field_of;
    g_engine_fake.resolve = f_resolve;
    g_engine_fake.spawn_id = f_spawn_id;
    g_engine_fake.kind = f_kind;
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "ent", t_ent);
    sh_script_api_set_engine(&g_engine_fake);
    sh_script_api_install(NULL, 0, NULL);
    sh_script_api_reflect_register();
    sh_script_api_reflect_set(&host, &k_ops);
    sh_script_api_body_register();
    sh_script_ai_register();
    sh_script_handles_set_resolver(h_resolve);
    sh_script_set_singleton_resolver(resolve_manager);
    run("api = 1\nlocal m=assert(ai.manager()); assert(m:exists() and m:class()=='idAIManager')\n"
        "assert(m:get('remainingAASCacheMisses')==19 and next(m:fields())~=nil)\n"
        "assert(#ent(1):wounds_open()==3); print('manager passed')\n", 1);
    CHECK(has(log_now(), "manager passed"));
    sh_script_map_end();
    return g_fail;
}
