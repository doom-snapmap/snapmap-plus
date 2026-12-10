/* weapon_family_sigs_test.c -- dual-image signature and detour-window audit for
 * the three SnapMap editor snapWeaponFamily hooks (weapon_family_sigs.c). */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "weapon_family.h"
#include "host_image.h"
#include "x64_len.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

#include "image_map.h"

/* The signatures this test reads, in the order of its rva[] indexes. */
static const sh_sig_id k_wf[] = {
    SH_SIG_PaletteWeaponFamilyFilter, SH_SIG_LoadoutExclusionBuilder, SH_SIG_LoadoutDuplicateEvict
};
typedef char k_wf_matches_enum[sizeof k_wf / sizeof k_wf[0] == SH_WF_SIG_COUNT ? 1 : -1];

static void check_image(const char *path)
{
    wchar_t wide[MAX_PATH];
    uint32_t size = 0;
    uint8_t *base = test_image_read32(path, &size);
    const sh_build_identity *identity;
    sig_result r[SH_WF_SIG_COUNT];
    unsigned flags = 0;
    int i, vk;

    if (!base) { printf("FAIL cannot map %s\n", path); g_fail = 1; return; }
    MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH);
    identity = sh_host_test_bind_image(base, wide);
    if (!identity) { printf("FAIL %s is not a supported executable\n", path); g_fail = 1; free(base); return; }
    vk = identity->vulkan;
    printf("image %s: %s\n", path, identity->label);

    for (i = 0; i < SH_WF_SIG_COUNT; ++i) {
        sig_result scan;
        uint32_t want = vk ? SH_SIGNATURES[k_wf[i]].rva_vk : SH_SIGNATURES[k_wf[i]].rva_gl;
        CHECK(sig_scan_one(base, &SH_SIGNATURES[k_wf[i]], &scan) == SIG_OK);
        CHECK(sig_resolve_one(base, &SH_SIGNATURES[k_wf[i]], &r[i]) == SIG_OK);
        CHECK(scan.rva == want && r[i].rva == want);
        printf("  %-26s rva=0x%X\n", SH_SIGNATURES[k_wf[i]].name, r[i].rva);
    }

    /* Hook A: 19 bytes, position-independent */
    flags = 0;
    CHECK(sh_x64_stolen_boundary(base + r[SH_WF_SIG_PALETTE_FILTER].rva, 64, 14, 48, &flags) == SH_WF_FILTER_STOLEN);
    CHECK((flags & (SH_X64_RIP_RELATIVE | SH_X64_BRANCH_REL | SH_X64_LEAVES)) == 0);

    /* Hook B: 14 bytes, position-independent */
    flags = 0;
    CHECK(sh_x64_stolen_boundary(base + r[SH_WF_SIG_LOADOUT_EXCL].rva, 64, 14, 48, &flags) == SH_WF_EXCL_STOLEN);
    CHECK((flags & (SH_X64_RIP_RELATIVE | SH_X64_BRANCH_REL | SH_X64_LEAVES)) == 0);

    /* Hook C: 18 bytes with one relative call (E8) at offset 13 */
    flags = 0;
    CHECK(sh_x64_stolen_boundary(base + r[SH_WF_SIG_LOADOUT_EVICT].rva, 64, 14, 48, &flags) == SH_WF_EVICT_STOLEN);
    CHECK((base + r[SH_WF_SIG_LOADOUT_EVICT].rva)[SH_WF_EVICT_CALL_OFF] == 0xE8);
    CHECK((flags & SH_X64_BRANCH_REL) != 0);
    CHECK((flags & (SH_X64_RIP_RELATIVE | SH_X64_LEAVES)) == 0);

    free(base);
}

int main(int argc, char **argv)
{
    int i;
    if (argc < 2) {
        printf("weapon_family_sigs_test: no images given (pass -Doom / -DoomAlt)\n");
        return 0;
    }
    for (i = 1; i < argc; ++i) check_image(argv[i]);
    printf("weapon_family_sigs_test: %s\n", g_fail ? "FAIL" : "PASS");
    return g_fail ? 1 : 0;
}
