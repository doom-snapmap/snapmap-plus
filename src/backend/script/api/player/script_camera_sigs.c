/* script_camera_sigs.c -- build 13954591 dual-renderer signatures for camera
 * CalcView, 3rd-person body presentation & anim override, FP hands, and
 * cinematic camera control / screen fades. */
#include <stddef.h>
#include "script_api_camera.h"

const sig_entry SH_CAMERA_SIGNATURES[] = {
    { "PlayerCalcRenderView",
      "40 56 48 81 EC 90 00 00 00 48 8B 05 ?? ?? ?? ??",
      0xE3F710u, 0xE3EBF0u },
    { "RenderViewSetFOV",
      "48 83 EC 48 F3 0F 10 44 24 70 48 8D 41 74",
      0xE6FEC0u, 0xE6F3B0u },
    { "PlayerPresent3PBody",
      "40 53 48 83 EC 20 48 83 B9 88 42 00 00 00 48 8B D9 0F 85 ?? ?? ?? ?? 48 8B 01",
      0xDEBC40u, 0xDEB0D0u },
    { "AnimatedEntityPresent",
      "40 56 48 81 EC 80 00 00 00 F6 81 EA 03 00 00 01",
      0x775A50u, 0x775250u },
    { "PlayerUpdate3PAnim",
      "40 55 41 54 41 55 41 56 41 57 48 8D AC 24 E0 B7 FF FF",
      0xDEDAD0u, 0xDECF60u },
    { "PlayerEnableFPHands",
      "48 89 5C 24 10 56 48 83 EC 20 41 8B D8",
      0xDCA450u, 0xDC9B00u },
    { "PlayerSetControl",
      "40 57 48 83 EC 50 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 68 48 89 74 24 70 48 8B F2",
      0xE2C710u, 0xE2BC00u },
    { "PlayerReleaseControl",
      "48 85 D2 0F 84 ?? ?? ?? ?? 56 41 57 48 83 EC 28 48 89 5C 24 40",
      0xE32EF0u, 0xE323E0u },
    { "PlayerResetControl",
      "40 53 56 57 48 83 EC 20 8B 81 D8 4C 01 00",
      0xE33090u, 0xE32580u },
    { "PlayerViewFadeTo",
      "48 89 5C 24 18 48 89 74 24 20 57 48 83 EC 60 F3 41 0F 10 40 0C",
      0xE6FC80u, 0xE6F170u },
    { "PlayerViewFadeLetterbox",
      "48 89 5C 24 08 57 48 83 EC 50 48 8B F9 89 54 24 20",
      0xE6FB20u, 0xE6F010u },
    { NULL, NULL, 0, 0 }
};
