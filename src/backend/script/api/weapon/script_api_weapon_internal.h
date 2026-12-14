/* script_api_weapon_internal.h -- shared internals between script_api_weapon.c
 * (Lua bindings, idHands enum tables, map-end teardown tracking) and
 * script_weapon_hooks.c (tracer/spread/parm registries, pure weapon rules,
 * engine side and detours). Not for other modules: they use script_api_weapon.h. */
#ifndef SH_SCRIPT_API_WEAPON_INTERNAL_H
#define SH_SCRIPT_API_WEAPON_INTERNAL_H

#include <stdint.h>
#include "script_api_weapon.h"
#include "../../script_api_common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sh_weap_hook_ctx {
    sh_script_handle ply_h;
    const char      *wep1;
    const char      *wep2;
    int              fire_mode;
    int              suppress;
} sh_weap_hook_ctx;

/* Provided by script_api_weapon.c, called by script_weapon_hooks.c. */
uint32_t sh_weap_player_spawn_id(void *ply);
void     sh_weap_prop_bag_free(sh_node_prop_bag *bag);
int      sh_weap_prop_bag_copy(sh_node_prop_bag *dst, const sh_node_prop_bag *src);

/* Provided by script_weapon_hooks.c, called by script_api_weapon.c. */
int      sh_weap_set_spread_response(const char *name, float crouch_range, int crouch_ticks,
                                     float move_rate, float threshold);
void     sh_weap_clear_spread_responses(const char *salt);
void     sh_weap_clear_parm_overrides(void);

#ifdef SH_DIAG
void     sh_weap_reset_diag_tracer_log(void);
#endif

#ifndef SH_SCRIPT_PURE
void     sh_weap_restore_pickup_slots(void);
int      sh_weap_want_tracer_hooks(void);
void    *sh_weap_player_equipped(void *player);
#endif

#ifdef __cplusplus
}
#endif

#endif /* SH_SCRIPT_API_WEAPON_INTERNAL_H */
