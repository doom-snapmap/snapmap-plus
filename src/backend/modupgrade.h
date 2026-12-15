/* Rewrite the engine's placed content before a local map load or a prefab paste. */
#ifndef SNAPMAP_PLUS_MODUPGRADE_H
#define SNAPMAP_PLUS_MODUPGRADE_H

#include <stddef.h>

enum { SH_UPGRADE_ENTITY, SH_UPGRADE_MATERIAL, SH_UPGRADE_MODULE };
enum { SH_UPGRADE_ERROR = -1, SH_UPGRADE_KEEP, SH_UPGRADE_RENAME, SH_UPGRADE_RETIRE };

/* Called once per placed mod name, including repeats. KEEP also covers an absent mod.
 * RENAME supplies a malloc-owned, decoded, fully qualified replacement. RETIRE is
 * for entities and materials only. A missing room returns ERROR with a player message.
 * The caller can tally changes per mod in ctx and discard the counts on failure. */
typedef int (*sh_modupgrade_lookup_fn)(void *ctx, int kind, const char *name, char **replacement,
                                       char *err, size_t err_cap);

/* Input is a comment-free idSnapMap or idSnapEntityPrefab. Leaves the carrier to
 * the caller. Returns 1 with malloc-owned *out, or NULL when no changes are
 * needed. Failure returns 0 with no output and never changes the input. */
int sh_modupgrade_json(const char *json, size_t length, sh_modupgrade_lookup_fn lookup, void *ctx,
                       char **out, size_t *out_len, char *err, size_t err_cap);

#endif
