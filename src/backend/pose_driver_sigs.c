/* pose_driver_sigs.c -- unique 48-byte signatures for pose_driver.c on build
 * 13954591 (both DOOMx64vk.exe and DOOMx64.exe). Separate from pose_driver.c
 * so offline PE tests link it directly. */
#include <stddef.h>
#include "pose_driver.h"

const sig_entry SH_POSE_DRIVER_SIGNATURES[] = {
    { "EvaluateJob",
      "40 55 48 81 EC D0 00 00 00 48 8D AC 24 C0 00 00 00 48 89 5D 20 48 89 75 28 48 89 7D 30 4C 89 75 38 48 8B 05 "
      "?? ?? ?? ?? 48 33 C5 48 89 45 00 4C",
      0x16F9620u, 0x16F9EE0u },
    { "FinalizePose",
      "4C 8B DC 49 89 5B 10 55 56 57 41 54 41 55 41 56 41 57 48 81 EC 90 01 00 00 45 0F 29 4B 88 45 0F 29 A3 58 FF FF "
      "FF 45 0F 29 AB 48 FF FF FF 45 0F",
      0x173EDA0u, 0x173FBF0u },
    { "ApplyJointMods",
      "45 85 C0 0F 84 DB 0D 00 00 4C 8B DC 55 41 54 41 55 41 57 49 8D AB F8 FE FF FF 48 81 EC E8 01 00 00 44 0F B7 69 "
      "0C 48 8B C1 4C 8B A5 30 01 00 00",
      0x1736430u, 0x1737280u },
    { "CompileAnimGraph",
      "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 48 89 4C 24 08 57 41 54 41 55 41 56 41 57 48 83 EC 70 F3 0F 10 05 "
      "?? ?? 5D 00 45 8B F9 48 8B B4 24",
      0x1A1CA90u, 0x1A389C0u },
    { "SetNormalizedPhase",
      "48 89 5C 24 08 57 48 83 EC 30 48 8B 41 10 8B FA 48 8B D9 48 85 C0 0F 84 E2 00 00 00 48 8B 48 58 48 85 C9 74 04 "
      "0F B7 49 10 66 0F 6E D1 0F 57 C0",
      0x15D4330u, 0x15D5710u },
    { NULL, NULL, 0, 0 }
};
