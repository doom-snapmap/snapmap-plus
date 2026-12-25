/* Engine reflection, decl commits, prefab staging, and command-drain routing.
 * Callers edit serialized text; this module owns engine objects and lifetimes. */
#ifndef B2_APPLY_ENGINE_H
#define B2_APPLY_ENGINE_H

#define SH_APPLY_DRAIN_COMMAND "clone_bss_apply"

#include <stdint.h>
#include "signatures.h"
#include "snapmap_plus_iface.h"
#include "nav_regions.h"
#include "prefab_grab.h"

/* Resolve dependencies once after signatures and typeinfo bind. cmdsys may be
 * null, disabling deferred transport. Return 1 for a complete binding; each
 * slot checks its own dependencies when installation is partial. */
int sh_apply_engine_install(const sig_result *results, size_t n, const uint8_t *module_base, void *cmdsys);

/* The Prefabs tab's view of Load / Place (sh_prefab_watch): seq counts decided pastes, result is the last
 * one's SH_PREFAB_PLACE_* and reason says why it is only staged. Returns 1 while a queued paste is held in
 * the 3D view (EntityMode grab), 2 while still queued, 0 otherwise. Any thread; guarded reads. */
int sh_apply_engine_place_watch(int *seq, int *result, const char **reason);

/* Worker only. Capture the current map's names on main and prepare any
 * additional stock composition before requesting the native paste. */
int sh_apply_prepare_asset(int context, const char *text, volatile long *cancel_flag);
int sh_apply_prepare_asset_ex(int context, const char *text, volatile long *cancel_flag,
                              char *err, size_t err_cap);

/* Maintenance after a successful native Frame, outside recovery. Unknown or
 * off-main callers do nothing. On leaving RUNNING, preserve verified persistent
 * storage or reset our matching unsafe staged-prefab slot. */
void sh_apply_prefab_poll_play(void);

/* Commit a module-qualified target reference to the source inline, despite
 * the schedule name. Called on the engine main thread by bare-target wiring. */
void ae_schedule_target_write(int source_id, int target_id);

/* Export apply slots for the single shared-interface engine binding. */
void sh_apply_engine_get_slots(sh_serialize_entity_fn *serialize_entity,
                               sh_schedule_apply_fn   *apply_edit,
                               sh_read_prefab_fn      *read_prefab,
                               sh_apply_sync_fn       *apply_sync);

/* Make an entity holder unshared before writing it: cell is the entity
 * array cell. Returns 1 when the cell holds an unshared holder, or when
 * EntityDeshare is unbound (writes then stay in place); 0 on failure. */
int sh_apply_engine_deshare(void **cell);
int sh_apply_engine_deshare_bound(void);

/* Rebuild an unowned definition record (a palette prototype) from
 * idSnapEntity JSON: source text, class and inherit. Main thread only;
 * returns 1 when committed. */
int sh_apply_engine_commit_record(void *record, const char *json);

/* The allocator header's heap class of a block start: "PROCESS (survives)",
 * "PERSIST (survives)", "MAP (dies at map teardown)", or a "?(...)" /
 * "not-a-heap-block" text when the header is not a live block's. */
const char *sh_apply_engine_block_heap_name(const void *p);

/* Export the main-thread call slot. Calls drain in sh_apply_prefab_poll_play,
 * so they time out unrun while the frame hook is missing or suppressed. */
void sh_apply_engine_get_run_on_main(sh_run_on_main_fn *run_on_main);

/* Export selection-to-prefab serialization for the shared interface. */
void sh_apply_engine_get_serialize_selection(sh_serialize_selection_fn *serialize_selection);

/* Live entity callbacks shaped for nav_regions, without a reverse link dependency. */
int sh_apply_engine_entity_count(void *ctx);
int sh_apply_engine_entity_valid(int id, void *ctx);
/* The entity's JSON into out when it fits, and its whole length either way
 * (a length of cap or more is not copied); 0 when it cannot be read. */
int sh_apply_engine_entity_json(int id, char *out, int cap, void *ctx);
/* The editor's live transform for an entity. A serialized spawnPosition is the
 * creation value, so only this sees a position the user has moved. */
int sh_apply_engine_entity_transform(int id, float origin[3], float m[3][3],
                                     float size[3], int *instance, void *ctx);

/* What the Create grab-frame guard (PrefabGrabFrame detour, armed only inside
 * serialize_selection) did on the last call: SH_PREFAB_GRAB_*. UNCHECKED when
 * the detour is not installed. */
int sh_apply_engine_prefab_grab_status(sh_prefab_grab_result *out);

/* Detour CommitEdit, the one call every undoable editor action ends in, so
 * navigation geometry is read when the map changes and at no other time. */
void sh_apply_engine_install_edit_hook(const sig_result *results, size_t n);
/* Revision of native commits, property edits and direct definition writes. Zero return means a hook is missing. */
int sh_apply_engine_edit_revision(unsigned long *revision);
void sh_apply_engine_note_edit(void);

/* Ask for the navigation view to be brought up to date. The read runs on the
 * game's own thread on the next frame, never on the caller's. */
void sh_apply_engine_nav_request_update(void);

/* One shared update lifecycle for View and the native editor menu. Completion
 * means the worker result is collected, including when preview is disabled. */
enum { SH_NAV_UPDATE_IDLE, SH_NAV_UPDATE_REQUESTED, SH_NAV_UPDATE_BUILDING,
       SH_NAV_UPDATE_READY, SH_NAV_UPDATE_FAILED };
int sh_apply_engine_nav_update_status(void);

/* An entity's decl text is replaced in place, which reaches neither CommitEdit nor GridApplyEntityTree.
 * Main thread only. */
void sh_apply_engine_nav_decl_rewritten(int id);

/* Rebuild a live entity's editor visuals (render model, customMaterial/VT,
 * renderParms, bounds, light/FX) from its current defsub. Main thread only. */
void sh_apply_engine_refresh_entity(int id);

/* Every table of entity blocks the editor holds, for a read-only walk (entity_relink.h, which holds the block
 * layout): the open map's, then one for each undo and redo snapshot (an idSnapMapEdit each, laid out as the
 * map is). A table is an array of block pointers indexed by entity id; snapshots share a block until an edit
 * copies it, so one block is usually in several tables. each() gets live 1 for the open map's table. Returns
 * the tables visited: 0 off the main thread or with no map in the editor. Both renderers. */
typedef void (*sh_entity_table_fn)(void *const *blocks, uint32_t count, int live, void *context);
int sh_apply_engine_entity_tables(sh_entity_table_fn each, void *context);
/* The entity block reads its definition again, in place, after a purge freed a resource it pointed at
 * (entity_relink.h). A block the open map holds goes through sh_apply_engine_refresh_entity, so what is drawn
 * follows; a block only history holds is read alone and is drawn when an undo or redo brings it back.
 * custom_freed: the custom material it held is gone, so the stale pointer is dropped first; the engine reads
 * only idVolume_Blocking's again, and the bounds hook writes any other class's only when the name resolves. */
void sh_apply_engine_relink_block(void *block, int custom_freed);

/* Bit 0: the view does not match the map. Bit 1: an update is owed.
 * Bit 2: the map refused every read attempt. */
int sh_apply_engine_nav_view_state(void);

/* How much the editor has cost navigation since this DLL loaded. */
void sh_apply_engine_nav_read_stats(unsigned *reads, unsigned *noticed, double *read_ms,
                                    unsigned *by_edit, unsigned *by_undo,
                                    unsigned *by_start, int *hooked);
/* A complete current edit map, including live instanceEntities ownership.
 * Main thread only. Successful output is malloc-owned by the caller. */
int sh_apply_engine_nav_snapshot(char **out, size_t *len, void *ctx);
/* The same JSON for any idSnapMapEdit, such as the one SnapMapEditToSnapBuild
 * converts for Play. Main thread only; output malloc-owned by the caller. */
int sh_apply_engine_map_json(const void *edit_map, char **out, size_t *len);
/* Navigation geometry with collision dimensions resolved by the native entity
 * declarations in that same temporary snapshot. Main thread only. */
int sh_apply_engine_nav_regions(sh_nav_map *out, void *ctx);

/* Bracket the pre-build snapshot of one SnapMapEditToSnapBuild call with the
 * idSnapMapEdit it converts. Inside the bracket sh_apply_engine_nav_regions
 * reads that object instead of the editor's map (see nav_snapshot.h). Main thread only. */
void sh_apply_engine_nav_build_begin(const void *build_map);
void sh_apply_engine_nav_build_end(void);
/* Which map the last Play's navigation is read from, for sh_navmesh. */
const char *sh_apply_engine_nav_build_source(void);

/* Time both ways of reading current editor geometry and report them. Main
 * thread, editor open; costs one whole-map read plus one read per entity. */
void sh_apply_engine_read_probe(void (*out)(const char *fmt, ...));

#endif /* B2_APPLY_ENGINE_H */
