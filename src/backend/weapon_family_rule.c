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
    if (sh_weapon_family_is_extended(fam)) {
        if (excl_ids && excl_n > 0) {
            for (i = 0; i < excl_n; ++i)
                if (excl_ids[i] == fam) return 0;
        }
        return 1;
    }
    return (fam & (mask & 0xFFFFu)) == 0u ? 1 : 0;
}

int sh_weapon_family_loadout_restore(uint32_t cur_fam, int cur_idx,
                                     void **slots, void *const *saved_slots,
                                     const uint32_t *saved_fams, int count)
{
    int i, restored = 0;
    if (!slots || !saved_slots || !saved_fams || count <= 0) return 0;
    if (!sh_weapon_family_is_extended(cur_fam)) return 0;
    for (i = 0; i < count; ++i) {
        if (i == cur_idx) continue;
        if (sh_weapon_family_is_extended(saved_fams[i]) && saved_fams[i] != cur_fam) {
            if (slots[i] != saved_slots[i]) {
                slots[i] = saved_slots[i];
                restored++;
            }
        }
    }
    return restored;
}
