/* Native pin identities must be distinct even though all three use Logic_Fire.
 * Register sources before loading the row that references them. */
#ifndef SH_PLAYER_SKIN_TILE_H
#define SH_PLAYER_SKIN_TILE_H
#include "player_skin_def.h"
#include "player_hud_tile.h"

typedef struct sh_player_source {
    const char *type, *name, *path, *text;
} sh_player_source;

#define SKIN_ENTITY(id, text) { "entityDef", id, "entitydef/" id ".decl", text }
#define SKIN_EDITOR(id, text) { "snapEditorEntityDef", id, "snapeditorentitydef/" id ".decl", text }
#define SKIN_ACTION(pin) \
    SKIN_ENTITY(SH_SKIN_TILE "/" pin, "{ inherit = \"snapmaps/action/logic/fire\"; }"), \
    SKIN_EDITOR(SH_SKIN_TILE "/" pin, "{ inherit = \"action/logic/fire\"; edit = { " \
        "displayNameTag = \"#str_sh_skin_" pin "\"; displayDescriptionTag = \"#str_sh_skin_" pin "_desc\"; " \
        "entityDef = \"" SH_SKIN_TILE "/" pin "\"; } }")

static const sh_player_source sh_player_sources[] = {
    { "md6Def", "snapmapplus/bare_hands.md6", "md6def/snapmapplus/bare_hands.md6.decl",
      "{\n init {\n inherit \"player/mp/tp_body_mp.md6\"\n mesh \"md6/player/human/base/assets/mesh/arms.md6mesh\"\n }\n"
      " userProps { }\n jointGroups { }\n events { }\n aliases { }\n props { }\n"
      " eyeInfoCollection 0 { }\n userChannelWeightGroupOverride {\n \"MD6_WEIGHTGROUP_ALL\"\n }\n}" },
    SKIN_ENTITY("snapmapplus/body/snapmapplus/bare_hands.md6",
        "{ inherit = \"player_tp_body_mp\"; edit = { renderModelInfo = { model = \"snapmapplus/bare_hands.md6\"; } } }"),
    SKIN_ENTITY(SH_SKIN_TILE, "{ inherit = \"snapmaps/logic/relay\"; edit = { sh_props = { "
        SH_SKIN_FIELD " = \"default\"; " SH_SKIN_SPAWN " = false; } } }"),
    SKIN_ACTION("apply"),
    SKIN_ACTION("all"),
    SKIN_ACTION("reset"),
    SKIN_ENTITY(SH_SKIN_TILE "/applied", "{ inherit = \"snapmaps/listener/logic/logic_fired\"; }"),
    SKIN_EDITOR(SH_SKIN_TILE "/applied", "{ inherit = \"listener/logic/logic_fired\"; edit = { "
        "displayNameTag = \"#str_sh_skin_applied\"; displayDescriptionTag = \"#str_sh_skin_applied_desc\"; "
        "entityDef = \"" SH_SKIN_TILE "/applied\"; } }"),
    SKIN_EDITOR(SH_SKIN_TILE, "{ inherit = \"logic/relay\"; edit = { "
        "previewImage = \"textures/guis/snapmaps/entity_icons/player/player_input\"; "
        "renderInfo = { modelIcon = \"textures/guis/snapmaps/model_icons/player/player_input\"; } "
        "displayNameTag = \"#str_sh_player_skin\"; displayDescriptionTag = \"#str_sh_player_skin_desc\"; "
        "metaCategoryNameTag = \"#str_snapentity_metacategory_toybox\"; categoryNameTag = \"#str_sh_category_1\"; "
        "sortPriority = 8; placementFlags = \"SNAP_ENTITY_PLACE_AIR\"; entityDef = \"" SH_SKIN_TILE "\"; "
        "propertySheets = { num = 1; item[0] = { properties = { num = 1; item[0] = { "
        "path = \"displayName\"; displayNameTag = \"#str_snapproperty_variable_name\"; "
        "descriptionTag = \"#str_snapproperty_variable_name_desc\"; inspector = \"display_name_inspector\"; } } } } "
        "inputs = { num = 3; item[0] = \"" SH_SKIN_TILE "/apply\"; item[1] = \"" SH_SKIN_TILE "/all\"; "
        "item[2] = \"" SH_SKIN_TILE "/reset\"; } outputs = { num = 1; item[0] = \"" SH_SKIN_TILE "/applied\"; } } }"),
    HUD_TILE_SOURCES
};

#undef HUD_TILE_SOURCES
#undef HUD_ACTION
#undef SKIN_ACTION
#undef SKIN_EDITOR
#undef SKIN_ENTITY
#endif
