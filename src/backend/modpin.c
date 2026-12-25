/* modpin.c -- pinning a map's local rows to units (modpin.h). */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modpin.h"
#include "modmanifest.h"
#include "modunit.h"
#include "modbundle.h"
#include "modcache.h"
#include "mp_json.h"
#include "player_hud_def.h"
#include "player_skin_def.h"
#include "modprog.h"
#include "modstock.h"
#include "backend_log.h"
#include "../common/text.h"

#ifndef SH_MODPIN_PURE
#include "modserve.h"
#include "modlibrary.h"
#endif

static sh_modpin_folder_fn g_folder;
static void *g_folder_ctx;
static sh_modpin_read_fn g_read;
static void *g_read_ctx;
static sh_unit_game_fn g_game = sh_modpin_game_installed;
static void *g_game_ctx;

/* The units already computed, by build and the name asked (a placed name or a root): a publish computes them before
 * its save (modpublish.c) and the save pins from here at once. Process-wide, under its lock; an entry stays valid
 * while its build does (a build is named by its hash). */
typedef struct mpn_memo {
    char build[SH_MB_HASH_HEX + 1], unit[SH_MB_HASH_HEX + 1];
    char *name, *root, *banks; /* consecutive NUL-terminated author paths followed by an empty string */
    int empty;                 /* sh_unit.empty */
    int prepared;              /* support root: all editor bank hints for this build are cached */
} mpn_memo;
static mpn_memo *g_memo;
static size_t g_nmemo, g_cmemo;
static SRWLOCK g_memo_lock = SRWLOCK_INIT;

static mpn_memo *mpn_find(const char *build, const char *name)
{
    size_t i;
    for (i = 0; i < g_nmemo; ++i)
        if (!strcmp(g_memo[i].build, build) && !_stricmp(g_memo[i].name, name)) return &g_memo[i];
    return NULL;
}

static int mpn_memo_find(const char *build, const char *name, char unit[SH_MB_HASH_HEX + 1], char **root, int *empty)
{
    mpn_memo *m;
    int hit = 0;
    AcquireSRWLockShared(&g_memo_lock);
    m = mpn_find(build, name);
    if (m && m->unit[0]) {
        strcpy_s(unit, SH_MB_HASH_HEX + 1, m->unit);
        *root = sh_text(m->root);
        if (empty) *empty = m->empty;
        hit = *root != NULL;
    }
    ReleaseSRWLockShared(&g_memo_lock);
    return hit;
}

static char *mpn_bank_paths(const sh_mb_bundle *b, const sh_unit *u)
{
    size_t used = 0, i;
    char *paths = (char *)calloc(1, 1);
    for (i = 0; paths && i < b->file_count; ++i) {
        const sh_mb_file *f = &b->files[i];
        if (u->keep[i] && !f->stock && !f->absent && sh_mb_bank_stem(f->request, NULL, 0)) {
            size_t n = strlen(f->path) + 1;
            char *more = (char *)realloc(paths, used + n + 1);
            if (!more) { free(paths); return NULL; }
            paths = more;
            memcpy(paths + used, f->path, n);
            used += n;
            paths[used] = 0;
        }
    }
    return paths;
}

static void mpn_memo_put(const sh_mb_bundle *b, const char *name, const sh_unit *u)
{
    mpn_memo m = {0};
    m.name = sh_text(name);
    m.root = sh_text(u->root);
    m.banks = mpn_bank_paths(b, u);
    m.empty = u->empty;
    if (!m.name || !m.root || !m.banks) goto done;
    strcpy_s(m.build, sizeof m.build, b->hash);
    strcpy_s(m.unit, sizeof m.unit, u->hash);
    AcquireSRWLockExclusive(&g_memo_lock);
    mpn_memo *old = mpn_find(b->hash, name);
    /* A bank-only trace never authorizes a pin. A later proof can upgrade it. */
    if (old && !old->unit[0] && m.unit[0]) {
        strcpy_s(old->unit, sizeof old->unit, m.unit);
        old->empty = m.empty;
    }
    if (!old) {
        if (g_nmemo == g_cmemo) {
            size_t c = g_cmemo ? g_cmemo * 2 : 64;
            mpn_memo *g = (mpn_memo *)realloc(g_memo, c * sizeof *g);
            if (g) { g_memo = g; g_cmemo = c; }
        }
        if (g_nmemo < g_cmemo) {
            g_memo[g_nmemo++] = m;
            memset(&m, 0, sizeof m);
        }
    }
    ReleaseSRWLockExclusive(&g_memo_lock);
done:
    free(m.name); free(m.root); free(m.banks);
}

static int mpn_compute(const sh_mb_bundle *b, const char *folder, const char *name, sh_unit *u, char **why)
{
    sh_unit_env env;
    int ok;
    env.game = g_game; env.game_context = g_game_ctx;
    ok = sh_unit_of(b, folder, name, &env, u, why);
    if (ok) mpn_memo_put(b, name, u);
    return ok;
}

/* The unit of `name`: from the memo, else walked (sh_unit_of) and remembered. A hit carries the manifest from the
 * content cache and no `keep`. */
static int mpn_unit_of(const sh_mb_bundle *b, const char *folder, const char *name, sh_unit *u,
                       const char *content_root, char **why)
{
    char unit[SH_MB_HASH_HEX + 1], *root = NULL;
    memset(u, 0, sizeof *u);
    if (mpn_memo_find(b->hash, name, unit, &root, &u->empty)) {
        size_t len = 0;
        char *manifest = NULL;
        if (content_root) {
            char *path = sh_textf("%s\\units\\%s.json", content_root, unit);
            manifest = path ? (char *)sh_mb_read_file(path, 1u << 30, &len) : NULL;
            free(path);
        } else manifest = sh_cache_manifest(unit, &len);
        if (manifest) {
            strcpy_s(u->hash, sizeof u->hash, unit);
            u->root = root;
            if (root && !_strnicmp(root, "map-modules/", 12)) u->kind = SH_UNIT_MODULE;
            u->manifest = manifest;
            u->manifest_len = len;
            return 1;
        }
        free(root);
    }
    return mpn_compute(b, folder, name, u, why);
}

void sh_modpin_set_folder(sh_modpin_folder_fn fn, void *context) { g_folder = fn; g_folder_ctx = context; }
void sh_modpin_set_read(sh_modpin_read_fn fn, void *context) { g_read = fn; g_read_ctx = context; }
void sh_modpin_set_game(sh_unit_game_fn fn, void *context)
{
    g_game = fn ? fn : sh_modpin_game_installed;
    g_game_ctx = fn ? context : NULL;
}

static void mpn_logf(const char *fmt, ...)
{
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(line, sizeof line, _TRUNCATE, fmt, ap);
    va_end(ap);
    backend_log(line);
}

int sh_modpin_game_installed(void *context, const char *request, char sha256[SH_MB_HASH_HEX + 1], char *source,
                             size_t cap)
{
    unsigned long long size = 0;
    int got;
    (void)context;
    if (sh_modprog_owns(request)) {
        unsigned char *bytes = NULL;
        size_t len = 0;
        if (sh_modprog_read(request, &bytes, &len) != SH_MB_STOCK_OK || !bytes) return -1;
        sh_mb_sha256_hex(bytes, len, sha256);
        HeapFree(GetProcessHeap(), 0, bytes);
        strcpy_s(source, cap, SH_MODPROG_CONTAINER);
        return 1;
    }
    got = sh_modstock_exists(request);
    if (got != 1) return got;
    if (sh_modstock_identify(request, sha256, &size) != SH_MB_STOCK_OK) return -1;
    if (sh_modstock_container(request, sha256, source, cap) != SH_MB_STOCK_OK) strcpy_s(source, cap, "loose");
    return 1;
}

#ifndef SH_MODPIN_PURE
/* The default folder: the build the serving index names for the row, below the mods root. */
static char *mpn_folder_served(void *context, const sh_modmanifest_row *row)
{
    sh_modserve_bundle_ref ref;
    const char *root = sh_ms_root();
    char *out = NULL;
    (void)context;
    memset(&ref, 0, sizeof ref);
    if (sh_modserve_row_build(row, &ref) && ref.folder && ref.folder[0] && !(ref.place && ref.place[0]))
        out = sh_modserve_ref_dir(&ref, root);
    sh_modserve_bundle_ref_free(&ref);
    return out;
}

static char *mpn_read_served(void *context, const char *request, size_t *len)
{
    unsigned char *bytes = NULL;
    size_t n = 0;
    char *out;
    (void)context;
    if (sh_modserve_open(request, &bytes, &n) != 1 || !bytes) return NULL;
    out = (char *)malloc(n + 1);
    if (out) { memcpy(out, bytes, n); out[n] = 0; if (len) *len = n; }
    HeapFree(GetProcessHeap(), 0, bytes);
    return out;
}
#endif

static char *mpn_folder(const sh_modmanifest_row *row)
{
    if (g_folder) return g_folder(g_folder_ctx, row);
#ifndef SH_MODPIN_PURE
    return mpn_folder_served(NULL, row);
#else
    return NULL;
#endif
}

static int mpn_visit_banks(const char *build, const char *name, sh_modpin_bank_fn visit, void *context)
{
    const mpn_memo *m;
    int found;
    AcquireSRWLockShared(&g_memo_lock);
    __try {
        m = mpn_find(build, name);
        found = m != NULL;
        if (m && visit) for (const char *p = m->banks; *p; p += strlen(p) + 1) visit(context, p);
    } __finally { ReleaseSRWLockShared(&g_memo_lock); }
    return found;
}

void sh_modpin_preview_banks(const char *build, const char *root, sh_modpin_bank_fn visit, void *context)
{
    if (mpn_visit_banks(build, root, visit, context))
        mpn_visit_banks(build, SH_UNIT_ROOT_SUPPORT, visit, context);
}

/* What a row asks of its mod's build (modunit.h): each placed root, the mod's support unit, which every row of the
 * mod carries, and the map root for whole-map use. A borrowed list
 * (malloc'd array of the row's strings); *n its length. NULL when memory ran out. */
static const char **mpn_row_roots(const sh_modmanifest_row *row, size_t *n)
{
    const char **r = (const char **)calloc(row->name_count + 3, sizeof *r);
    size_t i, k = 0;
    *n = 0;
    if (!r) return NULL;
    for (i = 0; i < row->name_count; i++) r[k++] = row->names[i];
    if (row->name_count) r[k++] = SH_UNIT_ROOT_SUPPORT;
    if (row->uses_map) r[k++] = SH_UNIT_ROOT_MAP;
    *n = k;
    return r;
}

static int mpn_prepare_root(sh_unit_bank_reader *reader, const sh_mb_bundle *b, const char *name)
{
    sh_unit unit = {0};
    if (mpn_visit_banks(b->hash, name, NULL, NULL)) return 1;
    if (!sh_unit_bank_trace(reader, name, &unit, NULL)) return 0;
    mpn_memo_put(b, name, &unit);
    sh_unit_free(&unit);
    return mpn_visit_banks(b->hash, name, NULL, NULL);
}

/* A bank table can change many times without its build changing. Prepare
 * its placeable names once and leave unusual direct asset references to
 * the same on-demand trace. Never publish an incomplete trace as a hit. */
int sh_modpin_prepare_banks(const char *salt, const char *build)
{
    sh_modmanifest_row row = {0};
    sh_mb_bundle b = {0};
    sh_unit_bank_reader *reader = NULL;
    mpn_memo *support;
    char *folder;
    int ok;
    if (!salt || !build || strlen(salt) >= sizeof row.salt || strlen(build) != SH_MB_HASH_HEX) return 0;
    AcquireSRWLockShared(&g_memo_lock);
    support = mpn_find(build, SH_UNIT_ROOT_SUPPORT);
    ok = support && support->prepared;
    ReleaseSRWLockShared(&g_memo_lock);
    if (ok) return 1;
    strcpy_s(row.salt, sizeof row.salt, salt);
    strcpy_s(row.build, sizeof row.build, build);
    folder = mpn_folder(&row);
    if (!folder || !sh_mb_load_folder(folder, &b) || !b.validated || strcmp(b.hash, build) || _stricmp(b.id, salt) ||
        !(reader = sh_unit_bank_open(&b, folder))) goto done;
    ok = mpn_prepare_root(reader, &b, SH_UNIT_ROOT_SUPPORT);
    if (!sh_mb_placeable(&b)) ok &= mpn_prepare_root(reader, &b, SH_UNIT_ROOT_MAP);
    if (b.extra && (hud_has_catalog(b.extra) || strstr(b.extra, "\"player_skins\""))) {
        mpj *root = mpj_parse_decoded(b.extra, strlen(b.extra), 128);
        if (!root) ok = 0;
        for (int kind = 0; root && kind <= HUD_KINDS; ++kind) {
            const char *catalog = kind == HUD_KINDS ? "player_skins" : hud_catalogs[kind];
            const mpj *list = mpj_get(root, catalog);
            for (int k = 0; list && list->type == MPJ_ARR && k < list->n; ++k) {
                const char *id = sh_skin_string(list->items[k], "id");
                if (!id) continue;
                char *name = sh_textf("mods/%s/%s/%s", b.id, catalog, id);
                ok &= name && mpn_prepare_root(reader, &b, name);
                free(name);
            }
        }
        mpj_free(root);
    }
    for (size_t i = 0; i < b.file_count; ++i) {
        const sh_mb_file *f = &b.files[i];
        if (f->stock || f->absent || !f->ptype || !f->pname || !f->pname[0]) continue;
        int tile = !_stricmp(f->ptype, "snapEditorEntityDef");
        if (!tile && _stricmp(f->ptype, "snapModule") && _stricmp(f->ptype, "weapon") &&
            _stricmp(f->ptype, "snapAIEncounter")) continue;
        ok &= mpn_prepare_root(reader, &b, f->pname);
        /* An instance can name the entity instead of the Toybox row. */
        for (size_t k = 0; tile && k < f->need_count; ++k) {
            const sh_mb_need *need = &f->needs[k];
            if (!_stricmp(need->type, "entityDef") && !_strnicmp(need->name, "mods/", 5))
                ok &= mpn_prepare_root(reader, &b, need->name);
        }
    }
    if (ok) {
        AcquireSRWLockExclusive(&g_memo_lock);
        support = mpn_find(build, SH_UNIT_ROOT_SUPPORT);
        if (support) support->prepared = 1;
        ReleaseSRWLockExclusive(&g_memo_lock);
    }
done:
    sh_unit_bank_close(reader);
    free(folder);
    sh_mb_free(&b);
    return ok;
}

int sh_modpin_row_banks(const sh_modmanifest_row *row, const char *build, sh_modpin_bank_fn visit, void *context)
{
    sh_mb_bundle b = {0};
    sh_unit_bank_reader *reader = NULL;
    char *folder = NULL;
    const char **all;
    size_t nall = 0;
    int ok = 1;
    if (!row || !build || !visit) return 0;
    if (!(all = mpn_row_roots(row, &nall))) return 0;
    for (size_t i = 0; i < nall && ok; ++i) {
        const char *name = all[i];
        if (!name || !name[0]) { ok = 0; break; }
        if (mpn_visit_banks(build, name, visit, context)) continue;
        if (!folder) {
            folder = mpn_folder(row);
            if (!folder || !sh_mb_load_folder(folder, &b) || !b.validated || strcmp(b.hash, build) || _stricmp(b.id, row->salt)) {
                ok = 0;
                break;
            }
        }
        if (!reader) reader = sh_unit_bank_open(&b, folder);
        ok = reader && mpn_prepare_root(reader, &b, name) && mpn_visit_banks(build, name, visit, context);
    }
    sh_unit_bank_close(reader);
    free((void *)all);
    free(folder);
    sh_mb_free(&b);
    return ok;
}

/* The build a view was last asked of, kept loaded: every Play of a map asks its rows' views again. */
static sh_mb_bundle g_view_bundle;
static char *g_view_folder;
static SRWLOCK g_view_lock = SRWLOCK_INIT;

/* The view of the row's roots (support follows a placement). */
static int mpn_view_of(const sh_modmanifest_row *row, const char *folder, unsigned char **keep, char **why)
{
    size_t n = 0;
    const char **all = mpn_row_roots(row, &n);
    int ok;
    if (!all) { if (why) *why = sh_text("out of memory"); return 0; }
    ok = sh_unit_view(&g_view_bundle, folder, all, n, keep, why);
    free((void *)all);
    return ok;
}

void sh_modpin_view_free(char **off, size_t count)
{
    size_t i;
    for (i = 0; off && i < count; i++) free(off[i]);
    free(off);
}

int sh_modpin_row_rule_view(const sh_modmanifest_row *row, const char *build, char ***off, size_t *count, char **why)
{
    char *folder = NULL, **list = NULL;
    unsigned char *withdraw = NULL;
    size_t i, n = 0;
    int ok = 0;
    if (why) *why = NULL;
    if (off) *off = NULL;
    if (count) *count = 0;
    if (!row || !build || !off || !count) return 0;
    AcquireSRWLockExclusive(&g_view_lock);
    folder = mpn_folder(row);
    if (folder && (!g_view_folder || _stricmp(g_view_folder, folder) || strcmp(g_view_bundle.hash, build))) {
        sh_mb_free(&g_view_bundle);
        free(g_view_folder);
        g_view_folder = NULL;
        if (sh_mb_load_folder(folder, &g_view_bundle) && g_view_bundle.validated) g_view_folder = sh_text(folder);
        else sh_mb_free(&g_view_bundle);
    }
    if (!folder || !g_view_folder || strcmp(g_view_bundle.hash, build) || _stricmp(g_view_bundle.id, row->salt)) {
        if (why) *why = sh_text("no built folder of that build serves the row here");
    } else if (sh_unit_rules_off(&g_view_bundle, folder, row->uses_map, &withdraw, why)) {
        const sh_mb_bundle *b = &g_view_bundle;
        list = (char **)calloc(b->file_count + 1, sizeof *list);
        ok = list != NULL;
        for (i = 0; ok && i < b->file_count; i++) {
            if (!withdraw[i] || !b->files[i].request) continue;
            if (!(list[n] = sh_text(b->files[i].request))) ok = 0;
            else n++;
        }
        if (!ok) {
            sh_modpin_view_free(list, n);
            list = NULL;
            if (why) *why = sh_text("out of memory");
        }
    }
    ReleaseSRWLockExclusive(&g_view_lock);
    free(withdraw);
    free(folder);
    if (ok) { *off = list; *count = n; }
    return ok;
}

int sh_modpin_row_view(const sh_modmanifest_row *row, const char *build, char ***off, size_t *count, char **why)
{
    char *folder = NULL, **list = NULL;
    unsigned char *keep = NULL;
    size_t i, n = 0;
    int ok = 0;
    if (why) *why = NULL;
    if (off) *off = NULL;
    if (count) *count = 0;
    if (!row || !build || !off || !count) return 0;
    AcquireSRWLockExclusive(&g_view_lock);
    folder = mpn_folder(row);
    if (folder && (!g_view_folder || _stricmp(g_view_folder, folder) || strcmp(g_view_bundle.hash, build))) {
        sh_mb_free(&g_view_bundle);
        free(g_view_folder);
        g_view_folder = NULL;
        if (sh_mb_load_folder(folder, &g_view_bundle) && g_view_bundle.validated) g_view_folder = sh_text(folder);
        else sh_mb_free(&g_view_bundle);
    }
    if (!folder || !g_view_folder || strcmp(g_view_bundle.hash, build) || _stricmp(g_view_bundle.id, row->salt)) {
        if (why) *why = sh_text("no built folder of that build serves the row here");
    } else if (mpn_view_of(row, folder, &keep, why)) {
        const sh_mb_bundle *b = &g_view_bundle;
        list = (char **)calloc(b->file_count + 1, sizeof *list);
        ok = list != NULL;
        for (i = 0; ok && i < b->file_count; i++) {
            if (keep[i] || !b->files[i].request) continue;
            if (!(list[n] = sh_text(b->files[i].request))) ok = 0;
            else n++;
        }
        if (!ok) {
            sh_modpin_view_free(list, n);
            list = NULL;
            if (why) *why = sh_text("out of memory");
        }
    }
    ReleaseSRWLockExclusive(&g_view_lock);
    free(keep);
    free(folder);
    if (ok) { *off = list; *count = n; }
    return ok;
}

static char *mpn_read(void *context, const char *request, size_t *len)
{
    (void)context;
    if (g_read) return g_read(g_read_ctx, request, len);
#ifndef SH_MODPIN_PURE
    return mpn_read_served(NULL, request, len);
#else
    return NULL;
#endif
}

void sh_modpin_result_free(sh_modpin_result *r)
{
    size_t i;
    if (!r) return;
    for (i = 0; i < r->count; i++) free(r->rows[i].why);
    free(r->rows);
    memset(r, 0, sizeof *r);
}

/* Write a unit's manifest where the content goes. */
static int mpn_store(const sh_unit *u, const char *content_root)
{
    char *why = NULL;
    int ok;
    if (!content_root) return sh_cache_put_manifest(u->hash, u->manifest, u->manifest_len);
    ok = sh_unit_store(u, content_root, &why);
    if (!ok) mpn_logf("MODS: pin: the manifest of %s could not be written: %s", u->root, why ? why : "?");
    free(why);
    return ok;
}

typedef struct mpn_sha_slot {
    uint64_t h;
    char sha[SH_MB_HASH_HEX + 1];
} mpn_sha_slot;

static uint64_t mpn_hash_sha(const char *s)
{
    uint64_t h = 14695981039346656037ull;
    size_t i;
    for (i = 0; i < SH_MB_HASH_HEX; i++) {
        h ^= (unsigned char)s[i];
        h *= 1099511628211ull;
    }
    return h ? h : 1;
}

/* The bytes the units carry, each file once (by its SHA-256): what the row costs a player. */
static unsigned long long mpn_bytes(const sh_unit *units, size_t n)
{
    unsigned long long total = 0;
    mpn_sha_slot *slots = NULL;
    size_t nseen = 0, cap = 0, i;
    int k;
    for (i = 0; i < n; i++) {
        mpj *m = mpj_parse(units[i].manifest, units[i].manifest_len);
        const mpj *files = m ? mpj_get(m, "files") : NULL;
        for (k = 0; files && files->type == MPJ_ARR && k < files->n; k++) {
            const mpj *sha = mpj_get(files->items[k], "sha256"), *size = mpj_get(files->items[k], "size");
            uint64_t h;
            size_t idx;
            int dup = 0;
            if (!sha || sha->type != MPJ_STR || strlen(sha->text) != SH_MB_HASH_HEX) continue;
            if ((nseen + 1) * 2 > cap) {
                size_t ncap = cap ? cap * 2 : 512, j;
                mpn_sha_slot *ns = (mpn_sha_slot *)calloc(ncap, sizeof *ns);
                if (!ns) break;
                for (j = 0; j < cap; j++) {
                    size_t nidx;
                    if (!slots[j].h) continue;
                    for (nidx = (size_t)(slots[j].h & (ncap - 1)); ns[nidx].h; nidx = (nidx + 1) & (ncap - 1)) {}
                    ns[nidx] = slots[j];
                }
                free(slots);
                slots = ns;
                cap = ncap;
            }
            h = mpn_hash_sha(sha->text);
            for (idx = (size_t)(h & (cap - 1)); slots[idx].h; idx = (idx + 1) & (cap - 1)) {
                if (slots[idx].h == h && !memcmp(slots[idx].sha, sha->text, SH_MB_HASH_HEX)) {
                    dup = 1;
                    break;
                }
            }
            if (dup) continue;
            slots[idx].h = h;
            memcpy(slots[idx].sha, sha->text, SH_MB_HASH_HEX + 1);
            nseen++;
            total += (unsigned long long)mpj_int(size);
        }
        mpj_free(m);
    }
    free(slots);
    return total;
}

static void mpn_result(sh_modpin_row_result *out, const sh_modmanifest_row *row, int state, size_t units,
                       unsigned long long bytes, const char *why)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    strcpy_s(out->salt, sizeof out->salt, row->salt);
    out->state = state;
    out->units = units;
    out->bytes = bytes;
    out->why = why ? sh_text(why) : NULL;
}

static int mpn_row_has_unit_root(const sh_modmanifest_row *row, const char *root)
{
    size_t i;
    if (!row || !root) return 0;
    for (i = 0; i < row->unit_count; i++)
        if (row->roots[i] && !strcmp(row->roots[i], root)) return 1;
    return 0;
}


/* A pin can outlive the unit files on this machine. Prepare a replacement from one
 * installed build only if it proves every original root and all the bytes are here.
 * Editor reads and portable exports may use the replacement. Published reads keep
 * their snapshot. A failed attempt leaves the input row available for download. */
int sh_modpin_restore_installed(sh_modmanifest_row *row)
{
    sh_modmanifest_row local = {0};
    sh_mb_bundle b = {0};
    sh_unit_env env = {g_game, g_game_ctx};
    sh_unit *units = NULL;
    const char **hashes = NULL;
    char *folder = NULL, *why = NULL;
    size_t i, count;
    int restored = 0;
    if (!row || !row->pinned || row->unavailable || !row->unit_count ||
        !_stricmp(row->salt, SH_MODMANIFEST_STOCK_SALT) || !_stricmp(row->salt, SH_MODMANIFEST_PRODUCT)) return 0;
    count = row->unit_count;
    for (i = 0; i < count; ++i)
        if (sh_cache_unit_state(row->units[i], NULL, NULL, NULL) != 1) break;
    if (i == count) return 0;

    strcpy_s(local.salt, sizeof local.salt, row->salt);
    strcpy_s(local.build, sizeof local.build, SH_MODMANIFEST_LOCAL_BUILD);
    folder = mpn_folder(&local);
    if (!folder || !sh_mb_load_folder(folder, &b) || !b.validated || _stricmp(b.id, row->salt)) goto done;
    units = (sh_unit *)calloc(count, sizeof *units);
    hashes = (const char **)calloc(count, sizeof *hashes);
    if (!units || !hashes || !sh_unit_of_many(&b, folder, (const char *const *)row->roots, count,
                                               &env, units, &why)) goto done;
    for (i = 0; i < count; ++i) {
        if (units[i].absent_root || !units[i].root || strcmp(units[i].root, row->roots[i])) goto done;
        hashes[i] = units[i].hash;
    }
    for (i = 0; i < count; ++i) {
        if (!mpn_store(&units[i], NULL) || sh_cache_unit_state(hashes[i], NULL, NULL, NULL) != 1) goto done;
    }
    if (!sh_modmanifest_row_pin(row, (const char *const *)row->roots, hashes, count)) goto done;
    row->size = mpn_bytes(units, count);
    mpn_logf("MODS: pin: restored %zu unit(s) of %s from the installed build", count, row->salt);
    restored = 1;
done:
    for (i = 0; units && i < count; ++i) sh_unit_free(&units[i]);
    free(units);
    free((void *)hashes);
    free(folder);
    free(why);
    sh_mb_free(&b);
    return restored;
}

/* Pin `row` from the built folder that serves it: the unit of each root it names, then the mod's support unit,
 * then the map unit when selected. A root no file of the build has is frozen as unavailable.
 * A root whose unit does not prove is
 * frozen the same on a publish; an export stops there and the row stays local. */
static int mpn_pin_row(sh_modmanifest_row *row, const char *map_json, size_t len, const char *content_root,
                       sh_modpin_row_result *out, int publish)
{
    sh_mb_bundle b;
    sh_unit *units = NULL;
    const char **roots = NULL, **hashes = NULL, **all = NULL, **staged_missing = NULL;
    char *folder = NULL, *why = NULL, *display = NULL;
    size_t n = 0, cap = 0, i, keep = 0, nstaged_missing = 0;
    int state = -1, append_map = 0;
    if (!row) return -1;
    if (!_stricmp(row->salt, SH_MODMANIFEST_PRODUCT) || (row->pinned && !sh_modmanifest_row_needs_map_unit(row))) {
        mpn_result(out, row, SH_MODPIN_PINNED, row->unit_count, row->size, NULL);
        return SH_MODPIN_PINNED;
    }
    append_map = row->pinned != 0;
    memset(&b, 0, sizeof b);
    sh_modmanifest_row local = {0};
    strcpy_s(local.salt, sizeof local.salt, row->salt);
    strcpy_s(local.build, sizeof local.build, SH_MODMANIFEST_LOCAL_BUILD);
    folder = mpn_folder(append_map ? &local : row);
    if (!folder || !sh_mb_load_folder(folder, &b) || !b.validated || _stricmp(b.id, row->salt)) {
        char *reason = sh_textf("%s is not on this computer as a built mod", sh_modmanifest_row_name(row)[0] ?
                                sh_modmanifest_row_name(row) : row->salt);
        mpn_logf("MODS: pin: %s", reason ? reason : "a mod is unavailable");
        mpn_result(out, row, SH_MODPIN_ABSENT, 0, 0, reason);
        free(reason);
        sh_mb_free(&b);
        free(folder);
        if (publish && !append_map && !sh_modmanifest_freeze_local(row)) return -1;
        return SH_MODPIN_ABSENT;
    }
    if (append_map) {
        if (sh_mb_placeable(&b) || sh_mb_editor_only(&b)) goto done;
        all = (const char **)calloc(1, sizeof *all);
        if (all) all[cap++] = SH_UNIT_ROOT_MAP;
        keep = row->unit_count;
    } else {
        /* Direct exports can bypass local editor migration. */
        if (row->uses_map && (sh_mb_placeable(&b) || sh_mb_editor_only(&b))) {
            row->uses_map = 0;
            if (!row->name_count) {
                state = SH_MODPIN_UNUSED;
                mpn_result(out, row, state, 0, 0, NULL);
                goto done;
            }
        }
        all = mpn_row_roots(row, &cap);
    }
    units = (sh_unit *)calloc(cap + 1, sizeof *units);
    roots = (const char **)calloc(keep + cap + 1, sizeof *roots);
    hashes = (const char **)calloc(keep + cap + 1, sizeof *hashes);
    staged_missing = (const char **)calloc(cap + 1, sizeof *staged_missing);
    if (!all || !units || !roots || !hashes || !staged_missing) goto done;
    {
        sh_unit *pre = (sh_unit *)calloc(cap + 1, sizeof *pre);
        unsigned char *pre_ok = (unsigned char *)calloc(cap + 1, 1);
        const char **miss = (const char **)calloc(cap + 1, sizeof *miss);
        size_t *miss_at = (size_t *)calloc(cap + 1, sizeof *miss_at);
        size_t nmiss = 0, m;
        int batched = 0;
        if (pre && pre_ok && miss && miss_at) {
            for (i = 0; i < cap; i++) {
                const char *name = all[i];
                char unit[SH_MB_HASH_HEX + 1], *mroot = NULL;
                int empty = 0;
                if (!name || !name[0]) continue;
                if (mpn_memo_find(b.hash, name, unit, &mroot, &empty)) {
                    size_t mlen = 0;
                    char *manifest = NULL;
                    if (content_root) {
                        char *path = sh_textf("%s\\units\\%s.json", content_root, unit);
                        manifest = path ? (char *)sh_mb_read_file(path, 1u << 30, &mlen) : NULL;
                        free(path);
                    } else manifest = sh_cache_manifest(unit, &mlen);
                    if (manifest) {
                        strcpy_s(pre[i].hash, sizeof pre[i].hash, unit);
                        pre[i].root = mroot;
                        pre[i].manifest = manifest;
                        pre[i].manifest_len = mlen;
                        pre[i].empty = empty;
                        pre_ok[i] = 1;
                        continue;
                    }
                    free(mroot);
                }
                miss[nmiss] = name;
                miss_at[nmiss++] = i;
            }
            if (nmiss > 1) {
                sh_unit *bout = (sh_unit *)calloc(nmiss, sizeof *bout);
                sh_unit_env env;
                env.game = g_game;
                env.game_context = g_game_ctx;
                if (bout && sh_unit_of_many(&b, folder, miss, nmiss, &env, bout, NULL)) {
                    for (m = 0; m < nmiss; m++) {
                        size_t at = miss_at[m];
                        if (!bout[m].absent_root) {
                            mpn_memo_put(&b, miss[m], &bout[m]);
                            pre[at] = bout[m];
                            memset(&bout[m], 0, sizeof bout[m]);
                            pre_ok[at] = 1;
                        } else {
                            pre[at].absent_root = 1;
                            pre_ok[at] = 2;
                        }
                    }
                    batched = 1;
                }
                free(bout);
            }
        }
        free((void *)miss);
        free(miss_at);
        for (i = 0; i < cap; i++) {
            const char *name = all[i];
            size_t k;
            int dup = 0, got = 0;
            if (!name || !name[0]) continue;
            if (pre_ok && pre_ok[i] == 1) {
                units[n] = pre[i];
                memset(&pre[i], 0, sizeof pre[i]);
                got = 1;
            } else if (batched && pre_ok && pre_ok[i] == 2) {
                units[n].absent_root = 1;
                got = 0;
            } else {
                got = mpn_unit_of(&b, folder, name, &units[n], content_root, &why);
            }
            if (!got) {
                if (!units[n].absent_root)
                    mpn_logf("MODS: pin: %s of %s did not make a unit (%s)", name, b.name ? b.name : row->salt, why ? why : "?");
                if (!publish && !units[n].absent_root) {
                    mpn_result(out, row, SH_MODPIN_UNPROVED, 0, 0, why);
                    state = SH_MODPIN_UNPROVED;
                    for (m = 0; pre && m < cap; m++) sh_unit_free(&pre[m]);
                    free(pre);
                    free(pre_ok);
                    goto done;
                }
                staged_missing[nstaged_missing++] = name;
                free(why);
                why = NULL;
                continue;
            }
            /* An empty support unit stays out of a row that names something else; an explicit map selection stays
             * even when it gives the map nothing, so the row keeps saying it. */
            if (!strcmp(name, SH_UNIT_ROOT_SUPPORT) && units[n].empty &&
                (n || row->missing_count || nstaged_missing || i + 1 < cap))
                dup = 1;
            for (k = 0; k < n && !dup; k++) dup = !strcmp(units[k].hash, units[n].hash);
            if (dup) { sh_unit_free(&units[n]); memset(&units[n], 0, sizeof units[n]); continue; }
            n++;
        }
        for (m = 0; pre && m < cap; m++) sh_unit_free(&pre[m]);
        free(pre);
        free(pre_ok);
    }
    for (i = 0; i < keep; i++) {
        roots[i] = row->roots[i];
        hashes[i] = row->units[i];
    }
    for (i = 0; i < n; i++) {
        if (!mpn_store(&units[i], content_root)) goto done;
        roots[keep + i] = units[i].root;
        hashes[keep + i] = units[i].hash;
    }
    /* Commit missing/unavailable changes only after all units are proved and stored, before row_pin hashes them. */
    if (append_map && n && row->missing_count) {
        size_t k;
        for (i = 0; i < n; i++) {
            for (k = 0; k < row->missing_count; k++) {
                if (!_stricmp(row->missing[k], units[i].root)) {
                    free(row->missing[k]);
                    memmove(row->missing + k, row->missing + k + 1, (row->missing_count - k - 1) * sizeof *row->missing);
                    row->missing_count--;
                    break;
                }
            }
        }
    }
    for (i = 0; i < nstaged_missing; i++) {
        if (!sh_modmanifest_row_add_missing(row, staged_missing[i])) goto done;
    }
    if (!row->missing_count) row->unavailable = 0;
    display = sh_text(sh_modmanifest_row_name(row)[0] ? sh_modmanifest_row_name(row) : (b.name ? b.name : ""));
    if (!sh_modmanifest_row_pin(row, roots, hashes, keep + n)) goto done;
    if (display && display[0]) (void)sh_modmanifest_row_set_name(row, display);
    if (!append_map) row->size = mpn_bytes(units, n);
    else row->size += mpn_bytes(units, n);
    if (map_json && len) (void)sh_cache_row_record_modules(row, map_json, len, mpn_read, NULL);
    state = SH_MODPIN_PINNED;
    mpn_result(out, row, state, keep + n, row->size, NULL);
done:
    if (state < 0 && out) mpn_result(out, row, SH_MODPIN_ABSENT, 0, 0, "the content cache could not be written");
    for (i = 0; units && i < cap; i++) sh_unit_free(&units[i]);
    free(units);
    free((void *)roots);
    free((void *)hashes);
    free((void *)staged_missing);
    free((void *)all);
    free(display);
    free(folder);
    free(why);
    sh_mb_free(&b);
    return state;
}

int sh_modpin_row(sh_modmanifest_row *row, const char *map_json, size_t len, const char *content_root,
                  sh_modpin_row_result *out)
{
    if (!content_root) (void)sh_modpin_restore_installed(row);
    return mpn_pin_row(row, map_json, len, content_root, out, 0);
}

/* Stage the whole-map unit on a copy before changing the active composition. */
int sh_modpin_enable_map(const char *salt)
{
    sh_modmanifest_list cur = {0};
    int r = -1;
    if (!salt) return -1;
    (void)sh_modmanifest_current(&cur);
    for (size_t i = 0; i < cur.count; i++) {
        sh_modmanifest_row *row = &cur.rows[i];
        if (!row->pinned || strcmp(row->salt, salt)) continue;
        if (row->uses_map) { r = 0; break; }
        row->uses_map = 1;
        if (sh_modpin_row(row, NULL, 0, NULL, NULL) == SH_MODPIN_PINNED && mpn_row_has_unit_root(row, SH_UNIT_ROOT_MAP))
            r = sh_modmanifest_current_replace_pinned(salt, row) > 0 ? 1 : -1;
        break;
    }
    sh_modmanifest_list_free(&cur);
    return r;
}

int sh_modpin_publish_row(sh_modmanifest_row *row, sh_modpin_row_result *out)
{
    return mpn_pin_row(row, NULL, 0, NULL, out, 1);
}

void sh_modpin_record_modules(sh_modmanifest_row *row, const char *map_json, size_t len)
{
    if (map_json && len && !row->modules)
        (void)sh_cache_row_record_modules(row, map_json, len, mpn_read, NULL);
}

int sh_modpin_row_differs(const sh_modmanifest_row *row)
{
    sh_modmanifest_row local;
    sh_mb_bundle b;
    char *folder;
    size_t k;
    int differs = 0;
    if (!row || !row->pinned || (!row->unit_count && !row->unavailable)) return -1;
    /* The installed version: the row as a local row of its salt resolves to the root folder. */
    memset(&local, 0, sizeof local);
    strcpy_s(local.salt, sizeof local.salt, row->salt);
    memset(local.build, '0', SH_MOD_HASH_CHARS);
    local.build[SH_MOD_HASH_CHARS] = 0;
    memset(&b, 0, sizeof b);
    folder = mpn_folder(&local);
    if (!folder || !sh_mb_load_folder(folder, &b) || !b.validated || _stricmp(b.id, row->salt)) {
        sh_mb_free(&b);
        free(folder);
        return -1;
    }
    if (row->unavailable && !row->missing_count) differs = 1;
    for (k = 0; k < row->missing_count && !differs; k++) {
        sh_unit u = {0};
        char *why = NULL;
        differs = mpn_unit_of(&b, folder, row->missing[k], &u, NULL, &why);
        sh_unit_free(&u);
        free(why);
    }
    if (!differs && row->unit_count > 1) {
        const char **miss = (const char **)calloc(row->unit_count, sizeof *miss);
        size_t nmiss = 0, m;
        if (miss) {
            for (k = 0; k < row->unit_count; k++) {
                char unit[SH_MB_HASH_HEX + 1], *root = NULL;
                if (row->roots[k] && mpn_memo_find(b.hash, row->roots[k], unit, &root, NULL)) free(root);
                else if (row->roots[k]) miss[nmiss++] = row->roots[k];
            }
            if (nmiss > 1) {
                sh_unit *bout = (sh_unit *)calloc(nmiss, sizeof *bout);
                sh_unit_env env;
                env.game = g_game;
                env.game_context = g_game_ctx;
                if (bout && sh_unit_of_many(&b, folder, miss, nmiss, &env, bout, NULL)) {
                    for (m = 0; m < nmiss; m++) {
                        if (!bout[m].absent_root) mpn_memo_put(&b, miss[m], &bout[m]);
                        sh_unit_free(&bout[m]);
                    }
                }
                free(bout);
            }
            free((void *)miss);
        }
    }
    for (k = 0; k < row->unit_count && !differs; k++) {
        char unit[SH_MB_HASH_HEX + 1], *root = NULL, *why = NULL;
        const char *name = row->roots[k];
        if (mpn_memo_find(b.hash, name, unit, &root, NULL)) {
            free(root);
            differs = strcmp(unit, row->units[k]) != 0;
            continue;
        }
        {
            sh_unit u;
            memset(&u, 0, sizeof u);
            if (!mpn_compute(&b, folder, name, &u, &why)) differs = 1;
            else {
                differs = strcmp(u.hash, row->units[k]) != 0;
            }
            sh_unit_free(&u);
            free(why);
        }
    }
    if (!differs) {
        /* A row pinned when the mod's support gave a map nothing carries no support unit: the installed version may
         * give one. */
        int has_support = 0;
        for (k = 0; k < row->unit_count && !has_support; k++) has_support = !strcmp(row->roots[k], SH_UNIT_ROOT_SUPPORT);
        for (k = 0; k < row->missing_count && !has_support; k++) has_support = !strcmp(row->missing[k], SH_UNIT_ROOT_SUPPORT);
        if (!has_support) {
            sh_unit u = {0};
            char *why = NULL;
            differs = !mpn_unit_of(&b, folder, SH_UNIT_ROOT_SUPPORT, &u, NULL, &why) || !u.empty;
            sh_unit_free(&u);
            free(why);
        }
    }
    sh_mb_free(&b);
    free(folder);
    return differs;
}

int sh_modpin_rows(sh_modmanifest_list *rows, const char *map_json, size_t len, const char *content_root,
                   sh_modpin_result *out)
{
    sh_modmanifest_list before;
    size_t i;
    int pinned = 0;
    if (out) memset(out, 0, sizeof *out);
    if (!rows) return -1;
    memset(&before, 0, sizeof before);
    before.uses = rows->uses;
    before.earlier = rows->earlier;
    for (i = 0; i < rows->count; i++)
        if (!sh_modmanifest_list_add(&before, &rows->rows[i])) { sh_modmanifest_list_free(&before); return -1; }
    if (out && rows->count && !(out->rows = (sh_modpin_row_result *)calloc(rows->count, sizeof *out->rows))) {
        sh_modmanifest_list_free(&before);
        return -1;
    }
    for (i = 0; i < rows->count; i++) {
        sh_modpin_row_result r;
        int s;
        if (!_stricmp(rows->rows[i].salt, SH_MODMANIFEST_PRODUCT)) continue;
        if (rows->rows[i].pinned && !sh_modmanifest_row_needs_map_unit(&rows->rows[i])) {
            if (!content_root && sh_modpin_restore_installed(&rows->rows[i])) pinned++;
            continue;
        }
        memset(&r, 0, sizeof r);
        s = sh_modpin_row(&rows->rows[i], map_json, len, content_root, &r);
        if (s < 0) {
            /* Nothing half-pinned: every row is left unchanged. */
            size_t k;
            free(r.why);
            for (k = 0; k < rows->count; k++) sh_modmanifest_row_free(&rows->rows[k]);
            free(rows->rows);
            *rows = before;
            if (out) sh_modpin_result_free(out);
            return -1;
        }
        if (s == SH_MODPIN_UNUSED) sh_modmanifest_list_remove_at(rows, i--);
        if (s == SH_MODPIN_PINNED) pinned++;
        if (out) out->rows[out->count++] = r;
        else free(r.why);
    }
    sh_modmanifest_list_free(&before);
    return pinned;
}
