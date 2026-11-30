/* script_weapon_sigs.c -- build 13954591 dual-renderer signatures for
 * scripted weapons (SelectWeapon, UpdateWeapon, ResolveFire). */
#include <stddef.h>
#include "script_api_weapon.h"

const sig_entry SH_WEAPON_SIGNATURES[] = {
    { "PlayerSelectWeapon",
      "48 89 6C 24 18 56 41 56 41 57 48 83 EC 30 45 0F B6 F9",
      0xE44330u, 0xE43810u },
    { "PlayerUpdateWeapon",
      "40 55 53 57 48 8D AC 24 F0 FB FF FF",
      0xE46970u, 0xE45E50u },
    { "WeaponResolveFire",
      "40 53 55 56 57 41 56 41 57 48 81 EC D8 09 00 00",
      0xF21560u, 0xF209D0u },
    { NULL, NULL, 0, 0 }
};
