/* Author-only JSON is folded before salting and before the campaign settings
 * plan. A release thus carries the same format-2 rows as an inline source. */
static mpj *mb_sidecar_object(const wchar_t *path, const char *label, char **cause)
{
    size_t size = 0;
    char *text = (char *)mb_read_wfile(path, MB_ANY_SIZE, &size), *why = NULL;
    mpj *obj = text ? mb_json_parse(text, size, &why) : NULL;
    if (!obj || obj->type != MPJ_OBJ) {
        mb_cause(cause, "Check the JSON object in %s (%s)", label, why ? why : "missing or invalid object");
        mpj_free(obj);
        obj = NULL;
    }
    free(why);
    free(text);
    return obj;
}

static int mb_recipe_add(mpj *doc, const wchar_t *dir, const wchar_t *path, char *key, char **cause)
{
    const size_t stem = strlen(key) - strlen(".source.json");
    if (!stem || strspn(key, "abcdefghijklmnopqrstuvwxyz0123456789_-") != stem)
        return mb_cause(cause, "Give map-modules/%s a lowercase module ID without subfolders", key);
    key[stem] = 0;
    char *label = sh_textf("map-modules/%s.source.json", key);
    char *decl = sh_textf("%s.decl", key);
    wchar_t *input = decl ? mb_file_wpath(dir, decl) : NULL;
    DWORD attr = input ? GetFileAttributesW(input) : INVALID_FILE_ATTRIBUTES;
    mpj *record = label ? mb_sidecar_object(path, label, cause) : NULL;
    mpj *manifest = mpj_get(doc, "module_sources"), *rows;
    int ok = 0;
    free(decl);
    free(input);
    if (!record) goto done;
    if (!manifest) {
        manifest = mb_editor_object(doc, "module_sources");
        if (!manifest || !mpj_set(manifest, "format", mpj_new_int(1)) ||
            !mb_editor_object(manifest, "modules")) goto done;
    }
    rows = mpj_get(manifest, "modules");
    const mpj *format = mpj_get(manifest, "format");
    if (!rows || rows->type != MPJ_OBJ || !mpj_is_num(format) || strcmp(format->text, "1")) {
        mb_cause(cause, "Use format 1 and a modules object in mod.json module_sources to combine it with %s", label);
        goto done;
    }
    for (int i = 0; i < rows->n; ++i) {
        if (!_stricmp(rows->keys[i], key)) {
            mb_cause(cause, "Keep the recipe for %s in either mod.json module_sources or %s, since both define it", key, label);
            goto done;
        }
    }
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
        mb_cause(cause, "Add map-modules/%s.decl beside %s", key, label);
        goto done;
    }
    const mpj *source = mpj_get(record, "source"), *recipe = mpj_get(record, "recipe");
    const mpj *resources = mpj_get(record, "resources"), *files = mpj_get(record, "files");
    if (!source || source->type != MPJ_STR || !source->len || !recipe || recipe->type != MPJ_OBJ || !recipe->n ||
        !resources || resources->type != MPJ_ARR || !files || files->type != MPJ_OBJ || !files->n) {
        mb_cause(cause, "Give %s a source name, recipe object, resources list and files with their digests", label);
        goto done;
    }
    ok = mpj_set(rows, key, record);
    record = NULL;
done:
    if (!ok && cause && !*cause) mb_cause(cause, "out of memory");
    free(label);
    mpj_free(record);
    return ok;
}

/* Preserve the original order of explicit registrations. Cooked packs may
 * share one file across several weapons or carry events for a scene. */
static int mb_carriers_add(mpj *doc, const mpj *rows, const char *label, char **cause)
{
    for (int i = 0; i < rows->n; ++i) {
        const char *key = rows->keys[i];
        const mpj *value = rows->items[i];
        int paths = !strcmp(key, "hands_subwebs") || !strcmp(key, "attachment_tags") || !strcmp(key, "animation_events");
        int fonts = !strcmp(key, "fonts");
        if (strlen(key) != rows->klens[i] ||
            (!paths && !fonts && strcmp(key, "companions") && strcmp(key, "scenes")))
            return mb_cause(cause, "Unknown key '%s' in %s. Use hands_subwebs, attachment_tags, animation_events, fonts, companions or scenes", key, label);
        if (mpj_get(doc, key))
            return mb_cause(cause, "Keep %s in either mod.json or %s, since both define it", key, label);
        if (value->type != (paths || fonts ? MPJ_ARR : MPJ_OBJ))
            return mb_cause(cause, "Give %s in %s %s", key, label, paths || fonts ? "a list" : "an object");
        for (int j = 0; paths && j < value->n; ++j) {
            const mpj *path = value->items[j];
            if (path->type != MPJ_STR || !path->len || strlen(path->text) != path->len)
                return mb_cause(cause, "Give %s entry %d in %s a nonempty path", key, j + 1, label);
        }
        if (!mpj_set(doc, key, mpj_clone(value))) return mb_cause(cause, "out of memory");
    }
    return 1;
}

static int mb_requirements_add(mpj *doc, const mpj *req, const char *label, char **cause)
{
    char *why = NULL, *checked = mb_requirements(req, &why);
    int ok = 0;
    if (!checked) {
        mb_cause(cause, "Check %s (%s)", label, why ? why : "invalid requirements");
        goto done;
    }
    mpj *target = mb_editor_object(doc, "requirements");
    if (!target) { mb_cause(cause, "Use an object for requirements in mod.json"); goto done; }
    for (int i = 0; i < req->n; ++i) {
        const mpj *group = req->items[i];
        mpj *into = mb_editor_object(target, req->keys[i]);
        if (!into) { mb_cause(cause, "Use an object for mod.json requirements.%s", req->keys[i]); goto done; }
        for (int j = 0; j < group->n; ++j) {
            const char *key = group->keys[j];
            for (int k = 0; k < into->n; ++k) {
                if (!_stricmp(key, into->keys[k])) {
                    mb_cause(cause, "Keep %s.%s in either mod.json requirements or %s, since both define it",
                             req->keys[i], key, label);
                    goto done;
                }
            }
            if (!mpj_set(into, key, mpj_clone(group->items[j]))) goto done;
        }
    }
    ok = 1;
done:
    if (!ok && cause && !*cause) mb_cause(cause, "out of memory");
    free(checked);
    free(why);
    return ok;
}

static int mb_gameplay_add(mpj *doc, const wchar_t *dir, char **cause)
{
    wchar_t *pattern = mb_wjoin(dir, L"*");
    if (!pattern) return mb_cause(cause, "out of memory");
    WIN32_FIND_DATAW data;
    HANDLE h = FindFirstFileW(pattern, &data);
    DWORD error = GetLastError();
    free(pattern);
    if (h == INVALID_HANDLE_VALUE)
        return error == ERROR_FILE_NOT_FOUND || mb_cause(cause, "Cannot list the gameplay folder");
    int ok = 1, seen = 0;
    do {
        if (!wcscmp(data.cFileName, L".") || !wcscmp(data.cFileName, L"..")) continue;
        int kind = !_wcsicmp(data.cFileName, L"requirements.json") ? 1 :
                   !_wcsicmp(data.cFileName, L"carriers.json") ? 2 : 0;
        if (!kind || (seen & kind) ||
            (data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
            ok = mb_cause(cause, "Use only regular requirements.json and carriers.json files in gameplay/");
            break;
        }
        seen |= kind;
        const char *label = kind == 1 ? "gameplay/requirements.json" : "gameplay/carriers.json";
        wchar_t *path = mb_wjoin(dir, data.cFileName);
        if (!path) { ok = mb_cause(cause, "out of memory"); break; }
        mpj *rows = mb_sidecar_object(path, label, cause);
        free(path);
        ok = rows && (kind == 1 ? mb_requirements_add(doc, rows, label, cause) : mb_carriers_add(doc, rows, label, cause));
        mpj_free(rows);
    } while (ok && FindNextFileW(h, &data));
    error = GetLastError();
    FindClose(h);
    if (ok && error != ERROR_NO_MORE_FILES) return mb_cause(cause, "Cannot finish reading the gameplay folder");
    return ok;
}
