/* Asset Workbench stage "media" (Track 6, UI / Icons / Fonts / Video: icon, font, SWF and Bink decoders).
 * This file is the stage's only backend file: add actions to g_media_actions, each an sh_asset_action_fn
 * (asset_inspect.h, STAGE_CONTRACT.md). asset_inspect.c already registers sh_asset_stage_media. */

#include "asset_inspect.h"

/* Add { "action", fn } rows above the terminator. */
static const sh_asset_action g_media_actions[] = {
    { NULL, NULL }
};

const sh_asset_stage sh_asset_stage_media = { "media", g_media_actions };
