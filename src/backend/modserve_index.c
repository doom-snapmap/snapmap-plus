/* modserve_index.c -- index arena, bundle parsing, requirements, Script node row, conflicts and table. */
#include "strcatalog.h"
#include "modserve_internal.h"
#include "player_skin_def.h"
#include "player_hud_def.h"


ms_index *volatile g_index;
volatile LONG g_row_revision;
volatile LONG g_skeleton_revision;
LONG g_palette_pass = 1;
/* What holds a table besides the main thread's own calls
 * (sh_modserve_index_retire): provider calls in flight on any thread, and
 * plans, whose steps name a table's strings. */
volatile LONG g_readers, g_plans_alive;
volatile LONG g_refusal_version;
volatile LONG g_scope_on;      /* map scope (ms_scope_compute) */
static void ms_script_node_row(ms_index *x, ms_bundle *b);
static void ms_sdk_entity_rows(ms_index *x, ms_bundle *b);
static int ms_static_before(const ms_index *x, int a, int b);

static sh_modserve_entity_rows_fn volatile g_entity_rows_provider;

void sh_modserve_set_entity_rows_provider(sh_modserve_entity_rows_fn fn)
{
    InterlockedExchangePointer((PVOID volatile *)&g_entity_rows_provider, (PVOID)fn);
}
SRWLOCK g_build_lock = SRWLOCK_INIT;
volatile LONG g_opens_served, g_open_failures, g_probe_claims, g_cache_hits;
volatile LONG g_renderprog_logged;   /* render-program serve lines written */
volatile LONG g_modserve_editor_ok, g_modserve_editor_failed;   /* written by modserve_engine.c */
sh_modserve_index_link *volatile g_index_links;   /* sh_modserve_set_index_listener */
SRWLOCK g_index_link_lock = SRWLOCK_INIT;

/* ------------------------------------------------------------------ logging */

void ms_log(const char *fmt, ...)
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
void ms_say(sh_modserve_line_fn fn, void *context, const char *fmt, ...)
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

void ms_console(const char *fmt, ...)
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

double ms_now_ms(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

/* ------------------------------------------------------------------ arena */

void *ms_alloc(ms_index *x, size_t n)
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

char *ms_strndup(ms_index *x, const char *s, size_t n)
{
    char *p = (char *)ms_alloc(x, n + 1);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

char *ms_strdup(ms_index *x, const char *s) { return ms_strndup(x, s, strlen(s)); }

char ms_no_parent[] = "";

void ms_boot_drop(ms_index *x)
{
    if (!x || !x->boot || InterlockedExchange(&x->boot_done, 1)) return;
    for (int i = 0; i < x->boot_count; ++i) {
        void *bytes = InterlockedExchangePointer(&x->boot[i].bytes, NULL);
        if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    }
    if (x->startup) ms_log("startup reads: %ld hits, %ld bytes staged", x->boot_hits, x->boot_bytes);
}

void ms_index_free(ms_index *x)
{
    ms_chunk *c, *n;
    if (!x) return;
    int i;
    for (c = x->arena; c; c = n) { n = c->next; free(c); }
    ms_boot_drop(x);
    free(x->boot);
    for (i = 0; x->files && i < x->nfiles; i++) {
        free(x->files[i].look);
        if (x->files[i].disk_parent != ms_no_parent) free(x->files[i].disk_parent);
    }
    for (i = 0; i < x->nneeds; ++i) free(x->needs[i].blocked);
    for (i = 0; x->bundles && i < x->nbundles + (x->reg_made ? 1 : 0); i++) {
        ms_snapshot_free(&x->bundles[i]);
        free(x->bundles[i].cause);
    }
    free(x->captions);
    free(x->root);
    free(x->cache);
    free(x->bundles); free(x->files); free(x->needs); free(x->slots); free(x->pslots);
    free(x->preview_rslots); free(x->preview_islots); free(x->conflict_list);
    free(x->gone); free(x->alts); free((void *)x->reg_ids); free((void *)x->held_salts);
    free(x);
}

/* ------------------------------------------------------------------ names */

/* A surface supplies a stock resource at its own path (modbundle.h sh_mb_stock_restore). */
int ms_surface(const ms_file *f) { return f->is_restore && !f->layout; }

void ms_lower(char *s) { for (; *s; ++s) *s = ms_fold(*s); }

uint64_t ms_hash_folded(const char *s, size_t *out_len)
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
int ms_sanitize(const char *in, char *out)
{
    size_t i;
    int changed = 0;
    for (i = 0; in[i]; ++i) {
        char c = in[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '$' || c == '.' || c == '/' || c == '_')) {
            c = '_';
            changed = 1;
        }
        out[i] = c;
    }
    out[i] = 0;
    return changed && !in[i];
}

int ms_valid_hash(char *h)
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

/* ------------------------------------------------------------------ JSON string into arena
 * The document has passed sh_json_validate, so the shared mp_json.h cursor only walks. */

/* A JSON string value decoded into the arena; NULL when it is not a string, holds a NUL or is longer than `max`
 * (MS_ANY_SIZE: any length). */
char *ms_jstr(ms_index *x, const char *v, const char *ve, size_t max)
{
    size_t n = 0, cap = (size_t)(ve - v) + 1;
    char *out;
    if (v >= ve || *v != '"' || (max != MS_ANY_SIZE && cap > max + 3)) return NULL;
    out = (char *)ms_alloc(x, cap);
    if (!out || !mpj_decode_str(v, (size_t)(ve - v), out, cap, &n) || n >= cap || strlen(out) != n)
        return NULL;
    return out;
}

/* "<type>\x01<name>" lower-cased, the provides key, in the arena; NULL when
 * memory runs out. */
char *ms_pkey(ms_index *x, const char *type, const char *name)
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

sh_modserve_blob_fn g_blob_source;
void (*g_blob_rescan)(void);

void sh_modserve_set_blob_source(sh_modserve_blob_fn source, void (*rescan)(void))
{
    g_blob_source = source;
    g_blob_rescan = rescan;
}

/* ------------------------------------------------------------------ files */

/* The whole file, of any size, read in pieces (one ReadFile moves at most
 * 4 GB); NULL when it cannot be read or is larger than `max`. A zero byte follows the `len` bytes, so a caller
 * may search the text of a file as a string: without it a search ran past a file that ended at the end of a page. */
unsigned char *ms_read_whole(const char *path, size_t max, size_t *len)
{
    HANDLE h;
    unsigned char *buf = NULL;
    wchar_t *wide = sh_mb_wpath(path);
    *len = 0;
    if (!wide) return NULL;
    h = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    free(wide);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    buf = ms_read_handle(h, max, len);
    CloseHandle(h);
    return buf;
}

/* A reusable VT snapshot must be read from the handle whose identity was checked. */
unsigned char *ms_read_handle(HANDLE h, size_t max, size_t *len)
{
    LARGE_INTEGER size;
    unsigned char *buf = NULL;
    *len = 0;
    if (GetFileSizeEx(h, &size) && size.QuadPart >= 0 && (uint64_t)size.QuadPart <= max &&
        (uint64_t)size.QuadPart < (uint64_t)SIZE_MAX) {
        size_t want = (size_t)size.QuadPart, have = 0;
        buf = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, want + 1);
        while (buf && have < want) {
            DWORD piece = want - have > (1u << 30) ? (1u << 30) : (DWORD)(want - have), got = 0;
            if (!ReadFile(h, buf + have, piece, &got, NULL) || !got) {
                HeapFree(GetProcessHeap(), 0, buf);
                buf = NULL;
                break;
            }
            have += got;
        }
        if (buf) { buf[want] = 0; *len = want; }
    }
    return buf;
}

/* File size, or -1 when the path is not a regular file. */
static long long ms_wfile_size(const wchar_t *wide, uint64_t *write_time)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!wide || !GetFileAttributesExW(wide, GetFileExInfoStandard, &a)) return -1;
    if (a.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) return -1;
    if (write_time) *write_time = ((uint64_t)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
    return ((long long)a.nFileSizeHigh << 32) | a.nFileSizeLow;
}

static long long ms_file_size(const char *path, uint64_t *write_time)
{
    wchar_t *wide = sh_mb_wpath(path);
    long long size = ms_wfile_size(wide, write_time);
    free(wide);
    return size;
}

uint64_t ms_output_time(const char *path, uint64_t size)
{
    uint64_t time = 0;
    long long got = ms_file_size(path, &time);
    return got >= 0 && (uint64_t)got == size ? time : 0;
}

/* Keep validation in manifest order. Only the independent attribute queries
 * run in the pool, before any consumer can see this private table. */
typedef struct ms_sizes {
    ms_file *files;
    long long *size;
    const wchar_t *root;
    char **paths;
    int count;
    volatile LONG next;
    const ms_prepared_file *outputs;
    volatile LONG stale;
} ms_sizes;

static VOID CALLBACK ms_stat_files(PTP_CALLBACK_INSTANCE instance, void *context, PTP_WORK work)
{
    ms_sizes *s = context;
    (void)instance; (void)work;
    for (;;) {
        int i = InterlockedIncrement(&s->next) - 1;
        if (i >= s->count || s->stale) break;
        if (s->outputs) {
            const ms_prepared_file *f = &s->outputs[i];
            if (f->out_disk && ms_output_time(f->out_disk, f->out_size) != f->out_time)
                InterlockedExchange(&s->stale, 1);
            continue;
        }
        ms_file *f = s->files + i;
        /* Resolve author aliases and compiled files on the same worker
         * that checks them. The parser owns the arena until we join. */
        wchar_t *path = sh_mb_payload_wpath(s->root, f->path);
        s->paths[i] = sh_mb_utf8(path);
        if (!f->stock) s->size[i] = ms_wfile_size(path, &f->source_time);
        free(path);
    }
}

static void ms_check_sizes(ms_sizes *s)
{
    PTP_WORK work = s->count >= 64 ? CreateThreadpoolWork(ms_stat_files, s, NULL) : NULL;
    if (work) for (int i = 1; i < 12; ++i) SubmitThreadpoolWork(work);
    ms_stat_files(NULL, s, NULL);
    if (work) {
        WaitForThreadpoolWorkCallbacks(work, FALSE);
        CloseThreadpoolWork(work);
    }
}

int ms_outputs_current(const ms_prepared_file *files, int count)
{
    ms_sizes s = { .count = count, .outputs = files };
    ms_check_sizes(&s);
    return !s.stale;
}

/* ------------------------------------------------------------------ bundle parse */

int ms_grow(void **arr, int *cap, int need, size_t elem)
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
void ms_set_cause(char **cause, const char *fmt, ...)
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

static long long *ms_folder_sizes(ms_index *x, ms_bundle *b)
{
    int count = b->file_count;
    wchar_t *root = sh_mb_wpath(b->dir);
    ms_sizes s = { .files = x->files + b->first_file, .count = count, .root = root };
    s.size = calloc(count, sizeof *s.size);
    s.paths = calloc(count, sizeof *s.paths);
    if (!root || !s.size || !s.paths) ms_fail(b, "out of memory");
    else {
        ms_check_sizes(&s);
        for (int i = 0; i < count; ++i) {
            char *disk = s.paths[i];
            for (char *p = disk; p && *p; ++p) if (*p == '/') *p = '\\';
            if (!b->cause && (!disk || !(s.files[i].disk = ms_strdup(x, disk)))) ms_fail(b, "out of memory");
            free(disk);
        }
    }
    free(s.paths);
    free(root);
    return s.size;
}

/* A bundle whose content waits for its requirements: it sets cvars, or an earlier bundle holds one at another
 * value. Console lines alone never wait. */
int ms_req_needs(const ms_bundle *b) { return b->req_ncvars > 0 || b->req_lost_to != 0; }

int ms_rank(const char *type)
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
static void ms_parse_file(ms_index *x, ms_bundle *b, mpj_cursor *c, char **shadows, int nshadows, int pointer)
{
    char key[64];
    const char *v, *ve;
    char *path = NULL, *blob = NULL, *request = NULL, *ptype = NULL, *pname = NULL;
    const char *stock = NULL;
    double size = -1;
    int need_first = x->nneeds, need_count = 0, is_closure = 0;
    ms_file *f;
    if (!mpj_enter(c, '{')) { ms_fail(b, MS_DAMAGED, "its file list"); return; }
    while (mpj_next(c, '}')) {
        if (!mpj_member(c, key, sizeof key, &v, &ve)) { ms_fail(b, MS_DAMAGED, "its file list"); return; }
        if (!strcmp(key, "path")) path = ms_jstr(x, v, ve, MS_ANY_SIZE);
        else if (!strcmp(key, "sha256")) blob = ms_jstr(x, v, ve, 64);
        else if (pointer && !strcmp(key, "source")) stock = ms_jstr(x, v, ve, MS_ANY_SIZE);
        else if (pointer && !strcmp(key, "closure")) is_closure = (ve - v == 4 && !memcmp(v, "true", 4));
        else if (!strcmp(key, "stock")) {
            /* A stock pointer (modbundle.h): installed content, no blob, no size. */
            mpj_cursor p = { v, ve };
            stock = "";
            if (mpj_enter(&p, '{')) while (mpj_next(&p, '}')) {
                const char *pv, *pve;
                if (!mpj_member(&p, key, sizeof key, &pv, &pve)) break;
                if (!strcmp(key, "source")) stock = ms_jstr(x, pv, pve, MS_ANY_SIZE);
                else if (!strcmp(key, "sha256")) blob = ms_jstr(x, pv, pve, 64);
                else if (!strcmp(key, "closure")) is_closure = (pve - pv == 4 && !memcmp(pv, "true", 4));
            }
        }
        else if (!strcmp(key, "request")) request = ms_jstr(x, v, ve, MS_ANY_SIZE);
        else if (!strcmp(key, "size")) { if (!mpj_parse_num(v, ve, &size)) size = -1; }
        else if (!strcmp(key, "provides")) {
            mpj_cursor p = { v, ve };
            if (mpj_enter(&p, '{')) while (mpj_next(&p, '}')) {
                const char *pv, *pve;
                if (!mpj_member(&p, key, sizeof key, &pv, &pve)) break;
                if (!strcmp(key, "type")) ptype = ms_jstr(x, pv, pve, 63);
                else if (!strcmp(key, "name")) pname = ms_jstr(x, pv, pve, MS_ANY_SIZE);
            }
        } else if (!strcmp(key, "needs")) {
            mpj_cursor a = { v, ve };
            if (mpj_enter(&a, '[')) while (mpj_next(&a, ']')) {
                mpj_cursor o = { a.p, mpj_skip_value(a.p, a.e) };
                char *nt = NULL, *nn = NULL;
                a.p = o.e;
                if (mpj_enter(&o, '{')) while (mpj_next(&o, '}')) {
                    const char *nv, *nve;
                    if (!mpj_member(&o, key, sizeof key, &nv, &nve)) break;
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
    /* A mod carries no shader files (modauthor.h sh_ma_shader_request): the render programs served are DOOM's own
     * and the ones Snapmap+ derives from them, which a bundle holds as pointers. A row with a mod's own bytes at a
     * render program's request (a build made before the build ignored them) is never served over DOOM's. */
    if (!stock && sh_ma_shader_request(request)) {
        x->nneeds = need_first;
        return;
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
    f->is_closure = f->is_restore && is_closure != 0;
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
    if (b->view) {
        char *cache = sh_composition_view_file(b->dir, blob);
        if (!cache) { ms_fail(b, MS_DAMAGED, path); return; }
        f->view_file = !stock;
        char *disk = f->view_file && g_blob_source ? g_blob_source(blob, f->size) : NULL;
        if (disk) {
            f->external = _stricmp(disk, cache) != 0;
            free(cache);
        } else disk = cache;   /* keep the usual missing-file diagnostic */
        for (char *p = disk; *p; ++p) if (*p == '/') *p = '\\';
        f->disk = ms_strdup(x, disk);
        free(disk);
        if (!f->disk) { ms_fail(b, "out of memory"); return; }
    } else if (b->workshop && !stock) {
        /* A subscription can advance while the old table is still visible.
         * Check its hash and allow the content cache fallback. */
        f->view_file = f->external = 1;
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
    mpj_cursor o;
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
    if (!mpj_enter(&o, '{')) { ms_fail(b, "requirements could not be read"); return; }
    while (!b->cause && mpj_next(&o, '}')) {
        mpj_cursor c;
        if (!mpj_member(&o, key, key_cap, &mv, &mve)) { ms_fail(b, "requirements could not be read"); return; }
        c.p = mv;
        c.e = mve;
        if (!strcmp(key, "cvars")) {
            int n = 0;
            mpj_cursor k = c;
            if (mpj_enter(&k, '{')) while (mpj_next(&k, '}')) {
                if (!mpj_member(&k, key, key_cap, &mv, &mve)) break;
                n++;
            }
            if (!n) continue;
            b->req_cvars = (ms_req_cvar *)ms_alloc(x, sizeof(ms_req_cvar) * (size_t)n);
            if (!b->req_cvars) { ms_fail(b, "out of memory"); return; }
            if (mpj_enter(&c, '{')) while (b->req_ncvars < n && mpj_next(&c, '}')) {
                ms_req_cvar *r = &b->req_cvars[b->req_ncvars];
                if (!mpj_member(&c, key, key_cap, &mv, &mve)) break;
                r->name = ms_strdup(x, key);
                r->value = ms_jstr(x, mv, mve, MS_ANY_SIZE);
                if (!r->name || !r->value) { ms_fail(b, "out of memory"); return; }
                b->req_ncvars++;
            }
        } else if (!strcmp(key, "commands")) {
            if (!mpj_enter(&c, '{')) continue;
            while (mpj_next(&c, '}')) {
                const char **lines;
                int *count, n = 0;
                mpj_cursor a, k;
                if (!mpj_member(&c, key, key_cap, &mv, &mve)) break;
                if (!strcmp(key, "activate")) { count = &b->req_nact; }
                else if (!strcmp(key, "deactivate")) { count = &b->req_ndeact; }
                else continue;
                a.p = k.p = mv;
                a.e = k.e = mve;
                if (mpj_enter(&k, '[')) while (mpj_next(&k, ']')) { k.p = mpj_skip_value(k.p, k.e); n++; }
                if (!n) continue;
                lines = (const char **)ms_alloc(x, sizeof(char *) * (size_t)n);
                if (!lines) { ms_fail(b, "out of memory"); return; }
                if (mpj_enter(&a, '[')) while (*count < n && mpj_next(&a, ']')) {
                    const char *sv = a.p, *se = mpj_skip_value(a.p, a.e);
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
int ms_editor_time(const char *request)
{
    return sh_mb_editor_time(request);
}

/* A file at one of DOOM's own names (a binary replacement, a decl edit, an editor tweak or a generated registry).
 * It serves only where a row declares its mod (an editor tweak, local, everywhere), so it never pulls the mod
 * into a map, its listing or its save. */
int ms_doom_shadow(const ms_file *f)
{
    return f->is_shadow;
}

/* A growable text for the "extra" object. */

void ms_text_put(ms_text *t, const char *s, size_t n)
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
    mpj_cursor c;
    const char *v, *ve, *files_v = NULL, *files_e = NULL, *stock_v = NULL, *stock_e = NULL, *req_v = NULL, *req_e = NULL;
    const char *block_v = NULL, *block_e = NULL, *shadows_v = NULL, *shadows_e = NULL, *retired = NULL;
    const char *fonts = NULL, *fonts_end = NULL;
    const char *editor_member = NULL, *editor_end = NULL;
    char **shadows = NULL, *salt = NULL, *name = NULL, *state_cause = NULL;
    int nshadows = 0, cshadows = 0, i, k, members = 0, block_object = 0, script_node = 0;
    int campaign_plan = -1, mounted = 0, parsed = 0;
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
        else if (ms_file_size(path, NULL) >= 0)
            ms_fail(b, "The mod's author files could not be read. Check mod.json and editor/, then press Refresh.");
        else if (pkg && ms_file_size(pkg, NULL) >= 0) ms_fail(b, SH_MB_EARLIER);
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
    mpj_enter(&c, '{');
    while (mpj_next(&c, '}')) {
        const char *ks = c.p;
        if (!mpj_member(&c, key, sizeof key, &v, &ve)) break;
        for (k = 0; !retired && g_ms_retired[k]; ++k) if (!strcmp(key, g_ms_retired[k])) retired = g_ms_retired[k];
        if (!strcmp(key, "name")) name = ms_jstr(x, v, ve, MS_ANY_SIZE);
        else if (!strcmp(key, "requirements")) { req_v = v; req_e = ve; }
        else if (!strcmp(key, SH_MB_BLOCK_KEY)) { block_v = v; block_e = ve; }
        else if (!strcmp(key, "author") || !strcmp(key, "homepage")) continue;
        else if (!strcmp(key, "fonts")) { fonts = v; fonts_end = ve; }
        else if (!strcmp(key, "editor")) { editor_member = ks; editor_end = ve; }
        else {
            /* Everything else is the author's, kept for the readers of
             * "extra" (strids.c, modhud.c, companions, scenes). */
            if (!strcmp(key, "hud") && v < ve && *v == '{') {
                mpj_cursor h = { v, ve };
                char hk[64];
                const char *hv, *hve;
                if (mpj_enter(&h, '{')) while (mpj_next(&h, '}')) {
                    if (!mpj_member(&h, hk, sizeof hk, &hv, &hve)) break;
                    if (!strcmp(hk, "schema") && !retired) retired = "hud.schema";
                }
            }
            ms_text_put(&extra, members++ ? "," : "{", 1);
            if (!strcmp(key, "strings") && (b->place || b->view)) {
                /* Normalize a published unit in memory, leaving the pinned manifest and hash alone. */
                mpj *table = mpj_parse_decoded(v, (size_t)(ve - v), MS_JSON_DEPTH);
                size_t n = 0;
                char *flat = sh_catalog_fold(table, 0, NULL) ? mpj_dump_canonical(table, &n, NULL, 0) : NULL;
                mpj_free(table);
                if (!flat) { ms_fail(b, "The mod's strings need a name and text for each label."); break; }
                ms_text_put(&extra, "\"strings\":", 10);
                ms_text_put(&extra, flat, n);
                free(flat);
            } else ms_text_put(&extra, ks, (size_t)(ve - ks));
        }
    }
    if (block_v) {
        mpj_cursor o = { block_v, block_e };
        if (mpj_enter(&o, '{')) {
            int fields = 0;
            block_object = 1;
            while (mpj_next(&o, '}')) {
                if (!mpj_member(&o, key, sizeof key, &v, &ve)) break;
                ++fields;
                if (!strcmp(key, "format")) { if (!mpj_parse_num(v, ve, &format)) format = -1; }
                else if (!strcmp(key, "salt")) salt = ms_jstr(x, v, ve, 32);
            }
            /* A salt-only source uses the same versioned manifest as a
             * legacy format-2 descriptor (mb_source_format). */
            if (fields == 1 && salt) format = SH_MB_FORMAT;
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
        mpj_cursor o = { manifest, manifest + manifest_len };
        if (!sh_json_validate_ex(manifest, manifest_len, MS_JSON_DEPTH, &kind, &err) || kind != SH_JSON_OBJECT) {
            ms_fail(b, "The mod's build data is damaged. Press Refresh to build it again.");
        } else if (mpj_enter(&o, '{')) {
            while (mpj_next(&o, '}')) {
                if (!mpj_member(&o, key, sizeof key, &v, &ve)) break;
                if (!strcmp(key, "format")) { if (!mpj_parse_num(v, ve, &manifest_format)) manifest_format = -1; }
                else if (!strcmp(key, "campaign_plan")) {
                    if (ve - v == 4 && !memcmp(v, "true", 4)) campaign_plan = 1;
                    else if (ve - v == 5 && !memcmp(v, "false", 5)) campaign_plan = 0;
                    else ms_fail(b, "Check the campaign settings and press Refresh.");
                }
                else if (!strcmp(key, "salt")) manifest_salt = ms_jstr(x, v, ve, 32);
                else if (!strcmp(key, "build")) b->hash = ms_jstr(x, v, ve, 64);
                else if (!strcmp(key, "fonts")) { fonts = v; fonts_end = ve; }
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
                else if (!strcmp(key, "built")) { if (!mpj_parse_num(v, ve, &built)) built = 0; }
                else if (!strcmp(key, "registries") && v < ve && *v == '{') b->registries = ms_strndup(x, v, (size_t)(ve - v));
                else if (!strcmp(key, "spelled")) b->spelled = ms_jstr(x, v, ve, 32);
                else if (!strcmp(key, "units_of") && v < ve && *v == '[') {
                    /* a composition of units (modunit.h): the unit a miss is reported for is its first */
                    mpj_cursor a = { v, ve };
                    if (mpj_enter(&a, '[') && mpj_next(&a, ']')) b->unit = ms_jstr(x, a.p, mpj_skip_value(a.p, a.e), 64);
                }
                else if (!strcmp(key, "scripts") && v < ve && *v == '{') {
                    /* "node": true, a script registers an input: the mod gets its Script node row. */
                    mpj_cursor s = { v, ve };
                    const char *sv, *sve;
                    if (mpj_enter(&s, '{')) while (mpj_next(&s, '}')) {
                        if (!mpj_member(&s, key, sizeof key, &sv, &sve)) break;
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
            char *engine = sh_ma_json(salt, extra.p, extra.n, sh_strkey_author, &en);
            if (engine) { free(extra.p); extra.p = engine; extra.n = en; extra.cap = en + 1; }
            else if (en == (size_t)-1) extra.oom = 1;
            extra.n--;
        }
    }
    /* Editor IDs are literal even when they begin with an asset folder such as "materials/". */
    /* These rows are compiled and already use engine names. */
    if (fonts) {
        ms_text_put(&extra, members++ ? "," : "{", 1);
        ms_text_put(&extra, "\"fonts\":", 8);
        ms_text_put(&extra, fonts, (size_t)(fonts_end - fonts));
    }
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
    if (manifest && !b->cause && !b->place && !b->workshop) {
        sh_mb_sha256_hex(manifest, manifest_len, b->manifest_digest);
        if (x->switching) parsed = ms_published_inputs(x, b, &mounted);
    }
    if (!parsed && shadows_v && !b->cause) {
        mpj_cursor a = { shadows_v, shadows_e };
        if (mpj_enter(&a, '[')) while (mpj_next(&a, ']')) {
            const char *sv = a.p, *se = mpj_skip_value(a.p, a.e);
            char *s = ms_jstr(x, sv, se, MS_ANY_SIZE);
            a.p = se;
            if (!s) continue;
            if (!ms_grow((void **)&shadows, &cshadows, nshadows + 1, sizeof(char *))) { ms_fail(b, "out of memory"); break; }
            ms_lower(s);
            shadows[nshadows++] = s;
        }
    }
    if (campaign_plan >= 0 && !b->cause) {
        char *settings = NULL;
        if (!sh_mb_campaign_requirements(salt, (const char *)text, len, campaign_plan, &settings))
            ms_fail(b, "Check the campaign settings and press Refresh.");
        else if (settings) ms_parse_requirements(x, b, settings, settings + strlen(settings));
        free(settings);
    } else if (req_v && !b->cause) ms_parse_requirements(x, b, req_v, req_e);
    if (nshadows > 1) qsort(shadows, (size_t)nshadows, sizeof(char *), ms_str_cmp);
    if (!b->cause) {
        int pass;
        for (pass = 0; !parsed && pass < 2 && !b->cause; ++pass) {
            mpj_cursor a;
            a.p = pass ? stock_v : files_v;
            a.e = pass ? stock_e : files_e;
            if (!a.p) continue;
            if (mpj_enter(&a, '[')) while (!b->cause && mpj_next(&a, ']')) {
                mpj_cursor one = { a.p, mpj_skip_value(a.p, a.e) };
                a.p = one.e;
                ms_parse_file(x, b, &one, shadows, nshadows, pass);
            }
        }
        b->file_count = x->nfiles - b->first_file;
        b->authored_files = b->file_count;
        if (script_node || sh_skin_placeable(b->extra) || hud_placeable(b->extra)) b->placeable = 1;
        b->editor_only = (b->file_count > 0 || editor_member) && !b->req_text;
        for (i = b->first_file; i < b->first_file + b->file_count; ++i) {
            const ms_file *f = &x->files[i];
            b->total += f->size;   /* a pointer's is 0 */
            if (f->is_sedef && !f->is_shadow) b->has_rows = 1;
            if ((f->is_sedef && !f->is_shadow) ||
                (f->ptype && ((!_stricmp(f->ptype, "snapAIEncounter") && f->pname) ||
                              (!_stricmp(f->ptype, "snapModule") && !f->stock && !f->is_shadow)))) b->placeable = 1;
            if (!ms_editor_time(f->request) || strstr(f->request, "/mods/")) b->editor_only = 0;
            if (f->is_shadow && !f->is_restore) {
                b->has_shadows = 1;
                if (!b->scope_editor && ms_editor_time(f->request)) b->scope_editor = f->request;
            }
        }
    }
    free(shadows);
    free(text);
    /* Sizes only; hashes were verified at the build and install. */
    long long *sizes = !mounted && !b->cause && b->file_count && !b->place ?
        ms_folder_sizes(x, b) : NULL;
    for (i = b->first_file; !mounted && !b->cause && i < b->first_file + b->file_count; ++i) {
        ms_file *f = &x->files[i];
        long long got;
        if (f->stock) continue;   /* resolved against the installed game at install, read when served */
        got = sizes ? sizes[i - b->first_file] : ms_file_size(f->disk, &f->source_time);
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
    free(sizes);
    if ((x->startup || x->restore_missing) && !mounted &&
        !b->cause && manifest && !b->place && !b->workshop && b->file_count)
        ms_snapshot_begin(x, b, manifest, manifest_len);
    free(manifest);
    if (script_node && !b->cause) ms_script_node_row(x, b);
    if (!b->cause) ms_sdk_entity_rows(x, b);
}

/* ------------------------------------------------------------------ the Script node row */

/* The "categoryNameTag" of the first Toybox row the bundle adds, into out
 * ("" when it adds none): the mod's Script node joins the mod's own category. */
static void ms_row_category(ms_index *x, const ms_bundle *b, char *out, size_t cap)
{
    int i;
    out[0] = 0;
    for (i = b->first_file; i < b->first_file + b->file_count && i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        unsigned char *text;
        size_t len = 0;
        const char *p, *q;
        if (!f->is_sedef || f->is_shadow || f->stock) continue;
        text = ms_source_raw(x, &x->files[i], &len);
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
    const char *sv = NULL, *sve = NULL;
    if (!keys || !texts || count <= 0) return;
    if (e) {
        mpj_cursor c = { e, e + strlen(e) };
        char key[64];
        const char *v, *ve;
        if (mpj_enter(&c, '{')) while (mpj_next(&c, '}')) {
            if (!mpj_member(&c, key, sizeof key, &v, &ve)) break;
            if (!strcmp(key, "strings")) { sv = v; sve = ve; }
        }
    }
    for (i = 0; i < count; ++i) {
        if (!keys[i] || !keys[i][0] || !texts[i]) continue;
        /* A reference in another field is not a definition. */
        if (sv && *sv == '{') {
            mpj_cursor labels = { sv, sve };
            char label[256];
            const char *v, *ve;
            int found = 0;
            if (mpj_enter(&labels, '{')) while (mpj_next(&labels, '}')) {
                if (!mpj_member(&labels, label, sizeof label, &v, &ve)) break;
                if (!_stricmp(label, keys[i])) { found = 1; break; }
            }
            if (found) continue;
        }
        if (n++) ms_text_put(&ins, ",", 1);
        ms_text_put(&ins, "\"", 1);
        ms_text_jstr(&ins, keys[i]);
        ms_text_put(&ins, "\":\"", 3);
        ms_text_jstr(&ins, texts[i]);
        ms_text_put(&ins, "\"", 1);
    }
    if (!n || ins.oom) { free(ins.p); return; }
    if (!e) {
        ms_text_put(&out, "{\"strings\":{", 12);
        ms_text_put(&out, ins.p, ins.n);
        ms_text_put(&out, "}}", 2);
    } else {
        if (!sv) {
            const char *close = e + strlen(e);
            while (close > e && close[-1] != '}') --close;
            if (close <= e) { free(ins.p); return; }
            at = close - 1;
            pre = mpj_ws(e + 1, at) < at ? ",\"strings\":{" : "\"strings\":{";
            post = "}";
        } else if (*sv != '{') {
            ms_log("bundle '%s': its \"strings\" is not an object, so generated row titles were skipped", b->id);
            free(ins.p);
            return;
        } else {
            at = sv + 1;
            post = *mpj_ws(at, sve) == '}' ? "" : ",";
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

/* The row's labels join the bundle's flat strings table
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
    {
        char *req_dup = ms_strdup(x, request);
        char *pname_dup = ms_strndup(x, slash + 1, n - (size_t)(slash - rest) - 6);
        f = &x->files[x->nfiles];
        memset(f, 0, sizeof *f);
        f->bundle = (int)(b - x->bundles);
        f->disk = ms_strdup(x, path);
        free(path);
        f->blob = ms_strdup(x, blob);
        f->size = (uint64_t)len;
        type = sh_mb_decl_type(rest, (size_t)(slash - rest));
        f->ptype = type ? type : ms_strndup(x, rest, (size_t)(slash - rest));
        if (!req_dup || !f->disk || !f->blob || !f->ptype || !pname_dup) return 0;
        ms_lower(req_dup);
        ms_lower(pname_dup);
        f->request = req_dup;
        f->pname = pname_dup;
    }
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
    if (f->is_sedef && !f->is_shadow) b->has_rows = b->placeable = 1;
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
        raw = ms_source_raw(x, &x->files[i], &len);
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
    int workshop;            /* a Workshop release folder (absolute `rel`) */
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
    l->d[l->n].workshop = 0;
    l->n++;
    return 1;
}

static sh_modserve_workshop_source g_workshop_source;
void sh_modserve_set_workshop_source(sh_modserve_workshop_source source) { g_workshop_source = source; }

static void ms_workshop_push(void *context, const char *id, const char *folder)
{
    ms_scan_list *l = (ms_scan_list *)context;
    char *dir = folder ? _strdup(folder) : NULL, *rel = folder ? _strdup(folder) : NULL;
    (void)id;
    if (!dir || !rel) { free(dir); free(rel); return; }
    if (ms_scan_push(l, dir, rel, NULL, MS_SCAN_CHILD, 0)) l->d[l->n - 1].workshop = 1;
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

static void ms_note_held_folder(ms_index *x, const char *dir)
{
    char *path = dir ? sh_textf("%s\\mod.json", dir) : NULL;
    size_t len = 0;
    unsigned char *raw = path ? ms_read_whole(path, 64u << 20, &len) : NULL;
    char salt[SH_MODMANIFEST_SALT_CAP] = "";
    free(path);
    if (raw) {
        size_t start = len >= 3 && !memcmp(raw, "\xef\xbb\xbf", 3) ? 3 : 0;
        mpj *j = mpj_parse_decoded((const char *)raw + start, len - start, 128);
        const mpj *block = j ? mpj_get(j, SH_MB_BLOCK_KEY) : NULL;
        const mpj *s = block ? mpj_get(block, "salt") : NULL;
        if (s && s->type == MPJ_STR && s->text && sh_salt_valid(s->text, strlen(s->text))) {
            strcpy_s(salt, sizeof salt, s->text);
            ms_lower(salt);
        }
        mpj_free(j);
        HeapFree(GetProcessHeap(), 0, raw);
    }
    if (!salt[0]) {
        x->held_unknown = 1;
        return;
    }
    for (int i = 0; i < x->nheld_salts; ++i)
        if (!strcmp(x->held_salts[i], salt)) return;
    if (!ms_grow((void **)&x->held_salts, &x->cheld_salts, x->nheld_salts + 1, sizeof *x->held_salts)) {
        x->held_unknown = 1;
        return;
    }
    const char *dup = ms_strdup(x, salt);
    if (!dup) { x->held_unknown = 1; return; }
    x->held_salts[x->nheld_salts++] = dup;
}

/* One child folder: a mod, or an organizing folder. */
static void ms_scan_child(ms_index *x, ms_scan_item *at, ms_scan_list *stack)
{
    const char *leaf = strrchr(at->rel, '\\') ? strrchr(at->rel, '\\') + 1 : at->rel;
    char *probe;
    int is_mod, mark_files = x->nfiles, mark_needs = x->nneeds;
    ms_bundle *b;
    sh_composition_view view;
    mpj *side = NULL;
    int virtual_row = 0;
    memset(&view, 0, sizeof view);
    if (at->place) {
        /* A composition (composition_path.h) has no folder of files: its sidecar names its view. One written under
         * other builder rules waits for the cache to compose it again. */
        side = sh_composition_side(at->dir);
        char *vp = sh_composition_current(side) ? sh_composition_view_path(at->dir, side) : NULL;
        virtual_row = vp && sh_composition_view_read(vp, &view) && view.mod && view.build;
        free(vp);
        if (!virtual_row) { mpj_free(side); sh_composition_view_free(&view); return; }   /* nothing of the row is here */
        goto bundle;
    }
    /* The top-level mods\maps\ folder is never read. */
    if (at->top && !_stricmp(leaf, SH_MODSERVE_RETIRED_PLACES)) return;
    if (at->workshop) goto bundle;   /* a release folder: built where it was made, read as it is */
    probe = sh_textf("%s\\mod.json", at->dir);
    is_mod = probe && ms_file_size(probe, NULL) >= 0;
    free(probe);
    if (!is_mod) {
        probe = sh_textf("%s\\package.json", at->dir);
        is_mod = probe && ms_file_size(probe, NULL) >= 0;
        free(probe);
    }
    if (!is_mod) {
        /* Not a mod folder: an organizing folder, listed next. */
        if (ms_scan_push(stack, at->dir, at->rel, at->place, MS_SCAN_FOLDER, 0)) at->dir = at->rel = NULL;
        return;
    }
bundle:
    /* Local and subscribed releases obey one preference. Cached compositions
     * are map snapshots, including the stand-ins for missing local content. */
    if (!at->place && (sh_ms_disabled_folder(x->root, at->dir) || sh_ms_boot_pending_folder(at->dir))) {
        ms_note_held_folder(x, at->dir);
        return;
    }
    if (!ms_grow((void **)&x->bundles, &x->cbundles, x->nbundles + 1, sizeof(ms_bundle))) {
        mpj_free(side);
        sh_composition_view_free(&view);
        return;
    }
    b = &x->bundles[x->nbundles++];
    memset(b, 0, sizeof *b);
    b->dir = ms_strdup(x, at->dir);
    b->folder = ms_strdup(x, at->rel);
    b->place = at->place;
    b->workshop = at->workshop;
    b->first_file = x->nfiles;
    b->view = virtual_row ? &view : NULL;
    if (!b->dir || !b->folder) { ms_fail(b, "out of memory"); }
    else ms_parse_bundle(x, b);
    b->view = NULL;
    const mpj *roots = mpj_get(side, "stockRoots");
    if (roots && roots->type == MPJ_OBJ && roots->n) {
        b->stock_roots = ms_alloc(x, roots->n * sizeof *b->stock_roots);
        if (!b->stock_roots) ms_fail(b, "out of memory");
        else for (int i = 0; i < roots->n; i++) {
            const mpj *name = mpj_get(roots->items[i], "name"), *standin = mpj_get(roots->items[i], "standin");
            if (!name || name->type != MPJ_STR) continue;
            struct ms_stock_root *r = &b->stock_roots[b->nstock_roots];
            r->unit = ms_strdup(x, roots->keys[i]);
            r->name = ms_strdup(x, name->text);
            r->standin = standin && standin->type == MPJ_BOOL && standin->b;
            if (!r->unit || !r->name) { ms_fail(b, "out of memory"); break; }
            b->nstock_roots++;
        }
    }
    mpj_free(side);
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

void ms_scan_folder(ms_index *x, const char *top)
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
    /* The Workshop's release folders (modworkshop.h): one per subscribed mod, beside the store's own folders. */
    if (g_workshop_source) {
        size_t first = stack.n, a, z;
        (void)g_workshop_source(ms_workshop_push, &stack);
        for (a = first, z = stack.n; z > a + 1; a++, z--) {
            ms_scan_item t = stack.d[a];
            stack.d[a] = stack.d[z - 1];
            stack.d[z - 1] = t;
        }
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
int ms_same_area(const ms_bundle *a, const ms_bundle *b)
{
    if (!a->place || !b->place) return !a->place && !b->place;
    return !_stricmp(a->place, b->place);
}

/* One build per salt at the root: of two admitted folders of one salt the one built first keeps it (built
 * time, then folder path) and the other serves nothing until the store's next scan. Compositions are one per
 * map row. Runs before ms_resolve. */
void ms_one_per_area(ms_index *x)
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
            if (b->workshop != o->workshop) {
                /* mods\ before the Workshop: the player's own folder of the salt serves; the release waits */
                if (!b->workshop) continue;
                ms_fail(b, "your folder %s of this mod serves instead of its Workshop release", o->folder);
                b->admitted = 0;
                b->file_count = 0;
                ms_log("workshop release '%s' shadowed: %s", b->folder, b->cause);
                break;
            }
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

int ms_newer(const ms_index *x, int a, int b)   /* bundle a newer than bundle b */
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


mc_tok mc_next(mc_lex *l)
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

mc_tok mc_peek(mc_lex *l)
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


const ov_baked_decl_t *ms_baked_tile(const char *request)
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
char *ms_compose_files(const ms_index *x, const int *files, int n, size_t *len, int *added)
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


int ms_pstr_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

int ms_avail_build(ms_index *x, ms_avail *av)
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

int ms_unresolved(const ms_index *x, const ms_avail *av, const ms_file *f)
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

int ms_conflict_cmp(const void *a, const void *b)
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
int ms_resolve(ms_index *x)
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
        x->files[i].scope_last_body = NULL;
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

int ms_find(const ms_slot *slots, uint32_t mask, const char *name)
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
int ms_build_tables(ms_index *x)
{
    ms_key *keys;
    int i, n = 0, cap, dropped = 0;
    uint32_t nslots;
    cap = x->nfiles * 4 + 1;
    keys = (ms_key *)malloc(sizeof(ms_key) * (size_t)cap);
    if (!keys) return 0;
    for (i = 0; i < x->nfiles; ++i) {
        ms_file *f = &x->files[i];
        char *alias;
        const char *mesh;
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
        } else if (f->is_restore && sh_mb_is_map_material_decl(f->request) &&
                   !_strnicmp(f->request,"maps/game/",10)) {
            /* Raw map materials are also requested through the generated decl
             * namespace. Alias one provider so a page file has a single owner. */
            size_t size=strlen(f->request)+40;
            char *decl=(char*)ms_alloc(x,size),*tree=(char*)ms_alloc(x,size);
            if(!decl||!tree){free(keys);return 0;}
            snprintf(decl,size,"generated/decls/material/%s.decl",f->request);
            snprintf(tree,size,"decltree/material/%s.decl",f->request);
            keys[n++]=(ms_key){.key=decl,.file=i,.alias=1};
            keys[n++]=(ms_key){.key=tree,.file=i,.alias=1};
        } else if ((mesh = sh_ma_static_model_alias(f->request)) != NULL) {
            keys[n].key = mesh; keys[n].file = i; keys[n].alias = 1; n++;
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
    /* Editor preview blacklist lookup: blacklisted stock surfaces supplied by admitted bundles. */
    {
        uint32_t nr = 0, ni = 0;
        int pass;
        for (i = 0; i < x->nfiles; ++i) {
            const ms_file *f = &x->files[i];
            if (!x->bundles[f->bundle].admitted || !ms_surface(f) || !f->ptype || !f->pname) continue;
            if (sh_mb_snapmap_resource_blacklisted(f->ptype, f->pname) ||
                sh_mb_snapmap_resource_blacklisted(NULL, f->request))
                nr += 3;
            if (sh_mb_snapmap_image_blacklisted(f->pname) || sh_mb_snapmap_image_blacklisted(f->request))
                ni += 3;
        }
        if (nr) {
            nslots = ms_pow2(nr);
            x->preview_rslots = (ms_slot *)calloc(nslots, sizeof(ms_slot));
            if (!x->preview_rslots) return 0;
            x->preview_rmask = nslots - 1;
        }
        if (ni) {
            nslots = ms_pow2(ni);
            x->preview_islots = (ms_slot *)calloc(nslots, sizeof(ms_slot));
            if (!x->preview_islots) return 0;
            x->preview_imask = nslots - 1;
        }
        for (pass = 0; (nr || ni) && pass < 2; ++pass) {
            for (i = 0; i < x->nfiles; ++i) {
                const ms_file *f = &x->files[i];
                const ms_bundle *b = &x->bundles[f->bundle];
                if (!b->admitted || !ms_surface(f) || !f->ptype || !f->pname) continue;
                if ((b->place != NULL) != pass) continue;
                if (x->preview_rslots &&
                    (sh_mb_snapmap_resource_blacklisted(f->ptype, f->pname) ||
                     sh_mb_snapmap_resource_blacklisted(NULL, f->request))) {
                    size_t tl = strlen(f->ptype), nl = strlen(f->pname);
                    char *typed = (char *)ms_alloc(x, tl + nl + 2);
                    if (ms_find(x->preview_rslots, x->preview_rmask, f->pname) < 0)
                        ms_insert(x->preview_rslots, x->preview_rmask, f->pname, i);
                    if (ms_find(x->preview_rslots, x->preview_rmask, f->request) < 0)
                        ms_insert(x->preview_rslots, x->preview_rmask, f->request, i);
                    if (typed) {
                        memcpy(typed, f->ptype, tl);
                        typed[tl] = '/';
                        memcpy(typed + tl + 1, f->pname, nl + 1);
                        ms_lower(typed);
                        if (ms_find(x->preview_rslots, x->preview_rmask, typed) < 0)
                            ms_insert(x->preview_rslots, x->preview_rmask, typed, i);
                    }
                }
                if (x->preview_islots &&
                    (sh_mb_snapmap_image_blacklisted(f->pname) || sh_mb_snapmap_image_blacklisted(f->request))) {
                    size_t nl = strlen(f->pname);
                    char *bimg = (char *)ms_alloc(x, nl + 8);
                    if (ms_find(x->preview_islots, x->preview_imask, f->pname) < 0)
                        ms_insert(x->preview_islots, x->preview_imask, f->pname, i);
                    if (ms_find(x->preview_islots, x->preview_imask, f->request) < 0)
                        ms_insert(x->preview_islots, x->preview_imask, f->request, i);
                    if (bimg) {
                        memcpy(bimg, f->pname, nl);
                        memcpy(bimg + nl, ".bimage", 8);
                        ms_lower(bimg);
                        if (ms_find(x->preview_islots, x->preview_imask, bimg) < 0)
                            ms_insert(x->preview_islots, x->preview_imask, bimg, i);
                    }
                }
            }
        }
    }
    return 1;
}

int ms_provider(const ms_index *x, const char *type, const char *name)
{
    char key[640];
    size_t tl = strlen(type), nl = strlen(name);
    char *buf = tl + nl + 2 <= sizeof key ? key : malloc(tl + nl + 2);
    if (!buf) return -1;
    memcpy(buf, type, tl);
    buf[tl] = '\x01';
    memcpy(buf + tl + 1, name, nl + 1);
    int at = ms_find(x->pslots, x->pmask, buf);
    if (buf != key) free(buf);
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

void ms_resolve_needs(ms_index *x)
{
    int i;
    for (i = 0; i < x->nneeds; ++i) x->needs[i].file = ms_need_provider(x, x->needs[i].type, x->needs[i].name);
    for (i = 0; i < x->nfiles; ++i) x->files[i].consumers = 0;
    for (i = 0; i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        for (int j = 0; j < f->need_count; ++j) {
            int at = f->need_first + j;
            ms_need *edge = &x->needs[at];
            if (edge->file < 0) continue;
            ms_file *provider = &x->files[edge->file];
            edge->consumer = i;
            edge->next_consumer = provider->consumers;
            provider->consumers = at + 1;
        }
    }
}

/* The editor closure: every served file of an admitted bundle that adds editor rows, and every served file one
 * of those needs, at any depth. What the engine creates while registering, parsing or reloading one is kept for
 * the session (sh_modserve_step.persist). The whole bundle counts, since a later row can name a decl a map pass
 * already registered. A path two builds of one salt carry is marked on its winner and the needs of every
 * build are followed; the mark is made once per index, before any map says which build it serves. */
void ms_mark_editor_closure(ms_index *x)
{
    int *queue, nq = 0, qh = 0, i, k, a;
    if (!x->nfiles) return;
    queue = (int *)malloc(sizeof(int) * (size_t)x->nfiles);
    if (!queue) return;
    /* Walk the rows first. Only their actual graph can supply stock files beside a pinned slice.
     * Then keep the remaining files in row-bearing bundles for the existing lifetime contract. */
    for (int rows_only = 1; rows_only >= 0; --rows_only) {
        for (i = 0; i < x->nfiles; ++i) {
            const ms_file *f = &x->files[i];
            int w = f->served ? i : f->alt_of;
            if (w < 0 || x->files[w].editor_closure || !x->bundles[f->bundle].admitted ||
                !(f->is_sedef || (!rows_only && x->bundles[f->bundle].has_rows))) continue;
            if (w != i && strcmp(x->bundles[x->files[w].bundle].id, x->bundles[f->bundle].id)) continue;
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
                    if (p < 0 || !x->files[p].served) continue;
                    if (rows_only) x->files[p].editor_dependency = 1;
                    if (x->files[p].editor_closure) continue;
                    x->files[p].editor_closure = 1;
                    queue[nq++] = p;
                }
            }
        }
    }
    free(queue);
}
