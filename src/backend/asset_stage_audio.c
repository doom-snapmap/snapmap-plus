/* Asset Workbench stage "audio" (Track 3, Audio: PCM decode and waveform peaks).
 * This file is the stage's only backend file: add actions to g_audio_actions, each an sh_asset_action_fn
 * (asset_inspect.h, STAGE_CONTRACT.md). asset_inspect.c already registers sh_asset_stage_audio. */

#include "asset_inspect.h"

/* Add { "action", fn } rows above the terminator. */
static const sh_asset_action g_audio_actions[] = {
    { NULL, NULL }
};

const sh_asset_stage sh_asset_stage_audio = { "audio", g_audio_actions };
