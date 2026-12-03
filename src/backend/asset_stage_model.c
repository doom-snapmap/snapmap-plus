/* Asset Workbench stage "model" (Track 2, 3D Model / Anim / Bones: mesh, skeleton, animation and skin reads).
 * This file is the stage's only backend file: add actions to g_model_actions, each an sh_asset_action_fn
 * (asset_inspect.h, STAGE_CONTRACT.md). asset_inspect.c already registers sh_asset_stage_model. */

#include "asset_inspect.h"

/* Add { "action", fn } rows above the terminator. */
static const sh_asset_action g_model_actions[] = {
    { NULL, NULL }
};

const sh_asset_stage sh_asset_stage_model = { "model", g_model_actions };
