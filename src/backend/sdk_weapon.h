/* sdk_weapon.h -- Snapmap+ `type weapon` SDK compiler.
 * Compiles a declarative `entities/<id>.decl` starting with `type weapon` into a
 * genuine DOOM 2016 weapon decl family:
 *   - primary `weapon` decl (`generated/decls/weapon/mods/<salt>/<id>.decl`)
 *   - optional `mod <mod_id>` variant `weapon` decls (`mods/<salt>/<id>_<mod_id>`)
 *   - companion pickup chain (when `toybox` is not `false`):
 *       * `propItem` (`generated/decls/propitem/mods/<salt>/<id>.decl`)
 *       * static pickup `entityDef` (`mods/<salt>/<id>_pickup`)
 *       * drop pickup `entityDef` (`mods/<salt>/<id>_drop`)
 *       * spawner `entityDef` (`mods/<salt>/<id>`, class `idSnapMapGameEntity_Spawner`)
 *       * Toybox `snapEditorEntityDef` row (`generated/decls/snapeditorentitydef/mods/<salt>/<id>.decl`)
 *       * plus companion pickup chain & Toybox row for any `mod` variant whose `toybox` is enabled
 *   - `#str_` localization entries for display names, descriptions, and custom categories
 * Pure C; no engine dependency. */
#ifndef SNAPMAP_PLUS_SDK_WEAPON_H
#define SNAPMAP_PLUS_SDK_WEAPON_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sh_wpn_string {
    char  key[96];          /* without "#str_" prefix */
    char *text;             /* malloc'd English text */
} sh_wpn_string;

typedef struct sh_wpn_variant {
    char  mod_id[64];       /* author variant identifier */
    char  weapon_name[192]; /* logical decl name: "<primary>_<mod_id>" */
    char  pickup_name[208]; /* "<weapon_name>_pickup" */
    char  drop_name[208];   /* "<weapon_name>_drop" */
    int   toybox;           /* 1 if companion pickup chain + Toybox row emitted */
    char *weapon_text;      /* malloc'd `weapon` decl text */
    char *propitem_text;    /* malloc'd `propItem` decl text (when toybox) */
    char *pickup_text;      /* malloc'd static pickup `entityDef` text (when toybox) */
    char *drop_text;        /* malloc'd drop pickup `entityDef` text (when toybox) */
    char *spawner_text;     /* malloc'd spawner `entityDef` text (when toybox) */
    char *sedef_text;       /* malloc'd Toybox `snapEditorEntityDef` text (when toybox) */
} sh_wpn_variant;

typedef struct sh_weapon_result {
    char            weapon_name[192]; /* logical decl name, e.g. "mods/<salt>/<id>" */
    char            weaponent_name[208]; /* "<weapon_name>_3p" when synthesized */
    char            pickup_name[208]; /* "<weapon_name>_pickup" */
    char            drop_name[208];   /* "<weapon_name>_drop" */
    int             toybox;           /* 1 if companion pickup chain + Toybox row emitted */
    char           *weapon_text;      /* malloc'd primary `weapon` decl text */
    size_t          weapon_len;
    char           *weaponent_text;   /* malloc'd `weapons/weaponent` child when worldmodel lacks weaponEntityDef */
    char           *spawner_text;     /* malloc'd primary spawner `entityDef` text */
    size_t          spawner_len;
    char           *propitem_text;    /* malloc'd `propItem` decl text (when toybox) */
    char           *pickup_text;      /* malloc'd static pickup `entityDef` text (when toybox) */
    char           *drop_text;        /* malloc'd drop pickup `entityDef` text (when toybox) */
    char           *sedef_text;       /* malloc'd Toybox `snapEditorEntityDef` text (when toybox) */
    sh_wpn_variant *variants;
    size_t          nvariants;
    sh_wpn_string  *strings;
    size_t          nstrings;
} sh_weapon_result;

/* Compile one `type weapon` decl into `out`.
 * Returns SH_LOOK_SAME if not `type weapon`, SH_LOOK_CHANGED on success,
 * SH_LOOK_MISTAKE with `why`, or SH_LOOK_OOM. */
int  sh_sdk_weapon_build(const char *path, const char *text, size_t len,
                         sh_weapon_result *out, char *why, size_t why_len, char **needs);
void sh_sdk_weapon_free(sh_weapon_result *res);

/* Entry point used by sdk.c (`sh_sdk_compile` / `sh_sdk_build_compile`).
 * When `path` is under `generated/decls/weapon/`, returns the primary `weapon` decl text;
 * when under `generated/decls/entitydef/`, returns the spawner `entityDef` text.
 * Returns SH_LOOK_SAME / SH_LOOK_CHANGED / SH_LOOK_MISTAKE / SH_LOOK_OOM. */
int  sh_sdk_weapon_compile(const char *path, const char *text, size_t len,
                           char **out, size_t *out_len,
                           char *why, size_t why_len, char **needs);

#ifdef __cplusplus
}
#endif
#endif /* SNAPMAP_PLUS_SDK_WEAPON_H */
