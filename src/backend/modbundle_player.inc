/* Player source files lower to the existing format-2 catalogs before salting.
 * Only the resulting rows and their dependencies cross the unit boundary. */
#include "sdkparse.h"

typedef struct {
    const char *dir, *type, *catalog;
    const char *fields[4];
} mb_player_kind;

static const mb_player_kind mb_player_kinds[] = {
    { "skins", "player_skin", "player_skins", { "first_person", "third_person", "fallback" } },
    { "huds", "hud", "player_huds", { "script" } },
    { "crosshairs", "crosshair", "crosshairs", { "script", "material", "size" } },
    {0}
};

static int mb_player_row(mpj *root, const mb_player_kind *kind, const wchar_t *path, char *leaf, char **cause)
{
    size_t n = 0, stem = strspn(leaf, "abcdefghijklmnopqrstuvwxyz0123456789_-");
    mpj *list = mpj_get(root, kind->catalog), *row = NULL;
    char *text, why[512] = "";
    sdk_doc d;
    int ok = 0;
    if (!stem || _stricmp(leaf + stem, ".decl"))
        return mb_cause(cause, "player/%s/%s: use a-z, 0-9, _ or - followed by .decl", kind->dir, leaf);
    if (!list && mpj_set(root, kind->catalog, mpj_new(MPJ_ARR))) list = mpj_get(root, kind->catalog);
    if (!list) return mb_cause(cause, "out of memory");
    if (list->type != MPJ_ARR) return mb_cause(cause, "mod.json %s must be an array", kind->catalog);
    for (int i = 0; i < list->n; ++i) {
        const mpj *id = mpj_get(list->items[i], "id");
        if (id && id->type == MPJ_STR && id->len == stem && !memcmp(id->text, leaf, stem))
            return mb_cause(cause, "player/%s/%s: %s already defines this id. Keep one definition.",
                            kind->dir, leaf, kind->catalog);
    }
    text = (char *)mb_read_wfile(path, MB_ANY_SIZE, &n);
    if (!text) return mb_cause(cause, "Cannot read player/%s/%s", kind->dir, leaf);
    if (sdk_parse(leaf, text, n, &d, why, sizeof why) != 1) {
        free(text);
        return mb_cause(cause, "player/%s/%s", kind->dir, *why ? why : "out of memory");
    }
    const sdk_item *first = d.root->items;
    if (!d.root->count || first->count != 2 || !sdk_is(first->atoms, "type") || !sdk_is(first->atoms+1, kind->type)) {
        mb_cause(cause, "player/%s/%s: start with type %s", kind->dir, leaf, kind->type);
        goto done;
    }
    row = mpj_new(MPJ_OBJ);
    leaf[stem] = 0;
    if (!row || !mpj_set(row, "id", mpj_new_str(leaf))) goto done;
    for (size_t i = 1; i < d.root->count; ++i) {
        const sdk_item *item = first + i;
        const sdk_atom *key = item->atoms, *value = key + 1;
        const char *field = sdk_is(key, "name") ? "name" : sdk_is(key, "description") ? "description" : NULL;
        for (int j = 0; kind->fields[j]; ++j)
            if (sdk_is(key, kind->fields[j])) field = kind->fields[j];
        if (!field || mpj_get(row, field) || item->count != 2 || value->game) {
            mb_cause(cause, "player/%s/%s.decl line %zu: check '%.*s'. Use each %s field once with one local value.",
                     kind->dir, leaf, item->line, (int)key->n, key->p, kind->type);
            goto done;
        }
        if (!strcmp(field, "size")) {
            if (value->kind != SDK_A_NUMBER || !(value->num > 0 && value->num <= 65535)) {
                mb_cause(cause, "player/%s/%s.decl line %zu: size needs a positive pixel count up to 65535",
                         kind->dir, leaf, item->line);
                goto done;
            }
            if (!mpj_set(row, field, value->num == (int)value->num ? mpj_new_int((int)value->num) : mpj_new_float(value->num))) goto done;
        } else {
            if ((value->kind != SDK_A_STRING && value->kind != SDK_A_WORD) || !value->n ||
                memchr(value->p, 0, value->n)) {
                mb_cause(cause, "player/%s/%s.decl line %zu: give %s a name or path",
                         kind->dir, leaf, item->line, field);
                goto done;
            }
            char *s = mb_strndup(value->p, value->n);
            int added = s && mpj_set(row, field, mpj_new_str(s));
            free(s);
            if (!added) goto done;
        }
    }
    if (!mpj_get(row, "name")) {
        mb_cause(cause, "player/%s/%s.decl: give this %s a name", kind->dir, leaf, kind->type);
        goto done;
    }
    ok = mpj_push(list, row);
    row = NULL;
done:
    if (!ok && cause && !*cause) mb_cause(cause, "out of memory");
    mpj_free(row);
    sdk_doc_free(&d);
    free(text);
    return ok;
}

static int mb_player_order(const void *a, const void *b)
{
    return strcmp(mpj_get(*(const mpj *const *)a, "id")->text, mpj_get(*(const mpj *const *)b, "id")->text);
}

static int mb_player_scan(mpj *root, const wchar_t *dir, const mb_player_kind *kind, char **cause)
{
    WIN32_FIND_DATAW fd;
    wchar_t *pattern = mb_wjoin(dir, L"*");
    if (!pattern) return mb_cause(cause, "out of memory");
    HANDLE h = FindFirstFileW(pattern, &fd);
    DWORD error = GetLastError();
    free(pattern);
    if (h == INVALID_HANDLE_VALUE)
        return error == ERROR_FILE_NOT_FOUND || mb_cause(cause, "Cannot read the player folder");
    const mpj *existing = kind ? mpj_get(root, kind->catalog) : NULL;
    int start = existing ? existing->n : 0, ok = 1;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        wchar_t *path = mb_wjoin(dir, fd.cFileName);
        char *leaf = sh_mb_utf8(fd.cFileName);
        int subdir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (!path || !leaf) ok = mb_cause(cause, "out of memory");
        else if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            ok = mb_cause(cause, "Use real files and folders under player/ instead of links");
        else if (kind && !subdir) ok = mb_player_row(root, kind, path, leaf, cause);
        else {
            const mb_player_kind *k = mb_player_kinds;
            while (k->dir && _stricmp(k->dir, leaf)) ++k;
            if (!kind && subdir && k->dir) ok = mb_player_scan(root, path, k, cause);
            else ok = mb_cause(cause, "Check %s under player/. Put .decl files directly in skins/, huds/ or crosshairs/.", leaf);
        }
        free(path);
        free(leaf);
    } while (ok && FindNextFileW(h, &fd));
    error = GetLastError();
    FindClose(h);
    if (ok && error != ERROR_NO_MORE_FILES) return mb_cause(cause, "Cannot finish reading the player folder");
    /* Preserve existing picker order and make the new rows independent of filesystem order. */
    mpj *list = kind ? mpj_get(root, kind->catalog) : NULL;
    if (ok && list && list->n > start + 1)
        qsort(list->items + start, list->n - start, sizeof *list->items, mb_player_order);
    return ok;
}

char *mb_editor_source(const wchar_t *folder, const char *source, size_t len, size_t *size, char **cause)
{
    char *base = mb_editor_modules(folder, source, len, size, cause);
    if (!folder || (cause && *cause)) return base;
    const wchar_t *const folders[] = { L"player", L"gameplay" };
    mpj *doc = NULL;
    mb_buf json = {0};
    for (size_t i = 0; i < sizeof folders / sizeof *folders; ++i) {
        wchar_t *dir = mb_wjoin(folder, folders[i]);
        if (!dir) { mb_cause(cause, "out of memory"); goto done; }
        DWORD attr = GetFileAttributesW(dir), error = GetLastError();
        if (attr == INVALID_FILE_ATTRIBUTES && (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)) {
            free(dir);
            continue;
        }
        if (!doc) doc = mb_json_parse(base ? base : source, base ? *size : len, cause);
        int ok = doc && doc->type == MPJ_OBJ && attr != INVALID_FILE_ATTRIBUTES &&
                 (attr & FILE_ATTRIBUTE_DIRECTORY) && !(attr & FILE_ATTRIBUTE_REPARSE_POINT) &&
                 (i ? mb_gameplay_add(doc, dir, cause) : mb_player_scan(doc, dir, NULL, cause));
        free(dir);
        if (!ok) {
            if (cause && !*cause) mb_cause(cause, "Check mod.json and use a real %s folder", i ? "gameplay" : "player");
            goto done;
        }
    }
    if (!doc) return base;
    if (!mb_json_canon(doc, &json, cause) || json.oom) {
        if (cause && !*cause) mb_cause(cause, "out of memory");
        free(json.p);
        json.p = NULL;
    } else *size = json.n;
done:
    mpj_free(doc);
    free(base);
    return json.p;
}
