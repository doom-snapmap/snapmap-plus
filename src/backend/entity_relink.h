/* entity_relink.h -- an editor entity reads its definition again after a level purge frees a resource it points
 * at.
 *
 * An editor entity (idSnapEntityEdit) reads its definition only when it is built or edited
 * (GridRefreshEntityFromDef, VK 0x11A3750 / GL 0x11A2980) and keeps what it found as raw pointers: the custom
 * material at +0x1e0, the decal and laser materials, the sound and property declarations, the render parms. The
 * engine frees every resource of a purged level (VK 0x1572100 / GL 0x1573290, level mask 1 at every level load
 * and unload, so on the way into Play and on the way back) and the entities are not told. SnapMap's own content
 * is level 4 and never purged; a campaign material named inline by a definition is level 1, so after Play the
 * entity pointed at freed memory and the rebuilt render world drew it with whatever was allocated there since.
 *
 * The open map is not the only holder. Every undo and redo step is a snapshot of the map (an idSnapMapEdit in the
 * list at *(editor+0x10)) that shares each entity block with the map until an edit copies the block, and an undo
 * assigns the snapshot's blocks back into the map. A block only history holds goes stale the same way and comes
 * back with the first Ctrl+Z after Play.
 *
 * The purge is detoured: before it runs, every block of the map and of every snapshot whose idSnapEntityEdit or
 * render-parm list holds the address of a resource the purge is about to free is noted. Editor activation
 * (idSnapEditorLocal::OnActivate, VK 0x1185B40 / GL 0x1184CA0) is detoured: before the editor rebuilds its
 * render world, each noted block the editor still holds reads its definition again, in place, which finds the
 * resources by name as placing the entity did. No resource changes level and nothing outlives the map. A model
 * is held by name, so the rebuilt render world finds it again by itself; the clipboard holds definitions, not
 * blocks.
 *
 * Layout read (13954591, both renderers): the resource lists as modserve.h describes them (the head's address,
 * each list's next at +0x18, entries at +0x20, count at +0x28, a resource's level at +0x28); an entity block's
 * idSnapEntityEdit at +8, 0x6f0 bytes, its definition row first, with the custom material at +0x1e0 and the
 * render-parm list at +0x608 (count, int, at +0x610; 0x28 bytes a parm, its declaration first). See
 * entity_relink_rule.c (the walk and the bookkeeping) and entity_relink.c (the detours). */
#ifndef SNAPMAP_PLUS_ENTITY_RELINK_H
#define SNAPMAP_PLUS_ENTITY_RELINK_H

#include <stddef.h>
#include <stdint.h>

#define SH_RELINK_EDIT_OFF              0x8
#define SH_RELINK_EDIT_BYTES            0x6f0
#define SH_RELINK_CUSTOM_MATERIAL_OFF   0x1e0
#define SH_RELINK_PARMS_OFF             0x608
#define SH_RELINK_PARMS_COUNT_OFF       0x610
#define SH_RELINK_PARM_STRIDE           0x28
#define SH_RELINK_PARM_CAP              256

/* The addresses a purge is about to free. Add them in any order, seal once, then ask. */
typedef struct sh_relink_set {
    uintptr_t *at;
    size_t n, cap;
    int sealed;
} sh_relink_set;

/* 1 when added; 0 for a NULL address, a sealed set or no memory (the set is unchanged). */
int sh_relink_set_add(sh_relink_set *set, uintptr_t address);
void sh_relink_set_seal(sh_relink_set *set);
/* 1 when the sealed set holds address. */
int sh_relink_set_has(const sh_relink_set *set, uintptr_t address);
void sh_relink_set_free(sh_relink_set *set);

/* Adds every resource whose level has a bit of mask and seals the set. head_slot is the address of the first
 * list's pointer; lock_slot, when not NULL, is the address of the pointer to the CRITICAL_SECTION the engine
 * takes around every list change, held for the walk. Returns 1 when the lists were walked to the end; a fault,
 * a list chain past its bound or no memory returns 0 with what was read. */
int sh_relink_collect(const void *head_slot, void *lock_slot, unsigned mask, sh_relink_set *set);

/* 1 when any aligned 8-byte word of block[0..bytes) is an address of the sealed set. A word that only happens
 * to equal one is counted too: the cost is one entity reading its definition for nothing. */
int sh_relink_block_holds(const sh_relink_set *set, const void *block, size_t bytes);

/* 1 when the entity block's idSnapEntityEdit or its render-parm list holds an address of the set. *custom_freed
 * is 1 when its custom material is one of them. An unreadable block or one with no definition row is 0. */
int sh_relink_entity_holds(const sh_relink_set *set, const void *block, int *custom_freed);

/* The entity blocks the editor holds: the open map's table and every undo and redo snapshot's (an address set,
 * so a block several tables share is one entry). Adds the non-NULL entries of one table, an array of block
 * pointers indexed by entity id; seal the set once every table is in. Returns the entries added; an unreadable
 * table or one past SH_RELINK_TABLE_CAP adds none. */
#define SH_RELINK_TABLE_CAP 1000000u
unsigned sh_relink_blocks_add(sh_relink_set *blocks, void *const *table, uint32_t count);

/* The blocks that must read their definitions again. */
typedef struct sh_relink_row {
    uintptr_t block;
    int custom_freed;     /* its custom material was one of the freed resources */
} sh_relink_row;

typedef struct sh_relink_pending {
    sh_relink_row *row;
    size_t n, cap;
} sh_relink_pending;

/* Notes a block. One noted again keeps one row, and custom_freed stays set once set. 1 when noted, 0 for no
 * memory. */
int sh_relink_pending_note(sh_relink_pending *pending, uintptr_t block, int custom_freed);
/* Notes every block of the sealed `blocks` that holds an address of the sealed `freed`. Returns how many. */
unsigned sh_relink_note_blocks(sh_relink_pending *pending, const sh_relink_set *freed, const sh_relink_set *blocks);
/* Calls relink(block, custom_freed, context) for every row the sealed `blocks` (what the editor holds now) still
 * has, then forgets every row: a block no table holds went with its entity, its snapshot or its map. blocks may
 * be NULL: no map. Returns the calls made; *gone, when not NULL, counts the rows dropped. */
typedef void (*sh_relink_fn)(void *block, int custom_freed, void *context);
unsigned sh_relink_drain(sh_relink_pending *pending, const sh_relink_set *blocks, sh_relink_fn relink,
                         void *context, unsigned *gone);
void sh_relink_pending_clear(sh_relink_pending *pending);
void sh_relink_pending_free(sh_relink_pending *pending);

/* The signature table (entity_relink_sigs.c), declared where signatures.h is included first. */
#ifdef BACKEND_SIGNATURES_H
extern const sig_entry SH_ENTITY_RELINK_SIGNATURES[];   /* NULL-terminated: the purge, then OnActivate */
#endif

#define SH_RELINK_PURGE_STOLEN     15   /* push rdi; sub rsp,40h; mov qword [rsp+20h],-2 */
#define SH_RELINK_ACTIVATE_STOLEN  19   /* mov rax,rsp; push rbp, r12, r13, r14, r15; lea rbp,[rax-0F8h] */

/* Detours the purge and editor activation (both renderers). Returns 1 when entity blocks follow a purge. */
int sh_entity_relink_install(const uint8_t *module_base);

#endif /* SNAPMAP_PLUS_ENTITY_RELINK_H */
