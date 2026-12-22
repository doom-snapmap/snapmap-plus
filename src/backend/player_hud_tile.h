/* Both built-in player relays register through the same source table. */
#ifndef SH_PLAYER_HUD_TILE_H
#define SH_PLAYER_HUD_TILE_H
#include "player_hud_def.h"
#define HUD_ACTION(pin) \
    SKIN_ENTITY(SH_HUD_TILE "/" pin, "{ inherit = \"snapmaps/action/logic/fire\"; }"), \
    SKIN_EDITOR(SH_HUD_TILE "/" pin, "{ inherit = \"action/logic/fire\"; edit = { " \
        "displayNameTag = \"#str_sh_hud_" pin "\"; displayDescriptionTag = \"#str_sh_hud_" pin "_desc\"; " \
        "entityDef = \"" SH_HUD_TILE "/" pin "\"; } }")

#define HUD_TILE_SOURCES \
    SKIN_ENTITY(SH_HUD_TILE, "{ inherit = \"snapmaps/logic/relay\"; edit = { sh_props = { " \
        SH_HUD_THEME_FIELD " = \"default\"; " SH_HUD_CROSS_FIELD " = \"default\"; " \
        SH_HUD_FONT_FIELD " = \"default\"; " SH_HUD_SPAWN " = false; } } }"), \
    HUD_ACTION("apply"), \
    HUD_ACTION("all"), \
    HUD_ACTION("reset"), \
    SKIN_ENTITY(SH_HUD_TILE "/applied", "{ inherit = \"snapmaps/listener/logic/logic_fired\"; }"), \
    SKIN_EDITOR(SH_HUD_TILE "/applied", "{ inherit = \"listener/logic/logic_fired\"; edit = { " \
        "displayNameTag = \"#str_sh_hud_applied\"; displayDescriptionTag = \"#str_sh_hud_applied_desc\"; " \
        "entityDef = \"" SH_HUD_TILE "/applied\"; } }"), \
    SKIN_EDITOR(SH_HUD_TILE, "{ inherit = \"logic/relay\"; edit = { " \
        "previewImage = \"textures/guis/snapmaps/entity_icons/player/player_input\"; " \
        "renderInfo = { modelIcon = \"textures/guis/snapmaps/model_icons/player/player_input\"; } " \
        "displayNameTag = \"#str_sh_player_hud\"; displayDescriptionTag = \"#str_sh_player_hud_desc\"; " \
        "metaCategoryNameTag = \"#str_snapentity_metacategory_toybox\"; categoryNameTag = \"#str_sh_category_1\"; " \
        "sortPriority = 9; placementFlags = \"SNAP_ENTITY_PLACE_AIR\"; entityDef = \"" SH_HUD_TILE "\"; " \
        "propertySheets = { num = 1; item[0] = { properties = { num = 1; item[0] = { " \
        "path = \"displayName\"; displayNameTag = \"#str_snapproperty_variable_name\"; " \
        "descriptionTag = \"#str_snapproperty_variable_name_desc\"; inspector = \"display_name_inspector\"; } } } } " \
        "inputs = { num = 3; item[0] = \"" SH_HUD_TILE "/apply\"; item[1] = \"" SH_HUD_TILE "/all\"; " \
        "item[2] = \"" SH_HUD_TILE "/reset\"; } outputs = { num = 1; item[0] = \"" SH_HUD_TILE "/applied\"; } } }")
#endif
