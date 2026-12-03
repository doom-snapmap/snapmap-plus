/* Asset Workbench stage "material" (Track 1, Material / VT: material channels, virtual texture mapping, image mips).
 * This file is the stage's only backend file: add actions to g_material_actions, each an sh_asset_action_fn
 * (asset_inspect.h, STAGE_CONTRACT.md). asset_inspect.c already registers sh_asset_stage_material. */

#include "asset_inspect.h"

/* Add { "action", fn } rows above the terminator. */
static const sh_asset_action g_material_actions[] = {
    { NULL, NULL }
};

const sh_asset_stage sh_asset_stage_material = { "material", g_material_actions };
