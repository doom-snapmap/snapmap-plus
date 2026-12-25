/* File I/O for the two ordered name passes in modserve_scope.c. Only local
 * reads and independent content-addressed writes run concurrently. The index,
 * component queries, captions and publication stay on the preparing thread. */
#define MS_BATCH_FILES 256
#define MS_BATCH_BYTES (8u * 1024u * 1024u)
#define MS_BATCH_WORKERS 16

/* The first palette needs thousands of these same files. Keep only local
 * payloads, only for that publication. A later rewrite gets a different
 * arena path and cannot take an earlier buffer, even at equal size. */
#define MS_BOOT_DECL_BYTES (64u << 20)
#define MS_BOOT_TOTAL_BYTES (192u << 20)

static void ms_boot_capture(ms_index *x, ms_file *f, const unsigned char *bytes, size_t len)
{
    if (!x->boot || !bytes || !f->is_decl || f->view_file || f->external || f->stock ||
        x->bundles[f->bundle].place || f->size != len || !len || len >= SH_MODSERVE_CACHE_FILE ||
        x->boot_bytes + len > MS_BOOT_DECL_BYTES) return;
    size_t index = (size_t)(f - x->files);
    if (index >= (size_t)x->boot_count) return;
    ms_boot_file *slot = x->boot + index;
    if (slot->bytes) return;
    unsigned char *copy = HeapAlloc(GetProcessHeap(), 0, len);
    if (!copy) return;
    memcpy(copy, bytes, len);
    slot->disk = f->disk;
    slot->bytes = copy;
    x->boot_bytes += (LONG)len;
}

/* Overlap small binary reads with the remaining hook installation. Readers
 * pin the table across the callbacks. A late read never blocks an open. */
static VOID CALLBACK ms_boot_read(PTP_CALLBACK_INSTANCE instance, void *context)
{
    ms_index *x = context;
    (void)instance;
    while (!x->boot_done && x == g_index) {
        int i = InterlockedIncrement(&x->boot_next) - 1;
        /* File opens dominate. Spend the budget on small dependencies
         * before larger images, prioritizing actual rows within each band. */
        int pass = i / x->boot_count;
        if (pass >= 4) break;
        i %= x->boot_count;
        const ms_file *f = x->files + i;
        if ((f->size > (48u << 10)) != (pass >= 2) || !f->editor_dependency != (pass & 1) ||
            !f->editor_closure || !f->disk ||
            x->boot[i].disk != f->disk || !f->size || f->size > (128u << 10) || f->is_decl ||
            f->view_file || f->external || f->stock || f->product || f->is_shadow ||
            x->bundles[f->bundle].place || f->opens) continue;
        if (InterlockedAdd(&x->boot_bytes, (LONG)f->size) > (LONG)MS_BOOT_TOTAL_BYTES) {
            InterlockedAdd(&x->boot_bytes, -(LONG)f->size);
            break;
        }
        size_t len = 0;
        unsigned char *raw = ms_file_raw(f, &len);
        if (!raw) {
            InterlockedAdd(&x->boot_bytes, -(LONG)f->size);
            continue;
        }
        ms_boot_file *slot = x->boot + i;
        InterlockedExchangePointer(&slot->bytes, raw);
        if (x->boot_done || f->opens) {
            void *late = InterlockedExchangePointer(&slot->bytes, NULL);
            if (late) HeapFree(GetProcessHeap(), 0, late);
        }
    }
    sh_modserve_read_end();
}

static void ms_boot_schedule(void)
{
    sh_modserve_read_begin();
    ms_index *x = g_index;
    if (x && x->boot && x->boot_count > 0) for (int i = 0; i < 6; ++i) {
        sh_modserve_read_begin();
        if (!TrySubmitThreadpoolCallback(ms_boot_read, x, NULL)) sh_modserve_read_end();
    }
    sh_modserve_read_end();
}

typedef struct ms_batch_file {
    ms_file *file;
    unsigned char *raw;
    size_t len;
    char *text, *path;
    char blob[SH_MB_HASH_HEX + 1];
    int written;
} ms_batch_file;

typedef struct ms_batch {
    PTP_WORK work;
    ms_batch_file *storage, *items;
    int count, writing, inputs, outputs;
    volatile LONG next;
    double read_ms, emit_ms;
} ms_batch;

static VOID CALLBACK ms_batch_worker(PTP_CALLBACK_INSTANCE instance, void *context, PTP_WORK work)
{
    ms_batch *batch = context;
    (void)instance; (void)work;
    for (;;) {
        int i = InterlockedIncrement(&batch->next) - 1;
        if (i >= batch->count) break;
        ms_batch_file *job = &batch->items[i];
        if (!batch->writing) job->raw = ms_file_raw(job->file, &job->len);
        else if (job->path) {
            /* Different declarations can produce the same file. Keep the
             * comparison and atomic replacement together for each basename,
             * even when two inventories are being prepared at once. */
            static SRWLOCK outputs[1024];
            SRWLOCK *lock = outputs + (sh_text_hash(job->blob, 16) % _countof(outputs));
            AcquireSRWLockExclusive(lock);
            job->written = ms_write_served(job->path, job->text ? (unsigned char *)job->text : job->raw, job->len);
            ReleaseSRWLockExclusive(lock);
        }
    }
}

static void ms_batch_run(ms_batch *batch, int writes)
{
    double start = ms_now_ms();
    int n = writes ? writes : batch->count;
    int workers = n < MS_BATCH_WORKERS ? n : MS_BATCH_WORKERS;
    batch->writing = writes != 0;
    batch->next = 0;
    if (workers > 1) {
        if (!batch->work) batch->work = CreateThreadpoolWork(ms_batch_worker, batch, NULL);
        if (batch->work) for (int i = 1; i < workers; ++i) SubmitThreadpoolWork(batch->work);
    }
    /* The caller always participates, including on pool allocation failure. */
    ms_batch_worker(NULL, batch, NULL);
    if (workers > 1 && batch->work) WaitForThreadpoolWorkCallbacks(batch->work, FALSE);
    if (writes) {
        batch->emit_ms += ms_now_ms() - start;
        batch->outputs += writes;
    } else {
        batch->read_ms += ms_now_ms() - start;
        batch->inputs += batch->count;
    }
}

static void ms_batch_close(ms_batch *batch)
{
    if (batch->work) CloseThreadpoolWork(batch->work);
    free(batch->storage);
}

static void ms_snapshot_source(ms_index *x, ms_bundle *b, const ms_file *f, const unsigned char *bytes, size_t len);

/* A NULL key set means the second pass, which adjusts copied namespaces in
 * binary files as well. The worker never owns a reference into the arena
 * after its batch has joined. */
static int ms_batch_transform(ms_batch_file *job, ms_index *x, ms_bundle *b, sh_ma_keys *keys,
                              ms_caption_catalog *catalogs, const char *ns)
{
    ms_file *f = job->file;
    unsigned char *bytes = job->raw;
    size_t len = job->len;
    if (!bytes) { b->prepared = NULL; return 1; }
    if (!keys) {
        if (!sh_modserve_respell(bytes, len, b->spelled, b->id)) return 1;
    } else {
        char *bound = NULL;
        size_t bound_len = len, tl = 0;
        if (b->snapshot && (f->is_sedef || ms_is_type(f->ptype, "entityDef")))
            ms_snapshot_source(x, b, f, bytes, len);
        if (!b->place && f->is_sedef && !strncmp(f->pname, ns, strlen(ns)) &&
            !ms_capture_caption(x, f, catalogs, (const char *)bytes, len)) return 0;
        if (f->need_count && ms_is_type(f->ptype, "entityDef") && !_strnicmp(f->pname, ns, strlen(ns))) {
            ms_component_needs refs = { x, f };
            if (!sh_mb_bind_use_components(b->id, (const char *)bytes, len, ms_bind_component, &refs,
                                           &bound, &bound_len, NULL)) return 0;
        }
        char *text = sh_ma_text(b->id, bound ? bound : (const char *)bytes, bound_len, sh_ma_keys_has, keys, &tl);
        if (!text && tl == (size_t)-1) { free(bound); return 0; }
        if (!text && bound) { text = bound; tl = bound_len; } else free(bound);
        ms_record_parent(f, bytes, len);
        if (!text) return 1;
        job->text = text;
        job->len = tl;
        bytes = (unsigned char *)text;
    }
    job->path = ms_rewritten_path(x, f, bytes, job->len, NULL, job->blob);
    if (!job->path) {
        b->prepared = NULL;
        ms_log("bundle '%s': %s has no serving cache path; it is served as written", b->id, f->request);
    }
    return 1;
}

static int ms_transform_files(ms_batch *batch, ms_index *x, ms_bundle *b, sh_ma_keys *keys,
                              ms_caption_catalog *catalogs, int *changed)
{
    ms_batch_file single;
    char ns[5 + SH_SALT_LEN + 2];
    _snprintf_s(ns, sizeof ns, _TRUNCATE, "mods/%s/", b->id);
    if (!batch->storage && !b->place && b->file_count > 1)
        batch->storage = calloc(MS_BATCH_FILES, sizeof *batch->storage);
    batch->items = batch->storage ? batch->storage : &single;
    int limit = batch->storage && !b->place ? MS_BATCH_FILES : 1;
    int end = b->first_file + b->file_count;
    if (end > x->nfiles) end = x->nfiles;
    for (int next = b->first_file; next < end;) {
        uint64_t total = 0;
        batch->count = 0;
        while (next < end && batch->count < limit) {
            ms_file *f = &x->files[next];
            if (f->stock || !f->disk || (keys && !f->is_decl && _strnicmp(f->request, "maps/modules/", 13) &&
                (!f->ptype || _stricmp(f->ptype, "handsSubweb")))) { ++next; continue; }
            /* Pin resolution can call back into the store. Keep that access
             * synchronous. A large single payload is processed on its own. */
            int alone = f->external || f->view_file || f->size >= MS_BATCH_BYTES;
            if (batch->count && (alone || total + f->size > MS_BATCH_BYTES)) break;
            ms_batch_file *job = &batch->items[batch->count++];
            memset(job, 0, sizeof *job);
            job->file = f;
            ++next;
            if (alone) break;
            total += f->size;
        }
        if (!batch->count) continue;
        ms_batch_run(batch, 0);
        int writes = 0, ok = 1;
        for (int i = 0; i < batch->count; ++i) {
            ms_batch_file *job = &batch->items[i];
            if (!ms_batch_transform(job, x, b, keys, catalogs, ns)) { ok = 0; break; }
            if (job->path) ++writes;
        }
        if (ok && writes) ms_batch_run(batch, writes);
        for (int i = 0; i < batch->count; ++i) {
            ms_batch_file *job = &batch->items[i];
            if (ok && job->path) {
                const unsigned char *data = job->text ? (unsigned char *)job->text : job->raw;
                if (job->written && ms_bind_rewritten(x, job->file, data, job->len, job->path, job->blob)) {
                    ++*changed;
                    if (keys) ms_boot_capture(x, job->file, data, job->len);
                } else {
                    b->prepared = NULL;
                    ms_log("bundle '%s': %s could not be written to the serving cache; it is served as written",
                           b->id, job->file->request);
                }
            }
            if (ok && keys && !job->path && !job->text)
                ms_boot_capture(x, job->file, job->raw, job->len);
            free(job->path);
            free(job->text);
            if (job->raw) HeapFree(GetProcessHeap(), 0, job->raw);
        }
        if (!ok) return 0;
    }
    batch->items = NULL;
    return 1;
}
