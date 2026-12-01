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
    FILE *f = NULL;
    if (!fopen_s(&f, path, "wb") && f) { fwrite(bytes, 1, len, f); fclose(f); }
}

/* A folder holding a composition's build, for sh_mb_load_folder: for a view, its mod.json and build manifest
 * written out beside the cache's content (no file of the composition is there); for an earlier cache's folder of
 * files, that folder. */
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
    } else ok = base && HOS(path, sh_composition_dir(base, side));
    mpj_free(side);
    free(base);
    if (!ok) abort();
    return path;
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
 * composition carries no file there (or, for an earlier cache's folder of files, the file in that folder). */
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
    } else {
        char *dir = sh_composition_dir(base, side);
        out = dir ? sh_textf("%s\\%s", dir, want) : NULL;
        free(dir);
    }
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
