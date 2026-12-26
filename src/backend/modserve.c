/* modserve.c -- serving, lookup, open/cache, direct actors, queries and refresh. */
#include "modserve_internal.h"
#include "player_skin_def.h"
#include "player_hud_def.h"
#include "modunit.h"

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

const ms_file *ms_lookup_file(const ms_index **out_index, const char *request)
{
    return ms_lookup_file_ex(out_index, request, 1);
}

int sh_modserve_module_served(const char *module_name)
{
    const ms_index *x = NULL;
    const ms_file *f;
    char prefix[14];
    int i, served;
    if (!module_name) return 0;
    for (i = 0; i < 13 && module_name[i]; ++i) prefix[i] = module_name[i] == '\\' ? '/' : module_name[i];
    prefix[i] = 0;
    if (_stricmp(prefix, "maps/modules/") != 0) return 0;
    sh_modserve_read_begin();
    f = ms_lookup_file(&x, module_name);
    served = f && f->ptype && !strcmp(f->ptype, "snapModule");
    sh_modserve_read_end();
    return served;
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

int sh_modserve_replaces_resource(const char *request)
{
    const ms_file *f;
    size_t len;
    int replaced;
    sh_modserve_read_begin();
    f = ms_lookup_file(NULL, request);
    replaced = f && (!f->is_restore || ms_body_of(f, &len) != NULL);
    sh_modserve_read_end();
    return replaced;
}

int sh_modserve_lookup_indexed(const char *request, sh_modserve_hit *out)
{
    int r;
    InterlockedIncrement(&g_readers);
    r = ms_lookup_hit(request, out, 0);
    InterlockedDecrement(&g_readers);
    return r;
}

/* A held declaration can outlive its provider. Only the selected build's real entityDef is editable.
 * Cached compositions participate when their map selects them. */
static const ms_file *ms_editable_inherit(const ms_index *x, int winner, int require_listed)
{
    const ms_file *f;
    const ms_bundle *b;
    int pick;
    if (winner < 0 || !x->files[winner].served || (pick = ms_scoped(x, winner)) < 0) return NULL;
    f = &x->files[pick];
    b = &x->bundles[f->bundle];
    if (!b->admitted || f->withdrawn || f->actor_standin || !ms_is_type(f->ptype, "entityDef") ||
        !f->pname || _strnicmp(f->pname, "mods/", 5)) return NULL;
    if (b->rank < 0 && (!b->root_build || (require_listed && sh_modserve_scope_enabled()))) return NULL;
    return f;
}

sh_dt *sh_modserve_inherit_decl(const char *name)
{
    const ms_index *x;
    const ms_file *f;
    sh_dt *tree = NULL;
    if (!name || _strnicmp(name, "mods/", 5)) return NULL;
    sh_modserve_read_begin();
    x = g_index;
    f = x ? ms_editable_inherit(x, ms_provider(x, "entityDef", name), 0) : NULL;
    if (f) {
        size_t len = 0;
        unsigned char *owned = NULL;
        const unsigned char *bytes = ms_body_of(f, &len);
        if (!bytes) bytes = owned = ms_file_raw(f, &len);
        if (bytes) tree = sh_dt_parse((const char *)bytes, len, NULL, 0);
        if (owned) HeapFree(GetProcessHeap(), 0, owned);
    }
    sh_modserve_read_end();
    return tree;
}

int sh_modserve_inherit_available(const char *name, int require_listed)
{
    const ms_index *x;
    int ok;
    if (!name || _strnicmp(name, "mods/", 5)) return 1;
    sh_modserve_read_begin();
    x = g_index;
    ok = x && ms_editable_inherit(x, ms_provider(x, "entityDef", name), require_listed) != NULL;
    sh_modserve_read_end();
    return ok;
}

char *sh_modserve_mod_inherits(void)
{
    const ms_index *x;
    ms_text names = {0};
    sh_modserve_read_begin();
    x = g_index;
    for (int i = 0; x && i < x->nfiles && !names.oom; ++i) {
        const ms_file *f = &x->files[i];
        if (!ms_is_type(f->ptype, "entityDef")) continue;
        const ms_file *provider = ms_editable_inherit(x, i, 0);
        if (provider) {
            ms_text_put(&names, provider->pname, strlen(provider->pname));
            ms_text_put(&names, "\n", 1);
        }
    }
    sh_modserve_read_end();
    if (names.oom) { free(names.p); return NULL; }
    return names.p;
}

/* Check the buffer actually read. A writer can replace a local file between resolving its path and opening it. */
static unsigned char *ms_read_payload(const ms_file *f, const char *path, int verify, size_t *len)
{
    unsigned char *buf = ms_read_whole(path, (size_t)f->size, len);
    if (buf) {
        char hex[SH_MB_HASH_HEX + 1];
        if (verify) sh_mb_sha256_hex(buf, *len, hex);
        if (*len == f->size && (!verify || !strcmp(hex, f->blob))) return buf;
        HeapFree(GetProcessHeap(), 0, buf);
        *len = 0;
    }
    return NULL;
}

/* The bytes of one indexed file (process heap), or NULL: a stock pointer's installed bytes, else the file at
 * its indexed size. A pointer the reader cannot answer falls back to a same-hash copy in the bundle folder. */
unsigned char *ms_file_raw(const ms_file *f, size_t *len)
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
    buf = ms_read_payload(f, f->disk, f->external, len);
    if (!buf && f->view_file && g_blob_source) {
        /* The pin can outlive either path: Clear cache may unlink a duplicate, or a fetch may replace an edit. */
        char *path = g_blob_source(f->blob, f->size);
        if (path && _stricmp(path, f->disk)) buf = ms_read_payload(f, path, 1, len);
        free(path);
    }
    return buf;
}

static sh_modserve_material_fn volatile g_material_filter;
volatile LONG g_filter_epoch = 1;
static int (*volatile g_product_owner)(const char *request);

void sh_modserve_set_product_owner(int (*owns)(const char *request))
{
    InterlockedExchangePointer((PVOID volatile *)&g_product_owner, (PVOID)owns);
}

int ms_product_request(const char *request)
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
    InterlockedIncrement(&g_filter_epoch);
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
         _stricmp(f->ptype, "env") && _stricmp(f->ptype, "gorewounds") && _stricmp(f->ptype, "entitydef") &&
         _stricmp(f->ptype, "weapon") && _stricmp(f->ptype, "statuseffect") && _stricmp(f->ptype, "perks") &&
         _stricmp(f->ptype, "perk") && _stricmp(f->ptype, "jumpboots") && _stricmp(f->ptype, "lootdrop") &&
         _stricmp(f->ptype, "throwable") && _stricmp(f->ptype, "sound")))
        return NULL;
    state = InterlockedCompareExchange(&m->look_state, 0, 0);
    if (state == 1) return NULL;
    if (state == 2) {
        *len = m->look_len;
        return (const unsigned char *)InterlockedCompareExchangePointer((PVOID volatile *)&m->look, NULL, NULL);
    }
    LONG epoch = InterlockedCompareExchange(&g_filter_epoch, 0, 0);
    fn = (sh_modserve_material_fn)InterlockedCompareExchangePointer((PVOID volatile *)&g_material_filter, NULL, NULL);
    if (!fn || !(raw = ms_file_raw(f, &n))) return NULL;
    why[0] = 0;
    r = fn(f->request, (const char *)raw, n, &out, &out_n, why, sizeof why);
    switch (r) {
    case 0:
        InterlockedExchange(&m->plain_epoch, epoch);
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
    if (!x || !InterlockedCompareExchange((volatile LONG *)&x->views_live, 0, 0) || !x->nkeys || !request) return NULL;
    __try { f = ms_find(x->slots, x->mask, request); }
    __except (EXCEPTION_EXECUTE_HANDLER) { f = -1; }
    if (f < 0) return NULL;
    for (k = -1; !hit && k < x->files[f].alt_count; ++k) {
        const ms_file *c = &x->files[k < 0 ? f : x->alts[x->files[f].alt_first + k]];
        if (InterlockedCompareExchange((volatile LONG *)&c->view_off, 0, 0) != 1 || c->edit || c->withdrawn) continue;   /* rule content: no miss */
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

/* Pin the published table while a main-thread placement is in flight.
 * Marks are private to that transaction, never permissions for file reads. */
typedef struct ms_placement {
    const ms_index *index;
    unsigned revision;
    unsigned char *files, *bundles, *dirty;
} ms_placement;
static __declspec(thread) ms_placement t_placement;
static __declspec(thread) unsigned t_placement_nested;

int sh_modserve_placement_active(void)
{
    const ms_index *x = t_placement.index;
    return !t_placement_nested && x && x == g_index && x->scope_revision == t_placement.revision;
}

static int ms_outside_placement(const ms_index *x, const ms_file *f)
{
    return x == t_placement.index && sh_modserve_placement_active() &&
           t_placement.bundles[f->bundle] && !t_placement.files[f - x->files];
}

/* Only the placement's ledger sweep is narrowed. Keep every shared or
 * changing provider, even if the current tile does not refer to it. */
int sh_modserve_placement_tracks(const char *request)
{
    if (!sh_modserve_placement_active()) return 1;
    const ms_index *x = NULL;
    const ms_file *f = ms_lookup_file(&x, request);
    if (!f) return 0;
    if (x != t_placement.index || f->refresh || f->is_shadow || f->alt_count ||
        f->alt_of >= 0 || f->edit || f->registry || f->product || f->stock) return 1;
    if (!x->bundles[f->bundle].root_build || x->bundles[f->bundle].place) return 1;
    return x->bundles[f->bundle].rank >= 0 && !ms_outside_placement(x, f);
}

static __declspec(thread) sh_modserve_preview *t_preview;

void sh_modserve_preview_begin(sh_modserve_preview *p)
{
    memset(p, 0, sizeof *p);
    sh_modserve_read_begin();
    p->index = g_index;
    p->parent = t_preview;
    t_preview = p;
}

void sh_modserve_preview_denied(void) { if (t_preview) t_preview->issues |= 1; }
void sh_modserve_preview_miss(void) { if (t_preview) ++t_preview->misses; }

void sh_modserve_preview_end(sh_modserve_preview *p, void *object, int success)
{
    ms_file *f = p->file;
    t_preview = p->parent;
    if (!success) p->issues |= 2;
    if (t_preview) {
        t_preview->issues |= p->issues;
        t_preview->misses += p->misses;
    }
    if (f && p->index == g_index) {
        f->preview_issues = p->issues;
        f->preview_text = p->text;
        f->preview_misses = p->misses;
        InterlockedExchangePointer(&f->preview_object, object);
    }
    sh_modserve_read_end();
}

/* Only the two intercepted, off-valued blacklist matchers have an
 * observable decision at each lookup. Other gates always require repair. */
int ms_preview_gates(const ms_bundle *b)
{
    if (!b->req_ncvars || b->req_nact || b->req_ndeact || b->req_lost_to || b->req_rules_off) return 0;
    for (int k = 0; k < b->req_ncvars; ++k) {
        const char *name = b->req_cvars[k].name;
        if ((_stricmp(name, "g_useResourceBlackList") && _stricmp(name, "g_useImageBlackList")) ||
            !sh_map_cvar_same(b->req_cvars[k].value, "0")) return 0;
    }
    return 1;
}

/* This is an execution filter on the editor placement plan. Start from
 * placed rows, their entity definitions and shared overrides. Follow
 * the current providers of all their dependencies. Play still resolves
 * its own complete view, including gameplay-only files and dynamic lookups. */
static void ms_enqueue(unsigned char *seen, int *queue, int *count, int i)
{
    if (i >= 0 && !seen[i]) { seen[i] = 1; queue[(*count)++] = i; }
}

/* One bounded batch per preview or map. The worker owns only paths,
 * digests and publication-relative IDs, never native or arena pointers. */
#define MS_PREFETCH_BYTES (64u << 20)
#define MS_PREFETCH_MIN (64u << 10)
typedef struct ms_mesh_read {
    struct ms_mesh_read *next;
    LONG ticket;
    uint64_t source;
    size_t length;
    char *path, hash[SH_MB_HASH_HEX + 1];
    unsigned char *bytes;
} ms_mesh_read;

static volatile LONG g_mesh_ticket, g_mesh_busy;
static SRWLOCK g_mesh_lock = SRWLOCK_INIT;
static ms_mesh_read *g_mesh_ready;

static void ms_mesh_free(ms_mesh_read *job)
{
    while (job) {
        ms_mesh_read *next = job->next;
        if (job->bytes) HeapFree(GetProcessHeap(), 0, job->bytes);
        free(job->path);
        free(job);
        job = next;
    }
}

void sh_modserve_cancel_mesh(void)
{
    InterlockedIncrement(&g_mesh_ticket);
    AcquireSRWLockExclusive(&g_mesh_lock);
    ms_mesh_read *old = g_mesh_ready;
    g_mesh_ready = NULL;
    ReleaseSRWLockExclusive(&g_mesh_lock);
    ms_mesh_free(old);
}

static DWORD WINAPI ms_mesh_worker(void *arg)
{
    ms_mesh_read *pending = arg;
    while (pending && pending->ticket == g_mesh_ticket) {
        size_t length;
        ms_mesh_read *job = pending;
        pending = job->next;
        job->next = NULL;
        job->bytes = ms_read_whole(job->path, job->length, &length);
        if (job->bytes && job->length == length && job->ticket == g_mesh_ticket) {
            char hash[SH_MB_HASH_HEX + 1];
            sh_mb_sha256_hex(job->bytes, length, hash);
            if (!_stricmp(hash, job->hash)) {
                AcquireSRWLockExclusive(&g_mesh_lock);
                if (job->ticket == g_mesh_ticket) {
                    job->next = g_mesh_ready;
                    g_mesh_ready = job;
                    job = NULL;
                }
                ReleaseSRWLockExclusive(&g_mesh_lock);
            }
        }
        ms_mesh_free(job);
    }
    ms_mesh_free(pending);
    InterlockedExchange(&g_mesh_busy, 0);
    return 0;
}

#ifdef SH_MODSERVE_TESTING
int sh_modserve_test_mesh_ready(void)
{
    ULONGLONG until = GetTickCount64() + 5000;
    while (g_mesh_busy && GetTickCount64() < until) Sleep(1);
    AcquireSRWLockShared(&g_mesh_lock);
    int ready = g_mesh_ready != NULL;
    ReleaseSRWLockShared(&g_mesh_lock);
    return ready;
}
#endif

static unsigned char *ms_mesh_take(const ms_index *x, const ms_file *f, size_t *length)
{
    if (f->size < MS_PREFETCH_MIN) return NULL;
    uint64_t source = ((uint64_t)x->publication << 32) | (unsigned)(f - x->files);
    if (!TryAcquireSRWLockExclusive(&g_mesh_lock)) return NULL;
    ms_mesh_read **at = &g_mesh_ready;
    while (*at && (*at)->source != source) at = &(*at)->next;
    ms_mesh_read *job = *at;
    if (!job || job->ticket != g_mesh_ticket) {
        ReleaseSRWLockExclusive(&g_mesh_lock);
        return NULL;
    }
    *at = job->next;
    job->next = NULL;
    ReleaseSRWLockExclusive(&g_mesh_lock);
    unsigned char *bytes = job->bytes;
    job->bytes = NULL;
    *length = job->length;
    ms_mesh_free(job);
    ms_log("preview: used %zu prepared bytes", *length);
    return bytes;
}

/* A placed encounter names its entityDef, while the render model hangs
 * off a differently named Toybox row. Don't guess between shared rows. */
static int ms_entity_row(const ms_index *x, int entity)
{
    int row = -1;
    if (entity < 0) return -1;
    const ms_file *actor = &x->files[entity];
    for (int e = actor->consumers; e; e = x->needs[e - 1].next_consumer) {
        int i = x->needs[e - 1].consumer;
        const ms_file *f = &x->files[i];
        if (!f->is_sedef || f->is_shadow || f->bundle != actor->bundle || !f->served) continue;
        if (row >= 0 && row != i) return -1;
        row = i;
    }
    return row;
}

static void ms_prepare_payloads(const ms_index *x, const char *const *names, size_t count, int preview)
{
    if (!x || !x->publication || !g_cache_enabled || InterlockedCompareExchange(&g_mesh_busy, 1, 0)) return;
    sh_modserve_cancel_mesh();
    LONG ticket = g_mesh_ticket;
    ms_mesh_read *job = NULL, **tail = &job;
    size_t left = MS_PREFETCH_BYTES;
    {
        unsigned char *seen = calloc((size_t)x->nfiles + 1, 1);
        int *queue = malloc(((size_t)x->nfiles + 1) * sizeof *queue);
        int n = 0, jobs = 0;
        if (seen && queue) {
            ms_enqueue(seen, queue, &n, preview);
            for (size_t j = 0; j < count; ++j) {
                if (!names[j]) continue;
                if (!_strnicmp(names[j], "maps/modules/mods/", 18)) {
                    int root = ms_find(x->slots, x->mask, names[j]);
                    if (root >= 0) {
                        root = ms_scoped(x, root);
                        ms_enqueue(seen, queue, &n, ms_module_model(x, root));
                        ms_enqueue(seen, queue, &n, root);
                    }
                    continue;
                }
                if (_strnicmp(names[j], "mods/", 5)) continue;
                int w = ms_provider(x, "snapeditorentitydef", names[j]);
                if (w < 0) {
                    int ent = ms_provider(x, "entitydef", names[j]);
                    w = ms_entity_row(x, ent);
                    if (w < 0) w = ent;
                }
                if (w >= 0) ms_enqueue(seen, queue, &n, ms_scoped(x, w));
            }
            for (int i = 0; i < n; ++i) {
                const ms_file *f = &x->files[queue[i]];
                if (!f->withdrawn && !f->refresh && !f->external && !f->is_shadow &&
                    !f->stock && !f->view_file && !f->product && f->disk && f->blob &&
                    f->size >= MS_PREFETCH_MIN && f->size <= left && strlen(f->blob) == SH_MB_HASH_HEX &&
                    (ms_is_type(f->ptype, "model") || ms_is_type(f->ptype, "baseModel") ||
                     ms_is_type(f->ptype, "image") || ms_is_type(f->ptype, "cm") ||
                     ms_is_type(f->ptype, "aas"))) {
                    ms_mesh_read *item = calloc(1, sizeof *item);
                    if (!item || !(item->path = _strdup(f->disk))) { free(item); break; }
                    item->ticket = ticket;
                    item->source = ((uint64_t)x->publication << 32) | (unsigned)queue[i];
                    item->length = (size_t)f->size;
                    memcpy(item->hash, f->blob, sizeof item->hash);
                    *tail = item;
                    tail = &item->next;
                    left -= item->length;
                    if (++jobs == 128 || left < MS_PREFETCH_MIN) break;
                }
                for (int j = 0; j < f->need_count; ++j) {
                    int w = x->needs[f->need_first + j].file;
                    if (w >= 0) ms_enqueue(seen, queue, &n, ms_scoped(x, w));
                }
            }
        }
        free(seen);
        free(queue);
    }
    if (job && QueueUserWorkItem(ms_mesh_worker, job, WT_EXECUTEDEFAULT)) return;
    ms_mesh_free(job);
    InterlockedExchange(&g_mesh_busy, 0);
}

void sh_modserve_prepare_mesh(const char *const *names, size_t count)
{
    if (!names || !count) return;
    sh_modserve_read_begin();
    ms_prepare_payloads(g_index, names, count, -1);
    sh_modserve_read_end();
}

void sh_modserve_placement_end(void)
{
    if (t_placement_nested) {
        --t_placement_nested;
        return;
    }
    if (!t_placement.index) return;
    free(t_placement.files);
    memset(&t_placement, 0, sizeof t_placement);
    sh_modserve_read_end();
}

/* The conductor lists every actor type in its pack. Listing a sibling
 * there does not place it. Retain the actor through the Toybox row or
 * encounter that actually uses it, and keep all non-catalog dependencies. */
static int ms_placement_catalog_edge(const ms_index *x, const ms_file *f, int provider)
{
    if (!f->edit || strcmp(f->request, SH_MB_REGISTRY_CONDUCTOR)) return 0;
    const ms_file *actor = &x->files[provider];
    if (actor->bundle != f->bundle || actor->is_shadow || !ms_is_type(actor->ptype, "entityDef")) return 0;
    /* Summoned actors may have no tile. Defer only the catalog edge.
     * A real dependency from the selected unit still reaches the actor. */
    if (ms_conductor_actor(x, provider)) return 1;
    for (int e = actor->consumers; e; e = x->needs[e - 1].next_consumer) {
        const ms_file *row = &x->files[x->needs[e - 1].consumer];
        if (row->is_sedef && row->bundle == f->bundle && !row->is_shadow) return 1;
    }
    return 0;
}

static int ms_hud_file(const ms_index *x, int b, const char *name);
static int ms_skin_anchors(const ms_index *x, int b, const char *name, int *other);

/* Virtual choices in a mixed pickup pack have a catalog identity instead
 * of their own Toybox decl. A skin can have two independent models. */
static int ms_placement_choice(const ms_index *x, const char *name, int *other)
{
    char salt[SH_MODSERVE_HASH_HEX + 1];
    if (!ms_request_salt(name, salt)) return -1;
    int b = ms_salt_in(x, salt, NULL, "");
    if (b < 0) return -1;
    int at = ms_skin_anchors(x, b, name, other);
    if (at < 0) at = ms_hud_file(x, b, name);
    if (at < 0 || !x->files[at].served || ms_scoped(x, at) != at ||
        (*other >= 0 && (!x->files[*other].served || ms_scoped(x, *other) != *other))) {
        *other = -1;
        return -1;
    }
    return at;
}

static int ms_placement_begin(const char *const *names, size_t count,
                              const char *const *incoming, size_t incoming_count)
{
    ms_placement p = {0};
    const ms_index *x;
    int *queue = NULL, n = 0, work = 0;
    /* Native preparation can re-enter editor work. A nested pass uses
     * the full plan and cannot release the outer pass's read reference. */
    if (t_placement.index) {
        ++t_placement_nested;
        return 0;
    }
    if ((count && !names) || (incoming_count && !incoming) || count > SIZE_MAX - incoming_count ||
        !(count + incoming_count)) return 0;
    sh_modserve_read_begin();
    x = g_index;
    if (!x || !x->nfiles) goto fallback;
    p.index = x;
    p.revision = x->scope_revision;
    p.files = calloc(2 * (size_t)x->nfiles + x->nbundles, 1);
    queue = malloc(sizeof(int) * (size_t)x->nfiles);
    if (!p.files || !queue) goto fallback;
    p.dirty = p.files + x->nfiles;
    p.bundles = p.dirty + x->nfiles;
    for (size_t i = 0; i < count + incoming_count; ++i) {
        const char *name = i < count ? names[i] : incoming[i - count];
        int module = name && !_strnicmp(name, "maps/modules/mods/", 18);
        if (!name || (!module && _strnicmp(name, "mods/", 5))) {
            if (i >= count) goto fallback;
            continue;
        }
        char *lower = _strdup(name);
        if (!lower) goto fallback;
        ms_lower(lower);
        int row = module ? ms_provider(x, "snapmodule", lower) : ms_provider(x, "snapeditorentitydef", lower);
        int ent = -1;
        if (module) {
            size_t len = strlen(lower);
            if (row < 0 || len <= 23 || strcmp(lower + len - 5, ".decl")) { free(lower); goto fallback; }
            lower[len - 5] = 0;
            ent = ms_provider(x, "snapmoduleinfo", lower + 13);
        } else {
            ent = ms_provider(x, "entitydef", lower);
            /* A placed pickup may name its entity and its weapon separately.
             * A paste, unlike the live listing, must identify a complete tile. */
            if (row < 0 && i < count) {
                if (ent < 0) ent = ms_provider(x, "weapon", lower);
                if (ent < 0) ent = ms_provider(x, "snapaiencounter", lower);
                if (ent < 0) row = ms_placement_choice(x, lower, &ent);
            }
        }
        free(lower);
        if (row < 0 && ent < 0) goto fallback;
        int root = ms_scoped(x, row >= 0 ? row : ent);
        if (root < 0) goto fallback;
        int b = x->files[root].bundle;
        const ms_bundle *bundle = &x->bundles[b];
        if (!bundle->root_build || bundle->place || bundle->rank < 0 ||
            (!module && !bundle->has_rows) || (bundle->req_text && !ms_preview_gates(bundle))) {
            if (i >= count) goto fallback;
            continue;
        }
        if (row < 0 && i >= count) goto fallback;
        p.bundles[b] = 1;
        ms_enqueue(p.files, queue, &n, root);
        if (module) ms_enqueue(p.files, queue, &n, ms_module_model(x, root));
        if (ent >= 0) ms_enqueue(p.files, queue, &n, ms_scoped(x, ent));
    }
    if (!n) goto fallback;
    /* Registry composition and picker discovery still see the whole
     * bundle. Follow shared edits, changed providers and overrides even
     * when the placed row does not name them. Private sibling weapons
     * and encounters are loaded by their own placement or by Play. */
    for (int b = 0; b < x->nbundles; ++b) {
        const ms_bundle *bundle = &x->bundles[b];
        if (!p.bundles[b]) continue;
        for (int i = bundle->first_file; i < bundle->first_file + bundle->file_count; ++i) {
            const ms_file *f = &x->files[i];
            if ((f->is_shadow && !ms_surface(f)) || f->registry || f->layout_anchor || f->edit || f->refresh ||
                (f->is_decl && !f->is_sedef && !f->editor_dependency && !f->stock &&
                 !f->is_closure && f->pname && _strnicmp(f->pname, "mods/", 5)))
                ms_enqueue(p.files, queue, &n, i);
        }
    }
    for (int q = 0; q < n; ++q) {
        const ms_file *f = &x->files[queue[q]];
        /* Registry-assigned encounter and single-demon edges are not
         * necessarily expressed in the author's dependency table. */
        if (f->encounter_need) ms_enqueue(p.files, queue, &n, ms_scoped(x, f->encounter_need - 1));
        for (int k = 0; k < f->need_count; ++k) {
            int w = x->needs[f->need_first + k].file;
            if (w < 0 || ms_placement_catalog_edge(x, f, w)) continue;
            ms_enqueue(p.files, queue, &n, ms_scoped(x, w));
        }
    }
    int selected = n;
    n = 0;
    for (int i = 0; i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        if (!p.files[i]) continue;
        int pending = f->opened_ungated && !f->reparse_tried;
        if (p.bundles[f->bundle] && !f->withdrawn && f->is_decl && !ms_surface(f) &&
            (pending || (ms_plannable(x, f) && !f->is_sedef && f->plan_seen != 1 && !f->reg_state))) work = 1;
        if (f->withdrawn || f->refresh || (pending && f->is_decl && !ms_surface(f) &&
            (!f->preview_object || f->preview_issues || f->alt_count || f->alt_of >= 0 ||
             f->is_shadow || !ms_preview_gates(ms_gate_of(x, f)))))
            ms_enqueue(p.dirty, queue, &n, i);
    }
    /* A successful parent parse alone cannot prove a valid child. */
    for (int q = 0; q < n; ++q) {
        const ms_file *f = &x->files[queue[q]];
        int w = f->alt_of < 0 ? queue[q] : f->alt_of;
        for (int e = x->files[w].consumers; e; e = x->needs[e - 1].next_consumer) {
            int i = x->needs[e - 1].consumer;
            if (p.files[i]) ms_enqueue(p.dirty, queue, &n, i);
        }
    }
    if (x != g_index || x->scope_revision != p.revision) goto fallback;
    free(queue);
    t_placement = p;
    ms_log("preview: %d files in dependency closure, %d with unsettled inputs", selected, n);
    return work;
fallback:
    free(p.files);
    free(queue);
    sh_modserve_read_end();
    return 0;
}

int sh_modserve_placement_begin(const char *const *names, size_t count)
{
    return ms_placement_begin(names, count, NULL, 0);
}

int sh_modserve_paste_begin(const char *const *live, size_t live_count,
                           const char *const *incoming, size_t incoming_count)
{
    if (!incoming_count || sh_modserve_scope_mode_get() != SH_MODSERVE_MODE_EDITOR)
        return ms_placement_begin(NULL, 0, NULL, 0);
    return ms_placement_begin(live, live_count, incoming, incoming_count);
}

/* Local editor opens and My Maps can use the same resolved roots as
 * placement. A changed scope, a pin or an unresolved root falls back to
 * the full plan. The Play view owns its own dependency selection. */
void sh_modserve_map_preview_roots(const char *const *names, size_t count)
{
    if (t_placement.index) return;
    if (names && count) (void)sh_modserve_placement_begin(names, count);
    sh_modserve_read_begin();
    const ms_index *x = g_index;
    int valid = sh_modserve_placement_active();
    if (x) {
        for (int i = 0; i < x->nfiles; ++i) {
            ms_file *f = &x->files[i];
            f->defer_revision = valid && ms_outside_placement(x, f) ? t_placement.revision : 0;
        }
    }
    sh_modserve_read_end();
    sh_modserve_placement_end();
}

int sh_modserve_map_prune(sh_modserve_plan *plan)
{
    int n = 0, before = plan->count;
    if (plan->blocked || sh_modserve_scope_mode_get() != SH_MODSERVE_MODE_EDITOR) return 0;
    sh_modserve_read_begin();
    const ms_index *x = g_index;
    if (x && x->scope_revision) {
        for (int i = 0; i < before; ++i) {
            const ms_file *f = ms_serving_file(x, plan->steps[i].file);
            if (f->defer_revision != x->scope_revision) plan->steps[n++] = plan->steps[i];
        }
        plan->count = n;
    }
    sh_modserve_read_end();
    return before - plan->count;
}

/* Prune only after resolving the complete plan so missing or blocked
 * dependencies still propagate in the original order. */
int sh_modserve_placement_prune(sh_modserve_plan *plan)
{
    const ms_index *x = t_placement.index;
    int n = 0, before = plan->count;
    if (!sh_modserve_placement_active() || plan->blocked) return 0;
    for (int i = 0; i < before; ++i) {
        const ms_file *f = ms_serving_file(x, plan->steps[i].file);
        if (ms_outside_placement(x, f)) continue;
        if (!f->withdrawn && !f->refresh && !t_placement.dirty[f - x->files]) {
            if (f->reg_state == 1 && f->plan_seen) continue;
            /* An untouched catalog source can still be demand-loaded.
             * Skipping it here obliges Play to complete the unit. */
            if (f->plan_seen == -1 && !f->opened_ungated && !f->is_shadow) continue;
        }
        plan->steps[n++] = plan->steps[i];
    }
    plan->count = n;
    return before - n;
}

int sh_modserve_preview_matches(const char *request, const void *object, int *misses)
{
    const ms_index *x;
    int result = 0;
    sh_modserve_read_begin();
    const ms_file *f = ms_lookup_file(&x, request);
    if (f && f->opened_ungated && !f->is_shadow && !f->withdrawn && !f->refresh &&
        !f->alt_count && f->alt_of < 0 && ms_preview_gates(ms_gate_of(x, f))) {
        if (misses) *misses = f->preview_misses;
        if (!f->preview_object) result = -1;
        else if (object != f->preview_object) result = -2;
        else if (f->preview_issues) result = -2 - (int)f->preview_issues;
        else if (x == t_placement.index && sh_modserve_placement_active() &&
                 t_placement.dirty[f - x->files]) result = 0;
        else {
            size_t length = 0;
            const void *text = ms_body_of(f, &length);
            if (!text) text = ms_look_of(f, &length);
            result = f->preview_text == text ? 1 : -2;
        }
    }
    sh_modserve_read_end();
    return result;
}

/* A native mega2 reader owns a whole-file heap buffer. Release its GPU
 * record, bindings and locks normally. During the local Play sweep only,
 * the closing stream can hand its buffer to the returning editor. Ownership
 * moves once in each direction. Nothing here holds an index or file open. */
struct sh_modserve_vt_file {
    sh_modserve_vt_file *next;
    uint64_t source, serial;
    size_t length;
    unsigned char *bytes;
    FILE_ID_INFO id;
    LARGE_INTEGER changed, written;
};

/* Each new allocation gets a fresh identity, including a reread of the
 * same path. Only validated ownership transfers preserve it. */
static volatile LONG64 g_vt_serial;

uint64_t sh_modserve_vt_serial(const sh_modserve_vt_file *s)
{
    return s ? s->serial : 0;
}

/* Native board synchronization is serialized on the game thread. A close
 * or open on another thread always uses normal stream ownership. */
static __declspec(thread) struct {
    sh_modserve_vt_file *idle;
    size_t bytes, budget;
    unsigned session, hits, count;
    int saving, restoring;
} t_vt;

static void ms_vt_free(sh_modserve_vt_file *s)
{
    HeapFree(GetProcessHeap(), 0, s->bytes);
    free(s);
}

void sh_modserve_vt_close(sh_modserve_vt_file *s)
{
    if (!s) return;
    if (t_vt.saving && t_vt.bytes <= t_vt.budget && s->length <= t_vt.budget - t_vt.bytes) {
        s->next = t_vt.idle;
        t_vt.idle = s;
        t_vt.bytes += s->length;
        ++t_vt.count;
    } else ms_vt_free(s);
}

size_t sh_modserve_vt_idle_bytes(void) { return t_vt.bytes; }

void sh_modserve_vt_trim(unsigned session, size_t budget)
{
    if (!session || session != t_vt.session) budget = 0;
    while (t_vt.idle && t_vt.bytes > budget) {
        sh_modserve_vt_file *s = t_vt.idle;
        t_vt.idle = s->next;
        t_vt.bytes -= s->length;
        --t_vt.count;
        ms_vt_free(s);
    }
}

void sh_modserve_vt_begin(unsigned session, int play, size_t budget)
{
    sh_modserve_vt_trim(session, budget);
    t_vt.session = session;
    t_vt.budget = budget;
    t_vt.saving = session && play && budget;
    t_vt.restoring = session && !play && t_vt.idle;
    t_vt.hits = 0;
}

void sh_modserve_vt_end(void)
{
    if (t_vt.restoring) {
        ms_log("VT: restored %u editor member buffers, discarded %u", t_vt.hits, t_vt.count);
        sh_modserve_vt_trim(0, 0);
    } else if (t_vt.saving && t_vt.bytes)
        ms_log("VT: held %u editor member buffers (%zu bytes) during Play", t_vt.count, t_vt.bytes);
    t_vt.restoring = t_vt.saving = 0;
}

/* A local member can retain its source token through an unrelated rescan.
 * Check the live file too, including same-size edits and path replacement.
 * Keep the no-writer handle through any read. A missing stamp is a cold open. */
static unsigned char *ms_vt_open(const ms_index *x, const ms_file *f, size_t *length, sh_modserve_vt_file **snapshot)
{
    FILE_BASIC_INFO info;
    FILE_ID_INFO id;
    LARGE_INTEGER size;
    wchar_t *path = sh_mb_wpath(f->disk);
    HANDLE h;
    unsigned char *buf = NULL;
    uint64_t source = ms_vt_origin(x, f);
    if (!path) return NULL;
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    free(path);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    if (GetFileSizeEx(h, &size) && size.QuadPart > 0 && (uint64_t)size.QuadPart == f->size &&
        GetFileInformationByHandleEx(h, FileIdInfo, &id, sizeof id) &&
        GetFileInformationByHandleEx(h, FileBasicInfo, &info, sizeof info) && info.ChangeTime.QuadPart) {
        if (t_vt.restoring) {
            sh_modserve_vt_file **link = &t_vt.idle;
            while (*link) {
                sh_modserve_vt_file *s = *link;
                if (s->source != source) { link = &s->next; continue; }
                *link = s->next;
                t_vt.bytes -= s->length;
                --t_vt.count;
                if (s->length == f->size && !memcmp(&s->id, &id, sizeof id) &&
                    s->changed.QuadPart == info.ChangeTime.QuadPart && s->written.QuadPart == info.LastWriteTime.QuadPart) {
                    s->next = NULL;
                    *snapshot = s;
                    *length = s->length;
                    buf = s->bytes;
                    ++t_vt.hits;
                } else ms_vt_free(s);
                break;
            }
        }
        if (!buf && (buf = ms_read_handle(h, (size_t)f->size, length)) != NULL) {
            sh_modserve_vt_file *s = calloc(1, sizeof *s);
            if (s) {
                s->source = source;
                s->serial = (uint64_t)InterlockedIncrement64(&g_vt_serial);
                s->length = *length;
                s->bytes = buf;
                s->id = id;
                s->changed = info.ChangeTime;
                s->written = info.LastWriteTime;
                *snapshot = s;
            }
        }
    }
    CloseHandle(h);
    return buf;
}

void sh_modserve_boot_reads_done(void)
{
    sh_modserve_read_begin();
    ms_boot_drop(g_index);
    sh_modserve_read_end();
}

static unsigned char *ms_boot_take(const ms_index *x, const ms_file *f, size_t *len)
{
    if (!x->boot || x->boot_done) return NULL;
    size_t i = (size_t)(f - x->files);
    if (i >= (size_t)x->boot_count) return NULL;
    ms_boot_file *slot = &x->boot[i];
    if (slot->disk != f->disk) return NULL;
    unsigned char *buf = InterlockedExchangePointer(&slot->bytes, NULL);
    if (buf) {
        InterlockedIncrement((volatile LONG *)&x->boot_hits);
        *len = (size_t)f->size;
    }
    return buf;
}

static int ms_open(const char *request, unsigned char **bytes, size_t *length, sh_modserve_vt_file **snapshot)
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
    if (t_preview && t_preview->prefetch && t_preview->index == x && !f->preview_object && f->editor_dependency &&
        (ms_is_type(f->ptype, "md6Def") || ms_is_type(f->ptype, "animWeb"))) {
        t_preview->prefetch = 0;
        ms_prepare_payloads(x, NULL, 0, (int)(f - x->files));
    }
    /* Installed page files can be gigabytes. Leave the original request
     * intact so the native VT streamer can page from its own file handle. */
    if(f->stock&&f->is_closure&&!_strnicmp(f->request,"virtualtextures/maps/game/",26)&&
       strlen(f->request)>6&&!_stricmp(f->request+strlen(f->request)-6,".pages"))return 0;
    body = ms_body_of(f, &body_len);
    if (!body && (body = ms_look_of(f, &body_len)) != NULL) looked = 1;
    if (body) {
        /* A composed text (ms_resolve, ms_scope_compute) or a material as its look compiles (ms_look_of): the index
         * holds the bytes. */
        len = body_len;
        buf = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, len ? len : 1u);
        if (!buf) return -1;
        memcpy(buf, body, len);
    } else if (InterlockedCompareExchange(&g_cache_enabled, 0, 0)) {
        buf = ms_mesh_take(x, f, &len);
        if (!buf) buf = ms_cache_copy(f, &len);
    }
    if (buf && !body) InterlockedIncrement(&g_cache_hits);
    else if (!buf) {
        if (snapshot && x->publication && !f->view_file && !f->external && !f->stock && !f->is_shadow &&
            !f->product && f->disk && f->size >= SH_MODSERVE_CACHE_FILE && sh_mb_vt_member(f->request, NULL, NULL))
            buf = ms_vt_open(x, f, &len, snapshot);
        if (!buf && InterlockedCompareExchange(&g_cache_enabled, 0, 0)) buf = ms_boot_take(x, f, &len);
        if (!buf) buf = ms_file_raw(f, &len);
        if (!buf && f->product && ms_derive(x, f, 0)) buf = ms_file_raw(f, &len);
        if (!buf) {
            InterlockedIncrement(&g_open_failures);
            if (!InterlockedExchange((volatile LONG *)&f->fail_logged, 1)) {
                if (f->stock)
                    ms_log("'%s' from %s points at installed content '%s' (sha256 %.16s), which could not be read "
                           "with that hash; the engine's own resolution is used", f->request, ms_label(&x->bundles[f->bundle]), f->stock, f->blob);
                else if (f->view_file)
                    ms_log("'%s' from %s no longer matches its published files. Load the map again while online.",
                           f->request, ms_label(&x->bundles[f->bundle]));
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
    if (f->opened_ungated) {
        InterlockedExchangePointer((PVOID volatile *)&f->preview_object, NULL);
        if (t_preview && t_preview->index == x) {
            if (t_preview->file && t_preview->file != f) t_preview->issues |= 4;
            else {
                t_preview->file = (void *)f;
                t_preview->text = body;
            }
        }
    }
    if (f->is_shadow && !InterlockedExchange((volatile LONG *)&f->shadow_logged, 1))
        ms_log("shadow '%s' served from %s (%zu bytes%s)", f->request, ms_label(&x->bundles[f->bundle]), len, looked ? ", its look compiled" : body ? ", composed with the other providers' list entries" : "");
    listen = (sh_modserve_serve_fn)InterlockedCompareExchangePointer((PVOID volatile *)&g_serve_listener, NULL, NULL);
    if (listen) {
        uint64_t source = ((uint64_t)x->publication << 32) | (unsigned)(f - x->files);
        listen(f->request, x->bundles[f->bundle].hash, body ? NULL : f->blob, buf, len, source, (uintptr_t)body);
    }
    *bytes = buf;
    *length = len;
    return 1;
}

/* Ledger fast path. No path rehash or content hashing for an unchanged
 * provider. The effective text belongs to the pinned index, including
 * previously composed variants. Never follow a pointer from the ledger. */
int sh_modserve_source_current(uint64_t source, uintptr_t text, uint64_t length)
{
    const ms_index *x = g_index;
    int i = (int)(unsigned)source;
    if (!x || !x->publication || x->publication != (source >> 32) || i < 0 || i >= x->nfiles) return 0;
    const ms_file *f = &x->files[i];
    int w = f->served ? i : f->alt_of;
    if (w < 0 || f->withdrawn || ms_scoped(x, w) != i) return 0;
    size_t len = 0;
    const unsigned char *body = ms_body_of(f, &len);
    if (!body) body = ms_look_of(f, &len);
    return (uintptr_t)body == text && (!body || length == len);
}

/* Only the current map retains derived source bytes. Native declaration names are reused across maps and pins. */
typedef struct ms_actor_row {
    char *actor, *cls, *text;
    char row[96];
    int active, ready, preview, has_ai;
    char preview_build[SH_MODSERVE_HASH_HEX + 1];
    struct ms_actor_row *next;
} ms_actor_row;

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
static int ms_actor_parent_compatible(const char *name, const char *cls, const char *preview_build);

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
    int is_preview = row && row->preview;
    int resolve_parent = !row || (!row->preview && (!row->active || !row->has_ai));
    int uses = row && !row->preview && row->active && row->has_ai && row->ready;
    ReleaseSRWLockShared(&g_actor_lock);
    if (resolve_parent && !is_preview) {
        InterlockedIncrement(&g_readers);
        uses = ms_actor_parent_compatible(actor, "idAI2", NULL);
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
    const ms_actor_row *row = ms_actor_id(id, 0);
    enabled = row && row->ready;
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
        const ms_file *f;
        const ms_bundle *b;
        sh_modserve_read_begin();
        f = ms_lookup_file(&x, request);
        b = f ? &x->bundles[f->bundle] : NULL;
        if (ms_request_salt(request, salt) && !strcmp(owner, salt) && f && f->path && !f->withdrawn && !f->actor_standin &&
            !strcmp(b->id, salt) && (b->rank >= 0 || (preview_build && !strcmp(b->hash, preview_build)))) {
            (void)sh_modserve_open(request, &bytes, len);
        }
        sh_modserve_read_end();
    } else {
        char sha[SH_MB_HASH_HEX + 1];
        unsigned long long size;
        if (sh_mb_stock_identify(request, sha, &size) == SH_MB_STOCK_OK)
            (void)sh_mb_stock_read(request, sha, &bytes, len, request, NULL);
    }
    free(request);
    return bytes;
}

typedef struct ms_actor_visual {
    char *model;
    char *fx;
    float scale[3];
    int has_scale;
} ms_actor_visual;

static void ms_actor_visual_free(ms_actor_visual *v)
{
    if (!v) return;
    free(v->model);
    free(v->fx);
    v->model = v->fx = NULL;
    v->has_scale = 0;
}

static int ms_dt_quoted_str(const sh_dt_node *f, char **out)
{
    if (!f || !f->val || f->val_n <= 2 || f->val[0] != '"' || f->val[f->val_n - 1] != '"') return 0;
    *out = sh_textn(f->val + 1, f->val_n - 2);
    return *out != NULL;
}

static void ms_dt_parse_scale(sh_dt_node *sc, float out[3], unsigned *mask)
{
    static const char *const axes[3] = { "x", "y", "z" };
    int a;
    if (!sc) return;
    for (a = 0; a < 3; a++) {
        sh_dt_node *c;
        char buf[64], *end = NULL;
        double v;
        if (*mask & (1u << a)) continue;
        c = sh_dt_child(sc, axes[a]);
        if (!c || !c->val || !c->val_n || c->val_n >= sizeof buf) continue;
        memcpy(buf, c->val, c->val_n);
        buf[c->val_n] = '\0';
        v = strtod(buf, &end);
        if (end && end != buf && v > 0.0 && v < 1e6) {
            out[a] = (float)v;
            *mask |= (1u << a);
        }
    }
}

static int ms_actor_class_compatible(const char *cls, const char *base)
{
    if (!base || !*base) return 0;
    if (!cls || !*cls || !_stricmp(cls, "idAI2"))
        return !strcmp(base, "idAI2") || !strcmp(base, "idEntity") ||
               (g_actor_derives && g_actor_derives("idAI2", base) == 1);
    if (!_stricmp(cls, "idWorldspawn") || !_stricmp(cls, "idPlayer") ||
        !_stricmp(cls, "idSnapEntity") || !_stricmp(cls, "idDemonPlayer") ||
        !_strnicmp(cls, "idDemonPlayer_", 14))
        return 0;
    if (!strcmp(cls, base))
        return !strcmp(cls, "idEntity") || !g_actor_derives || g_actor_derives(cls, "idEntity") == 1;
    return g_actor_derives && g_actor_derives(cls, base) == 1;
}

static int ms_actor_inspect(const char *name, const char *cls, const char *preview_build, ms_actor_visual *vis)
{
    char owner[SH_MODSERVE_HASH_HEX + 1] = "", **seen = NULL, *next = sh_text(name);
    char *base_cls = NULL, *rm_model = NULL, *att_model = NULL, *fx_decl = NULL;
    float rm_scale[3] = { 1.0f, 1.0f, 1.0f }, att_scale[3] = { 1.0f, 1.0f, 1.0f };
    unsigned rm_mask = 0, att_mask = 0;
    int count = 0, cap = 0, compatible = 0, have_hide = 0, hide_rm = 0;
    if (vis) {
        memset(vis, 0, sizeof *vis);
        vis->scale[0] = vis->scale[1] = vis->scale[2] = 1.0f;
    }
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
            sh_dt_node *r = sh_dt_root(t), *f;
            if (!base_cls && (f = sh_dt_child(r, "class")) != NULL) {
                if (!ms_dt_quoted_str(f, &base_cls)) {
                    /* Malformed unquoted class: stop immediately as incompatible. */
                    sh_dt_free(t);
                    HeapFree(GetProcessHeap(), 0, bytes);
                    break;
                }
            }
            if (vis) {
                sh_dt_node *edit = sh_dt_child(r, "edit"), *h, *rmi, *att, *it0;
                char *tmp = NULL;
                if (!have_hide && (h = sh_dt_child(edit, "hideRenderModel")) != NULL && h->val) {
                    if (h->val_n == 4 && !_strnicmp(h->val, "true", 4)) { hide_rm = 1; have_hide = 1; }
                    else if (h->val_n == 5 && !_strnicmp(h->val, "false", 5)) { hide_rm = 0; have_hide = 1; }
                }
                if ((rmi = sh_dt_child(edit, "renderModelInfo")) != NULL) {
                    if (!rm_model && ms_dt_quoted_str(sh_dt_child(rmi, "model"), &tmp)) {
                        if (_stricmp(tmp, "_empty") != 0) rm_model = tmp;
                        else free(tmp);
                        tmp = NULL;
                    }
                    ms_dt_parse_scale(sh_dt_child(rmi, "scale"), rm_scale, &rm_mask);
                }
                if ((att = sh_dt_child(edit, "attachments")) != NULL &&
                    (it0 = sh_dt_child(att, "item[0]")) != NULL) {
                    if (!att_model && ms_dt_quoted_str(sh_dt_child(it0, "renderModel"), &tmp)) {
                        if (_stricmp(tmp, "_empty") != 0) att_model = tmp;
                        else free(tmp);
                        tmp = NULL;
                    }
                    ms_dt_parse_scale(sh_dt_child(it0, "renderModelScale"), att_scale, &att_mask);
                }
                if (!fx_decl && ms_dt_quoted_str(sh_dt_child(edit, "fxDecl"), &tmp)) {
                    fx_decl = tmp;
                    tmp = NULL;
                }
            }
            if (!base_cls || vis) {
                f = sh_dt_child(r, "inherit");
                (void)ms_dt_quoted_str(f, &next);
            }
            sh_dt_free(t);
        }
        HeapFree(GetProcessHeap(), 0, bytes);
    }
    if (base_cls) compatible = ms_actor_class_compatible(cls, base_cls);
    if (compatible && vis) {
        if (hide_rm && att_model) {
            vis->model = att_model; att_model = NULL;
            memcpy(vis->scale, att_mask ? att_scale : rm_scale, sizeof vis->scale);
            vis->has_scale = (att_mask || rm_mask) ? 1 : 0;
        } else if (rm_model) {
            vis->model = rm_model; rm_model = NULL;
            memcpy(vis->scale, rm_scale, sizeof vis->scale);
            vis->has_scale = rm_mask ? 1 : 0;
        } else if (att_model) {
            vis->model = att_model; att_model = NULL;
            memcpy(vis->scale, att_scale, sizeof vis->scale);
            vis->has_scale = att_mask ? 1 : 0;
        }
        if (!vis->model && fx_decl) {
            vis->fx = fx_decl;
            fx_decl = NULL;
        }
    }
    free(base_cls);
    free(rm_model);
    free(att_model);
    free(fx_decl);
    free(next);
    for (int i = 0; i < count; ++i) free(seen[i]);
    free(seen);
    return compatible;
}

static int ms_actor_parent_compatible(const char *name, const char *cls, const char *preview_build)
{
    return ms_actor_inspect(name, cls, preview_build, NULL);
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
        free(list->actor); free(list->cls); free(list->text); free(list); list = next;
    }
}

static ms_actor_row *ms_actor_add(ms_actor_row **list, const char *actor, const char *cls)
{
    char sha[SH_MB_HASH_HEX + 1];
    ms_actor_row *r;
    const char *want_cls = (cls && *cls) ? cls : "idAI2";
    if (!actor || !sh_mb_check_source(actor, NULL)) return NULL;
    if (!_stricmp(want_cls, "idSnapEntity") || !_stricmp(want_cls, "idWorldspawn") ||
        !_stricmp(want_cls, "idPlayer") || !_stricmp(want_cls, "idDemonPlayer") ||
        !_strnicmp(want_cls, "idDemonPlayer_", 14))
        return NULL;
    r = ms_actor_find(*list, actor);
    if (r) {
        if (!_stricmp(want_cls, "idAI2")) {
            r->has_ai = 1;
            if (_stricmp(r->cls, "idAI2")) {
                char *dup = sh_text("idAI2");
                if (dup) { free(r->cls); r->cls = dup; }
            }
        }
        return r;
    }
    if (!(r = calloc(1, sizeof *r))) return 0;
    r->actor = sh_text(actor);
    r->cls = sh_text(want_cls);
    if (!r->actor || !r->cls) { free(r->actor); free(r->cls); free(r); return 0; }
    r->has_ai = !_stricmp(want_cls, "idAI2");
    ms_lower(r->actor);
    sh_mb_sha256_hex(r->actor, strlen(r->actor), sha);
    snprintf(r->row, sizeof r->row, SH_DIRECT_ACTOR_ID "%s", sha);
    r->next = *list;
    *list = r;
    return r;
}

static int ms_actor_member(mpj_cursor object, const char *wanted, mpj_cursor *out)
{
    char key[40];
    const char *v, *end;
    if (!mpj_enter(&object, '{')) return 0;
    while (mpj_next(&object, '}') && mpj_member(&object, key, sizeof key, &v, &end)) {
        if (!strcmp(key, wanted)) { out->p = v; out->e = end; return 1; }
    }
    return 0;
}

static ms_actor_row *ms_actor_placements(const char *json, size_t len)
{
    ms_actor_row *list = NULL;
    mpj_cursor top, ents;
    if (!json || !len) return NULL;
    top.p = json; top.e = json + len;
    if (len >= 3 && !memcmp(json, "\xef\xbb\xbf", 3)) top.p += 3;
    if (!ms_actor_member(top, "entities", &ents) || !mpj_enter(&ents, '[')) return NULL;
    while (mpj_next(&ents, ']')) {
        mpj_cursor ent = { ents.p, mpj_skip_value(ents.p, ents.e) }, def, cls, name;
        char type[96], *actor;
        size_t size, n;
        if (ent.e <= ent.p) break;
        ents.p = ent.e;
        if (!ms_actor_member(ent, "entityDef", &def) || !ms_actor_member(def, "className", &cls) ||
            !mpj_decode_str(cls.p, (size_t)(cls.e - cls.p), type, sizeof type, &n) || !n || strlen(type) != n ||
            !ms_actor_member(def, "inherit", &name)) continue;
        size = (size_t)(name.e - name.p) + 1;
        if (!(actor = malloc(size))) break;
        if (mpj_decode_str(name.p, size - 1, actor, size, &n) && n > 0 && strlen(actor) == n)
            (void)ms_actor_add(&list, actor, type);
        free(actor);
    }
    return list;
}

static char *ms_actor_format_row(const char *actor, const ms_actor_visual *vis)
{
    if (vis && vis->model && vis->model[0]) {
        if (vis->has_scale && (vis->scale[0] != 1.0f || vis->scale[1] != 1.0f || vis->scale[2] != 1.0f)) {
            char sc[160], *p;
            snprintf(sc, sizeof sc, "\t\t\tmodelScale = {\n\t\t\t\tx = %.6g;\n\t\t\t\ty = %.6g;\n\t\t\t\tz = %.6g;\n\t\t\t}\n",
                     vis->scale[0], vis->scale[1], vis->scale[2]);
            for (p = sc; *p; ++p) if (*p == ',') *p = '.';
            return sh_textf("{\n\tinherit = \"unknown/unknown\";\n\tedit = {\n\t\tentityDef = \"%s\";\n"
                            "\t\trenderInfo = {\n\t\t\trenderModelName = \"%s\";\n%s"
                            "\t\t\talwaysDrawBounds = false;\n\t\t\talwaysDrawLabel = false;\n\t\t}\n\t}\n}\n",
                            actor, vis->model, sc);
        }
        return sh_textf("{\n\tinherit = \"unknown/unknown\";\n\tedit = {\n\t\tentityDef = \"%s\";\n"
                        "\t\trenderInfo = {\n\t\t\trenderModelName = \"%s\";\n"
                        "\t\t\talwaysDrawBounds = false;\n\t\t\talwaysDrawLabel = false;\n\t\t}\n\t}\n}\n",
                        actor, vis->model);
    }
    if (vis && vis->fx && vis->fx[0]) {
        return sh_textf("{\n\tinherit = \"unknown/unknown\";\n\tedit = {\n\t\tentityDef = \"%s\";\n"
                        "\t\tfxInfo = {\n\t\t\tfxDecl = \"%s\";\n\t\t\tstartCondition = \"FX_NONE\";\n"
                        "\t\t\tplayOnEntityModel = false;\n\t\t}\n\t}\n}\n",
                        actor, vis->fx);
    }
    return sh_textf("{\n\tinherit = \"unknown/unknown\";\n\tedit = {\n\t\tentityDef = \"%s\";\n\t}\n}\n", actor);
}

/* Called on the main thread after the map's ordinary editor rows and actor definitions resolve. */
static int ms_actor_apply(ms_actor_row *list, int (*covered)(const char *), int (*admit)(const char *, const char *))
{
    ms_actor_row *old;
    int changed = 0, active = 0, preview = 0;
    InterlockedIncrement(&g_readers);
    for (ms_actor_row *r = list; r; r = r->next) {
        ms_actor_visual vis;
        preview |= r->preview;
        if (covered(r->actor)) continue;
        if (!ms_actor_inspect(r->actor, r->cls, r->preview_build, &vis)) {
            ms_actor_visual_free(&vis);
            continue;
        }
        r->text = ms_actor_format_row(r->actor, &vis);
        ms_actor_visual_free(&vis);
        if (r->text) { r->active = 1; active++; }
    }
    InterlockedDecrement(&g_readers);
    AcquireSRWLockExclusive(&g_actor_lock);
    old = g_actor_rows;
    for (ms_actor_row *r = old; r; r = r->next) {
        ms_actor_row *newer = ms_actor_find(list, r->actor);
        if (newer && newer->active && r->ready && !strcmp(r->text, newer->text)) newer->ready = 1;
        else if (r->ready) changed = 1;
    }
    g_actor_rows = list;
    InterlockedExchange(&g_actor_count, active);
    InterlockedExchange(&g_actor_preview, preview);
    ReleaseSRWLockExclusive(&g_actor_lock);
    ms_actor_free(old);
    for (ms_actor_row *r = list; r; r = r->next) if (r->active) {
        int ready = admit(r->actor, r->row) == 1;
        AcquireSRWLockExclusive(&g_actor_lock);
        if (r->ready != ready) changed = 1;
        r->ready = ready;
        ReleaseSRWLockExclusive(&g_actor_lock);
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
            if (!r->preview) {
                ms_actor_row *prev = ms_actor_add(&g_previous_actors, r->actor, r->cls);
                if (prev) prev->has_ai |= r->has_ai;
            }
    return ms_actor_apply(ms_actor_placements(json, len), covered, admit);
}

int sh_modserve_ensure_actor_row(const char *cls, const char *actor, int (*covered)(const char *),
                                 int (*admit)(const char *, const char *))
{
    ms_actor_row *copy = NULL, *added;
    if (!covered || !admit || !actor || !*actor) return 0;
    for (ms_actor_row *r = g_actor_rows; r; r = r->next) {
        ms_actor_row *item = ms_actor_add(&copy, r->actor, r->cls);
        if (item) {
            item->has_ai |= r->has_ai;
            item->preview = r->preview;
            strcpy_s(item->preview_build, sizeof item->preview_build, r->preview_build);
        }
    }
    added = ms_actor_add(&copy, actor, cls);
    if (!added) { ms_actor_free(copy); return 0; }
    return ms_actor_apply(copy, covered, admit);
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
        ms_actor_row *item = ms_actor_add(&copy, r->actor, r->cls);
        if (item) {
            item->has_ai |= r->has_ai;
            item->preview = r->preview;
            strcpy_s(item->preview_build, sizeof item->preview_build, r->preview_build);
        }
    }
    return ms_actor_apply(copy, covered, admit);
}

int sh_modserve_prefab_has_direct_actors(const char *json, size_t len)
{
    ms_actor_row *placed = ms_actor_placements(json, len);
    int result = 0;
    InterlockedIncrement(&g_readers);
    for (ms_actor_row *r = placed; !result && r; r = r->next) {
        if (r->has_ai) {
            result = 1;
        } else {
            if (!_strnicmp(r->actor, "mods/", 5)) {
                const ms_index *x = NULL;
                char *sedef = sh_textf("generated/decls/snapeditorentitydef/%s.decl", r->actor);
                const ms_file *sf = sedef ? ms_lookup_file(&x, sedef) : NULL;
                free(sedef);
                if (sf && sf->path && !sf->withdrawn) continue;
            }
            result = ms_actor_parent_compatible(r->actor, r->cls, NULL);
        }
    }
    InterlockedDecrement(&g_readers);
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
        ms_actor_row *item = ms_actor_add(&placed, r->actor, r->cls);
        if (item) { item->has_ai |= r->has_ai; item->preview = 0; item->preview_build[0] = 0; }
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
            uses = ms_actor_parent_compatible(r->actor, r->cls, NULL);
    }
    ms_actor_free(list);
    return uses;
}

int sh_modserve_open(const char *request, unsigned char **bytes, size_t *length)
{
    return sh_modserve_open_stream(request, bytes, length, NULL);
}

int sh_modserve_open_stream(const char *request, unsigned char **bytes, size_t *length, sh_modserve_vt_file **snapshot)
{
    int r;
    if (snapshot) *snapshot = NULL;
#ifdef SH_DIAG
    LARGE_INTEGER a, b, f;
    int vt = request && !_strnicmp(request, "virtualtextures/", 16);
    if (vt) QueryPerformanceCounter(&a);
#endif
    if (sh_modserve_has_actor_rows() && (r = ms_actor_open(request, bytes, length)) != 0) return r;
    InterlockedIncrement(&g_readers);
    r = ms_open(request, bytes, length, snapshot);
    InterlockedDecrement(&g_readers);
#ifdef SH_DIAG
    if (vt && r > 0 && length && *length >= (1u << 20)) {
        QueryPerformanceCounter(&b);
        QueryPerformanceFrequency(&f);
        ms_log("VTFILE %s %zu bytes %.2f ms", request, *length, 1000.0 * (b.QuadPart - a.QuadPart) / f.QuadPart);
    }
#endif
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
        buf = f->view_file ? ms_file_raw(f, &len) : ms_read_whole(f->disk, MS_ANY_SIZE, &len);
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

/* ------------------------------------------------------------------ queries */

int sh_modserve_refusal_version(void)
{
    return (int)InterlockedCompareExchange(&g_refusal_version, 0, 0);
}

int sh_modserve_root_lacks(const char *salt, const char *name)
{
    const ms_index *x;
    char lower_salt[SH_MODMANIFEST_SALT_CAP], *lower;
    int at, lacks;
    if (!salt || !salt[0] || !name || !name[0]) return 0;
    sh_modserve_read_begin();
    x = g_index;
    if (!x) { sh_modserve_read_end(); return 0; }
    strncpy_s(lower_salt, sizeof lower_salt, salt, _TRUNCATE);
    ms_lower(lower_salt);
    if ((at = ms_salt_in(x, lower_salt, NULL, "")) < 0) { sh_modserve_read_end(); return 0; }   /* no folder here: the whole row stands in */
    if (!(lower = _strdup(name))) { sh_modserve_read_end(); return 0; }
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
    sh_modserve_read_end();
    return lacks;
}

int sh_modserve_salt_installed(const char *salt)
{
    const ms_index *x;
    int i, res = 0;
    if (!salt || !salt[0]) return 0;
    sh_modserve_read_begin();
    x = g_index;
    for (i = 0; x && i < x->nbundles; ++i)
        if (!x->bundles[i].place && x->bundles[i].id && !_stricmp(x->bundles[i].id, salt)) {
            res = x->bundles[i].stale_files ? SH_MODMANIFEST_LOCAL_STALE : 1;
            break;
        }
    sh_modserve_read_end();
    return !res && sh_ms_disabled(salt) ? SH_MODMANIFEST_LOCAL_DISABLED : res;
}

int sh_modserve_salt_area(const char *salt)
{
    const ms_index *x;
    int i, area = 0;
    if (!salt || !salt[0]) return 0;
    sh_modserve_read_begin();
    x = g_index;
    for (i = 0; x && i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        if (b->place || !b->admitted || !b->id || _stricmp(b->id, salt)) continue;
        if (!b->workshop) { area = SH_MODSERVE_AREA_MODS; break; }
        area = SH_MODSERVE_AREA_WORKSHOP;
    }
    sh_modserve_read_end();
    return area;
}

char *sh_modserve_ref_dir(const sh_modserve_bundle_ref *ref, const char *mods_root)
{
    if (!ref || !ref->folder || !ref->folder[0]) return NULL;
    if (ref->workshop) return _strdup(ref->folder);
    return mods_root ? sh_textf("%s\\%s", mods_root, ref->folder) : NULL;
}

int sh_modserve_bundle_state(const char *bundle_hash, char **cause)
{
    const ms_index *x;
    int b, res = 0;
    sh_modserve_read_begin();
    x = g_index;
    if (x) {
        b = ms_bundle_describe(x, bundle_hash, 1);
        if (b >= 0) res = 1;
        else {
            b = ms_bundle_describe(x, bundle_hash, 0);
            if (b >= 0) {
                if (cause) { free(*cause); *cause = _strdup(x->bundles[b].cause ? x->bundles[b].cause : ""); }
                res = -1;
            }
        }
    }
    sh_modserve_read_end();
    return res;
}

/* The served file a placed name (lowercase) resolves to: an entityDef of that name, else any served decl of
 * that name, else a module instance's moduleName (a snapModule decl is a raw file named by its own path).
 * -1 when no admitted bundle provides it. */
static int ms_hud_anchor(const ms_index *x, const ms_bundle *b, int kind, const mpj *row)
{
    if (!row) return -1;
    char buf[SH_HUD_KEY_CAP];
    const char *script = hud_string(row, "script");
    const char *mat = hud_material(row, kind, b->id, buf, sizeof buf);
    for (int i = b->first_file; i < b->first_file + b->file_count; i++) {
        const ms_file *f = x->files + i;
        if (f->withdrawn) continue;
        if (script ? !_stricmp(f->request, script) :
            mat && f->pname && (ms_is_type(f->ptype, "material") || ms_is_type(f->ptype, "material2")) &&
            !_stricmp(f->pname, mat)) return i;
    }
    return -1;
}

static int ms_hud_file(const ms_index *x, int b, const char *name)
{
    const ms_bundle *bundle = x->bundles + b;
    for (int k = 0; k < HUD_KINDS; k++) {
        const char *id = hud_id(bundle->id, name, k, 0);
        if (!id) continue;
        mpj *root = hud_extra(bundle->extra);
        int file = ms_hud_anchor(x, bundle, k, hud_row(root, k, id));
        mpj_free(root);
        return file;
    }
    return -1;
}

/* A skin is a virtual asset. Anchor the placement to a real file of this
 * build but report the original key so the slicer walks both sides. */
static int ms_skin_anchors(const ms_index *x, int b, const char *name, int *other)
{
    const ms_bundle *bundle = &x->bundles[b];
    const char *id = sh_skin_id(bundle->id, name);
    if (!id) return -1;
    mpj *extra = sh_skin_extra(bundle->extra);
    const mpj *row = sh_skin_row(extra, id);
    const char *model = sh_skin_string(row, "first_person");
    int result = -1;
    const char *third = sh_skin_string(row, "third_person");
    if (!model) { model = third; third = NULL; }
    for (int i = bundle->first_file; model && i < bundle->first_file + bundle->file_count; i++) {
        const ms_file *f = &x->files[i];
        if (!f->pname || (!ms_is_type(f->ptype, "md6Def") && !ms_is_type(f->ptype, "entityDef"))) continue;
        if (!_stricmp(f->pname, model)) result = i;
        if (other && third && !_stricmp(f->pname, third)) *other = i;
        if (result >= 0 && (!other || !third || *other >= 0)) break;
    }
    if (other && third && *other < 0) result = -1;
    mpj_free(extra);
    return result;
}

static int ms_skin_file(const ms_index *x, int b, const char *name)
{
    return ms_skin_anchors(x, b, name, NULL);
}

/* Placed clipModelName strings use the source spelling of a generated
 * collision model. Resolve render models first, as for existing placements. */
static int ms_placed_keys(const char *lower, char *keys[3])
{
    int n = sh_mb_model_keys(lower, keys, 2);
    if (n && !strncmp(lower, "md6/mods/", 9))
        n += sh_mb_need_requests("cm", lower, keys + n, 3 - n);
    return n;
}

static int ms_name_file(const ms_index *x, const char *lower)
{
    int f, k, m, nm;
    if (!strncmp(lower, "maps/modules/mods/", 18) && strlen(lower) > 23 &&
        !strcmp(lower + strlen(lower) - 5, ".decl")) {
        for (k = 0; k < x->nfiles; k++)
            if (x->files[k].served && ms_is_type(x->files[k].ptype, "snapModule") &&
                !strcmp(x->files[k].request, lower)) return k;
        return -1;
    }
    f = ms_provider(x, "entitydef", lower);
    if (strstr(lower, "/" SH_SKIN_PATH) || strstr(lower, "/player_huds/") ||
        strstr(lower, "/crosshairs/") || strstr(lower, "/fonts/")) {
        for (int i = 0; i < x->nbundles; i++) {
            if (!x->bundles[i].admitted) continue;
            int anchor = ms_skin_file(x, i, lower);
            if (anchor < 0) anchor = ms_hud_file(x, i, lower);
            if (anchor >= 0) {
                const ms_file *f = &x->files[anchor];
                int winner = f->served ? anchor : f->alt_of;
                if (winner >= 0 && (winner == anchor || ms_scoped(x, winner) == anchor)) return winner;
            }
        }
    }
    char *keys[3];
    for (k = 0; f < 0 && k < x->nfiles; ++k)
        if (x->files[k].served && x->files[k].pname && !strcmp(x->files[k].pname, lower) &&
            (x->files[k].is_decl || (x->files[k].ptype && !strcmp(x->files[k].ptype, "snapModule")))) f = k;
    /* A model an entity's edit state names (renderModelInfo.model, a .lwo or .bmodel path) is provided under
     * its cooked request, or generated/model/ for an md6 collision model (sh_mb_model_keys). */
    nm = f < 0 ? ms_placed_keys(lower, keys) : 0;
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
int ms_row_name_resolves_here(const ms_index *x, const char *lower)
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
int ms_bundle_carries(const ms_index *x, int b, const char *lower)
{
    int k, m, hit = 0;
    char *keys[3];
    const ms_bundle *bd = &x->bundles[b];
    if (ms_skin_file(x, b, lower) >= 0 || ms_hud_file(x, b, lower) >= 0) return 1;
    int model = ms_placed_keys(lower, keys);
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
int ms_standin_supplement(const ms_index *x, int b)
{
    char none[SH_MODMANIFEST_HASH_CAP];
    const ms_bundle *bd = &x->bundles[b];
    return bd->place && !strcmp(bd->place, SH_MODSERVE_CONTENT) && bd->id && bd->hash && ms_none_hash(bd->id, none) &&
           !_stricmp(bd->hash, none);
}

/* The admitted bundle of `salt` at `hash` (NULL: any hash) in the area `place` ("" the root, SH_MODSERVE_CONTENT the
 * compositions), or -1. */
int ms_salt_in(const ms_index *x, const char *salt, const char *hash, const char *place)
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
int ms_row_build(const ms_index *x, const sh_modmanifest_row *row)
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
    out->workshop = b->workshop;
    out->placeable = b->has_rows && b->placeable;
    if (out->name && out->folder && out->place) return 1;
    sh_modserve_bundle_ref_free(out);
    return 0;
}

int sh_modserve_row_build(const sh_modmanifest_row *row, sh_modserve_bundle_ref *out)
{
    const ms_index *x;
    int at, ok = 0;
    if (out) memset(out, 0, sizeof *out);
    sh_modserve_read_begin();
    x = g_index;
    at = ms_row_build(x, row);
    if (at >= 0) ok = ms_ref_fill(&x->bundles[at], out);
    sh_modserve_read_end();
    return ok;
}

/* The asset rule (modserve.h): a row is served by the build sh_modserve_row_build
 * names when every name it lists resolves, in that build or through the
 * serving index. */
int sh_modserve_row_served_for(const sh_modmanifest_row *row, const char *subject, char **cause)
{
    const ms_index *x;
    char salt[SH_MODMANIFEST_SALT_CAP];
    const char *what = subject && subject[0] ? subject : "map", *title;
    int i, declared, skipped = -1, serving = 0, absent = 0, res;
    size_t k;
    ms_text missing = { NULL, 0, 0, 0 };
    if (!row || !sh_salt_valid(row->salt, strlen(row->salt))) {
        ms_set_cause(cause, "This %s names a mod this version does not read.", what);
        return SH_MODSERVE_ROW_MISSING;
    }
    strcpy_s(salt, sizeof salt, row->salt);
    ms_lower(salt);
    sh_modserve_read_begin();
    x = g_index;
    declared = ms_row_build(x, row);
    /* A folder of the salt that was skipped: the one at the row's hash, else,
     * when no folder of the salt serves at all, any. */
    if (declared < 0 && x) {
        int at_hash = -1, any = -1;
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
        if (sh_modmanifest_row_is_stock(row))
            ms_set_cause(cause, "The DOOM campaign content for this %s could not be prepared on this computer.", what);
        else if (skipped >= 0)
            ms_set_cause(cause, "This %s uses %s, which is installed but cannot be used: %s.", what, title,
                         x->bundles[skipped].cause ? x->bundles[skipped].cause : "its folder was skipped");
        else if (row->pinned && serving && title[0])
            ms_set_cause(cause, "This %s uses an earlier version of %s that is not on this computer.", what, title);
        else if (row->pinned && serving)
            ms_set_cause(cause, "This %s uses an earlier version of a mod that is not on this computer.", what);
        else if (title[0]) ms_set_cause(cause, "This %s uses %s, which is not installed.", what, title);
        else ms_set_cause(cause, "This %s uses a mod that is not installed.", what);
        sh_modserve_read_end();
        return SH_MODSERVE_ROW_MISSING;
    }
    /* A stock root may be resident. Its unit proves which name and archive pointers were composed. */
    if (sh_modmanifest_row_is_stock(row)) {
        const ms_bundle *b = &x->bundles[declared];
        for (k = 0; k < row->unit_count; k++) {
            for (i = 0; i < b->nstock_roots; i++)
                if (!strcmp(row->units[k], b->stock_roots[i].unit) &&
                    !_stricmp(row->roots[k], b->stock_roots[i].name) &&
                    (!b->stock_roots[i].standin || !strcmp(what, "map"))) break;
            if (i == b->nstock_roots) break;
        }
        if (!row->pinned || !row->unit_count || k != row->unit_count) {
            ms_set_cause(cause, "The campaign files for %s could not be prepared for this %s.",
                         k < row->unit_count ? row->roots[k] : "this content", what);
            sh_modserve_read_end();
            return SH_MODSERVE_ROW_INCOMPLETE;
        }
    }
    for (k = 0; k < row->name_count; ++k) {
        char *lower;
        int found;
        if (!row->names || !row->names[k] || !row->names[k][0]) continue;
        if (!(lower = _strdup(row->names[k]))) { absent++; continue; }
        ms_lower(lower);
        if (sh_modmanifest_row_is_stock(row)) {
            size_t at = 0;
            while (at < row->unit_count && _stricmp(lower, row->roots[at])) at++;
            found = at < row->unit_count;
        } else found = ms_bundle_carries(x, declared, lower) || ms_row_name_resolves(x, lower);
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
    if (!absent) { free(missing.p); res = SH_MODSERVE_ROW_SERVED; }
    else {
        char more[48] = "";
        ms_text_put(&missing, "", 1);
        if (absent > 3) _snprintf_s(more, sizeof more, _TRUNCATE, " and %d more", absent - 3);
        ms_set_cause(cause, "%s is installed but does not provide %s%s, which this %s uses.", title,
                     missing.p && !missing.oom ? missing.p : "some of its names", more, what);
        free(missing.p);
        res = SH_MODSERVE_ROW_INCOMPLETE;
    }
    sh_modserve_read_end();
    return res;
}

int sh_modserve_row_served(const sh_modmanifest_row *row, char **cause)
{
    return sh_modserve_row_served_for(row, "map", cause);
}

int sh_modserve_paste_ready(const sh_modmanifest_list *rows, const char *const *names, size_t count)
{
    for (size_t i = 0; rows && i < rows->count; i++) {
        const sh_modmanifest_row *row = &rows->rows[i];
        for (size_t j = 0; j < row->name_count; j++) {
            for (size_t k = 0; k < count; k++) {
                if (!_stricmp(row->names[j], names[k])) {
                    sh_modmanifest_row placed = *row;
                    placed.names = &row->names[j];
                    placed.name_count = 1;
                    if (sh_modserve_row_served_for(&placed, "placement", NULL) != SH_MODSERVE_ROW_SERVED) return 0;
                    break;
                }
            }
        }
    }
    return 1;
}

/* A placement may come from a map's pins, or from an installed folder.
 * A retired composition is never a fallback for an unresolved name. */
static int ms_scoped_or(const ms_index *x, int f)
{
    int g;
    if (f < 0) return f;
    g = ms_scoped(x, f);
    /* With scope off, offline callers intentionally inspect the whole index. */
    if (g >= 0) return g;
    return x->bundles[x->files[f].bundle].root_build ? f : -1;
}

/* Native declarations survive both scope changes and index rebuilds. The
 * validator needs active map rows. Add Object needs an authoring source.
 * A retired mods/ row can still exist after its provider has disappeared. */
int sh_modserve_palette_admit(const char *name, int picker)
{
    const ms_index *x;
    int f, use, allow;
    if (!name || _strnicmp(name, "mods/", 5)) return 1;
    sh_modserve_read_begin();
    x = g_index;
    f = x ? ms_provider(x, "snapeditorentitydef", name) : -1;
    use = f >= 0 ? ms_scoped(x, f) : -1;
    allow = use >= 0 && (x->bundles[x->files[use].bundle].root_build ||
                         (!picker && sh_modserve_scope_enabled()));
    sh_modserve_read_end();
    return allow;
}

/* A mod is whole in itself: what a file needs is in its own build or is DOOM's. The file `bundle` itself holds
 * for a need whose provider is `provider` (several builds may hold a file at one serving path: the same stock
 * pointer, or two mods' copies), -1 when the build holds none. Another build's file is never a build's need,
 * whichever of them the open map serves at that path. */
static int ms_placed_need(const ms_index *x, int provider, int bundle)
{
    const ms_file *winner;
    int k;
    if (provider < 0) return -1;
    winner = &x->files[provider];
    for (k = -1; k < winner->alt_count; ++k) {
        int at = k < 0 ? provider : x->alts[winner->alt_first + k];
        if (x->files[at].bundle == bundle) return at;
    }
    return -1;
}

int sh_modserve_root_carries(const char *salt, const char *name)
{
    const ms_index *x;
    char *lower;
    int b, hit = 0;
    if (!salt || !name) return -1;
    sh_modserve_read_begin();
    x = g_index;
    if (!x) { sh_modserve_read_end(); return -1; }
    if (!strcmp(name, SH_UNIT_ROOT_MAP)) {
        b = ms_salt_in(x, salt, NULL, "");
        hit = b < 0 ? -1 : !x->bundles[b].placeable && !x->bundles[b].editor_only;
        sh_modserve_read_end();
        return hit;
    }
    if (!(lower = _strdup(name))) { sh_modserve_read_end(); return -1; }
    ms_lower(lower);
    for (b = 0; b < x->nbundles && !hit; ++b)
        hit = x->bundles[b].admitted && x->bundles[b].root_build && x->bundles[b].id && !strcmp(x->bundles[b].id, salt) &&
              ms_bundle_carries(x, b, lower);
    free(lower);
    sh_modserve_read_end();
    return hit;
}

static int ms_placed_bundles(const char *const *names, size_t count, sh_modserve_closure_fn visit, void *context,
                             char (*hashes)[SH_MODSERVE_HASH_HEX + 1], int cap)
{
    const ms_index *x;
    unsigned char *seen_file, *seen_bundle;
    int *queue, nq = 0, qh = 0, k, found = 0;
    size_t i;
    if (!names || !count) return 0;
    sh_modserve_read_begin();
    x = g_index;
    if (!x) { sh_modserve_read_end(); return 0; }
    seen_file = (unsigned char *)calloc((size_t)x->nfiles + 1, 1);
    seen_bundle = (unsigned char *)calloc((size_t)x->nbundles + 1, 1);
    queue = (int *)malloc(sizeof(int) * ((size_t)x->nfiles + 1));
    if (!seen_file || !seen_bundle || !queue) { free(seen_file); free(seen_bundle); free(queue); sh_modserve_read_end(); return -1; }
    /* The placed names, each reported with the bundle that provides it. */
    for (i = 0; i < count; ++i) {
        char *lower;
        int f;
        const ms_bundle *b;
        if (!names[i] || !(lower = _strdup(names[i]))) continue;
        ms_lower(lower);
        f = ms_scoped_or(x, ms_name_file(x, lower));
        free(lower);
        if (f < 0 || ms_doom_shadow(&x->files[f]) || x->files[f].is_restore) continue;
        b = &x->bundles[x->files[f].bundle];
        if (visit) visit(context, b->id, b->hash, (unsigned long long)b->total, names[i]);
        if (!seen_file[f]) { seen_file[f] = 1; queue[nq++] = f; }
    }
    /* The builds those names belong to, each counted once. The walk follows a file's needs inside its own build
     * only (ms_placed_need), so every build found here provides a name the map places: no build is in a map
     * because another mod's file, or one of DOOM's, names something it holds. */
    while (qh < nq) {
        const ms_file *f = &x->files[queue[qh++]];
        if (!seen_bundle[f->bundle]) {
            const ms_bundle *b = &x->bundles[f->bundle];
            seen_bundle[f->bundle] = 1;
            if (hashes && found < cap) strcpy_s(hashes[found], SH_MODSERVE_HASH_HEX + 1, b->hash);
            found++;
        }
        for (k = 0; k < f->need_count; ++k) {
            int p = ms_placed_need(x, x->needs[f->need_first + k].file, f->bundle);
            if (p < 0 || ms_doom_shadow(&x->files[p])) continue;
            if (!seen_file[p]) { seen_file[p] = 1; queue[nq++] = p; }
        }
    }
    free(seen_file); free(seen_bundle); free(queue);
    sh_modserve_read_end();
    return found;
}

int modserve_bundles_for_names(const char *const *names, int count,
                              char (*hashes)[SH_MODSERVE_HASH_HEX + 1], int cap)
{
    return count > 0 ? ms_placed_bundles(names, (size_t)count, NULL, NULL, hashes, cap) : 0;
}

size_t modserve_bundles_for_names_visit(const char *const *names, size_t count,
                                       sh_modserve_closure_fn visit, void *context)
{
    int n = visit ? ms_placed_bundles(names, count, visit, context, NULL, 0) : 0;
    return n > 0 ? (size_t)n : 0;
}

void sh_modserve_get_stats(sh_modserve_stats *out)
{
    const ms_index *x;
    if (!out) return;
    memset(out, 0, sizeof *out);
    sh_modserve_read_begin();
    x = g_index;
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
    sh_modserve_read_end();
    out->opens_served = (unsigned long)g_opens_served;
    out->open_failures = (unsigned long)g_open_failures;
    out->probe_claims = (unsigned long)g_probe_claims;
    out->cache_hits = (unsigned long)g_cache_hits;
    out->editor_rows_registered = (int)g_modserve_editor_ok;
    out->editor_rows_failed = (int)g_modserve_editor_failed;
}

int sh_modserve_conflict_info(const char *request, sh_modserve_conflict *out)
{
    const ms_index *x;
    char *key;
    const char *k;
    const ms_conflict *c;
    const ms_file *f;
    if (out) memset(out, 0, sizeof *out);
    if (!request) return 0;
    sh_modserve_read_begin();
    x = g_index;
    if (!x || !x->nconflict_list || !(key = _strdup(request))) { sh_modserve_read_end(); return 0; }
    ms_lower(key);
    k = key;
    c = (const ms_conflict *)bsearch(&k, x->conflict_list, (size_t)x->nconflict_list, sizeof *c, ms_conflict_cmp);
    free(key);
    if (!c) { sh_modserve_read_end(); return 0; }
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
    sh_modserve_read_end();
    return 1;
}

void sh_modserve_each_bundle(sh_modserve_bundle_fn fn, void *context)
{
    const ms_index *x;
    int i;
    if (!fn) return;
    sh_modserve_read_begin();
    x = g_index;
    for (i = 0; x && i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        fn(context, b->id && b->id[0] ? b->id : b->folder, b->hash ? b->hash : "",
           b->admitted, b->cause, b->file_count, b->place != NULL);
    }
    sh_modserve_read_end();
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
    const ms_index *x;
    int *order, n = 0, i;
    if (!fn) return 0;
    sh_modserve_read_begin();
    x = g_index;
    if (!x) { sh_modserve_read_end(); return 0; }
    order = (int *)malloc(sizeof(int) * (size_t)(x->nbundles ? x->nbundles : 1));
    if (!order) { sh_modserve_read_end(); return -1; }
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
    sh_modserve_read_end();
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
    const ms_index *x;
    int i, n = 0;
    if (!fn) return 0;
    sh_modserve_read_begin();
    x = g_index;
    for (i = 0; x && i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        if (!b->admitted || !b->hash) continue;
        fn(context, b->id ? b->id : b->folder, b->hash, b->registries);
        n++;
    }
    sh_modserve_read_end();
    return n;
}

void sh_modserve_each_hud(int active, sh_modserve_hud_fn fn, void *ctx)
{
    sh_modserve_read_begin();
    const ms_index *x = g_index;
    for (int i = 0; x && i < x->nbundles; i++) {
        const ms_bundle *b = x->bundles + i;
        if (!b->admitted || !b->id || (b->rank < 0 && (!b->root_build ||
            (active && sh_modserve_scope_enabled())))) continue;
        mpj *root = hud_extra(b->extra);
        for (int k = 0; root && k < HUD_KINDS; k++) {
            const mpj *list = mpj_get(root, hud_catalogs[k]);
            for (int j = 0; list && list->type == MPJ_ARR && j < list->n; j++) {
                int file = ms_hud_anchor(x, b, k, list->items[j]);
                if (file < 0) continue;
                int winner = x->files[file].served ? file : x->files[file].alt_of;
                if (!active || (winner >= 0 && ms_scoped(x, winner) == file)) fn(ctx, b->id, k, list->items[j]);
            }
        }
        mpj_free(root);
    }
    sh_modserve_read_end();
}

void sh_modserve_each_skin(int active, sh_modserve_skin_fn fn, void *context)
{
    sh_modserve_read_begin();
    const ms_index *x = g_index;
    for (int i = 0; x && i < x->nbundles; i++) {
        const ms_bundle *b = &x->bundles[i];
        if (!b->admitted || !b->id || (b->rank < 0 && (!b->root_build ||
            (active && sh_modserve_scope_enabled())))) continue;
        mpj *extra = sh_skin_extra(b->extra);
        const mpj *skins = mpj_get(extra, "player_skins");
        for (int k = 0; skins && skins->type == MPJ_ARR && k < skins->n; k++) {
            const mpj *row = skins->items[k];
            const char *id = sh_skin_string(row, "id"), *title = sh_skin_string(row, "name");
            const char *fp = sh_skin_string(row, "first_person"), *tp = sh_skin_string(row, "third_person");
            if (!id || !title || !(fp || tp)) continue;
            int hands = !fp, body = !tp, mesh = 0;
            for (int j = b->first_file; j < b->first_file + b->file_count; j++) {
                const ms_file *f = &x->files[j];
                int winner = f->served ? j : f->alt_of;
                if (!f->pname || f->withdrawn || (active && (winner < 0 || ms_scoped(x, winner) != j))) continue;
                if (fp && !_stricmp(f->pname, fp) && ms_is_type(f->ptype, "md6Def")) hands = 1;
                if (tp && !_stricmp(f->pname, tp)) {
                    if (ms_is_type(f->ptype, "entityDef")) body = 1;
                    if (ms_is_type(f->ptype, "md6Def")) mesh = 1;
                }
            }
            if (hands && (body || mesh)) fn(context, b->id, id, title, fp, tp, !body,
                                            sh_skin_stock(sh_skin_string(row, "fallback")));
        }
        mpj_free(extra);
    }
    sh_modserve_read_end();
}

void sh_modserve_each_served(sh_modserve_file_fn fn, void *context)
{
    const ms_index *x;
    int i;
    if (!fn) return;
    sh_modserve_read_begin();
    x = g_index;
    for (i = 0; x && i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        const ms_bundle *b = &x->bundles[f->bundle];
        if (!f->served || f->withdrawn || !b->admitted) continue;
        fn(context, f->request, f->size, b->id ? b->id : b->folder, b->hash ? b->hash : "");
    }
    sh_modserve_read_end();
}

/* Each path's file as the open map serves it (sh_modserve_each_served_here). */
void sh_modserve_each_served_here(sh_modserve_file_fn fn, void *context)
{
    const ms_index *x;
    int i, s;
    if (!fn) return;
    sh_modserve_read_begin();
    x = g_index;
    for (i = 0; x && i < x->nfiles; ++i) {
        const ms_file *f;
        const ms_bundle *b;
        if (!x->files[i].served || x->files[i].withdrawn || !x->bundles[x->files[i].bundle].admitted) continue;
        if ((s = ms_scoped(x, i)) < 0) continue;   /* nothing serves the path in this scope */
        f = &x->files[s];
        b = &x->bundles[f->bundle];
        fn(context, f->request, f->size, b->id ? b->id : b->folder, b->hash ? b->hash : "");
    }
    sh_modserve_read_end();
}

int sh_modserve_script_files(const char *salt, sh_modserve_script_fn fn, void *context)
{
    const ms_index *x;
    char prefix[64];
    size_t pl;
    int i, n = 0;
    if (!salt || !salt[0] || strlen(salt) > 32) return 0;
    sh_modserve_read_begin();
    x = g_index;
    if (!x) { sh_modserve_read_end(); return 0; }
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
    sh_modserve_read_end();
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
int ms_stale(const ms_index *x, const ms_file *f)
{
    if (!InterlockedCompareExchange((volatile LONG *)&f->opens, 0, 0)) return !f->settled;
    return InterlockedCompareExchange((volatile LONG *)&f->opened_ungated, 0, 0) && ms_gates_live_for(x, f);
}

/* Early decls: a shadow the engine parsed before the provider was published holds the game's bytes. Offered:
 * winners of admitted bundles that shadow a stock decl, never opened through the provider, never tried, not
 * withdrawn; restored stock decls are not offered. */
static int ms_early_shadows(sh_modserve_unopened_fn fn, void *context, int map_load)
{
    const ms_index *x;
    int rank, i, visited = 0;
    if (!fn) return 0;
    sh_modserve_read_begin();
    x = g_index;
    if (!x) { sh_modserve_read_end(); return 0; }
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
            int private_preview = f == ef && !f->is_shadow && !f->alt_count && !f->registry &&
                                  !f->refresh && (f->is_sedef || f->editor_dependency);
            if (ms_outside_placement(x, ef)) continue;
            if (map_load && private_preview && ef->defer_revision &&
                ef->defer_revision == x->scope_revision && ms_preview_gates(ms_gate_of(x, ef))) continue;
            visited++;
            if (fn(context, f->ptype, f->pname, f->request, x->bundles[ef->bundle].id) == 1)
                InterlockedExchange(&ef->reparse_tried, 1);
        }
    sh_modserve_read_end();
    return visited;
}

int sh_modserve_each_unopened_shadow(sh_modserve_unopened_fn fn, void *context)
{
    return ms_early_shadows(fn, context, 0);
}

int sh_modserve_each_map_shadow(sh_modserve_unopened_fn fn, void *context)
{
    return ms_early_shadows(fn, context, 1);
}

static int ms_preview_one_ok(const ms_index *x, const ms_file *f, const char *cvar)
{
    const ms_bundle *b = &x->bundles[f->bundle];
    int k;
    if (!b->admitted || !ms_surface(f) || f->withdrawn ||
        InterlockedCompareExchange((volatile LONG *)&b->req_lost_to, 0, 0))
        return 0;
    if (b->place && InterlockedCompareExchange((volatile LONG *)&b->req_off, 0, 0))
        return 0;
    for (k = 0; k < b->req_ncvars; ++k)
        if (!_stricmp(b->req_cvars[k].name, cvar) && sh_map_cvar_same(b->req_cvars[k].value, "0"))
            return 1;
    return 0;
}

static int ms_preview_path_permitted(const ms_index *x, int idx, const char *cvar)
{
    const ms_file *w;
    int a, wi;
    if (idx < 0 || idx >= x->nfiles) return 0;
    if (ms_preview_one_ok(x, &x->files[idx], cvar)) return 1;
    wi = x->files[idx].served ? idx : x->files[idx].alt_of;
    if (wi < 0 || wi >= x->nfiles) return 0;
    w = &x->files[wi];
    if (wi != idx && ms_preview_one_ok(x, w, cvar)) return 1;
    for (a = 0; a < w->alt_count; ++a)
        if (ms_preview_one_ok(x, &x->files[x->alts[w->alt_first + a]], cvar)) return 1;
    return 0;
}

int sh_modserve_editor_permits_resource(const char *name)
{
    const ms_index *x;
    int idx, ok = 0;
    if (!name || !name[0]) return 0;
    sh_modserve_read_begin();
    x = g_index;
    if (x && x->preview_rslots) {
        idx = ms_find(x->preview_rslots, x->preview_rmask, name);
        ok = ms_preview_path_permitted(x, idx, "g_useResourceBlackList");
    }
    sh_modserve_read_end();
    return ok;
}

int sh_modserve_editor_permits_image(const char *name)
{
    const ms_index *x;
    int idx = -1, ok = 0;
    if (!name || !name[0]) return 0;
    sh_modserve_read_begin();
    x = g_index;
    if (x && x->preview_islots) {
        idx = ms_find(x->preview_islots, x->preview_imask, name);
        if (idx < 0) {
            const char *dollar = strchr(name, '$');
            size_t len = dollar ? (size_t)(dollar - name) : strlen(name);
            char stack[512];
            if (len > 4 && !_strnicmp(name + len - 4, ".tga", 4)) len -= 4;
            if (len > 0 && len < sizeof stack && (dollar || len != strlen(name))) {
                memcpy(stack, name, len);
                stack[len] = 0;
                idx = ms_find(x->preview_islots, x->preview_imask, stack);
            }
        }
        ok = ms_preview_path_permitted(x, idx, "g_useImageBlackList");
    }
    sh_modserve_read_end();
    return ok;
}

/* Raw resources first served before their bundle's gates were live: the
 * models and images whose load resolved names against the blacklists,
 * surfaces included. */
int sh_modserve_each_ungated_raw_preview(sh_modserve_unopened_fn fn, void *context, int preview_surfaces)
{
    const ms_index *x;
    int i, visited = 0;
    if (!fn) return 0;
    sh_modserve_read_begin();
    x = g_index;
    if (!x) { sh_modserve_read_end(); return 0; }
    for (i = 0; i < x->nfiles; ++i) {
        ms_file *f = (ms_file *)&x->files[i], *ef;
        int eff, is_img, preview_ok = 0;
        if (f->is_decl || !f->served || f->withdrawn || !x->bundles[f->bundle].admitted || !f->ptype || !f->pname ||
            (_stricmp(f->ptype, "baseModel") && _stricmp(f->ptype, "image")))
            continue;
        is_img = !_stricmp(f->ptype, "image");
        eff = ms_scoped(x, i);
        /* A reload reads through the same scoped provider as the original load. */
        if (eff < 0) continue;
        ef = (ms_file *)&x->files[eff];
        if (ms_outside_placement(x, ef)) continue;
        if (InterlockedCompareExchange(&ef->reparse_tried, 0, 0)) continue;
        if (preview_surfaces && ms_surface(ef) &&
            (!sh_modserve_placement_active() || t_placement.files[eff]))
            preview_ok = ms_preview_path_permitted(x, eff, is_img ? "g_useImageBlackList" : "g_useResourceBlackList");
        /* A surface (the game's own model or image) is offered too: one the game loaded at boot with the
         * blacklists on holds no materials for its blacklisted names until it is loaded again with them off.
         * This is the one pass that touches a surface. One never opened through the provider is offered as
         * well, as ms_stale offers a decl, since a boot that builds the mod folders loads the mesh while the
         * index is empty and the open never reaches the provider. */
        if (!(ms_gates_live_for(x, ef) || preview_ok) ||
            !(InterlockedCompareExchange(&ef->opened_ungated, 0, 0) ||
              (ms_surface(ef) && !InterlockedCompareExchange(&ef->opens, 0, 0) && !ef->settled)))
            continue;
        visited++;
        if (fn(context, f->ptype, f->pname, f->request, x->bundles[ef->bundle].id) == 1)
            InterlockedExchange(&ef->reparse_tried, 1);
    }
    sh_modserve_read_end();
    return visited;
}

int sh_modserve_each_ungated_raw(sh_modserve_unopened_fn fn, void *context)
{
    return sh_modserve_each_ungated_raw_preview(fn, context, 0);
}

/* ------------------------------------------------------------------ refresh */

/* The parent a decl's text names at its top level (`inherit = "name"`, malloc'd), else NULL. Comments and
 * strings are skipped; only depth 1 of the outer block counts. */
char *ms_top_inherit(const unsigned char *t, size_t n)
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
    ms_index *x;
    ms_parent_key *parents = NULL, *frontier = NULL;
    char **temporary = NULL;
    int count = 0, marked = 0, i;
    sh_modserve_read_begin();
    x = (ms_index *)g_index;
    if (!x || InterlockedExchange(&x->expanded, 1)) { sh_modserve_read_end(); return 0; }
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
    sh_modserve_read_end();
    return marked;
}

/* Whether a file belongs to the part of a refresh asked for. A renderParm
 * goes with the editor part, which runs first, so it is parsed before any
 * material of either part resolves it (SH_MODSERVE_RANK_RENDERPARM). */
static int ms_in_part(const ms_file *f, int part)
{
    int editor = f->editor_closure != 0 || (f->is_decl && f->rank == SH_MODSERVE_RANK_RENDERPARM);
    return part == SH_MODSERVE_PART_ALL || (part == SH_MODSERVE_PART_EDITOR) == editor;
}

/* Matches sh_modserve_plan_block_unmet: a bundle whose cvar lost to another declared mod still refreshes, and in the
 * editor an undeclared mod's Toybox closure refreshes without its requirements (req_off) so live subscription/install
 * replaces stand-in or older definitions before SnapPaletteBuild copies fields out of them. */
static int ms_refresh_gates_ok(const ms_index *x, const ms_file *f, const ms_file *ef)
{
    const ms_bundle *b = ms_gate_of(x, ef);
    if (!ms_req_needs(b) || ms_gates_live_for(x, ef)) return 1;
    if (InterlockedCompareExchange((volatile LONG *)&b->req_lost_to, 0, 0)) return 1;
    if (sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_EDITOR && ms_in_part(f, SH_MODSERVE_PART_EDITOR) &&
        InterlockedCompareExchange((volatile LONG *)&b->req_off, 0, 0))
        return 1;
    return 0;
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
    it.gates_live = it.gone ? 1 : ms_refresh_gates_ok(x, f, ef);
    if (fn(context, &it) == 1) {
        InterlockedExchange(&f->refresh, 0);
        /* What the engine holds is settled: not an early decl, unless it was refreshed ungated for editor preview or
         * a lost requirement conflict and still needs a gated re-parse if a map later makes its requirements live. */
        if (kind == SH_MODSERVE_RF_DECL) {
            if (!it.gone && ms_req_needs(ms_gate_of(x, ef)) && !ms_gates_live_for(x, ef) &&
                (!f->is_shadow || InterlockedCompareExchange((volatile LONG *)&ef->opens, 0, 0) > 0)) {
                if (InterlockedCompareExchange((volatile LONG *)&ef->opens, 0, 0) > 0)
                    InterlockedExchange((volatile LONG *)&((ms_file *)ef)->opened_ungated, 1);
            } else {
                InterlockedExchange(&f->reparse_tried, 1);
                if (eff >= 0) InterlockedExchange((volatile LONG *)&x->files[eff].reparse_tried, 1);
            }
        }
    }
    return 1;
}

int sh_modserve_each_refresh(sh_modserve_refresh_fn fn, void *context)
{
    return sh_modserve_each_refresh_part(fn, context, SH_MODSERVE_PART_ALL);
}

int sh_modserve_each_refresh_part(sh_modserve_refresh_fn fn, void *context, int part)
{
    const ms_index *x;
    int pass, i, visited = 0, pending = 0, depth = 0;
    if (!fn) return 0;
    sh_modserve_read_begin();
    x = g_index;
    if (!x) { sh_modserve_read_end(); return 0; }
    for (i = 0; i < x->nfiles; ++i)
        if (x->files[i].refresh && ms_in_part(&x->files[i], part)) {
            pending = 1;
            if (x->files[i].refresh_gen > depth) depth = x->files[i].refresh_gen;
        }
    if (!pending) {
        if (part == SH_MODSERVE_PART_EDITOR) { sh_modserve_read_end(); return 0; }
        for (i = 0; i < x->ngone; ++i) if (x->gone[i].pending) break;
        if (i == x->ngone) { sh_modserve_read_end(); return 0; }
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
    sh_modserve_read_end();
    return visited;
}

int sh_modserve_plan_refresh(sh_modserve_plan *out)
{
    const ms_index *x;
    unsigned char *mark;
    int i, r, any = 0;
    if (!out) return -1;
    memset(out, 0, sizeof *out);
    sh_modserve_read_begin();
    x = g_index;
    if (!x) { sh_modserve_read_end(); return 0; }
    mark = (unsigned char *)calloc((size_t)x->nfiles + 1, 1);
    if (!mark) { sh_modserve_read_end(); return -1; }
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
    sh_modserve_read_end();
    return r;
}

int sh_modserve_refresh_editor_pending(void)
{
    const ms_index *x;
    int i, n = 0;
    sh_modserve_read_begin();
    x = g_index;
    for (i = 0; x && i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        int eff;
        if (!f->editor_closure || !ms_live(x, f) || f->withdrawn || !f->ptype || !f->pname)
            continue;
        if (!InterlockedCompareExchange((volatile LONG *)&f->refresh, 0, 0)) continue;
        /* An item waiting for its bundle's gates is not applied now either. */
        eff = ms_scoped(x, i);
        if (eff >= 0 && !ms_refresh_gates_ok(x, f, &x->files[eff])) continue;
        if (eff < 0 && !f->is_shadow) continue;   /* a withdrawn name waits for a map that serves it */
        n++;
    }
    sh_modserve_read_end();
    return n;
}

int sh_modserve_refresh_pending_anims(void)
{
    const ms_index *x;
    int i, n = 0;
    sh_modserve_read_begin();
    x = g_index;
    for (i = 0; x && i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        if (!InterlockedCompareExchange((volatile LONG *)&f->refresh, 0, 0) || !ms_live(x, f) || f->withdrawn ||
            !f->ptype || !f->pname || ms_kind(f) != SH_MODSERVE_RF_ANIM)
            continue;
        n++;
    }
    sh_modserve_read_end();
    return n;
}

int sh_modserve_refresh_new_pending(void)
{
    const ms_index *x;
    int i, n = 0;
    sh_modserve_read_begin();
    x = g_index;
    for (i = 0; x && i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        if (!InterlockedCompareExchange((volatile LONG *)&f->refresh_new, 0, 0)) continue;
        if (f->served && !f->withdrawn && x->bundles[f->bundle].admitted && ms_plannable(x, f) && !f->is_sedef)
            n++;
    }
    sh_modserve_read_end();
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
    const ms_index *x;
    int i, nk = 0;
    if (kept) memset(kept, 0, sizeof *kept);
    if (rest) memset(rest, 0, sizeof *rest);
    if (!plan || !kept || !rest) return -1;
    sh_modserve_read_begin();
    x = g_index;
    for (i = 0; i < plan->count; ++i) {
        const sh_modserve_step *s = &plan->steps[i];
        /* A step already registered needs no watermark: plan_run skips it. */
        if (ms_split_keeps(x, s)) nk++;
    }
    if (!nk) { sh_modserve_read_end(); return 0; }
    kept->steps = ms_steps_alloc(nk);
    rest->steps = ms_steps_alloc(plan->count - nk);
    if (!kept->steps || !rest->steps) {
        sh_modserve_plan_free(kept);
        sh_modserve_plan_free(rest);
        sh_modserve_read_end();
        return -1;
    }
    for (i = 0; i < plan->count; ++i) {
        const sh_modserve_step *s = &plan->steps[i];
        int keep = ms_split_keeps(x, s);
        sh_modserve_plan *to = keep ? kept : rest;
        to->steps[to->count++] = *s;
        if (s->blocked) to->blocked++;
    }
    sh_modserve_read_end();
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
    const ms_index *x;
    int i, k, n = 0;
    if (!plan) return 0;
    sh_modserve_read_begin();
    x = g_index;
    if (!x) { sh_modserve_read_end(); return 0; }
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
    sh_modserve_read_end();
    return n;
}

void sh_modserve_plan_mark_registered(sh_modserve_plan *plan)
{
    const ms_index *x;
    int i;
    if (!plan) return;
    sh_modserve_read_begin();
    x = g_index;
    if (x) {
        for (i = 0; i < plan->count; ++i) {
            sh_modserve_step *s = &plan->steps[i];
            if (s->file >= 0 && s->file < x->nfiles) {
                const ms_file *f = ms_serving_file(x, s->file);
                s->ready = f->withdrawn == 1 ? -1 : f->reg_state == 1 || f->withdrawn == 2;
            } else s->ready = 0;
        }
    }
    sh_modserve_read_end();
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
    const ms_file *f;
    int r;
    sh_modserve_read_begin();
    f = ms_lookup_file(NULL, request);
    r = f && f->is_restore;
    sh_modserve_read_end();
    return r;
}

int sh_modserve_is_surface(const char *request)
{
    const ms_index *x;
    int f, r = 0;
    if (!request) return 0;
    sh_modserve_read_begin();
    x = g_index;
    if (x && x->nkeys) {
        /* ms_find folds the name itself (case and separators). */
        __try { f = ms_find(x->slots, x->mask, request); }
        __except (EXCEPTION_EXECUTE_HANDLER) { f = -1; }
        /* Any build at the path: a surface is the game's file whoever carries it. */
        r = f >= 0 && ms_surface(&x->files[f]);
    }
    sh_modserve_read_end();
    return r;
}

long sh_modserve_open_count(const char *request)
{
    const ms_file *f;
    long n;
    sh_modserve_read_begin();
    f = ms_lookup_file(NULL, request);
    n = f ? InterlockedCompareExchange((volatile LONG *)&f->opens, 0, 0) : 0;
    sh_modserve_read_end();
    return n;
}

static int ms_mod_sedef(const char *name, int in_palette)
{
    const ms_index *x;
    int r;
    if (sh_modserve_actor_enabled(name)) return 1;
    if (!name) return 0;
    sh_modserve_read_begin();
    x = g_index;
    /* ms_provider folds the key itself. */
    int i = x ? ms_provider(x, "snapeditorentitydef", name) : -1;
    r = i >= 0;
    if (in_palette && r && x->files[i].is_sedef && x->files[i].pname && !_stricmp(x->files[i].pname, name))
        x->files[i].palette_checked = g_palette_pass;
    sh_modserve_read_end();
    return r;
}

int sh_modserve_is_mod_sedef(const char *name) { return ms_mod_sedef(name, 0); }
int sh_modserve_note_palette_row(const char *name) { return ms_mod_sedef(name, 1); }

/* A mod the open map uses, named as a player names it (sh_modserve_listed_mod). */
int sh_modserve_listed_mod(const char *name, char *salt, size_t salt_cap, char **label)
{
    const ms_index *x;
    int i, found = -1;
    if (salt && salt_cap) salt[0] = 0;
    if (label) *label = NULL;
    if (!name || !name[0]) return 0;
    sh_modserve_read_begin();
    x = g_index;
    for (i = 0; x && i < x->nbundles && found < 0; ++i) {
        const ms_bundle *b = &x->bundles[i];
        const char *seg = b->folder ? strrchr(b->folder, '\\') : NULL;
        if (!b->admitted || InterlockedCompareExchange((volatile LONG *)&b->rank, 0, 0) < 0) continue;
        if ((b->id && !_stricmp(b->id, name)) || (b->name && !_stricmp(b->name, name)) ||
            (b->folder && !_stricmp(b->folder, name)) || (seg && !_stricmp(seg + 1, name)))
            found = i;
    }
    if (found >= 0) {
        if (salt && salt_cap) strncpy_s(salt, salt_cap, x->bundles[found].id, _TRUNCATE);
        if (label) *label = _strdup(ms_label(&x->bundles[found]));
    }
    sh_modserve_read_end();
    return found >= 0;
}

/* A bundle as a status line names it: "<name> (mods\<folder>)". */
char *sh_modserve_bundle_label(const char *bundle_hash)
{
    const ms_index *x;
    char *out = NULL;
    int i;
    sh_modserve_read_begin();
    x = g_index;
    for (i = 0; x && bundle_hash && i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        if (!b->hash || _stricmp(b->hash, bundle_hash)) continue;
        if (b->place) out = sh_text(b->name && b->name[0] ? b->name : "map content");
        else if (b->name && b->name[0] && b->folder && b->folder[0]) out = sh_textf("%s (mods\\%s)", b->name, b->folder);
        else out = sh_textf("mods\\%s", b->folder && b->folder[0] ? b->folder : "?");
        break;
    }
    sh_modserve_read_end();
    return out ? out : sh_text("a mod");
}

char *sh_modserve_bundle_name(const char *bundle_hash)
{
    const ms_index *x;
    char *out = NULL;
    int i;
    sh_modserve_read_begin();
    x = g_index;
    for (i = 0; x && bundle_hash && i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        const char *leaf;
        if (!b->hash || _stricmp(b->hash, bundle_hash)) continue;
        if (b->name && b->name[0] && !(b->place && b->id && !_stricmp(b->name, b->id))) out = sh_text(b->name);
        else if (b->place) out = sh_text("a mod");
        else {
            leaf = b->folder ? strrchr(b->folder, '\\') : NULL;
            leaf = leaf ? leaf + 1 : b->folder;
            out = sh_text(leaf && leaf[0] ? leaf : "a mod");
        }
        break;
    }
    sh_modserve_read_end();
    return out ? out : sh_text("a mod");
}
