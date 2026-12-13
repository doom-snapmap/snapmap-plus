/* ai_gore_sigs.c -- build 13954591 signatures for ai_gore.h, kept separate so offline tests
 * verify uniqueness, detour windows, and call sites on both Vulkan and OpenGL executables. */
#include <stddef.h>
#include "ai_gore.h"

const sig_entry SH_AI_GORE_SIGNATURES[] = {
    { "GoreSubGraphIndex",
      "48 63 41 70 45 33 C9 4C 8B D1 85 C0 7E 2E 4C 8B D8",
      0x1690E00u, 0x1691D00u },
    { "GoreFindNode",
      "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 54 41 56 41 57 48 83 EC 20 "
      "33 ED 4C 8B E2 4C 8B F9 39 69 70 7E 46 45 33 F6 66 90 49 8B 47 68 33 DB 49 8B 3C 06 "
      "39 5F 20 7E 26 90 48 8B 07 8B D3 48 8B CF FF 50 28",
      0x16909E0u, 0x16918E0u },
    { "GoreSpawnBloodPool",
      "48 89 54 24 10 53 48 83 EC 60 48 C7 44 24 20 FE FF FF FF",
      0x8F9FD0u, 0x8F9000u },
    { "AiSpawn",
      "48 8B C4 55 41 54 41 55 41 56 41 57 48 8D A8 08 FF FF FF 48 81 EC D0 01 00 00 48 C7 45 98 FE FF FF FF",
      0x42A0A0u, 0x4292F0u },
    { "AiGoreInitSite",
      "83 B8 20 01 00 00 01 74 44 83 3D ?? ?? ?? ?? 00 74 3B 49 8B 06 49 8B CE FF 90 E0 06 00 00 "
      "48 8B 90 30 06 00 00 4D 8D 86 08 4E 00 00 49 8D 8E D8 B3 02 00 4C 89 7C 24 30 "
      "4C 89 7C 24 28 48 89 54 24 20 45 33 C9 49 8B D6 E8 ?? ?? ?? ??",
      0x42A7AAu, 0x4299FAu },
    { NULL, NULL, 0, 0 }
};
