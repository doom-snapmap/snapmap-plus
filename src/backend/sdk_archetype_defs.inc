/* sdk_archetype_defs.inc -- Declarative table of Snapmap+ Level 1 entityDef archetypes.
 * Included exclusively by sdk_archetypes.c. Every row maps concise author fields to verified
 * DOOM 2016 entityDef `edit` paths and a SnapMap Toybox (`snapEditorEntityDef`) template. */

static const sh_sdk_archetype_field k_arch_prop_fields[] = {
    { "name",      "displayName",                    NULL, SH_ARCH_FT_STRING, NULL,              NULL,       SH_ARCH_FF_META_TITLE,    0, 0 },
    { "base",      NULL,                             NULL, SH_ARCH_FT_DECL,   NULL,              NULL,       SH_ARCH_FF_INHERIT,       0, 0 },
    { "model",     "renderModelInfo.model",          NULL, SH_ARCH_FT_DECL,   NULL,              NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "material",  "renderModelInfo.customMaterial", NULL, SH_ARCH_FT_DECL,   NULL,              "material", SH_ARCH_FF_NONE,          0, 0 },
    { "scale",     "renderModelInfo.scale",          NULL, SH_ARCH_FT_VEC3,   NULL,              NULL,       SH_ARCH_FF_POSITIVE,      0, 0 },
    { "collision", "isSolid",                        NULL, SH_ARCH_FT_BOOL,   "true",            NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "physics",   "clipModelInfo.type",             NULL, SH_ARCH_FT_STRING, "CLIPMODEL_AUTO",  NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "health",    "health",                         NULL, SH_ARCH_FT_NUMBER, NULL,              NULL,       SH_ARCH_FF_POSITIVE,      0, 0 },
    { "fx",        "fxDecl",                         NULL, SH_ARCH_FT_DECL,   NULL,              "fx",       SH_ARCH_FF_NONE,          0, 0 },
    { "sound",     "soundShader",                    NULL, SH_ARCH_FT_DECL,   NULL,              "sound",    SH_ARCH_FF_NONE,          0, 0 },
    { "description", NULL,                             NULL, SH_ARCH_FT_STRING, NULL,              NULL,       SH_ARCH_FF_META_DESC,     0, 0 },
    { "category",  NULL,                             NULL, SH_ARCH_FT_STRING, NULL,              NULL,       SH_ARCH_FF_META_CATEGORY, 0, 0 },
    { "icon",      NULL,                             NULL, SH_ARCH_FT_STRING, NULL,              NULL,       SH_ARCH_FF_META_ICON,     0, 0 },
    { "toybox",    NULL,                             NULL, SH_ARCH_FT_BOOL,   NULL,              NULL,       SH_ARCH_FF_META_TOYBOX,   0, 0 }
};

static const sh_sdk_archetype_field k_arch_light_fields[] = {
    { "name",         "displayName",                   NULL, SH_ARCH_FT_STRING, NULL,          NULL,       SH_ARCH_FF_META_TITLE,    0, 0 },
    { "base",         NULL,                            NULL, SH_ARCH_FT_DECL,   NULL,          NULL,       SH_ARCH_FF_INHERIT,       0, 0 },
    { "color",        "lightColorParam.constantValue", NULL, SH_ARCH_FT_COLOR,  "1 1 1 1",     NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "colour",       "lightColorParam.constantValue", NULL, SH_ARCH_FT_COLOR,  NULL,          NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "intensity",    "lightIntensity",                NULL, SH_ARCH_FT_NUMBER, "1",           NULL,       SH_ARCH_FF_NONNEG,        0, 0 },
    { "radius",       "lightRadius",                   NULL, SH_ARCH_FT_VEC3,   "256 256 256", NULL,       SH_ARCH_FF_POSITIVE,      0, 0 },
    { "cast_shadows", "castShadows",                   NULL, SH_ARCH_FT_BOOL,   "false",       NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "shadows",      "castShadows",                   NULL, SH_ARCH_FT_BOOL,   NULL,          NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "material",     "lightMaterial",                 NULL, SH_ARCH_FT_DECL,   NULL,          "material", SH_ARCH_FF_NONE,          0, 0 },
    { "light_type",   "lightType",                     NULL, SH_ARCH_FT_STRING, NULL,          NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "start_on",     "startOn",                       NULL, SH_ARCH_FT_BOOL,   "true",        NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "description",  NULL,                            NULL, SH_ARCH_FT_STRING, NULL,          NULL,       SH_ARCH_FF_META_DESC,     0, 0 },
    { "category",     NULL,                            NULL, SH_ARCH_FT_STRING, NULL,          NULL,       SH_ARCH_FF_META_CATEGORY, 0, 0 },
    { "icon",         NULL,                            NULL, SH_ARCH_FT_STRING, NULL,          NULL,       SH_ARCH_FF_META_ICON,     0, 0 },
    { "toybox",       NULL,                            NULL, SH_ARCH_FT_BOOL,   NULL,          NULL,       SH_ARCH_FF_META_TOYBOX,   0, 0 }
};

static const sh_sdk_archetype_field k_arch_trigger_fields[] = {
    { "name",     "displayName",                    NULL,                   SH_ARCH_FT_STRING, NULL,          NULL,       SH_ARCH_FF_META_TITLE,    0, 0 },
    { "base",     NULL,                             NULL,                   SH_ARCH_FT_DECL,   NULL,          NULL,       SH_ARCH_FF_INHERIT,       0, 0 },
    { "bounds",   "clipModelInfo.size",             "renderModelInfo.scale",SH_ARCH_FT_VEC3,   "128 128 128", NULL,       SH_ARCH_FF_POSITIVE,      0, 0 },
    { "filter",   "snapUserFilter",                 NULL,                   SH_ARCH_FT_STRING, NULL,          NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "visible",  "isVisible",                      NULL,                   SH_ARCH_FT_BOOL,   "true",        NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "message",  "useMessage.constantValue",       NULL,                   SH_ARCH_FT_STRING, NULL,          NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "model",    "renderModelInfo.model",          NULL,                   SH_ARCH_FT_DECL,   NULL,          NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "material", "renderModelInfo.customMaterial", NULL,                   SH_ARCH_FT_DECL,   NULL,          "material", SH_ARCH_FF_NONE,          0, 0 },
    { "sync",     "syncActivation",                 NULL,                   SH_ARCH_FT_BOOL,   "true",        NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "description", NULL,                             NULL,                   SH_ARCH_FT_STRING, NULL,          NULL,       SH_ARCH_FF_META_DESC,     0, 0 },
    { "category", NULL,                             NULL,                   SH_ARCH_FT_STRING, NULL,          NULL,       SH_ARCH_FF_META_CATEGORY, 0, 0 },
    { "icon",     NULL,                             NULL,                   SH_ARCH_FT_STRING, NULL,          NULL,       SH_ARCH_FF_META_ICON,     0, 0 },
    { "toybox",   NULL,                             NULL,                   SH_ARCH_FT_BOOL,   NULL,          NULL,       SH_ARCH_FF_META_TOYBOX,   0, 0 }
};

static const sh_sdk_archetype_field k_arch_volume_fields[] = {
    { "name",     "displayName",                    NULL,                   SH_ARCH_FT_STRING, NULL,          NULL,       SH_ARCH_FF_META_TITLE,    0, 0 },
    { "base",     NULL,                             NULL,                   SH_ARCH_FT_DECL,   NULL,          NULL,       SH_ARCH_FF_INHERIT,       0, 0 },
    { "bounds",   "clipModelInfo.size",             "renderModelInfo.scale",SH_ARCH_FT_VEC3,   "128 128 128", NULL,       SH_ARCH_FF_POSITIVE,      0, 0 },
    { "filter",   "snapUserFilter",                 NULL,                   SH_ARCH_FT_STRING, NULL,          NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "gravity",  "gravityScale",                   NULL,                   SH_ARCH_FT_NUMBER, NULL,          NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "water",    NULL,                             NULL,                   SH_ARCH_FT_BOOL,   NULL,          NULL,       SH_ARCH_FF_WATER,         0, 0 },
    { "material", "renderModelInfo.customMaterial", NULL,                   SH_ARCH_FT_DECL,   NULL,          "material", SH_ARCH_FF_NONE,          0, 0 },
    { "visible",  "isVisible",                      NULL,                   SH_ARCH_FT_BOOL,   "true",        NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "solid",    "isSolid",                        NULL,                   SH_ARCH_FT_BOOL,   NULL,          NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "navmesh",  "affectsNavmesh",                 NULL,                   SH_ARCH_FT_BOOL,   NULL,          NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "description", NULL,                             NULL,                   SH_ARCH_FT_STRING, NULL,          NULL,       SH_ARCH_FF_META_DESC,     0, 0 },
    { "category", NULL,                             NULL,                   SH_ARCH_FT_STRING, NULL,          NULL,       SH_ARCH_FF_META_CATEGORY, 0, 0 },
    { "icon",     NULL,                             NULL,                   SH_ARCH_FT_STRING, NULL,          NULL,       SH_ARCH_FF_META_ICON,     0, 0 },
    { "toybox",   NULL,                             NULL,                   SH_ARCH_FT_BOOL,   NULL,          NULL,       SH_ARCH_FF_META_TOYBOX,   0, 0 }
};

static const sh_sdk_archetype_field k_arch_pickup_fields[] = {
    { "name",           "spawnerEntityPair.displayName",  NULL, SH_ARCH_FT_STRING, NULL,   NULL,        SH_ARCH_FF_META_TITLE,    0, 0 },
    { "base",           NULL,                             NULL, SH_ARCH_FT_DECL,   NULL,   NULL,        SH_ARCH_FF_INHERIT,       0, 0 },
    { "item",           "spawnerEntityPair.entityStatic", NULL, SH_ARCH_FT_DECL,   NULL,   "entityDef", SH_ARCH_FF_NONE,          0, 0 },
    { "drop_item",      "spawnerEntityPair.entityPinata", NULL, SH_ARCH_FT_DECL,   NULL,   "entityDef", SH_ARCH_FF_NONE,          0, 0 },
    { "model",          "renderModelInfo.model",          NULL, SH_ARCH_FT_DECL,   NULL,   NULL,        SH_ARCH_FF_NONE,          0, 0 },
    { "spawn_on_start", "spawnOnStart",                   NULL, SH_ARCH_FT_BOOL,   "true", NULL,        SH_ARCH_FF_NONE,          0, 0 },
    { "respawn_time",   "respawnDelay",                   NULL, SH_ARCH_FT_NUMBER, NULL,   NULL,        SH_ARCH_FF_NONNEG,        0, 0 },
    { "fx",             "fxDecl",                         NULL, SH_ARCH_FT_DECL,   NULL,   "fx",        SH_ARCH_FF_NONE,          0, 0 },
    { "sound",          "soundShader",                    NULL, SH_ARCH_FT_DECL,   NULL,   "sound",     SH_ARCH_FF_NONE,          0, 0 },
    { "description",    NULL,                             NULL, SH_ARCH_FT_STRING, NULL,   NULL,        SH_ARCH_FF_META_DESC,     0, 0 },
    { "category",       NULL,                             NULL, SH_ARCH_FT_STRING, NULL,   NULL,        SH_ARCH_FF_META_CATEGORY, 0, 0 },
    { "icon",           NULL,                             NULL, SH_ARCH_FT_STRING, NULL,   NULL,        SH_ARCH_FF_META_ICON,     0, 0 },
    { "toybox",         NULL,                             NULL, SH_ARCH_FT_BOOL,   NULL,   NULL,        SH_ARCH_FF_META_TOYBOX,   0, 0 }
};

static const sh_sdk_archetype_field k_arch_fx_emitter_fields[] = {
    { "name",     "displayName",           NULL, SH_ARCH_FT_STRING, NULL,   NULL,    SH_ARCH_FF_META_TITLE,    0, 0 },
    { "base",     NULL,                    NULL, SH_ARCH_FT_DECL,   NULL,   NULL,    SH_ARCH_FF_INHERIT,       0, 0 },
    { "fx",       "fxEffect",              NULL, SH_ARCH_FT_DECL,   NULL,   "fx",    SH_ARCH_FF_NONE,          0, 0 },
    { "start_on", "startOn",               NULL, SH_ARCH_FT_BOOL,   "true", NULL,    SH_ARCH_FF_NONE,          0, 0 },
    { "color",    "renderModelInfo.color", NULL, SH_ARCH_FT_COLOR,  NULL,   NULL,    SH_ARCH_FF_NONE,          0, 0 },
    { "colour",   "renderModelInfo.color", NULL, SH_ARCH_FT_COLOR,  NULL,   NULL,    SH_ARCH_FF_NONE,          0, 0 },
    { "scale",    "renderModelInfo.scale", NULL, SH_ARCH_FT_VEC3,   NULL,   NULL,    SH_ARCH_FF_POSITIVE,      0, 0 },
    { "sound",    "soundShader",           NULL, SH_ARCH_FT_DECL,   NULL,   "sound", SH_ARCH_FF_NONE,          0, 0 },
    { "description", NULL,                    NULL, SH_ARCH_FT_STRING, NULL,   NULL,    SH_ARCH_FF_META_DESC,     0, 0 },
    { "category", NULL,                    NULL, SH_ARCH_FT_STRING, NULL,   NULL,    SH_ARCH_FF_META_CATEGORY, 0, 0 },
    { "icon",     NULL,                    NULL, SH_ARCH_FT_STRING, NULL,   NULL,    SH_ARCH_FF_META_ICON,     0, 0 },
    { "toybox",   NULL,                    NULL, SH_ARCH_FT_BOOL,   NULL,   NULL,    SH_ARCH_FF_META_TOYBOX,   0, 0 }
};

static const sh_sdk_archetype_field k_arch_door_fields[] = {
    { "name",          "displayName",             NULL, SH_ARCH_FT_STRING, NULL, NULL,    SH_ARCH_FF_META_TITLE,    0, 0 },
    { "base",          NULL,                      NULL, SH_ARCH_FT_DECL,   NULL, NULL,    SH_ARCH_FF_INHERIT,       0, 0 },
    { "model",         "renderModelInfo.model",   NULL, SH_ARCH_FT_DECL,   NULL, NULL,    SH_ARCH_FF_NONE,          0, 0 },
    { "animweb",       "interaction.animWebDecl", NULL, SH_ARCH_FT_DECL,   NULL, NULL,    SH_ARCH_FF_NONE,          0, 0 },
    { "initial_state", "interaction.initalState", NULL, SH_ARCH_FT_STRING, NULL, NULL,    SH_ARCH_FF_NONE,          0, 0 },
    { "locked",        "startLocked",             NULL, SH_ARCH_FT_BOOL,   NULL, NULL,    SH_ARCH_FF_NONE,          0, 0 },
    { "sound",         "soundShader",             NULL, SH_ARCH_FT_DECL,   NULL, "sound", SH_ARCH_FF_NONE,          0, 0 },
    { "scale",         "renderModelInfo.scale",   NULL, SH_ARCH_FT_VEC3,   NULL, NULL,    SH_ARCH_FF_POSITIVE,      0, 0 },
    { "description",   NULL,                      NULL, SH_ARCH_FT_STRING, NULL, NULL,    SH_ARCH_FF_META_DESC,     0, 0 },
    { "category",      NULL,                      NULL, SH_ARCH_FT_STRING, NULL, NULL,    SH_ARCH_FF_META_CATEGORY, 0, 0 },
    { "icon",          NULL,                      NULL, SH_ARCH_FT_STRING, NULL, NULL,    SH_ARCH_FF_META_ICON,     0, 0 },
    { "toybox",        NULL,                      NULL, SH_ARCH_FT_BOOL,   NULL, NULL,    SH_ARCH_FF_META_TOYBOX,   0, 0 }
};

static const sh_sdk_archetype_field k_arch_hazard_fields[] = {
    { "name",         "displayName",        NULL,                   SH_ARCH_FT_STRING, NULL,          NULL,     SH_ARCH_FF_META_TITLE,    0, 0 },
    { "base",         NULL,                 NULL,                   SH_ARCH_FT_DECL,   NULL,          NULL,     SH_ARCH_FF_INHERIT,       0, 0 },
    { "bounds",       "clipModelInfo.size", "renderModelInfo.scale",SH_ARCH_FT_VEC3,   "128 128 128", NULL,     SH_ARCH_FF_POSITIVE,      0, 0 },
    { "damage",       "damageDecl",         NULL,                   SH_ARCH_FT_DECL,   NULL,          "damage", SH_ARCH_FF_NONE,          0, 0 },
    { "damage_scale", "damageScale",        NULL,                   SH_ARCH_FT_NUMBER, "10",          NULL,     SH_ARCH_FF_NONNEG,        0, 0 },
    { "interval",     "damageInterval",     NULL,                   SH_ARCH_FT_INT,    "960",         NULL,     SH_ARCH_FF_POSITIVE,      0, 0 },
    { "fx",           "fxDecl",             NULL,                   SH_ARCH_FT_DECL,   NULL,          "fx",     SH_ARCH_FF_NONE,          0, 0 },
    { "sound",        "soundShader",        NULL,                   SH_ARCH_FT_DECL,   NULL,          "sound",  SH_ARCH_FF_NONE,          0, 0 },
    { "start_on",     "startOn",            NULL,                   SH_ARCH_FT_BOOL,   "true",        NULL,     SH_ARCH_FF_NONE,          0, 0 },
    { "description",  NULL,                 NULL,                   SH_ARCH_FT_STRING, NULL,          NULL,     SH_ARCH_FF_META_DESC,     0, 0 },
    { "category",     NULL,                 NULL,                   SH_ARCH_FT_STRING, NULL,          NULL,     SH_ARCH_FF_META_CATEGORY, 0, 0 },
    { "icon",         NULL,                 NULL,                   SH_ARCH_FT_STRING, NULL,          NULL,     SH_ARCH_FF_META_ICON,     0, 0 },
    { "toybox",       NULL,                 NULL,                   SH_ARCH_FT_BOOL,   NULL,          NULL,     SH_ARCH_FF_META_TOYBOX,   0, 0 }
};

static const sh_sdk_archetype_field k_arch_weapon_fields[] = {
    { "name",                  "spawnerEntityPair.displayName",  NULL, SH_ARCH_FT_STRING, NULL,    NULL,            SH_ARCH_FF_META_TITLE,    0, 0 },
    { "description",           NULL,                             NULL, SH_ARCH_FT_STRING, NULL,    NULL,            SH_ARCH_FF_META_DESC,     0, 0 },
    { "base",                  NULL,                             NULL, SH_ARCH_FT_DECL,   NULL,    "weapon",        SH_ARCH_FF_INHERIT,       0, 0 },
    { "viewmodel",             "handsModelMD6",                  NULL, SH_ARCH_FT_DECL,   NULL,    "md6Def",        SH_ARCH_FF_NONE,          0, 0 },
    { "worldmodel",            "thirdPersonMD6",                 NULL, SH_ARCH_FT_DECL,   NULL,    "md6Def",        SH_ARCH_FF_NONE,          0, 0 },
    { "pickup_model",          "renderModelToUse",               NULL, SH_ARCH_FT_DECL,   NULL,    NULL,            SH_ARCH_FF_NONE,          0, 0 },
    { "subweb",                "subweb_normal",                  NULL, SH_ARCH_FT_STRING, NULL,    NULL,            SH_ARCH_FF_NONE,          0, 0 },
    { "ammo",                  "initialAmmoDecl",                NULL, SH_ARCH_FT_DECL,   NULL,    "ammo",          SH_ARCH_FF_NONE,          0, 0 },
    { "fire_interval",         "firingInterval",                 NULL, SH_ARCH_FT_NUMBER, NULL,    NULL,            SH_ARCH_FF_POSITIVE,      0, 0 },
    { "slot",                  "weaponSelectionGroup",           NULL, SH_ARCH_FT_INT,    NULL,    NULL,            SH_ARCH_FF_RANGE,         0, 9 },
    { "family",                "snapWeaponFamily",               NULL, SH_ARCH_FT_STRING, NULL,    NULL,            SH_ARCH_FF_NONE,          0, 0 },
    { "secondary",             "secondaryFireDecl",              NULL, SH_ARCH_FT_DECL,   NULL,    "weapon",        SH_ARCH_FF_NONE,          0, 0 },
    { "fx",                    "weaponFX",                       NULL, SH_ARCH_FT_DECL,   NULL,    "fx",            SH_ARCH_FF_NONE,          0, 0 },
    { "fx_3rd",                "thirdPersonWeaponFX",            NULL, SH_ARCH_FT_DECL,   NULL,    "fx",            SH_ARCH_FF_NONE,          0, 0 },
    { "reticle",               "reticle",                        NULL, SH_ARCH_FT_DECL,   NULL,    "weaponReticle", SH_ARCH_FF_NONE,          0, 0 },
    { "icon",                  "icon",                           NULL, SH_ARCH_FT_STRING, NULL,    NULL,            SH_ARCH_FF_META_ICON,     0, 0 },
    { "category",              NULL,                             NULL, SH_ARCH_FT_STRING, NULL,    NULL,            SH_ARCH_FF_META_CATEGORY, 0, 0 },
    { "toybox",                NULL,                             NULL, SH_ARCH_FT_BOOL,   "true",  NULL,            SH_ARCH_FF_META_TOYBOX,   0, 0 },
    { "play_pickup_animation", "sh_props.play_pickup_animation", NULL, SH_ARCH_FT_BOOL,   "false", NULL,            SH_ARCH_FF_NONE,          0, 0 },
    { "starting_ammo",         "sh_props.starting_ammo",         NULL, SH_ARCH_FT_INT,    "-1",    NULL,            SH_ARCH_FF_NONE,          0, 0 }
};

/* Legacy `type entity` kept 100% backward compatible with existing sdk_test cases. */
static const sh_sdk_archetype_field k_arch_entity_fields[] = {
    { "base",     NULL,                             NULL, SH_ARCH_FT_DECL,   NULL, NULL,       SH_ARCH_FF_INHERIT,       0, 0 },
    { "model",    "renderModelInfo.model",          NULL, SH_ARCH_FT_DECL,   NULL, NULL,       SH_ARCH_FF_NONE,          0, 0 },
    { "material", "renderModelInfo.customMaterial", NULL, SH_ARCH_FT_DECL,   NULL, "material", SH_ARCH_FF_NONE,          0, 0 },
    { "health",   "health",                         NULL, SH_ARCH_FT_NUMBER, NULL, NULL,       SH_ARCH_FF_POSITIVE,      0, 0 },
    { "fx",       "fxDecl",                         NULL, SH_ARCH_FT_DECL,   NULL, "fx",       SH_ARCH_FF_NONE,          0, 0 },
    { "sound",    "soundShader",                    NULL, SH_ARCH_FT_DECL,   NULL, "sound",    SH_ARCH_FF_NONE,          0, 0 },
    { "scale",    "renderModelInfo.scale",          NULL, SH_ARCH_FT_VEC3,   NULL, NULL,       SH_ARCH_FF_POSITIVE,      0, 0 },
    { "description", NULL,                             NULL, SH_ARCH_FT_STRING, NULL, NULL,       SH_ARCH_FF_META_DESC,     0, 0 },
    { "category", NULL,                             NULL, SH_ARCH_FT_STRING, NULL, NULL,       SH_ARCH_FF_META_CATEGORY, 0, 0 },
    { "icon",     NULL,                             NULL, SH_ARCH_FT_STRING, NULL, NULL,       SH_ARCH_FF_META_ICON,     0, 0 },
    { "toybox",   NULL,                             NULL, SH_ARCH_FT_BOOL,   NULL, NULL,       SH_ARCH_FF_META_TOYBOX,   0, 0 }
};

#define ARCH_FIELDS(arr) (arr), (sizeof(arr) / sizeof((arr)[0]))

static const sh_sdk_archetype k_sdk_archetypes[] = {
    {
        "prop",
        "snapmaps/props/new/barrel01",
        "idProp_Coop",
        ARCH_FIELDS(k_arch_prop_fields),
        {
            "prop/prop_base",
            "#str_snapentity_metacategory_toybox",
            "#str_snapentity_category_props",
            "textures/guis/snapmaps/entity_icons/prop/prop_base",
            "SNAP_ENTITY_PLACE_AIR_UNALIGNED",
            1
        }
    },
    {
        "light",
        "snapmaps/light/user_dynamic_point",
        "idSnapMapGameEntity_Light",
        ARCH_FIELDS(k_arch_light_fields),
        {
            "light/user_point",
            "#str_snapentity_metacategory_toybox",
            "#str_snapentity_category_fx",
            "textures/guis/snapmaps/entity_icons/light/point",
            "SNAP_ENTITY_PLACE_AIR",
            1
        }
    },
    {
        "trigger",
        "snapmaps/triggers/box/box",
        "idVolume_Trigger_Editable",
        ARCH_FIELDS(k_arch_trigger_fields),
        {
            "triggers/box/box",
            "#str_snapentity_metacategory_mechanics",
            "#str_snapentity_category_volumes",
            "textures/guis/snapmaps/entity_icons/triggers/standard",
            "SNAP_ENTITY_PLACE_FLOOR SNAP_ENTITY_PLACE_AIR",
            1
        }
    },
    {
        "volume",
        "snapmaps/volume/blocking",
        "idVolume_Blocking",
        ARCH_FIELDS(k_arch_volume_fields),
        {
            "volume/blocking",
            "#str_snapentity_metacategory_mechanics",
            "#str_snapentity_category_volumes",
            "textures/guis/snapmaps/entity_icons/volume/blocking",
            "SNAP_ENTITY_PLACE_AIR SNAP_ENTITY_PLACE_AIR_UNALIGNED",
            1
        }
    },
    {
        "weapon",
        "weapon/player/coop/loadout/pistol_mp_base",
        "idSnapMapGameEntity_Spawner",
        ARCH_FIELDS(k_arch_weapon_fields),
        {
            "weapons/weapon_base",
            "#str_snapentity_metacategory_toybox",
            "#str_snapentity_category_weapons",
            "textures/guis/snapmaps/entity_icons/weapons/pistol_mp_base",
            "SNAP_ENTITY_PLACE_FLOOR",
            1
        }
    },
    {
        "pickup",
        "snapmaps/pickups/coop_pickup_spawner_ammo_box",
        "idSnapMapGameEntity_Spawner",
        ARCH_FIELDS(k_arch_pickup_fields),
        {
            "pickups/ammo_box",
            "#str_snapentity_metacategory_toybox",
            "#str_snapentity_category_pickups",
            "textures/guis/snapmaps/entity_icons/pickups/ammo_box",
            "SNAP_ENTITY_PLACE_FLOOR",
            1
        }
    },
    {
        "fx_emitter",
        "func/fx",
        "idEntityFx",
        ARCH_FIELDS(k_arch_fx_emitter_fields),
        {
            "fx/fx_base",
            "#str_snapentity_metacategory_toybox",
            "#str_snapentity_category_fx",
            "textures/guis/snapmaps/entity_icons/hazards/ambient_embers",
            "SNAP_ENTITY_PLACE_AIR_UNALIGNED",
            1
        }
    },
    {
        "door",
        "snapmaps/doors/hell_door_hell_basic",
        "idInteractable_Obstacle_SnapDoor",
        ARCH_FIELDS(k_arch_door_fields),
        {
            "prop/prop_base",
            "#str_snapentity_metacategory_toybox",
            "#str_snapentity_category_props",
            "textures/guis/snapmaps/entity_icons/prop/prop_base",
            "SNAP_ENTITY_PLACE_FLOOR",
            1
        }
    },
    {
        "hazard",
        "snapmaps/hazards/invisible_hazard",
        "idVolume_ToggleableDamageOverTime",
        ARCH_FIELDS(k_arch_hazard_fields),
        {
            "fx/fx_base",
            "#str_snapentity_metacategory_toybox",
            "#str_snapentity_category_fx",
            "textures/guis/snapmaps/entity_icons/hazards/ambient_embers",
            "SNAP_ENTITY_PLACE_AIR_UNALIGNED",
            1
        }
    },
    {
        "entity",
        "prop/static",
        NULL,
        ARCH_FIELDS(k_arch_entity_fields),
        {
            "prop/prop_base",
            "#str_snapentity_metacategory_toybox",
            "#str_snapentity_category_props",
            "textures/guis/snapmaps/entity_icons/prop/prop_base",
            "SNAP_ENTITY_PLACE_AIR_UNALIGNED",
            0
        }
    }
};

#undef ARCH_FIELDS
