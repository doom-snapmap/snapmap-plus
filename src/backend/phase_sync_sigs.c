/* phase_sync_sigs.c -- signature of idAnimStack::AddSyncLeaf (phase_sync.h), separate from
 * phase_sync.c so offline tests link it. Build 13954591: the 48-byte pattern is unique in both
 * executables (VK 0x165D170, GL 0x165DCF0); its only callers are the two call sites inside
 * CollectSyncLeaves (VK 0x14165EEA0, GL 0x14165FA20). */
#include <stddef.h>
#include "phase_sync.h"

const sig_entry SH_PHASE_SYNC_SIGNATURES[] = {
    { "AnimAddSyncLeaf",
      "48 89 6C 24 20 56 48 83 EC 30 41 F6 40 41 04 49 8B E8 0F 29 74 24 20 48 8B F2 0F 28 F3 74 29 41 80 78 1D 00 "
      "75 22 44 8B 44 24 68 48 8B CD 8B 54",
      0x165D170u, 0x165DCF0u },
    { NULL, NULL, 0, 0 }
};
