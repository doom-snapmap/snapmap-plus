/* One owner for inventory access in Lua bindings and engine notifications.
 * Lists and their members are borrowed only during a call on the game thread. */
#ifndef SH_WEAPON_OBJECTS_H
#define SH_WEAPON_OBJECTS_H

#include "script_api_weapon_internal.h"

typedef struct sh_weapon_objects {
    void *(*inventory)(void *owner);
    void *(*item)(void *inventory, int index);
    void *(*equipped)(void *owner);
    const char *(*name)(const void *decl);
    int (*set_mode)(void *weapon, unsigned mode, unsigned char force);
    void (*charge)(void *weapon, float fraction);
    void (*full)(void *weapon);
    void (*discharge)(void *weapon, unsigned char force);
    int (*add)(void *component, void *decl, int slot, unsigned char apply);
    void (*refresh)(void *component, void *decl);
    int (*burning)(void *actor, float *intensity, float *rate, void **source);
} sh_weapon_objects;

void sh_weapon_objects_bind(const sh_weapon_objects *engine);
void sh_weapon_push_object(lua_State *L, void *player, void *object, int kind);
int sh_weapon_spread_profile(const char *name, float *range, int *ticks, float *rate, float *threshold);

/* Keys are valid only for the matching, possibly nested, damage dispatch. */
uint64_t sh_weapon_damage_begin(void *parms, const void *trace);
void sh_weapon_damage_fields(lua_State *L, uint64_t key);
void sh_weapon_damage_end(uint64_t key);
int sh_weapon_shot(void *attacker, const char *weapon, const char *projectile, void *fp, int count);

#endif

