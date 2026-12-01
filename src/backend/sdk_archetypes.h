/* sdk_archetypes.h -- Data-driven Snapmap+ entityDef Archetype Registry & Compiler.
 *
 * Replaces closed hardcoded C field lists with a declarative archetype table
 * (sdk_archetype_defs.inc) covering Level 1 zero-Lua world tiles (prop, light,
 * trigger, volume, weapon, pickup, fx_emitter, door, hazard) plus legacy
 * `type entity`. Every archetype maps author fields to nested DOOM `edit`
 * paths, generates an optional SnapMap Toybox row (`snapEditorEntityDef`),
 * and supports an `edit { ... }` escape hatch that deep-merges raw DOOM decl
 * edits cleanly on top of archetype defaults and mapped fields. Pure text
 * compiler; zero live-engine calls. */
#ifndef SNAPMAP_PLUS_SDK_ARCHETYPES_H
#define SNAPMAP_PLUS_SDK_ARCHETYPES_H

#include <stddef.h>

typedef enum sh_sdk_field_type {
    SH_ARCH_FT_STRING = 0,  /* quoted string or word -> "value" */
    SH_ARCH_FT_NUMBER,      /* floating-point scalar -> formatted number */
    SH_ARCH_FT_INT,         /* integer scalar -> formatted integer */
    SH_ARCH_FT_BOOL,        /* yes/no/true/false -> true/false */
    SH_ARCH_FT_VEC3,        /* { x, y, z } or uniform scalar s -> { x = ...; y = ...; z = ...; } */
    SH_ARCH_FT_COLOR,       /* { r, g, b [, a] } -> { r = ...; g = ...; b = ...; a = ...; } */
    SH_ARCH_FT_DECL         /* decl path or native("...") -> "value", optional need registration */
} sh_sdk_field_type;

enum sh_sdk_field_flags {
    SH_ARCH_FF_NONE          = 0u,
    SH_ARCH_FF_POSITIVE      = 1u << 0,  /* scalar > 0 (or all vec3 components > 0) */
    SH_ARCH_FF_NONNEG        = 1u << 1,  /* scalar >= 0 */
    SH_ARCH_FF_RANGE         = 1u << 2,  /* min_val <= scalar <= max_val */
    SH_ARCH_FF_INHERIT       = 1u << 3,  /* overrides top-level `inherit = "..."` */
    SH_ARCH_FF_META_TITLE    = 1u << 4,  /* also supplies Toybox display title */
    SH_ARCH_FF_META_CATEGORY = 1u << 5,  /* overrides Toybox category tag */
    SH_ARCH_FF_META_ICON     = 1u << 6,  /* overrides Toybox previewImage */
    SH_ARCH_FF_META_TOYBOX   = 1u << 7,  /* bool: force Toybox row emission on/off */
    SH_ARCH_FF_WATER         = 1u << 8,  /* bool: water volume sets liquid clip material */
    SH_ARCH_FF_META_DESC     = 1u << 9   /* supplies the Toybox row's description */
};

typedef struct sh_sdk_archetype_field {
    const char        *name;         /* author-facing field name */
    const char        *decl_path;    /* dot-separated path under `edit`, or NULL for meta/inherit-only */
    const char        *decl_path2;   /* optional secondary mirrored path under `edit` (e.g. bounds -> clip + scale) */
    sh_sdk_field_type  type;
    const char        *default_val;  /* optional default literal (NULL = omitted unless written by author) */
    const char        *need_type;    /* optional DOOM decl type recorded in `needs` (e.g. "fx", "material") */
    unsigned           flags;
    double             min_val;
    double             max_val;
} sh_sdk_archetype_field;

typedef struct sh_sdk_toybox_template {
    const char *sedef_inherit;       /* stock snapEditorEntityDef parent, e.g. "light/user_point" */
    const char *meta_category_tag;   /* e.g. "#str_snapentity_metacategory_toybox" */
    const char *category_tag;        /* e.g. "#str_snapentity_category_fx" */
    const char *icon_fallback;       /* stock previewImage path */
    const char *placement_flags;     /* e.g. "SNAP_ENTITY_PLACE_AIR" */
    int         auto_toybox;         /* 1 to emit & register a Toybox sedef row by default */
} sh_sdk_toybox_template;

typedef struct sh_sdk_archetype {
    const char                    *name;
    const char                    *base_decl;    /* default stock SnapMap entityDef inherit */
    const char                    *class_name;   /* optional explicit class = "..."; NULL = inherit from base */
    const sh_sdk_archetype_field  *fields;
    size_t                         field_count;
    sh_sdk_toybox_template         toybox;
} sh_sdk_archetype;

/* Registry lookup and iteration (read-only static table). */
const sh_sdk_archetype *sh_sdk_archetype_find(const char *name);
size_t sh_sdk_archetype_count(void);
const sh_sdk_archetype *sh_sdk_archetype_at(size_t index);

/* Compiles a data-driven archetype decl (any type registered in sdk_archetype_defs.inc).
 * Returns SH_LOOK_SAME when the first key is not a registered data-driven archetype type,
 * SH_LOOK_CHANGED with compiled entityDef text in *out (malloc'd), SH_LOOK_MISTAKE with
 * an author-friendly sentence in `why`, or SH_LOOK_OOM. */
int sh_sdk_archetypes_compile(const char *path, const char *text, size_t len, char **out, size_t *out_len,
                              char *why, size_t why_len, char **needs);

/* Generates a valid SnapMap Toybox `snapEditorEntityDef` decl for an archetype and entityDef name.
 * Optional overrides (NULL or "" uses the archetype template defaults); `description` (NULL or "" for none) is
 * the text the Toybox shows under the row's name. Returns 1 with malloc'd *out. */
int sh_sdk_archetype_emit_toybox(const sh_sdk_archetype *arch, const char *entity_def_name,
                                 const char *display_name, const char *description,
                                 const char *category_override, const char *icon_override,
                                 char **out, size_t *out_len);

/* Extract the Toybox row decl and localized English string pairs for a Level 1 archetype entityDef
 * when `toybox` is enabled on the archetype. Returns 1 if a row was produced, 0 otherwise. */
typedef struct sh_sdk_archetype_row {
    char  def_name[192];
    char  row_request[256];
    char *row_text;
    char  string_keys[2][96];
    char *string_texts[2];
    int   nstrings;
} sh_sdk_archetype_row;

int  sh_sdk_archetype_build_toybox_row(const char *path, const char *text, size_t len,
                                       sh_sdk_archetype_row *out);
void sh_sdk_archetype_row_free(sh_sdk_archetype_row *row);

#endif /* SNAPMAP_PLUS_SDK_ARCHETYPES_H */
