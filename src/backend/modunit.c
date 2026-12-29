/* modunit.c -- see modunit.h. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "backend_log.h"
#include "modunit.h"
#include "modauthor.h"
#include "modsalt.h"
#include "strkeys.h"
#include "mp_json.h"
#include "player_skin_def.h"
#include "player_hud_def.h"
#include "decl_tree.h"
#include "../common/text.h"

static int uw_lower(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }

/* A character a name in decl text or in a binary is spelled with. */
static int uw_name_char(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' ||
           c == '/' || c == '\\' || c == '$' || c == '-' || c == '+' || c == '@' || c == '~' || c == '(' || c == ')';
}

/* "mods/<ns>" then '/' or '\' at s (n bytes left), any case. */
static int uw_ns_at(const char *s, size_t n, const char *ns, size_t nl)
{
    size_t i;
    if (n < 6 + nl) return 0;
    if (uw_lower((unsigned char)s[0]) != 'm' || uw_lower((unsigned char)s[1]) != 'o' ||
        uw_lower((unsigned char)s[2]) != 'd' || uw_lower((unsigned char)s[3]) != 's' || (s[4] != '/' && s[4] != '\\'))
        return 0;
    for (i = 0; i < nl; i++) if (uw_lower((unsigned char)s[5 + i]) != uw_lower((unsigned char)ns[i])) return 0;
    return s[5 + nl] == '/' || s[5 + nl] == '\\';
}

/* The key of the run at s (it starts with "mods/<ns>/"), written under mods/<salt>/: lower case, '\' as '/', cut at
 * '$', every character but [a-z0-9/._] as '_', the last segment's extensions cut. NULL when nothing follows. */
static char *uw_key_run(const char *s, size_t n, size_t nl, const char *salt)
{
    char *k;
    size_t i, len, last = 0, sl = strlen(salt), head = 6 + sl;
    int catalog = n >= 6 + nl + sizeof SH_SKIN_PATH - 1 &&
               !_strnicmp(s + 6 + nl, SH_SKIN_PATH, sizeof SH_SKIN_PATH - 1);
    for (int k = 0; !catalog && k < HUD_KINDS; k++) {
        size_t m = strlen(hud_catalogs[k]);
        catalog = n > 6+nl+m && s[6+nl+m] == '/' && !_strnicmp(s+6+nl,hud_catalogs[k],m);
    }
    for (i = 0; i < n && uw_name_char((unsigned char)s[i]) && s[i] != '$'; i++) {}
    n = i;
    if (n <= 6 + nl) return NULL;
    if (!(k = (char *)malloc(n - (6 + nl) + head + 1))) return NULL;
    memcpy(k, "mods/", 5);
    memcpy(k + 5, salt, sl);
    k[5 + sl] = '/';
    len = head;
    last = head;
    for (i = 6 + nl; i < n; i++) {
        int c = uw_lower((unsigned char)s[i]);
        if (c == '\\') c = '/';
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '/' || c == '.' || c == '_' || (catalog && c == '-'))) c = '_';
        k[len++] = (char)c;
        if (c == '/') last = len;
    }
    k[len] = 0;
    while (len > last && k[len - 1] == '/') k[--len] = 0;
    {
        char *dot = strchr(k + last, '.');
        if (dot) *dot = 0;
    }
    len = strlen(k);
    if (len <= head || k[len - 1] == '/') { free(k); return NULL; }
    return k;
}

char *sh_unit_key(const char *s, size_t n, const char *ns, const char *salt)
{
    size_t i, nl = ns ? strlen(ns) : 0;
    if (!s || !nl) return NULL;
    if (!salt) salt = ns;
    for (i = 0; i + 6 + nl <= n; i++)
        if (uw_ns_at(s + i, n - i, ns, nl)) return uw_key_run(s + i, n - i, nl, salt);
    return NULL;
}

int sh_unit_enumerated_type(const char *type)
{
    static const char *const types[] = { "snapAIScore", "snapAIEncounter", "snapAIEncounterTable", NULL };
    int i;
    for (i = 0; type && types[i]; i++) if (!_stricmp(type, types[i])) return 1;
    return 0;
}

typedef struct uw_pair { const char *key; size_t file; } uw_pair;
typedef struct uw_ptr { char *at, *path, *source; char sha[SH_MB_HASH_HEX + 1]; } uw_ptr;
typedef struct uw_list { char **v; size_t n, cap; } uw_list;

typedef struct uw_script {
    size_t file;
    size_t *defs;          /* the mod's entityDefs it binds or names in a literal */
    size_t ndefs, cdefs;
    int dynamic;           /* it binds a name only while it runs */
} uw_script;

typedef struct uw_enum { size_t file; size_t *defs; size_t ndefs; } uw_enum;

/* What one file's bytes say to a closure (its refs): read from the file once and kept beside the build
 * (<folder>\.build\refs.cache), so a walk reads no file it has read. */
typedef struct ur_str { char *s; size_t n; } ur_str;
typedef struct ur_pair { ur_str type; ur_str *defs; size_t ndefs; } ur_pair;
typedef struct ur_file {
    char *own;                         /* the record's text when it was made here; NULL inside the cache file's */
    unsigned long long size, mtime;    /* the file as it stood when its bytes hashed to the build's; 0 unknown */
    int found;                         /* a binary: it spells the namespace it was scanned for */
    int conductor;                     /* entityDef with an edit/aiTypeList catalog */
    int dynamic;                       /* a script: it binds a name only while it runs */
    char *board;                       /* a material: the key of the board family it draws from, and the squares */
    unsigned board_mask;
    ur_str *strings;                   /* #str_ keys, the author's spelling */
    ur_str *keys;                      /* names spelled under the namespace, as keys */
    unsigned char *key_reg;            /* per key: every spelling is a registry's entityDef field */
    ur_str *requires, *literals, *binds;   /* a script: require names, string literals, on.<event> names */
    ur_str *assets;                    /* a script: the requests its asset calls name among the mod's own (ur_asset) */
    ur_str *uses;                      /* a script: the prefixes of its uses("<prefix>") calls */
    ur_str *kits;                      /* literal owner candidates prefixed with the kit kind */
    size_t nkits;
    ur_str *owns;                      /* a script: the objects its owns("<name>") calls name */
    uint32_t *posts;                   /* a script: the events audio.post_event names, as a bank holds them */
    ur_str *types;                     /* an enumerated decl: its aiType and memberType values */
    ur_pair *pairs;                    /* a decl: each aiType with the entityDefs of its block */
    ur_str *pair_defs;
    uint32_t *ids;                     /* a bank: its event ids */
    size_t nstrings, nkeys, nrequires, nliterals, nbinds, ntypes, npairs, nids, nassets, nuses, nposts, nowns;
} ur_file;

/* What visiting one file reaches, whatever walk visits it: the files, and the needs the build does not hold. */
typedef struct ug_edges { size_t *to, *outside; size_t n, noutside; volatile LONG done; } ug_edges;
struct ug;

typedef struct uw {
    const sh_mb_bundle *b;
    const char *folder;
    const sh_unit_env *env;
    const char *salt;
    size_t sl;
    const char *spell;     /* the namespace the carried binaries spell (the build's "spelled", else the salt) */
    struct ug *g;          /* the build's graph: the index below and the edges; shared by every walk of the build */
    /* the index (the graph's own; a walk borrows it) */
    uw_pair *keys;         /* files but board squares, by name key */
    size_t nkeys;
    uw_pair *reqs;         /* every file in the folder or pointed to, by request */
    size_t nreqs;
    uw_pair *paths;        /* every non-absent file, by lower-cased '/' path */
    size_t npaths;
    uw_pair *pnames;       /* every file with a provides name, by lower-cased pname */
    size_t npnames;
    uw_pair *fams;         /* board squares, by their family's key */
    size_t nfams;
    uw_pair *perms;        /* render program permutations, by their program's name (lower case) */
    size_t nperms;
    size_t *banks;         /* the folder's sound banks */
    size_t nbanks;
    char **owned;          /* per file: its key */
    uw_script *scripts;
    size_t nscripts;
    uw_enum *enums;
    size_t nenums;
    /* one walk */
    int full;              /* a unit is being made: files are checked against the build and outside needs looked up */
    unsigned char *keep;
    size_t *queue, qhead, qtail;
    size_t *outside, noutside, coutside;   /* tracing: the needs of the traced file the build does not hold */
    uw_ptr *ptrs;
    size_t nptrs, cptrs;
    mpj *hud_extra;
    uw_list hud[HUD_KINDS];
    mpj *skin_extra;
    uw_list skins;         /* ids reached in this walk, even when two skins share a model */
    int weapon;
    uw_list looked;        /* requests asked of the game already (sorted) */
    uw_list strings;       /* #str_ keys the kept texts name (author spelling) */
    uint32_t *events;      /* the events the kept files post (a sound decl's, a script's), as a bank holds them */
    size_t *event_file;    /* per event: the kept file that posts it */
    size_t nevents;
    long *from;            /* per file: the file whose visit reached it, -1 for a seed */
    long current;          /* the file being visited, -1 while seeding */
    int registry;          /* tracing an object catalog, whose entries are selected by placement */
    int spelled;           /* a kept binary spells the build's "spelled" */
    unsigned char *verified; /* batch walk: 1 when file i already passed uw_verify */
    const mpj *mod_root;   /* batch walk: parsed mod.json root object */
    char *fail;
    int oom;
} uw;

/* The graph of one build: its index, the refs of its files and, per file, the edges a visit follows. A walk is a
 * traversal of it; the tracer `t` is the walker the edges are found with. Kept in memory by folder and build hash
 * (g_graphs), so the units of one build, and every Play of a map that uses it, share one. */
typedef struct ug_carrier {
    size_t target, model;
} ug_carrier;

typedef struct ug_parent {
    struct ug_parent *next;
    char *request;
    sh_mb_stock_ptr *ptrs;
    size_t count;
} ug_parent;

typedef struct ug {
    ug_parent *parents;           /* inherited stock models shared by this build's files */
    ug_carrier *carriers;          /* reverse edges from local weapon props and clips */
    size_t ncarriers;
    unsigned char *weapon_models;  /* local owners, separate from global MD6 edits */
    char *folder;
    char hash[SH_MB_HASH_HEX + 1];
    unsigned long long print;      /* the build's files in order: two bundles of one print index alike */
    size_t files;
    int has_closure;               /* the build holds derived campaign pointers */
    int banks_only;                /* private graph, no publication or stock-pointer recovery */
    CRITICAL_SECTION lock;         /* the tracer, the refs and the edges being made */
    long users;
    int listed, dirty, unsaved;
    unsigned long long used;
    uw t;
    char **requests;               /* physical requests, then generated aliases (keys outlive a bundle) */
    size_t request_count;
    char **paths;                  /* per file: its lower-cased '/' path */
    char **pnames;                 /* per file: its lower-cased pname, or NULL */
    ur_file **refs;                /* per file, NULL until read; a file of pixels has none or its times alone */
    ur_file *loaded;               /* the records read from the cache file, inside `text` */
    size_t nloaded;
    char *text;
    ug_edges *edges;
    unsigned char *claimed;        /* per file: some object's unit keeps it (uw_objects_keep), made on first need */
} ug;

static const ur_file *ug_refs(uw *w, size_t i);

static void uw_fail(uw *w, const char *fmt, const char *arg)
{
    if (w->fail) return;
    w->fail = sh_textf(fmt, arg ? arg : "");
    if (!w->fail) w->oom = 1;
}

static int uw_pair_cmp(const void *a, const void *b)
{
    const uw_pair *x = (const uw_pair *)a, *y = (const uw_pair *)b;
    int c = strcmp(x->key, y->key);
    return c ? c : (x->file < y->file ? -1 : x->file > y->file);
}

static size_t uw_lower_bound(const uw_pair *p, size_t n, const char *key)
{
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(p[mid].key, key) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static int uw_is(const sh_mb_file *f, const char *type) { return f->ptype && !_stricmp(f->ptype, type); }

static void uw_reach(uw *w, size_t i)
{
    if (i >= w->b->file_count || w->keep[i] || w->b->files[i].cls == SH_MB_CLASS_EDITOR) return;
    /* Catalog entries are reached from the placed object's own root. */
    if (w->registry && !w->b->files[i].stock && uw_is(&w->b->files[i], "entityDef")) return;
    w->keep[i] = 1;
    w->from[i] = w->current;
    w->queue[w->qtail++] = i;
}

static void uw_reach_key(uw *w, const char *key)
{
    size_t i = uw_lower_bound(w->keys, w->nkeys, key);
    for (; i < w->nkeys && !strcmp(w->keys[i].key, key); i++) uw_reach(w, w->keys[i].file);
}

/* A spelled name reaches the file of that name and of each of its leading folders below mods/<salt>/. */
static void uw_reach_spelled(uw *w, char *key)
{
    size_t floor = 6 + w->sl, n = strlen(key);
    uw_reach_key(w, key);
    while (n > floor) {
        while (n > floor && key[n - 1] != '/') n--;
        if (n <= floor) break;
        key[--n] = 0;
        uw_reach_key(w, key);
    }
}

/* The placement owns exact derived requests. Never use lossy asset keys
 * here: the parent of arena/annex and the sibling arena-a are separate. */
static int uw_module_file(const sh_mb_file *f)
{
    return f->is_module || uw_is(f, "snapModuleInfo") ||
           !strncmp(f->request, "maps/modules/mods/", 18) ||
           !strncmp(f->request, "generated/maps/modules/mods/", 28) ||
           !strncmp(f->request, "maps/modules/palettes/", 22);
}

static int uw_module_member(const char *stem, const char *request)
{
    size_t n = strlen(stem);
    const char *leaf = strrchr(stem, '/') + 1, *tail, *ext;
    if (!strncmp(request, "generated/decls/snapmoduleinfo/", 31))
        return !strncmp(request+31, stem+13, n-13) && !strcmp(request+31+n-13, ".decl");
    if (!strncmp(request, "maps/modules/palettes/", 22)) {
        tail = strchr(request+22, '/');
        return tail && !strncmp(tail+1, stem+13, n-13) && !strcmp(tail+1+n-13, ".bmodel");
    }
    if (!strncmp(request, "generated/", 10)) request += 10;
    if (strncmp(request, stem, n) || request[n] != '/') return 0;
    tail = request+n+1;
    if (!strcmp(tail, "_combo/world.bcm") || !strcmp(tail, "_combo/_world.tome") ||
        (!strncmp(tail, "lightprobes/", 12) && !strchr(tail+12, '/'))) return 1;
    if (strchr(tail, '/')) return 0;
    ext = strrchr(tail, '.');
    if (ext && (!strcmp(ext, ".bcm") || !strcmp(ext, ".bmodel"))) return 1;
    if (strncmp(tail, leaf, strlen(leaf))) return 0;
    tail += strlen(leaf);
    return !strcmp(tail, ".sbsp") || !strcmp(tail, ".ambientsh") ||
           !strcmp(tail, ".tome") || !strncmp(tail, ".baas_", 6);
}

static void uw_module_family(uw *w, const sh_mb_file *f)
{
    char *stem = sh_ma_module_identity(w->salt, f->request);
    if (!stem) return;
    stem[strlen(stem)-5] = 0;
    for (size_t j = 0; j < w->b->file_count; j++) {
        const sh_mb_file *other = &w->b->files[j];
        if (uw_module_member(stem, other->request)) uw_reach(w, j);
        if (other->stock_source && !strncmp(other->stock_source, "maps/game/", 10) &&
            uw_module_member(stem, other->request)) {
            const char *end = strstr(other->stock_source, "/_combo/_world.bmodel");
            if (!end) continue;
            size_t n = (size_t)(end - other->stock_source);
            for (size_t k = 0; k < w->b->file_count; k++) {
                const char *s = w->b->files[k].request;
                if (!strncmp(s, "virtualtextures/", 16)) s += 16;
                if (!strncmp(s, "generated/decls/material/", 25)) s += 25;
                if (!strncmp(s, other->stock_source, n) &&
                    (!strcmp(s+n, ".pages") || !strcmp(s+n, "/mega.decl") ||
                     !strcmp(s+n, "/megatrans.decl") || !strcmp(s+n, "/mega.decl.decl") ||
                     !strcmp(s+n, "/megatrans.decl.decl"))) uw_reach(w, k);
            }
        }
    }
    free(stem);
}

static int uw_reach_request(uw *w, const char *request)
{
    size_t i = uw_lower_bound(w->reqs, w->nreqs, request);
    int hit = 0;
    for (; i < w->nreqs && !strcmp(w->reqs[i].key, request); i++) { uw_reach(w, w->reqs[i].file); hit = 1; }
    return hit;
}

static void uw_reach_name(uw *w, const char *name, size_t n)
{
    char *k = sh_unit_key(name, n, w->salt, w->salt);
    if (k) { uw_reach_spelled(w, k); free(k); }
}

/* A registry's entityDef field cannot also name a codex or material with the same path. */
static int uw_registry_def(const unsigned char *text, size_t pos)
{
    size_t end;
    if (!pos || text[--pos] != '"') return 0;
    while (pos && isspace(text[pos - 1])) pos--;
    if (!pos || text[--pos] != '=') return 0;
    while (pos && isspace(text[pos - 1])) pos--;
    end = pos;
    while (pos && (isalnum(text[pos - 1]) || text[pos - 1] == '_')) pos--;
    return end - pos == 9 && !_strnicmp((const char *)text + pos, "entityDef", 9);
}

static int uw_str_cmp(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

/* Add a copy of s (n bytes) to the sorted list; 1 when it was not there. */
static int uw_list_add(uw *w, uw_list *l, const char *s, size_t n)
{
    size_t lo = 0, hi = l->n;
    char *copy = sh_textn(s, n);
    if (!copy) { w->oom = 1; return 0; }
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = strcmp(l->v[mid], copy);
        if (!c) { free(copy); return 0; }
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 32;
        char **g = (char **)realloc(l->v, cap * sizeof *g);
        if (!g) { free(copy); w->oom = 1; return 0; }
        l->v = g;
        l->cap = cap;
    }
    memmove(&l->v[lo + 1], &l->v[lo], (l->n - lo) * sizeof *l->v);
    l->v[lo] = copy;
    l->n++;
    return 1;
}

static int uw_list_has(const uw_list *l, const char *s)
{
    return l->n && bsearch(&s, l->v, l->n, sizeof *l->v, uw_str_cmp) != NULL;
}

static void uw_list_free(uw_list *l)
{
    size_t i;
    for (i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
    memset(l, 0, sizeof *l);
}

static unsigned char *uw_read(const uw *w, const sh_mb_file *f, size_t *len)
{
    char *path = sh_mb_payload_path(w->folder, f->path), *p;
    unsigned char *bytes;
    if (!path) return NULL;
    for (p = path; *p; p++) if (*p == '/') *p = '\\';
    bytes = sh_mb_read_file(path, (size_t)-1, len);
    free(path);
    return bytes;
}

/* The size and write time of the file behind `f`; 0 when it cannot be asked. */
static int uw_stat(const uw *w, const sh_mb_file *f, unsigned long long *size, unsigned long long *mtime)
{
    char *path = sh_mb_payload_path(w->folder, f->path), *p;
    wchar_t *wide;
    WIN32_FILE_ATTRIBUTE_DATA a;
    int ok;
    if (!path) return 0;
    for (p = path; *p; p++) if (*p == '/') *p = '\\';
    wide = sh_mb_wpath(path);
    free(path);
    ok = wide && GetFileAttributesExW(wide, GetFileExInfoStandard, &a) && !(a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    free(wide);
    if (!ok) return 0;
    *size = ((unsigned long long)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    *mtime = ((unsigned long long)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
    return 1;
}

/* A decl's text as the engine reads it: the mod's names in the author's spelling written as the engine's. NULL
 * when memory ran out. */
static int uw_no_key(void *ctx, const char *key, size_t n) { (void)ctx; (void)key; (void)n; return 0; }
static char *ur_engine_text(const char *salt, const unsigned char *text, size_t len, size_t *out_len)
{
    size_t n = 0;
    char *t = sh_ma_text(salt, (const char *)text, len, uw_no_key, NULL, &n);
    if (t) { *out_len = n; return t; }
    if (n == (size_t)-1) return NULL;
    if ((t = sh_textn((const char *)text, len)) != NULL) *out_len = len;
    return t;
}

static void uw_pointer(uw *w, const char *at, const char *path, const char *sha, const char *source)
{
    size_t i;
    for (i = 0; i < w->nptrs; i++)
        if (!strcmp(w->ptrs[i].path, path) && !strcmp(w->ptrs[i].at ? w->ptrs[i].at : "", at ? at : "")) return;
    if (w->nptrs == w->cptrs) {
        size_t cap = w->cptrs ? w->cptrs * 2 : 64;
        uw_ptr *g = (uw_ptr *)realloc(w->ptrs, cap * sizeof *g);
        if (!g) { w->oom = 1; return; }
        w->ptrs = g;
        w->cptrs = cap;
    }
    memset(&w->ptrs[w->nptrs], 0, sizeof w->ptrs[0]);
    w->ptrs[w->nptrs].at = at ? sh_text(at) : NULL;
    w->ptrs[w->nptrs].path = sh_text(path);
    w->ptrs[w->nptrs].source = sh_text(source);
    strcpy_s(w->ptrs[w->nptrs].sha, sizeof w->ptrs[0].sha, sha);
    if (!w->ptrs[w->nptrs].path || !w->ptrs[w->nptrs].source || (at && !w->ptrs[w->nptrs].at)) w->oom = 1;
    w->nptrs++;
}

/* A need the build does not hold: the DOOM or product file it reaches, when one does. Names under the mod's own
 * namespace are the mod's: one the build lacks reaches nothing. */
static void uw_need_outside(uw *w, const sh_mb_need *need, char **req, int n)
{
    int r;
    char sha[SH_MB_HASH_HEX + 1], source[64], *own = sh_unit_key(need->name, strlen(need->name), w->salt, w->salt);
    if (own) { free(own); return; }
    for (r = 0; r < n; r++) {
        int got;
        if (uw_list_has(&w->looked, req[r])) {
            size_t i;
            for (i = 0; i < w->nptrs; i++) if (!w->ptrs[i].at && !strcmp(w->ptrs[i].path, req[r])) return;
            continue;   /* looked up before and absent */
        }
        uw_list_add(w, &w->looked, req[r], strlen(req[r]));
        sha[0] = source[0] = 0;
        got = w->env->game(w->env->game_context, req[r], sha, source, sizeof source);
        if (got < 0) { uw_fail(w, "the game's files cannot be read to look for %s", req[r]); return; }
        if (got == 1) {
            if (strlen(sha) != SH_MB_HASH_HEX || !source[0]) { uw_fail(w, "the game answered %s without its hash", req[r]); return; }
            uw_pointer(w, NULL, req[r], sha, source);
            return;
        }
    }
}

/* An MD6 can inherit a SnapMap-resident parent. The builder walks through it to
 * campaign assets but omits the parent itself. Recover that edge for existing
 * builds from the same typed stock walk. Only reach derived pointers already
 * in this build, never another object's files or a same-named replacement. */
static void uw_inherited_model(uw *w, const char *request)
{
    /* Many weapons inherit the same hands. Trace each parent once under the graph lock. */
    ug_parent *p = w->g->parents;
    while (p && strcmp(p->request, request)) p = p->next;
    if (!p) {
        p = calloc(1, sizeof *p);
        if (!p || !(p->request = sh_text(request))) { free(p); w->oom = 1; return; }
        if (!sh_mb_stock_closure(request, &p->ptrs, &p->count, NULL)) {
            free(p->request);
            free(p);
            uw_fail(w, "the game's files cannot be read for the inherited model %s", request);
            return;
        }
        p->next = w->g->parents;
        w->g->parents = p;
    }
    for (size_t k = 0; k < p->count; k++) {
        const char *key = p->ptrs[k].path;
        size_t at = uw_lower_bound(w->reqs, w->nreqs, key);
        for (; at < w->nreqs && !strcmp(w->reqs[at].key, key); at++) {
            size_t i = w->reqs[at].file;
            if (w->b->files[i].closure) uw_reach(w, i);
        }
    }
}

/* Tracing: what a file's needs reach inside the build; a need the build does not hold is noted for the walk that
 * makes a unit (uw_need_outside). */
static void uw_needs(uw *w, const sh_mb_file *f)
{
    size_t k;
    for (k = 0; k < f->need_count && !w->fail; k++) {
        char *req[SH_MB_NEED_REQUESTS];
        int n = sh_mb_need_requests(f->needs[k].type, f->needs[k].name, req, SH_MB_NEED_REQUESTS), r, inside = 0;
        for (r = 0; r < n; r++) inside |= uw_reach_request(w, req[r]);
        {
            /* what travels with it, wherever the need itself is met: a movie's atlas (sh_mb_need_companions) */
            char *with[SH_MB_NEED_REQUESTS];
            int wn = sh_mb_need_companions(f->needs[k].type, f->needs[k].name, with, SH_MB_NEED_REQUESTS);
            for (r = 0; r < wn; r++) (void)uw_reach_request(w, with[r]);
            sh_mb_requests_free(with, wn);
        }
        if (!w->registry || _stricmp(f->needs[k].type, "entityDef"))
            uw_reach_name(w, f->needs[k].name, strlen(f->needs[k].name));
        if (!inside) {
            if (!w->g->banks_only && w->g->has_closure && n == 1 && uw_is(f, "md6Def") && !_stricmp(f->needs[k].type, "md6Def"))
                uw_inherited_model(w, req[0]);
            if (w->noutside == w->coutside) {
                size_t cap = w->coutside ? w->coutside * 2 : 64;
                size_t *g = (size_t *)realloc(w->outside, cap * sizeof *g);
                if (!g) { w->oom = 1; sh_mb_requests_free(req, n); return; }
                w->outside = g;
                w->coutside = cap;
            }
            w->outside[w->noutside++] = k;
        }
        sh_mb_requests_free(req, n);
    }
}

/* An event a kept file posts, as the author's bank holds it. The banks are chosen once the walk settles (uw_banks). */
static void uw_event(uw *w, size_t file, uint32_t ev)
{
    uint32_t *g = (uint32_t *)realloc(w->events, (w->nevents + 1) * sizeof *g);
    size_t *by;
    if (!g) { w->oom = 1; return; }
    w->events = g;
    if (!(by = (size_t *)realloc(w->event_file, (w->nevents + 1) * sizeof *by))) { w->oom = 1; return; }
    w->event_file = by;
    g[w->nevents] = ev;
    by[w->nevents++] = file;
}

/* The event of the mod's own sound decl `f`: its request's leaf is <leaf>_<salt>.decl (modauthor.h), the game posts
 * it as play_<leaf>_<salt>, and the author's bank holds that event as play_<leaf> (modbundle.h, the sound rules).
 * 0 for a decl that borrows one of DOOM's events (no such ending). */
static int uw_sound_id(const uw *w, const sh_mb_file *f, uint32_t *ev)
{
    const char *leaf = strrchr(f->request, '/'), *dot;
    char name[600];
    size_t ll;
    leaf = leaf ? leaf + 1 : f->request;
    dot = strrchr(leaf, '.');
    ll = dot ? (size_t)(dot - leaf) : strlen(leaf);
    if (ll <= w->sl + 1 || leaf[ll - w->sl - 1] != '_' || _strnicmp(leaf + ll - w->sl, w->salt, w->sl)) return 0;
    ll -= w->sl + 1;
    if (ll + 6 > sizeof name) return 0;
    _snprintf_s(name, sizeof name, _TRUNCATE, "play_%.*s", (int)ll, leaf);
    *ev = sh_mb_fnv1_lower(name, strlen(name));
    return 1;
}

static int uw_bank_holds(const ur_file *bank, uint32_t ev)
{
    size_t k;
    for (k = 0; k < bank->nids; k++) if (bank->ids[k] == ev) return 1;
    return 0;
}

/* The banks the kept files' events need: a bank that alone holds one of them, then, for an event several banks hold
 * (an event two objects share, stored in each one's bank), one of them unless a kept bank already holds it. Wwise
 * plays an event from whichever loaded bank holds it, so one is enough. A bank is served as the same bytes whatever
 * else a unit keeps (modbundle.h sh_mb_bank_salt_events), so it brings none of its other sounds with it. */
static void uw_banks(uw *w)
{
    size_t e, i, pass;
    for (pass = 0; pass < 2; pass++)
        for (e = 0; e < w->nevents && !w->oom && !w->fail; e++) {
            size_t holders = 0, first = (size_t)-1;
            int kept = 0;
            for (i = 0; i < w->nbanks; i++) {
                const ur_file *ids = ug_refs(w, w->banks[i]);
                if (!ids) return;
                if (!uw_bank_holds(ids, w->events[e])) continue;
                holders++;
                if (first == (size_t)-1) first = w->banks[i];
                kept |= w->keep[w->banks[i]];
            }
            if (!holders || kept) continue;
            if ((pass == 0 && holders == 1) || pass == 1) {
                w->current = (long)w->event_file[e];   /* the file whose event it holds brought it */
                uw_reach(w, first);
                w->current = -1;
            }
        }
}

/* A kept render program keeps its permutations, its cooked binaries and its SPIR-V: every file under
 * generated/renderprogs/ or generated/spirv/ that is the program's or spells its name. */
static void uw_program_files(uw *w, const char *stem, const char *spirv_name)
{
    static const char *const binaries[] = { "_pc_vulkan.bin", "_pc.bin" };
    static const char *const stages[] = { ".vspv", ".fspv", ".cspv" };
    size_t i;
    for (i = 0; i < sizeof binaries / sizeof *binaries; i++) {
        char *request = sh_textf("%s%s", stem, binaries[i]);
        if (!request) { uw_fail(w, "out of memory tracing %s", stem); return; }
        uw_reach_request(w, request);
        free(request);
    }
    for (i = 0; i < sizeof stages / sizeof *stages; i++) {
        char *request = sh_mb_spirv_request(spirv_name, stages[i]);
        if (!request) { uw_fail(w, "out of memory tracing %s", stem); return; }
        uw_reach_request(w, request);
        free(request);
    }
}

static void uw_program(uw *w, const sh_mb_file *f)
{
    size_t i;
    char *stem = sh_textf("generated/renderprogs/%s", f->pname), *low = sh_text(f->pname), *p;
    if (!stem || !low) { free(stem); free(low); uw_fail(w, "out of memory tracing %s", f->pname); return; }
    uw_program_files(w, stem, f->pname);
    free(stem);
    for (p = low; *p; p++) *p = (char)uw_lower((unsigned char)*p);
    for (i = uw_lower_bound(w->perms, w->nperms, low); i < w->nperms && !strcmp(w->perms[i].key, low) && !w->fail; i++) {
        const char *request = w->b->files[w->perms[i].file].request;
        uw_reach(w, w->perms[i].file);
        stem = sh_textn(request, strlen(request) - 5);
        if (!stem) { uw_fail(w, "out of memory tracing %s", request); break; }
        uw_program_files(w, stem, request);
        free(stem);
    }
    free(low);
}

/* The four numbers of `{ a, b, c, d }` after `key` in an engine text. */
static int uw_vec4(const char *t, const char *key, double v[4])
{
    const char *p = t;
    size_t kl = strlen(key);
    while ((p = strstr(p, key)) != NULL) {
        const char *q = p + kl;
        int i;
        if ((p > t && (isalnum((unsigned char)p[-1]) || p[-1] == '_')) || isalnum((unsigned char)*q) || *q == '_') {
            p = q;
            continue;
        }
        while (*q == ' ' || *q == '\t') q++;
        if (*q != '{') { p = q; continue; }
        q++;
        for (i = 0; i < 4; i++) {
            char *end;
            while (*q == ' ' || *q == '\t' || *q == ',' || *q == '\r' || *q == '\n') q++;
            v[i] = strtod(q, &end);
            if (end == q) return 0;
            q = end;
        }
        return 1;
    }
    return 0;
}

/* The name after `landpagefile` (quoted or bare), malloc'd. */
static char *uw_landpage(const char *t)
{
    const char *p = t;
    while ((p = strstr(p, "landpagefile")) != NULL) {
        const char *q = p + 12, *e;
        if ((p > t && (isalnum((unsigned char)p[-1]) || p[-1] == '_')) || isalnum((unsigned char)*q) || *q == '_') {
            p = q;
            continue;
        }
        while (*q == ' ' || *q == '\t') q++;
        if (*q == '"') { q++; e = strchr(q, '"'); }
        else for (e = q; *e && !strchr(" \t\r\n;}", *e); e++) {}
        return e && e > q ? sh_textn(q, (size_t)(e - q)) : NULL;
    }
    return NULL;
}

/* The quoted value after `key =` at p (the key a whole word), malloc'd, or NULL. */
static char *uw_value_at(const char *t, const char *p, const char *key)
{
    const char *q = p + strlen(key), *e;
    if ((p > t && (isalnum((unsigned char)p[-1]) || p[-1] == '_')) || isalnum((unsigned char)*q) || *q == '_') return NULL;
    while (*q == ' ' || *q == '\t') q++;
    if (*q++ != '=') return NULL;
    while (*q == ' ' || *q == '\t') q++;
    if (*q++ != '"' || !(e = strchr(q, '"'))) return NULL;
    return sh_textn(q, (size_t)(e - q));
}

typedef struct ub { char *p; size_t n, cap; int oom; } ub;

static void ub_put(ub *o, const char *s, size_t n)
{
    if (o->oom) return;
    if (o->n + n + 1 > o->cap) {
        size_t cap = o->cap ? o->cap : 4096;
        char *g;
        while (cap < o->n + n + 1) cap *= 2;
        if (!(g = (char *)realloc(o->p, cap))) { o->oom = 1; return; }
        o->p = g;
        o->cap = cap;
    }
    memcpy(o->p + o->n, s, n);
    o->n += n;
    o->p[o->n] = 0;
}
static void ub_puts(ub *o, const char *s) { ub_put(o, s, strlen(s)); }

/* --------------------------------------------------------------- refs ---- */

/* A file's refs are what a closure takes from its bytes: a function of the bytes, the mod's salt and the namespace
 * its binaries spell, so they are made once per content and kept in <folder>\.build\refs.cache. One record per
 * file, a line per fact, fields separated by tabs ('\', tab, line ends and NUL escaped):
 *   snapmap-plus refs 5 <SH_MB_RULES> <salt> <spelled namespace>
 *   F <path> <sha256> <size> <write time> <flags>     flags: 1 spells namespace, 2 dynamic script, 4 conductor list
 *   S <#str_ key>       K <name key>      R <name key every spelling of which is a registry's entityDef field>
 *   B <board family key> <squares, hex>
 *   Q <require name>    L <string literal>    N <on.<event> name>    O <owns("<name>") name>
 *   I <event id, hex> ...                     a sound bank's events
 *   T <aiType or memberType value>            an enumerated decl's
 *   P <aiType value> <entityDef> ...          the entityDefs of the block an aiType stands in
 * The size and write time are the file's when its bytes hashed to the build's: a unit is made without reading a
 * file that still has them. A file of pixels (sh_mb_pixel_kind) has no facts and is never read for them. */
#define UR_FILE "refs.cache"
#define UR_HEAD "snapmap-plus refs 5"

static void ur_esc(ub *o, const char *s, size_t n)
{
    size_t i, from = 0;
    for (i = 0; i < n; i++) {
        const char *e = s[i] == '\\' ? "\\\\" : s[i] == '\t' ? "\\t" : s[i] == '\n' ? "\\n" : s[i] == '\r' ? "\\r"
                      : s[i] == 0 ? "\\0" : NULL;
        if (!e) continue;
        ub_put(o, s + from, i - from);
        ub_put(o, e, 2);
        from = i + 1;
    }
    ub_put(o, s + from, n - from);
}

static void ur_line(ub *o, char tag, const char *s, size_t n)
{
    char head[2];
    head[0] = tag;
    head[1] = '\t';
    ub_put(o, head, 2);
    ur_esc(o, s, n);
    ub_put(o, "\n", 1);
}

/* The field at *p, which ends at a tab or at `end`: unescaped in place and NUL-terminated; *p moves past its tab. */
static void ur_field(char **p, char *end, ur_str *out)
{
    char *r = *p, *w = *p;
    out->s = w;
    while (r < end && *r != '\t') {
        if (*r == '\\' && r + 1 < end) {
            r++;
            *w++ = *r == 't' ? '\t' : *r == 'n' ? '\n' : *r == 'r' ? '\r' : *r == '0' ? 0 : *r;
            r++;
        } else *w++ = *r++;
    }
    *p = r < end ? r + 1 : end;
    out->n = (size_t)(w - out->s);
    *w = 0;
}

static void ur_free(ur_file *r)
{
    free(r->strings);
    free(r->keys);
    free(r->key_reg);
    free(r->requires);
    free(r->literals);
    free(r->binds);
    free(r->assets);
    free(r->uses);
    free(r->kits);
    free(r->owns);
    free(r->posts);
    free(r->types);
    free(r->pairs);
    free(r->pair_defs);
    free(r->ids);
    free(r->own);
    memset(r, 0, sizeof *r);
}

/* Read a record's fact lines ([text, end), each ending in a line end) into `r`, which keeps pointing into them.
 * 0 when a line is none the cache writes, or memory ran out. */
static int ur_parse(char *text, char *end, ur_file *r)
{
    size_t ns = 0, nk = 0, nq = 0, nl = 0, nn = 0, nt = 0, np = 0, npd = 0, ni = 0, na = 0, nu = 0, ne = 0, no = 0, ng = 0, used = 0;
    char *p, *line_end, *q;
    for (p = text; p < end; p = line_end + 1) {
        if (!(line_end = (char *)memchr(p, '\n', (size_t)(end - p))) || line_end - p < 2 || p[1] != '\t') return 0;
        switch (p[0]) {
        case 'S': ns++; break;
        case 'K': case 'R': nk++; break;
        case 'B': break;
        case 'Q': nq++; break;
        case 'L': nl++; break;
        case 'N': nn++; break;
        case 'A': na++; break;
        case 'U': nu++; break;
        case 'O': no++; break;
        case 'G': ng++; break;
        case 'E': ne++; break;
        case 'T': nt++; break;
        case 'P': np++; for (q = p + 2; q < line_end; q++) if (*q == '\t') npd++; break;
        case 'I': for (q = p + 2; q < line_end; q++) if (*q != ' ' && (q == p + 2 || q[-1] == ' ')) ni++; break;
        default: return 0;
        }
    }
    r->strings = (ur_str *)calloc(ns + 1, sizeof(ur_str));
    r->keys = (ur_str *)calloc(nk + 1, sizeof(ur_str));
    r->key_reg = (unsigned char *)calloc(nk + 1, 1);
    r->requires = (ur_str *)calloc(nq + 1, sizeof(ur_str));
    r->literals = (ur_str *)calloc(nl + 1, sizeof(ur_str));
    r->binds = (ur_str *)calloc(nn + 1, sizeof(ur_str));
    r->assets = (ur_str *)calloc(na + 1, sizeof(ur_str));
    r->uses = (ur_str *)calloc(nu + 1, sizeof(ur_str));
    r->kits = (ur_str *)calloc(ng + 1, sizeof(ur_str));
    r->owns = (ur_str *)calloc(no + 1, sizeof(ur_str));
    r->posts = (uint32_t *)calloc(ne + 1, sizeof(uint32_t));
    r->types = (ur_str *)calloc(nt + 1, sizeof(ur_str));
    r->pairs = (ur_pair *)calloc(np + 1, sizeof(ur_pair));
    r->pair_defs = (ur_str *)calloc(npd + 1, sizeof(ur_str));
    r->ids = (uint32_t *)calloc(ni + 1, sizeof(uint32_t));
    if (!r->strings || !r->keys || !r->key_reg || !r->requires || !r->literals || !r->binds || !r->types || !r->pairs ||
        !r->pair_defs || !r->ids || !r->assets || !r->uses || !r->posts || !r->kits || !r->owns)
        return 0;
    for (p = text; p < end; p = line_end + 1) {
        ur_str field;
        line_end = (char *)memchr(p, '\n', (size_t)(end - p));
        q = p + 2;
        switch (p[0]) {
        case 'S': ur_field(&q, line_end, &r->strings[r->nstrings++]); break;
        case 'K': case 'R':
            r->key_reg[r->nkeys] = p[0] == 'R';
            ur_field(&q, line_end, &r->keys[r->nkeys++]);
            break;
        case 'B':
            ur_field(&q, line_end, &field);
            r->board = field.s;
            ur_field(&q, line_end, &field);
            r->board_mask = (unsigned)strtoul(field.s, NULL, 16);
            break;
        case 'Q': ur_field(&q, line_end, &r->requires[r->nrequires++]); break;
        case 'L': ur_field(&q, line_end, &r->literals[r->nliterals++]); break;
        case 'N': ur_field(&q, line_end, &r->binds[r->nbinds++]); break;
        case 'A': ur_field(&q, line_end, &r->assets[r->nassets++]); break;
        case 'U': ur_field(&q, line_end, &r->uses[r->nuses++]); break;
        case 'G': ur_field(&q, line_end, &r->kits[r->nkits++]); break;
        case 'O': ur_field(&q, line_end, &r->owns[r->nowns++]); break;
        case 'E': r->posts[r->nposts++] = (uint32_t)strtoul(q, NULL, 16); break;
        case 'T': ur_field(&q, line_end, &r->types[r->ntypes++]); break;
        case 'P': {
            ur_pair *pair = &r->pairs[r->npairs++];
            ur_field(&q, line_end, &pair->type);
            pair->defs = &r->pair_defs[used];
            while (q < line_end && used < npd) { ur_field(&q, line_end, &pair->defs[pair->ndefs++]); used++; }
            break;
        }
        default:
            while (q < line_end && r->nids < ni) {
                char *stop = q;
                r->ids[r->nids++] = (uint32_t)strtoul(q, &stop, 16);
                if (stop == q) break;
                for (q = stop; q < line_end && *q == ' '; q++) {}
            }
            break;
        }
    }
    return 1;
}

static void ur_put_list(ub *o, char tag, const ur_str *v, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) ur_line(o, tag, v[i].s, v[i].n);
}

/* The record of `path` as the cache file holds it. */
static void ur_put(ub *o, const char *path, const char *sha, const ur_file *r)
{
    char num[96];
    size_t i, k;
    ub_puts(o, "F\t");
    ur_esc(o, path, strlen(path));
    ub_puts(o, "\t");
    ub_puts(o, sha);
    _snprintf_s(num, sizeof num, _TRUNCATE, "\t%llu\t%llu\t%d\n", r->size, r->mtime,
                (r->found ? 1 : 0) | (r->dynamic ? 2 : 0) | (r->conductor ? 4 : 0));
    ub_puts(o, num);
    ur_put_list(o, 'S', r->strings, r->nstrings);
    for (i = 0; i < r->nkeys; i++) ur_line(o, r->key_reg[i] ? 'R' : 'K', r->keys[i].s, r->keys[i].n);
    if (r->board) {
        ub_puts(o, "B\t");
        ur_esc(o, r->board, strlen(r->board));
        _snprintf_s(num, sizeof num, _TRUNCATE, "\t%x\n", r->board_mask);
        ub_puts(o, num);
    }
    ur_put_list(o, 'Q', r->requires, r->nrequires);
    ur_put_list(o, 'L', r->literals, r->nliterals);
    ur_put_list(o, 'N', r->binds, r->nbinds);
    ur_put_list(o, 'A', r->assets, r->nassets);
    ur_put_list(o, 'U', r->uses, r->nuses);
    ur_put_list(o, 'G', r->kits, r->nkits);
    ur_put_list(o, 'O', r->owns, r->nowns);
    for (i = 0; i < r->nposts; i++) {
        _snprintf_s(num, sizeof num, _TRUNCATE, "E\t%x\n", r->posts[i]);
        ub_puts(o, num);
    }
    if (r->nids) {
        ub_puts(o, "I\t");
        for (i = 0; i < r->nids; i++) {
            _snprintf_s(num, sizeof num, _TRUNCATE, i ? " %x" : "%x", r->ids[i]);
            ub_puts(o, num);
        }
        ub_puts(o, "\n");
    }
    ur_put_list(o, 'T', r->types, r->ntypes);
    for (i = 0; i < r->npairs; i++) {
        ub_puts(o, "P\t");
        ur_esc(o, r->pairs[i].type.s, r->pairs[i].type.n);
        for (k = 0; k < r->pairs[i].ndefs; k++) {
            ub_puts(o, "\t");
            ur_esc(o, r->pairs[i].defs[k].s, r->pairs[i].defs[k].n);
        }
        ub_puts(o, "\n");
    }
}

/* A small set of byte strings in the order they were first added, each with a flag. */
typedef struct ur_set { ur_str *v; unsigned char *flag; size_t n, cap; int oom; } ur_set;

static void ur_set_add(ur_set *s, const char *p, size_t n, int flag)
{
    size_t i;
    for (i = 0; i < s->n; i++)
        if (s->v[i].n == n && !memcmp(s->v[i].s, p, n)) { s->flag[i] &= (unsigned char)flag; return; }
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 32;
        ur_str *g = (ur_str *)realloc(s->v, cap * sizeof *g);
        unsigned char *h;
        if (!g) { s->oom = 1; return; }
        s->v = g;
        if (!(h = (unsigned char *)realloc(s->flag, cap))) { s->oom = 1; return; }
        s->flag = h;
        s->cap = cap;
    }
    if (!(s->v[s->n].s = (char *)malloc(n + 1))) { s->oom = 1; return; }
    memcpy(s->v[s->n].s, p, n);
    s->v[s->n].s[n] = 0;
    s->v[s->n].n = n;
    s->flag[s->n++] = (unsigned char)flag;
}

static void ur_set_put(ub *o, ur_set *s, char tag, char flagged)
{
    size_t i;
    for (i = 0; i < s->n; i++) {
        ur_line(o, s->flag[i] ? flagged : tag, s->v[i].s, s->v[i].n);
        free(s->v[i].s);
    }
    if (s->oom) o->oom = 1;
    free(s->v);
    free(s->flag);
    memset(s, 0, sizeof *s);
}

/* Every #str_<key> the author's text writes, in the author's spelling. */
static void ur_strings(ub *o, const unsigned char *t, size_t n)
{
    ur_set set = {0};
    size_t i;
    for (i = 0; i + 5 < n; i++) {
        size_t k;
        if (t[i] != '#' || _strnicmp((const char *)t + i, "#str_", 5)) continue;
        for (k = i + 5; k < n && ((t[k] >= 'a' && t[k] <= 'z') || (t[k] >= 'A' && t[k] <= 'Z') ||
                                  (t[k] >= '0' && t[k] <= '9') || t[k] == '_' || t[k] == '.' || t[k] == '-');
             k++) {}
        if (k > i + 5) ur_set_add(&set, (const char *)t + i + 5, k - i - 5, 0);
        i = k;
    }
    ur_set_put(o, &set, 'S', 'S');
}

/* Every name the bytes spell under mods/<ns>/, read as the build's own; 1 when any is spelled. */
static int ur_keys(ub *o, const unsigned char *t, size_t n, const char *ns, const char *salt)
{
    ur_set set = {0};
    size_t i, nl = strlen(ns);
    int found = 0;
    for (i = 0; i + 6 + nl <= n; i++) {
        char *k;
        if (uw_lower(t[i]) != 'm' || !uw_ns_at((const char *)t + i, n - i, ns, nl)) continue;
        found = 1;
        k = uw_key_run((const char *)t + i, n - i, nl, salt);
        if (k) { ur_set_add(&set, k, strlen(k), uw_registry_def(t, i)); free(k); }
        i += 4 + nl;
    }
    ur_set_put(o, &set, 'K', 'R');
    return found;
}

/* A material that draws from one of the mod's boards keeps the squares its virtualmapping covers (w, h, x, y as
 * fractions of the family's side; a family is 4 x 4 squares) and square 1, or the whole family when the mapping
 * cannot be read. */
static void ur_board(ub *o, const char *engine, const char *salt)
{
    char *family = uw_landpage(engine), *key, num[32];
    double v[4];
    unsigned want = 0xFFFFu;
    if (!family) return;
    key = sh_unit_key(family, strlen(family), salt, salt);
    free(family);
    if (!key) return;
    if (uw_vec4(engine, "virtualmapping", v) && v[0] > 0 && v[1] > 0 && v[2] >= 0 && v[3] >= 0 && v[2] + v[0] <= 1.0000001 &&
        v[3] + v[1] <= 1.0000001) {
        int c0 = (int)(v[2] * 4), c1 = (int)((v[2] + v[0]) * 4 - 1e-9), r0 = (int)(v[3] * 4),
            r1 = (int)((v[3] + v[1]) * 4 - 1e-9), r, c;
        want = 0;
        if (c1 > 3) c1 = 3;
        if (r1 > 3) r1 = 3;
        for (r = r0; r <= r1; r++)
            for (c = c0; c <= c1; c++) want |= 1u << (r * 4 + c);
        /* Square 1 too, always: with no _q members the family's coarsest page (mip 11) is read from square 1
         * alone (idMegaTexture2's page lookup), so a cut without it has no page there. */
        want |= 1u;
    }
    ub_puts(o, "B\t");
    ur_esc(o, key, strlen(key));
    _snprintf_s(num, sizeof num, _TRUNCATE, "\t%x\n", want);
    ub_puts(o, num);
    free(key);
}

/* An enumerated decl names its AI type by number (aiType, an encounter's memberType): each value, and each number
 * in it. */
static void ur_types(ub *o, const char *text)
{
    static const char *const keys[] = { "aiType", "memberType", NULL };
    int k;
    for (k = 0; keys[k]; k++)
        for (const char *p = text; (p = strstr(p, keys[k])) != NULL; p++) {
            char *v = uw_value_at(text, p, keys[k]);
            if (v) {
                char *ctx, *word;
                ur_line(o, 'T', v, strlen(v));
                for (word = strtok_s(v, " \t", &ctx); word; word = strtok_s(NULL, " \t", &ctx))
                    if (strspn(word, "0123456789") == strlen(word)) ur_line(o, 'T', word, strlen(word));
                free(v);
            }
        }
}

/* A DOOM file the mod changes (the conductor's list) pairs an AI type with an entityDef in one block: each aiType
 * with the entityDefs of the innermost block around it. */
static void ur_pairs(ub *o, const char *reg)
{
    for (const char *p = reg; (p = strstr(p, "aiType")) != NULL; p++) {
        char *v = uw_value_at(reg, p, "aiType");
        const char *open = p, *close = p;
        int depth = 0, any = 0;
        if (!v) continue;
        while (open > reg && !(*open == '{' && depth == 0)) { if (*open == '}') depth++; else if (*open == '{') depth--; open--; }
        depth = 0;
        while (*close && !(*close == '}' && depth == 0)) { if (*close == '{') depth++; else if (*close == '}') depth--; close++; }
        for (const char *q = open; q < close; q++) {
            char *def;
            if (strncmp(q, "entityDef", 9) || !(def = uw_value_at(reg, q, "entityDef"))) continue;
            if (!any) { ub_puts(o, "P\t"); ur_esc(o, v, strlen(v)); any = 1; }
            ub_puts(o, "\t");
            ur_esc(o, def, strlen(def));
            free(def);
        }
        if (any) ub_puts(o, "\n");
        free(v);
    }
}

typedef struct ur_scan { ub *o; const char *salt; ur_set literals, assets, uses, posts, owns, kits; int dynamic; } ur_scan;

/* A request one of the mod's own names may be at, as an asset ref. */
static void ur_asset_request(ur_scan *c, char *request)
{
    char *p;
    if (!request) { c->assets.oom = 1; return; }
    for (p = request; *p; p++) *p = (char)uw_lower((unsigned char)*p);
    ur_set_add(&c->assets, request, strlen(request), 0);
    free(request);
}

/* The decl `name` of `type` the script names, under the mod's namespace as the runtime resolves a short name
 * (script_runtime.c check_name): the requests it may be at. */
static void ur_asset_decl(ur_scan *c, const char *type, const char *name, int sound)
{
    char *full = !strncmp(name, "mods/", 5) ? sh_text(name)
               : sound ? sh_textf(SH_MA_SOUND_NAME, c->salt, name, c->salt) : sh_textf("mods/%s/%s", c->salt, name);
    char *req[SH_MB_NEED_REQUESTS];
    int n, i;
    if (!full) { c->assets.oom = 1; return; }
    n = sh_mb_need_requests(type, full, req, SH_MB_NEED_REQUESTS);
    for (i = 0; i < n; i++) ur_asset_request(c, req[i]);
    free(full);
}

/* What a script's asset call names among the mod's own files (modbundle.h SH_MB_SCRIPT_ASSET): a decl by its type,
 * a sound file where the runtime looks for it (script_api_audio.c eng_read_asset), a bank's event by its id. One of
 * DOOM's own, written native("<name>"), is a need of the script the build recorded. */
static void ur_asset(ur_scan *c, const char *call, const char *name, size_t len)
{
    char low[1026];
    size_t i;
    if (!len || len > 1000) return;
    for (i = 0; i < len; i++) {
        low[i] = (char)uw_lower((unsigned char)name[i]);
        if (low[i] == '\\') low[i] = '/';
    }
    low[len] = 0;
    if (!strcmp(call, "audio.post_event")) {
        char hex[16];
        _snprintf_s(hex, sizeof hex, _TRUNCATE, "%x", sh_mb_fnv1_lower(name, len));
        ur_set_add(&c->posts, hex, strlen(hex), 0);
    } else if (!strcmp(call, "sound")) ur_asset_decl(c, "sound", low, 1);
    else if (!strcmp(call, "spawn") || !strcmp(call, "play_effect") || !strcmp(call, "enemy.bind")) ur_asset_decl(c, "entityDef", low, 0);
    else if (!strcmp(call, "hud.image") || !strcmp(call, "hud.image_rot")) ur_asset_decl(c, "material", low, 0);
    else if (!strncmp(call, "decl ", 5)) {
        const char *type = sh_mb_decl_type(call + 5, strlen(call + 5));
        if (type) ur_asset_decl(c, type, low, 0);
    } else if (!strcmp(call, "audio.play_wav") || !strcmp(call, "audio.play_speech")) {
        if (call[11] == 's') {
            /* a line's name: its .wav (script_api_audio.c l_audio_play_speech) */
            if (len > 5 && !strcmp(low + len - 5, ".decl")) { len -= 5; low[len] = 0; }
            if (!(len > 4 && !strcmp(low + len - 4, ".wav"))) { memcpy(low + len, ".wav", 5); len += 4; }
        }
        if (!strncmp(low, "mods/", 5)) ur_asset_request(c, sh_text(low));
        else {
            ur_asset_request(c, sh_textf("mods/%s/%s", c->salt, low));
            if (strncmp(low, "sound/", 6) && strncmp(low, "audio/", 6)) {
                ur_asset_request(c, sh_textf("mods/%s/sound/%s", c->salt, low));
                ur_asset_request(c, sh_textf("mods/%s/audio/%s", c->salt, low));
            }
        }
    }
}

static void ur_call_cb(void *context, int what, const char *event, const char *name, size_t len, int line)
{
    ur_scan *c = (ur_scan *)context;
    (void)line;
    if ((what & 0xFF) == SH_MB_SCRIPT_REQUIRE) {
        if (name && len) ur_line(c->o, 'Q', name, len);
    } else if ((what & 0xFF) == SH_MB_SCRIPT_BIND) {
        if ((what & SH_MB_SCRIPT_DYNAMIC) || !name || !len) c->dynamic = 1;
        else ur_line(c->o, 'N', name, len);
    } else if ((what & 0xFF) == SH_MB_SCRIPT_ASSET) {
        if (name && len && !(what & (SH_MB_SCRIPT_DYNAMIC | SH_MB_SCRIPT_NATIVE))) {
            char kit = !strcmp(event, "enemy.class") ? 'e' :
                       (!strcmp(event, "weapon.class") || !strcmp(event, "weapon.register")) ? 'w' :
                       !strcmp(event, "world.register_module") ? 'm' : 0;
            if (kit && len <= 1024) {
                char buf[1026];
                buf[0] = kit;
                memcpy(buf + 1, name, len);
                buf[len + 1] = 0;
                ur_set_add(&c->kits, buf, len + 1, 0);
            } else ur_asset(c, event, name, len);
        }
    } else if ((what & 0xFF) == SH_MB_SCRIPT_USES) {
        if (name && len && len <= 1024 && !(what & SH_MB_SCRIPT_DYNAMIC)) ur_set_add(&c->uses, name, len, 0);
    } else if ((what & 0xFF) == SH_MB_SCRIPT_OWNS) {
        if (name && len && len <= 1024 && !(what & SH_MB_SCRIPT_DYNAMIC)) ur_set_add(&c->owns, name, len, 0);
    } else if ((what & 0xFF) == SH_MB_SCRIPT_MAP) {
        c->dynamic = 1;
    } else if ((what & 0xFF) == SH_MB_SCRIPT_HOOK) {
        if (event && (!strcmp(event, "tick") || !strcmp(event, "hud_paint") ||
                      !strcmp(event, "camera") || !strcmp(event, "player_input") ||
                      !strcmp(event, "player_move") || !strcmp(event, "player_anim") ||
                      !strcmp(event, "weapon_fire") || !strcmp(event, "event")))
            c->dynamic = 1;
    }
}

/* A literal a closure can read as a name (uw_literal_names) or as a module's (uw_literal_module); any other
 * reaches nothing and is not kept. */
static int ur_literal_cb(void *context, const char *s, size_t n)
{
    ur_scan *c = (ur_scan *)context;
    size_t i, text = 0;
    int letters = 0, named;
    if (!n || n > 1024) return 1;
    while (text < n && s[text]) text++;
    for (i = 0; i < n; i++) letters |= (s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z');
    named = letters && !memchr(s, ' ', text) && !memchr(s, '\n', text);
    if (named || (n <= 200 && sh_mb_script_module_name(s, n))) ur_set_add(&c->literals, s, n, 0);
    return !c->literals.oom;
}

/* A sound bank's event ids: the HIRC chunk's Event objects (an Event's id is the FNV-1 of its name). */
typedef struct ur_bank_out { ub *o; int any; } ur_bank_out;
static void ur_bank_cb(void *context, uint32_t id, uint32_t body_sum)
{
    ur_bank_out *c = (ur_bank_out *)context;
    char num[16];
    (void)body_sum;
    _snprintf_s(num, sizeof num, _TRUNCATE, c->any ? " %x" : "I\t%x", id);
    ub_puts(c->o, num);
    c->any = 1;
}

static void ur_bank(ub *o, const unsigned char *bytes, size_t len)
{
    ur_bank_out c = { o, 0 };
    (void)sh_mb_bank_event_ids(bytes, len, ur_bank_cb, &c);
    if (c.any) ub_puts(o, "\n");
}

/* The refs of `f` from its bytes (malloc'd; NULL when memory ran out). */
static ur_file *ur_make(const char *salt, const char *spell, const sh_mb_file *f, const unsigned char *bytes, size_t len)
{
    ub o = {0};
    ur_file *r;
    char stem[SH_MB_BANK_STEM_MAX + 1];
    int found = 0, dynamic = 0, conductor = 0;
    ub_put(&o, "", 0);
    if (f->is_decl || f->is_module) {
        size_t elen = 0;
        char *engine = f->stock ? sh_textn((const char *)bytes, len) : ur_engine_text(salt, bytes, len, &elen);
        if (f->stock && engine) elen = len;
        if (!engine) { free(o.p); return NULL; }
        ur_strings(&o, bytes, len);
        ur_keys(&o, (const unsigned char *)engine, elen, salt, salt);
        if (uw_is(f, "material") || uw_is(f, "material2")) ur_board(&o, engine, salt);
        if (sh_unit_enumerated_type(f->ptype)) ur_types(&o, engine);
        ur_pairs(&o, engine);
        if (uw_is(f, "entityDef") && strstr(engine, "aiTypeList")) {
            sh_dt *tree = sh_dt_parse(engine, elen, NULL, 0);
            conductor = tree && sh_dt_at(sh_dt_root(tree), "edit/aiTypeList") != NULL;
            sh_dt_free(tree);
        }
        free(engine);
    } else if (sh_mb_script_request(f->request, NULL, NULL) > 0) {
        ur_scan c;
        memset(&c, 0, sizeof c);
        c.o = &o;
        c.salt = salt;
        ur_strings(&o, bytes, len);
        sh_mb_script_scan((const char *)bytes, len, ur_call_cb, &c);
        if (!sh_mb_script_literals((const char *)bytes, len, ur_literal_cb, &c)) o.oom = 1;
        ur_set_put(&o, &c.literals, 'L', 'L');
        ur_set_put(&o, &c.assets, 'A', 'A');
        ur_set_put(&o, &c.uses, 'U', 'U');
        ur_set_put(&o, &c.owns, 'O', 'O');
        ur_set_put(&o, &c.kits, 'G', 'G');
        ur_set_put(&o, &c.posts, 'E', 'E');
        dynamic = c.dynamic;
    } else if (sh_mb_bank_stem(f->request, stem, sizeof stem)) {
        ur_bank(&o, bytes, len);
    } else {
        found = ur_keys(&o, bytes, len, spell, salt);
    }
    if (o.oom || !(r = (ur_file *)calloc(1, sizeof *r))) { free(o.p); return NULL; }
    r->own = o.p;
    if (!ur_parse(o.p, o.p + o.n, r)) { ur_free(r); free(r); return NULL; }
    r->found = found;
    r->dynamic = dynamic;
    r->conductor = conductor;
    return r;
}

/* The squares of the board family `key` a material draws from. */
static void uw_board(uw *w, const char *key, unsigned want)
{
    size_t i = uw_lower_bound(w->fams, w->nfams, key);
    for (; i < w->nfams && !strcmp(w->fams[i].key, key); i++) {
        int member = 0;
        if (sh_mb_vt_member(w->b->files[w->fams[i].file].request, NULL, &member) && member >= 1 && member <= 16 &&
            (want & (1u << (member - 1))))
            uw_reach(w, w->fams[i].file);
    }
}

static int uw_decl_folder(uw *w, const char *name, size_t len)
{
    char *prefix = sh_textf("generated/decls/%.*s/", (int)len, name);
    size_t at;
    int found;
    if (!prefix) { w->oom = 1; return 0; }
    at = uw_lower_bound(w->reqs, w->nreqs, prefix);
    found = at < w->nreqs && !strncmp(w->reqs[at].key, prefix, strlen(prefix));
    free(prefix);
    return found;
}

/* The engine names a script's literal may stand for (each malloc'd, NULL where none): in the author's spelling, in
 * the engine's, mod-relative, after a decl type's folder, and as the runtime names a sound or looks for a sound
 * file by a short name (script_runtime.c check_name; script_api_audio.c eng_read_asset), so a table of sound names
 * needs nothing more than any other table of names. Returns the count. */
#define UW_LITERAL_NAMES 6
static size_t uw_literal_names(uw *w, const char *s, size_t n, char *cand[UW_LITERAL_NAMES])
{
    char *lit;
    size_t i, m = 0;
    int letters = 0;
    memset(cand, 0, UW_LITERAL_NAMES * sizeof *cand);
    if (!n || n > 1024) return 0;
    if (!(lit = sh_textn(s, n))) { w->oom = 1; return 0; }
    for (i = 0; i < n; i++) {
        lit[i] = (char)uw_lower((unsigned char)lit[i]);
        if (lit[i] == '\\') lit[i] = '/';
        if (lit[i] >= 'a' && lit[i] <= 'z') letters = 1;
    }
    if (!letters || strchr(lit, ' ') || strchr(lit, '\n')) { free(lit); return 0; }
    cand[m++] = sh_ma_engine_name(w->salt, lit, n);
    if (!strncmp(lit, "mods/", 5)) cand[m++] = sh_text(lit);
    else {
        const char *slash = strchr(lit, '/');
        cand[m++] = sh_textf("mods/%s/%s", w->salt, lit);
        if (slash && slash[1] && uw_decl_folder(w, lit, (size_t)(slash - lit)))
            cand[m++] = sh_textf("mods/%s/%s", w->salt, slash + 1);
        if (n > 4 && !strcmp(lit + n - 4, ".wav")) {
            cand[m++] = sh_textf("mods/%s/sound/%s", w->salt, lit);
            cand[m++] = sh_textf("mods/%s/audio/%s", w->salt, lit);
        } else cand[m++] = sh_textf(SH_MA_SOUND_NAME, w->salt, lit, w->salt);
    }
    free(lit);
    return m;
}

/* A script's string literal reaches the file of exactly that name: a table of names needs nothing more. A name the
 * script builds while it runs reaches nothing by itself; the script says so with uses("<prefix>") (uw_uses). */
static void uw_literal(uw *w, const char *s, size_t n)
{
    char *cand[UW_LITERAL_NAMES];
    size_t c, m = uw_literal_names(w, s, n, cand);
    for (c = 0; c < m; c++) {
        char *k = cand[c] ? sh_unit_key(cand[c], strlen(cand[c]), w->salt, w->salt) : NULL;
        if (k) { uw_reach_key(w, k); free(k); }
        free(cand[c]);
    }
}

/* uses("<prefix>"): every file of the mod whose path in the mod's folder begins with the prefix (any case, '\\'
 * as '/'), as the author sees the folder: uses("effects/boss_"), uses("sounds/"), uses("materials/rust"). */
static void uw_uses(uw *w, const char *prefix, size_t n)
{
    size_t i, k;
    for (i = 0; i < w->b->file_count; i++) {
        const sh_mb_file *f = &w->b->files[i];
        if (f->absent || !f->path || strlen(f->path) < n) continue;
        for (k = 0; k < n; k++) {
            int c = uw_lower((unsigned char)prefix[k]);
            if ((c == '\\' ? '/' : c) != uw_lower((unsigned char)f->path[k])) break;
        }
        if (k == n) uw_reach(w, i);
    }
}

/* The mod's entityDef files whose key is that of the engine name `name` (n bytes). */
static void uw_defs_named(uw *w, const char *name, size_t n, uw_script *s)
{
    char *k = sh_unit_key(name, n, w->salt, w->salt);
    size_t at;
    if (!k) return;
    at = uw_lower_bound(w->keys, w->nkeys, k);
    for (; at < w->nkeys && !strcmp(w->keys[at].key, k); at++) {
        size_t j = w->keys[at].file, d;
        const sh_mb_file *f = &w->b->files[j];
        int have = 0;
        if (f->stock || !uw_is(f, "entityDef")) continue;
        for (d = 0; d < s->ndefs && !have; d++) have = s->defs[d] == j;
        if (have) continue;
        if (s->ndefs == s->cdefs) {
            size_t cap = s->cdefs ? s->cdefs * 2 : 4;
            size_t *g = (size_t *)realloc(s->defs, cap * sizeof *g);
            if (!g) { w->oom = 1; break; }
            s->defs = g;
            s->cdefs = cap;
        }
        s->defs[s->ndefs++] = j;
    }
    free(k);
}

/* An entry script's on.<event> bind, or an owns() name, that names one of the mod's entityDefs attaches the script to
 * it. A string that only happens to spell a name attaches nothing (docs/authoring.md, "Apply to map"). */
static void uw_script_names(uw *w, const char *s, size_t n, uw_script *sc)
{
    char *cand[UW_LITERAL_NAMES];
    size_t m = uw_literal_names(w, s, n, cand), i;
    for (i = 0; i < m; i++) if (cand[i]) { uw_defs_named(w, cand[i], strlen(cand[i]), sc); free(cand[i]); }
}

static void uw_script_add_def(uw *w, uw_script *s, size_t j)
{
    size_t d;
    for (d = 0; d < s->ndefs; d++) if (s->defs[d] == j) return;
    if (s->ndefs == s->cdefs) {
        size_t cap = s->cdefs ? s->cdefs * 2 : 4;
        size_t *g = (size_t *)realloc(s->defs, cap * sizeof *g);
        if (!g) { w->oom = 1; return; }
        s->defs = g;
        s->cdefs = cap;
    }
    s->defs[s->ndefs++] = j;
}

static long uw_object_file(const uw *w, const char *name, int *kind);
static long uw_asset_file(const uw *w, const char *name, char **key);

/* A script's explicit owners take precedence over inferred kit bindings
 * and hook arguments. A local library with a kit's name wins at runtime. */
static void uw_script_owns(uw *w, const char *name, char kit, uw_script *sc)
{
    if (kit) {
        const char *lib = kit == 'w' ? "weapon" : kit == 'e' ? "enemy" : kit == 'm' ? "world" : NULL;
        if (!lib) return;
        char *path = sh_textf("mods/%s/scripts/lib/%s.lua", w->salt, lib);
        if (!path) { w->oom = 1; return; }
        size_t at = uw_lower_bound(w->reqs, w->nreqs, path);
        int shadow = at < w->nreqs && !strcmp(w->reqs[at].key, path);
        free(path);
        if (shadow) return;
    }
    long j = sh_mb_script_owner(w->b, name, kit);
    if (j >= 0) uw_script_add_def(w, sc, (size_t)j);
    else if (!kit && (!_strnicmp(name, "map-modules/", 12) || !_strnicmp(name, "maps/modules/mods/", 18)))
        uw_fail(w, "owns names a missing module %s. Check its path and mod.", name);
}

/* An asset call that takes an object's name (spawn, play_effect, enemy.bind, decl("entityDef", ...) an entityDef;
 * weapon.register a weapon decl, which travels with the objects that give the weapon) and names one of the mod's:
 * the script belongs to it. */
static void uw_script_asset(uw *w, const char *request, uw_script *sc)
{
    size_t at = uw_lower_bound(w->reqs, w->nreqs, request);
    for (; at < w->nreqs && !strcmp(w->reqs[at].key, request); at++) {
        const sh_mb_file *f = &w->b->files[w->reqs[at].file];
        if (!f->stock && !f->absent && f->cls != SH_MB_CLASS_EDITOR && (uw_is(f, "entityDef") || uw_is(f, "weapon")))
            uw_script_add_def(w, sc, w->reqs[at].file);
    }
}

/* require("<name>") reaches scripts/lib/<name>.lua of the mod. */
static void uw_require(uw *w, const char *name, size_t len)
{
    char *req = sh_textf("mods/%s/scripts/lib/%.*s.lua", w->salt, (int)len, name);
    if (!req) { w->oom = 1; return; }
    for (char *p = req; *p; p++) *p = (char)uw_lower((unsigned char)*p);
    uw_reach_request(w, req);
    free(req);
}

/* A literal spelled as a name require takes is a module the script may require by a name it computes or passes
 * on (require(spec.attacks), pcall(require, "x")). It reaches scripts/lib/<name>.lua when the mod has it, by
 * require's name rule (sh_mb_script_module_name: a name with a '-' is one). */
static void uw_literal_module(uw *w, const char *s, size_t n)
{
    if (n > 200 || !sh_mb_script_module_name(s, n)) return;
    uw_require(w, s, n);
}

/* A kept object (an entityDef, a Toybox row, a module, a weapon decl) keeps the entry scripts that belong to it and
 * the enumerated decls that name it. A script that belongs to no object is shared (uw_seed_shared). */
static void uw_def(uw *w, size_t i)
{
    size_t s, k;
    for (s = 0; s < w->nscripts; s++) {
        uw_script *sc = &w->scripts[s];
        int hit = 0;
        for (k = 0; k < sc->ndefs && !hit; k++) hit = sc->defs[k] == i;
        if (hit) uw_reach(w, sc->file);
    }
    for (s = 0; s < w->nenums; s++)
        for (k = 0; k < w->enums[s].ndefs; k++)
            if (w->enums[s].defs[k] == i) uw_reach(w, w->enums[s].file);
}

/* ----------------------------------------------------------- the graph ---- */

static void ug_lock(ug *g, const uw *w)
{
    EnterCriticalSection(&g->lock);
    if (w != &g->t) {
        /* the tracer reads the bundle of whoever asks: bundles of one print are one build */
        g->t.b = w->b;
        g->t.folder = w->folder;
        g->t.salt = w->salt;
        g->t.sl = w->sl;
        g->t.spell = w->spell;
    }
}

static void ug_unlock(ug *g) { LeaveCriticalSection(&g->lock); }

/* The refs of file `i`, read from the file when the cache has none: NULL with w->fail when the file does not read
 * or is no longer the build's, with w->oom, or, with neither, for a file of pixels. */
static const ur_file *ug_refs(uw *w, size_t i)
{
    ug *g = w->g;
    const sh_mb_file *f = &w->b->files[i];
    ur_file *r = g->refs[i];
    if (r || sh_mb_pixel_kind(f->request)) return r;
    ug_lock(g, w);
    if (!(r = g->refs[i])) {
        unsigned long long size = 0, mtime = 0;
        int timed = uw_stat(w, f, &size, &mtime);
        size_t len = 0;
        unsigned char *bytes = uw_read(w, f, &len);
        char sha[SH_MB_HASH_HEX + 1];
        if (!bytes) uw_fail(w, "%s could not be read", f->path);
        else {
            sh_mb_sha256_hex(bytes, len, sha);
            if (len != f->size || strcmp(sha, f->blob) != 0) uw_fail(w, "%s changed since the mod was built", f->path);
            else if (!(r = ur_make(w->salt, w->spell, f, bytes, len))) w->oom = 1;
            else {
                if (timed && size == len) { r->size = size; r->mtime = mtime; }
                InterlockedExchangePointer((PVOID volatile *)&g->refs[i], r);
                g->dirty = 1;
            }
            free(bytes);
        }
    }
    ug_unlock(g);
    return r;
}

/* The file is known to have been the build's at this size and write time (a build that just hashed it says so). */
static void ug_time_note(uw *w, size_t i, unsigned long long size, unsigned long long mtime)
{
    ug *g = w->g;
    ur_file *r;
    ug_lock(g, w);
    if (!(r = g->refs[i]) && sh_mb_pixel_kind(w->b->files[i].request) && (r = (ur_file *)calloc(1, sizeof *r)) != NULL)
        InterlockedExchangePointer((PVOID volatile *)&g->refs[i], r);
    if (r && (r->size != size || r->mtime != mtime)) {
        r->size = size;
        r->mtime = mtime;
        g->dirty = 1;
    }
    ug_unlock(g);
}

/* A kept file is the build's own bytes: it still has the size and write time it had when its bytes hashed to the
 * build's, or it is read and hashed again. 0 with w->fail. */
static int uw_verify(uw *w, size_t i)
{
    const sh_mb_file *f = &w->b->files[i];
    const ur_file *r = w->g->refs[i];
    unsigned long long size = 0, mtime = 0, ks = 0, km = 0;
    int timed, known = 0;
    unsigned long long len = 0;
    char *path, sha[SH_MB_HASH_HEX + 1];
    if (w->verified && w->verified[i]) return 1;
    timed = uw_stat(w, f, &size, &mtime);
    if (r && r->mtime) { ks = r->size; km = r->mtime; known = 1; }
    else if (sh_mb_cache_time(w->b, i, &ks, &km)) known = 2;
    if (timed && known && size == f->size && ks == size && km == mtime) {
        if (known == 2) ug_time_note(w, i, size, mtime);
        if (w->verified) w->verified[i] = 1;
        return 1;
    }
    path = sh_mb_payload_path(w->folder, f->path);
    for (char *p = path; p && *p; p++) if (*p == '/') *p = '\\';
    if (!path || !sh_mb_sha256_file(path, &len, sha)) {
        free(path);
        uw_fail(w, "%s could not be read", f->path);
        return 0;
    }
    free(path);
    if (len != f->size || strcmp(sha, f->blob) != 0) { uw_fail(w, "%s changed since the mod was built", f->path); return 0; }
    if (timed && size == len) ug_time_note(w, i, size, mtime);
    if (w->verified) w->verified[i] = 1;
    return 1;
}

/* Tracing: what the bytes of file `i` reach, from its refs. */
static void uw_trace_bytes(uw *w, size_t i)
{
    const sh_mb_file *f = &w->b->files[i];
    const ur_file *r;
    char stem[SH_MB_BANK_STEM_MAX + 1];
    size_t k;
    if (f->is_module) uw_module_family(w, f);
    if (!(r = ug_refs(w, i))) return;
    if (f->is_decl || f->is_module || !(sh_mb_script_request(f->request, NULL, NULL) > 0 || sh_mb_bank_stem(f->request, stem, sizeof stem))) {
        for (k = 0; k < r->nkeys && !w->oom; k++) {
            char *key;
            if (w->registry && r->key_reg[k]) continue;
            if (!(key = sh_textn(r->keys[k].s, r->keys[k].n))) { w->oom = 1; break; }
            uw_reach_spelled(w, key);
            free(key);
        }
        if (f->is_decl || f->is_module) {
            if (r->board) uw_board(w, r->board, r->board_mask);
            if (uw_is(f, "entityDef") || uw_is(f, "snapEditorEntityDef") || uw_is(f, "snapModule") || uw_is(f, "weapon"))
                uw_def(w, i);
            /* A Single Demon Encounter or list can name the recipe directly,
             * with no palette object on the map. Its memberType resolves
             * through the conductor, so walk the same typed pairs in reverse.
             * Score rows alone must never pull a demon into a map. */
            if (uw_is(f, "snapAIEncounter")) {
                size_t s;
                for (s = 0; s < w->nenums; s++) {
                    const uw_enum *e = &w->enums[s];
                    if (e->file != i) continue;
                    for (k = 0; k < e->ndefs; k++) uw_reach(w, e->defs[k]);
                    break;
                }
            }
        }
    } else if (sh_mb_script_request(f->request, NULL, NULL) > 0) {
        if (sh_mb_script_request(f->request, NULL, NULL) == SH_MB_SCRIPT_ENTRY) uw_def(w, i);
        for (k = 0; k < r->nrequires && !w->oom; k++) uw_require(w, r->requires[k].s, r->requires[k].n);
        for (k = 0; k < r->nliterals && !w->oom; k++) {
            /* owns declares reverse edges. A common weapon script must not
             * pull all its other owners into the selected weapon's unit. */
            size_t j = 0;
            for (; j < r->nowns && strcmp(r->owns[j].s, r->literals[k].s); j++) {}
            if (j != r->nowns) continue;
            /* Listening for a spawn is a reverse edge, just like owns.
             * In particular a HUD watching one actor does not spawn it. */
            for (j = 0; j < r->nbinds && strcmp(r->binds[j].s, r->literals[k].s); ++j) {}
            if (j != r->nbinds) continue;
            for (j = 0; j < r->nkits; ++j)
                if (r->kits[j].n > 1 && !strcmp(r->kits[j].s + 1, r->literals[k].s)) break;
            if (j == r->nkits) uw_literal(w, r->literals[k].s, r->literals[k].n);
        }
        for (k = 0; k < r->nliterals && !w->oom; k++) uw_literal_module(w, r->literals[k].s, r->literals[k].n);
        for (k = 0; k < r->nassets; k++) (void)uw_reach_request(w, r->assets[k].s);
        for (k = 0; k < r->nuses; k++) uw_uses(w, r->uses[k].s, r->uses[k].n);
    }
}

/* Replacing a stock file says nothing about its dependencies. Only a catalog lists
 * independently placeable objects. The conductor is itself an entityDef. */
static int uw_catalog(uw *w, size_t i)
{
    const sh_mb_file *f = &w->b->files[i];
    const ur_file *refs;
    if (f->cls != SH_MB_CLASS_REPLACE || !f->is_decl || f->stock || f->absent) return 0;
    if (uw_is(f, "entityDef")) {
        refs = ug_refs(w, i);
        return refs && refs->conductor;
    }
    return sh_mb_editor_time(f->request) ||
           (f->ptype && !_strnicmp(f->ptype, "snapAIConductor", sizeof "snapAIConductor" - 1));
}

/* Find the edges of file `i` with the graph's tracer `t` (its kept set empty, the graph locked): what a visit of
 * the file reaches, whatever else a walk holds. 0 with t->fail or t->oom. */
static int uw_trace(uw *t, size_t i)
{
    const sh_mb_file *f = &t->b->files[i];
    ug_edges *e = &t->g->edges[i];
    size_t k;
    int ok;
    t->qhead = t->qtail = 0;
    t->noutside = 0;
    t->current = (long)i;
    t->registry = uw_catalog(t, i);
    uw_needs(t, f);
    if (f->is_decl && f->pname && uw_is(f, "renderProg")) uw_program(t, f);
    if (!f->stock && !f->absent) uw_trace_bytes(t, i);   /* the game's own bytes: their names are the game's */
    t->registry = 0;
    t->current = -1;
    ok = !t->fail && !t->oom;
    if (ok) {
        size_t *to = (size_t *)malloc((t->qtail + 1) * sizeof *to), *out = (size_t *)malloc((t->noutside + 1) * sizeof *out);
        if (!to || !out) { free(to); free(out); t->oom = 1; ok = 0; }
        else {
            memcpy(to, t->queue, t->qtail * sizeof *to);
            memcpy(out, t->outside, t->noutside * sizeof *out);
            e->to = to;
            e->n = t->qtail;
            e->outside = out;
            e->noutside = t->noutside;
            InterlockedExchange(&e->done, 1);
        }
    }
    for (k = 0; k < t->qtail; k++) t->keep[t->queue[k]] = 0;
    t->qtail = 0;
    return ok;
}

/* The edges of file `i`, traced on first need. NULL with w->fail or w->oom. */
static const ug_edges *ug_edges_of(uw *w, size_t i)
{
    ug *g = w->g;
    ug_edges *e = &g->edges[i];
    if (e->done) return e;
    ug_lock(g, w);
    if (!e->done && !uw_trace(&g->t, i)) {
        if (g->t.fail && !w->fail) { w->fail = g->t.fail; g->t.fail = NULL; }
        else if (!g->t.fail) w->oom = 1;
        free(g->t.fail);
        g->t.fail = NULL;
        g->t.oom = 0;
        e = NULL;
    }
    ug_unlock(g);
    return e;
}

static int uw_hud(uw *w, int kind, const char *id)
{
    const mpj *row = hud_row(w->hud_extra, kind, id);
    if (!row) return 0;
    if (!uw_list_add(w, &w->hud[kind], id, strlen(id))) return 1;
    char buf[SH_HUD_KEY_CAP];
    const char *material = hud_material(row, kind, w->salt, buf, sizeof buf);
    const char *script = hud_string(row, "script");
    if (script) uw_reach_request(w, script);
    if (material) uw_reach_name(w, material, strlen(material));
    return 1;
}

static int uw_hud_entry(const uw *w, size_t file)
{
    const char *request = w->b->files[file].request;
    for (int k = 0; k < HUD_FONT; k++) {
        const mpj *list = mpj_get(w->hud_extra, hud_catalogs[k]);
        for (int j = 0; list && list->type == MPJ_ARR && j < list->n; j++)
            if (mpj_str_is(mpj_get(list->items[j], "script"), request)) return 1;
    }
    return 0;
}

static int uw_skin(uw *w, const char *id)
{
    const mpj *row = sh_skin_row(w->skin_extra, id);
    if (!row) return 0;
    if (!uw_list_add(w, &w->skins, id, strlen(id))) return 1;
    for (int third = 0; third < 2; third++) {
        const char *model = sh_skin_string(row, third ? "third_person" : "first_person");
        if (!model) continue;
        for (size_t i = 0; i < w->b->file_count; i++) {
            const sh_mb_file *f = &w->b->files[i];
            if (f->pname && !_stricmp(f->pname, model) &&
                (uw_is(f, "md6Def") || (third && uw_is(f, "entityDef")))) uw_reach(w, i);
        }
    }
    return 1;
}

static const char *uw_skin_id(const uw *w, const char *name)
{
    const char *id = sh_skin_id(w->salt, name);
    if (id) return id;
    if (!strncmp(name, SH_UNIT_ROOT_ASSET, sizeof SH_UNIT_ROOT_ASSET - 1)) name += sizeof SH_UNIT_ROOT_ASSET - 1;
    return !strncmp(name, SH_SKIN_PATH, sizeof SH_SKIN_PATH - 1) ? name + sizeof SH_SKIN_PATH - 1 : NULL;
}

static void uw_visit(uw *w, size_t i)
{
    const sh_mb_file *f = &w->b->files[i];
    const ug_edges *e = ug_edges_of(w, i);
    const ur_file *r;
    size_t k;
    if (!e) return;
    for (k = 0; k < e->n; k++) uw_reach(w, e->to[k]);
    for (k = 0; w->full && k < e->noutside && !w->fail; k++) {
        const sh_mb_need *need = &f->needs[e->outside[k]];
        char *req[SH_MB_NEED_REQUESTS];
        int n = sh_mb_need_requests(need->type, need->name, req, SH_MB_NEED_REQUESTS);
        uw_need_outside(w, need, req, n);
        sh_mb_requests_free(req, n);
        /* a need met by one of DOOM's files takes that file's companions from DOOM too */
        n = sh_mb_need_companions(need->type, need->name, req, SH_MB_NEED_REQUESTS);
        for (int r = 0; r < n && !w->fail; r++) uw_need_outside(w, need, &req[r], 1);
        sh_mb_requests_free(req, n);
    }
    if (f->stock || f->absent || w->fail) return;
    if (w->hud_extra && (r = w->g->refs[i]) != NULL) {
        for (int kind = 0; kind < HUD_KINDS; kind++) {
            for (k = 0; k < r->nkeys; k++)
                uw_hud(w, kind, hud_id(w->salt, r->keys[k].s, kind, 0));
            for (k = 0; k < r->nliterals; k++) {
                const char *lit = r->literals[k].s, *id = hud_id(w->salt, lit, kind, 1);
                if (id || kind == HUD_FONT) uw_hud(w, kind, id ? id : lit);
            }
        }
    }
    if (uw_is(f, "weapon") || f->weapon_source) w->weapon = 1;
    if (w->skin_extra && (r = w->g->refs[i]) != NULL) {
        for (k = 0; k < r->nkeys; k++) uw_skin(w, uw_skin_id(w, r->keys[k].s));
        for (k = 0; k < r->nliterals; k++) {
            const char *lit = r->literals[k].s, *id = uw_skin_id(w, lit);
            if (id || sh_skin_stock(lit) < 0) uw_skin(w, id ? id : lit);
        }
    }
    if (w->full) {
        if (!uw_verify(w, i)) return;
        if ((r = w->g->refs[i]) != NULL) {
            for (k = 0; k < r->nstrings; k++) uw_list_add(w, &w->strings, r->strings[k].s, r->strings[k].n);
            if (r->found && w->b->spelled[0]) w->spelled = 1;   /* a binary written with the namespace the build recorded */
        }
    }
    if ((f->is_decl || f->is_module) && uw_is(f, "sound")) {
        uint32_t ev;
        if (uw_sound_id(w, f, &ev)) uw_event(w, i, ev);
    } else if (sh_mb_script_request(f->request, NULL, NULL) > 0 && (r = ug_refs(w, i)) != NULL) {
        for (k = 0; k < r->nposts; k++) uw_event(w, i, r->posts[k]);
    }
}

/* An enumerated decl names its AI type by number (aiType, an encounter's memberType); a DOOM file the mod changes
 * (the conductor's list) pairs that type with the mod's entityDef in one block. The decl is attached to every def
 * so paired: it travels with that def, not with every object of the mod. */
static void uw_enum_pairs(uw *w, uw_enum *e)
{
    const ur_file *own = ug_refs(w, e->file);
    uw_list types = {0};
    size_t r, k, d;
    if (!own) return;
    for (k = 0; k < own->ntypes; k++) uw_list_add(w, &types, own->types[k].s, own->types[k].n);
    for (r = 0; r < w->b->file_count && types.n && !w->oom; r++) {
        const sh_mb_file *g = &w->b->files[r];
        const ur_file *reg;
        if (g->cls != SH_MB_CLASS_REPLACE || g->stock || g->absent || !g->is_decl) continue;
        if (!(reg = ug_refs(w, r))) {
            /* a list that does not read pairs nothing */
            free(w->fail);
            w->fail = NULL;
            continue;
        }
        for (k = 0; k < reg->npairs; k++) {
            const ur_pair *pair = &reg->pairs[k];
            char *v = sh_textn(pair->type.s, pair->type.n);
            int match = 0;
            if (v) {
                char *ctx, *word;
                match = uw_list_has(&types, v);
                for (word = strtok_s(v, " \t", &ctx); word && !match; word = strtok_s(NULL, " \t", &ctx))
                    if (strspn(word, "0123456789") == strlen(word)) match = uw_list_has(&types, word);
            }
            free(v);
            if (!match) continue;
            for (d = 0; d < pair->ndefs; d++) {
                char *key = sh_unit_key(pair->defs[d].s, pair->defs[d].n, w->salt, w->salt);
                size_t at;
                if (!key) continue;
                for (at = uw_lower_bound(w->keys, w->nkeys, key); at < w->nkeys && !strcmp(w->keys[at].key, key); at++) {
                    size_t j = w->keys[at].file, x;
                    int have = 0;
                    for (x = 0; x < e->ndefs && !have; x++) have = e->defs[x] == j;
                    if (!have && !w->b->files[j].stock && uw_is(&w->b->files[j], "entityDef")) e->defs[e->ndefs++] = j;
                }
                free(key);
            }
        }
    }
    uw_list_free(&types);
}

/* Index the files of a graph (w is its tracer): by key (a board square under its family's key instead), by
 * request and by render program; the sound banks; the scripts' binds and the enumerated decls' defs. */
static int uw_index(uw *w)
{
    const sh_mb_bundle *b = w->b;
    size_t i;
    w->keys = (uw_pair *)calloc(b->file_count + 1, sizeof *w->keys);
    size_t alias = b->file_count;
    w->reqs = (uw_pair *)calloc(w->g->request_count + 1, sizeof *w->reqs);
    w->paths = (uw_pair *)calloc(b->file_count + 1, sizeof *w->paths);
    w->pnames = (uw_pair *)calloc(b->file_count + 1, sizeof *w->pnames);
    w->fams = (uw_pair *)calloc(b->file_count + 1, sizeof *w->fams);
    w->perms = (uw_pair *)calloc(b->file_count + 1, sizeof *w->perms);
    w->banks = (size_t *)calloc(b->file_count + 1, sizeof *w->banks);
    w->owned = (char **)calloc(b->file_count + 1, sizeof *w->owned);
    w->scripts = (uw_script *)calloc(b->file_count + 1, sizeof *w->scripts);
    w->enums = (uw_enum *)calloc(b->file_count + 1, sizeof *w->enums);
    if (!w->keys || !w->reqs || !w->paths || !w->pnames || !w->fams || !w->perms || !w->banks || !w->owned ||
        !w->scripts || !w->enums)
        return 0;
    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        char *family = NULL, *program = NULL, *k, stem[SH_MB_BANK_STEM_MAX + 1];
        w->reqs[w->nreqs].key = w->g->requests[i];
        w->reqs[w->nreqs++].file = i;
        for (size_t j = 0; j < f->generated_count; ++j) {
            char *request = sh_text(f->generated[j]);
            if (!request) return 0;
            w->g->requests[alias++] = request;
            w->reqs[w->nreqs].key = request;
            w->reqs[w->nreqs++].file = i;
        }
        if (f->path && !f->absent) {
            w->paths[w->npaths].key = w->g->paths[i];
            w->paths[w->npaths++].file = i;
        }
        if (w->g->pnames[i]) {
            w->pnames[w->npnames].key = w->g->pnames[i];
            w->pnames[w->npnames++].file = i;
        }
        if (sh_mb_rp_permutation(f->request, &program, NULL) && program) {
            for (k = program; *k; k++) *k = (char)uw_lower((unsigned char)*k);
            w->perms[w->nperms].key = program;
            w->perms[w->nperms++].file = i;
        } else free(program);
        if (!f->absent && !f->stock && sh_mb_bank_stem(f->request, stem, sizeof stem)) w->banks[w->nbanks++] = i;
        if (sh_mb_vt_member(f->request, &family, NULL) && family) {
            k = sh_unit_key(family, strlen(family), w->salt, w->salt);
            free(family);
            if (k) { w->owned[i] = k; w->fams[w->nfams].key = k; w->fams[w->nfams++].file = i; }
            continue;
        }
        free(family);
        if (uw_module_file(f)) continue;
        if (!(k = sh_unit_key(f->request, strlen(f->request), w->salt, w->salt))) continue;
        w->owned[i] = k;
        w->keys[w->nkeys].key = k;
        w->keys[w->nkeys++].file = i;
    }
    qsort(w->keys, w->nkeys, sizeof *w->keys, uw_pair_cmp);
    qsort(w->reqs, w->nreqs, sizeof *w->reqs, uw_pair_cmp);
    qsort(w->paths, w->npaths, sizeof *w->paths, uw_pair_cmp);
    qsort(w->pnames, w->npnames, sizeof *w->pnames, uw_pair_cmp);
    qsort(w->fams, w->nfams, sizeof *w->fams, uw_pair_cmp);
    qsort(w->perms, w->nperms, sizeof *w->perms, uw_pair_cmp);
    w->hud_extra = hud_extra(b->extra);
    for (i = 0; i < b->file_count && !w->fail && !w->oom; i++) {
        const sh_mb_file *f = &b->files[i];
        if (f->stock || f->absent) continue;
        if (sh_mb_script_request(f->request, NULL, NULL) == SH_MB_SCRIPT_ENTRY) {
            const ur_file *r = ug_refs(w, i);
            uw_script *s;
            size_t k;
            if (!r) break;
            s = &w->scripts[w->nscripts++];
            s->file = i;
            /* Catalog scripts are reached only via their selected row. */
            if (uw_hud_entry(w, i)) continue;
            s->dynamic = r->dynamic && !r->nowns;
            for (k = 0; k < r->nowns; ++k) uw_script_owns(w, r->owns[k].s, 0, s);
            if (r->nowns) continue;
            for (k = 0; k < r->nkits; ++k) {
                const ur_str *binding = &r->kits[k];
                if (binding->n > 1) uw_script_owns(w, binding->s + 1, binding->s[0], s);
            }
            if (s->ndefs) continue;
            for (k = 0; k < r->nbinds; k++) uw_script_names(w, r->binds[k].s, r->binds[k].n, s);
            for (k = 0; k < r->nassets; k++) uw_script_asset(w, r->assets[k].s, s);
        } else if (f->is_decl && sh_unit_enumerated_type(f->ptype) && f->cls != SH_MB_CLASS_EDITOR) {
            /* the mod's entityDefs this decl names: its needs, as the build recorded them */
            uw_enum *e = &w->enums[w->nenums++];
            size_t k, j;
            e->file = i;
            e->defs = (size_t *)calloc(b->file_count + 1, sizeof *e->defs);
            if (!e->defs) { w->oom = 1; break; }
            for (k = 0; k < f->need_count; k++) {
                if (_stricmp(f->needs[k].type, "entityDef")) continue;
                for (j = 0; j < b->file_count; j++)
                    if (!b->files[j].stock && uw_is(&b->files[j], "entityDef") && b->files[j].pname &&
                        !_stricmp(b->files[j].pname, f->needs[k].name))
                        e->defs[e->ndefs++] = j;
            }
            if (!e->ndefs) uw_enum_pairs(w, e);
            /* one def once */
            for (k = 0; k < e->ndefs; k++)
                for (j = k + 1; j < e->ndefs;)
                    if (e->defs[j] == e->defs[k]) e->defs[j] = e->defs[--e->ndefs];
                    else j++;
        }
    }
    mpj_free(w->hud_extra);
    w->hud_extra = NULL;
    return !w->oom && !w->fail;
}

/* The mod's Toybox rows whose texts name the def `key`. */
static void uw_rows_of(uw *w, const char *key)
{
    size_t i, k, kl = strlen(key);
    for (i = 0; i < w->b->file_count && !w->fail; i++) {
        const sh_mb_file *f = &w->b->files[i];
        const ur_file *r;
        int hit = 0;
        if (f->absent || f->stock || !uw_is(f, "snapEditorEntityDef") || w->keep[i]) continue;
        if (!(r = ug_refs(w, i))) return;
        for (k = 0; k < r->nkeys && !hit; k++) hit = r->keys[k].n == kl && !memcmp(r->keys[k].s, key, kl);
        if (hit) uw_reach(w, i);
    }
}

/* The request or name `s` with its first mods/<x>/ read as mods/<salt>/, lower case, malloc'd. */
static char *uw_own_ns(const uw *w, const char *s)
{
    const char *p = s;
    char *out;
    for (; p && *p; p++) {
        const char *seg, *end;
        if ((p != s && p[-1] != '/') || _strnicmp(p, "mods/", 5)) continue;
        seg = p + 5;
        end = strchr(seg, '/');
        if (!end || !sh_salt_valid(seg, (size_t)(end - seg))) continue;
        out = sh_textf("%.*smods/%s%s", (int)(p - s), s, w->salt, end);
        if (out) for (char *c = out; *c; c++) *c = (char)uw_lower((unsigned char)*c);
        return out;
    }
    out = sh_text(s);
    if (out) for (char *c = out; *c; c++) *c = (char)uw_lower((unsigned char)*c);
    return out;
}

/* Resolve the exact typed provider, retaining extensions. The graph already
 * owns a sorted index of folded names. No source or stock reads here. */
static size_t ug_provider(const uw *t, const char *name, const char *type)
{
    size_t lo = 0, hi = t->npnames;
    if (!name) return SIZE_MAX;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (_stricmp(t->pnames[mid].key, name) < 0) lo = mid + 1;
        else hi = mid;
    }
    for (; lo < t->npnames && !_stricmp(t->pnames[lo].key, name); ++lo) {
        size_t i = t->pnames[lo].file;
        const sh_mb_file *f = &t->b->files[i];
        if (!f->stock && !f->absent && uw_is(f, type)) return i;
    }
    return SIZE_MAX;
}

/* Old manual packs list the carrier independently of its weapon. Use the
 * builder's exact tag and clip records alongside generated weapon needs.
 * A speculative ug_edges_of on every carrier would walk every inherited
 * stock model, even when all the siblings are absent from this map. */
static int ug_link_carriers(ug *g)
{
    const uw *t = &g->t;
    const sh_mb_bundle *b = t->b;
    static const char *const sets[] = { "attachmentTags", "clipEvents" };
    size_t cap = 0;
    if (!b->registries || (!strstr(b->registries, "\"attachmentTags\"") &&
                           !strstr(b->registries, "\"clipEvents\""))) return 1;
    mpj *root = mpj_parse_decoded(b->registries, strlen(b->registries), 128);
    if (!root) return 0;
    g->weapon_models = calloc(g->files + 1, 1);
    if (!g->weapon_models) goto fail;
    for (size_t i = 0; i < g->files; ++i) {
        const sh_mb_file *f = b->files + i;
        if (f->absent || f->stock || (!uw_is(f, "weapon") && !f->weapon_source)) continue;
        for (size_t j = 0; j < f->need_count; ++j) {
            const sh_mb_need *need = &f->needs[j];
            if (_stricmp(need->type, "md6Def") && _stricmp(need->type, "anim")) continue;
            size_t at = ug_provider(t, need->name, need->type);
            if (at != SIZE_MAX) g->weapon_models[at] = 1;
        }
    }
    for (int k = 0; k < 2; ++k) {
        const mpj *list = mpj_get(root, sets[k]);
        for (int j = 0; list && list->type == MPJ_ARR && j < list->n; ++j) {
            const mpj *row = list->items[j], *model = mpj_get(row, "md6Def");
            const mpj *names = mpj_get(row, k ? "clips" : "props");
            size_t carrier = ug_provider(t, model && model->type == MPJ_STR ? model->text : NULL, "md6Def");
            if (carrier == SIZE_MAX) continue;
            for (int n = 0; names && names->type == MPJ_ARR && n < names->n; ++n) {
                const mpj *name = names->items[n];
                if (name->type != MPJ_STR) continue;
                size_t target = ug_provider(t, name->text, k ? "anim" : "md6Def");
                if (target == SIZE_MAX) continue;
                if (g->ncarriers == cap) {
                    size_t next = cap ? cap * 2 : 32;
                    ug_carrier *items = realloc(g->carriers, next * sizeof *items);
                    if (!items) goto fail;
                    g->carriers = items;
                    cap = next;
                }
                g->carriers[g->ncarriers].model = carrier;
                g->carriers[g->ncarriers++].target = target;
                if (g->weapon_models[target]) g->weapon_models[carrier] = 1;
            }
        }
    }
    mpj_free(root);
    return 1;
fail:
    mpj_free(root);
    return 0;
}

static void uw_weapon_carriers(uw *w)
{
    if (w->g->ncarriers) {
        for (size_t i = 0; i < w->g->ncarriers; ++i) {
            const ug_carrier *edge = &w->g->carriers[i];
            if (w->keep[edge->target]) uw_reach(w, edge->model);
        }
        return;
    }
    /* Older builds without a registry still support mixed packs. */
    if (!w->skin_extra) return;
    static const char *const lists[] = { "attachment_tags", "animation_events" };
    for (int l = 0; l < 2; l++) {
        const mpj *list = mpj_get(w->skin_extra, lists[l]);
        for (int k = 0; list && list->type == MPJ_ARR && k < list->n; k++) {
            const mpj *entry = list->items[k];
            if (entry->type != MPJ_STR) continue;
            for (size_t i = 0; i < w->b->file_count; i++) {
                const sh_mb_file *f = &w->b->files[i];
                if (w->keep[i] || !uw_is(f, "md6Def") || !f->pname || _stricmp(f->pname, entry->text)) continue;
                const ug_edges *edges = ug_edges_of(w, i);
                for (size_t j = 0; edges && j < edges->n; j++) {
                    size_t dep = edges->to[j];
                    const sh_mb_file *target = &w->b->files[dep];
                    const char *ext = strrchr(target->path, '.');
                    /* Inherited stock motions and shared event sounds cannot
                     * identify a weapon. Only its prop model or clip can. */
                    if (!w->keep[dep] || target->stock ||
                        (!uw_is(target, "md6Def") && (!ext || _stricmp(ext, ".bmd6anim")))) continue;
                    uw_reach(w, i);
                    break;
                }
            }
        }
    }
}

static void uw_drain(uw *w)
{
    for (;;) {
        size_t before;
        while (!w->fail && !w->oom && w->qhead < w->qtail) {
            w->current = (long)w->queue[w->qhead];
            uw_visit(w, w->queue[w->qhead++]);
        }
        w->current = -1;
        if (w->fail || w->oom) return;
        before = w->qtail;
        uw_banks(w);
        if (w->weapon) {
            uw_weapon_carriers(w);
            w->weapon = 0;
        }
        if (w->qtail == before) return;
    }
}

/* A JSON string of the n bytes at s (UTF-8), escaping only '"', '\' and control characters, as the build's
 * canonical manifest does. */
static void ub_str(ub *o, const char *s, size_t n)
{
    size_t i;
    ub_put(o, "\"", 1);
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        char esc[8];
        if (c == '"' || c == '\\') { esc[0] = '\\'; esc[1] = (char)c; ub_put(o, esc, 2); }
        else if (c < 0x20) {
            const char *named = c == '\b' ? "\\b" : c == '\f' ? "\\f" : c == '\n' ? "\\n" : c == '\r' ? "\\r" : c == '\t' ? "\\t" : NULL;
            if (named) ub_puts(o, named);
            else { _snprintf_s(esc, sizeof esc, _TRUNCATE, "\\u%04x", c); ub_puts(o, esc); }
        } else ub_put(o, (const char *)&c, 1);
    }
    ub_put(o, "\"", 1);
}
static void ub_cstr(ub *o, const char *s) { ub_str(o, s, strlen(s)); }

static unsigned ub_hex4(const char *s)
{
    char four[5];
    memcpy(four, s, 4);
    four[4] = 0;
    return (unsigned)strtoul(four, NULL, 16);
}

/* The UTF-8 bytes an escaped JSON string body stands for (mp_json keeps bodies escaped), malloc'd. */
static char *ub_unescape(const char *body, size_t *out_len)
{
    size_t n = strlen(body), i, o = 0;
    char *out = (char *)malloc(n + 1);
    if (!out) return NULL;
    for (i = 0; i < n; i++) {
        unsigned cp;
        if (body[i] != '\\' || i + 1 >= n) { out[o++] = body[i]; continue; }
        switch (body[++i]) {
        case 'b': out[o++] = '\b'; break;
        case 'f': out[o++] = '\f'; break;
        case 'n': out[o++] = '\n'; break;
        case 'r': out[o++] = '\r'; break;
        case 't': out[o++] = '\t'; break;
        case 'u':
            if (i + 4 >= n) { out[o++] = 'u'; break; }
            cp = ub_hex4(body + i + 1);
            i += 4;
            if (cp >= 0xD800 && cp < 0xDC00 && i + 6 < n && body[i + 1] == '\\' && body[i + 2] == 'u') {
                unsigned lo = ub_hex4(body + i + 3);
                if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); i += 6; }
            }
            if (cp < 0x80) out[o++] = (char)cp;
            else if (cp < 0x800) { out[o++] = (char)(0xC0 | (cp >> 6)); out[o++] = (char)(0x80 | (cp & 0x3F)); }
            else if (cp < 0x10000) {
                out[o++] = (char)(0xE0 | (cp >> 12)); out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                out[o++] = (char)(0x80 | (cp & 0x3F));
            } else {
                out[o++] = (char)(0xF0 | (cp >> 18)); out[o++] = (char)(0x80 | ((cp >> 12) & 0x3F));
                out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[o++] = (char)(0x80 | (cp & 0x3F));
            }
            break;
        default: out[o++] = body[i]; break;
        }
    }
    out[o] = 0;
    *out_len = o;
    return out;
}

static void ub_body(ub *o, const char *body)
{
    size_t n = 0;
    char *raw = ub_unescape(body ? body : "", &n);
    if (!raw) { o->oom = 1; return; }
    ub_str(o, raw, n);
    free(raw);
}

typedef struct ub_key { char *raw; size_t n; int at; } ub_key;
static int ub_key_cmp(const void *a, const void *b)
{
    const ub_key *x = (const ub_key *)a, *y = (const ub_key *)b;
    size_t n = x->n < y->n ? x->n : y->n;
    int c = memcmp(x->raw, y->raw, n);
    return c ? c : (x->n < y->n ? -1 : x->n > y->n);
}

/* The canonical text of a parsed value: keys sorted by their bytes, strings re-escaped. */
static void ub_value(ub *o, const mpj *v)
{
    int i;
    if (!v) { ub_puts(o, "null"); return; }
    switch (v->type) {
    case MPJ_NULL: ub_puts(o, "null"); break;
    case MPJ_BOOL: ub_puts(o, v->b ? "true" : "false"); break;
    case MPJ_NUM: ub_puts(o, v->text ? v->text : "0"); break;
    case MPJ_STR: ub_body(o, v->text); break;
    case MPJ_ARR:
        ub_put(o, "[", 1);
        for (i = 0; i < v->n; i++) { if (i) ub_put(o, ",", 1); ub_value(o, v->items[i]); }
        ub_put(o, "]", 1);
        break;
    case MPJ_OBJ: {
        ub_key *k = (ub_key *)calloc((size_t)v->n + 1, sizeof *k);
        if (!k) { o->oom = 1; return; }
        for (i = 0; i < v->n; i++) { k[i].raw = ub_unescape(v->keys[i], &k[i].n); k[i].at = i; if (!k[i].raw) o->oom = 1; }
        if (!o->oom) qsort(k, (size_t)v->n, sizeof *k, ub_key_cmp);
        ub_put(o, "{", 1);
        for (i = 0; i < v->n && !o->oom; i++) {
            if (i) ub_put(o, ",", 1);
            ub_str(o, k[i].raw, k[i].n);
            ub_put(o, ":", 1);
            ub_value(o, v->items[k[i].at]);
        }
        ub_put(o, "}", 1);
        for (i = 0; i < v->n; i++) free(k[i].raw);
        free(k);
        break;
    }
    }
}

static int uw_same_rel(const char *a, const char *b)
{
    for (;; a++, b++) {
        int ca = uw_lower((unsigned char)*a);
        int cb = uw_lower((unsigned char)*b);
        if (ca == '\\') ca = '/';
        if (cb == '\\') cb = '/';
        if (ca != cb) return 0;
        if (!ca) return 1;
    }
}

/* Whether an author name (a key or entry of mod.json) names one of the unit's kept files. */
static int uw_names_kept(const uw *w, const char *body)
{
    size_t n = 0, at;
    char *raw = ub_unescape(body ? body : "", &n), *engine, *target, *p;
    int hit = 0;
    if (!raw) return 0;
    engine = sh_ma_engine_name(w->salt, raw, n);
    target = engine ? engine : raw;
    for (p = target; *p; p++) *p = (char)uw_lower((unsigned char)*p);
    for (at = uw_lower_bound(w->pnames, w->npnames, target);
         at < w->npnames && !strcmp(w->pnames[at].key, target) && !hit; at++)
        hit = w->keep[w->pnames[at].file] != 0;
    free(engine);
    free(raw);
    return hit;
}

/* Whether a mod.json relative path (such as a hands_subwebs entry) names one of the unit's kept files. */
static int uw_path_kept(const uw *w, const char *body)
{
    size_t n = 0, at;
    char *raw = ub_unescape(body ? body : "", &n), *p, *engine;
    int hit = 0;
    if (!raw) return 0;
    for (p = raw; *p; p++) {
        char c = (char)uw_lower((unsigned char)*p);
        *p = c == '\\' ? '/' : c;
    }
    for (at = uw_lower_bound(w->paths, w->npaths, raw);
         at < w->npaths && !strcmp(w->paths[at].key, raw) && !hit; at++)
        hit = w->keep[w->paths[at].file] != 0;
    if (!hit && (engine = sh_ma_engine_name(w->salt, raw, n)) != NULL) {
        for (p = engine; *p; p++) {
            char c = (char)uw_lower((unsigned char)*p);
            *p = c == '\\' ? '/' : c;
        }
        for (at = uw_lower_bound(w->reqs, w->nreqs, engine);
             at < w->nreqs && !strcmp(w->reqs[at].key, engine) && !hit; at++)
            if (!w->b->files[w->reqs[at].file].absent) hit = w->keep[w->reqs[at].file] != 0;
        free(engine);
    }
    if (!hit) {
        for (at = uw_lower_bound(w->reqs, w->nreqs, raw);
             at < w->nreqs && !strcmp(w->reqs[at].key, raw) && !hit; at++)
            if (!w->b->files[w->reqs[at].file].absent) hit = w->keep[w->reqs[at].file] != 0;
    }
    free(raw);
    return hit;
}

static void uw_setting_defaults(uw *w, mpj *share, const mpj *root)
{
    const mpj *settings = mpj_get(mpj_get(root, "editor"), "settings");
    const mpj *pinned = mpj_get(root, "mapSettingDefaults");
    mpj *map;
    if (!settings && !pinned) return;
    map = mpj_new(MPJ_OBJ);
    if (!map) { w->oom = 1; return; }
    const mpj *source = settings ? settings : pinned;
    for (int k = 0; source->type == MPJ_OBJ && k < source->n; k++) {
        const mpj *item = source->items[k], *value = item;
        if (settings) {
            if (!mpj_str_is(mpj_get(item, "scope"), "map")) continue;
            value = mpj_get(item, "default");
        }
        if (value && value->type != MPJ_BOOL) continue;
        mpj *flag = mpj_new(MPJ_BOOL);
        if (flag) flag->b = value && value->b;
        if (!flag || !mpj_set(map, source->keys[k], flag)) w->oom = 1;
    }
    if (map->n) { if (!mpj_set(share, "mapSettingDefaults", map)) w->oom = 1; }
    else mpj_free(map);
}

/* Every string an editor document of the mod holds (mod.json's "editor": its tiles, tabs and panels name a label by
 * its strings key), each without a leading "#str_". */
static void uw_editor_words(uw *w, const mpj *v, uw_list *out)
{
    int k;
    if (!v || w->oom) return;
    if (v->type == MPJ_STR && v->text) {
        const char *t = v->text;
        size_t n = strlen(t);
        if (n > 5 && !_strnicmp(t, "#str_", 5)) { t += 5; n -= 5; }
        (void)uw_list_add(w, out, t, n);
    } else if (v->type == MPJ_OBJ || v->type == MPJ_ARR) {
        for (k = 0; k < v->n; k++) uw_editor_words(w, v->items[k], out);
    }
}

/* The strings that travel with whatever a map uses of the mod, in the support unit, though no kept text writes
 * them (`out`, each key as the string layer reads it without the salt: "<name>", "#<name>"):
 *   every string edit   a key the game or the product defines (strkeys.h). A text of the game shows it, not one of
 *                       the mod, so no object's closure reaches it; it applies in every map that uses the mod.
 *   an own string that no text of the mod writes and no editor document names
 *                       nothing of the mod shows it, so it is there for a map's own text: a subtitle, an
 *                       objective or a HUD message that names it #str_<name> (strids.c).
 * An own string a decl or a script of the mod writes travels with the units that keep that text, and an editor
 * label serves from the author's folder. */
static void uw_support_strings(uw *w, const mpj *root, uw_list *out)
{
    const sh_mb_bundle *b = w->b;
    const mpj *strings = root ? mpj_get(root, "strings") : NULL;
    uw_list written = {0}, labels = {0};
    size_t i, s;
    int j, scanned = 0;
    for (j = 0; strings && strings->type == MPJ_OBJ && j < strings->n && !w->fail && !w->oom; j++) {
        const char *name;
        size_t rn = 0, nn = 0;
        char *raw = ub_unescape(strings->keys[j], &rn), *id;
        int cls;
        if (!raw) { w->oom = 1; break; }
        cls = sh_strkey_author(raw, rn, &name, &nn);
        id = cls == SH_STRKEY_RAW ? sh_textf("#%.*s", (int)nn, name) : sh_textn(name, nn);
        free(raw);
        if (!id) { w->oom = 1; break; }
        if (cls == SH_STRKEY_OWN && !scanned) {
            scanned = 1;
            for (i = 0; i < b->file_count && !w->fail && !w->oom; i++) {
                const sh_mb_file *f = &b->files[i];
                const ur_file *r;
                if (f->absent || f->stock) continue;
                if (!f->is_decl && !f->is_module && sh_mb_script_request(f->request, NULL, NULL) <= 0) continue;
                if (!(r = ug_refs(w, i))) continue;
                for (s = 0; s < r->nstrings; s++) (void)uw_list_add(w, &written, r->strings[s].s, r->strings[s].n);
            }
            uw_editor_words(w, mpj_get(root, "editor"), &labels);
        }
        if (cls != SH_STRKEY_OWN || (!uw_list_has(&written, id) && !uw_list_has(&labels, id)))
            (void)uw_list_add(w, out, id, strlen(id));
        free(id);
    }
    uw_list_free(&written);
    uw_list_free(&labels);
}

/* The unit's share of the author's mod.json (modunit.h): only the keys the player's build and serving read. Every
 * unit takes the strings its kept texts write and the hud, companions, scenes, animation_events and
 * attachment_tags entries that name a kept file. The support unit also takes the strings nothing of the mod shows
 * (uw_support_strings), settings and all console requirements travel in the same shared unit. */
static void uw_mod_share(uw *w, ub *o, int kind, int *empty)
{
    static const char *const presentation[] = { "name", "description", "tags", "author", "homepage", SH_MB_BLOCK_KEY, NULL };
    char *text;
    size_t len = 0;
    mpj *parsed = NULL, *share;
    const mpj *root = w->mod_root;
    uw_list travel = {0};
    int i, k, j;
    int shared = (kind == SH_UNIT_SUPPORT && sh_mb_placeable(w->b)) ||
                 (kind == SH_UNIT_MAP && !sh_mb_placeable(w->b) && !sh_mb_editor_only(w->b));
    if (!root) {
        text = sh_mb_read_unit_source(w->b, w->folder, &len);
        if (!text) { uw_fail(w, "mod.json could not be read", NULL); return; }
        parsed = mpj_parse(text, len);
        free(text);
        if (!parsed || parsed->type != MPJ_OBJ) { mpj_free(parsed); uw_fail(w, "mod.json is not a JSON object", NULL); return; }
        root = parsed;
    }
    if (shared) uw_support_strings(w, root, &travel);
    share = mpj_new(MPJ_OBJ);
    if (share && shared) uw_setting_defaults(w, share, root);
    /* A release carries the whole mod.json but the block Snapmap+ writes: its name, description, an author's
     * "renamed" map and every key that serves, so a materialized release rebuilds as the author's folder does. */
    for (i = 0; share && kind == SH_UNIT_RELEASE && i < root->n; i++)
        if (root->items[i] && strcmp(root->keys[i], SH_MB_BLOCK_KEY) && !mpj_set(share, root->keys[i], mpj_clone(root->items[i])))
            w->oom = 1;
    /* The release uses the same normalized tags as the local library. Ordinary map units omit them. */
    if (share && kind == SH_UNIT_RELEASE && mpj_get(share, "tags")) {
        mpj *extra = w->b->extra ? mpj_parse(w->b->extra, strlen(w->b->extra)) : NULL;
        if (!extra || !mpj_set(share, "tags", mpj_clone(mpj_get(extra, "tags")))) w->oom = 1;
        mpj_free(extra);
    }
    for (i = 0; share && kind != SH_UNIT_RELEASE && i < root->n; i++) {
        const char *key = root->keys[i];
        mpj *v = root->items[i], *kept = NULL;
        int skip = 0;
        if (strchr(key, '\\')) {
            size_t length = 0;
            char *decoded = ub_unescape(key, &length);
            if (!decoded) { w->oom = 1; break; }
            if (length == sizeof("requirements") - 1 && !memcmp(decoded, "requirements", length)) key = "requirements";
            free(decoded);
        }
        for (k = 0; presentation[k] && !skip; k++) skip = !strcmp(key, presentation[k]);
        if (skip || !v) continue;
        if (!strcmp(key, "strings") && v->type == MPJ_OBJ) {
            kept = mpj_new(MPJ_OBJ);
            for (j = 0; kept && j < v->n; j++) {
                /* a kept text writes #str_<name>, whichever way mod.json spells the key ("#str_<name>",
                 * "<name>"); the support unit also takes what nothing of the mod shows */
                const char *name = NULL;
                size_t rn = 0, nn = 0;
                char *raw = ub_unescape(v->keys[j], &rn), *id = NULL;
                int cls = raw ? sh_strkey_author(raw, rn, &name, &nn) : SH_STRKEY_OWN, want;
                if (raw) id = cls == SH_STRKEY_RAW ? sh_textf("#%.*s", (int)nn, name) : sh_textn(name, nn);
                if (raw && !id) w->oom = 1;
                want = id && (uw_list_has(&w->strings, id) || uw_list_has(&travel, id));
                free(id);
                free(raw);
                if (want && !mpj_set(kept, v->keys[j], mpj_clone(v->items[j]))) w->oom = 1;
            }
        } else if ((!strcmp(key, "hud") || !strcmp(key, "companions") || !strcmp(key, "scenes")) && v->type == MPJ_OBJ) {
            kept = mpj_new(MPJ_OBJ);
            for (k = 0; kept && k < v->n; k++)
                if (uw_names_kept(w, v->keys[k]) && !mpj_set(kept, v->keys[k], mpj_clone(v->items[k]))) w->oom = 1;
        } else if ((!strcmp(key, "animation_events") || !strcmp(key, "attachment_tags")) && v->type == MPJ_ARR) {
            kept = mpj_new(MPJ_ARR);
            for (k = 0; kept && k < v->n; k++)
                if (v->items[k] && v->items[k]->type == MPJ_STR && uw_names_kept(w, v->items[k]->text) &&
                    !mpj_push(kept, mpj_clone(v->items[k])))
                    w->oom = 1;
        } else if (!strcmp(key, "player_skins") && v->type == MPJ_ARR) {
            kept = mpj_new(MPJ_ARR);
            for (k = 0; kept && k < v->n; k++) {
                const char *id = sh_skin_string(v->items[k], "id");
                if (id && uw_list_has(&w->skins, id) && !mpj_push(kept, mpj_clone(v->items[k]))) w->oom = 1;
            }
        } else if (!strcmp(key, "hands_subwebs") && v->type == MPJ_ARR) {
            kept = mpj_new(MPJ_ARR);
            for (k = 0; kept && k < v->n; k++)
                if (v->items[k] && v->items[k]->type == MPJ_STR && uw_path_kept(w, v->items[k]->text) &&
                    !mpj_push(kept, mpj_clone(v->items[k])))
                    w->oom = 1;
            if (kept && !kept->n) { mpj_free(kept); continue; }
        } else if (!strcmp(key, "requirements") && shared) {
            kept = mpj_clone(v);
        } else {
            continue;   /* a key nothing serves ("version", a note): never part of the unit's identity */
        }
        if (!kept) { w->oom = 1; continue; }
        if ((kept->type == MPJ_OBJ || kept->type == MPJ_ARR) && !kept->n && v->n) { mpj_free(kept); continue; }
        if (!mpj_set(share, key, kept)) w->oom = 1;
    }
    /* Scripts and materials retain their salt-free author spelling. Font
     * rows come from the build, including discovered ids and glyph metrics. */
    if (share && w->hud_extra) {
        mpj *compiled = mpj_parse(w->b->extra, strlen(w->b->extra));
        if (!compiled) w->oom = 1;
        for (int h = 0; h < HUD_KINDS; h++) {
            const char *key = hud_catalogs[h];
            const mpj *list = mpj_get(h == HUD_FONT ? compiled : root, key);
            if (!list || list->type != MPJ_ARR) continue;
            mpj *rows = mpj_new(MPJ_ARR);
            for (k = 0; rows && k < list->n; k++) {
                const char *id = hud_string(list->items[k], "id");
                if ((kind == SH_UNIT_RELEASE || (id && uw_list_has(&w->hud[h], id))) &&
                    !mpj_push(rows, mpj_clone(list->items[k]))) w->oom = 1;
            }
            if (!rows) w->oom = 1;
            else if (!rows->n) mpj_free(rows);
            else if (!mpj_set(share, key, rows)) w->oom = 1;
        }
        mpj_free(compiled);
    }
    if (!share) w->oom = 1;
    else ub_value(o, share);
    *empty = share && !share->n;
    mpj_free(share);
    mpj_free(parsed);
    uw_list_free(&travel);
}

static int uw_ptr_cmp(const void *a, const void *b)
{
    const uw_ptr *x = (const uw_ptr *)a, *y = (const uw_ptr *)b;
    int c = strcmp(x->path, y->path);
    return c ? c : strcmp(x->at ? x->at : "", y->at ? y->at : "");
}

static const char *uw_kind_word(int kind)
{
    return kind == SH_UNIT_TOYBOX ? "toybox" : kind == SH_UNIT_MODULE ? "module" : kind == SH_UNIT_ASSET ? "asset" :
           kind == SH_UNIT_MAP ? "map" : kind == SH_UNIT_SUPPORT ? "support" :
           kind == SH_UNIT_STOCK ? "stock" : kind == SH_UNIT_RELEASE ? "release" : "entity";
}

static void uw_manifest(uw *w, sh_unit *u)
{
    ub o = { 0 };
    size_t i;
    int first = 1, no_share = 0;
    /* the build's pointers the unit keeps, with where DOOM holds them */
    for (i = 0; i < w->b->file_count && !w->fail; i++) {
        const sh_mb_file *f = &w->b->files[i];
        char where[32] = "";
        const char *source = f->stock_source ? f->stock_source : f->request;
        if (!w->keep[i] || !f->stock) continue;
        if (!sh_mb_stock_container(source, f->blob, where, sizeof where)) {
            char sha[SH_MB_HASH_HEX + 1];
            if (w->env->game(w->env->game_context, source, sha, where, sizeof where) != 1) {
                uw_fail(w, "the game's files cannot be read to place %s", f->path);
                break;
            }
        }
        /* "at": where the mod's folder holds DOOM's bytes (a borrow, a surface, an unchanged native/ file); a pointer
         * the build derives by itself has no file and no "at" */
        int level=!strncmp(source,"maps/game/",10)||!strncmp(source,"virtualtextures/maps/game/",26);
        uw_pointer(w, f->absent && !level && !strcmp(source, f->request) ? NULL : f->path, source, f->blob, where);
    }
    if (w->fail || w->oom) return;
    qsort(w->ptrs, w->nptrs, sizeof *w->ptrs, uw_ptr_cmp);
    ub_puts(&o, "{\"files\":[");
    for (i = 0; i < w->b->file_count; i++) {
        const sh_mb_file *f = &w->b->files[i];
        char num[32];
        if (!w->keep[i] || f->stock || f->absent) continue;
        if (!first) ub_put(&o, ",", 1);
        first = 0;
        ub_puts(&o, "{\"path\":");
        ub_cstr(&o, f->path);
        ub_puts(&o, ",\"sha256\":");
        ub_cstr(&o, f->blob);
        _snprintf_s(num, sizeof num, _TRUNCATE, ",\"size\":%llu}", f->size);
        ub_puts(&o, num);
        u->files++;
        u->bytes += f->size;
    }
    ub_puts(&o, "],\"format\":2,\"game\":[");
    for (i = 0; i < w->nptrs; i++) {
        if (i) ub_put(&o, ",", 1);
        ub_put(&o, "{", 1);
        if (w->ptrs[i].at) { ub_puts(&o, "\"at\":"); ub_cstr(&o, w->ptrs[i].at); ub_put(&o, ",", 1); }
        ub_puts(&o, "\"path\":");
        ub_cstr(&o, w->ptrs[i].path);
        ub_puts(&o, ",\"sha256\":");
        ub_cstr(&o, w->ptrs[i].sha);
        ub_puts(&o, ",\"source\":");
        ub_cstr(&o, w->ptrs[i].source);
        ub_put(&o, "}", 1);
    }
    u->pointers = w->nptrs;
    ub_puts(&o, "],\"mod\":");
    uw_mod_share(w, &o, u->kind, &no_share);
    u->empty = (u->kind == SH_UNIT_MAP || u->kind == SH_UNIT_SUPPORT) && !u->files &&
               !u->pointers && no_share;
    ub_puts(&o, ",\"root\":{\"kind\":");
    ub_cstr(&o, uw_kind_word(u->kind));
    ub_puts(&o, ",\"name\":");
    ub_cstr(&o, u->root);
    ub_put(&o, "}", 1);
    if (w->spelled && w->spell[0]) {
        ub_puts(&o, ",\"spelled\":");
        ub_cstr(&o, w->spell);
        strcpy_s(u->spelled, sizeof u->spelled, w->spell);
    }
    ub_put(&o, "}", 1);
    if (o.oom || w->oom) { free(o.p); w->oom = 1; return; }
    u->manifest = o.p;
    u->manifest_len = o.n;
    sh_mb_sha256_hex(o.p, o.n, u->hash);
}

/* ------------------------------------------------------------ stock content ---- */

static int unit_stock_make(const char *name, sh_unit *out, char **why, int historical)
{
    sh_mb_stock_ptr *p = NULL;
    size_t n = 0, i;
    ub o = { 0 };
    if (why) *why = NULL;
    if (out) memset(out, 0, sizeof *out);
    if (!name || !name[0] || !out) { if (why) *why = sh_text("no name was given"); return 0; }
    if (!(historical ? sh_mb_stock_closure_legacy(name, &p, &n, why) : sh_mb_stock_closure(name, &p, &n, why)))
        return 0;
    out->kind = SH_UNIT_STOCK;
    if (!(out->root = sh_text(name))) { sh_mb_stock_ptrs_free(p, n); goto oom; }
    /* No file is carried: each DOOM file is the player's own, checked by its hash, at its own path below native/ so
     * a composition serves it from the player's disk as a build's surface pointer. The campaign settings let SnapMap
     * use what its blacklists hold back. */
    ub_puts(&o, "{\"files\":[],\"format\":2,\"game\":[");
    for (i = 0; i < n; i++) {
        char *at = sh_textf(SH_MA_NATIVE "%s", p[i].path);
        if (!at) { o.oom = 1; break; }
        if (i) ub_put(&o, ",", 1);
        ub_puts(&o, "{\"at\":");
        ub_cstr(&o, at);
        ub_puts(&o, ",\"path\":");
        ub_cstr(&o, p[i].path);
        ub_puts(&o, ",\"sha256\":");
        ub_cstr(&o, p[i].sha256);
        ub_puts(&o, ",\"source\":");
        ub_cstr(&o, p[i].source);
        ub_put(&o, "}", 1);
        free(at);
    }
    ub_puts(&o, "],\"mod\":{");
    if (n) ub_puts(&o, "\"requirements\":{\"cvars\":{\"g_useImageBlackList\":\"0\",\"g_useResourceBlackList\":\"0\"}}");
    ub_puts(&o, "},\"root\":{\"kind\":\"stock\",\"name\":");
    ub_cstr(&o, name);
    ub_puts(&o, "}}");
    out->pointers = n;
    sh_mb_stock_ptrs_free(p, n);
    if (o.oom) { free(o.p); goto oom; }
    out->manifest = o.p;
    out->manifest_len = o.n;
    out->empty = n == 0;
    sh_mb_sha256_hex(o.p, o.n, out->hash);
    return 1;
oom:
    sh_unit_free(out);
    memset(out, 0, sizeof *out);
    if (why) { free(*why); *why = sh_text("out of memory"); }
    return 0;
}

int sh_unit_stock(const char *name, sh_unit *out, char **why)
{
    return unit_stock_make(name, out, why, 0);
}

/* Recreate only the exact published bytes. An old manifest from a ZIP or store may still match when neither
 * locally reproducible recipe does. */
int sh_unit_stock_for_pin(const char *name, const char *pin, sh_unit *out, char **why)
{
    for (int historical = 0; historical <= 1; historical++) {
        if (!unit_stock_make(name, out, why, historical)) return 0;
        if (!out->empty && !strcmp(out->hash, pin)) return 1;
        if (historical && why) {
            *why = out->empty ? sh_textf("the installed archives supply no campaign unit for %s", name) :
                sh_textf("the installed archives give %s unit %s, expected %s", name, out->hash, pin);
        }
        sh_unit_free(out);
    }
    return 0;
}

/* Every need a kept file resolves inside the build resolves inside the unit. */
static void uw_prove(uw *w)
{
    size_t i, k;
    for (i = 0; i < w->b->file_count && !w->fail; i++) {
        const sh_mb_file *f = &w->b->files[i];
        int registry;
        if (!w->keep[i]) continue;
        registry = uw_catalog(w, i);
        for (k = 0; k < f->need_count && !w->fail; k++) {
            char *req[SH_MB_NEED_REQUESTS];
            int n = sh_mb_need_requests(f->needs[k].type, f->needs[k].name, req, SH_MB_NEED_REQUESTS), r, in_build = 0, in_unit = 0;
            for (r = 0; r < n; r++) {
                size_t at = uw_lower_bound(w->reqs, w->nreqs, req[r]);
                for (; at < w->nreqs && !strcmp(w->reqs[at].key, req[r]); at++) {
                    const sh_mb_file *g = &w->b->files[w->reqs[at].file];
                    /* a registry's entries name every object: only the placed ones' come along (uw_reach) */
                    if (registry && !g->stock && uw_is(g, "entityDef")) continue;
                    in_build = 1;
                    if (w->keep[w->reqs[at].file]) in_unit = 1;
                }
            }
            sh_mb_requests_free(req, n);
            if (in_build && !in_unit) {
                char *what = sh_textf("%s needs %s %s, which the unit leaves out", f->path, f->needs[k].type,
                                      f->needs[k].name);
                uw_fail(w, "%s", what);
                free(what);
            }
        }
    }
}

void sh_unit_free(sh_unit *u)
{
    if (!u) return;
    free(u->root);
    free(u->manifest);
    free(u->keep);
    free(u->from);
    memset(u, 0, sizeof *u);
}

/* The root's file for a name a map spells: the mod's file that provides it as an object (a module, a Toybox row
 * or an entityDef, in that order), by its engine name, its request, or its author name; *kind is its root kind.
 * -1 when no object of the mod has the name. */
static long uw_object_file(const uw *w, const char *name, int *kind)
{
    static const struct { const char *type; int kind; } order[] = {
        { "snapModule", SH_UNIT_MODULE }, { "snapEditorEntityDef", SH_UNIT_TOYBOX }, { "entityDef", SH_UNIT_ENTITY } };
    char *engine = sh_ma_engine_name(w->salt, name, strlen(name)), *own = uw_own_ns(w, name);
    size_t i;
    int t;
    long hit = -1;
    char *module = sh_ma_module_identity(w->salt, name);
    if (module) {
        for (i = 0; i < w->b->file_count; i++) {
            const sh_mb_file *f = &w->b->files[i];
            if (f->is_module && !f->absent && !f->shadowed && !_stricmp(module, f->request)) {
                *kind = SH_UNIT_MODULE;
                hit = (long)i;
                break;
            }
        }
        free(module);
        free(engine);
        free(own);
        return hit;
    }
    for (t = 1; t < 3 && hit < 0; t++)
        for (i = 0; i < w->b->file_count && hit < 0; i++) {
            const sh_mb_file *f = &w->b->files[i];
            if (f->absent || f->cls == SH_MB_CLASS_EDITOR || !uw_is(f, order[t].type)) continue;
            if ((f->pname && ((own && !_stricmp(f->pname, own)) || (engine && !_stricmp(f->pname, engine)))) ||
                (own && !_stricmp(f->request, own)) || !_stricmp(f->path, name)) {
                hit = (long)i;
                *kind = order[t].kind;
            }
        }
    if (hit < 0) {
        /* A generated pickup or logic pin uses its author file's unit. */
        long provider = sh_mb_script_owner(w->b, name, 0);
        if (provider >= 0 && w->b->files[provider].generated_count && uw_is(&w->b->files[provider], "entityDef")) {
            hit = provider;
            *kind = SH_UNIT_ENTITY;
        }
    }
    free(engine);
    free(own);
    return hit;
}

/* The author name of a file: its path without its extension. malloc'd. */
static char *uw_author_name(const sh_mb_file *f)
{
    char *name = sh_text(f->path), *dot;
    if (name && (dot = strrchr(name, '.')) != NULL && !strchr(dot, '/')) *dot = 0;
    return name;
}

/* The root's file for a name that is no object: the first file of the mod, in the build's order, whose name key
 * is that of `name` (a name a map spells, in the engine's or the author's spelling, or an author path). Its key
 * goes to *key (the caller frees it); a file the engine names outside the mod's namespace (a sound bank) is found
 * by its author path alone and has no key. -1 when no file of the mod has the name. */
static long uw_asset_file(const uw *w, const char *name, char **key)
{
    char *engine = sh_ma_engine_name(w->salt, name, strlen(name)), *own = uw_own_ns(w, name), *k = NULL;
    long hit = -1;
    size_t i, at;
    *key = NULL;
    if (own) k = sh_unit_key(own, strlen(own), w->salt, w->salt);
    if (!k && engine) k = sh_unit_key(engine, strlen(engine), w->salt, w->salt);
    free(engine);
    free(own);
    if (k) {
        at = uw_lower_bound(w->keys, w->nkeys, k);
        for (; at < w->nkeys && !strcmp(w->keys[at].key, k); at++) {
            const sh_mb_file *f = &w->b->files[w->keys[at].file];
            if (f->absent || f->cls == SH_MB_CLASS_EDITOR) continue;
            if (hit < 0 || w->keys[at].file < (size_t)hit) hit = (long)w->keys[at].file;
        }
        if (hit >= 0) { *key = k; return hit; }
        free(k);
    }
    /* an author path, with or without its extension */
    for (i = 0; hit < 0 && i < w->b->file_count; i++) {
        const sh_mb_file *f = &w->b->files[i];
        char *author = uw_author_name(f);
        if (!f->absent && f->cls != SH_MB_CLASS_EDITOR && author && (!_stricmp(f->path, name) || !_stricmp(author, name))) {
            hit = (long)i;
            if (w->owned[i]) *key = sh_text(w->owned[i]);
        }
        free(author);
    }
    return hit;
}

/* The graphs in memory, by folder and build. A graph in use is never dropped; the least recently used idle one
 * makes room. */
#define UG_SLOTS 4
static ug *g_graphs[UG_SLOTS];
static SRWLOCK g_graphs_lock = SRWLOCK_INIT;

static unsigned long long ug_mix(unsigned long long h, const void *p, size_t n)
{
    const unsigned char *s = (const unsigned char *)p;
    size_t i;
    for (i = 0; i < n; i++) h = (h ^ s[i]) * 1099511628211ull;
    return h;
}

/* The build's files in order, with what an index reads of each. */
static unsigned long long ug_print(const sh_mb_bundle *b)
{
    unsigned long long h = 14695981039346656037ull;
    size_t i;
    h = ug_mix(h, b->id, strlen(b->id) + 1);
    h = ug_mix(h, b->spelled, strlen(b->spelled) + 1);
    if (b->registries) h = ug_mix(h, b->registries, strlen(b->registries) + 1);
    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        unsigned char flags[4];
        flags[0] = (unsigned char)f->cls;
        flags[1] = (unsigned char)(f->stock ? 1 : 0);
        flags[2] = (unsigned char)(f->absent ? 1 : 0);
        flags[3] = (unsigned char)f->need_count;
        h = ug_mix(h, f->path ? f->path : "", f->path ? strlen(f->path) + 1 : 1);
        h = ug_mix(h, f->request ? f->request : "", f->request ? strlen(f->request) + 1 : 1);
        h = ug_mix(h, f->pname ? f->pname : "", f->pname ? strlen(f->pname) + 1 : 1);
        h = ug_mix(h, f->blob, strlen(f->blob) + 1);
        h = ug_mix(h, flags, sizeof flags);
        h = ug_mix(h, &f->generated_count, sizeof f->generated_count);
        for (size_t j = 0; j < f->generated_count; ++j)
            h = ug_mix(h, f->generated[j], strlen(f->generated[j]) + 1);
    }
    return h;
}

/* Read the folder's refs cache: each record of a file the build holds with those bytes. */
static void ug_load(ug *g)
{
    const sh_mb_bundle *b = g->t.b;
    size_t len = 0, i, count = 0, hl;
    char *text = (char *)sh_mb_build_file_read(g->t.folder, UR_FILE, &len), *p, *end, head[160];
    uw_pair *by_path;
    if (!text) return;
    _snprintf_s(head, sizeof head, _TRUNCATE, UR_HEAD "\t%d\t%s\t%s\n", SH_MB_RULES, g->t.salt, g->t.spell);
    hl = strlen(head);
    if (len < hl || memcmp(text, head, hl)) { free(text); return; }
    end = text + len;
    for (p = text + hl; p < end; p++) if (p[0] == 'F' && p[1] == '\t' && p[-1] == '\n') count++;
    g->loaded = (ur_file *)calloc(count + 1, sizeof *g->loaded);
    by_path = (uw_pair *)calloc(b->file_count + 1, sizeof *by_path);
    if (!g->loaded || !by_path) { free(g->loaded); g->loaded = NULL; free(by_path); free(text); return; }
    for (i = 0; i < b->file_count; i++) { by_path[i].key = b->files[i].path ? b->files[i].path : ""; by_path[i].file = i; }
    qsort(by_path, b->file_count, sizeof *by_path, uw_pair_cmp);
    g->text = text;
    for (p = text + hl; p < end && p[0] == 'F' && p[1] == '\t';) {
        char *line_end = (char *)memchr(p, '\n', (size_t)(end - p)), *body, *next, *q;
        ur_str path, sha, size, mtime, flags;
        size_t at;
        if (!line_end) break;
        body = line_end + 1;
        for (next = body; next < end && !(next[0] == 'F' && next[1] == '\t');) {
            char *nl = (char *)memchr(next, '\n', (size_t)(end - next));
            if (!nl) { next = end; break; }
            next = nl + 1;
        }
        q = p + 2;
        ur_field(&q, line_end, &path);
        ur_field(&q, line_end, &sha);
        ur_field(&q, line_end, &size);
        ur_field(&q, line_end, &mtime);
        ur_field(&q, line_end, &flags);
        at = uw_lower_bound(by_path, b->file_count, path.s);
        if (at < b->file_count && !strcmp(by_path[at].key, path.s) && g->nloaded < count) {
            size_t file = by_path[at].file;
            ur_file *r = &g->loaded[g->nloaded];
            if (!g->refs[file] && !b->files[file].stock && !b->files[file].absent && !strcmp(sha.s, b->files[file].blob)) {
                int bits = atoi(flags.s);
                memset(r, 0, sizeof *r);
                if (ur_parse(body, next, r)) {
                    r->size = _strtoui64(size.s, NULL, 10);
                    r->mtime = _strtoui64(mtime.s, NULL, 10);
                    r->found = bits & 1;
                    r->dynamic = (bits & 2) != 0;
                    r->conductor = (bits & 4) != 0;
                    g->refs[file] = r;
                    g->nloaded++;
                } else ur_free(r);
            }
        }
        p = next;
    }
    free(by_path);
}

/* Write the refs of the build's files beside the build (the graph locked). A folder that was never built keeps
 * them in memory alone. */
static void ug_save(ug *g)
{
    const sh_mb_bundle *b = g->t.b;
    ub o = {0};
    char head[160];
    size_t i;
    g->dirty = 0;
    if (g->unsaved) return;
    _snprintf_s(head, sizeof head, _TRUNCATE, UR_HEAD "\t%d\t%s\t%s\n", SH_MB_RULES, g->t.salt, g->t.spell);
    ub_puts(&o, head);
    for (i = 0; i < b->file_count; i++)
        if (g->refs[i]) ur_put(&o, b->files[i].path, b->files[i].blob, g->refs[i]);
    if (o.oom || !sh_mb_build_file_write(g->t.folder, UR_FILE, o.p, o.n)) g->unsaved = 1;
    free(o.p);
}

static void ug_free(ug *g)
{
    size_t i;
    uw *t;
    if (!g) return;
    while (g->parents) {
        ug_parent *p = g->parents;
        g->parents = p->next;
        sh_mb_stock_ptrs_free(p->ptrs, p->count);
        free(p->request);
        free(p);
    }
    free(g->weapon_models);
    free(g->carriers);
    t = &g->t;
    for (i = 0; i < g->files; i++) {
        if (t->owned) free(t->owned[i]);
        if (g->paths) free(g->paths[i]);
        if (g->pnames) free(g->pnames[i]);
        if (g->edges) { free(g->edges[i].to); free(g->edges[i].outside); }
        if (g->refs && g->refs[i]) {
            ur_file *r = g->refs[i];
            int mine = g->loaded && r >= g->loaded && r < g->loaded + g->nloaded;
            ur_free(r);
            if (!mine) free(r);
        }
    }
    if (t->scripts) for (i = 0; i < t->nscripts; i++) free(t->scripts[i].defs);
    if (t->enums) for (i = 0; i < t->nenums; i++) free(t->enums[i].defs);
    if (t->perms) for (i = 0; i < t->nperms; i++) free((char *)t->perms[i].key);
    free(t->owned);
    free(t->scripts);
    free(t->enums);
    free(t->keys);
    free(t->reqs);
    free(t->paths);
    free(t->pnames);
    free(t->fams);
    free(t->perms);
    free(t->banks);
    free(t->keep);
    free(t->queue);
    free(t->from);
    free(t->outside);
    free(t->fail);
    if (g->requests) for (i = 0; i < g->request_count; ++i) free(g->requests[i]);
    free(g->requests);
    free(g->paths);
    free(g->pnames);
    free(g->refs);
    free(g->loaded);
    free(g->text);
    free(g->edges);
    free(g->claimed);
    free(g->folder);
    DeleteCriticalSection(&g->lock);
    free(g);
}

/* A graph of `b`: its refs read from the cache, its files indexed. NULL with *fail (a file the index reads does
 * not read) or with none (out of memory). */
static ug *ug_new(const sh_mb_bundle *b, const char *folder, unsigned long long print, char **fail)
{
    ug *g = (ug *)calloc(1, sizeof *g);
    uw *t;
    size_t i;
    int ok;
    if (!g) return NULL;
    InitializeCriticalSection(&g->lock);
    t = &g->t;
    t->g = g;
    t->b = b;
    t->folder = folder;
    t->salt = b->id;
    t->sl = strlen(b->id);
    t->spell = b->spelled[0] ? b->spelled : b->id;
    t->current = -1;
    g->files = b->file_count;
    g->print = print;
    strcpy_s(g->hash, sizeof g->hash, b->hash);
    g->folder = sh_text(folder);
    g->request_count = b->file_count;
    for (i = 0; i < b->file_count; ++i) g->request_count += b->files[i].generated_count;
    g->requests = (char **)calloc(g->request_count + 1, sizeof *g->requests);
    g->paths = (char **)calloc(b->file_count + 1, sizeof *g->paths);
    g->pnames = (char **)calloc(b->file_count + 1, sizeof *g->pnames);
    g->refs = (ur_file **)calloc(b->file_count + 1, sizeof *g->refs);
    g->edges = (ug_edges *)calloc(b->file_count + 1, sizeof *g->edges);
    t->keep = (unsigned char *)calloc(b->file_count + 1, 1);
    t->queue = (size_t *)calloc(b->file_count + 1, sizeof *t->queue);
    t->from = (long *)calloc(b->file_count + 1, sizeof *t->from);
    ok = g->folder && g->requests && g->paths && g->pnames && g->refs && g->edges && t->keep && t->queue && t->from;
    for (i = 0; ok && i < b->file_count; i++) {
        char *p;
        if (b->files[i].closure) g->has_closure = 1;
        g->requests[i] = sh_text(b->files[i].request ? b->files[i].request : "");
        g->paths[i] = sh_text(b->files[i].path ? b->files[i].path : "");
        for (p = g->paths[i]; p && *p; p++) {
            char c = (char)uw_lower((unsigned char)*p);
            *p = c == '\\' ? '/' : c;
        }
        if (b->files[i].pname) {
            g->pnames[i] = sh_text(b->files[i].pname);
            for (p = g->pnames[i]; p && *p; p++) *p = (char)uw_lower((unsigned char)*p);
            if (!g->pnames[i]) ok = 0;
        }
        if (!g->requests[i] || !g->paths[i]) ok = 0;
    }
    if (ok) {
        ug_load(g);
        ok = uw_index(t) && ug_link_carriers(g);
    }
    if (!ok) {
        if (fail) { *fail = t->fail; t->fail = NULL; }
        ug_free(g);
        return NULL;
    }
    return g;
}

/* The graph of `b` in `folder`: the one in memory, else a new one. */
static ug *ug_acquire(const sh_mb_bundle *b, const char *folder, char **fail)
{
    unsigned long long print = ug_print(b);
    ug *g = NULL;
    int i, slot = -1;
    AcquireSRWLockExclusive(&g_graphs_lock);
    for (i = 0; i < UG_SLOTS && !g; i++) {
        ug *have = g_graphs[i];
        if (have && have->files == b->file_count && have->print == print && !strcmp(have->hash, b->hash) &&
            !_stricmp(have->folder, folder))
            g = have;
    }
    if (!g && (g = ug_new(b, folder, print, fail)) != NULL && b->hash[0]) {
        for (i = 0; i < UG_SLOTS && slot < 0; i++) if (!g_graphs[i]) slot = i;
        for (i = 0; i < UG_SLOTS && slot < 0; i++) {
            /* the same folder's earlier build first, then the idle graph used longest ago */
            if (g_graphs[i]->users == 0 && !_stricmp(g_graphs[i]->folder, folder)) slot = i;
        }
        if (slot < 0) {
            for (i = 0; i < UG_SLOTS; i++)
                if (g_graphs[i]->users == 0 && (slot < 0 || g_graphs[i]->used < g_graphs[slot]->used)) slot = i;
        }
        if (slot >= 0) {
            if (g_graphs[slot]) ug_free(g_graphs[slot]);
            g_graphs[slot] = g;
            g->listed = 1;
        }
    }
    if (g) { g->users++; g->used = GetTickCount64(); }
    ReleaseSRWLockExclusive(&g_graphs_lock);
    return g;
}

static void ug_release(ug *g, const uw *w)
{
    int drop;
    if (g->dirty && !g->banks_only) {
        ug_lock(g, w);
        if (g->dirty) ug_save(g);
        ug_unlock(g);
    }
    AcquireSRWLockExclusive(&g_graphs_lock);
    drop = --g->users == 0 && !g->listed;
    ReleaseSRWLockExclusive(&g_graphs_lock);
    if (drop) ug_free(g);
}

void sh_unit_forget(void)
{
    int i;
    AcquireSRWLockExclusive(&g_graphs_lock);
    for (i = 0; i < UG_SLOTS; i++) {
        ug *g = g_graphs[i];
        g_graphs[i] = NULL;
        if (!g) continue;
        g->listed = 0;
        if (!g->users) ug_free(g);
    }
    ReleaseSRWLockExclusive(&g_graphs_lock);
}

/* Set a walk up over a build: the build's graph (`on`: the graph another walk of the build holds), an empty kept
 * set and queue. 0 with w->fail or w->oom set. */
static int uw_open(uw *w, const sh_mb_bundle *b, const char *folder, const sh_unit_env *env, const uw *on)
{
    const uw *t;
    memset(w, 0, sizeof *w);
    w->b = b;
    w->folder = folder;
    w->env = env;
    w->salt = b->id;
    w->sl = strlen(b->id);
    w->spell = b->spelled[0] ? b->spelled : b->id;
    w->current = -1;
    if (on && on->g) {
        AcquireSRWLockExclusive(&g_graphs_lock);
        on->g->users++;
        ReleaseSRWLockExclusive(&g_graphs_lock);
        w->g = on->g;
    } else w->g = ug_acquire(b, folder, &w->fail);
    if (!w->g) { if (!w->fail) w->oom = 1; return 0; }
    t = &w->g->t;
    w->keys = t->keys; w->nkeys = t->nkeys;
    w->reqs = t->reqs; w->nreqs = t->nreqs;
    w->paths = t->paths; w->npaths = t->npaths;
    w->pnames = t->pnames; w->npnames = t->npnames;
    w->fams = t->fams; w->nfams = t->nfams;
    w->perms = t->perms; w->nperms = t->nperms;
    w->banks = t->banks; w->nbanks = t->nbanks;
    w->owned = t->owned;
    w->scripts = t->scripts; w->nscripts = t->nscripts;
    w->enums = t->enums; w->nenums = t->nenums;
    w->skin_extra = sh_skin_extra(b->extra);
    w->hud_extra = hud_extra(b->extra);
    w->keep = (unsigned char *)calloc(b->file_count + 1, 1);
    w->queue = (size_t *)calloc(b->file_count + 1, sizeof *w->queue);
    w->from = (long *)calloc(b->file_count + 1, sizeof *w->from);
    if (!w->keep || !w->queue || !w->from) { w->oom = 1; return 0; }
    return 1;
}

static void uw_close(uw *w)
{
    size_t i;
    free(w->fail);
    for (i = 0; i < w->nptrs; i++) { free(w->ptrs[i].at); free(w->ptrs[i].path); free(w->ptrs[i].source); }
    free(w->ptrs);
    free(w->keep);
    free(w->from);
    free(w->events);
    free(w->event_file);
    free(w->queue);
    free(w->outside);
    mpj_free(w->skin_extra);
    mpj_free(w->hud_extra);
    for (int k = 0; k < HUD_KINDS; k++) uw_list_free(&w->hud[k]);
    uw_list_free(&w->skins);
    uw_list_free(&w->looked);
    uw_list_free(&w->strings);
    if (w->g) ug_release(w->g, w);
    w->g = NULL;
}

/* What the mod's objects carry between them: per file of the build, 1 when the unit of some object a map can
 * place (a module, a Toybox row or an entityDef the mod adds) keeps it. malloc'd; NULL with `of`'s fail or oom set. */
static unsigned char *uw_objects_keep(uw *of)
{
    static const char *const types[] = { "snapModule", "snapEditorEntityDef", "entityDef" };
    unsigned char *keep = NULL;
    uw w;
    size_t i;
    int t;
    if (uw_open(&w, of->b, of->folder, of->env, of)) {
        for (t = 0; t < 3; t++)
            for (i = 0; i < w.b->file_count && !w.fail; i++) {
                const sh_mb_file *f = &w.b->files[i];
                if (f->absent || f->cls != SH_MB_CLASS_ADD || !uw_is(f, types[t])) continue;
                uw_reach(&w, i);
                if (t == 2 && w.owned[i]) uw_rows_of(&w, w.owned[i]);
            }
        uw_drain(&w);
    }
    if (w.fail) { if (!of->fail) { of->fail = w.fail; w.fail = NULL; } }
    else if (w.oom) of->oom = 1;
    else { keep = w.keep; w.keep = NULL; }
    uw_close(&w);
    return keep;
}

/* What some object's unit keeps, per file: the graph's, walked once. NULL with `of`'s fail or oom set. */
static const unsigned char *uw_claimed(uw *of)
{
    ug *g = of->g;
    if (!g->claimed) {
        unsigned char *keep = uw_objects_keep(of);
        if (keep) {
            ug_lock(g, of);
            if (!g->claimed) { g->claimed = keep; keep = NULL; }
            ug_unlock(g);
            free(keep);
        }
    }
    return g->claimed;
}

/* Seed the files mod.json's hud, scenes and companions entries name that no object's unit keeps: an entry an object
 * carries travels with that object, and one no object carries is the mod's as a whole. */
static void uw_seed_unclaimed(uw *w)
{
    static const char *const maps[] = { "hud", "companions", "scenes", NULL };
    const unsigned char *claimed = NULL;
    char *text;
    size_t len = 0, at;
    mpj *parsed = NULL;
    const mpj *root = w->mod_root;
    int m, k;
    if (!root) {
        text = sh_mb_read_unit_source(w->b, w->folder, &len);
        if (!text) return;   /* uw_mod_share reports a mod.json that does not read */
        parsed = mpj_parse(text, len);
        free(text);
        root = parsed;
    }
    for (m = 0; root && root->type == MPJ_OBJ && maps[m] && !w->fail && !w->oom; m++) {
        const mpj *v = mpj_get(root, maps[m]);
        for (k = 0; v && v->type == MPJ_OBJ && k < v->n && !w->fail && !w->oom; k++) {
            size_t n = 0;
            char *raw = ub_unescape(v->keys[k], &n), *engine, *target, *p;
            if (!raw) { w->oom = 1; break; }
            engine = sh_ma_engine_name(w->salt, raw, n);
            target = engine ? engine : raw;
            for (p = target; *p; p++) *p = (char)uw_lower((unsigned char)*p);
            for (at = uw_lower_bound(w->pnames, w->npnames, target);
                 at < w->npnames && !strcmp(w->pnames[at].key, target); at++) {
                size_t fi = w->pnames[at].file;
                const sh_mb_file *f = &w->b->files[fi];
                if (f->absent || f->cls == SH_MB_CLASS_EDITOR) continue;
                if (!claimed && !(claimed = uw_claimed(w))) break;
                if (!claimed[fi]) uw_reach(w, fi);
            }
            free(engine);
            free(raw);
        }
    }
    mpj_free(parsed);
}

/* The common closure belongs to one root only. Object-owned scripts, catalog
 * members and their assets still follow their individual roots. */
static void uw_seed_shared(uw *w)
{
    const sh_mb_bundle *b = w->b;
    size_t i;
    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        if (!f->absent && (f->cls == SH_MB_CLASS_SURFACE || f->cls == SH_MB_CLASS_REPLACE))
            uw_reach(w, i);
    }
    for (i = 0; i < w->nscripts; i++)
        if ((!w->scripts[i].ndefs || w->scripts[i].dynamic) && !uw_hud_entry(w, w->scripts[i].file))
            uw_reach(w, w->scripts[i].file);
    for (i = 0; i < w->nenums; i++)
        if (!w->enums[i].ndefs) uw_reach(w, w->enums[i].file);
    if (b->extra && !w->skin_extra) {
        static const char *const lists[] = { "animation_events", "attachment_tags", NULL };
        mpj *extra = mpj_parse(b->extra, strlen(b->extra));
        int l, e;
        for (l = 0; extra && extra->type == MPJ_OBJ && lists[l]; l++) {
            const mpj *list = mpj_get(extra, lists[l]);
            for (e = 0; list && list->type == MPJ_ARR && e < list->n; e++)
                if (list->items[e]->type == MPJ_STR) {
                    size_t model = ug_provider(w, list->items[e]->text, "md6Def");
                    if (model != SIZE_MAX && (!w->g->weapon_models || !w->g->weapon_models[model]))
                        uw_reach(w, model);
                }
        }
        mpj_free(extra);
    }
    uw_seed_unclaimed(w);
}

/* Seed the walk from the root `name` names and set the unit's kind and root name. 0 with w->fail when no file of
 * the mod has the name (*absent 1). */
static int uw_seed(uw *w, const char *name, sh_unit *out, int *absent)
{
    const size_t al = sizeof SH_UNIT_ROOT_ASSET - 1;
    long root;
    char *key = NULL, *author;
    if (!strcmp(name, SH_UNIT_ROOT_MAP)) {
        out->kind = SH_UNIT_MAP;
        out->root = sh_text(SH_UNIT_ROOT_MAP);
        if (!sh_mb_placeable(w->b) && !sh_mb_editor_only(w->b)) uw_seed_shared(w);
        return 1;
    }
    if (!strcmp(name, SH_UNIT_ROOT_SUPPORT)) {
        out->kind = SH_UNIT_SUPPORT;
        out->root = sh_text(SH_UNIT_ROOT_SUPPORT);
        if (sh_mb_placeable(w->b)) uw_seed_shared(w);
        return 1;
    }
    for (int h = 0; w->hud_extra && h < HUD_KINDS; h++) {
        const char *key = hud_id(w->salt, name, h, 1);
        if (key && uw_hud(w, h, key)) {
            out->kind = SH_UNIT_ASSET;
            out->root = sh_textf(SH_UNIT_ROOT_ASSET "%s/%s", hud_catalogs[h], key);
            return 1;
        }
    }
    const char *id = uw_skin_id(w, name);
    if (id && uw_skin(w, id)) {
        out->kind = SH_UNIT_ASSET;
        out->root = sh_textf(SH_UNIT_ROOT_ASSET SH_SKIN_PATH "%s", id);
        return 1;
    }
    if (strncmp(name, SH_UNIT_ROOT_ASSET, al) && (root = uw_object_file(w, name, &out->kind)) >= 0) {
        out->root = uw_author_name(&w->b->files[root]);
        uw_reach(w, (size_t)root);
        if (out->kind == SH_UNIT_ENTITY && w->owned[root]) uw_rows_of(w, w->owned[root]);
        return 1;
    }
    if (!_strnicmp(name, "map-modules/", 12) || !_strnicmp(name, "maps/modules/mods/", 18) ||
        !_strnicmp(name, "map-modules\\", 12) || !_strnicmp(name, "maps\\modules\\mods\\", 18)) {
        *absent = 1;
        uw_fail(w, "Check the module path and provider for %s.", name);
        return 0;
    }
    /* An asset: the file of that name and what spelling the name reaches, as for a name in any text. */
    if ((root = uw_asset_file(w, strncmp(name, SH_UNIT_ROOT_ASSET, al) ? name : name + al, &key)) < 0) {
        *absent = 1;
        w->fail = sh_textf("%s is not in this mod", name);
        return 0;
    }
    out->kind = SH_UNIT_ASSET;
    author = uw_author_name(&w->b->files[root]);
    out->root = author ? sh_textf(SH_UNIT_ROOT_ASSET "%s", author) : NULL;
    free(author);
    if (key) uw_reach_spelled(w, key);
    else uw_reach(w, (size_t)root);
    free(key);
    return 1;
}

/* Bank selection needs the exact local graph, including events posted by scripts and
 * the shared support root. Only a publication proves payloads and builds a manifest. */
static int uw_unit(const sh_mb_bundle *b, const char *folder, const char *name, const sh_unit_env *env,
                   const uw *base, sh_unit *out, char **why)
{
    uw w;
    int ok = 0, absent = 0;
    if (why) *why = NULL;
    if (out) memset(out, 0, sizeof *out);
    if (!b || !folder || !name || !out || !sh_salt_valid(b->id, strlen(b->id))) {
        if (why) *why = sh_text("no mod or no name was given");
        return 0;
    }
    if (!uw_open(&w, b, folder, env, base)) goto done;
    w.full = env != NULL;
    if (!uw_seed(&w, name, out, &absent)) goto done;
    if (!out->root) { w.oom = 1; goto done; }
    uw_drain(&w);
    if (w.fail || w.oom) goto done;
    if (env) {
        uw_prove(&w);
        if (w.fail) goto done;
        uw_manifest(&w, out);
        if (w.fail || w.oom) goto done;
    }
    out->keep = w.keep;
    out->from = w.from;
    w.keep = NULL;
    w.from = NULL;
    ok = 1;
done:
    if (!ok) {
        if (why) *why = w.fail ? w.fail : sh_text("out of memory");
        else free(w.fail);
        w.fail = NULL;
        sh_unit_free(out);
        out->absent_root = absent;
    }
    uw_close(&w);
    return ok;
}

int sh_unit_of(const sh_mb_bundle *b, const char *folder, const char *name, const sh_unit_env *env, sh_unit *out,
               char **why)
{
    if (!env || !env->game) {
        if (out) memset(out, 0, sizeof *out);
        if (why) *why = sh_text("no mod or no name was given");
        return 0;
    }
    return uw_unit(b, folder, name, env, NULL, out, why);
}

/* A worker can index thousands of files here. Use its own graph, outside
 * the shared graph lock, and discard it after all roots have been traced.
 * Stock model inheritance can only add stock pointers, never a local bank.
 * Neither those reduced edges nor the claims derived from them can escape
 * into a Play view, pin, publication, or the on-disk references cache. */
struct sh_unit_bank_reader { uw base; };

sh_unit_bank_reader *sh_unit_bank_open(const sh_mb_bundle *b, const char *folder)
{
    if (!b || !folder || !sh_salt_valid(b->id, strlen(b->id))) return NULL;
    sh_unit_bank_reader *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    r->base.b = b;
    r->base.folder = folder;
    r->base.g = ug_new(b, folder, 0, NULL);
    if (!r->base.g) { free(r); return NULL; }
    r->base.g->users = 1;
    r->base.g->banks_only = 1;
    return r;
}

int sh_unit_bank_trace(sh_unit_bank_reader *r, const char *name, sh_unit *out, char **why)
{
    return uw_unit(r ? r->base.b : NULL, r ? r->base.folder : NULL, name, NULL, r ? &r->base : NULL, out, why);
}

void sh_unit_bank_close(sh_unit_bank_reader *r)
{
    if (!r) return;
    ug_release(r->base.g, &r->base);
    free(r);
}

int sh_unit_of_many(const sh_mb_bundle *b, const char *folder, const char *const *roots, size_t count,
                    const sh_unit_env *env, sh_unit *out, char **why)
{
    uw base;
    unsigned char *verified = NULL;
    mpj *mod_root = NULL;
    int mod_loaded = 0, ok = 0;
    char *fail = NULL;
    size_t i, k;
    if (why) *why = NULL;
    if (out && count) memset(out, 0, count * sizeof *out);
    if (!b || !folder || !env || !env->game || (count && (!roots || !out)) || !sh_salt_valid(b->id, strlen(b->id))) {
        if (why) *why = sh_text("no mod or no name was given");
        return 0;
    }
    if (!count) return 1;
    for (i = 0; i < count; i++) {
        if (!roots[i]) {
            if (why) *why = sh_text("no mod or no name was given");
            return 0;
        }
    }
    if (!uw_open(&base, b, folder, env, NULL)) {
        fail = base.fail;
        base.fail = NULL;
        goto done;
    }
    if (!(verified = (unsigned char *)calloc(b->file_count + 1, 1))) goto done;
    for (i = 0; i < count; i++) {
        uw w;
        int absent = 0;
        if (!uw_open(&w, b, folder, env, &base)) {
            fail = w.fail;
            w.fail = NULL;
            uw_close(&w);
            goto done;
        }
        w.full = 1;
        w.verified = verified;
        if (!mod_loaded && (!strcmp(roots[i], SH_UNIT_ROOT_SUPPORT) || !strcmp(roots[i], SH_UNIT_ROOT_MAP))) {
            size_t mlen = 0;
            char *mtext = sh_mb_read_unit_source(b, folder, &mlen);
            if (mtext) {
                mpj *parsed = mpj_parse(mtext, mlen);
                free(mtext);
                if (parsed && parsed->type == MPJ_OBJ) { mod_root = parsed; mod_loaded = 1; }
                else mpj_free(parsed);
            }
        }
        w.mod_root = mod_root;
        if (!uw_seed(&w, roots[i], &out[i], &absent)) {
            if (absent && !w.oom) {
                sh_unit_free(&out[i]);
                out[i].absent_root = 1;
                uw_close(&w);
                continue;
            }
            fail = w.fail;
            w.fail = NULL;
            uw_close(&w);
            goto done;
        }
        if (!out[i].root) { uw_close(&w); goto done; }
        uw_drain(&w);
        if (w.fail || w.oom) { fail = w.fail; w.fail = NULL; uw_close(&w); goto done; }
        uw_prove(&w);
        if (w.fail) { fail = w.fail; w.fail = NULL; uw_close(&w); goto done; }
        if (!mod_loaded) {
            size_t mlen = 0;
            char *mtext = sh_mb_read_unit_source(b, folder, &mlen);
            if (mtext) {
                mpj *parsed = mpj_parse(mtext, mlen);
                free(mtext);
                if (parsed && parsed->type == MPJ_OBJ) { mod_root = parsed; mod_loaded = 1; }
                else mpj_free(parsed);
            }
            w.mod_root = mod_root;
        }
        uw_manifest(&w, &out[i]);
        if (w.fail || w.oom) { fail = w.fail; w.fail = NULL; uw_close(&w); goto done; }
        out[i].keep = w.keep;
        out[i].from = w.from;
        w.keep = NULL;
        w.from = NULL;
        uw_close(&w);
    }
    ok = 1;
done:
    if (!ok) {
        for (k = 0; k < count; k++) sh_unit_free(&out[k]);
        memset(out, 0, count * sizeof *out);
        if (why) *why = fail ? fail : sh_text("out of memory");
        else free(fail);
    } else {
        free(fail);
    }
    mpj_free(mod_root);
    free(verified);
    uw_close(&base);
    return ok;
}

int sh_unit_release(const sh_mb_bundle *b, const char *folder, const sh_unit_env *env, sh_unit *out, char **why)
{
    uw w;
    size_t i;
    int ok = 0;
    if (why) *why = NULL;
    if (out) memset(out, 0, sizeof *out);
    if (!b || !folder || !env || !env->game || !out || !sh_salt_valid(b->id, strlen(b->id))) {
        if (why) *why = sh_text("no mod was given");
        return 0;
    }
    if (!uw_open(&w, b, folder, env, NULL)) goto done;
    out->kind = SH_UNIT_RELEASE;
    if (!(out->root = sh_text(b->id))) { w.oom = 1; goto done; }
    /* The old names an author renamed (mod.json "renamed"): a release folder serves each through an alias it writes
     * itself (sh_unit_rename_aliases), which is no file of the release. */
    {
        size_t len = 0;
        char *text = sh_mb_read_unit_source(b, folder, &len);
        mpj *m = text ? mpj_parse(text, len) : NULL;
        const mpj *ren = m ? mpj_get(m, "renamed") : NULL;
        free(text);
        for (i = 0; ren && ren->type == MPJ_OBJ && i < b->file_count; i++) {
            char *author = uw_author_name(&b->files[i]);
            int k;
            for (k = 0; author && k < ren->n; k++)
                if (!_stricmp(ren->keys[k], author)) { w.keep[i] = 2; break; }
            free(author);
        }
        mpj_free(m);
    }
    /* Every file of the build, each checked against the build: no closure, the release is the whole mod. */
    for (i = 0; i < b->file_count && !w.fail; i++) {
        const sh_mb_file *f = &b->files[i];
        if (w.keep[i] == 2) { w.keep[i] = 0; continue; }
        w.keep[i] = 1;
        w.from[i] = -1;
        if (!f->stock && !f->absent) (void)uw_verify(&w, i);
    }
    if (w.fail || w.oom) goto done;
    if (b->spelled[0]) w.spelled = 1;
    uw_manifest(&w, out);
    if (w.fail || w.oom) goto done;
    out->keep = w.keep;
    out->from = w.from;
    w.keep = NULL;
    w.from = NULL;
    ok = 1;
done:
    if (!ok) {
        if (why) *why = w.fail ? w.fail : sh_text("out of memory");
        else free(w.fail);
        w.fail = NULL;
        sh_unit_free(out);
    }
    uw_close(&w);
    return ok;
}

int sh_unit_view(const sh_mb_bundle *b, const char *folder, const char *const *roots, size_t count,
                 unsigned char **keep, char **why)
{
    uw base, w;
    unsigned char *out = NULL;
    char *fail = NULL;
    size_t r, i;
    int ok = 0, oom = 0, placed = 0;
    if (why) *why = NULL;
    if (keep) *keep = NULL;
    if (!b || !folder || !keep || (count && !roots) || !sh_salt_valid(b->id, strlen(b->id))) {
        if (why) *why = sh_text("no mod was given");
        return 0;
    }
    if (!uw_open(&base, b, folder, NULL, NULL)) { fail = base.fail; base.fail = NULL; oom = !fail; goto done; }
    if (!(out = (unsigned char *)calloc(b->file_count + 1, 1))) { oom = 1; goto done; }
    /* each root's own closure, as its unit carries it, and the support unit's: a union of units, never one walk from
     * every root. Only the explicit map selection includes a whole-map unit. */
    for (r = 0; r <= count; r++) {
        const char *name = r < count ? roots[r] : SH_UNIT_ROOT_SUPPORT;
        sh_unit u;
        int absent = 0, walked;
        if (r == count && !placed) break;
        if (!name || (r < count && !strcmp(name, SH_UNIT_ROOT_SUPPORT))) continue;
        memset(&u, 0, sizeof u);
        walked = uw_open(&w, b, folder, NULL, &base) && uw_seed(&w, name, &u, &absent);
        if (walked) {
            if (r < count && strcmp(name, SH_UNIT_ROOT_MAP)) placed = 1;
            uw_drain(&w);
        }
        free(u.root);
        if (w.oom || (w.fail && !absent)) {
            fail = w.fail;
            w.fail = NULL;
            oom = !fail;
            uw_close(&w);
            goto done;
        }
        /* a name the mod no longer has serves nothing: the map shows a stand-in for it */
        for (i = 0; walked && i < b->file_count; i++) out[i] |= w.keep[i];
        uw_close(&w);
    }
    ok = 1;
done:
    uw_close(&base);
    if (ok) *keep = out;
    else {
        free(out);
        if (why) *why = fail ? fail : sh_text(oom ? "out of memory" : "the mod's files could not be traced");
        else free(fail);
    }
    return ok;
}

void sh_unit_reasons_free(sh_unit_reason *r, size_t count)
{
    size_t i;
    for (i = 0; r && i < count; i++) { free(r[i].root); free(r[i].via); }
    free(r);
}

/* One root's walk, for sh_unit_reasons: each file it keeps counts the root, and a file no earlier root kept takes
 * this root and the files from the root's seed down to the one that names it. 0 with *oom or *fail. */
static int uw_reason_root(uw *base, const char *name, sh_unit_reason *out, int *oom, char **fail)
{
    const sh_mb_bundle *b = base->b;
    uw w;
    sh_unit u;
    size_t i;
    int absent = 0, walked, ok = 1;
    memset(&u, 0, sizeof u);
    walked = uw_open(&w, b, base->folder, NULL, base) && uw_seed(&w, name, &u, &absent);
    if (walked) uw_drain(&w);
    if (w.oom || (w.fail && !absent)) {
        *fail = w.fail;
        w.fail = NULL;
        *oom = !*fail;
        ok = 0;
    }
    for (i = 0; ok && walked && u.root && i < b->file_count; i++) {
        long at;
        size_t depth = 0, k;
        if (!w.keep[i]) continue;
        if (out[i].roots++) continue;
        for (at = w.from[i]; at >= 0 && depth <= b->file_count; at = w.from[at]) depth++;
        out[i].root = sh_text(u.root);
        out[i].via = depth ? (size_t *)malloc(depth * sizeof *out[i].via) : NULL;
        if (!out[i].root || (depth && !out[i].via)) { *oom = 1; ok = 0; break; }
        out[i].via_count = depth;
        for (at = w.from[i], k = depth; at >= 0 && k; at = w.from[at]) out[i].via[--k] = (size_t)at;
    }
    free(u.root);
    uw_close(&w);
    return ok;
}

int sh_unit_reasons(const sh_mb_bundle *b, const char *folder, sh_unit_reason **out, char **why)
{
    static const char *const types[] = { "snapModule", "snapEditorEntityDef", "entityDef" };
    uw base;
    sh_unit_reason *r = NULL;
    mpj *h_extra = NULL, *s_extra = NULL;
    char *fail = NULL;
    size_t i;
    int ok = 0, oom = 0, t, h, k;
    if (why) *why = NULL;
    if (out) *out = NULL;
    if (!b || !folder || !out || !sh_salt_valid(b->id, strlen(b->id))) {
        if (why) *why = sh_text("no mod was given");
        return 0;
    }
    if (!uw_open(&base, b, folder, NULL, NULL)) { fail = base.fail; base.fail = NULL; oom = !fail; goto done; }
    if (!(r = (sh_unit_reason *)calloc(b->file_count + 1, sizeof *r))) { oom = 1; goto done; }
    /* what a map places, in the order a map finds an object (uw_object_file), then catalog choices, then shared content */
    for (t = 0; t < 4; t++)
        for (i = 0; i < b->file_count; i++) {
            const sh_mb_file *f = &b->files[i];
            const char *want = t < 2 ? types[t] : "entityDef";
            char *name;
            int walked;
            if (f->absent || f->cls != SH_MB_CLASS_ADD || !uw_is(f, want)) continue;
            if (t == 2 && !sh_mb_generated_tile(f)) continue;
            if (t == 3 && sh_mb_generated_tile(f)) continue;
            if (!(name = uw_author_name(f))) { oom = 1; goto done; }
            walked = uw_reason_root(&base, name, r, &oom, &fail);
            free(name);
            if (!walked) goto done;
        }
    h_extra = hud_extra(b->extra);
    for (h = 0; h_extra && h < HUD_KINDS; h++) {
        const mpj *list = mpj_get(h_extra, hud_catalogs[h]);
        for (k = 0; list && list->type == MPJ_ARR && k < list->n; k++) {
            const char *id = hud_string(list->items[k], "id");
            char *name;
            int walked;
            if (!id) continue;
            if (!(name = sh_textf(SH_UNIT_ROOT_ASSET "%s/%s", hud_catalogs[h], id))) { oom = 1; goto done; }
            walked = uw_reason_root(&base, name, r, &oom, &fail);
            free(name);
            if (!walked) goto done;
        }
    }
    s_extra = sh_skin_extra(b->extra);
    if (s_extra) {
        const mpj *list = mpj_get(s_extra, "player_skins");
        for (k = 0; list && list->type == MPJ_ARR && k < list->n; k++) {
            const char *id = sh_skin_string(list->items[k], "id");
            char *name;
            int walked;
            if (!id) continue;
            if (!(name = sh_textf(SH_UNIT_ROOT_ASSET SH_SKIN_PATH "%s", id))) { oom = 1; goto done; }
            walked = uw_reason_root(&base, name, r, &oom, &fail);
            free(name);
            if (!walked) goto done;
        }
    }
    if (!sh_mb_editor_only(b) &&
        !uw_reason_root(&base, sh_mb_placeable(b) ? SH_UNIT_ROOT_SUPPORT : SH_UNIT_ROOT_MAP, r, &oom, &fail)) goto done;
    ok = 1;
done:
    mpj_free(h_extra);
    mpj_free(s_extra);
    uw_close(&base);
    if (ok) *out = r;
    else {
        sh_unit_reasons_free(r, b ? b->file_count : 0);
        if (why) *why = fail ? fail : sh_text(oom ? "out of memory" : "the mod's files could not be traced");
        else free(fail);
    }
    return ok;
}

void sh_unit_warm(const sh_mb_bundle *b, const char *folder)
{
    uw w;
    size_t i;
    if (!b || !folder || !sh_salt_valid(b->id, strlen(b->id))) return;
    if (uw_open(&w, b, folder, NULL, NULL)) {
        for (i = 0; i < b->file_count; i++) {
            const sh_mb_file *f = &b->files[i];
            unsigned long long size = 0, mtime = 0;
            (void)ug_edges_of(&w, i);
            /* a file that does not read is found again, and reported, by the unit that needs it */
            free(w.fail);
            w.fail = NULL;
            w.oom = 0;
            if (!f->stock && !f->absent && sh_mb_cache_time(b, i, &size, &mtime)) ug_time_note(&w, i, size, mtime);
        }
    }
    uw_close(&w);
}

static int uw_mkdirs(const wchar_t *path)
{
    wchar_t *p, *copy;
    if (CreateDirectoryW(path, NULL) || GetLastError() == ERROR_ALREADY_EXISTS) return 1;
    if (!(copy = _wcsdup(path))) return 0;
    p = wcsrchr(copy, L'\\');
    if (p && p > copy) {
        *p = 0;
        if (!uw_mkdirs(copy)) { free(copy); return 0; }
    }
    free(copy);
    return CreateDirectoryW(path, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
}

static int uw_write(const char *path, const void *data, size_t len)
{
    wchar_t *w = sh_mb_wpath(path), *slash;
    HANDLE h;
    DWORD put = 0;
    int ok;
    if (!w) return 0;
    if ((slash = wcsrchr(w, L'\\')) != NULL) { *slash = 0; uw_mkdirs(w); *slash = L'\\'; }
    h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return 0;
    ok = len <= 0xFFFFFFFFu && WriteFile(h, data, (DWORD)len, &put, NULL) && put == (DWORD)len;
    CloseHandle(h);
    return ok;
}

int sh_unit_store(const sh_unit *u, const char *content_root, char **why)
{
    char *path, have[SH_MB_HASH_HEX + 1];
    unsigned long long size = 0;
    int ok;
    if (why) *why = NULL;
    if (!u || !u->manifest || !content_root) { if (why) *why = sh_text("no unit"); return 0; }
    if (!(path = sh_textf("%s\\units\\%s.json", content_root, u->hash))) { if (why) *why = sh_text("out of memory"); return 0; }
    ok = (sh_mb_sha256_file(path, &size, have) && !strcmp(have, u->hash)) || uw_write(path, u->manifest, u->manifest_len);
    if (!ok && why) *why = sh_textf("%s could not be written", path);
    free(path);
    return ok;
}

#ifndef FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE
#define FILE_DISPOSITION_FLAG_DELETE                   0x00000001
#define FILE_DISPOSITION_FLAG_POSIX_SEMANTICS          0x00000002
#define FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE 0x00000010
#endif
typedef struct uw_disposition_ex { DWORD Flags; } uw_disposition_ex;
#define UW_FILE_DISPOSITION_INFO_EX ((FILE_INFO_BY_HANDLE_CLASS)21)

/* Unlink one file without stripping FILE_ATTRIBUTE_READONLY from shared hardlinked cache inodes. */
static void uw_delete_file(const wchar_t *path)
{
    HANDLE h = CreateFileW(path, DELETE | FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    DWORD links = 1;
    if (h != INVALID_HANDLE_VALUE) {
        BY_HANDLE_FILE_INFORMATION fi;
        uw_disposition_ex d;
        BOOL done;
        if (GetFileInformationByHandle(h, &fi)) links = fi.nNumberOfLinks;
        d.Flags = FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS |
                  FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE;
        done = SetFileInformationByHandle(h, UW_FILE_DISPOSITION_INFO_EX, &d, sizeof d);
        if (!done) {
            d.Flags = FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE;
            done = SetFileInformationByHandle(h, UW_FILE_DISPOSITION_INFO_EX, &d, sizeof d);
        }
        CloseHandle(h);
        if (done) return;
    }
    if (links <= 1) SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
    if (!DeleteFileW(path) && links > 1) {
        /* Last-resort fallback on filesystems without FileDispositionInfoEx: avoid leaving stale files. */
        SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(path);
    }
}

/* 1 when `p` is a clean relative POSIX path without traversal, backslashes, drive prefixes, or control characters. */
static int uw_safe_rel_path(const char *p)
{
    const char *seg;
    if (!p || !p[0] || p[0] == '/') return 0;
    for (seg = p; *seg; ) {
        const char *slash = strchr(seg, '/');
        size_t slen = slash ? (size_t)(slash - seg) : strlen(seg);
        size_t i;
        if (!slen || (slen == 1 && seg[0] == '.') || (slen == 2 && seg[0] == '.' && seg[1] == '.')) return 0;
        for (i = 0; i < slen; i++) {
            unsigned char c = (unsigned char)seg[i];
            if (c < 0x20 || c == '\\' || c == ':') return 0;
        }
        if (!slash) break;
        seg = slash + 1;
        if (!*seg) return 0;
    }
    return 1;
}

static void uw_rmtree(const wchar_t *top)
{
    WIN32_FIND_DATAW fd;
    wchar_t *pattern = sh_wtextf(L"%s\\*", top);
    HANDLE h = pattern ? FindFirstFileW(pattern, &fd) : INVALID_HANDLE_VALUE;
    free(pattern);
    while (h != INVALID_HANDLE_VALUE) {
        if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) {
            wchar_t *child = sh_wtextf(L"%s\\%s", top, fd.cFileName);
            if (child) {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                    uw_rmtree(child);
                else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                    RemoveDirectoryW(child);
                else
                    uw_delete_file(child);
                free(child);
            }
        }
        if (!FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
    }
    RemoveDirectoryW(top);
}

/* Merge `from` (a unit's mod share) into `into`: objects by key, recursively; arrays as a union of entries; a scalar
 * keeps the first unit's value (one build: the shares agree). */
static void uw_merge(mpj *into, const mpj *from, int *oom)
{
    int i, k;
    for (i = 0; i < from->n; i++) {
        mpj *have = mpj_get(into, from->keys[i]);
        const mpj *v = from->items[i];
        if (!have) { if (!mpj_set(into, from->keys[i], mpj_clone(v))) *oom = 1; continue; }
        if (have->type == MPJ_OBJ && v->type == MPJ_OBJ) uw_merge(have, v, oom);
        else if (have->type == MPJ_ARR && v->type == MPJ_ARR)
            for (k = 0; k < v->n; k++) {
                int j, dup = 0;
                for (j = 0; j < have->n && !dup; j++) {
                    char *a = mpj_dump(have->items[j], NULL), *c = mpj_dump(v->items[k], NULL);
                    dup = a && c && !strcmp(a, c);
                    free(a);
                    free(c);
                }
                if (!dup && !mpj_push(have, mpj_clone(v->items[k]))) *oom = 1;
            }
    }
}

int sh_unit_compose(const char *const *manifests, const size_t *lens, size_t count, sh_unit_source_fn source,
                    void *source_context, const char *salt, const char *name, const sh_mb_resolver *resolver,
                    const char *dest, sh_mb_bundle *out, char **why)
{
    return sh_unit_compose_ex(manifests, lens, count, source, source_context, NULL, 0, 0, salt, name, resolver, dest, out,
                              why);
}

typedef struct uw_expected_file {
    char *path, sha[SH_MB_HASH_HEX + 1];
} uw_expected_file;

static int uw_built_path(const void *path, const void *file)
{
    return _stricmp((const char *)path, ((const sh_mb_file *)file)->path);
}

/* The build hashes every admitted file. Verify that digest, or read the staged file if the builder omitted it. */
static int uw_verified_file(const sh_mb_bundle *built, const char *dir, const uw_expected_file *expected)
{
    const sh_mb_file *file = built->file_count ? bsearch(expected->path, built->files, built->file_count,
                                                          sizeof *built->files, uw_built_path) : NULL;
    if (file && file->blob[0] && !file->absent) return !strcmp(file->blob, expected->sha);
    char *path = sh_textf("%s\\%s", dir, expected->path);
    unsigned long long size = 0;
    char sha[SH_MB_HASH_HEX + 1];
    int ok = path && sh_mb_sha256_file(path, &size, sha) && !strcmp(sha, expected->sha);
    free(path);
    return ok;
}

/* Mark a carried file read-only: a release folder is never written, and its hard links share the cache's bytes. */
static void uw_read_only(const char *dest, const char *path)
{
    char *to = sh_textf("%s\\%s", dest, path);
    wchar_t *wt;
    if (!to) return;
    for (char *c = to; *c; c++) if (*c == '/') *c = '\\';
    if ((wt = sh_mb_wpath(to)) != NULL) SetFileAttributesW(wt, FILE_ATTRIBUTE_READONLY);
    free(wt);
    free(to);
}

static int uw_compose(const char *const *manifests, const size_t *lens, size_t count, sh_unit_source_fn source,
                      void *source_context, const sh_unit_extra *extras, size_t extra_count, int link,
                      const char *salt, const char *name, const sh_mb_resolver *resolver, const char *dest,
                      int release, sh_mb_bundle *out, char **why);

int sh_unit_compose_ex(const char *const *manifests, const size_t *lens, size_t count, sh_unit_source_fn source,
                       void *source_context, const sh_unit_extra *extras, size_t extra_count, int link,
                       const char *salt, const char *name, const sh_mb_resolver *resolver, const char *dest,
                       sh_mb_bundle *out, char **why)
{
    return uw_compose(manifests, lens, count, source, source_context, extras, extra_count, link, salt, name, resolver,
                      dest, 0, out, why);
}

char *sh_unit_object_root(const sh_mb_bundle *b, const char *name)
{
    uw w;
    long i;
    int kind = 0;
    if (!b || !name || !sh_salt_valid(b->id, strlen(b->id))) return NULL;
    memset(&w, 0, sizeof w);
    w.b = b;
    w.salt = b->id;
    w.sl = strlen(b->id);
    w.spell = b->spelled[0] ? b->spelled : b->id;
    for (int h = 0; h < HUD_KINDS; h++) {
        const char *key = hud_id(b->id, name, h, 1);
        if (!key) continue;
        mpj *extra = hud_extra(b->extra);
        char *root = hud_row(extra, h, key) ? sh_textf(SH_UNIT_ROOT_ASSET "%s/%s", hud_catalogs[h], key) : NULL;
        mpj_free(extra);
        if (root) return root;
    }
    const char *id = uw_skin_id(&w, name);
    if (id) {
        mpj *extra = sh_skin_extra(b->extra);
        char *root = sh_skin_row(extra, id) ? sh_textf(SH_UNIT_ROOT_ASSET SH_SKIN_PATH "%s", id) : NULL;
        mpj_free(extra);
        if (root) return root;
    }
    i = uw_object_file(&w, name, &kind);
    return i >= 0 ? uw_author_name(&b->files[i]) : NULL;
}

void sh_unit_aliases_free(sh_unit_extra *a, size_t n)
{
    size_t i;
    for (i = 0; a && i < n; i++) { free((char *)a[i].path); free((char *)a[i].text); }
    free(a);
}

int sh_unit_rename_aliases(const char *manifest, size_t len, sh_unit_extra **out, size_t *count)
{
    mpj *m = manifest ? mpj_parse(manifest, len) : NULL;
    const mpj *mod = m ? mpj_get(m, "mod") : NULL, *ren = mod ? mpj_get(mod, "renamed") : NULL,
              *root = m ? mpj_get(m, "root") : NULL, *salt = root ? mpj_get(root, "name") : NULL,
              *files = m ? mpj_get(m, "files") : NULL;
    sh_unit_extra *a = NULL;
    size_t n = 0;
    int k, ok = 1;
    *out = NULL;
    *count = 0;
    if (!m) return 0;
    if (!ren || ren->type != MPJ_OBJ || !salt || salt->type != MPJ_STR || !sh_salt_valid(salt->text, strlen(salt->text)) ||
        !files || files->type != MPJ_ARR) { mpj_free(m); return 1; }
    for (k = 0; ok && k < ren->n; k++) {
        static const struct { const char *folder; const char *engine; } kinds[] = {
            { "entities/", "mods/%s/%s" }, { "map-modules/", "maps/modules/mods/%s/%s" } };
        const mpj *to = ren->items[k];
        const char *from = ren->keys[k];
        char *path = NULL, *target = NULL;
        size_t t;
        int j, have_new = 0, have_old = 0;
        if (!to || to->type != MPJ_STR || strchr(from, '\\') || strchr(to->text, '\\') || strstr(from, "..") ||
            strstr(to->text, "..")) continue;
        /* Only what a map places by name: an entityDef or a module. A Toybox row is the palette's, a rule the map's. */
        for (t = 0; t < sizeof kinds / sizeof kinds[0]; t++)
            if (!strncmp(from, kinds[t].folder, strlen(kinds[t].folder)) && !strncmp(to->text, kinds[t].folder, strlen(kinds[t].folder)))
                break;
        if (t == sizeof kinds / sizeof kinds[0]) continue;
        /* Reject empty suffixes, map-modules/palettes/, and characters a mod path may not carry. */
        {
            const char *suffix = from + strlen(kinds[t].folder), *p;
            int bad = !suffix[0] || (t == 1 && !strncmp(from, "map-modules/palettes/", 21));
            for (p = suffix; !bad && *p; p++) {
                unsigned char c = (unsigned char)*p;
                if (c == '/') {
                    if (p == suffix || p[-1] == '/' || p[-1] == '.' || p[-1] == ' ' || !p[1] || p[1] == ' ') bad = 1;
                } else if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                             strchr("._$+@~() -", (int)c))) {
                    bad = 1;
                }
            }
            if (!bad && (suffix[0] == ' ' || p[-1] == '.' || p[-1] == ' ')) bad = 1;
            if (bad) continue;
        }
        for (j = 0; j < files->n; j++) {
            const mpj *fp = mpj_get(files->items[j], "path");
            size_t fl;
            if (!fp || fp->type != MPJ_STR || (fl = strlen(fp->text)) < 6 || _stricmp(fp->text + fl - 5, ".decl")) continue;
            if (fl - 5 == strlen(to->text) && !_strnicmp(fp->text, to->text, fl - 5)) have_new = 1;
            if (fl - 5 == strlen(from) && !_strnicmp(fp->text, from, fl - 5)) have_old = 1;
        }
        if (!have_new || have_old) continue;
        path = sh_textf("%s.decl", from);
        target = sh_textf(kinds[t].engine, salt->text, to->text + strlen(kinds[t].folder));
        if (path && target) {
            sh_unit_extra *grown = (sh_unit_extra *)realloc(a, (n + 1) * sizeof *a);
            char *text = sh_textf("{\n\tinherit = \"%s\";\n}\n", target);
            if (!grown || !text) { free(text); ok = 0; }
            else {
                a = grown;
                a[n].path = path;
                a[n].text = text;
                a[n].len = strlen(text);
                n++;
                path = NULL;
            }
        } else ok = 0;
        free(path);
        free(target);
    }
    mpj_free(m);
    if (!ok) { sh_unit_aliases_free(a, n); return 0; }
    *out = a;
    *count = n;
    return 1;
}

int sh_unit_materialize_release(const char *manifest, size_t len, sh_unit_source_fn source, void *source_context,
                                const sh_mb_resolver *resolver, const char *dest, sh_mb_bundle *out, char **why)
{
    sh_unit_extra *aliases = NULL;
    size_t naliases = 0;
    mpj *m = manifest ? mpj_parse(manifest, len) : NULL;
    const mpj *root = m ? mpj_get(m, "root") : NULL, *kind = root ? mpj_get(root, "kind") : NULL,
              *name = root ? mpj_get(root, "name") : NULL;
    char salt[SH_SALT_LEN + 1];
    int ok;
    if (why) *why = NULL;
    if (out) memset(out, 0, sizeof *out);
    if (!kind || kind->type != MPJ_STR || strcmp(kind->text, "release") || !name || name->type != MPJ_STR ||
        !sh_salt_valid(name->text, strlen(name->text))) {
        mpj_free(m);
        if (why) *why = sh_text("it is not a release of a mod");
        return 0;
    }
    strcpy_s(salt, sizeof salt, name->text);
    mpj_free(m);
    /* An author's renamed objects: the old names a map placed serve the new objects. */
    if (!sh_unit_rename_aliases(manifest, len, &aliases, &naliases)) {
        if (why) *why = sh_text("out of memory");
        return 0;
    }
    ok = uw_compose(&manifest, &len, 1, source, source_context, aliases, naliases, 1, salt, NULL, resolver, dest, 1,
                    out, why);
    sh_unit_aliases_free(aliases, naliases);
    return ok;
}

typedef struct uw_staged_entry {
    uint64_t h;
    char *path;
    char sha[SH_MB_HASH_HEX + 1];
} uw_staged_entry;

typedef struct uw_staged_map {
    uw_staged_entry *slots;
    size_t cap, count;
} uw_staged_map;

static uint64_t uw_hash_rel_ci(const char *s)
{
    uint64_t h = 14695981039346656037ull;
    for (; *s; s++) {
        unsigned char c = (unsigned char)uw_lower((unsigned char)*s);
        if (c == '\\') c = '/';
        h ^= c;
        h *= 1099511628211ull;
    }
    return h ? h : 1;
}

static const uw_staged_entry *uw_staged_find(const uw_staged_map *m, const char *path)
{
    uint64_t h;
    size_t mask, idx;
    if (!m->cap) return NULL;
    h = uw_hash_rel_ci(path);
    mask = m->cap - 1;
    for (idx = (size_t)(h & mask);; idx = (idx + 1) & mask) {
        if (!m->slots[idx].h) return NULL;
        if (m->slots[idx].h == h && uw_same_rel(m->slots[idx].path, path)) return &m->slots[idx];
    }
}

static int uw_staged_put(uw_staged_map *m, const char *path, const char *sha)
{
    uint64_t h;
    size_t mask, idx;
    char *copy;
    if ((m->count + 1) * 2 > m->cap) {
        size_t ncap = m->cap ? m->cap * 2 : 256, i;
        uw_staged_entry *ns = (uw_staged_entry *)calloc(ncap, sizeof *ns);
        if (!ns) return 0;
        for (i = 0; i < m->cap; i++) {
            size_t nidx;
            if (!m->slots[i].h) continue;
            for (nidx = (size_t)(m->slots[i].h & (ncap - 1)); ns[nidx].h; nidx = (nidx + 1) & (ncap - 1)) {}
            ns[nidx] = m->slots[i];
        }
        free(m->slots);
        m->slots = ns;
        m->cap = ncap;
    }
    if (!(copy = sh_text(path))) return 0;
    h = uw_hash_rel_ci(path);
    mask = m->cap - 1;
    for (idx = (size_t)(h & mask); m->slots[idx].h; idx = (idx + 1) & mask) {
        if (m->slots[idx].h == h && uw_same_rel(m->slots[idx].path, path)) {
            free(copy);
            return 1;
        }
    }
    m->slots[idx].h = h;
    m->slots[idx].path = copy;
    if (sha && sha[0]) strcpy_s(m->slots[idx].sha, sizeof m->slots[idx].sha, sha);
    else m->slots[idx].sha[0] = 0;
    m->count++;
    return 1;
}

static void uw_staged_free(uw_staged_map *m)
{
    size_t i;
    for (i = 0; i < m->cap; i++) free(m->slots[i].path);
    free(m->slots);
    memset(m, 0, sizeof *m);
}

/* Zero-republish recovery for legacy unit manifests lacking mod.hands_subwebs: ensure every carried hands_subweb
 * fragment staged across the composed units is listed in share.hands_subwebs (sorted deterministically by path). */
static int uw_recover_hands_subwebs(mpj *share, const char *salt, const uw_expected_file *expected, size_t nexpected)
{
    const char **found = NULL;
    size_t nfound = 0, i;
    mpj *hs;
    if (!share || !nexpected) return 1;
    for (i = 0; i < nexpected; i++) {
        char *req = NULL;
        int is_hs = 0;
        if (expected[i].path && sh_ma_request(salt, expected[i].path, &req, NULL) && req) {
            size_t rl = strlen(req);
            is_hs = !strncmp(req, "mods/", 5) && strstr(req, "/hands_subweb/") != NULL &&
                    rl > 5 && !strcmp(req + rl - 5, ".decl");
        }
        free(req);
        if (!is_hs) continue;
        if (!found && !(found = (const char **)calloc(nexpected, sizeof *found))) return 0;
        found[nfound++] = expected[i].path;
    }
    if (!nfound) return 1;
    qsort((void *)found, nfound, sizeof *found, uw_str_cmp);
    hs = mpj_get(share, "hands_subwebs");
    if (!hs || hs->type != MPJ_ARR) {
        mpj *arr = mpj_new(MPJ_ARR);
        if (!arr || !mpj_set(share, "hands_subwebs", arr)) { free((void *)found); return 0; }
        hs = arr;
    }
    for (i = 0; i < nfound; i++) {
        int k, have = 0;
        for (k = 0; k < hs->n && !have; k++) {
            const mpj *e = hs->items[k];
            size_t un = 0;
            char *raw = e && e->type == MPJ_STR ? ub_unescape(e->text, &un) : NULL;
            have = raw && uw_same_rel(raw, found[i]);
            free(raw);
        }
        if (!have && !mpj_push(hs, mpj_new_str(found[i]))) { free((void *)found); return 0; }
    }
    free((void *)found);
    return 1;
}

static int uw_compose(const char *const *manifests, const size_t *lens, size_t count, sh_unit_source_fn source,
                      void *source_context, const sh_unit_extra *extras, size_t extra_count, int link,
                      const char *salt, const char *name, const sh_mb_resolver *resolver, const char *dest,
                      int release, sh_mb_bundle *out, char **why)
{
    wchar_t *wdest = NULL;
    mpj *share = NULL, *doc = NULL;
    char *reason = NULL, *modjson = NULL, *one = NULL;
    sh_mb_resolver r;
    size_t u;
    int ok = 0, made = 0, oom = 0;
    uw_expected_file *expected = NULL;
    size_t nexpected = 0;
    uw_staged_map staged = {0};
    mpj *aliases=NULL;
    if (why) *why = NULL;
    if (out) memset(out, 0, sizeof *out);
    if ((count && (!manifests || !lens)) || (!count && !extra_count) || !source || !salt || !sh_salt_valid(salt, strlen(salt)) ||
        !dest || !out) {
        if (why) *why = sh_text("nothing to compose");
        return 0;
    }
    if (!(wdest = sh_mb_wpath(dest))) { if (why) *why = sh_text("out of memory"); return 0; }
    if (GetFileAttributesW(wdest) != INVALID_FILE_ATTRIBUTES || !uw_mkdirs(wdest)) {
        if (why) *why = sh_textf("its folder %s could not be made", dest);
        free(wdest);
        return 0;
    }
    made = 1;
    if(!(aliases=mpj_new(MPJ_ARR))){oom=1;goto done;}
    share = mpj_new(MPJ_OBJ);
    for (u = 0; u < count && !reason && !oom; u++) {
        char hash[SH_MB_HASH_HEX + 1];
        mpj *m = mpj_parse(manifests[u], lens[u]);
        const mpj *files = m ? mpj_get(m, "files") : NULL, *mod = m ? mpj_get(m, "mod") : NULL;
        int i;
        sh_mb_sha256_hex(manifests[u], lens[u], hash);
        if (!files || files->type != MPJ_ARR) { sh_text_set(&reason, "unit %.16s is not a unit manifest", hash); mpj_free(m); break; }
        if (files->n) {
            uw_expected_file *next = realloc(expected, (nexpected + (size_t)files->n) * sizeof *next);
            if (!next) { oom = 1; mpj_free(m); break; }
            expected = next;
        }
        if (mod && mod->type == MPJ_OBJ && share) uw_merge(share, mod, &oom);
        for (i = 0; i < files->n && !reason && !oom; i++) {
            const mpj *p = mpj_get(files->items[i], "path"), *sha = mpj_get(files->items[i], "sha256");
            const uw_staged_entry *prior;
            char *from, *to;
            wchar_t *wf, *wt, *slash;
            if (!p || p->type != MPJ_STR || !sha || sha->type != MPJ_STR || !uw_safe_rel_path(p->text)) {
                sh_text_set(&reason, "unit %.16s names a file at no valid path", hash);
                break;
            }
            if ((prior = uw_staged_find(&staged, p->text)) != NULL) {
                /* One file two units carry. With other bytes the first unit in object order keeps the path: one
                 * log line, no notice. */
                if (prior->sha[0] && strcmp(prior->sha, sha->text)) {
                    char *line = sh_textf("MODS: content: two objects of this mod carry %s with other bytes; the first "
                                          "object's file is kept", p->text);
                    backend_log(line ? line : "MODS: content: two objects of this mod carry one file with other bytes");
                    free(line);
                }
                continue;
            }
            to = sh_textf("%s\\%s", dest, p->text);
            if (!to) { oom = 1; break; }
            for (char *c = to; *c; c++) if (*c == '/') *c = '\\';
            if (!(from = source(source_context, p->text))) { sh_text_set(&reason, "%s is not here", p->text); free(to); break; }
            wf = sh_mb_wpath(from);
            wt = sh_mb_wpath(to);
            if ((slash = wt ? wcsrchr(wt, L'\\') : NULL) != NULL) { *slash = 0; uw_mkdirs(wt); *slash = L'\\'; }
            if (!wf || !wt) sh_text_set(&reason, "%s could not be copied", p->text);
            else if (!link || !CreateHardLinkW(wt, wf, NULL)) {
                if (!CopyFileW(wf, wt, TRUE)) sh_text_set(&reason, "%s could not be copied", p->text);
                else SetFileAttributesW(wt, FILE_ATTRIBUTE_NORMAL);
            }
            if (!reason) {
                if (strlen(sha->text) != SH_MB_HASH_HEX)
                    sh_text_set(&reason, "%s is not the unit's bytes", p->text);
                else if (!(expected[nexpected].path = sh_text(p->text))) oom = 1;
                else if (!uw_staged_put(&staged, p->text, sha->text)) {
                    free(expected[nexpected].path);
                    expected[nexpected].path = NULL;
                    oom = 1;
                } else {
                    strcpy_s(expected[nexpected].sha, sizeof expected[nexpected].sha, sha->text);
                    nexpected++;
                }
            }
            free(wf);
            free(wt);
            free(from);
            free(to);
        }
        /* DOOM's bytes where the mod's folder held them: read from the installed game, checked by their hash */
        files = m ? mpj_get(m, "game") : NULL;
        for (i = 0; files && files->type == MPJ_ARR && i < files->n && !reason && !oom; i++) {
            const mpj *at = mpj_get(files->items[i], "at"), *p = mpj_get(files->items[i], "path"),
                      *sha = mpj_get(files->items[i], "sha256");
            unsigned char *bytes = NULL;
            size_t blen = 0;
            char *to, *cause = NULL;
            if (!at) continue;  /* A derived game reference has no file in the author's folder. */
            if (at->type != MPJ_STR || !p || p->type != MPJ_STR || !sha || sha->type != MPJ_STR ||
                !uw_safe_rel_path(at->text)) {
                sh_text_set(&reason, "unit %.16s names a file at no valid path", hash);
                break;
            }
            if (uw_staged_find(&staged, at->text)) continue;
            if ((!strncmp(at->text,"map-modules/",12)||!strncmp(at->text,"native/maps/game/",17)||
                    !strncmp(at->text,"native/virtualtextures/maps/game/",33))&&
                (!strncmp(p->text,"maps/game/",10)||!strncmp(p->text,"generated/maps/game/",20)||
                    !strncmp(p->text,"virtualtextures/maps/game/",26))) {
                if (sha->len!=64 || !mpj_push(aliases,mpj_clone(files->items[i])) ||
                    !uw_staged_put(&staged,at->text,sha->text))oom=1;
                continue;
            }
            if (!(to = sh_textf("%s\\%s", dest, at->text))) { oom = 1; break; }
            for (char *c = to; *c; c++) if (*c == '/') *c = '\\';
            if (sh_mb_stock_read(p->text, sha->text, &bytes, &blen, at->text, &cause) != SH_MB_STOCK_OK)
                sh_text_set(&reason, "%s", cause ? cause : "the game's files cannot be read");
            else if (!uw_write(to, bytes, blen)) sh_text_set(&reason, "%s could not be written", at->text);
            else if (!uw_staged_put(&staged, at->text, sha->text)) oom = 1;
            if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
            free(cause);
            free(to);
        }
        mpj_free(m);
    }
    /* Files of no unit (stand-ins): written where no unit put a file. */
    for (u = 0; u < extra_count && !reason && !oom; u++) {
        char *to;
        wchar_t *wt, *slash;
        if (!uw_safe_rel_path(extras[u].path)) { sh_text_set(&reason, "a stand-in names no valid path"); break; }
        if (!uw_staged_find(&staged, extras[u].path)) {
            if (!(to = sh_textf("%s\\%s", dest, extras[u].path))) { oom = 1; break; }
            for (char *c = to; *c; c++) if (*c == '/') *c = '\\';
            if ((wt = sh_mb_wpath(to)) != NULL && (slash = wcsrchr(wt, L'\\')) != NULL) { *slash = 0; uw_mkdirs(wt); }
            free(wt);
            if (!uw_write(to, extras[u].text, extras[u].len)) sh_text_set(&reason, "%s could not be written", extras[u].path);
            else if (!uw_staged_put(&staged, extras[u].path, NULL)) oom = 1;
            free(to);
        }
    }
    if (reason || oom || !share) goto done;
    if (!release && !uw_recover_hands_subwebs(share, salt, expected, nexpected)) {
        oom = 1;
        goto done;
    }
    /* A release keeps the name its mod.json gave it; a composition is named by its caller. */
    if ((!release || !mpj_get(share, "name")) && !mpj_set(share, "name", mpj_new_str(name && name[0] ? name : salt))) {
        oom = 1;
        goto done;
    }
    doc = share;
    share = NULL;
    {
        ub o = { 0 };
        mpj *block = mpj_new(MPJ_OBJ);
        if (!block || !mpj_set(block, "format", mpj_new_int(2)) || !mpj_set(block, "salt", mpj_new_str(salt)) ||
            !mpj_set(doc, SH_MB_BLOCK_KEY, block)) { oom = 1; goto done; }
        ub_value(&o, doc);
        if (o.oom) { free(o.p); oom = 1; goto done; }
        modjson = o.p;
        {
            char *mj = sh_textf("%s\\mod.json", dest);
            int wrote = mj && uw_write(mj, modjson, o.n);
            free(mj);
            if (!wrote) { sh_text_set(&reason, "its mod.json could not be written"); goto done; }
        }
    }
    memset(&r, 0, sizeof r);
    if (resolver) { r.stock = resolver->stock; r.stock_context = resolver->stock_context; }
    /* Unit-materialized folders (both releases and map compositions) already carry their effective mod.json
     * (including folded editor/ and strings/ sections) and compiled decls/assets, so build with from_unit=1. */
    if (!sh_mb_build_module_composition(dest, salt, &r, out,aliases)) {
        sh_text_set(&reason, "it does not build on its own: %s", sh_mb_first_cause(out));
        goto done;
    }
    for (size_t i = 0; i < nexpected; i++) {
        if (!uw_verified_file(out, dest, &expected[i])) {
            sh_text_set(&reason, "%s is not the unit's bytes", expected[i].path);
            goto done;
        }
    }
    out->units_of = (char **)calloc(count ? count : 1, sizeof *out->units_of);
    if (!out->units_of) { oom = 1; goto done; }
    for (u = 0; u < count; u++) {
        char hash[SH_MB_HASH_HEX + 1];
        sh_mb_sha256_hex(manifests[u], lens[u], hash);
        if (!(out->units_of[out->units_of_count] = sh_text(hash))) { oom = 1; goto done; }
        out->units_of_count++;
    }
    if (!sh_mb_write(out, dest, &one)) { sh_text_set(&reason, "its build could not be saved: %s", one ? one : ""); goto done; }
    for (size_t i = 0; release && i < nexpected; i++) uw_read_only(dest, expected[i].path);
    ok = 1;
done:
    if (!ok) {
        if (!reason) reason = sh_text("out of memory");
        sh_mb_free(out);
        memset(out, 0, sizeof *out);
        if (made) uw_rmtree(wdest);
    }
    if (why) *why = reason;
    else free(reason);
    mpj_free(share);
    mpj_free(doc);
    free(modjson);
    free(one);
    free(wdest);
    for (size_t i = 0; i < nexpected; i++) free(expected[i].path);
    free(expected);
    mpj_free(aliases);
    uw_staged_free(&staged);
    return ok;
}

int sh_unit_unowned_scripts(const sh_mb_bundle *b, const char *folder, void (*fn)(void *context, const char *path),
                            void *context)
{
    uw w;
    size_t i;
    int n = 0;
    if (!b || !folder || !fn || !sh_salt_valid(b->id, strlen(b->id))) return -1;
    if (!uw_open(&w, b, folder, NULL, NULL)) { uw_close(&w); return -1; }
    for (i = 0; i < w.nscripts; i++) {
        const sh_mb_file *f = &b->files[w.scripts[i].file];
        if (w.scripts[i].ndefs || uw_hud_entry(&w, w.scripts[i].file)) continue;
        fn(context, f->path);
        n++;
    }
    uw_close(&w);
    return n;
}

static void uw_log_unowned(void *context, const char *path)
{
    const sh_mb_bundle *b = (const sh_mb_bundle *)context;
    char *says = sh_textf(sh_mb_placeable(b) ? "%s runs when the map uses an object or asset from this mod."
                                            : "%s runs when you choose Apply to map.", path);
    char *line = says ? sh_textf("MODS: build: %s: %s", b->name && b->name[0] ? b->name : b->id, says) : NULL;
    backend_log(line ? line : "MODS: build: shared script");
    free(line);
    free(says);
}

void sh_unit_built(const sh_mb_bundle *b, const char *folder)
{
    size_t i;
    sh_unit_warm(b, folder);
    if (!b || !folder) return;
    /* the build's report, said once: what travels with what a map places and what a mapper turns on */
    for (i = 0; i < b->note_count; i++) {
        if (strncmp(b->notes[i], "Travels with", 12) && strncmp(b->notes[i], "Apply to map", 12) && strncmp(b->notes[i], "Use in this map", 15)) continue;
        {
            char *line = sh_textf("MODS: build: %s: %s", b->name && b->name[0] ? b->name : b->id, b->notes[i]);
            if (line) backend_log(line);
            free(line);
        }
    }
    (void)sh_unit_unowned_scripts(b, folder, uw_log_unowned, (void *)b);
}

/* One root's walk OR'd into `into` (a root the mod no longer has adds nothing). 0 with *fail or *oom. */
static int uw_union_root(uw *base, const char *name, unsigned char *into, char **fail, int *oom)
{
    const sh_mb_bundle *b = base->b;
    uw w;
    sh_unit u;
    size_t i;
    int absent = 0, walked;
    memset(&u, 0, sizeof u);
    walked = uw_open(&w, b, base->folder, NULL, base) && uw_seed(&w, name, &u, &absent);
    if (walked) uw_drain(&w);
    free(u.root);
    if (w.oom || (w.fail && !absent)) {
        *fail = w.fail;
        w.fail = NULL;
        *oom = !*fail;
        uw_close(&w);
        return 0;
    }
    for (i = 0; walked && i < b->file_count; i++) into[i] |= w.keep[i];
    uw_close(&w);
    return 1;
}

int sh_unit_rules_off(const sh_mb_bundle *b, const char *folder, int uses_map, unsigned char **off, char **why)
{
    uw base;
    unsigned char *out = NULL;
    const unsigned char *claimed;
    char *fail = NULL;
    size_t i;
    int ok = 0, oom = 0;
    if (why) *why = NULL;
    if (off) *off = NULL;
    if (!b || !folder || !off || !sh_salt_valid(b->id, strlen(b->id))) {
        if (why) *why = sh_text("no mod was given");
        return 0;
    }
    out = (unsigned char *)calloc(b->file_count + 1, 1);
    if (!out) { if (why) *why = sh_text("out of memory"); return 0; }
    if (uses_map || sh_mb_placeable(b) || sh_mb_editor_only(b)) { *off = out; return 1; }
    if (!uw_open(&base, b, folder, NULL, NULL)) { fail = base.fail; base.fail = NULL; oom = !fail; goto done; }
    if (!(claimed = uw_claimed(&base))) { fail = base.fail; base.fail = NULL; oom = !fail; goto done; }
    if (!uw_union_root(&base, SH_UNIT_ROOT_MAP, out, &fail, &oom)) goto done;
    for (i = 0; i < b->file_count; i++) if (claimed[i]) out[i] = 0;
    ok = 1;
done:
    uw_close(&base);
    if (ok) *off = out;
    else {
        free(out);
        if (why) *why = fail ? fail : sh_text(oom ? "out of memory" : "the mod's files could not be traced");
        else free(fail);
    }
    return ok;
}
