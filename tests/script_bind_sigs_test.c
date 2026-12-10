/* script_bind_sigs_test.c -- verifies every build 13954591 dual-renderer
 * signature and detour prologue window in script_bind_sigs.c against both
 * DOOMx64vk.exe and DOOMx64.exe. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "signatures.h"
#include "host_image.h"
#include "x64_len.h"
#include "script/api/physics/script_api_bind.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

#include "image_map.h"

/* The signatures this test reads, in the order of its rva[] indexes. */
static const sh_sig_id k_bind[] = {
    SH_SIG_BindEntity, SH_SIG_BindToJointShort, SH_SIG_BindToTag, SH_SIG_UnbindEntity, SH_SIG_EntitySetOpacity,
    SH_SIG_ModelSetParmVec4, SH_SIG_RenderEntityUpdate
};
typedef char k_bind_matches_enum[sizeof k_bind / sizeof k_bind[0] == SH_BIND_SIG_COUNT ? 1 : -1];

static void check_image(const char *path)
{
    wchar_t wide[MAX_PATH];
    uint32_t size = 0, rva[SH_BIND_SIG_COUNT];
    uint8_t *base = test_image_read32(path, &size);
    const sh_build_identity *identity;
    int vk, n;
    unsigned flags = 0;

    if (!base) { printf("FAIL cannot map %s\n", path); g_fail = 1; return; }
    MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH);
    identity = sh_host_test_bind_image(base, wide);
    if (!identity) { printf("FAIL %s is not a supported executable\n", path); g_fail = 1; return; }
    vk = identity->vulkan;
    printf("image %s: %s\n", path, identity->label);

    for (n = 0; n < (int)(sizeof k_bind / sizeof k_bind[0]); n++) {
        const sig_entry *e = &SH_SIGNATURES[k_bind[n]];
        sig_result r;
        rva[n] = 0;
        if (sig_resolve_one(base, e, &r) != SIG_OK || !r.addr) {
            printf("FAIL %s did not resolve uniquely\n", e->name);
            g_fail = 1;
            continue;
        }
        CHECK(r.rva == (vk ? e->rva_vk : e->rva_gl));
        rva[n] = r.rva;
        printf("  %-22s rva=0x%X\n", e->name, r.rva);
    }
    CHECK(n == SH_BIND_SIG_COUNT);

    /* idEntity::SetOpacity: 17-byte clean position-independent prologue */
    if (rva[SH_BIND_SIG_SET_OPACITY]) {
        flags = 0;
        CHECK(sh_x64_stolen_boundary(base + rva[SH_BIND_SIG_SET_OPACITY], 64, 14, 48, &flags)
              == SH_BIND_SET_OPACITY_STOLEN);
        CHECK((flags & (SH_X64_RIP_RELATIVE | SH_X64_BRANCH_REL | SH_X64_LEAVES)) == 0);
    }

    /* idRenderModel::SetParmVec4: 14-byte prologue with RIP-relative security-cookie load at +4 */
    if (rva[SH_BIND_SIG_MODEL_SET_VEC4]) {
        const uint8_t *p = base + rva[SH_BIND_SIG_MODEL_SET_VEC4];
        flags = 0;
        CHECK(sh_x64_stolen_boundary(p, 64, 14, 48, &flags) == SH_BIND_MODEL_VEC4_STOLEN);
        CHECK((flags & (SH_X64_BRANCH_REL | SH_X64_LEAVES)) == 0);
        CHECK(p[SH_BIND_MODEL_VEC4_RIP_LOAD + 0] == 0x48 &&
              p[SH_BIND_MODEL_VEC4_RIP_LOAD + 1] == 0x8B &&
              p[SH_BIND_MODEL_VEC4_RIP_LOAD + 2] == 0x05);
    }

    free(base);
}

int main(int argc, char **argv)
{
    int i;
    if (argc < 2) { printf("script_bind_sigs_test: no images given; skipped\n"); return 0; }
    for (i = 1; i < argc; i++) check_image(argv[i]);
    if (g_fail) return 1;
    printf("script_bind_sigs_test: ok\n");
    return 0;
}
