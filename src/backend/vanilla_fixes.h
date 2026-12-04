/* Built-in, isolated repairs for stock DOOM 2016 (build 13954591) engine, decl, binary, and string defects that
 * otherwise flood the console or fail decal allocation during boot and map load.
 *
 * This module is strictly internal to the backend: it is never surfaced as a mod, never listed in the Mods UI,
 * Toybox, or Mod Registry, and never written to map manifests. Its resource and string callbacks run at the
 * lowest priority (after user overrides, navigation, Grid Room, installed mods, and product built-ins) and only
 * repair stock engine data when no higher layer claimed the path.
 *
 * Isolation:
 *   - Remove sh_vanilla_fixes_install() in dllmain.c, or set SNAPMAP_PLUS_NO_VANILLA_FIXES=1, to disable the
 *     entire module without touching any other subsystem. */
#ifndef BACKEND_VANILLA_FIXES_H
#define BACKEND_VANILLA_FIXES_H

#include <stdint.h>
#include <stddef.h>
#include "signatures.h"
#include "strids.h"

/* Optional predicate supplied by the caller to check whether an installed mod provides a named renderProg
 * (so vulkan_pipelines.bin keeps pipeline cache entries for mod-added shaders). */
typedef int (*sh_vf_has_renderprog_fn)(const char *prog_name);

/* Enable/disable gate (defaults to enabled unless SNAPMAP_PLUS_NO_VANILLA_FIXES=1). */
int  sh_vanilla_fixes_enabled(void);
void sh_vanilla_fixes_set_enabled(int enabled);

/* Install time-critical boot engine hooks and verified code patches (decal atlas 16K expansion, Vulkan
 * pipeline-cache stale-entry warning fix, and stock engine bug patches). Call as early as possible in
 * install_features() so hooks are armed before idRenderSystemLocal::Init creates _decalsImageAtlas. */
int  sh_vanilla_fixes_install_early(const sig_result *results, size_t db, const uint8_t *module_base);

/* Install all vanilla fixes (ensures early hooks/patches are armed and wires lowest-priority resource and
 * string fallbacks). Call before sh_strids_install() and sh_overrides_install(). */
int  sh_vanilla_fixes_install(const sig_result *results, size_t db, const uint8_t *module_base,
                              sh_vf_has_renderprog_fn has_mod_renderprog);

/* Pure/testable resource and string helpers (also wired into overrides.c and strids.c by install). */
int  sh_vanilla_fixes_wants_resource(const char *name);
int  sh_vanilla_fixes_patch_resource(const char *name, const unsigned char *orig, size_t orig_len,
                                     unsigned char **out, size_t *out_len);
int  sh_vanilla_fixes_synth_resource(const char *name, unsigned char **out, size_t *out_len, int *owns_buf);
void sh_vanilla_fixes_emit_strings(sh_strids_vanilla_emit_cb emit, void *ctx);

/* Decode ScratchImage, imageMgr slot, and lodBias pointer directly from ImageAtlasCtor (used by install and unit tests). */
int  sh_vanilla_fixes_resolve_atlas_helpers(const uint8_t *atlas_ctor, int is_vulkan,
                                            void **scratch_out, void ***mgr_slot_out, const float **lod_bias_out);

/* Pure allowlist predicates for targeted console-clutter filters (never match user/mod names). */
int  sh_vanilla_fixes_is_dead_stock_cmd(const char *cmd);
int  sh_vanilla_fixes_is_dead_stock_swf(const char *swf);
int  sh_vanilla_fixes_is_stock_base_editor_def(const char *name);
int  sh_vanilla_fixes_is_stock_missing_foliage(const char *path);

/* Verify all code-patch sites against a host image (used by install and unit tests). */
int  sh_vanilla_fixes_check_gamemode_site(const uint8_t *fn);
int  sh_vanilla_fixes_check_code_sites(const uint8_t *module_base, int *is_vulkan_out);

#endif /* BACKEND_VANILLA_FIXES_H */
