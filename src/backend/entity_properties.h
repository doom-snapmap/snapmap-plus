/* Generic per-entity native Object Properties injection (build 13954591, VK + GL).
 * Mods declare per-entity custom properties under editor/*.json ("entity_properties") keyed by
 * snapEditorEntityDef tile ID. Injected native controls appear strictly on matching entities,
 * read/write the placed entity's defsub `sh_props` block, preserve unrelated `sh_props` across
 * native Apply/GridApplyEntityTree, and revert cleanly on Cancel/RevertAll. */
#ifndef SH_ENTITY_PROPERTIES_H
#define SH_ENTITY_PROPERTIES_H

#include <stddef.h>
#include "script/api/snapmap/script_node.h"
#ifndef SH_ENTITY_PROPS_PURE
#include "signatures.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum sh_entity_prop_type {
    SH_EPROP_BOOL = 0,
    SH_EPROP_INT,
    SH_EPROP_FLOAT,
    SH_EPROP_ENUM
} sh_entity_prop_type;

#define SH_EPROP_MAX_OVERRIDES 8

typedef struct sh_entity_prop_override {
    char path[128];
    char value[256];
} sh_entity_prop_override;

typedef struct sh_entity_prop_def {
    char                    entity_def[256]; /* Exact resolved snapEditorEntityDef decl name. */
    char                    key[64];         /* Property key in entity sh_props. */
    sh_entity_prop_type     type;
    char                    title_tag[128];  /* #str_... localized label tag. */
    char                    desc_tag[128];   /* #str_... localized help tag (or ""). */
    int                     default_bool;
    long long               default_int;
    double                  default_float;
    char                    default_str[128];
    sh_entity_prop_override when_true[SH_EPROP_MAX_OVERRIDES];
    size_t                  when_true_count;
    sh_entity_prop_override when_false[SH_EPROP_MAX_OVERRIDES];
    size_t                  when_false_count;
} sh_entity_prop_def;

typedef struct sh_entity_prop_catalog {
    sh_entity_prop_def *items;
    size_t              count;
    size_t              cap;
} sh_entity_prop_catalog;

void   sh_entity_prop_catalog_free(sh_entity_prop_catalog *cat);

/* Resolve an authored tile target ID for a mod salt into its exact snapEditorEntityDef decl name.
 * "native:<name>" -> "<name>"; "mods/..." -> unchanged; otherwise "mods/<salt>/<tile_id>". Pure. */
int    sh_entity_prop_resolve_target(const char *salt, const char *tile_id, char *out, size_t cap);

/* Resolve an authored entity override string value (e.g. "meshes/...", "entities/...", "native:...")
 * into its engine decl/asset name for `salt`. Unprefixed literal values are copied verbatim. Pure. */
int    sh_entity_prop_resolve_value(const char *salt, const char *raw, char *out, size_t cap);

/* Parse a mod's assembled editor JSON object (containing optional "entity_properties") into `cat`.
 * Returns number of properties added (>= 0), or -1 on error. Pure. */
int    sh_entity_prop_catalog_add_editor_json(sh_entity_prop_catalog *cat, const char *salt,
                                              const char *editor_json);

/* Find all catalog indices strictly matching `entity_def_name` (ASCII case-insensitive). Pure. */
size_t sh_entity_prop_catalog_find(const sh_entity_prop_catalog *cat, const char *entity_def_name,
                                   size_t *out_indices, size_t max_out);

/* Mutate/copy sh_node_prop_bag entries. Pure. */
int    sh_entity_props_bag_copy(sh_node_prop_bag *dst, const sh_node_prop_bag *src);
int    sh_entity_props_bag_set_bool(sh_node_prop_bag *bag, const char *key, int val);
int    sh_entity_props_bag_set_int(sh_node_prop_bag *bag, const char *key, long long val);
int    sh_entity_props_bag_set_float(sh_node_prop_bag *bag, const char *key, double val);
int    sh_entity_props_bag_set_string(sh_node_prop_bag *bag, const char *key, const char *val);

/* Rewrite a native statement body or anonymous braced declaration so its `edit = { ... }` block carries
 * `sh_props = { ... }` formatted from `bag`
 * (or omits `sh_props` if `bag == NULL || bag->count == 0`), preserving every other edit field verbatim.
 * Returns a malloc'd string (caller frees), or NULL on malformed structure or OOM. Pure. */
char  *sh_entity_props_patch_decl(const char *decl_text, const sh_node_prop_bag *bag);

/* Material to keep for a native Decal Type picker miss, or NULL. */
void *sh_entity_props_decal_original(void *property_editor, const void *decal_vtable,
                                    const void *confirmed_widget);

#ifndef SH_ENTITY_PROPS_PURE
void sh_entity_props_before_tree(void *entity, void *tree);
int    sh_entity_props_install(const sig_result *results, size_t count, const uint8_t *module_base);
#endif

#ifdef __cplusplus
}
#endif

#endif
