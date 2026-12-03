/* hands_subweb.h -- additive composition of first-person hands animWeb subWebs.
 * Mods declare small self-contained fragment files in mod.json "hands_subwebs"
 * (relative paths inside the mod folder, e.g. "decls/hands_subweb/<name>.decl").
 * At build time the fragments are validated and recorded in manifest registries
 * under "handsSubwebs". At serve time modserve composes every active mod's
 * fragments onto stock player/fp_hands_mp (and player/fp_hands_mp_d1) with
 * deterministic, non-colliding modelIndex remapping while keeping modelIndex 0
 * bound to the hands model and preserving all unrelated stock bytes verbatim.
 *
 * A fragment holds: modelInfos (its models), states and scalars (names its subWebs
 * use that the web does not declare yet), and subWebs. It writes no edge to another
 * subWeb: the composer completes the weapon-switch edges of the whole web, from every
 * subWeb's "bringdown" node to each added subWeb's "bringup" (and "bringup_intro"
 * where it has one) and from each added subWeb's "bringdown" to every other subWeb,
 * as the stock web links its own. Without them the engine finds no path to draw the
 * weapon or to put it away. */
#ifndef SNAPMAP_PLUS_HANDS_SUBWEB_H
#define SNAPMAP_PLUS_HANDS_SUBWEB_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The manifest.json registries member key. */
#define SH_HS_REGISTRY_KEY "handsSubwebs"

/* Stock first-person hands animWeb request paths composed when active mods provide hands_subwebs. */
#define SH_HS_TARGET_MP    "generated/decls/animweb/player/fp_hands_mp.decl"
#define SH_HS_TARGET_MP_D1 "generated/decls/animweb/player/fp_hands_mp_d1.decl"
#define SH_HS_TARGET_SP    "generated/decls/animweb/player/fp_hands.decl"
#define SH_HS_TARGET_SP_D1 "generated/decls/animweb/player/fp_hands_d1.decl"

/* Callback for reading one mod hands_subweb fragment by author path.
 * Returns 1 with malloc'd *text, *len, and optional malloc'd *request;
 * 0 when not found in the mod; -1 when unreadable. */
typedef int (*sh_hs_read_fn)(void *ctx, const char *author_path,
                             char **text, size_t *len, char **request);
typedef void (*sh_hs_warn_fn)(void *ctx, const char *line);

/* Summary parsed from a single hands_subweb fragment. */
typedef struct sh_hs_fragment_info {
    char **models;     /* model md6 paths declared in modelInfos */
    int    nmodels;
    char **subwebs;    /* subWeb names declared in subWebs */
    int    nsubwebs;
} sh_hs_fragment_info;

/* DOOM 2016's idDeclAnimWeb::AllocEdge truncates edges.Num() to signed int16
 * (32,767 max) without a bounds check; edge #32,768 wraps negative and corrupts
 * heap memory. Warn above SH_HS_EDGE_WARN and refuse cleanly above SH_HS_EDGE_LIMIT. */
#define SH_HS_ENGINE_EDGE_MAX  32767
#define SH_HS_EDGE_WARN        24000
#define SH_HS_EDGE_LIMIT       31500
#define SH_HS_ERR_EDGE_LIMIT   (-2)

/* Composition statistics returned by sh_hands_subweb_compose. */
typedef struct sh_hs_stats {
    int models_before;
    int models_added;
    int models_reused;
    int subwebs_before;
    int subwebs_added;
    int subwebs_skipped;
    int switch_edges_added;    /* weapon-switch edges written between added subWebs and the rest */
    int edges_before;          /* total edges counted in stock subWebs */
    int internal_edges_added;  /* internal edges inside added subWebs */
    int edges_total;           /* edges_before + internal_edges_added + switch_edges_added */
    int edge_warn;             /* 1 when edges_total > SH_HS_EDGE_WARN */
    int edge_limit_hit;        /* 1 when edges_total > SH_HS_EDGE_LIMIT (compose refused) */
} sh_hs_stats;

/* Parse a single hands_subweb fragment (bare animWeb or assignment-style).
 * Returns 1 on success, 0 on out-of-memory. */
int  sh_hs_fragment_read(const char *text, size_t len, sh_hs_fragment_info *out);
void sh_hs_fragment_free(sh_hs_fragment_info *info);

/* Validate mod.json "hands_subwebs" entries and build the compact JSON array for
 * registries.handsSubwebs. Invalid or duplicate entries emit one warning through
 * `warn` and are skipped. Returns malloc'd JSON array, or NULL when nothing registers. */
char *sh_hs_build_registry(const char *salt, const char *const *paths, int n,
                           sh_hs_read_fn read_fn, void *read_ctx,
                           sh_hs_warn_fn warn_fn, void *warn_ctx, int *oom);

/* Extract the ordered request paths listed in a bundle's registries JSON under
 * "handsSubwebs". Returns 1 on success (*requests_out malloc'd array of malloc'd
 * strings, *count_out count; may be 0/NULL if absent), 0 on OOM. */
int  sh_hs_registry_requests(const char *registries_json, char ***requests_out, int *count_out);
void sh_hs_requests_free(char **requests, int count);

/* Compose `nfragments` ordered fragments onto `stock_text` (length `stock_len`).
 * Supports both native DOOM 2016 bare animWeb syntax (modelInfos { "<m>" "<a?>" },
 * subWebs { subWeb "<name>" { ... } }) and assignment-style syntax (edit = {
 * modelInfos = { num = N; item[0] = { model = "..."; } } subWebs = { ... } }).
 * Leaves modelIndex 0 untouched, remaps fragment-local modelIndex 1..K to global
 * indices (reusing matching models), skips duplicate subweb names, completes the
 * weapon-switch edges (bare form), and leaves every other stock byte untouched.
 * Returns 1 with the composed text in malloc'd *out (*out_len its length), 0 when
 * the stock text is no hands web or no fragment was given, -1 when out of memory,
 * or SH_HS_ERR_EDGE_LIMIT (-2) when the composed edge count would exceed SH_HS_EDGE_LIMIT
 * (protecting DOOM 2016's 32,767 signed-short edgeIndex ceiling; *stats is still filled). */
int  sh_hands_subweb_compose(const char *stock_text, size_t stock_len,
                             const char *const *fragments, const size_t *frag_lens, int nfragments,
                             char **out, size_t *out_len, sh_hs_stats *stats);

#ifdef __cplusplus
}
#endif
#endif /* SNAPMAP_PLUS_HANDS_SUBWEB_H */
