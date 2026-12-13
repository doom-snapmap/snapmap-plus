/* pose_driver.h -- native MD6 pose-driver injection and projected-role phase
 * synchronization for multipart articulated actors.
 *
 * Build 13954591 (Vulkan and OpenGL):
 *   EvaluateJob        (VK 0x16F9620, GL 0x16F9EE0): runs one idJointAnimator
 *                      blend job (queued worker thread or inline main thread).
 *   FinalizePose       (VK 0x173EDA0, GL 0x173FBF0): converts the final blended
 *                      local (quat, scale, trans) arrays to model-space
 *                      finalPose matrices (stage 0x80) before bounds and GPU
 *                      skinning palette generation.
 *   ApplyJointMods     (VK 0x1736430, GL 0x1737280): applies up to 256 64-byte
 *                      jointMod_t (sh_pose_driver) overrides directly to the
 *                      blended (quat, scale, trans) arrays in place, with no
 *                      128-event or 0x2000-byte scratch cap.
 *   CompileAnimGraph   (VK 0x1A1CA90, GL 0x1A389C0): compiles an idMD6Node tree
 *                      into the per-animator commands buffer (param_7).
 *   SetNormalizedPhase (VK 0x15D4330, GL 0x15D5710): rebases an idMD6LeafPlay
 *                      to an exact normalized phase on the receiver timebase.
 *
 * Boot resolves the five signatures and prepares the three trampolines without
 * patching the engine image. The three detours commit lazily at the first Play
 * that serves a mod, leaving vanilla sessions untouched.
 */
#ifndef SH_POSE_DRIVER_H
#define SH_POSE_DRIVER_H

#include <stddef.h>
#include <stdint.h>
#include "signatures.h"
#include "script/pose_layer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sh_pose_group sh_pose_group;

/* One role's unique per-animator engine keys (extracted from idJointAnimator). */
typedef struct sh_pose_role_keys {
    void *job;      /* anim + SH_RVA(0x420, 0x2E0) */
    void *commands; /* anim + SH_RVA(0x408, 0x2C8) */
} sh_pose_role_keys;

extern const sig_entry SH_POSE_DRIVER_SIGNATURES[];

/* Stolen prologue windows (position-independent on both VK and GL). */
#define SH_POSE_DRIVER_EVALUATE_STOLEN  17
#define SH_POSE_DRIVER_FINALIZE_STOLEN  18
#define SH_POSE_DRIVER_COMPILE_STOLEN   15

/* Boot: resolves all five signatures and prepares trampolines. Does not patch yet. */
int sh_pose_driver_install(const uint8_t *module_base);

/* Play lifecycle (mirrors phase_sync.h / sync_clock.h). */
void sh_pose_driver_play_begin(void);
void sh_pose_driver_map_end(void);

/* 1 when signatures resolved and trampolines prepared, 0 otherwise. */
int sh_pose_driver_ready(void);

/* Bind a group of roles (role 0 is the owner; roles 1..nroles-1 are followers). */
sh_pose_group *sh_pose_driver_bind(const sh_pose_role_keys *roles, size_t nroles);

/* Atomically publish up to 256 sh_pose_driver records for one role in group. */
int sh_pose_driver_publish(sh_pose_group *group, size_t role_idx,
                           const sh_pose_driver *drivers, size_t count);

/* Detach and free a group. Safe while worker threads run EvaluateJob. */
void sh_pose_driver_unbind(sh_pose_group *group);

/* Pure unit-test helpers (pose_driver_rule.c). */
typedef struct sh_pose_leaf_phase {
    uint16_t frames;
    float    frame;
} sh_pose_leaf_phase;

int sh_pose_driver_extract_leaves(const uint8_t *commands, int count,
                                  sh_pose_leaf_phase *out, int cap);
float sh_pose_driver_match_phase(const sh_pose_leaf_phase *owner, int owner_count,
                                 int leaf_idx, uint16_t frames, unsigned native_sync_group);

/* Diagnostic counters. */
long sh_pose_driver_applied_count(void);
long sh_pose_driver_phase_synced_count(void);

#ifdef __cplusplus
}
#endif
#endif
