#ifndef SNAPMAP_PLUS_TEST_CACHE_PATHS_H
#define SNAPMAP_PLUS_TEST_CACHE_PATHS_H

#include "mod_paths.h"
#include "heap_out.h"
#include "composition_path.h"

/* Fixtures sometimes use several independent stores below one temporary directory. */
static __inline const char *mt_cache_dir(const char *mods_root)
{
    static __declspec(thread) char path[HO_TEXT];
    if (!HOS(path, sh_mod_cache_dir(mods_root))) abort();
    return path;
}

/* The view of a row's composition (composition_path.h), or "" when the row has none. */
static __inline const char *mt_view(const char *mods_root, const char *hash)
{
    static __declspec(thread) char path[HO_TEXT];
    char *base = sh_textf("%s\\content\\served\\%s", mt_cache_dir(mods_root), hash);
    mpj *side = base ? sh_composition_side(base) : NULL;
    char *view = side ? sh_composition_view_path(base, side) : NULL;
    path[0] = 0;
    if (view && strlen(view) < sizeof path) strcpy_s(path, sizeof path, view);
    free(view);
    mpj_free(side);
    free(base);
    return path;
}

static __inline void mt_put_file(const char *path, const char *bytes, size_t len)
{
    wchar_t *w = sh_mb_wpath(path);   /* UTF-8, any length */
    FILE *f = w ? _wfopen(w, L"wb") : NULL;
    if (f) { fwrite(bytes, 1, len, f); fclose(f); }
    free(w);
}

static __inline void mt_make_dir(const char *path)
{
    wchar_t *w = sh_mb_wpath(path);
    if (w) CreateDirectoryW(w, NULL);
    free(w);
}

/* A folder holding a composition's build, for sh_mb_load_folder: its view's mod.json and build manifest written
 * out beside the cache's content (no file of the composition is there). A row with no composition gives the
 * row's own folder, which holds no build. */
static __inline const char *mt_composition(const char *mods_root, const char *hash)
{
    static __declspec(thread) char path[HO_TEXT];
    char *base = sh_textf("%s\\content\\served\\%s", mt_cache_dir(mods_root), hash);
    mpj *side = base ? sh_composition_side(base) : NULL;
    int ok;
    if (sh_composition_virtual(side)) {
        char *view_path = sh_composition_view_path(base, side), *dir, *file;
        sh_composition_view v;
        dir = sh_textf("%s\\content\\test-builds\\%s", mt_cache_dir(mods_root), hash);
        ok = dir && view_path && sh_composition_view_read(view_path, &v) && strlen(dir) < sizeof path;
        if (ok) {
            char *top = sh_textf("%s\\content\\test-builds", mt_cache_dir(mods_root)), *dot = sh_textf("%s\\.build", dir);
            CreateDirectoryA(top, NULL);
            CreateDirectoryA(dir, NULL);
            CreateDirectoryA(dot, NULL);
            if (v.mod) {
                file = sh_textf("%s\\mod.json", dir);
                mt_put_file(file, v.mod, v.mod_len);
                free(file);
                file = sh_textf("%s\\manifest.json", dot);
                mt_put_file(file, v.build, v.build_len);
                free(file);
            }
            strcpy_s(path, sizeof path, dir);
            free(top);
            free(dot);
            sh_composition_view_free(&v);
        }
        free(view_path);
        free(dir);
    } else ok = base && HOS(path, sh_text(base));
    mpj_free(side);
    free(base);
    if (!ok) abort();
    return path;
}

/* A fixture's bundle folder made the row's composition. `dir` is <cache>\content\served\<composition hash>, holding
 * what a mod folder holds (mod.json, the build manifest, the files at their own paths). A composition is a view
 * (composition_path.h), so the folder's mod.json and manifest become the row's view, each file that is there goes
 * into the blob store, and a sidecar names the view; the folder's files are left and are never read. A fixture may
 * give several files one made-up SHA-256: the second and later files of one are given their position, so every file
 * has a blob of its own and the first keeps the name other fixtures compare it by.
 * Returns 1 when `dir` is such a folder and is now a view, 0 when it is not one (nothing is written). */
static __inline int mt_folder_as_view(const char *dir)
{
    static LONG serial;
    const char *leaf = dir ? strrchr(dir, '\\') : NULL;
    char *text, *manifest = NULL, *dump = NULL, *path, generation[33];
    unsigned char *mod = NULL;
    size_t ml = 0, bl = 0, dl = 0, tl;
    mpj *build = NULL;
    const mpj *files, *salt;
    int i, k, ok = 0;
    if (!leaf || strlen(leaf + 1) != 64 || strspn(leaf + 1, "0123456789abcdef") != 64 ||
        leaf - dir < 15 || _strnicmp(leaf - 15, "\\content\\served", 15))
        return 0;
    path = sh_textf("%s\\mod.json", dir);
    mod = path ? sh_mb_read_file(path, (size_t)1 << 24, &ml) : NULL;
    free(path);
    manifest = sh_mb_read_manifest_file(dir, &bl);
    build = manifest ? mpj_parse(manifest, bl) : NULL;
    files = build ? mpj_get(build, "files") : NULL;
    salt = build ? mpj_get(build, "salt") : NULL;
    if (!mod || !build || !files || files->type != MPJ_ARR) goto done;
    for (i = 0; i < files->n; i++) {
        const mpj *fp = mpj_get(files->items[i], "path"), *sha = mpj_get(files->items[i], "sha256");
        char own[65], pos[5], *from, *blob, *p, *sub;
        unsigned char *bytes;
        size_t n = 0;
        if (!fp || fp->type != MPJ_STR || !sha || sha->type != MPJ_STR || strlen(sha->text) != 64) continue;
        from = sh_textf("%s\\%s", dir, fp->text);
        for (p = from; p && *p; p++) if (*p == '/') *p = '\\';
        bytes = from ? sh_mb_read_file(from, (size_t)1 << 28, &n) : NULL;
        free(from);
        if (!bytes) continue;   /* a file the fixture names and did not write has no blob */
        memcpy(own, sha->text, 65);
        for (k = 0; k < i; k++) {
            const mpj *earlier = mpj_get(files->items[k], "sha256");
            if (earlier && earlier->type == MPJ_STR && !strcmp(earlier->text, own)) break;
        }
        if (k < i) {
            _snprintf_s(pos, sizeof pos, _TRUNCATE, "%04x", (unsigned)i & 0xffffu);
            memcpy(own + 2, pos, 4);
        }
        blob = sh_composition_view_file(dir, own);
        sub = blob ? sh_text(blob) : NULL;
        if (sub && (p = strrchr(sub, '\\')) != NULL) {
            *p = 0;
            if ((p = strrchr(sub, '\\')) != NULL) { *p = 0; mt_make_dir(sub); *p = '\\'; }
            mt_make_dir(sub);
        }
        if (blob) mt_put_file(blob, (const char *)bytes, n);
        free(sub);
        free(blob);
        free(bytes);
        if (!mpj_set(files->items[i], "sha256", mpj_new_str(own))) goto done;
    }
    if (!(dump = mpj_dump(build, &dl))) goto done;
    _snprintf_s(generation, sizeof generation, _TRUNCATE, "%016lx%016lx", (unsigned long)GetCurrentProcessId(),
                (unsigned long)InterlockedIncrement(&serial));
    tl = ml + dl + 96;
    if ((text = (char *)malloc(tl)) != NULL) {
        size_t w = (size_t)_snprintf_s(text, tl, _TRUNCATE, "snapmap-plus view 1\nM %zu\n", ml);
        memcpy(text + w, mod, ml); w += ml;
        w += (size_t)_snprintf_s(text + w, tl - w, _TRUNCATE, "\nB %zu\n", dl);
        memcpy(text + w, dump, dl); w += dl;
        text[w++] = '\n';
        path = sh_textf("%s.v-%s", dir, generation);
        if (path) mt_put_file(path, text, w);
        free(path);
        free(text);
        text = sh_textf("{\"complete\":true,\"rules\":%d,\"salt\":\"%s\",\"generation\":\"%s\",\"virtual\":true,\"units\":[],"
                        "\"absent\":[]}", SH_MB_RULES, salt && salt->type == MPJ_STR ? salt->text : "", generation);
        path = sh_textf("%s.json", dir);
        if (text && path) { mt_put_file(path, text, strlen(text)); ok = 1; }
        free(path);
        free(text);
    }
done:
    mpj_free(build);
    free(dump);
    free(manifest);
    free(mod);
    return ok;
}

/* Take a row's composition away: its sidecar, so the cache composes the row anew. */
static __inline void mt_composition_drop(const char *mods_root, const char *hash)
{
    char *side = sh_textf("%s\\content\\served\\%s.json", mt_cache_dir(mods_root), hash);
    if (side) DeleteFileA(side);
    free(side);
}


/* The file a row's composition serves at `rel` (the mod's own path, either slash): its blob in the content cache or
 * the local file its view names, "mod.json" written out beside the view, and a path that does not exist when the
 * composition carries no file there or the row has no composition. */
static __inline const char *mt_composed(const char *mods_root, const char *hash, const char *rel)
{
    static __declspec(thread) char path[HO_TEXT];
    char *base = sh_textf("%s\\content\\served\\%s", mt_cache_dir(mods_root), hash), *out = NULL, *want = sh_text(rel), *p;
    mpj *side = base ? sh_composition_side(base) : NULL;
    if (!base || !want) abort();
    for (p = want; *p; p++) if (*p == '\\') *p = '/';
    if (sh_composition_virtual(side)) {
        char *view_path = sh_composition_view_path(base, side);
        sh_composition_view v;
        if (view_path && sh_composition_view_read(view_path, &v)) {
            if (v.mod && !strcmp(want, "mod.json")) {
                FILE *f = NULL;
                out = sh_textf("%s.mod.json", view_path);
                if (out && !fopen_s(&f, out, "wb") && f) { fwrite(v.mod, 1, v.mod_len, f); fclose(f); }
            } else if (v.build) {
                mpj *build = mpj_parse(v.build, v.build_len);
                const mpj *files = build ? mpj_get(build, "files") : NULL;
                int i;
                for (i = 0; !out && files && files->type == MPJ_ARR && i < files->n; i++) {
                    const mpj *fp = mpj_get(files->items[i], "path"), *sha = mpj_get(files->items[i], "sha256");
                    if (fp && fp->type == MPJ_STR && sha && sha->type == MPJ_STR && !_stricmp(fp->text, want))
                        out = sh_composition_view_file(base, sha->text);
                }
                mpj_free(build);
            }
            sh_composition_view_free(&v);
        }
        free(view_path);
        if (!out) out = sh_textf("%s\\not-carried\\%s", base, want);
    } else out = sh_textf("%s\\not-carried\\%s", base, want);
    for (p = out; p && *p; p++) if (*p == '/') *p = '\\';
    if (!out || strlen(out) >= sizeof path) abort();
    strcpy_s(path, sizeof path, out);
    mpj_free(side);
    free(out);
    free(want);
    free(base);
    return path;
}

#endif
