/* Asset Workbench stage "env" (Track 5, Env / Lighting: env parameters, light materials and light atlases).
 * This file is the stage's only backend file: add actions to g_env_actions, each an sh_asset_action_fn
 * (asset_inspect.h, STAGE_CONTRACT.md). asset_inspect.c already registers sh_asset_stage_env. */

#include "asset_inspect.h"

/* Add { "action", fn } rows above the terminator. */
static const sh_asset_action g_env_actions[] = {
    { NULL, NULL }
};

const sh_asset_stage sh_asset_stage_env = { "env", g_env_actions };
