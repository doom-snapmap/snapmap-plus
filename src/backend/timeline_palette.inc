/* Native palette row lifetime and reverse dependencies. Included in timeline_tile.c
 * so the offline fixture exercises the same resolver and publication sequence. */

static const unsigned char *tl_row_call(const unsigned char *call)
{
    int32_t rel;
    if (*call != 0xe8) return NULL;
    memcpy(&rel, call + 1, sizeof rel);
    return call + 5 + rel;
}

/* SnapPaletteBuild constructs a temporary, appends it and destroys the temporary.
 * Both branches of append assign into constructed storage, as does the native
 * sort. Resolve through the existing unique builder site on each renderer. */
int sh_tl_row_targets(const unsigned char *build, sh_tl_row_ops *ops)
{
    static const unsigned char temp[] = {0x48,0x8d,0x4c,0x24,0x70};
    static const unsigned char ctor[] = {0x48,0x89,0x4c,0x24,8,0x57,0x48,0x83,0xec,0x30};
    static const unsigned char dtor[] = {0x40,0x57,0x48,0x83,0xec,0x30,0x48,0xc7,0x44,0x24,0x20};
    static const unsigned char groups[] = {0x40,0x53,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,
                                            0x56,0x41,0x57,0x48,0x81,0xec,0x88,0,0,0};
    static const unsigned char move[] = {0x48,0x89,0x5c,0x24,8,0x48,0x89,0x74,0x24,0x10,0x57,
                                          0x48,0x83,0xec,0x20,0x48,0x8b,2};
    const unsigned char *c, *d, *insert, *assign;
    if (!ops) return 0;
    memset(ops, 0, sizeof *ops);
    if (!sh_timeline_tile_admit_target(build)) return 0;
    __try {
        if (memcmp(build + 0xe2, temp, sizeof temp) || memcmp(build + 0x11e, temp, sizeof temp)) return 0;
        c = tl_row_call(build + 0xe7);
        d = tl_row_call(build + 0x123);
        insert = tl_row_call(build + 0x118);
        if (!c || !d || !insert || memcmp(c, ctor, sizeof ctor) || memcmp(d, dtor, sizeof dtor)) return 0;
        assign = tl_row_call(insert + 0x1ae);
        if (!assign || assign != tl_row_call(insert + 0xd7) || assign != tl_row_call(insert + 0x19e) ||
            memcmp(assign, move, sizeof move)) return 0;
        ops->construct = (void *(*)(void *, const void *))c;
        ops->assign = (void *(*)(void *, void *))assign;
        ops->destroy = (void (*)(void *))d;
        /* Optional. The builder's last two calls on the palette refresh the
         * range tables and report duplicate keys. Only the former owns data. */
        const unsigned char *headings = tl_row_call(build + 0x1c2);
        if (headings && !memcmp(headings, groups, sizeof groups) &&
            !memcmp(build + 0x1bf, "\x49\x8b\xcf", 3) && !memcmp(build + 0x1c7, "\x49\x8b\xcf", 3)) {
            ops->insert = (void *(*)(void *, int, void *))insert;
            ops->headings = (void (*)(void *, unsigned char, unsigned char, void *))headings;
        }
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

typedef struct tl_binding {
    const unsigned char *sedef, *target;
    const void *editor_parent;
    char *name, *inherit, *cls;
    uint32_t tags[8], flags;
    const void *clip;
    uint64_t render_key, clip_key;
    int dirty, slot;
} tl_binding;

typedef struct tl_edge {
    const void *key, *parent;
    int index;
} tl_edge;

struct sh_tl_rows {
    void *palette;
    unsigned char *entries;
    int count, dirty;
    tl_binding *bindings;
    tl_edge *edges;
    size_t used, cap;
    sh_tl_parent_fn parent;
};

void sh_tl_rows_free(sh_tl_rows *rows)
{
    if (!rows) return;
    if (rows->bindings) for (int i = 0; i < rows->count; i++) {
        free(rows->bindings[i].name);
        free(rows->bindings[i].inherit);
        free(rows->bindings[i].cls);
    }
    free(rows->bindings);
    free(rows->edges);
    free(rows);
}

static int tl_add_edge(sh_tl_rows *rows, const void *key, const void *parent, int index)
{
    if (rows->used == rows->cap) {
        size_t cap = rows->cap ? rows->cap * 2 : (size_t)rows->count * 3;
        tl_edge *e = realloc(rows->edges, cap * sizeof *e);
        if (!e) return 0;
        rows->edges = e;
        rows->cap = cap;
    }
    rows->edges[rows->used++] = (tl_edge){key, parent, index};
    return 1;
}

static int tl_edge_compare(const void *a, const void *b)
{
    uintptr_t x = (uintptr_t)((const tl_edge *)a)->key, y = (uintptr_t)((const tl_edge *)b)->key;
    return (x > y) - (x < y);
}

static size_t tl_edge_first(const sh_tl_rows *rows, const void *key)
{
    size_t lo = 0, hi = rows->used;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if ((uintptr_t)rows->edges[mid].key < (uintptr_t)key) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static const unsigned char *tl_ptr(const unsigned char *p, unsigned offset)
{
    return *(const unsigned char *const *)(p + offset);
}

static const char *tl_string_at(const unsigned char *p, unsigned offset)
{
    return *(const char *const *)(p + offset);
}

/* Match both source and cooked resource spellings. A collision only causes
 * extra work. Ignore the extension and options as the model cooker does. */
static uint64_t tl_model_key(const char *name)
{
    const char *end, *dot = NULL;
    uint64_t h = 1469598103934665603ULL;
    if (!name || !*name) return 0;
    if (!_strnicmp(name, "cooked/model/", 13)) name += 13;
    else if (!_strnicmp(name, "generated/model/", 16)) name += 16;
    for (end = name; *end && *end != '$'; end++) {
        if (*end == '.') dot = end;
        if (*end == '/' || *end == '\\') dot = NULL;
    }
    if (dot) end = dot;
    while (name < end) {
        unsigned char c = (unsigned char)*name++;
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (c == '\\') c = '/';
        if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '/' && c != '.') c = '_';
        h = (h ^ c) * 1099511628211ULL;
    }
    return h | 1;
}

static void tl_row_models(tl_binding *b, const unsigned char *entry)
{
    /* The bounds path reads the resolved clip or looks up the current model by name. */
    b->clip = tl_ptr(entry, 0x328);
    b->render_key = tl_model_key(tl_string_at(entry, 0x1b0));
    b->clip_key = tl_model_key(tl_string_at(entry, 0x238));
}

static char *tl_own_string(const char *text)
{
    return text && strnlen_s(text, 8192) < 8192 ? _strdup(text) : NULL;
}

/* Keep only topology and ordering values. Every actual reparse invalidates all
 * derived content, even if the declaration's text or model name did not change.
 * This includes properties and borrowed model pointers rebuilt by the constructor. */
static int tl_capture_row(sh_tl_rows *rows, int index)
{
    const unsigned char *entry = rows->entries + (size_t)index * PAL_STRIDE;
    const unsigned char *record = tl_ptr(entry, ENTRY_RECORD_OFF);
    const unsigned char *d = tl_ptr(entry, 0);
    tl_binding *b = rows->bindings + index;
    const void *entity, *parent;
    if (!record || !d || !(b->target = tl_ptr(d, SEDEF_ENTITYDEF_OFF))) return 0;
    b->sedef = d;
    b->editor_parent = tl_ptr(d, 0x58);
    b->name = tl_own_string(tl_string_at(d, SEDEF_NAME_OFF));
    b->inherit = tl_own_string(tl_string_at(record, RECORD_INHERIT_OFF));
    b->cls = tl_own_string(tl_string_at(record, RECORD_CLASS_OFF));
    if (!b->name || !b->inherit || !b->cls) return 0;
    tl_row_models(b, entry);
    memcpy(b->tags, d + 0x80, sizeof b->tags); /* includes categoryNameTag at +0x94 */
    memcpy(&b->flags, d + 0x3cc, sizeof b->flags); /* picker and native input/output admission */
    if (!tl_add_edge(rows, d, NULL, index)) return 0;
    entity = b->target;
    for (int depth = 0; entity; depth++) {
        if (depth >= 128 || !rows->parent(entity, &parent) || !tl_add_edge(rows, entity, parent, index)) return 0;
        entity = parent;
    }
    return 1;
}

sh_tl_rows *sh_tl_rows_capture(void *palette, sh_tl_parent_fn parent)
{
    sh_tl_rows *rows;
    void *entries = NULL;
    int n;
    if (!palette || !parent || !sh_read_ptr((unsigned char *)palette + PAL_ENTRIES_OFF, &entries) || !entries ||
        !sh_read_i32((unsigned char *)palette + PAL_COUNT_OFF, &n) || n <= 0 || n > PAL_MAX) return NULL;
    rows = calloc(1, sizeof *rows);
    if (!rows) return NULL;
    rows->palette = palette;
    rows->entries = entries;
    rows->count = n;
    rows->parent = parent;
    rows->bindings = calloc((size_t)n, sizeof *rows->bindings);
    int complete = 0;
    __try {
        if (rows->bindings) {
            for (int i = 0; i < n; i++) if (!tl_capture_row(rows, i)) __leave;
            qsort(rows->edges, rows->used, sizeof *rows->edges, tl_edge_compare);
            complete = 1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { complete = 0; }
    if (!complete) { sh_tl_rows_free(rows); return NULL; }
    return rows;
}

static int tl_same_palette(const sh_tl_rows *rows, void *palette)
{
    void *entries;
    int n;
    return rows && rows->palette == palette && sh_read_ptr((unsigned char *)palette + PAL_ENTRIES_OFF, &entries) &&
           entries == rows->entries && sh_read_i32((unsigned char *)palette + PAL_COUNT_OFF, &n) && n == rows->count;
}

int sh_tl_rows_mark(sh_tl_rows *rows, void *palette, const void *decl, int editor_decl)
{
    if (!decl || !tl_same_palette(rows, palette)) return -1;
    size_t i = tl_edge_first(rows, decl);
    if (i == rows->used || rows->edges[i].key != decl) return editor_decl ? -1 : 0;
    for (; i < rows->used && rows->edges[i].key == decl; i++) {
        tl_binding *b = rows->bindings + rows->edges[i].index;
        if (!b->dirty) { b->dirty = 1; rows->dirty++; }
    }
    return 1;
}

int sh_tl_rows_mark_model(sh_tl_rows *rows, void *palette, const void *model, const char *name, const char *request)
{
    uint64_t key = tl_model_key(name), alias = tl_model_key(request);
    int marked = 0;
    if (!tl_same_palette(rows, palette) || (!key && !alias)) return -1;
    for (int i = 0; i < rows->count; i++) {
        tl_binding *b = rows->bindings + i;
        if ((model && model == b->clip) || (key && (key == b->render_key || key == b->clip_key)) ||
            (alias && (alias == b->render_key || alias == b->clip_key))) {
            if (!b->dirty) { b->dirty = 1; rows->dirty++; }
            marked = 1;
        }
    }
    return marked;
}

static int tl_same_record(const tl_binding *b, const unsigned char *entry)
{
    const unsigned char *record = tl_ptr(entry, ENTRY_RECORD_OFF);
    return record && tl_ptr(entry, 0) == b->sedef &&
           tl_string_at(record, RECORD_INHERIT_OFF) && tl_string_at(record, RECORD_CLASS_OFF) &&
           !strcmp(tl_string_at(record, RECORD_INHERIT_OFF), b->inherit) &&
           !strcmp(tl_string_at(record, RECORD_CLASS_OFF), b->cls);
}

/* The native picker partitions rows in place. Find this pass's destinations
 * by sedef, preserving the live order, duplicate inherit precedence and selection. */
static int tl_resolve_slots(sh_tl_rows *rows, sh_tl_admit_fn admit)
{
    for (int i = 0; i < rows->count; i++) rows->bindings[i].slot = -1;
    for (int i = 0; i < rows->count; i++) {
        const unsigned char *entry = rows->entries + (size_t)i * PAL_STRIDE;
        const unsigned char *d = tl_ptr(entry, 0);
        size_t first = tl_edge_first(rows, d);
        if (first >= rows->used || rows->edges[first].key != d) return 0;
        tl_binding *b = rows->bindings + rows->edges[first].index;
        if (b->sedef != d || b->slot >= 0) return 0;
        b->slot = i;
        if (!b->dirty) continue;
        if (!admit || !admit(d, b->name, b->inherit) || tl_ptr(d, SEDEF_ENTITYDEF_OFF) != b->target ||
            tl_ptr(d, 0x58) != b->editor_parent || memcmp(b->tags, d + 0x80, sizeof b->tags) ||
            memcmp(&b->flags, d + 0x3cc, sizeof b->flags) || !tl_same_record(b, entry)) return 0;
        const void *entity = b->target;
        while (entity) {
            const void *parent;
            size_t edge = tl_edge_first(rows, entity);
            if (edge >= rows->used || rows->edges[edge].key != entity || !rows->parent(entity, &parent) ||
                rows->edges[edge].parent != parent) return 0;
            entity = parent;
        }
    }
    return 1;
}

int sh_tl_rows_apply(sh_tl_rows *rows, void *palette, const sh_tl_row_ops *ops, sh_tl_admit_fn admit)
{
    int built = 0, result = 0, expected;
    unsigned char *temps;
    if (!tl_same_palette(rows, palette) || !rows->dirty || !ops || !admit ||
        !ops->construct || !ops->assign || !ops->destroy) return 0;
    expected = rows->dirty;
    temps = calloc((size_t)expected, PAL_STRIDE);
    if (!temps) return 0;
    __try {
        __try {
            if (!tl_resolve_slots(rows, admit)) __leave;
            for (int i = 0; i < rows->count; i++) {
                tl_binding *b = rows->bindings + i;
                if (!b->dirty) continue;
                if (built >= expected) __leave;
                unsigned char *temp = temps + (size_t)built * PAL_STRIDE;
                if (ops->construct(temp, b->sedef) != temp) __leave;
                ++built;
                if (!tl_same_record(b, temp)) __leave;
            }
            if (!tl_same_palette(rows, palette) || built != rows->dirty) __leave;
            int next = 0;
            for (int i = 0; i < rows->count; i++) {
                tl_binding *b = rows->bindings + i;
                if (!b->dirty) continue;
                unsigned char *dest = rows->entries + (size_t)b->slot * PAL_STRIDE;
                if (tl_ptr(dest, 0) != b->sedef) __leave;
                ops->assign(dest, temps + (size_t)next++ * PAL_STRIDE);
                tl_row_models(b, dest);
            }
            for (int i = 0; i < rows->count; i++) rows->bindings[i].dirty = 0;
            result = built;
            rows->dirty = 0;
        } __finally {
            /* Assignment transfers the old prototype and owned lists to the temporary. */
            while (built > 0) ops->destroy(temps + (size_t)--built * PAL_STRIDE);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { result = 0; }
    free(temps);
    return result;
}

/* The picker can partition the rows, so neither their order nor the visible
 * end is a declaration index. Match the whole roster by identity. Consume
 * each old slot once and reject any withdrawal, substitution or shared key. */
#define TL_BATCH_MAX 32
static int tl_additions(sh_tl_rows *rows, void *const *decls, int count,
                        unsigned char (*admit)(void *), const unsigned char **add)
{
    int matched = 0, n = 0;
    if (!tl_resolve_slots(rows, NULL)) return 0; /* clean bindings only */
    for (int i = 0; i < count; i++) {
        const unsigned char *d = decls[i];
        if (!d) return 0;
        if (!admit(decls[i])) continue;
        size_t edge = tl_edge_first(rows, d);
        const char *name = tl_string_at(d, SEDEF_NAME_OFF);
        const void *target = tl_ptr(d, SEDEF_ENTITYDEF_OFF);
        if (!name || !target) return 0;
        if (edge < rows->used && rows->edges[edge].key == d) {
            tl_binding *b = rows->bindings + rows->edges[edge].index;
            if (b->sedef != d || b->slot < 0 || b->target != target || strcmp(b->name, name) ||
                b->editor_parent != tl_ptr(d, 0x58) || memcmp(b->tags, d + 0x80, sizeof b->tags) ||
                memcmp(&b->flags, d + 0x3cc, sizeof b->flags)) return 0;
            /* Timeline patches its own prototype after the build. Keep it. */
            if (strcmp(name, SH_TL_TILE_SEDEF) &&
                !tl_same_record(b, rows->entries + (size_t)b->slot * PAL_STRIDE)) return 0;
            b->slot = -1;
            ++matched;
            continue;
        }
        if (n == TL_BATCH_MAX || _strnicmp(name, "mods/", 5)) return 0;
        edge = tl_edge_first(rows, target);
        if (edge < rows->used && rows->edges[edge].key == target) return 0;
        for (int k = 0; k < n; k++)
            if (tl_ptr(add[k], SEDEF_ENTITYDEF_OFF) == target ||
                !_stricmp(name, tl_string_at(add[k], SEDEF_NAME_OFF))) return 0;
        add[n++] = d;
    }
    return matched == rows->count ? n : 0;
}

int sh_tl_rows_extend(sh_tl_rows *rows, void *palette, const sh_tl_row_ops *ops,
                      void *const *decls, int count, unsigned char (*admit)(void *),
                      sh_tl_admit_fn check, void (*sort)(void *))
{
    const unsigned char *add[TL_BATCH_MAX];
    unsigned char *p = palette, *temps = NULL;
    int built = 0, done = 0;
    if (!tl_same_palette(rows, palette) || rows->dirty || !ops || !ops->construct || !ops->destroy ||
        !ops->insert || !ops->headings || !decls || count <= rows->count || count > PAL_MAX ||
        !admit || !check || !sort) return 0;
    __try {
        __try {
            int n = tl_additions(rows, decls, count, admit, add);
            if (!n || !(temps = calloc((size_t)n, PAL_STRIDE))) __leave;
            for (int i = 0; i < n; ++i) {
                unsigned char *temp = temps + (size_t)i * PAL_STRIDE;
                if (ops->construct(temp, add[i]) != temp) __leave;
                ++built;
                const unsigned char *record = tl_ptr(temp, ENTRY_RECORD_OFF);
                if (tl_ptr(temp, 0) != add[i] || !record || !tl_string_at(record, RECORD_INHERIT_OFF) ||
                    !check(add[i], tl_string_at(add[i], SEDEF_NAME_OFF), tl_string_at(record, RECORD_INHERIT_OFF)))
                    __leave;
            }
            if (rows->dirty || !tl_same_palette(rows, palette)) __leave;
            /* SnapPaletteBuild resets the filter, inserts into constructed
             * storage, sorts the full range and recreates the heading lists.
             * Insert can grow the native list. Never retain its old base. */
            *(int *)(p + 8) = 0;
            for (int i = 0; i < n; ++i) {
                int index = rows->count + i;
                void *slot = ops->insert(p + PAL_ENTRIES_OFF, index, temps + (size_t)i * PAL_STRIDE);
                if (*(int *)(p + PAL_COUNT_OFF) != index + 1 ||
                    slot != tl_ptr(p, PAL_ENTRIES_OFF) + (size_t)index * PAL_STRIDE || tl_ptr(slot, 0) != add[i])
                    __leave;
            }
            unsigned char *end = *(unsigned char **)(p + PAL_ENTRIES_OFF) + (size_t)(rows->count + n) * PAL_STRIDE;
            *(unsigned char **)(p + 0x28) = end;
            sort(palette);
            unsigned char context[8] = {0};
            ops->headings(palette, 0, 0, context);
            done = n;
        } __finally {
            while (built) ops->destroy(temps + (size_t)--built * PAL_STRIDE);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { done = 0; }
    free(temps);
    return done;
}
