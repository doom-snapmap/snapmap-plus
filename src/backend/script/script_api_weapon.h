/* script_api_weapon.h -- Scripted Weapons (SWEP) hooks and player inventory
 * methods for the DOOM 2016 Engine API (build 13954591, Vulkan and OpenGL).
 *
 * Hooks (0% overhead on stock weapons when no mod registers a hook):
 *   on.weapon_deploy(key, fn(player, weapon_decl))
 *   on.weapon_holster(key, fn(player, old_decl, new_decl)) -> false cancels switch
 *   on.weapon_fire(key, fn(player, weapon_decl, info)) -> false suppresses stock shot
 *
 * Player methods:
 *   ply:active_weapon()               -> string | nil
 *   ply:give_weapon(def)              -> bool
 *   ply:select_weapon(def)            -> bool
 */
#ifndef SH_SCRIPT_API_WEAPON_H
#define SH_SCRIPT_API_WEAPON_H

#include <stddef.h>
#include <stdint.h>
#include "../signatures.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sh_script_weapon_engine {
    int (*active_weapon)(void *player, char *out, size_t cap);
    int (*give_weapon)(void *player, const char *decl_name);
    int (*select_weapon)(void *player, const char *decl_name);
} sh_script_weapon_engine;

void sh_script_weapon_set_engine(const sh_script_weapon_engine *engine);
void sh_script_weapon_register(void);

/* Pure dispatch helper for on.weapon_fire(ply, weapon_decl, info): returns 1 to
 * allow stock firing, 0 if a handler returned false to suppress stock firing. */
int  sh_script_weapon_fire_check(uint64_t ply_h, const char *weapon_decl);

#ifndef SH_SCRIPT_PURE
int sh_script_weapon_install(const uint8_t *module_base);
#endif

enum sh_weapon_sig {
    SH_WEAP_SIG_SELECT_WEAPON,
    SH_WEAP_SIG_UPDATE_WEAPON,
    SH_WEAP_SIG_RESOLVE_FIRE,
    SH_WEAP_SIG_COUNT
};
extern const sig_entry SH_WEAPON_SIGNATURES[];

/* Verified build 13954591 detour windows (both renderers). */
#define SH_WEAP_SELECT_STOLEN       14
#define SH_WEAP_UPDATE_STOLEN       19
#define SH_WEAP_RESOLVE_FIRE_STOLEN 16

#ifdef __cplusplus
}
#endif

#endif /* SH_SCRIPT_API_WEAPON_H */
