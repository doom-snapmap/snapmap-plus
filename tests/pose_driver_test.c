/* pose_driver_test.c -- offline tests for pose_driver_rule.c (leaf phase extraction and matching). */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pose_driver.h"
#include "script/animation_sample.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

static void make_leaf(uint8_t *cmd, const uint8_t *clip, int16_t frame, float frac)
{
    memset(cmd, 0, 0x68);
    *(int *)cmd = SH_MD6_LEAF;
    *(const uint8_t **)(cmd + 8) = clip;
    *(int16_t *)(cmd + 0x2A) = frame;
    *(float *)(cmd + 0x2C) = frac;
}

static void make_end(uint8_t *cmd)
{
    memset(cmd, 0, 0x68);
    *(int *)cmd = SH_MD6_END;
}

int main(void)
{
    uint8_t clip_a[0x20] = {0}, clip_b[0x20] = {0};
    uint8_t cmds[4 * 0x68];
    sh_pose_leaf_phase leaves[8];
    int n;

    *(uint16_t *)(clip_a + 0x10) = 241;
    *(uint16_t *)(clip_b + 0x10) = 120;

    /* Invalid inputs return 0 cleanly. */
    CHECK(sh_pose_driver_extract_leaves(NULL, 2, leaves, 8) == 0);
    CHECK(sh_pose_driver_extract_leaves(cmds, 1, leaves, 8) == 0);
    CHECK(sh_pose_driver_extract_leaves(cmds, 2, NULL, 8) == 0);
    CHECK(sh_pose_driver_extract_leaves(cmds, 2, leaves, 0) == 0);

    /* Extract 2 leaves + 1 blend + END. */
    make_leaf(cmds + 0 * 0x68, clip_a, 45, 0.75f);
    make_leaf(cmds + 1 * 0x68, clip_a, 40, 0.25f);
    memset(cmds + 2 * 0x68, 0, 0x68);
    *(int *)(cmds + 2 * 0x68) = SH_MD6_BLEND;
    make_end(cmds + 3 * 0x68);

    n = sh_pose_driver_extract_leaves(cmds, 4, leaves, 8);
    CHECK(n == 2);
    CHECK(leaves[0].frames == 241 && fabsf(leaves[0].frame - 45.75f) < 1e-5f);
    CHECK(leaves[1].frames == 241 && fabsf(leaves[1].frame - 40.25f) < 1e-5f);

    /* Exact index match. */
    CHECK(fabsf(sh_pose_driver_match_phase(leaves, n, 0, 241, 0) - (45.75f / 241.0f)) < 1e-6f);
    CHECK(fabsf(sh_pose_driver_match_phase(leaves, n, 1, 241, 0) - (40.25f / 241.0f)) < 1e-6f);

    /* Weight-culled sibling leaf falls back to owner's matching sync-group leaf. */
    CHECK(fabsf(sh_pose_driver_match_phase(leaves, n, 2, 241, 1) - (45.75f / 241.0f)) < 1e-6f);
    CHECK(sh_pose_driver_match_phase(leaves, n, 2, 241, 0) < 0.0f);

    /* Mismatched frame count returns -1. */
    CHECK(sh_pose_driver_match_phase(leaves, n, 0, 120, 1) < 0.0f);

    /* Second leaf with different frame count matches by scan. */
    make_leaf(cmds + 1 * 0x68, clip_b, 60, 0.0f);
    n = sh_pose_driver_extract_leaves(cmds, 4, leaves, 8);
    CHECK(n == 2);
    CHECK(fabsf(sh_pose_driver_match_phase(leaves, n, 0, 120, 1) - 0.5f) < 1e-6f);
    CHECK(sh_pose_driver_match_phase(leaves, n, 0, 120, 0) < 0.0f);

    /* Wrap-around past clip frame count stays in [0, 1). */
    leaves[0].frame = 241.0f + 12.05f;
    CHECK(fabsf(sh_pose_driver_match_phase(leaves, 1, 0, 241, 0) - (12.05f / 241.0f)) < 1e-5f);

    printf("%s\n", g_fail ? "FAILED" : "OK");
    return g_fail;
}
