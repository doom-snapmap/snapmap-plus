/* Boot restores only local transforms. The manifest parser still admits every
 * input and checks its actual size and write time. Folder selection, pinned
 * views, SDK callbacks, captions and conflict resolution run afresh. Each
 * enabled salt has one replaceable snapshot, never one per build or map. */
#include "file_digest.h"

#ifndef SNAPMAP_PLUS_VERSION
#define SNAPMAP_PLUS_VERSION "dev"
#endif

#define MS_SNAPSHOT_MAX (128u << 20)

typedef struct ms_snapshot_header {
    uint64_t checksum;
    char inputs[65], generated[65];
    unsigned files, events, queries, metadata;
} ms_snapshot_header;

typedef struct ms_snapshot_row {
    uint64_t size, time;
    unsigned blob, bank, parent, source, staged;
} ms_snapshot_row;

/* Every reference is a checked offset, never an absolute path, file index
 * or pointer carried over from the previous process. */
typedef struct ms_snapshot {
    char *path, inputs[65], generated[65];
    unsigned authored;
    unsigned char *data;
    size_t length;
    ms_text out;
} ms_snapshot;

void ms_snapshot_free(ms_bundle *b)
{
    ms_snapshot *s = b->snapshot;
    if (!s) return;
    free(s->path);
    if (s->data) HeapFree(GetProcessHeap(), 0, s->data);
    free(s->out.p);
    free(s);
    b->snapshot = NULL;
}

static const char *ms_snap_string(const ms_snapshot *s, unsigned at)
{
    if (!at || at >= s->length || !memchr(s->data + at, 0, s->length - at)) return NULL;
    return (const char *)s->data + at;
}

static unsigned ms_snap_append(ms_text *out, const void *p, size_t n)
{
    if (!p || !n || out->oom) return 0;
    if (n > MS_SNAPSHOT_MAX - out->n) { out->oom = 1; return 0; }
    unsigned at = (unsigned)out->n;
    ms_text_put(out, p, n);
    return at;
}

static unsigned ms_snap_string_put(ms_text *out, const char *s)
{
    return s ? ms_snap_append(out, s, strlen(s) + 1) : 0;
}

static void ms_snap_key_text(sh_sha256 *key, const char *s)
{
    sh_sha256_update(key, s ? s : "", s ? strlen(s) + 1 : 1);
}

/* Keep the snapshot format byte-for-byte compatible. The manifest can
 * be tens of MiB, so stream the same fields through the file hasher. */
static int ms_snapshot_inputs(const ms_index *x, const ms_bundle *b, const char *manifest,
                              size_t length, char out[65])
{
    if (length > MAXDWORD) return 0;
    sh_file_digest key;
    sh_file_digest_init(&key, length);
    const char *fields[] = { "serving-1/" SNAPMAP_PLUS_VERSION, b->dir, b->name, b->extra };
    int ok = 1;
    for (int i = 0; ok && i < _countof(fields); ++i) {
        const char *v = fields[i] ? fields[i] : "";
        ok = sh_file_digest_update(&key, v, (DWORD)strlen(v) + 1);
    }
    if (ok) ok = sh_file_digest_update(&key, manifest, (DWORD)length);
    for (int i = 0; ok && i < b->file_count; ++i) {
        const ms_file *f = x->files + b->first_file + i;
        const char *path = f->disk ? f->disk : "";
        ok = sh_file_digest_update(&key, path, (DWORD)strlen(path) + 1) &&
             sh_file_digest_update(&key, &f->source_time, sizeof f->source_time);
    }
    if (ok) return sh_file_digest_final(&key, out);
    sh_file_digest_drop(&key);
    return 0;
}

void ms_snapshot_begin(ms_index *x, ms_bundle *b, const char *manifest, size_t length)
{
    if (!x->startup && !x->switching) {
        /* An ordinary rescan already holds this build's transforms in
         * memory. Consult disk only for a newly enabled or replaced build. */
        int found = 0;
        sh_modserve_read_begin();
        const ms_index *old = g_index;
        for (int i = 0; old && i < old->nbundles; ++i) {
            const ms_bundle *o = old->bundles + i;
            if (o->prepared && o->prepared->ready && ms_input_equal(b->dir, o->dir) &&
                ms_input_equal(b->hash, o->hash)) { found = 1; break; }
        }
        sh_modserve_read_end();
        if (found) return;
    }
    ms_snapshot *s = calloc(1, sizeof *s);
    if (!s) return;
    b->snapshot = s;
    s->path = sh_textf("%s\\served\\%s.idx", x->cache, b->id);
    if (!s->path || !ms_snapshot_inputs(x, b, manifest, length, s->inputs)) {
        ms_snapshot_free(b);
        return;
    }
    s->authored = (unsigned)b->file_count;
    /* Snapshots stay live only until the SDK callbacks and the caption
     * pass have both used the original texts. Bound the entire set. */
    s->data = ms_read_whole(s->path, MS_SNAPSHOT_MAX - x->snapshot_bytes, &s->length);
    if (!s->data) return;
    const ms_snapshot_header *h = (const ms_snapshot_header *)s->data;
    if (s->length < sizeof *h || memcmp(s->inputs, h->inputs, sizeof h->inputs) ||
        h->files < s->authored || h->files > (s->length - sizeof *h) / sizeof(ms_snapshot_row) ||
        h->checksum != sh_text_hash((const char *)s->data + sizeof h->checksum, s->length - sizeof h->checksum)) {
        HeapFree(GetProcessHeap(), 0, s->data);
        s->data = NULL;
    } else x->snapshot_bytes += s->length;
}

/* Retain only text used by editor discovery, never the whole snapshot.
 * Switches copy it into their own arena. Refresh always reads fresh inputs. */
const char *ms_keep_text(ms_index *x, const void *bytes, size_t len)
{
    if (!bytes || !len || len >= (4u << 20) - x->retained_text) return NULL;
    char *copy = ms_strndup(x, bytes, len);
    if (copy) x->retained_text += len + 1;
    return copy;
}

unsigned char *ms_text_copy(const void *bytes, size_t len)
{
    unsigned char *copy = HeapAlloc(GetProcessHeap(), 0, len + 1);
    if (copy) {
        memcpy(copy, bytes, len);
        copy[len] = 0;
    }
    return copy;
}

/* SDK callbacks and captions always receive original text. */
unsigned char *ms_source_raw(ms_index *x, ms_file *f, size_t *len)
{
    const ms_bundle *b = &x->bundles[f->bundle];
    const ms_snapshot *s = b->snapshot;
    unsigned i = (unsigned)(f - x->files - b->first_file);
    unsigned char *raw = NULL;
    if (f->author_text) {
        *len = (size_t)f->size;
        return ms_text_copy(f->author_text, *len);
    }
    if (s && s->data && i < s->authored) {
        const ms_snapshot_row *rows = (const ms_snapshot_row *)(s->data + sizeof(ms_snapshot_header));
        unsigned at = rows[i].source;
        if (at && at < s->length && f->size <= s->length - at) {
            *len = (size_t)f->size;
            raw = ms_text_copy(s->data + at, *len);
        }
    }
    if (!raw) raw = ms_file_raw(f, len);
    if (raw && *len == f->size && i < (unsigned)b->authored_files && !f->stock && !b->place && !b->workshop)
        f->author_text = ms_keep_text(x, raw, *len);
    return raw;
}

static ms_snapshot_row *ms_snap_rows(ms_text *out)
{
    return (ms_snapshot_row *)(out->p + sizeof(ms_snapshot_header));
}

/* Capture in the existing ordered read pass, without any extra opens. */
static void ms_snapshot_source(ms_index *x, ms_bundle *b, const ms_file *f, const unsigned char *bytes, size_t len)
{
    ms_snapshot *s = b->snapshot;
    unsigned i = (unsigned)(f - x->files - b->first_file);
    if (!s->out.p || i >= s->authored || len >= SH_MODSERVE_CACHE_FILE ||
        len > MS_SNAPSHOT_MAX - x->snapshot_bytes) return;
    unsigned at = ms_snap_append(&s->out, bytes, len);
    if (at) x->snapshot_bytes += len;
    ms_snap_rows(&s->out)[i].source = at;
}

/* Validate the full table before binding any output. Bank names have only
 * a digest suffix in the snapshot. Directory and stem come from this build. */
static int ms_snap_decode(ms_index *x, ms_bundle *b, ms_bundle *old, ms_index *scratch)
{
    ms_snapshot *s = b->snapshot;
    const ms_snapshot_header *h = (const ms_snapshot_header *)s->data;
    if (!h || h->files != (unsigned)b->file_count || memcmp(s->generated, h->generated, sizeof h->generated))
        return 0;
    const ms_snapshot_row *rows = (const ms_snapshot_row *)(h + 1);
    size_t pos = sizeof *h + sizeof *rows * h->files;
    if (h->metadata < pos || h->metadata > s->length || h->metadata % sizeof(uint32_t)) return 0;
    pos = h->metadata;
    if (h->events > (s->length - pos) / sizeof(uint32_t)) return 0;
    old->nbank_events = (int)h->events;
    old->bank_events = (const uint32_t *)(s->data + pos);
    pos += h->events * sizeof(uint32_t);
    ms_prepared_bundle *p = old->prepared = ms_alloc(scratch, sizeof *p);
    if (!p) return 0;
    memset(p, 0, sizeof *p);
    for (unsigned i = 0; i < h->queries; ++i) {
        const char *q = ms_snap_string(s, (unsigned)pos);
        if (!q || (*q != '0' && *q != '1') || sh_mb_stock_use_component_absent(q + 1) != *q - '0' ||
            !ms_remember_component(scratch, p, q + 1, *q - '0')) return 0;
        pos += strlen(q) + 1;
    }
    p->files = ms_alloc(scratch, sizeof *p->files * h->files);
    if (!p->files) return 0;
    memset(p->files, 0, sizeof *p->files * h->files);
    for (unsigned i = 0; i < h->files; ++i) {
        const ms_file *f = x->files + b->first_file + i;
        const ms_snapshot_row *r = rows + i;
        ms_prepared_file *out = p->files + i;
        if (r->parent && !(out->parent = ms_snap_string(s, r->parent))) return 0;
        if (r->bank && !r->blob) return 0;
        if (r->blob) {
            const char *blob = ms_snap_string(s, r->blob);
            char stem[SH_MB_BANK_STEM_MAX + 20];
            if (f->stock || !blob || strlen(blob) != SH_MB_HASH_HEX ||
                strspn(blob, "0123456789abcdef") != SH_MB_HASH_HEX) return 0;
            if (r->bank) {
                const char *suffix = ms_snap_string(s, r->bank);
                if (!suffix || strlen(suffix) != 16 || strspn(suffix, "0123456789abcdef") != 16 ||
                    !sh_mb_bank_stem(f->request, stem, SH_MB_BANK_STEM_MAX + 1)) return 0;
                strcat_s(stem, sizeof stem, ".");
                strcat_s(stem, sizeof stem, suffix);
                char *request = sh_textf("sound/soundbanks/pc/%s.bnk", stem);
                out->out_request = request ? ms_strdup(scratch, request) : NULL;
                free(request);
                if (!out->out_request) return 0;
            }
            char *path = ms_blob_path(x, f, r->bank ? stem : NULL, blob);
            out->out_disk = path ? ms_strdup(scratch, path) : NULL;
            free(path);
            out->out_blob = blob;
            out->out_size = r->size;
            out->out_time = r->time;
            if (!out->out_disk || !r->time) return 0;
        }
        if (r->staged && (r->staged >= s->length || r->size > s->length - r->staged ||
                          (!r->blob && r->size != f->size))) return 0;
    }
    return ms_outputs_current(p->files, b->file_count);
}

static int ms_snapshot_restore(ms_index *x, ms_bundle *b, ms_caption_catalog *catalogs)
{
    ms_snapshot *s = b->snapshot;
    sh_sha256 key;
    sh_sha256_init(&key);
    ms_snap_key_text(&key, b->extra);
    for (int i = (int)s->authored; i < b->file_count; ++i) {
        const ms_file *f = &x->files[b->first_file + i];
        ms_snap_key_text(&key, f->request);
        ms_snap_key_text(&key, f->blob);
        for (int k = 0; k < f->need_count; ++k) {
            const ms_need *n = &x->needs[f->need_first + k];
            ms_snap_key_text(&key, n->type);
            ms_snap_key_text(&key, n->name);
        }
    }
    sh_sha256_hex(&key, s->generated, 64);
    ms_bundle old = {0};
    ms_index *scratch = s->data ? calloc(1, sizeof *scratch) : NULL;
    int valid = scratch && ms_snap_decode(x, b, &old, scratch);
    int ok = !valid || ms_reuse_bundle(x, b, &old, catalogs);
    ms_index_free(scratch);
    if (valid && ok) {
        const ms_snapshot_row *rows = (const ms_snapshot_row *)(s->data + sizeof(ms_snapshot_header));
        for (int i = 0; i < b->file_count; ++i) {
            if (rows[i].staged)
                ms_boot_capture(x, x->files + b->first_file + i, s->data + rows[i].staged, (size_t)rows[i].size);
        }
    }
    if (s->data) {
        x->snapshot_bytes -= s->length;
        HeapFree(GetProcessHeap(), 0, s->data);
    }
    s->data = NULL;
    if (valid) return ok;
    size_t n = sizeof(ms_snapshot_header) + sizeof(ms_snapshot_row) * b->file_count;
    if (n < MS_SNAPSHOT_MAX && (s->out.p = calloc(n + 1, 1)) != NULL) {
        s->out.n = n;
        s->out.cap = n + 1;
    }
    return 1;
}

static int ms_snapshot_save(ms_index *x, ms_bundle *b)
{
    ms_snapshot *s = b->snapshot;
    ms_text *out = &s->out;
    if (!out->p || !b->prepared || !b->prepared->ready || !b->admitted) return 0;
    ms_snapshot_header h = {0};
    memcpy(h.inputs, s->inputs, sizeof h.inputs);
    memcpy(h.generated, s->generated, sizeof h.generated);
    h.files = b->file_count;
    h.events = b->nbank_events;
    ms_snap_append(out, "\0\0\0", (4 - out->n % 4) % 4);   /* align the event ID array */
    h.metadata = (unsigned)out->n;
    ms_snap_append(out, b->bank_events, sizeof(uint32_t) * h.events);
    for (const ms_component_query *q = b->prepared->components; q; q = q->next) {
        ms_snap_append(out, q->absent ? "1" : "0", 1);
        ms_snap_string_put(out, q->bare);
        ++h.queries;
    }
    for (int i = 0; i < b->file_count; ++i) {
        const ms_file *f = x->files + b->first_file + i;
        const ms_prepared_file *p = &b->prepared->files[i];
        ms_snapshot_row row = ms_snap_rows(out)[i];
        row.size = f->size;
        row.time = p->out_time;
        row.blob = ms_snap_string_put(out, p->out_blob);
        row.parent = ms_snap_string_put(out, p->parent);
        if (p->out_request) {
            char stem[SH_MB_BANK_STEM_MAX + 20];
            if (!sh_mb_bank_stem(p->out_request, stem, sizeof stem) || strlen(stem) < 17) return 0;
            row.bank = ms_snap_string_put(out, stem + strlen(stem) - 16);
        }
        if (x->boot) {
            const ms_boot_file *slot = x->boot + b->first_file + i;
            if (slot->bytes && slot->disk == f->disk)
                row.staged = !p->out_blob && row.source ? row.source : ms_snap_append(out, slot->bytes, (size_t)f->size);
        }
        ms_snap_rows(out)[i] = row;
    }
    if (out->oom) return 0;
    memcpy(out->p, &h, sizeof h);
    h.checksum = sh_text_hash(out->p + sizeof h.checksum, out->n - sizeof h.checksum);
    memcpy(out->p, &h.checksum, sizeof h.checksum);
    return ms_write_served(s->path, (const unsigned char *)out->p, out->n);
}

static void ms_snapshot_finish(ms_index *x, int ok)
{
    int loaded = 0, saved = 0;
    for (int i = 0; i < x->nbundles; ++i) {
        ms_bundle *b = &x->bundles[i];
        if (!b->snapshot) continue;
        if (b->prepared && b->prepared->reused) ++loaded;
        else if (ok) saved += ms_snapshot_save(x, b);
        ms_snapshot_free(b);
    }
    if (loaded || saved) ms_log("serving snapshots: %d restored, %d saved", loaded, saved);
}

static int ms_keep_tok_push(char (**arr)[17], size_t *n, size_t *cap, const char *tok16)
{
    if (*n == *cap) {
        size_t next = *cap ? *cap * 2 : 64;
        char (*grown)[17] = realloc(*arr, next * sizeof *grown);
        if (!grown) return 0;
        *arr = grown;
        *cap = next;
    }
    memcpy((*arr)[*n], tok16, 16);
    (*arr)[*n][16] = '\0';
    (*n)++;
    return 1;
}

static int ms_keep_tok_order(const void *a, const void *b)
{
    return _stricmp((const char *)a, (const char *)b);
}

/* Prunes orphan <salt>.idx snapshots whose mod folder was uninstalled and
 * collects the served file/bank digests still referenced by valid snapshots
 * of installed-but-disabled (or boot-pending) mod folders. */
static int ms_prune_served_snapshots(const ms_index *x, char (**keep_files)[17], size_t *nkeep_files,
                                     char (**keep_banks)[17], size_t *nkeep_banks, int *abort_prune)
{
    char *dir = sh_textf("%s\\served", x->cache), *pattern = dir ? sh_textf("%s\\*.idx", dir) : NULL;
    wchar_t *wide = pattern ? sh_mb_wpath(pattern) : NULL;
    WIN32_FIND_DATAW fd;
    HANDLE h = wide ? FindFirstFileW(wide, &fd) : INVALID_HANDLE_VALUE;
    size_t cfiles = 0, cbanks = 0;
    int removed = 0;
    *keep_files = NULL; *nkeep_files = 0;
    *keep_banks = NULL; *nkeep_banks = 0;
    *abort_prune = 0;
    free(pattern);
    free(wide);
    while (h != INVALID_HANDLE_VALUE) {
        char *name = fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ? NULL : sh_mb_utf8(fd.cFileName);
        size_t nl = name ? strlen(name) : 0;
        if (name && nl > 4 && !_stricmp(name + nl - 4, ".idx")) {
            char *stem = sh_textn(name, nl - 4);
            char *path = stem ? sh_textf("%s\\%s", dir, name) : NULL;
            if (stem && path) {
                int active = 0, held = 0;
                ms_lower(stem);
                for (int i = 0; i < x->nbundles; ++i)
                    if (x->bundles[i].id && !strcmp(x->bundles[i].id, stem)) { active = 1; break; }
                for (int i = 0; !active && i < x->nheld_salts; ++i)
                    if (!strcmp(x->held_salts[i], stem)) { held = 1; break; }
                if (!active && held) {
                    size_t len = 0;
                    unsigned char *data = ms_read_whole(path, MS_SNAPSHOT_MAX, &len);
                    if (data) {
                        const ms_snapshot_header *hdr = (const ms_snapshot_header *)data;
                        if (len >= sizeof *hdr &&
                            hdr->files <= (len - sizeof *hdr) / sizeof(ms_snapshot_row) &&
                            hdr->checksum == sh_text_hash((const char *)data + sizeof hdr->checksum,
                                                          len - sizeof hdr->checksum)) {
                            const ms_snapshot_row *rows = (const ms_snapshot_row *)(hdr + 1);
                            ms_snapshot snap = {0};
                            snap.data = data;
                            snap.length = len;
                            for (unsigned r = 0; r < hdr->files && !*abort_prune; ++r) {
                                if (!rows[r].blob) continue;
                                const char *blob = ms_snap_string(&snap, rows[r].blob);
                                if (!blob || strlen(blob) != SH_MB_HASH_HEX) continue;
                                if (rows[r].bank) {
                                    const char *suf = ms_snap_string(&snap, rows[r].bank);
                                    if (suf && strlen(suf) == 16 &&
                                        !ms_keep_tok_push(keep_banks, nkeep_banks, &cbanks, suf))
                                        *abort_prune = 1;
                                } else if (!ms_keep_tok_push(keep_files, nkeep_files, &cfiles, blob)) {
                                    *abort_prune = 1;
                                }
                            }
                        }
                        HeapFree(GetProcessHeap(), 0, data);
                    }
                } else if (!active && !held && !x->held_unknown && sh_salt_valid(stem, strlen(stem))) {
                    wchar_t *wpath = sh_mb_wpath(path);
                    if (wpath) {
                        if (DeleteFileW(wpath)) removed++;
                        free(wpath);
                    }
                }
            }
            free(path);
            free(stem);
        }
        free(name);
        if (!FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
    }
    free(dir);
    if (*nkeep_files > 1) qsort(*keep_files, *nkeep_files, sizeof **keep_files, ms_keep_tok_order);
    if (*nkeep_banks > 1) qsort(*keep_banks, *nkeep_banks, sizeof **keep_banks, ms_keep_tok_order);
    return removed;
}
