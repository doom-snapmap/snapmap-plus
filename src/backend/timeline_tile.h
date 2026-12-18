/* timeline_tile.h -- the Timeline palette tile: a product-served sedef (custom/timeline, overrides_baked.h)
 * registered just before the editor builds its palette, whose prototype record (palette entry +0x150) is given class
 * idTarget_Timeline so every placement is className idTarget_Timeline, inherit snapmaps/unknown. Map load and paste
 * bind to the first row matching an inherit and the two snapmaps/unknown rows sort unstably, so entities are rebound
 * by class after the list changes; both rows share flags, slot counts and wiring lists, so the rebind is a pointer swap. */
#ifndef SH_TIMELINE_TILE_H
#define SH_TIMELINE_TILE_H

#include <stddef.h>
#include <stdint.h>

#define SH_TL_TILE_SEDEF      "custom/timeline"
#define SH_TL_TILE_PATH       "snapeditorentitydef/custom/timeline.decl"
#define SH_TL_UNKNOWN_SEDEF   "unknown/unknown"
#define SH_TL_INHERIT         "snapmaps/unknown"
#define SH_TL_CLASS           "idTarget_Timeline"
#define SH_TL_FIRST_ENTITY    56     /* ids below are the map's built-in entities */

/* idSnapEntity JSON for the tile's prototype record: inherit snapmaps/unknown, class idTarget_Timeline, empty edits. */
extern const char sh_tl_record_json[];

/* The rebind decision for one entity: the sedef it should bind to, or NULL to leave it alone (inherit not
 * snapmaps/unknown, bound to some other row, or a row missing). */
const void *sh_tl_wanted_sedef(const char *inherit, const char *cls, const void *current,
                               const void *tile, const void *unknown);

/* A mod's row (sedef under mods/) sharing a stock row's entityDef sorts beside it unstably, so load and paste
 * could bind stock entities to it. Returns `stock_row` when `current_row` (the bound row's sedef name) is a mod's
 * and differs from it, else NULL; an editor tweak shadowing a stock name counts as stock. */
const void *sh_tl_stock_row_first(const char *current_row, const void *current, const void *stock_row);

#define SH_TL_PALETTE_STRIDE 0x6f0
typedef struct sh_tl_predicate {
    const unsigned char *keep;
    unsigned char (*matches)(const unsigned char *row);
} sh_tl_predicate;
typedef unsigned char *(*sh_tl_partition)(unsigned char *first, unsigned char *end, const sh_tl_predicate *predicate);
/* Split a native equal-caption span by its category tag while preserving the item order within each heading. */
unsigned char *sh_tl_category_end(unsigned char *first, unsigned char *end, sh_tl_partition partition);
unsigned char *sh_tl_first_custom(unsigned char *first, unsigned char *end, sh_tl_partition partition);

/* Generated actor rows resolve map references but have no Add Object tile. */
int sh_tl_picker_offers(int placeable, const char *row);

/* EntityMode substates that hold an entity in the editor's hands (held
 * placement 4, wire drag 7). Entities are not rebound during them. */
int sh_tl_substate_blocks_rebind(int substate);

/* The constructed singleton's populated entity palette, including a build predating the hook. */
void *sh_tl_populated_palette(void *editor, const void *vtable);

/* The palette sort reached through the E8 at call_site (SnapPaletteSortCall + 37) when its first 12 bytes are
 * the wrapper's prologue, else NULL. The install's own check. */
#define SH_TIMELINE_SORT_CALL_OFF 37  /* the E8 to the sort inside SnapPaletteSortCall */
const unsigned char *sh_timeline_tile_sort_target(const unsigned char *call_site);
const unsigned char *sh_timeline_tile_admit_target(const unsigned char *build);
int sh_timeline_actor_filter_ready(void);

/* Use the builder's own temporary, assignment into a live row and cleanup. */
typedef struct sh_tl_row_ops {
    void *(*construct)(void *row, const void *sedef);
    void *(*assign)(void *dst, void *src);
    void (*destroy)(void *row);
    void *(*insert)(void *list, int index, void *row);
    void (*headings)(void *palette, unsigned char, unsigned char, void *context);
} sh_tl_row_ops;
int sh_tl_row_targets(const unsigned char *build, sh_tl_row_ops *ops);

/* The reverse index lives only until the next native build. Identity pointers
 * are lookup keys. A sorted palette can move the same row to a different slot. */
typedef struct sh_tl_rows sh_tl_rows;
typedef int (*sh_tl_parent_fn)(const void *decl, const void **parent);
typedef int (*sh_tl_admit_fn)(const void *sedef, const char *name, const char *inherit);
sh_tl_rows *sh_tl_rows_capture(void *palette, sh_tl_parent_fn parent);
void sh_tl_rows_free(sh_tl_rows *rows);
/* 0 unrelated, 1 dependent rows, -1 requires the full builder. */
int sh_tl_rows_mark(sh_tl_rows *rows, void *palette, const void *decl, int editor_decl);
int sh_tl_rows_mark_model(sh_tl_rows *rows, void *palette, const void *model, const char *name, const char *request);
/* Count of reconstructed rows, or 0 to use the full builder. */
int sh_tl_rows_apply(sh_tl_rows *rows, void *palette, const sh_tl_row_ops *ops, sh_tl_admit_fn admit);
/* Compare the complete admitted roster against a clean palette. Zero requests
 * the original builder. The caller owns the process heap and publication. */
int sh_tl_rows_extend(sh_tl_rows *rows, void *palette, const sh_tl_row_ops *ops,
                      void *const *decls, int count, unsigned char (*admit)(void *),
                      sh_tl_admit_fn check, void (*sort)(void *));

#ifndef SH_TIMELINE_TILE_PURE
#include "signatures.h"
#include "snapmap_plus_iface.h"

/* Bind the decl registry and the palette build. Returns 1 when the tile can be registered (the per-frame
 * record and rebind work needs only the apply engine). */
int sh_timeline_tile_install(const sig_result *results, size_t count, const uint8_t *module_base);

/* Called by the EditorFrame detour after the engine's frame, on the game thread. */
void sh_timeline_tile_tick(void *editor);

/* Rebuild the live editor palette inside process heap 0 (see timeline_tile.c); main thread only. Row counts
 * before and after are written when non-NULL. */
enum {
    SH_TL_REBUILD_OK = 1,
    SH_TL_REBUILD_UNAVAILABLE = 0,    /* no editor seen, or the build hook is absent */
    SH_TL_REBUILD_BUSY = -1,          /* an entity or a wire is held */
    SH_TL_REBUILD_HEAP = -2,          /* process heap 0 could not be entered */
    SH_TL_REBUILD_DISABLED = -3,      /* a rebuild left the heap scope unbalanced; runtime rebuilds are off */
    SH_TL_REBUILD_FAULTED = -4,       /* the builder faulted */
    SH_TL_REBUILD_HEAP_LEAVE = -5     /* the scope did not balance; later rebuilds refuse */
};
int sh_timeline_tile_rebuild_palette(int *rows_before, int *rows_after);
int sh_timeline_tile_sync_palette(int *rows_before, int *rows_after);
int sh_timeline_tile_rebuild_busy(void);
int sh_timeline_tile_refresh_rows(sh_tl_rows *rows, sh_tl_admit_fn check);
int sh_timeline_tile_extend_rows(sh_tl_rows *rows, void *palette, void *const *decls, int count, sh_tl_admit_fn check);

/* The editor palette (editor+0x20660) once the builder has completed at least
 * once this process, else NULL. */
void *sh_timeline_tile_palette(void);

/* Palette sorts seen by the sort guard, how many ran outside process heap 0, and whether the guard is installed. */
void sh_timeline_tile_sorts(int *sorts, int *unscoped, int *guarded);

#endif

/* Dynamic `player1..player8` Timeline track target resolution (pure, usable on host Play and in tests).
 * Stock DOOM resolves Timeline track targets at map spawn before players exist, leaving entity.spawnId = 0x1FFFFFE
 * and entity.ptr = NULL. These helpers extract dynamic player track indices from a Timeline entityDef's decl text
 * and populate unresolved track slots with live player spawnIds right before idComponentTimeLine::Update runs. */
#define SH_TL_MAX_DYNAMIC_TRACKS 64
#define SH_TL_SPAWN_ID_NONE      0x1FFFFFEu

/* Returns 0..7 for "player1".."player8" (ASCII case-insensitive exact match), else -1. */
int sh_tl_parse_player_target(const char *name);

/* Parse `componentTimeLine -> entityEvents -> item[k] -> entity` from DOOM decl text or JSON.
 * Fills out_player_idx[0..max_tracks-1] with 0..7 or -1. Returns the count of dynamic player tracks found. */
int sh_tl_extract_dynamic_tracks(const char *decl_text, size_t len, int *out_player_idx, int max_tracks);

typedef struct sh_tl_player_resolver {
    void *ctx;
    uint32_t (*player_spawn_id)(void *ctx, int player_idx); /* 0..7 -> live spawnId or SH_TL_SPAWN_ID_NONE */
} sh_tl_player_resolver;

/* Resolve any unresolved (ptr == NULL) dynamic player track in `tl_comp` (`idComponentTimeLine*`).
 * Writes spawnId + serializedSpawnId so idComponentTimeLine::Update's own managed-pointer path binds the live
 * idPlayer cleanly. Returns how many tracks were newly bound. */
int sh_tl_resolve_dynamic_targets(void *tl_comp, const int *track_player_idx, int ntracks,
                                  const sh_tl_player_resolver *resolver);

#endif
