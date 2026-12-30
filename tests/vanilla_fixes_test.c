/* vanilla_fixes_test.c -- unit and binary-site tests for the isolated built-in vanilla_fixes module.
 *
 *   vanilla_fixes_test.exe [<DOOMx64vk.exe> [<DOOMx64.exe>]]
 *
 * Covers: enable/disable isolation toggle, surgical decl text patches, multi-block md6Def repairs,
 * binary version upgrades (mp_slicer _default.bmd6anim, zero threes font), vulkan_pipelines.bin filtering,
 * missing-resource synthesis (remaplist.md6remap, 4x4 transparent BC7 .bimage, empty AAS2 v3.29 .baas),
 * missing vanilla string fallback emission, and (with executables) all dual-renderer signatures and bind
 * sites on both DOOMx64vk.exe and DOOMx64.exe. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/backend/vanilla_fixes.h"
#include "../src/backend/vanilla_vk.h"
#include "../src/backend/signatures.h"
#include "../src/backend/host_image.h"
#include "image_map.h"

static int g_failed, g_checks;
#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)

static void test_toggle_and_wants(void)
{
    printf("-- toggle and wants_resource filtering\n");
    sh_vanilla_fixes_set_enabled(1);
    CHECK(sh_vanilla_fixes_enabled() == 1);
    CHECK(sh_vanilla_fixes_wants_resource("remaplist.md6remap") == 1);
    CHECK(sh_vanilla_fixes_wants_resource("VULKAN_PIPELINES.BIN") == 1);
    CHECK(sh_vanilla_fixes_wants_resource("generated/spirv/autoexposure.bspirv") == 1);
    CHECK(sh_vanilla_fixes_wants_resource("generated\\SPIRV\\computepostprocess.bspirv") == 1);
    CHECK(sh_vanilla_fixes_wants_resource("generated\\decls\\articulatedfigure\\zion\\characters\\monsters\\pinky_auto.decl") == 1);
    CHECK(sh_vanilla_fixes_wants_resource("generated/maps/classic_palette_01/classic_palette_01.baas_monster24") == 1);
    CHECK(sh_vanilla_fixes_wants_resource("generated/maps/game/shell_map/shell_map.baas_botplayer") == 1);
    /* Must NOT claim user maps, Grid Rooms, or ordinary stock decls. */
    CHECK(sh_vanilla_fixes_wants_resource("generated/maps/modules/classic/classic_90/classic_90.baas_monster24") == 0);
    CHECK(sh_vanilla_fixes_wants_resource("generated/maps/smpnavgrid/grid/grid.baas_monster24") == 0);
    CHECK(sh_vanilla_fixes_wants_resource("generated/decls/entitydef/player.decl") == 0);

    /* Disabled gate isolates everything. */
    sh_vanilla_fixes_set_enabled(0);
    CHECK(sh_vanilla_fixes_enabled() == 0);
    CHECK(sh_vanilla_fixes_wants_resource("remaplist.md6remap") == 0);
    CHECK(sh_vanilla_fixes_wants_resource("generated/decls/articulatedfigure/zion/characters/monsters/pinky_auto.decl") == 0);
    sh_vanilla_fixes_set_enabled(1);
}

static void test_decl_and_block_patches(void)
{
    unsigned char *out = NULL;
    size_t out_len = 0;

    printf("-- surgical decl and md6Def block patches\n");
    /* pinky_auto model "" -> pinky.md6 */
    {
        const char *src = "{\r\nsettings {\r\n\tmodel \"\"\r\n\tskin \"\"\r\n}\r\n}";
        CHECK(sh_vanilla_fixes_patch_resource(
            "generated/decls/articulatedfigure/zion/characters/monsters/pinky_auto.decl",
            (const unsigned char *)src, strlen(src), &out, &out_len) == 1);
        CHECK(out != NULL && strstr((const char *)out, "model \"zion/characters/monsters/pinky/base/pinky.md6\"") != NULL);
        HeapFree(GetProcessHeap(), 0, out);
        out = NULL;
    }

    /* footsteps/mp_mancubus missing num = 1 */
    {
        const char *src = "\t\tricketyMetal = {\r\n\t\t\tdecalMaterial = {\r\n\t\t\t\titem[0] = \"foo\";\r\n\t\t\t}\r\n";
        CHECK(sh_vanilla_fixes_patch_resource(
            "generated/decls/projectileimpacteffect/footsteps/mp_mancubus.decl",
            (const unsigned char *)src, strlen(src), &out, &out_len) == 1);
        CHECK(out != NULL && strstr((const char *)out, "num = 1;\r\n\t\t\t\titem[0]") != NULL);
        HeapFree(GetProcessHeap(), 0, out);
        out = NULL;
    }

    /* mp_commandeer item[11] -> item[10] */
    {
        const char *src = "\t\t\titem[11] = {\r\n\t\t\t\tmode = \"online/pvp/chargeball\";\r\n\t\t\t}\r\n";
        CHECK(sh_vanilla_fixes_patch_resource(
            "generated/decls/pvpmap/online/pvp/mp_commandeer.decl",
            (const unsigned char *)src, strlen(src), &out, &out_len) == 1);
        CHECK(out != NULL && strstr((const char *)out, "item[10] = {") != NULL && strstr((const char *)out, "item[11]") == NULL);
        HeapFree(GetProcessHeap(), 0, out);
        out = NULL;
    }

    /* player/tp_body.md6: dead ae_attachCamera + 3 duplicate alias blocks removed */
    {
        const char *src =
            "events {\r\n"
            "\t\tanim \"md6/cineractive/maps/resource_ops/satellite_room_b/scan_techbody_player.md6anim\" {\r\n"
            "\t\t\tevent \"ae_attachCamera\" {\r\n\t\t\t\tframe 0\r\n\t\t\t}\r\n"
            "\t\t\tevent \"ae_detachCamera\" {\r\n\t\t\t\tframe 230\r\n\t\t\t}\r\n"
            "\t\t}\r\n"
            "\t\talias {\r\n\t\t\tname \"bodyReactions/blast/blastlargemidair_fwd\"\r\n\t\t}\r\n"
            "\t\talias {\r\n\t\t\tname \"interactions/zombie_hell/death/death_front_grab\"\r\n\t\t}\r\n"
            "\t\talias {\r\n\t\t\tname \"cineractive/lazarus_labs/checkpoint_intro_player\"\r\n\t\t}\r\n"
            "\t\talias {\r\n\t\t\tname \"bodyReactions/blast/blastlargemidair_fwd\"\r\n\t\t}\r\n"
            "\t\talias {\r\n\t\t\tname \"interactions/zombie_hell/death/death_front_grab\"\r\n\t\t}\r\n"
            "\t\talias {\r\n\t\t\tname \"cineractive/lazarus_labs/checkpoint_intro_player\"\r\n\t\t}\r\n"
            "\t}\r\n";
        CHECK(sh_vanilla_fixes_patch_resource(
            "generated/decls/md6def/player/tp_body.md6.decl",
            (const unsigned char *)src, strlen(src), &out, &out_len) == 1);
        CHECK(out != NULL);
        if (out) {
            char *s = (char *)malloc(out_len + 1);
            CHECK(s != NULL);
            if (s) {
                const char *p1, *p2;
                memcpy(s, out, out_len);
                s[out_len] = '\0';
                CHECK(strstr(s, "ae_attachCamera") == NULL);
                CHECK(strstr(s, "ae_detachCamera") != NULL);
                p1 = strstr(s, "bodyReactions/blast/blastlargemidair_fwd");
                p2 = p1 ? strstr(p1 + 1, "bodyReactions/blast/blastlargemidair_fwd") : NULL;
                CHECK(p1 != NULL && p2 == NULL);
                p1 = strstr(s, "checkpoint_intro_player");
                p2 = p1 ? strstr(p1 + 1, "checkpoint_intro_player") : NULL;
                CHECK(p1 != NULL && p2 == NULL);
                free(s);
            }
            HeapFree(GetProcessHeap(), 0, out);
            out = NULL;
        }
    }
}

static void test_binary_repairs_and_synth(void)
{
    unsigned char *out = NULL;
    size_t out_len = 0;
    int owns = 0;

    printf("-- binary version repairs, vulkan_pipelines filter, and synthesis\n");
    /* mp_slicer _default.bmd6anim: 0x25 -> 0x26 */
    {
        unsigned char anim[16] = { 0x25, 0x02, 0x41, 0x4D, 0xFF, 0xFF };
        CHECK(sh_vanilla_fixes_patch_resource(
            "cooked/anim/md6/objects/weapons/explosives/mp_slicer/assets/mesh/mp_slicer.md6skl/_default.bmd6anim",
            anim, sizeof anim, &out, &out_len) == 1);
        CHECK(out != NULL && out_len == sizeof anim && out[0] == 0x26 && out[1] == 0x02);
        HeapFree(GetProcessHeap(), 0, out);
        out = NULL;
    }

    /* zero threes font: idf* (0x2A) -> idf+ (0x2B) with 0x00, 0x08 inserted at +10 */
    {
        unsigned char font[16] = { 'i','d','f',0x2A, 0x00,0x40, 0x00,0x3B, 0xFF,0xF0, 0x00,0xC3, 0x10,0x10,0x08,0x08 };
        CHECK(sh_vanilla_fixes_patch_resource(
            "fonts/zero_threes/64_df.dat", font, sizeof font, &out, &out_len) == 1);
        CHECK(out != NULL && out_len == sizeof font + 2u &&
              out[3] == 0x2B && out[10] == 0x00 && out[11] == 0x08 &&
              out[12] == 0x00 && out[13] == 0xC3);
        HeapFree(GetProcessHeap(), 0, out);
        out = NULL;
    }

    /* vulkan_pipelines.bin: drops absent 'waterunlit', keeps 'default' */
    {
        unsigned char buf[128];
        size_t p = 0;
        memset(buf, 0, sizeof buf);
        buf[0] = 2; /* ver=2 */
        buf[4] = 2; /* cnt=2 */
        p = 8;
        /* Entry 0: "waterunlit" (len 10) + 36B body (extra_cnt=0) */
        buf[p] = 10; p += 4;
        memcpy(buf + p, "waterunlit", 10); p += 10;
        p += 36;
        /* Entry 1: "default" (len 7) + 36B body (extra_cnt=1) + 4B extra */
        buf[p] = 7; p += 4;
        memcpy(buf + p, "default", 7); p += 7;
        buf[p + 20] = 1;
        p += 36 + 4;
        CHECK(sh_vanilla_fixes_patch_resource("vulkan_pipelines.bin", buf, p, &out, &out_len) == 1);
        CHECK(out != NULL && out[0] == 2 && out[4] == 1 && out_len == 8u + 4u + 7u + 36u + 4u);
        HeapFree(GetProcessHeap(), 0, out);
        out = NULL;
    }

    /* Synthesis: remaplist, missing decal bimage, stock empty baas, dynamicsnapmap botplayer baas, bfoliage */
    CHECK(sh_vanilla_fixes_synth_resource("remaplist.md6remap", &out, &out_len, &owns) == 1);
    CHECK(out != NULL && out_len == 1 && out[0] == '\n' && owns == 0);

    CHECK(sh_vanilla_fixes_synth_resource("generated/decalatlas/decals/ground/snow_1.bimage", &out, &out_len, &owns) == 1);
    CHECK(out != NULL && out_len == 78 && out[4] == 0x07 && out[5] == 0x4D && out[6] == 0x49 && out[7] == 0x42);

    CHECK(sh_vanilla_fixes_synth_resource("generated/maps/classic_palette_01/classic_palette_01.baas_monster24",
                                          &out, &out_len, &owns) == 1);
    CHECK(out != NULL && out_len == 482 && owns == 1 &&
          out[0] == 0x32 && out[1] == 0x53 && out[2] == 0x41 && out[3] == 0x41 &&
          out[4] == 0x03 && out[5] == 0x1D);
    if (out && owns) HeapFree(GetProcessHeap(), 0, out);

    /* Must NOT intercept DynamicSnapMap AAS files (NULL AAS is the engine's safe sentinel in Play). */
    CHECK(sh_vanilla_fixes_wants_resource("generated/maps/dynamicsnapmap/dynamicsnapmap.baas_botplayer") == 0);
    CHECK(sh_vanilla_fixes_wants_resource("generated/maps/dynamicsnapmap/dynamicsnapmap.baas_monster24") == 0);

    /* v2 decl patches: magic_glass blendProgram, mp_uac_striker cut_front_kill + camera, demonplayer_baron */
    {
        const char *src = "\tstageProgram\t\thud_magic_glass_broken\r\n\tblendProgram\t\thud_magic_blend_broken\r\n";
        CHECK(sh_vanilla_fixes_patch_resource(
            "generated/decls/material/textures/effects/hud/magic_glass_broken_1.decl",
            (const unsigned char *)src, strlen(src), &out, &out_len) == 1);
        CHECK(out != NULL && strstr((const char *)out, "// stageProgram") != NULL &&
              strstr((const char *)out, "// blendProgram") != NULL);
        HeapFree(GetProcessHeap(), 0, out);
        out = NULL;
    }
    {
        const char *src =
            "anim \"md6/characters/humans/mp_male/motion/from/player__human__base__mechanics__syncmelee__kill__mp_pinky/chainsaw/cut_front_kill.md6anim\" {\r\n"
            "\tevent \"ae_attachCamera\" {\r\n\t\tstring \"camera\"\r\n\t}\r\n"
            "\tevent \"ae_other\" {\r\n\t\tstring \"camera\"\r\n\t}\r\n}\r\n";
        CHECK(sh_vanilla_fixes_patch_resource(
            "generated/decls/md6def/zion/characters/humans/mp_male/mp_uac_striker.md6.decl",
            (const unsigned char *)src, strlen(src), &out, &out_len) == 1);
        CHECK(out != NULL);
        if (out) {
            char *s = (char *)malloc(out_len + 1);
            CHECK(s != NULL);
            if (s) {
                memcpy(s, out, out_len);
                s[out_len] = '\0';
                CHECK(strstr(s, "ae_attachCamera") == NULL);
                CHECK(strstr(s, "ae_other") != NULL);
                CHECK(strstr(s, "string \"head\"") != NULL);
                CHECK(strstr(s, "string \"camera\"") == NULL);
                free(s);
            }
            HeapFree(GetProcessHeap(), 0, out);
            out = NULL;
        }
    }
    {
        const char *src = "\tmode = \"CHALLENGE_MODE_HUNTED\";\r\n";
        CHECK(sh_vanilla_fixes_patch_resource(
            "generated/decls/entitydef/player/mp/demonplayer_baron.decl",
            (const unsigned char *)src, strlen(src), &out, &out_len) == 1);
        CHECK(out != NULL && strstr((const char *)out, "CHALLENGE_MODE_HUNTED") == NULL);
        HeapFree(GetProcessHeap(), 0, out);
        out = NULL;
    }
}

static void count_str_cb(const char *id, const char *text, int raw_key, void *ctx)
{
    int *counts = (int *)ctx;
    CHECK(id != NULL && *id != '\0');
    CHECK(text != NULL && *text != '\0');
    counts[0]++;
    if (raw_key) counts[1]++;
}

static void test_strings(void)
{
    int counts[2] = { 0, 0 };
    printf("-- missing vanilla string fallback emission\n");
    sh_vanilla_fixes_set_enabled(1);
    sh_vanilla_fixes_emit_strings(count_str_cb, counts);
    CHECK(counts[0] == 34 && counts[1] == 10);

    counts[0] = counts[1] = 0;
    sh_vanilla_fixes_set_enabled(0);
    sh_vanilla_fixes_emit_strings(count_str_cb, counts);
    CHECK(counts[0] == 0);
    sh_vanilla_fixes_set_enabled(1);
}

static void wr_be32_t(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)((v >> 24) & 0xffu);
    p[1] = (unsigned char)((v >> 16) & 0xffu);
    p[2] = (unsigned char)((v >> 8) & 0xffu);
    p[3] = (unsigned char)(v & 0xffu);
}

static void wr_le32_t(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
    p[2] = (unsigned char)((v >> 16) & 0xffu);
    p[3] = (unsigned char)((v >> 24) & 0xffu);
}

static uint32_t rd_le32_t(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void test_vk_bspirv_and_probes(void)
{
    unsigned char *out = NULL;
    size_t out_len = 0;

    printf("-- Vulkan .bspirv OpFOrdNotEqual->OpFUnordNotEqual and FMin/FMax constant-first repair + EnvProbe < 256\n");
    {
        /* Build a minimal valid v4 .bspirv with:
         *   5-word SPIR-V header (bound = 32)
         *   6-word OpExtInstImport %1 "GLSL.std.450" (op=11, wc=6)
         *   6-word OpExtInstImport %2 "Other.ext"    (op=11, wc=6)
         *   4-word OpConstant %10 %21 0x00000000     (op=43, wc=4) -- %21 is 0.0f constant
         *   5-word OpFOrdNotEqual %9 %3 %20 %21      (op=182 -> 183 OpFUnordNotEqual)
         *   7-word OpExtInst %10 %4 %1 FMax(40) %20 %21 (non-const, const -> swapped to %21, %20)
         *   7-word OpExtInst %10 %5 %1 FMin(37) %21 %20 (already const-first -> untouched)
         *   7-word OpExtInst %10 %6 %2 40 %20 %21       (other ext set -> untouched) */
        enum { WORDS = 5 + 6 + 6 + 4 + 5 + 7 + 7 + 7 };
        unsigned char bspirv[16 + WORDS * 4];
        unsigned char *spv = bspirv + 16;
        size_t w = 0;
        memset(bspirv, 0, sizeof bspirv);
        wr_be32_t(bspirv + 0, 4u);            /* version 4 */
        wr_be32_t(bspirv + 4, 0xDEADBEEFu);   /* sourceHash preserved */
        wr_be32_t(bspirv + 8, 0u);
        wr_be32_t(bspirv + 12, WORDS * 4u);

        wr_le32_t(spv + (w++) * 4, 0x07230203u);
        wr_le32_t(spv + (w++) * 4, 0x00010000u);
        wr_le32_t(spv + (w++) * 4, 0x00080001u);
        wr_le32_t(spv + (w++) * 4, 32u);
        wr_le32_t(spv + (w++) * 4, 0u);

        /* w=5: OpExtInstImport %1 "GLSL.std.450" */
        wr_le32_t(spv + (w + 0) * 4, (6u << 16) | 11u);
        wr_le32_t(spv + (w + 1) * 4, 1u);
        memcpy(spv + (w + 2) * 4, "GLSL.std.450\0\0\0\0", 16);
        w += 6;

        /* w=11: OpExtInstImport %2 "Other.ext" */
        wr_le32_t(spv + (w + 0) * 4, (6u << 16) | 11u);
        wr_le32_t(spv + (w + 1) * 4, 2u);
        memcpy(spv + (w + 2) * 4, "Other.ext\0\0\0\0\0\0\0", 16);
        w += 6;

        /* w=17: OpConstant %10 %21 0.0f */
        wr_le32_t(spv + (w + 0) * 4, (4u << 16) | 43u);
        wr_le32_t(spv + (w + 1) * 4, 10u);
        wr_le32_t(spv + (w + 2) * 4, 21u);
        wr_le32_t(spv + (w + 3) * 4, 0u);
        w += 4;

        /* w=21: OpFOrdNotEqual(182) -> OpFUnordNotEqual(183) */
        wr_le32_t(spv + (w + 0) * 4, (5u << 16) | 182u);
        wr_le32_t(spv + (w + 1) * 4, 9u);
        wr_le32_t(spv + (w + 2) * 4, 3u);
        wr_le32_t(spv + (w + 3) * 4, 20u);
        wr_le32_t(spv + (w + 4) * 4, 21u);
        w += 5;

        /* w=26: FMax(40) %20(non-const), %21(const) -> swapped to %21, %20 */
        wr_le32_t(spv + (w + 0) * 4, (7u << 16) | 12u);
        wr_le32_t(spv + (w + 1) * 4, 10u);
        wr_le32_t(spv + (w + 2) * 4, 4u);
        wr_le32_t(spv + (w + 3) * 4, 1u);
        wr_le32_t(spv + (w + 4) * 4, 40u);
        wr_le32_t(spv + (w + 5) * 4, 20u);
        wr_le32_t(spv + (w + 6) * 4, 21u);
        w += 7;

        /* w=33: FMin(37) %21(const), %20(non-const) -> untouched */
        wr_le32_t(spv + (w + 0) * 4, (7u << 16) | 12u);
        wr_le32_t(spv + (w + 1) * 4, 10u);
        wr_le32_t(spv + (w + 2) * 4, 5u);
        wr_le32_t(spv + (w + 3) * 4, 1u);
        wr_le32_t(spv + (w + 4) * 4, 37u);
        wr_le32_t(spv + (w + 5) * 4, 21u);
        wr_le32_t(spv + (w + 6) * 4, 20u);
        w += 7;

        /* w=40: Set %2 inst 40 %20 %21 -> untouched */
        wr_le32_t(spv + (w + 0) * 4, (7u << 16) | 12u);
        wr_le32_t(spv + (w + 1) * 4, 10u);
        wr_le32_t(spv + (w + 2) * 4, 6u);
        wr_le32_t(spv + (w + 3) * 4, 2u);
        wr_le32_t(spv + (w + 4) * 4, 40u);
        wr_le32_t(spv + (w + 5) * 4, 20u);
        wr_le32_t(spv + (w + 6) * 4, 21u);
        w += 7;

        CHECK(w == WORDS);
        CHECK(sh_vanilla_fixes_patch_resource("generated/spirv/computeautoexposure.cspv",
                                              bspirv, sizeof bspirv, &out, &out_len) == 1);
        CHECK(out != NULL && out_len == sizeof bspirv);
        if (out) {
            const unsigned char *ospv = out + 16;
            /* Header and sourceHash untouched */
            CHECK(memcmp(out, bspirv, 16) == 0);
            CHECK(rd_le32_t(ospv + 21 * 4) == ((5u << 16) | 183u)); /* OpFUnordNotEqual */
            CHECK(rd_le32_t(ospv + (26 + 4) * 4) == 40u);           /* still FMax */
            CHECK(rd_le32_t(ospv + (26 + 5) * 4) == 21u);           /* const moved first */
            CHECK(rd_le32_t(ospv + (26 + 6) * 4) == 20u);
            CHECK(rd_le32_t(ospv + (33 + 5) * 4) == 21u);           /* already const-first */
            CHECK(rd_le32_t(ospv + (33 + 6) * 4) == 20u);
            CHECK(rd_le32_t(ospv + (40 + 5) * 4) == 20u);           /* other set untouched */
            CHECK(rd_le32_t(ospv + (40 + 6) * 4) == 21u);
            /* Second pass over already-repaired module returns 0 (no hits). */
            {
                unsigned char *out2 = NULL;
                size_t out2_len = 0;
                CHECK(sh_vanilla_vk_patch_bspirv(out, out_len, &out2, &out2_len) == 0);
                CHECK(out2 == NULL);
            }
            HeapFree(GetProcessHeap(), 0, out);
            out = NULL;
        }

        /* Malformed word count (wc=0) must be rejected cleanly with zero allocation. */
        wr_le32_t(spv + 40 * 4, (0u << 16) | 12u);
        CHECK(sh_vanilla_vk_patch_bspirv(bspirv, sizeof bspirv, &out, &out_len) == 0);
        CHECK(out == NULL);
    }

    /* EnvProbe partition moves probes from indices >= 256 into non-probe slots < 256. */
    {
        typedef struct fake_light {
            uint8_t pad[0x60];
            int     kind;
            int     id;
        } fake_light;
        static fake_light lights[320];
        static void *cands[320];
        int i, probes_hi = 0, probes_lo = 0;
        for (i = 0; i < 320; i++) {
            memset(&lights[i], 0, sizeof lights[i]);
            lights[i].kind = (i == 3 || i == 260 || i == 319) ? 3 : 1;
            lights[i].id = i;
            cands[i] = &lights[i];
        }
        sh_vanilla_vk_partition_probes(cands, 320);
        for (i = 0; i < 256; i++)
            if (((fake_light *)cands[i])->kind == 3) probes_lo++;
        for (i = 256; i < 320; i++)
            if (((fake_light *)cands[i])->kind == 3) probes_hi++;
        CHECK(probes_lo == 3 && probes_hi == 0);
        /* Slot 3 was already an EnvProbe and must not be displaced. */
        CHECK(((fake_light *)cands[3])->id == 3);
        CHECK(((fake_light *)cands[0])->id == 260);
        CHECK(((fake_light *)cands[1])->id == 319);
    }
}

static void test_allowlists(void)
{
    printf("-- targeted allowlist predicates (must never swallow user/mod errors)\n");
    CHECK(sh_vanilla_fixes_is_dead_stock_cmd("build_packageParent") == 1);
    CHECK(sh_vanilla_fixes_is_dead_stock_cmd("p_lowDamageValue") == 1);
    CHECK(sh_vanilla_fixes_is_dead_stock_cmd("dp_showOutlineMaxDistance") == 1);
    CHECK(sh_vanilla_fixes_is_dead_stock_cmd("not_a_real_command") == 0);
    CHECK(sh_vanilla_fixes_is_dead_stock_cmd("sh_status") == 0);

    CHECK(sh_vanilla_fixes_is_dead_stock_swf("swf/snapmaps/radial_menu.swf") == 1);
    CHECK(sh_vanilla_fixes_is_dead_stock_swf("swf/snapmaps/radial_menu_old.swf") == 1);
    CHECK(sh_vanilla_fixes_is_dead_stock_swf("swf/mods/custom/hud.swf") == 0);

    CHECK(sh_vanilla_fixes_is_stock_base_editor_def("doors/cap_base") == 1);
    CHECK(sh_vanilla_fixes_is_stock_base_editor_def("prop/prop_base") == 1);
    CHECK(sh_vanilla_fixes_is_stock_base_editor_def("demons/imp") == 1);
    CHECK(sh_vanilla_fixes_is_stock_base_editor_def("mods/abcd1234/my_base") == 0);
    CHECK(sh_vanilla_fixes_is_stock_base_editor_def("mods/abcd1234/custom_demon") == 0);

    CHECK(sh_vanilla_fixes_is_stock_missing_foliage("maps/game/shell_map/shell_map.bfoliage") == 1);
    CHECK(sh_vanilla_fixes_is_stock_missing_foliage("DynamicSnapMap/DynamicSnapMap.bfoliage") == 1);
    CHECK(sh_vanilla_fixes_is_stock_missing_foliage("maps/mods/custom/custom.bfoliage") == 0);
}

static void test_image(const char *path)
{
    size_t sz = 0, total;
    uint8_t *base = test_image_read(path, &sz, NULL);
    wchar_t wide[MAX_PATH];
    const sh_build_identity *id;
    static sig_result results[SIG_RESULTS_MAX];
    const sig_result *atlas, *atlas_clear, *resize, *gm;
    void *scratch_fn = NULL;
    void **mgr_slot = NULL;
    const float *lod_bias = NULL;

    printf("-- image %s\n", path);
    CHECK(base != NULL);
    if (!base) return;
    MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH);
    id = sh_host_test_bind_image(base, wide);
    CHECK(id != NULL);
    if (!id) { free(base); return; }

    total = sig_db_count();
    sig_resolve_all(base, results, SIG_RESULTS_MAX);
    atlas = sig_lookup(results, total, "ImageAtlasCtor");
    atlas_clear = sig_lookup(results, total, "ImageAtlasClear");
    resize = sig_lookup(results, total, "IdListByteResize");
    gm = sig_lookup(results, total, "GameModeBuildChallengeTable");
    CHECK(atlas && atlas->status == SIG_OK);
    CHECK(atlas_clear && atlas_clear->status == SIG_OK);
    CHECK(resize && resize->status == SIG_OK);
    CHECK(gm && gm->status == SIG_OK);
    CHECK(gm && gm->addr && sh_vanilla_fixes_check_gamemode_site((const uint8_t *)gm->addr) == 1);
    CHECK(atlas && atlas->addr &&
          sh_vanilla_fixes_resolve_atlas_helpers((const uint8_t *)atlas->addr, id->vulkan ? 1 : 0,
                                                 &scratch_fn, &mgr_slot, &lod_bias) == 1);
    CHECK(scratch_fn != NULL && mgr_slot != NULL && lod_bias != NULL);
    {
        int is_vk = -1;
        const sig_result *decals = sig_lookup(results, total, "VfSnapRenderSlotDecals");
        const sig_result *rp_parse = sig_lookup(results, total, "VfRenderParmParseValue");
        const sig_result *pb_set = sig_lookup(results, total, "VfParmBlockSetParm");
        const sig_result *inst_rm = sig_lookup(results, total, "VfInstantiateRenderModel");
        CHECK(sh_vanilla_fixes_check_code_sites(base, &is_vk) == 1);
        CHECK(is_vk == (id->vulkan ? 1 : 0));
        CHECK(decals && decals->status == SIG_OK && decals->addr != 0);
        CHECK(rp_parse && rp_parse->status == SIG_OK && rp_parse->addr != 0);
        CHECK(pb_set && pb_set->status == SIG_OK && pb_set->addr != 0);
        CHECK(inst_rm && inst_rm->status == SIG_OK && inst_rm->addr != 0);
        if (rp_parse && rp_parse->addr)
            CHECK((uintptr_t)((const uint8_t *)rp_parse->addr - base) == (id->vulkan ? 0x1756970u : 0x1757AD0u));
        if (pb_set && pb_set->addr)
            CHECK((uintptr_t)((const uint8_t *)pb_set->addr - base) == (id->vulkan ? 0x15B9560u : 0x15BA410u));
        if (inst_rm && inst_rm->addr)
            CHECK((uintptr_t)((const uint8_t *)inst_rm->addr - base) == (id->vulkan ? 0x6C4690u : 0x6C3A20u));
        if (decals && decals->addr) {
            const uint8_t *site = (const uint8_t *)decals->addr;
            uintptr_t rva = (uintptr_t)(site - base);
            CHECK(rva == (id->vulkan ? 0x12ABA8Eu : 0x12AB16Eu));
            CHECK(site[7] == 0x74 && site[8] == 0x2A);
            /* Patched JZ +0x41 (site + 9 + 0x41 == site + 0x4A) lands directly on the next null-safe block. */
            CHECK(site[0x3D] == 0x74 && site[0x3E] == 0x0B && (0x3Fu + site[0x3E]) == (0x09u + 0x41u));
        }
    }
    free(base);
}

int main(int argc, char **argv)
{
    int i;
    test_toggle_and_wants();
    test_decl_and_block_patches();
    test_binary_repairs_and_synth();
    test_strings();
    test_vk_bspirv_and_probes();
    test_allowlists();
    if (argc < 2) printf("[skip] executables (pass DOOMx64vk.exe and DOOMx64.exe)\n");
    for (i = 1; i < argc; i++) test_image(argv[i]);
    printf("vanilla_fixes_test: %d of %d checks passed\n", g_checks - g_failed, g_checks);
    return g_failed ? 1 : 0;
}
