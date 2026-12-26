/* modbundle_cache.c -- file cache, canonical manifest emit/load, mod.json splicing and string salting. */
#include "modbundle_internal.h"
#include "sdk_module_compiler.h"

/* ------------------------------------------------------ the file cache ---- */

/* A build reads every file of the folder to hash it and to find what it names. The file cache keeps what one build
 * learned of each file, keyed by the file's path, size and write time, so the next build of the folder reads only
 * the files that changed. It is <folder>\.build\files.cache, written beside the build by sh_mb_write, and is only
 * ever a saving: a missing, damaged or stale cache means the files are read.
 *
 * A line per record, fields separated by tabs ('\\', tab and line end escaped):
 *   snapmap-plus files 1 <SH_MB_RULES> <salt> <SHA-256 of own string keys> <SHA-256 of rows>
 *   P <manifest size> <manifest write time> <built> <build hash or ->
 *                        what the next build takes from the build manifest beside it (when the folder was first
 *                        built, the last build's hash), good while that file has this size and write time
 *   F <path> <size> <write time> <sha256> <kind> <spelled or -> <first bytes, hex>
 *   N <type> <name>      a need the file's bytes name, in the order the build keeps them
 *   E <event>            a DOOM sound event its text names
 *   T <note>  W <warning>   the build's report lines its text gave
 *   K <skeleton>         a mesh: the skeleton its first bytes name ("" when none)
 * Kinds: b a binary (hashed; its N lines, when it is a model, are the materials it names), k a sound bank whose
 * header was checked, d a decl or module whose N, E, T and W lines are everything reading it gives. A decl of a
 * kind the SDK's compilers read (a material, an effect, an entityDef...) is never kind d: compiling it registers
 * what the product derives from it in this process, so it is read by every build.
 *
 * Kinds whose bytes are pixels or samples spell no name (SH_MB_PIXEL): they are hashed and never scanned. */

void mb_fact_free(mb_fact *x)
{
    size_t i;
    free(x->path);
    for (i = 0; i < x->need_count; i++) { free(x->needs[i].type); free(x->needs[i].name); }
    free(x->needs);
    for (i = 0; i < x->event_count; i++) free(x->events[i]);
    for (i = 0; i < x->note_count; i++) free(x->notes[i]);
    for (i = 0; i < x->warn_count; i++) free(x->warns[i]);
    free(x->events);
    free(x->notes);
    free(x->warns);
    free(x->skeleton);
    memset(x, 0, sizeof *x);
}

void mb_cache_free(struct mb_cache *c)
{
    size_t i;
    if (!c) return;
    for (i = 0; i < c->n; i++) mb_fact_free(&c->v[i]);
    free(c->v);
    for (i = 0; i < c->ntimes; i++) free(c->times[i].path);
    free(c->times);
    free(c->of);
    free(c->hit);
    free(c->root);
    free(c);
}

/* A file whose bytes are pixels or audio samples: no name of a mod is spelled in it. */
int sh_mb_pixel_kind(const char *request)
{
    return request && (mb_ends(request, ".bimage") || mb_ends(request, ".pages") || mb_ends(request, ".mega2") ||
                       mb_ends(request, ".wav"));
}

/* A decl the SDK's compilers or the look compiler are given (mb_check_files): never answered from the cache. */
int mb_compiled_type(const char *ptype)
{
    return !_stricmp(ptype, "material") || !_stricmp(ptype, "material2") || !_stricmp(ptype, "fx") ||
           !_stricmp(ptype, "env") || !_stricmp(ptype, "gorewounds") || !_stricmp(ptype, "entitydef") ||
           !_stricmp(ptype, "weapon") || !_stricmp(ptype, "statuseffect") || !_stricmp(ptype, "perks") ||
           !_stricmp(ptype, "perk") || !_stricmp(ptype, "jumpboots") || !_stricmp(ptype, "lootdrop") ||
           !_stricmp(ptype, "throwable") || !_stricmp(ptype, "sound");
}

int mb_time_cmp(const void *a, const void *b) { return strcmp(((const mb_time *)a)->path, ((const mb_time *)b)->path); }
static int mb_fact_cmp(const void *a, const void *b) { return strcmp(((const mb_fact *)a)->path, ((const mb_fact *)b)->path); }

/* The write time the tree hash saw for `path` at `size`; 0 when the folder has no such file of that size. */
int mb_cache_time(const mb_cache *c, const char *path, unsigned long long size, unsigned long long *mtime)
{
    mb_time key;
    const mb_time *t;
    if (!c || !c->ntimes) return 0;
    key.path = (char *)path;
    t = (const mb_time *)bsearch(&key, c->times, c->ntimes, sizeof *c->times, mb_time_cmp);
    if (!t || t->size != size) return 0;
    *mtime = t->mtime;
    return 1;
}

mb_fact *mb_cache_find(mb_cache *c, const char *path, unsigned long long size, unsigned long long mtime)
{
    mb_fact key, *x;
    if (!c || !c->sorted) return NULL;
    key.path = (char *)path;
    x = (mb_fact *)bsearch(&key, c->v, c->sorted, sizeof *c->v, mb_fact_cmp);
    return x && x->size == size && x->mtime == mtime && !x->live ? x : NULL;
}

/* A new fact for `path` (the cache owns it); NULL when out of memory. Earlier pointers into the cache stay valid:
 * the array only grows in place while a build runs because it is reserved for every file at once (mb_cache_reserve). */
mb_fact *mb_cache_new(mb_cache *c, const char *path, unsigned long long size, unsigned long long mtime)
{
    mb_fact *x;
    if (!c || c->n == c->cap) return NULL;
    x = &c->v[c->n];
    memset(x, 0, sizeof *x);
    if (!(x->path = mb_strdup(path))) return NULL;
    x->size = size;
    x->mtime = mtime;
    x->live = 1;
    c->n++;
    c->dirty = 1;
    return x;
}

int mb_cache_reserve(mb_cache *c, size_t files)
{
    mb_fact *g;
    if (c->cap >= c->n + files) return 1;
    if (!(g = (mb_fact *)realloc(c->v, (c->n + files) * sizeof *g))) return 0;
    c->v = g;
    c->cap = c->n + files;
    return 1;
}

static void mb_cache_field(mb_buf *o, const char *s)
{
    for (; s && *s; s++) {
        if (*s == '\\') mb_put(o, "\\\\", 2);
        else if (*s == '\t') mb_put(o, "\\t", 2);
        else if (*s == '\n') mb_put(o, "\\n", 2);
        else if (*s == '\r') mb_put(o, "\\r", 2);
        else mb_put(o, s, 1);
    }
}

/* Undo mb_cache_field in place; the field ends at the first tab or at the line's end. Returns what follows. */
static char *mb_cache_take(char *p, char **field)
{
    char *w = p;
    *field = p;
    while (*p && *p != '\t') {
        if (*p == '\\' && p[1]) {
            p++;
            *w++ = *p == 't' ? '\t' : *p == 'n' ? '\n' : *p == 'r' ? '\r' : *p;
            p++;
        } else *w++ = *p++;
    }
    if (*p == '\t') p++;
    *w = 0;
    return p;
}

int mb_cache_push(char ***list, size_t *n, const char *text)
{
    char **g = (char **)realloc(*list, (*n + 1) * sizeof *g);
    if (!g) return 0;
    *list = g;
    if (!(g[*n] = mb_strdup(text))) return 0;
    (*n)++;
    return 1;
}

static wchar_t *mb_cache_path(const wchar_t *root, int create)
{
    wchar_t *manifest = mb_manifest_path(root, create), *leaf, *path;
    if (!manifest) return NULL;
    leaf = wcsrchr(manifest, L'\\');
    *leaf = 0;
    path = sh_wtextf(L"%s\\files.cache", manifest);
    free(manifest);
    return path;
}

/* The size and write time of the folder's build manifest; 0 when there is none. */
static int mb_manifest_stat(const wchar_t *root, unsigned long long *size, unsigned long long *mtime)
{
    wchar_t *path = mb_manifest_path(root, 0);
    WIN32_FILE_ATTRIBUTE_DATA a;
    int ok = path && GetFileAttributesExW(path, GetFileExInfoStandard, &a) && !(a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    free(path);
    if (!ok) return 0;
    *size = ((unsigned long long)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    *mtime = ((unsigned long long)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
    return 1;
}

/* What a build of the folder takes from the build manifest beside it, from the cache's P line: 1 with *built and
 * `hash` ("" for none) when the cache was written for this salt and rules beside the manifest as it stands. The
 * manifest is then not read. */
int mb_cache_previous(const wchar_t *root, const char *salt, long long *built, char hash[SH_MB_HASH_HEX + 1])
{
    wchar_t *path = mb_cache_path(root, 0);
    char head[512], want[64], *p, *stop;
    unsigned long long size = 0, mtime = 0, was_size, was_mtime;
    DWORD got = 0;
    HANDLE h;
    int ok = 0;
    *built = 0;
    hash[0] = 0;
    if (!path) return 0;
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(path);
    if (h == INVALID_HANDLE_VALUE) return 0;
    if (!ReadFile(h, head, sizeof head - 1, &got, NULL)) got = 0;
    CloseHandle(h);
    head[got] = 0;
    _snprintf_s(want, sizeof want, _TRUNCATE, "snapmap-plus files 1\t%d\t%s\t", SH_MB_RULES, salt);
    if (strncmp(head, want, strlen(want)) || !(p = strchr(head, '\n')) || p[1] != 'P' || p[2] != '\t') return 0;
    p += 3;
    if (!(stop = strchr(p, '\n'))) return 0;
    *stop = 0;
    was_size = _strtoui64(p, &p, 10);
    if (*p++ != '\t') return 0;
    was_mtime = _strtoui64(p, &p, 10);
    if (*p++ != '\t') return 0;
    *built = _strtoi64(p, &p, 10);
    if (*p++ != '\t' || *built < 0) return 0;
    if (strcmp(p, "-")) {
        if (strlen(p) != SH_MB_HASH_HEX || strspn(p, "0123456789abcdef") != SH_MB_HASH_HEX) return 0;
        memcpy(hash, p, SH_MB_HASH_HEX + 1);
    }
    ok = mb_manifest_stat(root, &size, &mtime) && size == was_size && mtime == was_mtime;
    if (!ok) { *built = 0; hash[0] = 0; }
    return ok;
}

static void mb_keys_hash(const sh_mb_bundle *b, char out[SH_MB_HASH_HEX + 1])
{
    sh_sha256 s;
    size_t i;
    sh_sha256_init(&s);
    for (i = 0; i < b->own_key_count; i++) {
        sh_sha256_update(&s, b->own_keys[i], strlen(b->own_keys[i]));
        sh_sha256_update(&s, "\n", 1);
    }
    sh_sha256_hex(&s, out, SH_MB_HASH_HEX);
}

/* Read the folder's cache into `c`. A cache of other rules or another salt is not read; one made under other
 * string keys keeps what it knows of binaries and banks. */
void mb_cache_load(mb_cache *c, const sh_mb_bundle *b, const wchar_t *root)
{
    wchar_t *path = mb_cache_path(root, 0);
    size_t len = 0;
    char *text = path ? (char *)mb_read_wfile(path, MB_ANY_SIZE, &len) : NULL, *p, *line, *field, want[64];
    mb_fact *cur = NULL;
    size_t lines = 0, i;
    int same_keys = 0, ok = 1;
    free(path);
    mb_keys_hash(b, c->keys);
    c->root = _wcsdup(root);
    if (!text) return;
    p = text;
    line = p;
    if ((p = strchr(p, '\n')) != NULL) *p++ = 0;
    _snprintf_s(want, sizeof want, _TRUNCATE, "snapmap-plus files 1\t%d\t%s\t", SH_MB_RULES, b->id);
    if (!p || strncmp(line, want, strlen(want)) || text[len - 1] != '\n') { free(text); return; }
    /* A cleanly truncated last dependency line used to look like a complete
     * file. Cover all the facts together, including empty edge lists. */
    char *checksum = strchr(line + strlen(want), '\t');
    if (checksum) {
        char actual[SH_MB_HASH_HEX + 1];
        *checksum++ = 0;
        sh_mb_sha256_hex(p, len - (size_t)(p - text), actual);
        if (strcmp(checksum, actual)) { free(text); return; }
    } else c->dirty = 1; /* upgrade existing files.cache on the next write */
    for (char *q = p; *q; q++) if (*q == '\n' && q[1] == 'F') lines++;
    if (!mb_cache_reserve(c, lines + 1)) { free(text); return; }
    same_keys = !strcmp(line + strlen(want), c->keys);
    if (p[0] == 'P' && p[1] == '\t') {
        /* read by mb_cache_previous; kept to tell whether the saved one still says the same */
        char *stop = strchr(p, '\n');
        size_t n = stop ? (size_t)(stop - p) : strlen(p);
        if (n < sizeof c->prev) { memcpy(c->prev, p, n); c->prev[n] = 0; }
        p = stop ? stop + 1 : p + n;
    }
    while (ok && p && *p) {
        char *next = strchr(p, '\n'), tag = p[0];
        if (next) *next++ = 0;
        if (!tag || p[1] != '\t') { ok = 0; break; }
        p += 2;
        if (tag == 'F') {
            char *size, *mtime, *sha, *kind, *spell, *head;
            size_t hl, k;
            cur = &c->v[c->n];
            memset(cur, 0, sizeof *cur);
            p = mb_cache_take(p, &field);
            p = mb_cache_take(p, &size);
            p = mb_cache_take(p, &mtime);
            p = mb_cache_take(p, &sha);
            p = mb_cache_take(p, &kind);
            p = mb_cache_take(p, &spell);
            p = mb_cache_take(p, &head);
            hl = strlen(head);
            if (!field[0] || strlen(sha) != SH_MB_HASH_HEX || strspn(sha, "0123456789abcdef") != SH_MB_HASH_HEX ||
                !strchr("bkd", kind[0]) || kind[0] == 0 || strlen(spell) > SH_MB_ID_MAX || (hl & 1) ||
                hl > 2 * SH_MB_STOCK_HEAD || strspn(head, "0123456789abcdef") != hl || !(cur->path = mb_strdup(field))) {
                ok = 0;
                break;
            }
            cur->size = _strtoui64(size, NULL, 10);
            cur->mtime = _strtoui64(mtime, NULL, 10);
            memcpy(cur->sha, sha, SH_MB_HASH_HEX + 1);
            cur->kind = kind[0];
            cur->needs_known = kind[1] == '+';
            if (strcmp(spell, "-")) strcpy_s(cur->spell, sizeof cur->spell, spell);
            for (k = 0; k < hl / 2; k++) {
                int hi = head[2 * k], lo = head[2 * k + 1];
                cur->head[k] = (unsigned char)((hi <= '9' ? hi - '0' : hi - 'a' + 10) * 16 +
                                               (lo <= '9' ? lo - '0' : lo - 'a' + 10));
            }
            cur->head_len = (unsigned)(hl / 2);
            c->n++;
        } else if (!cur) {
            ok = 0;
        } else if (tag == 'N') {
            char *type, *name;
            sh_mb_need *g = (sh_mb_need *)realloc(cur->needs, (cur->need_count + 1) * sizeof *g);
            p = mb_cache_take(p, &type);
            p = mb_cache_take(p, &name);
            if (!g) { ok = 0; break; }
            cur->needs = g;
            g[cur->need_count].type = mb_strdup(type);
            g[cur->need_count].name = mb_strdup(name);
            if (!g[cur->need_count].type || !g[cur->need_count].name) { free(g[cur->need_count].type); free(g[cur->need_count].name); ok = 0; break; }
            cur->need_count++;
        } else if (tag == 'E' || tag == 'T' || tag == 'W') {
            p = mb_cache_take(p, &field);
            ok = tag == 'E' ? mb_cache_push(&cur->events, &cur->event_count, field)
               : tag == 'T' ? mb_cache_push(&cur->notes, &cur->note_count, field)
                            : mb_cache_push(&cur->warns, &cur->warn_count, field);
        } else if (tag == 'K') {
            p = mb_cache_take(p, &field);
            free(cur->skeleton);
            ok = (cur->skeleton = mb_strdup(field)) != NULL;
        } else ok = 0;
        p = next;
    }
    free(text);
    if (!ok) {
        /* a damaged cache is no cache */
        for (i = 0; i < c->n; i++) mb_fact_free(&c->v[i]);
        c->n = 0;
        c->dirty = 1;
        return;
    }
    if (!same_keys) {
        /* the mod's string keys decide how a decl's text is read */
        size_t kept = 0;
        for (i = 0; i < c->n; i++) {
            if (c->v[i].kind == 'd') { mb_fact_free(&c->v[i]); continue; }
            if (kept != i) c->v[kept] = c->v[i];
            kept++;
        }
        if (kept != c->n) c->dirty = 1;
        c->n = kept;
    }
    qsort(c->v, c->n, sizeof *c->v, mb_fact_cmp);
    c->sorted = c->n;
}

/* Save the facts this build matched or made (a file that left the folder leaves the cache). Nothing is written
 * when the cache on disk already says the same. */
void mb_cache_save(const sh_mb_bundle *b, const wchar_t *root)
{
    mb_cache *c = (mb_cache *)b->file_cache;
    mb_buf o = {0};
    wchar_t *path;
    char num[96], prev[160] = "";
    unsigned long long msize = 0, mmtime = 0;
    size_t i, k;
    if (!c) return;
    /* what the next build takes from the manifest this build just wrote (a composition's unit list is read from
     * the manifest itself) */
    if (!b->units_of_count && mb_manifest_stat(root, &msize, &mmtime))
        _snprintf_s(prev, sizeof prev, _TRUNCATE, "P\t%llu\t%llu\t%lld\t%s", msize, mmtime, b->built > 0 ? b->built : 0,
                    !b->errors && b->canonical && b->hash[0] ? b->hash : "-");
    if (strcmp(prev, c->prev)) c->dirty = 1;
    for (i = 0; !c->dirty && i < c->sorted; i++) if (!c->v[i].live) c->dirty = 1;
    if (!c->dirty) return;
    _snprintf_s(num, sizeof num, _TRUNCATE, "snapmap-plus files 1\t%d\t%s\t", SH_MB_RULES, b->id);
    mb_puts(&o, num);
    mb_puts(&o, c->keys);
    mb_put(&o, "\t", 1);
    size_t checksum = o.n;
    mb_put(&o, c->keys, SH_MB_HASH_HEX);
    mb_put(&o, "\n", 1);
    if (prev[0]) { mb_puts(&o, prev); mb_put(&o, "\n", 1); }
    for (i = 0; i < c->n; i++) {
        const mb_fact *x = &c->v[i];
        static const char hex[] = "0123456789abcdef";
        if (!x->live || !x->path) continue;
        mb_puts(&o, "F\t");
        mb_cache_field(&o, x->path);
        _snprintf_s(num, sizeof num, _TRUNCATE, "\t%llu\t%llu\t", x->size, x->mtime);
        mb_puts(&o, num);
        mb_puts(&o, x->sha);
        num[0] = '\t'; num[1] = x->kind; num[2] = x->needs_known ? '+' : 0; num[3] = 0;
        mb_puts(&o, num);
        mb_put(&o, "\t", 1);
        mb_puts(&o, x->spell[0] ? x->spell : "-");
        mb_put(&o, "\t", 1);
        for (k = 0; k < x->head_len; k++) { num[0] = hex[x->head[k] >> 4]; num[1] = hex[x->head[k] & 15]; mb_put(&o, num, 2); }
        mb_put(&o, "\n", 1);
        for (k = 0; k < x->need_count; k++) {
            mb_puts(&o, "N\t");
            mb_cache_field(&o, x->needs[k].type);
            mb_put(&o, "\t", 1);
            mb_cache_field(&o, x->needs[k].name);
            mb_put(&o, "\n", 1);
        }
        for (k = 0; k < x->event_count; k++) { mb_puts(&o, "E\t"); mb_cache_field(&o, x->events[k]); mb_put(&o, "\n", 1); }
        for (k = 0; k < x->note_count; k++) { mb_puts(&o, "T\t"); mb_cache_field(&o, x->notes[k]); mb_put(&o, "\n", 1); }
        for (k = 0; k < x->warn_count; k++) { mb_puts(&o, "W\t"); mb_cache_field(&o, x->warns[k]); mb_put(&o, "\n", 1); }
        if (x->skeleton) { mb_puts(&o, "K\t"); mb_cache_field(&o, x->skeleton); mb_put(&o, "\n", 1); }
    }
    if (!o.oom && (path = mb_cache_path(root, 1)) != NULL) {
        char hash[SH_MB_HASH_HEX + 1];
        size_t rows = checksum + SH_MB_HASH_HEX + 1;
        sh_mb_sha256_hex(o.p + rows, o.n - rows, hash);
        memcpy(o.p + checksum, hash, SH_MB_HASH_HEX);
        if (mb_write_wfile(path, o.p, o.n)) { c->dirty = 0; strcpy_s(c->prev, sizeof c->prev, prev); }
        free(path);
    }
    free(o.p);
}

void sh_mb_cache_stats(const sh_mb_bundle *b, unsigned *hits, unsigned *misses)
{
    const mb_cache *c = b ? (const mb_cache *)b->file_cache : NULL;
    if (hits) *hits = c ? c->hits : 0;
    if (misses) *misses = c ? c->misses : 0;
}

void sh_mb_load_file_times(sh_mb_bundle *b, const char *folder)
{
    wchar_t *root;
    if (!b || b->file_cache || !folder || !(root = sh_mb_wpath(folder))) return;
    b->file_cache = calloc(1, sizeof(mb_cache));
    if (b->file_cache) mb_cache_load((mb_cache *)b->file_cache, b, root);
    free(root);
}

const unsigned char *sh_mb_cached_prefix(const sh_mb_bundle *b, const char *rel, const wchar_t *path, size_t *len)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    *len = 0;
    if (!b->file_cache || !GetFileAttributesExW(path, GetFileExInfoStandard, &a)) return NULL;
    const mb_fact *x = mb_cache_find(b->file_cache, rel,
        ((unsigned long long)a.nFileSizeHigh << 32) | a.nFileSizeLow,
        ((unsigned long long)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime);
    if (!x) return NULL;
    *len = x->head_len;
    return x->head;
}

int sh_mb_cache_time(const sh_mb_bundle *b, size_t file, unsigned long long *size, unsigned long long *mtime)
{
    const mb_cache *c = b ? (const mb_cache *)b->file_cache : NULL;
    const sh_mb_file *f;
    if (!c || file >= b->file_count || !size || !mtime) return 0;
    f = &b->files[file];
    if (f->absent || !f->path) return 0;
    if (!mb_cache_time(c, f->path, f->size, mtime)) {
        mb_fact key = {0};
        const mb_fact *fact;
        key.path = f->path;
        if (!c->sorted || !(fact = bsearch(&key, c->v, c->sorted, sizeof *c->v, mb_fact_cmp)) ||
            fact->size != f->size || strcmp(fact->sha, f->blob)) return 0;
        *mtime = fact->mtime;
    }
    *size = f->size;
    return 1;
}

static wchar_t *mb_build_leaf(const char *folder, const char *leaf)
{
    wchar_t *root = folder && leaf ? sh_mb_wpath(folder) : NULL, *manifest, *slash, *path = NULL;
    if (!root) return NULL;
    if ((manifest = mb_manifest_path(root, 0)) != NULL && (slash = wcsrchr(manifest, L'\\')) != NULL) {
        *slash = 0;
        path = sh_wtextf(L"%s\\%hs", manifest, leaf);
    }
    free(manifest);
    free(root);
    return path;
}

unsigned char *sh_mb_build_file_read(const char *folder, const char *leaf, size_t *len)
{
    wchar_t *path = mb_build_leaf(folder, leaf);
    unsigned char *bytes;
    size_t n = 0;
    if (len) *len = 0;
    if (!path) return NULL;
    bytes = mb_read_wfile(path, MB_ANY_SIZE, &n);
    free(path);
    if (bytes && len) *len = n;
    return bytes;
}

int sh_mb_build_file_write(const char *folder, const char *leaf, const void *data, size_t len)
{
    wchar_t *path = mb_build_leaf(folder, leaf);
    int ok = path && mb_write_wfile(path, data, len);
    free(path);
    return ok;
}

/* ------------------------------------------------------------ manifest ---- */

static void mb_key(mb_buf *o, int *first, const char *key)
{
    if (!*first) mb_put(o, ",", 1);
    *first = 0;
    mb_put_jcstr(o, key);
    mb_put(o, ":", 1);
}

/* Keys in byte order: author bundle extra files format homepage id name requirements shadows; file keys:
 * blob needs path provides request size, or for a stock pointer needs path provides request stock{sha256
 * source}. "bundle" (the hash itself) only in the manifest form a reader checks. */
/* One file element of the canonical manifest's "files" array. */
void mb_emit_file(mb_buf *o, const sh_mb_file *f)
{
    size_t k;
    if (f->stock) mb_puts(o, "{\"needs\":[");
    else {
        mb_puts(o, "{\"blob\":");
        mb_put_jcstr(o, f->blob);
        mb_puts(o, ",\"needs\":[");
    }
    for (k = 0; k < f->need_count; k++) {
        if (k) mb_put(o, ",", 1);
        mb_puts(o, "{\"name\":");
        mb_put_jcstr(o, f->needs[k].name);
        mb_puts(o, ",\"type\":");
        mb_put_jcstr(o, f->needs[k].type);
        mb_put(o, "}", 1);
    }
    mb_puts(o, "],\"path\":");
    mb_put_jcstr(o, f->path);
    mb_puts(o, ",\"provides\":{\"name\":");
    mb_put_jcstr(o, f->pname ? f->pname : "");
    mb_puts(o, ",\"type\":");
    mb_put_jcstr(o, f->ptype ? f->ptype : "");
    mb_puts(o, "},\"request\":");
    mb_put_jcstr(o, f->request);
    if (f->stock) {
        mb_puts(o, ",\"stock\":{\"sha256\":");
        mb_put_jcstr(o, f->blob);
        mb_puts(o, ",\"source\":");
        mb_put_jcstr(o, f->stock_source ? f->stock_source : "");
        mb_put(o, "}", 1);
    } else {
        mb_puts(o, ",\"size\":");
        mb_put_u64(o, f->size);
    }
    mb_put(o, "}", 1);
}

char *mb_emit(const sh_mb_bundle *b, int with_bundle, size_t *out_len)
{
    mb_buf o = {0};
    int first = 1;
    size_t i;
    mb_put(&o, "{", 1);
    if (b->author) { mb_key(&o, &first, "author"); mb_put_jcstr(&o, b->author); }
    if (with_bundle) { mb_key(&o, &first, "bundle"); mb_put_jcstr(&o, b->hash); }
    if (b->extra) { mb_key(&o, &first, "extra"); mb_puts(&o, b->extra); }
    mb_key(&o, &first, "files");
    mb_put(&o, "[", 1);
    for (i = 0; i < b->file_count; i++) {
        if (i) mb_put(&o, ",", 1);
        mb_emit_file(&o, &b->files[i]);
    }
    mb_put(&o, "]", 1);
    mb_key(&o, &first, "format");
    mb_puts(&o, "2");
    if (b->homepage) { mb_key(&o, &first, "homepage"); mb_put_jcstr(&o, b->homepage); }
    mb_key(&o, &first, "id");
    mb_put_jcstr(&o, b->id);
    mb_key(&o, &first, "name");
    mb_put_jcstr(&o, b->name ? b->name : "");
    if (b->requirements) { mb_key(&o, &first, "requirements"); mb_puts(&o, b->requirements); }
    if (b->shadow_count) {
        mb_key(&o, &first, "shadows");
        mb_put(&o, "[", 1);
        for (i = 0; i < b->shadow_count; i++) {
            if (i) mb_put(&o, ",", 1);
            mb_put_jcstr(&o, b->shadows[i]);
        }
        mb_put(&o, "]", 1);
    }
    mb_put(&o, "}", 1);
    if (o.oom) { free(o.p); return NULL; }
    if (out_len) *out_len = o.n;
    return o.p;
}

void mb_finish(sh_mb_bundle *b)
{
    free(b->canonical);
    b->canonical = mb_emit(b, 0, &b->canonical_len);
    if (!b->canonical) { mb_error(b, "out of memory"); return; }
    sh_mb_sha256_hex(b->canonical, b->canonical_len, b->hash);
}

/* Write through a temporary file and replace atomically. */
int mb_write_wfile(const wchar_t *path, const void *data, size_t len)
{
    size_t n = wcslen(path);
    wchar_t *tmp = (wchar_t *)malloc(sizeof(wchar_t) * (n + 16));
    HANDLE h = INVALID_HANDLE_VALUE;
    DWORD put = 0, err = 0;
    int ok = 0, attempt;
    if (!tmp) return 0;
    _snwprintf_s(tmp, n + 16, _TRUNCATE, L"%s.tmp%lu", path, GetCurrentProcessId());
    /* A virus scanner, the indexer or a reader holds the file open for a moment after it is written or read,
     * and the replace then fails with a sharing or access error. mb_record_read waits those out; the write
     * waits them out the same way. */
    for (attempt = 0; attempt < 20; attempt++) {
        SetLastError(ERROR_SUCCESS);
        h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            put = 0;
            ok = WriteFile(h, data, (DWORD)len, &put, NULL) && put == (DWORD)len && FlushFileBuffers(h);
            CloseHandle(h);
            ok = ok && MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
            if (ok) break;
            err = GetLastError();
            DeleteFileW(tmp);
        } else err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED && err != ERROR_LOCK_VIOLATION) break;
        Sleep(50);
    }
    if (!ok) SetLastError(err);
    free(tmp);
    return ok;
}


/* ---------------------------------------------------------------- load ---- */

int mb_is_hex64(const mpj *v)
{
    size_t i;
    if (!v || v->type != MPJ_STR || v->len != SH_MB_HASH_HEX) return 0;
    for (i = 0; i < SH_MB_HASH_HEX; i++)
        if (!((v->text[i] >= '0' && v->text[i] <= '9') || (v->text[i] >= 'a' && v->text[i] <= 'f'))) return 0;
    return 1;
}

static int mb_only_keys(const mpj *o, const char *const *keys)
{
    int i;
    for (i = 0; i < o->n; i++) {
        int k, hit = 0;
        for (k = 0; keys[k]; k++)
            if (strlen(keys[k]) == o->klens[i] && memcmp(keys[k], o->keys[i], o->klens[i]) == 0) hit = 1;
        if (!hit) return 0;
    }
    return 1;
}

/* ------------------------------------------------------------ mod.json ---- */

#define MB_BLOCK_EDITED "This mod's saved build is damaged; press Refresh in the Mods tab to build it again"

long long mb_now(void)
{
    FILETIME ft;
    ULARGE_INTEGER u;
    GetSystemTimeAsFileTime(&ft);
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return (long long)((u.QuadPart - 116444736000000000ull) / 10000000ull);
}

/* One entry of the product block's "files" (pointer 0) or "stock" (pointer 1) list.
 * Every refusal of the product's own section is MB_BLOCK_EDITED: the next
 * scan builds the folder again and writes the section anew. */
#ifdef SH_MB_EARLIER_ASSETS
static int mb_reading_earlier_assets;
#endif

static int mb_load_block_file(sh_mb_bundle *b, const mpj *e, size_t index, int pointer)
{
    static const char *const keys[] = { "generated", "needs", "path", "provides", "sha256", "size", NULL };
    static const char *const pkeys[] = { "closure", "needs", "path", "provides", "sha256", "source", NULL };
    const char *list = pointer ? "stock" : "files";
    const mpj *sha, *needs, *path, *prov, *size, *src, *closure, *pt, *pn;
    char type[SH_MB_TYPE_CAP], *name = NULL, *expect;
    sh_mb_file *f;
    int k;
    unsigned long long sz = 0;
    if (e->type != MPJ_OBJ || !mb_only_keys(e, pointer ? pkeys : keys)) {
        mb_error(b, MB_BLOCK_EDITED);
        return 0;
    }
    sha = mpj_get(e, "sha256");
    needs = mpj_get(e, "needs");
    path = mpj_get(e, "path");
    prov = mpj_get(e, "provides");
    size = mpj_get(e, "size");
    src = mpj_get(e, "source");
    closure = mpj_get(e, "closure");
    if (!sha || !needs || !path || !prov || (pointer ? !src : !size)) {
        mb_error(b, MB_BLOCK_EDITED);
        return 0;
    }
    if (path->type != MPJ_STR || strlen(path->text) != path->len) {
        mb_error(b, MB_BLOCK_EDITED);
        return 0;
    }
    /* the engine request the folder's path stands for (modauthor.h) */
    expect = NULL;
#ifdef SH_MB_EARLIER_ASSETS
    if (mb_reading_earlier_assets) {
        if (!mb_starts(path->text, "assets/") || !(expect = mb_strdup(path->text + 7))) { mb_error(b, MB_BLOCK_EDITED); return 0; }
    } else
#endif
    if (!sh_ma_request(b->id, path->text, &expect, NULL)) { mb_error(b, MB_BLOCK_EDITED); return 0; }
    if (!sh_mb_check_request(expect, NULL)) { mb_error(b, MB_BLOCK_EDITED); free(expect); return 0; }
    if (!pointer && !sh_mb_extension_allowed(expect) && !sh_module_binary_path(expect)) { mb_error(b, MB_BLOCK_EDITED); free(expect); return 0; }
    pt = prov->type == MPJ_OBJ ? mpj_get(prov, "type") : NULL;
    pn = prov->type == MPJ_OBJ ? mpj_get(prov, "name") : NULL;
    if (!sh_mb_logical_name(expect, type, &name) || !pt || !pn || prov->n != 2 ||
        pt->type != MPJ_STR || pn->type != MPJ_STR || strcmp(pt->text, type) != 0 || strcmp(pn->text, name) != 0) {
        mb_error(b, MB_BLOCK_EDITED);
        free(name);
        free(expect);
        return 0;
    }
    free(name);
    name = NULL;
    if (!mb_is_hex64(sha)) { mb_error(b, MB_BLOCK_EDITED); free(expect); return 0; }
    if (pointer) {
        char *lower;
        int same;
        if (src->type != MPJ_STR || strlen(src->text) != src->len || !sh_mb_check_source(src->text, NULL)) {
            mb_error(b, MB_BLOCK_EDITED);
            free(expect);
            return 0;
        }
        lower = mb_path_dup(src->text, src->len);
        same = lower && strcmp(lower, src->text) == 0;
        free(lower);
        if (!same) { mb_error(b, MB_BLOCK_EDITED); free(expect); return 0; }
        if (closure && closure->type != MPJ_BOOL) { mb_error(b, MB_BLOCK_EDITED); free(expect); return 0; }
    } else if (size->type != MPJ_NUM || !mpj_is_plain_int(size->text, size->len) || size->text[0] == '-' ||
               (sz = _strtoui64(size->text, NULL, 10)) == 0) {
        mb_error(b, MB_BLOCK_EDITED);
        free(expect);
        return 0;
    }
    if (needs->type != MPJ_ARR) { mb_error(b, MB_BLOCK_EDITED); free(expect); return 0; }
    f = mb_add_file(b);
    if (!f) { mb_error(b, "out of memory"); free(expect); return 0; }
    f->path = mb_strdup(path->text);
    f->request = expect;
    memcpy(f->blob, sha->text, SH_MB_HASH_HEX + 1);
    f->size = sz;
    f->ptype = mb_strdup(type);
    f->pname = mb_strdup(pn->text);
    f->is_decl = mb_starts(expect, "generated/decls/");
    f->is_module = strcmp(type, "snapModule") == 0;
    const mpj *generated = mpj_get(e, "generated");
    if (generated) {
        if (pointer || !f->is_decl || generated->type != MPJ_ARR) { mb_error(b, MB_BLOCK_EDITED); return 0; }
        f->generated = (char **)calloc(generated->n + 1, sizeof *f->generated);
        if (!f->generated) { mb_error(b, "out of memory"); return 0; }
        for (int j = 0; j < generated->n; ++j) {
            const mpj *v = generated->items[j];
            if (!v || v->type != MPJ_STR || strlen(v->text) != v->len || !sh_mb_check_request(v->text, NULL)) {
                mb_error(b, MB_BLOCK_EDITED);
                return 0;
            }
            char *alias = mb_strdup(v->text);
            if (!alias) { mb_error(b, "out of memory"); return 0; }
            f->generated[f->generated_count++] = alias;
        }
    }
    if (pointer) {
        f->stock = 1;
        f->stock_source = mb_strdup(src->text);
        f->closure = closure && closure->b;
        f->absent = f->closure;   /* derived each build, never a file in the folder */
        b->stock_count++;
        if (!f->stock_source) { mb_error(b, "out of memory"); return 0; }
    }
    b->total_size += sz;
    for (k = 0; k < needs->n; k++) {
        const mpj *n = needs->items[k], *nt = mpj_get(n, "type"), *nn = mpj_get(n, "name");
        if (n->type != MPJ_OBJ || n->n != 2 || !nt || !nn || nt->type != MPJ_STR || nn->type != MPJ_STR ||
            !nt->len || !nn->len || strlen(nn->text) != nn->len || strlen(nt->text) != nt->len) {
            mb_error(b, MB_BLOCK_EDITED);
            return 0;
        }
        if (f->need_count) {
            sh_mb_need probe;
            probe.type = nt->text;
            probe.name = nn->text;
            if (mb_need_cmp(&f->needs[f->need_count - 1], &probe) >= 0) {
                mb_error(b, MB_BLOCK_EDITED);
                return 0;
            }
        }
        if (!mb_add_need(f, nt->text, nn->text, nn->len)) { mb_error(b, "out of memory"); return 0; }
    }
    if (!f->path || !f->ptype || !f->pname) { mb_error(b, "out of memory"); return 0; }
    return 1;
}

/* The block's "units_of" (a composition's unit hashes) into the bundle; 1, or 0 when it is not a list of hashes
 * (or memory runs out). */
int mb_units_of_read(sh_mb_bundle *out, const mpj *block)
{
    const mpj *v = block ? mpj_get(block, "units_of") : NULL;
    size_t i;
    int vi;
    if (!v) return 1;
    if (v->type != MPJ_ARR) return 0;
    for (i = 0; i < out->units_of_count; i++) free(out->units_of[i]);
    free(out->units_of);
    out->units_of = NULL;
    out->units_of_count = 0;
    if (!v->n) return 1;
    if (!(out->units_of = (char **)calloc((size_t)v->n, sizeof *out->units_of))) return 0;
    for (vi = 0; vi < v->n; vi++) {
        if (!mb_is_hex64(v->items[vi]) || !(out->units_of[vi] = mb_strndup(v->items[vi]->text, v->items[vi]->len))) return 0;
        out->units_of_count++;
    }
    return 1;
}

/* Only a standalone author identity can omit the version. Cached builds
 * and older inline build records still require an explicit format. */
int mb_source_format(const mpj *block)
{
    if (!block || block->type != MPJ_OBJ) return 0;
    const mpj *format = mpj_get(block, "format");
    if (!format) return block->n == 1 && mpj_get(block, "salt") != NULL;
    return format->type == MPJ_NUM && !strcmp(format->text, "2");
}

const char *mb_identity(const mpj *block)
{
    const mpj *salt = mpj_get(block, "salt");
    if (!mb_source_format(block) || !salt || salt->type != MPJ_STR || !sh_salt_valid(salt->text, salt->len)) return NULL;
    return salt->text;
}

/* Read a mod's own build directory without following links out of its folder. */
wchar_t *mb_manifest_path(const wchar_t *folder, int create)
{
    wchar_t *dir = mb_wjoin(folder, L".build"), *path = NULL;
    DWORD attr;
    if (!dir) return NULL;
    if (create && !CreateDirectoryW(dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) goto done;
    attr = GetFileAttributesW(dir);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT))
        goto done;
    path = mb_wjoin(dir, L"manifest.json");
    attr = path ? GetFileAttributesW(path) : INVALID_FILE_ATTRIBUTES;
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
        free(path);
        path = NULL;
    }
done:
    free(dir);
    return path;
}

static char *mb_manifest_bytes(const wchar_t *root, size_t *len)
{
    wchar_t *path = root ? mb_manifest_path(root, 0) : NULL;
    char *text = path ? (char *)mb_read_wfile(path, MB_ANY_SIZE, len) : NULL;
    free(path);
    return text;
}

char *sh_mb_read_manifest_file(const char *folder, size_t *len)
{
    wchar_t *root = folder ? sh_mb_wpath(folder) : NULL;
    char *text;
    if (len) *len = 0;
    text = mb_manifest_bytes(root, len);
    free(root);
    return text;
}

#include "editor_ids.h"
#include "editor_panel_schema.h"
#include "sdk_module_compiler.h"
#include "modbundle_editor.inc"
#include "modbundle_player.inc"
#include "modbundle_tiles.inc"

mpj *mb_read_manifest(const wchar_t *root, const char *salt)
{
    size_t len = 0;
    char *text = salt ? mb_manifest_bytes(root, &len) : NULL;
    mpj *doc = text ? mb_json_parse(text, len, NULL) : NULL;
    const char *id = mb_identity(doc);
    free(text);
    if (!id || !mpj_get(doc, "format") || strcmp(id, salt)) { mpj_free(doc); return NULL; }
    return doc;
}

static int mb_load_root(sh_mb_bundle *out, mpj *root, const mpj *block, int unbuilt)
{
    static const char *const bkeys[] = { "build", "built", "campaign_cvars", "campaign_plan", "cause", "classes", "edits", "editor", "files", "fonts", "format",
                                         "map_rules", "registries", "rules", "salt", "scripts", "shadows", "spelled", "stock", "tree",
                                         "units_of", "warnings", NULL };
    const mpj *v, *files, *stock, *bundle, *sh;
    size_t i;
    int fi;
    if (root->type != MPJ_OBJ) { mb_error(out, MB_BLOCK_EDITED); return 0; }
    if (!block || block->type != MPJ_OBJ) {
        mb_error(out, "This mod has not been built yet; press Refresh in the Mods tab");
        return 0;
    }
    v = mpj_get(block, "format");
    if (!mb_source_format(block) || (!v && !unbuilt)) {
        mb_error(out, sh_mb_format_refusal(v ? v->text : NULL, v && v->type == MPJ_NUM));
        return 0;
    }
    v = mpj_get(block, "salt");
    if (!v || v->type != MPJ_STR || !sh_salt_valid(v->text, v->len)) {
        mb_error(out, "The part of mod.json that Snapmap+ writes (\"" SH_MB_BLOCK_KEY "\") is damaged, so this mod cannot be told apart; put back mod.json from a backup, or make the mod again with New mod");
        return 0;
    }
    memcpy(out->id, v->text, SH_SALT_LEN);
    out->id[SH_SALT_LEN] = 0;
    if (unbuilt) { mb_error(out, "not built yet"); return 0; }
    if (!mb_only_keys(block, bkeys)) { mb_error(out, MB_BLOCK_EDITED); return 0; }
    v = mpj_get(block, "built");
    if (v && (v->type != MPJ_NUM || !mpj_is_plain_int(v->text, v->len) || v->text[0] == '-')) {
        mb_error(out, MB_BLOCK_EDITED);
        return 0;
    }
    out->built = v ? _strtoi64(v->text, NULL, 10) : 0;
    v = mpj_get(block, "rules");
    if (v && (v->type != MPJ_NUM || !mpj_is_plain_int(v->text, v->len) || v->text[0] == '-')) {
        mb_error(out, MB_BLOCK_EDITED);
        return 0;
    }
    out->rules = v ? atoi(v->text) : 0;
    v = mpj_get(block, "tree");
    if (v && !mb_is_hex64(v)) { mb_error(out, MB_BLOCK_EDITED); return 0; }
    if (v) memcpy(out->tree, v->text, SH_MB_HASH_HEX + 1);
    v = mpj_get(block, "cause");
    if (v && v->type != MPJ_STR) { mb_error(out, MB_BLOCK_EDITED); return 0; }
    if (v && !sh_mb_set_state_cause(out, v->text)) { mb_error(out, "out of memory"); return 0; }
    out->validated = v == NULL;
    bundle = mpj_get(block, "build");
    if (!bundle) {
        if (out->state_cause && out->state_cause[0]) mb_error(out, "not built: %s", out->state_cause);
        else mb_error(out, "not built yet");
        return 0;
    }
    if (!mb_is_hex64(bundle)) { mb_error(out, MB_BLOCK_EDITED); return 0; }
    /* Restore the catalog hashed by the builder, including discovered faces.
     * The author document keeps only its original source references. */
    v = mpj_get(block, "fonts");
    if (v && (v->type != MPJ_ARR || !mpj_set(root, "fonts", mpj_clone(v)))) {
        mb_error(out, MB_BLOCK_EDITED);
        return 0;
    }
    if (!mb_descriptor_root(out, root, block, 0)) return 0;
    v = mpj_get(block, "spelled");
    if (v && (v->type != MPJ_STR || !sh_salt_valid(v->text, v->len))) { mb_error(out, MB_BLOCK_EDITED); return 0; }
    if (v) { memcpy(out->spelled, v->text, SH_SALT_LEN); out->spelled[SH_SALT_LEN] = 0; }
    if (!mb_units_of_read(out, block)) { mb_error(out, MB_BLOCK_EDITED); return 0; }
    v = mpj_get(block, "registries");
    if (v) {
        mb_buf rb = {0};
        if (v->type != MPJ_OBJ || !mb_json_canon(v, &rb, NULL)) {
            free(rb.p);
            mb_error(out, MB_BLOCK_EDITED);
            return 0;
        }
        out->registries = rb.p;
    }
    v = mpj_get(block, "edits");
    if (v) {
        mb_buf eb = {0};
        if (v->type != MPJ_ARR || !mb_json_canon(v, &eb, NULL)) {
            free(eb.p);
            mb_error(out, MB_BLOCK_EDITED);
            return 0;
        }
        out->edits = eb.p;
        out->edit_files = (unsigned)v->n;
    }
    v = mpj_get(block, "scripts");
    if (v) {
        mb_buf sb = {0};
        if (v->type != MPJ_OBJ || !mb_json_canon(v, &sb, NULL)) {
            free(sb.p);
            mb_error(out, MB_BLOCK_EDITED);
            return 0;
        }
        out->scripts = sb.p;
    }
    sh = mpj_get(block, "shadows");
    if (sh) {
        if (!mb_set_shadows(out, sh)) return 0;
        for (i = 1; i < out->shadow_count; i++)
            if (strcmp(out->shadows[i - 1], out->shadows[i]) >= 0) {
                mb_error(out, MB_BLOCK_EDITED);
                return 0;
            }
    }
    files = mpj_get(block, "files");
    stock = mpj_get(block, "stock");
    if ((files && files->type != MPJ_ARR) || (stock && stock->type != MPJ_ARR)) {
        mb_error(out, MB_BLOCK_EDITED);
        return 0;
    }
    for (fi = 0; files && fi < files->n; fi++) if (!mb_load_block_file(out, files->items[fi], (size_t)fi, 0)) return 0;
    for (fi = 0; stock && fi < stock->n; fi++) if (!mb_load_block_file(out, stock->items[fi], (size_t)fi, 1)) return 0;
    qsort(out->files, out->file_count, sizeof(sh_mb_file), mb_file_cmp);
    for (i = 1; i < out->file_count; i++) {
        if (strcmp(out->files[i - 1].path, out->files[i].path) == 0) {
            mb_error(out, MB_BLOCK_EDITED);
            return 0;
        }
    }
    switch (mb_requests_repeat(out)) {
    case 0: break;
    case 1: mb_error(out, MB_BLOCK_EDITED); return 0;
    default: mb_error(out, "out of memory"); return 0;
    }
    for (i = 0; i < out->file_count; i++) {
        out->files[i].shadowed = mb_is_shadow(out, out->files[i].request);
        if (!out->files[i].stock && sh_mb_script_request(out->files[i].request, NULL, NULL) > 0) out->script_files++;
    }
    mb_classify_all(out);
    mb_mark_edited(out);
    mb_finish(out);
    if (!out->errors && strcmp(out->hash, bundle->text) != 0)
        mb_error(out, "mod.json was edited after its last build; press Refresh in the Mods tab to build it again");
    return out->errors == 0;
}

#ifdef SH_MB_EARLIER_ASSETS
/* The offline slicer holds its lock across verification and other builds. */
int sh_mb_verify_earlier_assets_text(const char *text, size_t len, const char *hash)
{
    mpj *root = mb_json_parse(text, len, NULL);
    sh_mb_bundle b = {0};
    int ok;
    if (!root) return 0;
    mb_reading_earlier_assets = 1;
    ok = mb_load_root(&b, root, mpj_get(root, SH_MB_BLOCK_KEY), 0) && b.validated && !strcmp(b.hash, hash);
    mb_reading_earlier_assets = 0;
    sh_mb_free(&b);
    mpj_free(root);
    return ok;
}
#endif

static int mb_load_modjson(const char *text, size_t len, sh_mb_bundle *out, const wchar_t *folder)
{
    char *cause = NULL;
    mpj *root, *manifest = NULL;
    int ok = 0;
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!text) { mb_error(out, "cannot read mod.json"); return 0; }
    root = mb_json_parse(text, len, &cause);
    if (!root) { mb_error(out, "mod.json: %s", cause ? cause : "out of memory"); free(cause); return 0; }
    const mpj *identity = mpj_get(root, SH_MB_BLOCK_KEY);
    const char *salt = mb_identity(identity);
    if (!mb_cvar_ownership(identity, &out->campaign_cvars)) {
        mb_error(out, "mod.json has invalid campaign CVar ownership");
        goto done;
    }
    if (folder) {
        /* Recreate the effective source before resolving names and checking the
         * build hash. Old manifests and inline bundles already have their settings. */
        manifest = mb_read_manifest(folder, salt);
        size_t assembled_len = 0;
        out->unit_source = mb_editor_source(folder, text, len, &assembled_len, &cause);
        if (cause) { mb_error(out, "%s", cause); goto done; }
        const mpj *plan = mpj_get(manifest, "campaign_plan");
        if (plan) {
            memcpy(out->id, salt, SH_SALT_LEN + 1);
            if (plan->type != MPJ_BOOL || !mb_plan_campaign_cvars(out, text, len, plan->b, out->unit_source)) {
                mb_error(out, MB_BLOCK_EDITED);
                goto done;
            }
        }
        if (out->updated_source) {
            free(out->unit_source);
            out->unit_source = NULL;
            text = out->updated_source;
            len = strlen(text);
        } else if (out->unit_source) {
            text = out->unit_source;
            len = assembled_len;
        }
        if (out->unit_source || out->updated_source) {
            mpj_free(root);
            root = mb_json_parse(text, len, NULL);
            if (!root) { mb_error(out, MB_BLOCK_EDITED); goto done; }
            salt = mb_identity(mpj_get(root, SH_MB_BLOCK_KEY));
        }
    }
    if (salt) {
        size_t en = 0;
        if (!sh_ma_string_keys(text, len, sh_strkey_author, &out->own_keys, &out->own_key_count)) {
            mb_error(out, "out of memory");
            goto done;
        }
        char *engine = sh_ma_json(salt, text, len, sh_strkey_author, &en);
        mpj *again = engine ? mb_json_parse(engine, en, NULL) : NULL;
        if (again) { mpj_free(root); root = again; }
        free(engine);
    }
    ok = mb_load_root(out, root, manifest ? manifest : mpj_get(root, SH_MB_BLOCK_KEY), folder && !manifest);
done:
    free(cause);
    mpj_free(manifest);
    mpj_free(root);
    return ok;
}

int sh_mb_load_text(const char *text, size_t len, sh_mb_bundle *out)
{
    return mb_load_modjson(text, len, out, NULL);
}

int sh_mb_load(const char *path, sh_mb_bundle *out)
{
    size_t len = 0;
    wchar_t *full = path ? sh_mb_wpath(path) : NULL, *leaf = full ? wcsrchr(full, L'\\') : NULL;
    char *text = full ? (char *)mb_read_wfile(full, MB_ANY_SIZE, &len) : NULL;
    int source = leaf && !_wcsicmp(leaf + 1, L"mod.json"), ok;
    if (source) {
        if (leaf > full && leaf[-1] == L':') leaf[1] = 0;
        else *leaf = 0;
    }
    ok = mb_load_modjson(text, len, out, source ? full : NULL);
    free(text);
    free(full);
    return ok;
}

int sh_mb_load_folder(const char *folder, sh_mb_bundle *out)
{
    char *path = folder ? sh_textf("%s\\mod.json", folder) : NULL;
    int ok = sh_mb_load(path, out);
    free(path);
    return ok;
}

/* ----------------------------------------------------------- splicing ---- */

typedef struct mb_member { size_t key_at, key_end, value_at, value_end; } mb_member;

static size_t mb_skip_ws(const char *t, size_t n, size_t i)
{
    while (i < n && (t[i] == ' ' || t[i] == '\t' || t[i] == '\r' || t[i] == '\n')) i++;
    return i;
}

/* Index after the string starting at t[i] == '"', or 0. */
static size_t mb_skip_string(const char *t, size_t n, size_t i)
{
    for (i++; i < n; i++) {
        if (t[i] == '\\') { i++; continue; }
        if (t[i] == '"') return i + 1;
    }
    return 0;
}

/* Index after the value starting at t[i], or 0. */
static size_t mb_skip_value(const char *t, size_t n, size_t i)
{
    int depth = 0;
    if (i >= n) return 0;
    if (t[i] == '"') return mb_skip_string(t, n, i);
    if (t[i] != '{' && t[i] != '[') {
        while (i < n && !strchr(",}] \t\r\n", t[i])) i++;
        return i;
    }
    while (i < n) {
        if (t[i] == '"') { i = mb_skip_string(t, n, i); if (!i) return 0; continue; }
        if (t[i] == '{' || t[i] == '[') depth++;
        else if ((t[i] == '}' || t[i] == ']') && --depth == 0) return i + 1;
        i++;
    }
    return 0;
}

/* The top-level members of a JSON object text (malloc'd array, *count of
 * them); *open is the index of the object's '{'. NULL when the text is not
 * an object. */
static mb_member *mb_members(const char *t, size_t n, size_t *count, size_t *open)
{
    size_t i = 0, cap = 16;
    mb_member *m = (mb_member *)malloc(sizeof *m * cap);
    *count = 0;
    if (!m) return NULL;
    if (n >= 3 && (unsigned char)t[0] == 0xEF && (unsigned char)t[1] == 0xBB && (unsigned char)t[2] == 0xBF) i = 3;
    i = mb_skip_ws(t, n, i);
    if (i >= n || t[i] != '{') { free(m); return NULL; }
    *open = i;
    i = mb_skip_ws(t, n, i + 1);
    if (i < n && t[i] == '}') return m;
    for (;;) {
        mb_member one;
        if (i >= n || t[i] != '"') break;
        one.key_at = i;
        one.key_end = mb_skip_string(t, n, i);
        if (!one.key_end) break;
        i = mb_skip_ws(t, n, one.key_end);
        if (i >= n || t[i] != ':') break;
        one.value_at = mb_skip_ws(t, n, i + 1);
        one.value_end = mb_skip_value(t, n, one.value_at);
        if (!one.value_end) break;
        if (*count == cap) {
            mb_member *grown = (mb_member *)realloc(m, sizeof *m * cap * 2);
            if (!grown) break;
            m = grown;
            cap *= 2;
        }
        m[(*count)++] = one;
        i = mb_skip_ws(t, n, one.value_end);
        if (i < n && t[i] == ',') { i = mb_skip_ws(t, n, i + 1); continue; }
        if (i < n && t[i] == '}') return m;
        break;
    }
    free(m);
    return NULL;
}

static int mb_member_is(const char *t, const mb_member *m, const char *key)
{
    size_t k = strlen(key);
    return m->key_end - m->key_at == k + 2 && memcmp(t + m->key_at + 1, key, k) == 0;
}

/* Replace only the listing fields. Preserve all unrelated author text, including
 * editor references, escaped strings, formatting and the builder's identity. */
int sh_mb_save_listing(const char *folder, const char *name, const char *description, const char *csv, char **why)
{
    const char *keys[] = { "name", "description", "tags" };
    mpj *values[3] = { NULL }, *root = NULL;
    char *path = sh_textf("%s\\mod.json", folder);
    wchar_t *full = path ? sh_mb_wpath(path) : NULL;
    size_t len = 0, count = 0, open = 0, at = 0, i;
    char *text = NULL;
    mb_member *members = NULL;
    mb_buf out = {0};
    int result = -1, j, changed = 0;
    const char *problem = "Could not read mod.json. Press Refresh and try again.";
    const char *p = csv;
    if (!name[0] || !name[strspn(name, " \t\r\n")] ||
        MultiByteToWideChar(CP_UTF8, 0, name, -1, NULL, 0) > 101 ||
        MultiByteToWideChar(CP_UTF8, 0, description, -1, NULL, 0) > 501) {
        problem = "Enter a name up to 100 characters and a description up to 500 characters.";
        goto done;
    }
    text = full ? (char *)mb_read_wfile(full, MB_ANY_SIZE, &len) : NULL;
    root = text ? mb_json_parse(text, len, NULL) : NULL;
    members = root ? mb_members(text, len, &count, &open) : NULL;
    if (!members || !count || count != (size_t)root->n || !mpj_get(root, "name")) goto done;
    problem = "Could not save the Workshop listing in mod.json. Check that the folder is writable.";
    values[0] = mpj_new_str(name);
    values[1] = mpj_new_str(description);
    values[2] = mpj_new(MPJ_ARR);
    if (!values[0] || !values[1] || !values[2]) goto done;
    while (*p) {
        const char *end = strchr(p, ',');
        char *tag = sh_textn(p, end ? (size_t)(end - p) : strlen(p));
        int ok = tag && mpj_push(values[2], mpj_new_str(tag));
        free(tag);
        if (!ok) goto done;
        if (!end) break;
        p = end + 1;
    }
    if (!sh_mb_normalize_tags(values[2])) {
        problem = "Use up to 12 tags of 1 to 32 letters, numbers or hyphens. Start each with a letter or number.";
        goto done;
    }
    for (i = 0; i < count; i++) {
        const mpj *old = root->items[i];
        for (j = 0; j < 3; j++) if (strlen(keys[j]) == root->klens[i] && !strcmp(keys[j], root->keys[i])) break;
        if (j == 3) continue;
        if (j == 2 && !values[j]->n) {
            size_t from = i ? members[i - 1].value_end : members[i].key_at;
            mb_put(&out, text + at, from - at);
            at = i ? members[i].value_end : members[i + 1].key_at;
        } else {
            char *before = mpj_dump_canonical(old, NULL, NULL, 0);
            char *after = mpj_dump_canonical(values[j], NULL, NULL, 0);
            if (!before || !after) { free(before); free(after); goto done; }
            int same = !strcmp(before, after);
            free(before);
            if (same) { free(after); continue; }
            mb_put(&out, text + at, members[i].value_at - at);
            mb_puts(&out, after);
            free(after);
            at = members[i].value_end;
        }
        changed = 1;
    }
    mb_put(&out, text + at, members[count - 1].value_end - at);
    for (j = 1; j < 3; j++) {
        if (mpj_get(root, keys[j]) || (j == 1 ? !values[j]->len : !values[j]->n)) continue;
        mb_puts(&out, strchr(text, '\n') ? ",\n  " : ",");
        mb_put_jcstr(&out, keys[j]);
        mb_puts(&out, ": ");
        if (!mb_json_canon(values[j], &out, NULL)) goto done;
        changed = 1;
    }
    if (!changed) { result = 0; goto done; }
    at = members[count - 1].value_end;
    mb_put(&out, text + at, len - at);
    if (!out.oom && mb_write_wfile(full, out.p, out.n)) result = 1;
done:
    if (result < 0 && why) *why = sh_text(problem);
    for (j = 0; j < 3; j++) mpj_free(values[j]);
    free(out.p);
    free(members);
    mpj_free(root);
    free(text);
    free(full);
    free(path);
    return result;
}

/* Edit only one requirements.cvars entry. Other tokens, including commands, keep their original bytes. */
static char *mb_edit_campaign_cvar(const char *text, size_t len, const char *name, const char *value, size_t *written)
{
    const char *keys[] = { "requirements", "cvars", name };
    size_t base = 0, span = len, count, open, i, at, tail, cut_from = 0, cut_to = 0;
    mb_member *members;
    mb_buf out = {0};
    int level, j;
    for (level = 0; level < 3; level++) {
        const char *obj = text + base;
        members = mb_members(obj, span, &count, &open);
        if (!members) return NULL;
        for (i = 0; i < count; i++) {
            const mb_member *m = &members[i];
            mpj *key;
            int match;
            if (mb_member_is(obj, m, keys[level])) break;
            if (level != 2 && !memchr(obj + m->key_at, '\\', m->key_end - m->key_at)) continue;
            key = mb_json_parse(obj + m->key_at, m->key_end - m->key_at, NULL);
            if (!key) { free(members); return NULL; }
            match = key->len == strlen(keys[level]) && (level == 2
                ? mb_ieq_n(key->text, key->len, name) : !memcmp(key->text, keys[level], key->len));
            mpj_free(key);
            if (match) break;
        }
        if (!value && i != count && (!level || count > 1)) {
            /* Remove the outermost object made empty by deleting this setting. */
            cut_from = base + (i ? members[i - 1].value_end : members[i].key_at);
            cut_to = base + (!i && count > 1 ? members[1].key_at : members[i].value_end);
        }
        if (i == count) {
            size_t indent;
            if (!value) { free(members); *written = len; return mb_strndup(text, len); }
            at = count ? members[count - 1].value_end : open + 1;
            mb_put(&out, text, base + at);
            if (count) mb_puts(&out, ",");
            if (count && memchr(obj + open, '\n', members[0].key_at - open)) {
                indent = members[0].key_at;
                while (indent > open && (obj[indent - 1] == ' ' || obj[indent - 1] == '\t')) indent--;
                mb_puts(&out, strstr(text, "\r\n") ? "\r\n" : "\n");
                mb_put(&out, obj + indent, members[0].key_at - indent);
            } else mb_puts(&out, " ");
            for (j = level; j < 3; j++) {
                mb_put_jcstr(&out, keys[j]);
                mb_puts(&out, j == 2 ? ": " : ": { ");
            }
            mb_puts(&out, value);
            for (j = level; j < 2; j++) mb_puts(&out, " }");
            tail = base + at;
        } else if (level == 2) {
            mb_member m = members[i];
            if (value) {
                mb_put(&out, text, base + m.key_at);
                mb_put_jcstr(&out, name);
                mb_put(&out, obj + m.key_end, m.value_at - m.key_end);
                mb_puts(&out, value);
                tail = base + m.value_end;
            } else {
                mb_put(&out, text, cut_from);
                tail = cut_to;
            }
        } else {
            span = members[i].value_end - members[i].value_at;
            base += members[i].value_at;
            free(members);
            continue;
        }
        free(members);
        mb_put(&out, text + tail, len - tail);
        if (out.oom) { free(out.p); return NULL; }
        *written = out.n;
        return out.p;
    }
    return NULL;
}

int mb_source_current(const sh_mb_bundle *b, const char *text, size_t size, char **cause)
{
    char digest[SH_MB_HASH_HEX + 1];
    if (!b->updated_source || b->errors) return 1;
    if (text) {
        sh_mb_sha256_hex(text, size, digest);
        if (!strcmp(digest, b->cvar_source_hash) || !strcmp(digest, b->cvar_identity_hash)) return 1;
    }
    return mb_cause(cause, "mod.json changed during the build; press Refresh to build the latest edits");
}

int mb_source_update(const sh_mb_bundle *b, const char *text, size_t size,
                            char **update, size_t *len, char **cause)
{
    *len = size;
    *update = NULL;
    if (!b->updated_source || b->errors) return 1;
    if (!strcmp(b->updated_source, text)) return 1;
    if (!mb_source_current(b, text, size, cause)) return 0;
    *len = strlen(b->updated_source);
    *update = mb_strndup(b->updated_source, *len);
    return *update != NULL || mb_cause(cause, "out of memory");
}

char *sh_mb_author_bytes(const char *t, size_t n, size_t *out_len, int *had_block)
{
    size_t count = 0, open = 0, i, cut_from = 0, cut_to = 0;
    mb_member *m = t ? mb_members(t, n, &count, &open) : NULL;
    char *out;
    if (had_block) *had_block = 0;
    if (!m) return NULL;
    for (i = 0; i < count; i++) {
        if (!mb_member_is(t, &m[i], SH_MB_BLOCK_KEY)) continue;
        if (had_block) *had_block = 1;
        if (i > 0) { cut_from = m[i - 1].value_end; cut_to = m[i].value_end; }
        else if (count > 1) { cut_from = m[0].key_at; cut_to = m[1].key_at; }
        else { cut_from = open + 1; cut_to = m[0].value_end; }
        break;
    }
    free(m);
    out = (char *)malloc(n - (cut_to - cut_from) + 1);
    if (!out) return NULL;
    memcpy(out, t, cut_from);
    memcpy(out + cut_from, t + cut_to, n - cut_to);
    out[n - (cut_to - cut_from)] = 0;
    if (out_len) *out_len = n - (cut_to - cut_from);
    return out;
}

/* Insert ,NL NL "snapmap-plus": <block> after the last member of `own`. The
 * block text is json_pretty output; its lines are indented by two more
 * spaces. NL is CRLF when the author's file uses CRLF. */
static char *mb_splice(const char *own, size_t n, const char *block, size_t *out_len)
{
    size_t count = 0, open = 0, at, i;
    mb_member *m = mb_members(own, n, &count, &open);
    const char *nl;
    mb_buf o = {0};
    size_t bl = strlen(block);
    if (!m) return NULL;
    nl = strstr(own, "\r\n") ? "\r\n" : "\n";
    at = count ? m[count - 1].value_end : open + 1;
    free(m);
    while (bl && (block[bl - 1] == '\n' || block[bl - 1] == '\r')) bl--;
    mb_put(&o, own, at);
    if (count) { mb_puts(&o, ","); mb_puts(&o, nl); }
    mb_puts(&o, nl);
    mb_puts(&o, "  \"" SH_MB_BLOCK_KEY "\": ");
    for (i = 0; i < bl; i++) {
        if (block[i] == '\n') { mb_puts(&o, nl); mb_puts(&o, "  "); }
        else mb_put(&o, &block[i], 1);
    }
    if (!count) mb_puts(&o, nl);
    mb_put(&o, own + at, n - at);
    if (o.oom) { free(o.p); return NULL; }
    if (out_len) *out_len = o.n;
    return o.p;
}

char *mb_pretty(const char *compact, size_t n)
{
    size_t need = json_pretty(compact, n, NULL, 0);
    char *p;
    if (!need) return NULL;
    p = (char *)malloc(need + 1);
    if (!p) return NULL;
    json_pretty(compact, n, p, need);
    p[need] = 0;
    return p;
}

char *mb_salt_source(const char *text, size_t n, const char *from, const char *salt,
                            const char *ownership, size_t *out_len)
{
    char *own, *moved = NULL, *block, *out;
    size_t own_len = 0, moved_len = 0, count = 0;
    mb_buf o = {0};
    if (!salt || !sh_salt_valid(salt, strlen(salt))) return NULL;
    own = text ? sh_mb_author_bytes(text, n, &own_len, NULL) : NULL;
    if (!own) return NULL;
    /* The author's own references follow the salt: strings keys, hud decl
     * names, any value naming mods/<from>/. */
    if (from && from[0]) count = sh_mb_rekey_text(own, own_len, from, salt, &moved, &moved_len);
    if (count == (size_t)-1) { free(own); return NULL; }
    if (count && moved) { free(own); own = moved; own_len = moved_len; }
    mb_puts(&o, "{\"format\":2,\"salt\":");
    mb_put_jcstr(&o, salt);
    if (ownership) { mb_puts(&o, ",\"campaign_cvars\":"); mb_puts(&o, ownership); }
    mb_puts(&o, "}");
    block = o.oom ? NULL : mb_pretty(o.p, o.n);
    free(o.p);
    out = block ? mb_splice(own, own_len, block, out_len) : NULL;
    free(own);
    free(block);
    return out;
}

char *sh_mb_salt_modjson(const char *text, size_t n, const char *from, const char *salt, size_t *out_len)
{
    mpj *doc = text ? mb_json_parse(text, n, NULL) : NULL;
    char *history = NULL, *result = NULL;
    if (doc && mb_cvar_ownership(mpj_get(doc, SH_MB_BLOCK_KEY), &history))
        result = mb_salt_source(text, n, from, salt, history, out_len);
    free(history);
    mpj_free(doc);
    return result;
}

/* A null entry remembers an insertion. A scalar remembers the author's value while the gate is forced off. */
int mb_plan_campaign_cvars(sh_mb_bundle *b, const char *raw, size_t raw_len, int needed, const char *assembled)
{
    /* Project over the assembled requirements. Guard the original mod.json
     * separately so a sidecar can never be written back into it. */
    const char *text = assembled ? assembled : raw;
    size_t len = assembled ? strlen(assembled) : raw_len;
    mpj *doc = mb_json_parse(text, len, NULL);
    const mpj *current = mpj_get(mpj_get(doc, "requirements"), "cvars");
    const mpj *previous = mpj_get(mpj_get(doc, SH_MB_BLOCK_KEY), "campaign_cvars");
    mb_buf history = {0};
    char *edited = NULL;
    size_t size = len;
    int k, changed = 0, ok = 0;
    if (!doc) goto done;
    for (k = 0; k < 2; k++) {
        const char *gate = mb_campaign_cvars[k], *key = gate, *replacement = NULL, *owner_key = NULL;
        size_t pos = mb_cvar_index(current, gate), prior = mb_cvar_index(previous, gate);
        const mpj *value = pos == SIZE_MAX ? NULL : current->items[pos];
        const mpj *original = NULL;
        mb_buf restored = {0};
        int edit = 0;
        int ours = prior != SIZE_MAX && value && !strcmp(current->keys[pos], gate) &&
                   value->type == MPJ_STR && !strcmp(value->text, "0");
        if (ours) {
            original = previous->items[prior];
            key = previous->keys[prior];
            if (needed) owner_key = key;
            else {
                edit = 1;
                if (original->type != MPJ_NULL) {
                    if (!mb_json_canon(original, &restored, NULL)) { free(restored.p); goto done; }
                    replacement = restored.p;
                }
            }
        } else if (needed) {
            size_t n;
            char number[32];
            const char *setting = value ? mb_req_value(value, gate, number, sizeof number, &n, NULL) : NULL;
            if (!setting || strcmp(setting, "0") || strcmp(current->keys[pos], gate)) {
                if (setting && strcmp(setting, "0"))
                    mb_warn(b, "Campaign content needs %s set to 0. The build remembers your value.", gate);
                edit = 1;
                replacement = "\"0\"";
                owner_key = value ? current->keys[pos] : gate;
                original = value;
            }
        }
        if (owner_key) {
            mb_puts(&history, history.n ? "," : "{");
            mb_put_jcstr(&history, owner_key);
            mb_puts(&history, ":");
            if (original) {
                if (!mb_json_canon(original, &history, NULL)) { free(restored.p); goto done; }
            } else mb_puts(&history, "null");
        }
        if (edit) {
            char *next = mb_edit_campaign_cvar(edited ? edited : text, size, key, replacement, &size);
            free(edited);
            edited = next;
            if (!edited) { free(restored.p); goto done; }
        }
        free(restored.p);
        if (edit || (prior != SIZE_MAX && !ours)) changed = 1;
    }
    if (changed) {
        if (history.n) mb_puts(&history, "}");
        if (history.oom) goto done;
        b->updated_source = mb_salt_source(edited ? edited : text, size, NULL, b->id, history.p, NULL);
        if (!b->updated_source) goto done;
        sh_mb_sha256_hex(raw, raw_len, b->cvar_source_hash);
        if (!mpj_get(doc, SH_MB_BLOCK_KEY)) {
            size_t salted_len;
            char *salted = mb_salt_source(raw, raw_len, NULL, b->id, NULL, &salted_len);
            if (!salted) goto done;
            sh_mb_sha256_hex(salted, salted_len, b->cvar_identity_hash);
            free(salted);
        }
        free(b->campaign_cvars);
        b->campaign_cvars = history.p;
        history.p = NULL;
    }
    ok = 1;
done:
    free(history.p);
    free(edited);
    mpj_free(doc);
    return ok;
}
int sh_mb_campaign_requirements(const char *salt, const char *text, size_t len, int needed, char **result)
{
    sh_mb_bundle b = {0};
    int ok;
    *result = NULL;
    if (!salt || !sh_salt_valid(salt, strlen(salt))) return 0;
    memcpy(b.id, salt, sizeof b.id);
    ok = mb_plan_campaign_cvars(&b, text, len, needed, NULL);
    if (ok) {
        if (b.updated_source) { text = b.updated_source; len = strlen(text); }
        ok = mb_read_completed_requirements(&b, text, len);
        *result = b.requirements;
        b.requirements = NULL;
    }
    sh_mb_free(&b);
    return ok;
}

/* ------------------------------------------- a new mod's strings keys ---- */
/* At every scan that moves a folder's own content under its salt, its strings keys without the "<salt>_"
 * prefix (string edits aside) gain it and their "#str_<key>" references follow (sh_ms_assign_salt). A key is
 * matched without regard to case in the author's text; a new key equal to one the object holds takes "_2", "_3". */


/* Past one JSON value at p (whitespace before it skipped); NULL when it does
 * not read. Only the extent is checked, not the grammar of literals. */
static const char *mb_sk_skip_ws(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    return p;
}

static const char *mb_sk_skip_string(const char *p, const char *end)
{
    if (p >= end || *p != '"') return NULL;
    for (p++; p < end; p++) {
        if (*p == '\\') { p++; continue; }
        if (*p == '"') return p + 1;
    }
    return NULL;
}

static const char *mb_sk_skip_value(const char *p, const char *end, int depth)
{
    p = mb_sk_skip_ws(p, end);
    if (p >= end || depth > 64) return NULL;
    if (*p == '"') return mb_sk_skip_string(p, end);
    if (*p == '{' || *p == '[') {
        char close = *p == '{' ? '}' : ']';
        int obj = *p == '{';
        p = mb_sk_skip_ws(p + 1, end);
        if (p < end && *p == close) return p + 1;
        for (;;) {
            if (obj) {
                p = mb_sk_skip_string(mb_sk_skip_ws(p, end), end);
                p = p ? mb_sk_skip_ws(p, end) : NULL;
                if (!p || p >= end || *p != ':') return NULL;
                p++;
            }
            p = mb_sk_skip_value(p, end, depth + 1);
            p = p ? mb_sk_skip_ws(p, end) : NULL;
            if (!p || p >= end) return NULL;
            if (*p == close) return p + 1;
            if (*p != ',') return NULL;
            p++;
        }
    }
    while (p < end && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
    return p;
}

/* Walk the members of the object at p, calling fn with each key's span
 * (quotes included) and value start. Returns the end of the object, or NULL. */
typedef int (*mb_sk_member_fn)(void *ctx, const char *key, size_t key_len, const char *value, const char *value_end);
static const char *mb_sk_members(const char *p, const char *end, mb_sk_member_fn fn, void *ctx)
{
    p = mb_sk_skip_ws(p, end);
    if (p >= end || *p != '{') return NULL;
    p = mb_sk_skip_ws(p + 1, end);
    if (p < end && *p == '}') return p + 1;
    for (;;) {
        const char *k = mb_sk_skip_ws(p, end), *ke = mb_sk_skip_string(k, end), *v, *ve;
        if (!ke) return NULL;
        p = mb_sk_skip_ws(ke, end);
        if (p >= end || *p != ':') return NULL;
        v = mb_sk_skip_ws(p + 1, end);
        ve = mb_sk_skip_value(v, end, 1);
        if (!ve) return NULL;
        if (fn && !fn(ctx, k, (size_t)(ke - k), v, ve)) return NULL;
        p = mb_sk_skip_ws(ve, end);
        if (p >= end) return NULL;
        if (*p == '}') return p + 1;
        if (*p != ',') return NULL;
        p++;
    }
}

typedef struct mb_sk_span { size_t at, len; char *to; } mb_sk_span;

typedef struct mb_sk_ctx {
    const char *base, *salt, *from;
    mb_sk_span *spans;
    size_t n, cap;
    sh_mb_strkey *keys;
    size_t nkeys, kcap;
    const char *lang, *lang_end;   /* the current table or legacy group */
    int failed;
} mb_sk_ctx;

/* Whether the current object [lang, end) already has the key `name`. */
typedef struct mb_sk_find { const char *name; int hit; } mb_sk_find;
static int mb_sk_find_cb(void *vctx, const char *key, size_t key_len, const char *value, const char *value_end)
{
    mb_sk_find *f = (mb_sk_find *)vctx;
    (void)value; (void)value_end;
    if (key_len - 2 == strlen(f->name) && !_strnicmp(key + 1, f->name, key_len - 2)) f->hit = 1;
    return 1;
}
static int mb_sk_has_key(const mb_sk_ctx *c, const char *name)
{
    mb_sk_find f;
    f.name = name;
    f.hit = 0;
    if (c->lang) (void)mb_sk_members(c->lang, c->lang_end, mb_sk_find_cb, &f);
    return f.hit;
}

static int mb_sk_is_name(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/* The prefixed key: "<salt>_<key>", with a leading "mods/<salt>/" dropped and every other character outside
 * [A-Za-z0-9_] made '_'. */
static char *mb_sk_new_key(const char *key, size_t n, const char *salt, const char *from)
{
    size_t sl = strlen(salt), fl = from ? strlen(from) : 0, i, w;
    char *out;
    if (n > 5 + sl + 1 && !_strnicmp(key, "mods/", 5) && !_strnicmp(key + 5, salt, sl) && key[5 + sl] == '/') {
        key += 6 + sl;
        n -= 6 + sl;
    } else if (fl && n > fl + 1 && sh_salt_valid(from, fl) && !_strnicmp(key, from, fl) && key[fl] == '_') {
        /* A copy's keys carry the salt it is leaving. */
        key += fl + 1;
        n -= fl + 1;
    }
    out = (char *)malloc(sl + 1 + n + 1);
    if (!out) return NULL;
    memcpy(out, salt, sl);
    out[sl] = '_';
    for (i = 0, w = sl + 1; i < n; i++) out[w++] = mb_sk_is_name(key[i]) ? key[i] : '_';
    out[w] = 0;
    return out;
}

static int mb_sk_key(void *vctx, const char *key, size_t key_len, const char *value, const char *value_end)
{
    mb_sk_ctx *c = (mb_sk_ctx *)vctx;
    const char *k = key + 1;
    size_t kn = key_len - 2, i, sl = strlen(c->salt);
    char *to = NULL, *from;
    (void)value;
    (void)value_end;
    if (memchr(k, '\\', kn)) return 1;   /* an escaped key is left as written (the build names it) */
    if (kn > sl && !_strnicmp(k, c->salt, sl) && k[sl] == '_') return 1;   /* already prefixed */
    if (sh_strkey_author(k, kn, NULL, NULL) != SH_STRKEY_OWN) return 1;   /* a string edit stays as the game names it */
    for (i = 0; i < c->nkeys && !(strlen(c->keys[i].from) == kn && !_strnicmp(c->keys[i].from, k, kn)); i++) {}
    if (i == c->nkeys) {
        if (c->nkeys == c->kcap) {
            size_t cap = c->kcap ? c->kcap * 2 : 32;
            sh_mb_strkey *g = (sh_mb_strkey *)realloc(c->keys, cap * sizeof *g);
            if (!g) { c->failed = 1; return 0; }
            c->keys = g;
            c->kcap = cap;
        }
        from = mb_strndup(k, kn);
        to = mb_sk_new_key(k, kn, c->salt, c->from);
        if (!from || !to) { free(from); free(to); c->failed = 1; return 0; }
        {
            /* Two keys that differ only in characters a key cannot hold
             * ("a b", "a_b") stay two keys: "_2", "_3", ... */
            size_t j, tl = strlen(to);
            unsigned dup = 1;
            for (;;) {
                int clash = 0;
                for (j = 0; j < c->nkeys && !clash; j++) clash = !_stricmp(c->keys[j].to, to);
                if (!clash) clash = mb_sk_has_key(c, to);   /* a key the mod already has */
                if (!clash) break;
                {
                    char *next = (char *)malloc(tl + 16);
                    if (!next) { free(from); free(to); c->failed = 1; return 0; }
                    _snprintf_s(next, tl + 16, _TRUNCATE, "%.*s_%u", (int)tl, to, ++dup);
                    free(to);
                    to = next;
                }
            }
        }
        c->keys[c->nkeys].from = from;
        c->keys[c->nkeys].to = to;
        c->nkeys++;
    }
    if (c->n == c->cap) {
        size_t cap = c->cap ? c->cap * 2 : 32;
        mb_sk_span *g = (mb_sk_span *)realloc(c->spans, cap * sizeof *g);
        if (!g) { c->failed = 1; return 0; }
        c->spans = g;
        c->cap = cap;
    }
    c->spans[c->n].at = (size_t)(k - c->base);
    c->spans[c->n].len = kn;
    c->spans[c->n].to = c->keys[i].to;
    c->n++;
    return 1;
}

static int mb_sk_label(void *vctx, const char *key, size_t key_len, const char *value, const char *value_end)
{
    mb_sk_ctx *c = (mb_sk_ctx *)vctx;
    if (*value != '{') return mb_sk_key(vctx, key, key_len, value, value_end);
    const char *start = c->lang, *end = c->lang_end;
    c->lang = value;
    c->lang_end = value_end;
    int ok = mb_sk_members(value, value_end, mb_sk_key, vctx) != NULL;
    c->lang = start;
    c->lang_end = end;
    return ok;
}

static int mb_sk_top(void *vctx, const char *key, size_t key_len, const char *value, const char *value_end)
{
    if (key_len != 9 || memcmp(key, "\"strings\"", 9) || *value != '{') return 1;
    mb_sk_ctx *c = (mb_sk_ctx *)vctx;
    c->lang = value;
    c->lang_end = value_end;
    return mb_sk_members(value, value_end, mb_sk_label, vctx) != NULL;
}

void sh_mb_strkeys_free(sh_mb_strkey *keys, size_t count)
{
    size_t i;
    for (i = 0; keys && i < count; i++) { free(keys[i].from); free(keys[i].to); }
    free(keys);
}

char *sh_mb_salt_strings(const char *text, size_t n, const char *from, const char *salt, sh_mb_strkey **keys, size_t *count,
                         size_t *out_len)
{
    mb_sk_ctx c;
    mb_buf o = {0};
    size_t i, at = 0, skip = 0;
    if (keys) *keys = NULL;
    if (count) *count = 0;
    if (out_len) *out_len = 0;
    if (!text || !salt || !sh_salt_valid(salt, strlen(salt))) return NULL;
    memset(&c, 0, sizeof c);
    if (n >= 3 && !memcmp(text, "\xef\xbb\xbf", 3)) skip = 3;
    c.base = text;
    c.salt = salt;
    c.from = from;
    if (!mb_sk_members(text + skip, text + n, mb_sk_top, &c) || c.failed) {
        free(c.spans);
        sh_mb_strkeys_free(c.keys, c.nkeys);
        return NULL;
    }
    for (i = 0; i < c.n; i++) {
        mb_put(&o, text + at, c.spans[i].at - at);
        mb_puts(&o, c.spans[i].to);
        at = c.spans[i].at + c.spans[i].len;
    }
    mb_put(&o, text + at, n - at);
    free(c.spans);
    if (o.oom || !o.p) { free(o.p); sh_mb_strkeys_free(c.keys, c.nkeys); return NULL; }
    if (keys) *keys = c.keys;
    else sh_mb_strkeys_free(c.keys, c.nkeys);
    if (count) *count = c.nkeys;
    if (out_len) *out_len = o.n;
    return o.p;
}

size_t sh_mb_restr_text(const char *text, size_t n, const sh_mb_strkey *keys, size_t count, char **out, size_t *out_len)
{
    mb_buf o = {0};
    size_t i = 0, at = 0, hits = 0, k;
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    if (!text || !count) return 0;
    while (i + 5 <= n) {
        const char *p = (const char *)memchr(text + i, '#', n - i);
        size_t pos, best = (size_t)-1, best_len = 0;
        if (!p) break;
        pos = (size_t)(p - text);
        i = pos + 1;
        if (pos + 5 > n || _strnicmp(p, "#str_", 5)) continue;
        /* The longest key that ends at a name boundary. */
        for (k = 0; k < count; k++) {
            size_t kl = strlen(keys[k].from);
            if (pos + 5 + kl > n || kl <= best_len || _strnicmp(p + 5, keys[k].from, kl)) continue;
            if (pos + 5 + kl < n && mb_sk_is_name(text[pos + 5 + kl])) continue;
            best = k;
            best_len = kl;
        }
        if (best == (size_t)-1) continue;
        hits++;
        if (out) {
            mb_put(&o, text + at, pos + 5 - at);
            mb_puts(&o, keys[best].to);
        }
        at = pos + 5 + best_len;
        i = at;
    }
    if (!out || !hits) return hits;
    mb_put(&o, text + at, n - at);
    if (o.oom) { free(o.p); return (size_t)-1; }
    *out = o.p;
    if (out_len) *out_len = o.n;
    return hits;
}
/* The canonical text of `key` in the bundle's extra, or NULL. */
static char *mb_extra_member(const sh_mb_bundle *b, const char *key)
{
    mpj *extra;
    const mpj *v;
    mb_buf o = {0};
    if (!b->extra) return NULL;
    extra = mb_json_parse(b->extra, strlen(b->extra), NULL);
    v = extra ? mpj_get(extra, key) : NULL;
    if (v && !mb_json_canon(v, &o, NULL)) { free(o.p); o.p = NULL; }
    mpj_free(extra);
    return v ? o.p : NULL;
}

static void mb_put_needs(mb_buf *o, const sh_mb_file *f)
{
    size_t k;
    mb_puts(o, ",\"provides\":{\"type\":");
    mb_put_jcstr(o, f->ptype ? f->ptype : "");
    mb_puts(o, ",\"name\":");
    mb_put_jcstr(o, f->pname ? f->pname : "");
    mb_puts(o, "},\"needs\":[");
    for (k = 0; k < f->need_count; k++) {
        if (k) mb_put(o, ",", 1);
        mb_puts(o, "{\"type\":");
        mb_put_jcstr(o, f->needs[k].type);
        mb_puts(o, ",\"name\":");
        mb_put_jcstr(o, f->needs[k].name);
        mb_put(o, "}", 1);
    }
    mb_put(o, "]", 1);
}

/* The generated manifest stored under .build/. */
char *mb_block_text(const sh_mb_bundle *b, int inline_source)
{
    mb_buf o = {0};
    char num[32], *pretty;
    size_t i, pointers = 0;
    int first;
    mb_puts(&o, "{\"format\":2,\"salt\":");
    mb_put_jcstr(&o, b->id);
    if (!inline_source && b->updated_source)
        mb_puts(&o, mb_uses_campaign(b) ? ",\"campaign_plan\":true" : ",\"campaign_plan\":false");
    if (inline_source && b->campaign_cvars) {
        mb_puts(&o, ",\"campaign_cvars\":");
        mb_puts(&o, b->campaign_cvars);
    }
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"rules\":%d", SH_MB_RULES);
    mb_puts(&o, num);
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"built\":%lld", b->built > 0 ? b->built : mb_now());
    mb_puts(&o, num);
    if (b->tree[0]) { mb_puts(&o, ",\"tree\":"); mb_put_jcstr(&o, b->tree); }
    mb_puts(&o, ",\"build\":");
    mb_put_jcstr(&o, b->hash);
    if (!b->validated && b->state_cause && b->state_cause[0]) { mb_puts(&o, ",\"cause\":"); mb_put_jcstr(&o, b->state_cause); }
    if (b->warning_list_count) {
        mb_puts(&o, ",\"warnings\":[");
        for (i = 0; i < b->warning_list_count; i++) {
            if (i) mb_put(&o, ",", 1);
            mb_put_jcstr(&o, b->warning_list[i]);
        }
        mb_put(&o, "]", 1);
    }
    /* Derived facts the Mods tab and the doctor read;
     * not part of the canonical manifest. */
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"classes\":{\"adds\":%u", b->classes.adds);
    mb_puts(&o, num);
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"borrows\":%u", b->classes.borrows);
    mb_puts(&o, num);
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"edits\":%u", b->classes.edits);
    mb_puts(&o, num);
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"replaces\":%u", b->classes.replaces);
    mb_puts(&o, num);
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"editor\":%u", b->classes.editor);
    mb_puts(&o, num);
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"surfaces\":%u}", b->classes.surfaces);
    mb_puts(&o, num);
    mb_puts(&o, ",\"editor\":[");
    for (i = 0, first = 1; i < b->file_count; i++) {
        if (b->files[i].cls != SH_MB_CLASS_EDITOR) continue;
        if (!first) mb_put(&o, ",", 1);
        first = 0;
        mb_put_jcstr(&o, b->files[i].request);
    }
    mb_put(&o, "]", 1);
    mb_puts(&o, ",\"registries\":");
    mb_puts(&o, b->registries ? b->registries : "{}");
    if (b->edits) { mb_puts(&o, ",\"edits\":"); mb_puts(&o, b->edits); }
    if (b->extra && strstr(b->extra, "\"fonts\"")) {
        char *fonts = mb_extra_member(b, "fonts");
        if (fonts) { mb_puts(&o, ",\"fonts\":"); mb_puts(&o, fonts); free(fonts); }
    }
    if (b->scripts) { mb_puts(&o, ",\"scripts\":"); mb_puts(&o, b->scripts); }
    if (b->spelled[0]) { mb_puts(&o, ",\"spelled\":"); mb_put_jcstr(&o, b->spelled); }
    if (b->units_of_count) {
        mb_puts(&o, ",\"units_of\":[");
        for (i = 0; i < b->units_of_count; i++) {
            if (i) mb_put(&o, ",", 1);
            mb_put_jcstr(&o, b->units_of[i]);
        }
        mb_put(&o, "]", 1);
    }
    if (b->shadow_count) {
        mb_puts(&o, ",\"shadows\":[");
        for (i = 0; i < b->shadow_count; i++) {
            if (i) mb_put(&o, ",", 1);
            mb_put_jcstr(&o, b->shadows[i]);
        }
        mb_put(&o, "]", 1);
    }
    mb_puts(&o, ",\"files\":[");
    for (i = 0, first = 1; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        if (f->stock) { pointers++; continue; }
        if (!first) mb_put(&o, ",", 1);
        first = 0;
        mb_puts(&o, "{\"path\":");
        mb_put_jcstr(&o, f->path);
        mb_puts(&o, ",\"sha256\":");
        mb_put_jcstr(&o, f->blob);
        mb_puts(&o, ",\"size\":");
        mb_put_u64(&o, f->size);
        if (!inline_source && f->generated_count) {
            mb_puts(&o, ",\"generated\":[");
            for (size_t j = 0; j < f->generated_count; ++j) {
                if (j) mb_put(&o, ",", 1);
                mb_put_jcstr(&o, f->generated[j]);
            }
            mb_put(&o, "]", 1);
        }
        mb_put_needs(&o, f);
        mb_put(&o, "}", 1);
    }
    mb_put(&o, "]", 1);
    if (pointers) {
        mb_puts(&o, ",\"stock\":[");
        for (i = 0, first = 1; i < b->file_count; i++) {
            const sh_mb_file *f = &b->files[i];
            if (!f->stock) continue;
            if (!first) mb_put(&o, ",", 1);
            first = 0;
            mb_puts(&o, "{\"path\":");
            mb_put_jcstr(&o, f->path);
            mb_puts(&o, ",\"sha256\":");
            mb_put_jcstr(&o, f->blob);
            mb_puts(&o, ",\"source\":");
            mb_put_jcstr(&o, f->stock_source ? f->stock_source : "");
            mb_put_needs(&o, f);
            if (f->closure) mb_puts(&o, ",\"closure\":true");
            mb_put(&o, "}", 1);
        }
        mb_put(&o, "]", 1);
    }
    mb_put(&o, "}", 1);
    if (o.oom) { free(o.p); return NULL; }
    pretty = mb_pretty(o.p, o.n);
    free(o.p);
    return pretty;
}

/* An author block for a bundle known only by its manifest: the display
 * keys, requirements and every extra key; shadows live in the builder
 * block only. */
char *mb_author_synth(const sh_mb_bundle *b, size_t *out_len)
{
    mb_buf o = {0};
    mpj *extra = NULL;
    char *pretty;
    int i;
    mb_puts(&o, "{\"name\":");
    mb_put_jcstr(&o, b->name ? b->name : b->id);
    if (b->author) { mb_puts(&o, ",\"author\":"); mb_put_jcstr(&o, b->author); }
    if (b->homepage) { mb_puts(&o, ",\"homepage\":"); mb_put_jcstr(&o, b->homepage); }
    if (b->requirements) { mb_puts(&o, ",\"requirements\":"); mb_puts(&o, b->requirements); }
    if (b->extra) extra = mb_json_parse(b->extra, strlen(b->extra), NULL);
    for (i = 0; extra && extra->type == MPJ_OBJ && i < extra->n; i++) {
        mb_put(&o, ",", 1);
        mb_put_jstr(&o, extra->keys[i], extra->klens[i]);
        mb_put(&o, ":", 1);
        if (!mb_json_canon(extra->items[i], &o, NULL)) o.oom = 1;
    }
    mpj_free(extra);
    mb_put(&o, "}", 1);
    if (o.oom) { free(o.p); return NULL; }
    pretty = mb_pretty(o.p, o.n);
    free(o.p);
    if (pretty && b->id[0]) {
        /* the manifest holds the engine's strings keys (<salt>_<key>); the author writes <key> */
        size_t an = 0;
        char *author = sh_ma_json_author_keys(b->id, pretty, strlen(pretty), &an);
        if (author) { free(pretty); pretty = author; }
    }
    if (pretty && out_len) *out_len = strlen(pretty);
    return pretty;
}

static char *mb_modjson(const sh_mb_bundle *b, const char *author, size_t alen, size_t *out_len)
{
    char *own, *block, *out, *update = NULL;
    size_t own_len = 0;
    if (!b || !b->canonical) return NULL;
    if (author && !mb_source_update(b, author, alen, &update, &alen, NULL)) return NULL;
    if (update) author = update;
    own = author ? sh_mb_author_bytes(author, alen, &own_len, NULL) : mb_author_synth(b, &own_len);
    free(update);
    if (!own) return NULL;
    block = mb_block_text(b, 1);
    out = block ? mb_splice(own, own_len, block, out_len) : NULL;
    free(own);
    free(block);
    return out;
}

char *sh_mb_modjson_text(const sh_mb_bundle *b, const char *author_text, size_t author_len, size_t *out_len)
{
    return mb_modjson(b, author_text, author_len, out_len);
}

