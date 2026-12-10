/* weapon_family_rule.c -- pure logic for extended custom snapWeaponFamily_t IDs.
 * Linkable into offline unit tests without engine or Win32 dependencies. */
#include "weapon_family.h"

int sh_weapon_family_is_extended(uint32_t fam)
{
    return SH_MR_WPN_IS_EXT(fam) ? 1 : 0;
}

int sh_weapon_family_filter_match(uint32_t fam, uint32_t mask, int exclude_mode,
                                  const uint32_t *excl_ids, int excl_n)
{
    int i;
    if (mask == 0xFFFFFFFFu) return 1;
    if (!exclude_mode) {
        if (sh_weapon_family_is_extended(mask))
            return fam == mask ? 1 : 0;
        return (fam & mask) != 0u ? 1 : 0;
    }
    /* exclude_mode != 0 (Loadout slot picker). */
    if (fam == UINT32_MAX) return 1;
    if (sh_weapon_family_is_extended(fam)) {
        if (excl_ids && excl_n > 0) {
            for (i = 0; i < excl_n; ++i)
                if (excl_ids[i] == fam) return 0;
        }
        return 1;
    }
    return (fam & (mask & 0xFFFFu)) == 0u ? 1 : 0;
}

int sh_weapon_family_conflict(const sh_wf_slot *a, const sh_wf_slot *b)
{
    if (!a->weapon || !b->weapon) return 0;
    if (a->weapon == b->weapon) return 1;
    if (a->family == UINT32_MAX || b->family == UINT32_MAX) return 0;
    if (sh_weapon_family_is_extended(a->family) || sh_weapon_family_is_extended(b->family))
        return a->family == b->family;
    return (a->family & b->family) != 0;
}

int sh_weapon_family_loadout_restore(const sh_wf_slot *current, int cur_idx,
                                     void **slots, const sh_wf_slot *saved, int count)
{
    int i, restored = 0;
    for (i = 0; i < count; ++i) {
        if (i == cur_idx || slots[i] == saved[i].row || !saved[i].weapon) continue;
        if (current->family != UINT32_MAX && saved[i].family != UINT32_MAX &&
            !(sh_weapon_family_is_extended(current->family) && sh_weapon_family_is_extended(saved[i].family))) continue;
        if (sh_weapon_family_conflict(current, saved + i)) continue;
        slots[i] = saved[i].row;
        restored++;
    }
    return restored;
}
