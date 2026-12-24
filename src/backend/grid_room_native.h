#ifndef SH_GRID_ROOM_NATIVE_H
#define SH_GRID_ROOM_NATIVE_H
#include "grid_room.h"
#include "grid_room_asset.h"
#include "signatures.h"
#include "grid_room_areas.h"
#include <stdint.h>

/* Binds the private module lookup on a quiescent boot thread; runtime creation happens only on the engine thread,
 * through the native module loader. */
int sh_grid_native_install(const sig_result *results,size_t count,const uint8_t *base);
/* The byte checks the install runs on GridReconnectPortals and GridReapplyEntityTree, callable on their own: the
 * environment-bounds cvar address (NULL when the +0x8f load is not there), and the re-apply routine's destroy and
 * free callees (1 when its call shape and its two leading callees match entity_tree and apply_tree). */
const float *sh_grid_native_decode_environment_bounds(const void *reconnect);
int sh_grid_native_decode_reapply(const void *reapply,const void *entity_tree,const void *apply_tree,
                                  void **destroy,void **release);
/* Bundle modules. `served(request, module)` answers 1 when an installed mod bundle serves `request` (module 1: as a
 * snapModule decl). A module the stock palette cannot answer and the bundle serves is loaded into its own private
 * palette, as a Grid Room variant is. */
typedef int (*sh_grid_module_served_fn)(const char *request,int module);
void sh_grid_native_set_module_source(sh_grid_module_served_fn served);
/* Module stand-ins (grid_room_asset.h): a module the content cache stands in for is built by the Grid Room route
 * under its own name, as the room of its recorded size with the cache's decl and catalog and every derived file the
 * room's (log line "GRID: independent native module variant loaded"). Also binds the asset layer. */
void sh_grid_native_set_standins(sh_grid_standin_fn standin);
/* Whether the open editor can build the module `name` names: 1 for a record of the editor module palette (found by
 * exact name), a Grid Room size this adapter makes, a module a mod serves or one already in a private palette; 0
 * when none applies; -1 with no editor palette. Engine thread. */
int sh_grid_native_module_known(const char *name);
/* Resolves the 0x98-byte module palette template record for `name` (stock palette, Grid Room variant
 * or served bundle module), or NULL when unknown or no editor palette is open. Engine thread. */
void *sh_grid_native_find_module(const char *name);
/* "maps/modules/<path>.decl" -> "<path>" (the snapModuleInfo name). 1 ok. */
void sh_grid_native_set_validator(int (*validate)(const void *,const void *));
void sh_grid_native_set_keeper(int (*keep)(void *resource));
void sh_grid_native_set_revision(int (*revision)(const char *,char *));
void sh_grid_native_set_refresh(int (*refresh)(const char *,void *,void *,void *));
void sh_grid_native_stock(void *palette,unsigned char *records,int count);
unsigned sh_grid_private_count(void);
void *sh_grid_private_at(unsigned index);
int sh_grid_module_logical(const char *name,char *out,size_t cap);
int sh_grid_native_read(void *edit_data,int instance,sh_grid_size *size);
int sh_grid_native_apply(void *edit_data,int instance,const sh_grid_size *size);
void *sh_grid_native_wrapper(const sh_grid_size *size);
/* The sentence most recently logged by an edit: applied, unchanged, limited or refused. */
const char *sh_grid_native_last_message(void);
/* Where a refused or limited room size edit is told (iface_engine.c binds the editor toast). */
void sh_grid_native_set_toast(void (*toast)(const char *title,const char *text));
/* Console entry (sh_gridsize). instance<0 selects the Blueprint selection, else the module whose properties are open;
 * requested NULL only reads the size. */
int sh_grid_native_selected(int instance,const float *requested,sh_grid_size *out,int *resolved);
/* Prints the stock modern room's and every cached variant's module entity templates (the entities a loaded room
 * receives), one line each. */
int sh_grid_native_templates(void (*print)(const char *line));
/* world_area_cell.c reports whether Play's world-area cell size follows the map; while it does, resizes are not
 * limited by the 8192 render area limit unless no cell size fits. */
void sh_grid_native_set_adaptive_cells(int live);
/* Counts a map's placed modules (map object: records at +0x750, count +0x758) and chooses Play's world-area cell
 * size. Engine thread; 0 if not countable. */
int sh_grid_native_render_cell(void *map,sh_render_cell_choice *out);
/* The map open in the editor, or NULL. */
void *sh_grid_native_editor_map(void);
/* The current editor map's module-instance index of a 0x98-byte record, or -1. */
int sh_grid_native_record_instance(const void *record);
/* Rebuilds the editor's placement surfaces in a process-heap scope. Engine thread. 1 rebuilt, 0 none built yet,
 * -1 refused. */
int sh_grid_native_refresh_placement(void);
#endif
