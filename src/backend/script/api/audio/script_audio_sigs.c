/* script_audio_sigs.c -- build 13954591 dual-renderer signatures for Wwise
 * SoundEngine functions and the compiled-in AkAudioInput PCM callback table. */
#include <stddef.h>
#include "script_api_audio.h"

const sig_entry SH_AUDIO_SIGNATURES[] = {
    { "AkGetIDFromString",
      "40 56 48 81 EC 30 01 00 00 48 8B F1",
      0x1D28450u, 0x1D42A50u },
    { "AkPostEvent",
      "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 4C 89 74 24 20",
      0x1D28B10u, 0x1D43090u },
    { "AkStopPlayingID",
      "85 C9 74 56 48 89 5C 24 08",
      0x1D29DF0u, 0x1D44370u },
    { "AkStopAll",
      "40 53 48 83 EC 20 48 8B D9 E8 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ?? BA 19 00 00 00",
      0x1D29DB0u, 0x1D44330u },
    { "AkSetRTPCValue",
      "48 89 5C 24 08 57 48 83 EC 50 0F 29 74 24 40 41 8B D9",
      0x1D29A80u, 0x1D44000u },
    { "AkSetState",
      "48 89 5C 24 08 57 48 83 EC 20 8B FA 8B D9 E8 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ??",
      0x1D29AF0u, 0x1D44070u },
    { "AkSetSwitch",
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 49 8B F0 48 8B DA E8 ?? ?? ?? ??",
      0x1D29C30u, 0x1D441B0u },
    { "AkRegisterGameObj",
      "48 89 5C 24 08 57 48 83 EC 20 48 8D 41 FF 8B DA",
      0x1D29370u, 0x1D438F0u },
    { "AkUnregisterGameObj",
      "40 53 48 83 EC 20 48 8B D9 48 85 C9 75 09 8D 41 02",
      0x1D2A3E0u, 0x1D44960u },
    { "AkSetPosition",
      "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 48 85 C9 75 0E",
      0x1D299E0u, 0x1D43F60u },
    /* Call site of AkAudioInput Execute callback (FF 15 <disp32> at +3):
     * resolves g_ak_audio_input_callbacks[0..2] (Execute, GetFormat, GetGain). */
    { "AkAudioInputExecCall",
      "48 8B D3 FF 15 ?? ?? ?? ?? 44 8B 46 38 41 8B C0 44 0F B7 53 12 25 00 00 03",
      0x1CDE9E9u, 0x1CF8D29u },
    /* AK::SoundEngine::LoadBank(const char*, AkMemPoolId, AkBankID&) sync wrapper:
     * +0x1E (48 8B 0D) resolves g_pBankMgr (CAkBankMgr**), +0x41 (48 8B 05) resolves
     * g_pDefaultBankCallback, enabling in-memory LoadBank (eLoadSource = 2) on both renderers. */
    { "AkLoadBankSync",
      "48 89 5C 24 08 57 48 81 EC B0 00 00 00 49 8B D8 8B FA E8 ?? ?? ?? ?? 89 03 "
      "48 8D 54 24 58 48 8B 0D ?? ?? ?? ?? 48 8B 01 FF 50 20 83 F8 01 0F 85 8E 00 00 00 "
      "8B 03 48 8D 54 24 70 33 C9 89 44 24 40 48 8B 05 ?? ?? ?? ??",
      0x1D28980u, 0x1D42F00u },
    { NULL, NULL, 0, 0 }
};
