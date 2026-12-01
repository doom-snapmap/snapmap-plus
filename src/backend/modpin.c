/* modpin.c -- pinning a map's local rows to units (modpin.h). */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modpin.h"
#include "modmanifest.h"
#include "modunit.h"
#include "modbundle.h"
#include "modcache.h"
#include "mp_json.h"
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
    if (m) {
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
    if (!mpn_find(b->hash, name)) {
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
    if (root && sh_modserve_row_build(row, &ref) && ref.folder && ref.folder[0] && !(ref.place && ref.place[0]))
        out = sh_textf("%s\\%s", root, ref.folder);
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
    m = mpn_find(build, name);
    found = m != NULL;
    if (m) for (const char *p = m->banks; *p; p += strlen(p) + 1) visit(context, p);
    ReleaseSRWLockShared(&g_memo_lock);
    return found;
}

int sh_modpin_row_banks(const sh_modmanifest_row *row, const char *build, sh_modpin_bank_fn visit, void *context)
{
    sh_mb_bundle b = {0};
    char *folder = NULL;
    int ok = 1;
    if (!row || !build || !visit) return 0;
    /* each placed root, then the mod's map unit, which every row of the mod carries */
    for (size_t i = 0; i <= row->name_count && ok; ++i) {
        const char *name = i < row->name_count ? row->names[i] : SH_UNIT_ROOT_MAP;
        sh_unit u = {0};
        char *why = NULL;
        if (!name || !name[0]) { ok = 0; break; }
        if (mpn_visit_banks(build, name, visit, context)) continue;
        if (!folder) {
            folder = mpn_folder(row);
            if (!folder || !sh_mb_load_folder(folder, &b) || !b.validated || strcmp(b.hash, build) || _stricmp(b.id, row->salt)) {
                ok = 0;
                break;
            }
        }
        ok = mpn_compute(&b, folder, name, &u, &why) && mpn_visit_banks(build, name, visit, context);
        sh_unit_free(&u);
        free(why);
    }
    free(folder);
    sh_mb_free(&b);
    return ok;
}

/* The build a view was last asked of, kept loaded: every Play of a map asks its rows' views again. */
static sh_mb_bundle g_view_bundle;
static char *g_view_folder;
static SRWLOCK g_view_lock = SRWLOCK_INIT;

void sh_modpin_view_free(char **off, size_t count)
{
    size_t i;
    for (i = 0; off && i < count; i++) free(off[i]);
    free(off);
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
    } else if (sh_unit_view(&g_view_bundle, folder, (const char *const *)row->names, row->name_count, &keep, why)) {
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

/* The bytes the units carry, each file once (by its SHA-256): what the row costs a player. */
static unsigned long long mpn_bytes(const sh_unit *units, size_t n)
{
    unsigned long long total = 0;
    char (*seen)[SH_MB_HASH_HEX + 1] = NULL;
    size_t nseen = 0, cseen = 0, i;
    int k;
    for (i = 0; i < n; i++) {
        mpj *m = mpj_parse(units[i].manifest, units[i].manifest_len);
        const mpj *files = m ? mpj_get(m, "files") : NULL;
        for (k = 0; files && files->type == MPJ_ARR && k < files->n; k++) {
            const mpj *sha = mpj_get(files->items[k], "sha256"), *size = mpj_get(files->items[k], "size");
            size_t j;
            int dup = 0;
            if (!sha || sha->type != MPJ_STR || strlen(sha->text) != SH_MB_HASH_HEX) continue;
            for (j = 0; j < nseen && !dup; j++) dup = !strcmp(seen[j], sha->text);
            if (dup) continue;
            if (nseen == cseen) {
                size_t c = cseen ? cseen * 2 : 256;
                char (*g)[SH_MB_HASH_HEX + 1] = realloc(seen, c * sizeof *g);
                if (!g) break;
                seen = g;
                cseen = c;
            }
            strcpy_s(seen[nseen++], SH_MB_HASH_HEX + 1, sha->text);
            total += (unsigned long long)mpj_int(size);
        }
        mpj_free(m);
    }
    free(seen);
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

/* Pin `row` from the built folder that serves it: the unit of each root it names, then the mod's map unit, which
 * a row carries when it asks for it (uses_map) or when it holds anything. A root no file of the build has is
 * frozen as unavailable. A root whose unit does not prove is frozen the same on a publish; an export stops there
 * and the row stays local. */
static int mpn_pin_row(sh_modmanifest_row *row, const char *map_json, size_t len, const char *content_root,
                       sh_modpin_row_result *out, int publish)
{
    sh_mb_bundle b;
    sh_unit *units = NULL;
    const char **roots = NULL, **hashes = NULL;
    char *folder = NULL, *why = NULL, *display = NULL;
    size_t n = 0, cap, i;
    int state = -1;
    if (!row) return -1;
    if (row->pinned || !_stricmp(row->salt, SH_MODMANIFEST_PRODUCT)) {
        mpn_result(out, row, SH_MODPIN_PINNED, row->unit_count, row->size, NULL);
        return SH_MODPIN_PINNED;
    }
    memset(&b, 0, sizeof b);
    folder = mpn_folder(row);
    if (!folder || !sh_mb_load_folder(folder, &b) || !b.validated || _stricmp(b.id, row->salt)) {
        char *reason = sh_textf("%s is not on this computer as a built mod", sh_modmanifest_row_name(row)[0] ?
                                sh_modmanifest_row_name(row) : row->salt);
        mpn_logf("MODS: pin: %s", reason ? reason : "a mod is unavailable");
        mpn_result(out, row, SH_MODPIN_ABSENT, 0, 0, reason);
        free(reason);
        sh_mb_free(&b);
        free(folder);
        if (publish && !sh_modmanifest_freeze_local(row)) return -1;
        return SH_MODPIN_ABSENT;
    }
    cap = row->name_count + 1;
    units = (sh_unit *)calloc(cap, sizeof *units);
    roots = (const char **)calloc(cap, sizeof *roots);
    hashes = (const char **)calloc(cap, sizeof *hashes);
    if (!units || !roots || !hashes) goto done;
    for (i = 0; i <= row->name_count; i++) {
        const char *name = i < row->name_count ? row->names[i] : SH_UNIT_ROOT_MAP;
        size_t k;
        int dup = 0;
        if (!name || !name[0]) continue;
        if (!mpn_unit_of(&b, folder, name, &units[n], content_root, &why)) {
            if (!units[n].absent_root)
                mpn_logf("MODS: pin: %s of %s did not make a unit (%s)", name, b.name ? b.name : row->salt, why ? why : "?");
            if (!publish && !units[n].absent_root) {
                mpn_result(out, row, SH_MODPIN_UNPROVED, 0, 0, why);
                state = SH_MODPIN_UNPROVED;
                goto done;
            }
            if (!sh_modmanifest_row_add_missing(row, name)) goto done;
            free(why);
            why = NULL;
            continue;
        }
        /* A mod that gives a map nothing puts no map unit in a row that did not ask for one, unless the row would
         * then name nothing at all. */
        if (i == row->name_count && units[n].empty && !row->uses_map && (n || row->missing_count)) dup = 1;
        for (k = 0; k < n && !dup; k++) dup = !strcmp(units[k].hash, units[n].hash);
        if (dup) { sh_unit_free(&units[n]); memset(&units[n], 0, sizeof units[n]); continue; }
        n++;
    }
    for (i = 0; i < n; i++) {
        if (!mpn_store(&units[i], content_root)) goto done;
        roots[i] = units[i].root;
        hashes[i] = units[i].hash;
    }
    display = sh_text(sh_modmanifest_row_name(row)[0] ? sh_modmanifest_row_name(row) : (b.name ? b.name : ""));
    if (!sh_modmanifest_row_pin(row, roots, hashes, n)) goto done;
    if (display && display[0]) (void)sh_modmanifest_row_set_name(row, display);
    row->size = mpn_bytes(units, n);
    if (map_json && len) (void)sh_cache_row_record_modules(row, map_json, len, mpn_read, NULL);
    state = SH_MODPIN_PINNED;
    mpn_result(out, row, state, n, row->size, NULL);
done:
    if (state < 0 && out) mpn_result(out, row, SH_MODPIN_ABSENT, 0, 0, "the content cache could not be written");
    for (i = 0; units && i < cap; i++) sh_unit_free(&units[i]);
    free(units);
    free((void *)roots);
    free((void *)hashes);
    free(display);
    free(folder);
    free(why);
    sh_mb_free(&b);
    return state;
}

int sh_modpin_row(sh_modmanifest_row *row, const char *map_json, size_t len, const char *content_root,
                  sh_modpin_row_result *out)
{
    return mpn_pin_row(row, map_json, len, content_root, out, 0);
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

/* What a set of units carries, whatever way they slice it: one "<path>\t<sha256>" line per file and per pointer. */
typedef struct mpn_content { char **v; size_t n, cap; int bad; } mpn_content;

static void mpn_content_free(mpn_content *c)
{
    for (size_t i = 0; i < c->n; i++) free(c->v[i]);
    free(c->v);
    memset(c, 0, sizeof *c);
}

static void mpn_content_add(mpn_content *c, const char *manifest, size_t len)
{
    static const char *const lists[] = { "files", "game" };
    mpj *m = manifest ? mpj_parse(manifest, len) : NULL;
    if (!m || m->type != MPJ_OBJ) { c->bad = 1; mpj_free(m); return; }
    for (int l = 0; l < 2 && !c->bad; l++) {
        const mpj *list = mpj_get(m, lists[l]);
        for (int i = 0; list && list->type == MPJ_ARR && i < list->n && !c->bad; i++) {
            const mpj *path = mpj_get(list->items[i], "path"), *sha = mpj_get(list->items[i], "sha256");
            char *line;
            if (!path || path->type != MPJ_STR || !sha || sha->type != MPJ_STR) { c->bad = 1; break; }
            if (c->n == c->cap) {
                size_t cap = c->cap ? c->cap * 2 : 64;
                char **g = (char **)realloc(c->v, cap * sizeof *g);
                if (!g) { c->bad = 1; break; }
                c->v = g;
                c->cap = cap;
            }
            if (!(line = sh_textf("%s\t%s", path->text, sha->text))) { c->bad = 1; break; }
            c->v[c->n++] = line;
        }
    }
    mpj_free(m);
}

static int mpn_line_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* Sort and drop repeats; the count left. */
static size_t mpn_content_set(mpn_content *c)
{
    size_t out = 0;
    if (c->n) qsort(c->v, c->n, sizeof *c->v, mpn_line_cmp);
    for (size_t i = 0; i < c->n; i++) {
        if (out && !strcmp(c->v[out - 1], c->v[i])) { free(c->v[i]); continue; }
        c->v[out++] = c->v[i];
    }
    c->n = out;
    return out;
}

/* 1 when the row's pinned units and the installed build's units of the same roots, with its map unit, carry the same
 * files and pointers. A unit an earlier version made slices a mod another way (an object's unit also held what is
 * now the map unit's), so its hash says nothing of whether the content changed. 0 when they differ or cannot be
 * told (a pinned manifest is not on this computer, a root makes no unit). */
static int mpn_same_content(const sh_modmanifest_row *row, const sh_mb_bundle *b, const char *folder)
{
    mpn_content pinned = {0}, here = {0};
    int same = 0, has_map = 0;
    for (size_t k = 0; k < row->unit_count && !pinned.bad; k++) {
        size_t len = 0;
        char *manifest = sh_cache_manifest(row->units[k], &len);
        mpn_content_add(&pinned, manifest, len);
        free(manifest);
    }
    for (size_t k = 0; k <= row->unit_count && !pinned.bad && !here.bad; k++) {
        const char *name = k < row->unit_count ? row->roots[k] : SH_UNIT_ROOT_MAP;
        sh_unit u = {0};
        char *why = NULL;
        if (k == row->unit_count && has_map) break;
        if (!strcmp(name, SH_UNIT_ROOT_MAP)) has_map = 1;
        if (!mpn_unit_of(b, folder, name, &u, NULL, &why)) here.bad = 1;
        else mpn_content_add(&here, u.manifest, u.manifest_len);
        sh_unit_free(&u);
        free(why);
    }
    if (!pinned.bad && !here.bad && mpn_content_set(&pinned) == mpn_content_set(&here)) {
        same = 1;
        for (size_t i = 0; i < pinned.n && same; i++) same = !strcmp(pinned.v[i], here.v[i]);
    }
    mpn_content_free(&pinned);
    mpn_content_free(&here);
    return same;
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
        /* A row pinned when the mod gave a map nothing carries no map unit: the installed version may give one. */
        int has_map = 0;
        for (k = 0; k < row->unit_count && !has_map; k++) has_map = !strcmp(row->roots[k], SH_UNIT_ROOT_MAP);
        for (k = 0; k < row->missing_count && !has_map; k++) has_map = !strcmp(row->missing[k], SH_UNIT_ROOT_MAP);
        if (!has_map) {
            sh_unit u = {0};
            char *why = NULL;
            differs = !mpn_unit_of(&b, folder, SH_UNIT_ROOT_MAP, &u, NULL, &why) || !u.empty;
            sh_unit_free(&u);
            free(why);
        }
    }
    /* Other units of the same content are no other version. */
    if (differs == 1 && !row->unavailable && mpn_same_content(row, &b, folder)) differs = 0;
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
        if (rows->rows[i].pinned || !_stricmp(rows->rows[i].salt, SH_MODMANIFEST_PRODUCT)) continue;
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
        if (s == SH_MODPIN_PINNED) pinned++;
        if (out) out->rows[out->count++] = r;
        else free(r.why);
    }
    sh_modmanifest_list_free(&before);
    return pinned;
}
