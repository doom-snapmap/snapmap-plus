/* modbundle_internal.h -- shared internal declarations for the modbundle compilation units
 * (modbundle.c, modbundle_scan.c, modbundle_closure.c, modbundle_cache.c). */
#ifndef SNAPMAP_PLUS_MODBUNDLE_INTERNAL_H
#define SNAPMAP_PLUS_MODBUNDLE_INTERNAL_H

#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <shlobj.h>
#pragma comment(lib, "shell32.lib")   /* SHGetKnownFolderPath */
#pragma comment(lib, "ole32.lib")     /* CoTaskMemFree */

#include "../common/profile_dir.h"
#include "modbundle.h"
#include "clip_events.h"
#include "attach_tags.h"
#include "hands_subweb.h"
#include "modprog.h"    /* SH_MODPROG_CONTAINER: the render programs the product derives */
#include "modlook.h"    /* sh_look_compile: the Graphics SDK's looks, checked and scanned as the engine reads them */
#include "modsalt.h"
#include "modauthor.h"  /* the mod folder an author writes and the engine names it stands for */
#include "strkeys.h"   /* string edits: keys the game or the product defines */
#include "companion.h"
#include "mp_json.h"
#include "plain_reason.h"
#include "config_json.h"
#include "decl_text.h"
#include "decl_tree.h"
#include "json_pretty.h"
#include "backend_log.h"
#include "sha256.h"
#include "script/script_sdk.h"    /* the libraries a script may require without carrying them */
#include "script/api/snapmap/script_node.h"   /* the Script node row: its reserved paths, which mods get it */
#include "store_lock.h"
#include "text.h"

#define MB_ANY_SIZE ((size_t)-1)   /* a read of a whole file, of any size */

#define MB_JSON_DEPTH   32u
#define MB_SCAN_DEPTH   128
#define MB_READ_CHUNK   (1u << 20)


/* Shared internal types */
typedef struct mb_buf {
    char *p;
    size_t n, cap;
    int oom;
} mb_buf;

typedef struct mb_spell { const char *own; char found[SH_MB_ID_MAX + 1]; unsigned char tail[13]; size_t ntail; } mb_spell;

typedef struct mb_head { unsigned char bytes[SH_MB_STOCK_HEAD]; size_t len; } mb_head;

typedef struct mb_fact {
    char *path;
    unsigned long long size, mtime;
    char sha[SH_MB_HASH_HEX + 1];
    char kind;                      /* 'b', 'k', 'd' */
    char spell[SH_MB_ID_MAX + 1];   /* what a scan of this file alone finds: "" no namespace, else the one it spells */
    unsigned char head[SH_MB_STOCK_HEAD];
    unsigned head_len;
    int needs_known;                /* a binary: its N lines are recorded (a model's materials; none for any other) */
    sh_mb_need *needs;
    size_t need_count;
    char **events, **notes, **warns;
    size_t event_count, note_count, warn_count;
    char *skeleton;                 /* NULL when not read */
    int live;                       /* this build matched or made it: it is saved */
} mb_fact;

typedef struct mb_time { char *path; unsigned long long size, mtime; } mb_time;

typedef struct mb_cache {
    mb_fact *v;                     /* sorted by path once loaded; new ones appended after `sorted` */
    size_t n, cap, sorted;
    mb_time *times;                 /* the folder's files as the tree hash saw them, by lower-case path */
    size_t ntimes;
    mb_fact **of;                   /* per file of the build, in the order mb_check_files sorts them */
    unsigned char *hit;             /* per file: 1 when its fact was read from the cache */
    size_t nof;
    char keys[SH_MB_HASH_HEX + 1];  /* the own-string-keys hash the decl facts were made under */
    char prev[160];                 /* the P line as loaded ("" for none) */
    wchar_t *root;                  /* the folder the build read: the only one the cache is saved in */
    int dirty;
    unsigned hits, misses;
} mb_cache;

typedef struct mb_decl_type { const char *folder, *type; } mb_decl_type;

typedef struct mb_tok { int kind; const char *p; size_t n; } mb_tok;
enum { TK_END, TK_WORD, TK_STR, TK_LBRACE, TK_RBRACE, TK_EQ, TK_SEMI, TK_COMMA, TK_GROUP };

typedef struct mb_need_ctx { sh_mb_file *file; int oom; sh_mb_bundle *bundle; } mb_need_ctx;

typedef struct mb_walk {
    sh_mb_bundle *b;
    int editor_native;
    wchar_t *root;          /* the mod folder, long form */
    const char *folder;     /* its name, as the author named it (UTF-8) */
    int stock;              /* a stock reader is registered: defer type and size refusals */
    const sh_mb_resolver *r;/* whether DOOM holds a path; may be NULL */
    int outside;            /* walking a folder that is none of the mod's: every file is refused */
    int authored;           /* an author's folder, not a unit's composition: its shader files are ignored */
    mpj *font_files;
} mb_walk;

void mb_hud_compile(mb_walk *w);
void mb_hud_check(sh_mb_bundle *b);

typedef struct mb_req_index { const char **req; size_t n; } mb_req_index;

typedef struct mb_names { char **v; size_t n; } mb_names;

typedef struct mb_script_use {
    int what;              /* SH_MB_SCRIPT_BIND .. SH_MB_SCRIPT_USES */
    unsigned events;       /* BIND: the bit of its event in mb_script_events */
    char *name;            /* as written; NULL for a uses() whose prefix is computed */
    char *file;            /* the script's name as an author sees it (sh_mb_script_file_name) */
    char *call;            /* ASSET: the call that takes the name (modbundle.h) */
    int native;            /* ASSET: the name is DOOM's own, written native("<name>") */
    int line;
} mb_script_use;

typedef struct mb_scripts {
    mb_script_use *u;
    size_t n, cap;
    const char *cur;       /* the file being scanned (sh_mb_script_file_name) */
    unsigned files, dynamic;
    unsigned long long bytes;
    char **hooks;          /* the engine-bus hooks the scripts register (on.<hook>), each once */
    size_t nhooks;
    int node;              /* a script registers an input: the mod gets its Script node row */
    int oom;
} mb_scripts;

/* Shared internal globals */
extern const char MB_SOUND_EVENT[];
extern const mb_decl_type MB_DECL_TYPES[];
extern const size_t MB_DECL_TYPES_COUNT;
extern volatile sh_mb_script_check_fn g_mb_script_check;
extern sh_mb_extra_check_fn g_mb_extra_check;
extern const char *const mb_campaign_cvars[];

/* Internal functions from modbundle_scan.c */
void mb_put(mb_buf *b, const char *s, size_t n);
void mb_puts(mb_buf *b, const char *s);
void mb_put_jstr(mb_buf *b, const char *s, size_t n);
void mb_put_jcstr(mb_buf *b, const char *s);
void mb_put_u64(mb_buf *b, unsigned long long v);
char *mb_strndup(const char *s, size_t n);
char *mb_strdup(const char *s);
void mb_lower(char *s);
int mb_ieq_n(const char *a, size_t an, const char *b);
int mb_starts(const char *s, const char *prefix);
int mb_ends(const char *s, const char *suffix);
wchar_t *mb_wjoin(const wchar_t *dir, const wchar_t *name);
unsigned char *mb_read_wfile(const wchar_t *path, size_t max, size_t *out_len);
int mb_spell_salt_char(unsigned char c, int first);
void mb_spell_at(mb_spell *sp, const unsigned char *p, size_t n, size_t limit);
void mb_head_feed(mb_head *hd, const unsigned char *p, size_t n);
int mb_hash_wfile_spell(const wchar_t *path, unsigned long long *size, char out[SH_MB_HASH_HEX + 1], mb_spell *sp, mb_head *hd);
mpj *mb_json_parse(const char *text, size_t len, char **cause);
int mb_json_canon(const mpj *v, mb_buf *b, char **cause);
int mb_key_cmp(void *ctx, const void *a, const void *b);
int mb_cause(char **cause, const char *fmt, ...);
int mb_sdk_lib(const char *name);
int mb_script_name_char(char c);
char *mb_binary_name(const char *root, const char *list, const char *name, const char *ext);
mb_tok mb_next_tok(const unsigned char *t, size_t len, size_t *pos);
int mb_sdk_or_mod(const char *v, size_t vn);
void mb_scan_refs(const char *decl_type, const unsigned char *text, size_t len, sh_mb_need_fn optional, sh_mb_need_fn fn, void *ctx);

/* Internal functions from modbundle.c */
void mb_error(sh_mb_bundle *b, const char *fmt, ...);
void mb_warn(sh_mb_bundle *b, const char *fmt, ...);
unsigned char *mb_engine_text(const sh_mb_bundle *b, unsigned char *raw, size_t *len);
void mb_note(sh_mb_bundle *b, const char *fmt, ...);
sh_mb_file *mb_add_file(sh_mb_bundle *b);
int mb_add_need(sh_mb_file *f, const char *type, const char *name, size_t nlen);
int mb_need_cmp(const void *a, const void *b);
int mb_file_cmp(const void *a, const void *b);
int mb_by_request_cmp(void *ctx, const void *a, const void *b);
int mb_requests_repeat(const sh_mb_bundle *b);
int mb_str_cmp(const void *a, const void *b);
void mb_need_cb(void *ctx, const char *type, const char *name, size_t n);
const char *mb_req_value(const mpj *v, const char *name, char *num, size_t num_cap, size_t *len, char **cause);
char *mb_requirements(const mpj *req, char **cause);
int mb_set_shadows(sh_mb_bundle *b, const mpj *arr);
const sh_mb_stock_ops *mb_stock(void);
unsigned char *mb_read_prefix(const wchar_t *root, const char *path, size_t max, size_t *len);
char *mb_mesh_skeleton(const unsigned char *d, size_t len);
const char *mb_entity_field_type(const char *field, size_t length, int list, size_t index);
char *mb_path_dup(const char *s, size_t n);
int mb_descriptor_root(sh_mb_bundle *b, const mpj *root, const mpj *block, int building);
void mb_walk_file(mb_walk *w, const char *child, unsigned long long size);
int mb_req_has(const mb_req_index *ix, const char *r);
int mb_is_shadow(const sh_mb_bundle *b, const char *request);
int mb_fact_needs(mb_fact *x, const sh_mb_file *f, size_t from);
void mb_check_files(sh_mb_bundle *b, const wchar_t *root, const sh_mb_resolver *r, int from_unit);

/* Internal functions from modbundle_closure.c */
const char *mb_rp_forbidden(const char *r);
void mb_check_renderprogs(sh_mb_bundle *b, const wchar_t *root);
int mb_decl_text(const sh_mb_file *f);
void mb_text_pointer(sh_mb_bundle *b, sh_mb_file *f, const wchar_t *root);
int mb_ns_test(const sh_mb_bundle *b, const sh_mb_file *f, char **why);
int mb_class_of(const sh_mb_bundle *b, const sh_mb_file *f);
void mb_classify_all(sh_mb_bundle *b);
void mb_derive_shadows(sh_mb_bundle *b);
int mb_ce_listed(const sh_mb_bundle *b, const char *name);
void mb_registries(sh_mb_bundle *b, const wchar_t *root);
wchar_t *mb_file_wpath(const wchar_t *root, const char *path);
wchar_t *mb_compiled_path(const wchar_t *root, const char *rel, int create);
wchar_t *mb_speech_path(const wchar_t *root, const char *rel, int create);
void mb_mark_edited(sh_mb_bundle *b);
void mb_names_add(mb_names *s, const char *name);
void mb_names_free(mb_names *s);
void mb_derive_edits(sh_mb_bundle *b, const wchar_t *root, const mb_names *absent_own);
void mb_report(sh_mb_bundle *b);
void mb_optional_need(void *context, const char *type, const char *value, size_t len);
int mb_inspector_exists(const sh_mb_bundle *b, const sh_mb_resolver *r, const char *name);
const sh_mb_file *mb_file_at(const sh_mb_bundle *b, const char *request);
typedef struct mb_component_lookup { const mb_req_index *own; const sh_mb_resolver *resolver; } mb_component_lookup;
int mb_bind_local_component(void *context, const char *bare, const char *qualified);
int mb_cooked_material_needs(sh_mb_bundle *b, size_t i, const wchar_t *root);
int mb_model_needs(sh_mb_bundle *b, size_t file, const sh_mb_resolver *r, const wchar_t *root);
void mb_close_campaign(sh_mb_bundle *b, const sh_mb_resolver *r, const wchar_t *root);
void mb_scripts_free(mb_scripts *s);
void mb_script_file(sh_mb_bundle *b, size_t fi, const unsigned char *text, size_t len, mb_scripts *s, const sh_mb_resolver *r);
void mb_scripts_finish(sh_mb_bundle *b, const mb_req_index *own, mb_scripts *s);
size_t mb_cvar_index(const mpj *obj, const char *name);
int mb_cvar_ownership(const mpj *identity, char **text);
int mb_uses_campaign(const sh_mb_bundle *b);
int mb_read_completed_requirements(sh_mb_bundle *b, const char *text, size_t len);
void mb_warn_native_same(sh_mb_bundle *b);
void mb_spelled_text(sh_mb_bundle *b, const sh_mb_file *f, const unsigned char *t, size_t n, mb_spell *sp);

/* Internal functions from modbundle_cache.c (including modbundle_editor.inc / modbundle_tiles.inc) */
char *mb_editor_source(const wchar_t *folder, const char *source, size_t len, size_t *size, char **cause);
void mb_editor_build(mb_walk *w, const char *source, size_t size);
void mb_editor_prune(const wchar_t *root, const sh_mb_bundle *b);
void mb_fact_free(mb_fact *x);
void mb_cache_free(struct mb_cache *c);
int mb_compiled_type(const char *ptype);
int mb_time_cmp(const void *a, const void *b);
int mb_cache_time(const mb_cache *c, const char *path, unsigned long long size, unsigned long long *mtime);
mb_fact *mb_cache_find(mb_cache *c, const char *path, unsigned long long size, unsigned long long mtime);
mb_fact *mb_cache_new(mb_cache *c, const char *path, unsigned long long size, unsigned long long mtime);
int mb_cache_reserve(mb_cache *c, size_t files);
int mb_cache_push(char ***list, size_t *n, const char *text);
int mb_cache_previous(const wchar_t *root, const char *salt, long long *built, char hash[SH_MB_HASH_HEX + 1]);
void mb_cache_load(mb_cache *c, const sh_mb_bundle *b, const wchar_t *root);
void mb_cache_save(const sh_mb_bundle *b, const wchar_t *root);
void mb_emit_file(mb_buf *o, const sh_mb_file *f);
char *mb_emit(const sh_mb_bundle *b, int with_bundle, size_t *out_len);
void mb_finish(sh_mb_bundle *b);
int mb_write_wfile(const wchar_t *path, const void *data, size_t len);
int mb_is_hex64(const mpj *v);
long long mb_now(void);
int mb_units_of_read(sh_mb_bundle *out, const mpj *block);
int mb_source_format(const mpj *block);
const char *mb_identity(const mpj *block);
wchar_t *mb_manifest_path(const wchar_t *folder, int create);
mpj *mb_read_manifest(const wchar_t *root, const char *salt);
int mb_source_current(const sh_mb_bundle *b, const char *text, size_t size, char **cause);
int mb_source_update(const sh_mb_bundle *b, const char *text, size_t size, char **update, size_t *len, char **cause);
char *mb_pretty(const char *compact, size_t n);
char *mb_salt_source(const char *text, size_t n, const char *from, const char *salt, const char *ownership, size_t *out_len);
int mb_plan_campaign_cvars(sh_mb_bundle *b, const char *raw, size_t raw_len, int needed, const char *assembled);
char *mb_block_text(const sh_mb_bundle *b, int inline_source);
char *mb_author_synth(const sh_mb_bundle *b, size_t *out_len);

#endif
