/* Direct and ticketed transfers share one bounded queue and the same verification path.
 * A plan grants access to transport bytes. Only local manifests decide what enters the cache. */
#include <windows.h>
#include <stdint.h>
#include "modtransfer.h"
#include "file_digest.h"
#include "snappack.h"
#include "snappack_recipe.h"
#include "text.h"
#include "../third_party/zstd/zstd.h"

#define MT_WORKERS SPK_WORKERS
#define MT_PART SPK_SLICE
#define MT_FRAME (MT_PART / 2)
#define MT_CHUNK (1024u * 1024u)

typedef unsigned long long mt_size;
typedef enum mt_codec { MT_RAW, MT_ZSTD, MT_SPK1 } mt_codec;
static const char *const mt_codec_names[] = {"raw", "zstd", "spk1"};
static SRWLOCK g_slots_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_slot = CONDITION_VARIABLE_INIT;
static size_t g_slots = MT_WORKERS;

typedef struct mt_pool {
    sh_transfer_action run;
    void *context;
    const modnet_io *io;
    size_t count;
    volatile LONG64 next;
    volatile LONG error;
    int background;
} mt_pool;

static int mt_cancelled(const modnet_io *io)
{
    return io && io->cancel && InterlockedCompareExchange(io->cancel, 0, 0) != 0;
}

/* Each idle worker takes the next pack or stripe irrespective of which unit or object owns it.
 * The Windows pool is scoped to the batch so no idle thread outlives the DLL. */
static VOID CALLBACK mt_worker(PTP_CALLBACK_INSTANCE instance, void *ctx, PTP_WORK work)
{
    mt_pool *pool = ctx;
    (void)instance; (void)work;
    while (!InterlockedCompareExchange(&pool->error, 0, 0)) {
        size_t i = (size_t)InterlockedIncrement64(&pool->next) - 1;
        if (i >= pool->count) break;
        int code = pool->background ? modnet_background_gate(pool->io) : MODNET_OK;
        if (!code) {
            AcquireSRWLockExclusive(&g_slots_lock);
            while (!g_slots && !mt_cancelled(pool->io))
                SleepConditionVariableSRW(&g_slot, &g_slots_lock, 100, 0);
            if (mt_cancelled(pool->io)) {
                ReleaseSRWLockExclusive(&g_slots_lock);
                code = MODNET_E_CANCELLED;
            } else {
                g_slots--;
                ReleaseSRWLockExclusive(&g_slots_lock);
                code = pool->run(pool->context, i, pool->io);
                AcquireSRWLockExclusive(&g_slots_lock);
                g_slots++;
                WakeConditionVariable(&g_slot);
                ReleaseSRWLockExclusive(&g_slots_lock);
            }
        }
        if (code) InterlockedCompareExchange(&pool->error, code, 0);
    }
}

static int mt_parallel(size_t n, sh_transfer_action run, void *context, const modnet_io *io, size_t slots)
{
    mt_pool pool = {run, context, io, n, 0, 0, modnet_on_bg_lane()};
    if (n < 2) {
        mt_worker(NULL, &pool, NULL);
        return pool.error;
    }
    PTP_WORK work = CreateThreadpoolWork(mt_worker, &pool, NULL);
    if (!work) return MODNET_E_NOMEM;
    for (size_t i = 0; i < n && i < slots; i++) SubmitThreadpoolWork(work);
    WaitForThreadpoolWorkCallbacks(work, FALSE);
    CloseThreadpoolWork(work);
    return pool.error;
}

int sh_transfer_parallel(size_t n, sh_transfer_action run, void *context, const modnet_io *io)
{
    return mt_parallel(n, run, context, io, MT_WORKERS);
}

typedef struct mt_progress {
    SRWLOCK lock;
    const modnet_io *io;
    mt_size total, done, sent;
    unsigned requests;
} mt_progress;

typedef struct mt_task {
    mt_progress *progress;
    mt_size reported;
} mt_task;

/* A short write or a retry can revisit bytes already counted. Serialize callbacks and advance
 * only the high-water mark for each task. */
static void mt_report(void *ctx, mt_size done, mt_size total)
{
    mt_task *task = ctx;
    mt_progress *p = task->progress;
    (void)total;
    if (done <= task->reported) return;
    AcquireSRWLockExclusive(&p->lock);
    p->done += done - task->reported;
    task->reported = done;
    if (p->io && p->io->progress) p->io->progress(p->io->context, p->done, p->total);
    ReleaseSRWLockExclusive(&p->lock);
}

static int mt_retry(const modnet_result *r, int attempt, const modnet_io *io)
{
    int wait = sh_cache_net_retry_ms(r->code, attempt);
    if (wait < 0) return 0;
    if (r->retry_after_ms > (mt_size)wait) wait = (int)r->retry_after_ms;
    while (wait > 0 && !mt_cancelled(io)) {
        int ms = wait > 40 ? 40 : wait;
        Sleep((DWORD)ms);
        wait -= ms;
    }
    return !mt_cancelled(io);
}

static const char *mt_str(const mpj *v)
{
    return v && v->type == MPJ_STR && v->len == strlen(v->text) ? v->text : NULL;
}

static const char *mt_text(const mpj *m, const char *key)
{
    return mt_str(mpj_get(m, key));
}

static int mt_num(const mpj *m, const char *key, mt_size *out)
{
    const mpj *v = mpj_get(m, key);
    if (!v || !mpj_is_num(v) || !mpj_is_plain_int(v->text, v->len) || v->text[0] == '-') return 0;
    *out = (mt_size)mpj_int(v);
    return 1;
}

static int mt_post(const char *path, mpj *body, const modnet_signer *signer, const modnet_io *io,
                   mpj **out, sh_cache_upload_stats *stats, char **why, int *offline)
{
    size_t len = 0, size = 0;
    char *json = mpj_dump_canonical(body, &len, NULL, 0), *response = NULL;
    modnet_result result;
    modnet_io silent = {io ? io->cancel : NULL};
    int code;
    *out = NULL;
    if (!json) return MODNET_E_NOMEM;
    code = modnet_transfer_post(path, json, len, signer, &response, &size, &silent, &result);
    free(json);
    if (offline) *offline = result.offline;
    if (stats) { stats->requests += result.requests; stats->bytes_sent += result.sent; }
    if (!code) {
        *out = mpj_parse_decoded(response, size, 0);
        if (!*out || (*out)->type != MPJ_OBJ) code = MODNET_E_PROTOCOL;
    } else if (why && code != MODNET_E_NOT_FOUND) *why = sh_text(result.message);
    free(response);
    return code;
}

static mpj *mt_array(mpj *object, const char *name)
{
    mpj *list = mpj_new(MPJ_ARR);
    return list && mpj_set(object, name, list) ? list : NULL;
}

static int mt_strings(mpj *object, const char *name, const char *const *strings, size_t n)
{
    mpj *array = mt_array(object, name);
    if (!array) return 0;
    for (size_t i = 0; i < n; i++) if (!mpj_push(array, mpj_new_str(strings[i]))) return 0;
    return 1;
}

static int mt_hash_order(const void *a, const void *b) { return strcmp(a, b); }

typedef struct mt_source {
    char sha[65];
    mt_size size;
    char *name;
    int script;
} mt_source;

struct sh_transfer_plan {
    char *token;
    mt_source *files;
    size_t n;
    sh_cache_upload_stats stats;
};

void sh_transfer_free(sh_transfer_plan *plan)
{
    if (!plan) return;
    for (size_t i = 0; i < plan->n; i++) free(plan->files[i].name);
    free(plan->files);
    free(plan->token);
    free(plan);
}

/* Keep large, independently striped sources from splitting a small pack
 * each time their hash occurs between two packable members. */
static int mt_pack_order(const void *a, const void *b)
{
    int large_a = ((const mt_source *)a)->size > MT_FRAME;
    int large_b = ((const mt_source *)b)->size > MT_FRAME;
    return large_a != large_b ? large_b - large_a : mt_hash_order(a, b);
}

/* Never let the remote missing set name a file outside the submitted manifests. A shared file
 * belongs to the first carrier for UI accounting, and appears only once in this batch. */
static int mt_bind_sources(sh_transfer_plan *plan, const modnet_begin_item *items, size_t n, mt_size *bytes)
{
    size_t found = 0;
    if (!plan->n) return MODNET_OK;
    qsort(plan->files, plan->n, sizeof *plan->files, mt_hash_order);
    for (size_t i = 0; i < n; i++) {
        mpj *unit = mpj_parse_decoded(items[i].manifest, items[i].len, 0);
        const mpj *files = mpj_get(unit, "files");
        int code = files && files->type == MPJ_ARR ? MODNET_OK : MODNET_E_PROTOCOL;
        for (int k = 0; !code && k < files->n; k++) {
            const mpj *f = files->items[k];
            const char *sha = mt_text(f, "sha256"), *path = mt_text(f, "path");
            mt_size size = 0;
            if (!modnet_valid_hash(sha) || !path || !mt_num(f, "size", &size)) { code = MODNET_E_PROTOCOL; break; }
            mt_source *s = bsearch(sha, plan->files, plan->n, sizeof *s, mt_hash_order);
            if (!s) continue;
            const char *ext = strrchr(path, '.');
            if (ext && !_stricmp(ext, ".lua")) s->script = 1;
            if (s->name) { if (s->size != size) code = MODNET_E_PROTOCOL; continue; }
            if (!(s->name = sh_text(path))) { code = MODNET_E_NOMEM; break; }
            s->size = size;
            if (bytes) bytes[i] += size;
            found++;
        }
        mpj_free(unit);
        if (code) return code;
    }
    if (found != plan->n) return MODNET_E_PROTOCOL;
    qsort(plan->files, plan->n, sizeof *plan->files, mt_pack_order);
    return MODNET_OK;
}

int sh_transfer_begin(const modnet_begin_item *items, size_t n, const modnet_signer *signer, const modnet_io *io,
                      sh_transfer_plan **out, int *held, mt_size *bytes, char **why)
{
    sh_transfer_plan *plan = calloc(1, sizeof *plan);
    mpj *body = mpj_new(MPJ_OBJ), *units = NULL, *resp = NULL;
    int code = MODNET_E_NOMEM;
    *out = NULL;
    if (!plan || !body || !(units = mt_array(body, "units"))) goto done;
    for (size_t i = 0; i < n; i++) {
        mpj *u = mpj_new(MPJ_OBJ);
        if (!u || !mpj_push(units, u) || !mpj_set(u, "hash", mpj_new_str(items[i].hash)) ||
            !mpj_set(u, "manifest", mpj_new_str(items[i].manifest))) goto done;
    }
    code = mt_post("/mods/upload-plan", body, signer, io, &resp, &plan->stats, why, NULL);
    if (code) goto done;
    const mpj *missing = mpj_get(resp, "missing"), *have = mpj_get(resp, "held");
    const char *token = mt_text(resp, "plan");
    code = MODNET_E_PROTOCOL;
    if (!token || !*token || !missing || missing->type != MPJ_ARR || (have && have->type != MPJ_ARR)) goto done;
    if (held && have) for (int j = 0; j < have->n; j++) {
        const char *hash = mt_str(have->items[j]);
        if (!modnet_valid_hash(hash)) goto done;
        for (size_t i = 0; i < n; i++) if (!strcmp(items[i].hash, hash)) held[i] = 1;
    }
    code = MODNET_E_NOMEM;
    if (!(plan->token = sh_text(token))) goto done;
    if (missing->n && !(plan->files = calloc((size_t)missing->n, sizeof *plan->files))) goto done;
    for (int j = 0; j < missing->n; j++) {
        const char *sha = mt_str(missing->items[j]);
        if (!modnet_valid_hash(sha)) { code = MODNET_E_PROTOCOL; goto done; }
        memcpy(plan->files[plan->n++].sha, sha, 65);
    }
    code = mt_bind_sources(plan, items, n, bytes);
    if (!code) { *out = plan; plan = NULL; }
done:
    mpj_free(body);
    mpj_free(resp);
    sh_transfer_free(plan);
    return code;
}

static int mt_compressible(const mt_source *s)
{
    static const char *skip[] = {".mega2", ".bk2", ".ogg", ".opus", ".png", ".jpg", ".jpeg", ".webp"};
    const char *ext = strrchr(s->name, '.');
    if (s->size < 256) return 0;
    for (size_t i = 0; ext && i < _countof(skip); i++) if (!_stricmp(skip[i], ext)) return 0;
    return 1;
}

static int mt_mega2(const mt_source *s)
{
    const char *ext = strrchr(s->name, '.');
    return !s->script && ext && !_stricmp(ext, ".mega2");
}

static int mt_filtered(const mt_source *s)
{
    static const char *const types[] = {".bimage", ".bmodel", ".bmd6model", ".dmodel", ".bmd6anim", ".bnk"};
    const char *ext = strrchr(s->name, '.');
    if (!s->script && ext) for (size_t i = 0; i < _countof(types); i++)
        if (!_stricmp(ext, types[i])) return 1;
    return 0;
}

typedef struct mt_part {
    char sha[65];
    const unsigned char *bytes;
    const char *file, *url;
    mt_size offset;
    DWORD size;
    char *etag, *receipt;
} mt_part;

typedef struct mt_object {
    const mt_source *sources;
    size_t count, parts;
    mt_size size;
    unsigned char *pack;
    HANDLE scratch;
    char stored_sha[65];
    char *file;
    mt_part *part;
    mpj *json;
} mt_object;

typedef struct mt_upload {
    mt_object *objects;
    mt_part *parts;
    size_t nobjects, nparts;
    volatile LONG64 packed;
    mt_progress progress;
} mt_upload;

static int mt_entry(mpj *entries, const mt_source *src, const char *sha, mt_size offset, mt_size size, mt_codec codec)
{
    mpj *entry = mpj_new(MPJ_OBJ);
    return entry && mpj_push(entries, entry) &&
           mpj_set(entry, "raw_sha256", mpj_new_str(src->sha)) && mpj_set(entry, "raw_size", mpj_new_int(src->size)) &&
           mpj_set(entry, "stored_sha256", mpj_new_str(sha)) && mpj_set(entry, "stored_size", mpj_new_int(size)) &&
           mpj_set(entry, "offset", mpj_new_int(offset)) && mpj_set(entry, "codec", mpj_new_str(mt_codec_names[codec]));
}

typedef struct mt_recipe {
    const mt_source *src;
    const char *path;
} mt_recipe;

#ifdef SH_TRANSFER_BENCH
volatile long sh_transfer_recipe_hits, sh_transfer_recipe_checks, sh_transfer_early_bands;
#endif

/* The local source may be a mod member or a content-addressed blob.
 * Only associate a build folder with an exact relative member suffix. */
static wchar_t *mt_build_root(const mt_recipe *recipe)
{
    const char *path = recipe->path, *name = recipe->src->name;
    size_t n = strlen(path), len = strlen(name);
    if (n <= len || path[n-len-1] != '\\') return NULL;
    for (size_t i = 0; i < len; i++) {
        char c = name[i] == '/' ? '\\' : name[i];
        if (path[n-len+i] != c) return NULL;
    }
    char *dir = sh_textf("%.*s.build", (int)(n-len), path);
    wchar_t *root = dir ? sh_mb_wpath(dir) : NULL;
    free(dir);
    return root;
}

static int mt_recipe_exchange(void *context, unsigned base, unsigned count, uint8_t *matches, int save)
{
    const mt_recipe *recipe = context;
    const mt_source *src = recipe->src;
    char *root = sh_cache_root();
    wchar_t *content = root ? sh_mb_wpath(root) : NULL;
    free(root);
    int hit = spk_recipe_record(content, src->sha, src->size, base, count, matches, save);
    if (save || !hit) {
        wchar_t *build = mt_build_root(recipe);
        int local = spk_recipe_record(build, src->sha, src->size, base, count, matches, save);
        if (!save && local) spk_recipe_record(content, src->sha, src->size, base, count, matches, 1);
        hit |= local;
        free(build);
    }
    free(content);
#ifdef SH_TRANSFER_BENCH
    if (!save) InterlockedIncrement(hit ? &sh_transfer_recipe_hits : &sh_transfer_recipe_checks);
#endif
    return hit;
}

/* Compress straight into the pack. The output bound enforces the five-percent saving. */
static int mt_pack_members(mt_object *o, mpj *entries, const modnet_io *io, spk_workspace *work)
{
    mt_size capacity = o->size;
    if (!(o->pack = malloc((size_t)capacity + 1))) return MODNET_E_NOMEM;
    o->size = 0;
    for (size_t i = 0; i < o->count; i++) {
        const mt_source *src = &o->sources[i];
        size_t size = 0;
        char digest[65];
        if (mt_cancelled(io)) return MODNET_E_CANCELLED;
        char *path = sh_cache_file_source(src->sha, src->size);
        unsigned char *data = path ? sh_mb_read_file(path, (size_t)src->size + 1, &size) : NULL;
        if (!data || size != src->size) { free(path); free(data); return MODNET_E_LOCAL; }
        sh_mb_sha256_hex(data, size, digest);
        if (strcmp(digest, src->sha)) { free(path); free(data); return MODNET_E_HASH; }
        unsigned char *dest = o->pack + o->size;
        size_t used = 0;
        size_t limit = (size_t)spk_saving_limit(size);
        mt_codec codec = MT_RAW;
        int mega = mt_mega2(src);
        if ((mega || mt_filtered(src)) && size <= MT_FRAME && limit) {
            int filtered;
            mt_recipe recipe = {src, path};
            spk_recipe_cache cache = {&recipe, mt_recipe_exchange};
            work->recipes = mega ? &cache : NULL;
            used = spk_best(work, data, size, dest, limit, mega, &filtered);
            work->recipes = NULL;
            if (used) codec = filtered ? MT_SPK1 : MT_ZSTD;
        } else if (mt_compressible(src)) {
            used = spk_zpack(work, data, size, dest, limit);
            if (used) codec = MT_ZSTD;
        }
        if (used) sh_mb_sha256_hex(dest, used, digest);
        else { memcpy(dest, data, size); used = size; }
        free(path);
        free(data);
        if (!mt_entry(entries, src, digest, o->size, used, codec)) return MODNET_E_NOMEM;
        o->size += used;
    }
    if (capacity > o->size) {
        unsigned char *smaller = realloc(o->pack, (size_t)o->size + 1);
        if (smaller) o->pack = smaller;
    }
    o->part->size = (DWORD)o->size;
    o->part->bytes = o->pack;
    sh_mb_sha256_hex(o->pack, (size_t)o->size, o->part->sha);
    return MODNET_OK;
}

static int mt_pack(mt_object *o, mpj *entries, const modnet_io *io)
{
    spk_workspace work = {0};
    int code = mt_pack_members(o, entries, io, &work);
    spk_release(&work);
    return code;
}

/* Independent frames keep decoding bounded and seekable. Multipart boundaries
 * follow the stored byte stream and may fall inside a frame. */
typedef struct mt_frames {
    mt_object stored;
    mpj *table;
    mt_size limit;
    sh_file_digest file, part;
    int active;
} mt_frames;

static int mt_open_scratch(mt_object *o);

static int mt_frame_begin(mt_frames *f, mt_object *o)
{
    f->limit = spk_saving_limit(o->size);
    f->table = mpj_new(MPJ_ARR);
    f->stored.part = calloc(o->parts, sizeof *f->stored.part);
    if (!f->table || !f->stored.part) return MODNET_E_NOMEM;
    int code = mt_open_scratch(&f->stored);
    if (code) return code;
    sh_file_digest_init(&f->file, o->size);
    f->active = 1;
    return MODNET_OK;
}

static int mt_frame_add(mt_frames *f, const unsigned char *data, size_t n, size_t raw)
{
    mt_object *o = &f->stored;
    if (!raw || raw > MT_PART || !n || n > MT_PART || n > f->limit - o->size) {
        f->active = 0;
        return MODNET_OK;
    }
    DWORD put;
    if (!WriteFile(o->scratch, data, (DWORD)n, &put, NULL) || put != n ||
        !sh_file_digest_update(&f->file, data, put)) return MODNET_E_LOCAL;
    char sha[65];
    sh_mb_sha256_hex(data, n, sha);
    mpj *row = mpj_new(MPJ_OBJ);
    if (!row || !mpj_push(f->table, row) || !mpj_set(row, "raw_size", mpj_new_int(raw)) ||
        !mpj_set(row, "stored_size", mpj_new_int(n)) || !mpj_set(row, "stored_sha256", mpj_new_str(sha)))
        return MODNET_E_NOMEM;
    for (DWORD off = 0; off < put;) {
        if (o->size % MT_PART == 0) {
            mt_part *next = o->part + o->parts++;
            next->offset = o->size;
            next->file = o->file;
            sh_file_digest_init(&f->part, MT_PART);
        }
        mt_part *p = &o->part[o->parts - 1];
        DWORD take = min(put - off, MT_PART - p->size);
        if (!sh_file_digest_update(&f->part, data + off, take)) return MODNET_E_LOCAL;
        off += take;
        o->size += take;
        p->size += take;
        if (p->size == MT_PART && !sh_file_digest_final(&f->part, p->sha)) return MODNET_E_LOCAL;
    }
    return MODNET_OK;
}

static int mt_frame_finish(mt_frames *f, mt_object *o, mpj *entries, mt_codec codec)
{
    mt_object *stored = &f->stored;
    mt_part *last = &stored->part[stored->parts - 1];
    if ((last->size != MT_PART && !sh_file_digest_final(&f->part, last->sha)) ||
        !sh_file_digest_final(&f->file, o->stored_sha)) return MODNET_E_LOCAL;
    if (!mt_entry(entries, o->sources, o->stored_sha, 0, stored->size, codec)) return MODNET_E_NOMEM;
    mpj *table = f->table;
    f->table = NULL;
    if (!mpj_set(entries->items[0], "frames", table)) return MODNET_E_NOMEM;
    free(o->file);
    o->file = stored->file;
    o->scratch = stored->scratch;
    stored->file = NULL;
    stored->scratch = NULL;
    o->size = stored->size;
    o->parts = stored->parts;
    memcpy(o->part, stored->part, stored->parts * sizeof *o->part);
    return MODNET_OK;
}

static void mt_frame_drop(mt_frames *f)
{
    if (f->stored.scratch && f->stored.scratch != INVALID_HANDLE_VALUE) CloseHandle(f->stored.scratch);
    free(f->stored.file);
    free(f->stored.part);
    mpj_free(f->table);
    sh_file_digest_drop(&f->file);
    sh_file_digest_drop(&f->part);
}

/* One bounded read computes both the whole-file digest and every part digest. A source changed
 * after this pass is rejected by the PUT checksum. */
static int mt_stripes(mt_object *o, mpj *entries, const modnet_io *io, int compress)
{
    const mt_source *src = o->sources;
    char have[65];
    sh_file_digest whole = {0}, stripe = {0};
    mt_frames f = {0};
    spk_workspace work = {0};
    DWORD chunk = compress ? MT_FRAME : MT_CHUNK;
    int code = MODNET_E_LOCAL;
    o->file = sh_cache_file_source(src->sha, src->size);
    wchar_t *path = o->file ? sh_mb_wpath(o->file) : NULL;
    HANDLE h = path ? CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                                  FILE_FLAG_SEQUENTIAL_SCAN, NULL) : INVALID_HANDLE_VALUE;
    free(path);
    if (h == INVALID_HANDLE_VALUE) return code;
    LARGE_INTEGER actual;
    unsigned char *buf = malloc(chunk);
    unsigned char *encoded = NULL;
    if (!buf) { code = MODNET_E_NOMEM; goto done; }
    if (!GetFileSizeEx(h, &actual) || (mt_size)actual.QuadPart != src->size) goto done;
    if (chunk == MT_FRAME) {
        if (!(encoded = malloc(ZSTD_compressBound(MT_FRAME)))) { code = MODNET_E_NOMEM; goto done; }
        if ((code = mt_frame_begin(&f, o)) != MODNET_OK) goto done;
    }
    code = MODNET_E_LOCAL;
    sh_file_digest_init(&whole, src->size);
    for (size_t i = 0; i < o->parts; i++) {
        mt_part *p = &o->part[i];
        p->file = o->file;
        p->offset = i * MT_PART;
        p->size = (DWORD)min(src->size - p->offset, MT_PART);
        sh_file_digest_init(&stripe, p->size);
        for (DWORD left = p->size; left; ) {
            DWORD got = 0;
            if (mt_cancelled(io)) { code = MODNET_E_CANCELLED; goto done; }
            DWORD want = min(left, chunk);
            if (!ReadFile(h, buf, want, &got, NULL) || got != want ||
                !sh_file_digest_update(&whole, buf, got) || !sh_file_digest_update(&stripe, buf, got)) goto done;
            if (f.active) {
                size_t bytes = spk_zpack(&work, buf, got, encoded, ZSTD_compressBound(MT_FRAME));
                code = mt_frame_add(&f, encoded, bytes, got);
                if (code) goto done;
            }
            code = MODNET_E_LOCAL;
            left -= got;
        }
        if (!sh_file_digest_final(&stripe, p->sha)) goto done;
    }
    if (!sh_file_digest_final(&whole, have) || strcmp(have, src->sha)) { code = MODNET_E_HASH; goto done; }
    code = f.active ? mt_frame_finish(&f, o, entries, MT_ZSTD) :
           mt_entry(entries, src, src->sha, 0, src->size, MT_RAW) ? MODNET_OK : MODNET_E_NOMEM;
done:
    mt_frame_drop(&f);
    sh_file_digest_drop(&whole);
    sh_file_digest_drop(&stripe);
    CloseHandle(h);
    spk_release(&work);
    free(encoded);
    free(buf);
    return code;
}

typedef struct mt_encoder {
    mt_pool pool;
    PTP_WORK task;
    const unsigned char *data;
    size_t size;
    const spk_span *span;
    unsigned char *bytes;
    size_t stored, capacity;
    spk_workspace work;
} mt_encoder;

static int mt_spk_encode(void *context, size_t i, const modnet_io *io)
{
    mt_encoder *slot = context;
    size_t cap = slot->span->size + 64u * 1024u;
    (void)i;
    if (mt_cancelled(io)) return MODNET_E_CANCELLED;
    if (cap > slot->capacity) {
        free(slot->bytes);
        if (!(slot->bytes = malloc(cap))) return MODNET_E_NOMEM;
        slot->capacity = cap;
    }
    slot->stored = spk_encode_ctx(&slot->work, slot->data, slot->size, slot->span, slot->bytes, cap);
    return MODNET_OK;
}

/* Fill a rolling window of independent encoders. Drain in file order
 * so the writer can hash and spill while the other slots still encode.
 * No worker waits for a writer or holds a transfer slot across frames. */
static int mt_encode_frames(mt_frames *f, const unsigned char *data, size_t size, const spk_span *spans,
                            size_t count, const modnet_io *io)
{
    mt_encoder slots[MT_WORKERS] = {0};
    size_t next = 0, pending = 0;
    int code = MODNET_OK;
    for (size_t i = 0; !code && f->active && i < count; i++) {
        while (next < count && next - i < MT_WORKERS &&
               (next == i || pending + spans[next].size <= 24u * MT_CHUNK)) {
            mt_encoder *slot = slots + next % MT_WORKERS;
            if (!slot->task) {
                slot->data = data;
                slot->size = size;
                slot->pool.run = mt_spk_encode;
                slot->pool.context = slot;
                slot->pool.io = io;
                slot->pool.count = 1;
                slot->pool.background = modnet_on_bg_lane();
                slot->task = CreateThreadpoolWork(mt_worker, &slot->pool, NULL);
                if (!slot->task) { code = MODNET_E_NOMEM; goto done; }
            }
            slot->pool.next = 0;
            slot->span = spans + next++;
            pending += slot->span->size;
            SubmitThreadpoolWork(slot->task);
        }
        mt_encoder *slot = slots + i % MT_WORKERS;
        WaitForThreadpoolWorkCallbacks(slot->task, FALSE);
        pending -= slot->span->size;
        code = slot->pool.error;
        if (!code) code = mt_frame_add(f, slot->bytes, slot->stored, slot->span->size);
        /* Do not retain a large recipe allocation in every ring slot. */
        if (slot->span->size > 24u * MT_CHUNK / MT_WORKERS) {
            free(slot->bytes);
            slot->bytes = NULL;
            slot->capacity = 0;
        }
    }
done:
    for (unsigned i = 0; i < MT_WORKERS; i++) {
        if (slots[i].task) {
            WaitForThreadpoolWorkCallbacks(slots[i].task, TRUE);
            CloseThreadpoolWork(slots[i].task);
        }
        free(slots[i].bytes);
        spk_release(&slots[i].work);
    }
    return code;
}

static int mt_spk_source_hash(const unsigned char *data, size_t size, const char *sha, const modnet_io *io)
{
    sh_file_digest digest = {0};
    int code = MODNET_OK;
    char have[65];
    sh_file_digest_init(&digest, size);
    for (size_t offset = 0; offset < size;) {
        DWORD count = (DWORD)min(size - offset, MT_PART);
        if (mt_cancelled(io)) { code = MODNET_E_CANCELLED; break; }
        if (!sh_file_digest_update(&digest, data + offset, count)) { code = MODNET_E_LOCAL; break; }
        offset += count;
    }
    if (!code && (!sh_file_digest_final(&digest, have) || strcmp(have, sha))) code = MODNET_E_HASH;
    sh_file_digest_drop(&digest);
    return code;
}

/* Price only representations eligible for Zstandard fallback. */
typedef struct mt_price {
    const unsigned char *data;
    size_t size, chunk;
    volatile LONG64 total;
} mt_price;

static int mt_price_frame(void *context, size_t i, const modnet_io *io)
{
    mt_price *p = context;
    size_t at = i * p->chunk, len = min(p->chunk, p->size - at);
    if (mt_cancelled(io)) return MODNET_E_CANCELLED;
    size_t cap = ZSTD_compressBound(len);
    unsigned char *buf = malloc(cap);
    if (!buf) return MODNET_E_NOMEM;
    spk_workspace work = {0};
    size_t n = spk_zpack(&work, p->data + at, len, buf, cap);
    spk_release(&work);
    free(buf);
    if (!n) return MODNET_E_LOCAL;
    InterlockedAdd64(&p->total, (LONG64)n);
    return MODNET_OK;
}

static size_t mt_zstd_price(const unsigned char *data, size_t size, const modnet_io *io)
{
    mt_price p = {data, size, size < MT_PART ? size : MT_FRAME};
    size_t n = 1 + (size - 1) / p.chunk;
    return sh_transfer_parallel(n, mt_price_frame, &p, io) ? 0 : (size_t)p.total;
}

static int mt_snappack(mt_object *o, mpj *entries, const modnet_io *io)
{
    const mt_source *src = o->sources;
    char *file = sh_cache_file_source(src->sha, src->size);
    wchar_t *path = file ? sh_mb_wpath(file) : NULL;
    HANDLE h = path ? CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL)
                    : INVALID_HANDLE_VALUE;
    free(path);
    if (h == INVALID_HANDLE_VALUE) { free(file); return MODNET_E_LOCAL; }
    LARGE_INTEGER actual;
    if (!GetFileSizeEx(h, &actual) || (mt_size)actual.QuadPart != src->size) {
        free(file);
        CloseHandle(h);
        return MODNET_E_LOCAL;
    }
    HANDLE mapping = CreateFileMappingW(h, NULL, PAGE_READONLY, 0, 0, NULL);
    const unsigned char *data = mapping ? MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0) : NULL;
    int code = MODNET_OK;
    mt_frames f = {0};
    int mega = mt_mega2(src), compress = mt_compressible(src);
    if (data) {
        size_t size = (size_t)src->size;
        spk_span *spans = NULL;
        mt_recipe recipe = {src, file};
        spk_recipe_cache cache = {&recipe, mt_recipe_exchange};
        if (!sh_mb_handle_verified(h, size, src->sha))
            code = mt_spk_source_hash(data, size, src->sha, io);
        size_t count = code ? 0 : spk_plan_cached(data, size, &spans, mega ? &cache : NULL);
        if (count && (spans->module == SPK_MOD_MEGA2) == mega) {
            if (mega) code = mt_frame_begin(&f, o);
            else {
                size_t price = mt_zstd_price(data, size, io);
                if (price) {
                    compress = price <= spk_saving_limit(size);
                    code = mt_frame_begin(&f, o);
                    f.limit = min(f.limit, price - 1);
                }
            }
        }
        if (!code && f.active) code = mt_encode_frames(&f, data, size, spans, count, io);
        if (!code && f.active) code = mt_frame_finish(&f, o, entries, MT_SPK1);
        free(spans);
        UnmapViewOfFile(data);
    }
    if (mapping) CloseHandle(mapping);
    CloseHandle(h);
    free(file);
    mt_frame_drop(&f);
    if (mt_cancelled(io)) return MODNET_E_CANCELLED;
    if (code || f.active) return code;
    return src->size < MT_PART && !mega ? mt_pack(o, entries, io) : mt_stripes(o, entries, io, compress);
}

/* A plan needs all stored digests before the first PUT. Retain ordinary packs in RAM,
 * and spill excess to delete-on-close files (including on cancellation or process exit). */
static int mt_open_scratch(mt_object *o)
{
    static volatile LONG sequence;
    char *root = sh_cache_root();
    if (!root) return MODNET_E_LOCAL;
    o->file = sh_textf("%s\\pack-%lu-%llu-%ld.tmp", root, GetCurrentProcessId(), GetTickCount64(),
                       InterlockedIncrement(&sequence));
    free(root);
    wchar_t *path = o->file ? sh_mb_wpath(o->file) : NULL;
    if (!path) return MODNET_E_NOMEM;
    o->scratch = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, CREATE_NEW,
                             FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    free(path);
    return o->scratch == INVALID_HANDLE_VALUE ? MODNET_E_LOCAL : MODNET_OK;
}

static int mt_spill(mt_object *o)
{
    DWORD written = 0;
    int code = mt_open_scratch(o);
    if (code) return code;
    if (!WriteFile(o->scratch, o->pack, (DWORD)o->size, &written, NULL) || written != o->size) return MODNET_E_LOCAL;
    free(o->pack);
    o->part->bytes = o->pack = NULL;
    o->part->file = o->file;
    return MODNET_OK;
}

static int mt_large_member(const mt_object *o)
{
    return o->count == 1 && o->size > MT_FRAME && (mt_mega2(o->sources) || mt_filtered(o->sources));
}

static int mt_prepare_object(mt_upload *batch, mt_object *o, const modnet_io *io)
{
    mpj *entries, *parts;
    if (!(o->json = mpj_new(MPJ_OBJ)) || !(entries = mt_array(o->json, "entries")) ||
        !(parts = mt_array(o->json, "parts"))) return MODNET_E_NOMEM;
    int code;
    if (mt_large_member(o)) code = mt_snappack(o, entries, io);
    else if (o->size >= MT_PART) code = mt_stripes(o, entries, io, mt_compressible(o->sources));
    else code = mt_pack(o, entries, io);
    if (code) return code;
    const char *sha = *o->stored_sha ? o->stored_sha : o->file ? o->sources->sha : o->part->sha;
    if (!mpj_set(o->json, "size", mpj_new_int(o->size)) || !mpj_set(o->json, "sha256", mpj_new_str(sha)))
        return MODNET_E_NOMEM;
    for (size_t j = 0; j < o->parts; j++) {
        mpj *p = mpj_new(MPJ_OBJ);
        if (!p || !mpj_push(parts, p) || !mpj_set(p, "sha256", mpj_new_str(o->part[j].sha)) ||
            !mpj_set(p, "size", mpj_new_int(o->part[j].size))) return MODNET_E_NOMEM;
    }
    if (o->pack && InterlockedAdd64(&batch->packed, (LONG64)o->size) > MT_FRAME)
        return mt_spill(o);
    return MODNET_OK;
}

static int mt_prepare(void *ctx, size_t i, const modnet_io *io)
{
    mt_upload *batch = ctx;
    mt_object *o = &batch->objects[i];
    return mt_large_member(o) ? MODNET_OK : mt_prepare_object(batch, o, io);
}

static int mt_put(void *ctx, size_t i, const modnet_io *io)
{
    mt_upload *batch = ctx;
    mt_part *part = &batch->parts[i];
    mt_task task = {&batch->progress};
    modnet_io mine = {io ? io->cancel : NULL, mt_report, &task};
    modnet_result r;
    int attempt = 0, code;
    do {
        free(part->etag);
        free(part->receipt);
        code = modnet_transfer_put(part->url, part->sha, part->bytes, part->file, part->offset, part->size,
                                   &part->etag, &part->receipt, &mine, &r);
        AcquireSRWLockExclusive(&batch->progress.lock);
        batch->progress.requests += r.requests;
        batch->progress.sent += r.sent;
        ReleaseSRWLockExclusive(&batch->progress.lock);
    } while (code && mt_retry(&r, attempt++, io));
    return mt_cancelled(io) ? MODNET_E_CANCELLED : code;
}

static int mt_layout(mt_upload *batch, const sh_transfer_plan *plan)
{
    if (!(batch->objects = calloc(plan->n, sizeof *batch->objects))) return MODNET_E_NOMEM;
    for (size_t i = 0; i < plan->n;) {
        mt_object *o = &batch->objects[batch->nobjects++];
        o->sources = &plan->files[i];
        o->size = plan->files[i++].size;
        o->count = 1;
        while (i < plan->n && !mt_large_member(o) && o->size < MT_PART && plan->files[i].size < MT_PART - o->size &&
               !(plan->files[i].size > MT_FRAME && (mt_mega2(&plan->files[i]) || mt_filtered(&plan->files[i])))) {
            o->size += plan->files[i++].size;
            o->count++;
        }
        o->parts = o->size ? 1 + (size_t)((o->size - 1) / MT_PART) : 1;
        if (o->parts > SIZE_MAX - batch->nparts) return MODNET_E_NOMEM;
        batch->nparts += o->parts;
    }
    if (!(batch->parts = calloc(batch->nparts, sizeof *batch->parts))) return MODNET_E_NOMEM;
    for (size_t i = 0, j = 0; i < batch->nobjects; i++) {
        batch->objects[i].part = batch->parts + j;
        j += batch->objects[i].parts;
    }
    return MODNET_OK;
}

static int mt_offer(mt_upload *batch, const sh_transfer_plan *plan, const modnet_signer *signer,
                    const modnet_io *io, mpj **resp, sh_cache_upload_stats *stats, char **why)
{
    int code = mt_layout(batch, plan);
    /* Pack builders hold their raw input, transform and comparison buffers. */
    if (!code) code = mt_parallel(batch->nobjects, mt_prepare, batch, io, 2);
    /* The caller owns large-file preparation so its frame workers can all acquire a slot. */
    for (size_t i = 0; !code && i < batch->nobjects; i++) {
        mt_object *o = &batch->objects[i];
        if (!mt_large_member(o)) continue;
        if (modnet_on_bg_lane()) code = modnet_background_gate(io);
        if (!code) code = mt_prepare_object(batch, o, io);
    }
    if (code) return code;
    /* Compression can shrink a large object to fewer parts than its raw layout reserved. */
    batch->nparts = 0;
    for (size_t i = 0; i < batch->nobjects; i++) {
        mt_object *o = &batch->objects[i];
        mt_part *to = batch->parts + batch->nparts;
        if (to != o->part) memmove(to, o->part, o->parts * sizeof *to);
        o->part = to;
        batch->nparts += o->parts;
    }
    mpj *body = mpj_new(MPJ_OBJ), *objects;
    code = MODNET_E_NOMEM;
    if (!body || !mpj_set(body, "plan", mpj_new_str(plan->token)) || !(objects = mt_array(body, "objects"))) goto done;
    for (size_t i = 0; i < batch->nobjects; i++) {
        mpj *object = batch->objects[i].json;
        batch->objects[i].json = NULL;
        if (!mpj_push(objects, object)) goto done;
        batch->progress.total += batch->objects[i].size;
    }
    code = mt_post("/mods/upload-plan", body, signer, io, resp, stats, why, NULL);
    if (code) goto done;
    const mpj *puts = mpj_get(*resp, "puts");
    code = MODNET_E_PROTOCOL;
    if (!mt_text(*resp, "plan") || !puts || puts->type != MPJ_ARR || (size_t)puts->n != batch->nparts) goto done;
    for (size_t i = 0; i < batch->nparts; i++) {
        mt_part *p = &batch->parts[i];
        const mpj *target = puts->items[i];
        mt_size size;
        p->url = mt_text(target, "url");
        if (!p->url || !mpj_str_is(mpj_get(target, "sha256"), p->sha) ||
            !mt_num(target, "size", &size) || size != p->size) goto done;
    }
    batch->progress.io = io;
    code = sh_transfer_parallel(batch->nparts, mt_put, batch, io);
    stats->requests += batch->progress.requests;
    stats->bytes_sent += batch->progress.sent;
    stats->parts = (unsigned)batch->nparts;
    stats->archives = (unsigned)batch->nobjects;
done:
    mpj_free(body);
    return code;
}

int sh_transfer_send(const sh_transfer_plan *plan, const modnet_signer *signer, const modnet_io *io,
                     sh_cache_upload_stats *stats, char **why)
{
    mt_upload batch = {0};
    sh_cache_upload_stats st = plan->stats;
    mpj *targets = NULL, *body = NULL, *receipts = NULL, *response = NULL;
    int code = MODNET_OK;
    if (plan->n) code = mt_offer(&batch, plan, signer, io, &targets, &st, why);
    if (code) goto done;
    const char *token = targets ? mt_text(targets, "plan") : plan->token;
    code = MODNET_E_NOMEM;
    if (!(body = mpj_new(MPJ_OBJ)) || !mpj_set(body, "plan", mpj_new_str(token)) ||
        !(receipts = mt_array(body, "receipts"))) goto done;
    for (size_t i = 0; i < batch.nparts; i++) {
        mt_part *part = &batch.parts[i];
        mpj *r = mpj_new(MPJ_OBJ);
        if (!r || !mpj_push(receipts, r) || !mpj_set(r, "etag", mpj_new_str(part->etag)) ||
            !mpj_set(r, "receipt", mpj_new_str(part->receipt))) goto done;
    }
    code = mt_post("/mods/upload-commit", body, signer, io, &response, &st, why, NULL);
    if (!code) {
        const mpj *held = mpj_get(response, "held");
        if (!held || held->type != MPJ_BOOL || !held->b) code = MODNET_E_PROTOCOL;
        else st.held = 1;
    }
done:
    for (size_t i = 0; i < batch.nobjects; i++) {
        if (batch.objects[i].scratch && batch.objects[i].scratch != INVALID_HANDLE_VALUE)
            CloseHandle(batch.objects[i].scratch);
        free(batch.objects[i].pack);
        free(batch.objects[i].file);
        mpj_free(batch.objects[i].json);
    }
    for (size_t i = 0; batch.parts && i < batch.nparts; i++) {
        free(batch.parts[i].etag);
        free(batch.parts[i].receipt);
    }
    free(batch.objects);
    free(batch.parts);
    mpj_free(body);
    mpj_free(targets);
    mpj_free(response);
    if (stats) *stats = st;
    if (code && why && !*why) *why = sh_text(modnet_code_text(code));
    return code;
}

int sh_transfer_query(const char *const *units, size_t n, const char *const *exclude, size_t nexclude,
                      const modnet_io *io, mpj **plan, int *offline)
{
    mpj *body = mpj_new(MPJ_OBJ);
    int code = MODNET_E_NOMEM;
    if (body && mt_strings(body, "units", units, n) &&
        (!nexclude || mt_strings(body, "exclude", exclude, nexclude)))
        code = mt_post("/mods/download-plan", body, NULL, io, plan, NULL, NULL, offline);
    mpj_free(body);
    return code;
}

typedef struct mt_target {
    char sha[65];
    sh_transfer_file *file;
    HANDLE handle;
    unsigned char *view;
    struct mt_slice *first, *last;
    struct mt_target *next;
    int snappack;
    mt_size covered;
    int striped;
} mt_target;

typedef struct mt_slice {
    mt_target *target;
    const char *stored;
    mt_size start, end;      /* offsets within one range */
    mt_size dst, decoded;    /* exactly this span of its raw file */
    mt_codec codec;
    spk_mip_part *recipe;
    struct mt_slice *prev, *next;
    int ready, linked;
} mt_slice;

typedef struct mt_range {
    const char *url, *sha;
    mt_size offset, size;
    mt_slice *slices;
    size_t n, ordinal;
    int priority;
} mt_range;

typedef struct mt_download {
    mt_range *ranges;
    mt_progress progress;
    SRWLOCK lock;
    CONDITION_VARIABLE changed;
    mt_target *boards;
    int stopped, error;
} mt_download;

typedef struct mt_reader {
    const mt_range *range;
    size_t index;
    mt_size at, written;
    sh_file_digest stored, raw, slice;
    spk_workspace work;
    unsigned char *decoded, *spk;
    HANDLE event;
    int frame_done;
} mt_reader;

static int mt_create(mt_target *t)
{
    wchar_t *path = sh_mb_wpath(t->file->stage);
    if (!path) return MODNET_E_NOMEM;
    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_NEW, FILE_FLAG_OVERLAPPED, NULL);
    free(path);
    if (h == INVALID_HANDLE_VALUE) return MODNET_E_LOCAL;
    t->handle = h;
    if (t->striped) {
        LARGE_INTEGER size;
        size.QuadPart = (LONGLONG)t->file->size;
        if (!SetFilePointerEx(h, size, NULL, FILE_BEGIN) || !SetEndOfFile(h)) return MODNET_E_LOCAL;
        if (t->snappack) {
            HANDLE map = CreateFileMappingW(h, NULL, PAGE_READWRITE, 0, 0, NULL);
            if (!map) return MODNET_E_LOCAL;
            t->view = MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, 0);
            CloseHandle(map);
            if (!t->view) return MODNET_E_LOCAL;
        }
    }
    return MODNET_OK;
}

static int mt_write(mt_reader *r, const mt_slice *s, const unsigned char *buf, DWORD n)
{
    mt_target *t = s->target;
    mt_size offset = s->dst + r->written;
    OVERLAPPED op = {0};
    DWORD written = 0;
    if (r->written > s->decoded || n > s->decoded - r->written) return MODNET_E_PROTOCOL;
    if (!n) return 0;
    if (t->view) {
        /* The plan proved disjoint spans and the bounds above are
         * relative to this span, including a recipe's skipped prefix. */
        memcpy(t->view + offset, buf, n);
        r->written += n;
        return MODNET_OK;
    }
    op.Offset = (DWORD)offset;
    op.OffsetHigh = (DWORD)(offset >> 32);
    op.hEvent = r->event;
    if (!WriteFile(t->handle, buf, n, &written, &op) &&
        (GetLastError() != ERROR_IO_PENDING || !GetOverlappedResult(t->handle, &op, &written, TRUE))) return MODNET_E_LOCAL;
    if (written != n || (!t->striped && !sh_file_digest_update(&r->raw, buf, n))) return MODNET_E_LOCAL;
    r->written += n;
    return MODNET_OK;
}

static int mt_check(sh_file_digest *digest, const char *sha)
{
    char have[65];
    return sh_file_digest_final(digest, have) && !strcmp(have, sha);
}

static int mt_consume(void *ctx, const unsigned char *buf, size_t size)
{
    mt_reader *r = ctx;
    const mt_range *range = r->range;
    if (range->sha && !sh_file_digest_update(&r->slice, buf, (DWORD)size)) return MODNET_E_LOCAL;
    while (size && r->index < range->n) {
        mt_slice *s = &range->slices[r->index];
        mt_target *t = s->target;
        if (r->at < s->start) {
            size_t skip = min(size, s->start - r->at);
            buf += skip;
            size -= skip;
            r->at += skip;
            continue;
        }
        if (r->at == s->start) {
            r->written = 0;
            r->frame_done = 0;
            if (!t->striped) sh_file_digest_init(&r->raw, t->file->size);
            if (s->codec == MT_ZSTD) {
                sh_file_digest_init(&r->stored, s->end - s->start);
                if (!r->work.decoder && !(r->work.decoder = ZSTD_createDCtx())) return MODNET_E_NOMEM;
                if (ZSTD_isError(ZSTD_DCtx_reset(r->work.decoder, ZSTD_reset_session_only))) return MODNET_E_PROTOCOL;
            }
        }
        DWORD count = (DWORD)min(size, s->end - r->at);
        if (s->codec == MT_ZSTD) {
            ZSTD_inBuffer in = {buf, count, 0};
            if (!sh_file_digest_update(&r->stored, buf, count)) return MODNET_E_LOCAL;
            while (in.pos < in.size) {
                ZSTD_outBuffer out = {r->decoded, MT_CHUNK, 0};
                if (r->frame_done) return MODNET_E_HASH;
                size_t more = ZSTD_decompressStream(r->work.decoder, &out, &in);
                if (ZSTD_isError(more)) return MODNET_E_HASH;
                int code = mt_write(r, s, r->decoded, (DWORD)out.pos);
                if (code) return code;
                r->frame_done = !more;
            }
        } else if (s->codec == MT_SPK1) {
            memcpy(r->spk + (r->at - s->start), buf, count);
        } else {
            int code = mt_write(r, s, buf, count);
            if (code) return code;
        }
        r->at += count;
        size -= count;
        buf += count;
        if (r->at == s->end) {
            if (s->codec == MT_SPK1) {
                size_t stored = (size_t)(s->end - s->start);
                char sha[65];
                sh_mb_sha256_hex(r->spk, stored, sha);
                if (strcmp(sha, s->stored)) return MODNET_E_HASH;
                /* The range owns this slot across retries. A verified tail
                 * may precede every L0 range. Only write its literal suffix. */
                free(s->recipe);
                s->recipe = NULL;
                if (s->dst && spk_is_mip(r->spk, stored)) {
                    s->recipe = spk_mip_stage(&r->work, r->spk, stored, r->decoded, s->decoded, s->dst);
                    if (!s->recipe) return MODNET_E_HASH;
                    r->written = s->recipe->skip;
                } else if (!spk_decode_ctx(&r->work, r->spk, stored, r->decoded, s->decoded)) return MODNET_E_HASH;
                int code = mt_write(r, s, r->decoded + r->written, (DWORD)(s->decoded - r->written));
                if (code) return code;
            }
            if (r->written != s->decoded) return MODNET_E_HASH;
            if (s->codec == MT_ZSTD && (!r->frame_done || !mt_check(&r->stored, s->stored))) return MODNET_E_HASH;
            if (!t->striped && (r->written != t->file->size || !mt_check(&r->raw, t->sha))) return MODNET_E_HASH;
            r->index++;
        }
    }
    r->at += size;
    return MODNET_OK;
}

static int mt_get(void *context, size_t i, const modnet_io *io)
{
    mt_download *d = context;
    const mt_range *range = &d->ranges[i];
    mt_task task = {&d->progress};
    modnet_io mine = {io ? io->cancel : NULL, mt_report, &task};
    modnet_result result;
    int attempt = 0, code;
    if (!range->n) return MODNET_OK;
    do {
        mt_reader reader = {range};
        size_t stored = 0, raw = 0;
        for (size_t j = 0; j < range->n; j++) {
            const mt_slice *s = &range->slices[j];
            if (s->codec == MT_ZSTD) raw = max(raw, MT_CHUNK);
            if (s->codec != MT_SPK1) continue;
            stored = max(stored, s->end - s->start);
            raw = max(raw, s->decoded);
        }
        if (!(reader.event = CreateEventW(NULL, TRUE, FALSE, NULL))) return MODNET_E_NOMEM;
        if ((raw && !(reader.decoded = malloc(raw))) || (stored && !(reader.spk = malloc(stored)))) {
            free(reader.decoded);
            CloseHandle(reader.event);
            return MODNET_E_NOMEM;
        }
        if (range->sha) sh_file_digest_init(&reader.slice, range->size);
        code = modnet_transfer_get(range->url, range->offset, (size_t)range->size, mt_consume, &reader, &mine, &result);
        if (!code && (reader.index != range->n || (range->sha && !mt_check(&reader.slice, range->sha))))
            code = MODNET_E_HASH;
        sh_file_digest_drop(&reader.stored);
        sh_file_digest_drop(&reader.raw);
        sh_file_digest_drop(&reader.slice);
        spk_release(&reader.work);
        free(reader.decoded);
        free(reader.spk);
        CloseHandle(reader.event);
    } while (code && mt_retry(&result, attempt++, io));
    /* Commit a range once. Even the first frame in a retried coalesced
     * response remains private until the entire response succeeds. */
    if (!code) {
        AcquireSRWLockExclusive(&d->lock);
        for (size_t j = 0; j < range->n; j++) range->slices[j].ready = 1;
        WakeConditionVariable(&d->changed);
        ReleaseSRWLockExclusive(&d->lock);
    }
    return mt_cancelled(io) ? MODNET_E_CANCELLED : code;
}

/* Intersect the plan with the requested files. Ignore ranges containing only cache hits, and
 * require gap-free, non-overlapping coverage of every missing file before opening any output. */
static int mt_range_plan(mt_range *range, const mpj *item, mt_target *targets, size_t n)
{
    const mpj *entries = mpj_get(item, "entries");
    if (!(range->url = mt_text(item, "url")) || !mt_num(item, "offset", &range->offset) ||
        !mt_num(item, "size", &range->size) || range->size > MT_PART || range->offset > UINT64_MAX - range->size ||
        !entries || entries->type != MPJ_ARR) return MODNET_E_PROTOCOL;
    range->sha = mt_text(item, "sha256");
    if (range->sha && !modnet_valid_hash(range->sha)) return MODNET_E_PROTOCOL;
    if (entries->n && !(range->slices = calloc((size_t)entries->n, sizeof *range->slices))) return MODNET_E_NOMEM;
    for (int j = 0; j < entries->n; j++) {
        const mpj *e = entries->items[j];
        const char *sha = mt_text(e, "raw_sha256");
        if (!modnet_valid_hash(sha)) return MODNET_E_PROTOCOL;
        mt_target *t = bsearch(sha, targets, n, sizeof *t, mt_hash_order);
        if (!t || !t->file->size) continue;
        mt_slice *s = &range->slices[range->n];
        mt_size start, size, raw;
        s->target = t;
        const mpj *codec = mpj_get(e, "codec");
        if (mpj_str_is(codec, mt_codec_names[MT_ZSTD])) s->codec = MT_ZSTD;
        else if (mpj_str_is(codec, mt_codec_names[MT_SPK1])) s->codec = MT_SPK1;
        else if (!mpj_str_is(codec, mt_codec_names[MT_RAW])) return MODNET_E_PROTOCOL;
        if (!modnet_valid_hash(s->stored = mt_text(e, "stored_sha256")) ||
            !mt_num(e, "raw_size", &raw) || raw != t->file->size ||
            !mt_num(e, "offset", &start) || !mt_num(e, "stored_size", &size) || !size || start > UINT64_MAX - size ||
            (s->codec == MT_RAW && (raw != size || strcmp(s->stored, t->sha)))) return MODNET_E_PROTOCOL;
        mt_size end = start + size;
        s->start = max(start, range->offset) - range->offset;
        if (end <= range->offset || s->start >= range->size) return MODNET_E_PROTOCOL;
        s->end = min(end - range->offset, range->size);
        s->dst = range->offset + s->start - start;
        s->decoded = s->codec == MT_RAW ? s->end - s->start : raw;
        if (mpj_get(e, "raw_offset") || mpj_get(e, "frame_size")) {
            if (s->codec == MT_RAW || !mt_num(e, "raw_offset", &s->dst) || !mt_num(e, "frame_size", &s->decoded))
                return MODNET_E_PROTOCOL;
            t->striped = 1;
        } else if (s->codec != MT_RAW && size >= raw) {
            return MODNET_E_PROTOCOL;
        }
        if (s->dst != t->covered || s->dst >= raw || !s->decoded || s->decoded > raw - s->dst ||
            (s->codec != MT_RAW && (size > MT_PART || s->decoded > MT_PART)) ||
            (range->n && s->start < (s - 1)->end)) return MODNET_E_PROTOCOL;
        if (s->end - s->start != size) {
            if (s->codec != MT_RAW) return MODNET_E_PROTOCOL;
            t->striped = 1;
        }
        t->covered += s->decoded;
        if (s->codec == MT_SPK1) t->snappack = 1;
        if (t->striped && t->snappack && (!s->dst || t->covered == raw)) range->priority = 1;
        s->prev = t->last;
        if (t->last) t->last->next = s;
        else t->first = s;
        t->last = s;
        range->n++;
    }
    return MODNET_OK;
}

static int mt_verify(void *ctx, size_t index, const modnet_io *io)
{
    mt_target *t = &((mt_target *)ctx)[index];
    if (t->striped || !t->file->size) {
        char sha[65];
        mt_size got = 0;
        if (!sh_mb_sha256_file(t->file->stage, &got, sha)) return MODNET_E_LOCAL;
        if (got != t->file->size || strcmp(sha, t->sha)) return MODNET_E_HASH;
    }
    if (mt_cancelled(io)) return MODNET_E_CANCELLED;
    t->file->ready = 1;
    return MODNET_OK;
}

/* The plan stays in raw order for validation. Reorder requests only
 * after the slices have been linked, with ties in the original order. */
static int mt_request_order(const void *lhs, const void *rhs)
{
    const mt_range *a = lhs, *b = rhs;
    if (a->priority != b->priority) return b->priority - a->priority;
    return (a->ordinal > b->ordinal) - (a->ordinal < b->ordinal);
}

typedef struct mt_stream {
    mt_download *download;
    mt_slice *next;
} mt_stream;

static int mt_wait_slice(mt_download *d, const mt_slice *s)
{
    AcquireSRWLockExclusive(&d->lock);
    while (!s->ready && !d->stopped && !mt_cancelled(d->progress.io))
        SleepConditionVariableSRW(&d->changed, &d->lock, 100, 0);
    int ok = s->ready && !d->stopped && !mt_cancelled(d->progress.io);
    ReleaseSRWLockExclusive(&d->lock);
    return ok;
}

static int mt_wait_prefix(void *ctx, size_t end)
{
    mt_stream *stream = ctx;
    mt_download *d = stream->download;
    if (mt_cancelled(d->progress.io)) return 0;
    while (stream->next && stream->next->dst < end) {
        mt_slice *s = stream->next;
        if (!mt_wait_slice(d, s) || s->recipe || s->codec != MT_SPK1) return 0;
        stream->next = s->next;
    }
#ifdef SH_TRANSFER_BENCH
    if (end > SPK_HEADER_BYTES && stream->next) {
        AcquireSRWLockShared(&d->lock);
        for (mt_slice *s = stream->next; s; s = s->next) if (!s->ready) {
            InterlockedIncrement(&sh_transfer_early_bands);
            break;
        }
        ReleaseSRWLockShared(&d->lock);
    }
#endif
    return 1;
}

static int mt_restore(mt_download *d, mt_target *t)
{
    mt_slice *s = t->last;
    if (!mt_wait_slice(d, s)) return 0;
    if (!s->recipe) return 1; /* ordinary striped SnapPack */
    mt_stream stream = {d, t->first};
    if (s->dst < SPK_HEADER_BYTES || !mt_wait_prefix(&stream, SPK_HEADER_BYTES)) return 0;
    unsigned base = spk_mip_base(t->view, t->file->size, s->recipe);
    if (!base) return 0;
    spk_mip_part *head = NULL;
    for (;;) {
        if (!s || !mt_wait_slice(d, s) || !s->recipe || s->recipe->first < base) return 0;
        s->recipe->next = head;
        head = s->recipe;
        s->linked = 1;
        if (head->first == base) break;
        s = s->prev;
    }
    return spk_mip_stream(t->view, t->file->size, head, mt_wait_prefix, &stream) &&
           mt_wait_prefix(&stream, head->offset);
}

/* One consumer per batch, independent of the ten network slots. Keep
 * only one decoded band cache live, even for a many-board release. */
static DWORD WINAPI mt_reconstruct(void *ctx)
{
    mt_download *d = ctx;
    for (mt_target *t = d->boards; t; t = t->next) {
        if (!mt_restore(d, t)) {
            d->error = mt_cancelled(d->progress.io) ? MODNET_E_CANCELLED : MODNET_E_HASH;
            break;
        }
    }
    return 0;
}


int sh_transfer_get(const mpj *plan, sh_transfer_file *files, size_t n, const modnet_io *io)
{
    const mpj *ranges = mpj_get(plan, "ranges");
    mt_download d = {0};
    mt_target *targets;
    int code = MODNET_E_NOMEM;
    if (!n) return MODNET_OK;
    if (!ranges || ranges->type != MPJ_ARR) return MODNET_E_PROTOCOL;
    if (!(targets = calloc(n, sizeof *targets))) return MODNET_E_NOMEM;
    d.progress.io = io;
    if (ranges->n && !(d.ranges = calloc((size_t)ranges->n, sizeof *d.ranges))) goto done;
    for (size_t i = 0; i < n; i++) {
        memcpy(targets[i].sha, files[i].sha, 65);
        targets[i].file = files + i;
    }
    qsort(targets, n, sizeof *targets, mt_hash_order);
    for (int i = 0; i < ranges->n; i++) {
        d.ranges[i].ordinal = (size_t)i;
        code = mt_range_plan(&d.ranges[i], ranges->items[i], targets, n);
        if (code) goto done;
        if (d.ranges[i].n) d.progress.total += d.ranges[i].size;
    }
    for (size_t i = 0; i < n; i++) {
        if (targets[i].covered != targets[i].file->size) { code = MODNET_E_PROTOCOL; goto done; }
        if ((code = mt_create(&targets[i])) != 0) goto done;
    }
    mt_target **link = &d.boards;
    for (int i = 0; i < ranges->n; i++) for (size_t j = 0; j < d.ranges[i].n; j++) {
        mt_slice *s = d.ranges[i].slices + j;
        if (s->target->view && !s->dst) {
            *link = s->target;
            link = &s->target->next;
        }
    }
    HANDLE consumer = NULL;
    if (d.boards) {
        qsort(d.ranges, (size_t)ranges->n, sizeof *d.ranges, mt_request_order);
        consumer = CreateThread(NULL, 0, mt_reconstruct, &d, 0, NULL);
        if (!consumer) { code = MODNET_E_NOMEM; goto done; }
    }
    code = sh_transfer_parallel((size_t)ranges->n, mt_get, &d, io);
    if (consumer) {
        AcquireSRWLockExclusive(&d.lock);
        d.stopped = !!code;
        WakeConditionVariable(&d.changed);
        ReleaseSRWLockExclusive(&d.lock);
        WaitForSingleObject(consumer, INFINITE);
        CloseHandle(consumer);
        if (!code) code = d.error;
    }
    /* Stray recipes outside a complete suffix are invalid, even if
     * their decoded space happened to contain the expected bytes. */
    for (int i = 0; !code && i < ranges->n; i++) for (size_t j = 0; j < d.ranges[i].n; j++) {
        mt_slice *s = d.ranges[i].slices + j;
        if (s->recipe && !s->linked) code = MODNET_E_HASH;
    }
done:
    for (size_t i = 0; i < n; i++) {
        if (targets[i].view) UnmapViewOfFile(targets[i].view);
        if (targets[i].handle) CloseHandle(targets[i].handle);
    }
    if (!code) code = sh_transfer_parallel(n, mt_verify, targets, io);
    for (int i = 0; d.ranges && i < ranges->n; i++) {
        for (size_t j = 0; j < d.ranges[i].n; j++) free(d.ranges[i].slices[j].recipe);
        free(d.ranges[i].slices);
    }
    free(d.ranges);
    free(targets);
    return code;
}
