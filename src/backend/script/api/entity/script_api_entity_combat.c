/* Actor combat queries and notifications. */
#include "../../script_api_common.h"
#include "../../script_internal.h"

static int l_health_fraction(lua_State *L)
{
    float cur, max;
    void *ent = sh_script_api_entity(L, 1, "health_fraction", NULL);
    if (!ent || !sh_script_api_health(ent, &cur, &max) || max <= 0) { lua_pushnil(L); return 1; }
    lua_pushnumber(L, cur / max);
    return 1;
}

#include "script_api_entity_actors.gen.h"

void sh_script_entity_combat_register(void)
{
    sh_script_api_add_rows(k_api_entity_actors, K_API_ENTITY_ACTORS_COUNT);
}
