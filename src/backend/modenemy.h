/* modenemy.h -- Snapmap+ entityDef Archetype Compilers (`type enemy`,
 * `type entity`, and `type weapon`). Compiles concise author declarations into
 * native DOOM 2016 entityDefs with all host-game conventions enforced by default
 * (death burn-away FX_START_DEATH_2, teleport-in spawn FX scaled to height,
 * SnapMap co-op deltas, glory-kill outlines, chainsaw fuel tier, BFG targeting,
 * and scripted-combat idle/search opt-in). Pure text compiler. */
#ifndef SNAPMAP_PLUS_MODENEMY_H
#define SNAPMAP_PLUS_MODENEMY_H

#include <stddef.h>

/* Results as modlook.h. Returns SH_LOOK_SAME when the first key is not
 * `type enemy`, `type entity`, or `type weapon`. */
int sh_archetype_compile(const char *path, const char *text, size_t len, char **out, size_t *out_len, char *why,
                         size_t why_len, char **needs);

#endif /* SNAPMAP_PLUS_MODENEMY_H */
