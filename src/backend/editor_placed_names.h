#pragma once
#include <stdint.h>
#include "modscope.h"

/* idSnapMapEdit and its placed records, build 13954591 on both renderers. */
#define ED_LIVE_MAP_OFF        0x204c8      /* editor+0x204c8 -> live idSnapMapEdit * */
#define ARR_ENT_ARRAY_OFF      0x6a0        /* arrObj+0x6a0 -> entity-ptr array (8-byte entries) */
#define ARR_ENT_COUNT_OFF      0x6a8        /* arrObj+0x6a8 -> entity count (u32) */
#define LM_MODTABLE_OFF        0x750        /* loaded-map+0x750 -> module table (stride 0x98) */
#define MOD_STRIDE             0x98         /* module-table entry stride */
#define MOD_NAME_OFF           0x48         /* module entry+0x48 -> module name char* */
#define LM_INSTANCES_CNT_OFF   0x758        /* loaded-map+0x758 -> instances(modules) COUNT (== the no-module sentinel) */
#define LM_ENTINST_ARR_OFF     0x6f0        /* loaded-map+0x6f0 -> int32_t module/bucket index per entity (-1 unassigned) */
#define LM_ENTINST_CNT_OFF     0x6f8        /* loaded-map+0x6f8 -> per-entity bucket array count (u32) */
#define ENT_VALID_OFF          0x8          /* entity[id]+8 -> const idDeclSnapEditorEntity * (NULL on empty sentinel) */
#define ENT_SERIALIZED_FIRST   56u          /* slots 0..55 (0x1c0/8) are global filters stripped before SerializeToJson */
#define SEDEF_AUTO_OFF         0x3c8        /* idDeclSnapEditorEntity::moduleAutomation (snapModuleAutomation_t) */
#define SNAP_MODULE_AUTO_VIEW  3            /* module-baked view decoration stripped before SerializeToJson */
#define ENT_DEFSUB_OFF         0x158        /* entity[id]+0x158 -> def sub-object */
#define DECL_BLOB_B_OFF        0x38         /* Resolved source text pointer. */
#define DEFSUB_INHERIT_OFF      0x58       /* Interned inherit pointer slot. */
#define ENT_COUNT_CAP         1000000u      /* sanity cap on the entity array count */

const char *sh_editor_module_name(const uint8_t *records, int index);
const char *sh_editor_module_decl_name(const uint8_t *records, int index);
/* First mod tile in a live-only entity slot. Never add a preview to the map's listing. */
int sh_editor_preview_root(const uint8_t *editor, char *out, size_t cap);
/* Emit the placed entities and modules from the last committed edit. A failed read leaves the existing scope in force. */
int sh_editor_placed_names(const uint8_t *editor, sh_modscope_name_fn emit, void *context);
/* Emit the names of what only the undo and redo history holds: the modules and entities of every snapshot but the
 * committed one, an entity the committed map still holds left out. One keystroke brings any of them back into the
 * map, and a purge in between (Play and back) has them read their definitions again, so what they name stays
 * declared with the map. Returns the entities read, or -1 when the history cannot be read (names emitted before
 * the failure stand). */
int sh_editor_history_names(const uint8_t *editor, sh_modscope_name_fn emit, void *context);
