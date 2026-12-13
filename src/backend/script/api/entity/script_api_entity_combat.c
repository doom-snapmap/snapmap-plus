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

extern int sh_script_combat_apply_damage(lua_State *L, int target, const char *call);
extern int sh_script_combat_apply_hit(lua_State *L, void *victim);

static int l_damage(lua_State *L)
{
    return sh_script_combat_apply_damage(L, 1, "damage");
}

static int l_damage_hit(lua_State *L)
{
    void *victim = sh_script_api_entity(L, 1, "damage_hit", NULL);
    return sh_script_combat_apply_hit(L, victim);
}

#include "script_api_entity_combat.gen.h"

void sh_script_entity_damage_register(void)
{
    sh_script_api_add_rows(k_api_entity_combat, K_API_ENTITY_COMBAT_COUNT);
}
