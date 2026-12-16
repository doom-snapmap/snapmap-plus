/* modregistry.h -- derived edits applied per map: the game's text with every declared bundle's recorded edits applied
 * in row order, served as a synthetic file at the game's name, plus the encounter conductor's spawn-type bits. */
#ifndef SNAPMAP_PLUS_MODREGISTRY_H
#define SNAPMAP_PLUS_MODREGISTRY_H

#include <stddef.h>
#include "modbundle.h"

/* A mod that edits a game file carries the edited copy at the game's name; the builder records the structural diff in
 * the product block's "edits" (decl_tree.h) and the copy is never served. The serving index (modserve.c,
 * ms_scope_compute) collects every game file a serving bundle edits for the current listing; identical operations
 * merge, additions union, and a field or keyed entry two bundles set differently is the map's choice (the manifest's
 * "choices", slot "<type>/<decl name>/<path>") else the first in row order, with one line. */

/* The conductor: each aiTypeList item a bundle adds whose aiType holds a number that is not a stock SPAWN_AI_TYPE_*
 * bit is a ported demon and gets its own spawn type per map (the lowest free of 1 << 19 .. 1 << 29, in row order, then
 * encounter decl name). That number is served as the assigned type wherever the bundle wrote it (its encounters,
 * scores and game-file edits); the stock flags beside it say which demon it stands in for, are never served and feed
 * the kill score (sh_modserve_spawn_type_standin). A further demon past the free types shares the type of the first
 * one standing in for the same stock demon. Its single encounter still selects its own actor. */
#define SH_MR_BIT_FIRST 19   /* above SPAWN_AI_TYPE_ZOMBIE_UNWILLING, 1 << 18 */
#define SH_MR_BIT_LAST  29   /* below SPAWN_AI_TYPE_ANY, 1 << 30 */

/* Custom weapon family IDs in snapWeaponFamily_t (ENUM_BITFIELD): bits 0..15 are stock WEAPON_FAMILY_*
 * (WEAPON_FAMILY_COMBAT_SHOTGUN 1 << 0 .. WEAPON_FAMILY_CHAINSAW 1 << 15).
 * Bit 30 (SH_MR_WPN_EXT_TAG) tags extended 14-bit custom family IDs in bits 16..29 (id = 1..16383):
 * values 0x40010000 (1073807360) .. 0x7FFF0000 (2147418112) <= INT_MAX parse natively via engine atoi(),
 * keep bits 0..15 zero for stock isolation, and match natively by exact == in Play. */
#define SH_MR_WPN_BIT_FIRST 16
#define SH_MR_WPN_BIT_LAST  30
#define SH_MR_WPN_EXT_TAG   0x40000000u
/* A mixed editor filter names a set in the current registry. Stock bits occupy the low 16. */
#define SH_MR_WPN_FILTER_TAG 0x20000000u
#define SH_MR_WPN_IS_FILTER(v) (((unsigned)(v) & 0xe0000000u) == SH_MR_WPN_FILTER_TAG)
#define SH_MR_WPN_EXT_MIN   1u
#define SH_MR_WPN_EXT_MAX   16383u
#define SH_MR_WPN_EXT_VALUE(id) (SH_MR_WPN_EXT_TAG | ((unsigned)(id) << 16))
#define SH_MR_WPN_IS_EXT(v) (((unsigned)(v) & SH_MR_WPN_EXT_TAG) != 0u && (unsigned)(v) != 0xFFFFFFFFu)

/* The editor's weapon pickers grown from admitted weapon mods: Give/Take Weapon (inventoryDecl) and
 * Weapon Spawner (spawnerPair). */
#define SH_MR_WEAPON_INSPECTOR         "generated/decls/snappropertyinspector_inventorydecl/weapon_inspector.decl"
#define SH_MR_WEAPON_SPAWNER_INSPECTOR "generated/decls/snappropertyinspector_spawnerpair/weapon_spawner_inspector.decl"

/* The 12 SnapMap universal ammo pickup tables (propUniversalAmmo) composed from active weapon mods' custom ammo decls. */
#define SH_MR_UNIVERSAL_AMMO_COUNT 12
extern const char *const SH_MR_UNIVERSAL_AMMO_TABLES[SH_MR_UNIVERSAL_AMMO_COUNT];

/* Generic ammo pool categories inferred from clipType / ammo decl metadata. */
#define SH_MR_AMMO_POOL_OTHER  0
#define SH_MR_AMMO_POOL_SHELL  1
#define SH_MR_AMMO_POOL_BULLET 2
#define SH_MR_AMMO_POOL_CELL   3
#define SH_MR_AMMO_POOL_ROCKET 4
#define SH_MR_AMMO_POOL_FUEL   5
#define SH_MR_AMMO_POOL_BFG    6

typedef struct sh_mr_ammo_item {
    const char *ammo_type;   /* exact ammo decl name */
    int         count;       /* > 0 writes count = <N>; */
    int         bonus_count; /* > 0 writes bonusCount = <B>; */
} sh_mr_ammo_item;

/* sh_mr_decl.score (decl kind): */
#define SH_MR_DECL_ENCOUNTER   0
#define SH_MR_DECL_SCORE       1
#define SH_MR_DECL_WEAPON      2
#define SH_MR_DECL_WEAPON_INSP 3
#define SH_MR_DECL_AMMO        4
#define SH_MR_DECL_SPAWN_INSP  5

/* In an installed mod, a snapPropertyInspector_Enum named
 * mods/<salt>/spawn_behaviors/melee or mods/<salt>/spawn_behaviors/ranged
 * contributes its edit/localizedEnumStrings to the matching editor list.
 * enumString identifies a choice. Existing entries always keep their index. */
#define SH_MR_SPAWN_MELEE "generated/decls/snappropertyinspector_enum/snap_ai_spawn_behavior_enum_inspector_melee.decl"
#define SH_MR_SPAWN_RANGED "generated/decls/snappropertyinspector_enum/snap_ai_spawn_behavior_enum_inspector_ranged.decl"
const char *sh_modregistry_spawn_picker(const char *name);

#define SH_MR_CLASH_SOURCES 8

/* The AI Filter's "Include AI" flag picker (snappropertyinspector_bitflag): with `grown` given (the editor) it offers
 * every ported demon the map gives a type, as the spawnAIType_t member of its bit (sh_modregistry_flag_name: one
 * member per free bit added to the game's enum, typeinfo.c), labelled with its encounter's strings. The widget offers,
 * reads and writes only members of the enum by name (13954591, both renderers): a value naming no member gets no
 * checkbox, a saved word naming none is ignored, and a bit with no member is not written. */
#define SH_MR_FLAG_PICKER "generated/decls/snappropertyinspector_bitflag/spawnaitypebitflaginspector.decl"
/* A pinned type's choice slot: SH_MR_PIN "<bit>/<encounter decl name>", the mod's salt its key. */
#define SH_MR_PIN "spawnAIType_t/"
/* The spawnAIType_t member the product adds for a free bit, "SPAWN_AI_TYPE_MOD_<bit>" (19 .. 29), in buf. Returns
 * buf, or NULL when `bit` is not one of the free bits. */
const char *sh_modregistry_flag_name(unsigned bit, char *buf, size_t cap);

/* The editor's encounter pickers an installed mod's single-demon encounters grow, after the game's: the Single Demon
 * Encounter, the Encounter List and the Miniboss event's boss list (snappropertyinspector_whitelistencounterdecl[list]).
 * A grown list never declares a mod (modserve.c). */
#define SH_MR_GROWN_LIST_COUNT 3
extern const char *const SH_MR_GROWN_LISTS[SH_MR_GROWN_LIST_COUNT];

/* ------------------------------------------------------------ generation */

/* One snapAiEncounter or snapAiScore decl a source serves. */
typedef struct sh_mr_decl {
    const char *name;          /* its decl name */
    const char *text;
    size_t len;
    int score;                 /* SH_MR_DECL_* */
    int id;                    /* the caller's file id, echoed in sh_mr_rewrite */
} sh_mr_decl;

/* One bundle that serves for the listing, in serving order. */
typedef struct sh_mr_source {
    const char *key;           /* its salt */
    const char *who;           /* the mod's name, for lines */
    const char *edits;         /* its product block's "edits" (JSON array), or NULL */
    size_t edits_len;
    const sh_mr_decl *decls;   /* its encounters, scores, weapons and ammo decls */
    int ndecls;
    int editor_only;           /* 1 for undeclared editor-time bundles (family/picker preview only, not Play ammo) */
    /* With rule_filter 1, an operation of rule scope applies only when `rules` (one root a line) turns its rule on
     * (decl_tree.h sh_dt_source). */
    int rule_filter;
    const char *rules;
    int (*entity_unavailable)(void *context, const char *name);
    void (*single_actor)(void *context, int encounter, const char *actor);
    void *context;
    const char **absent;       /* entityDefs outside this local view, as in a composition */
    size_t absent_count;
} sh_mr_source;

/* One game file the sources edit, with the game's text (NULL when it cannot
 * be read: the game's own file then serves, with one line). */
typedef struct sh_mr_target { const char *request; const char *text; size_t len; } sh_mr_target;

typedef struct sh_mr_choice { const char *slot, *key; } sh_mr_choice;

typedef struct sh_mr_entry {
    int source;
    unsigned authored, bit;
    unsigned standin;          /* the stock spawn-type bits the item names beside its number, 0 for none */
    int shared;                /* 1 when no free type is left and it serves another entry's bit */
    int pinned;                /* 1 when the map's pin gave it its bit */
    char *def;                 /* malloc'd */
    char *encounter;           /* malloc'd, NULL for none */
} sh_mr_entry;

typedef struct sh_mr_single { int file; const char *actor; } sh_mr_single;
typedef struct sh_mr_rewrite { int id; char *text; size_t len; } sh_mr_rewrite;

/* A slot two or more sources set to different values. */
typedef struct sh_mr_clash {
    char *slot;                /* malloc'd */
    int target;                /* the sh_mr_target it is in */
    int sources[SH_MR_CLASH_SOURCES];
    int n;
    int serving, by_choice;
} sh_mr_clash;

typedef struct sh_mr_weapon {
    const char *weapon;        /* weapon decl name (validInventoryItems) */
    const char *display_name;  /* display name or #str_ tag */
    const char *description;   /* description or #str_ tag (may be NULL or "") */
    const char *entity_static; /* static pickup entityDef (may be NULL or "") */
    const char *entity_pinata; /* pinata drop entityDef (NULL/"" falls back to entity_static) */
} sh_mr_weapon;

typedef struct sh_mr_weapon_family {
    int      source;
    char    *authored;         /* malloc'd authored custom family key or decimal number */
    unsigned bit;              /* assigned extended ID SH_MR_WPN_EXT_VALUE(1..16383) */
    int      shared;           /* 1 when >16383 custom families forced ID sharing */
} sh_mr_weapon_family;

typedef struct sh_mr_weapon_filter {
    unsigned stock;
    unsigned *families;
    int count;
} sh_mr_weapon_filter;

int sh_mr_weapon_filter_contains(const sh_mr_weapon_filter *filter, unsigned family);
/* When the declaration leaves snapWeaponFamily to its parent or constructor,
 * return that parent name (empty for the constructor). The caller frees it. */
char *sh_mr_weapon_family_parent(const char *text, size_t len);

typedef struct sh_mr_result {
    char **text;               /* per target: malloc'd generated text, or NULL (the game's file serves) */
    size_t *len;
    unsigned char **used;      /* per target: per source, 1 when its edits changed the text */
    int ntargets, nsources;
    int body_clips, body_aliases;   /* the player body's totals when it is generated */
    sh_mr_entry *entries; int nentries;
    sh_mr_weapon_family *weapon_families; int nweapon_families;
    sh_mr_weapon_filter *weapon_filters; int nweapon_filters;
    sh_mr_rewrite *rewrites; int nrewrites;
    sh_mr_single *singles; int nsingles;  /* exact actors of single encounters sharing a class */
    sh_mr_clash *clashes; int nclashes;
    char **lines; int nlines;  /* what is generated and every clash, one line each */
} sh_mr_result;

/* Generate every target from `n` sources; a target in SH_MR_GROWN_LISTS also offers `grown[0..ngrown)` (encounter
 * decl names), and with `grown` given (the editor) SH_MR_FLAG_PICKER offers every entry's type. `choices` carry the
 * map's pins (SH_MR_PIN). Returns 1 (0 out of memory). */
int  sh_modregistry_generate(const sh_mr_source *src, int n, const sh_mr_target *targets, int ntargets,
                             const sh_mr_choice *choices, int nchoices, const char *const *grown, int ngrown,
                             sh_mr_result *out);
/* Same as sh_modregistry_generate, plus `grown_weapons[0..ngrown_weapons)` to grow SH_MR_WEAPON_INSPECTOR and
 * SH_MR_WEAPON_SPAWNER_INSPECTOR, and dynamic snapWeaponFamily bit allocation across weapon & weapon-inspector decls. */
int  sh_modregistry_generate_ex(const sh_mr_source *src, int n, const sh_mr_target *targets, int ntargets,
                                const sh_mr_choice *choices, int nchoices, const char *const *grown, int ngrown,
                                const sh_mr_weapon *grown_weapons, int ngrown_weapons, sh_mr_result *out);
void sh_modregistry_result_free(sh_mr_result *r);

/* The clip blocks of a player body text: each `anim "<clip>" {` block directly
 * inside its top-level `events` block. An alias row's `anim` reference, on
 * one line or several, is not one. Pure. */
int  sh_modregistry_body_clips(const char *text, size_t len);

/* ------------------------------------------------------------ text ------ */

/* The items of an aiTypeList: fn(aiType, entityDef) per item, in order.
 * Returns the count, -1 when the text has no aiTypeList. */
int  sh_modregistry_conductor_rows(const char *text, size_t len,
                                   void (*fn)(void *context, const char *ai_type, const char *entity_def),
                                   void *context);
/* `text` with every number `from[i]` inside a memberType or aiType string
 * value written as `to[i]`. Malloc'd; NULL when nothing changed. */
char *sh_modregistry_rewrite_bits(const char *text, size_t len, const unsigned *from, const unsigned *to, int n,
                                  size_t *out_len);
/* 1 when `value` is one of the game's SPAWN_AI_TYPE_* bits (1 .. 1 << 18, 1 << 30). */
int  sh_modregistry_stock_bit(unsigned value);
/* The value of a SPAWN_AI_TYPE_* flag name (`n` characters, any case), with 1;
 * 0 for another word. Values of the game's spawnAIType_t (13954591). */
int  sh_modregistry_spawn_flag(const char *word, size_t n, unsigned *bit);
/* A spawn-type value (a memberType or aiType string without its quotes, `n` characters): *own the first number that
 * is not a stock bit (0 for none), *standin the stock bits its other words name. Returns 1 when it holds such a
 * number. */
int  sh_modregistry_type_words(const char *value, size_t n, unsigned *own, unsigned *standin);
/* An edits JSON array (decl_tree.h) with every number `from[i]` inside the memberType or aiType value of an
 * operation's statement written as `to[i]` (the statements are JSON strings: their quotes read \"). Malloc'd; NULL
 * when nothing changed. */
char *sh_modregistry_rewrite_edits(const char *edits, size_t len, const unsigned *from, const unsigned *to, int n,
                                   size_t *out_len);
/* `text` with `names[0..n)` added to the list block `list` directly inside its `edit` block (`item[i] = "name";`, num
 * raised), each name the list does not already hold (any case). Malloc'd; NULL when nothing was added or the text has
 * no such list. */
char *sh_modregistry_append_list(const char *text, size_t len, const char *list, const char *const *names, int n,
                                 size_t *out_len);
/* One value of a bitflag inspector: its enum member's name and its two string ids ("" or NULL leaves one out). */
typedef struct sh_mr_flag { const char *value, *label, *description; } sh_mr_flag;
/* `text` with `flags[0..n)` added to the `values` list directly inside its `edit` block (`item[i] = { enumValue = ...;
 * label = ...; description = ...; }`, num raised), each value the list does not already hold. Malloc'd; NULL when
 * nothing was added or the text has no such list. */
char *sh_modregistry_append_flags(const char *text, size_t len, const sh_mr_flag *flags, int n, size_t *out_len);
/* The string of `key` (a scalar `key = "..."`) anywhere in a decl text, in
 * buf without its quotes; 0 when the text sets none. */
int  sh_modregistry_decl_string(const char *text, size_t len, const char *key, char *buf, size_t cap);
/* The encounter a Toybox placeable spawns: an entityDef text of class idPlaceableSnapAIEncounter, its
 * encounterToSpawn in buf. 0 for any other entityDef (the editor's pickers grow with these encounters only). */
int  sh_modregistry_placeable_encounter(const char *text, size_t len, char *buf, size_t cap);
/* 1 when `word[0..n)` is a stock snapWeaponFamily_t name (WEAPON_FAMILY_*), "-1", or a decimal number < 65536;
 * 0 when it is a custom weapon family bit (>= 65536) or custom family key. */
int  sh_modregistry_weapon_family_stock(const char *word, size_t n);
/* `text` with every custom weapon family token `from[i]` inside a snapWeaponFamily or weaponFamily field
 * rewritten to decimal `to[i]` (quoted). Malloc'd; NULL when nothing changed. */
char *sh_modregistry_rewrite_weapon_families(const char *text, size_t len, const char *const *from,
                                             const unsigned *to, int n, size_t *out_len);
/* `text` (weapon_inspector.decl) with `weapons[0..n)` appended in parallel to validInventoryItems, displayNames
 * and descriptionList (deduplicated against validInventoryItems). Malloc'd; NULL when nothing was added. */
char *sh_modregistry_append_weapons(const char *text, size_t len, const sh_mr_weapon *weapons, int n,
                                    size_t *out_len);
/* `text` (weapon_spawner_inspector.decl) with `weapons[0..n)` appended to validSpawnables (deduplicated by
 * entityStatic; empty entityPinata falls back to entityStatic). Malloc'd; NULL when nothing was added. */
char *sh_modregistry_append_weapon_spawners(const char *text, size_t len, const sh_mr_weapon *weapons, int n,
                                            size_t *out_len);
/* Infer generic SH_MR_AMMO_POOL_* category from a clipType, sharedAmmoPoolDecl, ammoType, or stock parent hint. */
int   sh_modregistry_ammo_pool_from_hint(const char *hint);
/* `text` (propUniversalAmmo decl) with `items[0..n)` appended to edit/ammoItems (deduplicated by exact ammoType;
 * inserts or raises `num`). Malloc'd; NULL when nothing was added. */
char *sh_modregistry_append_universal_ammo(const char *text, size_t len, const sh_mr_ammo_item *items, int n,
                                           size_t *out_len);

/* ------------------------------------------------------------ choices --- */

/* The slot kinds a map chooses in beside a decl field's "<type>/<decl name>/<path>": a DOOM file two of the map's
 * mods replace with other bytes, SH_MR_SLOT_BINARY "<request path>"; a cvar two of them ask at other values,
 * SH_MR_SLOT_CVAR "<cvar>"; a hook only one handler answers, SH_MR_SLOT_HOOK "<hook>". The key is the chosen mod's
 * salt, and without a choice the first of the map's rows decides each (modserve.c ms_scope_compute and
 * ms_req_conflicts; script_runtime.c sh_script_hook_dispatch). */
#define SH_MR_SLOT_BINARY "binary/"
#define SH_MR_SLOT_CVAR   "cvar/"
#define SH_MR_SLOT_HOOK   "hook/"

/* 1 when `slot` reads as "<type>/<decl name>/<path>" (at least three '/'-separated parts of any length) or as one
 * of the slot kinds above with a name after it: printable, no blank, quote or backslash. */
int  sh_modregistry_slot_valid(const char *slot);
/* The open map's choice for a slot (key NULL or "" removes it), recorded in the map's manifest and given to the
 * serving index, which recomputes the map's generated files. Returns the bundles whose serving changed (>= 0), or -1
 * when the slot or key is not valid; the caller applies a change as after any scope change (modui's scope apply). */
int  sh_modregistry_choices_set(const char *slot, const char *key);
/* 1 with the key chosen for `slot`, 0 when the map has no choice for it. */
int  sh_modregistry_choices_get(const char *slot, char *key, size_t cap);
/* The console verb `sh_mods choose "<game file>/<path>" "<mod name>"` (an empty name clears): the mod is one the open
 * map uses, named by its name, its folder or its salt (sh_modserve_listed_mod). One console line in *out (malloc'd);
 * returns as sh_modregistry_choices_set. */
int  sh_modregistry_choose_command(const char *slot, const char *mod, char **out);

#endif /* SNAPMAP_PLUS_MODREGISTRY_H */
