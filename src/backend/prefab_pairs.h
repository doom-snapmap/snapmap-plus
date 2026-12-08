/* The class/inherit pair of an entity's JSON, and of each entity a prefab places.
 *
 * The engine builds every pasted entity's definition from its class and inherit, and its entityDef parse throws
 * ("Class %s does not derive from %s") on a class that does not derive from the inherit's own. A prefab file
 * can spell any pair, so the pairs are read here and judged by the caller before the prefab is staged. */
#ifndef SH_PREFAB_PAIRS_H
#define SH_PREFAB_PAIRS_H

#include <stddef.h>
#include <string.h>
#include "mp_json.h"

/* 1 when an entity of class `cls` may inherit `inherit`; 0 only for a pair known to be incompatible. */
typedef int (*sh_prefab_pair_ok_fn)(void *ctx, const char *cls, const char *inherit);

static __inline int sh_prefab_pairs_member(mpj_cursor object, const char *wanted, mpj_cursor *out)
{
    char key[40];
    const char *v, *end;
    if (!mpj_enter(&object, '{')) return 0;
    while (mpj_next(&object, '}') && mpj_member(&object, key, sizeof key, &v, &end)) {
        if (!strcmp(key, wanted)) { out->p = v; out->e = end; return 1; }
    }
    return 0;
}

static __inline int sh_prefab_pairs_text(mpj_cursor value, char *out, size_t cap)
{
    size_t n = 0;
    return cap && mpj_decode_str(value.p, (size_t)(value.e - value.p), out, cap, &n) && n > 0 && n < cap &&
           strlen(out) == n;
}

#define SH_ENTITY_JSON_CLASS   1
#define SH_ENTITY_JSON_INHERIT 2

/* The class and inherit one entity's JSON names in its entityDef: a mask of the SH_ENTITY_JSON_ bits for the
 * names it holds, each copied out. An absent or empty name, and one too long for its buffer, is not reported;
 * names deeper in the entity (its state, its display name) are never taken for the pair. */
static __inline int sh_entity_json_pair(const char *json, size_t len, char *cls, size_t cls_cap,
                                        char *inh, size_t inh_cap)
{
    mpj_cursor top, def, value;
    int found = 0;
    if (cls && cls_cap) cls[0] = '\0';
    if (inh && inh_cap) inh[0] = '\0';
    if (!json || !len || !cls || !inh) return 0;
    top.p = json; top.e = json + len;
    if (len >= 3 && !memcmp(json, "\xef\xbb\xbf", 3)) top.p += 3;
    if (!sh_prefab_pairs_member(top, "entityDef", &def)) return 0;
    if (sh_prefab_pairs_member(def, "className", &value) && sh_prefab_pairs_text(value, cls, cls_cap))
        found |= SH_ENTITY_JSON_CLASS;
    else if (cls_cap) cls[0] = '\0';
    if (sh_prefab_pairs_member(def, "inherit", &value) && sh_prefab_pairs_text(value, inh, inh_cap))
        found |= SH_ENTITY_JSON_INHERIT;
    else if (inh_cap) inh[0] = '\0';
    return found;
}

/* The index of the first entity whose entityDef names a class and an inherit that `ok` refuses, with the pair
 * copied out; -1 when every pair passes. An entity missing either name, a name too long for its buffer, and
 * text that holds no entity list are left to the engine's own reader. */
static __inline int sh_prefab_first_bad_pair(const char *json, size_t len, sh_prefab_pair_ok_fn ok, void *ctx,
                                             char *cls, size_t cls_cap, char *inh, size_t inh_cap)
{
    mpj_cursor top, ents;
    int index = 0;
    if (cls && cls_cap) cls[0] = '\0';
    if (inh && inh_cap) inh[0] = '\0';
    if (!json || !len || !ok || !cls || !inh) return -1;
    top.p = json; top.e = json + len;
    if (len >= 3 && !memcmp(json, "\xef\xbb\xbf", 3)) top.p += 3;
    if (!sh_prefab_pairs_member(top, "entities", &ents) || !mpj_enter(&ents, '[')) return -1;
    for (; mpj_next(&ents, ']'); ++index) {
        mpj_cursor ent, def, c, h;
        ent.p = ents.p; ent.e = mpj_skip_value(ents.p, ents.e);
        if (ent.e <= ent.p) break;
        ents.p = ent.e;
        if (!sh_prefab_pairs_member(ent, "entityDef", &def) || !sh_prefab_pairs_member(def, "className", &c) ||
            !sh_prefab_pairs_member(def, "inherit", &h) || !sh_prefab_pairs_text(c, cls, cls_cap) ||
            !sh_prefab_pairs_text(h, inh, inh_cap)) continue;
        if (!ok(ctx, cls, inh)) return index;
    }
    cls[0] = inh[0] = '\0';
    return -1;
}

#endif
