/* sdk_frontier.h -- Generalized Snapmap+ Phase 8 Frontier C Archetype Compiler.
 *
 * Implements declarative lowering, validation, companion decl synthesis, Toybox
 * snapEditorEntityDef row/pin generation, and sh_props metadata emission for the
 * 15 additive frontier domain archetypes:
 *   playable_demon, vehicle, turret, equipment, powerup, status_effect, perk,
 *   loot_drop, gui_terminal, music_pack, audiolog, codex_entry, atmosphere_theme,
 *   squadmate, and wave_director.
 *
 * Pure C; no live-engine calls. */
#ifndef SNAPMAP_PLUS_SDK_FRONTIER_H
#define SNAPMAP_PLUS_SDK_FRONTIER_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

struct sh_modserve_gen_decl;

typedef struct sh_sdk_frontier_def {
    const char *name;
    const char *base_decl;
    const char *class_name;
    const char *sedef_inherit;
    const char *meta_category_tag;
    const char *default_category;
    const char *icon_fallback;
    const char *placement_flags;
    int         auto_toybox;
} sh_sdk_frontier_def;

typedef struct sh_frontier_gen_decl {
    char  request[288];      /* e.g. "generated/decls/statuseffect/mods/abcd1234/rage.decl" */
    char  decl_type[48];     /* e.g. "statusEffect" */
    char  decl_name[192];    /* e.g. "mods/abcd1234/rage" */
    char *text;              /* malloc'd decl text */
    char  need_type[48];     /* optional single dependency type */
    char  need_name[192];    /* optional single dependency name */
    int   serve_emit;        /* 1 to emit in sh_sdk_entity_rows */
} sh_frontier_gen_decl;

typedef struct sh_frontier_pin {
    char  name[64];
    char  label[128];
    char  str_key[96];
    char  desc_key[96];
    char  def_name[192];
    char  sedef_name[192];
    char *def_text;
    char *sedef_text;
} sh_frontier_pin;

typedef struct sh_frontier_string {
    char  key[96];           /* without "#str_" prefix */
    char *text;              /* malloc'd English text */
} sh_frontier_string;

typedef struct sh_frontier_result {
    char                  kind[40];
    char                  decl_type[40];
    char                  decl_name[192];
    char                  label[128];
    char                  description[512];
    char                  category[128];
    char                  icon[192];
    int                   toybox;
    int                   is_swf_terminal;
    int                   has_custom_model;
    char                 *primary_text;
    size_t                primary_len;
    char                 *row_sedef_text;
    sh_frontier_gen_decl *companions;
    size_t                ncompanions;
    sh_frontier_pin      *inputs;
    size_t                ninputs;
    sh_frontier_pin      *outputs;
    size_t                noutputs;
    sh_frontier_string   *strings;
    size_t                nstrings;
} sh_frontier_result;

/* Registry queries over the 15 frontier archetype definitions. */
const sh_sdk_frontier_def *sh_sdk_frontier_find(const char *kind);
size_t sh_sdk_frontier_count(void);
const sh_sdk_frontier_def *sh_sdk_frontier_at(size_t index);
int sh_sdk_frontier_is_kind(const char *kind);

/* Returns 1 when `cls` is one of DOOM 2016's 18 shipped idStatusEffect* C++ classes. */
int sh_sdk_frontier_valid_status_effect_class(const char *cls);
const char *sh_sdk_frontier_nearest_status_effect_class(const char *cls);

/* Full structured build for tests, sdk_compile, and sh_sdk_entity_rows. */
int sh_sdk_frontier_build(const char *path, const char *text, size_t len,
                          sh_frontier_result *out, char *why, size_t why_len,
                          char **notes, char **needs);
void sh_sdk_frontier_free(sh_frontier_result *res);

/* Primary compiler entry point invoked by sdk.c. */
int sh_sdk_frontier_compile(const char *path, const char *text, size_t len,
                            char **out, size_t *out_len, char *why, size_t why_len,
                            char **notes, char **needs);

/* Serve-time Toybox row, pin decl, companion decl, and #str_ emitter invoked by sh_sdk_entity_rows. */
int sh_sdk_frontier_entity_rows(const char *salt, const char *mod_name, const char *default_category_tag,
                                const char *request, const char *text, size_t len,
                                int (*add_decl)(void *ctx, const struct sh_modserve_gen_decl *decl),
                                int (*add_string)(void *ctx, const char *key, const char *text), void *ctx);

#ifdef __cplusplus
}
#endif

#endif /* SNAPMAP_PLUS_SDK_FRONTIER_H */
