/* Fast model bounds and collision placement helpers backed by asset_stage_model.c.
 * Used by GridEntityBounds (cached O(1) after first lookup) and Asset Browser placement. */
#ifndef BACKEND_ASSET_STAGE_MODEL_H
#define BACKEND_ASSET_STAGE_MODEL_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Populate out_bounds[6] with [minx, miny, minz, maxx, maxy, maxz] for an installed
 * .lwo, .bmodel, module, md6Def/.md6/.md6mesh, discreteAnimation/.dmodel/.break, or
 * breakable decl. Caches the last 64 lookups (hits and misses) in memory so repeated
 * editor bounds queries perform zero archive I/O. Returns 1 on valid finite bounds. */
int sh_stage_model_bounds(const char *asset_name, float out_bounds[6]);

/* Populate paired .bcm collision info (clip_out, and *same_name_clip = 1 when the .bcm
 * shares the exact asset_name) plus model bounds (when out_bounds != NULL). Returns 1
 * when either bounds or a paired clip model was resolved. */
int sh_stage_model_placement_info(const char *asset_name, char *clip_out, size_t clip_cap,
                                  int *same_name_clip, float out_bounds[6]);

#ifdef __cplusplus
}
#endif

#endif /* BACKEND_ASSET_STAGE_MODEL_H */
