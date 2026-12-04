/* modserve.c -- see modserve.h. The index, the open path, the registration plan and the queries; engine calls
 * live in modserve_engine.c behind sh_modserve_engine_ops.
 * The table is an open-addressing array of {hash, key, file}, a power of two at least twice the key count,
 * with lowercase '/' keys (FNV-1a 64 folded lookup, no copy or allocation). A file has up to three keys: its
 * request path, for a decl its decltree/ spelling, and the engine's sanitised spelling when it differs.
 */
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
#include "backend_log.h"
#include "text.h"
#include "script/script_node.h"   /* a scripted mod's Script node row (ms_script_node_row) */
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
    int hold_rank;
    char *blocked;
} ms_need;

typedef struct ms_file {
    int bundle;
    const char *request, *disk, *blob;
    const char *path;                     /* its path in the mod folder, as the author names it (modauthor.h) */
    uint64_t size;
    const char *ptype, *pname, *reg;
    char *volatile disk_parent;           /* NULL until read, an empty string for no parent */
    int is_decl, is_shadow, is_sedef, rank;
    int is_restore;                       /* a stock pointer restoring installed content under its own name */
    int product;                          /* a pointer to an SDK-generated asset */
    int need_first, need_count;
    int served;
    const unsigned char *body;            /* composed bytes served instead of the disk file (arena), or NULL */
    size_t body_len;
    const char *stock;                    /* a stock pointer's installed source (blob is its SHA-256), or NULL */
    volatile LONG opens, fail_logged, shadow_logged;
    volatile LONG reg_state;              /* 0 none, 1 ready, -1 failed (main thread) */
    LONG palette_checked;                 /* last native palette in which this row was checked */
    volatile LONG plan_seen;              /* a plan run settled it ready (registered, or left to the game) */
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
    volatile LONG refresh;                /* 1: changed at a rescan; the engine may hold the old bytes */
    volatile LONG refresh_gen;            /* 0 changed; N: inherits (N levels up) from a changed or gone decl */
    volatile LONG refresh_new;            /* a new gameplay decl of a registered mod: register it now */
    int editor_closure;                   /* an editor row, or a served file a row needs at any depth (ms_mark_editor_closure) */
    /* Map scope: the other providers of a path several admitted bundles
     * provide, in winner order (x->alts), so the file that serves the path is
     * chosen per map from the bundles the open map declares (ms_scope_compute). */
    int alt_first, alt_count;             /* a winner's alternates */
    int alt_of;                           /* an alternate's winner, or -1 */
    volatile LONG scope_alt;              /* a winner's path: the file serving it for the listing, or -1 (the game's) */
    volatile LONG scope_last;             /* a winner's path: the last file that served it under scope, or -1 */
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
    /* The Play view of a local row (modserve.h): 1 while the played map's closure does not reach this file. */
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

/* One mod folder, identified by its salt (`id`, the builder block's "salt"). It sits at the store root (place
 * NULL, one build per salt) or in the content cache's compositions (place SH_MODSERVE_CONTENT, one per pinned map row). */
typedef struct ms_bundle {
    const char *dir, *folder, *id, *hash, *name;
    const char *extra;                    /* the author block's other keys as JSON, or NULL */
    const char *place;                    /* SH_MODSERVE_CONTENT for a composition; NULL at the root */
    const char *unit;                     /* a composition (block "units_of"): its first unit's hash, NULL for a mod */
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
    volatile LONG shadows_off;            /* its shadows are withdrawn: the current map does not declare it */
    volatile LONG req_off;                /* its requirements are not accepted for the current map */
    volatile LONG sv;                     /* MS_SV_*: what it serves for the current listing */
    volatile LONG rank;                   /* its row's position among the bundles the open map declares, or -1 */
    volatile LONG inert;                  /* the open map declares another build of its salt */
    int root_build;                       /* the root folder's admitted build of its salt: it serves with no map open */
    int reg_relevant;                     /* registries: it states intent, carries a registry file, encounter or weapon */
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
static const char *ms_label(const ms_bundle *b)
{
    if (b->name && b->name[0]) return b->name;
    if (b->folder && b->folder[0]) return b->folder;
    return b->id ? b->id : "";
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

typedef struct ms_caption {
    const char *entity, *title, *folder;
    int file;
} ms_caption;

typedef struct ms_index {
    char *root;                           /* the mods folder read (malloc'd) */
    char *cache;                          /* the profile cache beside the mods folder */
    ms_chunk *arena;
    struct ms_layout_row *layouts; int nlayouts, installed_layouts;
    struct ml_stock_entry *layout_stock[127];
    ms_bundle *bundles; int nbundles, cbundles;
    ms_file *files; int nfiles, cfiles;
    ms_need *needs; int nneeds, cneeds;
    struct ms_hold *hold_roots;
    size_t nhold_roots;
    ms_caption *captions; int ncaptions, ccaptions;
    ms_slot *slots; uint32_t mask; int nkeys;
    ms_slot *pslots; uint32_t pmask;
    ms_conflict *conflict_list; int nconflict_list, cconflict_list;   /* sorted by request */
    int *alts; int nalts, calts;          /* shadow paths' other providers (ms_file.alt_first) */
    int admitted, served_files, conflicts, composed, shadows;
    unsigned refusals, refusal_revision;
    unsigned scope_revision;
    int has_actor_standins;
    uint64_t refused_entities;
    double build_ms;
    struct ms_index *prev;                /* the previous table (sh_modserve_index_retire frees it) */
    const char **reg_ids; int nreg_ids;   /* salts a registration pass registered a decl of, this session */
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
    int has_weapon_decls;                 /* at least one admitted bundle carries weapon/weapon-inspector decls */
} ms_index;

static int ms_prepare_holds(ms_index *x);

static ms_index *volatile g_index;
static volatile LONG g_row_revision;
static volatile LONG g_skeleton_revision;
static LONG g_palette_pass = 1;
/* What holds a table besides the main thread's own calls
 * (sh_modserve_index_retire): provider calls in flight on any thread, and
 * plans, whose steps name a table's strings. */
static volatile LONG g_readers, g_plans_alive;
static volatile LONG g_refusal_version;
static sh_modserve_step *ms_steps_alloc(int n);
static volatile LONG g_scope_on;      /* map scope (ms_scope_compute) */
static int ms_bundle_by_hash(const ms_index *x, const char *hash, int admitted_only);
static int ms_bundle_describe(const ms_index *x, const char *hash, int admitted_only);
static unsigned char *ms_file_raw(const ms_file *f, size_t *len);
static int ms_product_request(const char *request);
static int ms_write_served(const char *path, const unsigned char *bytes, size_t len);
static void ms_script_node_row(ms_index *x, ms_bundle *b);
static void ms_sdk_entity_rows(ms_index *x, ms_bundle *b);
static sh_modserve_entity_rows_fn volatile g_entity_rows_provider;

void sh_modserve_set_entity_rows_provider(sh_modserve_entity_rows_fn fn)
{
    InterlockedExchangePointer((PVOID volatile *)&g_entity_rows_provider, (PVOID)fn);
}
static void ms_req_index(ms_index *x, const ms_index *old);
static int ms_req_conflicts(ms_index *x);
static int ms_standin_supplement(const ms_index *x, int b);
static int ms_row_name_resolves_here(const ms_index *x, const char *lower);
static int ms_salt_in(const ms_index *x, const char *salt, const char *hash, const char *place);
static int ms_bundle_carries(const ms_index *x, int b, const char *lower);
static SRWLOCK g_build_lock = SRWLOCK_INIT;
static char *g_last_root;   /* the mods folder of the last build (malloc'd) */
static volatile LONG g_opens_served, g_open_failures, g_probe_claims, g_cache_hits;
static volatile LONG g_renderprog_logged;   /* render-program serve lines written */
volatile LONG g_modserve_editor_ok, g_modserve_editor_failed;   /* written by modserve_engine.c */
static sh_modserve_index_link *volatile g_index_links;   /* sh_modserve_set_index_listener */
static SRWLOCK g_index_link_lock = SRWLOCK_INIT;

/* ------------------------------------------------------------------ logging */

static void ms_log(const char *fmt, ...)
{
    char *text, *line;
    va_list ap;
    va_start(ap, fmt);
    text = sh_vtextf(fmt, ap);
    va_end(ap);
    line = text ? sh_textf("MODS: %s", text) : NULL;
    backend_log(line ? line : "MODS: a line could not be written (out of memory)");
    free(line);
    free(text);
}

/* One report line, formatted whole, to `fn`. */
static void ms_say(sh_modserve_line_fn fn, void *context, const char *fmt, ...)
{
    va_list ap;
    char *line;
    va_start(ap, fmt);
    line = sh_vtextf(fmt, ap);
    va_end(ap);
    fn(context, line ? line : "(a report line could not be written: out of memory)");
    free(line);
}

/* The lines a player should see (sh_modserve_set_console). */
static sh_modserve_console_fn volatile g_console;
void sh_modserve_set_console(sh_modserve_console_fn fn) { g_console = fn; }
static sh_modserve_build_cause_fn volatile g_build_cause;
void sh_modserve_set_build_cause(sh_modserve_build_cause_fn fn) { g_build_cause = fn; }

static void ms_console(const char *fmt, ...)
{
    char *text, *line;
    va_list ap;
    sh_modserve_console_fn fn = g_console;
    if (!fn) return;
    va_start(ap, fmt);
    text = sh_vtextf(fmt, ap);
    va_end(ap);
    line = text ? sh_textf("Snapmap+ mods: %s", text) : NULL;
    free(text);
    if (!line) return;
    fn(line);
    free(line);
}

static double ms_now_ms(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

/* ------------------------------------------------------------------ arena */

static void *ms_alloc(ms_index *x, size_t n)
{
    ms_chunk *c = x->arena;
    n = (n + 7u) & ~(size_t)7u;
    if (!c || c->cap - c->used < n) {
        size_t cap = n > 60000u ? n : 60000u;
        ms_chunk *k = (ms_chunk *)malloc(sizeof(ms_chunk) + cap);
        if (!k) return NULL;
        k->next = c; k->used = 0; k->cap = cap;
        x->arena = c = k;
    }
    c->used += n;
    return c->data + c->used - n;
}

static char *ms_strndup(ms_index *x, const char *s, size_t n)
{
    char *p = (char *)ms_alloc(x, n + 1);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

static char *ms_strdup(ms_index *x, const char *s) { return ms_strndup(x, s, strlen(s)); }

static char ms_no_parent[] = "";

static void ms_index_free(ms_index *x)
{
    ms_chunk *c, *n;
    if (!x) return;
    int i;
    for (c = x->arena; c; c = n) { n = c->next; free(c); }
    for (i = 0; x->files && i < x->nfiles; i++) {
        free(x->files[i].look);
        if (x->files[i].disk_parent != ms_no_parent) free(x->files[i].disk_parent);
    }
    for (i = 0; i < x->nneeds; ++i) free(x->needs[i].blocked);
    for (i = 0; x->bundles && i < x->nbundles + (x->reg_made ? 1 : 0); i++) {
        free(x->bundles[i].cause);
    }
    free(x->captions);
    free(x->root);
    free(x->cache);
    free(x->bundles); free(x->files); free(x->needs); free(x->slots); free(x->pslots); free(x->conflict_list);
    free(x->gone); free(x->alts); free((void *)x->reg_ids);
    free(x);
}

/* ------------------------------------------------------------------ names */

/* A surface supplies a stock resource at its own path (modbundle.h sh_mb_stock_restore). */
static int ms_surface(const ms_file *f) { return f->is_restore && !f->layout; }

static __inline char ms_fold(char c)
{
    if (c == '\\') return '/';
    if (c >= 'A' && c <= 'Z') return (char)(c + 32);
    return c;
}

static void ms_lower(char *s) { for (; *s; ++s) *s = ms_fold(*s); }

static uint64_t ms_hash_folded(const char *s, size_t *out_len)
{
    uint64_t h = 1469598103934665603ULL;
    size_t n = 0;
    for (; s[n]; ++n) {
        h ^= (unsigned char)ms_fold(s[n]);
        h *= 1099511628211ULL;
    }
    if (out_len) *out_len = n;
    return h;
}

static int ms_folded_eq(const char *key, const char *s)
{
    for (;; ++key, ++s) {
        char a = *key, b = ms_fold(*s);
        if (a != b) return 0;
        if (!a) return 1;
    }
}

/* The engine's sanitised resource name: every character outside a-z 0-9 $ . / becomes '_'. Input is already
 * folded; `out` holds strlen(in) + 1 bytes. */
static int ms_sanitize(const char *in, char *out)
{
    size_t i;
    int changed = 0;
    for (i = 0; in[i]; ++i) {
        char c = in[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '$' || c == '.' || c == '/')) {
            c = '_';
            changed = 1;
        }
        out[i] = c;
    }
    out[i] = 0;
    return changed && !in[i];
}

static int ms_valid_hash(char *h)
{
    size_t i;
    if (strlen(h) != SH_MODSERVE_HASH_HEX) return 0;
    for (i = 0; i < SH_MODSERVE_HASH_HEX; ++i) {
        h[i] = ms_fold(h[i]);
        if (!((h[i] >= '0' && h[i] <= '9') || (h[i] >= 'a' && h[i] <= 'f'))) return 0;
    }
    return 1;
}

/* A bundle-relative file path: a folder of the mod and a file in it (modauthor.h), '/' separators, no traversal. */
static int ms_valid_rel(const char *p)
{
    size_t i, n = strlen(p);
    if (n < 3 || n >= 512 || !strchr(p, '/') || p[0] == '/') return 0;
    if (strstr(p, "//") || strstr(p, "/./") || strstr(p, "/../") || p[n - 1] == '/' || p[n - 1] == '.') return 0;
    for (i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)p[i];
        if (c < 0x20 || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' ||
            c == '>' || c == '|') return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ JSON reader
 * The document has passed sh_json_validate, so the reader only walks. */

typedef struct ms_json { const char *p, *e; } ms_json;

static const char *ms_jws(const char *p, const char *e)
{
    while (p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
    return p;
}

static const char *ms_jskip_string(const char *p, const char *e)
{
    for (++p; p < e && *p != '"'; ++p) if (*p == '\\') ++p;
    return p < e ? p + 1 : e;
}

static const char *ms_jskip(const char *p, const char *e)
{
    int depth = 0;
    p = ms_jws(p, e);
    if (p >= e) return e;
    if (*p == '"') return ms_jskip_string(p, e);
    if (*p != '{' && *p != '[') {
        while (p < e && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\t' &&
               *p != '\n' && *p != '\r') ++p;
        return p;
    }
    while (p < e) {
        if (*p == '"') { p = ms_jskip_string(p, e); continue; }
        if (*p == '{' || *p == '[') ++depth;
        else if ((*p == '}' || *p == ']') && --depth == 0) return p + 1;
        ++p;
    }
    return e;
}

/* Enter the container at c->p ('{' or '['). */
static int ms_jenter(ms_json *c, char open)
{
    c->p = ms_jws(c->p, c->e);
    if (c->p >= c->e || *c->p != open) return 0;
    ++c->p;
    return 1;
}

/* Advance to the next element; 0 at the container's end (consumed). */
static int ms_jnext(ms_json *c, char close)
{
    c->p = ms_jws(c->p, c->e);
    if (c->p < c->e && *c->p == ',') c->p = ms_jws(c->p + 1, c->e);
    if (c->p >= c->e) return 0;
    if (*c->p == close) { ++c->p; return 0; }
    return 1;
}

/* Read an object member: the decoded key into `key` and the value span. */
static int ms_jmember(ms_json *c, char *key, size_t cap, const char **v, const char **ve)
{
    const char *ks = c->p, *ke;
    size_t n = 0;
    if (*ks != '"') return 0;
    ke = ms_jskip_string(ks, c->e);
    if (!sh_json_decode_string(ks, (size_t)(ke - ks), key, cap, &n) || n >= cap) key[0] = 0;
    c->p = ms_jws(ke, c->e);
    if (c->p >= c->e || *c->p != ':') return 0;
    c->p = ms_jws(c->p + 1, c->e);
    *v = c->p;
    *ve = ms_jskip(c->p, c->e);
    c->p = *ve;
    return 1;
}

/* A JSON string value decoded into the arena; NULL when it is not a string, holds a NUL or is longer than `max`
 * (MS_ANY_SIZE: any length). */
static char *ms_jstr(ms_index *x, const char *v, const char *ve, size_t max)
{
    size_t n = 0, cap = (size_t)(ve - v) + 1;
    char *out;
    if (v >= ve || *v != '"' || (max != MS_ANY_SIZE && cap > max + 3)) return NULL;
    out = (char *)ms_alloc(x, cap);
    if (!out || !sh_json_decode_string(v, (size_t)(ve - v), out, cap, &n) || n >= cap || strlen(out) != n)
        return NULL;
    return out;
}

static int ms_jnum(const char *v, const char *ve, double *out)
{
    char buf[64];
    size_t n = (size_t)(ve - v);
    char *end;
    if (!n || n >= sizeof buf || !((*v >= '0' && *v <= '9') || *v == '-')) return 0;
    memcpy(buf, v, n);
    buf[n] = 0;
    *out = strtod(buf, &end);
    return end == buf + n;
}

/* "<type>\x01<name>" lower-cased, the provides key, in the arena; NULL when
 * memory runs out. */
static char *ms_pkey(ms_index *x, const char *type, const char *name)
{
    size_t tl = strlen(type), nl = strlen(name);
    char *k = (char *)ms_alloc(x, tl + nl + 2);
    if (!k) return NULL;
    memcpy(k, type, tl);
    k[tl] = '\x01';
    memcpy(k + tl + 1, name, nl + 1);
    ms_lower(k);
    return k;
}

/* The same key on the heap (free), for a lookup. */
static char *ms_pkey_heap(const char *type, const char *name)
{
    char *k = sh_textf("%s\x01%s", type, name);
    if (k) ms_lower(k);
    return k;
}

/* ------------------------------------------------------------------ files */

/* The whole file, of any size, read in pieces (one ReadFile moves at most
 * 4 GB); NULL when it cannot be read or is larger than `max`. */
static unsigned char *ms_read_whole(const char *path, size_t max, size_t *len)
{
    HANDLE h;
    LARGE_INTEGER size;
    unsigned char *buf = NULL;
    wchar_t *wide = sh_mb_wpath(path);
    *len = 0;
    if (!wide) return NULL;
    h = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    free(wide);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    if (GetFileSizeEx(h, &size) && size.QuadPart >= 0 && (uint64_t)size.QuadPart <= max &&
        (uint64_t)size.QuadPart < (uint64_t)SIZE_MAX) {
        size_t want = (size_t)size.QuadPart, have = 0;
        buf = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, want ? want : 1u);
        while (buf && have < want) {
            DWORD piece = want - have > (1u << 30) ? (1u << 30) : (DWORD)(want - have), got = 0;
            if (!ReadFile(h, buf + have, piece, &got, NULL) || !got) {
                HeapFree(GetProcessHeap(), 0, buf);
                buf = NULL;
                break;
            }
            have += got;
        }
        if (buf) *len = want;
    }
    CloseHandle(h);
    return buf;
}

/* File size, or -1 when the path is not a regular file. */
static long long ms_file_size(const char *path)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    wchar_t *wide = sh_mb_wpath(path);
    int got = wide && GetFileAttributesExW(wide, GetFileExInfoStandard, &a);
    free(wide);
    if (!got) return -1;
    if (a.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) return -1;
    return ((long long)a.nFileSizeHigh << 32) | a.nFileSizeLow;
}

/* ------------------------------------------------------------------ bundle parse */

static int ms_grow(void **arr, int *cap, int need, size_t elem)
{
    void *n;
    int c;
    if (need <= *cap) return 1;
    c = *cap ? *cap * 2 : 16;
    while (c < need) c *= 2;
    n = realloc(*arr, (size_t)c * elem);
    if (!n) return 0;
    *arr = n;
    *cap = c;
    return 1;
}

/* *cause (when cause is not NULL) = the formatted sentence (malloc'd), replacing it. */
static void ms_set_cause(char **cause, const char *fmt, ...)
{
    va_list ap;
    char *text;
    if (!cause) return;
    va_start(ap, fmt);
    text = sh_vtextf(fmt, ap);
    va_end(ap);
    free(*cause);
    *cause = text ? text : _strdup("out of memory");
}

static void ms_fail(ms_bundle *b, const char *fmt, ...)
{
    va_list ap;
    if (b->cause) return;   /* the first cause only */
    va_start(ap, fmt);
    b->cause = sh_vtextf(fmt, ap);
    va_end(ap);
    if (!b->cause) b->cause = _strdup("out of memory");
}

/* A bundle whose content waits for its requirements: it sets cvars, or an earlier bundle holds one at another
 * value. Console lines alone never wait. */
static int ms_req_needs(const ms_bundle *b) { return b->req_ncvars > 0 || b->req_lost_to != 0; }

static int ms_rank(const char *type)
{
    if (!_stricmp(type, "renderParm")) return SH_MODSERVE_RANK_RENDERPARM;
    if (!_stricmp(type, "md6Def")) return SH_MODSERVE_RANK_MD6;
    if (!_stricmp(type, "entityDef")) return SH_MODSERVE_RANK_ENTITYDEF;
    if (!_stricmp(type, "snapEditorEntityDef")) return SH_MODSERVE_RANK_SEDEF;
    return SH_MODSERVE_RANK_OTHER;
}

/* One files[] element. */
static int ms_str_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* One entry of the product block's "files" (pointer 0) or "stock" (pointer 1). */
static void ms_parse_file(ms_index *x, ms_bundle *b, ms_json *c, char **shadows, int nshadows, int pointer)
{
    char key[64];
    const char *v, *ve;
    char *path = NULL, *blob = NULL, *request = NULL, *ptype = NULL, *pname = NULL;
    const char *stock = NULL;
    double size = -1;
    int need_first = x->nneeds, need_count = 0;
    ms_file *f;
    if (!ms_jenter(c, '{')) { ms_fail(b, MS_DAMAGED, "its file list"); return; }
    while (ms_jnext(c, '}')) {
        if (!ms_jmember(c, key, sizeof key, &v, &ve)) { ms_fail(b, MS_DAMAGED, "its file list"); return; }
        if (!strcmp(key, "path")) path = ms_jstr(x, v, ve, MS_ANY_SIZE);
        else if (!strcmp(key, "sha256")) blob = ms_jstr(x, v, ve, 64);
        else if (pointer && !strcmp(key, "source")) stock = ms_jstr(x, v, ve, MS_ANY_SIZE);
        else if (!strcmp(key, "stock")) {
            /* A stock pointer (modbundle.h): installed content, no blob, no size. */
            ms_json p = { v, ve };
            stock = "";
            if (ms_jenter(&p, '{')) while (ms_jnext(&p, '}')) {
                const char *pv, *pve;
                if (!ms_jmember(&p, key, sizeof key, &pv, &pve)) break;
                if (!strcmp(key, "source")) stock = ms_jstr(x, pv, pve, MS_ANY_SIZE);
                else if (!strcmp(key, "sha256")) blob = ms_jstr(x, pv, pve, 64);
            }
        }
        else if (!strcmp(key, "request")) request = ms_jstr(x, v, ve, MS_ANY_SIZE);
        else if (!strcmp(key, "size")) { if (!ms_jnum(v, ve, &size)) size = -1; }
        else if (!strcmp(key, "provides")) {
            ms_json p = { v, ve };
            if (ms_jenter(&p, '{')) while (ms_jnext(&p, '}')) {
                const char *pv, *pve;
                if (!ms_jmember(&p, key, sizeof key, &pv, &pve)) break;
                if (!strcmp(key, "type")) ptype = ms_jstr(x, pv, pve, 63);
                else if (!strcmp(key, "name")) pname = ms_jstr(x, pv, pve, MS_ANY_SIZE);
            }
        } else if (!strcmp(key, "needs")) {
            ms_json a = { v, ve };
            if (ms_jenter(&a, '[')) while (ms_jnext(&a, ']')) {
                ms_json o = { a.p, ms_jskip(a.p, a.e) };
                char *nt = NULL, *nn = NULL;
                a.p = o.e;
                if (ms_jenter(&o, '{')) while (ms_jnext(&o, '}')) {
                    const char *nv, *nve;
                    if (!ms_jmember(&o, key, sizeof key, &nv, &nve)) break;
                    if (!strcmp(key, "type")) nt = ms_jstr(x, nv, nve, 63);
                    else if (!strcmp(key, "name")) nn = ms_jstr(x, nv, nve, MS_ANY_SIZE);
                }
                if (!nt || !nn) continue;
                ms_lower(nn);
                if (!ms_grow((void **)&x->needs, &x->cneeds, x->nneeds + 1, sizeof(ms_need))) {
                    ms_fail(b, "out of memory");
                    return;
                }
                x->needs[x->nneeds].type = nt;
                x->needs[x->nneeds].name = nn;
                x->needs[x->nneeds].file = -1;
                x->needs[x->nneeds].blocked = NULL;
                x->nneeds++;
                need_count++;
            }
        }
    }
    if (pointer && !stock) stock = "";
    if (!path || !ms_valid_rel(path)) { ms_fail(b, MS_DAMAGED, path ? path : "its file list"); return; }
    if (stock) {
        if (!stock[0] || !blob || !ms_valid_hash(blob)) { ms_fail(b, "'%s' names one of DOOM's files without saying which; press Refresh to build the mod again", path); return; }
        size = 0;
    } else if (size < 0 || size >= 18446744073709551616.0 || size != (double)(uint64_t)size) {
        ms_fail(b, MS_DAMAGED, path);
        return;
    }
    {
        char *mapped = NULL, *derived;
        /* the engine request the folder's path stands for (modauthor.h) */
        if (!b->id || !sh_ma_request(b->id, path, &mapped, NULL)) { ms_fail(b, MS_DAMAGED, path); return; }
        derived = ms_strdup(x, mapped);
        free(mapped);
        if (!derived) { ms_fail(b, "out of memory"); return; }
        if (request) {
            ms_lower(request);
            if (strcmp(request, derived)) { ms_fail(b, MS_DAMAGED, path); return; }
        }
        request = derived;
    }
    if (blob && !ms_valid_hash(blob)) blob = NULL;
    if (!ms_grow((void **)&x->files, &x->cfiles, x->nfiles + 1, sizeof(ms_file))) { ms_fail(b, "out of memory"); return; }
    f = &x->files[x->nfiles];
    memset(f, 0, sizeof *f);
    f->bundle = (int)(b - x->bundles);
    f->request = request;
    f->path = path;
    f->blob = blob;
    f->stock = stock;
    f->size = (uint64_t)size;
    f->need_first = need_first;
    f->need_count = need_count;
    /* shadows[] is sorted (ms_parse_bundle). */
    f->is_shadow = nshadows > 0 && bsearch(&request, shadows, (size_t)nshadows, sizeof(char *), ms_str_cmp) != NULL;
    f->is_restore = stock && stock[0] && sh_mb_stock_restore(request, stock);
    if (!strncmp(request, "generated/decls/", 16)) {
        const char *rest = request + 16, *slash = strchr(rest, '/');
        size_t n = strlen(rest);
        if (!slash || slash == rest || n < 6 || strcmp(rest + n - 5, ".decl") || (size_t)(slash - rest) + 6 > n) {
            ms_fail(b, MS_DAMAGED, request);
            return;
        }
        {
            char *derived_name = ms_strndup(x, slash + 1, n - (size_t)(slash - rest) - 6);
            if (!derived_name) { ms_fail(b, "out of memory"); return; }
            if (pname) {
                ms_lower(pname);
                if (strcmp(pname, derived_name)) {
                    ms_fail(b, MS_DAMAGED, request);
                    return;
                }
            }
            pname = derived_name;
        }
        if (!ptype) ptype = ms_strndup(x, rest, (size_t)(slash - rest));
        else if (_strnicmp(ptype, rest, (size_t)(slash - rest)) || ptype[slash - rest]) {
            ms_fail(b, MS_DAMAGED, request);
            return;
        }
        f->is_decl = 1;
        f->reg = rest;
        f->rank = ms_rank(ptype);
        f->is_sedef = f->rank == SH_MODSERVE_RANK_SEDEF;
    } else {
        if (!ptype) ptype = ms_strdup(x, "file");
        if (pname) ms_lower(pname);
        else pname = (char *)request;
    }
    if (!ptype || !pname) { ms_fail(b, "out of memory"); return; }
    f->ptype = ptype;
    f->pname = pname;
    /* a file the product names by its bytes' hash (a look's image, an SDK decl) is one by its shape alone: it is not
     * derived yet while the index is built, and ms_open derives it when first asked */
    f->product = f->is_restore && (sh_mb_product_hashed(request) || ms_product_request(request));
    /* Namespace: new names live under mods/<salt>/ (sh_mb_salt_paths_check); raw files and skins decls may sit
     * deeper, below a folder of their own. */
    if (!f->is_shadow && !f->is_restore) {
        char ns[96];
        int inside;
        _snprintf_s(ns, sizeof ns, _TRUNCATE, "mods/%s/", b->id);
        if (f->is_decl && _stricmp(ptype, "skins")) inside = !strncmp(f->pname, ns, strlen(ns));
        else if (!_stricmp(ptype, "soundBank")) {
            /* A bank lives in the one folder Wwise lists, so its namespace is its stem <salt>_<rest>
             * (sh_mb_bank_stem). */
            char stem[SH_MB_BANK_STEM_MAX + 1], bid[80];
            size_t k;
            _snprintf_s(bid, sizeof bid, _TRUNCATE, "%s_", b->id);
            k = strlen(bid);
            inside = sh_mb_bank_stem(request, stem, sizeof stem) && !_strnicmp(stem, bid, k);
        } else {
            const char *subject = f->is_decl ? f->pname : request;
            char mid[100];
            _snprintf_s(mid, sizeof mid, _TRUNCATE, "/%s", ns);
            inside = !strncmp(subject, ns, strlen(ns)) || strstr(subject, mid) != NULL;
        }
        if (!inside) {
            ms_fail(b, "'%s' is outside this mod's own files and is not a game file it changes", request);
            return;
        }
    }
    {
        /* a composition's file is its blob in the content cache; a mod folder's is in the folder */
        char *disk = b->view ? sh_composition_view_file(b->dir, blob) : sh_mb_payload_path(b->dir, path), *p;
        for (p = disk; p && *p; ++p) if (*p == '/') *p = '\\';
        f->disk = disk ? ms_strdup(x, disk) : NULL;
        free(disk);
        if (!f->disk) { ms_fail(b, "out of memory"); return; }
    }
    x->nfiles++;
}

/* ------------------------------------------------------------------ requirements */

/* requirements: the builder's canonical text (sh_mb_requirements_canonical)
 * is the only reading of the author's value, so the index and the bundle hash
 * see the same cvars and lines. No cvar or command is known here by name. */
static void ms_parse_requirements(ms_index *x, ms_bundle *b, const char *v, const char *ve)
{
    char *cause = NULL, *key;
    size_t key_cap;
    char *canon = sh_mb_requirements_canonical(v, (size_t)(ve - v), &cause);
    ms_json o;
    const char *mv, *mve;
    if (!canon) {
        ms_fail(b, "%s", cause ? cause : "requirements could not be read (out of memory)");
        free(cause);
        return;
    }
    b->req_text = ms_strdup(x, canon);
    free(canon);
    if (!b->req_text) { ms_fail(b, "out of memory"); return; }
    /* Any key of the text fits a buffer as long as the text. */
    key_cap = strlen(b->req_text) + 1;
    key = (char *)ms_alloc(x, key_cap);
    if (!key) { ms_fail(b, "out of memory"); return; }
    o.p = b->req_text;
    o.e = b->req_text + strlen(b->req_text);
    if (!ms_jenter(&o, '{')) { ms_fail(b, "requirements could not be read"); return; }
    while (!b->cause && ms_jnext(&o, '}')) {
        ms_json c;
        if (!ms_jmember(&o, key, key_cap, &mv, &mve)) { ms_fail(b, "requirements could not be read"); return; }
        c.p = mv;
        c.e = mve;
        if (!strcmp(key, "cvars")) {
            int n = 0;
            ms_json k = c;
            if (ms_jenter(&k, '{')) while (ms_jnext(&k, '}')) {
                if (!ms_jmember(&k, key, key_cap, &mv, &mve)) break;
                n++;
            }
            if (!n) continue;
            b->req_cvars = (ms_req_cvar *)ms_alloc(x, sizeof(ms_req_cvar) * (size_t)n);
            if (!b->req_cvars) { ms_fail(b, "out of memory"); return; }
            if (ms_jenter(&c, '{')) while (b->req_ncvars < n && ms_jnext(&c, '}')) {
                ms_req_cvar *r = &b->req_cvars[b->req_ncvars];
                if (!ms_jmember(&c, key, key_cap, &mv, &mve)) break;
                r->name = ms_strdup(x, key);
                r->value = ms_jstr(x, mv, mve, MS_ANY_SIZE);
                if (!r->name || !r->value) { ms_fail(b, "out of memory"); return; }
                b->req_ncvars++;
            }
        } else if (!strcmp(key, "commands")) {
            if (!ms_jenter(&c, '{')) continue;
            while (ms_jnext(&c, '}')) {
                const char **lines;
                int *count, n = 0;
                ms_json a, k;
                if (!ms_jmember(&c, key, key_cap, &mv, &mve)) break;
                if (!strcmp(key, "activate")) { count = &b->req_nact; }
                else if (!strcmp(key, "deactivate")) { count = &b->req_ndeact; }
                else continue;
                a.p = k.p = mv;
                a.e = k.e = mve;
                if (ms_jenter(&k, '[')) while (ms_jnext(&k, ']')) { k.p = ms_jskip(k.p, k.e); n++; }
                if (!n) continue;
                lines = (const char **)ms_alloc(x, sizeof(char *) * (size_t)n);
                if (!lines) { ms_fail(b, "out of memory"); return; }
                if (ms_jenter(&a, '[')) while (*count < n && ms_jnext(&a, ']')) {
                    const char *sv = a.p, *se = ms_jskip(a.p, a.e);
                    a.p = se;
                    lines[*count] = ms_jstr(x, sv, se, MS_ANY_SIZE);
                    if (!lines[*count]) { ms_fail(b, "out of memory"); return; }
                    (*count)++;
                }
                if (count == &b->req_nact) b->req_act = lines;
                else b->req_deact = lines;
            }
        }
    }
}

/* Map scope: a shadow the editor needs before any map is open (its decl types and movies); a bundle shadowing
 * one is "always" unless its mod.json says otherwise. */
static int ms_editor_time(const char *request)
{
    return sh_mb_editor_time(request);
}

/* A file at one of DOOM's own names (a binary replacement, a decl edit, an editor tweak or a generated registry).
 * It serves only where a row declares its mod (an editor tweak, local, everywhere), so it never pulls the mod
 * into a map, its listing or its save. */
static int ms_doom_shadow(const ms_file *f)
{
    return f->is_shadow;
}

/* A growable text for the "extra" object. */
typedef struct ms_text { char *p; size_t n, cap; int oom; } ms_text;

static void ms_text_put(ms_text *t, const char *s, size_t n)
{
    if (t->oom) return;
    if (t->n + n + 1 > t->cap) {
        size_t cap = t->cap ? t->cap * 2 : 1024;
        char *grown;
        while (cap < t->n + n + 1) cap *= 2;
        grown = (char *)realloc(t->p, cap);
        if (!grown) { t->oom = 1; return; }
        t->p = grown;
        t->cap = cap;
    }
    memcpy(t->p + t->n, s, n);
    t->n += n;
    t->p[t->n] = 0;
}

/* Trim ASCII spaces in place (arena text). */
static char *ms_trim(char *s)
{
    char *e;
    if (!s) return s;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') ++s;
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
    return s;
}

/* The author keys the builder refuses (the same set as modbundle.c mb_retired_key). */
static const char *const g_ms_retired[] = { "id", "key", "shadows", "stock", "scope", "player", "extends", "replaces",
                                            "legacy", "composes", "schema", NULL };

/* Index the author document and its matching build manifest. The build already verified file hashes. */
static void ms_parse_bundle(ms_index *x, ms_bundle *b)
{
    char *path, key[64];
    unsigned char *text;
    char *manifest = NULL, *manifest_salt = NULL;
    size_t len = 0, manifest_len = 0;
    sh_json_kind kind;
    sh_json_error err = { 0, NULL };
    ms_json c;
    const char *v, *ve, *files_v = NULL, *files_e = NULL, *stock_v = NULL, *stock_e = NULL, *req_v = NULL, *req_e = NULL;
    const char *block_v = NULL, *block_e = NULL, *shadows_v = NULL, *shadows_e = NULL, *retired = NULL;
    const char *editor_member = NULL, *editor_end = NULL;
    char **shadows = NULL, *salt = NULL, *name = NULL, *state_cause = NULL;
    int nshadows = 0, cshadows = 0, i, k, members = 0, block_object = 0, script_node = 0;
    double format = -1, manifest_format = -1, built = 0;
    ms_text extra = { NULL, 0, 0, 0 };
    if (!(path = sh_textf("%s\\mod.json", b->dir))) { ms_fail(b, "out of memory"); return; }
    if (b->view) {
        if ((text = (unsigned char *)malloc(b->view->mod_len + 1)) != NULL) {
            memcpy(text, b->view->mod, b->view->mod_len);
            text[len = b->view->mod_len] = 0;
        }
    } else
    text = b->place ? sh_mb_read_file(path, MS_ANY_SIZE, &len) : (unsigned char *)sh_mb_read_editor_source(b->dir, &len);
    if (!text) {
        char *pkg = sh_textf("%s\\package.json", b->dir);
        char *cause = !b->place && g_build_cause ? g_build_cause(b->dir) : NULL;
        if (cause) ms_fail(b, "%s", cause);
        else if (ms_file_size(path) >= 0)
            ms_fail(b, "The mod's author files could not be read. Check mod.json and editor/, then press Refresh.");
        else if (pkg && ms_file_size(pkg) >= 0) ms_fail(b, SH_MB_EARLIER);
        else ms_fail(b, "This folder has no mod.json. Add one (New mod writes an example) and press Refresh.");
        free(cause);
        free(pkg);
        free(path);
        return;
    }
    free(path);
    if (!sh_json_validate_ex((const char *)text, len, MS_JSON_DEPTH, &kind, &err) || kind != SH_JSON_OBJECT) {
        /* The store remembers why it refused the folder (sh_ms_build_cause). */
        sh_modserve_build_cause_fn cause_fn = g_build_cause;
        char *last = cause_fn && b->dir ? cause_fn(b->dir) : NULL;
        if (last) ms_fail(b, "not built: %s", last);
        else ms_fail(b, "mod.json has a mistake near character %zu (%s). Fix it and press Refresh.", err.offset,
                     err.reason ? err.reason : "it is not an object");
        free(last);
        free(text);
        return;
    }
    c.p = (const char *)text;
    c.e = c.p + len;
    if (len >= 3 && text[0] == 0xEF && text[1] == 0xBB && text[2] == 0xBF) c.p += 3;
    ms_jenter(&c, '{');
    while (ms_jnext(&c, '}')) {
        const char *ks = c.p;
        if (!ms_jmember(&c, key, sizeof key, &v, &ve)) break;
        for (k = 0; !retired && g_ms_retired[k]; ++k) if (!strcmp(key, g_ms_retired[k])) retired = g_ms_retired[k];
        if (!strcmp(key, "name")) name = ms_jstr(x, v, ve, MS_ANY_SIZE);
        else if (!strcmp(key, "requirements")) { req_v = v; req_e = ve; }
        else if (!strcmp(key, SH_MB_BLOCK_KEY)) { block_v = v; block_e = ve; }
        else if (!strcmp(key, "author") || !strcmp(key, "homepage")) continue;
        else if (!strcmp(key, "editor")) { editor_member = ks; editor_end = ve; }
        else {
            /* Everything else is the author's, kept for the readers of
             * "extra" (strids.c, modhud.c, companions, scenes). */
            if (!strcmp(key, "hud") && v < ve && *v == '{') {
                ms_json h = { v, ve };
                char hk[64];
                const char *hv, *hve;
                if (ms_jenter(&h, '{')) while (ms_jnext(&h, '}')) {
                    if (!ms_jmember(&h, hk, sizeof hk, &hv, &hve)) break;
                    if (!strcmp(hk, "schema") && !retired) retired = "hud.schema";
                }
            }
            ms_text_put(&extra, members++ ? "," : "{", 1);
            ms_text_put(&extra, ks, (size_t)(ve - ks));
        }
    }
    if (block_v) {
        ms_json o = { block_v, block_e };
        if (ms_jenter(&o, '{')) {
            block_object = 1;
            while (ms_jnext(&o, '}')) {
                if (!ms_jmember(&o, key, sizeof key, &v, &ve)) break;
                if (!strcmp(key, "format")) { if (!ms_jnum(v, ve, &format)) format = -1; }
                else if (!strcmp(key, "salt")) salt = ms_jstr(x, v, ve, 32);
            }
        }
    }
    if (format == SH_MB_FORMAT && salt && sh_salt_valid(salt, strlen(salt))) {
        if (!b->view) manifest = sh_mb_read_manifest_file(b->dir, &manifest_len);
        else if ((manifest = (char *)malloc(b->view->build_len + 1)) != NULL) {
            memcpy(manifest, b->view->build, b->view->build_len);
            manifest[manifest_len = b->view->build_len] = 0;
        }
    }
    if (manifest) {
        ms_json o = { manifest, manifest + manifest_len };
        if (!sh_json_validate_ex(manifest, manifest_len, MS_JSON_DEPTH, &kind, &err) || kind != SH_JSON_OBJECT) {
            ms_fail(b, "The mod's build data is damaged. Press Refresh to build it again.");
        } else if (ms_jenter(&o, '{')) {
            while (ms_jnext(&o, '}')) {
                if (!ms_jmember(&o, key, sizeof key, &v, &ve)) break;
                if (!strcmp(key, "format")) { if (!ms_jnum(v, ve, &manifest_format)) manifest_format = -1; }
                else if (!strcmp(key, "salt")) manifest_salt = ms_jstr(x, v, ve, 32);
                else if (!strcmp(key, "build")) b->hash = ms_jstr(x, v, ve, 64);
                else if (!strcmp(key, "files")) { files_v = v; files_e = ve; }
                else if (!strcmp(key, "stock")) { stock_v = v; stock_e = ve; }
                else if (!strcmp(key, "shadows")) { shadows_v = v; shadows_e = ve; }
                else if (!strcmp(key, "cause")) {
                    /* Any cause stops the build serving. */
                    state_cause = ms_jstr(x, v, ve, MS_ANY_SIZE);
                    if (!state_cause)
                        state_cause = (char *)"The mod's build data is damaged. Press Refresh to build "
                                              "the mod again.";
                }
                else if (!strcmp(key, "built")) { if (!ms_jnum(v, ve, &built)) built = 0; }
                else if (!strcmp(key, "registries") && v < ve && *v == '{') b->registries = ms_strndup(x, v, (size_t)(ve - v));
                else if (!strcmp(key, "spelled")) b->spelled = ms_jstr(x, v, ve, 32);
                else if (!strcmp(key, "units_of") && v < ve && *v == '[') {
                    /* a composition of units (modunit.h): the unit a miss is reported for is its first */
                    ms_json a = { v, ve };
                    if (ms_jenter(&a, '[') && ms_jnext(&a, ']')) b->unit = ms_jstr(x, a.p, ms_jskip(a.p, a.e), 64);
                }
                else if (!strcmp(key, "scripts") && v < ve && *v == '{') {
                    /* "node": true, a script registers an input: the mod gets its Script node row. */
                    ms_json s = { v, ve };
                    const char *sv, *sve;
                    if (ms_jenter(&s, '{')) while (ms_jnext(&s, '}')) {
                        if (!ms_jmember(&s, key, sizeof key, &sv, &sve)) break;
                        if (!strcmp(key, "node") && sve - sv == 4 && !memcmp(sv, "true", 4)) script_node = 1;
                    }
                }
                else if (!strcmp(key, "edits") && v < ve && *v == '[') {
                    b->edits = ms_strndup(x, v, (size_t)(ve - v));
                    b->edits_len = b->edits ? (size_t)(ve - v) : 0;
                }
            }
        }
    }
    if (manifest && (!manifest_salt || !salt || strcmp(salt, manifest_salt) || manifest_format != SH_MB_FORMAT))
        ms_fail(b, "The mod's build data does not match this mod. Press Refresh to build it again.");
    salt = ms_trim(salt);
    b->id = salt;
    if (members && !extra.oom && salt && sh_salt_valid(salt, strlen(salt))) {
        size_t en = 0;
        ms_text_put(&extra, "}", 1);
        if (!extra.oom) {
            char *engine = sh_ma_json(salt, extra.p, extra.n, sh_strkey_is_edit, &en);
            if (engine) { free(extra.p); extra.p = engine; extra.n = en; extra.cap = en + 1; }
            else if (en == (size_t)-1) extra.oom = 1;
            extra.n--;
        }
    }
    /* Editor IDs are literal even when they begin with an asset folder such as "materials/". */
    if (editor_member) {
        ms_text_put(&extra, members++ ? "," : "{", 1);
        ms_text_put(&extra, editor_member, (size_t)(editor_end - editor_member));
    }
    if (members) {
        ms_text_put(&extra, "}", 1);
        if (!extra.oom) b->extra = ms_strndup(x, extra.p, extra.n);
        if (!b->extra) ms_fail(b, "out of memory");
    }
    free(extra.p);
    b->name = ms_trim(name);
    b->installed_at = built;
    /* The shape check follows the order of the builder's sh_mb_descriptor_state_why; an unsupported shape gets
     * the builder's one sentence. */
    if ((block_v && (!block_object || format != (double)SH_MB_FORMAT)) || retired) ms_fail(b, SH_MB_EARLIER);
    else if (block_v && (!salt || !sh_salt_valid(salt, strlen(salt))))
        ms_fail(b, "The part of mod.json Snapmap+ writes is damaged. Delete the \"" SH_MB_BLOCK_KEY "\" block and press "
                "Refresh to build the mod again.");
    else if (!block_v) {
        /* A fresh folder: the store's scan salts and builds a root folder; a composition is only ever written
         * built. */
        sh_modserve_build_cause_fn cause_fn = g_build_cause;
        if (b->place) ms_fail(b, "this map content folder is damaged; Snapmap+ makes it again the next time its map loads");
        else {
            char *last = cause_fn && b->dir ? cause_fn(b->dir) : NULL;
            if (last) ms_fail(b, "not built: %s", last);
            else ms_fail(b, "not built yet (Refresh in the Mods tab builds it)");
            free(last);
        }
    }
    else if (state_cause && state_cause[0]) ms_fail(b, "not built: %s", state_cause);
    else if (!b->hash || !ms_valid_hash((char *)b->hash)) ms_fail(b, "not built yet (Refresh in the Mods tab builds it)");
    if (!b->id) b->id = "";
    if (!b->cause && !files_v && !stock_v) ms_fail(b, "The mod's build lists no files. Press Refresh to build it again.");
    if (shadows_v && !b->cause) {
        ms_json a = { shadows_v, shadows_e };
        if (ms_jenter(&a, '[')) while (ms_jnext(&a, ']')) {
            const char *sv = a.p, *se = ms_jskip(a.p, a.e);
            char *s = ms_jstr(x, sv, se, MS_ANY_SIZE);
            a.p = se;
            if (!s) continue;
            if (!ms_grow((void **)&shadows, &cshadows, nshadows + 1, sizeof(char *))) { ms_fail(b, "out of memory"); break; }
            ms_lower(s);
            shadows[nshadows++] = s;
        }
    }
    if (req_v && !b->cause) ms_parse_requirements(x, b, req_v, req_e);
    if (nshadows > 1) qsort(shadows, (size_t)nshadows, sizeof(char *), ms_str_cmp);
    if (!b->cause) {
        int pass;
        b->first_file = x->nfiles;
        for (pass = 0; pass < 2 && !b->cause; ++pass) {
            ms_json a;
            a.p = pass ? stock_v : files_v;
            a.e = pass ? stock_e : files_e;
            if (!a.p) continue;
            if (ms_jenter(&a, '[')) while (!b->cause && ms_jnext(&a, ']')) {
                ms_json one = { a.p, ms_jskip(a.p, a.e) };
                a.p = one.e;
                ms_parse_file(x, b, &one, shadows, nshadows, pass);
            }
        }
        b->file_count = x->nfiles - b->first_file;
        for (i = b->first_file; i < b->first_file + b->file_count; ++i) {
            const ms_file *f = &x->files[i];
            b->total += f->size;   /* a pointer's is 0 */
            if (f->is_sedef && !f->is_shadow) b->has_rows = 1;
            if (f->is_shadow && !f->is_restore) {
                b->has_shadows = 1;
                if (!b->scope_editor && ms_editor_time(f->request)) b->scope_editor = f->request;
            }
        }
    }
    free(shadows);
    free(manifest);
    free(text);
    /* Sizes only; hashes were verified at the build and install. */
    for (i = b->first_file; !b->cause && i < b->first_file + b->file_count; ++i) {
        ms_file *f = &x->files[i];
        long long got;
        if (f->stock) continue;   /* resolved against the installed game at install, read when served */
        got = ms_file_size(f->disk);
        if (got == (long long)f->size) continue;
        b->stale_files = 1;
        if (got < 0 && b->place)
            ms_fail(b, "%s is missing from the content cache. Load the map again while online to fetch it.",
                    f->path ? f->path : f->request);
        else if (got < 0)
            ms_fail(b, "%s is missing from the folder. Put it back, or press Refresh to build the mod without it.",
                    f->path ? f->path : f->request);
        else ms_fail(b, "size mismatch: '%s' is %lld bytes, its build records %llu", f->request, got,
                     (unsigned long long)f->size);
    }
    if (script_node && !b->cause) ms_script_node_row(x, b);
    if (!b->cause) ms_sdk_entity_rows(x, b);
}

/* ------------------------------------------------------------------ the Script node row */

/* The "categoryNameTag" of the first Toybox row the bundle adds, into out
 * ("" when it adds none): the mod's Script node joins the mod's own category. */
static void ms_row_category(const ms_index *x, const ms_bundle *b, char *out, size_t cap)
{
    int i;
    out[0] = 0;
    for (i = b->first_file; i < b->first_file + b->file_count && i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        unsigned char *text;
        size_t len = 0;
        const char *p, *q;
        if (!f->is_sedef || f->is_shadow || f->stock) continue;
        text = ms_read_whole(f->disk, MS_ANY_SIZE, &len);
        if (!text) continue;
        p = strstr((const char *)text, "categoryNameTag");
        if (p) p = strchr(p, '"');
        q = p ? strchr(p + 1, '"') : NULL;
        if (p && q && (size_t)(q - p - 1) < cap && !memchr(p + 1, '\n', (size_t)(q - p - 1))) {
            memcpy(out, p + 1, (size_t)(q - p - 1));
            out[q - p - 1] = 0;
        }
        HeapFree(GetProcessHeap(), 0, text);
        if (out[0]) return;
    }
}

/* Append `s` as the body of a JSON string (quotes not included). */
static void ms_text_jstr(ms_text *t, const char *s)
{
    for (; *s; ++s) {
        unsigned char c = (unsigned char)*s;
        char esc[8];
        if (c == '"' || c == '\\') { esc[0] = '\\'; esc[1] = (char)c; ms_text_put(t, esc, 2); }
        else if (c < 0x20) { _snprintf_s(esc, sizeof esc, _TRUNCATE, "\\u%04x", c); ms_text_put(t, esc, 6); }
        else ms_text_put(t, (const char *)&c, 1);
    }
}

static void ms_extra_add_string_pairs(ms_index *x, ms_bundle *b,
                                      const char *const *keys, const char *const *texts, int count)
{
    ms_text ins = { NULL, 0, 0, 0 }, out = { NULL, 0, 0, 0 };
    const char *e = b->extra, *at = NULL;
    const char *pre = "", *post = "";
    int i, n = 0;
    char probe[128];
    if (!keys || !texts || count <= 0) return;
    for (i = 0; i < count; ++i) {
        if (!keys[i] || !keys[i][0] || !texts[i]) continue;
        _snprintf_s(probe, sizeof probe, _TRUNCATE, "\"%s\"", keys[i]);
        if (e && strstr(e, probe)) continue;
        if (n++) ms_text_put(&ins, ",", 1);
        ms_text_put(&ins, "\"", 1);
        ms_text_jstr(&ins, keys[i]);
        ms_text_put(&ins, "\":\"", 3);
        ms_text_jstr(&ins, texts[i]);
        ms_text_put(&ins, "\"", 1);
    }
    if (!n || ins.oom) { free(ins.p); return; }
    if (!e) {
        ms_text_put(&out, "{\"strings\":{\"en\":{", 18);
        ms_text_put(&out, ins.p, ins.n);
        ms_text_put(&out, "}}}", 3);
    } else {
        ms_json c = { e, e + strlen(e) };
        char key[64];
        const char *v, *ve, *sv = NULL, *sve = NULL;
        if (ms_jenter(&c, '{')) while (ms_jnext(&c, '}')) {
            if (!ms_jmember(&c, key, sizeof key, &v, &ve)) break;
            if (!strcmp(key, "strings")) { sv = v; sve = ve; }
        }
        if (!sv) {
            const char *close = e + strlen(e);
            while (close > e && close[-1] != '}') --close;
            if (close <= e) { free(ins.p); return; }
            at = close - 1;
            pre = ms_jws(e + 1, at) < at ? ",\"strings\":{\"en\":{" : "\"strings\":{\"en\":{";
            post = "}}";
        } else if (*sv != '{') {
            ms_log("bundle '%s': its \"strings\" is not an object, so generated row titles were skipped", b->id);
            free(ins.p);
            return;
        } else {
            ms_json s = { sv, sve };
            const char *ev = NULL, *eve = NULL;
            if (ms_jenter(&s, '{')) while (ms_jnext(&s, '}')) {
                if (!ms_jmember(&s, key, sizeof key, &v, &ve)) break;
                if (!strcmp(key, "en")) { ev = v; eve = ve; }
            }
            if (ev && *ev == '{') {
                at = ev + 1;
                post = *ms_jws(at, eve) == '}' ? "" : ",";
            } else if (!ev) {
                at = sv + 1;
                pre = "\"en\":{";
                post = *ms_jws(at, sve) == '}' ? "}" : "},";
            } else {
                ms_log("bundle '%s': its \"strings\".\"en\" is not an object, so generated row titles were skipped", b->id);
                free(ins.p);
                return;
            }
        }
        ms_text_put(&out, e, (size_t)(at - e));
        ms_text_put(&out, pre, strlen(pre));
        ms_text_put(&out, ins.p, ins.n);
        ms_text_put(&out, post, strlen(post));
        ms_text_put(&out, at, strlen(at));
    }
    free(ins.p);
    if (!out.oom && out.p) b->extra = ms_strndup(x, out.p, out.n);
    else ms_log("bundle '%s': out of memory naming generated rows", b->id);
    free(out.p);
}

/* The row's English strings joined into the bundle's "extra" strings.en
 * (strids.c reads them there), each only where the author has not written
 * that key. */
static void ms_extra_add_strings(ms_index *x, ms_bundle *b, const sh_script_node_row *row)
{
    const char *keys[SH_SCRIPT_NODE_ROW_STRINGS];
    const char *texts[SH_SCRIPT_NODE_ROW_STRINGS];
    int i;
    for (i = 0; i < row->nstrings && i < SH_SCRIPT_NODE_ROW_STRINGS; ++i) {
        keys[i] = row->string_key[i];
        texts[i] = row->string_text[i];
    }
    ms_extra_add_string_pairs(x, b, keys, texts, i);
}

/* One generated decl as a served file of the bundle: its bytes written once under
 * cache\served\files\ by their own hash, as rewritten files are (ms_serve_rewritten),
 * so every reader opens it from disk. */
static int ms_add_generated_needs(ms_index *x, ms_bundle *b, const char *request, const char *text,
                                  const char *const *need_types, const char *const *need_names, int need_count)
{
    char *path, blob[SH_MB_HASH_HEX + 1], *p;
    const char *rest, *slash;
    size_t len, n;
    const char *type;
    ms_file *f;
    int i;
    if (!request || !text || strncmp(request, "generated/decls/", 16)) return 0;
    rest = request + 16;
    slash = strchr(rest, '/');
    len = strlen(text);
    n = strlen(rest);
    if (!slash || n < 6) return 0;
    /* Do not overwrite a hand-authored or earlier-generated file at the same request path in this bundle. */
    for (i = b->first_file; i < x->nfiles; ++i) {
        if (x->files[i].request && !_stricmp(x->files[i].request, request)) return 1;
    }
    sh_mb_sha256_hex(text, len, blob);
    if (!(path = sh_textf("%s\\served\\files\\%.16s.decl", x->cache, blob))) return 0;
    for (p = path; *p; ++p) if (*p == '/') *p = '\\';
    if (!ms_write_served(path, (const unsigned char *)text, len) ||
        !ms_grow((void **)&x->files, &x->cfiles, x->nfiles + 1, sizeof(ms_file))) {
        free(path);
        return 0;
    }
    f = &x->files[x->nfiles];
    memset(f, 0, sizeof *f);
    f->bundle = (int)(b - x->bundles);
    f->request = ms_strdup(x, request);
    f->disk = ms_strdup(x, path);
    free(path);
    f->blob = ms_strdup(x, blob);
    f->size = (uint64_t)len;
    type = sh_mb_decl_type(rest, (size_t)(slash - rest));
    f->ptype = type ? type : ms_strndup(x, rest, (size_t)(slash - rest));
    f->pname = ms_strndup(x, slash + 1, n - (size_t)(slash - rest) - 6);
    if (!f->request || !f->disk || !f->blob || !f->ptype || !f->pname) return 0;
    f->reg = f->request + 16;
    f->is_decl = 1;
    f->rank = ms_rank(f->ptype);
    f->is_sedef = f->rank == SH_MODSERVE_RANK_SEDEF;
    f->alt_of = -1;
    f->need_first = x->nneeds;
    f->need_count = 0;
    for (i = 0; i < need_count; ++i) {
        char *nn;
        const char *nt;
        if (!need_types || !need_names || !need_types[i] || !need_names[i] || !need_names[i][0]) continue;
        nn = ms_strdup(x, need_names[i]);
        nt = ms_strdup(x, need_types[i]);
        if (!nn || !nt || !ms_grow((void **)&x->needs, &x->cneeds, x->nneeds + 1, sizeof(ms_need))) return 0;
        ms_lower(nn);
        x->needs[x->nneeds].type = nt;
        x->needs[x->nneeds].name = nn;
        x->needs[x->nneeds].file = -1;
        x->needs[x->nneeds].blocked = NULL;
        x->nneeds++;
        f->need_count++;
    }
    x->nfiles++;
    if (f->is_sedef && !f->is_shadow) b->has_rows = 1;
    return 1;
}

static int ms_add_generated(ms_index *x, ms_bundle *b, const char *request, const char *text, const char *need_type,
                            const char *need_name)
{
    if (need_type && need_name)
        return ms_add_generated_needs(x, b, request, text, &need_type, &need_name, 1);
    return ms_add_generated_needs(x, b, request, text, NULL, NULL, 0);
}

/* A mod whose scripts register an input serves its Script node row (script_node.h): the entityDef
 * mods/<salt>/script and its Toybox row, made from the salt, name and category. Neither is written into the
 * author's folder or the build hash, so every machine holding the build serves the same row. */
static void ms_script_node_row(ms_index *x, ms_bundle *b)
{
    sh_script_node_row row;
    char category[96], def_name[96];
    int before = x->nfiles, needs_before = x->nneeds;
    if (!x->root || !x->root[0] || !b->id || !b->id[0]) return;
    ms_row_category(x, b, category, sizeof category);
    if (!sh_script_node_row_make(b->id, b->name, category, &row)) {
        ms_log("bundle '%s': its Script node could not be made (out of memory)", b->id);
        return;
    }
    _snprintf_s(def_name, sizeof def_name, _TRUNCATE, "mods/%s/" SH_SCRIPT_NODE_LEAF, b->id);
    if (!ms_add_generated(x, b, row.def_path, row.def_text, NULL, NULL) ||
        !ms_add_generated(x, b, row.row_path, row.row_text, "entityDef", def_name)) {
        x->nfiles = before;
        x->nneeds = needs_before;
        ms_log("bundle '%s': its Script node could not be served (the serving cache could not be "
               "written)", b->id);
    } else {
        b->file_count = x->nfiles - b->first_file;
        b->has_rows = 1;
        ms_extra_add_strings(x, b, &row);
    }
    sh_script_node_row_free(&row);
}

typedef struct ms_sdk_rows_ctx {
    ms_index   *x;
    ms_bundle  *b;
    char      **keys;
    char      **texts;
    int         nstrings;
    int         cstrings;
} ms_sdk_rows_ctx;

static int ms_sdk_rows_add_decl(void *vctx, const sh_modserve_gen_decl *decl)
{
    ms_sdk_rows_ctx *ctx = (ms_sdk_rows_ctx *)vctx;
    if (!ctx || !decl || !decl->request || !decl->text) return 0;
    return ms_add_generated_needs(ctx->x, ctx->b, decl->request, decl->text,
                                  decl->need_types, decl->need_names, decl->need_count);
}

static int ms_sdk_rows_add_string(void *vctx, const char *key, const char *text)
{
    ms_sdk_rows_ctx *ctx = (ms_sdk_rows_ctx *)vctx;
    char *kc, *tc;
    if (!ctx || !key || !key[0] || !text) return 0;
    if (ctx->nstrings == ctx->cstrings) {
        int nc = ctx->cstrings ? ctx->cstrings * 2 : 16;
        char **nk = (char **)realloc(ctx->keys, (size_t)nc * sizeof *nk);
        char **nt = nk ? (char **)realloc(ctx->texts, (size_t)nc * sizeof *nt) : NULL;
        if (!nk || !nt) {
            if (nk) ctx->keys = nk;
            return 0;
        }
        ctx->keys = nk;
        ctx->texts = nt;
        ctx->cstrings = nc;
    }
    kc = _strdup(key);
    tc = _strdup(text);
    if (!kc || !tc) { free(kc); free(tc); return 0; }
    ctx->keys[ctx->nstrings] = kc;
    ctx->texts[ctx->nstrings] = tc;
    ctx->nstrings++;
    return 1;
}

static void ms_sdk_entity_rows(ms_index *x, ms_bundle *b)
{
    sh_modserve_entity_rows_fn fn = (sh_modserve_entity_rows_fn)InterlockedCompareExchangePointer(
        (PVOID volatile *)&g_entity_rows_provider, NULL, NULL);
    int orig_end, i;
    char category[96];
    ms_sdk_rows_ctx ctx;
    if (!fn || !x || !b || !b->id || !b->id[0] || !x->cache || !x->cache[0]) return;
    orig_end = b->first_file + b->file_count;
    if (orig_end > x->nfiles) orig_end = x->nfiles;
    ms_row_category(x, b, category, sizeof category);
    memset(&ctx, 0, sizeof ctx);
    ctx.x = x;
    ctx.b = b;
    for (i = b->first_file; i < orig_end; ++i) {
        /* Copy fields before callbacks because ms_add_generated_needs may realloc x->files. */
        const char *req = x->files[i].request;
        const char *disk = x->files[i].disk;
        const char *ptype = x->files[i].ptype;
        uint64_t fsize = x->files[i].size;
        int skip = !x->files[i].is_decl || x->files[i].is_shadow || x->files[i].stock ||
                   !ptype || strcmp(ptype, "entityDef") != 0 || !req || !disk ||
                   fsize == 0 || fsize > 512 * 1024;
        unsigned char *raw;
        size_t len = 0;
        if (skip) continue;
        raw = ms_read_whole(disk, 512 * 1024, &len);
        if (!raw || !len) {
            if (raw) HeapFree(GetProcessHeap(), 0, raw);
            continue;
        }
        fn(b->id, b->name, category, req, (const char *)raw, len,
           ms_sdk_rows_add_decl, ms_sdk_rows_add_string, &ctx);
        HeapFree(GetProcessHeap(), 0, raw);
    }
    b->file_count = x->nfiles - b->first_file;
    if (ctx.nstrings > 0) {
        ms_extra_add_string_pairs(x, b, (const char *const *)ctx.keys,
                                  (const char *const *)ctx.texts, ctx.nstrings);
    }
    for (i = 0; i < ctx.nstrings; ++i) {
        free(ctx.keys[i]);
        free(ctx.texts[i]);
    }
    free(ctx.keys);
    free(ctx.texts);
}

/* "<name>.staging-<pid>" or "<name>.old-<pid>", the suffix last (modlibrary.c's
 * work folders); a mod named "doom.old-school" is not one. */
static int ms_work_suffix(const char *name, const char *tag)
{
    const char *at = NULL, *p;
    for (p = strstr(name, tag); p; p = strstr(p + 1, tag)) at = p;
    if (!at) return 0;
    at += strlen(tag);
    if (!*at) return 0;
    for (; *at; at++) if (*at < '0' || *at > '9') return 0;
    return 1;
}

/* A child folder of `dir` the walk looks at, in UTF-8; 0 to skip it (a file,
 * a reparse point, a hidden folder, a name that is not valid Unicode, install
 * staging). */
static char *ms_walk_child(const WIN32_FIND_DATAW *fd, const char *rel)
{
    char *name;
    if (!(fd->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (fd->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return NULL;
    if (fd->cFileName[0] == L'.') return NULL;
    if (!(name = sh_mb_utf8(fd->cFileName))) {
        ms_log("a folder in %s skipped: its name is not valid Unicode; rename it", rel && rel[0] ? rel : "the store");
        return NULL;
    }
    if (ms_work_suffix(name, ".staging-") || ms_work_suffix(name, ".old-")) { free(name); return NULL; }
    return name;
}

/* The serving side of the store's walk (modlibrary.c): every folder under the store root holding mod.json (or a
 * refused package.json), at any depth; a folder without one is entered, a mod folder is not. The scan only
 * reads, salting and building are the store's (ms_sync). */
typedef struct ms_scan_item {
    char *dir, *rel;         /* the folder and its path below the root, a bundle's name (malloc'd) */
    const char *place;       /* its area (SH_MODSERVE_CONTENT for compositions; index arena), NULL at the root */
    int kind;                /* MS_SCAN_FOLDER: list it; MS_SCAN_CHILD: a folder found in a listing */
    int top;                 /* a child of the store root itself */
} ms_scan_item;
#define MS_SCAN_FOLDER 0
#define MS_SCAN_CHILD  1
typedef struct ms_scan_list { ms_scan_item *d; size_t n, cap; } ms_scan_list;

static int ms_scan_push(ms_scan_list *l, char *dir, char *rel, const char *place, int kind, int top)
{
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 16;
        ms_scan_item *g = (ms_scan_item *)realloc(l->d, cap * sizeof *g);
        if (!g) { free(dir); free(rel); return 0; }
        l->d = g;
        l->cap = cap;
    }
    l->d[l->n].dir = dir;
    l->d[l->n].rel = rel;
    l->d[l->n].place = place;
    l->d[l->n].kind = kind;
    l->d[l->n].top = top;
    l->n++;
    return 1;
}

/* Push every child folder of `at` as MS_SCAN_CHILD items, last first, so they
 * come off the stack in the listing's order. */
static void ms_scan_list_folder(const ms_scan_item *at, ms_scan_list *stack)
{
    char *pattern = sh_textf("%s\\*", at->dir);
    wchar_t *wpattern = pattern ? sh_mb_wpath(pattern) : NULL;
    WIN32_FIND_DATAW fd;
    HANDLE h = wpattern ? FindFirstFileW(wpattern, &fd) : INVALID_HANDLE_VALUE;
    size_t first = stack->n, a, z;
    free(pattern);
    free(wpattern);
    while (h != INVALID_HANDLE_VALUE) {
        char *name = ms_walk_child(&fd, at->rel);
        if (name && at->place && (strlen(name) != SH_MODSERVE_HASH_HEX ||
                                  strspn(name, "0123456789abcdef") != SH_MODSERVE_HASH_HEX)) {
            free(name);
            name = NULL;
        }
        if (name) {
            char *sub = sh_textf("%s\\%s", at->dir, name);
            char *subrel = at->rel && at->rel[0] ? sh_textf("%s\\%s", at->rel, name) : _strdup(name);
            if (sub && subrel) ms_scan_push(stack, sub, subrel, at->place, MS_SCAN_CHILD, at->top);
            else { free(sub); free(subrel); }
            free(name);
        }
        if (!FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
    }
    for (a = first, z = stack->n; z > a + 1; a++, z--) {
        ms_scan_item t = stack->d[a];
        stack->d[a] = stack->d[z - 1];
        stack->d[z - 1] = t;
    }
}

/* One child folder: a mod, or an organizing folder. */
static void ms_scan_child(ms_index *x, ms_scan_item *at, ms_scan_list *stack)
{
    const char *leaf = strrchr(at->rel, '\\') ? strrchr(at->rel, '\\') + 1 : at->rel;
    char *probe;
    int is_mod, mark_files = x->nfiles, mark_needs = x->nneeds;
    ms_bundle *b;
    sh_composition_view view;
    int virtual_row = 0;
    memset(&view, 0, sizeof view);
    if (at->place) {
        /* A composition (composition_path.h) has no folder of files: its sidecar names its view. One written under
         * other builder rules waits for the cache to compose it again. */
        mpj *side = sh_composition_side(at->dir);
        char *vp = sh_composition_current(side) ? sh_composition_view_path(at->dir, side) : NULL;
        virtual_row = vp && sh_composition_view_read(vp, &view) && view.mod && view.build;
        free(vp);
        mpj_free(side);
        if (!virtual_row) { sh_composition_view_free(&view); return; }   /* nothing of the row is here */
        goto bundle;
    }
    /* The top-level mods\maps\ folder is never read. */
    if (at->top && !_stricmp(leaf, SH_MODSERVE_RETIRED_PLACES)) return;
    probe = sh_textf("%s\\mod.json", at->dir);
    is_mod = probe && ms_file_size(probe) >= 0;
    free(probe);
    if (!is_mod) {
        probe = sh_textf("%s\\package.json", at->dir);
        is_mod = probe && ms_file_size(probe) >= 0;
        free(probe);
    }
    if (!is_mod) {
        /* Not a mod folder: an organizing folder, listed next. */
        if (ms_scan_push(stack, at->dir, at->rel, at->place, MS_SCAN_FOLDER, 0)) at->dir = at->rel = NULL;
        return;
    }
bundle:
    if (!ms_grow((void **)&x->bundles, &x->cbundles, x->nbundles + 1, sizeof(ms_bundle))) {
        sh_composition_view_free(&view);
        return;
    }
    b = &x->bundles[x->nbundles++];
    memset(b, 0, sizeof *b);
    b->dir = ms_strdup(x, at->dir);
    b->folder = ms_strdup(x, at->rel);
    b->place = at->place;
    b->first_file = x->nfiles;
    b->view = virtual_row ? &view : NULL;
    if (!b->dir || !b->folder) { ms_fail(b, "out of memory"); }
    else ms_parse_bundle(x, b);
    b->view = NULL;
    sh_composition_view_free(&view);
    if (!b->cause && b->place && !strcmp(b->place, SH_MODSERVE_CONTENT)) {
        /* A composition (modcache.h) is named by its composition hash, its folder's name: the hash a pinned map row
         * names. */
        b->hash = ms_strdup(x, leaf);
    }
    if (b->cause) {
        /* Failure isolation: drop this bundle's rows, keep everything else. */
        x->nfiles = mark_files;
        x->nneeds = mark_needs;
        b->file_count = 0;
        ms_log("bundle '%s' skipped: %s", at->rel, b->cause);
    } else b->admitted = 1;
}

static void ms_scan_folder(ms_index *x, const char *top)
{
    ms_scan_list stack = { NULL, 0, 0 };
    ms_scan_item root;
    root.dir = _strdup(top);
    root.rel = _strdup("");
    root.place = NULL;
    root.kind = MS_SCAN_FOLDER;
    root.top = 1;
    if (!root.dir || !root.rel) { free(root.dir); free(root.rel); return; }
    ms_scan_list_folder(&root, &stack);
    free(root.dir);
    free(root.rel);
    /* The content cache's compositions (modcache.h): each folder of cache\content\served is one map row's units, a
     * bundle of the content area, served only for a map that declares it. */
    {
        ms_scan_item served;
        const char *area = ms_strdup(x, SH_MODSERVE_CONTENT);
        size_t first = stack.n, i;
        served.dir = sh_textf("%s\\content\\served", x->cache);
        served.rel = sh_text("served");
        served.place = area;
        served.kind = MS_SCAN_FOLDER;
        served.top = 0;
        if (served.dir && served.rel && area) {
            ms_scan_list_folder(&served, &stack);
            for (i = first; i < stack.n; i++) stack.d[i].place = area;
        }
        free(served.dir);
        free(served.rel);
    }
    while (stack.n) {
        ms_scan_item at = stack.d[--stack.n];
        if (at.kind == MS_SCAN_FOLDER) ms_scan_list_folder(&at, &stack);
        else ms_scan_child(x, &at, &stack);
        free(at.dir);
        free(at.rel);
    }
    free(stack.d);
}

/* 1 when bundles a and b sit in the same area (both at the root, or both compositions). */
static int ms_same_area(const ms_bundle *a, const ms_bundle *b)
{
    if (!a->place || !b->place) return !a->place && !b->place;
    return !_stricmp(a->place, b->place);
}

/* One build per salt at the root: of two admitted folders of one salt the one built first keeps it (built
 * time, then folder path) and the other serves nothing until the store's next scan. Compositions are one per
 * map row. Runs before ms_resolve. */
static void ms_one_per_area(ms_index *x)
{
    int i, k;
    for (i = 0; i < x->nbundles; ++i) {
        ms_bundle *b = &x->bundles[i];
        if (!b->admitted) continue;
        for (k = 0; k < x->nbundles; ++k) {
            const ms_bundle *o = &x->bundles[k];
            int first;
            if (k == i || !o->admitted || strcmp(o->id, b->id) || !ms_same_area(o, b)) continue;
            if (b->place && !strcmp(b->place, SH_MODSERVE_CONTENT)) break;   /* compositions: one per map row */
            first = o->installed_at != b->installed_at ? o->installed_at < b->installed_at : _stricmp(o->folder, b->folder) < 0;
            if (!first) continue;
            ms_fail(b, "it is a copy of your folder %s; Refresh in the Mods tab makes it a new mod",
                    o->folder);
            b->admitted = 0;
            b->file_count = 0;
            ms_log("bundle '%s' skipped: %s", b->folder, b->cause);
            break;
        }
    }
}

/* ------------------------------------------------------------------ conflicts and table */

typedef struct ms_key { const char *key; int file; int alias; } ms_key;

static int ms_key_cmp(const void *a, const void *b)
{
    const ms_key *x = (const ms_key *)a, *y = (const ms_key *)b;
    int c = strcmp(x->key, y->key);
    if (c) return c;
    if (x->alias != y->alias) return x->alias - y->alias;
    return x->file - y->file;
}

static int ms_newer(const ms_index *x, int a, int b)   /* bundle a newer than bundle b */
{
    const ms_bundle *ba = &x->bundles[a], *bb = &x->bundles[b];
    if (ba->installed_at != bb->installed_at) return ba->installed_at > bb->installed_at;
    return strcmp(ba->folder, bb->folder) > 0;
}

/* Of two builds of one salt, the one that serves with no map declaring it: the root folder's over a
 * composition, else the newer. */
static int ms_preferred(const ms_index *x, int a, int b)
{
    const ms_bundle *ba = &x->bundles[a], *bb = &x->bundles[b];
    if ((ba->place == NULL) != (bb->place == NULL) && ba->id && bb->id && !strcmp(ba->id, bb->id)) return ba->place == NULL;
    return ms_newer(x, a, b);
}

/* Decl list composition: several mods shadow one stock list decl to append entries. When every provider's text
 * parses in the assignment grammar (`key = value;`, `key { }`) or the bare md6Def/animWeb one (`key value`,
 * `key [name] { }`) and the texts differ only in lists (`num = N;` plus `item[i]`) or bags (blocks repeating a
 * key), the winner's text is served with the others' missing entries appended and lists renumbered; any other
 * difference keeps the winner's bytes (a union, no removal). A `key = value` keeps its ';' only if its source
 * had one: md6Def meshKits pairs have none and the engine's parser refuses an added one. */

#define MC_DEPTH 32

typedef struct mc_node {
    const char *key; size_t key_n;
    const char *val; size_t val_n;        /* scalar value text, quotes included; NULL for a block */
    struct mc_node **kids; int nkids, ckids;
    int block, eq;
    int semi;                             /* the source statement ended in ';' */
} mc_node;

typedef struct mc_arena { struct mc_arena *next; size_t used; char data[16384]; } mc_arena;
typedef struct mc_ctx { mc_arena *arena; int failed; int conv; } mc_ctx;   /* conv: the winner's ';' convention */

static void *mc_alloc(mc_ctx *c, size_t n)
{
    mc_arena *a = c->arena;
    n = (n + 7u) & ~(size_t)7u;
    if (n > sizeof a->data) { c->failed = 1; return NULL; }
    if (!a || sizeof a->data - a->used < n) {
        mc_arena *k = (mc_arena *)malloc(sizeof *k);
        if (!k) { c->failed = 1; return NULL; }
        k->next = a; k->used = 0;
        c->arena = a = k;
    }
    a->used += n;
    return a->data + a->used - n;
}

static void mc_free(mc_ctx *c)
{
    mc_arena *a, *n;
    for (a = c->arena; a; a = n) { n = a->next; free(a); }
    c->arena = NULL;
}

static int mc_add_kid(mc_ctx *c, mc_node *parent, mc_node *kid)
{
    if (parent->nkids == parent->ckids) {
        int cap = parent->ckids ? parent->ckids * 2 : 8;
        mc_node **k = (mc_node **)mc_alloc(c, sizeof(mc_node *) * (size_t)cap);
        if (!k) return 0;
        if (parent->nkids) memcpy(k, parent->kids, sizeof(mc_node *) * (size_t)parent->nkids);
        parent->kids = k;
        parent->ckids = cap;
    }
    parent->kids[parent->nkids++] = kid;
    return 1;
}

enum { MC_END, MC_WORD, MC_STR, MC_LB, MC_RB, MC_EQ, MC_SEMI, MC_GROUP, MC_BAD };
typedef struct mc_tok { int kind; const char *p; size_t n; } mc_tok;
typedef struct mc_lex { const char *t; size_t len, pos; } mc_lex;

static mc_tok mc_next(mc_lex *l)
{
    mc_tok k = { MC_END, NULL, 0 };
    const char *t = l->t;
    size_t i = l->pos, len = l->len;
    for (;;) {
        while (i < len && (t[i] == ' ' || t[i] == '\t' || t[i] == '\r' || t[i] == '\n')) i++;
        if (i + 1 < len && t[i] == '/' && t[i + 1] == '/') { while (i < len && t[i] != '\n') i++; continue; }
        if (i + 1 < len && t[i] == '/' && t[i + 1] == '*') {
            i += 2;
            while (i + 1 < len && !(t[i] == '*' && t[i + 1] == '/')) i++;
            i = i + 2 <= len ? i + 2 : len;
            continue;
        }
        break;
    }
    if (i >= len) { l->pos = len; return k; }
    k.p = t + i;
    switch (t[i]) {
    case '"':
        for (++i; i < len && t[i] != '"' && t[i] != '\n'; ++i) {}
        if (i >= len || t[i] != '"') { k.kind = MC_BAD; break; }
        ++i;
        k.kind = MC_STR;
        break;
    case '{': k.kind = MC_LB; ++i; break;
    case '}': k.kind = MC_RB; ++i; break;
    case '=': k.kind = MC_EQ; ++i; break;
    case ';': k.kind = MC_SEMI; ++i; break;
    case '(': {
        int depth = 0;
        for (; i < len; ++i) {
            if (t[i] == '(') depth++;
            else if (t[i] == ')' && --depth == 0) { ++i; break; }
            else if (t[i] == '{' || t[i] == '}' || t[i] == ';') { depth = -1; break; }
        }
        k.kind = depth == 0 ? MC_GROUP : MC_BAD;
        break;
    }
    default: {
        size_t s = i;
        while (i < len && !strchr(" \t\r\n{}=;\"()", t[i])) i++;
        k.kind = i > s ? MC_WORD : MC_BAD;
        if (i == s) i++;
        break;
    }
    }
    k.n = (size_t)(t + i - k.p);
    l->pos = i;
    return k;
}

static mc_tok mc_peek(mc_lex *l)
{
    size_t at = l->pos;
    mc_tok k = mc_next(l);
    l->pos = at;
    return k;
}

/* Statements up to the closing brace (consumed). */
static int mc_parse_block(mc_ctx *c, mc_lex *l, mc_node *parent, int depth)
{
    if (depth > MC_DEPTH) return 0;
    for (;;) {
        mc_tok key = mc_next(l), t;
        mc_node *n;
        if (key.kind == MC_RB) return 1;
        if (key.kind != MC_WORD && key.kind != MC_STR) return 0;
        n = (mc_node *)mc_alloc(c, sizeof *n);
        if (!n) return 0;
        memset(n, 0, sizeof *n);
        n->key = key.p;
        n->key_n = key.n;
        t = mc_next(l);
        if (t.kind == MC_EQ) { n->eq = 1; t = mc_next(l); }
        if (!n->eq && (t.kind == MC_WORD || t.kind == MC_STR) && mc_peek(l).kind == MC_LB) {
            /* A named block: `anim "clip" { ... }`. The name is part of the key. */
            n->key_n = (size_t)(t.p + t.n - n->key);
            t = mc_next(l);
        }
        if (t.kind == MC_LB) {
            n->block = 1;
            if (!mc_parse_block(c, l, n, depth + 1)) return 0;
        } else if (t.kind == MC_WORD || t.kind == MC_STR || t.kind == MC_GROUP) {
            n->val = t.p;
            n->val_n = t.n;
        } else if (t.kind == MC_RB && !n->eq) {
            /* A bare member before the closing brace: `{ "MD6_WEIGHTGROUP_ALL" }`. */
            n->val = t.p;
            n->val_n = 0;
            l->pos = (size_t)(t.p - l->t);
        } else return 0;
        if (mc_peek(l).kind == MC_SEMI) { mc_next(l); n->semi = 1; }
        if (!mc_add_kid(c, parent, n)) return 0;
    }
}

static mc_node *mc_parse(mc_ctx *c, const char *text, size_t len)
{
    mc_lex l = { text, len, 0 };
    mc_node *root = (mc_node *)mc_alloc(c, sizeof *root);
    if (!root) return NULL;
    memset(root, 0, sizeof *root);
    root->block = 1;
    if (mc_next(&l).kind != MC_LB || !mc_parse_block(c, &l, root, 0) || mc_next(&l).kind != MC_END) return NULL;
    return root;
}

typedef struct mc_buf { char *p; size_t n, cap; int failed; } mc_buf;

static void mc_put(mc_buf *b, const char *s, size_t n)
{
    if (b->failed) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 4096;
        char *g;
        while (cap < b->n + n + 1) cap *= 2;
        g = (char *)realloc(b->p, cap);
        if (!g) { b->failed = 1; return; }
        b->p = g;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

static int mc_key_is(const mc_node *n, const char *word)
{
    size_t w = strlen(word);
    return n->key_n == w && !_strnicmp(n->key, word, w);
}

/* item[<digits>] */
static int mc_is_item(const mc_node *n)
{
    size_t i;
    if (n->key_n < 7 || _strnicmp(n->key, "item[", 5) || n->key[n->key_n - 1] != ']') return 0;
    for (i = 5; i + 1 < n->key_n; ++i) if (n->key[i] < '0' || n->key[i] > '9') return 0;
    return 1;
}

static int mc_is_list(const mc_node *n)
{
    int i, num = 0;
    if (!n->block) return 0;
    for (i = 0; i < n->nkids; ++i) {
        const mc_node *k = n->kids[i];
        if (mc_key_is(k, "num") && !k->block) { num++; continue; }
        if (!mc_is_item(k)) return 0;
    }
    return num == 1;
}

static void mc_indent(mc_buf *b, int depth) { int i; for (i = 0; i < depth; ++i) mc_put(b, "\t", 1); }

/* Serialise `n`'s members at `depth`; lists are renumbered. A `key = value`
 * statement ends in ';' when its source did, and always in the canonical text. */
static void mc_write_members(mc_buf *b, const mc_node *n, int depth, int canon)
{
    int i, item = 0, list = mc_is_list(n);
    char tmp[48];
    if (list) {
        int count = 0, semi = canon;
        for (i = 0; i < n->nkids; ++i)
            if (!mc_key_is(n->kids[i], "num")) count++;
            else semi |= n->kids[i]->semi;
        mc_indent(b, depth);
        _snprintf_s(tmp, sizeof tmp, _TRUNCATE, "num = %d%s\n", count, semi ? ";" : "");
        mc_put(b, tmp, strlen(tmp));
    }
    for (i = 0; i < n->nkids; ++i) {
        const mc_node *k = n->kids[i];
        if (list && mc_key_is(k, "num")) continue;
        mc_indent(b, depth);
        if (list) {
            _snprintf_s(tmp, sizeof tmp, _TRUNCATE, "item[%d]", item++);
            mc_put(b, tmp, strlen(tmp));
        } else mc_put(b, k->key, k->key_n);
        if (k->block) {
            mc_put(b, k->eq ? " = {\n" : " {\n", k->eq ? 5 : 3);
            mc_write_members(b, k, depth + 1, canon);
            mc_indent(b, depth);
            mc_put(b, "}\n", 2);
        } else if (k->eq) {
            mc_put(b, " = ", 3);
            mc_put(b, k->val, k->val_n);
            if (canon || k->semi) mc_put(b, ";\n", 2);
            else mc_put(b, "\n", 1);
        } else {
            if (k->val_n) { mc_put(b, " ", 1); mc_put(b, k->val, k->val_n); }
            mc_put(b, "\n", 1);
        }
    }
}

/* The canonical text of one node (for equality and identity). Malloc'd. */
static char *mc_text(const mc_node *n, size_t *len)
{
    mc_buf b = { NULL, 0, 0, 0 };
    if (n->block) { mc_put(&b, "{\n", 2); mc_write_members(&b, n, 1, 1); mc_put(&b, "}", 1); }
    else mc_put(&b, n->val, n->val_n);
    if (b.failed) { free(b.p); return NULL; }
    if (len) *len = b.n;
    return b.p ? b.p : _strdup("");
}

static int mc_equal(const mc_node *a, const mc_node *b)
{
    char *x, *y;
    int eq;
    if (a->block != b->block) return 0;
    if (!a->block) return a->val_n == b->val_n && !memcmp(a->val, b->val, a->val_n);
    x = mc_text(a, NULL);
    y = mc_text(b, NULL);
    eq = x && y && !strcmp(x, y);
    free(x);
    free(y);
    return eq;
}

/* The key word alone (`anim` of `anim "clip"`). */
static size_t mc_word_n(const mc_node *n)
{
    size_t i = 0;
    while (i < n->key_n && n->key[i] != ' ' && n->key[i] != '\t') i++;
    return i;
}

static int mc_same_word(const mc_node *a, const mc_node *b)
{
    size_t x = mc_word_n(a), y = mc_word_n(b);
    return x == y && !_strnicmp(a->key, b->key, x);
}

/* A list item's identity: a scalar's value, or a block's first scalar member. */
static char *mc_identity(const mc_node *n)
{
    int i;
    if (n->block && mc_word_n(n) != n->key_n) {
        /* A named block is its key and name. */
        char *s = (char *)malloc(n->key_n + 1);
        if (!s) return NULL;
        memcpy(s, n->key, n->key_n);
        s[n->key_n] = 0;
        for (char *p = s; p < s + mc_word_n(n); ++p) *p = ms_fold(*p);
        return s;
    }
    if (n->block)
        for (i = 0; i < n->nkids; ++i)
            if (!n->kids[i]->block) {
                const mc_node *k = n->kids[i];
                char *s = (char *)malloc(k->key_n + k->val_n + 2);
                if (!s) return NULL;
                memcpy(s, k->key, k->key_n);
                s[k->key_n] = '=';
                memcpy(s + k->key_n + 1, k->val, k->val_n);
                s[k->key_n + k->val_n + 1] = 0;
                for (char *p = s; p < s + k->key_n; ++p) *p = ms_fold(*p);
                return s;
            }
    return mc_text(n, NULL);
}

static int mc_count_key(const mc_node *n, const mc_node *like)
{
    int i, c = 0;
    for (i = 0; i < n->nkids; ++i)
        if (n->kids[i]->key_n == like->key_n && !_strnicmp(n->kids[i]->key, like->key, like->key_n)) c++;
    return c;
}

/* The ';' convention of the first `key = value` statement under `n`: 1 with
 * a terminator, 0 without, -1 when `n` holds none. */
static int mc_find_conv(const mc_node *n)
{
    int i, v;
    for (i = 0; i < n->nkids; ++i)
        if (!n->kids[i]->block && n->kids[i]->eq) return n->kids[i]->semi;
    for (i = 0; i < n->nkids; ++i)
        if (n->kids[i]->block && (v = mc_find_conv(n->kids[i])) >= 0) return v;
    return -1;
}

static void mc_set_conv(mc_node *n, int conv)
{
    int i;
    if (!n->block) { if (n->eq) n->semi = conv; return; }
    for (i = 0; i < n->nkids; ++i) mc_set_conv(n->kids[i], conv);
}

/* Append `item` to `parent` in the terminator convention of the block it
 * joins, or the winner's when that block holds no `key = value`. */
static int mc_append(mc_ctx *c, mc_node *parent, mc_node *item)
{
    int conv = mc_find_conv(parent);
    mc_set_conv(item, conv >= 0 ? conv : c->conv);
    return mc_add_kid(c, parent, item);
}

/* Merge `other` into `base`; 0 when they disagree outside lists. *added
 * counts the list items appended. */
static int mc_merge(mc_ctx *c, mc_node *base, const mc_node *other, int *added)
{
    int i, k;
    if (mc_is_list(base) && mc_is_list(other)) {
        for (i = 0; i < other->nkids; ++i) {
            const mc_node *it = other->kids[i];
            char *id;
            int found = -1;
            if (mc_key_is(it, "num")) continue;
            id = mc_identity(it);
            if (!id) return 0;
            for (k = 0; k < base->nkids && found < 0; ++k) {
                char *bid;
                if (mc_key_is(base->kids[k], "num")) continue;
                bid = mc_identity(base->kids[k]);
                if (!bid) { free(id); return 0; }
                if (!strcmp(id, bid)) found = k;
                free(bid);
            }
            free(id);
            if (found >= 0) {
                if (!mc_equal(base->kids[found], it)) return 0;   /* one entry, two meanings */
                continue;
            }
            if (!mc_append(c, base, (mc_node *)it)) return 0;
            (*added)++;
        }
        return 1;
    }
    if (mc_is_list(base) || mc_is_list(other)) return 0;
    if (mc_equal(base, other)) return 1;
    for (i = 0; i < other->nkids; ++i) {
        const mc_node *o = other->kids[i];
        mc_node *b = NULL;
        int bag = o->block && !o->eq && (mc_count_key(other, o) != 1 || mc_count_key(base, o) != 1 ||
                                         mc_word_n(o) != o->key_n);
        if (bag) {
            /* A bag entry (`anim "clip" { }`, `alias { }`) is matched among the base entries of its key word:
             * a key repeating within one text by its whole text, a unique named block by key and name.
             * A key the winner lacks is new, so two new clips with the same rows are two entries. */
            int exact = mc_count_key(other, o) > 1 || mc_count_key(base, o) > 1;
            char *id = exact ? mc_text(o, NULL) : mc_identity(o);
            int found = -1, same_word = 0;
            if (!id) return 0;
            for (k = 0; k < base->nkids && found < 0; ++k) {
                char *bid;
                if (!base->kids[k]->block || base->kids[k]->eq || !mc_same_word(base->kids[k], o)) continue;
                same_word++;
                bid = exact ? mc_text(base->kids[k], NULL) : mc_identity(base->kids[k]);
                if (!bid) { free(id); return 0; }
                if (!strcmp(id, bid)) found = k;
                free(bid);
            }
            free(id);
            if (found >= 0) {
                if (base->kids[found]->key_n != o->key_n || _strnicmp(base->kids[found]->key, o->key, o->key_n)) return 0;
                if (!mc_merge(c, base->kids[found], o, added)) return 0;
                continue;
            }
            if (!same_word && base->nkids) return 0;   /* nothing of this kind in the winner: not a bag it holds */
            if (!mc_append(c, base, (mc_node *)o)) return 0;
            (*added)++;
            continue;
        }
        if (mc_count_key(other, o) != 1 || mc_count_key(base, o) > 1) return 0;
        for (k = 0; k < base->nkids; ++k)
            if (base->kids[k]->key_n == o->key_n && !_strnicmp(base->kids[k]->key, o->key, o->key_n)) { b = base->kids[k]; break; }
        if (!b) return 0;   /* a member only one text has: an edit this cannot place without the stock text */
        if (b->block && o->block) { if (!mc_merge(c, b, o, added)) return 0; }
        else if (!mc_equal(b, o)) return 0;
    }
    /* Members only the base has are a disagreement, unless they are bag entries of a key word the other text also
     * holds or the other's block is empty (the stock `aliases { }`), which holds nothing to disagree with. */
    for (k = 0; k < base->nkids; ++k) {
        int found = 0;
        const mc_node *bk = base->kids[k];
        for (i = 0; i < other->nkids && !found; ++i)
            found = bk->key_n == other->kids[i]->key_n && !_strnicmp(bk->key, other->kids[i]->key, other->kids[i]->key_n);
        if (found) continue;
        if (bk->block && !bk->eq) {
            if (!other->nkids) continue;
            for (i = 0; i < other->nkids && !found; ++i)
                found = other->kids[i]->block && !other->kids[i]->eq && mc_same_word(bk, other->kids[i]);
        }
        if (!found) return 0;
    }
    return 1;
}

/* Compose texts[0] (the winner) with the others. Returns the composed text
 * (malloc'd, *len set) with *added list items appended, or NULL when the
 * texts cannot be composed. */
static char *ms_compose(const unsigned char *const *texts, const size_t *lens, int n, size_t *len, int *added)
{
    mc_ctx c = { NULL, 0 };
    mc_node *base;
    mc_buf out = { NULL, 0, 0, 0 };
    int i;
    *added = 0;
    *len = 0;
    base = mc_parse(&c, (const char *)texts[0], lens[0]);
    if (base && (c.conv = mc_find_conv(base)) < 0) c.conv = 0;
    for (i = 1; base && i < n; ++i) {
        mc_node *o = mc_parse(&c, (const char *)texts[i], lens[i]);
        if (!o || !mc_merge(&c, base, o, added)) base = NULL;
    }
    if (base && !c.failed) {
        mc_put(&out, "{\n", 2);
        mc_write_members(&out, base, 1, 0);
        mc_put(&out, "}\n", 2);
    }
    mc_free(&c);
    if (!base || c.failed || out.failed) { free(out.p); return NULL; }
    *len = out.n;
    return out.p;
}

static int ms_static_before(const ms_index *x, int a, int b);

static const ov_baked_decl_t *ms_baked_tile(const char *request)
{
    for (size_t i = 0; i < sizeof g_ov_baked_decls / sizeof *g_ov_baked_decls; i++)
        if (!strcmp(request, g_ov_baked_decls[i].name)) return &g_ov_baked_decls[i];
    return NULL;
}

/* Stock editor declarations are whole author copies. A field a mod left at its stock value claims nothing. */
static char *ms_compose_editor(const ms_index *x, const int *files, int n, size_t *len)
{
    const char *request = x->files[files[0]].request;
    unsigned char *stock = NULL;
    size_t slen = 0;
    unsigned long long size = 0;
    char sha[SH_MB_HASH_HEX + 1], *text = NULL;
    sh_dt_source *src = NULL;
    int *order = NULL, used = 0;
    sh_dt *tree;
    const ov_baked_decl_t *baked = ms_baked_tile(request);
    if (!baked && (sh_mb_stock_identify(request, sha, &size) != SH_MB_STOCK_OK ||
        sh_mb_stock_read(request, sha, &stock, &slen, request, NULL) != SH_MB_STOCK_OK)) return NULL;
    const char *base = baked ? baked->text : (const char *)stock;
    if (baked) slen = baked->len;
    src = (sh_dt_source *)calloc((size_t)n, sizeof *src);
    order = (int *)malloc((size_t)n * sizeof *order);
    if (!src || !order) goto done;
    for (int i = 0; i < n; i++) {
        int j = i, f = files[i];
        while (j && ms_static_before(x, x->files[f].bundle, x->files[order[j-1]].bundle)) {
            order[j] = order[j-1];
            j--;
        }
        order[j] = f;
    }
    for (int i = 0; i < n; i++) {
        const ms_file *f = &x->files[order[i]];
        const ms_bundle *b = &x->bundles[f->bundle];
        char cause[SH_DT_CAUSE_CAP], *one, *array;
        unsigned char *raw;
        size_t rlen, el;
        if (used && !strcmp(b->id, src[used-1].key)) continue;
        raw = ms_file_raw(f, &rlen);
        if (!raw) goto done;
        one = sh_dt_diff(request, base, slen, (const char *)raw, rlen, NULL, cause, sizeof cause);
        HeapFree(GetProcessHeap(), 0, raw);
        if (!one) goto done;
        el = strlen(one);
        array = (char *)malloc(el + 3);
        if (!array) { free(one); goto done; }
        array[0] = '['; memcpy(array + 1, one, el); array[el + 1] = ']'; array[el + 2] = 0;
        free(one);
        src[used].key = src[used].who = b->id;
        src[used].edits = array;
        src[used++].edits_len = el + 2;
    }
    tree = sh_dt_apply(request, base, slen, src, used, NULL, 0, NULL);
    if (tree) { text = sh_dt_text(tree, len); sh_dt_free(tree); }
done:
    for (int i = 0; i < used; i++) free((void *)src[i].edits);
    free(order);
    free(src);
    if (stock) HeapFree(GetProcessHeap(), 0, stock);
    return text;
}

/* The texts of `files[0..n)` composed in that order (ms_compose), skipping a file whose bytes an earlier one
 * carries; NULL when fewer than two texts differ or they do not compose (a file is not a decl or unreadable). */
static char *ms_compose_files(const ms_index *x, const int *files, int n, size_t *len, int *added)
{
    if (n > 1 && x->files[files[0]].is_decl && x->files[files[0]].is_shadow && ms_editor_time(x->files[files[0]].request)) {
        *len = 0;
        *added = 0;
        char *editor = ms_compose_editor(x, files, n, len);
        if (editor) return editor;
    }
    const unsigned char **texts = (const unsigned char **)calloc((size_t)(n ? n : 1), sizeof *texts);
    size_t *lens = (size_t *)calloc((size_t)(n ? n : 1), sizeof *lens);
    int nt = 0, k, q, ok = texts && lens;
    char *text = NULL;
    *added = 0;
    *len = 0;
    for (k = 0; k < n && ok; ++k) {
        const ms_file *f = &x->files[files[k]];
        int dup = 0;
        for (q = 0; q < k && !dup; ++q) {
            const ms_file *g = &x->files[files[q]];
            if (g->blob && f->blob && !strcmp(g->blob, f->blob)) dup = 1;
        }
        if (dup) continue;
        if (!f->is_decl || !(texts[nt] = ms_file_raw(f, &lens[nt]))) { ok = 0; break; }
        nt++;
    }
    if (ok && nt > 1) text = ms_compose(texts, lens, nt, len, added);
    for (q = 0; texts && q < nt; ++q) HeapFree(GetProcessHeap(), 0, (void *)texts[q]);
    free((void *)texts);
    free(lens);
    return text;
}

#ifdef SH_MODSERVE_TESTING
char *sh_modserve_test_compose(const char *const *texts, int n, int *added)
{
    const unsigned char *t[8];
    size_t l[8], len;
    int i;
    if (n < 1 || n > 8) return NULL;
    for (i = 0; i < n; ++i) { t[i] = (const unsigned char *)texts[i]; l[i] = strlen(texts[i]); }
    return ms_compose(t, l, n, &len, added);
}
#endif

/* Conflict winner: when several bundles provide one path with different bytes, the map decides among the bundles
 * it declares (ms_scope_compute), never by install time or folder. In order: 1. the provider with the fewest
 * needs no declared bundle provides; 2. the bytes most declared providers carry; 3. the order of the map's rows.
 * The static winner (the same rules over every admitted bundle, then the root build of a salt, then salt and
 * hash) serves only with map scope off and is the first candidate for a path no declared bundle provides. */

typedef struct ms_avail { char **keys; int n; } ms_avail;   /* sorted "type\x01name" and request keys of admitted files */

static int ms_pstr_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static int ms_avail_build(ms_index *x, ms_avail *av)
{
    int i, n = 0;
    av->n = 0;
    av->keys = (char **)malloc(sizeof(char *) * (size_t)(x->nfiles * 2 + 1));
    if (!av->keys) return 0;
    for (i = 0; i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        if (!x->bundles[f->bundle].admitted) continue;
        av->keys[n] = ms_pkey(x, f->ptype, f->pname);
        if (av->keys[n]) n++;
        av->keys[n++] = (char *)f->request;
    }
    qsort(av->keys, (size_t)n, sizeof(char *), ms_pstr_cmp);
    av->n = n;
    return 1;
}

static int ms_avail_has(const ms_avail *av, const char *key)
{
    return av->n && bsearch(&key, av->keys, (size_t)av->n, sizeof(char *), ms_pstr_cmp) != NULL;
}

static int ms_unresolved(const ms_index *x, const ms_avail *av, const ms_file *f)
{
    int k, missing = 0;
    for (k = 0; k < f->need_count; ++k) {
        const ms_need *nd = &x->needs[f->need_first + k];
        char *buf = ms_pkey_heap(nd->type, nd->name), *cand[SH_MB_NEED_REQUESTS];
        int c, nc, ok;
        ok = buf && ms_avail_has(av, buf);
        free(buf);
        nc = ok ? 0 : sh_mb_need_requests(nd->type, nd->name, cand, SH_MB_NEED_REQUESTS);
        for (c = 0; c < nc && !ok; ++c) ok = ms_avail_has(av, cand[c]);
        sh_mb_requests_free(cand, nc);
        if (!ok) missing++;
    }
    return missing;
}

/* The static tie-break: of two builds of one salt the root folder's (ms_preferred), else the salt, then the hash. */
static int ms_static_before(const ms_index *x, int a, int b)
{
    const ms_bundle *ba = &x->bundles[a], *bb = &x->bundles[b];
    int c;
    if (a == b) return 0;
    if (!strcmp(ba->id, bb->id)) return ms_preferred(x, a, b);
    c = strcmp(ba->id, bb->id);
    if (c) return c < 0;
    return strcmp(ba->hash, bb->hash) < 0;
}

/* Index of the winning key in keys[i..j), and the reason. */
static int ms_pick(const ms_index *x, const ms_avail *av, const ms_key *keys, int i, int j, const char **reason)
{
    /* Every provider takes part: past the stack's room the counts are allocated; without memory the first
     * provider wins, with a log line. */
    int k, best = i, s_unres[64], s_share[64], *unres = s_unres, *share = s_share, m = j - i, tie_un = 1, tie_sh = 1,
        tie_key = 1;
    if (m > 64) {
        unres = (int *)malloc(sizeof(int) * 2 * (size_t)m);
        if (!unres) {
            ms_log("out of memory: %s is served by its first provider", x->files[keys[i].file].request);
            *reason = "out of memory";
            return i;
        }
        share = unres + m;
    }
    for (k = 0; k < m; ++k) {
        const ms_file *f = &x->files[keys[i + k].file];
        int q;
        unres[k] = ms_unresolved(x, av, f);
        share[k] = 0;
        for (q = 0; q < m; ++q) {
            const ms_file *g = &x->files[keys[i + q].file];
            if (f->blob && g->blob && !strcmp(f->blob, g->blob)) share[k]++;
        }
    }
    for (k = 1; k < m; ++k) {
        const ms_file *f = &x->files[keys[i + k].file], *b = &x->files[keys[best].file];
        int kb = best - i;
        if (unres[k] != unres[kb]) { if (unres[k] < unres[kb]) best = i + k; continue; }
        if (share[k] != share[kb]) { if (share[k] > share[kb]) best = i + k; continue; }
        if (ms_static_before(x, f->bundle, b->bundle)) best = i + k;
    }
    for (k = 0; k < m; ++k) {
        const ms_file *f = &x->files[keys[i + k].file], *b = &x->files[keys[best].file];
        if (unres[k] != unres[best - i]) tie_un = 0;
        if (share[k] != share[best - i]) tie_sh = 0;
        if (strcmp(x->bundles[f->bundle].id, x->bundles[b->bundle].id)) tie_key = 0;
    }
    if (!tie_un) *reason = "its needs resolve against the installed mods where the others' do not";
    else if (!tie_sh) *reason = "most providers carry these bytes";
    else if (tie_key) *reason = "the root folder's build of its salt";
    else *reason = "no rule separates them; the first salt in name order (a map's rows decide while it is open)";
    if (unres != s_unres) free(unres);
    return best;
}

static int ms_conflict_cmp(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, ((const ms_conflict *)b)->request);
}

/* Map scope: the other providers of a path, recorded on its winner so the one the open map declares serves
 * (ms_scope_compute). Order: the static winner rules (`ordered` 1, different bytes), the root build first
 * (`ordered` 2, builds of one salt), else index order. Without memory the path keeps only its winner, logged. */
static void ms_record_alts(ms_index *x, const ms_avail *av, const ms_key *keys, int i, int j, int winner, int ordered)
{
    ms_key stack[64], *rest = j - i <= 64 ? stack : (ms_key *)malloc(sizeof(ms_key) * (size_t)(j - i));
    int k, m = 0;
    if (!rest) { ms_log("out of memory: %s is served by its first provider only", x->files[winner].request); return; }
    for (k = i; k < j; ++k) if (keys[k].file != winner) rest[m++] = keys[k];
    if (!m || !ms_grow((void **)&x->alts, &x->calts, x->nalts + m, sizeof(int))) { if (rest != stack) free(rest); return; }
    x->files[winner].alt_first = x->nalts;
    x->files[winner].alt_count = m;
    while (m > 0) {
        const char *why = NULL;
        int b = 0, q;
        if (ordered == 1 && av && m > 1) b = ms_pick(x, av, rest, 0, m, &why);
        else if (ordered == 2)
            for (q = 1; q < m; ++q) if (ms_preferred(x, x->files[rest[q].file].bundle, x->files[rest[b].file].bundle)) b = q;
        x->alts[x->nalts++] = rest[b].file;
        x->files[rest[b].file].alt_of = winner;
        memmove(&rest[b], &rest[b + 1], sizeof *rest * (size_t)(m - b - 1));
        m--;
    }
    if (rest != stack) free(rest);
}

/* Decide which files serve their request path. Returns 0 on allocation failure. */
static int ms_resolve(ms_index *x)
{
    ms_key *keys;
    int i, n = 0, logged = 0, avail_built = 0;
    int *superseded_by;
    ms_avail avail = { NULL, 0 };
    x->conflicts = x->composed = x->nconflict_list = x->nalts = 0;
    keys = (ms_key *)malloc(sizeof(ms_key) * (size_t)(x->nfiles ? x->nfiles : 1));
    superseded_by = (int *)malloc(sizeof(int) * (size_t)(x->nbundles ? x->nbundles : 1));
    if (!keys || !superseded_by) { free(keys); free(superseded_by); return 0; }
    for (i = 0; i < x->nbundles; ++i) superseded_by[i] = -1;
    for (i = 0; i < x->nfiles; ++i) {
        x->files[i].served = 0;
        x->files[i].body = NULL;
        x->files[i].body_len = 0;
        x->files[i].alt_first = x->files[i].alt_count = 0;
        x->files[i].alt_of = -1;
        x->files[i].scope_alt = -1;
        x->files[i].scope_last = -1;
        x->files[i].scope_body = NULL;
        x->files[i].scope_composed = NULL;
        x->files[i].scope_why = 0;
        if (x->bundles[x->files[i].bundle].admitted && !x->files[i].edit) { keys[n].key = x->files[i].request; keys[n].file = i; keys[n].alias = 0; n++; }
    }
    qsort(keys, (size_t)n, sizeof *keys, ms_key_cmp);
    for (i = 0; i < n;) {
        int j = i + 1, k, winner = keys[i].file, same_blob = 1, same_id = 1, any_shadow = 0, dup_in_bundle = 0;
        while (j < n && !strcmp(keys[j].key, keys[i].key)) ++j;
        for (k = i; k < j; ++k) {
            const ms_file *f = &x->files[keys[k].file], *w = &x->files[keys[i].file];
            any_shadow |= f->is_shadow;
            if (!f->blob || !w->blob || strcmp(f->blob, w->blob)) same_blob = 0;
            if (strcmp(x->bundles[f->bundle].id, x->bundles[w->bundle].id)) same_id = 0;
            if (k > i && f->bundle == x->files[keys[k - 1].file].bundle) dup_in_bundle = 1;
        }
        if (dup_in_bundle) {
            /* Not a conflict between bundles: the manifest itself is wrong. */
            for (k = i + 1; k < j; ++k)
                if (x->files[keys[k].file].bundle == x->files[keys[k - 1].file].bundle) {
                    ms_bundle *b = &x->bundles[x->files[keys[k].file].bundle];
                    ms_fail(b, "The mod's build data is damaged (a file is listed twice). Press Refresh "
                            "to build the mod again.");
                    b->admitted = 0;
                    ms_log("bundle '%s' skipped: %s", b->folder, b->cause);
                }
            free(keys); free(superseded_by);
            if (avail_built) free(avail.keys);
            return ms_resolve(x);   /* rare; restart without that bundle */
        }
        if (j - i == 1 || same_blob) {
            x->files[winner].served = 1;
            if (j - i > 1) ms_record_alts(x, NULL, keys, i, j, winner, 0);
        } else if (same_id) {
            /* Two builds of one salt (the root folder and a composition):
             * never a conflict. Each map serves the build it declares; the
             * root folder's is the static winner (no map open; ms_preferred). */
            for (k = i + 1; k < j; ++k)
                if (ms_preferred(x, x->files[keys[k].file].bundle, x->files[winner].bundle)) winner = keys[k].file;
            x->files[winner].served = 1;
            ms_record_alts(x, NULL, keys, i, j, winner, 2);
            for (k = i; k < j; ++k)
                if (keys[k].file != winner) superseded_by[x->files[keys[k].file].bundle] = x->files[winner].bundle;
        } else {
            ms_text who = { NULL, 0, 0, 0 };
            char *how;
            const char *reason = NULL;
            int pick, composed = 0, added = 0;
            ms_conflict *c;
            x->conflicts++;
            if (!avail_built) { if (!ms_avail_build(x, &avail)) { free(keys); free(superseded_by); return 0; } avail_built = 1; }
            pick = ms_pick(x, &avail, keys, i, j, &reason);
            winner = keys[pick].file;
            for (k = i; k < j; ++k) {
                const char *one = ms_label(&x->bundles[x->files[keys[k].file].bundle]);
                if (k > i) ms_text_put(&who, ", ", 2);
                ms_text_put(&who, one, strlen(one));
            }
            ms_text_put(&who, "", 1);
            /* Decls whose providers only add list entries are composed (the winner's text first). */
            {
                int *from = (int *)malloc(sizeof(int) * (size_t)(j - i)), nf = 0;
                if (from) {
                    size_t len = 0;
                    char *text;
                    from[nf++] = winner;
                    for (k = i; k < j; ++k) if (keys[k].file != winner) from[nf++] = keys[k].file;
                    text = ms_compose_files(x, from, nf, &len, &added);
                    if (text) {
                        unsigned char *body = (unsigned char *)ms_alloc(x, len ? len : 1);
                        if (body) {
                            memcpy(body, text, len);
                            x->files[winner].body = body;
                            x->files[winner].body_len = len;
                            composed = 1;
                        }
                        free(text);
                    }
                    free(from);
                } else ms_log("out of memory: %s is not composed with its other providers", x->files[winner].request);
            }
            x->files[winner].served = 1;
            if (any_shadow) ms_record_alts(x, &avail, keys, i, j, winner, 1);
            if (composed) {
                x->composed++;
                if (ms_editor_time(x->files[winner].request) && x->files[winner].is_shadow)
                    how = sh_text("composed the mods' editor edits against the game's declaration; the first salt wins a shared field");
                else how = sh_textf("composed: %d list entr%s of the other providers added to %s's text",
                               added, added == 1 ? "y" : "ies", ms_label(&x->bundles[x->files[winner].bundle]));
            } else how = sh_text(reason ? reason : "");
            if (ms_grow((void **)&x->conflict_list, &x->cconflict_list, x->nconflict_list + 1, sizeof(ms_conflict))) {
                c = &x->conflict_list[x->nconflict_list++];
                c->request = x->files[winner].request;
                c->providers = ms_strdup(x, who.p && !who.oom ? who.p : "");
                c->reason = ms_strdup(x, how ? how : "");
                c->winner = winner;
                c->count = j - i;
                c->composed = composed;
            }
            if (logged++ < MS_CONFLICT_LOGS) {
                if (composed && ms_editor_time(x->files[winner].request) && x->files[winner].is_shadow)
                    ms_log("conflict: editor edits of '%s' from %s: %s", keys[i].key, who.p && !who.oom ? who.p : "",
                           how ? how : "");
                else if (composed)
                    ms_log("conflict: %s '%s' is provided by %s; serving %s's text with the others' list entries "
                           "(%d added)", any_shadow ? "shadow" : "path", keys[i].key, who.p && !who.oom ? who.p : "",
                           ms_label(&x->bundles[x->files[winner].bundle]), added);
                else
                    ms_log("conflict: %s '%s' is provided by %s; serving %s (%s)", any_shadow ? "shadow" : "path",
                           keys[i].key, who.p && !who.oom ? who.p : "", ms_label(&x->bundles[x->files[winner].bundle]),
                           reason);
            }
            free(who.p);
            free(how);
        }
        i = j;
    }
    if (avail_built) free(avail.keys);
    if (logged > MS_CONFLICT_LOGS) ms_log("%d more conflicts not listed", logged - MS_CONFLICT_LOGS);
    for (i = 0; i < x->nbundles; ++i)
        if (superseded_by[i] >= 0)
            ms_log("mod %s: builds %.16s (%s) and %.16s (%s) both provide paths with other bytes; each map serves the "
                   "build it declares, and with no map open the root folder's (%.16s)", x->bundles[i].id, x->bundles[i].hash,
                   x->bundles[i].folder, x->bundles[superseded_by[i]].hash, x->bundles[superseded_by[i]].folder,
                   x->bundles[superseded_by[i]].hash);
    free(keys);
    free(superseded_by);
    return 1;
}

static uint32_t ms_pow2(uint32_t n)
{
    uint32_t c = 16;
    while (c < n * 2u) c <<= 1;
    return c;
}

static void ms_insert(ms_slot *slots, uint32_t mask, const char *key, int file)
{
    uint64_t h = ms_hash_folded(key, NULL);
    uint32_t i = (uint32_t)h & mask;
    while (slots[i].key) i = (i + 1) & mask;
    slots[i].h = h;
    slots[i].key = key;
    slots[i].file = file;
}

static int ms_find(const ms_slot *slots, uint32_t mask, const char *name)
{
    size_t len;
    uint64_t h;
    uint32_t i;
    if (!slots) return -1;
    h = ms_hash_folded(name, &len);
    for (i = (uint32_t)h & mask; slots[i].key; i = (i + 1) & mask)
        if (slots[i].h == h && ms_folded_eq(slots[i].key, name)) return slots[i].file;
    return -1;
}

/* Request table (primary keys plus unambiguous aliases) and provides table. */
static int ms_build_tables(ms_index *x)
{
    ms_key *keys;
    int i, n = 0, cap, dropped = 0;
    uint32_t nslots;
    cap = x->nfiles * 3 + 1;
    keys = (ms_key *)malloc(sizeof(ms_key) * (size_t)cap);
    if (!keys) return 0;
    for (i = 0; i < x->nfiles; ++i) {
        ms_file *f = &x->files[i];
        char *alias;
        if (!f->served && !f->registry_keyed) continue;
        if (f->served) x->served_files++;
        if (f->is_shadow && f->served) x->shadows++;
        keys[n].key = f->request; keys[n].file = i; keys[n].alias = 0; n++;
        if (f->is_decl) {
            size_t rl = strlen(f->reg);
            alias = (char *)ms_alloc(x, rl + 10);
            if (alias) {
                memcpy(alias, "decltree/", 9);
                memcpy(alias + 9, f->reg, rl + 1);
                keys[n].key = alias; keys[n].file = i; keys[n].alias = 1; n++;
            }
        }
        if ((alias = (char *)ms_alloc(x, strlen(f->request) + 1)) != NULL && ms_sanitize(f->request, alias)) {
            keys[n].key = alias; keys[n].file = i; keys[n].alias = 1; n++;
        }
    }
    qsort(keys, (size_t)n, sizeof *keys, ms_key_cmp);
    /* A primary key always wins its group (keys sort primaries first); an
     * alias survives only when every key in its group names the same file. */
    {
        int w = 0;
        for (i = 0; i < n;) {
            int j = i + 1, k, one_file = 1;
            while (j < n && !strcmp(keys[j].key, keys[i].key)) ++j;
            for (k = i + 1; k < j; ++k) if (keys[k].file != keys[i].file) one_file = 0;
            if (!keys[i].alias || one_file) keys[w++] = keys[i];
            if (!one_file) dropped += keys[i].alias ? j - i : j - i - 1;
            i = j;
        }
        n = w;
    }
    if (dropped) ms_log("%d alias spelling(s) dropped because two files share them", dropped);
    nslots = ms_pow2((uint32_t)(n ? n : 1));
    x->slots = (ms_slot *)calloc(nslots, sizeof(ms_slot));
    if (!x->slots) { free(keys); return 0; }
    x->mask = nslots - 1;
    for (i = 0; i < n; ++i) ms_insert(x->slots, x->mask, keys[i].key, keys[i].file);
    x->nkeys = n;
    free(keys);
    /* Provides: "<type>\x01<name>" folded -> file. */
    nslots = ms_pow2((uint32_t)(x->served_files ? x->served_files : 1));
    x->pslots = (ms_slot *)calloc(nslots, sizeof(ms_slot));
    if (!x->pslots) return 0;
    x->pmask = nslots - 1;
    for (i = 0; i < x->nfiles; ++i) {
        ms_file *f = &x->files[i];
        char *key;
        if (!f->served) continue;
        key = ms_pkey(x, f->ptype, f->pname);
        if (key && ms_find(x->pslots, x->pmask, key) < 0) ms_insert(x->pslots, x->pmask, key, i);
    }
    return 1;
}

static int ms_provider(const ms_index *x, const char *type, const char *name)
{
    char *buf = sh_textf("%s\x01%s", type, name);
    int at = buf ? ms_find(x->pslots, x->pmask, buf) : -1;
    free(buf);
    return at;
}

/* A need's served provider: the file whose provides (type, name) match, else the file at a request path the
 * engine would ask for that name (decl text spells the mod id with '-', binary names use '_', image names carry
 * a source extension). Resolved once per index build. */
static int ms_need_provider(const ms_index *x, const char *type, const char *name)
{
    char *cand[SH_MB_NEED_REQUESTS];
    int p = ms_provider(x, type, name), n, i, hit = -1;
    if (p >= 0) return p;
    n = sh_mb_need_requests(type, name, cand, SH_MB_NEED_REQUESTS);
    for (i = 0; i < n && hit < 0; ++i) {
        p = ms_find(x->slots, x->mask, cand[i]);
        if (p >= 0 && x->files[p].served) hit = p;
    }
    sh_mb_requests_free(cand, n);
    return hit;
}

static void ms_resolve_needs(ms_index *x)
{
    int i;
    for (i = 0; i < x->nneeds; ++i) x->needs[i].file = ms_need_provider(x, x->needs[i].type, x->needs[i].name);
}

/* The editor closure: every served file of an admitted bundle that adds editor rows, and every served file one
 * of those needs, at any depth. What the engine creates while registering, parsing or reloading one is kept for
 * the session (sh_modserve_step.persist). The whole bundle counts, since a later row can name a decl a map pass
 * already registered. A path two builds of one salt carry is marked on its winner and the needs of every
 * build are followed; the mark is made once per index, before any map says which build it serves. */
static void ms_mark_editor_closure(ms_index *x)
{
    int *queue, nq = 0, qh = 0, i, k, a;
    if (!x->nfiles) return;
    queue = (int *)malloc(sizeof(int) * (size_t)x->nfiles);
    if (!queue) return;
    for (i = 0; i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        int w = f->served ? i : f->alt_of;
        if (w >= 0 && w != i && strcmp(x->bundles[x->files[w].bundle].id, x->bundles[f->bundle].id)) w = -1;
        if (w < 0 || x->files[w].editor_closure || !x->bundles[f->bundle].admitted ||
            !(f->is_sedef || x->bundles[f->bundle].has_rows))
            continue;
        x->files[w].editor_closure = 1;
        queue[nq++] = w;
    }
    while (qh < nq) {
        const ms_file *w = &x->files[queue[qh++]];
        for (a = -1; a < w->alt_count; ++a) {
            const ms_file *f = a < 0 ? w : &x->files[x->alts[w->alt_first + a]];
            if (f != w && strcmp(x->bundles[f->bundle].id, x->bundles[w->bundle].id)) continue;
            for (k = 0; k < f->need_count; ++k) {
                int p = x->needs[f->need_first + k].file;
                if (p < 0 || x->files[p].editor_closure || !x->files[p].served) continue;
                x->files[p].editor_closure = 1;
                queue[nq++] = p;
            }
        }
    }
    free(queue);
}

/* ------------------------------------------------------------------ build and publish */

/* Map scope: the file that serves winner `f`'s path for the current listing (ms_scope_compute), or -1 when the
 * game's bytes answer; with map scope off the static winner serves. Read lock-free. */
static int ms_scoped(const ms_index *x, int f)
{
    if (!x->files[f].layout && !InterlockedCompareExchange((volatile LONG *)&g_scope_on, 0, 0)) return f;
    return (int)InterlockedCompareExchange((volatile LONG *)&x->files[f].scope_alt, 0, 0);
}

/* The file whose needs describe winner `f` for the open map: the build serving its path (a map's own copy of a
 * salt, not the root's), or `f` itself when nothing serves it in this scope (the engine may still hold it). */
static const ms_file *ms_serving_file(const ms_index *x, int f)
{
    int s = ms_scoped(x, f);
    return &x->files[s >= 0 ? s : f];
}

/* The composed text a file serves instead of its own bytes, or NULL: the
 * listing's composition from the declared providers with map scope on, the
 * static composition from every provider with it off. */
static const unsigned char *ms_original_body(const ms_file *f, size_t *len)
{
    int scoped = InterlockedCompareExchange((volatile LONG *)&g_scope_on, 0, 0) != 0;
    if (scoped || f->layout) {
        const ms_body *b = (const ms_body *)InterlockedCompareExchangePointer((PVOID volatile *)&f->scope_body, NULL, NULL);
        if (scoped || b) {
            *len = b ? b->len : 0;
            return b ? b->p : NULL;
        }
    }
    *len = f->body_len;
    return f->body;
}

static const unsigned char *ms_body_of(const ms_file *f, size_t *len)
{
    static const unsigned char standin[] = SH_MODSERVE_STANDIN_CLASS("idPlaceableSnapAIEncounter");
    if (f->withdrawn == 3) { *len = sizeof standin - 1; return standin; }
    return ms_original_body(f, len);
}

/* Two files of successive tables that serve the same bytes. */
static int ms_same_bytes(const ms_file *a, const ms_file *b)
{
    size_t la, lb;
    const unsigned char *ba = ms_body_of(a, &la), *bb = ms_body_of(b, &lb);
    if (ba || bb) return ba && bb && la == lb && !memcmp(ba, bb, la);
    return a->blob && b->blob && !strcmp(a->blob, b->blob);
}

static int ms_is_type(const char *t, const char *want) { return t && !_stricmp(t, want); }

static int ms_refusal_stock(ms_file *f)
{
    char sha[SH_MB_HASH_HEX + 1];
    unsigned long long size;
    if (!f->is_shadow && !f->is_restore) return 0;
    if (!f->stock_fallback)
        f->stock_fallback = sh_mb_stock_identify(f->request, sha, &size) == SH_MB_STOCK_OK ? 1 : -1;
    return f->stock_fallback == 1;
}

/* An inactive build still describes its own object. The local map's content check precedes selecting its scope. */
static int ms_refusal_provider(const ms_index *x, const ms_file *consumer, int winner)
{
    const ms_file *w = &x->files[winner];
    int pick = ms_scoped(x, winner), i;
    if (pick >= 0 && x->files[pick].bundle == consumer->bundle) return pick;
    if (w->bundle == consumer->bundle) return winner;
    for (i = 0; i < w->alt_count; ++i) {
        int a = x->alts[w->alt_first + i];
        if (x->files[a].bundle == consumer->bundle) return a;
    }
    return pick;
}

static void ms_mark_actor_standins(ms_index *x)
{
    static const char def[] = SH_MODSERVE_STANDIN_CLASS("idAI2");
    for (int i = 0; i < x->nfiles; ++i) {
        ms_file *f = &x->files[i];
        const ms_bundle *b = &x->bundles[f->bundle];
        if (!b->place || strcmp(b->place, SH_MODSERVE_CONTENT) || f->size != sizeof def - 1 ||
            !ms_is_type(f->ptype, "entityDef") || !f->pname || _strnicmp(f->pname, "mods/", 5)) continue;
        const char *path = strchr(f->pname + 5, '/');
        if (!path || (size_t)(path - (f->pname + 5)) != strlen(b->id) ||
            _strnicmp(f->pname + 5, b->id, strlen(b->id))) continue;
        char *name = sh_textf("mods/%s/" SH_MODSERVE_STANDIN_DIR "%s", b->id, path);
        int row = name ? ms_provider(x, "snapEditorEntityDef", name) : -1;
        free(name);
        if (row < 0 || (row = ms_refusal_provider(x, f, row)) < 0 || x->files[row].bundle != f->bundle) continue;
        size_t len = 0;
        unsigned char *bytes = ms_file_raw(f, &len);
        if (bytes && len == sizeof def - 1 && !memcmp(bytes, def, len)) {
            f->actor_standin = 1;
            x->has_actor_standins = 1;
        }
        if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    }
}

static int ms_actor_unavailable(const ms_index *x, int winner)
{
    int pick = winner >= 0 ? ms_scoped(x, winner) : -1;
    return pick >= 0 && (x->files[pick].withdrawn == 1 || x->files[pick].actor_standin);
}

/* Each edge points from a consumer to its selected provider. A refused override can still satisfy
 * the edge with verified game bytes. Consumers with no such fallback carry the failure onward. */
static int ms_refusal_closure(ms_index *x)
{
    int i, changed, published = 0;
    if (!x->refusals) return 0;
    for (i = 0; i < x->nfiles; ++i) {
        ms_file *f = &x->files[i];
        size_t len;
        const unsigned char *body;
        f->refusal_cause = 0;
        if (!f->refused) continue;
        body = ms_original_body(f, &len);
        if ((!body && !f->refused_body) || (body && f->refused_body && len == f->refused_len &&
            !memcmp(body, f->refused_body, len))) f->refusal_cause = i + 1;
    }
    do {
        changed = 0;
        for (i = 0; i < x->nfiles; ++i) {
            ms_file *f = &x->files[i];
            int k;
            if (!f->is_decl || f->refusal_cause || (!f->served && f->alt_of < 0)) continue;
            for (k = f->encounter_need ? -1 : 0; k < f->need_count; ++k) {
                int p = k < 0 ? f->encounter_need - 1 : x->needs[f->need_first + k].file;
                if (p < 0 || (p = ms_refusal_provider(x, f, p)) < 0 || !x->files[p].refusal_cause ||
                    x->files[p].placeable_encounter || ms_refusal_stock(&x->files[p])) continue;
                f->refusal_cause = x->files[p].refusal_cause;
                changed = 1;
                break;
            }
        }
    } while (changed);
    for (i = 0; i < x->nfiles; ++i) {
        ms_file *f = &x->files[i];
        LONG next = f->refusal_cause ? (ms_refusal_stock(f) ? 2 : 1) : 0;
        if (next == 1 && f->placeable_encounter && !f->refused) next = 3;
        LONG was = InterlockedExchange(&f->withdrawn, next);
        if (next == was) continue;
        published = 1;
        InterlockedExchange(&f->reg_state, 0);
        InterlockedExchange(&f->plan_seen, 0);
    }
    return published;
}

static int ms_update_refusals(ms_index *x)
{
    uint64_t entities = 0;
    if (!x->refusals && !x->has_actor_standins) return 0;
    int changed = ms_refusal_closure(x);
    for (int i = 0; i < x->nfiles; ++i)
        if (x->files[i].served && ms_is_type(x->files[i].ptype, "entityDef") && ms_actor_unavailable(x, i))
            entities = (entities ^ (uint64_t)(i + 1)) * 1099511628211ull;
    if (entities != x->refused_entities) { x->refused_entities = entities; changed = 1; }
    if (changed) x->refusal_revision++;
    return changed;
}

/* Refresh: what the engine may hold from the replaced table. */
static int ms_kind(const ms_file *f)
{
    if (f->is_decl) return SH_MODSERVE_RF_DECL;
    if (f->ptype && !_stricmp(f->ptype, "baseModel")) return SH_MODSERVE_RF_MODEL;
    /* A static model (a .bmodel) is reloaded in place like an md6 model: a session-held one (OpenGL keeps DOOM's
     * props for the session) otherwise keeps the bytes it was first read with across maps. */
    if (f->ptype && !_stricmp(f->ptype, "model")) return SH_MODSERVE_RF_MODEL;
    if (f->ptype && !_stricmp(f->ptype, "image")) return SH_MODSERVE_RF_IMAGE;
    /* Held anims (level 4) are reloaded in place at a map pass;
     * a skeleton has no in-place route and stays a restart. */
    if (f->ptype && !_stricmp(f->ptype, "anim") && !strncmp(f->request, "cooked/anim/", 12)) return SH_MODSERVE_RF_ANIM;
    return 0;
}

static void ms_diff_note(char *out, size_t cap, const char *request)
{
    size_t at = strlen(out);
    if (at + strlen(request) + 8 >= cap) {
        if (at + 6 < cap && (at < 5 || strcmp(out + at - 5, ", ...")))
            _snprintf_s(out + at, cap - at, _TRUNCATE, ", ...");
        return;
    }
    _snprintf_s(out + at, cap - at, _TRUNCATE, "%s%s", at ? ", " : "", request);
}

static int ms_add_gone(ms_index *x, int *cap, const char *type, const char *name, const char *request,
                       const char *bundle_id, int is_shadow, int pending)
{
    ms_gone *g;
    if (!ms_grow((void **)&x->gone, cap, x->ngone + 1, sizeof *x->gone)) return 0;
    g = &x->gone[x->ngone];
    g->type = type ? ms_strdup(x, type) : NULL;
    g->name = name ? ms_strdup(x, name) : NULL;
    g->request = ms_strdup(x, request);
    g->bundle_id = ms_strdup(x, bundle_id);
    if ((type && !g->type) || (name && !g->name) || !g->request || !g->bundle_id) return 0;
    g->is_shadow = is_shadow;
    g->pending = pending;
    x->ngone++;
    return 1;
}

/* A registration pass registered a decl of mod `id` from table `t`, or from
 * a table before it (t->reg_ids): the mod is in use this session. */
static int ms_id_registered(const ms_index *t, const char *id)
{
    int i;
    if (!t) return 0;
    for (i = 0; i < t->nreg_ids; ++i) if (!strcmp(t->reg_ids[i], id)) return 1;
    for (i = 0; i < t->nfiles; ++i)
        if (t->files[i].reg_state == 1 && !t->files[i].is_sedef && !strcmp(t->bundles[t->files[i].bundle].id, id))
            return 1;
    return 0;
}

/* What the new table carries from the old one, so no later question reads the old table: the salts registered
 * this session, and per file whether the old table served the same bytes the engine read. */
static void ms_carry_forward(ms_index *x, const ms_index *old)
{
    int i, j, cap = 0;
    for (i = 0; i < old->nreg_ids + old->nfiles; ++i) {
        const char *id;
        if (i < old->nreg_ids) id = old->reg_ids[i];
        else {
            const ms_file *f = &old->files[i - old->nreg_ids];
            if (f->reg_state != 1 || f->is_sedef) continue;
            id = old->bundles[f->bundle].id;
        }
        for (j = 0; j < x->nreg_ids && strcmp(x->reg_ids[j], id); ++j) {}
        if (j < x->nreg_ids) continue;
        if (!ms_grow((void **)&x->reg_ids, &cap, x->nreg_ids + 1, sizeof *x->reg_ids)) return;
        x->reg_ids[x->nreg_ids] = ms_strdup(x, id);
        if (x->reg_ids[x->nreg_ids]) x->nreg_ids++;
    }
    for (i = 0; i < x->nfiles; ++i) {
        ms_file *f = &x->files[i];
        int o = old->nkeys ? ms_find(old->slots, old->mask, f->request) : -1;
        const ms_file *of = o >= 0 ? &old->files[o] : NULL;
        if (of && ms_same_bytes(f, of) &&
            (of->settled || InterlockedCompareExchange((volatile LONG *)&of->opens, 0, 0) ||
             InterlockedCompareExchange((volatile LONG *)&of->reparse_tried, 0, 0)))
            f->settled = 1;
    }
}

/* Per served request path, the new table against the old one. Marks of unchanged bytes carry over; changed
 * decls, models and images and gone shadow decls become pending; a gone new name stays registered until
 * DOOM restarts. */
static ms_body *ms_reg_body(const ms_index *x, int file);
static void ms_diff(ms_index *x, const ms_index *old)
{
    sh_modserve_diff *d = &x->diff;
    int i, cap = 0;
    for (i = 0; i < x->nfiles; ++i) {
        ms_file *f = &x->files[i];
        int o, kind;
        if (!(f->layout_anchor && f->registry_keyed) && (!f->served || !x->bundles[f->bundle].admitted)) continue;
        o = old->nkeys ? ms_find(old->slots, old->mask, f->request) : -1;
        if (o >= 0 && !old->files[o].served && !old->files[o].layout_anchor) o = -1;
        if (o < 0) {
            d->added++;
            if (f->ptype && !strcmp(f->ptype, "script")) d->changed_scripts++;
            /* A new editor row that shadows a stock one is a palette change too; the palette is built again
             * to show it. */
            if (f->is_sedef && f->is_shadow && f->ptype && f->pname) d->changed_rows++;   /* it replaces the stock row */
            if (f->is_decl && !f->is_shadow) {
                d->added_decls++;
                if (f->is_sedef) d->added_rows++;
                else if (!ms_surface(f) && ms_id_registered(old, x->bundles[f->bundle].id)) { f->refresh_new = 1; d->added_active++; }
            } else if (f->is_shadow && ms_scoped(x, i) >= 0) {
                /* A shadow the previous table did not serve replaces a stock file the engine may already hold
                 * parsed: pending like a changed file, so the refresh re-parses or reloads it. A shadow the
                 * map scope withdraws changes nothing yet. */
                kind = ms_kind(f);
                if (kind && f->ptype && f->pname && !ms_surface(f)) f->refresh = 1;
                if (kind == SH_MODSERVE_RF_DECL) d->changed_decls++;
                else if (kind == SH_MODSERVE_RF_MODEL) d->changed_models++;
                else if (kind == SH_MODSERVE_RF_IMAGE) d->changed_images++;
                else if (kind == SH_MODSERVE_RF_ANIM) d->changed_anims++;
            }
            continue;
        }
        if (ms_same_bytes(f, &old->files[o])) {
            f->refresh = old->files[o].refresh;
            f->refresh_gen = old->files[o].refresh_gen;
            f->refresh_new = old->files[o].refresh_new && f->reg_state != 1;
            continue;
        }
        d->changed++;
        if (f->is_sedef) d->changed_rows++;
        kind = ms_kind(f);
        /* A withdrawn shadow's new bytes are read when a map that uses it opens. */
        if (kind && f->ptype && f->pname && !ms_surface(f) && !(f->is_shadow && ms_scoped(x, i) < 0)) f->refresh = 1;
        if (kind == SH_MODSERVE_RF_DECL) d->changed_decls++;
        else if (kind == SH_MODSERVE_RF_MODEL) d->changed_models++;
        else if (kind == SH_MODSERVE_RF_IMAGE) d->changed_images++;
        else if (kind == SH_MODSERVE_RF_ANIM) d->changed_anims++;
        else if (!strncmp(f->request, "generated/swf/", 14)) d->changed_map++;
        else if (f->ptype && !strcmp(f->ptype, "script")) d->changed_scripts++;
        else { d->changed_restart++; ms_diff_note(d->restart_first, sizeof d->restart_first, f->request); }
    }
    for (i = 0; i < old->nfiles; ++i) {
        const ms_file *of = &old->files[i];
        int n;
        if (!(of->layout_anchor && of->registry_keyed) && (!of->served || !old->bundles[of->bundle].admitted)) continue;
        n = x->nkeys ? ms_find(x->slots, x->mask, of->request) : -1;
        if (n >= 0 && (x->files[n].served || x->files[n].layout_anchor)) continue;
        d->gone++;
        /* A shadow the map scope had withdrawn: the engine holds the game's bytes already. */
        if (of->is_shadow && !of->is_restore && ms_scoped(old, i) < 0) continue;
        /* A removed editor row (the mod's own or a shadow of a stock one) resolves no entityDef or the game's
         * row, so the palette is built again without it. */
        if (of->is_sedef && of->ptype && of->pname) d->gone_rows++;
        if (of->is_decl && of->is_shadow && !of->is_restore && of->ptype && of->pname) {
            d->gone_shadows++;
            if (!ms_add_gone(x, &cap, of->ptype, of->pname, of->request, old->bundles[of->bundle].id, of->is_shadow, 1))
                ms_log("refresh: out of memory; a removed shadow keeps its bundle's text");
        } else if (of->is_sedef && !of->is_restore && of->ptype && of->pname) {
            if (!ms_add_gone(x, &cap, of->ptype, of->pname, of->request, old->bundles[of->bundle].id, of->is_shadow, 1))
                ms_log("refresh: out of memory; a removed editor row stays in the palette");
        } else if (of->is_decl) d->gone_names++;
    }
    /* Registries: a rescan that changes the text a registry generates for the listing marks the path that
     * serves it, as a changed decl is marked. */
    for (i = 0; i < x->reg_count; ++i) {
        int nf = x->reg_first + i, of = -1, j, target = -1;
        const ms_body *nb = ms_reg_body(x, nf), *ob = NULL;
        for (j = 0; j < old->reg_count && of < 0; ++j)
            if (!strcmp(old->files[old->reg_first + j].request, x->files[nf].request)) of = old->reg_first + j;
        if (of >= 0) ob = ms_reg_body(old, of);
        if (!nb && !ob) continue;
        if (nb && ob && nb->len == ob->len && !memcmp(nb->p, ob->p, nb->len)) continue;
        if (x->files[nf].registry_keyed) target = nf;
        else
            for (j = 0; j < x->nfiles && target < 0; ++j) if (x->files[j].registry_of == nf + 1) target = j;
        if (target < 0 || !x->files[target].ptype || !x->files[target].pname) continue;
        InterlockedExchange(&x->files[target].refresh_gen, 0);
        InterlockedExchange(&x->files[target].refresh, 1);
        d->changed++;
        d->changed_decls++;
    }
    /* Gone shadows a previous rescan left pending, still not served. */
    for (i = 0; i < old->ngone; ++i) {
        const ms_gone *g = &old->gone[i];
        int n;
        if (!InterlockedCompareExchange((volatile LONG *)&g->pending, 0, 0)) continue;
        n = x->nkeys ? ms_find(x->slots, x->mask, g->request) : -1;
        if (n >= 0 && (x->files[n].served || x->files[n].layout_anchor)) continue;
        (void)ms_add_gone(x, &cap, g->type, g->name, g->request, g->bundle_id, g->is_shadow, 1);
    }
}

/* Map scope: the current map's listing, the bundle hashes it declares in row order. Written by
 * sh_modserve_scope_set under g_build_lock and g_scope_lock and read by the index build under the build lock;
 * the per-bundle and per-path results are read lock-free by every lookup. */
static SRWLOCK g_scope_lock = SRWLOCK_INIT;
static char (*g_scope_hashes)[SH_MODSERVE_HASH_HEX + 1];
static int g_scope_n, g_scope_cap;
static char (*g_prefab_hashes)[SH_MODSERVE_HASH_HEX + 1];
static volatile LONG g_prefab_count;
static volatile LONG g_scope_open;
static volatile LONG g_scope_play;     /* SH_MODSERVE_MODE_PLAY: Play, or a map launched outside the editor */
static sh_modserve_scope_source_fn volatile g_scope_source;

/* Why a path is served as it is (sh_modserve_layer_report). */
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
static const char *const g_why_text[] = {
    "the only provider", "identical bytes", "its needs resolve against the mods the map uses",
    "most of the mods the map uses carry these bytes", "the first of the map's rows", "composed from the mods the map uses",
    "not declared; offered for the Toybox", "editor-time content, served in every map", "no mod the map uses provides it",
    "not declared; a surface (the game's own bytes)",
    "generated by Snapmap+ from the mods in use (a registry)",
    "the mod this map chose",
};

/* Editor-time content: a bundle whose shadows include the editor's own decls or movies. Those editor tweaks
 * serve in every map the editor opens; the rest of the bundle obeys the declared rule like any bundle's. */
static int ms_scope_always(const ms_bundle *b) { return b->scope_editor != NULL; }

static int ms_prefab_build(const ms_bundle *b)
{
    if (!b->place || strcmp(b->place, SH_MODSERVE_CONTENT)) return 0;
    for (int i = 0; i < g_prefab_count; i++)
        if (!_stricmp(g_prefab_hashes[i], b->hash)) return 1;
    return 0;
}

/* The Play views of the listing's local rows (modserve.h), under g_scope_lock, and the closure misses of the Play. */
typedef struct ms_view { char hash[SH_MODSERVE_HASH_HEX + 1]; char **off; size_t noff; } ms_view;
static ms_view *g_views;
static int g_nviews;
static volatile LONG g_views_live;        /* some file is outside its row's view in the listing in force */

typedef struct ms_miss {
    char salt[SH_MODSERVE_HASH_HEX + 1], hash[SH_MODSERVE_HASH_HEX + 1];
    char *mod, *folder, *file, *request;
} ms_miss;
static ms_miss *g_misses;
static int g_nmisses, g_cmisses;
static SRWLOCK g_miss_lock = SRWLOCK_INIT;
static PVOID volatile g_miss_listener;

static int ms_view_str_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void ms_views_free(ms_view *v, int n)
{
    int i;
    size_t k;
    for (i = 0; v && i < n; ++i) {
        for (k = 0; k < v[i].noff; ++k) free(v[i].off[k]);
        free(v[i].off);
    }
    free(v);
}

static void ms_misses_clear(void)
{
    int i;
    AcquireSRWLockExclusive(&g_miss_lock);
    for (i = 0; i < g_nmisses; ++i) { free(g_misses[i].mod); free(g_misses[i].folder); free(g_misses[i].file); free(g_misses[i].request); }
    g_nmisses = 0;
    ReleaseSRWLockExclusive(&g_miss_lock);
}

/* The view of the build `hash`, or NULL (g_scope_lock held). */
static const ms_view *ms_view_of(const char *hash)
{
    int i;
    for (i = 0; hash && i < g_nviews; ++i) if (!_stricmp(g_views[i].hash, hash)) return &g_views[i];
    return NULL;
}

static int ms_view_withdraws(const ms_view *v, const char *request)
{
    return v && v->noff && request && bsearch(&request, v->off, v->noff, sizeof *v->off, ms_view_str_cmp) != NULL;
}

/* The file class a bundle's serve flags admit. */
static int ms_sv_class(const ms_file *f)
{
    /* Editor-only names need their SDK programs and textures even when a pinned slice owns the salt. */
    if (f->product) return MS_SV_NEW;
    if (f->is_restore) return MS_SV_RESTORE;
    if (f->is_shadow) return ms_editor_time(f->request) ? MS_SV_EDITOR : MS_SV_SHADOW;
    return MS_SV_NEW;
}

static int ms_sv_allows(const ms_index *x, int file)
{
    const ms_file *f = &x->files[file];
    if (InterlockedCompareExchange((volatile LONG *)&f->view_off, 0, 0)) return 0;   /* outside its row's Play view */
    return (InterlockedCompareExchange((volatile LONG *)&x->bundles[f->bundle].sv, 0, 0) & ms_sv_class(f)) != 0;
}

/* Apply the Play views to the listing (g_scope_lock held, the bundles' ranks set): a declared root build with a
 * view withdraws, while the map is played, each file the view names. 1 when a file changed sides. */
static int ms_views_apply(ms_index *x, int play)
{
    int i, k, moved = 0;
    LONG live = 0;
    for (i = 0; i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        const ms_view *v = play && b->admitted && !b->place && InterlockedCompareExchange((volatile LONG *)&b->rank, 0, 0) >= 0
                           ? ms_view_of(b->hash) : NULL;
        for (k = b->first_file; k < b->first_file + b->file_count && k < x->nfiles; ++k) {
            ms_file *f = &x->files[k];
            LONG off = v && ms_sv_class(f) != MS_SV_EDITOR && ms_view_withdraws(v, f->request) ? 1 : 0;
            if (InterlockedExchange(&f->view_off, off) != off) moved = 1;
            live |= off;
        }
    }
    InterlockedExchange(&g_views_live, live);
    return moved;
}

/* The bytes a pick serves: two picks serve the same bytes when both are the
 * game's (-1), or carry the same composed text, or the same file hash. */
static int ms_pick_same(const ms_index *x, int a, const ms_body *ba, int b, const ms_body *bb)
{
    const ms_file *fa, *fb;
    if (a < 0 || b < 0) return a == b;
    if (ba || bb) return ba && bb && (ba == bb || (ba->len == bb->len && !memcmp(ba->p, bb->p, ba->len)));
    fa = &x->files[a];
    fb = &x->files[b];
    return a == b || (fa->blob && fb->blob && !strcmp(fa->blob, fb->blob));
}

/* The admitted files of the declared bundles, as ms_avail_build lists them. */
static int ms_avail_declared(ms_index *x, ms_avail *av)
{
    int i, n = 0;
    av->n = 0;
    av->keys = (char **)malloc(sizeof(char *) * (size_t)(x->nfiles * 2 + 1));
    if (!av->keys) return 0;
    for (i = 0; i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        if (!x->bundles[f->bundle].admitted || InterlockedCompareExchange(&x->bundles[f->bundle].rank, 0, 0) < 0) continue;
        av->keys[n] = ms_pkey(x, f->ptype, f->pname);
        if (av->keys[n]) n++;
        av->keys[n++] = (char *)f->request;
    }
    qsort(av->keys, (size_t)n, sizeof(char *), ms_pstr_cmp);
    av->n = n;
    return 1;
}

/* The text the declared providers `d[0..nd)` compose to (d[0] the pick),
 * memoized on the winner by that exact list; NULL when they do not compose
 * (not all decls, unreadable, a parse the list grammar refuses). */
static ms_body *ms_scope_compose(ms_index *x, int winner, const int *d, int nd)
{
    ms_body *m;
    char *text;
    size_t len = 0;
    int added = 0, *from;
    for (m = (ms_body *)x->files[winner].scope_composed; m; m = m->next)
        if (m->nfrom == nd && !memcmp(m->from, d, sizeof *d * (size_t)nd)) return m->p ? m : NULL;
    text = ms_compose_files(x, d, nd, &len, &added);
    m = (ms_body *)ms_alloc(x, sizeof *m);
    from = (int *)ms_alloc(x, sizeof *d * (size_t)(nd ? nd : 1));
    if (!m || !from) { free(text); return NULL; }
    memset(m, 0, sizeof *m);
    memcpy(from, d, sizeof *d * (size_t)nd);
    m->from = from;
    m->nfrom = nd;
    if (text) {
        unsigned char *body = (unsigned char *)ms_alloc(x, len ? len : 1);
        if (body) { memcpy(body, text, len); m->p = body; m->len = len; m->added = added; }
        free(text);
    }
    m->next = (ms_body *)x->files[winner].scope_composed;
    x->files[winner].scope_composed = m;
    return m->p ? m : NULL;
}

/* Registries (modregistry.h): the index carries one synthetic file per game file an admitted bundle's "edits"
 * names. Each belongs to the product's pseudo-bundle (bundles[nbundles], never counted or admitted), is never
 * "served" and has no disk file; its bytes are the text generated for the current listing (ms_reg_memo.body,
 * read through scope_body), the game's text with the serving bundles' edits applied. Where a bundle shadows
 * that name, its winner points at the synthetic file (registry_of) and the scope pick moves there; elsewhere
 * the synthetic file is the path's key (registry_keyed). With no text for the listing the game's file answers. */

typedef struct ms_reg_memo {
    uint64_t sig;                         /* the serving set and the choices it was generated for */
    ms_body **body;                       /* per registry file: the text it serves, or NULL (the game's) */
    int nrw;                              /* encounter and score decls served with the assigned bits */
    int *rw_file;
    ms_body **rw_body;
    const char **lines;                   /* sh_modserve_registry_report */
    int nlines, nsources;
    int *gate;                            /* per registry file: the source bundle whose requirement gates gate its text, or -1 */
    unsigned standin[32];                 /* per spawn-type bit assigned to a ported demon: the stock bits it stands in for */
    int nsingles;
    sh_mr_single *singles;
    int npins;                            /* the types it gave, to pin on a save (sh_modserve_spawn_pins) */
    const char **pin_salt, **pin_slot;
    struct ms_reg_memo *next;
} ms_reg_memo;

/* The current listing's stand-ins (ms_registry_compute publishes them; the kill
 * score's detour reads them on the game thread without the scope lock). */
static volatile LONG g_spawn_standin[32];

unsigned sh_modserve_spawn_type_standin(unsigned type)
{
    int b;
    if (!type || (type & ((1u << 19) - 1u)) || (type & (1u << 30))) return 0;   /* a stock type: the game's own */
    for (b = 19; b < 32; ++b)
        if (type & (1u << b)) {
            unsigned s = (unsigned)InterlockedCompareExchange(&g_spawn_standin[b], 0, 0);
            if (s) return s;
        }
    return 0;
}

typedef struct ms_scope_choice { char *slot, *key; } ms_scope_choice;   /* both malloc'd */
static ms_scope_choice *g_scope_choice;   /* the open map's choices between mods' edits (g_scope_lock) */
static int g_scope_nchoice;

static volatile LONG g_scope_choice_rev;

/* The key chosen for the slot `kind` + `name` (any case), or NULL (under g_scope_lock). */
static const char *ms_scope_choice_key(const char *kind, const char *name)
{
    size_t kl = strlen(kind);
    int i;
    for (i = 0; i < g_scope_nchoice; ++i)
        if (!strncmp(g_scope_choice[i].slot, kind, kl) && !_stricmp(g_scope_choice[i].slot + kl, name))
            return g_scope_choice[i].key;
    return NULL;
}

int sh_modserve_scope_choice(const char *slot, char *key, size_t cap)
{
    const char *got;
    if (key && cap) key[0] = 0;
    if (!slot) return 0;
    AcquireSRWLockShared(&g_scope_lock);
    got = ms_scope_choice_key("", slot);
    if (got && key && cap) strncpy_s(key, cap, got, _TRUNCATE);
    ReleaseSRWLockShared(&g_scope_lock);
    return got != NULL;
}

long sh_modserve_scope_choice_revision(void) { return InterlockedCompareExchange(&g_scope_choice_rev, 0, 0); }

/* Forget the choices (under g_scope_lock). */
static void ms_scope_choices_clear(void)
{
    int i;
    InterlockedIncrement(&g_scope_choice_rev);
    for (i = 0; i < g_scope_nchoice; ++i) { free(g_scope_choice[i].slot); free(g_scope_choice[i].key); }
    free(g_scope_choice);
    g_scope_choice = NULL;
    g_scope_nchoice = 0;
}

/* The bundle whose requirement gates gate what `f` serves: its own, or, for
 * a generated text, the first source with requirements whose edits changed
 * it. */
static const ms_bundle *ms_gate_of(const ms_index *x, const ms_file *f)
{
    if (f->registry) {
        const ms_reg_memo *m = (const ms_reg_memo *)InterlockedCompareExchangePointer((PVOID volatile *)&x->reg_cur, NULL, NULL);
        int k = (int)(f - x->files) - x->reg_first;
        if (m && m->gate && k >= 0 && k < x->reg_count && m->gate[k] >= 0) return &x->bundles[m->gate[k]];
    }
    return &x->bundles[f->bundle];
}

static int ms_live(const ms_index *x, const ms_file *f)
{
    return ((f->served && x->bundles[f->bundle].admitted) || f->registry_keyed) && !f->edit;
}


typedef struct ms_req_list { char **reqs; int n, cap; int oom; } ms_req_list;

static void ms_req_list_add(void *context, const char *file, const sh_dt_counts *counts)
{
    ms_req_list *l = (ms_req_list *)context;
    char *req;
    int k;
    (void)counts;
    if (!file) return;
    if (!(req = _strdup(file))) { l->oom = 1; return; }
    ms_lower(req);
    for (k = 0; k < l->n; ++k) if (!strcmp(l->reqs[k], req)) { free(req); return; }
    if (!ms_grow((void **)&l->reqs, &l->cap, l->n + 1, sizeof *l->reqs)) { free(req); l->oom = 1; return; }
    l->reqs[l->n++] = req;
}

static void ms_req_list_free(ms_req_list *l)
{
    int k;
    for (k = 0; k < l->n; ++k) free(l->reqs[k]);
    free(l->reqs);
    l->reqs = NULL;
    l->n = l->cap = 0;
}

static int ms_req_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* The edited copies of each admitted bundle (ms_file.edit): never served. */
static void ms_mark_edits(ms_index *x)
{
    int i, k, j;
    for (i = 0; i < x->nbundles; ++i) {
        ms_bundle *b = &x->bundles[i];
        ms_req_list l = { NULL, 0, 0, 0 };
        if (!b->edits || !b->edits_len) continue;
        if (sh_dt_edits_files(b->edits, b->edits_len, ms_req_list_add, &l) < 0)
            ms_log("bundle '%s': its product block's edits do not read; nothing it edits is generated", b->folder);
        for (k = b->first_file; k < b->first_file + b->file_count; ++k)
            for (j = 0; j < l.n; ++j)
                if (!strcmp(x->files[k].request, l.reqs[j])) { x->files[k].edit = 1; break; }
        ms_req_list_free(&l);
    }
}

/* The single-demon encounters of the installed mods' root builds (each snapAiEncounter a mod's own Toybox
 * placeable spawns, via idPlaceableSnapAIEncounter encounterToSpawn), offered by the editor's pickers
 * (SH_MR_GROWN_LISTS); a grown list never declares a mod, only referencing the mod's entity does. */
static char *ms_reg_text(const ms_file *f, size_t *len);

static int ms_registry_grown(ms_index *x)
{
    const char **names = NULL;
    int i, k, cap = 0, n = 0;
    x->grown = NULL;
    x->ngrown = 0;
    for (i = 0; i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        if (!b->admitted) continue;
        for (k = b->first_file; k < b->first_file + b->file_count; ++k) {
            ms_file *f = &x->files[k];
            size_t len = 0;
            char *t, spawn[512];
            int q;
            if ((!f->served && f->alt_of < 0) || f->edit || f->is_shadow || !ms_is_type(f->ptype, "entityDef") || !f->pname) continue;
            if (!(t = ms_reg_text(f, &len))) continue;
            q = sh_modregistry_placeable_encounter(t, len, spawn, sizeof spawn);
            HeapFree(GetProcessHeap(), 0, t);
            if (!q) continue;
            for (q = b->first_file; q < b->first_file + b->file_count; ++q) {
                const ms_file *e = &x->files[q];
                int d, held = 0;
                if ((!e->served && e->alt_of < 0) || e->edit || e->is_shadow || !ms_is_type(e->ptype, "snapAiEncounter") || !e->pname ||
                    _stricmp(e->pname, spawn)) continue;
                f->placeable_encounter = 1;
                f->encounter_need = (e->served ? q : e->alt_of) + 1;
                if (b->place || !e->served || !f->served) break;
                for (d = 0; d < n && !held; ++d) held = !_stricmp(names[d], e->pname);
                if (held) break;
                if (!ms_grow((void **)&names, &cap, n + 1, sizeof(char *))) { free(names); return 0; }
                names[n++] = e->pname;
                break;
            }
        }
    }
    if (n) {
        x->grown = (const char **)ms_alloc(x, sizeof(char *) * (size_t)n);
        if (!x->grown) { free(names); return 0; }
        memcpy((void *)x->grown, names, sizeof(char *) * (size_t)n);
        x->ngrown = n;
    }
    free(names);
    if (x->ngrown) ms_log("registry: the editor's encounter pickers offer %d single-demon encounter(s) of the installed mods",
                          x->ngrown);
    return 1;
}

static const ms_file *ms_bundle_find_decl(const ms_index *x, const ms_bundle *b, const char *ptype, const char *pname)
{
    int k;
    if (!pname || !pname[0]) return NULL;
    for (k = b->first_file; k < b->first_file + b->file_count; ++k) {
        const ms_file *f = &x->files[k];
        if ((!f->served && f->alt_of < 0) || f->edit || f->is_shadow || !f->pname) continue;
        if (ms_is_type(f->ptype, ptype) && !_stricmp(f->pname, pname)) return f;
    }
    return NULL;
}

/* Discover Toybox weapons of admitted root builds along the decl chain:
 * snapEditorEntityDef -> entityDef -> useableComponentDecl (propItem) -> inventoryDecl (weapon). */
static int ms_registry_grown_weapons(ms_index *x)
{
    sh_mr_weapon *list = NULL;
    int i, k, cap = 0, n = 0;
    x->grown_weapons = NULL;
    x->ngrown_weapons = 0;
    for (i = 0; i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        if (!b->admitted || b->place) continue;
        for (k = b->first_file; k < b->first_file + b->file_count; ++k) {
            const ms_file *sf = &x->files[k], *ef, *pf, *wf;
            char *st = NULL, *et = NULL, *pt = NULL, *wt = NULL;
            size_t slen = 0, elen = 0, plen = 0, wlen = 0;
            char sedef_ent[512] = "", disp[256] = "", desc[256] = "";
            char ent_static[512] = "", ent_pinata[512] = "", prop_name[512] = "", wep_name[512] = "";
            int d, held = 0;
            if (!sf->served || sf->edit || sf->is_shadow || !ms_is_type(sf->ptype, "snapEditorEntityDef")) continue;
            if (!(st = ms_reg_text(sf, &slen))) continue;
            if (!sh_modregistry_decl_string(st, slen, "entityDef", sedef_ent, sizeof sedef_ent) || !sedef_ent[0]) {
                HeapFree(GetProcessHeap(), 0, st);
                continue;
            }
            (void)sh_modregistry_decl_string(st, slen, "displayNameTag", disp, sizeof disp);
            (void)sh_modregistry_decl_string(st, slen, "displayDescriptionTag", desc, sizeof desc);
            HeapFree(GetProcessHeap(), 0, st);

            ef = ms_bundle_find_decl(x, b, "entityDef", sedef_ent);
            if (!ef || !(et = ms_reg_text(ef, &elen))) continue;
            (void)sh_modregistry_decl_string(et, elen, "entityStatic", ent_static, sizeof ent_static);
            (void)sh_modregistry_decl_string(et, elen, "entityPinata", ent_pinata, sizeof ent_pinata);
            (void)sh_modregistry_decl_string(et, elen, "useableComponentDecl", prop_name, sizeof prop_name);
            if (!disp[0]) (void)sh_modregistry_decl_string(et, elen, "displayName", disp, sizeof disp);
            HeapFree(GetProcessHeap(), 0, et);

            if (!ent_static[0]) strncpy_s(ent_static, sizeof ent_static, sedef_ent, _TRUNCATE);
            if (!prop_name[0] && _stricmp(ent_static, sedef_ent) != 0) {
                const ms_file *esf = ms_bundle_find_decl(x, b, "entityDef", ent_static);
                size_t eslen = 0;
                char *est = esf ? ms_reg_text(esf, &eslen) : NULL;
                if (est) {
                    (void)sh_modregistry_decl_string(est, eslen, "useableComponentDecl", prop_name, sizeof prop_name);
                    HeapFree(GetProcessHeap(), 0, est);
                }
            }
            if (!prop_name[0]) continue;
            pf = ms_bundle_find_decl(x, b, "propItem", prop_name);
            if (!pf || !(pt = ms_reg_text(pf, &plen))) continue;
            (void)sh_modregistry_decl_string(pt, plen, "inventoryDecl", wep_name, sizeof wep_name);
            HeapFree(GetProcessHeap(), 0, pt);
            if (!wep_name[0]) continue;

            wf = ms_bundle_find_decl(x, b, "weapon", wep_name);
            if (!wf || !wf->served) continue;
            for (d = 0; d < n && !held; ++d) held = !_stricmp(list[d].weapon, wf->pname);
            if (held) continue;

            if ((wt = ms_reg_text(wf, &wlen)) != NULL) {
                if (!disp[0]) (void)sh_modregistry_decl_string(wt, wlen, "displayName", disp, sizeof disp);
                if (!desc[0]) (void)sh_modregistry_decl_string(wt, wlen, "description", desc, sizeof desc);
                if (!ent_pinata[0]) {
                    char wdrop[512] = "";
                    if (sh_modregistry_decl_string(wt, wlen, "entityDef", wdrop, sizeof wdrop) && wdrop[0] &&
                        ms_bundle_find_decl(x, b, "entityDef", wdrop))
                        strncpy_s(ent_pinata, sizeof ent_pinata, wdrop, _TRUNCATE);
                }
                HeapFree(GetProcessHeap(), 0, wt);
            }
            if (!ent_pinata[0]) strncpy_s(ent_pinata, sizeof ent_pinata, ent_static, _TRUNCATE);
            if (!ms_grow((void **)&list, &cap, n + 1, sizeof *list)) { free(list); return 0; }
            list[n].weapon = wf->pname;
            list[n].display_name = disp[0] ? ms_strdup(x, disp) : wf->pname;
            list[n].description = desc[0] ? ms_strdup(x, desc) : "";
            list[n].entity_static = ms_strdup(x, ent_static);
            list[n].entity_pinata = ms_strdup(x, ent_pinata);
            if (!list[n].display_name || !list[n].description || !list[n].entity_static || !list[n].entity_pinata) {
                free(list);
                return 0;
            }
            n++;
        }
    }
    if (n) {
        x->grown_weapons = (sh_mr_weapon *)ms_alloc(x, sizeof *x->grown_weapons * (size_t)n);
        if (!x->grown_weapons) { free(list); return 0; }
        memcpy(x->grown_weapons, list, sizeof *x->grown_weapons * (size_t)n);
        x->ngrown_weapons = n;
    }
    free(list);
    if (x->ngrown_weapons)
        ms_log("registry: the editor's weapon pickers offer %d weapon(s) of the installed mods", x->ngrown_weapons);
    return 1;
}

static int ms_bundle_has_hands_subwebs(const ms_bundle *b)
{
    return b && b->registries && strstr(b->registries, "\"" SH_HS_REGISTRY_KEY "\"") != NULL;
}

/* The synthetic files, after ms_resolve (winners known), before the tables. */
static int ms_registry_files(ms_index *x)
{
    ms_req_list l = { NULL, 0, 0, 0 };
    int i, k, any_hs = 0, any_wpn = 0;
    ms_bundle *pb;
    x->reg_count = 0;
    for (i = 0; i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        if (!b->admitted) continue;
        if (b->edits)
            (void)sh_dt_edits_files(b->edits, b->edits_len, ms_req_list_add, &l);
        if (ms_bundle_has_hands_subwebs(b)) any_hs = 1;
        for (k = b->first_file; !any_wpn && k < b->first_file + b->file_count; ++k) {
            const ms_file *f = &x->files[k];
            if (f->served && !f->edit && !f->is_shadow && ms_is_type(f->ptype, "weapon")) any_wpn = 1;
        }
    }
    if (any_hs) {
        ms_req_list_add(&l, SH_HS_TARGET_MP, NULL);
        ms_req_list_add(&l, SH_HS_TARGET_MP_D1, NULL);
        ms_req_list_add(&l, SH_HS_TARGET_SP, NULL);
        ms_req_list_add(&l, SH_HS_TARGET_SP_D1, NULL);
    }
    if (!ms_registry_grown(x)) goto oom;
    if (!ms_registry_grown_weapons(x)) goto oom;
    for (i = 0; x->ngrown && i < SH_MR_GROWN_LIST_COUNT; ++i) ms_req_list_add(&l, SH_MR_GROWN_LISTS[i], NULL);
    if (x->ngrown) ms_req_list_add(&l, SH_MR_FLAG_PICKER, NULL);
    if (x->ngrown_weapons) {
        ms_req_list_add(&l, SH_MR_WEAPON_INSPECTOR, NULL);
        ms_req_list_add(&l, SH_MR_WEAPON_SPAWNER_INSPECTOR, NULL);
    }
    if (any_wpn) {
        for (i = 0; i < SH_MR_UNIVERSAL_AMMO_COUNT; ++i)
            ms_req_list_add(&l, SH_MR_UNIVERSAL_AMMO_TABLES[i], NULL);
    }
    if (l.oom) goto oom;
    if (l.n > 1) qsort(l.reqs, (size_t)l.n, sizeof *l.reqs, ms_req_cmp);
    /* The pseudo-bundle one past the count. */
    if (!ms_grow((void **)&x->bundles, &x->cbundles, x->nbundles + 1, sizeof(ms_bundle))) goto oom;
    pb = &x->bundles[x->nbundles];
    memset(pb, 0, sizeof *pb);
    pb->dir = pb->folder = "";
    pb->id = "snapmap-plus.registries";
    pb->hash = "";
    pb->name = "game files generated by the product from the declared mods' edits";
    pb->rank = -1;
    pb->cause = _strdup("the product's generated game files, per map");
    x->reg_made = 1;
    pb->first_file = x->nfiles;
    x->reg_bundle = x->nbundles;
    x->reg_first = x->nfiles;
    for (k = 0; k < l.n; ++k) {
        ms_file *f;
        int w = -1, j;
        const char *rest, *slash, *type;
        size_t n;
        if (strncmp(l.reqs[k], "generated/decls/", 16)) continue;
        rest = l.reqs[k] + 16;
        slash = strchr(rest, '/');
        n = strlen(rest);
        if (!slash || n < 6 || strcmp(rest + n - 5, ".decl")) continue;
        type = sh_mb_decl_type(rest, (size_t)(slash - rest));
        if (!ms_grow((void **)&x->files, &x->cfiles, x->nfiles + 1, sizeof(ms_file))) goto oom;
        f = &x->files[x->nfiles];
        memset(f, 0, sizeof *f);
        f->bundle = x->reg_bundle;
        f->request = ms_strdup(x, l.reqs[k]);
        f->disk = "";
        if (!f->request) goto oom;
        f->ptype = type ? type : ms_strndup(x, rest, (size_t)(slash - rest));
        f->pname = ms_strndup(x, slash + 1, strlen(slash + 1) - 5);
        if (!f->pname || !f->ptype) goto oom;
        f->reg = f->request + 16;
        f->is_decl = 1;
        f->is_shadow = 1;                 /* a game name: with nothing generated the game's bytes come back */
        f->rank = ms_rank(f->ptype);
        f->registry = x->reg_count + 1;
        f->alt_of = -1;
        f->scope_alt = -1;
        f->scope_last = -1;
        for (j = 0; j < x->nfiles && w < 0; ++j)
            if (x->files[j].served && x->bundles[x->files[j].bundle].admitted && !strcmp(x->files[j].request, f->request)) w = j;
        if (w >= 0) x->files[w].registry_of = x->nfiles + 1;
        else f->registry_keyed = 1;
        x->nfiles++;
        x->reg_count++;
    }
    pb->file_count = x->reg_count;
    x->reg_xtext = (const char **)ms_alloc(x, sizeof(char *) * (size_t)(x->reg_count + 1));
    x->reg_xlen = (size_t *)ms_alloc(x, sizeof(size_t) * (size_t)(x->reg_count + 1));
    x->reg_xread = (unsigned char *)ms_alloc(x, (size_t)(x->reg_count + 1));
    if (!x->reg_xtext || !x->reg_xlen || !x->reg_xread) goto oom;
    memset((void *)x->reg_xtext, 0, sizeof(char *) * (size_t)(x->reg_count + 1));
    memset(x->reg_xlen, 0, sizeof(size_t) * (size_t)(x->reg_count + 1));
    memset(x->reg_xread, 0, (size_t)(x->reg_count + 1));
    ms_req_list_free(&l);
    return 1;
oom:
    ms_req_list_free(&l);
    return 0;
}

/* Which bundles the generator reads: edits, a served file at a registry's
 * name, or an encounter (the conductor's bits). */
static void ms_registry_relevant(ms_index *x)
{
    int i, k, r;
    x->has_weapon_decls = 0;
    for (i = 0; i < x->nbundles; ++i) {
        ms_bundle *b = &x->bundles[i];
        b->reg_relevant = 0;
        b->has_weapon_decls = 0;
        if (!b->admitted) continue;
        b->reg_relevant = b->edits != NULL || ms_bundle_has_hands_subwebs(b);
        for (k = b->first_file; k < b->first_file + b->file_count; ++k) {
            const ms_file *f = &x->files[k];
            if (!f->edit && !f->is_shadow &&
                (ms_is_type(f->ptype, "weapon") || ms_is_type(f->ptype, "snapPropertyInspector_WeaponComponentFromEntity"))) {
                b->has_weapon_decls = 1;
                x->has_weapon_decls = 1;
                b->reg_relevant = 1;
            }
            if (!b->reg_relevant) {
                b->reg_relevant = ms_is_type(f->ptype, "snapAiEncounter");
                for (r = 0; r < x->reg_count && !b->reg_relevant; ++r)
                    b->reg_relevant = f->served && !strcmp(f->request, x->files[x->reg_first + r].request);
            }
        }
    }
}

static ms_body *ms_reg_body_new(ms_index *x, const char *p, size_t len)
{
    ms_body *m = (ms_body *)ms_alloc(x, sizeof *m);
    unsigned char *b = (unsigned char *)ms_alloc(x, len ? len : 1);
    if (!m || !b) return NULL;
    memset(m, 0, sizeof *m);
    memcpy(b, p, len);
    m->p = b;
    m->len = len;
    return m;
}

/* A file's bytes as a NUL-terminated process-heap text, or NULL. */
static char *ms_reg_text(const ms_file *f, size_t *len)
{
    size_t n = 0;
    unsigned char *raw = ms_file_raw(f, &n), *t;
    *len = 0;
    if (!raw) return NULL;
    t = (unsigned char *)HeapReAlloc(GetProcessHeap(), 0, raw, n + 1);
    if (!t) { HeapFree(GetProcessHeap(), 0, raw); return NULL; }
    t[n] = 0;
    *len = n;
    return (char *)t;
}

/* The game's text of registry file k, read once per index through the
 * installed-content reader (nothing is generated for one it cannot read). */
static void ms_registry_stock(ms_index *x, int k)
{
    const ms_file *f = &x->files[x->reg_first + k];
    char sha[SH_MB_HASH_HEX + 1];
    unsigned long long size = 0;
    unsigned char *bytes = NULL;
    size_t len = 0;
    if (x->reg_xread[k]) return;
    x->reg_xread[k] = 1;
    if (sh_mb_stock_identify(f->request, sha, &size) == SH_MB_STOCK_OK &&
        sh_mb_stock_read(f->request, sha, &bytes, &len, f->request, NULL) == SH_MB_STOCK_OK) {
        char *t = (char *)ms_alloc(x, len + 1);
        if (t) { memcpy(t, bytes, len); t[len] = 0; x->reg_xtext[k] = t; x->reg_xlen[k] = len; }
        HeapFree(GetProcessHeap(), 0, bytes);
    } else ms_log("registry: the game's %s could not be read; nothing is generated for it", f->request);
}

static int ms_reg_order(const void *a, const void *b)
{
    const ms_bundle *x = *(const ms_bundle *const *)a, *y = *(const ms_bundle *const *)b;
    int c;
    if (x->rank >= 0 || y->rank >= 0) {
        if (x->rank < 0) return 1;
        if (y->rank < 0) return -1;
        return x->rank < y->rank ? -1 : x->rank > y->rank;
    }
    c = strcmp(x->id, y->id);
    return c ? c : strcmp(x->hash, y->hash);
}

static int ms_reg_own(char ***owned, int *n, int *cap, char *text)
{
    if (!text) return 0;
    if (!ms_grow((void **)owned, cap, *n + 1, sizeof(char *))) { HeapFree(GetProcessHeap(), 0, text); return 0; }
    (*owned)[(*n)++] = text;
    return 1;
}

/* Generate the registry files for the bundles in `set` (serving order). */
static int ms_entity_unavailable(void *context, const char *name)
{
    const ms_index *x = (const ms_index *)context;
    return ms_actor_unavailable(x, ms_provider(x, "entityDef", name));
}

static void ms_single_actor(void *context, int encounter, const char *actor)
{
    ms_index *x = (ms_index *)context;
    int f = ms_provider(x, "entityDef", actor);
    if (f >= 0 && encounter >= 0 && encounter < x->nfiles) x->files[encounter].encounter_need = f + 1;
}

static ms_reg_memo *ms_registry_generate(ms_index *x, ms_bundle **set, int n, uint64_t sig, int grow)
{
    sh_mr_source *src = (sh_mr_source *)calloc((size_t)(n ? n : 1), sizeof *src);
    sh_mr_decl **decls = (sh_mr_decl **)calloc((size_t)(n ? n : 1), sizeof *decls);
    char **derived = (char **)calloc((size_t)(n ? n : 1), sizeof *derived);   /* a shadow's edits (malloc'd) */
    sh_mr_target *tg = (sh_mr_target *)calloc((size_t)(x->reg_count + 1), sizeof *tg);
    char **owned = NULL;
    int nowned = 0, cowned = 0, i, k;
    sh_mr_choice *choices = (sh_mr_choice *)calloc((size_t)(g_scope_nchoice + 1), sizeof *choices);
    sh_mr_result r;
    ms_reg_memo *m = NULL;
    memset(&r, 0, sizeof r);
    if (!src || !decls || !derived || !tg || !choices) goto done;
    for (k = 0; k < x->reg_count; ++k) {
        ms_registry_stock(x, k);
        tg[k].request = x->files[x->reg_first + k].request;
        tg[k].text = x->reg_xtext[k];
        tg[k].len = x->reg_xlen[k];
    }
    for (i = 0; i < g_scope_nchoice; ++i) { choices[i].slot = g_scope_choice[i].slot; choices[i].key = g_scope_choice[i].key; }
    for (i = 0; i < n; ++i) {
        ms_bundle *b = set[i];
        sh_mr_source *s = &src[i];
        int declared = b->rank >= 0;
        int nd = 0, want_decls = declared && b->edits && strstr(b->edits, SH_MB_REGISTRY_CONDUCTOR) != NULL;
        s->key = b->id;
        s->who = ms_strdup(x, ms_label(b));
        s->editor_only = !declared;
        if (x->refusals) {
            s->entity_unavailable = ms_entity_unavailable;
            s->single_actor = ms_single_actor;
            s->context = x;
        }
        if (declared) {
            s->edits = b->edits;
            s->edits_len = b->edits_len;
        }
        /* A shadow at a registry's name: its diff against the
         * game's text is its edits (declared bundles only). */
        for (k = b->first_file; declared && k < b->first_file + b->file_count; ++k) {
            const ms_file *f = &x->files[k];
            int q;
            if (!f->served || f->edit || !f->registry_of) continue;
            q = f->registry_of - 1 - x->reg_first;
            if (q < 0 || q >= x->reg_count || !tg[q].text) continue;
            {
                size_t len = 0;
                char *t = ms_reg_text(f, &len), cause[SH_DT_CAUSE_CAP], *one;
                if (!ms_reg_own(&owned, &nowned, &cowned, t)) continue;
                one = sh_dt_diff(f->request, tg[q].text, tg[q].len, t, len, NULL, cause, sizeof cause);
                if (!one) {
                    ms_log("registry: %s: %s's copy of %s does not parse (%s); it adds nothing", ms_label(b), b->id, f->request,
                           cause);
                    continue;
                }
                {
                    size_t ol = derived[i] ? strlen(derived[i]) : 0, al = strlen(one);
                    char *g = (char *)realloc(derived[i], ol + al + 3);
                    if (g) {
                        if (!ol) { g[0] = '['; memcpy(g + 1, one, al); g[al + 1] = ']'; g[al + 2] = 0; }
                        else { g[ol - 1] = ','; memcpy(g + ol, one, al); g[ol + al] = ']'; g[ol + al + 1] = 0; }
                        derived[i] = g;
                    }
                }
                free(one);
                if (!_stricmp(f->request, SH_MB_REGISTRY_CONDUCTOR)) want_decls = 1;
                ms_log("registry: %s carries its own %s; its edits against the game's text are applied", ms_label(b),
                       f->request);
            }
        }
        /* The derived edits join the build's own (an edited copy of another registry file, the conductor's among
         * them): both apply, neither replaces the other. */
        if (declared && derived[i] && b->edits && b->edits_len > 2 && b->edits[0] == '[') {
            size_t dl = strlen(derived[i]), el = b->edits_len;
            char *both = (char *)malloc(el + dl + 2);
            while (el > 1 && b->edits[el - 1] != ']') el--;   /* to the array's closing bracket */
            el--;                                              /* "[a,b" */
            if (both && el >= 1) {
                memcpy(both, b->edits, el);   /* "[a,b" */
                both[el] = ',';
                memcpy(both + el + 1, derived[i] + 1, dl);   /* "c,d]" and its NUL */
                free(derived[i]);
                derived[i] = both;
            } else free(both);
        }
        if (declared && derived[i]) { s->edits = derived[i]; s->edits_len = strlen(derived[i]); }
        if (want_decls || b->has_weapon_decls) {
            decls[i] = (sh_mr_decl *)calloc((size_t)(b->file_count ? b->file_count : 1), sizeof **decls);
            if (!decls[i]) goto done;
            for (k = b->first_file; k < b->first_file + b->file_count; ++k) {
                const ms_file *f = &x->files[k];
                int kind = -1;
                size_t len = 0;
                char *t;
                if (want_decls && ms_is_type(f->ptype, "snapAiScore")) kind = SH_MR_DECL_SCORE;
                else if (want_decls && ms_is_type(f->ptype, "snapAiEncounter")) kind = SH_MR_DECL_ENCOUNTER;
                else if (b->has_weapon_decls && f->served && !f->edit && !f->is_shadow &&
                         ms_is_type(f->ptype, "weapon")) kind = SH_MR_DECL_WEAPON;
                else if (b->has_weapon_decls && f->served && !f->edit && !f->is_shadow &&
                         ms_is_type(f->ptype, "snapPropertyInspector_WeaponComponentFromEntity")) kind = SH_MR_DECL_WEAPON_INSP;
                else if (declared && b->has_weapon_decls && f->served && !f->edit && !f->is_shadow &&
                         ms_is_type(f->ptype, "ammo")) kind = SH_MR_DECL_AMMO;
                if (kind < 0) continue;
                t = ms_reg_text(f, &len);
                if (!ms_reg_own(&owned, &nowned, &cowned, t)) continue;
                decls[i][nd].text = t;
                decls[i][nd].len = len;
                decls[i][nd].name = f->pname;
                decls[i][nd].score = kind;
                decls[i][nd].id = k;
                nd++;
            }
            s->decls = decls[i];
            s->ndecls = nd;
        }
    }
    if (!sh_modregistry_generate_ex(src, n, tg, x->reg_count, choices, g_scope_nchoice, grow ? x->grown : NULL,
                                    grow ? x->ngrown : 0, grow ? x->grown_weapons : NULL,
                                    grow ? x->ngrown_weapons : 0, &r)) goto done;
    m = (ms_reg_memo *)ms_alloc(x, sizeof *m);
    if (!m) goto done;
    memset(m, 0, sizeof *m);
    m->sig = sig;
    m->nsources = n;
    for (i = 0; i < r.nentries; ++i) {
        unsigned bit = r.entries[i].bit;
        int b;
        for (b = 19; b < 32; ++b) if (bit == (1u << b) && !m->standin[b]) m->standin[b] = r.entries[i].standin;
    }
    if (r.nsingles) {
        m->singles = (sh_mr_single *)ms_alloc(x, sizeof *m->singles * (size_t)r.nsingles);
        if (!m->singles) { m = NULL; goto done; }
        for (i = 0; i < r.nsingles; ++i) {
            m->singles[i].file = r.singles[i].file;
            m->singles[i].actor = ms_strdup(x, r.singles[i].actor);
            if (!m->singles[i].actor) { m = NULL; goto done; }
        }
        m->nsingles = r.nsingles;
    }
    if (r.nentries) {
        m->pin_salt = (const char **)ms_alloc(x, sizeof(char *) * (size_t)r.nentries);
        m->pin_slot = (const char **)ms_alloc(x, sizeof(char *) * (size_t)r.nentries);
        for (i = 0; m->pin_salt && m->pin_slot && i < r.nentries; ++i) {
            const sh_mr_entry *e = &r.entries[i];
            char slot[600];
            int b;
            if (e->shared || !e->encounter || !src[e->source].key) continue;
            for (b = SH_MR_BIT_FIRST; b <= SH_MR_BIT_LAST && e->bit != (1u << b); ++b) {}
            if (b > SH_MR_BIT_LAST) continue;
            _snprintf_s(slot, sizeof slot, _TRUNCATE, "%s%d/%s", SH_MR_PIN, b, e->encounter);
            if (!sh_modregistry_slot_valid(slot)) continue;
            m->pin_salt[m->npins] = ms_strdup(x, src[e->source].key);
            m->pin_slot[m->npins] = ms_strdup(x, slot);
            if (m->pin_salt[m->npins] && m->pin_slot[m->npins]) m->npins++;
        }
    }
    m->body = (ms_body **)ms_alloc(x, sizeof(ms_body *) * (size_t)(x->reg_count ? x->reg_count : 1));
    m->gate = (int *)ms_alloc(x, sizeof(int) * (size_t)(x->reg_count ? x->reg_count : 1));
    if (!m->body || !m->gate) { m = NULL; goto done; }
    memset(m->body, 0, sizeof(ms_body *) * (size_t)(x->reg_count ? x->reg_count : 1));
    for (k = 0; k < x->reg_count; ++k) {
        m->gate[k] = -1;
        if (k < r.ntargets && r.text[k]) m->body[k] = ms_reg_body_new(x, r.text[k], r.len[k]);
        /* The gates of the generated texts: the first contributing source with requirements. */
        for (i = 0; k < r.ntargets && i < n && m->gate[k] < 0; ++i)
            if (r.used[k][i] && ms_req_needs(set[i])) m->gate[k] = (int)(set[i] - x->bundles);
    }
    /* Additive first-person hands animWeb subWeb composition from declared bundles. */
    {
        const char **hs_texts = NULL;
        size_t *hs_lens = NULL;
        int n_hs = 0, c_hs = 0, first_hs_gate = -1;
        for (i = 0; i < n; ++i) {
            ms_bundle *b = set[i];
            char **hreqs = NULL;
            int nhreqs = 0, hi;
            if (b->rank < 0 || !ms_bundle_has_hands_subwebs(b)) continue;
            if (!sh_hs_registry_requests(b->registries, &hreqs, &nhreqs)) continue;
            for (hi = 0; hi < nhreqs; ++hi) {
                int fi;
                for (fi = b->first_file; fi < b->first_file + b->file_count && fi < x->nfiles; ++fi) {
                    const ms_file *f = &x->files[fi];
                    size_t flen = 0;
                    char *ftext;
                    if (!f->request || _stricmp(f->request, hreqs[hi]) != 0) continue;
                    if (f->withdrawn || InterlockedCompareExchange((volatile LONG *)&f->view_off, 0, 0)) break;
                    ftext = ms_reg_text(f, &flen);
                    if (!ftext) break;
                    if (!ms_reg_own(&owned, &nowned, &cowned, ftext)) break;
                    if (n_hs == c_hs) {
                        int nc = c_hs ? c_hs * 2 : 8;
                        const char **gt = (const char **)realloc((void *)hs_texts, (size_t)nc * sizeof *gt);
                        size_t *gl = gt ? (size_t *)realloc(hs_lens, (size_t)nc * sizeof *gl) : NULL;
                        if (!gt || !gl) { if (gt) hs_texts = gt; break; }
                        hs_texts = gt;
                        hs_lens = gl;
                        c_hs = nc;
                    }
                    hs_texts[n_hs] = ftext;
                    hs_lens[n_hs] = flen;
                    n_hs++;
                    if (first_hs_gate < 0 && ms_req_needs(b)) first_hs_gate = (int)(b - x->bundles);
                    break;
                }
            }
            sh_hs_requests_free(hreqs, nhreqs);
        }
        if (n_hs > 0) {
            for (k = 0; k < x->reg_count; ++k) {
                const char *base_p;
                size_t base_len;
                char *comp = NULL;
                size_t comp_len = 0;
                sh_hs_stats hstats;
                if (_stricmp(tg[k].request, SH_HS_TARGET_MP) != 0 &&
                    _stricmp(tg[k].request, SH_HS_TARGET_MP_D1) != 0 &&
                    _stricmp(tg[k].request, SH_HS_TARGET_SP) != 0 &&
                    _stricmp(tg[k].request, SH_HS_TARGET_SP_D1) != 0)
                    continue;
                base_p = m->body[k] ? (const char *)m->body[k]->p : tg[k].text;
                base_len = m->body[k] ? m->body[k]->len : tg[k].len;
                if (!base_p || !base_len) continue;
                {
                    int hrc = sh_hands_subweb_compose(base_p, base_len, hs_texts, hs_lens, n_hs,
                                                      &comp, &comp_len, &hstats);
                    if (hrc == SH_HS_ERR_EDGE_LIMIT) {
                        ms_log("hands-subweb: REFUSED %s (%d total edges exceeds %d safety ceiling; "
                               "DOOM 2016's signed int16 edgeIndex overflows at %d and corrupts heap memory -- "
                               "share subWebs across variants or omit unused bringup_intro nodes)",
                               tg[k].request, hstats.edges_total, SH_HS_EDGE_LIMIT, SH_HS_ENGINE_EDGE_MAX);
                    } else if (hrc == 1 && comp) {
                        if (hstats.edge_warn) {
                            ms_log("hands-subweb: WARNING %s has %d total edges (above %d warning threshold; "
                                   "DOOM 2016's signed int16 edgeIndex ceiling is %d)",
                                   tg[k].request, hstats.edges_total, SH_HS_EDGE_WARN, SH_HS_ENGINE_EDGE_MAX);
                        }
                        if (hstats.models_added > 0 || hstats.subwebs_added > 0) {
                            ms_body *nb = ms_reg_body_new(x, comp, comp_len);
                            if (nb) {
                                m->body[k] = nb;
                                if (m->gate[k] < 0 && first_hs_gate >= 0) m->gate[k] = first_hs_gate;
                                ms_log("hands-subweb: composed %s (+%d model(s), +%d subWeb(s), +%d weapon-switch "
                                       "edge(s), %d total edges from %d fragment(s))",
                                       tg[k].request, hstats.models_added, hstats.subwebs_added,
                                       hstats.switch_edges_added, hstats.edges_total, n_hs);
                            }
                        }
                        free(comp);
                    }
                }
            }
        }
        free((void *)hs_texts);
        free(hs_lens);
    }
    if (r.nrewrites) {
        m->rw_file = (int *)ms_alloc(x, sizeof(int) * (size_t)r.nrewrites);
        m->rw_body = (ms_body **)ms_alloc(x, sizeof(ms_body *) * (size_t)r.nrewrites);
        if (m->rw_file && m->rw_body)
            for (i = 0; i < r.nrewrites; ++i) {
                m->rw_file[m->nrw] = r.rewrites[i].id;
                m->rw_body[m->nrw] = ms_reg_body_new(x, r.rewrites[i].text, r.rewrites[i].len);
                if (m->rw_body[m->nrw]) m->nrw++;
            }
    }
    if (r.nlines) {
        m->lines = (const char **)ms_alloc(x, sizeof(char *) * (size_t)r.nlines);
        if (m->lines)
            for (i = 0; i < r.nlines; ++i) {
                m->lines[m->nlines] = ms_strdup(x, r.lines[i]);
                if (m->lines[m->nlines]) m->nlines++;
            }
    }
    m->next = x->reg_memo;
    x->reg_memo = m;
done:
    sh_modregistry_result_free(&r);
    for (i = 0; i < nowned; ++i) HeapFree(GetProcessHeap(), 0, owned[i]);
    free(owned);
    for (i = 0; i < n; ++i) {
        if (decls) free(decls[i]);
        if (derived) free(derived[i]);
    }
    free(src); free(decls); free(derived); free(tg);
    return m;
}

/* Two listings' registries serve the same bytes: per registry file the same
 * text, and the same rewritten decls. */
static int ms_reg_same(const ms_index *x, const ms_reg_memo *a, const ms_reg_memo *b)
{
    int k, i;
    if (a == b) return 1;
    for (k = 0; k < x->reg_count; ++k) {
        const ms_body *ba = a ? a->body[k] : NULL;
        const ms_body *bb = b ? b->body[k] : NULL;
        if (ba || bb) {
            if (!ba || !bb || ba->len != bb->len || memcmp(ba->p, bb->p, ba->len)) return 0;
        }
    }
    if ((a ? a->nrw : 0) != (b ? b->nrw : 0)) return 0;
    for (i = 0; a && b && i < a->nrw; ++i)
        if (a->rw_file[i] != b->rw_file[i] || a->rw_body[i]->len != b->rw_body[i]->len ||
            memcmp(a->rw_body[i]->p, b->rw_body[i]->p, a->rw_body[i]->len)) return 0;
    return 1;
}

/* The game's spawnAIType_t gains a member per free bit (sh_modregistry_flag_name), once: the AI Filter's flag
 * picker offers, reads and writes a type only by the name of a member (modregistry.h), and a map's saved mask names
 * a ported demon's type by it. The type system's call is bound at install (dllmain.c); retried until it answers. */
static sh_modserve_enum_extend_fn g_enum_extend;

void sh_modserve_set_enum_extend(sh_modserve_enum_extend_fn fn) { g_enum_extend = fn; }

static void ms_spawn_type_members(void)
{
    static volatile LONG done;
    static char names[SH_MR_BIT_LAST - SH_MR_BIT_FIRST + 1][32];
    const char *list[SH_MR_BIT_LAST - SH_MR_BIT_FIRST + 1];
    long long values[SH_MR_BIT_LAST - SH_MR_BIT_FIRST + 1];
    int b, n = 0, r;
    if (!g_enum_extend || InterlockedCompareExchange(&done, 0, 0)) return;
    for (b = SH_MR_BIT_FIRST; b <= SH_MR_BIT_LAST; ++b) {
        if (!sh_modregistry_flag_name(1u << b, names[n], sizeof names[n])) continue;
        list[n] = names[n];
        values[n++] = (long long)(1u << b);
    }
    r = g_enum_extend("spawnAIType_t", list, values, n);
    if (r < 0) return;                     /* the type system is not up yet */
    InterlockedExchange(&done, 1);
    if (r > 0) ms_log("registry: spawnAIType_t holds %d member(s) for ported demons' types (SPAWN_AI_TYPE_MOD_%d .. %d)",
                      r, SH_MR_BIT_FIRST, SH_MR_BIT_LAST);
    else ms_log("registry: spawnAIType_t takes no member for ported demons' types (it holds them already, or its record is not writable)");
}

char *sh_modserve_shared_actor(const char *encounter)
{
    char *actor = NULL;
    const ms_reg_memo *m;
    ms_index *x;
    int i, file;
    if (!encounter || _strnicmp(encounter, "mods/", 5)) return NULL;
    InterlockedIncrement(&g_readers);
    x = g_index;
    m = x ? (const ms_reg_memo *)InterlockedCompareExchangePointer((PVOID volatile *)&x->reg_cur, NULL, NULL) : NULL;
    if (m && m->nsingles && (file = ms_provider(x, "snapAiEncounter", encounter)) >= 0) {
        file = ms_scoped(x, file);
        for (i = 0; file >= 0 && i < m->nsingles; ++i) {
            if (m->singles[i].file != file || x->files[file].withdrawn) continue;
            actor = _strdup(m->singles[i].actor);
            break;
        }
    }
    InterlockedDecrement(&g_readers);
    return actor;
}

int sh_modserve_spawn_pins(void (*fn)(void *context, const char *salt, const char *slot), void *context)
{
    ms_index *x;
    const ms_reg_memo *m;
    int i, n = 0;
    AcquireSRWLockShared(&g_build_lock);
    x = g_index;
    m = x ? x->reg_cur : NULL;
    for (i = 0; m && i < m->npins; ++i) {
        if (fn) fn(context, m->pin_salt[i], m->pin_slot[i]);
        n++;
    }
    ReleaseSRWLockShared(&g_build_lock);
    return n;
}

/* The registries of the current listing, memoized (caller holds the scope and build locks): the bundles that
 * serve and edit a game file, in row order, editor-time bundles after the rows. Nothing is generated with map
 * scope off. Returns 1 when the generated texts changed. */
static int ms_registry_compute(ms_index *x, int on)
{
    ms_bundle **set;
    ms_reg_memo *m = NULL, *was = x->reg_cur;
    int n = 0, i;
    /* The pickers grow in the editor only: in Play (the editor's, or a launched map) no undeclared mod serves, so
     * a list naming its encounters would name decls nothing serves; the game's lists serve there. */
    int grow = (x->ngrown > 0 || x->ngrown_weapons > 0) && !(InterlockedCompareExchange(&g_scope_open, 0, 0) &&
                                                             InterlockedCompareExchange(&g_scope_play, 0, 0));
    uint64_t sig = (1469598103934665603ull ^ x->refusal_revision) * 1099511628211ull ^ (uint64_t)grow;
    if (!x->reg_count && !x->has_weapon_decls) {
        for (i = 0; i < 32; ++i) InterlockedExchange(&g_spawn_standin[i], 0);
        return 0;
    }
    if (on) ms_spawn_type_members();
    if (on) {
        set = (ms_bundle **)malloc(sizeof(ms_bundle *) * (size_t)(x->nbundles ? x->nbundles : 1));
        if (!set) return 0;
        for (i = 0; i < x->nbundles; ++i) {
            ms_bundle *b = &x->bundles[i];
            if (!b->admitted || !b->reg_relevant || b->inert) continue;
            if (b->rank < 0 && !(grow && !b->place && b->has_weapon_decls)) continue;
            set[n++] = b;   /* every serving bundle, plus editor-time root weapon bundles */
        }
        qsort(set, (size_t)n, sizeof *set, ms_reg_order);
        for (i = 0; i < n; ++i) {
            const char *h = set[i]->hash;
            int fi;
            for (; *h; ++h) sig = (sig ^ (unsigned char)*h) * 1099511628211ull;
            sig = (sig ^ (uint64_t)(set[i]->rank >= 0 ? 'D' : 'E')) * 1099511628211ull;
            sig = (sig ^ '|') * 1099511628211ull;
            if (ms_bundle_has_hands_subwebs(set[i])) {
                for (fi = set[i]->first_file; fi < set[i]->first_file + set[i]->file_count && fi < x->nfiles; ++fi) {
                    if (x->files[fi].ptype && !_stricmp(x->files[fi].ptype, "handsSubweb")) {
                        LONG off = InterlockedCompareExchange((volatile LONG *)&x->files[fi].view_off, 0, 0);
                        sig = (sig ^ (uint64_t)(off ? 1u : 2u)) * 1099511628211ull;
                    }
                }
            }
        }
        for (i = 0; i < g_scope_nchoice; ++i) {
            const char *p;
            for (p = g_scope_choice[i].slot; *p; ++p) sig = (sig ^ (unsigned char)*p) * 1099511628211ull;
            sig = (sig ^ '=') * 1099511628211ull;
            for (p = g_scope_choice[i].key; *p; ++p) sig = (sig ^ (unsigned char)*p) * 1099511628211ull;
            sig = (sig ^ ';') * 1099511628211ull;
        }
        if (n || grow) {
            for (m = x->reg_memo; m && m->sig != sig; m = m->next) {}
            if (!m) m = ms_registry_generate(x, set, n, sig, grow);
        }
        free(set);
    }
    InterlockedExchangePointer((PVOID volatile *)&x->reg_cur, m);
    for (i = 0; i < 32; ++i) InterlockedExchange(&g_spawn_standin[i], m ? (LONG)m->standin[i] : 0);
    /* What serves from now on, said when it changes: the lines of the mods the listing declares, never a memo made
     * for another map's listing. */
    if (m != was) {
        if (!m && was) ms_log("registry: no declared mod edits a game file now; the game's own files serve");
        for (i = 0; m && i < m->nlines; ++i) ms_log("registry: serving for the declared mods: %s", m->lines[i]);
    }
    return !ms_reg_same(x, was, m);
}

/* The text registry file `file` serves for the listing, or NULL. */
static ms_body *ms_reg_body(const ms_index *x, int file)
{
    const ms_reg_memo *m = (const ms_reg_memo *)InterlockedCompareExchangePointer((PVOID volatile *)&x->reg_cur, NULL, NULL);
    int k = file - x->reg_first;
    return m && k >= 0 && k < x->reg_count ? m->body[k] : NULL;
}

#include "editor_layout.inc"

/* An encounter or score decl served with the assigned spawn-type bits, or NULL. */
static ms_body *ms_reg_rewrite(const ms_index *x, int file)
{
    const ms_reg_memo *m = (const ms_reg_memo *)InterlockedCompareExchangePointer((PVOID volatile *)&x->reg_cur, NULL, NULL);
    int i;
    for (i = 0; m && i < m->nrw; ++i) if (m->rw_file[i] == file) return m->rw_body[i];
    return NULL;
}

/* A local row and its stand-in supplement are the only two declared builds of the same salt.
 * Pick the real file until the game refuses it, then use the supplement for that path. */
static int ms_local_or_standin(const ms_index *x, int first, int second)
{
    const ms_file *a = &x->files[first], *b = &x->files[second];
    const ms_bundle *ab = &x->bundles[a->bundle], *bb = &x->bundles[b->bundle];
    if (ab->rank < 0 || bb->rank < 0 || (ab->place == NULL) == (bb->place == NULL) ||
        strcmp(ab->id, bb->id)) return -1;
    int local = ab->place ? second : first;
    if (x->files[local].withdrawn != 1) return local;
    return ab->place ? first : second;
}

/* Set every admitted bundle's serve flags from the listing and the mode, then choose the file serving each
 * path (caller holds g_scope_lock and the build lock). Declared bundles serve everything they carry; a build
 * of a salt the map declares at another hash is inert. An undeclared bundle serves its names (root build only)
 * and surfaces for the Toybox, never its shadows, with no map open or in the editor, and nothing in Play. With
 * `mark`, a path whose served bytes changed is marked pending as at a rescan. Returns the bundles changed. */
static int ms_scope_compute(ms_index *x, int mark)
{
    int i, k, changed = 0, marked = 0, on = InterlockedCompareExchange(&g_scope_on, 0, 0) != 0;
    int open = InterlockedCompareExchange(&g_scope_open, 0, 0) != 0;
    int play = open && InterlockedCompareExchange(&g_scope_play, 0, 0) != 0, next = 0, av_built = 0;
    ms_avail av = { NULL, 0 };
    if (!x) return 0;
    x->scope_revision++;
    for (i = 0; i < x->nbundles; ++i) x->bundles[i].inert = 0;
    /* The declared bundles, by hash, in row order (ms_bundle_by_hash picks the root's folder, else the
     * composition); a later row naming another build of a salt already declared is not one. */
    {
        LONG *rank = (LONG *)malloc(sizeof(LONG) * ((size_t)x->nbundles + 1));
        if (!rank) return 0;
        for (i = 0; i < x->nbundles; ++i) rank[i] = -1;
        for (k = 0; k < g_scope_n; ++k) {
            int b = ms_bundle_by_hash(x, g_scope_hashes[k], 1), dup = 0;
            if (b < 0 || rank[b] >= 0) continue;
            for (i = 0; i < x->nbundles && !dup; ++i)
                dup = rank[i] >= 0 && !strcmp(x->bundles[i].id, x->bundles[b].id) &&
                      /* the stand-ins of the names a local folder lacks join that folder's build */
                      !(ms_standin_supplement(x, b) && !x->bundles[i].place);
            if (!dup) rank[b] = next++;
        }
        for (i = 0; i < x->nbundles; ++i) {
            ms_bundle *b = &x->bundles[i];
            LONG sv, roff, was_sv, was_r, was_rank;
            int inert = 0, overlay = 0;
            if (!b->admitted) continue;
            for (k = 0; k < x->nbundles && !inert; ++k)
                if (k != i && rank[k] >= 0 && rank[i] < 0 && !strcmp(x->bundles[k].id, b->id)) {
                    inert = 1;
                    /* In the editor, the root build of a salt the map names by units (its composition) serves
                     * the names the units do not carry, so the Toybox shows the local version's objects; the
                     * units win on every path they carry. */
                    overlay = !play && b->root_build && x->bundles[k].place &&
                              !strcmp(x->bundles[k].place, SH_MODSERVE_CONTENT);
                }
            if (!on || rank[i] >= 0) sv = MS_SV_ALL;
            else if (overlay) sv = (ms_scope_always(b) ? MS_SV_EDITOR : 0) | MS_SV_NEW;
            else if (inert) sv = 0;
            else if (!play && g_scope_open && ms_prefab_build(b)) sv = MS_SV_NEW;
            else if (play || !b->root_build) sv = ms_scope_always(b) ? MS_SV_EDITOR : 0;
            else sv = (ms_scope_always(b) ? MS_SV_EDITOR : 0) | MS_SV_NEW | MS_SV_RESTORE;
            /* Only a declared bundle's requirements apply: an undeclared mod's Toybox rows register without
             * them, and once a placement declares the mod they apply and what was read without them is read
             * again (ms_stale). */
            roff = on && rank[i] < 0;
            b->inert = inert;
            was_sv = InterlockedExchange(&b->sv, sv);
            was_rank = InterlockedExchange(&b->rank, on ? rank[i] : -1);
            (void)InterlockedExchange(&b->shadows_off, (sv & (MS_SV_SHADOW | MS_SV_EDITOR)) ? 0 : 1);
            was_r = InterlockedExchange(&b->req_off, roff);
            if (was_sv != sv || was_r != roff || was_rank != (on ? rank[i] : -1)) changed++;
        }
        free(rank);
    }
    /* A local row's Play view: what its closure does not reach leaves the listing while the map is played. */
    if (ms_views_apply(x, on && play)) changed++;
    /* Requirement conflicts among the bundles whose requirements apply: the mods the map chose for a cvar, then
     * the open map's rows in row order (ms_req_conflicts). */
    for (i = 0; i < x->nbundles; ++i) {
        ms_bundle *b = &x->bundles[i];
        LONG chosen = 0;
        for (k = 0; b->rank >= 0 && !chosen && k < b->req_ncvars; ++k) {
            const char *key = ms_scope_choice_key(SH_MR_SLOT_CVAR, b->req_cvars[k].name);
            chosen = key && b->id && !_stricmp(key, b->id);
        }
        (void)InterlockedExchange(&b->req_chosen, chosen);
    }
    if (ms_req_conflicts(x)) changed++;
    /* Registries from the bundles that serve (ms_registry_compute). */
    if (ms_registry_compute(x, on)) changed++;
    /* The per-path arrays are sized once to the most providers any path has. */
    int pmax = 64, s_cand[64], s_d[64], s_unres[64], s_share[64], s_order[64];
    long s_ok[64], s_ook[64];
    int *h_cand = s_cand, *h_d = s_d, *h_unres = s_unres, *h_share = s_share, *h_order = s_order;
    long *h_ok = s_ok, *h_ook = s_ook;
    for (i = 0; i < x->nfiles; ++i) if (x->files[i].alt_count + 1 > pmax) pmax = x->files[i].alt_count + 1;
    if (pmax > 64) {
        int *ints = (int *)malloc(sizeof(int) * 5 * (size_t)pmax);
        long *longs = ints ? (long *)malloc(sizeof(long) * 2 * (size_t)pmax) : NULL;
        if (!ints || !longs) {
            free(ints);
            pmax = 64;
            ms_log("scope: out of memory; a path with more than 64 providers is decided among its first 64");
        } else {
            h_cand = ints; h_d = ints + pmax; h_unres = ints + 2 * pmax; h_share = ints + 3 * pmax; h_order = ints + 4 * pmax;
            h_ok = longs; h_ook = longs + pmax;
        }
    }
    /* Each path: the file that serves it. */
    for (i = 0; i < x->nfiles; ++i) {
        ms_file *f = &x->files[i];
        int *cand = h_cand, nc = 0, *d = h_d, nd = 0, best = -1, why = MS_WHY_NONE, q, declared = 0;
        long *ok = h_ok;   /* per candidate: its row (declared), past every row (editor-time bundles), or -1 */
        LONG was;
        ms_body *body = NULL, *was_body;
        if (!f->served || !x->bundles[f->bundle].admitted) continue;
        cand[nc++] = i;
        for (k = 0; k < f->alt_count && nc < pmax; ++k) cand[nc++] = x->alts[f->alt_first + k];
        if (!on) best = i, why = MS_WHY_ONE;
        else {
            /* The providers that serve for the listing: the declared ones,
             * and editor-time bundles (they compose with the others after
             * every row). */
            for (k = 0; k < nc; ++k) {
                const ms_bundle *cb = &x->bundles[x->files[cand[k]].bundle];
                ok[k] = -1;
                if (!ms_sv_allows(x, cand[k])) continue;
                if (cb->rank >= 0) {
                    for (q = 0; q < nd; ++q) {
                        int pick = ms_local_or_standin(x, d[q], cand[k]);
                        if (pick < 0) continue;
                        d[q] = pick;
                        ok[q] = x->bundles[x->files[pick].bundle].rank;
                        break;
                    }
                    if (q < nd) continue;
                    ok[k] = cb->rank;
                    declared++;
                }
                else if (ms_scope_always(cb)) ok[k] = 1000000L + k;
                else continue;
                d[nd] = cand[k];
                ok[nd] = ok[k];
                nd++;
            }
            if (nd == 1) best = d[0], why = declared ? MS_WHY_ONE : MS_WHY_ALWAYS;
            else if (nd > 1 && !declared) {
                /* Only editor-time bundles: the static order and composition. */
                best = d[0];
                why = MS_WHY_ALWAYS;
                for (k = 1; k < nd; ++k) if (!ms_pick_same(x, d[0], NULL, d[k], NULL)) break;
                if (k < nd) {
                    body = ms_scope_compose(x, i, d, nd);
                    if (body) why = MS_WHY_COMPOSED;
                }
            } else if (nd > 1) {
                int same = 1, *unres = h_unres, *share = h_share, tie_un = 1, tie_sh = 1, bk = 0;
                for (k = 1; k < nd && same; ++k)
                    same = ms_pick_same(x, d[0], NULL, d[k], NULL);
                if (same) {
                    for (k = 1; k < nd; ++k) if (ok[k] < ok[bk]) bk = k;
                    best = d[bk], why = MS_WHY_SAME;
                } else {
                    if (!av_built) av_built = ms_avail_declared(x, &av);
                    for (k = 0; k < nd; ++k) {
                        unres[k] = av_built ? ms_unresolved(x, &av, &x->files[d[k]]) : 0;
                        share[k] = 0;
                        for (q = 0; q < nd; ++q) share[k] += ms_pick_same(x, d[k], NULL, d[q], NULL);
                    }
                    for (k = 1; k < nd; ++k) {
                        if (unres[k] != unres[bk]) { if (unres[k] < unres[bk]) bk = k; continue; }
                        if (share[k] != share[bk]) { if (share[k] > share[bk]) bk = k; continue; }
                        if (ok[k] < ok[bk]) bk = k;
                    }
                    for (k = 0; k < nd; ++k) {
                        if (unres[k] != unres[bk]) tie_un = 0;
                        if (share[k] != share[bk]) tie_sh = 0;
                    }
                    best = d[bk];
                    why = !tie_un ? MS_WHY_NEEDS : !tie_sh ? MS_WHY_SHARE : MS_WHY_ROWS;
                    {
                        /* the map's own choice between the mods that replace this file decides before any of that */
                        const char *chosen = ms_scope_choice_key(SH_MR_SLOT_BINARY, f->request);
                        for (k = 0; chosen && k < nd; ++k)
                            if (ok[k] < 1000000L && !_stricmp(x->bundles[x->files[d[k]].bundle].id, chosen)) {
                                bk = k;
                                best = d[k];
                                why = MS_WHY_CHOSEN;
                                break;
                            }
                    }
                    /* Lists and bags of the declared providers' texts compose
                     * (never two builds of one salt: only one is declared). */
                    {
                        int *order = h_order, no = 0;
                        long *ook = h_ook;
                        order[no] = best; ook[no++] = ok[bk];
                        for (k = 0; k < nd; ++k) if (d[k] != best) { order[no] = d[k]; ook[no++] = ok[k]; }
                        for (k = 1; k < no; ++k)   /* the rest in row order */
                            for (q = k; q > 1 && ook[q] < ook[q - 1]; --q) {
                                int t = order[q]; long tk = ook[q];
                                order[q] = order[q - 1]; ook[q] = ook[q - 1];
                                order[q - 1] = t; ook[q - 1] = tk;
                            }
                        body = ms_scope_compose(x, i, order, no);
                        if (body) why = MS_WHY_COMPOSED;
                    }
                }
            } else {
                if (!play && nc > 1 && g_prefab_count)
                    for (k = 0; k < nc && best < 0; ++k)
                        if (ms_sv_allows(x, cand[k]) && ms_prefab_build(&x->bundles[x->files[cand[k]].bundle]))
                            best = cand[k];
                for (k = 0; k < nc && best < 0; ++k) if (ms_sv_allows(x, cand[k])) best = cand[k];
                if (best >= 0)
                    why = ms_scope_always(&x->bundles[x->files[best].bundle]) ? MS_WHY_ALWAYS :
                          x->files[best].is_restore ? MS_WHY_SURFACE : MS_WHY_EDITOR;
            }
        }
        /* A registry's path: the text generated for the listing, else the
         * game's; any other pick: a decl served with the spawn-type bits the
         * conductor assigned. */
        if (on && f->registry_of) {
            body = ms_reg_body(x, f->registry_of - 1);
            best = body ? f->registry_of - 1 : -1;
            why = body ? MS_WHY_REGISTRY : MS_WHY_NONE;
        } else if (on && best >= 0 && !body && x->reg_cur) {
            ms_body *rw = ms_reg_rewrite(x, best);
            if (rw) body = rw;
        }
        if (f->layout) {
            f->layout->source = best;
            f->layout->source_body = body;
            f->scope_why = why;
            continue;
        }
        was = InterlockedCompareExchange(&f->scope_alt, 0, 0);
        was_body = was >= 0 && was < x->nfiles ?
            (ms_body *)InterlockedCompareExchangePointer((PVOID volatile *)&x->files[was].scope_body, NULL, NULL) : NULL;
        /* The text first, then the pick: a reader sees the new pick with its own text. */
        if (best >= 0) (void)InterlockedExchangePointer((PVOID volatile *)&x->files[best].scope_body, body);
        if (was >= 0 && was < x->nfiles && was != best)
            (void)InterlockedExchangePointer((PVOID volatile *)&x->files[was].scope_body, NULL);
        (void)InterlockedExchange(&f->scope_alt, best);
        if (mark && was != best && f->ptype && !_stricmp(f->ptype, "skeleton"))
            InterlockedIncrement(&g_skeleton_revision);
        f->scope_why = why;
        if (!mark) {
            if (best >= 0) (void)InterlockedExchange(&f->scope_last, best);
            continue;
        }
        if (!ms_kind(f) || !f->ptype || !f->pname || f->is_restore) {
            if (best >= 0) (void)InterlockedExchange(&f->scope_last, best);
            continue;
        }
        if (f->is_shadow) {
            if (ms_pick_same(x, (int)was, was_body, best, body)) continue;
        } else {
            /* A name: withdrawn, the engine keeps what it parsed; served again, it is read again only when
             * other bytes than the last served ones serve it (another build of its salt). */
            LONG last = InterlockedCompareExchange(&f->scope_last, 0, 0);
            if (best < 0) continue;
            (void)InterlockedExchange(&f->scope_last, best);
            if (last < 0 || ms_pick_same(x, (int)last, last == was ? was_body : NULL, best, body)) continue;
        }
        if (best >= 0) (void)InterlockedExchange(&f->scope_last, best);
        InterlockedExchange(&f->refresh_gen, 0);
        InterlockedExchange(&f->refresh, 1);
        marked++;
    }
    if (h_cand != s_cand) { free(h_cand); free(h_ok); }
    /* A registry path no bundle carries: its synthetic file is the key. */
    for (i = x->reg_first; i < x->nfiles; ++i) {
        ms_file *f = &x->files[i];
        ms_body *body, *was_body;
        LONG was;
        int best;
        if (!f->registry_keyed) continue;
        body = on && f->registry ? ms_reg_body(x, i) : NULL;
        best = body ? i : -1;
        if (f->layout) {
            f->layout->source = best;
            f->layout->source_body = body;
            continue;
        }
        was = InterlockedCompareExchange(&f->scope_alt, 0, 0);
        was_body = was >= 0 ? (ms_body *)InterlockedCompareExchangePointer((PVOID volatile *)&f->scope_body, NULL, NULL) : NULL;
        (void)InterlockedExchangePointer((PVOID volatile *)&f->scope_body, body);
        (void)InterlockedExchange(&f->scope_alt, best);
        f->scope_why = body ? MS_WHY_REGISTRY : MS_WHY_NONE;
        if (best >= 0) (void)InterlockedExchange(&f->scope_last, best);
        if (!mark || ms_pick_same(x, (int)was, was_body, best, body)) continue;
        InterlockedExchange(&f->refresh_gen, 0);
        InterlockedExchange(&f->refresh, 1);
        marked++;
    }
    for (i = 0; i < x->nlayouts; i++) marked += ml_select_row(x, &x->layouts[i], on, play, mark);
    if (av_built) free(av.keys);
    if (marked) InterlockedExchange(&x->expanded, 0);
    /* A new selection can break or restore a dependency. Recompose any affected registry entries. */
    if (ms_update_refusals(x)) changed += ms_scope_compute(x, mark);
    return changed;
}

int sh_modserve_editor_preferences_changed(void)
{
    int changed = 0;
    AcquireSRWLockExclusive(&g_build_lock);
    AcquireSRWLockExclusive(&g_scope_lock);
    ms_index *x = g_index;
    for (int i = 0; x && i < x->nlayouts; i++) {
        ms_layout_row *row = &x->layouts[i];
        if (!row->nsheets) continue;
        uint64_t key = sh_editor_sheets_preferences_key(row->sheets, row->nsheets);
        if (key == row->preferences) continue;
        row->preferences = key;
        changed += ml_select_row(x, row, g_scope_on != 0, g_scope_open && g_scope_play, 1);
    }
    if (changed) {
        if (x->diff.changed_rows < changed) x->diff.changed_rows = changed;
        InterlockedExchange(&x->expanded, 0);
    }
    ReleaseSRWLockExclusive(&g_scope_lock);
    ReleaseSRWLockExclusive(&g_build_lock);
    return changed;
}

/* Once per bundle and hash: an editor-time bundle. */
static void ms_scope_log(const ms_index *x, const ms_index *old)
{
    int i;
    for (i = 0; i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        int o;
        if (!b->admitted || !b->scope_editor) continue;
        o = old ? ms_bundle_describe(old, b->hash, 1) : -1;
        if (o >= 0) continue;
        ms_log("scope: %s shadows editor-time content (%s); its editor tweaks serve in every map this editor "
               "opens, the rest only in maps that declare it", ms_label(b), b->scope_editor);
    }
}

void sh_modserve_scope_enable(int on)
{
    ms_index *x;
    if (InterlockedExchange(&g_scope_on, on ? 1 : 0) != !!on) InterlockedIncrement(&g_skeleton_revision);
    AcquireSRWLockExclusive(&g_build_lock);
    x = (ms_index *)g_index;
    AcquireSRWLockShared(&g_scope_lock);
    (void)ms_scope_compute(x, 1);
    ReleaseSRWLockShared(&g_scope_lock);
    ReleaseSRWLockExclusive(&g_build_lock);
}

int sh_modserve_scope_enabled(void) { return InterlockedCompareExchange(&g_scope_on, 0, 0) != 0; }
int sh_modserve_scope_map_open(void) { return InterlockedCompareExchange(&g_scope_open, 0, 0) != 0; }

/* Caller holds g_scope_lock exclusively. */
static void ms_scope_add_hash(const char *hash)
{
    char lower[SH_MODSERVE_HASH_HEX + 1];
    int i;
    if (!hash || strlen(hash) != SH_MODSERVE_HASH_HEX) return;
    strcpy_s(lower, sizeof lower, hash);
    if (!ms_valid_hash(lower)) return;
    for (i = 0; i < g_scope_n; ++i) if (!strcmp(g_scope_hashes[i], lower)) return;
    if (!ms_grow((void **)&g_scope_hashes, &g_scope_cap, g_scope_n + 1, sizeof *g_scope_hashes)) return;
    strcpy_s(g_scope_hashes[g_scope_n++], SH_MODSERVE_HASH_HEX + 1, lower);
}

int sh_modserve_scope_hashes(char (*out)[SH_MODSERVE_HASH_HEX + 1], int cap)
{
    int i, n;
    AcquireSRWLockShared(&g_scope_lock);
    n = g_scope_n;
    for (i = 0; out && i < n && i < cap; ++i) strcpy_s(out[i], SH_MODSERVE_HASH_HEX + 1, g_scope_hashes[i]);
    ReleaseSRWLockShared(&g_scope_lock);
    return n;
}

/* A prefab's own named files can populate its editor rows before its first object is committed. */
int sh_modserve_prefab_pending(void) { return InterlockedCompareExchange(&g_prefab_count, 0, 0) > 0; }

int sh_modserve_prefab_files(const char (*hashes)[SH_MODSERVE_HASH_HEX + 1], int count)
{
    char (*copy)[SH_MODSERVE_HASH_HEX + 1] = NULL;
    if (count < 0 || (count && !hashes)) return -1;
    if (!count && !sh_modserve_prefab_pending()) return 0;
    if (count) {
        copy = malloc((size_t)count * sizeof *copy);
        if (!copy) return -1;
        memcpy(copy, hashes, (size_t)count * sizeof *copy);
    }
    AcquireSRWLockExclusive(&g_build_lock);
    AcquireSRWLockExclusive(&g_scope_lock);
    free(g_prefab_hashes);
    g_prefab_hashes = copy;
    InterlockedExchange(&g_prefab_count, count);
    (void)ms_scope_compute((ms_index *)g_index, 1);
    ReleaseSRWLockExclusive(&g_scope_lock);
    ReleaseSRWLockExclusive(&g_build_lock);
    return 1;
}

int sh_modserve_scope_set(const char *const *hashes, int nhashes, int map_open)
{
    ms_index *x;
    int i, changed;
    AcquireSRWLockExclusive(&g_build_lock);
    x = (ms_index *)g_index;
    AcquireSRWLockExclusive(&g_scope_lock);
    g_scope_n = 0;
    for (i = 0; hashes && i < nhashes; ++i) ms_scope_add_hash(hashes[i]);
    InterlockedExchange(&g_scope_open, map_open ? 1 : 0);
    if (!map_open) InterlockedExchange(&g_scope_play, 0);
    if (!map_open) ms_scope_choices_clear();   /* registry choices belong to the open map */
    changed = ms_scope_compute(x, 1);
    ReleaseSRWLockExclusive(&g_scope_lock);
    ReleaseSRWLockExclusive(&g_build_lock);
    return changed;
}

int sh_modserve_scope_set_choices(const char *const *slots, const char *const *keys, int n, int recompute)
{
    ms_index *x;
    int i, changed = 0;
    AcquireSRWLockExclusive(&g_build_lock);
    x = (ms_index *)g_index;
    AcquireSRWLockExclusive(&g_scope_lock);
    ms_scope_choices_clear();                              /* counts the change */
    if (n > 0 && (g_scope_choice = (ms_scope_choice *)calloc((size_t)n, sizeof *g_scope_choice)) != NULL)
        for (i = 0; slots && keys && i < n; ++i) {
            ms_scope_choice *c = &g_scope_choice[g_scope_nchoice];
            if (!slots[i] || !keys[i] || !slots[i][0] || !keys[i][0]) continue;
            c->slot = _strdup(slots[i]);
            c->key = _strdup(keys[i]);
            if (!c->slot || !c->key) { free(c->slot); free(c->key); c->slot = c->key = NULL; continue; }
            g_scope_nchoice++;
        }
    if (recompute && x) changed = ms_scope_compute(x, 1);
    ReleaseSRWLockExclusive(&g_scope_lock);
    ReleaseSRWLockExclusive(&g_build_lock);
    return changed;
}

int sh_modserve_registry_report(sh_modserve_line_fn fn, void *context)
{
    const ms_index *x = g_index;
    const ms_reg_memo *m;
    int i, n = 0;
    if (!fn) return 0;
    AcquireSRWLockShared(&g_scope_lock);
    m = x ? (const ms_reg_memo *)x->reg_cur : NULL;
    if (!x || !x->reg_count) fn(context, "registries: no index");
    else {
        for (i = 0; i < x->reg_count; ++i) {
            const ms_file *f = &x->files[x->reg_first + i];
            const ms_body *b = m ? m->body[i] : NULL;
            if (b)
                ms_say(fn, context, "registry %s: generated, %zu bytes%s", f->request, b->len,
                       f->registry_keyed ? "" : " (a bundle still carries this file; the generated text serves)");
            else
                ms_say(fn, context, "registry %s: the game's own file", f->request);
            n++;
        }
        for (i = 0; m && i < m->nlines; ++i) {
            ms_say(fn, context, "registry: %s", m->lines[i]);
            n++;
        }
        {
            int k;
            for (k = 0; k < x->nfiles; ++k) {
                const ms_file *f = &x->files[k];
                const ms_bundle *b;
                if (!f->edit || !x->bundles[f->bundle].admitted) continue;
                b = &x->bundles[f->bundle];
                ms_say(fn, context, "registry edits %s: %s edits it; its copy is never "
                            "served, its edits apply in maps that declare it", f->request, ms_label(b));
                n++;
            }
        }
        for (i = 0; i < g_scope_nchoice; ++i) {
            ms_say(fn, context, "registry choice: %s -> %s", g_scope_choice[i].slot,
                        g_scope_choice[i].key);
            n++;
        }
    }
    ReleaseSRWLockShared(&g_scope_lock);
    return n;
}

int sh_modserve_scope_mode(int mode)
{
    ms_index *x;
    int changed = 0;
    LONG want = mode == SH_MODSERVE_MODE_PLAY ? 1 : 0;
    AcquireSRWLockExclusive(&g_build_lock);
    x = (ms_index *)g_index;
    AcquireSRWLockShared(&g_scope_lock);
    if (InterlockedExchange(&g_scope_play, want) != want) changed = ms_scope_compute(x, 1);
    ReleaseSRWLockShared(&g_scope_lock);
    ReleaseSRWLockExclusive(&g_build_lock);
    return changed;
}

int sh_modserve_scope_mode_get(void)
{
    return InterlockedCompareExchange(&g_scope_play, 0, 0) ? SH_MODSERVE_MODE_PLAY : SH_MODSERVE_MODE_EDITOR;
}

int sh_modserve_level_hides(const char *name)
{
    const ms_index *x;
    const char *salt, *end;
    size_t n;
    int hidden = 0;
    if (!name || !*name) return 0;
    if (!InterlockedCompareExchange(&g_scope_on, 0, 0)) return 0;
    InterlockedIncrement(&g_readers);
    x = g_index;
    if (!_strnicmp(name, "mods/", 5)) {
        salt = name + 5;
        end = strchr(salt, '/');
        if (end && end != salt) {
            n = (size_t)(end - salt);
            for (int i = 0; x && i < x->nbundles; ++i) {
                const ms_bundle *b = &x->bundles[i];
                if (!b->admitted || !b->id || strlen(b->id) != n || _strnicmp(b->id, salt, n)) continue;
                if (InterlockedCompareExchange((volatile LONG *)&b->rank, 0, 0) >= 0) {
                    hidden = (x->refusals || x->has_actor_standins) && ms_actor_unavailable(x, ms_provider(x, "entityDef", name));
                    break;
                }
                hidden = 1;
            }
        }
    } else if (x) {
        /* A mod-added native-path entityDef (not shadowing a stock SnapMap decl) belongs only to the
         * bundle(s) that provide it; hide it when the current map's scope does not admit any provider
         * so out-of-scope native mods never build level templates during shell_map or vanilla loads. */
        int p = ms_provider(x, "entityDef", name);
        if (p >= 0 && !x->files[p].is_shadow && ms_scoped(x, p) < 0)
            hidden = 1;
    }
    InterlockedDecrement(&g_readers);
    return hidden;
}

int sh_modserve_scope_relevant(void)
{
    const ms_index *x = g_index;
    int any;
    if (!InterlockedCompareExchange(&g_scope_on, 0, 0)) return 0;
    AcquireSRWLockShared(&g_scope_lock);
    any = g_scope_n > 0;
    ReleaseSRWLockShared(&g_scope_lock);
    /* Every admitted bundle is scoped: a map serves only what it declares. */
    return any || (x && x->admitted > 0);
}

int sh_modserve_bundle_edits_live(const char *bundle_hash)
{
    sh_modserve_scope_info si;
    if (!sh_modserve_scope_enabled()) return 1;
    if (!bundle_hash || !sh_modserve_bundle_scope(bundle_hash, &si)) return 0;
    return si.listed || si.scope == SH_MODSERVE_SCOPE_ALWAYS;
}

int sh_modserve_bundle_scope(const char *bundle_hash, sh_modserve_scope_info *out)
{
    const ms_index *x = g_index;
    const ms_bundle *b;
    int at, k;
    LONG sv;
    if (out) memset(out, 0, sizeof *out);
    if (!x || !bundle_hash || (at = ms_bundle_describe(x, bundle_hash, 1)) < 0) return 0;
    b = &x->bundles[at];
    if (!out) return 1;
    out->scope = ms_scope_always(b) ? SH_MODSERVE_SCOPE_ALWAYS : SH_MODSERVE_SCOPE_MAP;
    out->automatic = b->scope_editor != NULL;
    out->rank = (int)InterlockedCompareExchange((volatile LONG *)&b->rank, 0, 0);
    out->listed = out->rank >= 0;
    out->inert = InterlockedCompareExchange((volatile LONG *)&b->inert, 0, 0) != 0;
    out->map_open = sh_modserve_scope_map_open();
    out->play = out->map_open && sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY;
    out->newest = b->root_build;
    out->in_place = b->place != NULL;
    for (k = b->first_file; k < b->first_file + b->file_count; ++k) {
        const ms_file *f = &x->files[k];
        if (f->is_shadow && !f->is_restore && (f->served || f->alt_of >= 0)) out->shadows++;
        if (!f->is_shadow && !f->is_restore) out->names++;
        if (f->is_restore) out->surfaces++;
    }
    sv = InterlockedCompareExchange((volatile LONG *)&b->sv, 0, 0);
    out->shadows_live = (sv & (MS_SV_SHADOW | MS_SV_EDITOR)) != 0;
    out->names_live = (sv & MS_SV_NEW) != 0;
    out->surfaces_live = (sv & MS_SV_RESTORE) != 0;
    out->requirements = b->req_text && (b->req_ncvars || b->req_nact || b->req_ndeact);
    out->requirements_live = out->requirements && !b->req_lost_to &&
                             !InterlockedCompareExchange((volatile LONG *)&b->req_off, 0, 0);
    out->editor_path = b->scope_editor;
    return 1;
}

/* A mod in a report a player reads (sh_mods map, doctor): its name, never
 * its salt or a hash. */

/* 1 when the providers of winner `i`'s path carry more than one set of bytes. */
static int ms_path_differs(const ms_index *x, int i)
{
    const ms_file *f = &x->files[i];
    int k;
    for (k = 0; k < f->alt_count; ++k) {
        const ms_file *g = &x->files[x->alts[f->alt_first + k]];
        if (!f->blob || !g->blob || strcmp(f->blob, g->blob)) return 1;
    }
    return 0;
}

/* Per path several bundles provide with different bytes: which layer serves
 * it for the open map and why (at most 40 lines); paths several bundles carry
 * with the same bytes are counted. */
static int ms_layer_lines(const ms_index *x, sh_modserve_line_fn fn, void *context)
{
    int i, lines = 0, shown = 0, declared = 0, editor = 0, game = 0, multi = 0, same = 0;
    for (i = 0; i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        int p, k, why;
        if (!f->served || !x->bundles[f->bundle].admitted) continue;
        p = ms_scoped(x, i);
        if (p < 0) game++;
        else if (x->bundles[x->files[p].bundle].rank >= 0) declared++;
        else editor++;
        if (!f->alt_count) continue;
        if (!ms_path_differs(x, i)) { same++; continue; }
        multi++;
        if (shown >= 40) continue;
        why = InterlockedCompareExchange((volatile LONG *)&f->scope_alt, 0, 0) == -1 ? MS_WHY_NONE : f->scope_why;
        if (!sh_modserve_scope_enabled()) why = -1;
        {
            ms_text others = { NULL, 0, 0, 0 }, merged = { NULL, 0, 0, 0 };
            size_t blen = 0;
            int composed = p >= 0 && ms_body_of(&x->files[p], &blen) != NULL;
            for (k = -1; k < f->alt_count; ++k) {
                int c = k < 0 ? i : x->alts[f->alt_first + k];
                const ms_bundle *cb = &x->bundles[x->files[c].bundle];
                const char *one = ms_label(cb);
                ms_text *into;
                if (c == p) continue;
                /* A composed text carries the entries of the other providers that serve for the listing. */
                into = composed && (why < 0 || ((cb->sv & ms_sv_class(&x->files[c])) && (cb->rank >= 0 || ms_scope_always(cb))))
                     ? &merged : &others;
                if (into->n) ms_text_put(into, ", ", 2);
                ms_text_put(into, one, strlen(one));
            }
            ms_text_put(&others, "", 1);
            ms_text_put(&merged, "", 1);
            {
                const char *ot = others.p && !others.oom ? others.p : "", *mt = merged.p && !merged.oom ? merged.p : "";
                if (p >= 0) {
                    const ms_bundle *b = &x->bundles[x->files[p].bundle];
                    const char *text = why < 0 ? "map scope is off" :
                                       composed && b->rank < 0 ? "editor-time content, composed with the other editor-time providers" :
                                       g_why_text[why];
                    if (b->rank >= 0)
                        ms_say(fn, context, "serving: %s: %s, declared (row %ld): %s%s%s%s%s", f->request, ms_label(b),
                               (long)b->rank + 1, text, mt[0] ? "; with the entries of: " : "", mt,
                               ot[0] ? "; not used: " : "", ot);
                    else
                        ms_say(fn, context, "serving: %s: %s: %s%s%s%s%s", f->request, ms_label(b), text,
                               mt[0] ? "; with the entries of: " : "", mt, ot[0] ? "; not used: " : "", ot);
                } else
                    ms_say(fn, context, "serving: %s: the game (%s); not used: %s", f->request, g_why_text[MS_WHY_NONE], ot);
            }
            free(others.p);
            free(merged.p);
        }
        lines++;
        shown++;
    }
    if (multi > shown) {
        ms_say(fn, context, "serving: %d more path(s) several mods provide with different bytes",
                    multi - shown);
        lines++;
    }
    if (same) {
        ms_say(fn, context, "serving: %d path(s) several mods carry with the same bytes; one copy "
                    "is used when any of them may be", same);
        lines++;
    }
    ms_say(fn, context, "serving: %d path(s) from mods the open map uses, %d from mods it does not use (Toybox names, "
                "surfaces, editor-time content), %d left to the game", declared, editor, game);
    return lines + 1;
}

int sh_modserve_scope_report(sh_modserve_line_fn fn, void *context)
{
    const ms_index *x = g_index;
    int i, k, lines = 0, on = sh_modserve_scope_enabled();
    if (!fn) return 0;
    for (i = 0; x && i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        sh_modserve_scope_info si;
        char what[160], *state;
        int builds = 0, first = 1;
        if (!b->admitted || !sh_modserve_bundle_scope(b->hash, &si)) continue;
        /* One row per build of a salt: a header once, before its first build. */
        for (k = 0; k < x->nbundles; ++k) {
            if (!x->bundles[k].admitted || strcmp(x->bundles[k].id, b->id)) continue;
            builds++;
            if (k < i) first = 0;
        }
        if (builds > 1 && first) {
            ms_say(fn, context, "scope: %s is installed %d times: your own copy and the content maps "
                        "carry. Each map uses its own.", ms_label(b), builds);
            lines++;
        }
        _snprintf_s(what, sizeof what, _TRUNCATE, " (%d name%s, %d shadow%s, %d surface%s%s)", si.names, si.names == 1 ? "" : "s",
                    si.shadows, si.shadows == 1 ? "" : "s", si.surfaces, si.surfaces == 1 ? "" : "s",
                    si.requirements ? ", requirements" : "");
        if (!on) state = _strdup("map scope is off: serves everything it carries");
        else if (si.listed) state = sh_textf("declared by the open map (row %d): serves everything it carries", si.rank + 1);
        else if (si.inert) state = _strdup("not used here: this map uses its own copy of this mod");
        else if (si.scope == SH_MODSERVE_SCOPE_ALWAYS)
            state = sh_textf("editor-time content (%s): its editor tweaks serve in every map; the rest only in maps that "
                             "declare it", si.editor_path ? si.editor_path : "");
        else if (si.play) state = _strdup("not declared by the map being played: serves nothing");
        else if (!si.newest)
            state = sh_textf("not declared%s: a map's content; it serves only for a map that uses it",
                             si.map_open ? " by the open map" : " (no map is open)");
        else
            state = sh_textf("not declared%s: its names serve for the Toybox and its surfaces serve; its shadows do not",
                             si.map_open ? " by the open map" : " (no map is open)");
        ms_say(fn, context, "scope: %s%s: %s%s", ms_label(b), what, state ? state : "(out of memory)",
                    si.requirements && !si.listed ? "; its requirements apply only in maps that use it" : "");
        free(state);
        lines++;
    }
    if (!on) { fn(context, "scope: map scope is off; every bundle serves in every map"); lines++; }
    if (x) lines += ms_layer_lines(x, fn, context);
    return lines;
}

void sh_modserve_scope_views(const sh_modserve_view *views, int n)
{
    ms_view *copy = NULL, *old;
    int i, count = 0, was;
    size_t k;
    if (views && n > 0 && (copy = (ms_view *)calloc((size_t)n, sizeof *copy)) != NULL) {
        for (i = 0; i < n; ++i) {
            ms_view *v = &copy[count];
            if (!views[i].hash || strlen(views[i].hash) != SH_MODSERVE_HASH_HEX) continue;
            strcpy_s(v->hash, sizeof v->hash, views[i].hash);
            ms_lower(v->hash);
            v->off = views[i].noff ? (char **)calloc(views[i].noff, sizeof *v->off) : NULL;
            for (k = 0; v->off && k < views[i].noff; ++k)
                if (views[i].off[k] && (v->off[v->noff] = _strdup(views[i].off[k])) != NULL) v->noff++;
            if (v->noff > 1) qsort(v->off, v->noff, sizeof *v->off, ms_view_str_cmp);
            count++;
        }
    }
    AcquireSRWLockExclusive(&g_build_lock);
    AcquireSRWLockExclusive(&g_scope_lock);
    old = g_views;
    was = g_nviews;
    g_views = copy;
    g_nviews = count;
    ReleaseSRWLockExclusive(&g_scope_lock);
    ReleaseSRWLockExclusive(&g_build_lock);
    ms_views_free(old, was);
    if (count) ms_misses_clear();   /* a Play begins */
}

int sh_modserve_closure_misses(const char *salt, sh_modserve_miss_fn fn, void *context)
{
    const ms_index *x;
    int i, seen = 0;
    InterlockedIncrement(&g_readers);
    x = g_index;
    AcquireSRWLockShared(&g_miss_lock);
    for (i = 0; i < g_nmisses; ++i) {
        const ms_miss *m = &g_misses[i];
        sh_modserve_miss out;
        if (salt && _stricmp(salt, m->salt)) continue;
        if (ms_bundle_by_hash(x, m->hash, 0) < 0) continue;   /* that build is gone: the mod was built again */
        out.salt = m->salt;
        out.hash = m->hash;
        out.mod = m->mod;
        out.folder = m->folder;
        out.file = m->file;
        out.request = m->request;
        if (fn) fn(context, &out);
        seen++;
    }
    ReleaseSRWLockShared(&g_miss_lock);
    InterlockedDecrement(&g_readers);
    return seen;
}

char *sh_modserve_closure_fix(const char *file)
{
    const char *slash, *dot;
    if (!file) return NULL;
    slash = strrchr(file, '/');
    dot = strrchr(file, '.');
    if (dot && (!slash || dot > slash) && dot > file) return sh_textf("uses(\"%.*s\")", (int)(dot - file), file);
    return sh_textf("uses(\"%s\")", file);
}

void sh_modserve_set_miss_listener(void (*fn)(void)) { InterlockedExchangePointer(&g_miss_listener, (PVOID)fn); }

char *sh_modserve_root_dir(const char *hash)
{
    const ms_index *x;
    char *dir = NULL;
    int i;
    InterlockedIncrement(&g_readers);
    x = g_index;
    for (i = 0; x && hash && !dir && i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        if (!b->place && b->hash && b->dir && !_stricmp(b->hash, hash)) dir = _strdup(b->dir);
    }
    InterlockedDecrement(&g_readers);
    return dir;
}

void sh_modserve_set_scope_source(sh_modserve_scope_source_fn fn) { g_scope_source = fn; }

int sh_modserve_scope_source(int when)
{
    sh_modserve_scope_source_fn fn = g_scope_source;
    int moved = 0, r;
    /* The Play entry: from here undeclared bundles serve nothing. */
    if (when == SH_MODSERVE_AT_PLAY && sh_modserve_scope_mode_get() != SH_MODSERVE_MODE_PLAY) {
        InterlockedExchange(&g_scope_play, 1);
        moved = 1;
    }
    r = fn ? fn(when) : 0;
    if (moved && r <= 0) {
        ms_index *x;
        AcquireSRWLockExclusive(&g_build_lock);
        x = (ms_index *)g_index;
        AcquireSRWLockShared(&g_scope_lock);
        r = ms_scope_compute(x, 1);
        ReleaseSRWLockShared(&g_scope_lock);
        ReleaseSRWLockExclusive(&g_build_lock);
    }
    return r;
}

/* ------------------------------------------------------------------ per-build bank stems */

static int ms_ci_eq(const char *a, const char *b, size_t n)
{
    return _strnicmp(a, b, n) == 0;
}

char *sh_modserve_bank_rename_text(const char *text, size_t len, const char *stem, const char *renamed, size_t *out_len)
{
    size_t sn = stem ? strlen(stem) : 0, rn = renamed ? strlen(renamed) : 0, i = 0, out_n = 0, cap;
    char *out = NULL;
    int changed = 0;
    if (out_len) *out_len = 0;
    if (!text || !sn || !rn) return NULL;
    cap = len + 64;
    out = (char *)malloc(cap + 1);
    if (!out) return NULL;
    while (i < len) {
        if (text[i] == '"') {
            size_t e = i + 1, body, k;
            while (e < len && text[e] != '"' && text[e] != '\n') { if (text[e] == '\\' && e + 1 < len) e++; e++; }
            body = e - (i + 1);
            /* the stem is the whole string, the string less ".bnk", or its last part before ".bnk" */
            for (k = 0; e < len && text[e] == '"' && k < 1; k++) {
                const char *s = text + i + 1;
                size_t at = (size_t)-1;
                if (body == sn && ms_ci_eq(s, stem, sn)) at = 0;
                else if (body == sn + 4 && ms_ci_eq(s, stem, sn) && ms_ci_eq(s + sn, ".bnk", 4)) at = 0;
                else if (body > sn + 4 && ms_ci_eq(s + body - 4, ".bnk", 4) && ms_ci_eq(s + body - 4 - sn, stem, sn) &&
                         s[body - 5 - sn] == '/')
                    at = body - 4 - sn;
                if (at != (size_t)-1) {
                    size_t need = out_n + body + rn + 2;
                    if (need + (len - e) > cap) {
                        char *g;
                        cap = need + (len - e) + 64;
                        g = (char *)realloc(out, cap + 1);
                        if (!g) { free(out); return NULL; }
                        out = g;
                    }
                    out[out_n++] = '"';
                    memcpy(out + out_n, s, at); out_n += at;
                    memcpy(out + out_n, renamed, rn); out_n += rn;
                    memcpy(out + out_n, s + at + sn, body - at - sn); out_n += body - at - sn;
                    out[out_n++] = '"';
                    i = e + 1;
                    changed = 1;
                    goto next;
                }
            }
            if (out_n + (e + 1 - i) > cap) {
                char *g;
                cap = out_n + (e + 1 - i) + (len - e) + 64;
                g = (char *)realloc(out, cap + 1);
                if (!g) { free(out); return NULL; }
                out = g;
            }
            k = e < len ? e + 1 : e;
            memcpy(out + out_n, text + i, k - i);
            out_n += k - i;
            i = k;
            continue;
        }
        if (out_n + 1 > cap) {
            char *g;
            cap = cap * 2 + 64;
            g = (char *)realloc(out, cap + 1);
            if (!g) { free(out); return NULL; }
            out = g;
        }
        out[out_n++] = text[i++];
next:   ;
    }
    if (!changed) { free(out); return NULL; }
    out[out_n] = 0;
    if (out_len) *out_len = out_n;
    return out;
}

/* A v113 Play action ends with its bank ID after two property lists and the fade curve. */
static unsigned char *ms_play_action_bank(unsigned char *obj, uint32_t len)
{
    size_t at;
    if (len < 18 || obj[5] != 4) return NULL;
    at = 12 + (size_t)obj[11] * 5;
    if (at >= len) return NULL;
    at += 1 + (size_t)obj[at] * 9;
    return at + 5 == len ? obj + at + 1 : NULL;
}

/* The bank id `from` in every Play action of a bank's HIRC chunk written as `to`. The count rewritten. */
static int ms_bank_action_ids(unsigned char *bytes, size_t len, uint32_t from, uint32_t to)
{
    size_t at = 0;
    int changed = 0;
    if (!bytes) return 0;
    while (at + 8 <= len) {
        uint32_t size;
        memcpy(&size, bytes + at + 4, 4);
        if (size > len - at - 8) return changed;   /* a damaged chunk: what came before stays */
        if (!memcmp(bytes + at, "HIRC", 4) && size >= 4) {
            const size_t end = at + 8 + size;
            size_t o = at + 12;
            uint32_t n, i;
            memcpy(&n, bytes + at + 8, 4);
            for (i = 0; i < n && o + 5 <= end; ++i) {
                uint32_t body, id;
                unsigned char *field = NULL;
                memcpy(&body, bytes + o + 1, 4);
                if (body > end - o - 5) break;
                if (bytes[o] == 3) field = ms_play_action_bank(bytes + o + 5, body);
                if (field) {
                    memcpy(&id, field, 4);
                    if (id == from) { memcpy(field, &to, 4); changed++; }
                }
                o += 5 + (size_t)body;
            }
        }
        at += 8 + (size_t)size;
    }
    return changed;
}

int sh_modserve_bank_patch_id(unsigned char *bytes, size_t len, const char *stem)
{
    uint32_t old, id, version;
    if (!bytes || len < 16 || memcmp(bytes, "BKHD", 4) || !stem) return 0;
    memcpy(&version, bytes + 8, 4);
    memcpy(&old, bytes + 12, 4);
    id = sh_mb_fnv1_lower(stem, strlen(stem));
    if (version == 113 && old && old != id) ms_bank_action_ids(bytes, len, old, id);
    memcpy(bytes + 12, &id, 4);
    return 1;
}

typedef struct ms_event_list { uint32_t *v; size_t n, cap; } ms_event_list;
static void ms_event_note(void *context, uint32_t id, uint32_t body_sum)
{
    ms_event_list *l = (ms_event_list *)context;
    (void)body_sum;
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 256;
        uint32_t *g = (uint32_t *)realloc(l->v, cap * sizeof *g);
        if (!g) return;
        l->v = g;
        l->cap = cap;
    }
    l->v[l->n++] = id;
}

static int ms_u32_cmp(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

int sh_modserve_own_event(const char *salt, uint32_t event)
{
    const ms_index *x = g_index;
    int i;
    if (!x || !salt || !salt[0]) return 0;
    for (i = 0; i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        if (!b->admitted || !b->id || !b->nbank_events || _stricmp(b->id, salt)) continue;
        if (bsearch(&event, b->bank_events, (size_t)b->nbank_events, sizeof event, ms_u32_cmp)) return 1;
    }
    return 0;
}

/* Create every directory of `path` (a file path) below the mods root. */
static int ms_mkdirs_for(const char *path)
{
    char *dir = _strdup(path), *p;
    wchar_t *wide;
    int ok;
    if (!dir || !(p = strrchr(dir, '\\'))) { free(dir); return 0; }
    *p = 0;
    for (p = dir + 3; *p; ++p) {
        if (*p != '\\') continue;
        *p = 0;
        if ((wide = sh_mb_wpath(dir)) != NULL) { CreateDirectoryW(wide, NULL); free(wide); }
        *p = '\\';
    }
    wide = sh_mb_wpath(dir);
    ok = wide && (CreateDirectoryW(wide, NULL) || GetLastError() == ERROR_ALREADY_EXISTS);
    free(wide);
    free(dir);
    return ok;
}

/* Write `bytes` at `path` unless it already holds exactly them. 1 the file
 * holds them. The bytes go to a temporary beside it first and replace it
 * whole, so another game instance reading the name never sees a part. */
static int ms_write_served(const char *path, const unsigned char *bytes, size_t len)
{
    size_t have_len = 0;
    unsigned char *have = ms_read_whole(path, MS_ANY_SIZE, &have_len);
    char *tmp;
    wchar_t *wide = NULL, *wtmp = NULL;
    HANDLE h;
    DWORD put = 0;
    int same = have && have_len == len && !memcmp(have, bytes, len), ok = 0;
    if (have) HeapFree(GetProcessHeap(), 0, have);
    if (same) return 1;
    tmp = sh_textf("%s.%lu.tmp", path, (unsigned long)GetCurrentProcessId());
    if (tmp && ms_mkdirs_for(path) && (wide = sh_mb_wpath(path)) != NULL && (wtmp = sh_mb_wpath(tmp)) != NULL) {
        h = CreateFileW(wtmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            ok = WriteFile(h, bytes, (DWORD)len, &put, NULL) && put == (DWORD)len;
            CloseHandle(h);
            if (ok) ok = MoveFileExW(wtmp, wide, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
            if (!ok) DeleteFileW(wtmp);
        }
    }
    free(tmp);
    free(wide);
    free(wtmp);
    return ok;
}

/* Delete every file under cache\served\<sub> that no file of `x` is served
 * from. Returns the count. */
static int ms_prune_served_dir(const ms_index *x, const char *sub)
{
    char *dir = sh_textf("%s\\served\\%s", x->cache, sub), *pattern = dir ? sh_textf("%s\\*", dir) : NULL;
    wchar_t *wide = pattern ? sh_mb_wpath(pattern) : NULL;
    WIN32_FIND_DATAW fd;
    HANDLE h = wide ? FindFirstFileW(wide, &fd) : INVALID_HANDLE_VALUE;
    int removed = 0, i, used;
    free(pattern);
    free(wide);
    while (h != INVALID_HANDLE_VALUE) {
        char *name = fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ? NULL : sh_mb_utf8(fd.cFileName);
        char *path = name ? sh_textf("%s\\%s", dir, name) : NULL;
        if (path) {
            for (used = 0, i = 0; i < x->nfiles && !used; ++i) used = x->files[i].disk && !_stricmp(x->files[i].disk, path);
            if (!used && (wide = sh_mb_wpath(path)) != NULL) {
                if (DeleteFileW(wide)) removed++;
                free(wide);
            }
        }
        free(path);
        free(name);
        if (!FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
    }
    free(dir);
    return removed;
}

int sh_modserve_served_prune(void)
{
    static HANDLE instance;
    static wchar_t instance_name[64];
    const ms_index *x;
    wchar_t name[64], *wroot;
    int removed = 0, other = 0;
    AcquireSRWLockShared(&g_build_lock);
    x = g_index;
    /* Another game instance using this same mods folder may serve files this table does not name, so the
     * folder is left whole. The mark is named for the folder like its store lock (store_lock.h), so a game on
     * another folder is never mistaken for one. */
    wroot = x && x->root && x->root[0] ? sh_mb_wpath(x->root) : NULL;
    if (wroot && sh_store_lock_name(wroot, name, 64)) {
        wchar_t hex[17];
        wcscpy_s(hex, 17, name + wcslen(name) - 16);
        _snwprintf_s(name, 64, _TRUNCATE, SH_SERVED_MARK_PREFIX L"%s", hex);
        if (!instance || wcscmp(name, instance_name) != 0) {
            if (instance) CloseHandle(instance);
            instance = CreateMutexW(NULL, FALSE, name);
            other = instance && GetLastError() == ERROR_ALREADY_EXISTS;
            if (other) { CloseHandle(instance); instance = NULL; instance_name[0] = 0; }
            else wcscpy_s(instance_name, 64, name);
        }
    }
    free(wroot);
    if (other) ms_log("index: another game instance uses this mods folder; cache\\served is left as it is");
    else if (x) removed = ms_prune_served_dir(x, "banks") + ms_prune_served_dir(x, "files");
    ReleaseSRWLockShared(&g_build_lock);
    if (removed) ms_log("index: %d file(s) no mod uses any more removed from cache\\served", removed);
    return removed;
}

/* Serve `f` from rewritten bytes, written under cache\served\ by their own
 * hash (ONE-SHAPE rule 4: no folder is named by a build): a bank as
 * banks\<renamed stem>.bnk (its stem already carries the bank's hash), any
 * other file as files\<sha16>.<extension>. Size and blob follow. */
static char *ms_top_inherit(const unsigned char *text, size_t length);

static void ms_record_parent(ms_file *f, const unsigned char *bytes, size_t len)
{
    char *parent;
    if (!f->is_decl) return;
    parent = ms_top_inherit(bytes, len);
    if (f->disk_parent != ms_no_parent) free(f->disk_parent);
    f->disk_parent = parent ? parent : ms_no_parent;
}

static int ms_serve_rewritten(ms_index *x, ms_file *f, const unsigned char *bytes, size_t len, const char *bank_stem)
{
    char *path, blob[SH_MB_HASH_HEX + 1], *p;
    const char *dot = strrchr(f->request, '.'), *slash = strrchr(f->request, '/');
    sh_mb_sha256_hex(bytes, len, blob);
    if (bank_stem) path = sh_textf("%s\\served\\banks\\%s.bnk", x->cache, bank_stem);
    else path = sh_textf("%s\\served\\files\\%.16s%s", x->cache, blob, dot && (!slash || dot > slash) ? dot : "");
    if (!path) return 0;
    for (p = path; *p; ++p) if (*p == '/') *p = '\\';
    if (!ms_write_served(path, bytes, len)) { free(path); return 0; }
    f->disk = ms_strdup(x, path);
    free(path);
    f->blob = ms_strdup(x, blob);
    f->size = (uint64_t)len;
    ms_record_parent(f, bytes, len);
    return f->disk && f->blob;
}

/* The mod's own strings keys as its author wrote them: the keys of the engine-named extra (sh_ma_json) that carry
 * the salt, without it. */
static int ms_own_keys(const ms_bundle *b, sh_ma_keys *out)
{
    char **all = NULL;
    size_t n = 0, i, w = 0, sl;
    out->keys = NULL;
    out->count = 0;
    if (!b->extra || !b->id || !b->id[0]) return 1;
    if (!sh_ma_string_keys(b->extra, strlen(b->extra), NULL, &all, &n)) return 0;
    sl = strlen(b->id);
    for (i = 0; i < n; ++i) {
        if (!strncmp(all[i], b->id, sl) && all[i][sl] == '_' && all[i][sl + 1]) {
            memmove(all[i], all[i] + sl + 1, strlen(all[i] + sl + 1) + 1);
            all[w++] = all[i];
        } else free(all[i]);
    }
    out->keys = all;
    out->count = w;
    return 1;
}

typedef struct ms_caption_catalog { sh_json_object en; int read; } ms_caption_catalog;

static char *ms_caption_text(const ms_index *x, ms_caption_catalog *catalogs, int bundle, const char *tag)
{
    ms_caption_catalog *c = &catalogs[bundle];
    if (!c->read) {
        sh_mb_row_strings(x->bundles[bundle].extra, &c->en);
        c->read = 1;
    }
    return sh_mb_row_title(&c->en, x->bundles[bundle].id, tag);
}

static int ms_folder_order(const char *a, const char *b)
{
    int c = _stricmp(a, b);
    return c ? c : strcmp(a, b);
}

static int ms_capture_caption(ms_index *x, const ms_file *f, ms_caption_catalog *catalogs, const char *bytes, size_t len)
{
    const ms_bundle *b = &x->bundles[f->bundle];
    char *entity = NULL, *tag = NULL, *title = NULL;
    sh_dt_tile_fields(bytes, len, &entity, &tag);
    if (entity) {
        char *engine = sh_ma_engine_name(b->id, entity, strlen(entity));
        if (engine) { free(entity); entity = engine; }
    }
    if (!entity || _strnicmp(entity, "mods/", 5)) { free(entity); free(tag); return 1; }
    if (tag) {
        title = ms_caption_text(x, catalogs, f->bundle, tag);
        if (!title) {
            const char *selected = NULL;
            for (int i = 0; i < x->nbundles; i++) {
                const ms_bundle *other = &x->bundles[i];
                if (i == f->bundle || !other->admitted || other->place ||
                    (selected && ms_folder_order(other->folder, selected) >= 0)) continue;
                char *candidate = ms_caption_text(x, catalogs, i, tag);
                if (candidate) { free(title); title = candidate; selected = other->folder; }
            }
        }
    }
    if (!title) title = sh_mb_strip_key(f->pname);
    int ok = ms_grow((void **)&x->captions, &x->ccaptions, x->ncaptions + 1, sizeof *x->captions);
    if (ok) {
        ms_caption *c = &x->captions[x->ncaptions++];
        c->entity = ms_strdup(x, entity);
        c->title = ms_strdup(x, title ? title : f->pname);
        c->folder = b->folder;
        c->file = (int)(f - x->files);
        ok = c->entity && c->title;
    }
    free(entity);
    free(tag);
    free(title);
    return ok;
}

/* If several tiles place one entity, keep the first folder and then the first row in its manifest. */
static int ms_caption_order(const void *a, const void *b)
{
    const ms_caption *l = a, *r = b;
    int c = _stricmp(l->entity, r->entity);
    if (!c) c = ms_folder_order(l->folder, r->folder);
    return c ? c : (l->file > r->file) - (l->file < r->file);
}

static int ms_caption_key(const void *name, const void *row)
{
    return _stricmp((const char *)name, ((const ms_caption *)row)->entity);
}

void sh_modserve_placed_labels(const char *const *names, size_t count, char **titles)
{
    sh_modserve_read_begin();
    const ms_index *x = g_index;
    for (size_t i = 0; x && x->ncaptions && i < count; i++) {
        if (!names[i] || _strnicmp(names[i], "mods/", 5)) continue;
        const ms_caption *c = bsearch(names[i], x->captions, x->ncaptions, sizeof *c, ms_caption_key);
        if (c) titles[i] = sh_text(c->title);
    }
    sh_modserve_read_end();
}

/* Every decl a mod carries (its own and its edits of the game's), served as the engine names its names
 * (modauthor.h): the rewritten bytes go under cache\served\files\ by their hash, as a renamed bank's decls do, so
 * every open, the ledger and the bank rename after this see the engine's text. A stock pointer is the game's own. */
static int ms_engine_names(ms_index *x)
{
    ms_caption_catalog *catalogs = calloc(x->nbundles ? x->nbundles : 1, sizeof *catalogs);
    int bi, i, ok = 1;
    if (!catalogs) return 0;
    for (bi = 0; bi < x->nbundles; ++bi) {
        ms_bundle *b = &x->bundles[bi];
        sh_ma_keys keys;
        int changed = 0;
        char ns[5 + SH_SALT_LEN + 2];
        if (!b->admitted || !b->id || !sh_salt_valid(b->id, strlen(b->id)) || b->file_count <= 0) continue;
        _snprintf_s(ns, sizeof ns, _TRUNCATE, "mods/%s/", b->id);
        if (!ms_own_keys(b, &keys)) { ms_log("bundle '%s': out of memory; its names are served as written", b->id); continue; }
        for (i = b->first_file; i < b->first_file + b->file_count && i < x->nfiles; ++i) {
            ms_file *f = &x->files[i];
            unsigned char *bytes;
            char *text;
            size_t len = 0, tl = 0;
            if (f->stock || !f->disk || (!f->is_decl && _strnicmp(f->request, "maps/modules/", 13) &&
                (!f->ptype || _stricmp(f->ptype, "handsSubweb")))) continue;
            bytes = ms_read_whole(f->disk, MS_ANY_SIZE, &len);
            if (!bytes) continue;
            if (!b->place && f->is_sedef && !strncmp(f->pname, ns, sizeof ns - 1) &&
                !ms_capture_caption(x, f, catalogs, (const char *)bytes, len)) ok = 0;
            text = sh_ma_text(b->id, (const char *)bytes, len, sh_ma_keys_has, &keys, &tl);
            ms_record_parent(f, bytes, len);
            HeapFree(GetProcessHeap(), 0, bytes);
            if (!text) continue;
            if (ms_serve_rewritten(x, f, (const unsigned char *)text, tl, NULL)) changed++;
            else ms_log("bundle '%s': %s could not be written to the serving cache; it is served as written", b->id, f->request);
            free(text);
        }
        if (changed) ms_log("bundle '%s': %d decl(s) served with the mod's names as the engine names them", b->id, changed);
        sh_ma_keys_free(keys.keys, keys.count);
    }
    for (bi = 0; bi < x->nbundles; bi++) sh_json_object_free(&catalogs[bi].en);
    free(catalogs);
    if (ok && x->ncaptions > 1) {
        qsort(x->captions, x->ncaptions, sizeof *x->captions, ms_caption_order);
        int kept = 1;
        for (i = 1; i < x->ncaptions; i++)
            if (_stricmp(x->captions[kept - 1].entity, x->captions[i].entity))
                x->captions[kept++] = x->captions[i];
        x->ncaptions = kept;
    }
    return ok;
}

size_t sh_modserve_respell(unsigned char *bytes, size_t len, const char *from, const char *to)
{
    size_t i, hits = 0;
    if (!bytes || !from || !to || strlen(from) != 8 || strlen(to) != 8 || !strcmp(from, to)) return 0;
    for (i = 1; i + 8 <= len; ++i) {
        int after = bytes[i - 1] == '/' || (i >= 5 && !memcmp(bytes + i - 5, "#str_", 5));
        unsigned char next = i + 8 < len ? bytes[i + 8] : 0;
        /* a sound's name ends in the namespace: _<from>, with nothing of a name after it */
        int ends = bytes[i - 1] == '_' && !(isalnum(next) || next == '_' || next == '/' || next == '-');
        if (memcmp(bytes + i, from, 8) || !((after && (next == '/' || next == '_')) || ends)) continue;
        memcpy(bytes + i, to, 8);
        hits++;
        i += 8;
    }
    return hits;
}

/* A mod whose binaries spell another namespace than its salt (a copy given a new salt; SPEC-distribution D12): every
 * file it serves, binary or text, has that namespace mapped to the salt, length for length, under cache\served\. */
static void ms_respelled(ms_index *x)
{
    int bi, i;
    for (bi = 0; bi < x->nbundles; ++bi) {
        ms_bundle *b = &x->bundles[bi];
        int changed = 0;
        if (!b->admitted || !b->id || !b->spelled || !sh_salt_valid(b->spelled, strlen(b->spelled)) ||
            !_stricmp(b->spelled, b->id) || b->file_count <= 0)
            continue;
        for (i = b->first_file; i < b->first_file + b->file_count && i < x->nfiles; ++i) {
            ms_file *f = &x->files[i];
            unsigned char *bytes;
            size_t len = 0;
            if (f->stock || !f->disk) continue;
            bytes = ms_read_whole(f->disk, MS_ANY_SIZE, &len);
            if (!bytes) continue;
            if (sh_modserve_respell(bytes, len, b->spelled, b->id)) {
                if (ms_serve_rewritten(x, f, bytes, len, NULL)) changed++;
                else ms_log("bundle '%s': %s could not be written to the serving cache; it is served as written", b->id, f->request);
            }
            HeapFree(GetProcessHeap(), 0, bytes);
        }
        if (changed) ms_log("bundle '%s': %d file(s) served with the namespace their bytes spell mapped to the mod's", b->id,
                            changed);
    }
}

static void ms_bank_stems(ms_index *x)
{
    int bi;
    for (bi = 0; bi < x->nbundles; ++bi) {
        ms_bundle *b = &x->bundles[bi];
        /* One entry per bank the bundle carries: as many as it has. */
        char (*stems)[SH_MB_BANK_STEM_MAX + 1] = NULL, (*renamed)[SH_MB_BANK_STEM_MAX + 20] = NULL;
        int n = 0, i, k;
        ms_event_list held = { NULL, 0, 0 };
        if (!b->admitted || !b->hash || strlen(b->hash) != 64 || !b->id || b->file_count <= 0) continue;
        stems = calloc((size_t)b->file_count, sizeof *stems);
        renamed = calloc((size_t)b->file_count, sizeof *renamed);
        if (!stems || !renamed) {
            free(stems);
            free(renamed);
            ms_log("bundle '%s': out of memory; its banks keep their names", b->id);
            continue;
        }
        for (i = b->first_file; i < b->first_file + b->file_count && i < x->nfiles; ++i) {
            ms_file *f = &x->files[i];
            char stem[SH_MB_BANK_STEM_MAX + 1], req[SH_MB_BANK_STEM_MAX + 64];
            unsigned char *bytes;
            size_t len = 0;
            if (f->stock || !sh_mb_bank_stem(f->request, stem, sizeof stem)) continue;
            if (!f->blob || strlen(f->blob) != 64) {
                ms_log("bundle '%s': %s has no recorded hash; it keeps its name", b->id, f->request);
                continue;
            }
            bytes = ms_read_whole(f->disk, MS_ANY_SIZE, &len);
            /* The bank's own hash names it, so two builds with one bank's bytes share it and Wwise loads it
             * once. Its events take the mod's namespace first, every one of them (modbundle.h, the sound
             * rules: the served bytes depend on the bank and the salt alone), and the hash is of those bytes. */
            if (bytes) (void)sh_mb_bank_event_ids(bytes, len, ms_event_note, &held);
            if (bytes && sh_mb_bank_salt_events(bytes, len, b->id)) {
                char sha[SH_MB_HASH_HEX + 1];
                sh_mb_sha256_hex(bytes, len, sha);
                _snprintf_s(renamed[n], sizeof renamed[0], _TRUNCATE, "%s.%.16s", stem, sha);
            } else _snprintf_s(renamed[n], sizeof renamed[0], _TRUNCATE, "%s.%.16s", stem, f->blob);
            if (!bytes || !sh_modserve_bank_patch_id(bytes, len, renamed[n])) {
                if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
                ms_log("bundle '%s': %s cannot be served under a stem of its own (unreadable or not a BKHD bank); it keeps "
                       "its name", b->id, f->request);
                continue;
            }
            _snprintf_s(req, sizeof req, _TRUNCATE, "sound/soundbanks/pc/%s.bnk", renamed[n]);
            if (!ms_serve_rewritten(x, f, bytes, len, renamed[n])) {
                HeapFree(GetProcessHeap(), 0, bytes);
                ms_log("bundle '%s': %s could not be written to the serving cache; it keeps its name", b->id, f->request);
                continue;
            }
            HeapFree(GetProcessHeap(), 0, bytes);
            f->request = ms_strdup(x, req);
            if (!f->request) continue;
            if (!f->is_decl) f->pname = (char *)f->request;
            strcpy_s(stems[n], sizeof stems[0], stem);
            ms_log("bundle '%s': bank %s.bnk served as %s.bnk (a stem of its own to Wwise)", b->id, stem, renamed[n]);
            n++;
        }
        if (held.n) {
            uint32_t *own = (uint32_t *)ms_alloc(x, held.n * sizeof *own);
            if (own) {
                memcpy(own, held.v, held.n * sizeof *own);
                qsort(own, held.n, sizeof *own, ms_u32_cmp);
                b->bank_events = own;
                b->nbank_events = (int)held.n;
            }
        }
        free(held.v);
        if (!n) { free(stems); free(renamed); continue; }
        /* The bundle's served decls naming a bank follow the rename. */
        for (i = b->first_file; i < b->first_file + b->file_count && i < x->nfiles; ++i) {
            ms_file *f = &x->files[i];
            unsigned char *bytes;
            char *text = NULL;
            size_t len = 0, tl = 0;
            int changed = 0;
            if (!f->is_decl || f->stock) continue;
            bytes = ms_read_whole(f->disk, MS_ANY_SIZE, &len);
            if (!bytes) continue;
            text = (char *)malloc(len + 1);
            if (text) { memcpy(text, bytes, len); text[len] = 0; tl = len; }
            HeapFree(GetProcessHeap(), 0, bytes);
            for (k = 0; text && k < n; ++k) {
                size_t nl = 0;
                char *next = sh_modserve_bank_rename_text(text, tl, stems[k], renamed[k], &nl);
                if (next) { free(text); text = next; tl = nl; changed = 1; }
            }
            if (changed && text) {
                if (ms_serve_rewritten(x, f, (const unsigned char *)text, tl, NULL))
                    ms_log("bundle '%s': %s names its bank; served with the bank's own stem", b->id, f->request);
                else ms_log("bundle '%s': %s names its bank but could not be rewritten", b->id, f->request);
            }
            free(text);
        }
        free(stems);
        free(renamed);
    }
}

int sh_modserve_index_build(const char *mods_root)
{
    ms_index *x, *old;
    double t0 = ms_now_ms();
    int i;
    if (!mods_root) return -1;
    AcquireSRWLockExclusive(&g_build_lock);
    x = (ms_index *)calloc(1, sizeof *x);
    if (x) {
        x->root = _strdup(mods_root);
        x->cache = sh_mod_cache_dir(mods_root);
    }
    if (!x || !x->root || !x->cache) {
        ms_index_free(x);
        ReleaseSRWLockExclusive(&g_build_lock);
        ms_log("index refused: out of memory");
        return -1;
    }
    if (!g_last_root || strcmp(g_last_root, mods_root)) {
        char *last = _strdup(mods_root);
        if (last) { free(g_last_root); g_last_root = last; }
    }
    ms_scan_folder(x, mods_root);
    ms_one_per_area(x);
    int names_ready = ms_engine_names(x);
    ms_respelled(x);
    ms_bank_stems(x);
    ms_mark_edits(x);
    if (!names_ready || !ms_resolve(x) || !ms_registry_files(x) || !ml_build(x) || !ms_build_tables(x) ||
        !ms_prepare_holds(x)) {
        ReleaseSRWLockExclusive(&g_build_lock);
        ms_log("index refused: out of memory; the previous table stays");
        ms_index_free(x);
        return -1;
    }
    ms_resolve_needs(x);
    ms_mark_actor_standins(x);
    ms_mark_editor_closure(x);
    for (i = 0; i < x->nbundles; ++i) x->admitted += x->bundles[i].admitted;
    ms_registry_relevant(x);
    /* The build of each salt that serves for the Toybox with no map declaring it is the root folder's; a salt
     * held only in compositions offers no rows. */
    for (i = 0; i < x->nbundles; ++i) {
        ms_bundle *b = &x->bundles[i];
        b->root_build = b->admitted && !b->place;
        b->rank = -1;
    }
    x->build_ms = ms_now_ms() - t0;
    /* Previously registered decls keep their state across a rescan. */
    old = g_index;
    if (old) {
        for (i = 0; i < x->nfiles; ++i) {
            ms_file *f = &x->files[i];
            int o, k, w;
            if (!f->is_decl || (!f->served && f->alt_of < 0)) continue;
            o = ms_find(old->slots, old->mask, f->request);
            if (o < 0) continue;
            w = o;
            for (k = -1; k < old->files[w].alt_count; ++k) {
                const ms_bundle *b = &x->bundles[f->bundle], *ob;
                o = k < 0 ? w : old->alts[old->files[w].alt_first + k];
                ob = &old->bundles[old->files[o].bundle];
                if (!strcmp(b->id, ob->id) && ms_same_area(b, ob) &&
                    (!b->place || !strcmp(b->hash, ob->hash))) break;
            }
            if (k == old->files[w].alt_count) continue;
            if (!old->files[o].withdrawn && (old->files[o].reg_state == 1 || ms_same_bytes(f, &old->files[o]))) {
                f->reg_state = old->files[o].reg_state;
                f->plan_seen = old->files[o].plan_seen;
            }
            if (old->files[o].refused && f->blob && old->files[o].blob && !strcmp(f->blob, old->files[o].blob)) {
                if (old->files[o].refused_body) {
                    size_t len = old->files[o].refused_len;
                    unsigned char *copy = (unsigned char *)ms_alloc(x, len ? len : 1);
                    if (!copy) continue;
                    memcpy(copy, old->files[o].refused_body, len);
                    f->refused_body = copy;
                    f->refused_len = len;
                }
                f->refused = 1;
                x->refusals++;
            }
            /* The engine holds what an earlier table served: a shadow whose
             * bytes did not change is not offered to the early-decl pass again. */
            if (o >= 0 && ms_same_bytes(f, &old->files[o])) {
                f->opens = old->files[o].opens;
                f->reparse_tried = old->files[o].reparse_tried;
                f->opened_ungated = old->files[o].opened_ungated;
            }
        }
    }
    if (old)
        for (i = 0; i < x->nfiles; ++i) {
            ms_file *f = &x->files[i];
            int o;
            if (f->is_decl || !f->served) continue;
            o = ms_find(old->slots, old->mask, f->request);
            if (o >= 0 && ms_same_bytes(f, &old->files[o])) {
                f->opens = old->files[o].opens;
                f->reparse_tried = old->files[o].reparse_tried;
                f->opened_ungated = old->files[o].opened_ungated;
            }
        }
    /* The new table's map scope, from the current listing, before the diff
     * decides what the engine must read again. */
    AcquireSRWLockShared(&g_scope_lock);
    (void)ms_scope_compute(x, 0);
    ReleaseSRWLockShared(&g_scope_lock);
    /* The log lines of the requirements the scope's conflicts left standing, and what is live already. */
    ms_req_index(x, old);
    ms_scope_log(x, old);
    if (old) { ms_diff(x, old); ms_carry_forward(x, old); }
    x->prev = old;
    /* Publish the complete table; the old one stays while a reader may hold
     * it, and sh_modserve_index_retire frees it two tables later. */
    InterlockedExchangePointer((void *volatile *)&g_index, x);
    InterlockedIncrement(&g_skeleton_revision);
    if (!old || x->diff.added_rows || x->diff.changed_rows || x->diff.gone_rows)
        InterlockedIncrement(&g_row_revision);
    ReleaseSRWLockExclusive(&g_build_lock);
    ms_log("index built in %.1f ms (%d bundles, %d files)%s%s", x->build_ms, x->admitted, x->served_files,
           x->nbundles > x->admitted ? "; skipped bundles are listed above" : "",
           x->conflicts ? "; conflicts are listed above" : "");
    { sh_modserve_index_link *l; for (l = g_index_links; l; l = l->next) if (l->fn) l->fn(); }
    return x->admitted;
}

void sh_modserve_index_link_add(sh_modserve_index_link *link, sh_modserve_index_fn fn)
{
    sh_modserve_index_link *l, *tail = NULL;
    AcquireSRWLockExclusive(&g_index_link_lock);
    if (!fn) {
        for (l = g_index_links; l; l = tail) { tail = l->next; l->next = NULL; l->linked = 0; }
        g_index_links = NULL;
    } else {
        int known = 0;
        for (l = g_index_links; l; l = l->next) { if (l->fn == fn) known = 1; tail = l; }
        if (!known && link->linked) link->fn = fn;   /* the same call site, another function */
        else if (!known) {
            link->fn = fn;
            link->next = NULL;
            link->linked = 1;
            /* Appended whole: a publish walking the list sees it or not, never half. */
            if (tail) InterlockedExchangePointer((void *volatile *)&tail->next, link);
            else InterlockedExchangePointer((void *volatile *)&g_index_links, link);
        }
    }
    ReleaseSRWLockExclusive(&g_index_link_lock);
}

int sh_modserve_index_boot(void)
{
    /* The store's own root (modlibrary.c), in UTF-8 as the store writes it:
     * the ANSI code page cannot spell every profile path. */
    const char *root = sh_ms_root();
    if (!root) {
        ms_log("index empty: the user-data folder is unavailable");
        return 0;
    }
    int admitted;
    /* The product's index is map-scoped from its first table: no map is open
     * at boot, so no map-scoped shadow serves before a map lists it. */
    InterlockedExchange(&g_scope_on, 1);
    admitted = sh_modserve_index_build(root);
    if (admitted >= 0) (void)sh_modserve_served_prune();
    return admitted;
}

int sh_modserve_index_rescan(void)
{
    char *root = NULL;
    int admitted;
    AcquireSRWLockShared(&g_build_lock);
    if (g_last_root) root = _strdup(g_last_root);
    ReleaseSRWLockShared(&g_build_lock);
    if (!root || !root[0]) { free(root); return sh_modserve_index_boot(); }
    admitted = sh_modserve_index_build(root);
    free(root);
    return admitted;
}

int sh_modserve_active(void)
{
    const ms_index *x = g_index;
    return x && (x->served_files > 0 || x->installed_layouts > 0);   /* a registry's synthetic file is not a mod's */
}

/* ------------------------------------------------------------------ serve */

static const ms_file *ms_lookup_file_ex(const ms_index **out_index, const char *request, int scoped)
{
    const ms_index *x = g_index;
    int f;
    if (!x || !x->nkeys || !request) return NULL;
    __try { f = ms_find(x->slots, x->mask, request); }
    __except (EXCEPTION_EXECUTE_HANDLER) { f = -1; }
    if (f < 0) return NULL;
    /* A registry's synthetic file has bytes only for a listing. */
    if (x->files[f].layout_anchor && !scoped) return NULL;
    if (x->files[f].registry && (!scoped || (!x->files[f].layout && !InterlockedCompareExchange(&g_scope_on, 0, 0)))) return NULL;
    /* Map scope: a shadow path whose providers the current map does not list
     * is withdrawn; one it lists serves when the winner's bundle is not. */
    if (scoped && (f = ms_scoped(x, f)) < 0) return NULL;
    if (x->files[f].withdrawn == 1 || x->files[f].withdrawn == 2) return NULL;
    if (out_index) *out_index = x;
    return &x->files[f];
}

static const ms_file *ms_lookup_file(const ms_index **out_index, const char *request)
{
    return ms_lookup_file_ex(out_index, request, 1);
}

int sh_modserve_module_served(const char *module_name)
{
    const ms_index *x = NULL;
    const ms_file *f;
    char prefix[14];
    int i;
    if (!module_name) return 0;
    for (i = 0; i < 13 && module_name[i]; ++i) prefix[i] = module_name[i] == '\\' ? '/' : module_name[i];
    prefix[i] = 0;
    if (_stricmp(prefix, "maps/modules/") != 0) return 0;
    f = ms_lookup_file(&x, module_name);
    return f && f->ptype && !strcmp(f->ptype, "snapModule");
}

static int ms_lookup_hit(const char *request, sh_modserve_hit *out, int scoped)
{
    const ms_index *x = NULL;
    const ms_file *f = ms_lookup_file_ex(&x, request, scoped);
    if (!f) return 0;
    if (out) {
        out->request = f->request;
        out->disk_path = f->disk;
        size_t blen = 0;
        out->size = ms_body_of(f, &blen) ? (uint64_t)blen : f->size;
        out->bundle_id = x->bundles[f->bundle].id;
        out->bundle_hash = x->bundles[f->bundle].hash;
        out->file_hash = f->blob;
        out->is_decl = f->is_decl;
        out->is_shadow = f->is_shadow;
        out->is_stock = f->stock != NULL;
        out->stock_source = f->stock;
        out->author_path = f->path;
    }
    return 1;
}

int sh_modserve_lookup(const char *request, sh_modserve_hit *out)
{
    int r;
    InterlockedIncrement(&g_readers);
    r = ms_lookup_hit(request, out, 1);
    InterlockedDecrement(&g_readers);
    return r;
}

int sh_modserve_lookup_indexed(const char *request, sh_modserve_hit *out)
{
    int r;
    InterlockedIncrement(&g_readers);
    r = ms_lookup_hit(request, out, 0);
    InterlockedDecrement(&g_readers);
    return r;
}

/* The bytes of one indexed file (process heap), or NULL: a stock pointer's installed bytes, else the file at
 * its indexed size. A pointer the reader cannot answer falls back to a same-hash copy in the bundle folder. */
static unsigned char *ms_file_raw(const ms_file *f, size_t *len)
{
    unsigned char *buf = NULL;
    *len = 0;
    if (f->stock) {
        char hex[SH_MB_HASH_HEX + 1];
        if (sh_mb_stock_read(f->stock, f->blob, &buf, len, f->request, NULL) == SH_MB_STOCK_OK) return buf;
        buf = ms_read_whole(f->disk, MS_ANY_SIZE, len);
        if (buf) {
            sh_mb_sha256_hex(buf, *len, hex);
            if (strcmp(hex, f->blob) != 0) { HeapFree(GetProcessHeap(), 0, buf); buf = NULL; *len = 0; }
        }
        return buf;
    }
    buf = ms_read_whole(f->disk, MS_ANY_SIZE, len);
    if (buf && (uint64_t)*len != f->size) { HeapFree(GetProcessHeap(), 0, buf); buf = NULL; *len = 0; }
    return buf;
}

static sh_modserve_material_fn volatile g_material_filter;
static int (*volatile g_product_owner)(const char *request);

void sh_modserve_set_product_owner(int (*owns)(const char *request))
{
    InterlockedExchangePointer((PVOID volatile *)&g_product_owner, (PVOID)owns);
}

static int ms_product_request(const char *request)
{
    int (*owns)(const char *) = (int (*)(const char *))InterlockedCompareExchangePointer((PVOID volatile *)&g_product_owner,
                                                                                       NULL, NULL);
    return sh_mb_product_decl(request) || (owns && owns(request) == 1);
}

static int (*volatile g_product_reader)(const char *request, unsigned char **bytes, size_t *len);

void sh_modserve_set_product_reader(int (*read)(const char *request, unsigned char **bytes, size_t *len))
{
    InterlockedExchangePointer((PVOID volatile *)&g_product_reader, (PVOID)read);
}

/* A file the product names by its bytes' hash (sh_mb_product_hashed: a look's parameter or colour image, an SDK
 * decl) that no build lists: the bytes the product registered when a served material, effect or environment
 * naming it compiled in this process (sdk.h). It is served wherever that file serves, in every mode, without a
 * pointer (a build records no need of a look's images, modbundle.c mb_need_cb); without it the engine meets no
 * file and the surface draws black. 1 served, 0 not such a file. */
static int ms_open_derived(const char *request, unsigned char **bytes, size_t *length)
{
    int (*owns)(const char *) = (int (*)(const char *))InterlockedCompareExchangePointer((PVOID volatile *)&g_product_owner,
                                                                                       NULL, NULL);
    int (*read)(const char *, unsigned char **, size_t *) =
        (int (*)(const char *, unsigned char **, size_t *))InterlockedCompareExchangePointer(
            (PVOID volatile *)&g_product_reader, NULL, NULL);
    if (!sh_mb_product_hashed(request) || !owns || !read || owns(request) != 1) return 0;
    if (read(request, bytes, length) != SH_MB_STOCK_OK || !*bytes) { *bytes = NULL; *length = 0; return 0; }
    InterlockedIncrement(&g_opens_served);
    return 1;
}

void sh_modserve_set_material_filter(sh_modserve_material_fn fn)
{
    InterlockedExchangePointer((PVOID volatile *)&g_material_filter, (PVOID)fn);
}

/* The text a mod's material decl is served as instead of its file when the filter changes it (modlook.h), or
 * NULL when the file is served as it is. Derived on the first ask and kept with the index, so every open and
 * the ledger see the same bytes; a refused look is served as the file holds it, with one log line. */
static const unsigned char *ms_look_of(const ms_file *f, size_t *len)
{
    ms_file *m = (ms_file *)f;
    sh_modserve_material_fn fn;
    unsigned char *raw;
    char *out = NULL, why[300];
    size_t n = 0, out_n = 0;
    LONG state;
    int r;
    *len = 0;
    /* materials (a look, values that change), and the Graphics SDK's effects and environments (sdk.h) */
    if (!f->is_decl || f->stock || !f->ptype ||
        (_stricmp(f->ptype, "material") && _stricmp(f->ptype, "material2") && _stricmp(f->ptype, "fx") &&
         _stricmp(f->ptype, "env") && _stricmp(f->ptype, "gorewounds") && _stricmp(f->ptype, "entitydef")))
        return NULL;
    state = InterlockedCompareExchange(&m->look_state, 0, 0);
    if (state == 1) return NULL;
    if (state == 2) {
        *len = m->look_len;
        return (const unsigned char *)InterlockedCompareExchangePointer((PVOID volatile *)&m->look, NULL, NULL);
    }
    fn = (sh_modserve_material_fn)InterlockedCompareExchangePointer((PVOID volatile *)&g_material_filter, NULL, NULL);
    if (!fn || !(raw = ms_file_raw(f, &n))) return NULL;
    why[0] = 0;
    r = fn(f->request, (const char *)raw, n, &out, &out_n, why, sizeof why);
    switch (r) {
    case 0:
        InterlockedExchange(&m->look_state, 1);
        break;
    case 1:
        if (!out) break;
        m->look_len = out_n;
        if (InterlockedCompareExchangePointer((PVOID volatile *)&m->look, out, NULL) != NULL) free(out);
        InterlockedExchange(&m->look_state, 2);
        break;
    case 2:
        free(out);
        ms_log("material '%s' is served as its file holds it: %s", f->request, why);
        InterlockedExchange(&m->look_state, 1);
        break;
    default:                                      /* out of memory: served as it is, asked again next time */
        free(out);
        break;
    }
    HeapFree(GetProcessHeap(), 0, raw);
    if (InterlockedCompareExchange(&m->look_state, 0, 0) != 2) return NULL;
    *len = m->look_len;
    return (const unsigned char *)InterlockedCompareExchangePointer((PVOID volatile *)&m->look, NULL, NULL);
}

/* Bounded cache of small files: decls are opened three times while they are
 * registered (source read, probe-gated open, load). Every open gets its own
 * copy, so eviction never frees bytes a stream holds. */
typedef struct ms_cached { const ms_file *file; unsigned char *bytes; size_t len; uint64_t tick; } ms_cached;
static ms_cached g_cache[MS_CACHE_SLOTS];
static size_t g_cache_bytes;
static uint64_t g_cache_tick;
static SRWLOCK g_cache_lock = SRWLOCK_INIT;
static volatile LONG g_cache_enabled = 1;

static unsigned char *ms_cache_copy(const ms_file *f, size_t *len)
{
    unsigned char *copy = NULL;
    int i;
    AcquireSRWLockExclusive(&g_cache_lock);
    for (i = 0; i < MS_CACHE_SLOTS; ++i) {
        if (g_cache[i].file != f) continue;
        copy = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, g_cache[i].len ? g_cache[i].len : 1u);
        if (copy) {
            memcpy(copy, g_cache[i].bytes, g_cache[i].len);
            *len = g_cache[i].len;
            g_cache[i].tick = ++g_cache_tick;
        }
        break;
    }
    ReleaseSRWLockExclusive(&g_cache_lock);
    return copy;
}

static void ms_cache_put(const ms_file *f, const unsigned char *bytes, size_t len)
{
    unsigned char *mine;
    int i, slot = -1;
    if (len >= SH_MODSERVE_CACHE_FILE) return;
    mine = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, len ? len : 1u);
    if (!mine) return;
    memcpy(mine, bytes, len);
    AcquireSRWLockExclusive(&g_cache_lock);
    for (i = 0; i < MS_CACHE_SLOTS; ++i) if (g_cache[i].file == f) break;
    if (i == MS_CACHE_SLOTS) {
        for (;;) {
            int lru = -1, used = 0;
            slot = -1;
            for (i = 0; i < MS_CACHE_SLOTS; ++i) {
                if (!g_cache[i].file) { if (slot < 0) slot = i; continue; }
                used++;
                if (lru < 0 || g_cache[i].tick < g_cache[lru].tick) lru = i;
            }
            if (slot >= 0 && g_cache_bytes + len <= SH_MODSERVE_CACHE_TOTAL) break;
            if (lru < 0) { slot = -1; break; }
            /* Evict the least recently used file; streams own their copies. */
            g_cache_bytes -= g_cache[lru].len;
            HeapFree(GetProcessHeap(), 0, g_cache[lru].bytes);
            memset(&g_cache[lru], 0, sizeof g_cache[lru]);
            (void)used;
        }
        if (slot >= 0) {
            g_cache[slot].file = f;
            g_cache[slot].bytes = mine;
            g_cache[slot].len = len;
            g_cache[slot].tick = ++g_cache_tick;
            g_cache_bytes += len;
            mine = NULL;
        }
    }
    ReleaseSRWLockExclusive(&g_cache_lock);
    if (mine) HeapFree(GetProcessHeap(), 0, mine);
}

static sh_modserve_serve_fn volatile g_serve_listener;

void sh_modserve_set_serve_listener(sh_modserve_serve_fn fn)
{
    InterlockedExchangePointer((PVOID volatile *)&g_serve_listener, (PVOID)fn);
}

static int ms_serve_identity(const char *request, const char **bundle_hash, const char **file_hash,
                             const unsigned char **body, size_t *body_len, uint64_t *size)
{
    const ms_index *x = NULL;
    const ms_file *f = ms_lookup_file(&x, request);
    const unsigned char *b;
    size_t bl = 0;
    if (bundle_hash) *bundle_hash = NULL;
    if (file_hash) *file_hash = NULL;
    if (body) *body = NULL;
    if (body_len) *body_len = 0;
    if (size) *size = 0;
    if (!f) return 0;
    b = ms_body_of(f, &bl);
    if (!b) b = ms_look_of(f, &bl);
    if (bundle_hash) *bundle_hash = x->bundles[f->bundle].hash;
    if (b) { if (body) *body = b; if (body_len) *body_len = bl; if (size) *size = bl; }
    else { if (file_hash) *file_hash = f->blob; if (size) *size = f->size; }
    return 1;
}

int sh_modserve_serve_identity(const char *request, const char **bundle_hash, const char **file_hash,
                               const unsigned char **body, size_t *body_len, uint64_t *size)
{
    int r;
    InterlockedIncrement(&g_readers);
    r = ms_serve_identity(request, bundle_hash, file_hash, body, body_len, size);
    InterlockedDecrement(&g_readers);
    return r;
}

/* A decl the product derives from a mod's file (a particle, its material, a table, an environment's fx) exists
 * only once that file has been compiled in this process (sdk.h), and a plan loads it before the file that needs
 * it. So a read of such a pointer that finds nothing first compiles the served files that need it (through
 * ms_look_of), and the pointers that need it in turn, then reads again. A need names the file by its provided
 * name or its resolved request. Returns how many files it compiled. */
static int ms_derive(const ms_index *x, const ms_file *f, int depth)
{
    int i, k, n = 0;
    if (!x || !f->product || depth > 4) return 0;
    for (i = 0; i < x->nfiles; ++i) {
        const ms_file *d = &x->files[i];
        if (d == f || !d->served || !d->is_decl) continue;
        for (k = 0; k < d->need_count; ++k) {
            const ms_need *nd = &x->needs[d->need_first + k];
            size_t len = 0;
            int same = !_stricmp(nd->type, f->ptype) && !_stricmp(nd->name, f->pname);
            if (!same && nd->file >= 0 && nd->file < x->nfiles) same = !_stricmp(x->files[nd->file].request, f->request);
            if (!same) continue;
            if (d->stock) n += ms_derive(x, d, depth + 1);
            else if (ms_look_of(d, &len)) n++;
            break;
        }
    }
    return n;
}

/* A closure miss (modserve.h): the game asks for a file the played map's local row holds outside its view. The
 * file, with the miss recorded on its first ask; NULL when the request is no such file. */
static const ms_file *ms_view_miss(const ms_index **out_index, const char *request)
{
    const ms_index *x = g_index;
    const ms_file *hit = NULL;
    const ms_bundle *b;
    int f, k;
    if (!InterlockedCompareExchange(&g_views_live, 0, 0) || !x || !x->nkeys || !request) return NULL;
    __try { f = ms_find(x->slots, x->mask, request); }
    __except (EXCEPTION_EXECUTE_HANDLER) { f = -1; }
    if (f < 0) return NULL;
    for (k = -1; !hit && k < x->files[f].alt_count; ++k) {
        const ms_file *c = &x->files[k < 0 ? f : x->alts[x->files[f].alt_first + k]];
        if (!InterlockedCompareExchange((volatile LONG *)&c->view_off, 0, 0) || c->edit || c->withdrawn) continue;
        if (InterlockedCompareExchange((volatile LONG *)&x->bundles[c->bundle].rank, 0, 0) < 0) continue;
        hit = c;
    }
    if (!hit) return NULL;
    b = &x->bundles[hit->bundle];
    if (!InterlockedExchange((volatile LONG *)&hit->miss_logged, 1)) {
        const char *file = hit->path && hit->path[0] ? hit->path : hit->request;
        char *fix = sh_modserve_closure_fix(file);
        void (*heard)(void);
        ms_log("closure miss: %s: the game read %s, which nothing this map places reaches, so a published copy of the "
               "map would not carry it; it is served from your folder for now. Fix: name it from what uses it, or add "
               "%s to one of the mod's scripts", ms_label(b), file, fix ? fix : "uses(\"...\")");
        free(fix);
        AcquireSRWLockExclusive(&g_miss_lock);
        if (ms_grow((void **)&g_misses, &g_cmisses, g_nmisses + 1, sizeof *g_misses)) {
            ms_miss *m = &g_misses[g_nmisses];
            memset(m, 0, sizeof *m);
            strncpy_s(m->salt, sizeof m->salt, b->id ? b->id : "", _TRUNCATE);
            strncpy_s(m->hash, sizeof m->hash, b->hash ? b->hash : "", _TRUNCATE);
            m->mod = _strdup(ms_label(b));
            m->folder = _strdup(b->folder ? b->folder : "");
            m->file = _strdup(file);
            m->request = _strdup(hit->request);
            if (m->mod && m->folder && m->file && m->request) g_nmisses++;
            else { free(m->mod); free(m->folder); free(m->file); free(m->request); }
        }
        ReleaseSRWLockExclusive(&g_miss_lock);
        heard = (void (*)(void))InterlockedCompareExchangePointer(&g_miss_listener, NULL, NULL);
        if (heard) heard();
    }
    if (out_index) *out_index = x;
    return hit;
}

static int ms_open(const char *request, unsigned char **bytes, size_t *length)
{
    sh_modserve_serve_fn listen;
    const ms_index *x = NULL;
    const ms_file *f;
    unsigned char *buf = NULL;
    const unsigned char *body;
    size_t len = 0, body_len = 0;
    int first, looked = 0;
    if (bytes) *bytes = NULL;
    if (length) *length = 0;
    if (!bytes || !length) return 0;
    f = ms_lookup_file(&x, request);
    if (!f) f = ms_view_miss(&x, request);
    if (!f) return ms_open_derived(request, bytes, length);
    body = ms_body_of(f, &body_len);
    if (!body && (body = ms_look_of(f, &body_len)) != NULL) looked = 1;
    if (body) {
        /* A composed text (ms_resolve, ms_scope_compute) or a material as its look compiles (ms_look_of): the index
         * holds the bytes. */
        len = body_len;
        buf = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, len ? len : 1u);
        if (!buf) return -1;
        memcpy(buf, body, len);
    } else if (InterlockedCompareExchange(&g_cache_enabled, 0, 0)) buf = ms_cache_copy(f, &len);
    if (buf && !body) InterlockedIncrement(&g_cache_hits);
    else if (!buf) {
        buf = ms_file_raw(f, &len);
        if (!buf && f->product && ms_derive(x, f, 0)) buf = ms_file_raw(f, &len);
        if (!buf) {
            InterlockedIncrement(&g_open_failures);
            if (!InterlockedExchange((volatile LONG *)&f->fail_logged, 1)) {
                if (f->stock)
                    ms_log("'%s' from %s points at installed content '%s' (sha256 %.16s), which could not be read "
                           "with that hash; the engine's own resolution is used", f->request, ms_label(&x->bundles[f->bundle]), f->stock, f->blob);
                else
                    ms_log("'%s' from %s could not be read at its indexed size (%llu bytes) from '%s'; "
                           "the engine's own resolution is used", f->request, ms_label(&x->bundles[f->bundle]), (unsigned long long)f->size, f->disk);
            }
            return -1;
        }
        if (InterlockedCompareExchange(&g_cache_enabled, 0, 0)) ms_cache_put(f, buf, len);
    }
    /* A render program's files are named once each (the first 64), which shows which variant this GPU binds. A
     * file served before its bundle's requirement gates were live was resolved against the cut-content
     * blacklists (modserve.h). */
    first = InterlockedIncrement((volatile LONG *)&f->opens) == 1;
    if (first && ms_req_needs(ms_gate_of(x, f)) &&
        !InterlockedCompareExchange((volatile LONG *)&ms_gate_of(x, f)->req_live, 0, 0))
        InterlockedExchange((volatile LONG *)&f->opened_ungated, 1);
    if (first &&
        (!strncmp(f->request, "generated/renderprogs/", 22) || !strncmp(f->request, "generated/spirv/", 16) ||
         !strncmp(f->request, "generated/decls/renderprog/", 27)) &&
        InterlockedIncrement(&g_renderprog_logged) <= 64)
        ms_log("renderprog: served %s (%s, %zu bytes%s)", f->request, ms_label(&x->bundles[f->bundle]), len, f->stock ? ", installed content" : "");
    InterlockedIncrement(&g_opens_served);
    if (f->is_shadow && !InterlockedExchange((volatile LONG *)&f->shadow_logged, 1))
        ms_log("shadow '%s' served from %s (%zu bytes%s)", f->request, ms_label(&x->bundles[f->bundle]), len, looked ? ", its look compiled" : body ? ", composed with the other providers' list entries" : "");
    listen = (sh_modserve_serve_fn)InterlockedCompareExchangePointer((PVOID volatile *)&g_serve_listener, NULL, NULL);
    if (listen) listen(f->request, x->bundles[f->bundle].hash, body ? NULL : f->blob, buf, len);
    *bytes = buf;
    *length = len;
    return 1;
}

/* Only the current map retains derived source bytes. Native declaration names are reused across maps and pins. */
typedef struct ms_actor_row {
    char *actor, *text;
    char row[96];
    int active, ready, preview;
    char preview_build[SH_MODSERVE_HASH_HEX + 1];
    struct ms_actor_row *next;
} ms_actor_row;

static int ms_request_salt(const char *request, char salt[SH_MODSERVE_HASH_HEX + 1]);
static SRWLOCK g_actor_lock = SRWLOCK_INIT;
static ms_actor_row *g_actor_rows;
static ms_actor_row *g_previous_actors; /* only names, for a refused load over an open editor map */
static volatile LONG g_actor_count, g_actor_preview;

int sh_modserve_actor_prefab_pending(void) { return InterlockedCompareExchange(&g_actor_preview, 0, 0) != 0; }

int sh_modserve_has_actor_rows(void) { return InterlockedCompareExchange(&g_actor_count, 0, 0) > 0; }

static ms_actor_row *ms_actor_find(ms_actor_row *rows, const char *name)
{
    for (; rows; rows = rows->next) if (!_stricmp(rows->actor, name)) return rows;
    return NULL;
}

static int (*g_actor_derives)(const char *cls, const char *base);
static int ms_actor_parent_compatible(const char *name, const char *preview_build);

void sh_modserve_set_actor_derives(int (*derives)(const char *, const char *))
{
    g_actor_derives = derives;
}

/* The map can set idAI2 on a generic parent. The spawn callback checks the resulting actor's native class. */
int sh_modserve_iterator_uses(const char *actor)
{
    if (!actor || !*actor) return 0;
    AcquireSRWLockShared(&g_actor_lock);
    const ms_actor_row *row = ms_actor_find(g_actor_rows, actor);
    int resolve_parent = !row || (!row->preview && !row->active);
    int uses = row && !row->preview && row->active && row->ready;
    ReleaseSRWLockShared(&g_actor_lock);
    if (resolve_parent) {
        InterlockedIncrement(&g_readers);
        uses = ms_actor_parent_compatible(actor, NULL);
        InterlockedDecrement(&g_readers);
    }
    return uses;
}

static ms_actor_row *ms_actor_id(const char *id, int file)
{
    for (ms_actor_row *r = g_actor_rows; r; r = r->next) {
        size_t n = strlen(r->row);
        if (r->active && !_strnicmp(id, r->row, n) && !_stricmp(id + n, file ? ".decl" : "")) return r;
    }
    return NULL;
}

int sh_modserve_actor_enabled(const char *id)
{
    int enabled;
    if (!id || _strnicmp(id, SH_DIRECT_ACTOR_ID, sizeof(SH_DIRECT_ACTOR_ID) - 1)) return 0;
    AcquireSRWLockShared(&g_actor_lock);
    enabled = ms_actor_id(id, 0) != NULL;
    ReleaseSRWLockShared(&g_actor_lock);
    return enabled;
}

static int ms_actor_open(const char *request, unsigned char **bytes, size_t *len)
{
    const char *id = sh_direct_actor_key(request);
    ms_actor_row *row;
    int result = 0;
    if (!id) return 0;
    AcquireSRWLockShared(&g_actor_lock);
    row = ms_actor_id(id, 1);
    if (row && (!bytes || !len)) result = 1;
    else if (row) {
        *len = strlen(row->text);
        *bytes = HeapAlloc(GetProcessHeap(), 0, *len + 1);
        if (*bytes) { memcpy(*bytes, row->text, *len + 1); result = 1; }
        else { *len = 0; result = -1; }
    }
    ReleaseSRWLockShared(&g_actor_lock);
    return result;
}

/* Read the exact stock identity or the currently declared owner's bytes. A different mod and an unavailable
 * or stood-in declaration cannot authorize a row. */
static unsigned char *ms_actor_source(const char *name, const char *owner, const char *preview_build, size_t *len)
{
    char *request = sh_textf("generated/decls/entitydef/%s.decl", name);
    unsigned char *bytes = NULL;
    if (!request) return NULL;
    if (!_strnicmp(name, "mods/", 5)) {
        const ms_index *x = NULL;
        char salt[SH_MODSERVE_HASH_HEX + 1];
        const ms_file *f = ms_lookup_file(&x, request);
        const ms_bundle *b = f ? &x->bundles[f->bundle] : NULL;
        if (ms_request_salt(request, salt) && !strcmp(owner, salt) && f && f->path && !f->withdrawn && !f->actor_standin &&
            !strcmp(b->id, salt) && (b->rank >= 0 || (preview_build && !strcmp(b->hash, preview_build)))) {
            (void)sh_modserve_open(request, &bytes, len);
        }
    } else {
        char sha[SH_MB_HASH_HEX + 1];
        unsigned long long size;
        if (sh_mb_stock_identify(request, sha, &size) == SH_MB_STOCK_OK)
            (void)sh_mb_stock_read(request, sha, &bytes, len, request, NULL);
    }
    free(request);
    return bytes;
}

static int ms_actor_parent_compatible(const char *name, const char *preview_build)
{
    char owner[SH_MODSERVE_HASH_HEX + 1] = "", **seen = NULL, *next = sh_text(name);
    int count = 0, cap = 0, compatible = 0;
    (void)ms_request_salt(name, owner);
    while (next && sh_mb_check_source(next, NULL)) {
        size_t len = 0;
        unsigned char *bytes;
        int repeated = 0;
        for (int i = 0; i < count && !repeated; ++i) repeated = !_stricmp(next, seen[i]);
        if (repeated || !ms_grow((void **)&seen, &cap, count + 1, sizeof *seen)) break;
        seen[count++] = next;
        if (_strnicmp(next, "mods/", 5)) owner[0] = 0; /* A stock declaration cannot acquire a mod parent. */
        bytes = ms_actor_source(next, owner, preview_build, &len);
        next = NULL;
        if (!bytes) break;
        {
            sh_dt *t = sh_dt_parse((const char *)bytes, len, NULL, 0);
            sh_dt_node *r = sh_dt_root(t), *f = sh_dt_child(r, "class");
            if (f) {
                if (f->val_n > 2 && f->val[0] == '"' && f->val[f->val_n - 1] == '"') {
                    char *base = sh_textn(f->val + 1, f->val_n - 2);
                    if (base)
                        compatible = !strcmp(base, "idAI2") || !strcmp(base, "idEntity") ||
                                     (g_actor_derives && g_actor_derives("idAI2", base) == 1);
                    free(base);
                }
            }
            else {
                f = sh_dt_child(r, "inherit");
                if (f && f->val_n > 2 && f->val[0] == '"' && f->val[f->val_n - 1] == '"')
                    next = sh_textn(f->val + 1, f->val_n - 2);
            }
            sh_dt_free(t);
        }
        HeapFree(GetProcessHeap(), 0, bytes);
    }
    free(next);
    for (int i = 0; i < count; ++i) free(seen[i]);
    free(seen);
    return compatible;
}

/* The editor keeps its idAI2 declaration and editable state. Play gets a separate, inert entity with the same pose. */
static char *ms_actor_inert_pose(const char *source)
{
    static const char base[] = "{ inherit = \"snapmaps/unknown\"; class = \"idEntity\"; edit = { } }";
    sh_dt *body = sh_dt_parse(source, strlen(source), NULL, 0);
    sh_dt *safe = sh_dt_parse(base, sizeof base - 1, NULL, 0);
    sh_dt_node *edit = sh_dt_child(sh_dt_root(body), "edit"), *out = sh_dt_child(sh_dt_root(safe), "edit");
    sh_dt_node *kept[2];
    char *text = NULL;
    if (edit && out) {
        sh_dt_node *position = sh_dt_child(edit, "spawnPosition"), *orientation = sh_dt_child(edit, "spawnOrientation");
        if (position) kept[out->nkids++] = position;
        if (orientation) kept[out->nkids++] = orientation;
        out->kids = kept;
        text = sh_dt_text(safe, NULL);
    }
    sh_dt_free(safe);
    sh_dt_free(body);
    return text;
}

const char *sh_modserve_actor_play_text(const char *inherit, const char *cls, const char *source, char **owned)
{
    const ms_index *index = NULL;
    const ms_file *file;
    char salt[SH_MODSERVE_HASH_HEX + 1], *request;
    int available = 0;
    *owned = NULL;
    if (!inherit || _strnicmp(inherit, "mods/", 5) || !cls || _stricmp(cls, "idAI2") ||
        !ms_request_salt(inherit, salt)) return source;
    request = sh_textf("generated/decls/entitydef/%s.decl", inherit);
    InterlockedIncrement(&g_readers);
    file = request ? ms_lookup_file(&index, request) : NULL;
    if (file && file->path && !file->withdrawn && !file->actor_standin && file->reg_state >= 0) {
        const ms_bundle *bundle = &index->bundles[file->bundle];
        available = !strcmp(bundle->id, salt) && (!sh_modserve_scope_enabled() || bundle->rank >= 0);
    }
    InterlockedDecrement(&g_readers);
    free(request);
    if (available) return source;
    if (source) *owned = ms_actor_inert_pose(source);
    return *owned ? *owned : "{ inherit = \"snapmaps/unknown\"; class = \"idEntity\"; }";
}

static void ms_actor_free(ms_actor_row *list)
{
    while (list) {
        ms_actor_row *next = list->next;
        free(list->actor); free(list->text); free(list); list = next;
    }
}

static ms_actor_row *ms_actor_add(ms_actor_row **list, const char *actor)
{
    char sha[SH_MB_HASH_HEX + 1];
    ms_actor_row *r;
    if (!actor || !sh_mb_check_source(actor, NULL)) return NULL;
    r = ms_actor_find(*list, actor);
    if (r) return r;
    if (!(r = calloc(1, sizeof *r))) return 0;
    r->actor = sh_text(actor);
    if (!r->actor) { free(r); return 0; }
    ms_lower(r->actor);
    sh_mb_sha256_hex(r->actor, strlen(r->actor), sha);
    snprintf(r->row, sizeof r->row, SH_DIRECT_ACTOR_ID "%s", sha);
    r->next = *list;
    *list = r;
    return r;
}

static int ms_actor_member(ms_json object, const char *wanted, ms_json *out)
{
    char key[40];
    const char *v, *end;
    if (!ms_jenter(&object, '{')) return 0;
    while (ms_jnext(&object, '}') && ms_jmember(&object, key, sizeof key, &v, &end)) {
        if (!strcmp(key, wanted)) { out->p = v; out->e = end; return 1; }
    }
    return 0;
}

static ms_actor_row *ms_actor_placements(const char *json, size_t len)
{
    ms_actor_row *list = NULL;
    ms_json top, ents;
    if (!json || !len) return NULL;
    top.p = json; top.e = json + len;
    if (len >= 3 && !memcmp(json, "\xef\xbb\xbf", 3)) top.p += 3;
    if (!ms_actor_member(top, "entities", &ents) || !ms_jenter(&ents, '[')) return NULL;
    while (ms_jnext(&ents, ']')) {
        ms_json ent = { ents.p, ms_jskip(ents.p, ents.e) }, def, cls, name;
        char type[16], *actor;
        size_t size, n;
        if (ent.e <= ent.p) break;
        ents.p = ent.e;
        if (!ms_actor_member(ent, "entityDef", &def) || !ms_actor_member(def, "className", &cls) ||
            !sh_json_decode_string(cls.p, cls.e-cls.p, type, sizeof type, &n) || n != 5 || memcmp(type, "idAI2", 5) ||
            !ms_actor_member(def, "inherit", &name)) continue;
        size = (size_t)(name.e - name.p) + 1;
        if (!(actor = malloc(size))) break;
        if (sh_json_decode_string(name.p, size-1, actor, size, &n) && strlen(actor) == n)
            (void)ms_actor_add(&list, actor);
        free(actor);
    }
    return list;
}

/* Called on the main thread after the map's ordinary editor rows and actor definitions resolve. */
static int ms_actor_apply(ms_actor_row *list, int (*covered)(const char *), int (*admit)(const char *, const char *))
{
    ms_actor_row *old;
    int changed = 0, active = 0, preview = 0;
    InterlockedIncrement(&g_readers);
    for (ms_actor_row *r = list; r; r = r->next) {
        preview |= r->preview;
        if (covered(r->actor) || !ms_actor_parent_compatible(r->actor, r->preview_build)) continue;
        r->text = sh_textf("{\n\tinherit = \"unknown/unknown\";\n\tedit = {\n\t\tentityDef = \"%s\";\n\t}\n}\n", r->actor);
        if (r->text) { r->active = 1; active++; }
    }
    InterlockedDecrement(&g_readers);
    AcquireSRWLockExclusive(&g_actor_lock);
    old = g_actor_rows;
    for (ms_actor_row *r = old; r; r = r->next) {
        ms_actor_row *newer = ms_actor_find(list, r->actor);
        if (newer && newer->active) newer->ready = r->active && r->ready;
        else if (r->active) changed = 1;
    }
    g_actor_rows = list;
    InterlockedExchange(&g_actor_count, active);
    InterlockedExchange(&g_actor_preview, preview);
    ReleaseSRWLockExclusive(&g_actor_lock);
    ms_actor_free(old);
    for (ms_actor_row *r = list; r; r = r->next) if (r->active && !r->ready) {
        r->ready = admit(r->actor, r->row) == 1;
        if (r->ready) changed = 1;
    }
    return changed;
}

int sh_modserve_direct_actor_rows(const char *json, size_t len, int (*covered)(const char *),
                                  int (*admit)(const char *, const char *))
{
    if (!covered || !admit) return 0;
    ms_actor_free(g_previous_actors);
    g_previous_actors = NULL;
    if (json)
        for (ms_actor_row *r = g_actor_rows; r; r = r->next)
            if (!r->preview) (void)ms_actor_add(&g_previous_actors, r->actor);
    return ms_actor_apply(ms_actor_placements(json, len), covered, admit);
}

int sh_modserve_restore_actor_rows(int (*covered)(const char *), int (*admit)(const char *, const char *))
{
    ms_actor_row *previous = g_previous_actors;
    g_previous_actors = NULL;
    return ms_actor_apply(previous, covered, admit);
}

int sh_modserve_refresh_actor_rows(int (*covered)(const char *), int (*admit)(const char *, const char *))
{
    ms_actor_row *copy = NULL;
    if (!g_actor_rows) return 0;
    for (ms_actor_row *r = g_actor_rows; r; r = r->next) {
        ms_actor_row *item = ms_actor_add(&copy, r->actor);
        if (item) { item->preview = r->preview; strcpy_s(item->preview_build, sizeof item->preview_build, r->preview_build); }
    }
    return ms_actor_apply(copy, covered, admit);
}

int sh_modserve_prefab_has_direct_actors(const char *json, size_t len)
{
    ms_actor_row *placed = ms_actor_placements(json, len);
    int result = placed != NULL;
    ms_actor_free(placed);
    return result;
}

/* A held prefab borrows its own exact resolved build. Keep all already-placed actors on their map scope. */
int sh_modserve_prefab_actor_rows(const char *json, size_t len, const sh_modmanifest_list *rows,
                                  int (*covered)(const char *), int (*admit)(const char *, const char *))
{
    ms_actor_row *placed = ms_actor_placements(json, len);
    if (!placed && !sh_modserve_actor_prefab_pending()) return 0;
    for (ms_actor_row *r = placed; r; r = r->next) {
        char salt[SH_MODSERVE_HASH_HEX + 1];
        r->preview = 1;
        if (!ms_request_salt(r->actor, salt)) continue;
        for (size_t i = 0; rows && i < rows->count; ++i) {
            sh_modserve_bundle_ref build;
            if (strcmp(rows->rows[i].salt, salt) || !sh_modserve_row_build(&rows->rows[i], &build)) continue;
            strcpy_s(r->preview_build, sizeof r->preview_build, build.hash);
            sh_modserve_bundle_ref_free(&build);
            break;
        }
    }
    for (ms_actor_row *r = g_actor_rows; r; r = r->next) if (!r->preview) {
        ms_actor_row *item = ms_actor_add(&placed, r->actor);
        if (item) { item->preview = 0; item->preview_build[0] = 0; }
    }
    return ms_actor_apply(placed, covered, admit);
}

int sh_modserve_finish_actor_rows(const char *json, size_t len,
                                  int (*covered)(const char *), int (*admit)(const char *, const char *))
{
    if (!sh_modserve_actor_prefab_pending()) return 0;
    if (!json) return sh_modserve_prefab_actor_rows(NULL, 0, NULL, covered, admit);
    return ms_actor_apply(ms_actor_placements(json, len), covered, admit);
}

int sh_modserve_uses_stock_actor(const char *json, size_t len, int (*covered)(const char *))
{
    ms_actor_row *list = ms_actor_placements(json, len);
    int uses = 0;
    for (ms_actor_row *r = list; !uses && r; r = r->next) {
        if (_strnicmp(r->actor, "mods/", 5) && !covered(r->actor))
            uses = ms_actor_parent_compatible(r->actor, NULL);
    }
    ms_actor_free(list);
    return uses;
}

int sh_modserve_open(const char *request, unsigned char **bytes, size_t *length)
{
    int r;
    if (sh_modserve_has_actor_rows() && (r = ms_actor_open(request, bytes, length)) != 0) return r;
    InterlockedIncrement(&g_readers);
    r = ms_open(request, bytes, length);
    InterlockedDecrement(&g_readers);
    return r;
}

static int ms_enemy_decl(void *context, const char *type, const char *name, sh_dt **body)
{
    const ms_index *index = NULL;
    char *request = sh_textf("generated/decls/%s/%s.decl", type, name);
    const ms_file *file = request ? ms_lookup_file(&index, request) : NULL;
    const ms_bundle *bundle = file ? &index->bundles[file->bundle] : NULL;
    int present = bundle && !file->stock && !file->is_shadow && !_stricmp(bundle->id, (const char *)context) &&
                  InterlockedCompareExchange((volatile LONG *)&bundle->rank, 0, 0) >= 0;
    if (present && body) {
        unsigned char *bytes = NULL;
        size_t length = 0;
        present = sh_modserve_open(request, &bytes, &length) == 1;
        if (present) {
            *body = sh_dt_parse((const char *)bytes, length, NULL, 0);
            HeapFree(GetProcessHeap(), 0, bytes);
            present = *body != NULL;
        }
    }
    free(request);
    return present;
}

char *sh_modserve_enemy_behavior(const char *salt, const char *entitydef)
{
    char *behavior;
    InterlockedIncrement(&g_readers);
    behavior = sh_dt_enemy_behavior(salt, entitydef, ms_enemy_decl, (void *)salt);
    InterlockedDecrement(&g_readers);
    return behavior;
}

int sh_modserve_open_disk(const char *request, unsigned char **bytes, size_t *length)
{
    const ms_index *x = NULL;
    const ms_file *f;
    unsigned char *buf;
    size_t len = 0;
    int r = 0;
    if (bytes) *bytes = NULL;
    if (length) *length = 0;
    if (!bytes || !length) return 0;
    InterlockedIncrement(&g_readers);
    f = ms_lookup_file(&x, request);
    if (f && !f->stock && f->disk && !ms_body_of(f, &len) && !ms_look_of(f, &len)) {
        buf = ms_read_whole(f->disk, MS_ANY_SIZE, &len);
        if (buf) { *bytes = buf; *length = len; r = 1; }
        else r = -1;
    }
    InterlockedDecrement(&g_readers);
    return r;
}

int sh_modserve_probe_claims(const char *path)
{
    const ms_file *f;
    int claimed;
    if (sh_modserve_has_actor_rows() && ms_actor_open(path, NULL, NULL)) return 1;
    InterlockedIncrement(&g_readers);
    f = ms_lookup_file(NULL, path);
    claimed = f && f->is_decl;
    InterlockedDecrement(&g_readers);
    if (!claimed) return 0;
    InterlockedIncrement(&g_probe_claims);
    return 1;
}

void sh_modserve_read_begin(void) { InterlockedIncrement(&g_readers); }
void sh_modserve_read_end(void) { InterlockedDecrement(&g_readers); }

/* Free the tables two or more generations behind the published one (modserve.h). Later questions need nothing
 * from them (ms_carry_forward, the gone list), so only a reader still inside one (a provider call, a plan)
 * blocks the free; the table just before the published one stays for callers holding a pointer. */
int sh_modserve_index_retire(void)
{
    ms_index *x, *t, *next;
    int freed = 0, i;
    AcquireSRWLockExclusive(&g_build_lock);
    x = g_index;
    if (!x || !x->prev || !x->prev->prev || InterlockedCompareExchange(&g_readers, 0, 0) ||
        InterlockedCompareExchange(&g_plans_alive, 0, 0)) {
        ReleaseSRWLockExclusive(&g_build_lock);
        return 0;
    }
    t = x->prev->prev;
    x->prev->prev = NULL;
    for (; t; t = next) {
        next = t->prev;
        /* The file cache is keyed by file address: a later table may reuse it. */
        AcquireSRWLockExclusive(&g_cache_lock);
        for (i = 0; i < MS_CACHE_SLOTS; ++i)
            if (g_cache[i].file && g_cache[i].file >= t->files && g_cache[i].file < t->files + t->nfiles) {
                g_cache_bytes -= g_cache[i].len;
                HeapFree(GetProcessHeap(), 0, g_cache[i].bytes);
                memset(&g_cache[i], 0, sizeof g_cache[i]);
            }
        ReleaseSRWLockExclusive(&g_cache_lock);
        ms_index_free(t);
        freed++;
    }
    ReleaseSRWLockExclusive(&g_build_lock);
    if (freed) ms_log("index: %d earlier table(s) freed", freed);
    return freed;
}


#ifdef SH_MODSERVE_TESTING
void sh_modserve_test_cache(int enabled)
{
    int i;
    InterlockedExchange(&g_cache_enabled, enabled ? 1 : 0);
    AcquireSRWLockExclusive(&g_cache_lock);
    for (i = 0; i < MS_CACHE_SLOTS; ++i) if (g_cache[i].bytes) HeapFree(GetProcessHeap(), 0, g_cache[i].bytes);
    memset(g_cache, 0, sizeof g_cache);
    g_cache_bytes = 0;
    ReleaseSRWLockExclusive(&g_cache_lock);
}
size_t sh_modserve_test_cache_bytes(void) { return g_cache_bytes; }
void sh_modserve_test_reset_registration(void)
{
    ms_index *x = g_index;
    int i;
    if (x) for (i = 0; i < x->nfiles; ++i) { x->files[i].reg_state = 0; x->files[i].plan_seen = 0; }
}
#endif

/* ------------------------------------------------------------------ plan */

static int ms_need_blocks(const char *name)
{
    return !strncmp(name, "mods/", 5) || strstr(name, "/mods/") != NULL;
}

/* Register owned and product-derived declarations. A child can also bring in its campaign parent. */
#define MS_PLAN_PRODUCT_PROGRAMS 1
static int ms_product_planned(const ms_file *f)
{
    if (!f->product) return 0;
    if (!MS_PLAN_PRODUCT_PROGRAMS && (!_stricmp(f->ptype, "renderProg") || !_stricmp(f->ptype, "renderParm"))) return 0;
    return 1;
}

static int ms_plannable(const ms_index *x, const ms_file *f)
{
    (void)x;
    return f->is_decl && !f->edit && (!ms_surface(f) || ms_product_planned(f)) && !f->is_shadow;
}

static unsigned char *ms_file_bytes(const ms_file *f, size_t *len);
#ifdef SH_MODSERVE_TESTING
static unsigned g_parent_reads;
unsigned sh_modserve_test_parent_reads(void) { return g_parent_reads; }
#endif

/* A composition owns its inheritance. Ordinary files already had their engine spelling read by the index. */
static const char *ms_decl_parent(const ms_file *f, char **temporary)
{
    size_t len = 0;
    const unsigned char *served = ms_body_of(f, &len);
    if (served) return *temporary = ms_top_inherit(served, len);
    PVOID volatile *slot = (PVOID volatile *)&f->disk_parent;
    char *parent = InterlockedCompareExchangePointer(slot, NULL, NULL);
    if (parent) return *parent ? parent : NULL;
#ifdef SH_MODSERVE_TESTING
    ++g_parent_reads;
#endif
    unsigned char *text = ms_file_raw(f, &len);
    if (!text) return NULL;
    char *read = ms_top_inherit(text, len);
    HeapFree(GetProcessHeap(), 0, text);
    parent = InterlockedCompareExchangePointer(slot, read ? read : ms_no_parent, NULL);
    if (!parent) return read;
    free(read);
    return *parent ? parent : NULL;
}

/* Register a supplied campaign parent before the engine parses its child. */
static int ms_campaign_parent(const ms_file *child, const ms_file *candidate, char **parent, int *read)
{
    char container[32];
    if (!candidate->is_restore || !candidate->is_decl || candidate->is_shadow || candidate->edit ||
        !child->ptype || !candidate->ptype || !candidate->pname || _stricmp(child->ptype, candidate->ptype)) return 0;
    if (!*read) {
        char *temporary = NULL;
        const char *name = ms_decl_parent(child, &temporary);
        *read = 1;
        *parent = temporary ? temporary : name ? _strdup(name) : NULL;
    }
    return *parent && !_stricmp(*parent, candidate->pname) &&
           sh_mb_stock_container(candidate->stock, NULL, container, sizeof container) &&
           !strcmp(container, "gameresources");
}

/* A plan and its split parts can borrow this reason until the serving index retires. */
static const char *ms_need_reason(ms_need *need)
{
    PVOID volatile *slot = (PVOID volatile *)&need->blocked;
    char *prior = (char *)InterlockedCompareExchangePointer(slot, NULL, NULL);
    const char *format = need->file < 0 ? "needs %s '%s', which no installed mod provides" : "needs %s '%s', which is blocked";
    char *text;
    if (prior) return prior;
    text = sh_textf(format, need->type, need->name);
    if (!text) return need->file < 0 ? "needs a file no installed mod provides" : "needs a blocked decl";
    prior = (char *)InterlockedCompareExchangePointer(slot, text, NULL);
    if (!prior) return text;
    free(text);
    return prior;
}

static void ms_ready_add(uint64_t *heap, int *count, const ms_file *files, int index)
{
    uint64_t key = (uint64_t)(unsigned)files[index].rank << 32 | (unsigned)index;
    int pos = (*count)++;
    while (pos > 0 && key < heap[(pos - 1) / 2]) {
        heap[pos] = heap[(pos - 1) / 2];
        pos = (pos - 1) / 2;
    }
    heap[pos] = key;
}

static int ms_ready_take(uint64_t *heap, int *count)
{
    int first = (int)(uint32_t)heap[0], pos = 0;
    uint64_t last = heap[--*count];
    while (pos < *count / 2) {
        int child = 2 * pos + 1;
        if (child + 1 < *count && heap[child + 1] < heap[child]) ++child;
        if (heap[child] >= last) break;
        heap[pos] = heap[child];
        pos = child;
    }
    heap[pos] = last;
    return first;
}

typedef struct ms_plan_node {
    const ms_file *source;
    const char *blocked;
    size_t first;
    int pending, state;
} ms_plan_node;
typedef struct ms_plan_edge { size_t next; int dependent; } ms_plan_edge;

/* Release only the dependents of each chosen step. Equal ranks keep manifest order, including cycle breaks. */
static int ms_order_plan(const ms_index *x, ms_plan_node *nodes, int *queue, int count, int *order)
{
    uint64_t *ready = (uint64_t *)calloc((size_t)count + 1, sizeof *ready);
    ms_plan_edge *edges;
    size_t capacity = 0, used = 0;
    int i, nready = 0, fallback = 0, rank, n = 0;
    for (i = 0; i < count; ++i) capacity += (size_t)nodes[queue[i]].source->need_count;
    edges = (ms_plan_edge *)calloc(capacity + 1, sizeof *edges);
    if (!ready || !edges) { free(ready); free(edges); return -1; }
    for (i = 0; i < count; ++i) {
        int index = queue[i], k;
        const ms_file *file = nodes[index].source;
        for (k = 0; k < file->need_count; ++k) {
            int parent = x->needs[file->need_first + k].file;
            if (parent < 0 || parent == index || !nodes[parent].state) continue;
            ++nodes[index].pending;
            edges[++used].dependent = index;
            edges[used].next = nodes[parent].first;
            nodes[parent].first = used;
        }
        if (!nodes[index].pending) ms_ready_add(ready, &nready, x->files, index);
    }
    for (rank = 0; rank <= SH_MODSERVE_RANK_MAX; ++rank)
        for (i = 0; i < x->nfiles; ++i)
            if (nodes[i].state && x->files[i].rank == rank) queue[n++] = i;
    for (i = 0; i < count; ++i) {
        int best;
        size_t edge;
        if (nready) best = ms_ready_take(ready, &nready);
        else {
            while (nodes[queue[fallback]].state == 2) ++fallback;
            best = queue[fallback++];
        }
        nodes[best].state = 2;
        order[i] = best;
        for (edge = nodes[best].first; edge; edge = edges[edge].next) {
            int dep = edges[edge].dependent;
            if (nodes[dep].state == 1 && --nodes[dep].pending == 0)
                ms_ready_add(ready, &nready, x->files, dep);
        }
    }
    free(edges); free(ready);
    return count;
}

/* Collect `roots` and the closure of bundle-provided decls they need into an
 * ordered plan. */
static int ms_plan_from(const ms_index *x, const unsigned char *root_mark, int persist_sedefs,
                        sh_modserve_plan *out)
{
    ms_plan_node *nodes = NULL;
    int *queue = NULL, *order = NULL;
    int nq = 0, qh = 0, i, k, changed, n = 0, nf = x->nfiles;
    memset(out, 0, sizeof *out);
    nodes = (ms_plan_node *)calloc((size_t)nf + 1, sizeof *nodes);
    queue = (int *)malloc(sizeof(int) * ((size_t)nf + 1));
    if (!nodes || !queue) goto oom;
    for (i = 0; i < nf; ++i)
        if (root_mark[i] && ms_scoped(x, i) >= 0) { nodes[i].state = 1; queue[nq++] = i; }
    /* Every step's needs are those of the build that serves its path for the
     * open map (ms_serving_file); a step is still named by the path's winner. */
    while (qh < nq) {
        int at = queue[qh++];
        const ms_file *f = ms_serving_file(x, at);
        char *parent = NULL;
        int read = 0;
        nodes[at].source = f;
        for (k = 0; k < f->need_count; ++k) {
            ms_need *nd = &x->needs[f->need_first + k];
            int p = nd->file;
            if (p < 0 || ms_scoped(x, p) < 0) {
                if (!nodes[at].blocked && (ms_need_blocks(nd->name) || (p >= 0 && x->files[p].product)))
                    nodes[at].blocked = ms_need_reason(nd);
                continue;
            }
            if (!nodes[p].state && (ms_plannable(x, &x->files[p]) ||
                ms_campaign_parent(f, ms_serving_file(x, p), &parent, &read))) {
                nodes[p].state = 1;
                queue[nq++] = p;
            }
        }
        free(parent);
    }
    /* Blocked needs propagate to dependents. */
    do {
        changed = 0;
        for (i = 0; i < nf; ++i) {
            const ms_file *f = nodes[i].source;
            if (!f || nodes[i].blocked) continue;
            for (k = 0; k < f->need_count; ++k) {
                ms_need *nd = &x->needs[f->need_first + k];
                int p = nd->file;
                if (p >= 0 && nodes[p].blocked) {
                    nodes[i].blocked = ms_need_reason(nd);
                    changed = 1;
                    break;
                }
            }
        }
    } while (changed);
    /* Order: dependencies first, then rank, then manifest order. */
    order = (int *)calloc((size_t)nq + 1, sizeof *order);
    if (!order || (n = ms_order_plan(x, nodes, queue, nq, order)) < 0) goto oom;
    out->steps = ms_steps_alloc(n);
    if (!out->steps) goto oom;
    for (i = 0; i < n; ++i) {
        const ms_file *f = &x->files[order[i]];
        sh_modserve_step *s = &out->steps[i];
        s->type = f->ptype;
        s->name = f->pname;
        s->reg_path = f->reg;
        s->bundle_id = x->bundles[f->bundle].id;
        s->rank = f->rank;
        /* The editor plan keeps every step for the session, since what a row's parse points at must outlive
         * the purges around Play; a decl an editor row needs is kept by whichever pass registers it first. */
        s->persist = persist_sedefs ? 1 : f->editor_closure ? 2 : 0;
        s->shadow = f->is_shadow;
        s->blocked = nodes[order[i]].blocked;
        s->file = order[i];
        if (s->blocked) out->blocked++;
    }
    out->count = n;
    free(nodes); free(queue); free(order);
    return n;
oom:
    free(nodes); free(queue); free(order);
    memset(out, 0, sizeof *out);
    return -1;
}

int sh_modserve_plan_editor(sh_modserve_plan *out)
{
    const ms_index *x = g_index;
    unsigned char *mark;
    int i, r;
    if (!out) return -1;
    memset(out, 0, sizeof *out);
    if (!x) return 0;
    mark = (unsigned char *)calloc((size_t)x->nfiles + 1, 1);
    if (!mark) return -1;
    /* With map scope on, the rows whose path the listing serves: the root
     * folder's build of each undeclared salt, the declared build of a
     * declared one (a composition serves its names only for its map). */
    for (i = 0; i < x->nfiles; ++i)
        mark[i] = (unsigned char)(x->files[i].served && x->files[i].is_sedef && ms_plannable(x, &x->files[i]) &&
                                  ms_scoped(x, i) >= 0);
    r = ms_plan_from(x, mark, 1, out);
    free(mark);
    return r;
}

/* The bundle at `hash`, the hash half of the row resolver (ms_row_build): the root's folder at that hash, else the
 * content cache's composition of that hash (modcache.h), which a pinned row names and no other folder carries. */
static int ms_bundle_by_hash(const ms_index *x, const char *hash, int admitted_only)
{
    int i, round, at = -1;
    if (!x || !hash) return -1;
    for (round = 0; at < 0 && round < 2; ++round)
        for (i = 0; at < 0 && i < x->nbundles; ++i) {
            const ms_bundle *b = &x->bundles[i];
            if (!b->hash || _stricmp(b->hash, hash) || (admitted_only && !b->admitted)) continue;
            if (round == 0 ? b->place != NULL : (!b->place || strcmp(b->place, SH_MODSERVE_CONTENT))) continue;
            at = i;
        }
    return at;
}

/* A build to describe, not to serve (bundle scope and state, the logs that
 * name a build once): the folder the resolver names, else any folder that
 * holds that build. */
static int ms_bundle_describe(const ms_index *x, const char *hash, int admitted_only)
{
    int i = ms_bundle_by_hash(x, hash, admitted_only);
    for (int k = 0; i < 0 && x && hash && k < x->nbundles; ++k) {
        const ms_bundle *b = &x->bundles[k];
        if (b->hash && !_stricmp(b->hash, hash) && (!admitted_only || b->admitted)) i = k;
    }
    return i;
}

int sh_modserve_plan_bundles(const char *const *bundle_hashes, int n, sh_modserve_plan *out, int *unknown)
{
    const ms_index *x = g_index;
    unsigned char *mark;
    int i, r, missing = 0;
    if (unknown) *unknown = 0;
    if (!out) return -1;
    memset(out, 0, sizeof *out);
    if (!x || n <= 0 || !bundle_hashes) { if (unknown && n > 0) *unknown = n; return 0; }
    mark = (unsigned char *)calloc((size_t)x->nfiles + 1, 1);
    if (!mark) return -1;
    for (i = 0; i < n; ++i) {
        int b = ms_bundle_by_hash(x, bundle_hashes[i], 1), k;
        if (b < 0) { missing++; continue; }
        for (k = x->bundles[b].first_file; k < x->bundles[b].first_file + x->bundles[b].file_count; ++k) {
            const ms_file *f = &x->files[k];
            int use = k;
            if (!f->served) {
                /* Another build of the same key is the path's static winner:
                 * the step registers the name, and the provider serves it the
                 * bytes of the build this map declares (ms_scope_compute). */
                int w = ms_find(x->slots, x->mask, f->request);
                if (w < 0 || strcmp(x->bundles[x->files[w].bundle].id, x->bundles[b].id)) continue;
                use = w;
            }
            f = &x->files[use];
            if (f->served && ms_plannable(x, f) && !f->is_sedef) mark[use] = 1;
        }
    }
    r = ms_plan_from(x, mark, 0, out);
    free(mark);
    if (unknown) *unknown = missing;
    return r;
}

LONG sh_modserve_row_revision(void)
{
    return InterlockedCompareExchange(&g_row_revision, 0, 0);
}

long sh_modserve_skeleton_revision(void) { return InterlockedCompareExchange(&g_skeleton_revision, 0, 0); }

void sh_modserve_palette_rebuilt(void)
{
    ++g_palette_pass;
}

/* The map validator uses the built palette. A launch can register a declaration without adding its row. */
int sh_modserve_map_rows_sync(const char *const *bundle_hashes, int n, const sh_modserve_palette_ops *ops,
                              sh_modserve_rows_sync *out)
{
    const ms_index *x;
    unsigned char *cand = NULL;
    int i, k, r = 0;
    sh_modserve_rows_sync res;
    memset(&res, 0, sizeof res);
    res.rows_before = res.rows_after = -1;
    if (out) *out = res;
    if (n <= 0 || !bundle_hashes) return 0;
    if (!ops || !ops->palette_ready || !ops->in_palette || !ops->rebuild) return -1;
    InterlockedIncrement(&g_readers);
    x = g_index;
    if (!x || !x->nfiles) goto done;
    cand = (unsigned char *)calloc((size_t)x->nfiles + 1, 1);
    if (!cand) { r = -1; goto done; }
    for (i = 0; i < n; ++i) {
        int b = ms_bundle_by_hash(x, bundle_hashes[i], 1);
        if (b < 0) continue;
        for (k = x->bundles[b].first_file; k < x->bundles[b].first_file + x->bundles[b].file_count; ++k) {
            const ms_file *f = &x->files[k];
            int use = k;
            if (!f->served) {
                int w = ms_find(x->slots, x->mask, f->request);
                if (w < 0 || strcmp(x->bundles[x->files[w].bundle].id, x->bundles[b].id)) continue;
                use = w;
            }
            f = &x->files[use];
            if (f->served && f->is_sedef && ms_plannable(x, f) && !cand[use]) { cand[use] = 1; res.rows++; }
        }
    }
    /* No palette yet: the first editor entry's build registers every row. */
    if (!res.rows || ops->palette_ready(ops->context) != 1) goto done;
    for (i = 0; i < x->nfiles; ++i) {
        if (!cand[i]) continue;
        ms_file *f = &x->files[i];
        if (f->reg_state < 0 || f->palette_checked == g_palette_pass) { cand[i] = 0; continue; }
        if (ops->in_palette(ops->context, f->pname) == 1) {
            f->palette_checked = g_palette_pass;
            cand[i] = 0;
            continue;
        }
        cand[i] = 2;
        res.missing++;
    }
    if (!res.missing) goto done;
    /* Once per call: the rebuild's editor pass registers the rows (and the
     * closure they need) before the builder runs. */
    res.rebuild = ops->rebuild(ops->context, &res.rows_before, &res.rows_after);
    r = 1;
    if (res.rebuild == 1)
        for (i = 0; i < x->nfiles; ++i) {
            if (cand[i] != 2) continue;
            if (x->files[i].reg_state == 1) {
                res.registered++;
                x->files[i].palette_checked = g_palette_pass;
            }
            if (ops->in_palette(ops->context, x->files[i].pname) == 1) res.admitted++;
        }
done:
    free(cand);
    InterlockedDecrement(&g_readers);
    if (out) *out = res;
    return r;
}

/* Steps for a plan; the plan holds its table until sh_modserve_plan_free. */
static sh_modserve_step *ms_steps_alloc(int n)
{
    sh_modserve_step *s = (sh_modserve_step *)calloc((size_t)(n > 0 ? n : 1), sizeof(sh_modserve_step));
    if (s) InterlockedIncrement(&g_plans_alive);
    return s;
}

void sh_modserve_plan_free(sh_modserve_plan *plan)
{
    if (!plan) return;
    if (plan->steps) InterlockedDecrement(&g_plans_alive);
    free(plan->steps);
    memset(plan, 0, sizeof *plan);
}

/* The bytes a file serves (HeapAlloc'd), composed or from disk. */
static unsigned char *ms_file_bytes(const ms_file *f, size_t *len)
{
    unsigned char *b;
    const unsigned char *body;
    size_t blen = 0;
    *len = 0;
    if ((body = ms_body_of(f, &blen)) != NULL) {
        b = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, blen ? blen : 1u);
        if (b) { memcpy(b, body, blen); *len = blen; }
        return b;
    }
    return ms_file_raw(f, len);
}

/* An editor preview may request the original model only for a bundle that explicitly supplied its bytes and
 * declared the matching resource requirement. The open map keeps its own settings. */
static int ms_owns_preview_model(const ms_index *x, const ms_file *web, const ms_file *model)
{
    const ms_bundle *owner = &x->bundles[web->bundle];
    int i;
    if (sh_modserve_scope_mode_get() != SH_MODSERVE_MODE_EDITOR || !owner->admitted || owner->req_lost_to ||
        !owner->req_off || !model->blob) return 0;
    for (i = 0; i < owner->req_ncvars; ++i)
        if (!_stricmp(owner->req_cvars[i].name, "g_useResourceBlackList") &&
            sh_map_cvar_same(owner->req_cvars[i].value, "0")) break;
    if (i == owner->req_ncvars) return 0;
    for (i = owner->first_file; i < owner->first_file + owner->file_count; ++i) {
        const ms_file *file = &x->files[i];
        if (ms_surface(file) && !file->withdrawn && file->blob && !strcmp(file->blob, model->blob) &&
            !strcmp(file->request, model->request)) return 1;
    }
    return 0;
}

/* Native animWeb parsing uses DeclFind without makeDefault. A strict load must resolve each model before
 * parsing the web. A non-strict check may also use the registry and archives for ordinary game models. */
static int ms_animweb_unresolved(const ms_index *x, const ms_file *f, const sh_modserve_engine_ops *ops,
                                 int strict, char **model)
{
    size_t len = 0;
    unsigned char *text = ms_file_bytes(f, &len);
    mc_lex l;
    mc_tok t;
    int found = 0;
    *model = NULL;
    if (!text) return 0;
    l.t = (const char *)text;
    l.len = len;
    l.pos = 0;
    while (!found && (t = mc_next(&l)).kind != MC_END) {
        /* modelInfos { "<md6>" "<alias>" ... } and models { "<md6>" ... } */
        int pairs;
        if (t.kind != MC_WORD) continue;
        if (t.n == 10 && !_strnicmp(t.p, "modelInfos", 10)) pairs = 1;
        else if (t.n == 6 && !_strnicmp(t.p, "models", 6)) pairs = 0;
        else continue;
        if (mc_next(&l).kind != MC_LB) continue;
        for (;;) {
            mc_tok m = mc_next(&l), v;
            char *name, *key;
            int p, engine, resolved = 0;
            if (m.kind == MC_RB || m.kind == MC_END || m.kind == MC_BAD) break;
            if (m.kind != MC_STR) continue;
            if (pairs) {
                v = mc_peek(&l);
                if (v.kind != MC_STR) continue;
                mc_next(&l);
            }
            if (m.n < 3 || !(name = sh_textn(m.p + 1, m.n - 2))) continue;
            ms_lower(name);
            key = sh_textf("md6def\x01%s", name);
            p = key ? ms_find(x->pslots, x->pmask, key) : -1;
            free(key);
            if (p >= 0 && x->files[p].served && !x->files[p].withdrawn && ms_scoped(x, p) >= 0) {
                const ms_file *provider = ms_serving_file(x, p);
                resolved = 1;
                /* Private models have their own plan step. A stock surface supplies bytes without
                 * publishing a source. An animWeb's native DeclFind may still miss that name. */
                if (ms_surface(provider) && ops->decl_found && ops->decl_found(ops->context, "md6Def", name) == 0) {
                    unsigned state = 0, lifetime = 0;
                    resolved = 0;
                    if (!ops->held || ops->held(ops->context, "md6Def", name, &state, &lifetime) == 0) {
                        int source = ops->source_registered(ops->context, "md6Def", name);
                        if (source == 0 && ops->register_file &&
                            ops->register_file(ops->context, "md6Def", name, provider->reg)) {
                            source = 1;
                            resolved = ops->decl_found(ops->context, "md6Def", name) == 1;
                        }
                        if (!resolved && source == 1 && ops->held && ops->find_supplied_model &&
                            ms_owns_preview_model(x, f, provider) &&
                            ops->held(ops->context, "md6Def", name, &state, &lifetime) == 0) {
                            resolved = ops->find_supplied_model(ops->context, name) == 1;
                            ms_log("animWeb '%s': scoped lookup of supplied md6Def '%s' %s",
                                   f->pname, name, resolved ? "resolved" : "missed");
                        }
                    }
                }
            } else {
                engine = ops->decl_found ? ops->decl_found(ops->context, "md6Def", name) : -1;
                if (engine == 1) resolved = 1;
                if (!resolved && (engine != 0 || !strict)) {
                    if (ops->source_registered(ops->context, "md6Def", name) != 0) resolved = 1;
                    else if (ops->stock_exists) {
                        char *request = sh_textf("generated/decls/md6def/%s.decl", name);
                        if (request && ops->stock_exists(ops->context, request) != 0) resolved = 1;
                        free(request);
                    }
                }
            }
            if (resolved) { free(name); continue; }
            *model = name;
            found = 1;
            break;
        }
    }
    HeapFree(GetProcessHeap(), 0, text);
    return found;
}

int sh_modserve_animweb_check(const char *request, const sh_modserve_engine_ops *ops, char **model)
{
    const ms_index *x = NULL;
    const ms_file *f;
    if (!model) return -1;
    *model = NULL;
    if (!ops || !ops->source_registered) return -1;
    f = ms_lookup_file(&x, request);
    if (!f || !f->is_decl || !f->ptype || _stricmp(f->ptype, "animWeb")) return -1;
    return ms_animweb_unresolved(x, f, ops, 1, model);
}

static void ms_refuse_file(ms_index *x, ms_file *f)
{
    AcquireSRWLockExclusive(&g_build_lock);
    AcquireSRWLockShared(&g_scope_lock);
    f->refused_body = ms_original_body(f, &f->refused_len);
    if (!f->refused) x->refusals++;
    f->refused = 1;
    if (ms_update_refusals(x)) {
        (void)ms_scope_compute(x, 1);
        InterlockedIncrement(&g_refusal_version);
    }
    ReleaseSRWLockShared(&g_scope_lock);
    ReleaseSRWLockExclusive(&g_build_lock);
}

/* Prefer the directly affected entity's name over the model or animation file in the player notice. */
static int ms_refusal_notice(const ms_index *x, const ms_file *f)
{
    const ms_file *entity = NULL;
    const char *leaf;
    char *title;
    int i, k, cause = (int)(f - x->files) + 1, direct = 0;
    for (i = 0; i < x->nfiles && !direct; ++i) {
        const ms_file *g = &x->files[i];
        if (g->refusal_cause != cause || g->stock_fallback == 1 || !ms_is_type(g->ptype, "entityDef") ||
            !g->pname || (!g->served && g->alt_of < 0) || g->edit) continue;
        if (!entity) entity = g;
        if (g == f) { entity = g; break; }
        for (k = 0; k < g->need_count; ++k) {
            int p = x->needs[g->need_first + k].file;
            if (p >= 0 && ms_refusal_provider(x, g, p) == cause - 1) { entity = g; direct = 1; break; }
        }
    }
    if (!entity) return 0;
    leaf = strrchr(entity->pname, '/');
    leaf = leaf ? leaf + 1 : entity->pname;
    title = sh_textn(leaf, strlen(leaf));
    if (!title) return 0;
    for (i = 0; title[i]; ++i) {
        if (title[i] == '_') title[i] = ' ';
        else if (!i || title[i - 1] == ' ') title[i] = (char)toupper((unsigned char)title[i]);
    }
    ms_console("%s in %s could not load. Fix %s in %s and press Refresh.", title,
               ms_label(&x->bundles[entity->bundle]), f->path ? f->path : f->request, ms_label(&x->bundles[f->bundle]));
    free(title);
    return 1;
}

int sh_modserve_withdraw(const char *request, const char *type, const char *name, const char *why)
{
    const ms_index *x = NULL;
    ms_file *f = (ms_file *)ms_lookup_file(&x, request);
    const char *bundle;
    if (!f) return 0;
    bundle = x->bundles[f->bundle].id;
    ms_refuse_file((ms_index *)x, f);
    ms_log("withdrawn: %s '%s' (%s): %s", type ? type : "?", name ? name : request, bundle, why ? why : "");
    if (!ms_refusal_notice(x, f)) ms_console("%s: %s was not loaded: %s. Fix the file and press Refresh in the Mods tab.",
               ms_label(&x->bundles[f->bundle]), f->path ? f->path : f->request, why ? why : "the game could not use it");
    return (int)f->withdrawn;
}

int sh_modserve_error_names_decl(const char *text, const char *type, const char *name)
{
    char *hay, *needle;
    size_t i;
    int named;
    if (!text || !type || !name || !text[0]) return 0;
    needle = sh_textf("decls/%s/%s.decl", type, name);
    hay = _strdup(text);
    if (!needle || !hay) { free(needle); free(hay); return 0; }
    for (i = 0; needle[i]; ++i) needle[i] = needle[i] == '\\' ? '/' : (char)ms_fold(needle[i]);
    for (i = 0; hay[i]; ++i) hay[i] = hay[i] == '\\' ? '/' : (char)ms_fold(hay[i]);
    named = strstr(hay, needle) != NULL;
    free(needle);
    free(hay);
    return named;
}

/* ------------------------------------------------------------------ resource watermark */

#define MS_RL_NAME    0x10
#define MS_RL_NEXT    0x18
#define MS_RL_ENTRIES 0x20
#define MS_RL_COUNT   0x28
#define MS_RL_TYPE    0x08
#define MS_RES_LEVEL  0x28
#define MS_RES_NAME   0x08
#define MS_RES_LIST   0x10
#define MS_RES_STATE  0x2c
#define MS_RES_FAILED  0x01   /* +0x2c bit 0: the load failed */
#define MS_RES_DEFAULT 0x04   /* +0x2c bit 2: the engine made a default (a failed read, GenericLoad) */
#define MS_RL_MAX_LISTS   4096
#define MS_RL_MAX_ENTRIES (1 << 22)

/* Visit every resource: fn(context, list, resource). 1 when the walk completed. */
typedef void (*ms_res_fn)(void *context, const unsigned char *list, unsigned char *res);
/* The engine's resource lock: list add, remove and find run
 * under one CRITICAL_SECTION, and list add swap-removes and grows the entry
 * array, so a walk takes it. `g_res_lock` is the address of the static struct
 * whose first qword is the CRITICAL_SECTION pointer (VK RVA 0x5D79238, GL
 * 0x467E8B8 on 13954591); the section is recursive on one thread. */
static void *volatile g_res_lock;

void sh_modserve_set_resource_lock(void *lock) { InterlockedExchangePointer((PVOID volatile *)&g_res_lock, lock); }

static CRITICAL_SECTION *ms_res_lock(void)
{
    void *lk = InterlockedCompareExchangePointer((PVOID volatile *)&g_res_lock, NULL, NULL);
    CRITICAL_SECTION *cs = NULL;
    if (!lk) return NULL;
    __try { cs = *(CRITICAL_SECTION *const *)lk; } __except (EXCEPTION_EXECUTE_HANDLER) { cs = NULL; }
    return cs;
}

typedef int (*ms_list_fn)(void *context, const unsigned char *list, unsigned char *const *entries, size_t count);

static int ms_list_walk(const void *head_slot, ms_list_fn fn, void *context, unsigned *lists)
{
    int ok = 0;
    unsigned nl = 0;
    CRITICAL_SECTION *cs;
    if (lists) *lists = 0;
    if (!head_slot) return 0;
    cs = ms_res_lock();
    if (cs) EnterCriticalSection(cs);
    __try {
        const unsigned char *l = *(const unsigned char *const *)head_slot;
        size_t total = 0;
        for (; l && nl < MS_RL_MAX_LISTS; l = *(const unsigned char *const *)(l + MS_RL_NEXT), nl++) {
            unsigned char *const *entries = *(unsigned char *const *const *)(l + MS_RL_ENTRIES);
            int count = *(const int *)(l + MS_RL_COUNT);
            if (count < 0 || count > MS_RL_MAX_ENTRIES || (count && !entries)) break;
            total += (size_t)count;
            if (total > MS_RL_MAX_ENTRIES) break;
            if (!fn(context, l, entries, (size_t)count)) break;
        }
        ok = !l;
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    if (cs) LeaveCriticalSection(cs);
    if (lists) *lists = nl;
    return ok;
}

typedef struct ms_res_visit {
    ms_res_fn fn;
    void *context;
    sh_modserve_list_filter include;
    void *filter_context;
    unsigned name_offset;
} ms_res_visit;

static int ms_visit_entries(void *context, const unsigned char *list, unsigned char *const *entries, size_t n)
{
    const ms_res_visit *v = context;
    if (v->include && !v->include(*(const char *const *)(list + v->name_offset), v->filter_context)) return 1;
    for (size_t i = 0; i < n; ++i) if (entries[i]) v->fn(v->context, list, entries[i]);
    return 1;
}

static int ms_res_walk_filtered(const void *head_slot, ms_res_fn fn, void *context, unsigned *lists,
                                sh_modserve_list_filter include, void *filter_context, unsigned name_offset)
{
    ms_res_visit visit = { fn, context, include, filter_context, name_offset };
    return ms_list_walk(head_slot, ms_visit_entries, &visit, lists);
}

static int ms_res_walk(const void *head_slot, ms_res_fn fn, void *context, unsigned *lists)
{
    return ms_res_walk_filtered(head_slot, fn, context, lists, NULL, NULL, MS_RL_NAME);
}

#define MS_KEPT_MAX  (1u << 20)
#define MS_PAIRS_MAX (1u << 20)
typedef struct ms_aset { uintptr_t *slot; size_t cap, n; } ms_aset;
typedef struct ms_pair { uintptr_t parent, child; } ms_pair;
static ms_aset g_kept;
static ms_pair *g_pairs;
static size_t g_pairs_cap, g_pairs_n;
static int g_attrib_full;
static unsigned g_attrib_raised_at_load;

static size_t ms_aset_at(const uintptr_t *slot, size_t cap, uintptr_t key)
{
    size_t i = (size_t)((key >> 4) * 0x9E3779B97F4A7C15ull) & (cap - 1);
    while (slot[i] && slot[i] != key) i = (i + 1) & (cap - 1);
    return i;
}

static int ms_aset_has(const ms_aset *s, uintptr_t key)
{
    return key && s->cap && s->slot[ms_aset_at(s->slot, s->cap, key)] == key;
}

/* 1 added, 0 already there, -1 the bound or memory refused it. */
static int ms_aset_add(ms_aset *s, uintptr_t key, size_t max)
{
    size_t i;
    if (!key) return 0;
    if ((s->n + 1) * 2 > s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 4096, j;
        uintptr_t *slot;
        if (s->n >= max) return ms_aset_has(s, key) ? 0 : -1;
        slot = (uintptr_t *)calloc(cap, sizeof *slot);
        if (!slot) return ms_aset_has(s, key) ? 0 : -1;
        for (j = 0; j < s->cap; ++j)
            if (s->slot[j]) slot[ms_aset_at(slot, cap, s->slot[j])] = s->slot[j];
        free(s->slot);
        s->slot = slot;
        s->cap = cap;
    }
    i = ms_aset_at(s->slot, s->cap, key);
    if (s->slot[i]) return 0;
    s->slot[i] = key;
    s->n++;
    return 1;
}

static void ms_aset_free(ms_aset *s)
{
    free(s->slot);
    memset(s, 0, sizeof *s);
}

/* Resources whose last load ran with a map heap selected (sh_modserve_attrib_enter with heap != 0): what the
 * load allocated with the current heap (an MD6 skeleton's joints, VK 0x1416d0770 at +0x40) belongs to that
 * heap, which the next map load releases whatever the resource's level. No keep raises one; the purge and the
 * next load recreate it whole. A load in process heap 0 clears the mark. */
static ms_aset g_mapheap;
static unsigned g_left_n;
static char g_left_first[300];

/* Linear-probing delete: shift the run back over the hole. */
static void ms_aset_del(ms_aset *s, uintptr_t key)
{
    size_t i, j, k;
    if (!key || !s->cap) return;
    i = ms_aset_at(s->slot, s->cap, key);
    if (s->slot[i] != key) return;
    s->slot[i] = 0;
    s->n--;
    for (j = (i + 1) & (s->cap - 1); s->slot[j]; j = (j + 1) & (s->cap - 1)) {
        k = (size_t)((s->slot[j] >> 4) * 0x9E3779B97F4A7C15ull) & (s->cap - 1);
        if ((j > i && (k <= i || k > j)) || (j < i && (k <= i && k > j))) {
            s->slot[i] = s->slot[j];
            s->slot[j] = 0;
            i = j;
        }
    }
}

/* Both renderers destroy and rebuild decal atlas entries when resetting the atlas. */
static int ms_atlas_entry(const void *resource)
{
    const unsigned char *res = (const unsigned char *)resource;
    const unsigned char *list = *(const unsigned char *const *)(res + MS_RES_LIST);
    const char *type = list ? *(const char *const *)(list + MS_RL_TYPE) : NULL;
    return type && !strcmp(type, "decalatlas");
}

int sh_modserve_keepable(const void *resource)
{
    const unsigned char *res = (const unsigned char *)resource;
    const char *name;
    size_t at;
    if (!res || ms_atlas_entry(res)) return 0;
    if (!ms_aset_has(&g_mapheap, (uintptr_t)res)) return 1;
    g_left_n++;
    name = *(const char *const *)(res + MS_RES_NAME);
    at = strlen(g_left_first);
    if (name && at + strlen(name) + 3 < sizeof g_left_first)
        _snprintf_s(g_left_first + at, sizeof g_left_first - at, _TRUNCATE, "%s%s", at ? ", " : "", name);
    return 0;
}

static void ms_mark_kept(const void *resource)
{
    if (ms_aset_add(&g_kept, (uintptr_t)resource, MS_KEPT_MAX) < 0) g_attrib_full = 1;
}

/* Every write that keeps a resource for the session goes through here. */
int sh_modserve_keep(void *resource)
{
    unsigned char *res = (unsigned char *)resource;
    if (!res) return 0;
    if (*(unsigned *)(res + MS_RES_LEVEL) == 4) {
        if (ms_atlas_entry(res)) return 0;
    } else {
        if (!sh_modserve_keepable(res)) return 0;
        *(unsigned *)(res + MS_RES_LEVEL) = 4;
    }
    ms_mark_kept(res);
    return 1;
}

unsigned sh_modserve_left_to_map(char *names, size_t cap)
{
    unsigned n = g_left_n;
    if (names && cap) strncpy_s(names, cap, g_left_first, _TRUNCATE);
    g_left_n = 0;
    g_left_first[0] = 0;
    return n;
}

typedef struct ms_mark_list { const unsigned char *list; size_t at, count; } ms_mark_list;
typedef struct ms_mark {
    ms_mark_list *lists;
    size_t count, capacity, used;
    ms_aset members;
} ms_mark;

static int ms_snapshot_list(void *context, const unsigned char *list, unsigned char *const *entries, size_t count)
{
    sh_modserve_watermark *w = context;
    ms_mark *m = w->snapshot;
    if (!count) return 1;
    if (m->count == m->capacity) {
        size_t cap = m->capacity ? m->capacity * 2 : 32;
        ms_mark_list *p = realloc(m->lists, cap * sizeof *p);
        if (!p) return 0;
        m->lists = p;
        m->capacity = cap;
    }
    if (m->used + count > w->capacity) {
        size_t cap = w->capacity * 2;
        if (cap < m->used + count) cap = m->used + count;
        uintptr_t *p = realloc(w->res, cap * sizeof *p);
        if (!p) return 0;
        w->res = p;
        w->capacity = cap;
    }
    m->lists[m->count++] = (ms_mark_list){ list, m->used, count };
    memcpy(w->res + m->used, entries, count * sizeof *entries);
    m->used += count;
    for (size_t i = 0; i < count; ++i) w->n += entries[i] != NULL;
    return 1;
}

int sh_modserve_watermark_take(const void *head_slot, sh_modserve_watermark *w)
{
    if (!w) return 0;
    memset(w, 0, sizeof *w);
    w->snapshot = calloc(1, sizeof *w->snapshot);
    w->ok = w->snapshot && ms_list_walk(head_slot, ms_snapshot_list, w, NULL);
    return w->ok;
}

typedef struct ms_raise_cls { const unsigned char *list; unsigned n; } ms_raise_cls;
typedef struct ms_raise { const sh_modserve_watermark *w; sh_modserve_raised *out; ms_raise_cls cls[64]; int ncls; size_t next; } ms_raise;
static void ms_raise_one(ms_raise *r, const unsigned char *list, unsigned char *res)
{
    int c;
    if (sh_modserve_watermark_has(r->w, res)) return;
    r->out->created++;
    if (*(unsigned *)(res + MS_RES_LEVEL) == 4) sh_modserve_kept_add(res);
    if (*(unsigned *)(res + MS_RES_LEVEL) != 1 || !sh_modserve_keep(res)) return;
    r->out->raised++;
    for (c = 0; c < r->ncls && r->cls[c].list != list; ++c) {}
    if (c == r->ncls && r->ncls < 64) { r->cls[c].list = list; r->cls[c].n = 0; r->ncls++; }
    if (c < r->ncls) r->cls[c].n++;
}

/* Unchanged slots prove the resource already existed. A changed slot still checks every list's original membership. */
static int ms_raise_list(void *context, const unsigned char *list, unsigned char *const *entries, size_t count)
{
    ms_raise *r = context;
    const ms_mark *m = r->w->snapshot;
    const uintptr_t *before = NULL;
    size_t common = 0, at = r->next;
    if (!count) return 1;
    if (at >= m->count || m->lists[at].list != list)
        for (at = 0; at < m->count && m->lists[at].list != list; ++at) {}
    if (at < m->count) {
        const ms_mark_list *old = &m->lists[at];
        r->next = at + 1;
        before = r->w->res + old->at;
        common = old->count < count ? old->count : count;
        if (memcmp(entries, before, common * sizeof *entries))
            for (size_t i = 0; i < common; ++i)
                if (entries[i] && (uintptr_t)entries[i] != before[i]) ms_raise_one(r, list, entries[i]);
    }
    for (size_t i = common; i < count; ++i) if (entries[i]) ms_raise_one(r, list, entries[i]);
    return 1;
}

int sh_modserve_watermark_raise(const void *head_slot, const sh_modserve_watermark *w, sh_modserve_raised *out)
{
    ms_raise r;
    sh_modserve_raised local;
    int ok, i, j;
    size_t at = 0;
    if (!out) out = &local;
    memset(out, 0, sizeof *out);
    if (!w || !w->ok) return 0;
    memset(&r, 0, sizeof r);
    r.w = w;
    r.out = out;
    ok = ms_list_walk(head_slot, ms_raise_list, &r, &out->lists);
    /* The classes, largest first, for the log. */
    for (i = 0; i < r.ncls; ++i)
        for (j = i + 1; j < r.ncls; ++j)
            if (r.cls[j].n > r.cls[i].n) { ms_raise_cls t = r.cls[i]; r.cls[i] = r.cls[j]; r.cls[j] = t; }
    for (i = 0; i < r.ncls && at + 40 < sizeof out->summary; ++i) {
        char name[32] = "?";
        int w2;
        __try {
            const char *s = *(const char *const *)(r.cls[i].list + MS_RL_NAME);
            if (s) { strncpy_s(name, sizeof name, s, _TRUNCATE); }
        } __except (EXCEPTION_EXECUTE_HANDLER) { strcpy_s(name, sizeof name, "?"); }
        w2 = _snprintf_s(out->summary + at, sizeof out->summary - at, _TRUNCATE, "%s%s %u", i ? ", " : "", name, r.cls[i].n);
        if (w2 < 0) break;
        at += (size_t)w2;
    }
    return ok;
}

/* Every resource the engine's lists hold: fn(context, list class, resource, name). Collected under the lock;
 * the callback (a reload, a re-parse) runs after it is released, since GenericLoad under the lock is unverified. */
typedef struct ms_res_item { const char *list; void *res; const char *name; } ms_res_item;
typedef struct ms_res_items { ms_res_item *v; size_t n, cap; int oom; } ms_res_items;
static void ms_each_res_one(void *context, const unsigned char *list, unsigned char *res)
{
    ms_res_items *c = (ms_res_items *)context;
    const char *ln = *(const char *const *)(list + MS_RL_NAME), *rn = *(const char *const *)(res + 8);
    if (!rn || c->oom) return;
    if (c->n == c->cap) {
        size_t cap = c->cap ? c->cap * 2 : 1024;
        ms_res_item *v = (ms_res_item *)realloc(c->v, cap * sizeof *v);
        if (!v) { c->oom = 1; return; }
        c->v = v;
        c->cap = cap;
    }
    c->v[c->n].list = ln;
    c->v[c->n].res = res;
    c->v[c->n].name = rn;
    c->n++;
}

int sh_modserve_resource_each(const void *head_slot, sh_modserve_list_filter include, sh_modserve_resource_fn fn, void *context)
{
    ms_res_items c;
    size_t i;
    int ok;
    if (!fn) return 0;
    memset(&c, 0, sizeof c);
    ok = ms_res_walk_filtered(head_slot, ms_each_res_one, &c, NULL, include, context, MS_RL_NAME) && !c.oom;
    __try {
        for (i = 0; i < c.n; ++i) fn(context, c.v[i].list, c.v[i].res, c.v[i].name);
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    free(c.v);
    return ok;
}

int sh_modserve_watermark_has(const sh_modserve_watermark *w, const void *resource)
{
    uintptr_t key = (uintptr_t)resource;
    if (!key || !w || !w->ok || !w->n) return 0;
    ms_mark *m = w->snapshot;
    if (!m->members.cap) {
        size_t cap = 2;
        while (cap < w->n * 2) cap *= 2;
        uintptr_t *p = calloc(cap, sizeof *p);
        if (!p) {
            for (size_t i = 0; i < m->used; ++i) if (w->res[i] == key) return 1;
            return 0;
        }
        for (size_t i = 0; i < m->used; ++i)
            if (w->res[i]) p[ms_aset_at(p, cap, w->res[i])] = w->res[i];
        m->members.slot = p;
        m->members.cap = cap;
    }
    return ms_aset_has(&m->members, key);
}

void sh_modserve_watermark_free(sh_modserve_watermark *w)
{
    if (!w) return;
    if (w->snapshot) {
        ms_aset_free(&w->snapshot->members);
        free(w->snapshot->lists);
        free(w->snapshot);
    }
    free(w->res);
    memset(w, 0, sizeof *w);
}

/* What a kept pass looks up (sh_modserve_lookups_*). An open-addressing set
 * of resource addresses, filled by the engine side's ResourceLookup detour
 * while a pass is open and emptied when it closes. */
#define MS_LOOKUPS_MAX (1u << 20)
static uintptr_t *g_lookups;
static size_t g_lookups_cap, g_lookups_n;
static int g_lookups_open, g_lookups_full;

static size_t ms_lookup_slot(const uintptr_t *set, size_t cap, uintptr_t key)
{
    size_t i = (size_t)((key >> 4) * 0x9E3779B97F4A7C15ull) & (cap - 1);
    while (set[i] && set[i] != key) i = (i + 1) & (cap - 1);
    return i;
}

static int ms_lookups_grow(void)
{
    size_t cap = g_lookups_cap ? g_lookups_cap * 2 : 4096, i;
    uintptr_t *set;
    if (cap > MS_LOOKUPS_MAX * 2) return 0;
    set = (uintptr_t *)calloc(cap, sizeof *set);
    if (!set) return 0;
    for (i = 0; i < g_lookups_cap; ++i)
        if (g_lookups[i]) set[ms_lookup_slot(set, cap, g_lookups[i])] = g_lookups[i];
    free(g_lookups);
    g_lookups = set;
    g_lookups_cap = cap;
    return 1;
}

void sh_modserve_lookups_open(void)
{
    if (g_lookups && g_lookups_cap) memset(g_lookups, 0, g_lookups_cap * sizeof *g_lookups);
    g_lookups_n = 0;
    g_lookups_full = 0;
    g_lookups_open = 1;
}

int sh_modserve_lookups_recording(void)
{
    return g_lookups_open;
}

void sh_modserve_lookups_note(const void *resource)
{
    uintptr_t key = (uintptr_t)resource;
    size_t i;
    if (!g_lookups_open || !key || g_lookups_full) return;
    if ((g_lookups_n + 1) * 2 > g_lookups_cap && !ms_lookups_grow()) { g_lookups_full = 1; return; }
    i = ms_lookup_slot(g_lookups, g_lookups_cap, key);
    if (g_lookups[i]) return;
    g_lookups[i] = key;
    g_lookups_n++;
}

typedef struct ms_lookups_raise { sh_modserve_lookups *out; } ms_lookups_raise;
static void ms_lookups_raise_one(void *context, const unsigned char *list, unsigned char *res)
{
    sh_modserve_lookups *out = ((ms_lookups_raise *)context)->out;
    const char *name;
    size_t at;
    (void)list;
    if (g_lookups[ms_lookup_slot(g_lookups, g_lookups_cap, (uintptr_t)res)] != (uintptr_t)res) return;
    out->live++;
    if (*(unsigned *)(res + MS_RES_LEVEL) != 1 || !sh_modserve_keep(res)) return;
    out->raised++;
    name = *(const char *const *)(res + MS_RES_NAME);
    at = strlen(out->first);
    if (name && at + strlen(name) + 3 < sizeof out->first)
        _snprintf_s(out->first + at, sizeof out->first - at, _TRUNCATE, "%s%s", at ? ", " : "", name);
}

/* Close the pass: every resource it looked up that the lists still hold at
 * level 1 is raised to 4, under the resource lock as the watermark raise
 * does. The set is emptied whether or not the walk completes. */
int sh_modserve_lookups_close(const void *head_slot, sh_modserve_lookups *out)
{
    sh_modserve_lookups local;
    ms_lookups_raise r;
    int ok = 1;
    if (!out) out = &local;
    memset(out, 0, sizeof *out);
    if (!g_lookups_open) return 0;
    g_lookups_open = 0;
    out->looked_up = (unsigned)g_lookups_n;
    out->overflow = g_lookups_full;
    if (g_lookups_n) {
        r.out = out;
        ok = ms_res_walk(head_slot, ms_lookups_raise_one, &r, &out->lists);
        memset(g_lookups, 0, g_lookups_cap * sizeof *g_lookups);
    }
    g_lookups_n = 0;
    g_lookups_full = 0;
    return ok;
}

/* What the engine looks up on behalf of a kept object (sh_modserve_attrib_*).
 * Two open-addressing tables owned by the main thread: the kept set, by
 * address, and the recorded (parent, child) pairs. */

static size_t ms_pair_at(const ms_pair *t, size_t cap, uintptr_t parent, uintptr_t child)
{
    size_t i = (size_t)(((parent >> 4) * 0x9E3779B97F4A7C15ull) ^ ((child >> 4) * 0xC2B2AE3D27D4EB4Full)) & (cap - 1);
    while (t[i].parent && (t[i].parent != parent || t[i].child != child)) i = (i + 1) & (cap - 1);
    return i;
}

/* 1 added, 0 already there, -1 the bound or memory refused it. */
static int ms_pair_add(uintptr_t parent, uintptr_t child)
{
    size_t i;
    if ((g_pairs_n + 1) * 2 > g_pairs_cap) {
        size_t cap = g_pairs_cap ? g_pairs_cap * 2 : 8192, j;
        ms_pair *t;
        if (g_pairs_n >= MS_PAIRS_MAX) return -1;
        t = (ms_pair *)calloc(cap, sizeof *t);
        if (!t) return -1;
        for (j = 0; j < g_pairs_cap; ++j)
            if (g_pairs[j].parent) t[ms_pair_at(t, cap, g_pairs[j].parent, g_pairs[j].child)] = g_pairs[j];
        free(g_pairs);
        g_pairs = t;
        g_pairs_cap = cap;
    }
    i = ms_pair_at(g_pairs, g_pairs_cap, parent, child);
    if (g_pairs[i].parent) return 0;
    g_pairs[i].parent = parent;
    g_pairs[i].child = child;
    g_pairs_n++;
    return 1;
}

void sh_modserve_kept_add(const void *resource)
{
    if (resource && !ms_atlas_entry(resource)) ms_mark_kept(resource);
}

int sh_modserve_kept_has(const void *resource)
{
    return ms_aset_has(&g_kept, (uintptr_t)resource);
}

int sh_modserve_kept_load_moves(const void *resource, int heap)
{
    const unsigned char *r = (const unsigned char *)resource;
    if (!r || heap <= 0 || !ms_aset_has(&g_kept, (uintptr_t)r)) return 0;
    return *(const unsigned *)(r + MS_RES_LEVEL) == 4;
}

int sh_modserve_attrib_note(const void *parent, const void *child)
{
    uintptr_t p = (uintptr_t)parent, c = (uintptr_t)child;
    if (!p || !c || p == c || ms_atlas_entry(parent) || ms_atlas_entry(child)) return 0;
    if (!g_attrib_full && ms_pair_add(p, c) < 0) g_attrib_full = 1;
    if (!ms_aset_has(&g_kept, p)) return 0;
    ms_mark_kept(child);
    return ms_aset_has(&g_kept, c);
}

int sh_modserve_attrib_keep(void *resource)
{
    unsigned char *r = (unsigned char *)resource;
    int raised = 0;
    if (!r || !ms_aset_has(&g_kept, (uintptr_t)r)) return 0;
    __try {
        if (*(unsigned *)(r + MS_RES_LEVEL) == 1) raised = sh_modserve_keep(r);
    } __except (EXCEPTION_EXECUTE_HANDLER) { raised = 0; }
    g_attrib_raised_at_load += (unsigned)raised;
    return raised;
}

static void *g_nest[SH_MODSERVE_NEST_MAX];
static int g_nest_depth;

int sh_modserve_attrib_enter(void *resource, int heap, int *kept)
{
    int depth = g_nest_depth, k = 0;
    if (heap > 0) { if (ms_aset_add(&g_mapheap, (uintptr_t)resource, MS_KEPT_MAX) < 0) g_attrib_full = 1; }
    else if (heap == 0) ms_aset_del(&g_mapheap, (uintptr_t)resource);
    if (depth > 0 && depth <= SH_MODSERVE_NEST_MAX) k = sh_modserve_attrib_note(g_nest[depth - 1], resource);
    if (depth < SH_MODSERVE_NEST_MAX) g_nest[depth] = resource;
    g_nest_depth = depth + 1;
    if (kept) *kept = k;
    return depth;
}

void sh_modserve_attrib_leave(int depth)
{
    g_nest_depth = depth < 0 ? 0 : depth;
}

int sh_modserve_attrib_depth(void)
{
    return g_nest_depth;
}

void sh_modserve_attrib_found(void *resource)
{
    int depth = g_nest_depth;
    if (resource && depth > 0 && depth <= SH_MODSERVE_NEST_MAX && sh_modserve_attrib_note(g_nest[depth - 1], resource))
        (void)sh_modserve_attrib_keep(resource);
}

void sh_modserve_attrib_reset(void)
{
    g_nest_depth = 0;
    ms_aset_free(&g_kept);
    ms_aset_free(&g_mapheap);
    g_left_n = 0;
    g_left_first[0] = 0;
    free(g_pairs);
    g_pairs = NULL;
    g_pairs_cap = g_pairs_n = 0;
    g_attrib_full = 0;
    g_attrib_raised_at_load = 0;
}

/* ------------------------------------------------------------------ request names */

/* The salt of the first mods/<salt>/ segment of `request`, or 0. */
static int ms_request_salt(const char *request, char salt[SH_MODSERVE_HASH_HEX + 1])
{
    const char *p;
    for (p = request; p && *p; p++) {
        const char *seg, *end;
        if ((p != request && p[-1] != '/') || _strnicmp(p, "mods/", 5)) continue;
        seg = p + 5;
        end = strchr(seg, '/');
        if (!end || !end[1] || !sh_salt_valid(seg, (size_t)(end - seg))) continue;
        memcpy(salt, seg, (size_t)(end - seg));
        salt[end - seg] = 0;
        ms_lower(salt);
        return 1;
    }
    return 0;
}

int sh_modserve_standin_name(const char *name)
{
    static const char dir[] = SH_MODSERVE_STANDIN_DIR;
    const size_t dn = sizeof dir - 1;
    const char *p;
    for (p = name; p && *p; p++) {
        if ((p == name || p[-1] == '/' || p[-1] == '\\') && !_strnicmp(p, dir, dn) && (p[dn] == '/' || p[dn] == '\\'))
            return 1;
    }
    return 0;
}

static int ms_pair_parent_cmp(const void *a, const void *b)
{
    uintptr_t x = ((const ms_pair *)a)->parent, y = ((const ms_pair *)b)->parent;
    return x < y ? -1 : x > y;
}

typedef struct ms_attrib_walk {
    ms_aset tracked;
    unsigned char *state;          /* per slot: absent, live, or live at level 4 */
    sh_modserve_attrib *out;
} ms_attrib_walk;

static unsigned ms_attrib_state(const ms_attrib_walk *w, uintptr_t address)
{
    if (!address || !w->tracked.cap) return 0;
    size_t at = ms_aset_at(w->tracked.slot, w->tracked.cap, address);
    return w->tracked.slot[at] ? w->state[at] : 0;
}

static void ms_attrib_live_one(void *context, const unsigned char *list, unsigned char *res)
{
    ms_attrib_walk *w = (ms_attrib_walk *)context;
    (void)list;
    if (!w->tracked.cap) return;
    size_t at = ms_aset_at(w->tracked.slot, w->tracked.cap, (uintptr_t)res);
    if (w->tracked.slot[at]) w->state[at] = *(const unsigned *)(res + MS_RES_LEVEL) == 4 ? 2 : 1;
}

static int ms_attrib_track(ms_attrib_walk *w, const ms_aset *from)
{
    for (size_t i = 0; i < from->cap; ++i)
        if (ms_aset_add(&w->tracked, from->slot[i], MS_RL_MAX_ENTRIES) < 0) return 0;
    return 1;
}

static int ms_attrib_prune(ms_aset *set, const ms_attrib_walk *w)
{
    size_t i = 0;
    ms_aset retained = {0};
    while (i < set->cap && (!set->slot[i] || ms_attrib_state(w, set->slot[i]))) ++i;
    if (i == set->cap) return 1;
    for (i = 0; i < set->cap; ++i) {
        if (ms_attrib_state(w, set->slot[i]) && ms_aset_add(&retained, set->slot[i], MS_KEPT_MAX) < 0) {
            ms_aset_free(&retained);
            return 0;
        }
    }
    ms_aset_free(set);
    *set = retained;
    return 1;
}

static void ms_attrib_raise_one(void *context, const unsigned char *list, unsigned char *res)
{
    sh_modserve_attrib *out = ((ms_attrib_walk *)context)->out;
    const char *name;
    size_t at;
    (void)list;
    if (*(unsigned *)(res + MS_RES_LEVEL) != 1 || !ms_aset_has(&g_kept, (uintptr_t)res) || !sh_modserve_keep(res)) return;
    out->raised++;
    name = *(const char *const *)(res + MS_RES_NAME);
    at = strlen(out->first);
    if (name && at + strlen(name) + 3 < sizeof out->first)
        _snprintf_s(out->first + at, sizeof out->first - at, _TRUNCATE, "%s%s", at ? ", " : "", name);
}

int sh_modserve_attrib_close(const void *head_slot, int forget, sh_modserve_attrib *out)
{
    sh_modserve_attrib local;
    ms_attrib_walk w;
    ms_pair *edges = NULL;
    uintptr_t *queue = NULL;
    size_t ne = 0, nq = 0, qcap = 0, i;
    int ok;
    if (!out) out = &local;
    memset(out, 0, sizeof *out);
    memset(&w, 0, sizeof w);
    w.out = out;
    out->pairs = (unsigned)g_pairs_n;
    out->raised_at_load = g_attrib_raised_at_load;
    out->overflow = g_attrib_full;
    g_attrib_raised_at_load = 0;
    /* Only recorded addresses can participate in the closure. Validate their membership on every pass. */
    ok = ms_attrib_track(&w, &g_kept) && ms_attrib_track(&w, &g_mapheap);
    for (i = 0; ok && i < g_pairs_cap; ++i) {
        if (!g_pairs[i].parent) continue;
        ok = ms_aset_add(&w.tracked, g_pairs[i].parent, MS_RL_MAX_ENTRIES) >= 0 &&
             ms_aset_add(&w.tracked, g_pairs[i].child, MS_RL_MAX_ENTRIES) >= 0;
    }
    if (!ok) goto done;
    w.state = calloc(w.tracked.cap ? w.tracked.cap : 1, sizeof *w.state);
    ok = w.state && ms_res_walk(head_slot, ms_attrib_live_one, &w, &out->lists);
    if (!ok) goto done;
    /* Only what a list still holds stays kept: an address the engine frees
     * and reuses must not inherit the keep. */
    ok = ms_attrib_prune(&g_kept, &w) && ms_attrib_prune(&g_mapheap, &w);
    if (!ok) goto done;
    /* Walk the live pairs from the kept parents. */
    if (g_pairs_n) {
        edges = (ms_pair *)malloc(g_pairs_n * sizeof *edges);
        if (!edges) { ok = 0; goto done; }
        for (i = 0; i < g_pairs_cap; ++i)
            if (g_pairs[i].parent && ms_attrib_state(&w, g_pairs[i].parent) && ms_attrib_state(&w, g_pairs[i].child))
                edges[ne++] = g_pairs[i];
        qsort(edges, ne, sizeof *edges, ms_pair_parent_cmp);
    }
    if (ne && g_kept.n) {
        qcap = (ne < g_kept.n ? ne : g_kept.n) + 64;
        queue = (uintptr_t *)malloc(qcap * sizeof *queue);
        if (!queue) { ok = 0; goto done; }
        if (ne < g_kept.n) {
            for (i = 0; i < ne; ++i)
                if ((!i || edges[i].parent != edges[i - 1].parent) && ms_aset_has(&g_kept, edges[i].parent))
                    queue[nq++] = edges[i].parent;
        } else {
            for (i = 0; i < g_kept.cap; ++i) if (g_kept.slot[i]) queue[nq++] = g_kept.slot[i];
        }
        while (nq) {
            uintptr_t parent = queue[--nq];
            size_t lo = 0, hi = ne;
            while (lo < hi) { size_t mid = (lo + hi) / 2; if (edges[mid].parent < parent) lo = mid + 1; else hi = mid; }
            for (; lo < ne && edges[lo].parent == parent; ++lo) {
                int added = ms_aset_add(&g_kept, edges[lo].child, MS_KEPT_MAX);
                if (added < 0) { out->overflow = 1; continue; }
                if (!added) continue;
                out->followed++;
                if (nq == qcap) {
                    uintptr_t *g = (uintptr_t *)realloc(queue, qcap * 2 * sizeof *queue);
                    if (!g) { ok = 0; goto done; }
                    queue = g;
                    qcap *= 2;
                }
                queue[nq++] = edges[lo].child;
            }
        }
    }
    ok = ms_res_walk(head_slot, ms_attrib_raise_one, &w, NULL);
    /* The pairs: all forgotten before a purge, else only those a later keep can still follow stay: a parent not
     * kept yet and not permanent (the engine's own level-4 objects are never raised). */
    free(g_pairs);
    g_pairs = NULL;
    g_pairs_cap = g_pairs_n = 0;
    g_attrib_full = 0;
    if (!forget)
        for (i = 0; i < ne; ++i) {
            if (ms_aset_has(&g_kept, edges[i].parent) || ms_attrib_state(&w, edges[i].parent) == 2) continue;
            if (ms_pair_add(edges[i].parent, edges[i].child) < 0) { g_attrib_full = 1; break; }
        }
done:
    out->kept = (unsigned)g_kept.n;
    free(edges);
    free(queue);
    ms_aset_free(&w.tracked);
    free(w.state);
    return ok;
}


/* What kept decls hold (sh_modserve_holds_raise): a (type, name) key, the type case-insensitive and the name
 * folded as the raw-name match folds it (case, '\' as '/', '-' as '_', as the engine's binary names spell
 * a source path's '-'; ms_sanitize). */
typedef struct ms_hold {
    const char *type, *name;
    int file;              /* the file that describes it for the open map, or -1 */
    int live;              /* that file serves its path in the open map's scope */
    int rank;
    uint32_t hash;
    int bucket, next;
} ms_hold;

static char ms_hold_fold(char c)
{
    if (c == '-') return '_';
    return ms_fold(c);
}

static int ms_hold_name_cmp(const char *s, const char *t)
{
    for (; *s && *t; ++s, ++t) {
        char x = ms_hold_fold(*s), y = ms_hold_fold(*t);
        if (x != y) return (unsigned char)x < (unsigned char)y ? -1 : 1;
    }
    return *s ? 1 : *t ? -1 : 0;
}

static int ms_hold_cmp(const void *pa, const void *pb)
{
    const ms_hold *a = (const ms_hold *)pa, *b = (const ms_hold *)pb;
    int c = _stricmp(a->type, b->type);
    return c ? c : ms_hold_name_cmp(a->name, b->name);
}

static uint32_t ms_hold_hash(const char *name)
{
    uint32_t hash = 0;
    for (; *name; ++name) hash = hash * 31u + (unsigned char)ms_hold_fold(*name);
    return hash ^ (hash >> 16);
}

/* Reuse the sorted rows as the bucket array. Equivalent spellings select the same provider as the sorted lookup. */
static void ms_hold_index(ms_hold *set, size_t n, int duplicates)
{
    for (size_t i = 0; i < n; ++i) set[i].bucket = 0;
    for (size_t i = 0; i < n;) {
        size_t end = i + 1;
        while (duplicates && end < n && !ms_hold_cmp(&set[i], &set[end])) ++end;
        ms_hold *h = end == i + 1 ? &set[i] : bsearch(&set[i], set, n, sizeof *set, ms_hold_cmp);
        h->hash = ms_hold_hash(h->name);
        int *bucket = &set[h->hash % n].bucket;
        h->next = *bucket;
        *bucket = (int)(h - set) + 1;
        i = end;
    }
}

/* Type/name order is fixed for an index. The active file for each name is picked on every walk. */
static int ms_prepare_holds(ms_index *x)
{
    ms_hold *needs;
    size_t count = 0;
    int rank = 0;
    if (x->nfiles) {
        x->hold_roots = (ms_hold *)ms_alloc(x, (size_t)x->nfiles * sizeof *x->hold_roots);
        if (!x->hold_roots) return 0;
    }
    for (int i = 0; i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        if (!f->is_decl || !f->served || ms_surface(f) || !f->ptype || !f->pname || !x->bundles[f->bundle].admitted) continue;
        ms_hold *root = &x->hold_roots[x->nhold_roots++];
        root->type = f->ptype;
        root->name = f->pname;
        root->file = i;
    }
    if (x->nhold_roots > 1) qsort(x->hold_roots, x->nhold_roots, sizeof *x->hold_roots, ms_hold_cmp);
    ms_hold_index(x->hold_roots, x->nhold_roots, 1);
    if (!x->nneeds) return 1;
    needs = (ms_hold *)malloc((size_t)x->nneeds * sizeof *needs);
    if (!needs) return 0;
    for (int i = 0; i < x->nneeds; ++i) {
        const ms_need *nd = &x->needs[i];
        if (!nd->type || !nd->name) continue;
        needs[count].type = nd->type;
        needs[count].name = nd->name;
        needs[count++].file = i;
    }
    qsort(needs, count, sizeof *needs, ms_hold_cmp);
    for (size_t i = 0; i < count; ++i) {
        if (i && ms_hold_cmp(&needs[i - 1], &needs[i])) ++rank;
        x->needs[needs[i].file].hold_rank = rank;
    }
    free(needs);
    return 1;
}

static int ms_hold_rank_cmp(const void *left, const void *right)
{
    return ((const ms_hold *)left)->rank - ((const ms_hold *)right)->rank;
}

typedef struct ms_holds_walk {
    const ms_hold *set; size_t n;
    const ms_hold *first, *end;
    uint64_t prefixes[4];
    const char *name;
    const int *providers;
    unsigned char *root;                  /* pass 1: per index file, held at level 4 */
    sh_modserve_holds *out;               /* pass 2: raised */
} ms_holds_walk;

static size_t ms_hold_type_bound(const ms_hold *set, size_t lo, size_t hi, const char *type, int after)
{
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = _stricmp(set[mid].type, type);
        if (c < 0 || (after && !c)) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static unsigned ms_hold_prefix(const char *name)
{
    unsigned key = 0;
    for (int i = 0; i < 4 && name[i]; ++i)
        key = key * 31u + (unsigned char)ms_hold_fold(name[i]);
    return key & 255u;
}

static int ms_holds_type(const char *type, void *context)
{
    ms_holds_walk *w = context;
    if (!w->n || !type) return 0;
    size_t first = ms_hold_type_bound(w->set, 0, w->n, type, 0);
    if (first == w->n || _stricmp(w->set[first].type, type)) return 0;
    w->first = w->set + first;
    w->end = w->set + ms_hold_type_bound(w->set, first, w->n, type, 1);
    memset(w->prefixes, 0, sizeof w->prefixes);
    for (const ms_hold *h = w->first; h < w->end; ++h) {
        unsigned k = ms_hold_prefix(h->name);
        w->prefixes[k >> 6] |= UINT64_C(1) << (k & 63);
    }
    return 1;
}

static const ms_hold *ms_holds_find(ms_holds_walk *w, const unsigned char *res)
{
    w->name = *(const char *const *)(res + MS_RES_NAME);
    if (!w->name) return NULL;
    unsigned k = ms_hold_prefix(w->name);
    if (!(w->prefixes[k >> 6] & (UINT64_C(1) << (k & 63)))) return NULL;
    uint32_t hash = ms_hold_hash(w->name);
    for (int next = w->set[hash % w->n].bucket; next; next = w->set[next - 1].next) {
        const ms_hold *h = &w->set[next - 1];
        if (h >= w->first && h < w->end && h->hash == hash && !ms_hold_name_cmp(w->name, h->name)) return h;
    }
    return NULL;
}

static void ms_holds_roots_one(void *context, const unsigned char *list, unsigned char *res)
{
    ms_holds_walk *w = (ms_holds_walk *)context;
    const ms_hold *h;
    if (*(const unsigned *)(res + MS_RES_LEVEL) != 4) return;
    (void)list;
    h = ms_holds_find(w, res);
    if (h) {
        w->root[w->providers[h - w->set]] = 1;
        sh_modserve_kept_add(res);
    }
}

static void ms_holds_raise_one(void *context, const unsigned char *list, unsigned char *res)
{
    ms_holds_walk *w = (ms_holds_walk *)context;
    const char *name;
    size_t at;
    (void)list;
    if (*(const unsigned *)(res + MS_RES_LEVEL) != 1 || !ms_holds_find(w, res) || !sh_modserve_keep(res)) return;
    w->out->raised++;
    name = *(const char *const *)(res + MS_RES_NAME);
    at = strlen(w->out->first);
    if (at + strlen(name) + 3 < sizeof w->out->first)
        _snprintf_s(w->out->first + at, sizeof w->out->first - at, _TRUNCATE, "%s%s", at ? ", " : "", name);
}

/* The closure of what level-4 decls of served bundles hold (the comment on
 * sh_modserve_holds_raise): `*set_out` the distinct (type, name) needs, sorted
 * by ms_hold_cmp, each with the index file that provides it (-1: none). */
static int ms_holds_closure(const ms_index *x, const void *head_slot, ms_hold **set_out, size_t *ns_out,
                            sh_modserve_holds *out, ms_holds_walk *verify)
{
    ms_holds_walk w;
    ms_hold *set = NULL;
    int *queue = NULL, nq = 0, qh = 0, i, k, ok = 0;
    int *providers = NULL;
    size_t ns = 0, cs = 0;
    *set_out = NULL;
    *ns_out = 0;
    memset(&w, 0, sizeof w);
    w.root = (unsigned char *)calloc((size_t)x->nfiles, 1);
    queue = (int *)malloc(sizeof *queue * (size_t)x->nfiles);
    if (!w.root || !queue) goto done;
    if (x->nhold_roots) {
        providers = (int *)malloc(x->nhold_roots * sizeof *providers);
        if (!providers) goto done;
        for (size_t j = 0; j < x->nhold_roots; ++j)
            providers[j] = (int)(ms_serving_file(x, x->hold_roots[j].file) - x->files);
    }
    w.providers = providers;
    w.set = x->hold_roots;
    w.n = x->nhold_roots;
    if (!ms_res_walk_filtered(head_slot, ms_holds_roots_one, &w, &out->lists, ms_holds_type, &w, MS_RL_TYPE)) goto done;
    if (verify) {
        verify->root = (unsigned char *)malloc((size_t)x->nfiles);
        if (verify->root) {
            memcpy(verify->root, w.root, (size_t)x->nfiles);
            verify->set = w.set;
            verify->n = w.n;
            verify->providers = providers;
            providers = NULL;
        }
    }
    for (i = 0; i < x->nfiles; ++i) if (w.root[i]) { queue[nq++] = i; out->roots++; }
    /* Their needs, closed through the files that provide them. */
    while (qh < nq) {
        const ms_file *f = &x->files[queue[qh++]];
        for (k = 0; k < f->need_count; ++k) {
            const ms_need *nd = &x->needs[f->need_first + k];
            if (!nd->type || !nd->name) continue;
            if (ns == cs) {
                size_t c = cs ? cs * 2 : 256;
                ms_hold *g = (ms_hold *)realloc(set, sizeof *set * c);
                if (!g) goto done;
                set = g;
                cs = c;
            }
            set[ns].type = nd->type;
            set[ns].name = nd->name;
            set[ns].rank = nd->hold_rank;
            set[ns].file = -1;
            set[ns].live = 0;
            if (nd->file >= 0 && nd->file < x->nfiles) {
                int s = ms_scoped(x, nd->file), p = s >= 0 ? s : nd->file;
                set[ns].file = p;
                set[ns].live = s >= 0;
                if (!w.root[p]) {
                    w.root[p] = 1;
                    queue[nq++] = p;
                }
            }
            ns++;
        }
    }
    if (ns > 1) qsort(set, ns, sizeof *set, ms_hold_rank_cmp);
    for (i = 0, k = 0; (size_t)i < ns; ++i)
        if (!k || set[k - 1].rank != set[i].rank) set[k++] = set[i];
    ns = (size_t)k;
    ms_hold_index(set, ns, 0);
    out->names = (unsigned)ns;
    *set_out = set;
    *ns_out = ns;
    set = NULL;
    ok = 1;
done:
    free(providers);
    free(set);
    free(queue);
    free(w.root);
    return ok;
}

/* Everything a level-4 decl of a served bundle holds, by name: the needs the builder recorded for its file and,
 * through every need another file of the index provides, that file's needs, at any depth. A decl the pass keeps
 * may predate its watermark, so the watermark alone cannot keep what it holds. Each named resource found at
 * level 1 is raised to 4; one not held yet is raised by the first pass after it is created. */
static int ms_raise_names(const void *head_slot, const ms_hold *set, size_t ns, sh_modserve_holds *out)
{
    ms_holds_walk w = {0};
    w.set = set;
    w.n = ns;
    w.out = out;
    return !ns || ms_res_walk_filtered(head_slot, ms_holds_raise_one, &w, &out->lists, ms_holds_type, &w, MS_RL_TYPE);
}

int sh_modserve_holds_raise(const void *head_slot, sh_modserve_holds *out)
{
    const ms_index *x = g_index;
    sh_modserve_holds local;
    ms_hold *set = NULL;
    size_t ns = 0;
    int ok;
    if (!out) out = &local;
    memset(out, 0, sizeof *out);
    if (!x || !head_slot || !x->nfiles) return 0;
    if (!ms_holds_closure(x, head_slot, &set, &ns, out, NULL)) return 0;
    ok = ms_raise_names(head_slot, set, ns, out);
    free(set);
    return ok;
}

/* The resource list of a type (its +0x08 type name), as the walks find it. */
void *sh_modserve_resource_list(const void *head_slot, const char *type)
{
    void *found = NULL;
    unsigned nl = 0;
    CRITICAL_SECTION *cs;
    if (!head_slot || !type) return NULL;
    cs = ms_res_lock();
    if (cs) EnterCriticalSection(cs);
    __try {
        const unsigned char *l = *(const unsigned char *const *)head_slot;
        for (; l && nl < MS_RL_MAX_LISTS && !found; l = *(const unsigned char *const *)(l + MS_RL_NEXT), nl++) {
            const char *t = *(const char *const *)(l + MS_RL_TYPE);
            if (t && !_stricmp(t, type)) found = (void *)l;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { found = NULL; }
    if (cs) LeaveCriticalSection(cs);
    return found;
}

/* The render models kept decls hold (sh_modserve_held_models). */
typedef struct ms_held_model_walk {
    ms_holds_walk lookup;
    void **res;                 /* per entry: the resource the lists hold, or NULL */
    unsigned char *load;        /* per entry: 1 when it is to be loaded */
} ms_held_model_walk;

static void ms_held_model_one(void *context, const unsigned char *list, unsigned char *res)
{
    ms_held_model_walk *w = (ms_held_model_walk *)context;
    const ms_hold *h = ms_holds_find(&w->lookup, res);
    (void)list;
    size_t i;
    unsigned state;
    if (!h) return;
    i = (size_t)(h - w->lookup.set);
    w->res[i] = res;
    state = *(const unsigned char *)(res + MS_RES_STATE);
    /* Held whole or at level 1 in process heap 0 (the holds raise keeps it): nothing to do. The default box
     * (the engine's model for a file it could not read) or one loaded from a map heap
     * (sh_modserve_keepable) is loaded again. */
    if (state & (MS_RES_FAILED | MS_RES_DEFAULT)) w->load[i] = 1;
    else if (*(const unsigned *)(res + MS_RES_LEVEL) == 4) w->load[i] = 0;
    else w->load[i] = ms_aset_has(&g_mapheap, (uintptr_t)res) ? 1 : 0;
}

/* Scope can change on a native map read. A writer in progress leaves the next stage to its ordinary fresh walk. */
static int ms_hold_scope(const ms_index *x, unsigned *revision)
{
    if (!TryAcquireSRWLockShared(&g_build_lock)) return 0;
    int current = g_index == x;
    if (current) *revision = x->scope_revision;
    ReleaseSRWLockShared(&g_build_lock);
    return current;
}

static int ms_maintain_models(const ms_index *x, const void *head_slot, sh_modserve_held_model_fn fn,
                              void *context, sh_modserve_holds *out, int *named)
{
    sh_modserve_holds local;
    ms_held_model_walk w;
    ms_hold *set = NULL, *models = NULL;
    size_t ns = 0, nm = 0, i;
    int visited = -1;
    ms_holds_walk verify = {0};
    unsigned revision = 0, current = 0;
    if (named) *named = 0;
    if (!out) out = &local;
    memset(out, 0, sizeof *out);
    memset(&w, 0, sizeof w);
    if (!x || !head_slot || !x->nfiles || !fn) return -1;
    if (!ms_holds_closure(x, head_slot, &set, &ns, out,
                          named && ms_hold_scope(x, &revision) ? &verify : NULL)) goto done;
    /* Only render models whose own file the index serves in this scope: one
     * loaded where its file is not served comes out as the default box, and
     * a stock model (no provider) is the game's bytes in every scope. */
    models = (ms_hold *)malloc(sizeof *models * (ns ? ns : 1));
    if (!models) goto done;
    for (i = 0; i < ns; ++i)
        if (!_stricmp(set[i].type, SH_MODSERVE_HELD_MODEL_TYPE) && set[i].file >= 0 && set[i].file < x->nfiles &&
            set[i].live && x->bundles[x->files[set[i].file].bundle].admitted)
            models[nm++] = set[i];
    visited = 0;
    if (!nm) goto done;
    w.lookup.set = models;
    w.lookup.n = nm;
    ms_hold_index(models, nm, 0);
    w.res = (void **)calloc(nm, sizeof *w.res);
    w.load = (unsigned char *)malloc(nm);
    if (!w.res || !w.load) { visited = -1; goto done; }
    memset(w.load, 1, nm);   /* not held at all: loaded */
    if (!ms_res_walk_filtered(head_slot, ms_held_model_one, &w, &out->lists, ms_holds_type, &w.lookup, MS_RL_TYPE)) {
        visited = -1;
        goto done;
    }
    /* Outside the resource lock: the callback loads. */
    for (i = 0; i < nm; ++i) {
        if (!w.load[i]) continue;
        visited++;
        if (!fn(context, models[i].name, w.res[i])) break;
    }
done:
    if (!visited && verify.root && ms_hold_scope(x, &current) && current == revision) {
        unsigned char *expected = verify.root;
        verify.root = (unsigned char *)calloc((size_t)x->nfiles, 1);
        if (verify.root && ms_res_walk_filtered(head_slot, ms_holds_roots_one, &verify, NULL,
                                                ms_holds_type, &verify, MS_RL_TYPE) &&
            !memcmp(expected, verify.root, (size_t)x->nfiles) && ms_hold_scope(x, &current) && current == revision)
            *named = ms_raise_names(head_slot, set, ns, out);
        free(expected);
    }
    free(verify.root);
    free((void *)verify.providers);
    free(w.res);
    free(w.load);
    free(models);
    free(set);
    return visited;
}

int sh_modserve_maintain_models(const void *head_slot, sh_modserve_held_model_fn fn, void *context,
                                sh_modserve_holds *out, int *named)
{
    int visited;
    InterlockedIncrement(&g_readers);
    __try { visited = ms_maintain_models(g_index, head_slot, fn, context, out, named); }
    __finally { InterlockedDecrement(&g_readers); }
    return visited;
}

int sh_modserve_held_models(const void *head_slot, sh_modserve_held_model_fn fn, void *context,
                            sh_modserve_holds *out)
{
    return sh_modserve_maintain_models(head_slot, fn, context, out, NULL);
}

unsigned sh_modserve_load_keep_lifetime(void *resource, void (*load)(void *), unsigned *was)
{
    unsigned char *r = (unsigned char *)resource;
    unsigned before, after;
    before = *(unsigned *)(r + MS_RES_LEVEL);
    if (was) *was = before;
    load(resource);
    after = *(unsigned *)(r + MS_RES_LEVEL);
    if (after != before) *(unsigned *)(r + MS_RES_LEVEL) = before;
    return after;
}

int sh_modserve_inplace_keeper(int mark_depth, int work)
{
    return mark_depth <= 0 && work > 0;
}

int sh_modserve_load_left_to_engine(unsigned lifetime, unsigned state, int persist)
{
    return persist != 1 && lifetime == 4 && !(state & 1);
}

int sh_modserve_editor_refs(const sh_modserve_plan *plan, sh_modserve_ref_fn fn, void *context)
{
    const ms_index *x = g_index;
    int i, calls = 0;
    if (!plan || !fn || !x) return 0;
    for (i = 0; i < plan->count; ++i) {
        const sh_modserve_step *s = &plan->steps[i];
        size_t len = 0;
        unsigned char *text;
        mc_lex l;
        mc_tok t;
        if (s->rank != SH_MODSERVE_RANK_SEDEF || s->ready != 1 || s->file < 0 || s->file >= x->nfiles) continue;
        text = ms_file_bytes(&x->files[s->file], &len);
        if (!text) continue;
        l.t = (const char *)text;
        l.len = len;
        l.pos = 0;
        while ((t = mc_next(&l)).kind != MC_END) {
            const char *type = NULL;
            mc_tok v;
            char *name, *rq;
            int surface;
            if (t.kind != MC_WORD) continue;
            if (t.n == 11 && !_strnicmp(t.p, "animWebDecl", 11)) type = "animWeb";
            else if (t.n == 15 && !_strnicmp(t.p, "renderModelName", 15)) type = "md6Def";
            else if (t.n == 12 && !_strnicmp(t.p, "previewImage", 12)) type = "material";
            else continue;
            if (mc_peek(&l).kind != MC_EQ) continue;
            mc_next(&l);
            v = mc_next(&l);
            if (v.kind != MC_STR || v.n < 3 || !(name = sh_textn(v.p + 1, v.n - 2))) continue;
            /* A render model that is not an md6 is not a decl. */
            if (!strcmp(type, "md6Def") && (strlen(name) < 4 || _stricmp(name + strlen(name) - 4, ".md6"))) {
                free(name);
                continue;
            }
            /* A surface is the game's own decl: the game parses and keeps it. */
            rq = sh_textf("generated/decls/%s/%s.decl", type, name);
            surface = rq && sh_modserve_is_surface(rq);
            free(rq);
            if (!surface) {
                fn(context, type, name, s->name);
                calls++;
            }
            free(name);
        }
        HeapFree(GetProcessHeap(), 0, text);
    }
    return calls;
}

int sh_modserve_plan_run(sh_modserve_plan *plan, const sh_modserve_engine_ops *ops, const char *phase)
{
    ms_index *x = g_index;
    int i, k, ready = 0;
    unsigned char *failed, *stock;
    if (!plan || !ops || !ops->source_registered || !ops->register_file || !ops->load || !x) return -1;
    if (!phase) phase = "plan";
    failed = (unsigned char *)calloc((size_t)plan->count + 1, 1);
    stock = (unsigned char *)calloc((size_t)plan->count + 1, 1);
    if (!failed || !stock) { free(failed); free(stock); return -1; }
    /* 1: publish every source, so a parse that names another mod decl finds it. */
    for (i = 0; i < plan->count; ++i) {
        sh_modserve_step *s = &plan->steps[i];
        ms_file *f = (ms_file *)ms_serving_file(x, s->file);
        s->ready = 0;
        if (s->blocked) {
            failed[i] = 1;
            ms_log("%s: %s '%s' (%s) BLOCKED: %s", phase, s->type, s->name, s->bundle_id, s->blocked);
            continue;
        }
        if (f->withdrawn == 2) { stock[i] = 2; continue; }
        if (f->withdrawn == 1) {
            /* Withdrawn by an earlier pass (a model SnapMap cannot load, or a
             * parse the engine refused): its bytes are not parsed again. */
            failed[i] = 1;
            InterlockedExchange(&f->reg_state, -1);
            ms_log("%s: %s '%s' (%s) NOT READY: withdrawn earlier in this session", phase, s->type, s->name,
                   s->bundle_id);
            continue;
        }
        if (f->reg_state == 1) continue;
        {
            int known = ops->source_registered(ops->context, s->type, s->name) == 1;
            char *model = NULL;
            /* An animWeb whose models block names a model nothing provides is refused by the engine's parse
             * (a C++ throw per load): its file is withdrawn, a stock decl it shadowed serves again, and a new
             * name is never registered. */
            if (!_stricmp(s->type, "animWeb") && ms_animweb_unresolved(x, f, ops, !known, &model)) {
                ms_refuse_file(x, f);
                if (f->withdrawn == 2) {
                    InterlockedExchange(&f->reg_state, 1);
                    stock[i] = 2;
                    ms_log("%s: animWeb '%s' (%s) shadow WITHDRAWN: it names model '%s', which neither a bundle nor "
                           "the game provides; the game's own animWeb is served", phase, s->name, s->bundle_id, model);
                    ms_console("%s: its animation file %s names the model %s, which SnapMap cannot load, so "
                               "the game's own animation is used. Name a model SnapMap has, then press Refresh.",
                               ms_label(&x->bundles[f->bundle]), f->path ? f->path : f->request, model);
                } else {
                    failed[i] = 1;
                    InterlockedExchange(&f->reg_state, -1);
                    ms_log("%s: animWeb '%s' (%s) NOT READY: it names model '%s', which neither a bundle nor the game "
                           "provides; withdrawn and not registered (the engine would refuse it)", phase, s->name,
                           s->bundle_id, model);
                    if (!ms_refusal_notice(x, f)) ms_console("%s: %s was not loaded because it names the model %s, which SnapMap cannot "
                               "load (it is campaign-only or missing). Name a model SnapMap has, then press Refresh.",
                               ms_label(&x->bundles[f->bundle]), f->path ? f->path : f->request, model);
                }
                free(model);
                continue;
            }
            if (known) {
                /* A shadow the engine already knows is a stock decl: the provider
                 * serves its bytes, and it is never reloaded here. */
                if (s->shadow) stock[i] = 1;
                continue;
            }
        }
        if (ops->held) {
            /* Registering a file re-parses a resource the engine already holds
             * under that name; a permanent one is left to the game as `load`
             * leaves it, so this pass never binds it to its level-1 objects. */
            unsigned hstate = 0, hlife = 0;
            if (ops->held(ops->context, s->type, s->name, &hstate, &hlife) == 1 &&
                sh_modserve_load_left_to_engine(hlife, hstate, s->persist)) {
                stock[i] = 3;
                ms_log("%s: %s '%s' (%s) left to the game: permanent, %s (state 0x%02x lifetime %u); not registered "
                       "by this pass, whose registration would re-parse it in place; the provider serves these bytes "
                       "whenever the game parses it", phase, s->type, s->name, s->bundle_id,
                       (hstate & 3) == 2 ? "not parsed yet" : "already parsed", hstate & 0xff, hlife);
                continue;
            }
        }
        if (!ops->register_file(ops->context, s->type, s->name, s->reg_path)) {
            failed[i] = 1;
            InterlockedExchange(&f->reg_state, -1);
            ms_log("%s: %s '%s' (%s) NOT READY: DeclRegisterFile('%s') refused", phase, s->type, s->name,
                   s->bundle_id, s->reg_path);
        }
    }
    if (ops->sources_published) ops->sources_published(ops->context);
    /* 2: load in dependency order; a step whose needed decl failed is skipped. */
    for (i = 0; i < plan->count; ++i) {
        sh_modserve_step *s = &plan->steps[i];
        ms_file *f = (ms_file *)ms_serving_file(x, s->file);
        unsigned state = 0, lifetime = 0;
        int dep_failed = -1, loaded;
        if (f->withdrawn == 2) { s->ready = 1; ready++; continue; }
        if (failed[i] || f->withdrawn == 1) {
            if (f->withdrawn == 1 && !failed[i])
                ms_log("%s: %s '%s' (%s) NOT READY: a needed decl was withdrawn", phase, s->type, s->name, s->bundle_id);
            failed[i] = 1;
            s->ready = -1;
            continue;
        }
        if (f->reg_state == 1) { s->ready = 1; ready++; continue; }
        if (stock[i] == 2) { s->ready = 1; ready++; continue; }   /* withdrawn: the stock decl serves */
        if (stock[i] == 3) {
            /* Held permanent: left unregistered and unloaded (logged above). Not
             * remembered as registered, so a pass that keeps its decls still can. */
            s->ready = 1;
            ready++;
            continue;
        }
        if (stock[i]) {
            /* Remembered as ready, so later loads of the map skip it quietly. */
            InterlockedExchange(&f->reg_state, 1);
            s->ready = 1;
            ready++;
            ms_log("%s: %s '%s' (%s) shadows a stock decl; served by the provider", phase, s->type, s->name,
                   s->bundle_id);
            continue;
        }
        for (k = 0; f->withdrawn != 3 && k < i && dep_failed < 0; ++k) {
            int n;
            if (!failed[k]) continue;
            for (n = 0; n < f->need_count; ++n)
                if (x->needs[f->need_first + n].file ==
                    plan->steps[k].file) { dep_failed = k; break; }
        }
        if (dep_failed >= 0) {
            failed[i] = 1;
            s->ready = -1;
            ms_log("%s: %s '%s' (%s) NOT READY: needs %s '%s', which failed", phase, s->type, s->name,
                   s->bundle_id, plan->steps[dep_failed].type, plan->steps[dep_failed].name);
            continue;
        }
        loaded = ops->load(ops->context, s->type, s->name, s->persist, &state, &lifetime);
        if (loaded == SH_MODSERVE_LOAD_LEFT) {
            /* A permanent decl: this pass neither parses nor re-parses it
             * (sh_modserve_load_left_to_engine). The line carries the state and
             * lifetime the decl had before the load. */
            InterlockedExchange(&f->reg_state, 1);
            s->ready = 1;
            ready++;
            ms_log("%s: %s '%s' (%s) left to the game: permanent, %s (state 0x%02x lifetime %u); the provider "
                   "serves these bytes whenever the game parses it", phase, s->type, s->name, s->bundle_id,
                   (state & 3) == 2 ? "not parsed yet" : "already parsed", state & 0xff, lifetime);
        } else if (loaded == SH_MODSERVE_LOAD_REFUSED) {
            /* The parse failed although the load reports success: withdrawn,
             * so no later pass or demand load parses these bytes again. */
            char why[300];
            why[0] = 0;
            if (ops->refusal) ops->refusal(ops->context, why, sizeof why);
            ms_refuse_file(x, f);
            failed[i] = f->withdrawn != 2;
            s->ready = failed[i] ? -1 : 1;
            if (!failed[i]) ready++;
            ms_log("%s: %s '%s' (%s) NOT READY: the engine refused its parse%s%s; withdrawn, not loaded again", phase,
                   s->type, s->name, s->bundle_id, why[0] ? ": " : "", why);
            {
                char *nl = strpbrk(why, "\r\n");
                if (nl) *nl = 0;
                if (!ms_refusal_notice(x, f)) ms_console("%s: the game could not read %s%s%s. Fix the file and press Refresh.",
                           ms_label(&x->bundles[f->bundle]), f->path ? f->path : f->request, why[0] ? ": " : "", why);
            }
        } else if (loaded) {
            InterlockedExchange(&f->reg_state, 1);
            s->ready = 1;
            ready++;
            ms_log("%s: %s '%s' (%s) READY: state 0x%02x lifetime %u", phase, s->type, s->name, s->bundle_id,
                   state & 0xff, lifetime);
        } else {
            failed[i] = 1;
            s->ready = -1;
            InterlockedExchange(&f->reg_state, -1);
            ms_log("%s: %s '%s' (%s) NOT READY: state 0x%02x lifetime %u", phase, s->type, s->name,
                   s->bundle_id, state & 0xff, lifetime);
        }
    }
    /* What this run settled ready is not visited again by a later pass of
     * the same steps (sh_modserve_plan_unvisited). */
    for (i = 0; i < plan->count; ++i)
        if (plan->steps[i].ready == 1)
            InterlockedExchange((volatile LONG *)&ms_serving_file(x, plan->steps[i].file)->plan_seen, 1);
    free(failed);
    free(stock);
    return ready;
}

int sh_modserve_plan_unvisited(const sh_modserve_plan *plan)
{
    const ms_index *x = g_index;
    int i, n = 0;
    if (!plan || !x) return 0;
    for (i = 0; i < plan->count; ++i) {
        const ms_file *f;
        if (plan->steps[i].file < 0 || plan->steps[i].file >= x->nfiles) continue;
        f = ms_serving_file(x, plan->steps[i].file);
        if (InterlockedCompareExchange((volatile LONG *)&f->reg_state, 0, 0) == -1 ||
            (f->withdrawn && f->withdrawn != 3))
            continue;   /* failed or withdrawn: no pass parses it again */
        if (!InterlockedCompareExchange((volatile LONG *)&f->plan_seen, 0, 0)) n++;
    }
    return n;
}


/* ------------------------------------------------------------------ requirements (apply) */

/* The cvars the requirements set and the bundles whose lines ran, across
 * tables (a rescan replaces the index, not this state). A cvar entry exists
 * while an accepted bundle needs it or while this layer holds the value it
 * displaced; a cvar is restored only when no bundle needs it any more and
 * nobody else changed it since. Written by the pass (main thread) under
 * g_req_lock; the reports and an index build read it shared. */
typedef struct ms_held {
    char *name;                           /* malloc'd, any length */
    char *want;                           /* the value the accepted bundles ask (malloc'd) */
    char *original;                       /* what this layer displaced, whole (owned only; malloc'd) */
    char *owner;                          /* the name of the earliest install asking it (malloc'd) */
    int needed;                           /* an accepted bundle asks it (this pass) */
    int owned;                            /* this layer changed the cvar at least once */
    int tracked;                          /* also holds a value already set by a script */
    int state;                            /* 1 live, 0 not applied yet, -1 not live */
    char *why;                            /* not live: the cause (malloc'd), or NULL */
} ms_held;

/* Replace *dst with a copy of `text` (NULL clears it). */
static void ms_req_set(char **dst, const char *text)
{
    if (*dst == text || (*dst && text && !strcmp(*dst, text))) return;
    char *copy = text ? _strdup(text) : NULL;
    if (text && !copy) return;
    free(*dst);
    *dst = copy;
}

static void ms_held_free(ms_held *h)
{
    free(h->name);
    free(h->want);
    free(h->original);
    free(h->owner);
    free(h->why);
}

typedef struct ms_active {
    char id[100], *who;                   /* who: the mod's name (malloc'd) */
    char **deact;                         /* its deactivate lines, run when it stops (malloc'd) */
    int ndeact, act_ran, act_total;
} ms_active;

static SRWLOCK g_req_lock = SRWLOCK_INIT;
static ms_held *g_held;
static int g_nheld, g_cheld;
static ms_active *g_active;
static int g_nactive, g_cactive;
/* Ids whose requirements ran and then stopped (the map scope withdrew them,
 * or they were removed), until they start again: the report says "restored"
 * instead of "not applied yet". */
static char (*g_stopped)[100];
static int g_nstopped, g_cstopped;

static int ms_stopped_find(const char *id)
{
    int i;
    for (i = 0; i < g_nstopped; ++i) if (!strcmp(g_stopped[i], id)) return i;
    return -1;
}

static void ms_stopped_set(const char *id, int stopped)
{
    int i = ms_stopped_find(id);
    if (!stopped) {
        if (i >= 0) { memmove(&g_stopped[i], &g_stopped[i + 1], sizeof *g_stopped * (size_t)(g_nstopped - i - 1)); g_nstopped--; }
        return;
    }
    if (i >= 0 || !ms_grow((void **)&g_stopped, &g_cstopped, g_nstopped + 1, sizeof *g_stopped)) return;
    strncpy_s(g_stopped[g_nstopped++], sizeof *g_stopped, id, _TRUNCATE);
}

/* Accepted: admitted, not lost a conflict (ms_req_conflicts), and in scope for
 * the current map (modserve.h, map scope). */
static int ms_req_accepted(const ms_bundle *b)
{
    return b->admitted && b->req_text && !InterlockedCompareExchange((volatile LONG *)&b->req_lost_to, 0, 0) &&
           (b->req_ncvars || b->req_nact || b->req_ndeact) &&
           !InterlockedCompareExchange((volatile LONG *)&b->req_off, 0, 0);
}

/* The order requirements are decided in: bundles the open map declares first (one the map chose for a cvar it asks
 * before the others, then in row order), then the others (every bundle with map scope off) oldest install first. 1 when `a` is decided after `b`. Install order
 * never decides between a map's own rows, so every player of the map gets the same result. */
static int ms_req_after(const ms_index *x, int a, int b)
{
    LONG ra = InterlockedCompareExchange((volatile LONG *)&x->bundles[a].rank, 0, 0);
    LONG rb = InterlockedCompareExchange((volatile LONG *)&x->bundles[b].rank, 0, 0);
    LONG ca = InterlockedCompareExchange((volatile LONG *)&x->bundles[a].req_chosen, 0, 0);
    LONG cb = InterlockedCompareExchange((volatile LONG *)&x->bundles[b].req_chosen, 0, 0);
    if ((ra >= 0) != (rb >= 0)) return rb >= 0;
    if (ra >= 0 && !ca != !cb) return cb != 0;
    if (ra >= 0) return ra > rb;
    return ms_newer(x, a, b);
}

/* The bundles for which `keep` holds, in decision order (ms_req_after). */
static int ms_req_order(const ms_index *x, int *order, int (*keep)(const ms_bundle *))
{
    int i, j, n = 0;
    for (i = 0; i < x->nbundles; ++i) if (keep(&x->bundles[i])) order[n++] = i;
    for (i = 1; i < n; ++i)
        for (j = i; j > 0 && ms_req_after(x, order[j - 1], order[j]); --j) { int t = order[j]; order[j] = order[j - 1]; order[j - 1] = t; }
    return n;
}

/* Its requirements apply for the current listing: admitted, asks cvars, in scope. */
static int ms_req_contends(const ms_bundle *b)
{
    return b->admitted && b->req_text && b->req_ncvars > 0 &&
           !InterlockedCompareExchange((volatile LONG *)&b->req_off, 0, 0);
}

/* The first cvar of `b` that `w` asks at another value: its index in each. */
static int ms_req_clash(const ms_bundle *b, const ms_bundle *w, int *bk, int *wm)
{
    int k, m;
    for (k = 0; k < b->req_ncvars; ++k)
        for (m = 0; m < w->req_ncvars; ++m)
            if (!_stricmp(w->req_cvars[m].name, b->req_cvars[k].name) &&
                !sh_map_cvar_same(w->req_cvars[m].value, b->req_cvars[k].value)) {
                *bk = k;
                *wm = m;
                return 1;
            }
    return 0;
}

/* "com_maxFps=60 lost to <mod>, ... which asks "120"" for a bundle that lost
 * (malloc'd), or NULL. */
static char *ms_req_lost_text(const ms_index *x, const ms_bundle *b)
{
    LONG to = InterlockedCompareExchange((volatile LONG *)&b->req_lost_to, 0, 0);
    const ms_bundle *w;
    int k = 0, m = 0;
    if (!x || to <= 0 || to > x->nbundles) return NULL;
    w = &x->bundles[to - 1];
    if (!ms_req_clash(b, w, &k, &m)) return _strdup("a cvar lost a conflict");
    if (w->rank >= 0 && b->rank >= 0 && w->req_chosen && !b->req_chosen)
        return sh_textf("%s=%s lost to %s, which this map chose and asks \"%s\"", b->req_cvars[k].name,
                        b->req_cvars[k].value, ms_label(w), w->req_cvars[m].value);
    if (w->rank >= 0 && b->rank >= 0)
        return sh_textf("%s=%s lost to %s, which this map lists first and asks \"%s\"", b->req_cvars[k].name,
                        b->req_cvars[k].value, ms_label(w), w->req_cvars[m].value);
    if (w->rank >= 0)
        return sh_textf("%s=%s lost to %s, which this map uses and asks \"%s\"", b->req_cvars[k].name,
                        b->req_cvars[k].value, ms_label(w), w->req_cvars[m].value);
    return sh_textf("%s=%s lost to %s, installed earlier, which asks \"%s\"", b->req_cvars[k].name,
                    b->req_cvars[k].value, ms_label(w), w->req_cvars[m].value);
}

/* Requirement conflicts for the current listing (caller holds the build lock: ms_scope_compute). Bundles whose
 * requirements apply contend in decision order (ms_req_after); one asking a cvar that an earlier-decided
 * bundle asks at another value loses, so a row never loses to an install. Returns the bundles changed. */
static int ms_req_conflicts(ms_index *x)
{
    int *order, n, i, j, changed = 0;
    if (!x || !x->nbundles) return 0;
    order = (int *)malloc(sizeof(int) * (size_t)x->nbundles);
    if (!order) return 0;
    n = ms_req_order(x, order, ms_req_contends);
    for (i = 0; i < x->nbundles; ++i)
        if (!ms_req_contends(&x->bundles[i]) && InterlockedExchange(&x->bundles[i].req_lost_to, 0)) changed++;
    for (i = 0; i < n; ++i) {
        ms_bundle *b = &x->bundles[order[i]];
        LONG to = 0, was;
        int k = 0, m = 0;
        for (j = 0; j < i && !to; ++j) {
            const ms_bundle *e = &x->bundles[order[j]];
            if (InterlockedCompareExchange((volatile LONG *)&e->req_lost_to, 0, 0)) continue;
            if (ms_req_clash(b, e, &k, &m)) to = order[j] + 1;
        }
        was = InterlockedExchange(&b->req_lost_to, to);
        if (was == to) continue;
        changed++;
        if (to) {
            const ms_bundle *e = &x->bundles[to - 1];
            ms_log("requirements: conflict: %s: %s asks \"%s\", %s asks \"%s\"; %s, %s, loses and its requirements are "
                   "not applied", b->req_cvars[k].name, ms_label(b), b->req_cvars[k].value, ms_label(e),
                   e->req_cvars[m].value, ms_label(b),
                   e->rank >= 0 && b->rank >= 0 && e->req_chosen && !b->req_chosen ? "which this map did not choose"
                   : e->rank >= 0 && b->rank >= 0 ? "listed after it in this map"
                   : e->rank >= 0              ? "which this map does not use"
                                               : "the later install");
        }
    }
    free(order);
    return changed;
}

static ms_held *ms_held_find(const char *name)
{
    int i;
    for (i = 0; i < g_nheld; ++i) if (!_stricmp(g_held[i].name, name)) return &g_held[i];
    return NULL;
}

static ms_active *ms_active_find(const char *id)
{
    int i;
    for (i = 0; i < g_nactive; ++i) if (!strcmp(g_active[i].id, id)) return &g_active[i];
    return NULL;
}

static void ms_active_drop(int i)
{
    int k;
    for (k = 0; k < g_active[i].ndeact; ++k) free(g_active[i].deact[k]);
    free(g_active[i].deact);
    free(g_active[i].who);
    memmove(&g_active[i], &g_active[i + 1], sizeof *g_active * (size_t)(g_nactive - i - 1));
    g_nactive--;
}

/* Set the bundle's requirements cause to `text` (NULL: none), kept in the arena; an unchanged text keeps the
 * string it has. */
static void ms_req_cause_set(ms_index *x, ms_bundle *b, const char *text)
{
    if (!text) { b->req_cause = NULL; return; }
    if (b->req_cause && !strcmp(b->req_cause, text)) return;
    b->req_cause = ms_strdup(x, text);
    if (!b->req_cause) b->req_cause = "requirements are not live";
}

/* A bundle's cvars are live when each one's entry is live at its value. Caller holds g_req_lock (shared is
 * enough: it writes only the bundle). */
static void ms_req_mark_bundle(ms_index *x, ms_bundle *b)
{
    int k, unmet = 0;
    ms_text names = { NULL, 0, 0, 0 };
    char *text;
    if (InterlockedCompareExchange(&b->req_lost_to, 0, 0)) {
        char *lost = ms_req_lost_text(x, b);
        text = lost ? sh_textf("requirement %s", lost) : NULL;
        free(lost);
        ms_req_cause_set(x, b, text ? text : "requirements are not live");
        free(text);
        InterlockedExchange(&b->req_live, 0);
        return;
    }
    if (InterlockedCompareExchange(&b->req_off, 0, 0)) {
        ms_req_cause_set(x, b, "its requirements apply only in maps that use it");
        InterlockedExchange(&b->req_live, 0);
        return;
    }
    for (k = 0; k < b->req_ncvars; ++k) {
        const ms_held *h = ms_held_find(b->req_cvars[k].name);
        if (h && h->state == 1 && sh_map_cvar_same(h->want, b->req_cvars[k].value)) continue;
        if (names.n) ms_text_put(&names, ", ", 2);
        ms_text_put(&names, b->req_cvars[k].name, strlen(b->req_cvars[k].name));
        ms_text_put(&names, "=", 1);
        ms_text_put(&names, b->req_cvars[k].value, strlen(b->req_cvars[k].value));
        unmet++;
    }
    ms_text_put(&names, "", 1);
    if (unmet) {
        text = sh_textf("requirement%s %s %s not live", unmet > 1 ? "s" : "", names.p && !names.oom ? names.p : "",
                        unmet > 1 ? "are" : "is");
        ms_req_cause_set(x, b, text ? text : "requirements are not live");
        free(text);
    } else ms_req_cause_set(x, b, NULL);
    free(names.p);
    InterlockedExchange(&b->req_live, unmet ? 0 : 1);
}

static int ms_req_has_text(const ms_bundle *b) { return b->admitted && b->req_text != NULL; }

/* At index build, after ms_req_conflicts: the log lines (once per bundle and requirements text) and the
 * liveness the held state already gives, so a bundle whose cvars a pass made live serves as live. */
static void ms_req_index(ms_index *x, const ms_index *old)
{
    int *order, n = 0, i, k;
    order = (int *)malloc(sizeof(int) * (size_t)(x->nbundles ? x->nbundles : 1));
    if (!order) return;
    n = ms_req_order(x, order, ms_req_has_text);
    for (i = 0; i < n; ++i) {
        const ms_bundle *b = &x->bundles[order[i]];
        int seen = 0;
        if (old) {
            int o = ms_bundle_describe(old, b->hash, 1);
            seen = o >= 0 && old->bundles[o].req_text && !strcmp(old->bundles[o].req_text, b->req_text) &&
                   !old->bundles[o].req_lost_to == !b->req_lost_to;
        }
        if (seen || b->req_lost_to) continue;
        for (k = 0; k < b->req_ncvars; ++k)
            ms_log("requirements: %s=%s for %s", b->req_cvars[k].name, b->req_cvars[k].value, ms_label(b));
        if (b->req_nact || b->req_ndeact)
            ms_log("requirements: %d activate and %d deactivate command(s) for %s", b->req_nact, b->req_ndeact, ms_label(b));
    }
    free(order);
    AcquireSRWLockShared(&g_req_lock);
    for (i = 0; i < x->nbundles; ++i)
        if (x->bundles[i].admitted && ms_req_needs(&x->bundles[i])) ms_req_mark_bundle(x, &x->bundles[i]);
    ReleaseSRWLockShared(&g_req_lock);
}

int sh_modserve_requirements(void)
{
    const ms_index *x = g_index;
    int i, k, n = 0, j, dup;
    if (!x) return 0;
    for (i = 0; i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        if (!ms_req_accepted(b)) continue;
        for (k = 0; k < b->req_ncvars; ++k) {
            dup = 0;
            for (j = 0; j < i && !dup; ++j) {
                const ms_bundle *e = &x->bundles[j];
                int m;
                if (!ms_req_accepted(e)) continue;
                for (m = 0; m < e->req_ncvars && !dup; ++m) dup = !_stricmp(e->req_cvars[m].name, b->req_cvars[k].name);
            }
            for (j = 0; j < k && !dup; ++j) dup = !_stricmp(b->req_cvars[j].name, b->req_cvars[k].name);
            n += !dup;
        }
    }
    return n;
}

int sh_modserve_requirements_held(void)
{
    const ms_index *x = g_index;
    int i, any;
    AcquireSRWLockShared(&g_req_lock);
    any = g_nheld > 0 || g_nactive > 0;
    ReleaseSRWLockShared(&g_req_lock);
    for (i = 0; !any && x && i < x->nbundles; ++i) any = ms_req_accepted(&x->bundles[i]);
    return any;
}

/* The held cvars `pick` selects (1 needed, 2 not live, 3 changed and live, 4 flagged) as "name=value, ...",
 * whole (malloc'd; "" when none). */
static char *ms_held_names(int pick, const unsigned char *flag)
{
    int i;
    ms_text out = { NULL, 0, 0, 0 };
    for (i = 0; i < g_nheld; ++i) {
        const ms_held *h = &g_held[i];
        if (!h->needed) continue;
        if (pick == 2 && h->state == 1) continue;
        if (pick == 3 && !(flag && flag[i] && h->state == 1)) continue;
        if (pick == 4 && !(flag && flag[i])) continue;
        if (out.n) ms_text_put(&out, ", ", 2);
        ms_text_put(&out, h->name, strlen(h->name));
        ms_text_put(&out, "=", 1);
        ms_text_put(&out, h->want, strlen(h->want));
    }
    ms_text_put(&out, "", 1);
    if (out.oom) { free(out.p); return _strdup("(out of memory)"); }
    return out.p;
}

static int ms_req_line(const sh_modserve_gate_ops *ops, const char *phase, const char *id, const char *line)
{
    int ok = 0;
    if (ops && ops->command) ok = ops->command(ops->context, line) == 1;
    if (ok) ms_log("requirements: %s: command \"%s\"", id, line);
    else ms_log("%s: requirements: %s: command \"%s\" NOT run (the command buffer is unavailable)", phase, id, line);
    return ok;
}

static const char *ms_refusal(int code)
{
    if (code == SH_MODSERVE_GATE_READ_ONLY) return "the engine marks it read-only";
    if (code == SH_MODSERVE_GATE_INIT_ONLY) return "the engine allows it only on the command line";
    return "the engine refused the value";
}

int sh_modserve_requirements_apply(const sh_modserve_gate_ops *ops, const char *phase, sh_modserve_gates *out)
{
    ms_index *x = g_index;
    sh_modserve_gates r;
    unsigned char *changed = NULL, *queued = NULL, *restoring = NULL, *refused = NULL;
    char **target = NULL;
    char *names = NULL;
    int i, k, result, slots = 0;
    memset(&r, 0, sizeof r);
    if (!phase) phase = "plan";
    AcquireSRWLockExclusive(&g_req_lock);
    for (i = 0; i < g_nheld; ++i) g_held[i].needed = 0;
    /* What the accepted bundles ask, the first in decision order (the open
     * map's rows first, ms_req_after) naming each cvar. */
    if (x) {
        int *order = (int *)malloc(sizeof(int) * (size_t)(x->nbundles ? x->nbundles : 1)), n = 0;
        if (order) {
            n = ms_req_order(x, order, ms_req_accepted);
            for (i = 0; i < n; ++i) {
                const ms_bundle *b = &x->bundles[order[i]];
                for (k = 0; k < b->req_ncvars; ++k) {
                    ms_held *h = ms_held_find(b->req_cvars[k].name);
                    if (h && h->needed) continue;
                    if (!h) {
                        char *name = _strdup(b->req_cvars[k].name);
                        if (!name || !ms_grow((void **)&g_held, &g_cheld, g_nheld + 1, sizeof *g_held)) {
                            free(name);
                            continue;
                        }
                        h = &g_held[g_nheld++];
                        memset(h, 0, sizeof *h);
                        h->name = name;
                    }
                    if (!h->want || strcmp(h->want, b->req_cvars[k].value)) {
                        char *want = _strdup(b->req_cvars[k].value);
                        if (!want) continue;
                        free(h->want);
                        h->want = want;
                        h->state = 0;
                    }
                    ms_req_set(&h->owner, ms_label(b));
                    h->needed = 1;
                    r.needed++;
                }
            }
            free(order);
        }
    }
    /* Nothing asked and nothing held: no cvar is read or set, no line runs. */
    if (!r.needed && !g_nheld && !g_nactive) {
        for (i = 0; x && i < x->nbundles; ++i) if (x->bundles[i].admitted && ms_req_needs(&x->bundles[i])) ms_req_mark_bundle(x, &x->bundles[i]);
        ReleaseSRWLockExclusive(&g_req_lock);
        if (out) *out = r;
        return 0;
    }
    /* Lines of bundles whose requirements stopped (uninstalled, removed, dropped
     * by a rescan, lost a conflict) run first; their cvars are released below. */
    for (i = g_nactive - 1; i >= 0; --i) {
        int still = 0, b;
        for (b = 0; x && b < x->nbundles && !still; ++b)
            still = ms_req_accepted(&x->bundles[b]) && !strcmp(x->bundles[b].id, g_active[i].id);
        if (still) continue;
        if (g_active[i].ndeact && (!ops || !ops->command)) continue;   /* kept until a pass can run its lines */
        ms_log("%s: requirements of %s stopped%s", phase, g_active[i].who,
               g_active[i].ndeact ? "; running its deactivate commands" : "");
        for (k = 0; k < g_active[i].ndeact; ++k)
            r.commands += ms_req_line(ops, phase, g_active[i].id, g_active[i].deact[k]);
        ms_stopped_set(g_active[i].id, 1);
        ms_active_drop(i);
    }
    if (!ops || !ops->read || !ops->set) {
        names = ms_held_names(1, NULL);
        if (r.needed) ms_log("%s: requirements %s NOT applied: the cvar system is unavailable", phase, names ? names : "");
        free(names);
        names = NULL;
        for (i = 0; i < g_nheld; ++i)
            if (g_held[i].needed) {
                g_held[i].state = -1;
                ms_req_set(&g_held[i].why, "the cvar system is unavailable");
            }
        r.not_live = r.needed;
        goto finish;
    }
    slots = g_nheld;
    changed = (unsigned char *)calloc((size_t)g_nheld + 1, 1);
    queued = (unsigned char *)calloc((size_t)g_nheld + 1, 1);
    restoring = (unsigned char *)calloc((size_t)g_nheld + 1, 1);
    refused = (unsigned char *)calloc((size_t)g_nheld + 1, 1);
    target = (char **)calloc((size_t)g_nheld + 1, sizeof(char *));
    if (!changed || !queued || !restoring || !refused || !target) {
        ms_log("%s: requirements NOT applied: out of memory", phase);
        for (i = 0; i < g_nheld; ++i) if (g_held[i].needed) { g_held[i].state = -1; ms_req_set(&g_held[i].why, "out of memory"); }
        r.not_live = r.needed;
        goto finish;
    }
    /* Phase 1: read every affected cvar, then set what differs. */
    for (i = 0; i < g_nheld; ++i) {
        ms_held *h = &g_held[i];
        char *now = NULL;
        int set;
        if (!h->needed && !h->tracked) continue;
        if (ops->read(ops->context, h->name, &now) != 1) {
            refused[i] = 1;
            if (h->needed) { h->state = -1; ms_req_set(&h->why, "the engine has no such cvar"); }
            else { sh_map_cvar_release(SH_CVAR_REQUIREMENT, h->name); h->tracked = h->owned = 0; }
            free(now);
            continue;
        }
        if (h->needed) {
            ms_req_set(&target[i], h->want);
            if (sh_map_cvar_same(now, h->want)) {
                h->tracked = sh_map_cvar_hold(SH_CVAR_REQUIREMENT, h->name, now, now, NULL, NULL) == 1;
                free(now); continue;
            }
        } else {
            /* Changed by someone else since: theirs. */
            restoring[i] = 1;
            ms_req_set(&target[i], sh_map_cvar_restore_to(SH_CVAR_REQUIREMENT, h->name, now));
            if (target[i] && sh_map_cvar_same(now, target[i])) { free(now); continue; }
        }
        if (!target[i]) set = 0;
        else if (h->needed) set = sh_map_cvar_hold(SH_CVAR_REQUIREMENT, h->name, now, target[i], ops->set, ops->context);
        else set = ops->set(ops->context, h->name, target[i]);
        if (set != SH_MODSERVE_GATE_SET && set != SH_MODSERVE_GATE_QUEUED) {
            refused[i] = 1;
            if (h->needed) { h->state = -1; ms_req_set(&h->why, target[i] ? ms_refusal(set) : "out of memory"); }
            else ms_log("%s: requirement release: %s could not be restored to \"%s\" (%s)", phase, h->name,
                        target[i] ? target[i] : "", target[i] ? ms_refusal(set) : "out of memory");
            free(now);
            continue;
        }
        changed[i] = 1;
        r.changed++;
        if (set == SH_MODSERVE_GATE_QUEUED) { queued[i] = 1; r.queued++; }
        if (h->needed) h->tracked = 1;
        if (h->needed && !h->owned) { free(h->original); h->original = now; now = NULL; h->owned = 1; }
        free(now);
    }
    /* A queued set reaches the cvar only when the command buffer runs: drain
     * it here, between the phases, so the registration that follows is never
     * asked to parse a name the engine still resolves the old way. */
    if (r.queued) {
        if (ops->drain && ops->drain(ops->context) == 1) r.drained = 1;
        else {
            names = ms_held_names(4, queued);
            ms_log("%s: requirement set%s %s queued but the command buffer could not be drained", phase,
                   r.queued > 1 ? "s" : "", names && names[0] ? names : "(restore)");
            free(names);
            names = NULL;
        }
    }
    /* Phase 2: the registration pass runs only against read-back values. */
    for (i = 0; i < g_nheld; ++i) {
        ms_held *h = &g_held[i];
        char *now = NULL;
        if (refused[i] || (!h->needed && !restoring[i])) continue;
        if (ops->read(ops->context, h->name, &now) != 1) {
            if (h->needed) { h->state = -1; ms_req_set(&h->why, "the engine has no such cvar"); }
            free(now);
            continue;
        }
        if (h->needed) {
            if (sh_map_cvar_same(now, h->want)) { h->state = 1; ms_req_set(&h->why, NULL); }
            else {
                char *why = sh_textf("the engine kept \"%s\"", now);
                h->state = -1;
                ms_req_set(&h->why, why ? why : "the engine kept another value");
                free(why);
            }
        } else if (target[i] && sh_map_cvar_same(now, target[i])) {
            if (changed[i]) ms_log("%s: requirement released: %s restored to %s (no active bundle needs it)", phase, h->name,
                                   target[i]);
            if (h->owned) r.restored++;
            sh_map_cvar_release(SH_CVAR_REQUIREMENT, h->name);
            h->tracked = h->owned = 0;
        }
        free(now);
    }
    for (i = 0; i < g_nheld; ++i) if (g_held[i].needed && g_held[i].state == 1) r.live++;
    r.not_live = r.needed - r.live;
    names = ms_held_names(3, changed);
    if (names && names[0])
        ms_log("%s: requirements applied: %s (%s)", phase, names,
               r.drained ? "queued, live after a command-buffer drain" : "set directly, live immediately");
    free(names);
    names = NULL;
    if (r.not_live) {
        names = ms_held_names(2, NULL);
        ms_log("%s: requirements %s are NOT live; the steps of bundles that need them are blocked", phase, names ? names : "");
        free(names);
        names = NULL;
        for (i = 0; i < g_nheld; ++i)
            if (g_held[i].needed && g_held[i].state != 1)
                ms_log("%s: requirement %s=%s (%s) is not live: %s", phase, g_held[i].name, g_held[i].want,
                       g_held[i].owner ? g_held[i].owner : "", g_held[i].why && g_held[i].why[0] ? g_held[i].why : "not read back");
    }
finish:
    /* Entries neither asked nor holding a displaced value are done. */
    for (i = g_nheld - 1; i >= 0; --i)
        if (!g_held[i].needed && !g_held[i].tracked) {
            ms_held_free(&g_held[i]);
            memmove(&g_held[i], &g_held[i + 1], sizeof *g_held * (size_t)(g_nheld - i - 1));
            g_nheld--;
        }
    /* Lines of bundles whose requirements start, after their cvars. */
    for (i = 0; x && i < x->nbundles; ++i) {
        ms_bundle *b = &x->bundles[i];
        ms_active *a;
        if (!ms_req_accepted(b)) continue;
        a = ms_active_find(b->id);
        if (!a) {
            int ran = 0;
            if (b->req_nact && (!ops || !ops->command)) {
                ms_log("%s: requirements: %s: %d activate command(s) wait for the command buffer", phase, ms_label(b),
                       b->req_nact);
                continue;
            }
            if (!ms_grow((void **)&g_active, &g_cactive, g_nactive + 1, sizeof *g_active)) continue;
            a = &g_active[g_nactive++];
            memset(a, 0, sizeof *a);
            strncpy_s(a->id, sizeof a->id, b->id, _TRUNCATE);
            ms_stopped_set(b->id, 0);
            if (b->req_nact) ms_log("%s: requirements of %s start; running its activate commands", phase, ms_label(b));
            for (k = 0; k < b->req_nact; ++k) ran += ms_req_line(ops, phase, b->id, b->req_act[k]);
            r.commands += ran;
            a->act_ran = ran;
            a->act_total = b->req_nact;
        }
        /* The current build's lines run when it stops. */
        ms_req_set(&a->who, ms_label(b));
        for (k = 0; k < a->ndeact; ++k) free(a->deact[k]);
        free(a->deact);
        a->deact = NULL;
        a->ndeact = 0;
        if (b->req_ndeact > 0 && (a->deact = (char **)calloc((size_t)b->req_ndeact, sizeof(char *))) != NULL)
            for (k = 0; k < b->req_ndeact; ++k) {
                a->deact[a->ndeact] = _strdup(b->req_deact[k]);
                if (a->deact[a->ndeact]) a->ndeact++;
            }
    }
    for (i = 0; x && i < x->nbundles; ++i)
        if (x->bundles[i].admitted && ms_req_needs(&x->bundles[i])) ms_req_mark_bundle(x, &x->bundles[i]);
    ReleaseSRWLockExclusive(&g_req_lock);
    sh_map_cvars_flush();
    free(changed);
    free(queued);
    free(restoring);
    free(refused);
    for (i = 0; target && i < slots; ++i) free(target[i]);
    free(target);
    if (out) *out = r;
    result = !r.needed ? 0 : r.not_live ? -1 : 1;
    return result;
}

int sh_modserve_requirements_check(const sh_modserve_gate_ops *ops, const char *phase, sh_modserve_gates *out)
{
    sh_modserve_gates r;
    int result = sh_modserve_requirements_apply(ops, phase, &r);
    if (result == 1 && !r.changed) {
        char *names;
        AcquireSRWLockShared(&g_req_lock);
        names = ms_held_names(1, NULL);
        ReleaseSRWLockShared(&g_req_lock);
        ms_log("%s: requirements live: %s (unchanged since the last pass)", phase ? phase : "plan", names ? names : "");
        free(names);
    }
    if (out) *out = r;
    return result;
}

int sh_modserve_plan_block_unmet(sh_modserve_plan *plan, const sh_modserve_gates *gates)
{
    const ms_index *x = g_index;
    int i, n = 0;
    (void)gates;
    if (!plan || !x) return 0;
    for (i = 0; i < plan->count; ++i) {
        sh_modserve_step *s = &plan->steps[i];
        /* The gates of the build that serves the step's path for the open map (ms_scoped), not of the static
         * winner, which with two builds installed can be the build the map does not use (req_off). */
        int g = ms_scoped(x, s->file);
        const ms_bundle *b = ms_gate_of(x, &x->files[g >= 0 ? g : s->file]);
        /* A step registered while its requirements were live stays ready. A mod whose cvar lost to another mod
         * the map uses is still served (only its value is not applied), and a mod the map does not declare
         * registers its rows without its requirements (req_off): nothing of it waits. */
        if (ms_req_needs(b) && !InterlockedCompareExchange((volatile LONG *)&b->req_lost_to, 0, 0) &&
            !InterlockedCompareExchange((volatile LONG *)&b->req_off, 0, 0) &&
            !InterlockedCompareExchange((volatile LONG *)&b->req_live, 0, 0) && !s->blocked &&
            ms_serving_file(x, s->file)->reg_state != 1) {
            s->blocked = b->req_cause && b->req_cause[0] ? b->req_cause : "requirements are not live";
            plan->blocked++;
            n++;
        }
    }
    return n;
}

int sh_modserve_plan_run_gated(sh_modserve_plan *plan, const sh_modserve_engine_ops *ops,
                               const sh_modserve_gate_ops *gates, const char *phase, sh_modserve_gates *out)
{
    sh_modserve_gates r;
    if (out) memset(out, 0, sizeof *out);
    if (!plan || !g_index) return -1;
    if (!plan->count) return 0;
    /* Phases 1 and 2 (set, then verify after any drain) finish before the
     * plan's first DeclRegisterFile. */
    sh_modserve_requirements_apply(gates, phase, &r);
    sh_modserve_plan_block_unmet(plan, &r);
    if (out) *out = r;
    return sh_modserve_plan_run(plan, ops, phase);
}

int sh_modserve_requirements_report(sh_modserve_line_fn fn, void *context)
{
    const ms_index *x = g_index;
    int i, k, lines = 0, any = 0;
    if (!fn) return 0;
    AcquireSRWLockShared(&g_req_lock);
    for (i = 0; x && i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        const ms_active *a;
        int off, stopped;
        const char *scope_why;
        char *lost;
        if (!b->admitted || !b->req_text || (!b->req_ncvars && !b->req_nact && !b->req_ndeact)) continue;
        any = 1;
        a = ms_active_find(b->id);
        /* Each line is this bundle's own state for the open map: another
         * mod holding the same value does not make an inactive one live. */
        lost = b->req_lost_to ? ms_req_lost_text(x, b) : NULL;
        off = !b->req_lost_to && InterlockedCompareExchange((volatile LONG *)&b->req_off, 0, 0);
        stopped = !a && ms_stopped_find(b->id) >= 0;
        scope_why = sh_modserve_scope_map_open() ? "the open map does not use it" : "no map is open";
        for (k = 0; k < b->req_ncvars; ++k) {
            const ms_held *h = ms_held_find(b->req_cvars[k].name);
            const char *state;
            char *why;
            if (b->req_lost_to) state = "refused", why = sh_textf(" (%s)", lost ? lost : "a cvar lost a conflict");
            else if (off) {
                state = "not active for this map";
                if (h && h->needed && h->state == 1 && sh_map_cvar_same(h->want, b->req_cvars[k].value))
                    why = sh_textf(" (%s; the cvar has this value because %s asks it)", scope_why, h->owner ? h->owner : "");
                else if (h && h->owned && !h->needed)
                    why = sh_textf(" (%s; restored to \"%s\" at the next editor pass or map load)", scope_why,
                                   h->original ? h->original : "");
                else if (stopped)
                    why = sh_textf(" (%s; restored: the cvar is back at the value it displaced)", scope_why);
                else why = sh_textf(" (%s)", scope_why);
            } else if (!h || !h->needed || !sh_map_cvar_same(h->want, b->req_cvars[k].value) || h->state == 0)
                state = "not applied yet", why = _strdup(" (the next editor pass or map load applies it)");
            else if (h->state == 1) state = "live", why = _strdup("");
            else state = "NOT live", why = sh_textf(" (%s; its steps are blocked)", h->why ? h->why : "");
            ms_say(fn, context, "requirements: %s: cvar %s=%s: %s%s", ms_label(b),
                        b->req_cvars[k].name, b->req_cvars[k].value, state, why ? why : "");
            free(why);
            lines++;
        }
        for (k = 0; k < b->req_nact; ++k) {
            const char *state = b->req_lost_to ? "not run (a cvar lost a conflict)"
                              : a ? (k < a->act_ran ? "ran" : "NOT run")
                              : off ? (stopped ? "ran, then stopped (not active for this map)" : "not run (not active for this map)")
                              : "runs at the next editor pass or map load";
            ms_say(fn, context, "requirements: %s: activate command \"%s\": %s", ms_label(b),
                        b->req_act[k], state);
            lines++;
        }
        for (k = 0; k < b->req_ndeact; ++k) {
            ms_say(fn, context, "requirements: %s: deactivate command \"%s\": %s", ms_label(b),
                        b->req_deact[k], stopped ? "ran when it stopped" : "runs when the mod stops");
            lines++;
        }
        free(lost);
    }
    for (i = 0; i < g_nheld; ++i)
        if (!g_held[i].needed && g_held[i].owned) {
            ms_say(fn, context, "requirements: %s is restored to \"%s\" at the next editor pass or "
                        "map load (no installed mod needs it)", g_held[i].name, g_held[i].original ? g_held[i].original : "");
            lines++;
        }
    for (i = 0; i < g_nactive; ++i) {
        int still = 0, b;
        for (b = 0; x && b < x->nbundles && !still; ++b)
            still = ms_req_accepted(&x->bundles[b]) && !strcmp(x->bundles[b].id, g_active[i].id);
        if (still) continue;
        ms_say(fn, context, "requirements: %s stopped; its %d deactivate command(s) run at the next "
                    "editor pass or map load", g_active[i].who, g_active[i].ndeact);
        lines++;
    }
    ReleaseSRWLockShared(&g_req_lock);
    if (!any && !lines) { fn(context, "requirements: none (no installed mod sets a cvar or runs a command)"); lines++; }
    return lines;
}

#ifdef SH_MODSERVE_TESTING
/* Forget the held cvars and the lines that ran, without restoring anything. */
void sh_modserve_test_reset_gates(void)
{
    int i;
    AcquireSRWLockExclusive(&g_req_lock);
    for (i = g_nactive - 1; i >= 0; --i) ms_active_drop(i);
    for (i = 0; i < g_nheld; ++i) {
        sh_map_cvar_release(SH_CVAR_REQUIREMENT, g_held[i].name);
        ms_held_free(&g_held[i]);
    }
    g_nheld = 0;
    g_nstopped = 0;
    ReleaseSRWLockExclusive(&g_req_lock);
}
unsigned sh_modserve_test_gates_owned(void)
{
    int i;
    unsigned n = 0;
    for (i = 0; i < g_nheld; ++i) n += g_held[i].owned ? 1u : 0u;
    return n;
}
#endif

/* ------------------------------------------------------------------ queries */

int sh_modserve_refusal_version(void)
{
    return (int)InterlockedCompareExchange(&g_refusal_version, 0, 0);
}

int sh_modserve_root_lacks(const char *salt, const char *name)
{
    const ms_index *x = g_index;
    char lower_salt[SH_MODMANIFEST_SALT_CAP], *lower;
    int at, lacks;
    if (!x || !salt || !salt[0] || !name || !name[0]) return 0;
    strncpy_s(lower_salt, sizeof lower_salt, salt, _TRUNCATE);
    ms_lower(lower_salt);
    if ((at = ms_salt_in(x, lower_salt, NULL, "")) < 0) return 0;   /* no folder here: the whole row stands in */
    if (!(lower = _strdup(name))) return 0;
    ms_lower(lower);
    /* The asset rule's own test (sh_modserve_row_served_for: the folder carries it or the index resolves it), with
     * the stand-ins left out: they are what a lacking name is given, never what it has. */
    lacks = !ms_bundle_carries(x, at, lower) && !ms_row_name_resolves_here(x, lower);
    if (!lacks && x->refusals) {
        const ms_bundle *b = &x->bundles[at];
        int i;
        for (i = b->first_file; i < b->first_file + b->file_count; ++i) {
            const ms_file *f = &x->files[i];
            if (f->withdrawn && (f->placeable_encounter ||
                (f->withdrawn == 1 && ms_is_type(f->ptype, "entityDef"))) && f->pname && !_stricmp(f->pname, lower)) {
                lacks = SH_MODMANIFEST_LOCAL_REFUSED;
                break;
            }
            if (f->is_sedef && f->withdrawn == 1) {
                size_t len = 0;
                char def[512], *t = ms_reg_text(f, &len);
                int match = t && sh_modregistry_decl_string(t, len, "entityDef", def, sizeof def) && !_stricmp(def, lower);
                if (t) HeapFree(GetProcessHeap(), 0, t);
                if (match) { lacks = SH_MODMANIFEST_LOCAL_REFUSED; break; }
            }
        }
    }
    free(lower);
    return lacks;
}

int sh_modserve_salt_installed(const char *salt)
{
    const ms_index *x = g_index;
    int i;
    if (!x || !salt || !salt[0]) return 0;
    for (i = 0; i < x->nbundles; ++i)
        if (!x->bundles[i].place && x->bundles[i].id && !_stricmp(x->bundles[i].id, salt))
            return x->bundles[i].stale_files ? SH_MODMANIFEST_LOCAL_STALE : 1;
    return 0;
}

int sh_modserve_bundle_state(const char *bundle_hash, char **cause)
{
    const ms_index *x = g_index;
    int b;
    if (!x) return 0;
    b = ms_bundle_describe(x, bundle_hash, 1);
    if (b >= 0) return 1;
    b = ms_bundle_describe(x, bundle_hash, 0);
    if (b < 0) return 0;
    if (cause) { free(*cause); *cause = _strdup(x->bundles[b].cause ? x->bundles[b].cause : ""); }
    return -1;
}

/* The served file a placed name (lowercase) resolves to: an entityDef of that name, else any served decl of
 * that name, else a module instance's moduleName (a snapModule decl is a raw file named by its own path).
 * -1 when no admitted bundle provides it. */
static int ms_name_file(const ms_index *x, const char *lower)
{
    int f = ms_provider(x, "entitydef", lower), k, m, nm;
    char *keys[2];
    for (k = 0; f < 0 && k < x->nfiles; ++k)
        if (x->files[k].served && x->files[k].pname && !strcmp(x->files[k].pname, lower) &&
            (x->files[k].is_decl || (x->files[k].ptype && !strcmp(x->files[k].ptype, "snapModule")))) f = k;
    /* A model an entity's edit state names (renderModelInfo.model, a .lwo or .bmodel path) is provided under
     * its cooked request, or generated/model/ for an md6 collision model (sh_mb_model_keys). */
    nm = f < 0 ? sh_mb_model_keys(lower, keys, 2) : 0;
    for (m = 0; f < 0 && m < nm; ++m) {
        ms_lower(keys[m]);
        f = ms_provider(x, "model", keys[m]);
        for (k = 0; f < 0 && k < x->nfiles; ++k)
            if (x->files[k].served && !strcmp(x->files[k].request, keys[m])) f = k;
    }
    sh_mb_requests_free(keys, nm);
    return f;
}

int sh_modserve_static_model_same(const char *request, const char *list_name)
{
    char *keys[2];
    int n, m, same = 0;
    if (!request || !list_name) return 0;
    if (!_stricmp(request, list_name)) return 1;
    n = sh_mb_model_keys(list_name, keys, 2);
    for (m = 0; m < n && !same; ++m) same = keys[m] && !_stricmp(keys[m], request);
    sh_mb_requests_free(keys, n);
    return same;
}

/* A name a manifest row lists resolves when the placed-name rule finds it (ms_name_file), any served file
 * provides it under any type, or it is a served request path. Saved rows hold placed names; mod.json rows hold
 * every provided name. */
static int ms_row_name_resolves(const ms_index *x, const char *lower);

/* ms_row_name_resolves without the stand-in compositions (ms_standin_supplement). */
static int ms_row_name_resolves_here(const ms_index *x, const char *lower)
{
    int k, f = ms_name_file(x, lower);
    if (f >= 0 && !ms_standin_supplement(x, x->files[f].bundle)) return 1;
    for (k = 0; k < x->nfiles; ++k)
        if (x->files[k].served && x->files[k].pname && !strcmp(x->files[k].pname, lower) &&
            !ms_standin_supplement(x, x->files[k].bundle))
            return 1;
    if (x->slots && (f = ms_find(x->slots, x->mask, lower)) >= 0 && f < x->nfiles &&
        !ms_standin_supplement(x, x->files[f].bundle))
        return 1;
    return 0;
}

static int ms_row_name_resolves(const ms_index *x, const char *lower)
{
    int k;
    if (ms_name_file(x, lower) >= 0) return 1;
    for (k = 0; k < x->nfiles; ++k)
        if (x->files[k].served && x->files[k].pname && !strcmp(x->files[k].pname, lower)) return 1;
    return x->slots && ms_find(x->slots, x->mask, lower) >= 0;
}

/* 1 when bundle `b` carries `lower` (a placed name or a request path). */
static int ms_bundle_carries(const ms_index *x, int b, const char *lower)
{
    int k, m, hit = 0;
    char *keys[2];
    const ms_bundle *bd = &x->bundles[b];
    int model = sh_mb_model_keys(lower, keys, 2);
    for (m = 0; m < model; ++m) ms_lower(keys[m]);
    for (k = bd->first_file; !hit && k < bd->first_file + bd->file_count; ++k) {
        const ms_file *f = &x->files[k];
        if ((f->pname && !strcmp(f->pname, lower)) || !strcmp(f->request, lower)) hit = 1;
        for (m = 0; !hit && m < model; ++m) if (!strcmp(f->request, keys[m])) hit = 1;
    }
    sh_mb_requests_free(keys, model);
    return hit;
}

/* The composition hash of no unit for `salt` (modmanifest.c sh_modmanifest_composition_hash with a count of 0):
 * SHA-256 of "snapmap-plus/composition/1\n1\n", the namespace and "\n". 0 when it cannot be made. */
static int ms_none_hash(const char *salt, char out[SH_MODMANIFEST_HASH_CAP])
{
    char text[64];
    int n = _snprintf_s(text, sizeof text, _TRUNCATE, "snapmap-plus/composition/1\n1\n%s\n", salt);
    if (n <= 0) return 0;
    sh_mb_sha256_hex(text, (size_t)n, out);
    return 1;
}

/* 1 when bundle `b` is a stand-in composition (a row of no units, named by the composition hash of none) that
 * supplements the root folder of its salt: the stand-ins of the names a local row lists and its folder lacks. */
static int ms_standin_supplement(const ms_index *x, int b)
{
    char none[SH_MODMANIFEST_HASH_CAP];
    const ms_bundle *bd = &x->bundles[b];
    return bd->place && !strcmp(bd->place, SH_MODSERVE_CONTENT) && bd->id && bd->hash && ms_none_hash(bd->id, none) &&
           !_stricmp(bd->hash, none);
}

/* The admitted bundle of `salt` at `hash` (NULL: any hash) in the area `place` ("" the root, SH_MODSERVE_CONTENT the
 * compositions), or -1. */
static int ms_salt_in(const ms_index *x, const char *salt, const char *hash, const char *place)
{
    int i;
    for (i = 0; x && i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        if (!b->admitted || !b->id || strcmp(b->id, salt) || !b->hash) continue;
        if (hash && _stricmp(b->hash, hash)) continue;
        if (!place[0]) { if (b->place) continue; }
        else if (!b->place || _stricmp(b->place, place)) continue;
        return i;
    }
    return -1;
}

/* The row resolver (modserve.h): the build that serves a row: a pinned row's composition; a local row's root
 * folder of the salt at the row's hash, else at any build (the player's own map follows the folder), else (no local
 * folder of the salt) its stand-in composition. -1 when none: the row is missing. */
static int ms_row_build(const ms_index *x, const sh_modmanifest_row *row)
{
    char salt[SH_MODMANIFEST_SALT_CAP];
    int at = -1;
    if (!x || !row || !sh_salt_valid(row->salt, strlen(row->salt))) return -1;
    strcpy_s(salt, sizeof salt, row->salt);
    ms_lower(salt);
    /* A pinned row is served by its composition only: a local mod never stands in for a map's units
     * (modcache.h). */
    if (row->pinned) return ms_salt_in(x, salt, row->build, SH_MODSERVE_CONTENT);
    if (row->build[0]) at = ms_salt_in(x, salt, row->build, "");
    if (at >= 0) return at;
    if ((at = ms_salt_in(x, salt, NULL, "")) >= 0) return at;
    /* A local row whose namespace no local folder serves (the author's map opened on another computer, the mod
     * folder deleted) plays with its objects stood in: the content cache's stand-in composition of its salt,
     * named by the composition hash of none (modcache.h). */
    {
        char none[SH_MODMANIFEST_HASH_CAP];
        if (ms_none_hash(salt, none)) return ms_salt_in(x, salt, none, SH_MODSERVE_CONTENT);
    }
    return -1;
}

void sh_modserve_bundle_ref_free(sh_modserve_bundle_ref *ref)
{
    if (!ref) return;
    free(ref->name);
    free(ref->folder);
    free(ref->place);
    ref->name = ref->folder = ref->place = NULL;
}

static int ms_ref_fill(const ms_bundle *b, sh_modserve_bundle_ref *out)
{
    if (!out) return 1;
    memset(out, 0, sizeof *out);
    strncpy_s(out->id, sizeof out->id, b->id, _TRUNCATE);
    strncpy_s(out->hash, sizeof out->hash, b->hash, _TRUNCATE);
    out->name = _strdup(b->name ? b->name : "");
    out->folder = _strdup(b->folder ? b->folder : "");
    out->place = _strdup(b->place ? b->place : "");
    out->size = (unsigned long long)b->total;
    if (out->name && out->folder && out->place) return 1;
    sh_modserve_bundle_ref_free(out);
    return 0;
}

int sh_modserve_row_build(const sh_modmanifest_row *row, sh_modserve_bundle_ref *out)
{
    const ms_index *x = g_index;
    int at = ms_row_build(x, row);
    if (out) memset(out, 0, sizeof *out);
    if (at < 0) return 0;
    return ms_ref_fill(&x->bundles[at], out);
}

/* The asset rule (modserve.h): a row is served by the build sh_modserve_row_build
 * names when every name it lists resolves, in that build or through the
 * serving index. */
int sh_modserve_row_served_for(const sh_modmanifest_row *row, const char *subject, char **cause)
{
    const ms_index *x = g_index;
    char salt[SH_MODMANIFEST_SALT_CAP];
    const char *what = subject && subject[0] ? subject : "map", *title;
    int i, declared, skipped = -1, absent = 0;
    size_t k;
    ms_text missing = { NULL, 0, 0, 0 };
    if (!row || !sh_salt_valid(row->salt, strlen(row->salt))) {
        ms_set_cause(cause, "This %s names a mod this version does not read.", what);
        return SH_MODSERVE_ROW_MISSING;
    }
    strcpy_s(salt, sizeof salt, row->salt);
    ms_lower(salt);
    declared = ms_row_build(x, row);
    /* A folder of the salt that was skipped: the one at the row's hash, else,
     * when no folder of the salt serves at all, any. */
    if (declared < 0 && x) {
        int at_hash = -1, any = -1, serving = 0;
        for (i = 0; i < x->nbundles; ++i) {
            const ms_bundle *b = &x->bundles[i];
            if (!b->id || strcmp(b->id, salt)) continue;
            if (b->admitted) serving = 1;
            else if (at_hash < 0 && b->hash && !_stricmp(b->hash, row->build)) at_hash = i;
            else if (any < 0) any = i;
        }
        skipped = at_hash >= 0 ? at_hash : serving ? -1 : any;
    }
    {
        const ms_bundle *b = declared >= 0 ? &x->bundles[declared] : skipped >= 0 ? &x->bundles[skipped] : NULL;
        title = b && b->name && b->name[0] ? b->name : row->name && row->name[0] ? row->name : "";
        for (i = 0; !*title && x && i < x->nbundles; ++i) {
            const ms_bundle *other = &x->bundles[i];
            if (other->id && !strcmp(other->id, salt) && other->name) title = other->name;
        }
    }
    if (declared < 0) {
        if (skipped >= 0)
            ms_set_cause(cause, "This %s uses %s, which is installed but cannot be used: %s.", what, title,
                         x->bundles[skipped].cause ? x->bundles[skipped].cause : "its folder was skipped");
        else if (title[0]) ms_set_cause(cause, "This %s uses %s, which is not installed.", what, title);
        else ms_set_cause(cause, "This %s uses a mod that is not installed.", what);
        return SH_MODSERVE_ROW_MISSING;
    }
    for (k = 0; k < row->name_count; ++k) {
        char *lower;
        int found;
        if (!row->names || !row->names[k] || !row->names[k][0]) continue;
        if (!(lower = _strdup(row->names[k]))) { absent++; continue; }
        ms_lower(lower);
        found = ms_bundle_carries(x, declared, lower) || ms_row_name_resolves(x, lower);
        free(lower);
        if (found) continue;
        if (absent < 3) {
            /* Named under the mod, never by its salt: "mods/<salt>/x" reads "x". */
            const char *shown = row->names[k];
            size_t sl = strlen(salt);
            if (!_strnicmp(shown, "mods/", 5) && !_strnicmp(shown + 5, salt, sl) && shown[5 + sl] == '/' && shown[6 + sl])
                shown += 6 + sl;
            if (absent) ms_text_put(&missing, ", ", 2);
            ms_text_put(&missing, shown, strlen(shown));
        }
        absent++;
    }
    if (!absent) { free(missing.p); return SH_MODSERVE_ROW_SERVED; }
    ms_text_put(&missing, "", 1);
    {
        char more[48] = "";
        if (absent > 3) _snprintf_s(more, sizeof more, _TRUNCATE, " and %d more", absent - 3);
        ms_set_cause(cause, "%s is installed but does not provide %s%s, which this %s uses.", title,
                     missing.p && !missing.oom ? missing.p : "some of its names", more, what);
    }
    free(missing.p);
    return SH_MODSERVE_ROW_INCOMPLETE;
}

int sh_modserve_row_served(const sh_modmanifest_row *row, char **cause)
{
    return sh_modserve_row_served_for(row, "map", cause);
}

/* A served file, as the open map serves its path: the build the map declares
 * among several of one salt (ms_scope_compute), else the static winner. */
static int ms_scoped_or(const ms_index *x, int f)
{
    int g;
    if (f < 0) return f;
    g = ms_scoped(x, f);
    return g >= 0 ? g : f;
}

/* Identical stock pointers can share a serving path. Follow this build's own copy when recording its dependencies. */
static int ms_placed_need(const ms_index *x, int provider, int bundle)
{
    int selected = ms_scoped_or(x, provider), k;
    const ms_file *active, *winner;
    if (selected < 0) return selected;
    active = &x->files[selected];
    if (active->bundle == bundle || !ms_surface(active) || !active->blob) return selected;
    winner = &x->files[provider];
    for (k = -1; k < winner->alt_count; ++k) {
        int at = k < 0 ? provider : x->alts[winner->alt_first + k];
        const ms_file *own = &x->files[at];
        if (own->bundle == bundle && ms_surface(own) && own->blob &&
            !strcmp(own->blob, active->blob) && !_stricmp(own->stock, active->stock)) return at;
    }
    return selected;
}

int sh_modserve_root_carries(const char *salt, const char *name)
{
    const ms_index *x = g_index;
    char *lower;
    int b, hit = 0;
    if (!x || !salt || !name) return -1;
    if (!(lower = _strdup(name))) return -1;
    ms_lower(lower);
    for (b = 0; b < x->nbundles && !hit; ++b)
        hit = x->bundles[b].admitted && x->bundles[b].root_build && x->bundles[b].id && !strcmp(x->bundles[b].id, salt) &&
              ms_bundle_carries(x, b, lower);
    free(lower);
    return hit;
}

static int ms_placed_bundles(const char *const *names, size_t count, sh_modserve_closure_fn visit, void *context,
                             char (*hashes)[SH_MODSERVE_HASH_HEX + 1], int cap, int needed_roots)
{
    const ms_index *x = g_index;
    unsigned char *seen_file, *seen_bundle;
    int *queue, nq = 0, qh = 0, roots, k, found = 0;
    size_t i;
    if (!x || !names || !count) return 0;
    seen_file = (unsigned char *)calloc((size_t)x->nfiles + 1, 1);
    seen_bundle = (unsigned char *)calloc((size_t)x->nbundles + 1, 1);
    queue = (int *)malloc(sizeof(int) * ((size_t)x->nfiles + 1));
    if (!seen_file || !seen_bundle || !queue) { free(seen_file); free(seen_bundle); free(queue); return -1; }
    /* The placed names, each reported with the bundle that provides it. */
    for (i = 0; i < count; ++i) {
        char *lower;
        int f;
        const ms_bundle *b;
        if (!names[i] || !(lower = _strdup(names[i]))) continue;
        ms_lower(lower);
        f = ms_scoped_or(x, ms_name_file(x, lower));
        free(lower);
        if (f < 0 || ms_doom_shadow(&x->files[f])) continue;
        b = &x->bundles[x->files[f].bundle];
        if (visit) visit(context, b->id, b->hash, (unsigned long long)b->total, names[i]);
        if (!seen_file[f]) { seen_file[f] = 1; queue[nq++] = f; }
    }
    /* Bundles the closure of their needs reaches. With `needed_roots`, a need that leaves its file's mod is
     * reported as a root of the mod it reaches: that mod's row names the needed file as the row of the first names
     * what the map places, so each row asks its mod for exactly what the map uses of it. */
    roots = nq;
    while (qh < nq) {
        const ms_file *f = &x->files[queue[qh++]];
        if (!seen_bundle[f->bundle]) {
            const ms_bundle *b = &x->bundles[f->bundle];
            seen_bundle[f->bundle] = 1;
            if (hashes && found < cap) strcpy_s(hashes[found], SH_MODSERVE_HASH_HEX + 1, b->hash);
            if (visit && qh > roots) visit(context, b->id, b->hash, (unsigned long long)b->total, NULL);
            found++;
        }
        for (k = 0; k < f->need_count; ++k) {
            int p = ms_placed_need(x, x->needs[f->need_first + k].file, f->bundle);
            if (p < 0 || ms_doom_shadow(&x->files[p])) continue;
            if (visit && needed_roots && x->files[p].bundle != f->bundle && x->files[p].pname && x->files[p].pname[0]) {
                const ms_bundle *b = &x->bundles[x->files[p].bundle];
                visit(context, b->id, b->hash, (unsigned long long)b->total, x->files[p].pname);
            }
            if (!seen_file[p]) { seen_file[p] = 1; queue[nq++] = p; }
        }
    }
    free(seen_file); free(seen_bundle); free(queue);
    return found;
}

int modserve_bundles_for_names(const char *const *names, int count,
                              char (*hashes)[SH_MODSERVE_HASH_HEX + 1], int cap)
{
    return count > 0 ? ms_placed_bundles(names, (size_t)count, NULL, NULL, hashes, cap, 0) : 0;
}

size_t modserve_bundles_for_names_visit(const char *const *names, size_t count,
                                       sh_modserve_closure_fn visit, void *context)
{
    int n = visit ? ms_placed_bundles(names, count, visit, context, NULL, 0, 0) : 0;
    return n > 0 ? (size_t)n : 0;
}

size_t modserve_roots_for_names_visit(const char *const *names, size_t count,
                                      sh_modserve_closure_fn visit, void *context)
{
    int n = visit ? ms_placed_bundles(names, count, visit, context, NULL, 0, 1) : 0;
    return n > 0 ? (size_t)n : 0;
}

void sh_modserve_get_stats(sh_modserve_stats *out)
{

    const ms_index *x = g_index;
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (x) {
        out->bundles_seen = x->nbundles;
        out->bundles_admitted = x->admitted;
        out->files = x->served_files;
        out->keys = x->nkeys;
        out->conflicts = x->conflicts;
        out->conflicts_composed = x->composed;
        out->shadows = x->shadows;
        out->build_ms = x->build_ms;
    }
    out->opens_served = (unsigned long)g_opens_served;
    out->open_failures = (unsigned long)g_open_failures;
    out->probe_claims = (unsigned long)g_probe_claims;
    out->cache_hits = (unsigned long)g_cache_hits;
    out->editor_rows_registered = (int)g_modserve_editor_ok;
    out->editor_rows_failed = (int)g_modserve_editor_failed;
}

int sh_modserve_conflict_info(const char *request, sh_modserve_conflict *out)
{
    const ms_index *x = g_index;
    char *key;
    const char *k;
    const ms_conflict *c;
    const ms_file *f;
    if (out) memset(out, 0, sizeof *out);
    if (!x || !request || !x->nconflict_list || !(key = _strdup(request))) return 0;
    ms_lower(key);
    k = key;
    c = (const ms_conflict *)bsearch(&k, x->conflict_list, (size_t)x->nconflict_list, sizeof *c, ms_conflict_cmp);
    free(key);
    if (!c) return 0;
    if (out) {
        int p = ms_scoped(x, c->winner);
        f = &x->files[p >= 0 ? p : c->winner];
        out->game = p < 0;
        out->request = c->request;
        out->providers = c->providers ? c->providers : "";
        out->reason = c->reason ? c->reason : "";
        out->served_id = x->bundles[f->bundle].id;
        out->served_hash = x->bundles[f->bundle].hash;
        out->count = c->count;
        if (sh_modserve_scope_enabled()) {
            size_t blen = 0;
            out->composed = p >= 0 && ms_body_of(f, &blen) != NULL;
            if (p >= 0) out->reason = g_why_text[x->files[c->winner].scope_why];
        } else out->composed = c->composed;
        out->withdrawn = f->withdrawn != 0;
    }
    return 1;
}

void sh_modserve_each_bundle(sh_modserve_bundle_fn fn, void *context)
{
    const ms_index *x = g_index;
    int i;
    if (!x || !fn) return;
    for (i = 0; i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        fn(context, b->id && b->id[0] ? b->id : b->folder, b->hash ? b->hash : "",
           b->admitted, b->cause, b->file_count, b->place != NULL);
    }
}

/* Root folders before compositions, then salt, then folder. */
static const ms_index *g_extra_order_index;
static int ms_extra_order(const void *a, const void *b)
{
    const ms_bundle *x = &g_extra_order_index->bundles[*(const int *)a];
    const ms_bundle *y = &g_extra_order_index->bundles[*(const int *)b];
    int c;
    if ((x->place == NULL) != (y->place == NULL)) return x->place ? 1 : -1;
    c = strcmp(x->id ? x->id : "", y->id ? y->id : "");
    if (!c) c = _stricmp(x->folder ? x->folder : "", y->folder ? y->folder : "");
    return c;
}

static int ms_each_extra(sh_modserve_extra_fn fn, void *context, int local)
{
    static SRWLOCK order_lock = SRWLOCK_INIT;
    const ms_index *x = g_index;
    int *order, n = 0, i;
    if (!x || !fn) return 0;
    order = (int *)malloc(sizeof(int) * (size_t)(x->nbundles ? x->nbundles : 1));
    if (!order) return -1;
    for (i = 0; i < x->nbundles; ++i)
        if (x->bundles[i].admitted && x->bundles[i].extra && (!local || !x->bundles[i].place)) order[n++] = i;
    /* qsort has no context argument; the lock keeps the comparator's index
     * pointer to one caller at a time. */
    AcquireSRWLockExclusive(&order_lock);
    g_extra_order_index = x;
    if (n > 1) qsort(order, (size_t)n, sizeof(int), ms_extra_order);
    g_extra_order_index = NULL;
    ReleaseSRWLockExclusive(&order_lock);
    for (i = 0; i < n; ++i) {
        const ms_bundle *b = &x->bundles[order[i]];
        fn(context, b->id ? b->id : b->folder, b->hash ? b->hash : "", b->place != NULL, b->extra);
    }
    free(order);
    return n;
}

int sh_modserve_each_bundle_extra(sh_modserve_extra_fn fn, void *context)
{
    return ms_each_extra(fn, context, 0);
}

int sh_modserve_each_local_editor(sh_modserve_extra_fn fn, void *context)
{
    return ms_each_extra(fn, context, 1);
}

int sh_modserve_each_bundle_registries(sh_modserve_registries_fn fn, void *context)
{
    const ms_index *x = g_index;
    int i, n = 0;
    if (!x || !fn) return 0;
    for (i = 0; i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        if (!b->admitted || !b->hash) continue;
        fn(context, b->id ? b->id : b->folder, b->hash, b->registries);
        n++;
    }
    return n;
}

void sh_modserve_each_served(sh_modserve_file_fn fn, void *context)
{
    const ms_index *x = g_index;
    int i;
    if (!x || !fn) return;
    for (i = 0; i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        const ms_bundle *b = &x->bundles[f->bundle];
        if (!f->served || f->withdrawn || !b->admitted) continue;
        fn(context, f->request, f->size, b->id ? b->id : b->folder, b->hash ? b->hash : "");
    }
}

/* Each path's file as the open map serves it (sh_modserve_each_served_here). */
void sh_modserve_each_served_here(sh_modserve_file_fn fn, void *context)
{
    const ms_index *x = g_index;
    int i, s;
    if (!x || !fn) return;
    for (i = 0; i < x->nfiles; ++i) {
        const ms_file *f;
        const ms_bundle *b;
        if (!x->files[i].served || x->files[i].withdrawn || !x->bundles[x->files[i].bundle].admitted) continue;
        if ((s = ms_scoped(x, i)) < 0) continue;   /* nothing serves the path in this scope */
        f = &x->files[s];
        b = &x->bundles[f->bundle];
        fn(context, f->request, f->size, b->id ? b->id : b->folder, b->hash ? b->hash : "");
    }
}

int sh_modserve_script_files(const char *salt, sh_modserve_script_fn fn, void *context)
{
    const ms_index *x = g_index;
    char prefix[64];
    size_t pl;
    int i, n = 0;
    if (!x || !salt || !salt[0] || strlen(salt) > 32) return 0;
    _snprintf_s(prefix, sizeof prefix, _TRUNCATE, "mods/%s/scripts/", salt);
    ms_lower(prefix);
    pl = strlen(prefix);
    for (i = 0; i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i], *e;
        const ms_index *ex = NULL;
        /* Each request once, at its key file; the scope picks the build. */
        if (f->alt_of >= 0 || f->registry || !f->ptype || strcmp(f->ptype, "script") || strncmp(f->request, prefix, pl))
            continue;
        e = ms_lookup_file(&ex, f->request);
        if (!e || ex != x || e->stock || !e->blob || !x->bundles[e->bundle].admitted) continue;
        if (fn) fn(context, e->request + pl, e->request, e->size, e->blob, x->bundles[e->bundle].hash ? x->bundles[e->bundle].hash : "");
        n++;
    }
    return n;
}

/* The bundle has cvar requirements and they are all live. */
static int ms_gates_live_for(const ms_index *x, const ms_file *f)
{
    const ms_bundle *b = ms_gate_of(x, f);
    return ms_req_needs(b) && InterlockedCompareExchange((volatile LONG *)&b->req_live, 0, 0);
}

/* What the engine holds for this file may not be the bundle's: never opened through the provider (and not
 * settled by the previous table), or first opened before the bundle's requirement gates were live and live now. */
static int ms_stale(const ms_index *x, const ms_file *f)
{
    if (!InterlockedCompareExchange((volatile LONG *)&f->opens, 0, 0)) return !f->settled;
    return InterlockedCompareExchange((volatile LONG *)&f->opened_ungated, 0, 0) && ms_gates_live_for(x, f);
}

/* Early decls: a shadow the engine parsed before the provider was published holds the game's bytes. Offered:
 * winners of admitted bundles that shadow a stock decl, never opened through the provider, never tried, not
 * withdrawn; restored stock decls are not offered. */
int sh_modserve_each_unopened_shadow(sh_modserve_unopened_fn fn, void *context)
{
    const ms_index *x = g_index;
    int rank, i, visited = 0;
    if (!x || !fn) return 0;
    for (rank = 0; rank <= SH_MODSERVE_RANK_MAX; ++rank)
        for (i = 0; i < x->nfiles; ++i) {
            ms_file *f = (ms_file *)&x->files[i], *ef;
            int eff;
            if (f->rank != rank || !f->is_decl || ms_surface(f) || ((!f->layout_anchor && !f->served) || !ms_live(x, f)) || f->withdrawn ||
                !f->ptype || !f->pname || (eff = ms_scoped(x, i)) < 0)
                continue;
            ef = (ms_file *)&x->files[eff];   /* the provider that serves the path for the open map */
            /* A mod's own decl (not a shadow) is offered only when it was read before its requirements were live and
             * they are live now: an undeclared mod's Toybox row, read without them, once a placement declares it. */
            if (!f->is_shadow && !(InterlockedCompareExchange((volatile LONG *)&ef->opens, 0, 0) &&
                                   InterlockedCompareExchange(&ef->opened_ungated, 0, 0)))
                continue;
            if (InterlockedCompareExchange(&ef->reparse_tried, 0, 0) || !ms_stale(x, ef)) continue;
            visited++;
            if (fn(context, f->ptype, f->pname, f->request, x->bundles[ef->bundle].id) == 1)
                InterlockedExchange(&ef->reparse_tried, 1);
        }
    return visited;
}

/* Raw resources first served before their bundle's gates were live: the
 * models and images whose load resolved names against the blacklists,
 * surfaces included. */
int sh_modserve_each_ungated_raw(sh_modserve_unopened_fn fn, void *context)
{
    const ms_index *x = g_index;
    int i, visited = 0;
    if (!x || !fn) return 0;
    for (i = 0; i < x->nfiles; ++i) {
        ms_file *f = (ms_file *)&x->files[i], *ef;
        int eff;
        if (f->is_decl || !f->served || f->withdrawn || !x->bundles[f->bundle].admitted || !f->ptype || !f->pname ||
            (_stricmp(f->ptype, "baseModel") && _stricmp(f->ptype, "image")) || (eff = ms_scoped(x, i)) < 0)
            continue;
        ef = (ms_file *)&x->files[eff];
        /* A surface (the game's own model or image) is offered too: one the game loaded at boot with the
         * blacklists on holds no materials for its blacklisted names until it is loaded again with them off.
         * This is the one pass that touches a surface. One never opened through the provider is offered as
         * well, as ms_stale offers a decl, since a boot that builds the mod folders loads the mesh while the
         * index is empty and the open never reaches the provider. */
        if (InterlockedCompareExchange(&ef->reparse_tried, 0, 0) || !ms_gates_live_for(x, ef) ||
            !(InterlockedCompareExchange(&ef->opened_ungated, 0, 0) ||
              (ms_surface(ef) && !InterlockedCompareExchange(&ef->opens, 0, 0) && !ef->settled)))
            continue;
        visited++;
        if (fn(context, f->ptype, f->pname, f->request, x->bundles[ef->bundle].id) == 1)
            InterlockedExchange(&ef->reparse_tried, 1);
    }
    return visited;
}

/* ------------------------------------------------------------------ refresh */

/* The parent a decl's text names at its top level (`inherit = "name"`, malloc'd), else NULL. Comments and
 * strings are skipped; only depth 1 of the outer block counts. */
static char *ms_top_inherit(const unsigned char *t, size_t n)
{
    size_t i = 0;
    int depth = 0;
    while (i < n) {
        unsigned char c = t[i];
        if (c == '/' && i + 1 < n && t[i + 1] == '/') { while (i < n && t[i] != '\n') i++; continue; }
        if (c == '/' && i + 1 < n && t[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(t[i] == '*' && t[i + 1] == '/')) i++;
            i += 2;
            continue;
        }
        if (c == '"') { i++; while (i < n && t[i] != '"') { if (t[i] == '\\') i++; i++; } i++; continue; }
        if (c == '{') { depth++; i++; continue; }
        if (c == '}') { if (--depth <= 0 && i > 0) return NULL; i++; continue; }
        if (depth == 1 && (c == 'i' || c == 'I') && i + 7 <= n && !_strnicmp((const char *)t + i, "inherit", 7) &&
            (i == 0 || !(isalnum(t[i - 1]) || t[i - 1] == '_')) && (i + 7 == n || !(isalnum(t[i + 7]) || t[i + 7] == '_'))) {
            size_t j = i + 7, k;
            while (j < n && (t[j] == ' ' || t[j] == '\t' || t[j] == '\r' || t[j] == '\n' || t[j] == '=')) j++;
            if (j >= n || t[j] != '"') return NULL;
            for (k = ++j; j < n && t[j] != '"'; ++j) {}
            return j > k ? sh_textn((const char *)t + k, j - k) : NULL;
        }
        i++;
    }
    return NULL;
}

typedef struct ms_parent_key { const char *type, *name; } ms_parent_key;

static int ms_parent_cmp(const void *va, const void *vb)
{
    const ms_parent_key *a = va, *b = vb;
    const int by_type = _stricmp(a->type, b->type);
    return by_type ? by_type : _stricmp(a->name, b->name);
}

static int ms_parent_type_cmp(const void *type, const void *key)
{
    return _stricmp((const char *)type, ((const ms_parent_key *)key)->type);
}

/* Each generation contains only changed parents. The engine caches inherited values on the child. */
int sh_modserve_refresh_expand(void)
{
    ms_index *x = (ms_index *)g_index;
    ms_parent_key *parents = NULL, *frontier = NULL;
    char **temporary = NULL;
    int count = 0, marked = 0, i;
    if (!x || InterlockedExchange(&x->expanded, 1)) return 0;
    frontier = malloc(((size_t)x->nfiles + x->ngone + 1) * sizeof *frontier);
    if (!frontier) goto retry;
    for (i = 0; i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        if (f->refresh && !f->refresh_gen && f->is_decl && f->ptype && f->pname)
            frontier[count++] = (ms_parent_key){ f->ptype, f->pname };
    }
    for (i = 0; i < x->ngone; ++i) {
        const ms_gone *g = &x->gone[i];
        if (g->pending && g->type && g->name) frontier[count++] = (ms_parent_key){ g->type, g->name };
    }
    if (!count) goto done;
    qsort(frontier, count, sizeof *frontier, ms_parent_cmp);
    parents = calloc((size_t)x->nfiles + 1, sizeof *parents);
    temporary = calloc((size_t)x->nfiles + 1, sizeof *temporary);
    if (!parents || !temporary) goto retry;
    for (i = 0; i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        if (!f->is_decl || !f->served || f->withdrawn || !f->ptype || !f->pname || ms_surface(f) ||
            !x->bundles[f->bundle].admitted || !bsearch(f->ptype, frontier, count, sizeof *frontier, ms_parent_type_cmp))
            continue;
        const ms_file *effective = ms_serving_file(x, i);
        parents[i].type = f->ptype;
        parents[i].name = ms_decl_parent(effective, &temporary[i]);
    }
    for (int gen = 1; count; ++gen) {
        int prior = count;
        for (i = 0; i < x->nfiles; ++i) {
            ms_file *f = &x->files[i];
            if (f->refresh || !parents[i].name ||
                !bsearch(&parents[i], frontier, prior, sizeof *frontier, ms_parent_cmp)) continue;
            InterlockedExchange(&f->refresh_gen, gen);
            InterlockedExchange(&f->refresh, 1);
            x->diff.dependents++;
            marked++;
        }
        count = 0;
        for (i = 0; i < x->nfiles; ++i) {
            const ms_file *f = &x->files[i];
            if (f->refresh && f->refresh_gen == gen)
                frontier[count++] = (ms_parent_key){ f->ptype, f->pname };
        }
        qsort(frontier, count, sizeof *frontier, ms_parent_cmp);
    }
    goto done;
retry:
    InterlockedExchange(&x->expanded, 0);
done:
    if (temporary) for (i = 0; i < x->nfiles; ++i) free(temporary[i]);
    free(temporary);
    free(parents);
    free(frontier);
    return marked;
}

static int ms_gates_ok(const ms_index *x, const ms_file *f)
{
    return !ms_req_needs(ms_gate_of(x, f)) || ms_gates_live_for(x, f);
}

/* A stand-in's own name (modserve.h SH_MODSERVE_STANDIN_DIR) once the open map declares a unit composition of its
 * salt: the real content serves the row, so nothing asks the engine to read the stand-in again. */
static int ms_standin_superseded(const ms_index *x, const char *request)
{
    char salt[SH_MODSERVE_HASH_HEX + 1];
    int b;
    if (!x || !sh_modserve_standin_name(request) || !ms_request_salt(request, salt)) return 0;
    for (b = 0; b < x->nbundles; ++b) {
        const ms_bundle *bd = &x->bundles[b];
        if (bd->admitted && bd->unit && bd->id && !strcmp(bd->id, salt) &&
            InterlockedCompareExchange((volatile LONG *)&bd->rank, 0, 0) >= 0)
            return 1;
    }
    return 0;
}

static int ms_refresh_one(const ms_index *x, ms_file *f, int kind, sh_modserve_refresh_fn fn, void *context)
{
    sh_modserve_refresh_item it;
    int eff = ms_scoped(x, (int)(f - x->files));
    const ms_file *ef = eff >= 0 ? &x->files[eff] : f;   /* the provider serving the path for the open map */
    if (ms_standin_superseded(x, f->request)) { InterlockedExchange(&f->refresh, 0); return 0; }
    /* A surface holds the game's own bytes: nothing to refresh, ever. */
    if (ms_surface(f) || (eff >= 0 && ms_surface(ef))) { InterlockedExchange(&f->refresh, 0); return 0; }
    /* A name no bundle serves for the open map has no game bytes to go back
     * to: the engine keeps what it parsed until a map serves the name again. */
    if (eff < 0 && !f->is_shadow) return 0;
    it.type = f->ptype; it.name = f->pname; it.request = f->request; it.bundle_id = x->bundles[ef->bundle].id;
    /* A shadow the map scope withdrew goes back to the game's bytes, which need no gate. */
    it.kind = kind; it.shadow = f->is_shadow;
    it.gone = eff < 0;
    it.gates_live = it.gone ? 1 : ms_gates_ok(x, ef);
    if (fn(context, &it) == 1) {
        InterlockedExchange(&f->refresh, 0);
        /* What the engine holds is settled: not an early decl. */
        if (kind == SH_MODSERVE_RF_DECL) {
            InterlockedExchange(&f->reparse_tried, 1);
            if (eff >= 0) InterlockedExchange((volatile LONG *)&x->files[eff].reparse_tried, 1);
        }
    }
    return 1;
}

/* Whether a file belongs to the part of a refresh asked for. A renderParm
 * goes with the editor part, which runs first, so it is parsed before any
 * material of either part resolves it (SH_MODSERVE_RANK_RENDERPARM). */
static int ms_in_part(const ms_file *f, int part)
{
    int editor = f->editor_closure != 0 || (f->is_decl && f->rank == SH_MODSERVE_RANK_RENDERPARM);
    return part == SH_MODSERVE_PART_ALL || (part == SH_MODSERVE_PART_EDITOR) == editor;
}

int sh_modserve_each_refresh(sh_modserve_refresh_fn fn, void *context)
{
    return sh_modserve_each_refresh_part(fn, context, SH_MODSERVE_PART_ALL);
}

int sh_modserve_each_refresh_part(sh_modserve_refresh_fn fn, void *context, int part)
{
    const ms_index *x = g_index;
    int pass, i, visited = 0, pending = 0, depth = 0;
    if (!x || !fn) return 0;
    for (i = 0; i < x->nfiles; ++i)
        if (x->files[i].refresh && ms_in_part(&x->files[i], part)) {
            pending = 1;
            if (x->files[i].refresh_gen > depth) depth = x->files[i].refresh_gen;
        }
    if (!pending) {
        if (part == SH_MODSERVE_PART_EDITOR) return 0;
        for (i = 0; i < x->ngone; ++i) if (x->gone[i].pending) break;
        if (i == x->ngone) return 0;
    }
    /* Changed decls in plan rank order (passes 0 to SH_MODSERVE_RANK_MAX, a
     * renderParm first), then gone shadows, then the decls that inherit from
     * them by generation and rank, then models and images. */
    for (pass = 0; pass <= SH_MODSERVE_RANK_MAX + 3; ++pass) {
        if (pass == SH_MODSERVE_RANK_MAX + 1) {
            /* Gone shadows return to the game's bytes: never the editor part. */
            if (part == SH_MODSERVE_PART_EDITOR) continue;
            for (i = 0; i < x->ngone; ++i) {
                ms_gone *g = (ms_gone *)&x->gone[i];
                sh_modserve_refresh_item it;
                if (!InterlockedCompareExchange(&g->pending, 0, 0)) continue;
                if (ms_standin_superseded(x, g->request)) { InterlockedExchange(&g->pending, 0); continue; }
                it.type = g->type; it.name = g->name; it.request = g->request;
                it.bundle_id = g->bundle_id;
                it.kind = SH_MODSERVE_RF_DECL; it.gone = 1; it.shadow = g->is_shadow; it.gates_live = 1;
                visited++;
                if (fn(context, &it) == 1) InterlockedExchange(&g->pending, 0);
            }
            continue;
        }
        if (pass == SH_MODSERVE_RANK_MAX + 2) {
            int gen, rank;
            for (gen = 1; gen <= depth; ++gen)
                for (rank = 0; rank <= SH_MODSERVE_RANK_MAX; ++rank)
                    for (i = 0; i < x->nfiles; ++i) {
                        ms_file *f = (ms_file *)&x->files[i];
                        if (!f->is_decl || f->rank != rank || f->refresh_gen != gen || !f->refresh ||
                            !ms_live(x, f) || f->withdrawn || !f->ptype || !f->pname || !ms_in_part(f, part))
                            continue;
                        visited += ms_refresh_one(x, f, SH_MODSERVE_RF_DECL, fn, context);
                    }
            continue;
        }
        for (i = 0; i < x->nfiles; ++i) {
            ms_file *f = (ms_file *)&x->files[i];
            int kind;
            if (!f->refresh || !ms_live(x, f) || f->withdrawn ||
                !f->ptype || !f->pname || !ms_in_part(f, part))
                continue;
            kind = ms_kind(f);
            if (pass <= SH_MODSERVE_RANK_MAX ? (kind != SH_MODSERVE_RF_DECL || f->rank != pass || f->refresh_gen)
                                             : kind == SH_MODSERVE_RF_DECL)
                continue;
            visited += ms_refresh_one(x, f, kind, fn, context);
        }
    }
    return visited;
}

int sh_modserve_plan_refresh(sh_modserve_plan *out)
{
    const ms_index *x = g_index;
    unsigned char *mark;
    int i, r, any = 0;
    if (!out) return -1;
    memset(out, 0, sizeof *out);
    if (!x) return 0;
    mark = (unsigned char *)calloc((size_t)x->nfiles + 1, 1);
    if (!mark) return -1;
    for (i = 0; i < x->nfiles; ++i) {
        ms_file *f = (ms_file *)&x->files[i];
        if (!InterlockedExchange(&f->refresh_new, 0)) continue;
        if (f->served && !f->withdrawn && x->bundles[f->bundle].admitted && ms_plannable(x, f) && !f->is_sedef) {
            mark[i] = 1;
            any = 1;
        }
    }
    r = any ? ms_plan_from(x, mark, 0, out) : 0;
    free(mark);
    return r;
}

int sh_modserve_refresh_editor_pending(void)
{
    const ms_index *x = g_index;
    int i, n = 0;
    if (!x) return 0;
    for (i = 0; i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        int eff;
        if (!f->editor_closure || !ms_live(x, f) || f->withdrawn || !f->ptype || !f->pname)
            continue;
        if (!InterlockedCompareExchange((volatile LONG *)&f->refresh, 0, 0)) continue;
        /* An item waiting for its bundle's gates is not applied now either. */
        eff = ms_scoped(x, i);
        if (eff >= 0 && !ms_gates_ok(x, &x->files[eff])) continue;
        if (eff < 0 && !f->is_shadow) continue;   /* a withdrawn name waits for a map that serves it */
        n++;
    }
    return n;
}

int sh_modserve_refresh_pending_anims(void)
{
    const ms_index *x = g_index;
    int i, n = 0;
    if (!x) return 0;
    for (i = 0; i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        if (!InterlockedCompareExchange((volatile LONG *)&f->refresh, 0, 0) || !ms_live(x, f) || f->withdrawn ||
            !f->ptype || !f->pname || ms_kind(f) != SH_MODSERVE_RF_ANIM)
            continue;
        n++;
    }
    return n;
}

/* A step the kept part runs: one that keeps its decls, and every renderParm
 * (the kept part runs first, and a renderParm is parsed before any material
 * that resolves it: SH_MODSERVE_RANK_RENDERPARM); not one already registered. */
static int ms_split_keeps(const ms_index *x, const sh_modserve_step *s)
{
    if (!s->persist && s->rank != SH_MODSERVE_RANK_RENDERPARM) return 0;
    return !(x && s->file >= 0 && s->file < x->nfiles && ms_serving_file(x, s->file)->reg_state == 1);
}

int sh_modserve_plan_split(const sh_modserve_plan *plan, sh_modserve_plan *kept, sh_modserve_plan *rest)
{
    const ms_index *x = g_index;
    int i, nk = 0;
    if (kept) memset(kept, 0, sizeof *kept);
    if (rest) memset(rest, 0, sizeof *rest);
    if (!plan || !kept || !rest) return -1;
    for (i = 0; i < plan->count; ++i) {
        const sh_modserve_step *s = &plan->steps[i];
        /* A step already registered needs no watermark: plan_run skips it. */
        if (ms_split_keeps(x, s)) nk++;
    }
    if (!nk) return 0;
    kept->steps = ms_steps_alloc(nk);
    rest->steps = ms_steps_alloc(plan->count - nk);
    if (!kept->steps || !rest->steps) { sh_modserve_plan_free(kept); sh_modserve_plan_free(rest); return -1; }
    for (i = 0; i < plan->count; ++i) {
        const sh_modserve_step *s = &plan->steps[i];
        int keep = ms_split_keeps(x, s);
        sh_modserve_plan *to = keep ? kept : rest;
        to->steps[to->count++] = *s;
        if (s->blocked) to->blocked++;
    }
    return kept->count;
}

void sh_modserve_plan_merge_ready(sh_modserve_plan *plan, const sh_modserve_plan *part)
{
    int i, j;
    if (!plan || !part) return;
    for (j = 0; j < part->count; ++j)
        for (i = 0; i < plan->count; ++i)
            if (plan->steps[i].file == part->steps[j].file) { plan->steps[i].ready = part->steps[j].ready; break; }
}

int sh_modserve_plan_block_failed_needs(sh_modserve_plan *plan)
{
    const ms_index *x = g_index;
    int i, k, n = 0;
    if (!plan || !x) return 0;
    for (i = 0; i < plan->count; ++i) {
        sh_modserve_step *s = &plan->steps[i];
        const ms_file *f;
        if (s->blocked || s->file < 0 || s->file >= x->nfiles) continue;
        f = ms_serving_file(x, s->file);
        for (k = 0; k < f->need_count; ++k) {
            const ms_need *nd = &x->needs[f->need_first + k];
            if (nd->file >= 0 && nd->file != s->file && (ms_serving_file(x, nd->file)->reg_state == -1 ||
                ms_serving_file(x, nd->file)->withdrawn == 1)) {
                s->blocked = "needs a decl an editor row keeps, which failed";
                plan->blocked++;
                n++;
                break;
            }
        }
    }
    return n;
}

void sh_modserve_plan_mark_registered(sh_modserve_plan *plan)
{
    const ms_index *x = g_index;
    int i;
    if (!plan || !x) return;
    for (i = 0; i < plan->count; ++i) {
        sh_modserve_step *s = &plan->steps[i];
        if (s->file >= 0 && s->file < x->nfiles) {
            const ms_file *f = ms_serving_file(x, s->file);
            s->ready = f->withdrawn == 1 ? -1 : f->reg_state == 1 || f->withdrawn == 2;
        } else s->ready = 0;
    }
}

void sh_modserve_last_diff(sh_modserve_diff *out)
{
    const ms_index *x;
    int i;
    if (!out) return;
    memset(out, 0, sizeof *out);
    InterlockedIncrement(&g_readers);
    x = g_index;
    if (!x) { InterlockedDecrement(&g_readers); return; }
    *out = x->diff;
    out->pending = 0;
    /* What the refresh walks visit: a served file, or a registry's synthetic
     * file (player/coop, the conductor, a weapon slot), which serves the
     * generated text under the game's name and is never "served" itself. */
    for (i = 0; i < x->nfiles; ++i)
        if (InterlockedCompareExchange((volatile LONG *)&x->files[i].refresh, 0, 0) && ms_live(x, &x->files[i]) &&
            !x->files[i].withdrawn)
            out->pending++;
    for (i = 0; i < x->ngone; ++i)
        if (InterlockedCompareExchange((volatile LONG *)&x->gone[i].pending, 0, 0)) out->pending++;
    InterlockedDecrement(&g_readers);
}

int sh_modserve_is_restore(const char *request)
{
    const ms_file *f = ms_lookup_file(NULL, request);
    return f && f->is_restore;
}

int sh_modserve_is_surface(const char *request)
{
    const ms_index *x = g_index;
    int f;
    if (!x || !x->nkeys || !request) return 0;
    /* ms_find folds the name itself (case and separators). */
    __try { f = ms_find(x->slots, x->mask, request); }
    __except (EXCEPTION_EXECUTE_HANDLER) { f = -1; }
    /* Any build at the path: a surface is the game's file whoever carries it. */
    return f >= 0 && ms_surface(&x->files[f]);
}

long sh_modserve_open_count(const char *request)
{
    const ms_file *f = ms_lookup_file(NULL, request);
    return f ? InterlockedCompareExchange((volatile LONG *)&f->opens, 0, 0) : 0;
}

int sh_modserve_is_mod_sedef(const char *name)
{
    const ms_index *x = g_index;
    if (sh_modserve_actor_enabled(name)) return 1;
    if (!x || !name) return 0;
    /* ms_provider folds the key itself. */
    return ms_provider(x, "snapeditorentitydef", name) >= 0;
}

/* A mod the open map uses, named as a player names it (sh_modserve_listed_mod). */
int sh_modserve_listed_mod(const char *name, char *salt, size_t salt_cap, char **label)
{
    const ms_index *x = g_index;
    int i, found = -1;
    if (salt && salt_cap) salt[0] = 0;
    if (label) *label = NULL;
    if (!x || !name || !name[0]) return 0;
    for (i = 0; i < x->nbundles && found < 0; ++i) {
        const ms_bundle *b = &x->bundles[i];
        const char *seg = b->folder ? strrchr(b->folder, '\\') : NULL;
        if (!b->admitted || InterlockedCompareExchange((volatile LONG *)&b->rank, 0, 0) < 0) continue;
        if ((b->id && !_stricmp(b->id, name)) || (b->name && !_stricmp(b->name, name)) ||
            (b->folder && !_stricmp(b->folder, name)) || (seg && !_stricmp(seg + 1, name)))
            found = i;
    }
    if (found < 0) return 0;
    if (salt && salt_cap) strncpy_s(salt, salt_cap, x->bundles[found].id, _TRUNCATE);
    if (label) *label = _strdup(ms_label(&x->bundles[found]));
    return 1;
}

/* A bundle as a status line names it: "<name> (mods\<folder>)". */
char *sh_modserve_bundle_label(const char *bundle_hash)
{
    const ms_index *x = g_index;
    int i;
    for (i = 0; x && bundle_hash && i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        if (!b->hash || _stricmp(b->hash, bundle_hash)) continue;
        if (b->place) return sh_text(b->name && b->name[0] ? b->name : "map content");
        if (b->name && b->name[0] && b->folder && b->folder[0]) return sh_textf("%s (mods\\%s)", b->name, b->folder);
        return sh_textf("mods\\%s", b->folder && b->folder[0] ? b->folder : "?");
    }
    return sh_text("a mod");
}

char *sh_modserve_bundle_name(const char *bundle_hash)
{
    const ms_index *x = g_index;
    int i;
    for (i = 0; x && bundle_hash && i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        const char *leaf;
        if (!b->hash || _stricmp(b->hash, bundle_hash)) continue;
        if (b->name && b->name[0] && !(b->place && b->id && !_stricmp(b->name, b->id))) return sh_text(b->name);
        if (b->place) return sh_text("a mod");
        leaf = b->folder ? strrchr(b->folder, '\\') : NULL;
        leaf = leaf ? leaf + 1 : b->folder;
        return sh_text(leaf && leaf[0] ? leaf : "a mod");
    }
    return sh_text("a mod");
}
