/* weapon_family_sigs.c -- build 13954591 dual-renderer signatures for the three
 * SnapMap editor snapWeaponFamily readers (verified unique and detour-safe on
 * both DOOMx64vk.exe and DOOMx64.exe). */
#include <stddef.h>
#include "weapon_family.h"

const sig_entry SH_WEAPON_FAMILY_SIGNATURES[] = {
    /* Hook A: EntityPalette weapon-family filter predicate (VK 0x11a9a10 / GL 0x11a8b00).
     * Stolen window: 19 bytes, position-independent (REPLAYS). */
    { "PaletteWeaponFamilyFilter",
      "48 8B C4 57 48 81 EC C0 00 00 00 48 C7 40 B8 FE FF FF FF",
      0x11A9A10u, 0x11A8B00u },
    /* Hook B: idWeaponContextListController loadout exclusion-mask builder (VK 0x11576d0 / GL 0x11568c0).
     * Stolen window: 14 bytes, position-independent (REPLAYS). */
    { "LoadoutExclusionBuilder",
      "48 89 5C 24 20 41 56 48 83 EC 20 45 33 F6 48 89 6C 24 30 48 8B D9 48 89 7C 24 40",
      0x11576D0u, 0x11568C0u },
    /* Hook C: idWeaponContextListController slot 13 duplicate-family eviction (VK 0x1157480 / GL 0x1156670).
     * Stolen window: 18 bytes with one relative call (E8) at offset 13. */
    { "LoadoutDuplicateEvict",
      "48 89 5C 24 18 55 48 83 EC 20 48 8B D9 E8",
      0x1157480u, 0x1156670u },
    { NULL, NULL, 0, 0 }
};
