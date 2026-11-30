/* script_snapmap_sigs.c -- build 13954591 dual-renderer signatures for
 * SnapMap actions, timelines, string param evaluation, and encounter linking. */
#include <stddef.h>
#include "script_api_snapmap.h"

const sig_entry SH_SNAPMAP_SIGNATURES[] = {
    { "AiLinkToEncounter",
      "48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9 33 D2",
      0x439370u, 0x4382E0u },
    { "SnapMapRunAction",
      "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B D9 49 8B E8",
      0x9E4D90u, 0x9E4080u },
    { "SnapStringParamEvaluate",
      "40 57 B8 80 40 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 C7 44 24 30 FE FF FF FF 48 89 9C 24 A0 40 00 00 48 8B 05 ?? ?? ?? ??",
      0xA11E70u, 0xA11080u },
    { "TimelineStart",
      "48 89 5C 24 18 57 48 83 EC 20 48 8B F9 48 8B DA 48 8B 0D ?? ?? ?? ??",
      0x6D02F0u, 0x6CF680u },
    { "TimelineReset",
      "40 53 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 38 48 C7 44 24 20 FE FF FF FF",
      0x6CE690u, 0x6CDA20u },
    { "TimelineGetElapsedTime",
      "40 53 48 83 EC 20 83 79 48 FF",
      0x6CE310u, 0x6CD6A0u },
    { "EntityBecomeActive",
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 8B F2 48 8B F9 F6 C2 02",
      0x818800u, 0x817950u },
    { "EntityBecomeInactive",
      "48 89 74 24 10 57 48 83 EC 20 8B F2 48 8B F9 F6 C2 02 0F 84 ?? ?? ?? ?? 48 89 5C 24 30",
      0x818980u, 0x817AD0u },
    { NULL, NULL, 0, 0 }
};
