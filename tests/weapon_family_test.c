/* weapon_family_test.c -- offline pure-C unit tests for extended custom
 * snapWeaponFamily_t editor filter and loadout eviction rules (weapon_family_rule.c). */
#include <stdio.h>
#include <stdint.h>
#include "weapon_family.h"

static int g_checks, g_failed;
#define CHECK(expr) do { \
    g_checks++; \
    if (!(expr)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); g_failed++; } \
} while (0)

static void test_is_extended(void)
{
    CHECK(!sh_weapon_family_is_extended(0u));
    CHECK(!sh_weapon_family_is_extended(1u));                 /* stock COMBAT_SHOTGUN */
    CHECK(!sh_weapon_family_is_extended(32768u));             /* stock CHAINSAW */
    CHECK(!sh_weapon_family_is_extended(65536u));             /* legacy bit 16 */
    CHECK(!sh_weapon_family_is_extended(0xFFFFFFFFu));        /* WEAPON_FAMILY_NONE (-1) */
    CHECK(sh_weapon_family_is_extended(SH_MR_WPN_EXT_VALUE(1)));
    CHECK(sh_weapon_family_is_extended(SH_MR_WPN_EXT_VALUE(42)));
    CHECK(sh_weapon_family_is_extended(SH_MR_WPN_EXT_VALUE(SH_MR_WPN_EXT_MAX)));
}

static void test_filter_match(void)
{
    uint32_t ext1 = SH_MR_WPN_EXT_VALUE(1);
    uint32_t ext2 = SH_MR_WPN_EXT_VALUE(2);
    uint32_t ext3 = SH_MR_WPN_EXT_VALUE(3);
    uint32_t stock_sg = 1u;
    uint32_t stock_cg = 1u << 6;
    uint32_t excl[2] = { ext1, ext3 };

    /* Wildcard mask (0xFFFFFFFF) always matches. */
    CHECK(sh_weapon_family_filter_match(ext1, 0xFFFFFFFFu, 0, NULL, 0) == 1);
    CHECK(sh_weapon_family_filter_match(stock_sg, 0xFFFFFFFFu, 1, excl, 2) == 1);
    CHECK(sh_weapon_family_filter_match(UINT32_MAX, stock_sg, 1, NULL, 0) == 1);

    /* Include mode (exclude_mode == 0, Weapon Mod dropdown): exact equality on extended IDs. */
    CHECK(sh_weapon_family_filter_match(ext1, ext1, 0, NULL, 0) == 1);
    CHECK(sh_weapon_family_filter_match(ext2, ext1, 0, NULL, 0) == 0);
    CHECK(sh_weapon_family_filter_match(stock_sg, ext1, 0, NULL, 0) == 0);
    CHECK(sh_weapon_family_filter_match(ext1, stock_sg, 0, NULL, 0) == 0);
    CHECK(sh_weapon_family_filter_match(stock_sg, stock_sg | stock_cg, 0, NULL, 0) == 1);
    CHECK(sh_weapon_family_filter_match(stock_cg, stock_sg, 0, NULL, 0) == 0);

    /* Exclude mode (exclude_mode == 1, Loadout slot picker):
     * other slots hold stock_sg + ext1 + ext3 -> combined mask = stock_sg | ext1 | ext3. */
    {
        uint32_t mask = stock_sg | ext1 | ext3;
        CHECK(sh_weapon_family_filter_match(ext1, mask, 1, excl, 2) == 0);     /* excluded */
        CHECK(sh_weapon_family_filter_match(ext3, mask, 1, excl, 2) == 0);     /* excluded */
        CHECK(sh_weapon_family_filter_match(ext2, mask, 1, excl, 2) == 1);     /* allowed! */
        CHECK(sh_weapon_family_filter_match(stock_sg, mask, 1, excl, 2) == 0); /* excluded */
        CHECK(sh_weapon_family_filter_match(stock_cg, mask, 1, excl, 2) == 1); /* allowed */
    }
}

static void test_loadout_restore(void)
{
    int a = 1, b = 2, c = 3, d = 4, def = 99;
    uint32_t ext1 = SH_MR_WPN_EXT_VALUE(1);
    uint32_t ext2 = SH_MR_WPN_EXT_VALUE(2);
    uint32_t stock_sg = 1u;

    /* Slot 0 picked ext1. Native bitwise & evicted slot 1 (same ext1), slot 2 (distinct ext2),
     * while leaving slot 3 (stock_sg) untouched. Restore must bring back ONLY slot 2 (distinct ext2). */
    sh_wf_slot saved[4] = { { &a, &a, ext1 }, { &b, &b, ext1 }, { &c, &c, ext2 }, { &d, &d, stock_sg } };
    void *live_slots[4] = { &a, &def, &def, &d };

    CHECK(sh_weapon_family_loadout_restore(&saved[0], 0, live_slots, saved, 4) == 1);
    CHECK(live_slots[0] == &a);
    CHECK(live_slots[1] == &def);  /* genuine duplicate stays evicted */
    CHECK(live_slots[2] == &c);    /* distinct extended family restored */
    CHECK(live_slots[3] == &d);    /* stock slot untouched */

    /* Selecting a stock weapon does not restore anything. */
    live_slots[2] = &def;
    CHECK(sh_weapon_family_loadout_restore(&saved[3], 0, live_slots, saved, 4) == 0);
    CHECK(live_slots[2] == &def);

    saved[0].family = UINT32_MAX;
    saved[1].family = UINT32_MAX;
    CHECK(!sh_weapon_family_conflict(saved, saved + 1));
    CHECK(!sh_weapon_family_conflict(saved, saved + 3));
    CHECK(!sh_weapon_family_conflict(saved + 3, saved));
    CHECK(sh_weapon_family_conflict(saved, saved));
    CHECK(sh_weapon_family_loadout_restore(saved, 0, live_slots, saved, 4) == 2);
    CHECK(live_slots[1] == &b && live_slots[2] == &c);
    live_slots[0] = &def;
    CHECK(sh_weapon_family_loadout_restore(saved + 3, 3, live_slots, saved, 4) == 1);
    CHECK(live_slots[0] == &a);
}

int main(void)
{
    test_is_extended();
    test_filter_match();
    test_loadout_restore();
    printf("weapon_family_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
