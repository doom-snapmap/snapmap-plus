/* modserve_internal.h -- shared internal declarations for the modserve compilation units
 * (modserve.c, modserve_index.c, modserve_scope.c, modserve_plan.c). */
#ifndef SNAPMAP_PLUS_MODSERVE_INTERNAL_H
#define SNAPMAP_PLUS_MODSERVE_INTERNAL_H

#include <windows.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include "modserve.h"
#include "mod_paths.h"
#include "composition_path.h"
#include "map_cvars.h"
#include "modmanifest.h"
#include "modbundle.h"
#include "modsalt.h"
#include "modauthor.h"   /* the mod folder an author writes and the engine names it stands for */
#include "strkeys.h"
#include "modlibrary.h"
#include "modregistry.h"
#include "hands_subweb.h"
#include "decl_tree.h"
#include "editor_ids.h"
#include "editor_sheets.h"
#include "overrides_baked.h"
#include "direct_actor.h"
#include "config_json.h"
#include "mp_json.h"
#include "backend_log.h"
#include "text.h"
#include "script/api/snapmap/script_node.h"   /* a scripted mod's Script node row (ms_script_node_row) */
#include "store_lock.h"

/* The mark a game instance leaves on the mods folder it serves from:
 * "Local\snapmap-plus-served-<16 hex>", the hex that of the folder's store
 * lock. */
#define SH_SERVED_MARK_PREFIX L"Local\\snapmap-plus-served-"

#define MS_ANY_SIZE      ((size_t)-1)   /* a read or a string of any size */
#define MS_JSON_DEPTH    16u
#define MS_CONFLICT_LOGS 32
#define MS_CACHE_SLOTS   64

/* ------------------------------------------------------------------ types */

typedef struct ms_need {
    const char *type, *name;
    int file;   /* the served provider, or -1 */
    int consumer, next_consumer; /* reverse edge, linked by need index + 1 */
    int hold_rank;
    char *blocked;
} ms_need;

typedef struct ms_file {
    int bundle;
    const char *request, *disk, *blob;
    int view_file, external;              /* a pinned file, and whether its indexed path is outside the blob store */
    const char *path;                     /* its path in the mod folder, as the author names it (modauthor.h) */
    uint64_t size;
    uint64_t source_time;                 /* original payload write time at the size check */
    uint64_t vt_origin;                   /* carried only for an unchanged local texture member */
    const char *ptype, *pname, *reg;
    const char *author_text;              /* original SDK or caption input, before rewriting */
    char *volatile disk_parent;           /* NULL until read, an empty string for no parent */
    int is_decl, is_shadow, is_sedef, rank;
    int module_check;                     /* private candidate validation of a model or collision payload */
    int is_restore;                       /* a stock pointer restoring installed content under its own name */
    int is_closure;                       /* a stock pointer borrowed by campaign closure rather than a loose copy */
    int product;                          /* a pointer to an SDK-generated asset */
    int need_first, need_count;
    int consumers;                        /* head of the immutable reverse dependency list */
    int served;
    const unsigned char *body;            /* composed bytes served instead of the disk file (arena), or NULL */
    size_t body_len;
    const char *stock;                    /* a stock pointer's installed source (blob is its SHA-256), or NULL */
    volatile LONG opens, fail_logged, shadow_logged;
    volatile LONG reg_state;              /* 0 none, 1 ready, -1 failed (main thread) */
    LONG palette_checked;                 /* last native palette in which this row was checked */
    volatile LONG plan_seen;              /* 0 unseen, -1 catalog source only, 1 settled by a load pass */
    volatile LONG withdrawn;              /* 1 unavailable, 2 stock, 3 a placed encounter's stand-in */
    int encounter_need;                   /* one plus the encounter or single demon this file uses */
    int placeable_encounter;
    int actor_standin;                    /* a composition's inert idAI2 and its matching private palette row */
    int refused;                          /* the game refused this source's own bytes */
    const unsigned char *refused_body;    /* composed bytes, if any, when the parse failed */
    size_t refused_len;
    int refusal_cause;                    /* one plus the refused file, during the dependency walk */
    int stock_fallback;                   /* verified stock file at this request: 1 yes, -1 no */
    volatile LONG reparse_tried;          /* the early-decl pass re-parsed it (main thread) */
    int settled;                          /* the previous table served these bytes and the engine read them */
    volatile LONG opened_ungated;         /* served while its bundle's cvar requirements were not live */
    void *volatile preview_object;        /* equality token only, never dereferenced */
    const void *preview_text;             /* exact composed source or NULL for the indexed payload */
    unsigned preview_issues;
    int preview_misses;
    unsigned defer_revision;              /* map scope that confirmed this preview is still unused */
    volatile LONG refresh;                /* 1: changed at a rescan; the engine may hold the old bytes */
    volatile LONG refresh_gen;            /* 0 changed; N: inherits (N levels up) from a changed or gone decl */
    volatile LONG refresh_new;            /* a new gameplay decl of a registered mod: register it now */
    int editor_closure;                   /* an editor row, or a served file a row needs at any depth (ms_mark_editor_closure) */
    int editor_dependency;                /* named by an actual dependency edge in that closure */
    /* Map scope: the other providers of a path several admitted bundles
     * provide, in winner order (x->alts), so the file that serves the path is
     * chosen per map from the bundles the open map declares (ms_scope_compute). */
    int alt_first, alt_count;             /* a winner's alternates */
    int alt_of;                           /* an alternate's winner, or -1 */
    volatile LONG scope_alt;              /* a winner's path: the file serving it for the listing, or -1 (the game's) */
    volatile LONG scope_last;             /* a winner's path: the last file that served it under scope, or -1 */
    struct ms_body *scope_last_body;      /* a winner's path: the body served with scope_last (build lock), or NULL */
    struct ms_body *volatile scope_body;  /* the picked file: the text composed from the declared providers, or NULL */
    struct ms_body *scope_composed;       /* a winner: the texts composed so far (memo, build lock) */
    int scope_why;                        /* a winner: why its path is served as it is (MS_WHY_*) */
    /* Registries (modregistry.h, ms_registry_files): a synthetic file per registry path, of the product's
     * pseudo-bundle, never "served"; reached from its path's winner, or the path's key with no other file. */
    int registry;                         /* a registry's synthetic file: 1 + its position among them, else 0 */
    struct ms_layout_row *layout;
    int layout_anchor;                    /* an installed layout editing a stock row with no mod provider */
    int registry_keyed;                   /* that file is the key of its path */
    int registry_of;                      /* a winner at a registry's path: 1 + that registry's file, else 0 */
    /* A decl at a game name with other bytes: an edited copy whose derived edits the product block records
     * ("edits"). Never served, keyed, planned or refreshed. */
    int edit;
    /* A material served as its look compiles (modlook.h; malloc'd, freed with the index), derived on first ask.
     * look_state 0 not asked, 1 served as the file holds it, 2 the compiled text. */
    char *volatile look;
    size_t look_len;
    volatile LONG look_state;
    volatile LONG plain_epoch;            /* filter confirmed the original bytes, without a refusal */
    /* A Play closure miss (1) can still serve on request. An inactive
     * override or script (2) stays withdrawn in the editor and Play. */
    volatile LONG view_off;
    volatile LONG miss_logged;            /* the game asked for it all the same: recorded once */
} ms_file;

/* A text composed for one listing (arena; memoized per winner by the set of declared providers). */
typedef struct ms_body {
    const unsigned char *p;
    size_t len;
    const int *from;                      /* the providers composed, in order: the memo's key */
    int nfrom;
    int added;
    struct ms_body *next;
} ms_body;

/* One path several bundles provide with different bytes, and what serves it. */
typedef struct ms_conflict {
    const char *request;
    const char *providers;                /* "a@1, b@2" in index order */
    const char *reason;                   /* why the winner was chosen, or how the text is composed */
    int winner;                           /* the file that serves the path */
    int count;                            /* providers */
    int composed;                         /* 1: every provider's list entries are merged */
} ms_conflict;

typedef struct ms_req_cvar { const char *name, *value; } ms_req_cvar;   /* canonical value text */

typedef struct ms_prepared_file {
    const char *request, *disk, *blob, *pname;
    const char *picker_text;              /* transformed bytes used during picker discovery */
    uint64_t size;
    const char *out_request, *out_disk, *out_blob, *parent;
    uint64_t out_size, out_time;
} ms_prepared_file;

typedef struct ms_prepared_bundle {
    ms_prepared_file *files;
    struct ms_component_query *components;
    int ready, reused;
} ms_prepared_bundle;

/* One mod folder, identified by its salt (`id`, the builder block's "salt"). It sits at the store root (place
 * NULL, one build per salt) or in the content cache's compositions (place SH_MODSERVE_CONTENT, one per pinned map row). */
typedef struct ms_bundle {
    struct ms_prepared_bundle *prepared;  /* local transform inputs and outputs, owned by this index */
    struct ms_snapshot *snapshot;         /* startup scratch, released before publication */
    char manifest_digest[SH_MB_HASH_HEX + 1];
    int authored_files;                   /* excludes generated Script and SDK rows */
    const char *dir, *folder, *id, *hash, *name;
    const char *extra;                    /* the author block's other keys as JSON, or NULL */
    const char *place;                    /* SH_MODSERVE_CONTENT for a composition; NULL at the root */
    const char *unit;                     /* a composition (block "units_of"): its first unit's hash, NULL for a mod */
    struct ms_stock_root { const char *unit, *name; int standin; } *stock_roots;
    int nstock_roots;
    int admitted, first_file, file_count;
    int stale_files;
    uint64_t total;                       /* sum of file sizes (the manifest row's size) */
    const char *req_text;                 /* canonical requirements (sh_mb_requirements_canonical), or NULL */
    ms_req_cvar *req_cvars; int req_ncvars;
    const char **req_act; int req_nact;   /* console lines run when its requirements go live */
    const char **req_deact; int req_ndeact;   /* and when they stop */
    volatile LONG req_lost_to;            /* 1 + the earlier bundle asking one of its cvars at another value
                                             (ms_req_conflicts), or 0 */
    volatile LONG req_chosen;             /* the open map chose it for a cvar it asks: decided before the rows */
    const uint32_t *bank_events;          /* the Event ids of its sound banks as the author's banks hold them, sorted */
    int nbank_events;
    volatile LONG req_live;               /* every cvar requirement read back as asked (any thread) */
    const char *req_cause;                /* why they are not live (main thread; index arena), or NULL */
    double installed_at;
    char *cause;                          /* why it serves nothing (malloc'd), or NULL */
    /* Map scope (modserve.h). */
    const char *scope_editor;             /* the first editor-time shadow (the editor-tweak class: always), or NULL */
    int has_rows, has_shadows;            /* adds Toybox rows; serves shadow files */
    int placeable, editor_only;
    volatile LONG shadows_off;            /* its shadows are withdrawn: the current map does not declare it */
    volatile LONG req_off;                /* its requirements are not accepted for the current map */
    volatile LONG req_rules_off;          /* whole-map requirements held until selected */
    volatile LONG sv;                     /* MS_SV_*: what it serves for the current listing */
    volatile LONG rank;                   /* its row's position among the bundles the open map declares, or -1 */
    volatile LONG inert;                  /* the open map declares another build of its salt */
    int root_build;                       /* the root folder's admitted build of its salt: it serves with no map open */
    int workshop;                         /* a Workshop release folder (modworkshop.h): read-only, outside mods\; `folder`
                                           * is its absolute path; a mods\ folder of the same salt serves instead */
    int reg_relevant;                     /* registries: it states intent, carries a registry file, encounter or weapon */
    int has_spawn_choices;
    int has_weapon_decls;                 /* carries weapon or weaponComponentFromEntity inspector decls */
    const char *registries;               /* the product block's "registries" object (JSON), or NULL */
    const char *edits;                    /* the product block's "edits" array (JSON, derived edits), or NULL */
    size_t edits_len;
    const char *spelled;                  /* the block's "spelled": the namespace its binaries spell, or NULL */
    /* A composition (composition_path.h), while it is parsed: its view, which holds the texts a mod folder would
     * and says where each file is. */
    const struct sh_composition_view *view;
} ms_bundle;

/* A mod as a line names it: the author's name, else its folder, else its salt. */
static __inline const char *ms_label(const ms_bundle *b)
{
    if (b->name && b->name[0]) return b->name;
    if (b->folder && b->folder[0]) return b->folder;
    return b->id ? b->id : "";
}

/* Every CVar and command follows the same membership decision. */
static __inline int ms_req_cvar_active(const ms_bundle *b, int k)
{
    if (!b || k < 0 || k >= b->req_ncvars) return 0;
    return !InterlockedCompareExchange((volatile LONG *)&b->req_rules_off, 0, 0);
}

static __inline int ms_req_cmds_active(const ms_bundle *b)
{
    return b && !InterlockedCompareExchange((volatile LONG *)&b->req_rules_off, 0, 0);
}

#define MS_SV_NEW     1                   /* names under its salt */
#define MS_SV_SHADOW  2                   /* files at game names that differ from the game's */
#define MS_SV_RESTORE 4                   /* surfaces: the game's own bytes */
#define MS_SV_EDITOR  8                   /* editor tweaks: editor-only types at game names */
#define MS_SV_ALL     (MS_SV_NEW | MS_SV_SHADOW | MS_SV_RESTORE | MS_SV_EDITOR)

typedef struct ms_slot { uint64_t h; const char *key; int file; } ms_slot;

/* A cause naming a damaged builder block: %s is the file, or "its file list". */
#define MS_DAMAGED "The mod's build data is damaged (%s). Press Refresh to build the mod again."

typedef struct ms_chunk { struct ms_chunk *next; size_t used, cap; char data[1]; } ms_chunk;

/* A request the previous table served and this one does not, with what the refresh needs copied into the arena. */
typedef struct ms_gone {
    const char *type, *name, *request, *bundle_id;
    int is_shadow;
    volatile LONG pending;
} ms_gone;

/* Only the request and content identity survive withdrawal. No payload,
 * engine pointer or retired index needs to stay alive for a later remount. */
typedef struct ms_unmounted {
    const char *request, *blob;
} ms_unmounted;

typedef struct ms_caption {
    const char *entity, *title, *folder;
    int file;
} ms_caption;

/* One-shot local reads owned by the boot publication. An open takes the
 * buffer or falls through immediately. No native resource lives here. */
typedef struct ms_boot_file {
    const char *disk;
    void *volatile bytes;
} ms_boot_file;

typedef struct ms_index {
    int startup, restore_missing;
    size_t snapshot_bytes;                /* transient input tables during private preparation */
    size_t retained_text;                 /* bounded, local to this index */
    ms_boot_file *boot;
    int boot_count;
    volatile LONG boot_next, boot_done, boot_hits, boot_bytes;
    unsigned publication;                /* distinguishes arena reuse across generations */
    int switching;                       /* preference change, not a rescan of author files */
    char *root;                           /* the mods folder read (malloc'd) */
    char *cache;                          /* the profile cache beside the mods folder */
    ms_chunk *arena;
    struct ms_layout_row *layouts; int nlayouts, installed_layouts;
    struct ml_stock_entry *layout_stock[127];
    ms_bundle *bundles; int nbundles, cbundles;
    ms_file *files; int nfiles, cfiles;
    ms_need *needs; int nneeds, cneeds;
    struct ms_module *modules;
    int nmodules;
    struct ms_hold *hold_roots;
    size_t nhold_roots;
    struct ms_hold_memo *hold_memo;
    ms_caption *captions; int ncaptions, ccaptions;
    ms_slot *slots; uint32_t mask; int nkeys;
    ms_slot *pslots; uint32_t pmask;
    ms_slot *preview_rslots; uint32_t preview_rmask;
    ms_slot *preview_islots; uint32_t preview_imask;
    ms_conflict *conflict_list; int nconflict_list, cconflict_list;   /* sorted by request */
    int *alts; int nalts, calts;          /* shadow paths' other providers (ms_file.alt_first) */
    int admitted, served_files, conflicts, composed, shadows;
    int inventory_incomplete;             /* a derived input must be checked again on refresh */
    unsigned refusals, refusal_revision;
    unsigned scope_revision;
    volatile LONG views_live;             /* a file is outside its row's active Play view */
    int has_actor_standins;
    uint64_t refused_entities;
    double build_ms;
    struct ms_index *prev;                /* the previous table (sh_modserve_index_retire frees it) */
    ms_unmounted *unmounted; int nunmounted;
    const char **reg_ids; int nreg_ids;   /* salts a registration pass registered a decl of, this session */
    const char **held_salts; int nheld_salts, cheld_salts; /* disabled or boot-pending folders' salts */
    int held_unknown;                     /* a disabled or pending folder had no readable salt yet */
    ms_gone *gone; int ngone;             /* refresh: requests no longer served (pending gone shadows carried) */
    sh_modserve_diff diff;                /* refresh: this table against prev */
    volatile LONG expanded;               /* refresh: the inheritance closure is marked */
    /* Registries: the product's pseudo-bundle at bundles[nbundles] (past the count, so no bundle walk sees it),
     * its files from reg_first, the game's texts of the fixed registries (read once), and the texts generated
     * per serving set (memo, arena) with the one the listing uses. */
    int reg_bundle, reg_first, reg_count;
    int reg_made;                         /* the pseudo-bundle exists (its cause is freed with the table) */
    const char **reg_xtext;               /* per registry file: the game's text (read once) */
    size_t *reg_xlen;
    unsigned char *reg_xread;
    struct ms_reg_memo *reg_memo;
    struct ms_reg_memo *volatile reg_cur;
    const char **grown;                   /* the installed mods' single-demon encounters the pickers offer (index arena) */
    int ngrown;
    sh_mr_weapon *grown_weapons;          /* the installed mods' Toybox weapons the inspectors offer (index arena) */
    int ngrown_weapons;
    int has_spawn_choices;
    int has_weapon_decls;                 /* at least one admitted bundle carries weapon/weapon-inspector decls */
} ms_index;

static __inline uint64_t ms_vt_origin(const ms_index *x, const ms_file *f)
{
    if (f->vt_origin) return f->vt_origin;
    return ((uint64_t)x->publication << 32) | (unsigned)(f - x->files);
}


/* Additional shared internal types & constants */
typedef struct ms_text { char *p; size_t n, cap; int oom; } ms_text;

enum { MC_END, MC_WORD, MC_STR, MC_LB, MC_RB, MC_EQ, MC_SEMI, MC_GROUP, MC_BAD };
typedef struct mc_tok { int kind; const char *p; size_t n; } mc_tok;
typedef struct mc_lex { const char *t; size_t len, pos; } mc_lex;

typedef struct ms_avail { char **keys; int n; } ms_avail;   /* sorted "type\x01name" and request keys of admitted files */

#define MS_WHY_ONE       0   /* the only provider the listing admits */
#define MS_WHY_SAME      1   /* the declared providers carry the same bytes */
#define MS_WHY_NEEDS     2   /* fewest needs the declared bundles do not provide */
#define MS_WHY_SHARE     3   /* the bytes most declared providers carry */
#define MS_WHY_ROWS      4   /* the order of the map's rows */
#define MS_WHY_COMPOSED  5   /* the declared providers' list entries composed */
#define MS_WHY_EDITOR    6   /* not declared: a name the editor or the hub serves for the Toybox */
#define MS_WHY_ALWAYS    7   /* an editor-time bundle (editor tweaks) */
#define MS_WHY_NONE      8   /* nothing serves it: the game's bytes answer */
#define MS_WHY_SURFACE   9   /* not declared: a surface (the game's own bytes), served outside Play */
#define MS_WHY_REGISTRY  10  /* a registry the product generates from the serving bundles' intent */
#define MS_WHY_CHOSEN    11  /* the map's choice between the mods that replace the file */

typedef struct ms_miss {
    char salt[SH_MODSERVE_HASH_HEX + 1], hash[SH_MODSERVE_HASH_HEX + 1];
    char *mod, *folder, *file, *request;
} ms_miss;

/* Shared internal globals */
extern volatile LONG g_modserve_editor_ok, g_modserve_editor_failed;
extern ms_index *volatile g_index;
extern volatile LONG g_row_revision;
extern volatile LONG g_skeleton_revision;
extern LONG g_palette_pass;
void ms_retired_rows_rebuilt(void);
extern volatile LONG g_readers, g_plans_alive;
extern volatile LONG g_refusal_version;
extern volatile LONG g_scope_on;
extern SRWLOCK g_build_lock;
extern volatile LONG g_filter_epoch;
extern volatile LONG g_opens_served, g_open_failures, g_probe_claims, g_cache_hits;
extern volatile LONG g_renderprog_logged;
extern sh_modserve_index_link *volatile g_index_links;
extern SRWLOCK g_index_link_lock;
extern char ms_no_parent[];
extern SRWLOCK g_scope_lock;
extern const char *const g_why_text[];
extern ms_miss *g_misses;
extern int g_nmisses, g_cmisses;
extern SRWLOCK g_miss_lock;
extern PVOID volatile g_miss_listener;

/* Internal functions from modserve_index.c */
void ms_log(const char *fmt, ...);
void ms_say(sh_modserve_line_fn fn, void *context, const char *fmt, ...);
void ms_console(const char *fmt, ...);
double ms_now_ms(void);
void *ms_alloc(ms_index *x, size_t n);
char *ms_strndup(ms_index *x, const char *s, size_t n);
char *ms_strdup(ms_index *x, const char *s);
void ms_index_free(ms_index *x);
void ms_snapshot_begin(ms_index *x, ms_bundle *b, const char *manifest, size_t length);
void ms_snapshot_free(ms_bundle *b);
uint64_t ms_output_time(const char *path, uint64_t size);
int ms_outputs_current(const ms_prepared_file *files, int count);
const char *ms_keep_text(ms_index *x, const void *bytes, size_t len);
unsigned char *ms_text_copy(const void *bytes, size_t len);
unsigned char *ms_source_raw(ms_index *x, ms_file *f, size_t *len);
void ms_boot_drop(ms_index *x);
int ms_surface(const ms_file *f);
static inline char ms_fold(char c)
{
    if (c == '\\') return '/';
    if (c >= 'A' && c <= 'Z') return (char)(c + 32);
    return c;
}
void ms_lower(char *s);
uint64_t ms_hash_folded(const char *s, size_t *out_len);
int ms_sanitize(const char *in, char *out);
int ms_valid_hash(char *h);
char *ms_jstr(ms_index *x, const char *v, const char *ve, size_t max);
char *ms_pkey(ms_index *x, const char *type, const char *name);
unsigned char *ms_read_whole(const char *path, size_t max, size_t *len);   /* `len` bytes and a zero byte */
int ms_grow(void **arr, int *cap, int need, size_t elem);
void ms_set_cause(char **cause, const char *fmt, ...);
int ms_req_needs(const ms_bundle *b);
int ms_rank(const char *type);
int ms_editor_time(const char *request);
int ms_doom_shadow(const ms_file *f);
void ms_text_put(ms_text *t, const char *s, size_t n);
void ms_scan_folder(ms_index *x, const char *top);
int ms_same_area(const ms_bundle *a, const ms_bundle *b);
void ms_one_per_area(ms_index *x);
int ms_newer(const ms_index *x, int a, int b)   /* bundle a newer than bundle b */;
mc_tok mc_next(mc_lex *l);
mc_tok mc_peek(mc_lex *l);
const ov_baked_decl_t *ms_baked_tile(const char *request);
char *ms_compose_files(const ms_index *x, const int *files, int n, size_t *len, int *added);
int ms_pstr_cmp(const void *a, const void *b);
int ms_avail_build(ms_index *x, ms_avail *av);
int ms_unresolved(const ms_index *x, const ms_avail *av, const ms_file *f);
int ms_conflict_cmp(const void *a, const void *b);
int ms_resolve(ms_index *x);
int ms_find(const ms_slot *slots, uint32_t mask, const char *name);
int ms_build_tables(ms_index *x);
int ms_provider(const ms_index *x, const char *type, const char *name);
void ms_resolve_needs(ms_index *x);
void ms_mark_editor_closure(ms_index *x);
int ms_published_inputs(ms_index *x, ms_bundle *b, int *mounted);

/* Private immutable Blueprint descriptions. No engine calls. */
int ms_prepare_modules(ms_index *x, const ms_index *old);
int ms_module_model(const ms_index *x, int root);

/* Internal functions from modserve_scope.c */
int ms_scoped(const ms_index *x, int f);
const ms_file *ms_serving_file(const ms_index *x, int f);
const unsigned char *ms_original_body(const ms_file *f, size_t *len);
const unsigned char *ms_body_of(const ms_file *f, size_t *len);
int ms_is_type(const char *t, const char *want);
int ms_refusal_provider(const ms_index *x, const ms_file *consumer, int winner);
int ms_update_refusals(ms_index *x);
int ms_kind(const ms_file *f);
const ms_bundle *ms_gate_of(const ms_index *x, const ms_file *f);
int ms_live(const ms_index *x, const ms_file *f);
char *ms_reg_text(const ms_file *f, size_t *len);
int ms_conductor_actor(const ms_index *x, int file);
int ms_scope_compute(ms_index *x, int mark);
int ms_write_served(const char *path, const unsigned char *bytes, size_t len);
int ms_serve_rewritten(ms_index *x, ms_file *f, const unsigned char *bytes, size_t len, const char *bank_stem);

/* Internal functions from modserve.c */
const ms_file *ms_lookup_file(const ms_index **out_index, const char *request);
extern sh_modserve_blob_fn g_blob_source;
extern void (*g_blob_rescan)(void);
unsigned char *ms_file_raw(const ms_file *f, size_t *len);
int ms_product_request(const char *request);
unsigned char *ms_read_handle(HANDLE file, size_t max, size_t *len);
int ms_row_name_resolves_here(const ms_index *x, const char *lower);
int ms_bundle_carries(const ms_index *x, int b, const char *lower);
int ms_standin_supplement(const ms_index *x, int b);
int ms_salt_in(const ms_index *x, const char *salt, const char *hash, const char *place);
int ms_row_build(const ms_index *x, const sh_modmanifest_row *row);
int ms_stale(const ms_index *x, const ms_file *f);
char *ms_top_inherit(const unsigned char *t, size_t n);

/* Internal functions from modserve_plan.c */
int ms_plannable(const ms_index *x, const ms_file *f);
int ms_preview_gates(const ms_bundle *b);
const char *ms_decl_parent(const ms_file *f, char **temporary);
int ms_plan_from(const ms_index *x, const unsigned char *root_mark, int persist_sedefs, sh_modserve_plan *out);
int ms_bundle_by_hash(const ms_index *x, const char *hash, int admitted_only);
int ms_bundle_describe(const ms_index *x, const char *hash, int admitted_only);
sh_modserve_step *ms_steps_alloc(int n);
int ms_request_salt(const char *request, char salt[SH_MODSERVE_HASH_HEX + 1]);
int ms_prepare_holds(ms_index *x);
int ms_req_conflicts(ms_index *x);
void ms_req_index(ms_index *x, const ms_index *old);

#endif
