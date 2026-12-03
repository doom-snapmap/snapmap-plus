/* weapon_family.h -- extended custom snapWeaponFamily_t IDs in the SnapMap editor.
 *
 * Play readers (GiveItem, UseableWeaponComponent, Player_GiveItem) already compare
 * idDeclWeapon::snapWeaponFamily (+0x13D4) by exact 32-bit ==, so tagged positive
 * int32 IDs SH_MR_WPN_EXT_VALUE(1..16383) (0x40010000..0x7FFF0000 <= INT_MAX) work
 * natively in Play with zero runtime hooks.
 *
 * The three editor sites below use bitwise & / | on snapWeaponFamily and would
 * collide on bit 30 / bits 16..29 across distinct custom families. This module
 * detours those three editor-only sites so extended IDs compare by exact equality
 * while stock bits (0..15) keep exact native bitmask behavior. */
#ifndef BACKEND_WEAPON_FAMILY_H
#define BACKEND_WEAPON_FAMILY_H

#include <stdint.h>
#include "signatures.h"
#include "modregistry.h"

#ifdef __cplusplus
extern "C" {
#endif

enum sh_weapon_family_sig {
    SH_WF_SIG_PALETTE_FILTER = 0,
    SH_WF_SIG_LOADOUT_EXCL   = 1,
    SH_WF_SIG_LOADOUT_EVICT  = 2,
    SH_WF_SIG_COUNT          = 3
};

extern const sig_entry SH_WEAPON_FAMILY_SIGNATURES[];

/* Verified build 13954591 detour windows (both VK and GL). */
#define SH_WF_FILTER_STOLEN     19
#define SH_WF_EXCL_STOLEN       14
#define SH_WF_EVICT_STOLEN      18
#define SH_WF_EVICT_CALL_OFF    13

/* Verified build 13954591 struct offsets (identical on VK and GL). */
#define SH_WF_PALETTE_LIST_OFF    0x0010u
#define SH_WF_PALETTE_COUNT_OFF   0x0018u
#define SH_WF_PALETTE_ROW_STRIDE  0x06F0u
#define SH_WF_PALETTE_WEAPON_OFF  0x0578u
#define SH_WF_DECL_FAMILY_OFF     0x13D4u
#define SH_WF_LOADOUT_CUR_OFF     0x0038u
#define SH_WF_LOADOUT_SLOTS_OFF   0x0058u
#define SH_WF_LOADOUT_COUNT_OFF   0x0060u
#define SH_WF_LOADOUT_PALETTE_OFF 0x00A8u
#define SH_WF_LOADOUT_MAX_SLOTS   64

/* Pure rule helpers (tested offline in tests/weapon_family_test.c). */
int sh_weapon_family_is_extended(uint32_t fam);

/* Evaluate the palette weapon-family filter for a verified weapon row whose
 * idDeclWeapon::snapWeaponFamily is `fam`.
 * - exclude_mode == 0 (Weapon Mod dropdown): extended `mask` matches only `fam == mask`;
 *   stock `mask` uses `(fam & mask) != 0`.
 * - exclude_mode != 0 (Loadout slot picker): extended `fam` is excluded iff present in
 *   `excl_ids[0..excl_n)`; stock `fam` is excluded iff `(fam & (mask & 0xFFFFu)) != 0`. */
int sh_weapon_family_filter_match(uint32_t fam, uint32_t mask, int exclude_mode,
                                  const uint32_t *excl_ids, int excl_n);

/* After the native loadout duplicate-eviction loop runs for slot `cur_idx` (now holding
 * weapon family `cur_fam`), restore any other slot `i != cur_idx` whose prior weapon had
 * a distinct extended family ID that bitwise & falsely evicted. Returns restored count. */
int sh_weapon_family_loadout_restore(uint32_t cur_fam, int cur_idx,
                                     void **slots, void *const *saved_slots,
                                     const uint32_t *saved_fams, int count);

/* Install all three editor-only detours. Returns 1 when all three are in place. */
int sh_weapon_family_install(const uint8_t *module_base);

#ifdef __cplusplus
}
#endif

#endif /* BACKEND_WEAPON_FAMILY_H */
