/* Asset Workbench stage "gameplay" (Track 7, Gameplay & Logic: structured decl reads).
 * This file is the stage's only backend file: add actions to g_gameplay_actions, each an sh_asset_action_fn
 * (asset_inspect.h, STAGE_CONTRACT.md). asset_inspect.c already registers sh_asset_stage_gameplay. */

#include "asset_inspect.h"

/* Add { "action", fn } rows above the terminator. */
static const sh_asset_action g_gameplay_actions[] = {
    { NULL, NULL }
};

const sh_asset_stage sh_asset_stage_gameplay = { "gameplay", g_gameplay_actions };
