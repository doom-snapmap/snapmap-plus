/* pose_driver_rule.c -- pure phase extraction and matching helpers for
 * pose_driver.h. Separate from pose_driver.c so offline tests link it directly. */
#include "pose_driver.h"
#include "script/animation_sample.h"
#include <math.h>
#include <stddef.h>
#include <stdint.h>

int sh_pose_driver_extract_leaves(const uint8_t *commands, int count,
                                  sh_pose_leaf_phase *out, int cap)
{
    int found = 0;
    if (!commands || !out || cap <= 0 || count < 2 || count > SH_MD6_COMMANDS) return 0;
    for (int i = 0; i < count && found < cap; i++) {
        const uint8_t *cmd = commands + (size_t)i * 0x68;
        int op = *(const int *)cmd;
        if (op == SH_MD6_END) break;
        if (op != SH_MD6_LEAF) continue;
        const uint8_t *clip = *(const uint8_t *const *)(cmd + 8);
        if (!clip) continue;
        uint16_t frames = *(const uint16_t *)(clip + 0x10);
        if (frames <= 1) continue;
        int16_t frame = *(const int16_t *)(cmd + 0x2A);
        float frac = *(const float *)(cmd + 0x2C);
        if (!isfinite(frac)) continue;
        out[found].frames = frames;
        out[found].frame = (float)frame + frac;
        found++;
    }
    return found;
}

float sh_pose_driver_match_phase(const sh_pose_leaf_phase *owner, int owner_count,
                                 int leaf_idx, uint16_t frames, unsigned native_sync_group)
{
    float chosen = -1.0f;
    if (!owner || owner_count <= 0 || frames <= 1) return -1.0f;
    if (leaf_idx >= 0 && leaf_idx < owner_count && owner[leaf_idx].frames == frames) {
        chosen = owner[leaf_idx].frame;
    } else if (!native_sync_group) {
        /* Independently clocked leaves must match their projected slot. */
        return -1.0f;
    } else if (owner[0].frames == frames) {
        /* All leaves in a syncGroup share one normalized phase; fall back to
         * the owner's primary synced leaf when a sibling was weight-culled. */
        chosen = owner[0].frame;
    } else {
        for (int i = 0; i < owner_count; i++) {
            if (owner[i].frames == frames) {
                chosen = owner[i].frame;
                break;
            }
        }
    }
    if (chosen < 0.0f) return -1.0f;
    float norm = fmodf(chosen / (float)frames, 1.0f);
    if (norm < 0.0f) norm += 1.0f;
    if (!isfinite(norm)) return -1.0f;
    return norm;
}
