/* Explorer output in Mods > Files. The archive is a dot folder inside the
 * selected local mod, so the builder ignores it and the Files view can restore it. */
#define MU_MESH_STORE ".archived-meshes/"
#define MU_MESH_ACTIVE "meshes/"

/* Only the exact flat label + 24 hex digest format written by xo_save_locked.
 * The digest is checked against the live bytes again before any move. */
static const char *mu_mesh_digest(const char *path, int archived)
{
    const char *prefix = archived ? MU_MESH_STORE : MU_MESH_ACTIVE;
    if (strncmp(path, prefix, strlen(prefix))) return NULL;
    const char *name = path + strlen(prefix), *hash = strrchr(name, '_');
    if (!hash || hash == name || hash - name > 16 || strlen(hash + 1) != 31 ||
        strcmp(hash + 25, ".bmodel") || strspn(hash + 1, "0123456789abcdef") != 24) return NULL;
    for (const char *p = name; p < hash; ++p)
        if (!(*p >= 'a' && *p <= 'z') && !(*p >= '0' && *p <= '9') && *p != '_') return NULL;
    return hash + 1;
}

typedef struct mu_mesh_use {
    char hash[25], salt[SH_SALT_LEN + 1], reason[512];
    char *map;
    size_t length;
    int open;
} mu_mesh_use;

/* The same identifier appears in the author path, placed alias and Toybox ID.
 * Looking for it also covers a serialized path with escaped separators. */
static int mu_mentions_mesh(const mu_mesh_use *use, const char *text, size_t len)
{
    if (!text || len < 24) return 0;
    for (size_t i = 0; i <= len - 24; i++)
        if (tolower((unsigned char)text[i]) == use->hash[0] && !_strnicmp(text + i, use->hash, 24)) return 1;
    return 0;
}

static void mu_mesh_saved(void *ctx, const char *id, const char *details, const char *text, size_t len)
{
    mu_mesh_use *u = ctx;
    if (u->reason[0] || !mu_mentions_mesh(u, text, len)) return;
    char *title = NULL;
    long long saved;
    mu_parse_details(details, &title, &saved);
    if (title) mu_drawn_text(title);
    _snprintf_s(u->reason, sizeof u->reason, _TRUNCATE, "A saved map uses this mesh (%s).", title && *title ? title : id);
    free(title);
}

static void mu_mesh_raw(void *ctx, const char *path, const char *text, size_t len)
{
    mu_mesh_use *u = ctx;
    if (!u->reason[0] && mu_mentions_mesh(u, text, len))
        _snprintf_s(u->reason, sizeof u->reason, _TRUNCATE, "A local rawmap uses this mesh (%s).", path);
}

static void mu_mesh_prefab(void *ctx, const char *path, const sh_modmanifest_list *rows)
{
    mu_mesh_use *u = ctx;
    /* A library prefab may name only a mod, so do not assume its mesh is unused. */
    if (!u->reason[0] && mu_uses(rows, u->salt))
        _snprintf_s(u->reason, sizeof u->reason, _TRUNCATE,
                    "A prefab references this mod (%s). Its exact mesh use is unknown.", path);
}

static int mu_mesh_capture(void *ctx)
{
    mu_mesh_use *u = ctx;
    const sh_modui_engine *engine = mu_engine();
    if (!mu_on_main()) return 0;
    if (mu_busy(u->reason, sizeof u->reason)) return 0;
    u->open = engine->map_json ? engine->map_json(&u->map, &u->length) : -1;
    return u->open == 0 || (u->open > 0 && u->map && u->length);
}

static int mu_mesh_clear(mu_mesh_use *u, sh_mods_call *call)
{
    size_t bad = 0;
    int safe = sh_saved_maps_with_details(mu_mesh_saved, u, &bad) >= 0 && !bad &&
               !sh_cache_each_rawmap(mu_mesh_raw, u) && sh_cache_each_prefab(mu_mesh_prefab, u);
    if (!safe && !u->reason[0])
        strcpy_s(u->reason, sizeof u->reason, "Some maps or prefabs could not be checked. Keep the mesh for now.");
    if (u->reason[0]) return 0;
    int ran = mu_on_main() ? mu_mesh_capture(u) : call && call->capture && call->capture(mu_mesh_capture, u);
    if (!ran && !u->reason[0])
        strcpy_s(u->reason, sizeof u->reason, "The editor is busy. Finish placement, then check again.");
    if (ran && u->open && mu_mentions_mesh(u, u->map, u->length))
        strcpy_s(u->reason, sizeof u->reason, "The open map uses this mesh. Remove its placements and save the map first.");
    if (u->map) HeapFree(GetProcessHeap(), 0, u->map);
    return ran && !u->reason[0];
}

static int mu_mesh_build(const sh_ms_entry *e)
{
    mu_stock stock = {0};
    sh_mb_resolver resolver = {mu_stock_exists, &stock};
    sh_mb_bundle bundle = {0};
    char *cause = NULL;
    int ok = sh_mb_build(e->folder, NULL, &resolver, &bundle) &&
             !strcmp(e->salt, bundle.id) && sh_mb_write(&bundle, e->folder, &cause);
    if (ok) sh_ms_note_build(e->folder, &bundle);
    free(cause);
    sh_mb_free(&bundle);
    return ok;
}

/* Work from enumerated local folders only. Treat even generated files as
 * authored once changed. Never replace an existing copy on either side. */
static const char *mu_mesh_local(mu_mesh_use *u, const char *key, const char *path, int restore, int move,
                                 char **target)
{
    const char *reason = "The mod changed. Press Refresh and select its mesh again.";
    sh_ms_list list = {0};
    const sh_ms_entry *e;
    wchar_t *from = NULL, *to = NULL, *dir = NULL;
    char *src = NULL, *dst = NULL, *folder = NULL, hash[65];
    unsigned long long size;
    if (!sh_ms_enumerate(&list)) return reason;
    e = mu_entry_named(&list, key);
    if (!e || !sh_ms_entry_usable(e) || (u->salt[0] && strcmp(e->salt, u->salt))) goto done;
    strcpy_s(u->salt, sizeof u->salt, e->salt);
    if (!restore) {
        size_t len = 0;
        char *descriptor = sh_mb_read_unit_source(&e->bundle, e->folder, &len);
        if (!descriptor) goto done;
        int needed = mu_mentions_mesh(u, descriptor, len);
        free(descriptor);
        if (needed) { reason = "This mod references the mesh in mod.json."; goto done; }
        int built = 0;
        for (size_t i = 0; i < e->bundle.file_count; ++i) {
            const sh_mb_file *f = &e->bundle.files[i];
            if (f->stock || f->absent) continue;
            if (!strcmp(f->path, path)) {
                built = f->cls == SH_MB_CLASS_ADD && !strncmp(f->blob, u->hash, 24) &&
                        sh_ma_static_model_alias(f->request) != NULL;
                continue;
            }
            if (!mu_text_kind(f->path)) continue;
            char *file = sh_mb_payload_path(e->folder, f->path);
            size_t n = 0;
            unsigned char *text = file ? sh_mb_read_file(file, 32u << 20, &n) : NULL;
            free(file);
            if (!text) { reason = "A mod file could not be checked. Refresh the mod and try again."; goto done; }
            int used = mu_mentions_mesh(u, (char *)text, n);
            free(text);
            if (used) {
                _snprintf_s(u->reason, sizeof u->reason, _TRUNCATE, "This mod references the mesh in %s.", f->path);
                reason = u->reason;
                goto done;
            }
        }
        if (!built) goto done;
    }
    const char *leaf = strchr(path, '/') + 1;
    const char *dest = restore ? "meshes" : ".archived-meshes";
    folder = sh_textf("%s\\%s", e->folder, restore ? ".archived-meshes" : "meshes");
    dir = folder ? sh_mb_wpath(folder) : NULL;
    if (!dir) goto done;
    DWORD attr = GetFileAttributesW(dir);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY) ||
        (attr & FILE_ATTRIBUTE_REPARSE_POINT)) goto done;
    src = sh_textf("%s\\%s", folder, leaf);
    from = src ? sh_mb_wpath(src) : NULL;
    if (!from) goto done;
    attr = GetFileAttributesW(from);
    reason = "The extracted mesh was edited or moved. Refresh the mod and check its files.";
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        !sh_mb_sha256_file(src, &size, hash) || strncmp(hash, u->hash, 24)) goto done;
    if (!move) { reason = NULL; goto done; }
    free(folder); free(dir);
    folder = sh_textf("%s\\%s", e->folder, dest);
    dir = folder ? sh_mb_wpath(folder) : NULL;
    reason = "The destination folder could not be opened. Check that it is writable and is not a link.";
    if (!dir || (!CreateDirectoryW(dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)) goto done;
    attr = GetFileAttributesW(dir);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY) ||
        (attr & FILE_ATTRIBUTE_REPARSE_POINT)) goto done;
    dst = sh_textf("%s\\%s", folder, leaf);
    to = dst ? sh_mb_wpath(dst) : NULL;
    *target = sh_textf("%s/%s", dest, leaf);
    reason = "The mesh could not be moved. Check for another copy or a locked file.";
    if (!to || !*target || !MoveFileExW(from, to, MOVEFILE_WRITE_THROUGH)) goto done;
    /* A failed rebuild must leave the old mesh usable. Never overwrite a file
     * created concurrently, even when reversing the move. */
    if (!mu_mesh_build(e)) {
        reason = MoveFileExW(to, from, MOVEFILE_WRITE_THROUGH)
            ? "The mod could not be rebuilt. The move was undone. Press Refresh and check the mod."
            : "The mod could not be rebuilt. Check meshes and .archived-meshes, then press Refresh.";
        goto done;
    }
    reason = NULL;
done:
    sh_ms_list_free(&list);
    free(src); free(dst); free(folder);
    free(from); free(to); free(dir);
    return reason;
}

static int mu_mesh(sh_mods_call *call, const char *arg)
{
    const int action = SH_MODS_ACT_MESH;
    const char *tab = arg ? strchr(arg, '\t') : NULL;
    const char *path = tab ? strchr(tab + 1, '\t') : NULL;
    int restore = tab && tab - arg == 7 && !strncmp(arg, "restore", 7);
    int check = tab && tab - arg == 5 && !strncmp(arg, "check", 5);
    int archive = tab && tab - arg == 7 && !strncmp(arg, "archive", 7);
    const char *digest = path ? mu_mesh_digest(++path, restore) : NULL;
    if ((!check && !archive && !restore) || !digest || path <= tab + 2)
        return mu_simple_result(action, 0, "Select an extracted mesh first.");
    char *key = sh_textn(tab + 1, path - tab - 2), *target = NULL;
    if (!key) return -1;
    mu_mesh_use use = {0};
    memcpy(use.hash, digest, 24);
    const char *reason = NULL;
    int moved = 0;
    mu_buf extra = {0};
    if (!restore) {
        reason = mu_mesh_local(&use, key, path, 0, 0, &target);
        if (!reason && !mu_mesh_clear(&use, call)) reason = use.reason;
    }
    if (!check && !reason) {
        modlibrary_lock();
        __try {
            reason = mu_mesh_local(&use, key, path, restore, 1, &target);
        } __finally {
            modlibrary_unlock();
        }
        if (!reason) {
            moved = 1;
            mu_catalog_invalidate();
            sh_modscope_note_changed();
        }
    }
    mu_kstr(&extra, "key", key, 0);
    mu_kstr(&extra, "path", path, 0);
    if (moved) mu_kstr(&extra, "target", target, 0);
    if (check && !reason) mu_kbool(&extra, "canArchive", 1, 0);
    free(target);
    free(key);
    return mu_file_result(call, action, reason == NULL, reason ? reason :
        check ? "No reference found in this mod or the checked maps and prefabs." :
        restore ? "Restored the mesh to the mod." : "Mesh archived. Restore it from Files under .archived-meshes.",
        &extra, moved);
}
