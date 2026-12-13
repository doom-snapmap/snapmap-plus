/* The CallSpawn site belongs to companions. Chain the script recorder
 * before exposing a handle to observers. Use the complete spawn id when
 * replaying entities already present at first registration. */
#ifndef SH_SCRIPT_ENTITY_LIFETIME_H
#define SH_SCRIPT_ENTITY_LIFETIME_H

static uint32_t *initial_entities;
static int initial_count, creation_active;

static int push_lifetime(lua_State *L, void *entity)
{
    sh_script_api_push_engine_entity(L, entity);
    return 1;
}

static void lifetime_notify(int kind, void *entity)
{
    const sh_script_engine *e = eng();
    uint32_t id;
    if (!entity || !e || !e->spawn_id || !e->resolve || !sh_script_active() ||
        !sh_script_on_owner_thread() || sh_script_realm() == SH_API_REALM_CLIENT) return;
    if (!sh_script_hook_active(kind)) return;
    id = e->spawn_id(entity);
    if (id == SH_SCRIPT_SPAWN_ID_NONE || id == SH_SCRIPT_SPAWN_ID_WORLD || e->resolve(id) != entity) return;
    sh_script_hook_dispatch_on(kind, entity, push_lifetime, NULL, entity);
}

static void replay_entities(void)
{
    const sh_script_engine *e = eng();
    uint32_t *ids = initial_entities;
    int n = initial_count;
    if (!ids) return;
    initial_entities = NULL;
    initial_count = 0;
    for (int i = 0; i < n && creation_active; i++)
        lifetime_notify(SH_SCRIPT_HOOK_ENTITY_CREATED, e->resolve(ids[i]));
    free(ids);
}

static void lifetime_close(void)
{
    free(initial_entities);
    initial_entities = NULL;
    initial_count = creation_active = 0;
}

#ifndef SH_SCRIPT_PURE
static void entity_after_spawn(void *entity, const char *const *names, int count)
{
    sh_script_hooks_after_spawn(entity, names, count);
    if (creation_active) lifetime_notify(SH_SCRIPT_HOOK_ENTITY_CREATED, entity);
}

static void entity_destroy(void *entity)
{
    lifetime_notify(SH_SCRIPT_HOOK_ENTITY_REMOVED, entity);
    ((entity_action)sh_hook_site_original(SH_API_SITE_ENTITY_ENTITY_DTOR, NULL))(entity);
}

static void entity_recycle(void *entity)
{
    lifetime_notify(SH_SCRIPT_HOOK_ENTITY_REMOVED, entity);
    ((entity_action)sh_hook_site_original(SH_API_SITE_ENTITY_POOL_RETURN, NULL))(entity);
}
#endif

static const char *place_lifetime(int kind)
{
    const sh_script_engine *e = eng();
    if (kind == SH_SCRIPT_HOOK_ENTITY_REMOVED) {
#ifndef SH_SCRIPT_PURE
        if (!sh_hook_site_place_with(SH_API_SITE_ENTITY_ENTITY_DTOR, entity_destroy))
            return sh_hook_site_why(SH_API_SITE_ENTITY_ENTITY_DTOR);
        if (!sh_hook_site_place_with(SH_API_SITE_ENTITY_POOL_RETURN, entity_recycle))
            return sh_hook_site_why(SH_API_SITE_ENTITY_POOL_RETURN);
#endif
        return NULL;
    }
    if (creation_active) return NULL;
#ifndef SH_SCRIPT_PURE
    if (!sh_companions_spawn_ready()) return "the game's CallSpawn site is unavailable";
#endif
    if (e && e->slots && e->slot_spawn_id && e->resolve) {
        int n = e->slots();
        if (n > 0) {
            initial_entities = calloc((size_t)n, sizeof *initial_entities);
            if (!initial_entities) return "not enough memory to enumerate map entities";
        }
        for (int i = 0; i < n; i++) {
            uint32_t id = e->slot_spawn_id(i);
            if (id != SH_SCRIPT_SPAWN_ID_NONE && id != SH_SCRIPT_SPAWN_ID_WORLD && e->resolve(id))
                initial_entities[initial_count++] = id;
        }
    }
    creation_active = 1;
#ifndef SH_SCRIPT_PURE
    sh_companions_set_spawn_subscriber(entity_after_spawn, sh_script_hooks_spawn_wanted);
#endif
    return NULL;
}

static void lifetime_register(void)
{
    sh_script_set_hook_place(SH_SCRIPT_HOOK_ENTITY_CREATED, place_lifetime);
    sh_script_set_hook_place(SH_SCRIPT_HOOK_ENTITY_REMOVED, place_lifetime);
    sh_script_api_add_ticker(replay_entities);
    sh_script_api_add_closer(lifetime_close);
}

#endif
