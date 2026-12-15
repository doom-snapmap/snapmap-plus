/* An owned tile produces the same native row as a file in decls/snapeditorentitydef/. */
static const char *mb_tile_string(const mpj *v, const char *key)
{
    const mpj *item = mpj_get(v, key);
    return item && item->type == MPJ_STR && item->len == strlen(item->text) ? item->text : NULL;
}

static int mb_tile_set(sh_dt *tree, sh_dt_node *parent, const char *key, const char *value, int string_id, int *changed)
{
    char *quoted;
    int ok;
    if (!value) return 1;
    quoted = sh_textf("\"%s%s\"", string_id && _strnicmp(value, "#str_", 5) ? "#str_" : "", value);
    sh_dt_node *old = sh_dt_child(parent, key);
    if (old && old->val && quoted && old->val_n == strlen(quoted) && !memcmp(old->val, quoted, old->val_n)) {
        free(quoted); return 1;
    }
    *changed = 1;
    ok = quoted && sh_dt_assign_scalar(tree, parent, key, quoted);
    free(quoted);
    return ok;
}

/* Check every component so a template cannot leave the author folder through a junction. */
static char *mb_tile_template(const wchar_t *root, const char *rel, size_t *size)
{
    wchar_t *path, *p;
    DWORD attr;
    char *text = NULL;
    if (strncmp(rel, "editor/templates/", 17) || !mb_ends(rel, ".decl") || !sh_mb_check_request(rel, NULL)) return NULL;
    path = mb_file_wpath(root, rel);
    if (!path) return NULL;
    for (p = path + wcslen(root) + 1; ; p++) {
        wchar_t c = *p;
        if (c && c != L'\\') continue;
        *p = 0;
        attr = GetFileAttributesW(path);
        *p = c;
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) break;
        if (!c) {
            if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) text = (char *)mb_read_wfile(path, MB_ANY_SIZE, size);
            break;
        }
        if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) break;
    }
    free(path);
    return text;
}

static int mb_tile_fields(const mpj *tile, const char *id, char **cause)
{
    const int owned = mpj_get(tile, "entity") != NULL;
    if (!sh_editor_id_valid(id)) return mb_cause(cause, "invalid editor tile ID %s", id);
    for (int i = 0; i < tile->n; i++) {
        const char *key = tile->keys[i], *v = mb_tile_string(tile, key);
        int token = !strcmp(key, "title") || !strcmp(key, "description") || !strcmp(key, "tab");
        if (!strcmp(key, "order")) {
            const mpj *order = tile->items[i];
            if (order->type != MPJ_NUM || !mpj_is_plain_int(order->text, order->len) ||
                _strtoi64(order->text, NULL, 10) < INT32_MIN || _strtoi64(order->text, NULL, 10) > INT32_MAX)
                return mb_cause(cause, "editor tile %s needs a signed integer order", id);
            continue;
        }
        if (!token && strcmp(key, "icon") && (!owned ||
            (strcmp(key, "entity") && strcmp(key, "base") && strcmp(key, "template") && strcmp(key, "fx"))))
            return mb_cause(cause, "editor tile %s: unexpected field %s", id, key);
        if (!v || !*v || (token ? !sh_editor_id_valid(!_strnicmp(v, "#str_", 5) ? v + 5 : v) :
               !sh_mb_check_request(v, NULL)))
            return mb_cause(cause, "editor tile %s needs a valid %s", id, key);
    }
    return 1;
}

static sh_dt *mb_tile_decl(mb_walk *w, const char *type, const char *name)
{
    char *engine = sh_ma_engine_name(w->b->id, name, strlen(name)), *request = NULL;
    sh_dt *tree = NULL;
    if (sh_mb_need_requests(type, engine ? engine : name, &request, 1)) {
        const sh_mb_file *file = mb_file_at(w->b, request);
        size_t len = 0;
        if (file && !file->stock) {
            wchar_t *path = sh_mb_payload_wpath(w->root, file->path);
            unsigned char *text = path ? mb_read_wfile(path, MB_ANY_SIZE, &len) : NULL;
            if (text) tree = sh_dt_parse((char *)text, len, NULL, 0);
            free(path); free(text);
        } else {
            char sha[SH_MB_HASH_HEX + 1];
            unsigned long long size;
            unsigned char *text = NULL;
            if (sh_mb_stock_identify(request, sha, &size) == SH_MB_STOCK_OK &&
                sh_mb_stock_read(request, sha, &text, &len, request, NULL) == SH_MB_STOCK_OK) {
                tree = sh_dt_parse((char *)text, len, NULL, 0);
                HeapFree(GetProcessHeap(), 0, text);
            }
        }
    }
    free(engine); free(request);
    return tree;
}

/* The editor reads every inherited binding when the mapper opens Properties. */
static int mb_tile_parent_sheets(mb_walk *w, sh_dt *tree, mb_names *seen)
{
    sh_dt_node *inherit = sh_dt_child(sh_dt_root(tree), "inherit");
    if (!inherit) return 1;
    if (!inherit->val || inherit->val_n < 3 || inherit->val[0] != '"') return 0;
    char *name = sh_textn(inherit->val + 1, inherit->val_n - 2);
    if (!name) return 0;
    size_t before = seen->n;
    mb_names_add(seen, name);
    sh_dt *base = seen->n > before ? mb_tile_decl(w, "snapEditorEntityDef", name) : NULL;
    free(name);
    int ok = base && mb_tile_parent_sheets(w, base, seen) && sh_editor_sheets_inherit(tree, base) >= 0;
    sh_dt_free(base);
    return ok;
}

static int mb_tile_prop_sheets(mb_walk *w, sh_dt *tree, sh_dt_node *edit, const char *id, int *changed, char **cause)
{
    static const struct { const char *path, *replacement; } fields[] = {
#include "mod_spawner_prop_fields.inc"
    };
    mb_names seen = {0};
    int ok = mb_tile_parent_sheets(w, tree, &seen);
    mb_names_free(&seen);
    if (!ok) return mb_cause(cause, "Tile %s needs a readable base for its pickup properties. Check its template inheritance.", id);
    sh_dt_node *pages = sh_dt_child(edit, "propertySheets");
    for (int p = 0; pages && p < pages->nkids; ++p) {
        sh_dt_node *props = sh_dt_child(pages->kids[p], "properties");
        for (int i = props ? props->nkids - 1 : -1; i >= 0; --i) {
            sh_dt_node *property = props->kids[i], *path = sh_dt_child(property, "path");
            if (!path || !path->val || path->val_n < 3 || path->val[0] != '"') continue;
            const char *start = path->val + 1, *replacement = NULL;
            size_t n = path->val_n - 2;
            int incompatible = 0;
            for (size_t f = 0; f < sizeof fields / sizeof *fields; ++f) {
                size_t len = strlen(fields[f].path);
                if (len > n || _strnicmp(start, fields[f].path, len)) continue;
                if (len == n) { incompatible = 1; replacement = fields[f].replacement; break; }
                if (start[len] == '.' || start[len] == '[') incompatible = 1;
            }
            if (!incompatible) continue;
            if (replacement) {
                if (!mb_tile_set(tree, property, "path", replacement, 0, changed)) return 0;
            } else {
                if (!props->list || props->num_delta)
                    return mb_cause(cause, "Tile %s has a sparse pickup property without a matching base.", id);
                sh_dt_remove_child(props, i);
                *changed = 1;
            }
            mb_warn(w->b, "Tile %s: the pickup %s the spawner property %.*s%s%s.", id,
                    replacement ? "stores" : "omits", (int)n, start, replacement ? " at " : "", replacement ? replacement : "");
        }
    }
    return 1;
}

static int mb_tile_prop_model(mb_walk *w, sh_dt *tree, sh_dt_node *edit, const char *entity, const char *id, int *changed, char **cause)
{
    sh_dt_node *alt = sh_dt_child(sh_dt_child(edit, "renderInfo"), "alternateRenderModelPath");
    static const char spawner[] = "\"renderModelToUse\"";
    static const char direct[] = "\"renderModelInfo.model\"";
    int copied = alt && alt->val && alt->val_n == sizeof spawner - 1 && !_strnicmp(alt->val, spawner, alt->val_n);
    if (!copied && !sh_dt_child(edit, "propertySheets") && !sh_dt_child(sh_dt_root(tree), "inherit")) return 1;
    mb_names seen = {0};
    int prop = 0, has_model = 0, ok = 1, class_known = 0, model_known = 0;
    char *next = mb_strdup(entity);
    while (next) {
        size_t count = seen.n;
        mb_names_add(&seen, next);
        sh_dt *definition = seen.n > count ? mb_tile_decl(w, "entityDef", next) : NULL;
        free(next); next = NULL;
        if (!definition) break;
        sh_dt_node *root = sh_dt_root(definition), *parent = sh_dt_child(root, "inherit");
        sh_dt_node *model = sh_dt_child(sh_dt_at(root, "edit/renderModelInfo"), "model"), *cls = sh_dt_child(root, "class");
        if (cls && !class_known) {
            class_known = 1;
            prop = cls->val && cls->val_n == sizeof("\"idProp2\"") - 1 && !_strnicmp(cls->val, "\"idProp2\"", cls->val_n);
        }
        if (model && !model_known) {
            model_known = 1;
            has_model = model->val && model->val_n > 2 && model->val[0] == '"';
        }
        if (!(class_known && (model_known || !prop)) && parent && parent->val && parent->val_n > 2 && parent->val[0] == '"')
            next = sh_textn(parent->val + 1, parent->val_n - 2);
        sh_dt_free(definition);
    }
    mb_names_free(&seen);
    if (prop && !mb_tile_prop_sheets(w, tree, edit, id, changed, cause)) return 0;
    if (prop && has_model && copied) {
        ok = sh_dt_set_value(tree, alt, direct, sizeof direct - 1);
        if (ok) {
            mb_warn(w->b, "Tile %s uses the placed prop's renderModelInfo.model. Its template names the spawner field renderModelToUse.", id);
            *changed = 1;
        }
    }
    return ok;
}

static int mb_tile_inspectors(mb_walk *w, sh_dt *tree, sh_dt_node *edit, const char *id, int *changed, char **cause)
{
    sh_dt_node *sheets = sh_dt_child(edit, "propertySheets");
    for (int s = 0; sheets && s < sheets->nkids; s++) {
        sh_dt_node *props = sh_dt_child(sheets->kids[s], "properties");
        for (int i = props ? props->nkids - 1 : -1; i >= 0; i--) {
            sh_dt_node *row = props->kids[i], *field = sh_dt_child(row, "inspector");
            if (!field || !field->val || field->val_n < 2 || field->val[0] != '"') continue;
            char *name = sh_textn(field->val + 1, field->val_n - 2);
            if (!name) return mb_cause(cause, "out of memory");
            char *engine = sh_ma_engine_name(w->b->id, name, strlen(name));
            int exists = mb_inspector_exists(w->b, w->r, engine ? engine : name);
            free(engine);
            if (exists == 0) {
                if (!props->list) {
                    /* An inherited sparse array keeps its previous slots. Only its last added slot can be
                     * dropped without shifting properties whose definitions belong to the base tile. */
                    sh_dt_node *num = sh_dt_child(props, "num");
                    char index[40], count[32], *end;
                    long n = num && num->val ? strtol(num->val, &end, 10) : 0;
                    if (n <= 0 || end != num->val + num->val_n) n = 0;
                    snprintf(index, sizeof index, "item[%ld]", n - 1);
                    if (n == 0 || strlen(index) != row->key_n || _strnicmp(index, row->key, row->key_n)) {
                        mb_cause(cause, "Tile %s names missing property inspector %s. Check the inspector path in its template.", id, name);
                        free(name);
                        return 0;
                    }
                    snprintf(count, sizeof count, "%ld", n - 1);
                    if (!sh_dt_set_value(tree, num, count, strlen(count))) { free(name); return 0; }
                }
                mb_warn(w->b, "Tile %s omits a property because inspector %s is missing. Check the inspector path in its template.", id, name);
                sh_dt_remove_child(props, i);
                *changed = 1;
            }
            free(name);
        }
    }
    return 1;
}

static int mb_tile_build(mb_walk *w, const char *id, const mpj *tile, char **cause)
{
    static const char empty[] = "{\n edit = { metaCategoryNameTag = \"#str_snapentity_metacategory_toybox\"; categoryNameTag = \"#str_sh_category_1\"; }\n}\n";
    const char *templ = mb_tile_string(tile, "template");
    const char *initial = mpj_get(tile, "base") ? "{ edit = { } }" : empty;
    char *native = NULL, *output = NULL, *logical = NULL;
    size_t size = strlen(initial), out_len = 0;
    char parse[SH_DT_CAUSE_CAP] = {0};
    wchar_t *dest = NULL, *plain = NULL;
    sh_dt *tree = NULL;
    sh_dt_node *edit;
    int ok = 0, changed = 0;
    if (!mb_tile_fields(tile, id, cause)) return 0;
    if (!mpj_get(tile, "entity")) return 1;
    if (templ && !(native = mb_tile_template(w->root, templ, &size))) {
        mb_cause(cause, "%s: cannot read %s as an editor/templates/ declaration", id, templ); goto done;
    }
    tree = sh_dt_parse(native ? native : initial, size, parse, sizeof parse);
    edit = tree ? sh_dt_at(sh_dt_root(tree), "edit") : NULL;
    if (!edit || !edit->block || !mb_tile_set(tree, sh_dt_root(tree), "inherit", mb_tile_string(tile, "base"), 0, &changed) ||
        !mb_tile_set(tree, edit, "entityDef", mb_tile_string(tile, "entity"), 0, &changed) ||
        !mb_tile_set(tree, edit, "displayNameTag", mb_tile_string(tile, "title"), 1, &changed) ||
        !mb_tile_set(tree, edit, "displayDescriptionTag", mb_tile_string(tile, "description"), 1, &changed) ||
        !mb_tile_set(tree, edit, "previewImage", mb_tile_string(tile, "icon"), 0, &changed)) {
        mb_cause(cause, "%s: invalid native editor template (%s)", id, *parse ? parse : "expected unique edit fields");
        goto done;
    }
    if (mpj_get(tile, "fx")) {
        sh_dt_node *fx = sh_dt_ensure_block(tree, edit, "fxInfo");
        if (!fx || !mb_tile_set(tree, fx, "fxDecl", mb_tile_string(tile, "fx"), 0, &changed) ||
            !mb_tile_set(tree, fx, "startCondition", "FX_NONE", 0, &changed)) {
            mb_cause(cause, "Tile %s needs one fxInfo block for its effect.", id);
            goto done;
        }
    }
    /* DOOM reads a row's inherited fields when it reaches edit. Appending
     * inherit afterwards loses the base flags, bounds and property sheets. */
    if (mpj_get(tile, "base")) {
        sh_dt_node *root = sh_dt_root(tree), *base = sh_dt_child(root, "inherit");
        int i;
        for (i = 1; i < root->nkids; ++i) {
            if (root->kids[i] != base) continue;
            memmove(root->kids + 1, root->kids, (size_t)i * sizeof *root->kids);
            root->kids[0] = base;
            changed = 1;
            break;
        }
    }
    if (!mb_tile_inspectors(w, tree, edit, id, &changed, cause)) goto done;
    if (!mb_tile_prop_model(w, tree, edit, mb_tile_string(tile, "entity"), id, &changed, cause)) goto done;
    if (native && !changed) { output = native; native = NULL; out_len = size; }
    else output = sh_dt_text(tree, &out_len);
    logical = sh_textf("decls/snapeditorentitydef/%s.decl", id);
    if (!logical || !output) goto done;
    mb_lower(logical);
    plain = mb_file_wpath(w->root, logical);
    if (!plain || GetFileAttributesW(plain) != INVALID_FILE_ATTRIBUTES) {
        mb_cause(cause, "%s and editor tile %s both define the same row", logical, id); goto done;
    }
    dest = mb_compiled_path(w->root, logical, 1);
    size_t previous_len = 0;
    unsigned char *previous = dest ? mb_read_wfile(dest, out_len, &previous_len) : NULL;
    int matches = previous && previous_len == out_len && !memcmp(previous, output, out_len);
    free(previous);
    if (!matches && (!dest || !mb_write_wfile(dest, output, out_len))) {
        mb_cause(cause, "could not write compiled editor tile %s", id); goto done;
    }
    mb_walk_file(w, logical, out_len);
    ok = 1;
done:
    sh_dt_free(tree); free(plain); free(dest); free(native); free(output); free(logical);
    if (!ok && cause && !*cause) mb_cause(cause, "out of memory");
    return ok;
}

void mb_editor_build(mb_walk *w, const char *source, size_t size)
{
    mpj *doc = mb_json_parse(source, size, NULL), *editor = mpj_get(doc, "editor"), *tiles = mpj_get(editor, "tiles");
    char *cause = NULL;
    for (int i = 0; tiles && i < tiles->n; i++)
        if (!mb_tile_build(w, tiles->keys[i], tiles->items[i], &cause)) {
            mb_error(w->b, "%s", cause ? cause : "out of memory"); break;
        }
    mpj_free(doc); free(cause);
}


static int mb_tile_hash_cmp(const void *left, const void *right)
{
    return strcmp((const char *)left, (const char *)right);
}

void mb_editor_prune(const wchar_t *root, const sh_mb_bundle *b)
{
    wchar_t *manifest = mb_manifest_path(root, 0), *pattern;
    WIN32_FIND_DATAW fd;
    HANDLE h;
    char (*active)[65] = NULL;
    size_t n = 0;
    if (!manifest) return;
    *wcsrchr(manifest, L'\\') = 0;
    pattern = mb_wjoin(manifest, L"tile-*.decl");
    h = pattern ? FindFirstFileW(pattern, &fd) : INVALID_HANDLE_VALUE;
    free(pattern);
    if (h == INVALID_HANDLE_VALUE) { free(manifest); return; }
    for (size_t i = 0; i < b->file_count; i++) {
        const char *rel = b->files[i].path;
        if (rel && !b->files[i].absent && !strncmp(rel, "decls/snapeditorentitydef/", 26)) {
            wchar_t *plain = mb_file_wpath(root, rel);
            if (!plain) goto done;
            if (GetFileAttributesW(plain) == INVALID_FILE_ATTRIBUTES) {
                if (!active) active = calloc(b->file_count, sizeof *active);
                if (!active) { free(plain); goto done; }
                sh_mb_sha256_hex(rel, strlen(rel), active[n++]);
            }
            free(plain);
        }
    }
    if (n > 1) qsort(active, n, sizeof *active, mb_tile_hash_cmp);
    do {
        char digest[65];
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (wcslen(fd.cFileName) != 74 || wcsspn(fd.cFileName + 5, L"0123456789abcdef") != 64) continue;
        for (size_t i = 0; i < 64; i++) digest[i] = (char)fd.cFileName[5+i];
        digest[64] = 0;
        if (!n || !bsearch(digest, active, n, sizeof *active, mb_tile_hash_cmp)) {
            wchar_t *file = mb_wjoin(manifest, fd.cFileName);
            if (file) DeleteFileW(file);
            free(file);
        }
    } while (FindNextFileW(h, &fd));
done:
    FindClose(h);
    free(manifest); free(active);
}
