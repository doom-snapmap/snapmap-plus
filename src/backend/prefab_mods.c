/* prefab_mods.c -- see prefab_mods.h. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "prefab_mods.h"
#include "modmanifest.h"
#include "modlocal.h"
#include "modunit.h"
#include "modpublished.h"
#include "modexport.h"
#include "modcache.h"
#include "modscope.h"
#include "modserve.h"
#include "modsalt.h"
#include "modlibrary.h"
#include "module_prefab_map.h"
#include "mp_json.h"
#include "config_json.h"
#include "backend_log.h"
#include "../common/snapmap_plus_iface.h"
#include "../common/text.h"

#define PM_NAME_MAX SH_PREFAB_NAME_MAX

static sh_prefab_mods_ops g_ops;
static int g_ops_bound;
static void pm_bind_defaults(void);   /* the product's ops (engine section); nothing in a pure build */

static const sh_prefab_mods_ops *pm_ops(void)
{
    if (!g_ops_bound) pm_bind_defaults();
    return &g_ops;
}

void sh_prefab_mods_bind(const sh_prefab_mods_ops *ops)
{
    if (ops) { g_ops = *ops; g_ops_bound = 1; }
    else { memset(&g_ops, 0, sizeof g_ops); g_ops_bound = 0; }
}

static void pm_logf(const char *fmt, ...)
{
    char *line;
    va_list ap;
    va_start(ap, fmt);
    line = sh_vtextf(fmt, ap);
    va_end(ap);
    backend_log(line ? line : "PREFABS: (out of memory)");
    free(line);
}

static void pm_print(const char *line)
{
    const sh_prefab_mods_ops *o = pm_ops();
    if (line && line[0] && o->print) o->print(line);
}

/* Set *out (malloc'd, freed first when set) to the sentence, whole. */
static void pm_msg(char **out, const char *fmt, ...)
{
    va_list ap;
    char *text;
    if (!out) return;
    va_start(ap, fmt);
    text = sh_vtextf(fmt, ap);
    va_end(ap);
    if (text) { free(*out); *out = text; }
}

typedef struct pm_closure { sh_modmanifest_list list; int failed; } pm_closure;

static sh_modmanifest_row *pm_find(sh_modmanifest_list *list, const char *salt, const char *build)
{
    size_t i;
    for (i = 0; i < list->count; i++)
        if (!strcmp(list->rows[i].salt, salt) && !strcmp(list->rows[i].build, build)) return &list->rows[i];
    return NULL;
}

/* The save step's visitor (modmanifest.c, mm_save_visit): one row per build ("<salt>@<hash>") with the
 * placed names it provides. */
static void pm_visit(void *context, const char *salt, const char *build, unsigned long long size,
                     const char *name)
{
    pm_closure *c = (pm_closure *)context;
    sh_modmanifest_row *row;
    if (!c || c->failed || !salt || !build) return;
    if (!sh_salt_valid(salt, strlen(salt)) || !sh_modmanifest_valid_hash(build, strlen(build))) {
        c->failed = 1;
        return;
    }
    row = pm_find(&c->list, salt, build);
    if (!row) {
        sh_modmanifest_row fresh;
        memset(&fresh, 0, sizeof fresh);
        strcpy_s(fresh.salt, sizeof fresh.salt, salt);
        strcpy_s(fresh.build, sizeof fresh.build, build);
        fresh.size = size;
        if (!sh_modmanifest_list_add(&c->list, &fresh)) { c->failed = 1; return; }
        row = &c->list.rows[c->list.count - 1];
    }
    if (name && !sh_modmanifest_row_add_name(row, name)) c->failed = 1;
}

static int pm_row_order(const void *a, const void *b)
{
    const sh_modmanifest_row *x = (const sh_modmanifest_row *)a, *y = (const sh_modmanifest_row *)b;
    int c = strcmp(x->salt, y->salt);
    return c ? c : strcmp(x->build, y->build);
}

/* The display name of each row, from the build that serves it (the closure names salts and builds only). */
static void pm_names(sh_modmanifest_list *list)
{
    size_t i;
    for (i = 0; i < list->count; i++) {
        sh_modmanifest_row *r = &list->rows[i];
        sh_modserve_bundle_ref ref;
        memset(&ref, 0, sizeof ref);
        if (!sh_modmanifest_row_name(r)[0] && sh_modserve_row_build(r, &ref) && !strcmp(ref.hash, r->build))
            (void)sh_modmanifest_row_set_name(r, ref.name);
        sh_modserve_bundle_ref_free(&ref);
    }
}

static int pm_cstr_cmp(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void pm_sort(sh_modmanifest_list *list)
{
    size_t i;
    if (list->count > 1) qsort(list->rows, list->count, sizeof *list->rows, pm_row_order);
    for (i = 0; i < list->count; i++)
        if (list->rows[i].name_count > 1)
            qsort(list->rows[i].names, list->rows[i].name_count, sizeof(char *), pm_cstr_cmp);
}

/* 1 when `root` names a placed object or asset (not a map rule or support unit). */
static int pm_root_places(const char *root)
{
    return root && root[0] && !sh_unit_root_is_rule(root) && strcmp(root, SH_UNIT_ROOT_SUPPORT);
}

/* 1 when a placed name `name` matches a pinned unit root `root` of `salt` (either directly or after
 * stripping a "mods/<salt>/" prefix). */
static int pm_name_matches_root(const char *name, const char *salt, const char *root)
{
    const char *n = name, *r = root;
    size_t sl;
    if (!n || !r || !n[0] || !r[0]) return 0;
    if (!_stricmp(n, r)) return 1;
    if (!salt || !salt[0]) return 0;
    sl = strlen(salt);
    if (!_strnicmp(n, "mods/", 5) && !_strnicmp(n + 5, salt, sl) && n[5 + sl] == '/') n += 6 + sl;
    if (!_strnicmp(r, "mods/", 5) && !_strnicmp(r + 5, salt, sl) && r[5 + sl] == '/') r += 6 + sl;
    return !_stricmp(n, r);
}

/* 1 when `row` carries placed root `root` (in `roots[]` when pinned, or `names[]` when local). */
static int pm_row_carries_root(const sh_modmanifest_row *row, const char *root)
{
    size_t k;
    if (!row || !root || !root[0]) return 0;
    if (row->pinned) {
        for (k = 0; k < row->unit_count; k++)
            if (pm_root_places(row->roots[k]) && pm_name_matches_root(root, row->salt, row->roots[k])) return 1;
        return 0;
    }
    for (k = 0; k < row->name_count; k++)
        if (row->names[k] && pm_name_matches_root(root, row->salt, row->names[k])) return 1;
    return 0;
}

/* Preserve pinned units when a prefab is saved from a map whose current rows carry pinned content
 * (mirroring mm_save_pins in modmanifest.c, sliced to the roots the prefab actually uses). */
static int pm_preserve_pins(sh_modmanifest_list *list)
{
    sh_modmanifest_list cur;
    size_t i, k, u, m;
    int ok = 1;
    memset(&cur, 0, sizeof cur);
    (void)sh_modmanifest_current(&cur);
    for (i = 0; ok && i < list->count; i++) {
        sh_modmanifest_row *r = &list->rows[i];
        for (k = 0; k < cur.count; k++) {
            const sh_modmanifest_row *c = &cur.rows[k];
            const char **roots = NULL, **units = NULL;
            size_t n = 0, matched_placed = 0;
            if (!c->pinned || strcmp(c->salt, r->salt) || strcmp(c->build, r->build)) continue;
            roots = c->unit_count ? (const char **)calloc(c->unit_count, sizeof *roots) : NULL;
            units = c->unit_count ? (const char **)calloc(c->unit_count, sizeof *units) : NULL;
            if (c->unit_count && (!roots || !units)) { free((void *)roots); free((void *)units); ok = 0; break; }
            for (u = 0; u < c->unit_count; u++) {
                int take = !strcmp(c->roots[u], SH_UNIT_ROOT_SUPPORT);
                if (!take && pm_root_places(c->roots[u])) {
                    for (m = 0; m < r->name_count && !take; m++)
                        take = pm_name_matches_root(r->names[m], c->salt, c->roots[u]);
                    if (take) matched_placed++;
                }
                if (take) { roots[n] = c->roots[u]; units[n++] = c->units[u]; }
            }
            /* Fallback: if placed names used an alias root not spelling the exact unit key, keep all
             * non-rule units of the open map's pinned row so no required asset is ever dropped. */
            if (!matched_placed && c->unit_count) {
                n = 0;
                for (u = 0; u < c->unit_count; u++)
                    if (!sh_unit_root_is_rule(c->roots[u])) { roots[n] = c->roots[u]; units[n++] = c->units[u]; }
            }
            if (n && !sh_modmanifest_row_pin(r, roots, units, n)) ok = 0;
            free((void *)roots);
            free((void *)units);
            if (ok && !sh_modmanifest_row_name(r)[0] && c->name) ok = sh_modmanifest_row_set_name(r, c->name);
            if (ok && c->modules && !r->modules) ok = (r->modules = sh_text(c->modules)) != NULL;
            if (ok && !r->size && c->size) r->size = c->size;
            break;
        }
    }
    sh_modmanifest_list_free(&cur);
    return ok;
}

/* Campaign-only names are served by the installed game through the same units as a saved map. */
static int pm_add_stock(sh_modmanifest_list *rows, const char *const *names, size_t count)
{
    sh_modmanifest_row stock;
    int got = sh_modmanifest_stock_row(names, count, &stock);
    if (got > 0) {
        got = sh_modmanifest_list_add(rows, &stock) ? 1 : -1;
        sh_modmanifest_row_free(&stock);
    }
    return got;
}

int sh_prefab_mods_closure(const char *text, size_t len, sh_modmanifest_list *out)
{
    char **names = NULL, *engine;
    size_t count, elen = 0;
    int failed = 0;
    pm_closure c;
    if (!out) return -1;
    memset(out, 0, sizeof *out);
    if (!text || !len) return 0;
    memset(&c, 0, sizeof c);
    /* The block's own strings are not placed names. */
    engine = sh_prefab_mods_strip_copy(text, len, &elen);
    if (!engine) return -1;
    count = sh_modmanifest_placed_names(engine, elen, &names, &failed);
    free(engine);
    if (failed) return -1;
    if (count) modserve_bundles_for_names_visit((const char *const *)names, count, pm_visit, &c);
    if (!c.failed && pm_add_stock(&c.list, (const char *const *)names, count) < 0) c.failed = 1;
    sh_modmanifest_names_free(names, count);
    if (c.failed || !pm_preserve_pins(&c.list)) { sh_modmanifest_list_free(&c.list); return -1; }
    pm_names(&c.list);
    pm_sort(&c.list);
    *out = c.list;
    return (int)out->count;
}

static int pm_view_rows(const char *view, size_t len, sh_modmanifest_list *out, int strict)
{
    mpj *root;
    const mpj *arr;
    int i;
    if (!out) return -1;
    memset(out, 0, sizeof *out);
    if (!view || !len) return 0;
    root = mpj_parse(view, len);
    if (!root || root->type != MPJ_OBJ) { mpj_free(root); return -1; }
    arr = mpj_get(root, SH_PREFAB_MODS_KEY);
    if (!arr) { mpj_free(root); return 0; }
    if (arr->type != MPJ_ARR) { mpj_free(root); return -1; }
    /* A row naming "id" or "bundle", or a member no row has any more, is not read: the prefab is refused whole. */
    for (i = 0; i < arr->n; i++) {
        static const char *const retired[] = SH_MODMANIFEST_RETIRED_MEMBERS;
        const mpj *r = arr->items[i];
        size_t k;
        int earlier = r && r->type == MPJ_OBJ && (mpj_get(r, "id") || mpj_get(r, "bundle"));
        for (k = 0; r && r->type == MPJ_OBJ && !earlier && k < sizeof retired / sizeof retired[0]; k++)
            earlier = mpj_get(r, retired[k]) != NULL;
        if (earlier) {
            mpj_free(root);
            return SH_PREFAB_ROWS_EARLIER;
        }
    }
    size_t length = 0;
    char *array = mpj_dump(arr, &length);
    unsigned rejected = 0;
    sh_carrier_span span = {1, 0, length};
    if (array) sh_modmanifest_read_member(array, &span, out, &rejected);
    free(array);
    if (!length || (rejected && strict)) {
        sh_modmanifest_list_free(out);
        mpj_free(root);
        return -1;
    }
    mpj_free(root);
    return (int)out->count;
}

int sh_prefab_mods_view_rows(const char *view, size_t len, sh_modmanifest_list *out)
{
    return pm_view_rows(view, len, out, 0);
}

static mpj *pm_rows_array(const sh_modmanifest_list *rows)
{
    size_t len = 0;
    char *text = sh_modmanifest_format_rows(rows, &len);
    mpj *arr = text ? mpj_parse(text, len) : NULL;
    free(text);
    return arr;
}

char *sh_prefab_mods_view_set(const char *view, size_t len, const sh_modmanifest_list *rows, size_t *out_len)
{
    static const char FRESH[] = "{\"desc\":\"\",\"tags\":[]}";
    mpj *root, *arr;
    char *out;
    if (out_len) *out_len = 0;
    if (!view || !len) { view = FRESH; len = sizeof FRESH - 1; }
    root = mpj_parse(view, len);
    if (!root || root->type != MPJ_OBJ) { mpj_free(root); return NULL; }
    if (!rows || (!rows->count && !rows->uses)) (void)mpj_drop(root, SH_PREFAB_MODS_KEY);
    else {
        arr = pm_rows_array(rows);
        if (!arr) { mpj_free(root); return NULL; }
        if (!mpj_set(root, SH_PREFAB_MODS_KEY, arr)) { mpj_free(root); return NULL; }
    }
    out = mpj_dump(root, out_len);
    mpj_free(root);
    return out;
}

int sh_prefab_mods_row_provides(const sh_modmanifest_list *rows, const char *name)
{
    size_t i, k;
    if (!rows || !name || !name[0]) return 0;
    for (i = 0; i < rows->count; i++) {
        const sh_modmanifest_row *row = &rows->rows[i];
        for (k = 0; k < row->name_count; k++)
            if (row->names[k] && !_stricmp(row->names[k], name)) return 1;
        if (row->pinned) {
            for (k = 0; k < row->unit_count; k++)
                if (pm_root_places(row->roots[k]) && pm_name_matches_root(name, row->salt, row->roots[k])) return 1;
        }
    }
    return 0;
}

const char *sh_prefab_mods_label(const sh_modmanifest_row *row)
{
    if (!row) return "";
    return sh_modmanifest_row_name(row)[0] ? row->name : row->salt;
}

typedef struct pm_buf { char *p; size_t n, cap; int bad; } pm_buf;

static void pm_put(pm_buf *b, const char *s, size_t n)
{
    if (b->bad) return;
    if (b->n + n + 1 > b->cap) {
        size_t want = b->cap ? b->cap * 2 : 256;
        char *g;
        while (want < b->n + n + 1) want *= 2;
        g = (char *)realloc(b->p, want);
        if (!g) { b->bad = 1; return; }
        b->p = g;
        b->cap = want;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
static void pm_puts(pm_buf *b, const char *s) { pm_put(b, s, strlen(s)); }
static void pm_put_str(pm_buf *b, const char *s)
{
    pm_put(b, "\"", 1);
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { char e[2] = { '\\', (char)c }; pm_put(b, e, 2); }
        else if (c < 0x20) { char e[8]; _snprintf_s(e, sizeof e, _TRUNCATE, "\\u%04x", c); pm_puts(b, e); }
        else pm_put(b, (const char *)&c, 1);
    }
    pm_put(b, "\"", 1);
}

/* The asset rule (modserve.h sh_modserve_row_served): SH_MODPUB_ROW_*. */
static int pm_row_state(const sh_modmanifest_row *row, char **cause)
{
    const sh_prefab_mods_ops *o = pm_ops();
    if (cause) *cause = NULL;
    return o->row_state ? o->row_state(row, cause) : SH_MODPUB_ROW_MISSING;
}

/* A pinned row (the units an imported prefab carries) whose every unit is in the content cache with all
 * its files: placing the prefab composes them. */
static int pm_pinned_here(const sh_modmanifest_row *row)
{
    size_t k;
    int complete = 0;
    if (!sh_modmanifest_row_is_stock(row) && sh_modserve_salt_area(row->salt)) return 1;
    if (!row->pinned || !row->unit_count) return 0;
    if (sh_cache_composed(row->build, &complete) && complete) return 1;
    for (k = 0; k < row->unit_count; k++) if (sh_cache_unit_state(row->units[k], NULL, NULL, NULL) != 1) return 0;
    return 1;
}

/* A local row served in the open map's context (its folder at the root), or a pinned row whose content is here. */
static int pm_installed(const sh_modmanifest_row *row)
{
    if (row->pinned) return pm_pinned_here(row);
    return pm_row_state(row, NULL) == SH_MODPUB_ROW_SERVED;
}

/* Whether placing can go on with the row. A local row must be served here. A pinned row's units must be here too,
 * unless the placement worker will prepare it: the worker takes what is absent from the Mod Store by hash and
 * verifies every file, as a map's load does. */
static int pm_place_available(const sh_modmanifest_row *row, int worker)
{
    if (!worker || !row->pinned) return pm_installed(row);
    return row->unit_count > 0;
}

static const char *pm_state_word(int state)
{
    return state == SH_MODPUB_ROW_SERVED ? "served" : state == SH_MODPUB_ROW_INCOMPLETE ? "incomplete" : "missing";
}

char *sh_prefab_mods_status_json(const sh_modmanifest_list *rows, size_t *missing_out)
{
    pm_buf b = { 0 };
    size_t i, missing = 0;
    char num[48];
    if (missing_out) *missing_out = 0;
    for (i = 0; rows && i < rows->count; i++)
        if (!pm_installed(&rows->rows[i])) missing++;
    _snprintf_s(num, sizeof num, _TRUNCATE, "{\"count\":%u,\"missing\":%u,\"mods\":[",
                (unsigned)(rows ? rows->count : 0), (unsigned)missing);
    pm_puts(&b, num);
    for (i = 0; rows && i < rows->count; i++) {
        const sh_modmanifest_row *r = &rows->rows[i];
        if (i) pm_puts(&b, ",");
        /* "id" is what the page names the mod by: the row's name (a player never sees a salt). */
        pm_puts(&b, "{\"id\":"); pm_put_str(&b, sh_modmanifest_row_name(r)[0] ? r->name : "an unnamed mod");
        pm_puts(&b, ",\"salt\":"); pm_put_str(&b, r->salt);
        pm_puts(&b, ",\"build\":"); pm_put_str(&b, r->build);
        _snprintf_s(num, sizeof num, _TRUNCATE, ",\"size\":%llu", r->size);
        pm_puts(&b, num);
        {
            char *cause = NULL;
            int st = r->pinned ? (pm_pinned_here(r) ? SH_MODPUB_ROW_SERVED : SH_MODPUB_ROW_MISSING) : pm_row_state(r, &cause);
            pm_puts(&b, st == SH_MODPUB_ROW_SERVED ? ",\"installed\":true" : ",\"installed\":false");
            pm_puts(&b, ",\"state\":"); pm_put_str(&b, pm_state_word(st));
            pm_puts(&b, ",\"cause\":"); pm_put_str(&b, cause ? cause : "");
            pm_puts(&b, "}");
            free(cause);
        }
    }
    pm_puts(&b, "]}");
    if (b.bad) { free(b.p); return NULL; }
    if (missing_out) *missing_out = missing;
    return b.p;
}

char *sh_prefab_mods_read_file(const char *path, size_t *len)
{
    FILE *f = NULL;
    long size;
    char *buf;
    size_t got;
    wchar_t *w;
    if (len) *len = 0;
    if (!path || !path[0] || !(w = sh_mb_wpath(path))) return NULL;
    if (_wfopen_s(&f, w, L"rb") != 0) f = NULL;
    free(w);
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 0 || size > (long)SH_PREFAB_MODS_FILE_MAX ||
        fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    buf = (char *)malloc((size_t)size + 1);
    if (!buf) { fclose(f); return NULL; }
    got = fread(buf, 1, (size_t)size, f);
    fclose(f);
    if (got != (size_t)size) { free(buf); return NULL; }
    buf[got] = 0;
    if (len) *len = got;
    return buf;
}

int sh_prefab_mods_write_file(const char *path, const char *data, size_t len)
{
    char *tmp;
    FILE *f = NULL;
    size_t put;
    wchar_t *wt, *wp;
    int ok = 0;
    if (!path || !path[0] || (!data && len)) return 0;
    tmp = sh_textf("%s.smp-%lu.tmp", path, GetCurrentProcessId());
    wt = tmp ? sh_mb_wpath(tmp) : NULL;
    free(tmp);
    wp = sh_mb_wpath(path);
    if (wt && wp && _wfopen_s(&f, wt, L"wb") == 0 && f) {
        put = len ? fwrite(data, 1, len, f) : 0;
        ok = fclose(f) == 0 && put == len && MoveFileExW(wt, wp, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        if (!ok) DeleteFileW(wt);
    }
    free(wt);
    free(wp);
    return ok;
}

/* Whether a file or folder exists at `path` (UTF-8). */
static int pm_exists(const char *path)
{
    wchar_t *w = sh_mb_wpath(path);
    int there = w && GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES;
    free(w);
    return there;
}

/* Every row's label, ", "-joined (malloc'd), or NULL. */
static char *pm_rows_text(const sh_modmanifest_list *rows)
{
    pm_buf b = { 0 };
    size_t i;
    pm_puts(&b, "");
    for (i = 0; rows && i < rows->count; i++) {
        if (i) pm_puts(&b, ", ");
        pm_puts(&b, sh_prefab_mods_label(&rows->rows[i]));
    }
    if (b.bad) { free(b.p); return NULL; }
    return b.p;
}

/* The view's members the block keeps outside "summary". */
static int pm_view_own_key(const char *key)
{
    return !strcmp(key, "desc") || !strcmp(key, SH_PREFAB_MODS_KEY) || !strcmp(key, "tags") ||
           !strcmp(key, "description") || !strcmp(key, "format") || !strcmp(key, "summary");
}

/* The rows of a view as the block carries them: each one a row reads is written as the row writer gives it; an
 * entry that does not read as a row is kept as it stands. NULL when out of memory. */
static mpj *pm_rows_current(const mpj *mods)
{
    mpj *out = mpj_new(MPJ_ARR);
    int i;
    for (i = 0; out && i < mods->n; i++) {
        sh_modmanifest_row row;
        size_t dl = 0, vl = 0;
        char *dump = mods->items[i] ? mpj_dump(mods->items[i], &dl) : NULL, *value = NULL;
        mpj *node = NULL;
        memset(&row, 0, sizeof row);
        if (dump && sh_modmanifest_parse_value(dump, dl, &row, NULL, 0)) {
            value = sh_modmanifest_format_value(&row, &vl);
            node = value ? mpj_parse(value, vl) : NULL;
            sh_modmanifest_row_free(&row);
        }
        if (!node && mods->items[i]) node = mpj_clone(mods->items[i]);
        free(dump);
        free(value);
        if (!node || !mpj_push(out, node)) { mpj_free(out); out = NULL; }
    }
    return out;
}

char *sh_prefab_mods_block_compose(const char *view, size_t len, const sh_modmanifest_list *rows, size_t *out_len)
{
    mpj *v = (view && len) ? mpj_parse(view, len) : NULL, *b, *summary, *node;
    const mpj *m;
    char *out = NULL;
    int i, ok;
    if (out_len) *out_len = 0;
    if (v && v->type != MPJ_OBJ) { mpj_free(v); v = NULL; }
    b = mpj_new(MPJ_OBJ);
    summary = mpj_new(MPJ_OBJ);
    if (!b || !summary) { mpj_free(b); mpj_free(summary); mpj_free(v); return NULL; }
    ok = mpj_set(b, "format", mpj_new_int(SH_PREFAB_BLOCK_FORMAT));
    m = v ? mpj_get(v, "desc") : NULL;
    node = (m && m->type == MPJ_STR) ? mpj_clone(m) : mpj_new_str("");
    ok = ok && node && mpj_set(b, SH_PREFAB_BLOCK_PART, node);   /* always written: it marks the block a prefab's */
    m = v ? mpj_get(v, "tags") : NULL;
    if (m && m->type == MPJ_ARR) {
        /* Tags are strings; anything else in a hand-edited view is left out. */
        node = mpj_new(MPJ_ARR);
        for (i = 0; node && i < m->n; i++)
            if (m->items[i] && m->items[i]->type == MPJ_STR && !mpj_push(node, mpj_clone(m->items[i]))) node = NULL;
    } else node = mpj_new(MPJ_ARR);
    ok = ok && node && mpj_set(b, "tags", node);
    if (rows) node = pm_rows_array(rows);
    else {
        m = v ? mpj_get(v, SH_PREFAB_MODS_KEY) : NULL;
        node = (m && m->type == MPJ_ARR) ? pm_rows_current(m) : mpj_new(MPJ_ARR);
    }
    ok = ok && node && mpj_set(b, SH_PREFAB_MODS_KEY, node);
    for (i = 0; ok && v && i < v->n; i++) {
        if (pm_view_own_key(v->keys[i])) continue;
        ok = mpj_set(summary, v->keys[i], mpj_clone(v->items[i]));
    }
    if (ok && summary->n) { ok = mpj_set(b, "summary", summary); summary = NULL; }
    if (ok) out = mpj_dump(b, out_len);
    mpj_free(summary);
    mpj_free(b);
    mpj_free(v);
    return out;
}

char *sh_prefab_mods_block_view(const char *block, size_t len, size_t *out_len)
{
    mpj *b, *v;
    const mpj *m, *s;
    char *out = NULL;
    int i, ok;
    if (out_len) *out_len = 0;
    b = (block && len) ? mpj_parse(block, len) : NULL;
    if (!b || b->type != MPJ_OBJ) { mpj_free(b); return NULL; }
    v = mpj_new(MPJ_OBJ);
    if (!v) { mpj_free(b); return NULL; }
    m = mpj_get(b, "description");
    ok = mpj_set(v, "desc", (m && m->type == MPJ_STR) ? mpj_clone(m) : mpj_new_str(""));
    m = mpj_get(b, "tags");
    ok = ok && mpj_set(v, "tags", (m && m->type == MPJ_ARR) ? mpj_clone(m) : mpj_new(MPJ_ARR));
    s = mpj_get(b, "summary");
    for (i = 0; ok && s && s->type == MPJ_OBJ && i < s->n; i++) {
        if (pm_view_own_key(s->keys[i])) continue;
        ok = mpj_set(v, s->keys[i], mpj_clone(s->items[i]));
    }
    m = mpj_get(b, SH_PREFAB_MODS_KEY);
    if (ok && m && m->type == MPJ_ARR && m->n) ok = mpj_set(v, SH_PREFAB_MODS_KEY, mpj_clone(m));
    if (ok) out = mpj_dump(v, out_len);
    mpj_free(v);
    mpj_free(b);
    return out;
}

/* Match the installer's regular sidecar check. Even an empty file is backed
 * up and retired on migration. Only the installer interprets its contents. */
static int pm_earlier_file(const char *path)
{
    const char *ext = path ? strrchr(path, '.') : NULL;
    if (!ext || _stricmp(ext, ".json")) return 0;
    char *name = sh_textf("%.*s.meta.json", (int)(ext - path), path);
    wchar_t *wide = name ? sh_mb_wpath(name) : NULL;
    DWORD attr = wide ? GetFileAttributesW(wide) : INVALID_FILE_ATTRIBUTES;
    free(wide);
    free(name);
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

char *sh_prefab_mods_view_of(const char *text, size_t len, int tail, const char *path, int *source, size_t *out_len)
{
    sh_prefab_block_span span;
    char *view = NULL;
    int found;
    if (source) *source = SH_PREFAB_META_NONE;
    if (out_len) *out_len = 0;
    found = (text && len) ? (tail ? sh_prefab_block_find_tail(text, len, &span) : sh_prefab_block_find(text, len, &span)) : 0;
    if (found == 1) view = sh_prefab_mods_block_view(text + span.value_at, span.value_len, out_len);
    if (view) {
        if (source) *source = SH_PREFAB_META_BLOCK;
        return view;
    }
    /* A <name>.meta.json sidecar or an earlier "snapmapPlus" block with no current block is reported, never read. */
    if (found != 1 && (pm_earlier_file(path) ||
                       (text && len && (tail ? sh_prefab_block_has_earlier_tail(text, len)
                                             : sh_prefab_block_has_earlier(text, len))))) {
        if (source) *source = SH_PREFAB_META_EARLIER;
        pm_logf("PREFABS: %s: " SH_PREFAB_EARLIER_TEXT, path ? path : "(prefab)");
    }
    return NULL;
}

/* Earlier format-3 prefabs omitted the campaign row. Recover only that row from the engine
 * text. An existing pin always wins, including when the local library has since changed. */
static int pm_missing_stock(const char *text, size_t len, sh_modmanifest_list *rows)
{
    size_t count, elen = 0;
    char **names = NULL;
    int failed = 0, result;
    if (!sh_modmanifest_stock_bound()) return 0;
    for (size_t i = 0; i < rows->count; i++)
        if (sh_modmanifest_row_is_stock(&rows->rows[i])) return 0;
    char *engine = sh_prefab_mods_strip_copy(text, len, &elen);
    if (!engine) return -1;
    count = sh_modmanifest_placed_names(engine, elen, &names, &failed);
    free(engine);
    result = failed ? -1 : pm_add_stock(rows, (const char *const *)names, count);
    sh_modmanifest_names_free(names, count);
    return result;
}

int sh_prefab_mods_rows_of(const char *text, size_t len, const char *path, sh_modmanifest_list *out)
{
    size_t vlen = 0;
    int source = SH_PREFAB_META_NONE, n;
    char *view = sh_prefab_mods_view_of(text, len, 0, path, &source, &vlen);
    if (out) memset(out, 0, sizeof *out);
    if (source == SH_PREFAB_META_EARLIER) { free(view); return SH_PREFAB_ROWS_EARLIER; }
    n = sh_prefab_mods_view_rows(view, vlen, out);
    free(view);
    if (n >= 0 && pm_missing_stock(text, len, out) < 0) {
        sh_modmanifest_list_free(out);
        return -1;
    }
    return n < 0 ? n : (int)out->count;
}

char *sh_prefab_mods_embed(const char *text, size_t len, const char *view, size_t view_len,
                           const sh_modmanifest_list *rows, size_t *out_len)
{
    size_t blen = 0;
    char *block, *out;
    if (out_len) *out_len = 0;
    block = sh_prefab_mods_block_compose(view, view_len, rows, &blen);
    if (!block) return NULL;
    out = sh_prefab_block_put(text, len, block, blen, out_len);
    free(block);
    return out;
}

char *sh_prefab_mods_strip_copy(const char *text, size_t len, size_t *out_len)
{
    char *copy;
    if (out_len) *out_len = 0;
    if (!text) return NULL;
    copy = (char *)malloc(len + 1);
    if (!copy) return NULL;
    memcpy(copy, text, len);
    copy[len] = 0;
    len = sh_prefab_block_strip(copy, len);
    len = sh_prefab_block_strip_comments(copy, len);
    if (out_len) *out_len = len;
    return copy;
}

/* The view of the block a text carries, for a caller that just wrote it. */
static char *pm_view_in(const char *text, size_t len)
{
    sh_prefab_block_span span;
    if (sh_prefab_block_find(text, len, &span) != 1) return NULL;
    return sh_prefab_mods_block_view(text + span.value_at, span.value_len, NULL);
}

int sh_prefab_mods_record(const char *text, size_t len, const char *path, char **view_out)
{
    sh_modmanifest_list rows;
    char *engine, *next, *list;
    size_t elen = 0, nlen = 0;
    int n;
    if (view_out) *view_out = NULL;
    if (!path || !path[0] || !text || !len) return -1;
    engine = sh_prefab_mods_strip_copy(text, len, &elen);
    if (!engine) return -1;
    /* The serialized selection and its dependencies are written together as plain JSON. */
    n = sh_prefab_mods_closure(engine, elen, &rows);
    if (n < 0) {
        pm_logf("PREFABS: %s: the prefab's required content could not be read", path);
        free(engine);
        return -1;
    }
    next = sh_prefab_mods_embed(engine, elen, NULL, 0, &rows, &nlen);
    free(engine);
    if (!next || !sh_prefab_mods_write_file(path, next, nlen)) {
        pm_logf("PREFABS: %s: %s; the prefab's %d mod(s) were not recorded", path,
                next ? "the file could not be written" : "the file is not a JSON object", n);
        free(next);
        sh_modmanifest_list_free(&rows);
        return -1;
    }
    list = pm_rows_text(&rows);
    pm_logf("PREFABS: %s records %d mod(s)%s%s", path, n, n ? ": " : "", list ? list : "");
    free(list);
    if (view_out) *view_out = pm_view_in(next, nlen);
    free(next);
    sh_modmanifest_list_free(&rows);
    return n;
}

char *sh_prefab_mods_module_file(const char *prefab, size_t len, const char *summary, size_t *out_len, char **view_out,
                                 int *count)
{
    sh_modmanifest_list rows;
    char *out;
    int n;
    if (out_len) *out_len = 0;
    if (view_out) *view_out = NULL;
    n = sh_prefab_mods_closure(prefab, len, &rows);
    if (count) *count = n < 0 ? 0 : n;
    if (n < 0) return NULL;
    out = sh_prefab_mods_embed(prefab, len, summary, summary ? strlen(summary) : 0, &rows, out_len);
    sh_modmanifest_list_free(&rows);
    if (out && view_out) *view_out = pm_view_in(out, out_len ? *out_len : strlen(out));
    return out;
}

int sh_prefab_mods_meta_write(const char *body, size_t len, const char *path)
{
    mpj *b = NULL, *v = NULL;
    const mpj *m;
    char *text, *view, *nview = NULL, *next = NULL;
    size_t tlen = 0, vlen = 0, nvlen = 0, nlen = 0;
    int source = 0, ok = 0, i;
    if (!path || !path[0]) return -1;
    text = sh_prefab_mods_read_file(path, &tlen);
    if (!text || !tlen) { free(text); return -1; }
    view = sh_prefab_mods_view_of(text, tlen, 0, path, &source, &vlen);
    if (source == SH_PREFAB_META_EARLIER) {
        /* Its details live in a sidecar that is not read: nothing is written, so they are not lost. */
        free(text);
        free(view);
        return -1;
    }
    v = view ? mpj_parse(view, vlen) : NULL;
    if (!v || v->type != MPJ_OBJ) { mpj_free(v); v = mpj_new(MPJ_OBJ); }
    if (body && len) b = mpj_parse(body, len);
    if (v) {
        m = (b && b->type == MPJ_OBJ) ? mpj_get(b, "desc") : NULL;
        ok = mpj_set(v, "desc", (m && m->type == MPJ_STR) ? mpj_clone(m) : mpj_new_str(""));
        m = (b && b->type == MPJ_OBJ) ? mpj_get(b, "tags") : NULL;
        if (m && m->type == MPJ_ARR) {
            mpj *tags = mpj_new(MPJ_ARR);
            for (i = 0; tags && i < m->n; i++)
                if (m->items[i] && m->items[i]->type == MPJ_STR && !mpj_push(tags, mpj_clone(m->items[i]))) tags = NULL;
            ok = ok && tags && mpj_set(v, "tags", tags);
        } else ok = ok && mpj_set(v, "tags", mpj_new(MPJ_ARR));
        if (ok) nview = mpj_dump(v, &nvlen);
    }
    if (nview) next = sh_prefab_mods_embed(text, tlen, nview, nvlen, NULL, &nlen);
    ok = next && sh_prefab_mods_write_file(path, next, nlen);
    mpj_free(b);
    mpj_free(v);
    free(text); free(view); free(nview); free(next);
    return ok ? 1 : -1;
}

typedef struct pm_known_ctx { const sh_modmanifest_list *rows; int (*known)(const char *); } pm_known_ctx;

/* The module guard's question with the prefab's rows: a module a row
 * provides is a mod (resolved below), not a missing room. */
static int pm_known(void *ctx, const char *name)
{
    pm_known_ctx *k = (pm_known_ctx *)ctx;
    if (sh_prefab_mods_row_provides(k->rows, name)) return 1;
    return k->known ? k->known(name) : -1;
}

/* Activate the rows' bundles for the open map. A mod whose objects the prefab places, or whose files those objects
 * need, enters the map as placed objects do (the save writes its row from what the map places). A mod the prefab
 * uses map-wide (its row names the map root) is used map-wide by the open map too. Main thread. */
static void pm_prepare(const sh_modmanifest_list *rows, const char *name)
{
    const sh_prefab_mods_ops *o = pm_ops();
    size_t i;
    if (!rows || !rows->count) return;
    /* Each row through the build that serves it (the asset rule). */
    if (o->activate) (void)o->activate(rows);
    for (i = 0; i < rows->count; i++) {
        const sh_modmanifest_row *r = &rows->rows[i];
        const char *label = sh_prefab_mods_label(r);
        char *note = NULL, *line;
        int a;
        if (!r->uses_map) continue;   /* what the map places carries it */
        if (o->listed && o->listed(r) > 0) continue;
        if (!o->use_map) continue;
        a = o->use_map(r, &note);
        /* Added: the Mods tab shows the map's new row; nothing to say. */
        if (a > 0) pm_logf("PREFABS: prefab %s: %s added to the map's mods", name && name[0] ? name : "prefab", label);
        else if (a < 0) {
            line = sh_textf("Prefab %s uses %s, which could not be added to this map%s%s.",
                            name && name[0] ? name : "prefab", label, note && note[0] ? ": " : "", note ? note : "");
            if (line) { pm_print(line); pm_logf("PREFABS: %s", line); }
            free(line);
        }
        free(note);
    }
}

typedef struct pm_preparation {
    HANDLE thread;
    int seq;
    int editor;
    sh_modmanifest_list rows;
    char *why;
} pm_preparation;

static SRWLOCK g_prepare_lock = SRWLOCK_INIT;
static pm_preparation *g_preparing;
static int g_prepare_seq, g_ready_seq;
static int g_ready_editor;

static DWORD WINAPI pm_prepare_files(void *context)
{
    pm_preparation *job = (pm_preparation *)context;
    if (!sh_cache_prepare_prefab(&job->rows, NULL, &job->why)) return 0;
    for (size_t i = 0; i < job->rows.count; i++) {
        if (sh_modserve_row_build(&job->rows.rows[i], NULL)) continue;
        (void)sh_modserve_row_served_for(&job->rows.rows[i], "prefab", &job->why);
        return 0;
    }
    return 1;
}

static void pm_preparation_free(pm_preparation *job)
{
    if (job->thread) CloseHandle(job->thread);
    sh_modmanifest_list_free(&job->rows);
    free(job->why);
    free(job);
}

static int pm_start_preparation(sh_modmanifest_list *rows, int editor, int *seq, char **cause)
{
    pm_preparation *job = calloc(1, sizeof *job);
    int result = -1;
    if (!job) { pm_msg(cause, "Snapmap+ ran out of memory"); return -1; }
    AcquireSRWLockExclusive(&g_prepare_lock);
    if (g_preparing && WaitForSingleObject(g_preparing->thread, 0) == WAIT_OBJECT_0) {
        pm_preparation_free(g_preparing);
        g_preparing = NULL;
    }
    if (g_preparing) {
        pm_msg(cause, "another prefab is being prepared");
    } else {
        job->rows = *rows;
        memset(rows, 0, sizeof *rows);
        job->editor = editor;
        job->thread = CreateThread(NULL, 0, pm_prepare_files, job, 0, NULL);
        if (job->thread) {
            g_prepare_seq = g_prepare_seq == INT_MAX ? 1 : g_prepare_seq + 1;
            *seq = job->seq = g_prepare_seq;
            g_ready_seq = 0;
            g_preparing = job;
            job = NULL;
            result = SH_PREFAB_MODS_HELD;
        } else pm_msg(cause, "Snapmap+ could not start preparing its mod content");
    }
    ReleaseSRWLockExclusive(&g_prepare_lock);
    if (job) pm_preparation_free(job);
    return result;
}

static int pm_poll(int seq, char **msg)
{
    const sh_prefab_mods_ops *o = pm_ops();
    pm_preparation *job;
    DWORD code = 0;
    int result = 0;
    AcquireSRWLockExclusive(&g_prepare_lock);
    job = g_preparing;
    if (job && job->seq == seq) {
        if (WaitForSingleObject(job->thread, 0) == WAIT_TIMEOUT) result = SH_PREFAB_MODS_HELD;
        else {
            if (o->editor_context && o->editor_context() != job->editor)
                pm_msg(msg, SH_PREFAB_MAP_CHANGED);
            else if (GetExitCodeThread(job->thread, &code) && code == 1) {
                g_ready_seq = job->seq;
                g_ready_editor = job->editor;
                result = SH_PREFAB_MODS_PLACE;
            }
            else pm_msg(msg, "The prefab could not be placed: %s.", job->why ? job->why : "its content could not be prepared");
            g_preparing = NULL;
            pm_preparation_free(job);
        }
    }
    ReleaseSRWLockExclusive(&g_prepare_lock);
    return result;
}

int sh_prefab_mods_poll(int seq) { return pm_poll(seq, NULL); }

/* The refusal of a prefab whose content is not here and will not be prepared (a local row's mod is not installed,
 * or nothing can fetch a pinned row's units): console line, toast, the tab's message. */
static void pm_refuse_absent(const char *name, const sh_modmanifest_list *rows, int worker, char **msg)
{
    const sh_prefab_mods_ops *o = pm_ops();
    pm_buf b = { 0 };
    size_t i, n = 0;
    for (i = 0; i < rows->count; i++) {
        if (pm_place_available(&rows->rows[i], worker)) continue;
        pm_puts(&b, n ? ", " : "");
        pm_puts(&b, sh_prefab_mods_label(&rows->rows[i]));
        n++;
    }
    if (b.bad || !n) pm_msg(msg, "This prefab needs mod content. Use Import in the Prefabs tab to open the author's prefab ZIP.");
    else pm_msg(msg, "This prefab needs content from %s. Use Import in the Prefabs tab to open the author's prefab ZIP.", b.p);
    free(b.p);
    if (msg && *msg) { pm_print(*msg); pm_logf("PREFABS: prefab %s: %s", name && name[0] ? name : "prefab", *msg); }
    if (o->toast && msg && *msg) o->toast(*msg);
}

/* Only a placed entity's inherit is a palette key. Module names and strings in its editable properties are not. */
static int pm_palette(const char *text, size_t len, const sh_modmanifest_list *rows, const sh_modmanifest_list *all, char **cause)
{
    mpj *doc = text ? mpj_parse(text, len) : NULL;
    const mpj *entities = mpj_get(doc, "entities");
    const char **names = NULL, *missing = NULL;
    char (*hashes)[SH_MODMANIFEST_HASH_CAP] = NULL;
    int n = sh_modmanifest_listing(rows, NULL, 0, &hashes), count = 0, ok = 0;
    if (!doc || !entities || entities->type != MPJ_ARR || n < 0 ||
        (entities->n && !(names = calloc((size_t)entities->n, sizeof *names)))) goto done;
    for (int i = 0; entities && i < entities->n; i++) {
        const mpj *key = mpj_get(mpj_get(entities->items[i], "entityDef"), "inherit");
        if (!key || key->type != MPJ_STR) continue;
        if (strchr(key->text, '\\')) {
            size_t quoted_len;
            char *quoted = mpj_dump(key, &quoted_len);
            int decoded = quoted && sh_native_json_decode_string(quoted, quoted_len, key->text, strlen(key->text) + 1, NULL);
            free(quoted);
            if (!decoded) goto done;
        }
        if (!_strnicmp(key->text, "mods/", 5) || sh_prefab_mods_row_provides(rows, key->text))
            names[count++] = key->text;
    }
    if (sh_modserve_prefab_files(hashes, n) < 0) goto done;
    sh_modserve_prepare_prefab_actors(text, len, all);
    ok = sh_modserve_prefab_rows(names, (size_t)count, &missing);
    if (!ok) {
        sh_modserve_finish_prefab_actors(NULL, 0);
        pm_msg(cause, "the editor could not load the palette row for %s", missing ? missing : "a mod object");
        (void)sh_modserve_prefab_files(NULL, 0);
    }
done:
    if (!ok && cause && !*cause) pm_msg(cause, "Snapmap+ could not prepare the prefab's editor rows");
    free(hashes);
    free(names);
    mpj_free(doc);
    return ok;
}

static int pm_join_pinned(const char *text, size_t len, const sh_modmanifest_list *pinned, const sh_modmanifest_list *all,
                          int editor, int *seq, char **cause)
{
    sh_modmanifest_list cur, use;
    char **names = NULL;
    size_t i, k, c, n = 0, cap = 0;
    int r = 1;
    memset(&use, 0, sizeof use);
    (void)sh_modmanifest_current(&cur);
    for (i = 0; i < pinned->count && r > 0; i++) {
        const sh_modmanifest_row *p = &pinned->rows[i];
        int other = 0, same = 0, cur_pinned = 0;
        size_t other_idx = 0;
        for (c = 0; c < cur.count; c++) {
            if (strcmp(cur.rows[c].salt, p->salt)) continue;
            if (!strcmp(cur.rows[c].build, p->build)) same = 1;
            else { other = 1; other_idx = c; cur_pinned = cur.rows[c].pinned; }
        }
        if (other && !same && sh_modmanifest_row_is_stock(p)) {
            sh_modmanifest_row joined = {0};
            if (!sh_modmanifest_stock_union(&cur.rows[other_idx], p, &joined)) { r = -1; break; }
            r = sh_modmanifest_list_add(&use, &joined) ? 1 : -1;
            sh_modmanifest_row_free(&joined);
            continue;
        }
        if (other && !same) {
            /* one version per map: the map's version takes the prefab's objects only when it carries them all */
            int carries = 1;
            size_t checked = 0;
            for (k = 0; k < p->name_count && carries; k++) {
                checked++;
                carries = cur_pinned ? pm_row_carries_root(&cur.rows[other_idx], p->names[k])
                                     : sh_modserve_root_carries(p->salt, p->names[k]) == 1;
            }
            if (p->pinned) {
                for (k = 0; k < p->unit_count && carries; k++) {
                    if (!pm_root_places(p->roots[k])) continue;
                    checked++;
                    carries = cur_pinned ? pm_row_carries_root(&cur.rows[other_idx], p->roots[k])
                                         : sh_modserve_root_carries(p->salt, p->roots[k]) == 1;
                }
            }
            if (!checked && cur_pinned) carries = 0;
            if (carries) { pm_logf("PREFABS: %s: the map's own version serves the prefab's objects", sh_prefab_mods_label(p)); continue; }
            pm_msg(cause, "this map uses another version of %s than the one the prefab carries", sh_prefab_mods_label(p));
            r = -1;
            break;
        }
        if (!sh_modmanifest_list_add(&use, p)) { pm_msg(cause, "Snapmap+ ran out of memory"); r = -1; break; }
        for (k = 0; k < p->name_count; k++) {
            if (n == cap) {
                size_t next = cap ? cap * 2 : 16;
                char **g = (char **)realloc(names, next * sizeof *g);
                if (!g) { r = -1; break; }
                names = g;
                cap = next;
            }
            names[n++] = p->names[k];
        }
        if (p->pinned && r > 0) {
            for (k = 0; k < p->unit_count; k++) {
                if (!pm_root_places(p->roots[k])) continue;
                if (n == cap) {
                    size_t next = cap ? cap * 2 : 16;
                    char **g = (char **)realloc(names, next * sizeof *g);
                    if (!g) { r = -1; break; }
                    names = g;
                    cap = next;
                }
                names[n++] = p->roots[k];
            }
        }
    }
    if (r > 0 && use.count) {
        int cold = 0;
        /* Not composed yet, or composed with stand-ins for units that were absent: the worker prepares it. */
        for (i = 0; i < use.count && !cold; i++) {
            int complete = 0;
            cold = !sh_cache_composed(use.rows[i].build, &complete) || !complete || !sh_modserve_row_build(&use.rows[i], NULL);
        }
        if (cold && seq) {
            sh_cache_note_rows(&use, names, n);
            r = pm_start_preparation(&use, editor, seq, cause);
            goto done;
        }
        sh_cache_on_load(&use, names, n);
        if (!pm_palette(text, len, &use, all, cause)) { r = -1; goto done; }
        for (i = 0; i < use.count && r > 0; i++) {
            const sh_modmanifest_row *row = &use.rows[i];
            if (sh_modmanifest_row_is_stock(row)) {
                int replaced = sh_modmanifest_current_replace_pinned(row->salt, row);
                if (replaced < 0) r = -1;
                if (replaced) continue;
            }
            if (sh_modmanifest_current_add_row(row) < 0) r = -1;
        }
        if (r > 0) {
            (void)sh_modscope_refresh("prefab");
            pm_logf("PREFABS: %u row(s) of the prefab's own content joined the map", (unsigned)use.count);
        } else {
            (void)sh_modserve_prefab_files(NULL, 0);
            sh_modserve_finish_prefab_actors(NULL, 0);
            pm_msg(cause, "Snapmap+ ran out of memory");
        }
    } else if (r > 0) sh_modserve_prepare_prefab_actors(text, len, all);
done:
    free(names);
    sh_modmanifest_list_free(&use);
    sh_modmanifest_list_free(&cur);
    return r;
}
static int pm_resolve_in_map(const char *text, size_t len, const sh_modmanifest_list *rows, const char *name,
                             int editor, int *seq, char **msg)
{
    const sh_prefab_mods_ops *o = pm_ops();
    size_t i, missing = 0;
    int r;
    if (seq) *seq = 0;
    if (msg) *msg = NULL;
    if (o->editor_context && (!editor || editor != o->editor_context())) {
        pm_msg(msg, SH_PREFAB_MAP_CHANGED);
        return SH_PREFAB_MODS_REFUSED;
    }
    if (!rows || !rows->count) {
        sh_modserve_prepare_prefab_actors(text, len, rows);
        return SH_PREFAB_MODS_PLACE;
    }
    /* Rows resolve in the open map's own context. A module prefab whose room no row provides and the palette
     * lacks (DLC the player does not own) cannot be installed. */
    if (text && sh_mp_is_module_file(text, len)) {
        sh_mp_summary sum;
        sh_mp_module_check check;
        pm_known_ctx k;
        char err[256];
        size_t elen = 0;
        char *engine = sh_prefab_mods_strip_copy(text, len, &elen);
        memset(&sum, 0, sizeof sum);
        if (engine && sh_mp_inspect(engine, elen, &sum, err, (int)sizeof err)) {
            k.rows = rows;
            k.known = o->module_known;
            if (sh_mp_check_modules(&sum, pm_known, &k, &check) > 0) {
                char line[1200], toast[600];
                sh_mp_missing_console_line(&check, line, sizeof line);
                pm_print(line);
                pm_logf("PREFABS: placement of '%s' refused: %s", name ? name : "", line);
                sh_mp_missing_toast(&check, toast, sizeof toast);
                pm_msg(msg, "%s", toast);
                sh_mp_summary_free(&sum);
                free(engine);
                return SH_PREFAB_MODS_NEEDS_MODULE;
            }
            sh_mp_summary_free(&sum);
        }
        free(engine);
    }
    /* Every local row is a folder here; a pinned row's units are here or the worker prepares them. */
    int worker = seq && !o->use_pinned;
    for (i = 0; i < rows->count; i++) if (!pm_place_available(&rows->rows[i], worker)) missing++;
    if (missing) {
        pm_refuse_absent(name, rows, worker, msg);
        return SH_PREFAB_MODS_REFUSED;
    }
    {
        /* The pinned rows join the open map composed; the local rows are activated. */
        sh_modmanifest_list pinned, local;
        char *why = NULL;
        memset(&pinned, 0, sizeof pinned);
        memset(&local, 0, sizeof local);
        for (i = 0; i < rows->count; i++)
            (void)sh_modmanifest_list_add(rows->rows[i].pinned ? &pinned : &local, &rows->rows[i]);
        r = !pinned.count ? 1 : o->use_pinned ? o->use_pinned(&pinned, &why) : pm_join_pinned(text, len, &pinned, rows, editor, seq, &why);
        if (r == SH_PREFAB_MODS_HELD) {
            pm_msg(msg, "Preparing mod content for %s.", name && name[0] ? name : "the prefab");
            sh_modmanifest_list_free(&pinned);
            sh_modmanifest_list_free(&local);
            return r;
        }
        if (r < 0) {
            pm_msg(msg, "Prefab %s was not placed: %s.", name && name[0] ? name : "prefab",
                   why ? why : "its mod content cannot be used in this map");
            if (msg && *msg) { pm_print(*msg); pm_logf("PREFABS: %s", *msg); }
            free(why);
            sh_modmanifest_list_free(&pinned);
            sh_modmanifest_list_free(&local);
            return SH_PREFAB_MODS_REFUSED;
        }
        free(why);
        pm_prepare(&local, name);
        if (!pinned.count || o->use_pinned) sh_modserve_prepare_prefab_actors(text, len, rows);
        sh_modmanifest_list_free(&pinned);
        sh_modmanifest_list_free(&local);
    }
    return SH_PREFAB_MODS_PLACE;
}

int sh_prefab_mods_resolve_main(const char *text, size_t len, const sh_modmanifest_list *rows, const char *name,
                                int *seq, char **msg)
{
    const sh_prefab_mods_ops *o = pm_ops();
    return pm_resolve_in_map(text, len, rows, name, o->editor_context ? o->editor_context() : 0, seq, msg);
}

int sh_prefab_mods_valid_name(const char *name) { return sh_prefab_block_valid_name(name); }

/* An ANSI console argument as UTF-8 (malloc'd), or NULL. */
static char *pm_acp_to_utf8(const char *acp)
{
    int n;
    wchar_t *wide;
    char *out;
    if (!acp || !acp[0] || (n = MultiByteToWideChar(CP_ACP, 0, acp, -1, NULL, 0)) <= 0) return NULL;
    if (!(wide = (wchar_t *)malloc((size_t)n * sizeof *wide))) return NULL;
    if (!MultiByteToWideChar(CP_ACP, 0, acp, -1, wide, n)) { free(wide); return NULL; }
    out = sh_mb_utf8(wide);
    free(wide);
    return out;
}



/* What the ZIP carries as <name>.json: the file's bytes, unless its block has
 * to be written for the rows the ZIP carries. */
typedef struct pm_export_ctx {
    const char *text;
    size_t len;
    const char *view;
    size_t view_len;
    int rewrite;   /* no block, or rows found by the closure */
} pm_export_ctx;

static char *pm_export_text(void *ctx, const sh_modmanifest_list *rows, int moved, size_t *len)
{
    pm_export_ctx *x = (pm_export_ctx *)ctx;
    char *out;
    if (!x->rewrite && !moved) {
        out = (char *)malloc(x->len + 1);
        if (!out) return NULL;
        memcpy(out, x->text, x->len);
        out[x->len] = 0;
        *len = x->len;
        return out;
    }
    return sh_prefab_mods_embed(x->text, x->len, x->view, x->view_len, rows, len);
}

int sh_prefab_mods_export(const char *prefab_path, const char *name, const char *zip_utf8,
                          char **msg)
{
    modexport_stats st;
    sh_modmanifest_list rows;
    pm_export_ctx x;
    char *text, *view, *cause = NULL;
    size_t len = 0, vlen = 0;
    int n, ok, source = 0;
    const char *nm = name && name[0] ? name : "prefab";
    if (msg) *msg = NULL;
    if (!zip_utf8 || !zip_utf8[0]) { pm_msg(msg, "Prefab %s was not exported: no ZIP was named.", nm); return -1; }
    if (!modexport_is_zip_path(zip_utf8)) { pm_msg(msg, "Prefab %s was not exported: the file must end in .zip.", nm); return -1; }
    text = sh_prefab_mods_read_file(prefab_path, &len);
    if (!text || !len) { free(text); pm_msg(msg, "Prefab %s was not exported: its file could not be read.", nm); return -1; }
    view = sh_prefab_mods_view_of(text, len, 0, prefab_path, &source, &vlen);
    memset(&rows, 0, sizeof rows);
    n = source == SH_PREFAB_META_EARLIER ? SH_PREFAB_ROWS_EARLIER : sh_prefab_mods_view_rows(view, vlen, &rows);
    if (n == SH_PREFAB_ROWS_EARLIER) {
        sh_modmanifest_list_free(&rows);
        free(text);
        free(view);
        pm_msg(msg, "Prefab %s was not exported: it was saved by an earlier Snapmap+; run the Snapmap+ installer to "
               "update it.", nm);

        pm_logf("PREFABS: export %s refused: %s", zip_utf8, msg && *msg ? *msg : "an earlier version");
        return -1;
    }
    memset(&x, 0, sizeof x);
    x.text = text;
    x.len = len;
    x.view = view;
    x.view_len = vlen;
    x.rewrite = source != SH_PREFAB_META_BLOCK;
    if (!n) {
        /* An unrecorded prefab can still name a mod or campaign asset. */
        n = sh_prefab_mods_closure(text, len, &rows);
        if (n > 0) x.rewrite = 1;
    } else if (n > 0) {
        n = pm_missing_stock(text, len, &rows);
        if (n > 0) x.rewrite = 1;
    }
    if (n < 0) {
        pm_msg(msg, "Prefab %s was not exported: its required content could not be read.", nm);
        sh_modmanifest_list_free(&rows);
        free(text);
        free(view);
        return -1;
    }
    ok = modexport_write_prefab(nm, text, len, &rows, pm_export_text, &x, zip_utf8, &st, &cause);
    if (ok) {
        if (st.bundles)
            pm_msg(msg, "Exported prefab %s with %u mod%s to %s (%llu KB).", nm, st.bundles, st.bundles == 1 ? "" : "s",
                   zip_utf8, (st.zip_bytes + 1023) / 1024);
        else pm_msg(msg, "Exported prefab %s to %s; it uses no mods.", nm, zip_utf8);
        pm_logf("PREFABS: export %s: %u bundle(s), %u file(s) carried, %u entries, %llu byte(s)%s in %.0f ms",
                zip_utf8, st.bundles, st.files, st.entries, st.zip_bytes,
                x.rewrite ? " (its block written for the export)" : "", st.ms);
    } else {
        /* A cause that is a sentence of its own follows a full stop. */
        const char *why = cause ? cause : "out of memory";
        if (why[0] >= 'A' && why[0] <= 'Z') pm_msg(msg, "Prefab %s was not exported. %s", nm, why);
        else pm_msg(msg, "Prefab %s was not exported: %s.", nm, why);
        pm_logf("PREFABS: export %s refused: %s", zip_utf8, why);
    }
    free(cause);
    sh_modmanifest_list_free(&rows);
    free(text);
    free(view);
    return ok ? 1 : -1;
}

/* The source's file name without its folder and extension (malloc'd), or NULL. */
static char *pm_file_stem(const char *path)
{
    const char *base = path, *p;
    size_t n;
    for (p = path; *p; p++) if (*p == '\\' || *p == '/') base = p + 1;
    n = strlen(base);
    if (n > 4 && !_stricmp(base + n - 4, ".zip")) n -= 4;
    else if (n > 5 && !_stricmp(base + n - 5, ".json")) n -= 5;
    return sh_textn(base, n);
}

static int pm_same_bytes(const char *path, const char *data, size_t len)
{
    size_t have = 0;
    char *disk = sh_prefab_mods_read_file(path, &have);
    int same = disk && have == len && !memcmp(disk, data, len);
    free(disk);
    return same;
}

/* Add the prefab to the library first. A failed cache import removes a newly added file. */
typedef struct pm_import_ctx {
    const char *src;          /* the export's path, for its file name */
    const char *dir;          /* the library, with a trailing separator */
    char *const *given;       /* the .json's name (modexport fills it before this step) */
    char *name;               /* its name in the library (malloc'd) */
    char *path;               /* its file (malloc'd); for PM_IMPORT_TAKEN the sentence */
    int result;               /* 1 written, 0 the same prefab is there already */
    int refused;              /* PM_IMPORT_* when this step refused the import */
} pm_import_ctx;

enum { PM_IMPORT_TAKEN = 1, PM_IMPORT_UNWRITTEN };

/* The importer's rows (the block's; a sidecar-form prefab refuses the import), after the prefab is in the
 * library under the .json's name, else the source's file name, else a plain one, with " (N)" when taken. */
static int pm_import_rows(void *ctx, const char *prefab, size_t len, sh_modmanifest_list *rows)
{
    pm_import_ctx *c = (pm_import_ctx *)ctx;
    char *given = NULL;
    int n, k;
    n = sh_prefab_mods_rows_of(prefab, len, NULL, rows);
    if (n == SH_PREFAB_ROWS_EARLIER) return -2;
    if (n < 0) return -1;
    if (c->given && *c->given && sh_prefab_mods_valid_name(*c->given)) given = sh_text(*c->given);
    if (!given && (given = pm_file_stem(c->src)) != NULL && !sh_prefab_mods_valid_name(given)) { free(given); given = NULL; }
    if (!given && !(given = sh_text("Imported prefab"))) { c->refused = PM_IMPORT_UNWRITTEN; return -1; }
    c->result = -1;
    /* The first free "<name>", "<name> (2)", ...: a folder holds finitely
     * many files, so one is free. */
    for (k = 1; c->result < 0; k++) {
        free(c->name);
        free(c->path);
        c->name = k == 1 ? sh_text(given) : sh_textf("%s (%d)", given, k);
        c->path = c->name ? sh_textf("%s%s.json", c->dir, c->name) : NULL;
        if (!c->name || !c->path) break;
        if (!pm_exists(c->path)) c->result = 1;
        else if (pm_same_bytes(c->path, prefab, len)) c->result = 0;
    }
    free(given);
    if (c->result < 0) {
        c->refused = PM_IMPORT_UNWRITTEN;
        return -1;
    }
    if (c->result == 1 && !sh_prefab_mods_write_file(c->path, prefab, len)) {
        c->refused = PM_IMPORT_UNWRITTEN;
        return -1;
    }
    return n < 0 ? 0 : n;
}

static void pm_remove_file(const char *path)
{
    wchar_t *w = sh_mb_wpath(path);
    if (w) { DeleteFileW(w); free(w); }
}

int sh_prefab_mods_import(const char *src_utf8, const char *prefabs_dir, char **name_out, char **msg)
{
    const sh_prefab_mods_ops *o = pm_ops();
    modexport_stats st;
    sh_modmanifest_list rows;
    pm_import_ctx c;
    char *text = NULL, *given = NULL, *dir, *cause = NULL;
    pm_buf extra = { 0 };
    size_t len = 0, i, absent = 0, dl;
    int result;
    if (name_out) *name_out = NULL;
    if (msg) *msg = NULL;
    if (!src_utf8 || !src_utf8[0] || !prefabs_dir || !prefabs_dir[0]) { pm_msg(msg, "No file was named."); return -1; }
    dl = strlen(prefabs_dir);
    dir = dl && prefabs_dir[dl - 1] != '\\' && prefabs_dir[dl - 1] != '/' ? sh_textf("%s\\", prefabs_dir) : sh_text(prefabs_dir);
    if (!dir) { pm_msg(msg, "The prefab was not imported: Snapmap+ ran out of memory."); return -1; }
    {
        wchar_t *wd = sh_mb_wpath(dir);
        if (wd) { CreateDirectoryW(wd, NULL); free(wd); }
    }
    memset(&c, 0, sizeof c);
    c.src = src_utf8;
    c.dir = dir;
    c.given = &given;
    c.result = -1;
    if (!modexport_read_prefab(src_utf8, pm_import_rows, &c, &text, &len, &given, &st, &cause)) {
        const char *why = cause ? cause : "out of memory";
        if (c.refused == PM_IMPORT_UNWRITTEN)
            pm_msg(msg, "The prefab was not imported: %s could not be written.", c.path ? c.path : "its file");
        else if (why[0] >= 'A' && why[0] <= 'Z') pm_msg(msg, "The prefab was not imported. %s", why);
        else pm_msg(msg, "The prefab was not imported: %s.", why);
        /* Its content did not arrive: the prefab written for it goes too. */
        if (!c.refused && c.result == 1 && c.path) pm_remove_file(c.path);
        pm_logf("PREFABS: import %s refused: %s", src_utf8, msg && *msg ? *msg : why);
        free(cause); free(given); free(dir); free(c.name); free(c.path);
        return -1;
    }
    if (name_out) { *name_out = c.name; c.name = NULL; }
    /* A JSON file can name content that did not come with it. */
    pm_puts(&extra, "");
    if (sh_prefab_mods_rows_of(text, len, NULL, &rows) > 0) {
        for (i = 0; i < rows.count; i++) {
            if (pm_installed(&rows.rows[i])) continue;
            pm_puts(&extra, absent ? ", " : " Missing content from ");
            pm_puts(&extra, sh_prefab_mods_label(&rows.rows[i]));
            absent++;
        }
        if (absent) pm_puts(&extra, ". Use Import in the Prefabs tab to open the author's full prefab ZIP.");
    }
    sh_modmanifest_list_free(&rows);
    {
        const char *nm = name_out && *name_out ? *name_out : c.name ? c.name : "", *more = extra.p && !extra.bad ? extra.p : "";
        if (absent)
            pm_msg(msg, c.result == 1 ? "Imported prefab %s.%s" : "Prefab %s is already in your library.%s", nm, more);
        else if (c.result == 1)
            pm_msg(msg, st.bundles_installed || st.bundles_present ? "Imported prefab %s with its mod content."
                                                                   : "Imported prefab %s.", nm);
        else if (st.bundles_installed || st.files)
            pm_msg(msg, "Prefab %s is already in your library; its mod content was added.", nm);
        else pm_msg(msg, "Prefab %s and its mod content are already here; nothing was changed.", nm);
    }
    pm_logf("PREFABS: import %s -> %s: %u row(s); %u unit(s) and %u file(s) into the content cache, %u unit(s) there "
            "already, in %.0f ms", src_utf8, c.result == 1 && c.path ? c.path : "(unchanged)", st.bundles,
            st.bundles_installed, st.files, st.bundles_present, st.ms);
    (void)o;
    result = c.result;
    free(text); free(extra.p); free(cause); free(given); free(dir); free(c.name); free(c.path);
    return result;
}

/* The page's answer: the text whole, as owned interface text in call->out. */
static void pm_out(sh_module_prefab_call *call, const char *text)
{
    sh_iface_text_set(&call->out, text ? text : "");
}

/* Resolution and the native paste are separate requests. Only a matching
 * paste on this editor session can claim its notice. */
static char *pm_notice, *pm_body;
static int pm_editor;
static SRWLOCK pm_notice_lock = SRWLOCK_INIT;

static void pm_remember(int editor, const char *body, char *notice)
{
    AcquireSRWLockExclusive(&pm_notice_lock);
    free(pm_notice);
    free(pm_body);
    pm_notice = notice;
    pm_body = notice ? sh_text(body) : NULL;
    pm_editor = editor;
    ReleaseSRWLockExclusive(&pm_notice_lock);
}

char *sh_prefab_mods_take_notice(int editor, const char *body)
{
    char *notice = NULL;
    AcquireSRWLockExclusive(&pm_notice_lock);
    if (editor == pm_editor && pm_body && body && !strcmp(pm_body, body)) {
        notice = pm_notice;
        pm_notice = NULL;
        free(pm_body);
        pm_body = NULL;
    }
    ReleaseSRWLockExclusive(&pm_notice_lock);
    return notice;
}

typedef struct pm_resolve_job {
    const char *text;
    size_t len;
    sh_modmanifest_list *rows;
    const char *name;
    char *edited;
    int result, seq, resume, editor;
    char *msg;               /* malloc'd, or NULL */
} pm_resolve_job;

static int pm_resolve_job_main(void *ctx)
{
    pm_resolve_job *j = (pm_resolve_job *)ctx;
    if (j->resume) {
        const sh_prefab_mods_ops *o = pm_ops();
        AcquireSRWLockExclusive(&g_prepare_lock);
        int current = j->resume == g_ready_seq && j->editor == g_ready_editor &&
                      (!o->editor_context || j->editor == o->editor_context());
        if (j->resume == g_ready_seq) g_ready_seq = 0;
        ReleaseSRWLockExclusive(&g_prepare_lock);
        if (!current) {
            j->result = SH_PREFAB_MODS_REFUSED;
            pm_msg(&j->msg, SH_PREFAB_MAP_CHANGED);
            return 1;
        }
    }
    char err[512], *notice = NULL;
    size_t length = 0;
    pm_remember(0, NULL, NULL);
    if (!sh_modlocal_prepare(j->text, j->len, j->rows, j->name, &j->edited, &length, &notice, err, sizeof err)) {
        j->result = SH_PREFAB_MODS_REFUSED;
        j->msg = sh_text(err);
        return 1;
    }
    /* A build-only change still binds the notice to this exact body. Native
     * comments can otherwise differ between the checked and pasted copies. */
    if (notice && !j->edited) {
        j->edited = sh_text(j->text);
        if (!j->edited) {
            free(notice);
            j->result = SH_PREFAB_MODS_REFUSED;
            j->msg = sh_text("Snapmap+ ran out of memory preparing the prefab.");
            return 1;
        }
    }
    const char *body = j->edited ? j->edited : j->text;
    j->result = pm_resolve_in_map(body, length, j->rows, j->name, j->editor, &j->seq, &j->msg);
    if (j->result == SH_PREFAB_MODS_PLACE && notice) pm_remember(j->editor, body, notice);
    else free(notice);
    return 1;
}

static void pm_json_put_kv(pm_buf *b, const char *key, const char *value, int first)
{
    if (!first) pm_puts(b, ",");
    pm_put_str(b, key);
    pm_puts(b, ":");
    pm_put_str(b, value);
}

static void pm_sweep_cache_async(void);

int sh_prefab_mods_slot(struct sh_module_prefab_call *call)
{
    const sh_prefab_mods_ops *o = pm_ops();
    if (!call) return 0;
    switch (call->op) {
    case SH_MODULE_PREFAB_MODS_RECORD: {
        char *view = NULL;
        int n = sh_prefab_mods_record(call->text, call->text_len, call->path, &view);
        pm_out(call, view ? view : "");
        free(view);
        return n;
    }
    case SH_MODULE_PREFAB_META_READ:
    case SH_MODULE_PREFAB_META_INSPECT: {
        int source = SH_PREFAB_META_NONE;
        char *view = sh_prefab_mods_view_of(call->text, call->text_len, call->tail, call->path, &source, NULL);
        if (call->op == SH_MODULE_PREFAB_META_INSPECT && !call->tail &&
            source != SH_PREFAB_META_EARLIER && sh_modmanifest_stock_bound()) {
            sh_modmanifest_list rows;
            int n = sh_prefab_mods_view_rows(view, view ? strlen(view) : 0, &rows);
            if (n >= 0 && pm_missing_stock(call->text, call->text_len, &rows) > 0) {
                char *with_stock = sh_prefab_mods_view_set(view, view ? strlen(view) : 0, &rows, NULL);
                if (with_stock) { free(view); view = with_stock; }
            }
            sh_modmanifest_list_free(&rows);
        }
        pm_out(call, view ? view : "");
        free(view);
        return source;
    }
    case SH_MODULE_PREFAB_MODS_STATUS: {
        sh_modmanifest_list rows;
        size_t missing = 0;
        char *json;
        int n = sh_prefab_mods_view_rows(call->text, call->text_len, &rows);
        if (n < 0) { pm_out(call, "{\"count\":0,\"missing\":0,\"mods\":[]}"); return -1; }
        json = sh_prefab_mods_status_json(&rows, &missing);
        pm_out(call, json ? json : "{\"count\":0,\"missing\":0,\"mods\":[]}");
        free(json);
        sh_modmanifest_list_free(&rows);
        return (int)missing;
    }
    case SH_MODULE_PREFAB_MODS_RESOLVE: {
        sh_modmanifest_list rows;
        pm_resolve_job job;
        const char *nm = call->name && call->name[0] ? call->name : "prefab";
        int n, resume = call->seq;
        pm_out(call, "");
        call->seq = 0;
        /* The block's rows. A sidecar-form prefab (or rows naming "id" and "bundle") is refused. */
        n = sh_prefab_mods_rows_of(call->text, call->text_len, call->path, &rows);
        if (n == SH_PREFAB_ROWS_EARLIER) {
            char *line = sh_textf("Prefab %s was not placed: it was saved by an earlier Snapmap+; run the Snapmap+ "
                                  "installer to update it.", nm);
            if (line) pm_print(line);
            free(line);
            pm_out(call, SH_PREFAB_EARLIER_TEXT);
            return SH_PREFAB_MODS_REFUSED;
        }
        if (n < 0) {
            pm_out(call, "This prefab's required content could not be read.");
            return SH_PREFAB_MODS_REFUSED;
        }
        /* Native prefab JSON can contain comments; the copy has none. Check the same entities the editor will place. */
        size_t engine_len = 0;
        char *engine = sh_prefab_mods_strip_copy(call->text, call->text_len, &engine_len);
        if (call->text && !engine) {
            sh_modmanifest_list_free(&rows);
            pm_out(call, "Snapmap+ ran out of memory preparing the prefab.");
            return SH_PREFAB_MODS_REFUSED;
        }
        if (n <= 0 && !resume && !sh_modserve_prefab_has_direct_actors(engine, engine_len)) {
            free(engine);
            sh_modmanifest_list_free(&rows);
            if (!o->editor_context || (call->editor_context && call->editor_context == o->editor_context()))
                return SH_PREFAB_MODS_PLACE;
            pm_out(call, SH_PREFAB_MAP_CHANGED);
            return SH_PREFAB_MODS_REFUSED;
        }
        memset(&job, 0, sizeof job);
        job.resume = resume;
        job.editor = call->editor_context;
        job.text = engine;
        job.len = engine_len;
        job.rows = &rows;
        job.name = call->name ? call->name : "";
        if (!o->call_main || !o->call_main(pm_resolve_job_main, &job)) {
            free(engine);
            sh_modmanifest_list_free(&rows);
            free(job.edited);
            free(job.msg);
            pm_out(call, "The game did not answer, so this prefab's mods could not be checked. Try again.");
            return SH_PREFAB_MODS_NO_ANSWER;
        }
        free(engine);
        sh_modmanifest_list_free(&rows);
        call->seq = job.seq;
        /* On success return the exact checked bytes through the existing owned
         * output. Do not rewrite a library file or the resume comparison key. */
        if (job.result == SH_PREFAB_MODS_PLACE && job.edited) {
            if (!sh_iface_text_set(&call->out, job.edited)) job.result = SH_PREFAB_MODS_REFUSED;
        } else pm_out(call, job.msg);
        free(job.edited);
        free(job.msg);
        return job.result;
    }
    case SH_MODULE_PREFAB_MODS_POLL: {
        char *msg = NULL;
        int result = pm_poll(call->seq, &msg);
        pm_out(call, msg);
        free(msg);
        return result;
    }
    case SH_MODULE_PREFAB_META_WRITE:
        return sh_prefab_mods_meta_write(call->text, call->text_len, call->path);
    case SH_MODULE_PREFAB_EXPORT: {
        char *msg = NULL;
        int r = sh_prefab_mods_export(call->path, call->name, call->zip_path, &msg);
        pm_out(call, msg);
        free(msg);
        return r;
    }
    case SH_MODULE_PREFAB_IMPORT: {
        char *msg = NULL, *name = NULL;
        pm_buf b = { 0 };
        int r = sh_prefab_mods_import(call->zip_path, call->path, &name, &msg);
        pm_puts(&b, r >= 0 ? "{\"ok\":true" : "{\"ok\":false");
        pm_puts(&b, r == 1 ? ",\"added\":true," : ",\"added\":false,");
        pm_json_put_kv(&b, "name", r >= 0 && name ? name : "", 1);
        pm_json_put_kv(&b, "message", msg ? msg : "", 0);
        pm_puts(&b, "}");
        pm_out(call, b.bad ? "{\"ok\":false,\"message\":\"The prefab was not imported: Snapmap+ ran out of memory. "
                             "Close other programs and try again.\"}" : b.p);
        free(b.p);
        free(msg);
        free(name);
        return r;
    }
    case SH_MODULE_PREFAB_SWEEP:
        pm_sweep_cache_async();
        return 1;
    default:
        return 0;
    }
}

static char *g_root;   /* the prefabs folder set by the host (malloc'd), or NULL */

void sh_prefab_mods_set_root(const char *dir)
{
    free(g_root);
    g_root = dir ? sh_text(dir) : NULL;
}

static char *pm_default_root(void);   /* engine section */

/* The prefabs folder with a trailing separator (malloc'd), or NULL. */
static char *pm_root(void)
{
    char *root = g_root ? sh_text(g_root) : pm_default_root(), *with;
    size_t n;
    if (!root) return NULL;
    n = strlen(root);
    if (!n || root[n - 1] == '\\' || root[n - 1] == '/') return root;
    with = sh_textf("%s\\", root);
    free(root);
    return with;
}

/* Read each library file once. Keep visiting healthy siblings after a bad
 * file, but always flag a partial scan so collection cannot discard data. */
static int pm_kept_folder(const wchar_t *dir, size_t prefix, sh_cache_prefab_fn visit, void *ctx)
{
    WIN32_FIND_DATAW fd;
    wchar_t *pattern = sh_wtextf(L"%s\\*", dir);
    HANDLE h = pattern ? FindFirstFileW(pattern, &fd) : INVALID_HANDLE_VALUE;
    DWORD error = h == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
    int ok = pattern != NULL;
    free(pattern);
    if (h == INVALID_HANDLE_VALUE) return ok && (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND);
    do {
        const wchar_t *ext = wcsrchr(fd.cFileName, L'.');
        wchar_t *path;
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) { ok = 0; continue; }
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && (!ext || _wcsicmp(ext, L".json"))) continue;
        size_t n = wcslen(fd.cFileName);
        if (n >= 10 && !_wcsicmp(fd.cFileName + n - 10, L".meta.json")) continue;
        path = sh_wtextf(L"%s\\%s", dir, fd.cFileName);
        if (!path) { ok = 0; continue; }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ok &= pm_kept_folder(path, prefix, visit, ctx);
        else {
            char *p = sh_mb_utf8(path);
            size_t len = 0;
            char *text = p ? sh_prefab_mods_read_file(p, &len) : NULL;
            sh_prefab_block_span span;
            int found = text ? sh_prefab_block_find(text, len, &span) : -1;
            if (found < 0) ok = 0;
            if (found == 1) {
                sh_modmanifest_list rows = {0};
                int count = pm_view_rows(text + span.value_at, span.value_len, &rows, 1);
                if (count < 0 && count != SH_PREFAB_ROWS_EARLIER) ok = 0;
                if (count > 0) {
                    char *relative = sh_mb_utf8(path + prefix);
                    if (relative) visit(ctx, relative, &rows);
                    else ok = 0;
                    free(relative);
                }
                sh_modmanifest_list_free(&rows);
            }
            free(text);
            free(p);
        }
        free(path);
    } while (FindNextFileW(h, &fd));
    if (ok) ok = GetLastError() == ERROR_NO_MORE_FILES;
    FindClose(h);
    return ok;
}

int sh_prefab_mods_kept(sh_cache_prefab_fn visit, void *ctx)
{
    char *root = pm_root();
    size_t n = root ? strlen(root) : 0;
    while (n && (root[n - 1] == '\\' || root[n - 1] == '/')) root[--n] = 0;
    wchar_t *w = n ? sh_mb_wpath(root) : NULL;
    int ok = w && visit && pm_kept_folder(w, wcslen(w) + 1, visit, ctx);
    free(w);
    free(root);
    return ok;
}

static int pm_find_prefab(const char *key, char **path, char **name)
{
    char *root, *pattern;
    const char *slash = strchr(key, '/');
    WIN32_FIND_DATAW fd;
    wchar_t *wpat;
    HANDLE h;
    int found = 0;
    *path = *name = NULL;
    if (!slash) slash = strchr(key, '\\');
    if (!(root = pm_root())) return 0;
    if (slash) {
        char *folder = sh_textn(key, (size_t)(slash - key));
        *name = sh_text(slash + 1);
        if (folder && *name && sh_prefab_mods_valid_name(folder) && sh_prefab_mods_valid_name(*name)) {
            *path = sh_textf("%s%s\\%s.json", root, folder, *name);

            found = *path && pm_exists(*path);
        }
        free(folder);
        free(root);
        return found;
    }
    *name = sh_text(key);
    if (!*name || !sh_prefab_mods_valid_name(*name)) { free(root); return 0; }
    *path = sh_textf("%s%s.json", root, *name);

    if (*path && pm_exists(*path)) { free(root); return 1; }
    pattern = sh_textf("%s*", root);
    wpat = pattern ? sh_mb_wpath(pattern) : NULL;
    free(pattern);
    h = wpat ? FindFirstFileW(wpat, &fd) : INVALID_HANDLE_VALUE;
    free(wpat);
    if (h == INVALID_HANDLE_VALUE) { free(root); return 0; }
    do {
        char *leaf;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L".."))
            continue;
        if (!(leaf = sh_mb_utf8(fd.cFileName))) continue;
        free(*path);
        *path = sh_textf("%s%s\\%s.json", root, leaf, *name);

        free(leaf);
        if (*path && pm_exists(*path)) { found = 1; break; }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    free(root);
    return found;
}


static void pm_linef(const char *fmt, ...)
{
    char *line;
    va_list ap;
    va_start(ap, fmt);
    line = sh_vtextf(fmt, ap);
    va_end(ap);
    if (line) pm_print(line);
    free(line);
}

void sh_prefab_mods_command(int argc, const char *const *argv)
{
    const char *verb = argc > 0 ? argv[0] : NULL;
    char *path = NULL, *name = NULL, *msg = NULL, *zip = NULL, *key = NULL;
    if (!verb || !verb[0] || !_stricmp(verb, "help") || !strcmp(verb, "?")) {
        pm_print(SH_PREFAB_CMD_HELP);
        return;
    }
    /* The console's arguments are ANSI; every path below is UTF-8. */
    if (argc > 1) key = pm_acp_to_utf8(argv[1]);
    if (!_stricmp(verb, "mods")) {
        sh_modmanifest_list rows;
        char *text;
        size_t tlen = 0, i;
        int n;
        if (argc < 2 || !key || !pm_find_prefab(key, &path, &name)) {
            pm_linef("sh_prefab mods: no prefab named \"%s\".", argc > 1 ? argv[1] : "");
            goto done;
        }
        text = sh_prefab_mods_read_file(path, &tlen);
        if (!text) { pm_linef("Prefab %s: its file cannot be read.", name); goto done; }
        n = sh_prefab_mods_rows_of(text, tlen, path, &rows);
        free(text);
        if (n == SH_PREFAB_ROWS_EARLIER) { pm_linef("Prefab %s: " SH_PREFAB_EARLIER_TEXT, name); goto done; }
        if (n < 0) {
            pm_linef("Prefab %s: its file is damaged, so its mods cannot be read. Save it again from the Prefabs tab.",
                     name);
            goto done;
        }
        if (!n) pm_linef("Prefab %s records no mods.", name);
        else pm_linef("Prefab %s needs %d mod%s:", name, n, n == 1 ? "" : "s");
        /* Each row in the open map's own context, as its placement sees it. */
        for (i = 0; i < rows.count; i++) {
            char *cause = NULL;
            int st = rows.rows[i].pinned ? -1 : pm_row_state(&rows.rows[i], &cause);
            pm_linef("  %s: %s", sh_prefab_mods_label(&rows.rows[i]),
                     st < 0 ? (pm_pinned_here(&rows.rows[i]) ? "its content is on this computer"
                                                             : "its content is not on this computer")
                     : st == SH_MODPUB_ROW_SERVED ? "its content is on this computer" : cause && cause[0] ? cause : "missing content");
            free(cause);
        }
        sh_modmanifest_list_free(&rows);
        goto done;
    }
    if (!_stricmp(verb, "export")) {
        if (argc < 3) { pm_print("usage: sh_prefab export \"<name>\" \"<path.zip>\""); goto done; }
        if (!key || !pm_find_prefab(key, &path, &name)) {
            pm_linef("sh_prefab export: no prefab named \"%s\".", argv[1]);
            goto done;
        }
        if (!(zip = pm_acp_to_utf8(argv[2]))) { pm_print("sh_prefab export: the ZIP path is not usable."); goto done; }
        (void)sh_prefab_mods_export(path, name, zip, &msg);
        if (msg) pm_print(msg);
        goto done;
    }
    if (!_stricmp(verb, "import")) {
        char *root;
        if (argc < 2) { pm_print("usage: sh_prefab import \"<path.zip or path.json>\""); goto done; }
        if (!key) { pm_print("sh_prefab import: the path is not usable."); goto done; }
        if (!(root = pm_root())) { pm_print("sh_prefab import: the prefabs folder cannot be found."); goto done; }
        (void)sh_prefab_mods_import(key, root, &name, &msg);
        free(root);
        if (msg) pm_print(msg);
        goto done;
    }
    pm_linef("sh_prefab: unknown verb \"%s\". %s", verb, SH_PREFAB_CMD_HELP);
done:
    free(path); free(name); free(msg); free(zip); free(key);
}

#ifdef SH_PREFAB_MODS_TESTING
void sh_prefab_mods_test_reset(void)
{
    free(g_root);
    g_root = NULL;
}
#endif

#ifdef SH_PREFAB_MODS_PURE
static void pm_bind_defaults(void) { g_ops_bound = 1; }
static char *pm_default_root(void) { return NULL; }
static void pm_sweep_cache_async(void) {}
#else
#include <shlobj.h>
#include "commands.h"
#include "grid_room_native.h"
#include "apply_engine.h"
#include "editor_frame.h"
#include "ui_bridge.h"
#include "modlibrary.h"
#include "modcache.h"

static int eng_row_state(const sh_modmanifest_row *row, char **cause)
{
    return sh_modserve_row_served_for(row, "prefab", cause);
}

/* Does the open map list this mod (its manifest rows, or the map scope's
 * listing, which adds the placed entities)? */
static int eng_listed(const sh_modmanifest_row *row)
{
    sh_modserve_scope_info info;
    sh_modserve_bundle_ref want;
    sh_modmanifest_list cur;
    size_t i;
    int listed = 0, scoped;
    /* The build that serves the row in the open map's context. */
    memset(&want, 0, sizeof want);
    if (!sh_modserve_row_build(row, &want)) { sh_modserve_bundle_ref_free(&want); memset(&want, 0, sizeof want); }
    scoped = sh_modserve_scope_enabled() && sh_modserve_bundle_scope(want.hash[0] ? want.hash : row->build, &info) &&
             info.listed;
    sh_modserve_bundle_ref_free(&want);
    if (scoped) return 1;
    (void)sh_modmanifest_current(&cur);
    for (i = 0; i < cur.count && !listed; i++)
        if (!strcmp(cur.rows[i].salt, row->salt)) listed = 1;   /* one build per salt serves a map */
    sh_modmanifest_list_free(&cur);
    return listed;
}

/* The Mods tab's Use in this map, for the build that serves the prefab's row; the tab names a mod by its
 * folder (below the store root) or its salt. */
static int eng_use_map(const sh_modmanifest_row *row, char **note)
{
    sh_modserve_bundle_ref ref;
    const char *key = row->salt;
    memset(&ref, 0, sizeof ref);
    if (sh_modserve_row_build(row, &ref) && !ref.workshop && ref.folder && ref.folder[0]) key = ref.folder;
    (void)sh_modscope_run_action(SH_MODS_ACT_MAP_ADD, key);
    sh_modserve_bundle_ref_free(&ref);
    if (eng_listed(row)) return 1;
    pm_msg(note, "select it in the Mods tab and choose Use in this map");
    return -1;
}

static int eng_activate(const sh_modmanifest_list *rows) { return sh_modmanifest_activate(rows); }

static int eng_module_known(const char *name) { return sh_grid_native_module_known(name); }
static void eng_print(const char *line) { sh_printf("%s\n", line); }
static void eng_toast(const char *text)
{
    sh_iface *iface = sh_ui_get_iface();
    if (iface && iface->vtbl && iface->vtbl->toast) iface->vtbl->toast(iface, "Prefabs", text);
}

static int eng_call_main(int (*fn)(void *), void *ctx)
{
    sh_run_on_main_fn run = NULL;
    int r = 0;
    sh_apply_engine_get_run_on_main(&run);
    if (!run) return 0;
    return run(NULL, (sh_main_call_fn)fn, ctx, 3000, &r) == 1;
}

static int eng_refresh_main(void *ctx)
{
    (void)ctx;
    return sh_modscope_run_action(SH_MODS_ACT_RESCAN, "") >= 0;
}
static int eng_refresh(void) { return eng_call_main(eng_refresh_main, NULL); }

static void pm_bind_defaults(void)
{
    sh_prefab_mods_ops o;
    memset(&o, 0, sizeof o);
    o.row_state = eng_row_state;
    o.listed = eng_listed;
    o.use_map = eng_use_map;
    o.activate = eng_activate;
    o.module_known = eng_module_known;
    o.print = eng_print;
    o.toast = eng_toast;
    o.refresh = eng_refresh;
    o.call_main = eng_call_main;
    o.editor_context = sh_editor_frame_map_context;
    g_ops = o;

    g_ops_bound = 1;
}

static char *pm_default_root(void)
{
    const char *base = sh_mb_user_root();
    return base ? sh_textf("%s\\prefabs\\", base) : NULL;
}

static void pm_sweep_cache_async(void)
{
    sh_cache_sweep_async();
}

void h_sh_prefab(idCmdArgs *a)
{
    const char *argv[8];
    int argc = cmd_argc(a) - 1, i;
    if (argc < 0) argc = 0;
    if (argc > 8) argc = 8;
    for (i = 0; i < argc; i++) argv[i] = cmd_argv(a, i + 1);
    sh_prefab_mods_command(argc, argv);
}
#endif
