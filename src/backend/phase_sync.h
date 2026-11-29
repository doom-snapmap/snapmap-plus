/* phase_sync.h -- guards idAnimStack::UpdateSyncGroups against unregistered or out-of-range
 * syncDataIndex entries. In build 13954591 (VK 0x141660330, GL 0x141660EB0), UpdateSyncGroups
 * collects every leaf with syncGroup != 0 and syncFlags != 0 via AnimAddSyncLeaf
 * (VK 0x14165D170, GL 0x14165DCF0) and then compares leaf->anim against
 * animStack->syncData.list[leaf->syncDataIndex].anim without bounds checking. Companion
 * idAnimated models evaluating a projected locomotion tree (or any leaf whose clip has no
 * syncData registration) carry syncDataIndex == -1 while syncData.list is NULL, faulting at
 * 0xFFFFFFFFFFFFFFF8 (VK +0x166047B, GL +0x1660FFB). Skipping invalid leaves in
 * AnimAddSyncLeaf and resetting their syncDataIndex to -1 produces the exact post-validation
 * state without an out-of-bounds read. */
#ifndef SNAPMAP_PLUS_PHASE_SYNC_H
#define SNAPMAP_PLUS_PHASE_SYNC_H

#include <stddef.h>
#include <stdint.h>
#include "signatures.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Build 13954591 struct offsets verified on Vulkan and OpenGL:
 *   idAnimStack::syncData.list (+0x29B8), syncData.num (+0x29C0)
 *   idMD6LeafPlay::syncDataIndex (+0x34) */
#define SH_PS_SYNC_LIST_OFF   0x29B8u
#define SH_PS_SYNC_NUM_OFF    0x29C0u
#define SH_PS_LEAF_INDEX_OFF  0x34u

/* AnimAddSyncLeaf prologue: 15 bytes (MOV [RSP+20h],RBP; PUSH RSI; SUB RSP,30h; TEST [R8+41h],4),
 * position independent on both Vulkan and OpenGL. */
#define SH_PS_STOLEN          15
extern const sig_entry SH_PHASE_SYNC_SIGNATURES[];  /* NULL-terminated; [0] is AnimAddSyncLeaf */

/* Pure rule: 1 when syncData[leaf_index] is in bounds of a non-NULL table, 0 otherwise. */
int sh_ps_leaf_valid(const void *sync_list, int sync_num, int leaf_index);

/* Boot: resolve AnimAddSyncLeaf and prepare its detour without committing. */
int  sh_phase_sync_install(const uint8_t *module_base);
/* Play gate (modserve_engine.c, main thread): commits the detour when a Play serves mods. */
void sh_phase_sync_play_begin(void);
/* Map-load gate (main thread): disarms until the next modded Play. */
void sh_phase_sync_map_end(void);
/* Number of invalid leaves guarded during the current Play. */
long sh_phase_sync_guarded_count(void);

#ifdef __cplusplus
}
#endif
#endif /* SNAPMAP_PLUS_PHASE_SYNC_H */
