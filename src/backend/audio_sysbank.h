/* audio_sysbank.h -- Synthesized tiny DOOM 2016 Wwise v113 in-memory system soundbank
 * containing 2D and 3D AkAudioInput (0x00C80002) source events for software-mixed PCM playback. */
#ifndef SH_AUDIO_SYSBANK_H
#define SH_AUDIO_SYSBANK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SH_AUDIO_SYSBANK_VERSION       113u       /* 0x71: Wwise 2015.1.x (DOOM 2016) */
#define SH_AUDIO_SYSBANK_PLUGIN_INPUT  0x00C80002u /* AkAudioInput source plugin (type=2, id=200) */
#define SH_AUDIO_SYSBANK_BUS_WORLD     2609808943u /* 0x9B8E862F: World SFX bus in Init.bnk */

#define SH_AUDIO_SYSBANK_STEM          "sh_pcm_sysbank"
#define SH_AUDIO_EVENT_NAME_2D         "play_sh_pcm_2d"
#define SH_AUDIO_EVENT_NAME_3D         "play_sh_pcm_3d"

#define SH_AUDIO_SYSBANK_ID            0xF7C1AEA9u /* FNV-1("sh_pcm_sysbank") */
#define SH_AUDIO_EVENT_PCM_2D          0x42E5B47Bu /* FNV-1("play_sh_pcm_2d") */
#define SH_AUDIO_EVENT_PCM_3D          0x41E5B2E8u /* FNV-1("play_sh_pcm_3d") */

#define SH_AUDIO_HIRC_FX_2D            0xAC641F28u
#define SH_AUDIO_HIRC_FX_3D            0xAD6420BBu
#define SH_AUDIO_HIRC_ATT_3D           0x217F44B4u
#define SH_AUDIO_HIRC_SND_2D           0x30E16ADBu
#define SH_AUDIO_HIRC_SND_3D           0x2FE16948u
#define SH_AUDIO_HIRC_ACT_2D           0x906FC1E4u
#define SH_AUDIO_HIRC_ACT_3D           0x916FC377u

/* Wwise 32-bit FNV-1 (ASCII-lowercased, multiply-then-XOR). */
uint32_t       sh_audio_fnv1_32(const char *name);

/* Static, process-lifetime Wwise v113 .bnk bytes (BKHD + HIRC, zero media). */
const uint8_t *sh_audio_sysbank_bytes(size_t *out_size);

#ifdef __cplusplus
}
#endif

#endif /* SH_AUDIO_SYSBANK_H */
