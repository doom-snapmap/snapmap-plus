/* Asset Workbench stage "fx" (Track 4, FX / Particles: fx and particle stage reads).
 * This file is the stage's only backend file: add actions to g_fx_actions, each an sh_asset_action_fn
 * (asset_inspect.h, STAGE_CONTRACT.md). asset_inspect.c already registers sh_asset_stage_fx. */

#include "asset_inspect.h"

/* Add { "action", fn } rows above the terminator. */
static const sh_asset_action g_fx_actions[] = {
    { NULL, NULL }
};

const sh_asset_stage sh_asset_stage_fx = { "fx", g_fx_actions };
