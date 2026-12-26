/* modserve_test.c -- the installed-mod index and provider (modserve.c) against a fixture mods tree in a temporary
 * folder: admission and failure isolation, shadow conflicts, builds of one salt, compositions, lookups, provider
 * precedence, the registration plan and its runs through fake engine operations, bundle closure and rescan. */
#define WIN32_LEAN_AND_MEAN
#include "../src/backend/overrides_baked.h"
#include "../src/backend/editor_sheets.h"
#include "map_cvars.h"
#include "heap_out.h"
#include "../src/backend/render_reload.h"
#include "cache_paths.h"
#include <windows.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modserve.h"
#include "modauthor.h"
#include "modfont.h"
#include "decl_tree.h"
#include "modmanifest.h"
#include "modbundle.h"
#include "store_lock.h"
#include "modlibrary.h"
#include "stream_fixture.h"

void sh_modserve_test_cache(int enabled);
size_t sh_modserve_test_cache_bytes(void);
unsigned sh_modserve_test_parent_reads(void);
void sh_modserve_test_reset_registration(void);
void sh_modserve_test_reset_gates(void);
unsigned sh_modserve_test_gates_owned(void);

static int g_failed, g_index_bench;
#define CHECK(expr) do {                                                        \
    if (!(expr)) {                                                              \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                             \
    }                                                                           \
} while (0)

/* ------------------------------------------------------------------ log capture */

static char g_log[65536];
static size_t g_log_len;

void backend_log(const char *message)
{
    if (g_index_bench && message && (strstr(message, "inventory timings") || strstr(message, "serving snapshots") ||
        strstr(message, "index built") || strstr(message, "skipped:"))) puts(message);
    size_t n = message ? strlen(message) : 0;
    if (g_log_len + n + 2 < sizeof g_log) {
        memcpy(g_log + g_log_len, message, n);
        g_log_len += n;
        g_log[g_log_len++] = '\n';
        g_log[g_log_len] = 0;
    }
}
static int log_count_in(const char *hay, const char *needle)
{
    int n = 0;
    while ((hay = strstr(hay, needle)) != NULL) { n++; hay++; }
    return n;
}
static void log_clear(void) { g_log_len = 0; g_log[0] = 0; }
static int log_has(const char *needle) { return strstr(g_log, needle) != NULL; }
static int log_count(const char *needle)
{
    int n = 0;
    const char *p = g_log;
    while ((p = strstr(p, needle)) != NULL) { n++; p++; }
    return n;
}

/* ------------------------------------------------------------------ provider stubs */

#include "../src/backend/nav_bake.h"
void sh_nav_bake_source_update_begin(void) {}
void sh_nav_bake_source_update_end(int committed) { (void)committed; }
int sh_nav_bake_open(const char *name, sh_nav_bake_reader read_shipped, unsigned char **out_bytes, size_t *out_len)
{
    (void)name; (void)read_shipped;
    if (out_bytes) *out_bytes = NULL;
    if (out_len) *out_len = 0;
    return 0;
}
int sh_nav_bake_overlay_open(const char *name, unsigned char **out, size_t *length)
{
    (void)name;
    if (out) *out = NULL;
    if (length) *length = 0;
    return 0;
}
/* Map navigation claims exactly one name, which a bundle also ships. */
#define NAV_NAME "maps/game/snapmap/test/nav_owned.decl"
int sh_navmesh_open(const char *name, unsigned char **out_bytes, size_t *out_len)
{
    *out_bytes = NULL;
    *out_len = 0;
    if (name && !_stricmp(name, NAV_NAME)) {
        *out_bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, 3);
        memcpy(*out_bytes, "NAV", 3);
        *out_len = 3;
        return 1;
    }
    return 0;
}
int sh_navmesh_validate_aas(const unsigned char *p, size_t n, char *e, size_t cap)
{ (void)p; (void)n; if (e && cap) e[0] = 0; return 0; }

/* ------------------------------------------------------------------ fixture */

static char g_root[MAX_PATH];   /* ...\mods */

/* Fixture paths are UTF-8, as the store spells them (a root may hold a
 * non-ASCII character: test_store_root_utf8). */
static void fx_wide(const char *path, wchar_t *out, int cap)
{
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, out, cap)) out[0] = 0;
}

static void mkdirs(const char *path)
{
    wchar_t tmp[MAX_PATH];
    wchar_t *p;
    fx_wide(path, tmp, MAX_PATH);
    if (!tmp[0]) return;
    for (p = tmp + 3; *p; ++p)
        if (*p == L'\\') { *p = 0; CreateDirectoryW(tmp, NULL); *p = L'\\'; }
    CreateDirectoryW(tmp, NULL);
}

static void write_file(const char *path, const char *body, size_t len)
{
    char dir[MAX_PATH];
    wchar_t wpath[MAX_PATH];
    char *slash;
    FILE *f = NULL;
    strcpy_s(dir, sizeof dir, path);
    slash = strrchr(dir, '\\');
    if (slash) { *slash = 0; mkdirs(dir); }
    fx_wide(path, wpath, MAX_PATH);
    if (wpath[0]) f = _wfopen(wpath, L"wb");
    if (!f) { fprintf(stderr, "cannot write %s\n", path); g_failed++; return; }
    fwrite(body, 1, len, f);
    fclose(f);
}

typedef struct fx_file {
    const char *path;      /* the engine request; the mod folder holds it at its author path (sh_ma_path) */
    const char *body;      /* written to the tree (NULL: not written) */
    long long size;        /* -1: the body's size */
    const char *ptype, *pname;
    const char *needs;     /* raw JSON array text or NULL */
    char blob;             /* one hex digit repeated */
} fx_file;

static const char *hash64(char c, char *out)
{
    memset(out, c, 64);
    out[64] = 0;
    return out;
}

/* Raw author-block members (with a trailing comma) the next make_bundle writes. */
static const char *g_bundle_extra;
static int g_campaign_plan;
static const char *g_block_edits;   /* the product block's "edits" of the next make_bundle, or NULL */
/* The author's "name" the next make_bundle writes (NULL: the id). */
static const char *g_bundle_name;
/* A files[] path written as a stock pointer to the game's own bytes under the
 * same name (modbundle.h sh_mb_stock_restore), or NULL. */
static const char *g_fx_restore;
static const char *g_fx_stock_source; /* an alias may name a different game resource */
static const char *g_fx_restore2;   /* a second one, or NULL */
static const char *const *g_fx_restores;   /* more, NULL-terminated, or NULL */
static const char *const *g_fx_closures;   /* closure-borrowed subset of restores, NULL-terminated, or NULL */
static int fx_is_restore(const char *path)
{
    const char *const *r;
    if ((g_fx_restore && !strcmp(g_fx_restore, path)) || (g_fx_restore2 && !strcmp(g_fx_restore2, path))) return 1;
    for (r = g_fx_restores; r && *r; ++r) if (!strcmp(*r, path)) return 1;
    return 0;
}
static int fx_is_closure(const char *path)
{
    const char *const *r;
    for (r = g_fx_closures; r && *r; ++r) if (!strcmp(*r, path)) return 1;
    return 0;
}
/* Write the source descriptor, generated manifest and files the serving index reads. A bundle written in the
 * content place (<cache>\content\served\<composition hash>) is made that row's composition: a view of it
 * (cache_paths.h mt_folder_as_view). */
static const char *g_bundle_hash;   /* a whole build hash in place of hash_digit's, when set */
static const char *g_fx_sha;        /* a whole file SHA-256 in place of the files' blob digits, when set */
static void make_bundle(const char *parent, const char *folder, const char *id, char hash_digit,
                        const char *shadows, const fx_file *files, int n, const char *state)
{
    char dir[MAX_PATH], path[MAX_PATH], h[65];
    static char json[131072]; /* includes a multi-batch declaration fixture */
    size_t at = 0;
    int i;
    const char *extra = g_bundle_extra ? g_bundle_extra : "";
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\%s", parent, folder);
    mkdirs(dir);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\mod.json", dir);
    _snprintf_s(json, sizeof json, _TRUNCATE, "{\"name\":\"%s\",%s \"snapmap-plus\":{\"format\":2,\"salt\":\"%s\"}}",
                g_bundle_name ? g_bundle_name : id, extra, id);
    write_file(path, json, strlen(json));
    at += _snprintf_s(json, sizeof json, _TRUNCATE, "{\"format\":2,\"salt\":\"%s\",\"rules\":8,\"build\":\"%s\"",
                      id, g_bundle_hash ? g_bundle_hash : hash64(hash_digit, h));
    if (state) {
        const char *c = strstr(state, "\"firstCause\": \""), *t = strstr(state, "\"installedAt\": ");
        if (c) {
            const char *e = strchr(c + 15, '"');
            at += _snprintf_s(json + at, sizeof json - at, _TRUNCATE, ", \"cause\": \"%.*s\"", (int)(e - c - 15), c + 15);
        }
        if (t) at += _snprintf_s(json + at, sizeof json - at, _TRUNCATE, ", \"built\": %d", atoi(t + 15));
    }
    if (g_campaign_plan) at += _snprintf_s(json + at, sizeof json - at, _TRUNCATE, ",\"campaign_plan\":true");
    if (g_block_edits) at += _snprintf_s(json + at, sizeof json - at, _TRUNCATE, ",\n    \"edits\": %s", g_block_edits);
    at += _snprintf_s(json + at, sizeof json - at, _TRUNCATE, ",\n    \"shadows\": [%s],\n    \"files\": [\n", shadows ? shadows : "");
    for (i = 0; i < n; ++i) {
        const fx_file *f = &files[i];
        long long size = f->size >= 0 ? f->size : (long long)strlen(f->body ? f->body : "");
        char b[65], ap[512];
        char *author = sh_ma_path(id, f->path);
        _snprintf_s(ap, sizeof ap, _TRUNCATE, "%s", author ? author : "");
        free(author);
        if (fx_is_restore(f->path))
            at += _snprintf_s(json + at, sizeof json - at, _TRUNCATE,
                              "      {\"path\": \"%s\", \"stock\": {\"source\": \"%s\", \"sha256\": \"%s\"%s}, "
                              "\"provides\": {\"type\": \"%s\", \"name\": \"%s\"}, \"needs\": %s}%s\n",
                              ap, g_fx_stock_source ? g_fx_stock_source : f->path, hash64(f->blob, b),
                              fx_is_closure(f->path) ? ", \"closure\": true" : "",
                              f->ptype, f->pname, f->needs ? f->needs : "[]",
                              i + 1 < n ? "," : "");
        else
        at += _snprintf_s(json + at, sizeof json - at, _TRUNCATE,
                          "      {\"path\": \"%s\", \"sha256\": \"%s\", \"size\": %lld, "
                          "\"provides\": {\"type\": \"%s\", \"name\": \"%s\"}, \"needs\": %s}%s\n",
                          ap, g_fx_sha ? g_fx_sha : hash64(f->blob, b), size, f->ptype, f->pname,
                          f->needs ? f->needs : "[]", i + 1 < n ? "," : "");
        if (f->body) {
            char *p;
            _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", dir, ap);
            for (p = path; *p; ++p) if (*p == '/') *p = '\\';
            write_file(path, f->body, strlen(f->body));
        }
    }
    at += _snprintf_s(json + at, sizeof json - at, _TRUNCATE, "]}\n");
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\" SH_MB_BUILD_MANIFEST, dir);
    write_file(path, json, at);
    (void)mt_folder_as_view(dir);
}

#define A_MD6    "generated/decls/md6def/mods/alexpink/imp.md6.decl"
#define A_MESH   "generated/basemodel/md6/mods/alexpink/mesh/imp.bmd6model"
#define A_ENT    "generated/decls/entitydef/mods/alexpink/imp.decl"
#define A_SEDEF  "generated/decls/snapeditorentitydef/mods/alexpink/imp.decl"
#define A_FIRE   "generated/decls/entitydef/mods/alexpink/fireball.decl"
#define A_MAT    "generated/decls/material2/mods/alexpink/skin.decl"
#define SHADOW   "generated/decls/entitydef/monster/imp.decl"
#define LIFT     "generated/decls/snapeditorentitydef/func/lift.decl"
#define PINK_INC "decls/renderprogs/pink/tint.inc"
#define GRID     "generated/decls/snapmoduleinfo/smpgrid/v1/c/512_768_384.decl"
#define B_THING  "generated/decls/entitydef/mods/bobskins/thing.decl"
#define B_SEDEF  "generated/decls/snapeditorentitydef/mods/bobskins/thing.decl"
#define C_ONLY   "generated/decls/entitydef/mods/carolbro/only.decl"
#define F_BLOB   "generated/image/mods/fayblob0/tex.bimage"

static char g_hash_a[65], g_hash_a2[65], g_hash_b[65], g_hash_c[65], g_hash_f[65], g_hash_l[65];

static void build_fixture(void)
{
    char tmp[MAX_PATH], path[MAX_PATH];
    GetTempPathA(sizeof tmp, tmp);
    _snprintf_s(g_root, sizeof g_root, _TRUNCATE, "%smodserve_test_%lu\\mods", tmp, GetCurrentProcessId());
    mkdirs(g_root);
    {
        static const fx_file a[] = {
            { A_MESH, "MESHBYTES-0123456789", -1, "baseModel", "md6/mods/alexpink/mesh/imp.md6mesh", NULL, '1' },
            { A_MAT, "material2 skin {}", -1, "material2", "mods/alexpink/skin", NULL, '2' },
            { A_MD6, "md6Def imp { mesh \"md6/mods/alexpink/mesh/imp.md6mesh\" }", -1, "md6Def",
              "mods/alexpink/imp.md6",
              "[{\"type\":\"baseModel\",\"name\":\"md6/mods/alexpink/mesh/imp.md6mesh\"},"
              "{\"type\":\"material2\",\"name\":\"mods/alexpink/skin\"},"
              "{\"type\":\"material2\",\"name\":\"models/monsters/imp/imp\"}]", '3' },
            { A_ENT, "entityDef imp { inherit \"snapmaps/placeablesnapaiencounter/imp\" }", -1, "entityDef",
              "mods/alexpink/imp", "[{\"type\":\"md6Def\",\"name\":\"mods/alexpink/imp.md6\"}]", '4' },
            /* Listed before its needs on purpose: the plan reorders. */
            { A_SEDEF, "{ entityDef \"mods/alexpink/imp\" }", -1, "snapEditorEntityDef", "mods/alexpink/imp",
              "[{\"type\":\"entityDef\",\"name\":\"mods/alexpink/imp\"},"
              "{\"type\":\"md6Def\",\"name\":\"mods/alexpink/imp.md6\"}]", '5' },
            { A_FIRE, "entityDef fireball {}", -1, "entityDef", "mods/alexpink/fireball", NULL, '6' },
            { SHADOW, "entityDef pink { }", -1, "entityDef", "monster/imp", NULL, '7' },
            { LIFT, "MODLIFT", -1, "snapEditorEntityDef", "func/lift", NULL, '8' },
            { GRID, "MODGRID", -1, "snapModuleInfo", "smpgrid/v1/c/512_768_384", NULL, '9' },
            { "maps/game/snapmap/test/nav_owned.decl", "MODNAV", -1, "file", "maps/game/snapmap/test/nav_owned.decl", NULL, 'a' },
            { PINK_INC, "PINKINC", -1, "file", PINK_INC, NULL, 'b' },
        };
        /* The NAV shadow path and the render program include are not namespaced; they are declared shadows. */
        g_bundle_extra = "\"crosshairs\":[{\"id\":\"ring\",\"name\":\"Ring\",\"material\":\"materials/skin\"}],"
                         "\"player_skins\":[{\"id\":\"blue\",\"name\":\"Blue\",\"first_person\":\"meshes/imp.md6\"}],";
        make_bundle(g_root, "alexpink", "alexpink", 'a',
                    "\"" SHADOW "\", \"" LIFT "\", \"" GRID "\", \"maps/game/snapmap/test/nav_owned.decl\", \"" PINK_INC "\"",
                    a, (int)(sizeof a / sizeof a[0]), "{\"validated\": true, \"installedAt\": 100}");
        g_bundle_extra = NULL;
        hash64('a', g_hash_a);
    }
    {
        /* A later build of the same mod changing one file, as a composition of the content cache
         * (a pinned map row names it); the root folder serves with no map. */
        static const fx_file a2[] = {
            { A_FIRE, "entityDef fireball { v2 }", -1, "entityDef", "mods/alexpink/fireball", NULL, 'b' },
        };
        make_bundle(mt_cache_dir(g_root), "content\\served\\bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", "alexpink", 'b', NULL, a2, 1,
                    "{\"validated\": true, \"installedAt\": 200}");
        hash64('b', g_hash_a2);
    }
    {
        /* Shadows the same stock entityDef: a conflict. Its editor row needs
         * an md6Def nobody provides: blocked. */
        static const fx_file b[] = {
            { SHADOW, "entityDef bob { }", -1, "entityDef", "monster/imp", NULL, 'c' },
            { B_THING, "entityDef thing {}", -1, "entityDef", "mods/bobskins/thing",
              "[{\"type\":\"md6Def\",\"name\":\"mods/alexpink/imp.md6\"}]", 'd' },
            { B_SEDEF, "{ entityDef \"mods/bobskins/thing\" }", -1, "snapEditorEntityDef", "mods/bobskins/thing",
              "[{\"type\":\"entityDef\",\"name\":\"mods/bobskins/thing\"},"
              "{\"type\":\"md6Def\",\"name\":\"mods/bobskins/missing.md6\"}]", 'e' },
        };
        make_bundle(g_root, "bobskins", "bobskins", 'c', "\"" SHADOW "\"", b, 3, NULL);
        hash64('c', g_hash_b);
    }
    {
        /* Size mismatch: skipped entirely. */
        static const fx_file c[] = {
            { C_ONLY, "entityDef only {}", 999, "entityDef", "mods/carolbro/only", NULL, 'f' },
        };
        make_bundle(g_root, "carolbro", "carolbro", 'd', NULL, c, 1, NULL);
        hash64('d', g_hash_c);
    }
    {
        static const fx_file d[] = {
            { "generated/decls/entitydef/mods/davex000/a.decl", "x", -1, "entityDef", "mods/davex000/a", NULL, '1' },
        };
        make_bundle(g_root, "davex000", "davex000", 'e', NULL, d, 1,
                    "{\"validated\": false, \"firstCause\": \"md6Def mesh missing\"}");
    }
    {
        /* A new name outside the namespace that is not declared a shadow. */
        static const fx_file e[] = {
            { "generated/decls/entitydef/monster/sneaky.decl", "x", -1, "entityDef", "monster/sneaky", NULL, '1' },
        };
        make_bundle(g_root, "erinns00", "erinns00", '1', NULL, e, 1, NULL);
    }
    {
        /* A raw file: its own tree holds it (there is no blob store). */
        static const fx_file f[] = { { F_BLOB, "BLOBBYTES", 9, "image", "mods/fayblob0/tex", NULL, '2' } };
        make_bundle(g_root, "fayblob0", "fayblob0", '2', NULL, f, 1, NULL);
        hash64('2', g_hash_f);
    }
    {
        /* A sound bank is named by its stem: <salt>_<rest>
         * is inside the namespace, any other stem is outside it. */
        static const fx_file g[] = {
            { "sound/soundbanks/pc/gailsnd0_fx.bnk", "BKHD", -1, "soundBank", "sound/soundbanks/pc/gailsnd0_fx.bnk", NULL, '5' },
        };
        static const fx_file h[] = {
            { "sound/soundbanks/pc/other_fx.bnk", "BKHD", -1, "soundBank", "sound/soundbanks/pc/other_fx.bnk", NULL, '6' },
        };
        make_bundle(g_root, "gailsnd0", "gailsnd0", '5', NULL, g, 1, NULL);
        make_bundle(g_root, "hanksnd0", "hanksnd0", '6', NULL, h, 1, NULL);
    }
    {
        /* A mod the player filed under an organizing folder: found by its
         * path under mods\. An empty organizing folder holds nothing. */
        static const fx_file nested[] = {
            { "generated/decls/entitydef/mods/ivyneste/thing.decl", "entityDef nested {}", -1, "entityDef", "mods/ivyneste/thing", NULL, '7' },
        };
        make_bundle(g_root, "demon-mods\\ivyneste", "ivyneste", '8', NULL, nested, 1, NULL);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\empty-group\\deeper", g_root);
        mkdirs(path);
    }
    /* A hand-dropped folder with no build. */
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\unbuilt\\mod.json", g_root);
    write_file(path, "{}", 2);
}

/* ------------------------------------------------------------------ helpers */

static int open_text(const char *name, char *out, size_t cap)
{
    unsigned char *bytes = NULL;
    size_t len = 0;
    int r = sh_modserve_open(name, &bytes, &len);
    out[0] = 0;
    if (r > 0) {
        size_t n = len < cap - 1 ? len : cap - 1;
        memcpy(out, bytes, n);
        out[n] = 0;
        HeapFree(GetProcessHeap(), 0, bytes);
    }
    return r;
}

static int provider_text(const char *name, unsigned mode, char *out, size_t cap)
{
    void *s = sh_overrides_test_open(name, mode);
    long long n;
    out[0] = 0;
    if (!s) return 0;
    n = stream_length(s);
    if (n > 0) {
        size_t take = (size_t)n < cap - 1 ? (size_t)n : cap - 1;
        stream_read(s, out, take);
        out[take] = 0;
    }
    stream_close(s);
    return 1;
}

static int step_index(const sh_modserve_plan *p, const char *type, const char *name)
{
    int i;
    for (i = 0; i < p->count; ++i)
        if (!_stricmp(p->steps[i].type, type) && !strcmp(p->steps[i].name, name)) return i;
    return -1;
}

/* ------------------------------------------------------------------ fake engine */

static char g_calls[8192];
static int g_registered_count;
static const char *g_fail_load;   /* this decl name fails to load */
static const char *g_already;     /* this decl name already has a source */

static void call_log(const char *kind, const char *type, const char *name)
{
    size_t at = strlen(g_calls);
    _snprintf_s(g_calls + at, sizeof g_calls - at, _TRUNCATE, "%s:%s:%s;", kind, type, name);
}
static int fake_source(void *c, const char *type, const char *name)
{
    (void)c; (void)type;
    return g_already && !strcmp(name, g_already);
}
static int fake_register(void *c, const char *type, const char *name, const char *reg)
{
    (void)c;
    call_log("R", type, name);
    if (!strstr(reg, ".decl")) return 0;
    g_registered_count++;
    return 1;
}
static int fake_load(void *c, const char *type, const char *name, int persist, unsigned *state, unsigned *lifetime)
{
    (void)c;
    call_log(persist ? "P" : "L", type, name);
    *lifetime = persist ? 4 : 1;
    if (g_fail_load && !strcmp(name, g_fail_load)) { *state = 0x01; return 0; }
    *state = 0xa0;
    return 1;
}
static const sh_modserve_engine_ops g_fake = { NULL, fake_source, fake_register, fake_load };
static void fake_published(void *c) { (void)c; call_log("S", "", ""); }
static const sh_modserve_engine_ops g_fake_published = { NULL, fake_source, fake_register, fake_load, NULL, fake_published };

static double now_ns(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1e9 / (double)f.QuadPart;
}

/* ------------------------------------------------------------------ tests */

/* Index listeners: every call site keeps its own link, so each listener is called after each table in
 * registration order. */
static int g_heard[8], g_heard_n;
static int g_strings_same;
static void heard0(void) { g_heard[g_heard_n++ & 7] = 0; g_strings_same = sh_modserve_strings_unchanged(); }
static void heard1(void) { g_heard[g_heard_n++ & 7] = 1; }
static void heard2(void) { g_heard[g_heard_n++ & 7] = 2; }
static void heard3(void) { g_heard[g_heard_n++ & 7] = 3; }
static void heard4(void) { g_heard[g_heard_n++ & 7] = 4; }
static void heard5(void) { g_heard[g_heard_n++ & 7] = 5; }

static void test_index_listeners(void)
{
    char missing[MAX_PATH];
    _snprintf_s(missing, sizeof missing, _TRUNCATE, "%s\\does-not-exist", g_root);
    sh_modserve_set_index_listener(heard0);
    sh_modserve_set_index_listener(heard1);
    sh_modserve_set_index_listener(heard2);
    sh_modserve_set_index_listener(heard3);
    sh_modserve_set_index_listener(heard4);
    sh_modserve_set_index_listener(heard5);
    sh_modserve_set_index_listener(heard2);   /* a second time: ignored */
    g_heard_n = 0;
    (void)sh_modserve_index_build(missing);
    CHECK(g_heard_n == 6);
    CHECK(g_heard[0] == 0 && g_heard[1] == 1 && g_heard[2] == 2 && g_heard[3] == 3 && g_heard[4] == 4 && g_heard[5] == 5);
    sh_modserve_set_index_listener(NULL);
    g_heard_n = 0;
    (void)sh_modserve_index_build(missing);
    CHECK(g_heard_n == 0);
}


static void test_empty_index(void)
{
    char missing[MAX_PATH];
    unsigned char *b = (unsigned char *)1;
    size_t n = 7;
    log_clear();
    _snprintf_s(missing, sizeof missing, _TRUNCATE, "%s\\does-not-exist", g_root);
    CHECK(sh_modserve_index_build(missing) == 0);
    CHECK(!sh_modserve_active());
    CHECK(sh_modserve_open(A_ENT, &b, &n) == 0 && b == NULL && n == 0);
    CHECK(log_has("MODS: index built in ") && log_has("(0 bundles, 0 files)"));
    /* A map without mods: nothing is listed or served. */
    {
        CHECK(sh_modserve_scope_hashes(NULL, 0) == 0);
        CHECK(sh_modserve_script_files("anything", NULL, NULL) == 0);
    }
}

/* Probe locks without blocking if a failed callback kept one. */
static void check_lock_released(SRWLOCK *lock)
{
    if (!TryAcquireSRWLockExclusive(lock)) {
        fputs("modserve_test: callback kept a lock after unwinding\n", stderr);
        exit(1);
    }
    ReleaseSRWLockExclusive(lock);
}

#define TEST_CALLBACK_EXCEPTION 0xe0000042u

static char *throw_build_cause(const char *folder)
{
    (void)folder;
    RaiseException(TEST_CALLBACK_EXCEPTION, 0, 0, NULL);
    return NULL;
}

static void throw_report_line(void *context, const char *line)
{
    (void)context;
    (void)line;
    RaiseException(TEST_CALLBACK_EXCEPTION, 0, 0, NULL);
}

static void test_callback_lock_cleanup(void)
{
    extern SRWLOCK g_build_lock, g_scope_lock;
    extern volatile LONG g_readers;
    LONG readers = g_readers;
    int caught = 0;
    sh_modserve_set_build_cause(throw_build_cause);
    __try { (void)sh_modserve_index_build(g_root); }
    __except (GetExceptionCode() == TEST_CALLBACK_EXCEPTION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        caught = 1;
    }
    sh_modserve_set_build_cause(NULL);
    CHECK(caught);
    check_lock_released(&g_build_lock);
    CHECK(!sh_modserve_active());   /* The previous empty index is still published. */
    caught = 0;
    __try { (void)sh_modserve_registry_report(throw_report_line, NULL); }
    __except (GetExceptionCode() == TEST_CALLBACK_EXCEPTION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        caught = 1;
    }
    CHECK(caught && g_readers == readers);
    check_lock_released(&g_scope_lock);
    CHECK(sh_modserve_index_build(g_root) == 6);
}

static HANDLE scan_entered, scan_resume;
static DWORD scan_main;

/* Stop inside the folder walk, not at a delay relative to the worker start. */
static char *hold_build_cause(const char *folder)
{
    (void)folder;
    if (GetCurrentThreadId() != scan_main) {
        SetEvent(scan_entered);
        if (WaitForSingleObject(scan_resume, 30000) != WAIT_OBJECT_0) exit(1);
    }
    return NULL;
}

static DWORD WINAPI prepare_scan(void *context)
{
    *(sh_modserve_prepared **)context = sh_modserve_index_prepare();
    return 0;
}

static const char *prepared_generated_text;
static void prepared_generate(const char *salt, const char *mod_name, const char *tag,
                              const char *request, const char *text, size_t len,
                              sh_modserve_gen_add_decl_fn add_decl, sh_modserve_gen_add_string_fn add_string, void *ctx)
{
    (void)salt; (void)mod_name; (void)tag; (void)text; (void)len; (void)add_string;
    if (!strcmp(request, A_ENT)) {
        sh_modserve_gen_decl decl = { A_FIRE, prepared_generated_text };
        CHECK(add_decl(ctx, &decl));
    }
}

/* Cross a batch boundary with both shared and distinct derived paths. Check
 * every name after cold publication, reuse, and a damaged output repair. */
static void test_parallel_transforms(void)
{
    enum { N = 273 };
    static fx_file files[N];
    static char req[N][88], name[N][48], source[N][88];
    char root[MAX_PATH], text[128], expected[128], shared[MAX_PATH] = {0};
    strcpy_s(root, sizeof root, g_root);
    *strrchr(root, '\\') = 0;
    strcat_s(root, sizeof root, "\\batch\\mods");
    for (int i = 0; i < N; i++) {
        int key = i % 3 ? i : 0;
        sprintf_s(name[i], sizeof name[i], "mods/alexpink/row_%03d", i);
        sprintf_s(req[i], sizeof req[i], "generated/decls/entitydef/%s.decl", name[i]);
        sprintf_s(source[i], sizeof source[i], "{ edit = { material = \"materials/body_%03d\"; } }", key);
        files[i] = (fx_file){req[i], source[i], -1, "entityDef", name[i], NULL, '4'};
    }
    make_bundle(root, "batch", "alexpink", '5', NULL, files, N, NULL);
    sh_modserve_scope_enable(0);
    for (int pass = 0; pass < 3; pass++) {
        if (pass == 2 && strstr(shared, "\\served\\files\\")) write_file(shared, "bad", 3);
        log_clear();
        CHECK(sh_modserve_index_build(root) == 1);
        CHECK(log_has("reused serving transforms for 1 of 1") == (pass == 1));
        for (int i = 0; i < N; ++i) {
            sh_modserve_hit hit;
            sprintf_s(expected, sizeof expected, "{ edit = { material = \"mods/alexpink/body_%03d\"; } }", i % 3 ? i : 0);
            CHECK(open_text(req[i], text, sizeof text) == 1 && !strcmp(text, expected));
            if (!sh_modserve_lookup(req[i], &hit) || !hit.disk_path) { CHECK(0); continue; }
            if (!i && !pass) {
                CHECK(strstr(hit.disk_path, "\\served\\files\\") != NULL);
                strcpy_s(shared, sizeof shared, hit.disk_path);
            }
            CHECK((!strcmp(shared, hit.disk_path)) == (i % 3 == 0));
        }
    }
    CHECK(sh_modserve_served_prune() == 0);
}

static void test_prepared_index(void)
{
    extern SRWLOCK g_build_lock, g_scope_lock;
    extern volatile LONG g_readers;
    static const fx_file first[] = {
        { A_ENT, "entityDef imp {}", -1, "entityDef", "mods/alexpink/imp", NULL, '1' },
        { SHADOW, "entityDef pink {}", -1, "entityDef", "monster/imp", NULL, '2' },
    };
    static const fx_file second[] = {
        { B_THING, "entityDef thing {}", -1, "entityDef", "mods/bobskins/thing", NULL, '3' },
    };
    static const char renamed[] = "{\"name\":\"New name\",\"snapmap-plus\":{\"format\":2,\"salt\":\"alexpink\"}}";
    char root[MAX_PATH], path[MAX_PATH], hash[65], *name;
    const char *list[] = { hash64('a', hash) };
    sh_modserve_prepared *p, *stale;
    sh_modserve_hit before, after;
    sh_modserve_diff diff;
    int changed = 1;
    LONG readers = g_readers;
    CHECK(sh_modserve_index_commit(NULL, &changed) == -1 && !changed);
    sh_modserve_index_discard(NULL);
    strcpy_s(root, sizeof root, g_root);
    *strrchr(root, '\\') = 0;
    strcat_s(root, sizeof root, "\\prepared\\mods");
    make_bundle(root, "first", "alexpink", 'a', "\"" SHADOW "\"", first, 2, NULL);
    sh_modserve_scope_enable(1);
    sh_modserve_scope_set(NULL, 0, 1);
    CHECK(sh_modserve_index_build(root) == 1);
    CHECK(sh_modserve_lookup(A_ENT, &before) && !sh_modserve_lookup(SHADOW, NULL));
    long revision = sh_modserve_skeleton_revision();
    sh_modserve_set_index_listener(heard0);
    g_heard_n = 0;
    p = sh_modserve_index_prepare();
    CHECK(p && g_readers == readers && !g_heard_n);
    CHECK(sh_modserve_index_commit(p, &changed) == 1 && !changed && !g_heard_n);
    CHECK(sh_modserve_skeleton_revision() == revision && sh_modserve_lookup(A_ENT, &after) &&
          before.request == after.request);

    /* No payload changes and the same build hash, but metadata changed. */
    snprintf(path, sizeof path, "%s\\first\\mod.json", root);
    write_file(path, renamed, strlen(renamed));
    p = sh_modserve_index_prepare();
    sh_modserve_index_discard(p);
    name = sh_modserve_bundle_name(hash);
    CHECK(name && !strcmp(name, "alexpink") && !g_heard_n);
    free(name);
    p = sh_modserve_index_prepare();
    CHECK(sh_modserve_index_commit(p, &changed) == 1 && changed && g_heard_n == 1);
    name = sh_modserve_bundle_name(hash);
    CHECK(name && !strcmp(name, "New name"));
    free(name);

    /* Commit must use the scope and opens at publication, not at preparation. */
    make_bundle(root, "second", "bobskins", 'b', NULL, second, 1, NULL);
    p = sh_modserve_index_prepare();
    stale = sh_modserve_index_prepare();
    CHECK(p && stale && g_readers == readers && !sh_modserve_lookup(B_THING, NULL));
    CHECK(sh_modserve_scope_set(list, 1, 1) > 0);
    CHECK(sh_modserve_lookup(SHADOW, NULL));
    unsigned char *bytes = NULL;
    size_t size = 0;
    CHECK(sh_modserve_open(A_ENT, &bytes, &size) == 1);
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    int opens = sh_modserve_open_count(A_ENT);
    CHECK(sh_modserve_index_commit(p, &changed) == 2 && changed && g_heard_n == 2);
    CHECK(g_strings_same && !sh_modserve_strings_unchanged());
    CHECK(sh_modserve_lookup(SHADOW, NULL) && sh_modserve_lookup(B_THING, NULL) &&
          opens > 0 && sh_modserve_open_count(A_ENT) == opens);
    sh_modserve_last_diff(&diff);
    CHECK(diff.added == 1 && !diff.changed);
    CHECK(sh_modserve_index_commit(stale, &changed) == -2 && !changed && g_heard_n == 2);
    sh_modserve_set_index_listener(NULL);

    /* Switching another pack must preserve an unchanged local shadow and
     * refresh a changed file list even if its reported build is unchanged. */
    CHECK(sh_modserve_index_commit(sh_modserve_index_prepare_switch(), &changed) == 2 && !changed);
    make_bundle(root, "first", "alexpink", 'a', NULL, first, 1, NULL);
    CHECK(sh_modserve_index_commit(sh_modserve_index_prepare_switch(), &changed) == 2 && changed);
    CHECK(!sh_modserve_lookup(SHADOW, NULL) && sh_modserve_lookup(A_ENT, NULL) && sh_modserve_lookup(B_THING, NULL));
    make_bundle(root, "first", "alexpink", 'a', "\"" SHADOW "\"", first, 2, NULL);
    CHECK(sh_modserve_index_commit(sh_modserve_index_prepare_switch(), &changed) == 2 && changed);
    CHECK(sh_modserve_lookup(SHADOW, NULL));

    /* Generated files can disappear or change independently of a mod's hash. */
    sh_modserve_set_entity_rows_provider(prepared_generate);
    prepared_generated_text = "entityDef fireball { one }";
    CHECK(sh_modserve_index_commit(sh_modserve_index_prepare(), &changed) == 2 && changed);
    CHECK(sh_modserve_lookup(A_FIRE, &before));
    write_file(before.disk_path, "bad", 3);
    CHECK(sh_modserve_index_commit(sh_modserve_index_prepare(), &changed) == 2 && !changed);
    bytes = NULL;
    CHECK(sh_modserve_open_disk(A_FIRE, &bytes, &size) == 1 && size == strlen(prepared_generated_text) &&
          !memcmp(bytes, prepared_generated_text, size));
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    prepared_generated_text = "entityDef fireball { two }";
    CHECK(sh_modserve_index_commit(sh_modserve_index_prepare_switch(), &changed) == 2 && changed);
    CHECK(sh_modserve_lookup(A_FIRE, &after) && strcmp(before.file_hash, after.file_hash));
    CHECK(sh_modserve_index_commit(sh_modserve_index_prepare(), &changed) == 2 && !changed);
    sh_modserve_set_entity_rows_provider(NULL);

    /* A worker in the middle of a scan must neither block game locks nor
     * resurrect the old root when another build wins and retires it. */
    snprintf(path, sizeof path, "%s\\unfinished\\mod.json", root);
    write_file(path, "{}", 2);
    scan_entered = CreateEventW(NULL, TRUE, FALSE, NULL);
    scan_resume = CreateEventW(NULL, TRUE, FALSE, NULL);
    scan_main = GetCurrentThreadId();
    sh_modserve_set_build_cause(hold_build_cause);
    p = NULL;
    HANDLE worker = CreateThread(NULL, 0, prepare_scan, &p, 0, NULL);
    CHECK(worker && WaitForSingleObject(scan_entered, 10000) == WAIT_OBJECT_0);
    check_lock_released(&g_build_lock);
    check_lock_released(&g_scope_lock);
    CHECK(sh_modserve_lookup(B_THING, NULL));
    sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(0);
    CHECK(sh_modserve_index_build(g_root) == 6);
    CHECK(sh_modserve_index_rescan() == 6);
    (void)sh_modserve_index_retire();
    SetEvent(scan_resume);
    if (WaitForSingleObject(worker, 10000) != WAIT_OBJECT_0) exit(1);
    CloseHandle(worker);
    CloseHandle(scan_resume);
    CloseHandle(scan_entered);
    sh_modserve_set_build_cause(NULL);
    CHECK(p && sh_modserve_index_commit(p, &changed) == -2 && !changed);
    CHECK(sh_modserve_index_rescan() == 6 && g_readers == readers);
    printf("-- private scan, no-op, current scope and concurrent publication\n");
}

/* Size the lookup tables like a full library, using stock pointers to avoid
 * creating thousands of files. Times are diagnostic, never a pass threshold. */
static void test_prepared_cost(void)
{
    enum { count = 26000 };
    const char descriptor[] = "{\"name\":\"Large\",\"snapmap-plus\":{\"format\":2,\"salt\":\"large000\"}}";
    const char renamed[] = "{\"name\":\"Renamed\",\"snapmap-plus\":{\"format\":2,\"salt\":\"large000\"}}";
    char root[MAX_PATH], path[MAX_PATH], hash[65];
    size_t cap = 256 * (count + 1), len;
    char *text = malloc(cap);
    if (!text) exit(1);
    strcpy_s(root, sizeof root, g_root);
    *strrchr(root, '\\') = 0;
    strcat_s(root, sizeof root, "\\large\\mods");
    len = snprintf(text, cap, "{\"format\":2,\"salt\":\"large000\",\"build\":\"%s\",\"stock\":[", hash64('7', hash));
    for (int i = 0; i < count; ++i)
        len += snprintf(text + len, cap - len, "%s{\"path\":\"native/generated/image/stock/%d.bimage\","
                        "\"source\":\"generated/image/stock/%d.bimage\",\"sha256\":\"%s\"}", i ? "," : "", i, i, hash);
    len += snprintf(text + len, cap - len, "]}");
    snprintf(path, sizeof path, "%s\\large\\" SH_MB_BUILD_MANIFEST, root);
    write_file(path, text, len);
    free(text);
    snprintf(path, sizeof path, "%s\\large\\mod.json", root);
    write_file(path, descriptor, strlen(descriptor));
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 1);
    sh_modserve_stats stats;
    sh_modserve_get_stats(&stats);
    CHECK(stats.files == count);
    for (int edit = 0; edit <= 1; ++edit) {
        if (edit) write_file(path, renamed, strlen(renamed));
        log_clear();
        double start = now_ns();
        sh_modserve_prepared *p = sh_modserve_index_prepare();
        double handoff = now_ns();
        int changed = -1;
        CHECK(sh_modserve_index_commit(p, &changed) == 1 && changed == edit);
        CHECK(log_has("serving inventory unchanged") == !edit);
        printf("modserve_test: %d stock pointers, %s, prepare %.3f ms, commit %.3f ms\n", count,
               edit ? "metadata edit" : "unchanged", (handoff - start) / 1e6, (now_ns() - handoff) / 1e6);
    }
    sh_modserve_scope_enable(0);
}

static int component_stock(void *ctx, const char *source, const char *sha, char *out, size_t cap)
{
    (void)source;
    (void)sha;
    if (*(int *)ctx == SH_MB_STOCK_OK) strcpy_s(out, cap, "gameresources");
    return *(int *)ctx;
}

/* A use component can be qualified only after the game confirms its bare
 * name is absent. The folder, hash, file size and write time never change. */
static void test_component_reuse(void)
{
    static const fx_file files[] = {
        { A_ENT, "{ edit = { useableComponentDecl = \"pickup/item\"; } }", -1, "entityDef", "mods/alexpink/imp",
          "[{\"type\":\"propItem\",\"name\":\"mods/alexpink/pickup/item\"}]", '1' },
        { "generated/decls/propitem/mods/alexpink/pickup/item.decl", "{ edit = {} }", -1,
          "propItem", "mods/alexpink/pickup/item", NULL, '2' },
    };
    char root[MAX_PATH], text[256];
    int state = SH_MB_STOCK_UNAVAILABLE, changed = -1;
    sh_mb_stock_ops ops = {0};
    ops.container = component_stock;
    ops.context = &state;
    sh_mb_set_stock_ops(&ops);
    strcpy_s(root, sizeof root, g_root);
    *strrchr(root, '\\') = 0;
    strcat_s(root, sizeof root, "\\component\\mods");
    make_bundle(root, "first", "alexpink", 'a', NULL, files, 2, NULL);
    CHECK(sh_modserve_index_build(root) == 1);
    CHECK(open_text(A_ENT, text, sizeof text) == 1 && strstr(text, "\"pickup/item\""));
    state = SH_MB_STOCK_ABSENT;
    CHECK(sh_modserve_index_commit(sh_modserve_index_prepare(), &changed) == 1 && changed);
    CHECK(open_text(A_ENT, text, sizeof text) == 1 && strstr(text, "\"mods/alexpink/pickup/item\""));
    /* A reused table carries the query too, even after the old arena retires. */
    for (int i = 0; i < 2; ++i) {
        log_clear();
        CHECK(sh_modserve_index_rescan() == 1 && log_has("reused serving transforms for 1 of 1"));
    }
    (void)sh_modserve_index_retire();
    state = SH_MB_STOCK_OK;
    CHECK(sh_modserve_index_commit(sh_modserve_index_prepare(), &changed) == 1 && changed);
    CHECK(open_text(A_ENT, text, sizeof text) == 1 && strstr(text, "\"pickup/item\""));
    const char *previous = sh_ms_root();
    CHECK(sh_ms_set_root(root) && sh_modserve_index_boot() == 1);
    log_clear();
    CHECK(sh_modserve_index_boot() == 1 && log_has("serving snapshots: 1 restored"));
    state = SH_MB_STOCK_ABSENT;
    log_clear();
    CHECK(sh_modserve_index_boot() == 1 && log_has("serving snapshots: 0 restored, 1 saved"));
    CHECK(open_text(A_ENT, text, sizeof text) == 1 && strstr(text, "\"mods/alexpink/pickup/item\""));
    CHECK(sh_ms_set_root(previous));
    sh_mb_set_stock_ops(NULL);
}

static int repair_loaded_unknown(void *context, const char *request)
{
    char text[2048];
    int *unknown = (int *)context;
    if (!strcmp(request, LIFT)) return 0;   /* The engine has not loaded this row yet. */
    CHECK(!strcmp(request, "generated/decls/snapeditorentitydef/unknown/unknown.decl"));
    (*unknown)++;
    CHECK(provider_text(request, 0, text, sizeof text) && strstr(text, "#str_sh_unknown") &&
          strstr(text, "SNAP_ENTITY_PLACE_AIR_UNALIGNED"));
    return 1;
}

static int visit_early_enemy_route(void *context, const char *request)
{
    int *visits = (int *)context;
    CHECK(sh_overrides_enemy_route_pending(request));
    CHECK(!strcmp(request, "generated/decls/aifsmmanager/states/behaviors.decl") ||
          !strcmp(request, "generated/decls/aifsmmanager/states/alertcycle.decl") ||
          !strcmp(request, "generated/decls/aifsmmanager/states/behaviors_combat.decl"));
    return ++*visits >= 2;
}

static void test_early_defaults(void)
{
    int unknown = 0, reads = 0;
    int visits = 0;
    char text[100];
    CHECK(!sh_modserve_active());
    CHECK(!sh_overrides_enemy_route_pending(LIFT));
    CHECK(sh_overrides_repair_enemy_route(visit_early_enemy_route, &visits, &reads) == 3);
    CHECK(sh_overrides_repair_enemy_route(visit_early_enemy_route, &visits, &reads) == 1);
    CHECK(sh_overrides_repair_enemy_route(visit_early_enemy_route, &visits, &reads) == 0 && visits == 4 && reads == 0);
    CHECK(provider_text("decltree/snapeditorentitydef/custom/timeline.decl", 0, text, sizeof text));
    CHECK(provider_text("generated/decls/snapEditorEntityDef/volume/blocking.decl", 1, text, sizeof text));
    CHECK(!provider_text("generated/decls/snapEditorEntityDef/unknown/unknown.decl", 2, text, sizeof text));
    CHECK(sh_overrides_repair_defaults(repair_loaded_unknown, &unknown, &reads) == 2 && unknown == 1 && reads == 1);
    CHECK(sh_overrides_repair_defaults(repair_loaded_unknown, &unknown, &reads) == 1 && unknown == 1 && reads == 1);
}

static void test_index_and_isolation(void)
{
    sh_modserve_stats st;
    log_clear();
    CHECK(sh_modserve_index_build(g_root) == 6);   /* alex (root and a composition), bob, fay, gail, ivy (nested) */
    sh_modserve_get_stats(&st);
    CHECK(st.bundles_seen == 11);
    CHECK(st.bundles_admitted == 6);
    CHECK(st.conflicts == 1);
    CHECK(log_has("bundle 'carolbro' skipped: size mismatch: '" C_ONLY "' is 17 bytes, its build records 999"));
    CHECK(log_has("bundle 'davex000' skipped: not built: md6Def mesh missing"));
    CHECK(log_has("bundle 'erinns00' skipped: 'generated/decls/entitydef/monster/sneaky.decl' is outside this mod's own files and is not a game file it changes"));
    CHECK(log_has("bundle 'unbuilt' skipped: not built yet"));
    {
        char *names = sh_modserve_mod_inherits();
        CHECK(names && strstr(names, "mods/alexpink/imp\n") && !strstr(names, "mods/carolbro/") &&
              !strstr(names, "mods/davex000/") && !strstr(names, "mods/alexpink/skin"));
        free(names);
        CHECK(!sh_modserve_inherit_available("mods/davex000/a", 0));
        CHECK(!sh_modserve_inherit_available("mods/carolbro/only", 0));
        CHECK(!sh_modserve_inherit_available("mods/alexpink/skin", 0));
        CHECK(sh_modserve_inherit_available("snapmaps/unknown", 0));
    }
    CHECK(log_has("bundle 'hanksnd0' skipped: 'sound/soundbanks/pc/other_fx.bnk' is outside this mod's own files and is not a game file it changes"));
    CHECK(!log_has("bundle 'gailsnd0' skipped"));
    CHECK(log_count("skipped:") == 5);   /* one line per skipped bundle */
    /* Two mods' shadows of one stock decl: with no map, the static winner
     * (no rule separates them: the first salt; the install time never counts;
     * the texts are outside the composable grammar). */
    CHECK(log_has("conflict: shadow '" SHADOW "' is provided by alexpink, bobskins; serving "
                  "alexpink (no rule separates them; the first salt in name order"));
    /* Two builds of one salt (the root and a composition) are never a conflict. */
    CHECK(log_has("MODS: mod alexpink: builds ") && log_has("each map serves the build it declares"));
    CHECK(!log_has("superseded"));
    CHECK(log_has("MODS: index built in ") && log_has("(6 bundles, "));
    CHECK(sh_modserve_lookup("generated/decls/entitydef/mods/ivyneste/thing.decl", NULL));
    CHECK(sh_modserve_bundle_state(g_hash_a, NULL) == 1);
    {
        char cause[200];
        CHECK(HO(cause, sh_modserve_bundle_state(g_hash_c, HO_P(0))) == -1 && strstr(cause, "size mismatch"));
    }
    CHECK(sh_modserve_bundle_state("0000000000000000000000000000000000000000000000000000000000000000", NULL) == 0);
    printf("modserve_test: fixture index built in %.2f ms (%d bundles seen, %d files, %d keys)\n", st.build_ms,
           st.bundles_seen, st.files, st.keys);
}

/* ------------------------------------------------------------------ early decls */

typedef struct unopened_seen { char order[1024]; int settle_lift; } unopened_seen;
static int unopened_visit(void *context, const char *type, const char *name, const char *request, const char *bundle_id)
{
    unopened_seen *u = (unopened_seen *)context;
    size_t at = strlen(u->order);
    (void)request;
    _snprintf_s(u->order + at, sizeof u->order - at, _TRUNCATE, "%s:%s:%s;", type, name, bundle_id);
    return u->settle_lift && !strcmp(name, "func/lift");
}

/* Shadows the provider has not opened are offered in plan rank order, the
 * conflict winner only; a settled one and an opened one are not offered again. */
static void test_unopened_shadows(void)
{
    unopened_seen u;
    char text[256];
    CHECK(sh_modserve_open_count(SHADOW) == 0 && sh_modserve_open_count(LIFT) == 0);
    memset(&u, 0, sizeof u);
    CHECK(sh_modserve_each_unopened_shadow(unopened_visit, &u) >= 2);
    CHECK(strstr(u.order, "entityDef:monster/imp:alexpink;") && strstr(u.order, "snapEditorEntityDef:func/lift:alexpink;"));
    CHECK(strstr(u.order, "entityDef:monster/imp:") < strstr(u.order, "snapEditorEntityDef:func/lift:"));
    CHECK(!strstr(u.order, "bobskins"));
    CHECK(!strstr(u.order, "mods/"));   /* new identities are registered, never re-parsed */
    /* The lift is settled; the imp is not parsed yet and is offered again. */
    memset(&u, 0, sizeof u); u.settle_lift = 1;
    sh_modserve_each_unopened_shadow(unopened_visit, &u);
    memset(&u, 0, sizeof u);
    sh_modserve_each_unopened_shadow(unopened_visit, &u);
    CHECK(strstr(u.order, "monster/imp") && !strstr(u.order, "func/lift"));
    /* Once the provider serves the imp it is not offered either. */
    CHECK(open_text(SHADOW, text, sizeof text) == 1 && sh_modserve_open_count(SHADOW) == 1);
    memset(&u, 0, sizeof u);
    sh_modserve_each_unopened_shadow(unopened_visit, &u);
    CHECK(!strstr(u.order, "monster/imp") && !strstr(u.order, "func/lift"));
    CHECK(sh_modserve_each_unopened_shadow(NULL, NULL) == 0);
}

/* A rescan that serves the same bytes keeps opened and settled shadows settled: the engine still holds what the
 * table served. */
static void test_unopened_after_rescan(void)
{
    unopened_seen u;
    CHECK(sh_modserve_index_rescan() >= 0);
    memset(&u, 0, sizeof u);
    sh_modserve_each_unopened_shadow(unopened_visit, &u);
    CHECK(!strstr(u.order, "monster/imp") && !strstr(u.order, "func/lift"));
}

/* A file read whole is followed by a zero byte whatever its size, so its text can be searched as a string. */
unsigned char *ms_read_whole(const char *path, size_t max, size_t *len);

static void test_read_whole_is_text(void)
{
    static const size_t sizes[] = { 0, 1, 15, 16, 4095, 4096, 8192 };
    char path[MAX_PATH];
    char *body = (char *)malloc(8192);
    size_t i;
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\whole.txt", g_root);
    CHECK(body != NULL);
    if (!body) return;
    memset(body, 'x', 8192);
    for (i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
        size_t len = 99;
        unsigned char *got;
        write_file(path, body, sizes[i]);
        got = ms_read_whole(path, (size_t)-2, &len);
        CHECK(got != NULL && len == sizes[i]);
        if (got) {
            CHECK(HeapSize(GetProcessHeap(), 0, got) >= len + 1 && got[len] == 0 && strlen((const char *)got) == len);
            CHECK(!strstr((const char *)got, "categoryNameTag"));
            HeapFree(GetProcessHeap(), 0, got);
        }
    }
    CHECK(!ms_read_whole(path, 100, &i) && i == 0);      /* larger than asked for */
    DeleteFileA(path);
    free(body);
}

static void test_lookup(void)
{
    sh_modserve_hit hit;
    char text[256];
    CHECK(sh_modserve_lookup(A_MD6, &hit) && hit.is_decl && !hit.is_shadow && hit.size > 0 &&
          !strcmp(hit.bundle_id, "alexpink"));
    /* Case and separators fold; the engine spells md6Def and baseModel. */
    CHECK(sh_modserve_lookup("generated/decls/md6Def/mods/alexpink/imp.md6.decl", NULL));
    CHECK(sh_modserve_lookup("GENERATED\\baseModel\\md6\\mods\\alexpink\\mesh\\imp.bmd6model", NULL));
    /* The registration source read and the sanitised raw spelling. */
    CHECK(sh_modserve_lookup("decltree/md6def/mods/alexpink/imp.md6.decl", NULL));
    CHECK(sh_modserve_lookup("generated/baseModel/md6/mods/alexpink/mesh/imp.bmd6model", NULL));
    /* Misses: stock, a skipped bundle's file, near names. */
    CHECK(!sh_modserve_lookup("generated/decls/entitydef/monster/hellknight.decl", NULL));
    {
        sh_modserve_hit w;
        sh_modserve_conflict c;
        CHECK(sh_modserve_lookup(SHADOW, &w) && !strcmp(w.bundle_id, "alexpink"));
        CHECK(sh_modserve_conflict_info("GENERATED/decls/entitydef/monster/imp.decl", &c) && c.count == 2 &&
              !c.composed && !strcmp(c.served_id, "alexpink") && strstr(c.reason, "the first salt in name order") &&
              !strcmp(c.providers, "alexpink, bobskins"));
        CHECK(!sh_modserve_conflict_info(A_ENT, &c));
        CHECK(open_text(SHADOW, text, sizeof text) == 1 && !strcmp(text, "entityDef pink { }"));
    }
    CHECK(!sh_modserve_lookup(C_ONLY, NULL));
    CHECK(!sh_modserve_lookup("generated/decls/entitydef/mods/davex000/a.decl", NULL));
    CHECK(!sh_modserve_lookup(A_ENT "x", NULL));
    CHECK(!sh_modserve_lookup("", NULL));
    CHECK(!sh_modserve_lookup(NULL, NULL));
    /* Bytes; the root folder's build over the composition's. */
    CHECK(open_text(A_ENT, text, sizeof text) == 1 && !strcmp(text, "entityDef imp { inherit \"snapmaps/placeablesnapaiencounter/imp\" }"));
    CHECK(open_text(A_FIRE, text, sizeof text) == 1 && !strcmp(text, "entityDef fireball {}"));
    CHECK(open_text(F_BLOB, text, sizeof text) == 1 && !strcmp(text, "BLOBBYTES"));
}

static void test_precedence(void)
{
    char text[256];
    int unknown = 0, reads = 0;
    log_clear();
    /* A new mod name reaches the engine through the provider's stream. */
    CHECK(provider_text(A_SEDEF, 0, text, sizeof text) && !strcmp(text, "{ entityDef \"mods/alexpink/imp\" }"));
    CHECK(provider_text("generated/decls/snapEditorEntityDef/mods/alexpink/imp.decl", 1, text, sizeof text));
    /* Mode 2 is never served. */
    CHECK(!provider_text(A_SEDEF, 2, text, sizeof text));
    /* A bundle shadow of a built-in name wins over the built-in default (the player's expanded Lift tile). */
    CHECK(sh_overrides_repair_defaults(repair_loaded_unknown, &unknown, &reads) == 0 && unknown == 0 && reads == 0);
    CHECK(provider_text(LIFT, 0, text, sizeof text) && !strcmp(text, "MODLIFT"));
    /* A mod carries no shader files (modauthor.h sh_ma_shader_request): a build that holds its own bytes at a
     * render program's request, declared a shadow or not, is not served there under any spelling, so DOOM's file
     * is what the engine reads. test_shader_pointers_served has the pointers that are served. */
    CHECK(!sh_modserve_lookup(PINK_INC, NULL) && !sh_modserve_probe_claims(PINK_INC));
    CHECK(!provider_text(PINK_INC, 0, text, sizeof text));
    CHECK(!provider_text("decltree/renderprog/pink/tint.inc", 0, text, sizeof text));
    CHECK(!provider_text("declTree\\renderProg\\pink\\tint.inc", 1, text, sizeof text));
    CHECK(!provider_text("decltree/renderprog/pink/tint.inc", 2, text, sizeof text));
    CHECK(!provider_text("decltree/renderprog/pink/tint.decl", 0, text, sizeof text));
    CHECK(!provider_text("decltree/renderprog/pink/absent.inc", 0, text, sizeof text));
    /* Map navigation wins. */
    CHECK(provider_text(NAV_NAME, 0, text, sizeof text) && !strcmp(text, "NAV"));
    /* A Grid Room name is claimed by the Grid Room even when it cannot be
     * built here, and never falls to the bundle's bytes. */
    CHECK(!provider_text(GRID, 0, text, sizeof text) || strcmp(text, "MODGRID"));
    /* The bundle still holds those names; only the order decides. */
    CHECK(sh_modserve_lookup(LIFT, NULL) && sh_modserve_lookup(NAV_NAME, NULL) && sh_modserve_lookup(GRID, NULL));
    /* A shadow that is served logs once. */
    CHECK(open_text(LIFT, text, sizeof text) == 1 && open_text(LIFT, text, sizeof text) == 1);
    CHECK(log_count("shadow '" LIFT "' served") == 1);
}

static void test_probe(void)
{
    CHECK(sh_modserve_probe_claims("generated/decls/md6Def/mods/alexpink/imp.md6.decl"));
    CHECK(sh_modserve_probe_claims("generated/decls/snapEditorEntityDef/mods/alexpink/imp.decl"));
    CHECK(!sh_modserve_probe_claims(A_MESH));                 /* raw files are not decls */
    CHECK(sh_modserve_probe_claims(SHADOW));                  /* conflicted, and served by its winner */
    CHECK(!sh_modserve_probe_claims("generated/decls/entitydef/monster/hellknight.decl"));
    CHECK(sh_modserve_is_mod_sedef("mods/alexpink/imp"));
    CHECK(sh_modserve_is_mod_sedef("MODS/alexpink/IMP"));
    CHECK(!sh_modserve_is_mod_sedef("demons/imp_enc"));
}

static void test_plan(void)
{
    sh_modserve_plan p;
    int md6, mat, ent, sedef, bsedef, bthing, i, unknown = 0;
    const char *hashes[3];
    CHECK(sh_modserve_plan_editor(&p) >= 4);
    md6 = step_index(&p, "md6Def", "mods/alexpink/imp.md6");
    mat = step_index(&p, "material2", "mods/alexpink/skin");
    ent = step_index(&p, "entityDef", "mods/alexpink/imp");
    sedef = step_index(&p, "snapEditorEntityDef", "mods/alexpink/imp");
    bsedef = step_index(&p, "snapEditorEntityDef", "mods/bobskins/thing");
    bthing = step_index(&p, "entityDef", "mods/bobskins/thing");
    CHECK(md6 >= 0 && mat >= 0 && ent >= 0 && sedef >= 0 && bsedef >= 0 && bthing >= 0);
    CHECK(mat < md6 && md6 < ent && ent < sedef);           /* dependency order */
    CHECK(md6 < bthing);                                     /* across bundles */
    CHECK(step_index(&p, "entityDef", "mods/alexpink/fireball") < 0);   /* gameplay only */
    CHECK(step_index(&p, "entityDef", "monster/imp") < 0);   /* shadows are never registered */
    for (i = 0; i < p.count; ++i) CHECK(_stricmp(p.steps[i].type, "baseModel"));   /* raw: no step */
    /* Rows require a session hold. Their named dependencies can load at map lifetime. */
    CHECK(p.steps[sedef].persist == 1 && p.steps[ent].persist == 2 && p.steps[md6].persist == 2);
    CHECK(!strcmp(p.steps[md6].reg_path, "md6def/mods/alexpink/imp.md6.decl"));
    CHECK(p.steps[bsedef].blocked && strstr(p.steps[bsedef].blocked, "mods/bobskins/missing.md6"));
    CHECK(!p.steps[bthing].blocked && !p.steps[sedef].blocked);
    CHECK(p.blocked == 1);
    {
        sh_modserve_plan again;
        CHECK(sh_modserve_plan_editor(&again) == p.count);
        CHECK(again.count == p.count && again.steps[bsedef].blocked == p.steps[bsedef].blocked);
        sh_modserve_plan_free(&again);
    }
    sh_modserve_plan_free(&p);

    hashes[0] = g_hash_a;
    hashes[1] = "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff";
    hashes[2] = g_hash_a2;
    CHECK(sh_modserve_plan_bundles(hashes, 3, &p, &unknown) >= 3);
    CHECK(unknown == 1);   /* a2 is a composition: a hash names it whatever the map */
    CHECK(step_index(&p, "entityDef", "mods/alexpink/fireball") >= 0);
    CHECK(step_index(&p, "snapEditorEntityDef", "mods/alexpink/imp") < 0);
    CHECK(step_index(&p, "md6Def", "mods/alexpink/imp.md6") < step_index(&p, "entityDef", "mods/alexpink/imp"));
    CHECK(step_index(&p, "entityDef", "mods/bobskins/thing") < 0);   /* not named */
    /* A map pass keeps what the editor closure holds unless the engine holds it permanently (2): every served file of
     * the root build, the fireball included (the row-less 1.1.0 composition serves nothing with no map open). */
    for (i = 0; i < p.count; ++i) CHECK(p.steps[i].persist == 2);
    CHECK(p.steps[step_index(&p, "entityDef", "mods/alexpink/fireball")].persist == 2);
    sh_modserve_plan_free(&p);
}

static void test_placed_captions(void)
{
    char root[MAX_PATH], offline[MAX_PATH];
    const char *names[] = {"mods/titlemod/shape", "mods/titlemod/foreign", "mods/titlemod/plain", "stock/shape"};
    char *titles[4] = {0};
#define CAPTION_TILE(id, entity, tag) {"generated/decls/snapeditorentitydef/mods/titlemod/" id ".decl", \
    "{ edit = { entityDef = \"entities/" entity "\"; displayNameTag = \"#str_" tag "\"; } }", \
    -1, "snapEditorEntityDef", "mods/titlemod/" id, NULL, 'a'}
    static const fx_file rows[] = {
        CAPTION_TILE("a", "shape", "tile"), CAPTION_TILE("b", "shape", "other"),
        CAPTION_TILE("c", "foreign", "snapentity_demon_imp"), CAPTION_TILE("d", "plain", "missing")
    };
#undef CAPTION_TILE
    static const fx_file other[] = {{"generated/decls/entitydef/mods/titlealt/x.decl", "{}",
        -1, "entityDef", "mods/titlealt/x", NULL, 'b'}};
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s-titles", g_root);
    _snprintf_s(offline, sizeof offline, _TRUNCATE, "%s-away", root);
    g_bundle_extra = "\"strings\":{\"en\":{\"tile\":\"First title\",\"other\":\"Other title\"}},";
    make_bundle(root, "rows", "titlemod", 'a', NULL, rows, 4, NULL);
    g_bundle_extra = "\"strings\":{\"en\":{\"snapentity_demon_imp\":\"Cross-mod title\"}},";
    make_bundle(root, "other", "titlealt", 'b', NULL, other, 1, NULL);
    g_bundle_extra = NULL;
    CHECK(sh_modserve_index_build(root) == 2);
    CHECK(MoveFileA(root, offline));
    sh_modserve_placed_labels(names, 4, titles);
    CHECK(titles[0] && !strcmp(titles[0], "First title"));
    CHECK(titles[1] && !strcmp(titles[1], "Cross-mod title"));
    CHECK(titles[2] && !strcmp(titles[2], "d"));
    CHECK(!titles[3]);
    for (int i = 0; i < 4; i++) { free(titles[i]); titles[i] = NULL; }
    CHECK(MoveFileA(offline, root));
    /* Local transform reuse must still resolve titles owned by a different
     * mod, even when the tile's own input has not changed. */
    g_bundle_extra = "\"strings\":{\"en\":{\"snapentity_demon_imp\":\"Changed elsewhere\"}},";
    make_bundle(root, "other", "titlealt", 'd', NULL, other, 1, NULL);
    g_bundle_extra = NULL;
    log_clear();
    g_strings_same = 1;
    sh_modserve_set_index_listener(heard0);
    CHECK(sh_modserve_index_commit(sh_modserve_index_prepare(), NULL) == 2);
    CHECK(!g_strings_same);
    sh_modserve_set_index_listener(NULL);
    CHECK(log_has("reused serving transforms for 1 of 2"));
    sh_modserve_placed_labels(names + 1, 1, titles);
    CHECK(titles[0] && !strcmp(titles[0], "Changed elsewhere"));
    free(titles[0]);
    titles[0] = NULL;
    g_bundle_extra = "\"strings\":{\"en\":{\"tile\":\"Revised title\"}},";
    make_bundle(root, "rows", "titlemod", 'c', NULL, rows, 4, NULL);
    g_bundle_extra = NULL;
    CHECK(sh_modserve_index_build(root) == 2);
    sh_modserve_placed_labels(names, 1, titles);
    CHECK(titles[0] && !strcmp(titles[0], "Revised title"));
    free(titles[0]);
}

static void test_plan_cycle(void)
{
    char root[MAX_PATH], hash[65];
    const char *one[] = { hash64('8', hash) };
    sh_modserve_plan p;
    int i;
#define ORDER_NEED(id) "{\"type\":\"entityDef\",\"name\":\"mods/ordertst/" id "\"}"
#define ORDER_FILE(id, needs) { "generated/decls/entitydef/mods/ordertst/" id ".decl", "{}", -1, "entityDef", "mods/ordertst/" id, needs, 'a' }
    static const fx_file files[] = {
        ORDER_FILE("a", "[" ORDER_NEED("b") "," ORDER_NEED("b") "]"),
        ORDER_FILE("b", "[" ORDER_NEED("a") "]"),
        ORDER_FILE("dependent", "[" ORDER_NEED("a") "," ORDER_NEED("dependent") "]"),
        ORDER_FILE("free1", NULL), ORDER_FILE("free2", NULL),
        ORDER_FILE("missing", "[" ORDER_NEED("absent") "]"),
        ORDER_FILE("blocked", "[" ORDER_NEED("missing") "]")
    };
#undef ORDER_NEED
#undef ORDER_FILE
    static const char *expected[] = { "free1", "free2", "missing", "blocked", "a", "b", "dependent" };
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s-order", g_root);
    make_bundle(root, "order", "ordertst", '8', "", files, 7, NULL);
    CHECK(sh_modserve_index_build(root) == 1);
    CHECK(sh_modserve_plan_bundles(one, 1, &p, NULL) == 7);
    if (p.count == 7) {
        for (i = 0; i < p.count; ++i) CHECK(!strcmp(strrchr(p.steps[i].name, '/') + 1, expected[i]));
        CHECK(p.blocked == 2 && p.steps[3].blocked && strstr(p.steps[3].blocked, "'mods/ordertst/missing', which is blocked"));
    }
    sh_modserve_plan_free(&p);
    CHECK(sh_modserve_index_build(g_root) >= 1);
}

static void test_plan_run(void)
{
    sh_modserve_plan p;
    int ready, total;
    const char *r_last, *l_first;
    sh_modserve_test_reset_registration();
    g_calls[0] = 0;
    g_fail_load = "mods/alexpink/imp";       /* the alex entityDef fails to load */
    g_already = "mods/alexpink/skin";        /* this source is already registered */
    log_clear();
    total = sh_modserve_plan_editor(&p);
    ready = sh_modserve_plan_run(&p, &g_fake_published, "editor");
    /* skin, md6 and bob's entityDef are ready; the alex entityDef fails, so
     * its sedef is not loaded; bob's sedef is blocked. */
    CHECK(ready == 3);
    CHECK(!strstr(g_calls, "R:material2:mods/alexpink/skin"));    /* source existed */
    CHECK(strstr(g_calls, "P:material2:mods/alexpink/skin") != NULL);
    CHECK(strstr(g_calls, "R:md6Def:mods/alexpink/imp.md6") != NULL);
    CHECK(strstr(g_calls, "P:entityDef:mods/alexpink/imp;") != NULL);
    CHECK(strstr(g_calls, "R:snapEditorEntityDef:mods/alexpink/imp;") != NULL);
    CHECK(!strstr(g_calls, "P:snapEditorEntityDef:mods/alexpink/imp;"));
    CHECK(!strstr(g_calls, "snapEditorEntityDef:mods/bobskins/thing"));
    /* Every registration precedes every load. */
    r_last = strrchr(g_calls, 'R');
    l_first = strstr(g_calls, "P:");
    CHECK(r_last && l_first && r_last < l_first);
    /* The early-decl hook runs once, after the registrations and before the loads. */
    CHECK(log_count_in(g_calls, "S::;") == 1 && strstr(g_calls, "S::;") > r_last && strstr(g_calls, "S::;") < l_first);
    CHECK(log_has("editor: entityDef 'mods/alexpink/imp' (alexpink) NOT READY: state 0x01"));
    CHECK(log_has("editor: snapEditorEntityDef 'mods/alexpink/imp' (alexpink) NOT READY: needs entityDef 'mods/alexpink/imp', which failed"));
    CHECK(log_has("editor: snapEditorEntityDef 'mods/bobskins/thing' (bobskins) BLOCKED"));
    CHECK(log_has("editor: entityDef 'mods/bobskins/thing' (bobskins) READY: state 0xa0 lifetime 4"));
    CHECK(log_has("editor: md6Def 'mods/alexpink/imp.md6' (alexpink) READY"));
    CHECK(p.steps[step_index(&p, "entityDef", "mods/bobskins/thing")].ready == 1);
    CHECK(p.steps[step_index(&p, "snapEditorEntityDef", "mods/alexpink/imp")].ready == -1);
    sh_modserve_plan_free(&p);
    (void)total;

    /* A second run repeats nothing that is ready; the failed steps retry. */
    g_calls[0] = 0;
    g_fail_load = NULL;
    sh_modserve_plan_editor(&p);
    ready = sh_modserve_plan_run(&p, &g_fake, "editor");
    CHECK(!strstr(g_calls, "entityDef:mods/bobskins/thing"));
    CHECK(!strstr(g_calls, "md6Def:mods/alexpink/imp.md6"));
    CHECK(strstr(g_calls, "P:entityDef:mods/alexpink/imp;") && strstr(g_calls, "P:snapEditorEntityDef:mods/alexpink/imp;"));
    CHECK(ready == p.count - p.blocked);
    sh_modserve_plan_free(&p);
    g_already = NULL;
}

static void count_skins(void *ctx, const char *salt, const char *id, const char *label,
                        const char *fp, const char *tp, int mesh, int fallback)
{
    (void)mesh;
    CHECK(!strcmp(salt, "alexpink") && !strcmp(id, "blue") && !strcmp(label, "Blue"));
    CHECK(fp && !strcmp(fp, "mods/alexpink/imp.md6") && !tp && fallback == -1);
    (*(int *)ctx)++;
}

static void test_bundles_for_names(void)
{
    char out[4][SH_MODSERVE_HASH_HEX + 1];
    const char *names[] = { "mods/alexpink/fireball", "snapmaps/placeablesnapaiencounter/imp", "MODS/bobskins/thing" };
    int n = modserve_bundles_for_names(names, 3, out, 4), i, has_a2 = 0, has_b = 0, has_a = 0;
    /* fireball comes from the root folder's build (the composition's 1.1.0 serves
     * only for its map); bob's thing needs alex 1.0.0's md6Def. */
    CHECK(n == 2);
    for (i = 0; i < n && i < 4; ++i) {
        has_a |= !strcmp(out[i], g_hash_a);
        has_a2 |= !strcmp(out[i], g_hash_a2);
        has_b |= !strcmp(out[i], g_hash_b);
    }
    CHECK(has_a && !has_a2 && has_b);
    CHECK(modserve_bundles_for_names(names, 3, out, 1) == 2);   /* counts past cap */
    CHECK(modserve_bundles_for_names(names + 1, 1, out, 4) == 0);   /* stock */
    const char *key = "mods/alexpink/player_skins/blue";
    CHECK(modserve_bundles_for_names(&key, 1, out, 4) == 1 && !strcmp(out[0], g_hash_a));
    int skins = 0;
    sh_modserve_each_skin(0, count_skins, &skins);
    CHECK(skins == 1);
    key = "mods/alexpink/crosshairs/ring";
    CHECK(modserve_bundles_for_names(&key, 1, out, 4) == 1 && !strcmp(out[0], g_hash_a));
    const char *stock_hud[] = {"custom/player_hud","minimal","hidden","dot","tt_supermolot_bold"};
    CHECK(!modserve_bundles_for_names(stock_hud, 5, out, 4));
}

static void test_cost(void)
{
    const int N = 1000000;
    const char *hit = "generated/decls/md6Def/mods/alexpink/imp.md6.decl";
    const char *miss = "generated/decls/entitydef/characters/monsters/hellknight/hellknight_base.decl";
    volatile int sink = 0;
    double t0, hit_ns, miss_ns, cold_ns, warm_ns;
    int i;
    unsigned char *b;
    size_t n;
    t0 = now_ns();
    for (i = 0; i < N; ++i) sink += sh_modserve_lookup(hit, NULL);
    hit_ns = (now_ns() - t0) / N;
    t0 = now_ns();
    for (i = 0; i < N; ++i) sink += sh_modserve_lookup(miss, NULL);
    miss_ns = (now_ns() - t0) / N;
    CHECK(sink == N);
    /* Opens: disk read each time versus the small-file cache. */
    sh_modserve_test_cache(0);
    t0 = now_ns();
    for (i = 0; i < 2000; ++i) { CHECK(sh_modserve_open(A_MD6, &b, &n) == 1); HeapFree(GetProcessHeap(), 0, b); }
    cold_ns = (now_ns() - t0) / 2000;
    sh_modserve_test_cache(1);
    t0 = now_ns();
    for (i = 0; i < 2000; ++i) { CHECK(sh_modserve_open(A_MD6, &b, &n) == 1); HeapFree(GetProcessHeap(), 0, b); }
    warm_ns = (now_ns() - t0) / 2000;
    CHECK(sh_modserve_test_cache_bytes() > 0 && sh_modserve_test_cache_bytes() <= SH_MODSERVE_CACHE_TOTAL);
    printf("modserve_test: lookup %.1f ns hit, %.1f ns miss; open %.1f us uncached, %.1f us cached\n",
           hit_ns, miss_ns, cold_ns / 1000.0, warm_ns / 1000.0);
    CHECK(miss_ns < 2000.0);   /* a gross bound; the figure itself is the evidence */
}

static void test_rescan(void)
{
    static const fx_file g[] = {
        { "generated/decls/entitydef/mods/gusnew00/a.decl", "entityDef a {}", -1, "entityDef", "mods/gusnew00/a", NULL, '4' },
    };
    sh_modserve_plan p;
    make_bundle(g_root, "gusnew00", "gusnew00", '4', NULL, g, 1, NULL);
    CHECK(!sh_modserve_lookup("generated/decls/entitydef/mods/gusnew00/a.decl", NULL));
    CHECK(sh_modserve_index_rescan() == 7);
    CHECK(sh_modserve_lookup("generated/decls/entitydef/mods/gusnew00/a.decl", NULL));
    CHECK(sh_modserve_lookup(A_ENT, NULL));
    /* Registrations made before the rescan are kept: nothing re-runs. */
    g_calls[0] = 0;
    sh_modserve_plan_editor(&p);
    sh_modserve_plan_run(&p, &g_fake, "editor");
    CHECK(!strstr(g_calls, "mods/alexpink/imp"));
    sh_modserve_plan_free(&p);
    /* Opened and settled shadows with unchanged bytes stay settled. */
    {
        unopened_seen u;
        memset(&u, 0, sizeof u);
        sh_modserve_each_unopened_shadow(unopened_visit, &u);
        CHECK(!strstr(u.order, "monster/imp") && !strstr(u.order, "func/lift"));
        CHECK(sh_modserve_open_count(SHADOW) > 0);
    }
}

/* ------------------------------------------------------------------ requirements */

/* A fake cvar system: the two blacklist gates as ints and a few other cvars as text (one read-only). A queued set
 * lands only on drain; cvar events, console lines and registrations share one event sequence. */
static int g_gate_val[2], g_gate_pending[2], g_gate_has_pending[2];
static int g_gate_mode;          /* SH_MODSERVE_GATE_SET, _QUEUED, or 0 to refuse */
static int g_gate_reads, g_gate_sets, g_gate_drains, g_gate_lines;
#define FAKE_TEXT 4
static const char *const FAKE_NAMES[FAKE_TEXT] = { "com_showFPS", "r_fancy", "ro_locked", "g_label" };
static char g_text_val[FAKE_TEXT][64];
static char g_events[8192];
static void event(const char *e)
{
    size_t at = strlen(g_events);
    _snprintf_s(g_events + at, sizeof g_events - at, _TRUNCATE, "%s;", e);
}
static int gate_index(const char *cvar)
{
    return !strcmp(cvar, "g_useImageBlackList") ? 0 : !strcmp(cvar, "g_useResourceBlackList") ? 1 : -1;
}
static int text_index(const char *cvar)
{
    int i;
    for (i = 0; i < FAKE_TEXT; ++i) if (!strcmp(cvar, FAKE_NAMES[i])) return i;
    return -1;
}
static int gate_read(void *c, const char *cvar, char **value)
{
    int g = gate_index(cvar), t = text_index(cvar);
    (void)c;
    g_gate_reads++;
    if (g >= 0) { ho_setf(value, "%d", g_gate_val[g]); return 1; }
    if (t >= 0) { ho_set(value, g_text_val[t]); return 1; }
    return 0;
}
static int gate_set(void *c, const char *cvar, const char *value)
{
    char e[160];
    int g = gate_index(cvar), t = text_index(cvar);
    (void)c;
    g_gate_sets++;
    _snprintf_s(e, sizeof e, _TRUNCATE, "S:%s=%s", cvar, value);
    event(e);
    if (t == 2) return SH_MODSERVE_GATE_READ_ONLY;
    if ((g < 0 && t < 0) || !g_gate_mode) return 0;
    if (t >= 0) { strncpy_s(g_text_val[t], sizeof g_text_val[t], value, _TRUNCATE); return SH_MODSERVE_GATE_SET; }
    if (g_gate_mode == SH_MODSERVE_GATE_SET) g_gate_val[g] = atoi(value);
    else { g_gate_pending[g] = atoi(value); g_gate_has_pending[g] = 1; }
    return g_gate_mode;
}
static int gate_drain(void *c)
{
    int g;
    (void)c;
    g_gate_drains++;
    event("D");
    for (g = 0; g < 2; ++g) if (g_gate_has_pending[g]) { g_gate_val[g] = g_gate_pending[g]; g_gate_has_pending[g] = 0; }
    return 1;
}
static int gate_line(void *c, const char *line)
{
    char e[300];
    (void)c;
    g_gate_lines++;
    _snprintf_s(e, sizeof e, _TRUNCATE, "C:%s", line);
    event(e);
    return 1;
}
static const sh_modserve_gate_ops g_gates = { NULL, gate_read, gate_set, gate_drain, gate_line };
static const sh_modserve_gate_ops g_gates_nodrain = { NULL, gate_read, gate_set, NULL, gate_line };

/* The registration fakes, recording into the same event sequence. */
static int ev_source(void *c, const char *type, const char *name) { (void)c; (void)type; (void)name; return 0; }
static int ev_register(void *c, const char *type, const char *name, const char *reg)
{
    char e[300];
    (void)c; (void)reg;
    _snprintf_s(e, sizeof e, _TRUNCATE, "R:%s:%s", type, name);
    event(e);
    return 1;
}
static int ev_load(void *c, const char *type, const char *name, int persist, unsigned *state, unsigned *lifetime)
{
    char e[300];
    (void)c;
    _snprintf_s(e, sizeof e, _TRUNCATE, "L:%s:%s", type, name);
    event(e);
    *state = 0;
    *lifetime = persist ? 4 : 1;
    return 1;
}
static const sh_modserve_engine_ops g_ev = { NULL, ev_source, ev_register, ev_load };

static void gates_reset(int image, int resource, int mode)
{
    static const char *const defaults[FAKE_TEXT] = { "200", "0", "0", "" };
    int i;
    g_gate_val[0] = image;
    g_gate_val[1] = resource;
    g_gate_has_pending[0] = g_gate_has_pending[1] = 0;
    for (i = 0; i < FAKE_TEXT; ++i) strcpy_s(g_text_val[i], sizeof g_text_val[i], defaults[i]);
    g_gate_mode = mode;
    g_gate_reads = g_gate_sets = g_gate_drains = g_gate_lines = 0;
    g_events[0] = 0;
    sh_modserve_test_reset_gates();
    sh_modserve_test_reset_registration();
}

/* Offset of the first and last occurrence of `needle` in g_events, or -1. */
static long ev_first(const char *needle) { const char *p = strstr(g_events, needle); return p ? (long)(p - g_events) : -1; }
static long ev_last(const char *needle)
{
    const char *p = g_events, *last = NULL;
    while ((p = strstr(p, needle)) != NULL) { last = p; p++; }
    return last ? (long)(last - g_events) : -1;
}

#define CY_MD6   "generated/decls/md6def/mods/cydcut00/cyber.md6.decl"
#define CY_ENT   "generated/decls/entitydef/mods/cydcut00/cyber.decl"
#define CY_SEDEF "generated/decls/snapeditorentitydef/mods/cydcut00/cyber.decl"
#define IM_SEDEF "generated/decls/snapeditorentitydef/mods/imgonly0/font.decl"
#define PL_SEDEF "generated/decls/snapeditorentitydef/mods/plainmod/thing.decl"

static void make_plain(const char *root)
{
    static const fx_file p[] = {
        { PL_SEDEF, "{ plain }", -1, "snapEditorEntityDef", "mods/plainmod/thing", NULL, '1' },
    };
    g_bundle_extra = NULL;
    make_bundle(root, "plainmod", "plainmod", '7', NULL, p, 1, NULL);
}

static void build_requirements_fixture(const char *root)
{
    static const fx_file cy[] = {
        { CY_MD6, "md6Def cyber {}", -1, "md6Def", "mods/cydcut00/cyber.md6", NULL, '1' },
        { CY_ENT, "entityDef cyber {}", -1, "entityDef", "mods/cydcut00/cyber",
          "[{\"type\":\"md6Def\",\"name\":\"mods/cydcut00/cyber.md6\"}]", '2' },
        { CY_SEDEF, "{ entityDef \"mods/cydcut00/cyber\" }", -1, "snapEditorEntityDef", "mods/cydcut00/cyber",
          "[{\"type\":\"entityDef\",\"name\":\"mods/cydcut00/cyber\"}]", '3' },
    };
    static const fx_file im[] = {
        { IM_SEDEF, "{ font }", -1, "snapEditorEntityDef", "mods/imgonly0/font", NULL, '4' },
    };
    static const fx_file one[] = {
        { "generated/decls/entitydef/mods/badx0000/a.decl", "x", -1, "entityDef", "mods/badx0000/a", NULL, '5' },
    };
    /* Both gates, in the converter's spelling and as a number. */
    g_bundle_extra = "\"requirements\": {\"cvars\": {\"g_useResourceBlackList\": \"0\", \"g_useImageBlackList\": 0}},\n  ";
    make_bundle(root, "cydcut00", "cydcut00", '1', NULL, cy, 3, NULL);
    g_bundle_extra = "\"requirements\": {\"cvars\": {\"g_useImageBlackList\": \"0\"}},\n  ";
    make_bundle(root, "imgonly0", "imgonly0", '2', NULL, im, 1, NULL);
    /* What the builder refuses: a name that is not a cvar's, a decimal
     * number, a line holding two commands, an unknown key. */
    g_bundle_extra = "\"requirements\": {\"cvars\": {\"9lives\": \"0\"}},\n  ";
    make_bundle(root, "bad cvar", "badx0000", '3', NULL, one, 1, NULL);
    g_bundle_extra = "\"requirements\": {\"cvars\": {\"com_showFPS\": 0.5}},\n  ";
    make_bundle(root, "bad value", "badx0000", '4', NULL, one, 1, NULL);
    g_bundle_extra = "\"requirements\": {\"dlls\": {\"x\": \"0\"}},\n  ";
    make_bundle(root, "bad key", "badx0000", '5', NULL, one, 1, NULL);
    g_bundle_extra = "\"requirements\": {\"commands\": {\"activate\": [\"echo a; quit\"]}},\n  ";
    make_bundle(root, "bad line", "badx0000", '6', NULL, one, 1, NULL);
    make_plain(root);
    g_bundle_extra = NULL;
}

static char gate_journal[4096];
static int gate_writes;
static int record_gate_journal(const char *json)
{
    ++gate_writes;
    strcpy_s(gate_journal, sizeof gate_journal, json ? json : "");
    return 1;
}

static void test_requirements(void)
{
    char top[MAX_PATH], req_root[MAX_PATH], plain_root[MAX_PATH];
    char *slash;
    sh_modserve_plan p;
    sh_modserve_gates r;
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(req_root, sizeof req_root, _TRUNCATE, "%s\\req\\mods", top);
    _snprintf_s(plain_root, sizeof plain_root, _TRUNCATE, "%s\\plain\\mods", top);
    mkdirs(req_root);
    mkdirs(plain_root);
    /* Identical gate pair when only the build carries the plan. */
    g_campaign_plan = 1;
    make_plain(plain_root);
    g_campaign_plan = 0;
    char settings[MAX_PATH];
    snprintf(settings, sizeof settings, "%s\\plainmod\\mod.json", plain_root);
    const char identity[] = "{\"name\":\"plainmod\",\"snapmap-plus\":{\"salt\":\"plainmod\"}}";
    write_file(settings, identity, sizeof identity - 1);
    snprintf(settings, sizeof settings, "%s\\plainmod\\gameplay\\requirements.json", plain_root);
    const char requirements[] = "{\"cvars\":{\"g_useImageBlackList\":\"1\",\"g_testSidecar\":\"5\"}}";
    write_file(settings, requirements, sizeof requirements - 1);
    log_clear();
    CHECK(sh_modserve_index_build(plain_root) == 1);
    CHECK(log_count("MODS: requirements: g_useResourceBlackList=0 for plainmod") == 1);
    CHECK(log_count("MODS: requirements: g_useImageBlackList=0 for plainmod") == 1);
    CHECK(log_count("MODS: requirements: g_testSidecar=5 for plainmod") == 1);
    CHECK(DeleteFileA(settings));
    build_requirements_fixture(req_root);
    make_plain(plain_root);

    /* Collection at index time: what the builder refuses is that bundle's
     * first cause; each requirement is logged once per bundle. */
    log_clear();
    CHECK(sh_modserve_index_build(req_root) == 3);
    CHECK(log_count("MODS: requirements: g_useResourceBlackList=0 for cydcut00") == 1);
    CHECK(log_count("MODS: requirements: g_useImageBlackList=0 for cydcut00") == 1);
    CHECK(log_count("MODS: requirements: g_useImageBlackList=0 for imgonly0") == 1);
    CHECK(log_count("MODS: requirements:") == 3);
    CHECK(log_has("bundle 'bad cvar' skipped: requirements.cvars key 9lives is not a cvar name"));
    CHECK(log_has("bundle 'bad value' skipped: requirements.cvars.com_showFPS must be a string, an integer or a boolean"));
    CHECK(log_has("bundle 'bad key' skipped: requirements key dlls is not supported (cvars, commands)"));
    CHECK(log_has("bundle 'bad line' skipped: requirements.commands.activate[0] must be one console command"));
    CHECK(!log_has("plainmod' skipped"));
    /* The distinct cvars the admitted bundles set. */
    CHECK(sh_modserve_requirements() == 2 && sh_modserve_requirements_held() == 1);
    /* A rescan of the same bundles does not repeat the lines. */
    log_clear();
    CHECK(sh_modserve_index_rescan() == 3);
    CHECK(!log_has("MODS: requirements:"));

    /* Queued sets: phase 1 sets, the buffer is drained, phase 2 reads back,
     * and only then does the first DeclRegisterFile run. */
    gates_reset(1, 1, SH_MODSERVE_GATE_QUEUED);
    log_clear();
    CHECK(sh_modserve_plan_editor(&p) == 5);
    CHECK(sh_modserve_plan_run_gated(&p, &g_ev, &g_gates, "editor", &r) == 5);
    CHECK(r.needed == 2 && r.changed == 2 && r.queued == 2 && r.drained == 1 && r.live == 2 && !r.not_live);
    CHECK(g_gate_val[0] == 0 && g_gate_val[1] == 0 && g_gate_drains == 1 && g_gate_sets == 2);
    CHECK(ev_first("S:g_useImageBlackList=0") >= 0 && ev_first("S:g_useResourceBlackList=0") >= 0);
    CHECK(ev_last("S:") < ev_first("D;") && ev_first("D;") < ev_first("R:"));
    CHECK(ev_first("R:md6Def:mods/cydcut00/cyber.md6") > ev_first("D;"));
    CHECK(log_has("MODS: editor: requirements applied: g_useImageBlackList=0, g_useResourceBlackList=0 "
                  "(queued, live after a command-buffer drain)"));
    CHECK(sh_modserve_test_gates_owned() == 2);
    sh_modserve_plan_free(&p);

    /* Already live: read, never set or drained, and nothing logged. */
    sh_modserve_test_reset_registration();
    g_gate_sets = g_gate_drains = 0;
    log_clear();
    sh_modserve_plan_editor(&p);
    CHECK(sh_modserve_plan_run_gated(&p, &g_ev, &g_gates, "editor", &r) == 5);
    CHECK(r.live == 2 && !r.changed && g_gate_sets == 0 && g_gate_drains == 0 && !log_has("requirements applied"));
    sh_modserve_plan_free(&p);

    /* An immediate route needs no drain. */
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    sh_modserve_plan_editor(&p);
    CHECK(sh_modserve_plan_run_gated(&p, &g_ev, &g_gates_nodrain, "editor", &r) == 5);
    CHECK(r.live == 2 && r.changed == 2 && !r.queued && !r.drained && g_gate_drains == 0);
    CHECK(ev_last("S:") < ev_first("R:"));
    sh_modserve_plan_free(&p);

    /* Queued with nothing to drain it: the cvars are not live, so the bundles
     * that need them are blocked and register nothing; the plain bundle runs. */
    gates_reset(1, 1, SH_MODSERVE_GATE_QUEUED);
    log_clear();
    sh_modserve_plan_editor(&p);
    CHECK(sh_modserve_plan_run_gated(&p, &g_ev, &g_gates_nodrain, "editor", &r) == 1);
    CHECK(r.not_live == 2 && !r.live && !r.drained);
    CHECK(ev_first("R:snapEditorEntityDef:mods/plainmod/thing") >= 0);
    CHECK(ev_first("cydcut00") < 0 && ev_first("imgonly0") < 0);
    CHECK(log_has("queued but the command buffer could not be drained"));
    CHECK(log_has("editor: md6Def 'mods/cydcut00/cyber.md6' (cydcut00) BLOCKED: requirements g_useImageBlackList=0, "
                  "g_useResourceBlackList=0 are not live"));
    CHECK(log_has("(imgonly0) BLOCKED: requirement g_useImageBlackList=0 is not live"));
    sh_modserve_plan_free(&p);

    /* A refused set and an unavailable cvar system block the same way. */
    gates_reset(1, 0, 0);
    sh_modserve_plan_editor(&p);
    CHECK(sh_modserve_plan_run_gated(&p, &g_ev, &g_gates, "editor", &r) == 1);
    CHECK(r.not_live == 1 && r.live == 1);
    sh_modserve_plan_free(&p);
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    log_clear();
    CHECK(sh_modserve_requirements_apply(NULL, "map", &r) == -1 && r.not_live == 2);
    CHECK(log_has("MODS: map: requirements g_useImageBlackList=0, g_useResourceBlackList=0 NOT applied"));

    /* Gates are released when no admitted bundle needs them any more, to the
     * value they displaced; after that nothing is touched again. */
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    sh_map_cvars_writer(record_gate_journal);
    gate_writes = 0;
    CHECK(sh_modserve_requirements_apply(&g_gates, "editor", &r) == 1 && sh_modserve_test_gates_owned() == 2);
    CHECK(gate_writes == 1 && strstr(gate_journal, "\"name\":\"g_useResourceBlackList\",\"was\":\"1\",\"set\":\"0\"")
          && strstr(gate_journal, "\"name\":\"g_useImageBlackList\",\"was\":\"1\",\"set\":\"0\""));
    CHECK(sh_modserve_requirements_check(&g_gates, "play", &r) == 1 && gate_writes == 1);
    CHECK(sh_modserve_index_build(plain_root) == 1);
    log_clear();
    CHECK(sh_modserve_requirements_apply(&g_gates, "editor", &r) == 0);
    CHECK(r.restored == 2 && g_gate_val[0] == 1 && g_gate_val[1] == 1 && sh_modserve_test_gates_owned() == 0);
    CHECK(log_has("requirement released: g_useResourceBlackList restored to 1"));
    g_gate_reads = g_gate_sets = 0;
    CHECK(sh_modserve_requirements_apply(&g_gates, "editor", &r) == 0 && g_gate_reads == 0 && g_gate_sets == 0);

    CHECK(gate_writes == 2 && !gate_journal[0]);
    sh_map_cvars_writer(NULL);

    /* The empty case: no bundle needs a requirement, so the cvars are never
     * read or set, by the apply or by a gated plan run. */
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    CHECK(sh_modserve_requirements() == 0 && sh_modserve_requirements_held() == 0);
    CHECK(sh_modserve_requirements_apply(&g_gates, "editor", &r) == 0 && r.needed == 0);
    sh_modserve_plan_editor(&p);
    CHECK(p.count == 1 && sh_modserve_plan_run_gated(&p, &g_ev, &g_gates, "editor", &r) == 1);
    CHECK(g_gate_reads == 0 && g_gate_sets == 0 && g_gate_drains == 0 && ev_first("S:") < 0);
    sh_modserve_plan_free(&p);
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
}

/* Requirements name no cvar or command the product knows: any cvar at any
 * value, console lines when they start and stop, the later install losing a
 * conflict, a cvar the engine refuses blocking only its own bundle. */
static char g_report[8192];
static void report_line(void *c, const char *line)
{
    size_t at = strlen(g_report);
    (void)c;
    _snprintf_s(g_report + at, sizeof g_report - at, _TRUNCATE, "%s\n", line);
}

static void make_gen(const char *root, const char *id, char digit, const char *req, int installed)
{
    char folder[64], pname[96], path[160], state[64], extra[512];
    fx_file f[1];
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s", id);
    _snprintf_s(pname, sizeof pname, _TRUNCATE, "mods/%s/thing", id);
    _snprintf_s(path, sizeof path, _TRUNCATE, "generated/decls/snapeditorentitydef/mods/%s/thing.decl", id);
    _snprintf_s(state, sizeof state, _TRUNCATE, "\"installedAt\": %d", installed);
    _snprintf_s(extra, sizeof extra, _TRUNCATE, "\"requirements\": %s,\n  ", req);
    f[0].path = path; f[0].body = "{ thing }"; f[0].size = -1; f[0].ptype = "snapEditorEntityDef"; f[0].pname = pname;
    f[0].needs = NULL; f[0].blob = digit;
    g_bundle_extra = extra;
    make_bundle(root, folder, id, digit, NULL, f, 1, state);
    g_bundle_extra = NULL;
}

static void test_requirements_general(void)
{
    char top[MAX_PATH], root[MAX_PATH], root2[MAX_PATH], plain_root[MAX_PATH];
    char *slash;
    sh_modserve_plan p;
    sh_modserve_gates r;
    static const char *const A = "{\"cvars\": {\"r_fancy\": true, \"com_showFPS\": 120}, \"commands\": "
                                 "{\"deactivate\": [\"echo first off\"], \"activate\": [\"echo first on\", \" bind x \\\"say hi\\\" \"]}}";
    static const char *const B = "{\"cvars\": {\"com_showFPS\": \"60\"}, \"commands\": {\"activate\": [\"echo second on\"]}}";
    static const char *const C = "{\"cvars\": {\"ro_locked\": \"1\"}}";
    static const char *const D = "{\"cvars\": {\"com_showFPS\": \"120.0\", \"g_label\": \"two words\"}}";
    static const char *const E = "{\"commands\": {\"deactivate\": [\"echo e off\"]}}";
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\reqgen\\mods", top);
    _snprintf_s(root2, sizeof root2, _TRUNCATE, "%s\\reqgen2\\mods", top);
    _snprintf_s(plain_root, sizeof plain_root, _TRUNCATE, "%s\\plain\\mods", top);
    mkdirs(root);
    mkdirs(root2);
    make_gen(root, "afirst00", 'a', A, 100);
    make_gen(root, "bsecond0", 'b', B, 200);
    make_gen(root, "clocked0", 'c', C, 300);
    make_gen(root, "dsame000", 'd', D, 400);
    make_gen(root, "elines00", 'e', E, 500);
    make_gen(root2, "clocked0", 'c', C, 300);
    make_gen(root2, "dsame000", 'd', D, 400);
    make_gen(root2, "elines00", 'e', E, 500);

    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    log_clear();
    CHECK(sh_modserve_index_build(root) == 5);
    /* The later install asking another value loses, both named. */
    CHECK(log_has("MODS: requirements: conflict: com_showFPS: bsecond0 asks \"60\", afirst00 asks \"120\"; "
                  "bsecond0, the later install, loses"));
    CHECK(log_has("MODS: requirements: com_showFPS=120 for afirst00") && log_has("MODS: requirements: r_fancy=1 for afirst00"));
    CHECK(log_has("MODS: requirements: 2 activate and 1 deactivate command(s) for afirst00"));
    CHECK(log_has("MODS: requirements: com_showFPS=120.0 for dsame000") && !log_has("for bsecond0"));
    CHECK(sh_modserve_requirements() == 4);

    log_clear();
    CHECK(sh_modserve_requirements_apply(&g_gates, "editor", &r) == -1);
    CHECK(r.needed == 4 && r.live == 3 && r.not_live == 1 && r.commands == 2);
    CHECK(!strcmp(g_text_val[0], "120") && !strcmp(g_text_val[1], "1") && !strcmp(g_text_val[3], "two words") &&
          !strcmp(g_text_val[2], "0"));
    /* Activate lines run after the cvars, in order, trimmed, once. */
    CHECK(ev_first("C:echo first on") > ev_last("S:") && ev_first("C:bind x \"say hi\";") > ev_first("C:echo first on"));
    CHECK(ev_first("C:echo second on") < 0 && ev_first("C:echo e off") < 0 && ev_first("C:echo first off") < 0);
    CHECK(log_has("MODS: requirements: afirst00: command \"echo first on\""));
    CHECK(log_has("MODS: requirements: afirst00: command \"bind x \"say hi\"\""));
    CHECK(log_has("MODS: editor: requirement ro_locked=1 (clocked0) is not live: the engine marks it read-only"));
    /* Only the bundles whose requirements are not live are blocked. A mod whose cvar lost to another is served all
     * the same: its row registers, only its value is not applied. */
    sh_modserve_plan_editor(&p);
    CHECK(p.count == 5);
    log_clear();
    CHECK(sh_modserve_plan_run_gated(&p, &g_ev, &g_gates, "editor", &r) == 4);
    CHECK(!log_has("(bsecond0) BLOCKED"));
    CHECK(log_has("(clocked0) BLOCKED: requirement ro_locked=1 is not live"));
    CHECK(ev_first("R:snapEditorEntityDef:mods/afirst00/thing") >= 0 && ev_first("R:snapEditorEntityDef:mods/dsame000/thing") >= 0 &&
          ev_first("R:snapEditorEntityDef:mods/elines00/thing") >= 0 && ev_first("R:snapEditorEntityDef:mods/bsecond0/thing") >= 0);
    CHECK(!strcmp(g_text_val[0], "120"));   /* the first mod's value applies */
    sh_modserve_plan_free(&p);
    /* Nothing runs twice. */
    CHECK(g_gate_lines == 2 && !log_has("command \""));
    g_report[0] = 0;
    CHECK(sh_modserve_requirements_report(report_line, NULL) >= 8);
    CHECK(strstr(g_report, "requirements: afirst00: cvar com_showFPS=120: live\n") != NULL);
    CHECK(strstr(g_report, "requirements: dsame000: cvar g_label=two words: live\n") != NULL);
    CHECK(strstr(g_report, "requirements: afirst00: activate command \"echo first on\": ran\n") != NULL);
    CHECK(strstr(g_report, "requirements: afirst00: deactivate command \"echo first off\": runs when the mod stops\n") != NULL);
    CHECK(strstr(g_report, "requirements: bsecond0: cvar com_showFPS=60: refused (com_showFPS=60 lost to afirst00") != NULL);
    CHECK(strstr(g_report, "requirements: bsecond0: activate command \"echo second on\": not run") != NULL);
    CHECK(strstr(g_report, "requirements: clocked0: cvar ro_locked=1: NOT live (the engine marks it read-only; its steps are blocked)\n") != NULL);
    CHECK(strstr(g_report, "requirements: elines00: deactivate command \"echo e off\": runs when the mod stops\n") != NULL);

    /* afirst00 and bsecond0 go: afirst00's deactivate line runs, r_fancy is
     * restored, com_showFPS stays (dsame000 asks the same number). */
    CHECK(sh_modserve_index_build(root2) == 3);
    log_clear();
    g_events[0] = 0;
    (void)sh_modserve_requirements_apply(&g_gates, "rescan", &r);
    CHECK(ev_first("C:echo first off") >= 0 && ev_first("C:echo second on") < 0 && r.commands == 1);
    CHECK(log_has("MODS: rescan: requirements of afirst00 stopped; running its deactivate commands"));
    CHECK(!strcmp(g_text_val[1], "0") && log_has("requirement released: r_fancy restored to 0"));
    CHECK(!strcmp(g_text_val[0], "120") && r.restored == 1);

    /* Nothing installed asks anything: com_showFPS and g_label return to what
     * they displaced, elines00's line runs, and nothing is held. */
    CHECK(sh_modserve_index_build(plain_root) == 1);
    g_events[0] = 0;
    log_clear();
    CHECK(sh_modserve_requirements_apply(&g_gates, "editor", &r) == 0);
    CHECK(!strcmp(g_text_val[0], "200") && !strcmp(g_text_val[3], "") && ev_first("C:echo e off") >= 0);
    CHECK(sh_modserve_test_gates_owned() == 0 && sh_modserve_requirements_held() == 0);
    g_report[0] = 0;
    CHECK(sh_modserve_requirements_report(report_line, NULL) == 1 && strstr(g_report, "requirements: none"));
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
}

/* A map's requirements are decided by the mods it uses, in its row order:
 * an earlier install the map does not use never takes a cvar from one of its
 * rows, and two rows give the same result whichever was installed first. */
static int reject_shared_requirement(const char *name, const char *value)
{
    return strcmp(name, "com_showFPS") || strcmp(value, "60");
}

static void test_requirements_by_map(void)
{
    char top[MAX_PATH], root[MAX_PATH], h_b[65], h_c[65];
    char *slash;
    const char *list[2];
    sh_modserve_gates r;
    static const char *const OLD = "{\"cvars\": {\"com_showFPS\": 120}}";
    static const char *const B = "{\"cvars\": {\"com_showFPS\": 60}}";
    static const char *const C = "{\"cvars\": {\"com_showFPS\": 30}}";
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\reqmap\\mods", top);
    mkdirs(root);
    make_gen(root, "aold0000", 'a', OLD, 100);
    make_gen(root, "bmine000", 'b', B, 200);
    make_gen(root, "cmine000", 'c', C, 300);
    hash64('b', h_b);
    hash64('c', h_c);
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 3);

    /* The map uses bmine000 only, in the editor: its row decides; an install it does not use (a Toybox row) asks
     * nothing here, its requirements applying only in maps that use it. */
    list[0] = h_b;
    log_clear();
    (void)sh_modserve_scope_set(list, 1, 1);
    CHECK(!log_has("MODS: requirements: conflict: com_showFPS: aold0000"));
    CHECK(sh_modserve_requirements_apply(&g_gates, "map load", &r) == 1 && !strcmp(g_text_val[0], "60"));
    g_report[0] = 0;
    CHECK(sh_modserve_requirements_report(report_line, NULL) >= 3);
    CHECK(strstr(g_report, "requirements: bmine000: cvar com_showFPS=60: live\n") != NULL);
    CHECK(strstr(g_report, "requirements: aold0000: cvar com_showFPS=120: not active for this map (the open map does not "
                           "use it") != NULL);
    /* Changing session releases an existing solo hold and rejects readmission. */
    {
        sh_modserve_gate_ops locked = g_gates;
        locked.allow_requirement = reject_shared_requirement;
        CHECK(sh_modserve_requirements_apply(&locked, "peer joined", &r) == -1);
        CHECK(r.not_live == 1 && r.restored == 1 && !strcmp(g_text_val[0], "200"));
        CHECK(sh_modserve_requirements_apply(&locked, "shared", &r) == -1);
        CHECK(!r.changed && r.not_live == 1 && !strcmp(g_text_val[0], "200"));
    }
    /* Its Play: only the map's own mods apply. */
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) > 0);
    CHECK(sh_modserve_requirements_apply(&g_gates, "play", &r) == 1 && !strcmp(g_text_val[0], "60") && r.live == 1);
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR) > 0);

    /* Two rows asking one cvar: the first row wins, in either order, whatever the install order. */
    list[0] = h_c;
    list[1] = h_b;
    (void)sh_modserve_scope_set(list, 2, 1);
    CHECK(sh_modserve_requirements_apply(&g_gates, "map load", &r) == 1 && !strcmp(g_text_val[0], "30"));
    {
        /* Both mods' rows register in the map: the one that lost the cvar is not blocked, so its placed entity resolves
         * and the map opens; the first row's value applies. */
        sh_modserve_plan pm;
        sh_modserve_plan_editor(&pm);
        log_clear();
        (void)sh_modserve_plan_run_gated(&pm, &g_ev, &g_gates, "map load", &r);
        CHECK(!log_has("BLOCKED") && pm.blocked == 0);
        sh_modserve_plan_free(&pm);
    }
    g_report[0] = 0;
    CHECK(sh_modserve_requirements_report(report_line, NULL) >= 3);
    CHECK(strstr(g_report, "requirements: bmine000: cvar com_showFPS=60: refused (com_showFPS=60 lost to cmine000, which "
                           "this map lists first and asks \"30\")\n") != NULL);
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) > 0);
    CHECK(sh_modserve_requirements_apply(&g_gates, "play", &r) == 1 && !strcmp(g_text_val[0], "30"));
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR) > 0);
    list[0] = h_b;
    list[1] = h_c;
    (void)sh_modserve_scope_set(list, 2, 1);
    CHECK(sh_modserve_requirements_apply(&g_gates, "map load", &r) == 1 && !strcmp(g_text_val[0], "60"));
    {
        /* The map chose cmine000 for the cvar: it is decided before the rows, and said so; the choice cleared, the
         * first row's value is back. */
        const char *slot[1] = { "cvar/com_showFPS" }, *key[1] = { "cmine000" };
        CHECK(sh_modserve_scope_set_choices(slot, key, 1, 1) >= 1);
        CHECK(sh_modserve_requirements_apply(&g_gates, "choice", &r) == 1 && !strcmp(g_text_val[0], "30"));
        g_report[0] = 0;
        (void)sh_modserve_requirements_report(report_line, NULL);
        CHECK(strstr(g_report, "requirements: bmine000: cvar com_showFPS=60: refused (com_showFPS=60 lost to cmine000, which "
                               "this map chose and asks \"30\")\n") != NULL);
        CHECK(sh_modserve_scope_set_choices(NULL, NULL, 0, 1) >= 1);
        CHECK(sh_modserve_requirements_apply(&g_gates, "choice", &r) == 1 && !strcmp(g_text_val[0], "60"));
    }

    /* Placeables keep their requirements even when there is no whole-map selection. */
    CHECK(sh_modserve_scope_set_rules(NULL, NULL, 0, 1) >= 0);
    CHECK(sh_modserve_requirements_apply(&g_gates, "automatic", &r) == 1 && !strcmp(g_text_val[0], "60"));

    /* No map open: no undeclared mod's requirements apply, so none of the three asks the cvar. */
    (void)sh_modserve_scope_set(NULL, 0, 0);
    CHECK(sh_modserve_requirements_apply(&g_gates, "hub", &r) == 0 && strcmp(g_text_val[0], "120") &&
          strcmp(g_text_val[0], "60") && strcmp(g_text_val[0], "30"));
    sh_modserve_scope_enable(0);
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
}

/* A path has no cap on its providers: seventy mods carry the same game file, and a map that uses only the last of
 * them is served by it. */
#define MANY_DECL "generated/decls/entitydef/monster/revenant.decl"
static void test_many_providers(void)
{
    static const fx_file other[] = { { MANY_DECL, "entityDef rev { other }", -1, "entityDef", "monster/revenant", NULL, 'a' } };
    static const fx_file last[] = { { MANY_DECL, "entityDef rev { last! }", -1, "entityDef", "monster/revenant", NULL, 'b' } };
    char top[MAX_PATH], root[MAX_PATH], salt[16], hash[65], last_hash[65];
    const char *list[1];
    char *slash;
    sh_modserve_hit hit;
    int i;
    printf("-- seventy mods carry one game file: the one the map uses serves it, however many there are\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\many\\mods", top);
    mkdirs(root);
    for (i = 0; i < 70; ++i) {
        _snprintf_s(salt, sizeof salt, _TRUNCATE, "many%04d", i);
        _snprintf_s(hash, sizeof hash, _TRUNCATE, "%064x", i + 1);
        g_bundle_hash = hash;
        make_bundle(root, salt, salt, '0', "\"" MANY_DECL "\"", i == 69 ? last : other, 1, "{\"installedAt\": 100}");
        if (i == 69) strcpy_s(last_hash, sizeof last_hash, hash);
    }
    g_bundle_hash = NULL;
    sh_modserve_scope_enable(0);
    CHECK(sh_modserve_index_build(root) == 70);
    sh_modserve_scope_enable(1);
    list[0] = last_hash;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 0);
    CHECK(sh_modserve_lookup(MANY_DECL, &hit) && !strcmp(hit.bundle_id, "many0069"));
    (void)sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(0);
}

/* The texts one path composes, and the pick among them, have no cap: seventy mods add one whitelist entry each to
 * the same game list. Every entry composes with scope off and with all seventy declared, the memo tells apart two
 * sets that differ only past the 64th provider, and the pick resolves only the last one's needs. */
#define MANY_WL "generated/decls/damage/many_list.decl"   /* a list of a decl of the maps (not an editor tweak) */
static void test_many_composed(void)
{
    static char texts[70][160], hashes[70][65], shas[70][65], body[65536];
    fx_file f[1];
    char top[MAX_PATH], root[MAX_PATH], salt[16], want[64];
    const char *list[70];
    char *slash;
    int i, all;
    printf("-- seventy mods add to one list: every entry composes, and the composition's memo tells sets apart\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\manylist\\mods", top);
    mkdirs(root);
    for (i = 0; i < 70; ++i) {
        _snprintf_s(salt, sizeof salt, _TRUNCATE, "list%04d", i);
        _snprintf_s(hashes[i], sizeof hashes[i], _TRUNCATE, "%064x", 0x1000 + i);
        _snprintf_s(texts[i], sizeof texts[i], _TRUNCATE,
                    "{\n\tedit = {\n\t\tvalidEncounters = {\n\t\t\tnum = 1;\n\t\t\titem[0] = \"entry_%02d\";\n\t\t}\n\t}\n}\n", i);
        f[0].path = MANY_WL;
        f[0].body = texts[i];
        f[0].size = -1;
        f[0].ptype = "damage";
        f[0].pname = "many_list";
        f[0].needs = NULL;
        f[0].blob = '0';
        _snprintf_s(shas[i], sizeof shas[i], _TRUNCATE, "%064x", 0x2000 + i);
        g_fx_sha = shas[i];
        g_bundle_hash = hashes[i];
        make_bundle(root, salt, salt, '0', "\"" MANY_WL "\"", f, 1, "{\"installedAt\": 100}");
        list[i] = hashes[i];
    }
    g_bundle_hash = NULL;
    g_fx_sha = NULL;
    sh_modserve_scope_enable(0);
    CHECK(sh_modserve_index_build(root) == 70);
    CHECK(open_text(MANY_WL, body, sizeof body) == 1);
    for (i = 0, all = 1; i < 70; ++i) {
        _snprintf_s(want, sizeof want, _TRUNCATE, "\"entry_%02d\"", i);
        if (!strstr(body, want)) { printf("  scope off: %s not composed\n", want); all = 0; }
    }
    CHECK(all);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_scope_set(list, 70, 1) >= 0);
    CHECK(open_text(MANY_WL, body, sizeof body) == 1);
    for (i = 0, all = 1; i < 70; ++i) {
        _snprintf_s(want, sizeof want, _TRUNCATE, "\"entry_%02d\"", i);
        if (!strstr(body, want)) { printf("  all declared: %s not composed\n", want); all = 0; }
    }
    CHECK(all);
    CHECK(sh_modserve_scope_set(list, 69, 1) >= 0);   /* the seventieth not declared */
    CHECK(open_text(MANY_WL, body, sizeof body) == 1);
    CHECK(strstr(body, "\"entry_68\"") != NULL && !strstr(body, "\"entry_69\""));
    CHECK(sh_modserve_scope_set(list, 70, 1) >= 0);   /* and again: the memo keeps each set's own text */
    CHECK(open_text(MANY_WL, body, sizeof body) == 1);
    CHECK(strstr(body, "\"entry_69\"") != NULL);
    (void)sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(0);
}

/* ------------------------------------------------------------------ conflicts */

char *sh_modserve_test_compose(const char *const *texts, int n, int *added);

#define CONDUCTOR "generated/decls/entitydef/ai/conductor/coop/snapmap_default.decl"
#define WHITELIST "generated/decls/snappropertyinspector_whitelistencounterdecl/single_encounters_white_list_inspector.decl"
#define CYB_AW    "generated/decls/animweb/zion/boss/cyberdem_ai.decl"
#define NEEDY     "generated/decls/aipaingraph/cyberdem_ai.decl"

#define CONDUCTOR_HEAD \
    "{\r\n\tinherit = \"ai/base/conductor\";\r\n\tclass = \"idAIConductor_Coop\";\r\n" \
    "\teditorVars {\r\n\t\tcolor = ( 1, 1, 1, 1 );\r\n\t}\r\n\tedit = {\r\n\t\taiTypeList = {\r\n"
#define CONDUCTOR_STOCK_ITEMS \
    "\t\t\titem[0] = {\r\n\t\t\t\taiType = \"SPAWN_AI_TYPE_IMP\";\r\n\t\t\t\tentityDef = \"ai/demon/imp_coop\";\r\n\t\t\t}\r\n" \
    "\t\t\titem[1] = {\r\n\t\t\t\taiType = \"SPAWN_AI_TYPE_ARCHVILE\";\r\n\t\t\t\tentityDef = \"ai/demon/archvile_coop\";\r\n\t\t\t}\r\n"
#define CONDUCTOR_TAIL "\t\t}\r\n\t\tglobalAIMods = {\r\n\t\t\tnum = 1;\r\n\t\t\titem[0] = {\r\n\t\t\t\taiType = \"SPAWN_AI_TYPE_IMP\";\r\n\t\t\t}\r\n\t\t}\r\n\t}\r\n}"
#define ITEM(n, type, def) "\t\t\titem[" #n "] = {\r\n\t\t\t\taiType = \"" type "\";\r\n\t\t\t\tentityDef = \"" def "\";\r\n\t\t\t}\r\n"

/* The game's conductor, the text the edits apply to (modregistry.h). */
#define CONDUCTOR_BASE CONDUCTOR_HEAD "\t\t\tnum = 2;\r\n" CONDUCTOR_STOCK_ITEMS CONDUCTOR_TAIL
#define CONDUCTOR_CYBER CONDUCTOR_HEAD "\t\t\tnum = 3;\r\n" CONDUCTOR_STOCK_ITEMS \
    ITEM(2, "524288", "ai/demon/cyberdem_hell") CONDUCTOR_TAIL
#define CONDUCTOR_GUARD CONDUCTOR_HEAD "\t\t\tnum = 4;\r\n" CONDUCTOR_STOCK_ITEMS \
    ITEM(2, "2097152", "ai/demon/talismanguard/staff") ITEM(3, "4194304", "ai/demon/talismanguard/hammer") CONDUCTOR_TAIL
#define CONDUCTOR_SPIDER CONDUCTOR_HEAD "\t\t\tnum = 3;\r\n" CONDUCTOR_STOCK_ITEMS \
    ITEM(2, "1048576", "ai/demon/spider_mastermind_base") CONDUCTOR_TAIL

#define WL_A "{\n\tedit = {\n\t\tvalidEncounters = {\n\t\t\tnum = 3;\n\t\t\titem[0] = \"single_archvile\";\n" \
    "\t\t\titem[1] = \"single_zombie\";\n\t\t\titem[2] = \"single_cyberdemon\";\n\t\t}\n\t}\n}\n"
#define WL_B "{\n\tedit = {\n\t\tvalidEncounters = {\n\t\t\tnum = 3;\n\t\t\titem[0] = \"single_archvile\";\n" \
    "\t\t\titem[1] = \"single_zombie\";\n\t\t\titem[2] = \"single_spider_mastermind\";\n\t\t}\n\t}\n}\n"

/* animWeb-style text: outside the composable grammar (no '='). */
#define MD6_HEAD "{\n\tinit {\n\t\tinherit \"player/tp_body\"\n\t}\n\tevents {\n"
#define MD6_STOCK "\t\tanim \"md6/stock/walk.md6anim\" {\n\t\t\tevent \"ae_footstep\" {\n\t\t\t\tframe 4\n\t\t\t\trow 0\n\t\t\t\tlocked 0\n\t\t\t}\n\t\t}\n"
#define MD6_TAIL(extra) "\t}\n\taliases {\n" extra "\t}\n\tuserChannelWeightGroupOverride {\n\t\t\"MD6_WEIGHTGROUP_ALL\"\n\t}\n}\n"
#define AW_TEXT(extra) "{\n\tprops {\n\t\tgridSize 32\n\t\tmodelInfos {\n\t\t\t\"zion/characters/monsters/cyberdem/base/cyberdemon.md6\" \"\"\n\t\t}\n\t}\n" extra "}\n"

/* The stock module_lift_door md6Def (bare statement grammar; its meshKits pair
 * `"doors" = ""` has no terminator), split where its events block closes. */
#define LIFT_HEAD \
    "{\r\n" \
    "\tinit {\r\n" \
    "\t\tmesh \"md6/objects/props_set/doors/module_lift_door/assets/mesh/module_lift_door.md6mesh\"\r\n" \
    "\t\toffset ( 0 0 0 )\r\n" \
    "\t\tcalcRefBoundsFromJoints 0\r\n" \
    "\t}\r\n" \
    "\tuserProps {\r\n" \
    "\t}\r\n" \
    "\tjointGroups {\r\n" \
    "\t}\r\n" \
    "\tevents {\r\n" \
    "\t\tanim \"md6/cineractive/maps/lazarus_labs/cyberdrome/cyber_intro/cyberdem_intro_door.md6anim\" {\r\n" \
    "\t\t\tevent \"ae_startFX\" {\r\n" \
    "\t\t\t\tframe 26\r\n" \
    "\t\t\t\trow 0\r\n" \
    "\t\t\t\tlocked 0\r\n" \
    "\t\t\t\tfxCondition_t FX_CINEMATIC_1\r\n" \
    "\t\t\t}\r\n" \
    "\t\t\tevent \"ae_startFX\" {\r\n" \
    "\t\t\t\tframe 158\r\n" \
    "\t\t\t\trow 1\r\n" \
    "\t\t\t\tlocked 0\r\n" \
    "\t\t\t\tfxCondition_t FX_CINEMATIC_2\r\n" \
    "\t\t\t}\r\n" \
    "\t\t}\r\n"
#define LIFT_TAIL \
    "\t}\r\n" \
    "\taliases {\r\n" \
    "\t\talias {\r\n" \
    "\t\t\tname \"open_ico/closed\"\r\n" \
    "\t\t\tanim \"md6/objects/props_set/doors/module_lift_door/motion/closed.md6anim\"\r\n" \
    "\t\t}\r\n" \
    "\t\talias {\r\n" \
    "\t\t\tname \"open_ico/open\"\r\n" \
    "\t\t\tanim \"md6/objects/props_set/doors/module_lift_door/motion/open.md6anim\"\r\n" \
    "\t\t}\r\n" \
    "\t\talias {\r\n" \
    "\t\t\tname \"open_ico/open_into\"\r\n" \
    "\t\t\tanim \"md6/objects/props_set/doors/module_lift_door/motion/open_into.md6anim\"\r\n" \
    "\t\t}\r\n" \
    "\t\talias {\r\n" \
    "\t\t\tname \"open_ico/open_out\"\r\n" \
    "\t\t\tanim \"md6/objects/props_set/doors/module_lift_door/motion/open_out.md6anim\"\r\n" \
    "\t\t}\r\n" \
    "\t\talias {\r\n" \
    "\t\t\tname \"cyber_intro/cyberdem_intro_door\"\r\n" \
    "\t\t\tanim \"md6/cineractive/maps/lazarus_labs/cyberdrome/cyber_intro/cyberdem_intro_door.md6anim\"\r\n" \
    "\t\t}\r\n" \
    "\t}\r\n" \
    "\tprops {\r\n" \
    "\t\tprop \"_info\" {\r\n" \
    "\t\t\ttag \"fx_panel\" {\r\n" \
    "\t\t\t\ttrans ( 13.5252 7.7636 76.9484 )\r\n" \
    "\t\t\t\trot ( 0 0 0 1 )\r\n" \
    "\t\t\t\tparent \"base\"\r\n" \
    "\t\t\t}\r\n" \
    "\t\t\ttag \"fx_door_upper\" {\r\n" \
    "\t\t\t\ttrans ( 1 0 100 )\r\n" \
    "\t\t\t\trot ( 0 0 0 1 )\r\n" \
    "\t\t\t\tparent \"origin\"\r\n" \
    "\t\t\t}\r\n" \
    "\t\t}\r\n" \
    "\t}\r\n" \
    "\teyeInfoCollection 0 {\r\n" \
    "\t}\r\n" \
    "\tmeshKits {\r\n" \
    "\t\tHeads 0 {\r\n" \
    "\t\t}\r\n" \
    "\t\tGear 0 {\r\n" \
    "\t\t}\r\n" \
    "\t\tGore 0 {\r\n" \
    "\t\t}\r\n" \
    "\t\tDoor 1 {\r\n" \
    "\t\t\t\"doors\" = \"\"\r\n" \
    "\t\t}\r\n" \
    "\t\tMelee_Highlight 0 {\r\n" \
    "\t\t}\r\n" \
    "\t}\r\n" \
    "\tuserChannelWeightGroupOverride {\r\n" \
    "\t\t\"MD6_WEIGHTGROUP_ALL\"\r\n" \
    "\t}\r\n" \
    "}"

static int cf_source(void *c, const char *type, const char *name)
{
    (void)c;
    if (!_stricmp(type, "animWeb") && !_stricmp(name, "player/fp_hands_mp")) return 1;
    if (!_stricmp(type, "animWeb") && !_stricmp(name, "player/fp_hands_sp")) return 1;
    if (!_stricmp(type, "md6Def") && !_stricmp(name, "zion/stock/known.md6")) return 1;
    return 0;
}
/* The game archives: the player hands' md6Def is shipped although the
 * registry has not registered its source yet (as live at map activation). */
static int cf_stock(void *c, const char *request)
{
    (void)c;
    return !strcmp(request, "generated/decls/md6def/zion/player/human/base/mp.md6.decl") ? 1 : 0;
}
static const sh_modserve_engine_ops g_cf = { NULL, cf_source, fake_register, fake_load, cf_stock };

/* ------------------------------------------------------------------ gated raw resources */

#define GT_MODEL "generated/basemodel/md6/mods/gtraw000/body.bmd6model"
#define GT_IMAGE "generated/image/mods/gtraw000/skin.bimage"
#define GT_ANIM  "cooked/anim/md6/mods/gtraw000/idle.bmd6anim"
#define GT_LATE  "generated/image/mods/gtraw000/late.bimage"

static int raw_visit(void *context, const char *type, const char *name, const char *request, const char *bundle_id)
{
    char *seen = (char *)context;
    size_t at = strlen(seen);
    (void)request;
    _snprintf_s(seen + at, 1024 - at, _TRUNCATE, "%s:%s:%s;", type, name, bundle_id);
    return 1;
}

/* A model or image a gated bundle serves before its gates are live is
 * offered once the gates are live, once; one first served after the gates
 * were live, and other kinds, are never offered. */
static void test_ungated_raw(void)
{
    static const fx_file gt[] = {
        { GT_MODEL, "MODEL", -1, "baseModel", "md6/mods/gtraw000/body.md6mesh", NULL, '1' },
        { GT_IMAGE, "IMAGE", -1, "image", "mods/gtraw000/skin", NULL, '2' },
        { GT_ANIM, "ANIM", -1, "anim", "md6/mods/gtraw000/idle.md6anim", NULL, '3' },
        { GT_LATE, "LATE", -1, "image", "mods/gtraw000/late", NULL, '4' },
    };
    char top[MAX_PATH], root[MAX_PATH], text[64], seen[1024];
    char *slash;
    sh_modserve_gates r;
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\gated\\mods", top);
    mkdirs(root);
    g_bundle_extra = "\"requirements\": {\"cvars\": {\"g_useResourceBlackList\": \"0\", \"g_useImageBlackList\": \"0\"}},\n  ";
    make_bundle(root, "gtraw000", "gtraw000", '6', NULL, gt, 4, NULL);
    g_bundle_extra = NULL;
    CHECK(sh_modserve_index_build(root) == 1);
    /* The gates cannot be set: not live; the boot-time opens are ungated. */
    gates_reset(1, 1, 0);
    CHECK(sh_modserve_requirements_apply(&g_gates, "editor", &r) == -1 && r.live == 0);
    CHECK(open_text(GT_MODEL, text, sizeof text) == 1 && open_text(GT_IMAGE, text, sizeof text) == 1 &&
          open_text(GT_ANIM, text, sizeof text) == 1);
    seen[0] = 0;
    CHECK(sh_modserve_each_ungated_raw(raw_visit, seen) == 0 && !seen[0]);
    /* Live now: the model and the image are offered, the anim is not. */
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    CHECK(sh_modserve_requirements_apply(&g_gates, "editor", &r) == 1 && r.live == 2);
    CHECK(open_text(GT_LATE, text, sizeof text) == 1);
    seen[0] = 0;
    CHECK(sh_modserve_each_ungated_raw(raw_visit, seen) == 2);
    CHECK(strstr(seen, "baseModel:md6/mods/gtraw000/body.md6mesh:gtraw000;") && strstr(seen, "image:mods/gtraw000/skin:gtraw000;"));
    CHECK(!strstr(seen, "idle") && !strstr(seen, "late"));
    /* Settled: not offered again, also after a rescan of the same bytes. */
    seen[0] = 0;
    CHECK(sh_modserve_each_ungated_raw(raw_visit, seen) == 0 && !seen[0]);
    CHECK(sh_modserve_index_rescan() == 1);
    CHECK(sh_modserve_each_ungated_raw(raw_visit, seen) == 0 && !seen[0]);
    CHECK(sh_modserve_each_ungated_raw(NULL, NULL) == 0);
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    /* Leave the table test_requirements left. */
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\plain\\mods", top);
    (void)sh_modserve_index_build(root);
}

/* A surface model the game loaded at boot with the blacklists on (the stock spider mesh): the gated reload offers
 * it once the bundle's requirements are live, and that reload, outside any watermark, runs inside its own keeper.
 * The surface material the mesh names stays in no plan and no early-decl list. */
#define GS_MESH "generated/basemodel/md6/characters/monsters/gs/body.bmd6model"
#define GS_MAT  "generated/decls/material/models/monsters/gs/body.decl"
#define GS_ENT  "generated/decls/entitydef/mods/gsmod000/thing.decl"
#define GL_MESH "generated/basemodel/md6/characters/monsters/gl/body.bmd6model"
#define GS_MESH_BYTES "stock gs mesh"
#define GS_MAT_BYTES "{ diffusemap models/monsters/gs/body }"
static int gs_read(void *c, const char *source, const char *sha, unsigned char **bytes, size_t *len)
{
    const char *body;
    (void)c; (void)sha;
    if (!_stricmp(source, GS_MESH) || !_stricmp(source, GL_MESH)) body = GS_MESH_BYTES;
    else if (!_stricmp(source, GS_MAT)) body = GS_MAT_BYTES;
    else return SH_MB_STOCK_ABSENT;
    *len = strlen(body);
    *bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, *len);
    memcpy(*bytes, body, *len);
    return SH_MB_STOCK_OK;
}
static void test_surface_gated_reload(void)
{
    static const fx_file gs[] = {
        { GS_MESH, GS_MESH_BYTES, -1, "baseModel", "md6/characters/monsters/gs/body.md6mesh",
          "[{\"type\":\"material\",\"name\":\"models/monsters/gs/body\"}]", '1' },
        { GS_MAT, GS_MAT_BYTES, -1, "material", "models/monsters/gs/body", NULL, '2' },
        { GS_ENT, "{ thing }", -1, "entityDef", "mods/gsmod000/thing",
          "[{\"type\":\"material\",\"name\":\"models/monsters/gs/body\"}]", '3' },
    };
    char top[MAX_PATH], root[MAX_PATH], text[64], seen[1024], h[65];
    const char *hashes[1];
    char *slash;
    int n;
    sh_modserve_gates r;
    sh_modserve_plan map, ed;
    sh_mb_stock_ops ops;
    printf("-- a surface model loaded under the blacklists is reloaded, inside a keeper; its surface decl is in no plan\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\gated-surface\\mods", top);
    mkdirs(root);
    memset(&ops, 0, sizeof ops);
    ops.read = gs_read;
    sh_mb_set_stock_ops(&ops);
    g_bundle_extra = "\"requirements\": {\"cvars\": {\"g_useResourceBlackList\": \"0\", \"g_useImageBlackList\": \"0\"}},\n  ";
    g_fx_restore = GS_MESH;
    g_fx_restore2 = GS_MAT;
    make_bundle(root, "gsmod000", "gsmod000", 'c', NULL, gs, 3, NULL);
    g_fx_restore = g_fx_restore2 = NULL;
    g_bundle_extra = NULL;
    CHECK(sh_modserve_index_build(root) == 1);
    CHECK(sh_modserve_is_surface(GS_MESH) == 1 && sh_modserve_is_surface(GS_MAT) == 1 && sh_modserve_is_surface(GS_ENT) == 0);
    /* Boot: the gates are on and cannot be set yet; the game loads the mesh. */
    gates_reset(1, 1, 0);
    CHECK(sh_modserve_requirements_apply(&g_gates, "editor", &r) == -1 && r.live == 0);
    CHECK(open_text(GS_MESH, text, sizeof text) == 1 && !strcmp(text, GS_MESH_BYTES));
    seen[0] = 0;
    CHECK(sh_modserve_each_ungated_raw(raw_visit, seen) == 0 && !seen[0]);
    /* The map load turns the gates off: the held surface mesh is offered. */
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    CHECK(sh_modserve_requirements_apply(&g_gates, "map load", &r) == 1 && r.live == 2);
    seen[0] = 0;
    n = sh_modserve_each_ungated_raw(raw_visit, seen);
    CHECK(n == 1 && strstr(seen, "baseModel:md6/characters/monsters/gs/body.md6mesh:gsmod000;") != NULL);
    if (n != 1) printf("  gated reload list (%d): %s\n", n, seen);
    /* That reload runs outside any watermark (the map load's scope apply):
     * it opens its own keeper; inside the editor pass that pass's keeps it. */
    CHECK(sh_modserve_inplace_keeper(0, n) == 1 && sh_modserve_inplace_keeper(1, n) == 0);
    /* Settled: not offered again. */
    seen[0] = 0;
    CHECK(sh_modserve_each_ungated_raw(raw_visit, seen) == 0 && !seen[0]);
    /* The surface material decl (and the mesh) are in no plan; no early-decl re-parse. */
    hashes[0] = hash64('c', h);
    CHECK(sh_modserve_plan_bundles(hashes, 1, &map, NULL) >= 1);
    CHECK(step_index(&map, "material", "models/monsters/gs/body") < 0 && step_index(&map, "entityDef", "mods/gsmod000/thing") >= 0);
    CHECK(step_index(&map, "baseModel", "md6/characters/monsters/gs/body.md6mesh") < 0);
    g_calls[0] = 0;
    g_already = NULL;
    CHECK(sh_modserve_plan_run(&map, &g_fake, "map") == map.count);
    CHECK(!strstr(g_calls, "models/monsters/gs/body"));
    sh_modserve_plan_free(&map);
    CHECK(sh_modserve_plan_editor(&ed) >= 0 && step_index(&ed, "material", "models/monsters/gs/body") < 0);
    sh_modserve_plan_free(&ed);
    seen[0] = 0;
    (void)sh_modserve_each_unopened_shadow(raw_visit, seen);
    CHECK(!strstr(seen, "models/monsters/gs/body"));
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    sh_mb_set_stock_ops(NULL);
    sh_modserve_test_reset_registration();
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\plain\\mods", top);
    (void)sh_modserve_index_build(root);
}

/* A boot that builds the mod folders: the game loads the stock surface mesh while the index is empty, so the mesh
 * is never marked ungated. The index built after it offers that mesh once the gates are live, once, and not again
 * after a rescan; the chained tables (prev) settle it. */
static void test_surface_built_after_boot(void)
{
    static const fx_file gs[] = {
        { GL_MESH, GS_MESH_BYTES, -1, "baseModel", "md6/characters/monsters/gl/body.md6mesh",
          "[{\"type\":\"material\",\"name\":\"models/monsters/gs/body\"}]", '1' },
        { GS_MAT, GS_MAT_BYTES, -1, "material", "models/monsters/gs/body", NULL, '2' },
        { GS_ENT, "{ thing }", -1, "entityDef", "mods/gsmod000/thing",
          "[{\"type\":\"material\",\"name\":\"models/monsters/gs/body\"}]", '3' },
    };
    char top[MAX_PATH], root[MAX_PATH], empty[MAX_PATH], seen[1024];
    char *slash;
    int n;
    sh_modserve_gates r;
    sh_mb_stock_ops ops;
    printf("-- a surface mesh the game loaded before the index served it is reloaded once the gates are live\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\gated-surface-late\\mods", top);
    _snprintf_s(empty, sizeof empty, _TRUNCATE, "%s\\gated-surface-empty\\mods", top);
    mkdirs(root);
    mkdirs(empty);
    memset(&ops, 0, sizeof ops);
    ops.read = gs_read;
    sh_mb_set_stock_ops(&ops);
    /* Boot: the folders are not built yet; the index is empty while the game
     * loads the mesh, so nothing is served (or marked) for it. */
    gates_reset(1, 1, 0);
    CHECK(sh_modserve_index_build(empty) == 0);
    CHECK(sh_modserve_is_surface(GL_MESH) == 0);
    /* The boot build finishes and the index is rebuilt with the bundle. */
    g_bundle_extra = "\"requirements\": {\"cvars\": {\"g_useResourceBlackList\": \"0\", \"g_useImageBlackList\": \"0\"}},\n  ";
    g_fx_restore = GL_MESH;
    g_fx_restore2 = GS_MAT;
    make_bundle(root, "gsmod000", "gsmod000", 'c', NULL, gs, 3, NULL);
    g_fx_restore = g_fx_restore2 = NULL;
    g_bundle_extra = NULL;
    CHECK(sh_modserve_index_build(root) == 1);
    CHECK(sh_modserve_is_surface(GL_MESH) == 1);
    CHECK(sh_modserve_requirements_apply(&g_gates, "editor", &r) == -1 && r.live == 0);
    seen[0] = 0;
    CHECK(sh_modserve_each_ungated_raw(raw_visit, seen) == 0 && !seen[0]);
    /* The map load turns the gates off: the never-opened mesh is offered. */
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    CHECK(sh_modserve_requirements_apply(&g_gates, "map load", &r) == 1 && r.live == 2);
    seen[0] = 0;
    n = sh_modserve_each_ungated_raw(raw_visit, seen);
    CHECK(n == 1 && strstr(seen, "baseModel:md6/characters/monsters/gl/body.md6mesh:gsmod000;") != NULL);
    if (n != 1) printf("  gated reload list (%d): %s\n", n, seen);
    /* Repaired: not offered again, also after a rescan of the same bytes. */
    seen[0] = 0;
    CHECK(sh_modserve_each_ungated_raw(raw_visit, seen) == 0 && !seen[0]);
    CHECK(sh_modserve_index_rescan() == 1);
    CHECK(sh_modserve_each_ungated_raw(raw_visit, seen) == 0 && !seen[0]);
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    sh_mb_set_stock_ops(NULL);
    sh_modserve_test_reset_registration();
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\plain\\mods", top);
    (void)sh_modserve_index_build(root);
}

/* ------------------------------------------------------------------ refresh */

#define RF_SH      "generated/decls/entitydef/monster/zombie.decl"
#define RF_SH_GONE "generated/decls/entitydef/monster/gonezombie.decl"
#define RF_KEEP    "generated/decls/entitydef/mods/rfmod000/keep.decl"
#define RF_NAME    "generated/decls/entitydef/mods/rfmod000/name.decl"
#define RF_OLD     "generated/decls/entitydef/mods/rfmod000/oldname.decl"
#define RF_MODEL   "generated/basemodel/md6/mods/rfmod000/body.bmd6model"
#define RF_IMAGE   "generated/image/mods/rfmod000/skin.bimage"
#define RF_ANIM    "cooked/anim/md6/mods/rfmod000/idle.bmd6anim"
#define RF_NEW     "generated/decls/entitydef/mods/rfmod000/new.decl"
#define RF_ROW     "generated/decls/snapeditorentitydef/mods/rfmod000/new.decl"
#define RF_CHILD   "generated/decls/entitydef/mods/rfmod000/child.decl"
#define RF_GRAND   "generated/decls/entitydef/mods/rfmod000/grandchild.decl"
#define RF_ORPHAN  "generated/decls/entitydef/mods/rfmod000/orphan.decl"
#define RF_DECOY   "generated/decls/entitydef/mods/rfmod000/decoy.decl"
#define RF_OLDROW  "generated/decls/snapeditorentitydef/mods/rfmod000/oldrow.decl"
#define RF_SHROW   "generated/decls/snapeditorentitydef/func/shadowrow.decl"   /* a stock editor row the mod shadows */
#define RF_INHERIT_CHILD  "{\n\tinherit = \"mods/rfmod000/name\";\n}\n"
#define RF_INHERIT_GRAND  "{\n\t// a parent\n\tinherit = \"mods/rfmod000/child\";\n}\n"
#define RF_INHERIT_ORPHAN "{\n\tinherit=\"monster/gonezombie\";\n}\n"
#define RF_INHERIT_DECOY  "{\n\t// inherit = \"mods/rfmod000/name\"\n\tedit = { inherit = \"mods/rfmod000/name\"; }\n}\n"

typedef struct rf_seen { char order[2048]; int keep_raw; int visits; } rf_seen;
static int rf_visit(void *context, const sh_modserve_refresh_item *it)
{
    rf_seen *s = (rf_seen *)context;
    size_t at = strlen(s->order);
    s->visits++;
    _snprintf_s(s->order + at, sizeof s->order - at, _TRUNCATE, "%d:%s:%s:%s%s;", it->kind, it->type, it->name,
                it->gone ? "gone" : "now", it->gates_live ? "" : ":gated");
    return it->kind == SH_MODSERVE_RF_DECL || !s->keep_raw;
}

/* A rescan that changed a bundle's files classifies requests as changed, new or gone against the replaced table.
 * The refresh visit offers exactly the changed decls, models and images and the gone shadows, in plan rank order
 * (gone shadows after decls, raw files last); marks carry over a rescan of the same bytes. */
static void test_refresh(void)
{
    static const fx_file v1[] = {
        { RF_SH, "entityDef z1 {}", -1, "entityDef", "monster/zombie", NULL, '1' },
        { RF_SH_GONE, "entityDef g1 {}", -1, "entityDef", "monster/gonezombie", NULL, '3' },
        { RF_KEEP, "entityDef keep {}", -1, "entityDef", "mods/rfmod000/keep", NULL, '4' },
        { RF_NAME, "entityDef n1 {}", -1, "entityDef", "mods/rfmod000/name", NULL, '5' },
        { RF_OLD, "entityDef old {}", -1, "entityDef", "mods/rfmod000/oldname", NULL, '7' },
        { RF_MODEL, "MODEL1", -1, "baseModel", "md6/mods/rfmod000/body.md6mesh", NULL, '8' },
        { RF_IMAGE, "IMAGE", -1, "image", "mods/rfmod000/skin", NULL, 'a' },
        { RF_ANIM, "ANIM1", -1, "anim", "md6/mods/rfmod000/idle.md6anim", NULL, 'b' },
        { RF_CHILD, RF_INHERIT_CHILD, -1, "entityDef", "mods/rfmod000/child", NULL, 'f' },
        { RF_GRAND, RF_INHERIT_GRAND, -1, "entityDef", "mods/rfmod000/grandchild", NULL, '0' },
        { RF_ORPHAN, RF_INHERIT_ORPHAN, -1, "entityDef", "mods/rfmod000/orphan", NULL, '1' },
        { RF_DECOY, RF_INHERIT_DECOY, -1, "entityDef", "mods/rfmod000/decoy", NULL, '2' },
        { RF_OLDROW, "{ entityDef \"mods/rfmod000/keep\" }", -1, "snapEditorEntityDef", "mods/rfmod000/oldrow",
          "[{\"type\":\"entityDef\",\"name\":\"mods/rfmod000/keep\"}]", '3' },
        { RF_SHROW, "{ entityDef \"monster/zombie\" }", -1, "snapEditorEntityDef", "func/shadowrow",
          "[{\"type\":\"entityDef\",\"name\":\"monster/zombie\"}]", 'g' },
    };
    static const fx_file v2[] = {
        { RF_SH, "entityDef z2 {}", -1, "entityDef", "monster/zombie", NULL, '2' },
        { RF_KEEP, "entityDef keep {}", -1, "entityDef", "mods/rfmod000/keep", NULL, '4' },
        { RF_NAME, "entityDef n2 {}", -1, "entityDef", "mods/rfmod000/name", NULL, '6' },
        { RF_MODEL, "MODEL2", -1, "baseModel", "md6/mods/rfmod000/body.md6mesh", NULL, '9' },
        { RF_IMAGE, "IMAGE", -1, "image", "mods/rfmod000/skin", NULL, 'a' },
        { RF_ANIM, "ANIM2", -1, "anim", "md6/mods/rfmod000/idle.md6anim", NULL, 'c' },
        { RF_NEW, "entityDef new {}", -1, "entityDef", "mods/rfmod000/new", NULL, 'd' },
        { RF_ROW, "{ entityDef \"mods/rfmod000/new\" }", -1, "snapEditorEntityDef", "mods/rfmod000/new",
          "[{\"type\":\"entityDef\",\"name\":\"mods/rfmod000/new\"}]", 'e' },
        { RF_CHILD, RF_INHERIT_CHILD, -1, "entityDef", "mods/rfmod000/child", NULL, 'f' },
        { RF_GRAND, RF_INHERIT_GRAND, -1, "entityDef", "mods/rfmod000/grandchild", NULL, '0' },
        { RF_ORPHAN, RF_INHERIT_ORPHAN, -1, "entityDef", "mods/rfmod000/orphan", NULL, '1' },
        { RF_DECOY, RF_INHERIT_DECOY, -1, "entityDef", "mods/rfmod000/decoy", NULL, '2' },
    };
    char top[MAX_PATH], root[MAX_PATH], text[64];
    char *slash;
    sh_modserve_diff d;
    rf_seen s;
    unopened_seen u;
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\refresh\\mods", top);
    mkdirs(root);
    make_bundle(root, "rfmod000", "rfmod000", '1', "\"" RF_SH "\", \"" RF_SH_GONE "\", \"" RF_SHROW "\"", v1, 14, NULL);
    CHECK(sh_modserve_index_build(root) == 1);
    /* The first table of this root replaces another root's, so every file is new. Gone and new shadows stay pending
     * (the engine may hold their text); new names of the mod are not. Settle them. */
    sh_modserve_last_diff(&d);
    CHECK(d.changed == 0 && d.added == 14 && d.changed_decls == 3 && d.pending > 0);
    /* The mod's own editor row is added; the shadow of a stock row counts as a changed row. */
    CHECK(d.added_rows == 1 && d.changed_rows == 1);
    memset(&s, 0, sizeof s);
    CHECK(sh_modserve_each_refresh(rf_visit, &s) == d.pending);
    CHECK(strstr(s.order, "1:entityDef:monster/imp:gone;") && strstr(s.order, "1:entityDef:monster/zombie:now;") &&
          strstr(s.order, "1:entityDef:monster/gonezombie:now;") && !strstr(s.order, "rfmod000"));
    sh_modserve_last_diff(&d);
    CHECK(d.pending == 0);
    /* The engine read some of v1 through the provider. */
    CHECK(open_text(RF_SH, text, sizeof text) == 1 && open_text(RF_NAME, text, sizeof text) == 1 &&
          open_text(RF_MODEL, text, sizeof text) == 1);
    /* A map used the mod: its gameplay decls are registered this session. */
    {
        sh_modserve_plan p;
        const char *h[1];
        char hash[65];
        h[0] = hash64('1', hash);
        CHECK(sh_modserve_plan_bundles(h, 1, &p, NULL) > 0);
        CHECK(sh_modserve_plan_run(&p, &g_fake, "map") > 0);
        sh_modserve_plan_free(&p);
        CHECK(sh_modserve_plan_refresh(&p) == 0 && p.count == 0);
        sh_modserve_plan_free(&p);
    }

    /* The author edits the folder; the rebuild rule writes v2; the rescan publishes it. */
    make_bundle(root, "rfmod000", "rfmod000", '2', "\"" RF_SH "\"", v2, 12, NULL);
    log_clear();
    CHECK(sh_modserve_index_rescan() == 1);
    sh_modserve_last_diff(&d);
    CHECK(d.changed == 4 && d.changed_decls == 2 && d.changed_models == 1 && d.changed_images == 0);
    /* A changed anim is reloaded in place at the next map pass, not a restart. */
    CHECK(d.changed_anims == 1 && d.changed_restart == 0 && d.changed_map == 0);
    CHECK(d.added == 2 && d.added_decls == 2 && d.added_rows == 1 && d.added_active == 1 && d.changed_rows == 0);
    /* The shadowed stock editor row that went counts as a gone row too (the
     * palette must be built again without the mod's version of it). */
    CHECK(d.gone == 4 && d.gone_shadows == 2 && d.gone_names == 1 && d.gone_rows == 2);
    CHECK(d.pending == 7 && d.dependents == 0);
    /* The new gameplay decl of the mod in use is planned once; the new row is the palette's. */
    {
        sh_modserve_plan p;
        CHECK(sh_modserve_plan_refresh(&p) == 1 && p.count == 1 && !strcmp(p.steps[0].name, "mods/rfmod000/new"));
        sh_modserve_plan_free(&p);
        CHECK(sh_modserve_plan_refresh(&p) == 0);
        sh_modserve_plan_free(&p);
    }
    /* The decls that inherit from a changed or gone decl follow it, at any
     * depth; a commented or nested inherit is no parent. Once per table. */
    unsigned parent_reads = sh_modserve_test_parent_reads();
    CHECK(sh_modserve_refresh_expand() == 3);
    CHECK(sh_modserve_test_parent_reads() == parent_reads);
    CHECK(sh_modserve_refresh_expand() == 0);
    sh_modserve_last_diff(&d);
    CHECK(d.pending == 10 && d.dependents == 3);
    /* Exactly the changed decls, the gone shadow, the inheriting decls by
     * generation and the changed model and anim, in that order. */
    memset(&s, 0, sizeof s);
    s.keep_raw = 1;
    CHECK(sh_modserve_each_refresh(rf_visit, &s) == 10);
    CHECK(strstr(s.order, "1:snapEditorEntityDef:mods/rfmod000/oldrow:gone;"));
    CHECK(strstr(s.order, "mods/rfmod000/child:now;") && strstr(s.order, "mods/rfmod000/orphan:now;") &&
          strstr(s.order, "mods/rfmod000/grandchild:now;") && !strstr(s.order, "decoy"));
    CHECK(strstr(s.order, "gonezombie:gone;") < strstr(s.order, "rfmod000/child:") &&
          strstr(s.order, "rfmod000/child:") < strstr(s.order, "rfmod000/grandchild:") &&
          strstr(s.order, "rfmod000/grandchild:") < strstr(s.order, "baseModel"));
    CHECK(strstr(s.order, "1:entityDef:monster/zombie:now;") && strstr(s.order, "1:entityDef:mods/rfmod000/name:now;"));
    CHECK(strstr(s.order, "1:entityDef:monster/gonezombie:gone;"));
    CHECK(strstr(s.order, "2:baseModel:md6/mods/rfmod000/body.md6mesh:now;"));
    CHECK(strstr(s.order, "4:anim:md6/mods/rfmod000/idle.md6anim:now;") &&
          strstr(s.order, "rfmod000/grandchild:") < strstr(s.order, "4:anim:"));
    CHECK(strstr(s.order, "mods/rfmod000/name:now;") < strstr(s.order, "gonezombie") &&
          strstr(s.order, "gonezombie") < strstr(s.order, "baseModel"));
    CHECK(!strstr(s.order, "keep") && !strstr(s.order, "skin") &&
          !strstr(s.order, "rfmod000/new") && !strstr(s.order, "oldname") && !strstr(s.order, ":gated"));
    /* The decls are settled and no early decl; the model and the anim are still pending. */
    sh_modserve_last_diff(&d);
    CHECK(d.pending == 2);
    memset(&u, 0, sizeof u);
    sh_modserve_each_unopened_shadow(unopened_visit, &u);
    CHECK(!strstr(u.order, "monster/zombie"));
    /* A rescan of the same bytes changes nothing and keeps the pending model and anim. */
    CHECK(sh_modserve_index_rescan() == 1);
    sh_modserve_last_diff(&d);
    CHECK(d.changed == 0 && d.added == 0 && d.gone == 0 && d.pending == 2);
    memset(&s, 0, sizeof s);
    CHECK(sh_modserve_each_refresh(rf_visit, &s) == 2 && strstr(s.order, "baseModel") && strstr(s.order, "4:anim:"));
    sh_modserve_last_diff(&d);
    CHECK(d.pending == 0);
    memset(&s, 0, sizeof s);
    CHECK(sh_modserve_each_refresh(rf_visit, &s) == 0);
    CHECK(sh_modserve_each_refresh(NULL, NULL) == 0);
    /* The model was read, the image was not. Re-enable after an
     * intervening scan and edits: refresh only changed, cached resources. */
    {
        const char *previous = sh_ms_root();
        fx_file next[12];
        memcpy(next, v2, sizeof next);
        CHECK(open_text(RF_MODEL, text, sizeof text) == 1);
        CHECK(open_text(RF_ANIM, text, sizeof text) == 1);
        CHECK(sh_ms_set_root(root) && sh_ms_set_disabled("rfmod000", 1));
        CHECK(sh_modserve_index_build(root) == 0);
        CHECK(sh_modserve_index_build(root) == 0);
        next[3].body = "MODEL3";
        next[3].blob = 'a';
        next[4].body = "EDIT2";
        next[4].blob = 'b';
        make_bundle(root, "rfmod000", "rfmod000", '3', "\"" RF_SH "\"", next, 12, NULL);
        CHECK(sh_ms_set_disabled("rfmod000", 0) && sh_modserve_index_rescan() == 1);
        sh_modserve_last_diff(&d);
        CHECK(d.changed_models == 1 && d.changed_images == 0 && d.changed_anims == 0);
        memset(&s, 0, sizeof s);
        CHECK(sh_modserve_each_refresh(rf_visit, &s) > 0 && strstr(s.order, "baseModel") &&
              !strstr(s.order, "4:anim:") && !strstr(s.order, "3:image:"));
        CHECK(sh_ms_set_root(previous));
    }
    /* Leave the table test_requirements left. */
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\plain\\mods", top);
    (void)sh_modserve_index_build(root);
}

static void test_deep_inheritance_refresh(void)
{
    enum { count = 12 };
    fx_file files[count];
    char root[MAX_PATH], names[count][64], paths[count][112], bodies[count][112];
    rf_seen seen = {0};
    snprintf(root, sizeof root, "%s\\..\\inheritance\\mods", g_root);
    strcpy_s(names[0], sizeof names[0], "monster/test_parent");
    strcpy_s(bodies[0], sizeof bodies[0], "{}");
    for (int i = 0; i < count; ++i) {
        if (i) {
            snprintf(names[i], sizeof names[i], "mods/chain000/child%d", i);
            snprintf(bodies[i], sizeof bodies[i], "{ inherit = \"%s\"; }", names[i - 1]);
        }
        snprintf(paths[i], sizeof paths[i], "generated/decls/entitydef/%s.decl", names[i]);
        files[i] = (fx_file){ paths[i], bodies[i], -1, "entityDef", names[i], NULL, 'a' };
    }
    const char *shadow = "\"generated/decls/entitydef/monster/test_parent.decl\"";
    make_bundle(root, "chain", "chain000", 'a', shadow, files, count, NULL);
    CHECK(sh_modserve_index_build(root) == 1);
    (void)sh_modserve_each_refresh(rf_visit, &seen);
    files[0].body = "{ changed = true; }";
    files[0].blob = 'b';
    make_bundle(root, "chain", "chain000", 'b', shadow, files, count, NULL);
    CHECK(sh_modserve_index_rescan() == 1);
    unsigned reads = sh_modserve_test_parent_reads();
    CHECK(sh_modserve_refresh_expand() == count - 1 && sh_modserve_test_parent_reads() == reads);
    memset(&seen, 0, sizeof seen);
    CHECK(sh_modserve_each_refresh(rf_visit, &seen) == count);
    const char *previous = seen.order;
    for (int i = 0; i < count; ++i) {
        const char *at = strstr(previous, names[i]);
        CHECK(at != NULL);
        if (at) previous = at + strlen(names[i]);
    }
}

/* A native/ replacement of a DOOM static model is reloaded in place when the open map's scope changes who serves
 * it, as an md6 model is: OpenGL keeps a session prop loaded across maps. The refresh offers it as a model, and
 * the engine's list entry is found by its name. */
static void test_static_model_refresh(void)
{
    static const fx_file sm[] = {
        { "cooked/model/models/snapmaps/props/new/crate01.bmodel", "BARRELBYTES", -1, "model",
          "cooked/model/models/snapmaps/props/new/crate01.bmodel", NULL, 's' },
    };
    char top[MAX_PATH], root[MAX_PATH], *slash;
    sh_modserve_diff d;
    rf_seen s;
    printf("-- a replaced DOOM static model is reloaded in place, found in the model list by its name\n");
    CHECK(sh_modserve_static_model_same("cooked/model/models/snapmaps/props/new/crate01.bmodel",
                                        "models/snapmaps/props/new/crate01.lwo"));
    CHECK(sh_modserve_static_model_same("cooked/model/models/snapmaps/props/new/crate01.bmodel",
                                        "MODELS/Snapmaps/Props/New/Crate01.LWO"));
    CHECK(!sh_modserve_static_model_same("cooked/model/models/snapmaps/props/new/crate01.bmodel",
                                         "models/snapmaps/props/new/crate02.lwo"));
    CHECK(!sh_modserve_static_model_same(NULL, "models/x.lwo"));
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\smodel\\mods", top);
    mkdirs(root);
    make_bundle(root, "smodel00", "smodel00", 'd', "\"cooked/model/models/snapmaps/props/new/crate01.bmodel\"", sm, 1, NULL);
    CHECK(sh_modserve_index_build(root) == 1);
    sh_modserve_last_diff(&d);
    CHECK(d.changed_models == 1 && d.changed_restart == 0);
    memset(&s, 0, sizeof s);
    (void)sh_modserve_each_refresh(rf_visit, &s);
    CHECK(strstr(s.order, "2:model:cooked/model/models/snapmaps/props/new/crate01.bmodel:now;") != NULL);
    if (!strstr(s.order, "2:model:")) fprintf(stderr, "  refresh: %s\n", s.order);
    CHECK(sh_modserve_index_build(g_root) >= 6);
}

static void test_compose_unit(void)
{
    const char *t[3];
    char *out;
    int added = -1;
    /* Three packs each appending to one list: the union, renumbered. */
    t[0] = CONDUCTOR_CYBER; t[1] = CONDUCTOR_GUARD; t[2] = CONDUCTOR_SPIDER;
    out = sh_modserve_test_compose(t, 3, &added);
    CHECK(out && added == 3);
    if (out) {
        CHECK(strstr(out, "aiTypeList = {\n\t\t\tnum = 6;\n") != NULL);
        CHECK(strstr(out, "item[2] = {\n\t\t\t\taiType = \"524288\";") != NULL);
        CHECK(strstr(out, "item[3] = {\n\t\t\t\taiType = \"2097152\";") != NULL);
        CHECK(strstr(out, "item[5] = {\n\t\t\t\taiType = \"1048576\";\n\t\t\t\tentityDef = \"ai/demon/spider_mastermind_base\";") != NULL);
        CHECK(strstr(out, "globalAIMods = {\n\t\t\tnum = 1;") != NULL);
        CHECK(strstr(out, "color = ( 1, 1, 1, 1 );") != NULL && strstr(out, "editorVars {\n") != NULL);
        CHECK(strstr(out, "inherit = \"ai/base/conductor\";") != NULL);
        /* The result composes again with an input unchanged (a fixed point). */
        {
            int again = -1;
            char *twice;
            t[0] = out; t[1] = CONDUCTOR_GUARD;
            twice = sh_modserve_test_compose(t, 2, &again);
            CHECK(twice && again == 0 && !strcmp(twice, out));
            free(twice);
        }
        free(out);
    }
    /* Scalar items match by value, wherever they sit. */
    t[0] = WL_A; t[1] = WL_B;
    out = sh_modserve_test_compose(t, 2, &added);
    CHECK(out && added == 1 && strstr(out, "num = 4;") && strstr(out, "item[3] = \"single_spider_mastermind\";"));
    free(out);
    /* One entry with two meanings, a scalar that differs outside a list, a
     * member only one text has, and texts outside the grammar: no composition. */
    t[0] = CONDUCTOR_CYBER;
    t[1] = CONDUCTOR_HEAD "\t\t\tnum = 3;\r\n" CONDUCTOR_STOCK_ITEMS ITEM(2, "524288", "ai/demon/something_else") CONDUCTOR_TAIL;
    CHECK(sh_modserve_test_compose(t, 2, &added) == NULL);
    t[0] = "{\n\tinherit = \"a\";\n}\n"; t[1] = "{\n\tinherit = \"b\";\n}\n";
    CHECK(sh_modserve_test_compose(t, 2, &added) == NULL);
    t[0] = "{\n\tinherit = \"a\";\n}\n"; t[1] = "{\n\tinherit = \"a\";\n\tclass = \"x\";\n}\n";
    CHECK(sh_modserve_test_compose(t, 2, &added) == NULL);
    t[0] = AW_TEXT(""); t[1] = AW_TEXT("\tlayers {\n\t}\n");
    CHECK(sh_modserve_test_compose(t, 2, &added) == NULL);
    t[0] = "{ unterminated"; t[1] = WL_A;
    CHECK(sh_modserve_test_compose(t, 2, &added) == NULL);
    /* Bare statement grammar: two mods each append event rows and aliases to
     * the player body md6Def; the union keeps the stock clip and both additions. */
    t[0] = MD6_HEAD MD6_STOCK "\t\tanim \"md6/a/pickup.md6anim\" {\n\t\t\tevent \"ae_giveInventoryItem\" {\n\t\t\t\tframe 10\n\t\t\t\trow 1\n\t\t\t\tlocked 0\n\t\t\t\tinventoryItem \"weapon/mp/shotgun\"\n\t\t\t}\n\t\t}\n" MD6_TAIL("");
    t[1] = MD6_HEAD MD6_STOCK "\t\tanim \"md6/mods/b/control.md6anim\" {\n\t\t\tevent \"ae_releasePlayerFromSync\" {\n\t\t\t\tframe 0\n\t\t\t\trow 0\n\t\t\t\tlocked 0\n\t\t\t}\n\t\t}\n" MD6_TAIL("\t\talias {\n\t\t\tname \"mods/b/control\"\n\t\t\tanim \"md6/mods/b/control.md6anim\"\n\t\t}\n");
    out = sh_modserve_test_compose(t, 2, &added);
    CHECK(out && added == 2);
    if (out) {
        CHECK(strstr(out, "anim \"md6/stock/walk.md6anim\" {") != NULL);
        CHECK(strstr(out, "anim \"md6/a/pickup.md6anim\" {") != NULL);
        CHECK(strstr(out, "anim \"md6/mods/b/control.md6anim\" {") != NULL);
        CHECK(strstr(out, "inventoryItem \"weapon/mp/shotgun\"\n") != NULL);
        CHECK(strstr(out, "name \"mods/b/control\"\n") != NULL && strstr(out, "\"MD6_WEIGHTGROUP_ALL\"\n") != NULL);
        CHECK(strstr(out, "inherit \"player/tp_body\"\n") != NULL);
        CHECK(strstr(out, "frame 10\n") != NULL && strstr(out, " = ") == NULL);
        {
            int again = -1;
            char *twice;
            t[0] = out;
            twice = sh_modserve_test_compose(t, 2, &again);
            CHECK(twice && again == 0 && !strcmp(twice, out));
            free(twice);
        }
        free(out);
    }
    /* A winner whose aliases bag holds an entry composes with a text whose aliases bag is empty (the stock text),
     * as in the reverse order. */
    t[0] = MD6_HEAD MD6_STOCK MD6_TAIL("\t\talias {\n\t\t\tname \"mods/b/control\"\n\t\t\tanim \"md6/mods/b/control.md6anim\"\n\t\t}\n");
    t[1] = MD6_HEAD MD6_STOCK MD6_TAIL("");
    out = sh_modserve_test_compose(t, 2, &added);
    CHECK(out && added == 0 && strstr(out, "name \"mods/b/control\"\n") != NULL);
    free(out);
    /* Two new clips whose rows are identical (a door's kick and its reverse,
     * each hiding the HUD at frame 1) are two entries, matched by name, not one. */
    t[0] = MD6_HEAD MD6_STOCK MD6_TAIL("");
    t[1] = MD6_HEAD MD6_STOCK "\t\tanim \"md6/doors/kick_down_PLAYER.md6anim\" {\n\t\t\tevent \"ae_hideHudForContextPrompt\" {\n\t\t\t\tframe 1\n\t\t\t\trow 30\n\t\t\t\tlocked 0\n\t\t\t}\n\t\t}\n"
           "\t\tanim \"md6/doors/kick_down_reverse_PLAYER.md6anim\" {\n\t\t\tevent \"ae_hideHudForContextPrompt\" {\n\t\t\t\tframe 1\n\t\t\t\trow 30\n\t\t\t\tlocked 0\n\t\t\t}\n\t\t}\n" MD6_TAIL("");
    out = sh_modserve_test_compose(t, 2, &added);
    CHECK(out && added == 2);
    if (out) {
        CHECK(strstr(out, "anim \"md6/doors/kick_down_PLAYER.md6anim\" {") != NULL);
        CHECK(strstr(out, "anim \"md6/doors/kick_down_reverse_PLAYER.md6anim\" {") != NULL);
        {
            int again = -1;
            char *twice;
            t[0] = out;
            twice = sh_modserve_test_compose(t, 2, &again);
            CHECK(twice && again == 0 && !strcmp(twice, out));
            free(twice);
        }
        free(out);
    }
    /* The same clip with a different row set is two meanings; a scalar that
     * differs outside a bag refuses; a bag kind the winner lacks refuses. */
    t[0] = MD6_HEAD MD6_STOCK "\t\tanim \"md6/a/pickup.md6anim\" {\n\t\t\tevent \"ae_x\" {\n\t\t\t\tframe 1\n\t\t\t\trow 1\n\t\t\t}\n\t\t}\n" MD6_TAIL("");
    t[1] = MD6_HEAD MD6_STOCK "\t\tanim \"md6/a/pickup.md6anim\" {\n\t\t\tevent \"ae_x\" {\n\t\t\t\tframe 2\n\t\t\t\trow 1\n\t\t\t}\n\t\t}\n" MD6_TAIL("");
    CHECK(sh_modserve_test_compose(t, 2, &added) == NULL);
    t[0] = MD6_HEAD MD6_STOCK MD6_TAIL(""); t[1] = "{\n\tinit {\n\t\tinherit \"player/other\"\n\t}\n\tevents {\n" MD6_STOCK "\t}\n\taliases {\n\t}\n\tuserChannelWeightGroupOverride {\n\t\t\"MD6_WEIGHTGROUP_ALL\"\n\t}\n}\n";
    CHECK(sh_modserve_test_compose(t, 2, &added) == NULL);
    t[0] = AW_TEXT(""); t[1] = AW_TEXT("\tlayers {\n\t}\n");
    CHECK(sh_modserve_test_compose(t, 2, &added) == NULL);
    /* Two copies of the stock lift door md6Def that differ only in an event bag compose without adding a ';' anywhere:
     * the engine's md6Def parser refuses `"doors" = "";`. */
    t[0] = LIFT_HEAD LIFT_TAIL;
    t[1] = LIFT_HEAD "\t\tanim \"md6/mods/f1/kick.md6anim\" {\n\t\t\tevent \"ae_startFX\" {\n\t\t\t\tframe 3\n\t\t\t\trow 0\n\t\t\t\tlocked 0\n\t\t\t}\n\t\t}\n" LIFT_TAIL;
    out = sh_modserve_test_compose(t, 2, &added);
    CHECK(out && added == 1);
    if (out) {
        CHECK(strchr(out, ';') == NULL);
        CHECK(strstr(out, "\tDoor 1 {\n\t\t\t\"doors\" = \"\"\n\t\t}\n") != NULL);
        CHECK(strstr(out, "anim \"md6/mods/f1/kick.md6anim\" {") != NULL);
        CHECK(strstr(out, "fxCondition_t FX_CINEMATIC_2\n") != NULL);
        {
            int again = -1;
            char *twice;
            t[0] = out;
            twice = sh_modserve_test_compose(t, 2, &again);
            CHECK(twice && again == 0 && !strcmp(twice, out));
            free(twice);
        }
        free(out);
    }
    /* A provider that wrote the pair with a ';' (a converted package) is the
     * same text; an appended item takes the convention of the block it joins. */
    t[0] = "{\n\tmeshKits {\n\t\tDoor 1 {\n\t\t\t\"doors\" = \"\"\n\t\t}\n\t}\n}\n";
    t[1] = "{\n\tmeshKits {\n\t\tDoor 1 {\n\t\t\t\"doors\" = \"\";\n\t\t}\n\t}\n}\n";
    out = sh_modserve_test_compose(t, 2, &added);
    CHECK(out && added == 0 && !strcmp(out, t[0]));
    free(out);
    t[0] = "{\n\tmeshKits {\n\t\tDoor 1 {\n\t\t\t\"doors\" = \"\"\n\t\t}\n\t\tGear 0 {\n\t\t}\n\t}\n}\n";
    t[1] = "{\n\tmeshKits {\n\t\tDoor 1 {\n\t\t\t\"doors\" = \"\";\n\t\t}\n\t\tGear 0 {\n\t\t}\n\t\tGear 1 {\n\t\t\t\"visor\" = \"\";\n\t\t}\n\t}\n}\n";
    out = sh_modserve_test_compose(t, 2, &added);
    CHECK(out && added == 1 && strchr(out, ';') == NULL && strstr(out, "\"visor\" = \"\"\n") != NULL);
    free(out);
    /* The assignment grammar keeps its ';', and an item appended from a text
     * written without terminators takes the list's. */
    t[0] = WL_A;
    t[1] = "{\n\tedit = {\n\t\tvalidEncounters = {\n\t\t\tnum = 1\n\t\t\titem[0] = \"single_spider_mastermind\"\n\t\t}\n\t}\n}\n";
    out = sh_modserve_test_compose(t, 2, &added);
    CHECK(out && added == 1 && strstr(out, "num = 4;") && strstr(out, "item[3] = \"single_spider_mastermind\";\n"));
    free(out);
}

static void test_conflicts(void)
{
    char top[MAX_PATH], root[MAX_PATH], text[4096], aw_hash[65];
    char *slash;
    sh_modserve_conflict c;
    sh_modserve_hit hit;
    sh_modserve_plan p;
    sh_modserve_gates r;
    const char *hashes[1];
    int unknown = 0, ready;
    test_compose_unit();
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\conflicts\\mods", top);
    mkdirs(root);
    {
        /* A reduced real tree: one authored boss mod at the root and the build a map pinned as a composition, with the
         * same animWeb bytes, another boss pack carrying it with one line different, and two more bosses, all appending
         * to the conductor and the whitelist. */
        static const fx_file cy[] = {
            { CYB_AW, AW_TEXT("\tcustomFlags AW_CF_IDLE_CYCLE\n"), -1, "animWeb", "zion/boss/cyberdem_ai", NULL, 'a' },
            { CONDUCTOR, CONDUCTOR_CYBER, -1, "entityDef", "ai/conductor/coop/snapmap_default", NULL, 'c' },
            { WHITELIST, WL_A, -1, "snapPropertyInspector_WhiteListEncounterDecl", "single_encounters_white_list_inspector", NULL, 'w' },
        };
        static const fx_file dl[] = {
            { CYB_AW, AW_TEXT(""), -1, "animWeb", "zion/boss/cyberdem_ai", NULL, 'b' },
            { CONDUCTOR, CONDUCTOR_CYBER, -1, "entityDef", "ai/conductor/coop/snapmap_default", NULL, 'c' },
        };
        static const fx_file gd[] = {
            { CONDUCTOR, CONDUCTOR_GUARD, -1, "entityDef", "ai/conductor/coop/snapmap_default", NULL, 'd' },
        };
        static const fx_file sp[] = {
            { CONDUCTOR, CONDUCTOR_SPIDER, -1, "entityDef", "ai/conductor/coop/snapmap_default", NULL, 'e' },
            { WHITELIST, WL_B, -1, "snapPropertyInspector_WhiteListEncounterDecl", "single_encounters_white_list_inspector", NULL, 'f' },
        };
        make_bundle(root, "local cyber", "localcyb", '1',
                    "\"" CYB_AW "\", \"" CONDUCTOR "\", \"" WHITELIST "\"", cy, 3, "{\"validated\": true, \"installedAt\": 10}");
        /* (two files: the whitelist's native path under a composition's folder overflows MAX_PATH here) */
        make_bundle(mt_cache_dir(root), "content\\served\\2222222222222222222222222222222222222222222222222222222222222222", "localcyb", '2',
                    "\"" CYB_AW "\", \"" CONDUCTOR "\"", cy, 2, "{\"validated\": true, \"installedAt\": 11}");
        make_bundle(root, "cyberdem", "cyberdem", '3',
                    "\"" CYB_AW "\", \"" CONDUCTOR "\"", dl, 2, "{\"validated\": true, \"installedAt\": 99}");
        make_bundle(root, "local hell", "localhel", '4', "\"" CONDUCTOR "\"", gd, 1,
                    "{\"validated\": true, \"installedAt\": 12}");
        make_bundle(root, "localspi folder", "localspi", '5',
                    "\"" CONDUCTOR "\", \"" WHITELIST "\"", sp, 2, "{\"validated\": true, \"installedAt\": 13}");
    }
    {
        /* Needs decide: the later-installed copy names an md6Def nothing installed provides. */
        static const fx_file n1[] = {
            { NEEDY, "{ pain a }", -1, "aiPainGraph", "cyberdem_ai", "[{\"type\":\"md6Def\",\"name\":\"zion/nowhere.md6\"}]", '1' },
        };
        static const fx_file n2[] = {
            { NEEDY, "{ pain b }", -1, "aiPainGraph", "cyberdem_ai", "[{\"type\":\"md6Def\",\"name\":\"zion/here.md6\"}]", '2' },
            { "generated/decls/md6def/zion/here.md6.decl", "{ md6 }", -1, "md6Def", "zion/here.md6", NULL, '3' },
        };
        make_bundle(root, "needslat", "needslat", '6', "\"" NEEDY "\"", n1, 1,
                    "{\"validated\": true, \"installedAt\": 500}");
        make_bundle(root, "needsok0", "needsok0", '7', "\"" NEEDY "\", \"generated/decls/md6def/zion/here.md6.decl\"",
                    n2, 2, "{\"validated\": true, \"installedAt\": 400}");
    }
    {
        /* animWebs naming models: missing, and provided by the bundle (a
         * model the engine knows serves as well). */
        static const fx_file aw[] = {
            { "generated/decls/animweb/mods/awpack00/med_station.decl",
              "{\n\tprops {\n\t\tmodelInfos {\n\t\t\t\"zion/objects/props_set/kiosks/wallhealthstation.md6\" \"\"\t// modelIndex 0\n\t\t}\n\t}\n}\n",
              -1, "animWeb", "mods/awpack00/med_station", NULL, '1' },
            { "generated/decls/animweb/mods/awpack00/good.decl",
              "{\n\tprops {\n\t\tmodelInfos {\n\t\t\t\"mods/awpack00/door.md6\" \"\"\n\t\t\t\"zion/stock/known.md6\" \"\"\n\t\t}\n\t}\n}\n",
              -1, "animWeb", "mods/awpack00/good", NULL, '2' },
            { "generated/decls/md6def/mods/awpack00/door.md6.decl", "{ md6 }", -1, "md6Def", "mods/awpack00/door.md6", NULL, '3' },
        };
        g_bundle_extra = "\"requirements\": {\"cvars\": {\"g_useResourceBlackList\": \"0\"}},\n  ";
        make_bundle(root, "awpack00 folder", "awpack00", '8', NULL, aw, 3, NULL);
        hash64('8', aw_hash);
    }
    g_bundle_extra = NULL;

    log_clear();
    CHECK(sh_modserve_index_build(root) == 8);    g_bundle_extra = NULL;

    log_clear();
    CHECK(sh_modserve_index_build(root) == 8);
    /* The animWeb the boss bundles carry: one copy serves, never none. */
    CHECK(log_has("conflict: shadow '" CYB_AW "' is provided by localcyb, cyberdem, "
                  "localcyb; serving localcyb (most providers carry these bytes)"));
    CHECK(sh_modserve_lookup(CYB_AW, &hit) && !strcmp(hit.bundle_id, "localcyb"));
    CHECK(open_text(CYB_AW, text, sizeof text) == 1 && strstr(text, "AW_CF_IDLE_CYCLE"));
    CHECK(sh_modserve_probe_claims(CYB_AW));
    /* The conductor: every boss's aiTypeList entry is served. */
    /* (index order: by folder, the composition's .content first) */
    CHECK(log_has("conflict: shadow '" CONDUCTOR "' is provided by localcyb, cyberdem, "
                  "localcyb, localhel, localspi; serving "));
    CHECK(log_has("'s text with the others' list entries (3 added)"));
    CHECK(sh_modserve_conflict_info(CONDUCTOR, &c) && c.composed && c.count == 5 && strstr(c.reason, "composed: 3 list entries"));
    CHECK(open_text(CONDUCTOR, text, sizeof text) == 1 && strstr(text, "num = 6;") && strstr(text, "\"524288\"") &&
          strstr(text, "\"2097152\"") && strstr(text, "\"4194304\"") && strstr(text, "\"1048576\""));
    CHECK(sh_modserve_lookup(CONDUCTOR, &hit) && hit.size == strlen(text));
    CHECK(open_text(WHITELIST, text, sizeof text) == 1 && strstr(text, "single_cyberdemon") && strstr(text, "single_spider_mastermind"));
    {
        sh_modserve_stats st;
        sh_modserve_get_stats(&st);
        CHECK(st.conflicts == 4 && st.conflicts_composed == 2);
    }
    /* Needs before recency. */
    CHECK(log_has("conflict: shadow '" NEEDY "' is provided by needslat, needsok0; serving needsok0 "
                  "(its needs resolve against the installed mods where the others' do not)"));
    CHECK(open_text(NEEDY, text, sizeof text) == 1 && !strcmp(text, "{ pain b }"));
    CHECK(!log_has("serving neither"));

    /* Registration: an animWeb whose models block names a model nothing
     * provides is withdrawn and never registered. */
    hashes[0] = aw_hash;
    CHECK(sh_modserve_plan_bundles(hashes, 1, &p, &unknown) == 3 && unknown == 0);
    log_clear();
    g_calls[0] = 0;
    ready = sh_modserve_plan_run(&p, &g_cf, "map");
    CHECK(ready == 2);
    CHECK(log_has("map: animWeb 'mods/awpack00/med_station' (awpack00) NOT READY: it names model "
                  "'zion/objects/props_set/kiosks/wallhealthstation.md6', which neither a bundle nor the game provides"));
    CHECK(log_has("map: animWeb 'mods/awpack00/good' (awpack00) READY"));
    CHECK(!sh_modserve_lookup("generated/decls/animweb/mods/awpack00/med_station.decl", NULL));
    CHECK(!sh_modserve_probe_claims("generated/decls/animweb/mods/awpack00/med_station.decl"));
    CHECK(sh_modserve_lookup("generated/decls/animweb/mods/awpack00/good.decl", NULL));
    sh_modserve_plan_free(&p);
    /* A rescan (an install, a conversion) keeps them withdrawn. */
    CHECK(sh_modserve_index_rescan() == 8);
    CHECK(!sh_modserve_lookup("generated/decls/animweb/mods/awpack00/med_station.decl", NULL));
    CHECK(sh_modserve_lookup("generated/decls/animweb/mods/awpack00/good.decl", NULL));
    CHECK(sh_modserve_lookup(CONDUCTOR, &hit) && hit.size > 0);

    /* The Play-time re-check: live gates log once and set nothing; a gate set
     * back to 1 is disarmed again. */
    gates_reset(1, 0, SH_MODSERVE_GATE_SET);
    log_clear();
    CHECK(sh_modserve_requirements_check(&g_gates, "play", &r) == 1 && g_gate_sets == 0);
    CHECK(log_has("MODS: play: requirements live: g_useResourceBlackList=0 (unchanged since the last pass)"));
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    log_clear();
    CHECK(sh_modserve_requirements_check(&g_gates, "play", &r) == 1 && g_gate_val[1] == 0 && r.changed == 1);
    CHECK(log_has("MODS: play: requirements applied: g_useResourceBlackList=0") && !log_has("requirements live"));
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
}

/* ------------------------------------------------------------------ editor row references */

static char g_refs[2048];
static void collect_ref(void *c, const char *type, const char *name, const char *row)
{
    size_t at = strlen(g_refs);
    (void)c;
    _snprintf_s(g_refs + at, sizeof g_refs - at, _TRUNCATE, "%s:%s<%s;", type, name, row);
}

static void test_editor_refs(void)
{
    char top[MAX_PATH], root[MAX_PATH];
    char *slash;
    sh_modserve_plan p;
    static const fx_file row[] = {
        { "generated/decls/snapeditorentitydef/mods/localcyb/cyberdem_enc.decl",
          "{\n\tinherit = \"demons/demon_base\";\n\tedit = {\n"
          "\t\tpreviewImage = \"textures/guis/snapmaps/entity_icons/demons/cyberdem_enc\";\n"
          "\t\tentityDef = \"snapmaps/placeablesnapaiencounter/cyberdem\";\n"
          "\t\trenderInfo = {\n\t\t\trenderModelName = \"zion/characters/monsters/cyberdem/base/cyberdem_snapeditor.md6\";\n\t\t}\n"
          "\t\teventInfo = {\n\t\t\tanimWebDecl = \"mods/localcyb/cyberdem_snapeditor\";\n\t\t}\n\t}\n}\n",
          -1, "snapEditorEntityDef", "mods/localcyb/cyberdem_enc", NULL, '1' },
        { "generated/decls/snapeditorentitydef/mods/localcyb/crate.decl",
          "{\n\tedit = {\n\t\trenderInfo = {\n\t\t\trenderModelName = \"models/mapobjects/crate.lwo\";\n\t\t}\n\t}\n}\n",
          -1, "snapEditorEntityDef", "mods/localcyb/crate", NULL, '2' },
        { "generated/decls/animweb/mods/localcyb/cyberdem_snapeditor.decl", "{ web }", -1, "animWeb",
          "mods/localcyb/cyberdem_snapeditor", NULL, '3' },
    };
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\edrefs\\mods", top);
    mkdirs(root);
    make_bundle(root, "local cyber", "localcyb", '9', NULL, row, 3, NULL);
    CHECK(sh_modserve_index_build(root) == 1);
    CHECK(sh_modserve_plan_editor(&p) == 2);
    /* Rows that did not get ready point at nothing yet. */
    g_refs[0] = 0;
    CHECK(sh_modserve_editor_refs(&p, collect_ref, NULL) == 0 && !g_refs[0]);
    g_already = NULL;
    CHECK(sh_modserve_plan_run(&p, &g_fake, "editor") == 2);
    g_refs[0] = 0;
    CHECK(sh_modserve_editor_refs(&p, collect_ref, NULL) == 3);
    /* The editor animWeb, the md6 render model and the preview material; the
     * entityDef (re-resolved by name) and a non-md6 model are not decls a row
     * holds this way. */
    CHECK(strstr(g_refs, "animWeb:mods/localcyb/cyberdem_snapeditor<mods/localcyb/cyberdem_enc;") != NULL);
    CHECK(strstr(g_refs, "md6Def:zion/characters/monsters/cyberdem/base/cyberdem_snapeditor.md6<mods/localcyb/cyberdem_enc;") != NULL);
    CHECK(strstr(g_refs, "material:textures/guis/snapmaps/entity_icons/demons/cyberdem_enc<mods/localcyb/cyberdem_enc;") != NULL);
    CHECK(!strstr(g_refs, "crate") && !strstr(g_refs, "entityDef"));
    CHECK(sh_modserve_editor_refs(NULL, collect_ref, NULL) == 0 && sh_modserve_editor_refs(&p, NULL, NULL) == 0);
    sh_modserve_plan_free(&p);
}

/* ------------------------------------------------------------------ resource watermark */

/* The engine's list-of-lists, as the purge driver walks it: a list holds its
 * class name at +0x10, the next list at +0x18, entries at +0x20, count at
 * +0x28; a resource holds its level at +0x28. */
typedef struct fake_res { unsigned char pad[0x28]; unsigned level; unsigned state; } fake_res;
typedef struct fake_list {
    unsigned char pad[0x10];
    const char *name;
    struct fake_list *next;
    fake_res **entries;
    int count, cap;
} fake_list;

static void test_watermark(void)
{
    static fake_res r[8];
    static fake_res *anims[8], *models[8];
    static fake_list la, lm, bad;
    fake_list *head = &la;
    sh_modserve_watermark w;
    sh_modserve_raised out;
    int i;
    CHECK(offsetof(fake_list, name) == 0x10 && offsetof(fake_list, next) == 0x18 &&
          offsetof(fake_list, entries) == 0x20 && offsetof(fake_list, count) == 0x28 && offsetof(fake_res, level) == 0x28);
    for (i = 0; i < 8; ++i) r[i].level = 4;
    la.name = "anim"; la.next = &lm; la.entries = anims;
    lm.name = "md6Def"; lm.next = NULL; lm.entries = models;
    /* Before the pass: one stock anim (4) and one map-scoped md6Def (1). */
    anims[0] = &r[0]; la.count = 1;
    r[1].level = 1; models[0] = &r[1]; lm.count = 1;
    CHECK(sh_modserve_watermark_take(&head, &w) == 1 && w.ok && w.n == 2);
    /* The pass creates three anims and an md6Def at level 1, and one at 2. */
    r[2].level = 1; r[3].level = 1; r[4].level = 1; r[5].level = 2; r[6].level = 1;
    anims[1] = &r[2]; anims[2] = &r[3]; anims[3] = &r[4]; anims[4] = &r[5]; la.count = 5;
    models[1] = &r[6]; lm.count = 2;
    CHECK(sh_modserve_watermark_raise(&head, &w, &out) == 1);
    CHECK(out.raised == 4 && out.created == 5 && out.lists == 2);
    CHECK(!strcmp(out.summary, "anim 3, md6Def 1"));
    CHECK(r[2].level == 4 && r[3].level == 4 && r[4].level == 4 && r[6].level == 4);
    /* What existed before the pass keeps its level; another level is left. */
    CHECK(r[1].level == 1 && r[5].level == 2 && r[0].level == 4);
    /* A second raise finds nothing new at level 1. */
    CHECK(sh_modserve_watermark_raise(&head, &w, &out) == 1 && out.raised == 0 && out.created == 5);
    sh_modserve_watermark_free(&w);
    CHECK(w.res == NULL && w.n == 0 && !w.ok);
    /* A list that does not read as one stops the walk: no watermark, nothing raised. */
    bad.name = "bad"; bad.next = NULL; bad.entries = NULL; bad.count = 3;
    lm.next = &bad;
    CHECK(sh_modserve_watermark_take(&head, &w) == 0 && !w.ok);
    CHECK(sh_modserve_watermark_raise(&head, &w, &out) == 0 && out.raised == 0);
    sh_modserve_watermark_free(&w);
    CHECK(sh_modserve_watermark_take(NULL, &w) == 0);
    sh_modserve_watermark_free(&w);
    lm.next = NULL;
    /* Membership: what existed when the watermark was taken. */
    CHECK(sh_modserve_watermark_take(&head, &w) == 1);
    CHECK(sh_modserve_watermark_has(&w, &r[6]) && sh_modserve_watermark_has(&w, &r[0]) && !sh_modserve_watermark_has(&w, &r[7]));
    anims[5] = &r[7]; la.count = 6;
    CHECK(!sh_modserve_watermark_has(&w, &r[7]) && !sh_modserve_watermark_has(NULL, &r[0]));
    /* The engine can swap-remove or move a resource while a pass is open. Only a genuinely new pointer is kept. */
    anims[0] = &r[1];
    anims[1] = NULL;
    models[0] = &r[0];
    r[0].level = r[1].level = r[7].level = 1;
    la.next = NULL; lm.next = &la; head = &lm;
    CHECK(sh_modserve_watermark_raise(&head, &w, &out) && out.created == 1 && out.raised == 1);
    CHECK(r[0].level == 1 && r[1].level == 1 && r[7].level == 4);
    lm.next = NULL; la.next = &lm;
    sh_modserve_watermark_free(&w);
    CHECK(!sh_modserve_watermark_has(&w, &r[0]));
    la.count = 5;
}

/* ------------------------------------------------------------------ what kept decls hold */

/* The engine's lists with their type at +0x08 (the class at +0x10); a
 * resource holds its name at +0x08 and its level at +0x28. */
typedef struct kh_res { unsigned char pad[8]; const char *name; struct kh_list *list; unsigned char pad2[0x10]; unsigned level; unsigned state; } kh_res;
typedef struct kh_list {
    unsigned char pad[8];
    const char *type, *cls;
    struct kh_list *next;
    kh_res **entries;
    int count, cap;
} kh_list;

#define KH_WEB   "generated/decls/animweb/mods/khmod000/s/web.decl"
#define KH_LOOSE "generated/decls/animweb/mods/khmod000/s/loose.decl"
#define KH_MD6   "generated/decls/md6def/mods/khmod000/s/body.md6.decl"
#define KH_MESH  "generated/basemodel/md6/mods/khmod000/body.bmd6model"

/* A pickup's web kept at level 4 by a pass after the map's own load parsed it at level 1: the clip that parse
 * created predates the pass's watermark, so everything a level-4 decl names is raised by name, through the index
 * files that provide its needs, once it exists. */
static void test_kept_holds(void)
{
    static const fx_file files[] = {
        { KH_WEB, "animWeb web {}", -1, "animWeb", "mods/khmod000/s/web",
          "[{\"type\":\"anim\",\"name\":\"md6/stock/pickups-melee/chainsaw_pre_idle.md6anim\"},"
          "{\"type\":\"md6Def\",\"name\":\"mods/khmod000/s/body.md6\"}]", '1' },
        { KH_MD6, "md6Def body {}", -1, "md6Def", "mods/khmod000/s/body.md6",
          "[{\"type\":\"baseModel\",\"name\":\"md6/mods/khmod000/body.md6mesh\"},"
          "{\"type\":\"skeleton\",\"name\":\"md6/stock/body.md6skl\"},"
          "{\"type\":\"anim\",\"name\":\"md6/stock/body_idle.md6anim\"},"
          "{\"type\":\"anim\",\"name\":\"md6/stock/body.md6skl/_default.md6anim\"},"
          "{\"type\":\"md6Def\",\"name\":\"mods/khmod000/s/body.md6\"}]", '2' },
        { KH_MESH, "MESH", -1, "baseModel", "md6/mods/khmod000/body.md6mesh", NULL, '3' },
        { KH_LOOSE, "animWeb loose {}", -1, "animWeb", "mods/khmod000/s/loose",
          "[{\"type\":\"anim\",\"name\":\"md6/stock/loose.md6anim\"}]", '4' },
    };
    static kh_res web, loose, body, mesh, skel, idle, bind, clip, other, loose_clip, wrong_type, clip2;
    static kh_res *webs[4], *md6s[4], *meshes[4], *skels[4], *anims[8], *images[4];
    static kh_list lw, ld, lm, ls, la, li;
    kh_list *head = &lw;
    char top[MAX_PATH], root[MAX_PATH], *slash;
    sh_modserve_holds h;
    printf("-- kept decls: what a level-4 decl holds is kept with it, by name\n");
    CHECK(offsetof(kh_list, type) == 0x08 && offsetof(kh_list, cls) == 0x10 && offsetof(kh_list, next) == 0x18 &&
          offsetof(kh_list, entries) == 0x20 && offsetof(kh_list, count) == 0x28 &&
          offsetof(kh_res, name) == 0x08 && offsetof(kh_res, level) == 0x28);
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\holds\\mods", top);
    mkdirs(root);
    make_bundle(root, "khmod000", "khmod000", '5', NULL, files, 4, NULL);
    CHECK(sh_modserve_index_build(root) == 1);

    lw.type = "animWeb"; lw.cls = "idDeclAnimWeb"; lw.next = &ld; lw.entries = webs;
    ld.type = "md6Def"; ld.cls = "idDeclMD6"; ld.next = &lm; ld.entries = md6s;
    lm.type = "baseModel"; lm.cls = "idMD6Model"; lm.next = &ls; lm.entries = meshes;
    ls.type = "skeleton"; ls.cls = "idMD6Skel"; ls.next = &la; ls.entries = skels;
    la.type = "ANIM"; la.cls = "idMD6Anim"; la.next = &li; la.entries = anims;
    li.type = "image"; li.cls = "idImage"; li.next = NULL; li.entries = images;
    /* After the map pass: the web and the md6Def kept (4), what the engine's
     * own load created for them at 1, a web no pass kept and its clip at 1. */
    web.name = "mods/khmod000/s/web"; web.level = 4;
    loose.name = "mods/khmod000/s/loose"; loose.level = 1;
    webs[0] = &web; webs[1] = &loose; lw.count = 2;
    body.name = "mods/khmod000/s/body.md6"; body.level = 4; md6s[0] = &body; ld.count = 1;
    mesh.name = "md6/mods/khmod000/body.md6mesh"; mesh.level = 1; meshes[0] = &mesh; lm.count = 1;
    skel.name = "md6/stock/body.md6skl"; skel.level = 1; skels[0] = &skel; ls.count = 1;
    idle.name = "md6/stock/body_idle.md6anim"; idle.level = 1;
    other.name = "md6/stock/other.md6anim"; other.level = 1;
    loose_clip.name = "md6/stock/loose.md6anim"; loose_clip.level = 1;
    /* The model's default clip, which the builder records beside the mesh and the skeleton the cooked mesh names. */
    bind.name = "md6/stock/body.md6skl/_default.md6anim"; bind.level = 1;
    anims[0] = &idle; anims[1] = &other; anims[2] = &loose_clip; anims[3] = &bind; la.count = 4;
    /* A resource of another type under a held name is not the one held. */
    wrong_type.name = "md6/stock/pickups-melee/chainsaw_pre_idle.md6anim"; wrong_type.level = 1;
    images[0] = &wrong_type; li.count = 1;

    /* The md6Def's mesh, skeleton and clip are raised; the web's clip does
     * not exist yet; what nothing kept names stays map-scoped. */
    CHECK(sh_modserve_holds_raise(&head, &h) == 1);
    CHECK(h.roots == 2 && h.names == 6 && h.raised == 4 && h.lists == 6 && !h.reused);
    CHECK(mesh.level == 4 && skel.level == 4 && idle.level == 4 && bind.level == 4);
    CHECK(other.level == 1 && loose_clip.level == 1 && loose.level == 1 && wrong_type.level == 1);
    CHECK(strstr(h.first, "md6/mods/khmod000/body.md6mesh") && strstr(h.first, "md6/stock/body.md6skl") &&
          strstr(h.first, "md6/stock/body_idle.md6anim") && strstr(h.first, "md6/stock/body.md6skl/_default.md6anim"));

    /* The web's clip, created after the keep (the editor's spawn, say), at 1,
     * spelled as the engine folds it: the next run raises it. */
    clip.name = "MD6\\Stock/pickups_melee/chainsaw_pre_idle.md6anim"; clip.level = 1;
    anims[4] = &clip; la.count = 5;
    CHECK(sh_modserve_holds_raise(&head, &h) == 1 && h.reused && h.raised == 1 && clip.level == 4 &&
          !strcmp(h.first, clip.name));
    CHECK(wrong_type.level == 1 && other.level == 1);
    /* Nothing more to raise: a second run changes nothing. */
    CHECK(sh_modserve_holds_raise(&head, &h) == 1 && h.raised == 0 && h.first[0] == 0);

    /* Released: a web no longer held at level 4 keeps nothing; a clip of its
     * name created after that stays map-scoped. */
    web.level = 1;
    clip2.name = "md6/stock/pickups-melee/chainsaw_pre_idle.md6anim"; clip2.level = 1;
    anims[5] = &clip2; la.count = 6;
    CHECK(sh_modserve_holds_raise(&head, &h) == 1 && !h.reused && h.roots == 1 && h.raised == 0 && clip2.level == 1);
    /* A different root in the same slot, with the same number of held
     * decls, must select its own needs even if the resource was reused. */
    body.level = 1;
    web.level = 4;
    web.name = loose.name;
    CHECK(sh_modserve_holds_raise(&head, &h) == 1 && !h.reused && h.roots == 1 && h.names == 1 &&
          h.raised == 1 && loose_clip.level == 4 && clip2.level == 1);
    web.name = "mods/khmod000/s/web";
    /* An unreadable list: the walk fails and nothing is raised. */
    li.entries = NULL; li.count = 2;
    web.level = 4;
    CHECK(sh_modserve_holds_raise(&head, &h) == 0 && clip2.level == 1);
    li.entries = images; li.count = 1;
    CHECK(sh_modserve_holds_raise(NULL, &h) == 0);
    {
        /* A bundle snapModule held in a private module palette at level 4 keeps its module.environment idDeclEnv. */
        static const fx_file mod_files[] = {
            { "maps/modules/mods/khmod000/room.decl", "{\n\tedit = { module = { environment = \"mods/khmod000/room_env\"; } }\n}\n",
              -1, "snapModule", "maps/modules/mods/khmod000/room.decl",
              "[{\"type\":\"env\",\"name\":\"mods/khmod000/room_env\"}]", '6' },
            { "generated/decls/env/mods/khmod000/room_env.decl", "{\n\trenderParms { fogScale 1.0 }\n}\n",
              -1, "env", "mods/khmod000/room_env", NULL, '7' },
        };
        static kh_res mod_decl, mod_env;
        static kh_res *mods[2], *envs[2];
        static kh_list lmod, lenv;
        kh_list *mhead = &lmod;
        char mroot[MAX_PATH];
        _snprintf_s(mroot, sizeof mroot, _TRUNCATE, "%s\\holds_mod\\mods", top);
        mkdirs(mroot);
        make_bundle(mroot, "khmod000", "khmod000", '8', NULL, mod_files, 2, NULL);
        CHECK(sh_modserve_index_build(mroot) == 1);
        lmod.type = "snapModule"; lmod.cls = "idDeclSnapModule"; lmod.next = &lenv; lmod.entries = mods; lmod.count = 1;
        lenv.type = "env"; lenv.cls = "idDeclEnv"; lenv.next = NULL; lenv.entries = envs; lenv.count = 1;
        mod_decl.name = "maps/modules/mods/khmod000/room.decl"; mod_decl.level = 4; mods[0] = &mod_decl;
        mod_env.name = "mods/khmod000/room_env"; mod_env.level = 1; envs[0] = &mod_env;
        CHECK(sh_modserve_holds_raise(&mhead, &h) == 1 && h.roots == 1 && h.raised == 1 && mod_env.level == 4);
    }
}

/* ------------------------------------------------------------------ models kept decls hold */

#define HM_ENT   "generated/decls/entitydef/mods/hmmod000/snapmaps/props/rock.decl"
#define HM_LOOSE "generated/decls/entitydef/mods/hmmod000/snapmaps/props/loose.decl"
#define HM_ROCK  "cooked/model/mods/hmmod000/models/rock.bmodel"
#define HM_SPIRE "cooked/model/mods/hmmod000/models/spire.bmodel"
#define HM_PEB   "cooked/model/mods/hmmod000/models/pebble.bmodel"

typedef struct hm_seen {
    char order[1024];
    int n;
    void *res[8];
    CRITICAL_SECTION *lock;
    const void *nested;
} hm_seen;
static int hm_visit(void *context, const char *name, void *resource)
{
    hm_seen *c = (hm_seen *)context;
    size_t at = strlen(c->order);
    if (c->lock) CHECK(c->lock->RecursionCount == 0);
    if (c->nested) {
        sh_modserve_holds h;
        CHECK(sh_modserve_holds_raise(c->nested, &h) && !h.reused && h.roots == 1 && h.names == 3);
    }
    _snprintf_s(c->order + at, sizeof c->order - at, _TRUNCATE, "%s%s;", name, resource ? "" : "(new)");
    if (c->n < 8) c->res[c->n] = resource;
    c->n++;
    return 1;
}

/* A kept entityDef's models are loaded while their files serve: one not held yet, a default box, or one a map heap
 * holds; never one held whole, a stock model, one whose file this scope does not serve, or one only an unkept
 * decl needs. */
static void test_held_models(void)
{
    static const fx_file files[] = {
        { HM_ENT, "entityDef rock {}", -1, "entityDef", "mods/hmmod000/snapmaps/props/rock",
          "[{\"type\":\"model\",\"name\":\"mods/hmmod000/models/rock.lwo\"},"
          "{\"type\":\"model\",\"name\":\"mods/hmmod000/models/spire.lwo\"},"
          "{\"type\":\"model\",\"name\":\"models/mapobjects/hell_terrain/stock_rock.lwo\"}]", '1' },
        { HM_LOOSE, "entityDef loose {}", -1, "entityDef", "mods/hmmod000/snapmaps/props/loose",
          "[{\"type\":\"model\",\"name\":\"mods/hmmod000/models/pebble.lwo\"}]", '2' },
        { HM_ROCK, "ROCK", -1, "model", "cooked/model/mods/hmmod000/models/rock.bmodel", NULL, '3' },
        { HM_SPIRE, "SPIRE", -1, "model", "cooked/model/mods/hmmod000/models/spire.bmodel", NULL, '4' },
        { HM_PEB, "PEBBLE", -1, "model", "cooked/model/mods/hmmod000/models/pebble.bmodel", NULL, '6' },
    };
    static kh_res rock, loose, spire, stock, pebble;
    static kh_res *ents[4], *models[8];
    static kh_list le, lm;
    kh_list *head = &le;
    char top[MAX_PATH], root[MAX_PATH], *slash;
    sh_modserve_holds h;
    hm_seen seen;
    int kept = 0, depth, named;
    CRITICAL_SECTION cs, *lock = &cs;
    printf("-- held models: the models a kept decl needs are loaded for the session while their files serve\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\heldmodels\\mods", top);
    mkdirs(root);
    make_bundle(root, "hmmod000", "hmmod000", '5', NULL, files, 5, NULL);
    CHECK(sh_modserve_index_build(root) == 1);
    sh_modserve_attrib_reset();

    le.type = "entityDef"; le.cls = "idDeclEntityDef"; le.next = &lm; le.entries = ents;
    lm.type = "model"; lm.cls = "idStaticModel"; lm.next = NULL; lm.entries = models;
    rock.name = "mods/hmmod000/snapmaps/props/rock"; rock.level = 4;
    loose.name = "mods/hmmod000/snapmaps/props/loose"; loose.level = 1;
    ents[0] = &rock; ents[1] = &loose; le.count = 2;
    stock.name = "models/mapobjects/hell_terrain/stock_rock.lwo"; stock.level = 1; stock.state = 0x64;
    models[0] = &stock; lm.count = 1;

    /* The editor rows registered the decl; nothing has loaded its models:
     * both of its own are loaded, the stock one and the unkept decl's are not. */
    memset(&seen, 0, sizeof seen);
    CHECK(sh_modserve_maintain_models(&head, hm_visit, &seen, &h, &named) == 2 && !named);
    CHECK(!strcmp(seen.order, "mods/hmmod000/models/rock.lwo(new);mods/hmmod000/models/spire.lwo(new);"));
    CHECK(h.roots == 1 && !h.reused);
    InitializeCriticalSection(&cs);
    sh_modserve_set_resource_lock(&lock);

    /* Loaded whole and held: nothing more to do, a second run calls nothing. */
    spire.name = "Mods/HMMOD000/models/spire.lwo"; spire.level = 4; spire.state = 0x60;
    rock.state = 0;
    {
        static kh_res rock_model;
        rock_model.name = "mods/hmmod000/models/rock.lwo"; rock_model.level = 4; rock_model.state = 0x70;
        models[1] = &rock_model; models[2] = &spire; lm.count = 3;
        memset(&seen, 0, sizeof seen);
        CHECK(sh_modserve_maintain_models(&head, hm_visit, &seen, &h, &named) == 0 && named && !seen.order[0]);
        CHECK(h.reused && h.raised == 1 && stock.level == 4 && !cs.RecursionCount);

        /* Same list and count, but a fresh late lookup and then a missing
         * model in a reused slot. Check current levels and names every time. */
        pebble.name = stock.name; pebble.level = 1;
        models[0] = &pebble;
        CHECK(sh_modserve_maintain_models(&head, hm_visit, &seen, &h, &named) == 0 && named && h.reused &&
              h.raised == 1 && pebble.level == 4 && !cs.RecursionCount);
        models[0] = &stock;
        models[2] = &pebble;
        seen.lock = &cs;
        seen.nested = &head;
        CHECK(sh_modserve_maintain_models(&head, hm_visit, &seen, &h, &named) == 1 && !named && h.reused &&
              !seen.res[0] && !strcmp(seen.order, "mods/hmmod000/models/spire.lwo(new);"));
        models[2] = &spire;

        /* The engine's default box (bit 2), at level 1: loaded again in place. */
        rock_model.level = 1; rock_model.state = 0x64;
        memset(&seen, 0, sizeof seen);
        seen.lock = &cs;
        CHECK(sh_modserve_maintain_models(&head, hm_visit, &seen, &h, &named) == 1 && !named && h.reused &&
              seen.res[0] == &rock_model &&
              !strcmp(seen.order, "mods/hmmod000/models/rock.lwo;"));
        /* A failed load (bit 0) the same way, even at level 4. */
        rock_model.level = 4; rock_model.state = 0x01;
        memset(&seen, 0, sizeof seen);
        CHECK(sh_modserve_held_models(&head, hm_visit, &seen, &h) == 1 && seen.res[0] == &rock_model);

        /* Whole at level 1, loaded in process heap 0: the holds raise keeps it, no load. Loaded under a map heap: loaded
         * again (a gate would leave it to the purge, and the next load may be where its file is not served). */
        rock_model.level = 1; rock_model.state = 0x60;
        memset(&seen, 0, sizeof seen);
        CHECK(sh_modserve_held_models(&head, hm_visit, &seen, &h) == 0);
        depth = sh_modserve_attrib_enter(&rock_model, 3, &kept);
        sh_modserve_attrib_leave(depth);
        memset(&seen, 0, sizeof seen);
        CHECK(sh_modserve_held_models(&head, hm_visit, &seen, &h) == 1 && seen.res[0] == &rock_model);
        /* A load in process heap 0 clears the mark. */
        depth = sh_modserve_attrib_enter(&rock_model, 0, &kept);
        sh_modserve_attrib_leave(depth);
        memset(&seen, 0, sizeof seen);
        CHECK(sh_modserve_held_models(&head, hm_visit, &seen, &h) == 0);

        /* Map scope on, a map open that does not declare hmmod000: in the editor
         * its names serve (the Toybox), so a default is loaded again; in Play
         * they do not, and nothing is loaded (it would come out a default). */
        rock_model.state = 0x64;
        sh_modserve_scope_enable(1);
        CHECK(sh_modserve_scope_set(NULL, 0, 1) >= 0);
        memset(&seen, 0, sizeof seen);
        CHECK(sh_modserve_held_models(&head, hm_visit, &seen, &h) == 1 && h.reused);
        CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) >= 0);
        memset(&seen, 0, sizeof seen);
        CHECK(sh_modserve_held_models(&head, hm_visit, &seen, &h) == 0 && !h.reused && seen.order[0] == 0);
        CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR) >= 0);
        memset(&seen, 0, sizeof seen);
        CHECK(sh_modserve_held_models(&head, hm_visit, &seen, &h) == 1 && !h.reused);
        CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
        sh_modserve_scope_enable(0);

        /* The decl released: nothing it needs is loaded. */
        rock.level = 1;
        memset(&seen, 0, sizeof seen);
        CHECK(sh_modserve_held_models(&head, hm_visit, &seen, &h) == 0);
        rock.level = 4;
        /* An unreadable list: the walk fails, nothing is called. */
        lm.entries = NULL; lm.count = 2;
        memset(&seen, 0, sizeof seen);
        CHECK(sh_modserve_maintain_models(&head, hm_visit, &seen, &h, &named) == -1 && !named &&
              seen.n == 0 && !cs.RecursionCount);
        lm.entries = models; lm.count = 3;
        CHECK(sh_modserve_held_models(NULL, hm_visit, &seen, &h) == -1);
    }
    sh_modserve_set_resource_lock(NULL);
    DeleteCriticalSection(&cs);
    sh_modserve_attrib_reset();
}

/* ------------------------------------------------------------------ editor closure after an in-session install */

#define CL_ROW   "generated/decls/snapeditorentitydef/mods/clmod000/tile.decl"
#define CL_ENT   "generated/decls/entitydef/mods/clmod000/tile.decl"
#define CL_MD6   "generated/decls/md6def/mods/clmod000/s/body.md6.decl"
#define CL_MESH  "generated/basemodel/md6/mods/clmod000/body.bmd6model"
#define CL_SCENE "generated/decls/entitydef/mods/clmod000/scene.decl"
#define CL_GAME  "generated/decls/entitydef/mods/clgame00/gameplay.decl"
#define CL_PRIV  "generated/decls/md6def/mods/clmod000/editor_preview/tile.md6.decl"
#define CL_NEW   "generated/decls/entitydef/mods/clgame00/newgame.decl"
#define CL_ROW_V2 "{\n\tedit = {\n\t\teventInfo = { idleEvent = { animInfo = { animHandle = \"ci_editor_preview/idle\"; } } }\n" \
    "\t\trenderInfo = {\n\t\t\trenderModelName = \"mods/clmod000/editor_preview/tile.md6\";\n" \
    "\t\t\trenderModelAttachments = { num = 1; item[0] = { renderModelName = \"zion/objects/props_char/keycard_blue.md6\"; tagName = \"pre_pickup\"; } }\n" \
    "\t\t}\n\t\tfxInfo = { fxDecl = \"fx/titan_hell_switch\"; startCondition = \"FX_NONE\"; }\n" \
    "\t\tentityDef = \"mods/clmod000/tile\";\n\t\tpreviewImage = \"textures/guis/snapmaps/entity_icons/cl\";\n\t}\n}\n"

typedef struct cl_seen { char order[1024]; } cl_seen;
static int cl_visit(void *context, const sh_modserve_refresh_item *it)
{
    cl_seen *c = (cl_seen *)context;
    size_t at = strlen(c->order);
    _snprintf_s(c->order + at, sizeof c->order - at, _TRUNCATE, "%s;", it->name);
    return 1;
}

/* A mod installed again in-session with rows that need new decls: the editor closure is every file of a bundle with
 * rows plus what a row needs. A refresh applies it first inside the engine side's watermark, runs the new decls
 * first, skips what needs a failed kept decl, and its keeper visits every reference a registered row names. */
static void test_editor_closure(void)
{
    static const fx_file v1[] = {
        { CL_ROW, "{ edit = { entityDef = \"mods/clmod000/tile\"; } }", -1, "snapEditorEntityDef", "mods/clmod000/tile",
          "[{\"type\":\"entityDef\",\"name\":\"mods/clmod000/tile\"}]", '1' },
        { CL_ENT, "entityDef tile {}", -1, "entityDef", "mods/clmod000/tile",
          "[{\"type\":\"md6Def\",\"name\":\"mods/clmod000/s/body.md6\"}]", '2' },
        { CL_MD6, "md6Def body { mesh 1 }", -1, "md6Def", "mods/clmod000/s/body.md6",
          "[{\"type\":\"baseModel\",\"name\":\"md6/mods/clmod000/body.md6mesh\"}]", '3' },
        { CL_MESH, "MESH1", -1, "baseModel", "md6/mods/clmod000/body.md6mesh", NULL, '4' },
        { CL_SCENE, "entityDef scene1 {}", -1, "entityDef", "mods/clmod000/scene", NULL, '5' },
    };
    static const fx_file g1[] = { { CL_GAME, "entityDef game1 {}", -1, "entityDef", "mods/clgame00/gameplay", NULL, '5' } };
    static const fx_file v2[] = {
        { CL_ROW, CL_ROW_V2, -1, "snapEditorEntityDef", "mods/clmod000/tile",
          "[{\"type\":\"entityDef\",\"name\":\"mods/clmod000/tile\"},"
          "{\"type\":\"md6Def\",\"name\":\"mods/clmod000/editor_preview/tile.md6\"}]", '6' },
        { CL_ENT, "entityDef tile {}", -1, "entityDef", "mods/clmod000/tile",
          "[{\"type\":\"md6Def\",\"name\":\"mods/clmod000/s/body.md6\"}]", '2' },
        { CL_MD6, "md6Def body { mesh 2 }", -1, "md6Def", "mods/clmod000/s/body.md6",
          "[{\"type\":\"baseModel\",\"name\":\"md6/mods/clmod000/body.md6mesh\"}]", '7' },
        { CL_MESH, "MESH2", -1, "baseModel", "md6/mods/clmod000/body.md6mesh", NULL, '8' },
        { CL_SCENE, "entityDef scene2 {}", -1, "entityDef", "mods/clmod000/scene", NULL, '9' },
        { CL_PRIV, "md6Def tile { inherit = \"mods/clmod000/s/body.md6\" }", -1, "md6Def", "mods/clmod000/editor_preview/tile.md6",
          "[{\"type\":\"md6Def\",\"name\":\"mods/clmod000/s/body.md6\"}]", 'a' },
    };
    static const fx_file g2[] = {
        { CL_GAME, "entityDef game2 {}", -1, "entityDef", "mods/clgame00/gameplay", NULL, '9' },
        { CL_NEW, "entityDef newgame {}", -1, "entityDef", "mods/clgame00/newgame",
          "[{\"type\":\"md6Def\",\"name\":\"mods/clmod000/editor_preview/tile.md6\"}]", 'b' },
    };
    char top[MAX_PATH], root[MAX_PATH], hash[65];
    char *slash;
    const char *h[2];
    char hash2[65];
    sh_modserve_plan p, kept, rest;
    sh_modserve_diff d;
    cl_seen seen;
    int i;
    printf("-- editor closure: an in-session install keeps what its rows need, as a boot does\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\closure\\mods", top);
    mkdirs(root);
    make_bundle(root, "clmod000", "clmod000", 'c', NULL, v1, 5, NULL);
    make_bundle(root, "clgame00", "clgame00", 'e', NULL, g1, 1, NULL);
    CHECK(sh_modserve_index_build(root) == 2);
    /* What earlier tests' tables left pending (their gone shadows) is settled first. */
    memset(&seen, 0, sizeof seen);
    (void)sh_modserve_each_refresh(cl_visit, &seen);
    sh_modserve_last_diff(&d);
    CHECK(d.pending == 0);
    sh_modserve_test_reset_registration();
    /* Boot: the editor pass registers the row and its closure; a map uses the mod. */
    CHECK(sh_modserve_plan_editor(&p) == 3);
    for (i = 0; i < p.count; ++i)
        CHECK(p.steps[i].persist == (!_stricmp(p.steps[i].type, "snapEditorEntityDef") ? 1 : 2));
    CHECK(sh_modserve_plan_run(&p, &g_fake, "editor") == 3);
    sh_modserve_plan_free(&p);
    h[0] = hash64('c', hash);
    h[1] = hash64('e', hash2);
    CHECK(sh_modserve_plan_bundles(h, 2, &p, NULL) == 4);
    /* A map pass keeps every decl of a bundle with rows unless the engine
     * holds it permanently (2); a row-less bundle's decl stays at the engine's level. */
    CHECK(p.steps[step_index(&p, "entityDef", "mods/clmod000/tile")].persist == 2);
    CHECK(p.steps[step_index(&p, "md6Def", "mods/clmod000/s/body.md6")].persist == 2);
    CHECK(p.steps[step_index(&p, "entityDef", "mods/clmod000/scene")].persist == 2);
    CHECK(p.steps[step_index(&p, "entityDef", "mods/clgame00/gameplay")].persist == 0);
    /* The row bundle's unregistered scene decl is kept; the registered ones and the gameplay decl are not. */
    CHECK(sh_modserve_plan_split(&p, &kept, &rest) == 1 && kept.count == 1 && !strcmp(kept.steps[0].name, "mods/clmod000/scene") &&
          rest.count == 3);
    sh_modserve_plan_free(&kept);
    sh_modserve_plan_free(&rest);
    g_calls[0] = 0;
    CHECK(sh_modserve_plan_run(&p, &g_fake, "map") == 4 && strstr(g_calls, "P:entityDef:mods/clmod000/scene;") &&
          strstr(g_calls, "L:entityDef:mods/clgame00/gameplay;"));
    sh_modserve_plan_free(&p);
    CHECK(sh_modserve_refresh_editor_pending() == 0);

    /* The in-session install: the row gains an editor-only md6Def, an
     * attachment and an FX; the body model changes; a gameplay decl changes. */
    make_bundle(root, "clmod000", "clmod000", 'd', NULL, v2, 6, NULL);
    make_bundle(root, "clgame00", "clgame00", 'f', NULL, g2, 2, NULL);
    CHECK(sh_modserve_index_rescan() == 2);
    sh_modserve_last_diff(&d);
    CHECK(d.changed == 5 && d.changed_rows == 1 && d.added_active == 2 && d.pending == 5);
    /* Row, md6Def, model and the row bundle's scene decl are the closure's
     * pending part; the row-less bundle's gameplay decl is not. */
    CHECK(sh_modserve_refresh_editor_pending() == 4);
    memset(&seen, 0, sizeof seen);
    CHECK(sh_modserve_each_refresh_part(cl_visit, &seen, SH_MODSERVE_PART_EDITOR) == 4);
    CHECK(strstr(seen.order, "mods/clmod000/tile;") && strstr(seen.order, "mods/clmod000/s/body.md6;") &&
          strstr(seen.order, "mods/clmod000/scene;") && strstr(seen.order, "md6/mods/clmod000/body.md6mesh;") &&
          !strstr(seen.order, "gameplay"));
    /* Dependency order inside the part: the md6Def before the row, the model last. */
    CHECK(strstr(seen.order, "body.md6;") < strstr(seen.order, "mods/clmod000/tile;") &&
          strstr(seen.order, "mods/clmod000/tile;") < strstr(seen.order, "body.md6mesh;"));
    CHECK(sh_modserve_refresh_editor_pending() == 0);
    sh_modserve_last_diff(&d);
    CHECK(d.pending == 1);
    memset(&seen, 0, sizeof seen);
    CHECK(sh_modserve_each_refresh_part(cl_visit, &seen, SH_MODSERVE_PART_REST) == 1 && !strcmp(seen.order, "mods/clgame00/gameplay;"));
    sh_modserve_last_diff(&d);
    CHECK(d.pending == 0);
    CHECK(sh_modserve_each_refresh_part(cl_visit, &seen, SH_MODSERVE_PART_ALL) == 0);

    /* The new decls: the editor-only md6Def is kept and runs first; the new
     * gameplay decl that needs it runs after, at the engine's level, with the
     * registered md6Def both need. */
    CHECK(sh_modserve_plan_refresh(&p) == 3);
    CHECK(p.steps[step_index(&p, "md6Def", "mods/clmod000/editor_preview/tile.md6")].persist == 2);
    CHECK(p.steps[step_index(&p, "entityDef", "mods/clgame00/newgame")].persist == 0);
    CHECK(sh_modserve_plan_split(&p, &kept, &rest) == 1 && kept.count == 1 && rest.count == 2);
    CHECK(!strcmp(kept.steps[0].name, "mods/clmod000/editor_preview/tile.md6") && step_index(&rest, "entityDef", "mods/clgame00/newgame") >= 0 &&
          step_index(&rest, "md6Def", "mods/clmod000/s/body.md6") >= 0);
    /* The kept part fails: the later part does not load what needs it. */
    g_calls[0] = 0;
    g_fail_load = "mods/clmod000/editor_preview/tile.md6";
    log_clear();
    CHECK(sh_modserve_plan_run(&kept, &g_fake, "refresh") == 0);
    CHECK(sh_modserve_plan_block_failed_needs(&rest) == 1 && rest.blocked == 1);
    CHECK(sh_modserve_plan_run(&rest, &g_fake, "refresh") == 1);   /* the registered md6Def only */
    CHECK(!strstr(g_calls, "newgame") && log_has("refresh: entityDef 'mods/clgame00/newgame' (clgame00) BLOCKED"));
    sh_modserve_plan_merge_ready(&p, &kept);
    sh_modserve_plan_merge_ready(&p, &rest);
    CHECK(p.steps[step_index(&p, "md6Def", "mods/clmod000/editor_preview/tile.md6")].ready == -1 &&
          p.steps[step_index(&p, "entityDef", "mods/clgame00/newgame")].ready == -1 &&
          p.steps[step_index(&p, "md6Def", "mods/clmod000/s/body.md6")].ready == 1);
    sh_modserve_plan_free(&kept);
    sh_modserve_plan_free(&rest);
    CHECK(kept.steps == NULL && rest.count == 0);
    g_fail_load = NULL;
    /* The retry keeps it: persist load, after which nothing is left to keep. */
    g_calls[0] = 0;
    CHECK(sh_modserve_plan_split(&p, &kept, &rest) == 1);
    CHECK(sh_modserve_plan_run(&kept, &g_fake, "refresh") == 1 && strstr(g_calls, "P:md6Def:mods/clmod000/editor_preview/tile.md6;"));
    CHECK(sh_modserve_plan_block_failed_needs(&rest) == 0);
    CHECK(sh_modserve_plan_run(&rest, &g_fake, "refresh") == 2 && strstr(g_calls, "L:entityDef:mods/clgame00/newgame;"));
    sh_modserve_plan_free(&kept);
    sh_modserve_plan_free(&rest);
    CHECK(sh_modserve_plan_split(&p, &kept, &rest) == 0);
    sh_modserve_plan_free(&p);
    CHECK(sh_modserve_plan_split(NULL, &kept, &rest) == -1);

    /* The keeper for the rows this session registered: every reference the
     * changed row names, the attachment's stock md6Def included. */
    CHECK(sh_modserve_plan_editor(&p) == 4);
    g_refs[0] = 0;
    CHECK(sh_modserve_editor_refs(&p, collect_ref, NULL) == 0);
    sh_modserve_plan_mark_registered(&p);
    CHECK(p.steps[step_index(&p, "snapEditorEntityDef", "mods/clmod000/tile")].ready == 1);
    CHECK(sh_modserve_editor_refs(&p, collect_ref, NULL) == 4);
    CHECK(strstr(g_refs, "fx:fx/titan_hell_switch<mods/clmod000/tile;"));
    CHECK(strstr(g_refs, "md6Def:mods/clmod000/editor_preview/tile.md6<mods/clmod000/tile;") &&
          strstr(g_refs, "md6Def:zion/objects/props_char/keycard_blue.md6<mods/clmod000/tile;") &&
          strstr(g_refs, "material:textures/guis/snapmaps/entity_icons/cl<mods/clmod000/tile;"));
    sh_modserve_plan_free(&p);
    /* Leave the table the next test expects. */
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\plain\\mods", top);
    (void)sh_modserve_index_build(root);
}

/* A renderParm is registered and parsed before any material that names it: a material's parm keys are bare names,
 * so no need orders them, and the engine keeps a renderParm's slot and kind from its first parse. The renderParms
 * (one in the material's bundle, one in another declared bundle) come first in the map plan, its run, the kept
 * part of a split and a refresh. */
#define RP_MAT   "generated/decls/material2/mods/rpmat000/skull_key.decl"
#define RP_OWN   "generated/decls/renderparm/mods/rpmat000/own_parm.decl"
#define RP_OTHER "generated/decls/renderparm/mods/rpparm00/other_parm.decl"
#define RP_SURF  "generated/decls/renderparm/skinsssmap.decl"
static void test_renderparm_first(void)
{
    static const fx_file m1[] = {
        { RP_MAT, "{ mods/rpmat000/own_parm textures/system/constant_color/white mods/rpparm00/other_parm 1 skinsssmap x }", -1, "material2",
          "mods/rpmat000/skull_key", NULL, '1' },
        { RP_OWN, "{ Tex2D textures/system/constant_color/white }", -1, "renderParm", "mods/rpmat000/own_parm", NULL, '2' },
        { RP_SURF, "{ Tex2D }", -1, "renderParm", "skinsssmap", NULL, '6' },
    };
    static const fx_file p1[] = {
        { RP_OTHER, "{ Vec4 }", -1, "renderParm", "mods/rpparm00/other_parm", NULL, '3' },
    };
    static const fx_file m2[] = {
        { RP_MAT, "{ mods/rpmat000/own_parm textures/system/constant_color/black mods/rpparm00/other_parm 1 skinsssmap x }", -1, "material2",
          "mods/rpmat000/skull_key", NULL, '4' },
        { RP_OWN, "{ Tex2D textures/system/constant_color/black }", -1, "renderParm", "mods/rpmat000/own_parm", NULL, '5' },
        { RP_SURF, "{ Tex2D }", -1, "renderParm", "skinsssmap", NULL, '7' },
    };
    char top[MAX_PATH], root[MAX_PATH], ha[65], hb[65];
    char *slash;
    const char *h[2];
    sh_modserve_plan p, kept, rest;
    cl_seen seen;
    int mat, own, other;
    const char *lmat, *lown, *lother;
    printf("-- renderParms first: registered and parsed before a material that names them\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\renderparm\\mods", top);
    mkdirs(root);
    /* The mod's own renderParms, and a stock renderParm the pack carries as a stock pointer at its game path (a
     * surface): the game parses that one itself, so it is in no plan. */
    g_fx_restore = RP_SURF;
    make_bundle(root, "rpmat000", "rpmat000", 'a', NULL, m1, 3, NULL);
    g_fx_restore = NULL;
    make_bundle(root, "rpparm00", "rpparm00", 'b', NULL, p1, 1, NULL);
    CHECK(sh_modserve_index_build(root) == 2);
    memset(&seen, 0, sizeof seen);
    (void)sh_modserve_each_refresh(cl_visit, &seen);   /* what earlier tables left pending */
    sh_modserve_test_reset_registration();
    h[0] = hash64('a', ha);
    h[1] = hash64('b', hb);
    CHECK(sh_modserve_plan_bundles(h, 2, &p, NULL) == 3);
    mat = step_index(&p, "material2", "mods/rpmat000/skull_key");
    own = step_index(&p, "renderParm", "mods/rpmat000/own_parm");
    other = step_index(&p, "renderParm", "mods/rpparm00/other_parm");
    CHECK(mat >= 0 && own >= 0 && other >= 0);
    CHECK(step_index(&p, "renderParm", "skinsssmap") < 0 && sh_modserve_is_surface(RP_SURF));
    CHECK(own < mat && other < mat);
    CHECK(p.steps[own].rank == SH_MODSERVE_RANK_RENDERPARM && p.steps[mat].rank == SH_MODSERVE_RANK_OTHER);
    /* A split runs every unregistered renderParm in the part that runs first. */
    CHECK(sh_modserve_plan_split(&p, &kept, &rest) >= 2);
    CHECK(step_index(&kept, "renderParm", "mods/rpmat000/own_parm") >= 0 &&
          step_index(&kept, "renderParm", "mods/rpparm00/other_parm") >= 0);
    CHECK(step_index(&rest, "renderParm", "mods/rpmat000/own_parm") < 0 &&
          step_index(&rest, "renderParm", "mods/rpparm00/other_parm") < 0);
    sh_modserve_plan_free(&kept);
    sh_modserve_plan_free(&rest);
    /* The run registers and loads them in that order. */
    g_calls[0] = 0;
    CHECK(sh_modserve_plan_run(&p, &g_fake, "map") == 3);
    lmat = strstr(g_calls, ":material2:mods/rpmat000/skull_key;");
    lown = strstr(g_calls, ":renderParm:mods/rpmat000/own_parm;");
    lother = strstr(g_calls, ":renderParm:mods/rpparm00/other_parm;");
    CHECK(lmat && lown && lother && lown < lmat && lother < lmat);
    CHECK(!strstr(g_calls, "skinsssmap"));
    if (!(lown && lmat && lown < lmat)) printf("  calls: %s\n", g_calls);
    sh_modserve_plan_free(&p);
    /* A refresh of both changed decls visits the renderParm first, and in the
     * editor part, which runs before the rest. */
    g_fx_restore = RP_SURF;
    make_bundle(root, "rpmat000", "rpmat000", 'c', NULL, m2, 3, NULL);
    g_fx_restore = NULL;
    CHECK(sh_modserve_index_rescan() >= 1);
    memset(&seen, 0, sizeof seen);
    CHECK(sh_modserve_each_refresh_part(cl_visit, &seen, SH_MODSERVE_PART_EDITOR) >= 1);
    CHECK(strstr(seen.order, "mods/rpmat000/own_parm;") != NULL);
    if (strstr(seen.order, "mods/rpmat000/skull_key;"))
        CHECK(strstr(seen.order, "mods/rpmat000/own_parm;") < strstr(seen.order, "mods/rpmat000/skull_key;"));
    CHECK(strstr(seen.order, "skinsssmap;") == NULL);   /* a surface is never refreshed */
    memset(&seen, 0, sizeof seen);
    (void)sh_modserve_each_refresh_part(cl_visit, &seen, SH_MODSERVE_PART_REST);
    CHECK(strstr(seen.order, "mods/rpmat000/own_parm;") == NULL && strstr(seen.order, "skinsssmap;") == NULL);
    /* Leave the table the next test expects. */
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\plain\\mods", top);
    (void)sh_modserve_index_build(root);
}

/* ------------------------------------------------------------------ surfaces */

#define SF_SURF  "generated/decls/material/models/monsters/sf/body.decl"     /* a surface */
#define SF_SKIN  "generated/decls/material/mods/sfmod000/skin.decl"
#define SF_ENT   "generated/decls/entitydef/mods/sfmod000/thing.decl"
#define SF_GAME  "generated/decls/entitydef/mods/sfmod000/gameplay.decl"
#define SF_ROW   "generated/decls/snapeditorentitydef/mods/sfmod000/thing.decl"
#define SO_ENT   "generated/decls/entitydef/mods/sfother0/rock.decl"
#define SO_ROW   "generated/decls/snapeditorentitydef/mods/sfother0/rock.decl"
#define SF_NEEDS_SURF "[{\"type\":\"material\",\"name\":\"models/monsters/sf/body\"}]"

static void sf_fixture(char *root, size_t cap)
{
    static const fx_file m1[] = {
        { SF_SURF, "{ diffusemap models/monsters/sf/body }", -1, "material", "models/monsters/sf/body", NULL, '1' },
        { SF_SKIN, "{ skin }", -1, "material", "mods/sfmod000/skin", SF_NEEDS_SURF, '2' },
        { SF_ENT, "{ thing }", -1, "entityDef", "mods/sfmod000/thing",
          "[{\"type\":\"material\",\"name\":\"mods/sfmod000/skin\"},{\"type\":\"material\",\"name\":\"models/monsters/sf/body\"}]", '3' },
        { SF_GAME, "{ gameplay }", -1, "entityDef", "mods/sfmod000/gameplay", SF_NEEDS_SURF, '4' },
        { SF_ROW, "{\n\tedit = {\n\t\tentityDef = \"mods/sfmod000/thing\";\n"
                  "\t\tpreviewImage = \"models/monsters/sf/body\";\n\t}\n}\n", -1, "snapEditorEntityDef", "mods/sfmod000/thing",
          "[{\"type\":\"entityDef\",\"name\":\"mods/sfmod000/thing\"}]", '5' },
    };
    static const fx_file m2[] = {   /* a rebuild: the surface's pointer and the skin's bytes change */
        { SF_SURF, "{ diffusemap models/monsters/sf/body }", -1, "material", "models/monsters/sf/body", NULL, '6' },
        { SF_SKIN, "{ skin v2 }", -1, "material", "mods/sfmod000/skin", SF_NEEDS_SURF, '7' },
        { SF_ENT, "{ thing }", -1, "entityDef", "mods/sfmod000/thing",
          "[{\"type\":\"material\",\"name\":\"mods/sfmod000/skin\"},{\"type\":\"material\",\"name\":\"models/monsters/sf/body\"}]", '3' },
        { SF_GAME, "{ gameplay }", -1, "entityDef", "mods/sfmod000/gameplay", SF_NEEDS_SURF, '4' },
        { SF_ROW, "{\n\tedit = {\n\t\tentityDef = \"mods/sfmod000/thing\";\n"
                  "\t\tpreviewImage = \"models/monsters/sf/body\";\n\t}\n}\n", -1, "snapEditorEntityDef", "mods/sfmod000/thing",
          "[{\"type\":\"entityDef\",\"name\":\"mods/sfmod000/thing\"}]", '5' },
    };
    static const fx_file o1[] = {   /* a mod the launched map does not declare: its row serves for the Toybox */
        { SO_ENT, "{ rock }", -1, "entityDef", "mods/sfother0/rock", NULL, '8' },
        { SO_ROW, "{ entityDef \"mods/sfother0/rock\" }", -1, "snapEditorEntityDef", "mods/sfother0/rock",
          "[{\"type\":\"entityDef\",\"name\":\"mods/sfother0/rock\"}]", '9' },
    };
    char top[MAX_PATH];
    char *slash;
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, cap, _TRUNCATE, "%s\\surfaces\\mods", top);
    mkdirs(root);
    g_fx_restore = SF_SURF;
    make_bundle(root, "sfmod000", "sfmod000", 'a', NULL, m1, 5, NULL);
    g_fx_restore = NULL;
    make_bundle(root, "sfother0", "sfother0", 'b', NULL, o1, 2, NULL);
    (void)m2;
}

static void sf_rebuild(const char *root)
{
    static const fx_file m1[] = {
        { SF_SURF, "{ diffusemap models/monsters/sf/body }", -1, "material", "models/monsters/sf/body", NULL, '1' },
        { SF_SKIN, "{ skin }", -1, "material", "mods/sfmod000/skin", SF_NEEDS_SURF, '2' },
        { SF_ENT, "{ thing }", -1, "entityDef", "mods/sfmod000/thing",
          "[{\"type\":\"material\",\"name\":\"mods/sfmod000/skin\"},{\"type\":\"material\",\"name\":\"models/monsters/sf/body\"}]", '3' },
        { SF_GAME, "{ gameplay }", -1, "entityDef", "mods/sfmod000/gameplay", SF_NEEDS_SURF, '4' },
        { SF_ROW, "{\n\tedit = {\n\t\tentityDef = \"mods/sfmod000/thing\";\n"
                  "\t\tpreviewImage = \"models/monsters/sf/body\";\n\t}\n}\n", -1, "snapEditorEntityDef", "mods/sfmod000/thing",
          "[{\"type\":\"entityDef\",\"name\":\"mods/sfmod000/thing\"}]", '5' },
    };
    static const fx_file m2[] = {   /* a rebuild: the surface's pointer and the skin's bytes change */
        { SF_SURF, "{ diffusemap models/monsters/sf/body }", -1, "material", "models/monsters/sf/body", NULL, '6' },
        { SF_SKIN, "{ skin v2 }", -1, "material", "mods/sfmod000/skin", SF_NEEDS_SURF, '7' },
        { SF_ENT, "{ thing }", -1, "entityDef", "mods/sfmod000/thing",
          "[{\"type\":\"material\",\"name\":\"mods/sfmod000/skin\"},{\"type\":\"material\",\"name\":\"models/monsters/sf/body\"}]", '3' },
        { SF_GAME, "{ gameplay }", -1, "entityDef", "mods/sfmod000/gameplay", SF_NEEDS_SURF, '4' },
        { SF_ROW, "{\n\tedit = {\n\t\tentityDef = \"mods/sfmod000/thing\";\n"
                  "\t\tpreviewImage = \"models/monsters/sf/body\";\n\t}\n}\n", -1, "snapEditorEntityDef", "mods/sfmod000/thing",
          "[{\"type\":\"entityDef\",\"name\":\"mods/sfmod000/thing\"}]", '5' },
    };
    static const fx_file o1[] = {   /* a mod the launched map does not declare: its row serves for the Toybox */
        { SO_ENT, "{ rock }", -1, "entityDef", "mods/sfother0/rock", NULL, '8' },
        { SO_ROW, "{ entityDef \"mods/sfother0/rock\" }", -1, "snapEditorEntityDef", "mods/sfother0/rock",
          "[{\"type\":\"entityDef\",\"name\":\"mods/sfother0/rock\"}]", '9' },
    };
    (void)m1;
    (void)o1;
    g_fx_restore = SF_SURF;
    make_bundle(root, "sfmod000", "sfmod000", 'a', NULL, m2, 5, NULL);
    g_fx_restore = NULL;
}

static void sf_leave(void)
{
    char top[MAX_PATH], root[MAX_PATH];
    char *slash;
    sh_modserve_test_reset_registration();
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\plain\\mods", top);
    (void)sh_modserve_index_build(root);
}

/* A surface (a stock pointer at the game's own path) is served but in no plan, refresh list, early-shadow or
 * gated-reload list, and no row reference; an in-place reload or re-parse outside a watermark opens its own
 * keeper. */
static void test_surfaces_never_parsed(void)
{
    char root[MAX_PATH], h[65], seen_raw[1024];
    const char *hashes[1];
    sh_modserve_plan map, ed, rf;
    rf_seen seen;
    printf("-- surfaces: served, never planned, refreshed or reloaded; in-place work outside a watermark is kept\n");
    CHECK(sh_modserve_inplace_keeper(0, 3) == 1);    /* a scope change's gated reload, a map pass's rest */
    CHECK(sh_modserve_inplace_keeper(1, 3) == 0);    /* inside the editor pass's watermark: that keeper keeps it */
    CHECK(sh_modserve_inplace_keeper(0, 0) == 0);    /* nothing to reload: no resource walk */
    sf_fixture(root, sizeof root);
    CHECK(sh_modserve_index_build(root) == 2);
    memset(&seen, 0, sizeof seen);
    (void)sh_modserve_each_refresh(rf_visit, &seen);   /* what earlier tables left pending */
    sh_modserve_test_reset_registration();
    CHECK(sh_modserve_is_surface(SF_SURF) == 1 && sh_modserve_is_surface("GENERATED\\decls\\material\\models\\monsters\\sf\\body.decl") == 1);
    CHECK(sh_modserve_is_surface(SF_SKIN) == 0 && sh_modserve_is_surface("generated/decls/material/none.decl") == 0);
    CHECK(sh_modserve_lookup(SF_SURF, NULL) == 1);     /* still served: the game parses it from these bytes */
    hashes[0] = hash64('a', h);
    CHECK(sh_modserve_plan_bundles(hashes, 1, &map, NULL) == 3);
    CHECK(step_index(&map, "material", "models/monsters/sf/body") < 0);
    CHECK(step_index(&map, "entityDef", "mods/sfmod000/gameplay") >= 0 && step_index(&map, "material", "mods/sfmod000/skin") >= 0);
    g_calls[0] = 0;
    g_already = NULL;
    CHECK(sh_modserve_plan_run(&map, &g_fake, "map") == map.count);
    CHECK(!strstr(g_calls, "models/monsters/sf/body") && strstr(g_calls, "R:entityDef:mods/sfmod000/gameplay;"));
    sh_modserve_plan_free(&map);
    CHECK(sh_modserve_plan_editor(&ed) == 5);
    CHECK(step_index(&ed, "material", "models/monsters/sf/body") < 0);
    g_calls[0] = 0;
    CHECK(sh_modserve_plan_run(&ed, &g_fake, "editor") == ed.count);
    CHECK(!strstr(g_calls, "models/monsters/sf/body"));
    /* The row's preview image is a surface: the keeper never holds or parses it. */
    g_refs[0] = 0;
    CHECK(sh_modserve_editor_refs(&ed, collect_ref, NULL) == 0 && !g_refs[0]);
    sh_modserve_plan_free(&ed);
    seen_raw[0] = 0;
    (void)sh_modserve_each_unopened_shadow(raw_visit, seen_raw);
    (void)sh_modserve_each_ungated_raw(raw_visit, seen_raw);
    CHECK(!strstr(seen_raw, "models/monsters/sf/body"));
    /* A rescan where the surface's pointer changed and the skin's bytes did:
     * the skin is refreshed, the surface is not; no refresh plan holds it. */
    sf_rebuild(root);
    CHECK(sh_modserve_index_rescan() >= 1);
    memset(&seen, 0, sizeof seen);
    (void)sh_modserve_refresh_expand();
    CHECK(sh_modserve_each_refresh(rf_visit, &seen) >= 1);
    CHECK(strstr(seen.order, ":mods/sfmod000/skin:") != NULL);
    CHECK(strstr(seen.order, "models/monsters/sf/body") == NULL);
    if (strstr(seen.order, "models/monsters/sf/body")) printf("  refresh: %s\n", seen.order);
    CHECK(sh_modserve_plan_refresh(&rf) >= 0);
    CHECK(step_index(&rf, "material", "models/monsters/sf/body") < 0);
    sh_modserve_plan_free(&rf);
    CHECK(sh_modserve_plan_editor(&ed) == 5 && step_index(&ed, "material", "models/monsters/sf/body") < 0);
    sh_modserve_plan_free(&ed);
    sf_leave();
}

/* The decls the product derives for a mod (an SDK effect's emitter, a derived particle and its table, a platform
 * program) are stock pointers to names no archive lists, so they are planned like the mod's own decls, needs first,
 * in the map pass and the editor pass; a game surface is not. The fake engine reads a step's file through the
 * provider, so in a fresh process the derived particle and table exist only once the read compiles the file that
 * needs them. */
#define PD_FX   "generated/decls/fx/mods/pdmod000/blast.decl"
#define PD_EMIT "generated/decls/entitydef/snapmapplus/effect/mods/pdmod000/blast.decl"
#define PD_PRT  "generated/decls/particle/snapmapplus/sdk/0123456789abcdef.decl"
#define PD_TAB  "generated/decls/table/snapmapplus_sdk_fedcba9876543210.decl"
#define PD_MAT  "generated/decls/material/mods/pdmod000/skin.decl"
#define PD_PROG "generated/decls/renderprog/snapmapplus/layered/skinvmtr.decl"
#define PD_BIN  "generated/renderprogs/spirv/snapmapplus/layered/skinvmtr.spv"
#define PD_SURF "generated/decls/material/models/monsters/pd/body.decl"
#define PD_ROW  "generated/decls/snapeditorentitydef/mods/pdmod000/skin.decl"
static int g_pd_derived, g_pd_compiles;
static int pd_read(void *c, const char *source, const char *sha, unsigned char **bytes, size_t *len)
{
    const char *body;
    (void)c; (void)sha;
    if (!_stricmp(source, PD_EMIT)) body = "{ inherit = \"func/fx\"; edit = { fxEffect = \"mods/pdmod000/blast\"; } }";
    else if (!_stricmp(source, PD_PROG)) body = "renderProg skinvmtr";
    else if (!_stricmp(source, PD_BIN)) body = "program bytes";
    else if (!_stricmp(source, PD_SURF)) body = "{ diffusemap models/monsters/pd/body }";
    else if (!_stricmp(source, PD_PRT) && g_pd_derived) body = "{ stages { } }";
    else if (!_stricmp(source, PD_TAB) && g_pd_derived) body = "{ { 0, 1 } }";
    else return SH_MB_STOCK_ABSENT;   /* a derived decl nothing has compiled in this process */
    *len = strlen(body);
    *bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, *len);
    memcpy(*bytes, body, *len);
    return SH_MB_STOCK_OK;
}
/* The SDK compiler's part: compiling the effect registers what it derives (sdk.h). */
static int pd_filter(const char *path, const char *text, size_t len, char **out, size_t *out_len, char *why, size_t why_len)
{
    (void)text; (void)len; (void)why; (void)why_len;
    if (_stricmp(path, PD_FX)) return 0;
    g_pd_derived = 1;
    g_pd_compiles++;
    *out = _strdup("{ editEvents { } }");
    *out_len = *out ? strlen(*out) : 0;
    return 1;
}
static int pd_load(void *c, const char *type, const char *name, int persist, unsigned *state, unsigned *lifetime)
{
    char req[300], *p;
    unsigned char *bytes = NULL;
    size_t n = 0;
    (void)c;
    call_log(persist ? "P" : "L", type, name);
    _snprintf_s(req, sizeof req, _TRUNCATE, "generated/decls/%s/%s.decl", type, name);
    for (p = req; *p; ++p) if (*p >= 'A' && *p <= 'Z') *p = (char)(*p - 'A' + 'a');
    *lifetime = persist ? 4 : 1;
    if (sh_modserve_open(req, &bytes, &n) != 1 || !bytes) { call_log("UNREAD", type, name); *state = 0x01; return 0; }
    HeapFree(GetProcessHeap(), 0, bytes);
    *state = 0xa0;
    return 1;
}
static const sh_modserve_engine_ops g_pd_ops = { NULL, fake_source, fake_register, pd_load };

/* The product's registry, as a double: one look image registered. */
#define PH_IMG "generated/image/snapmapplus/look/0123456789abcdef.bimage"
static int ph_owns(const char *request) { return request && (!_stricmp(request, PH_IMG) || !strncmp(request, "generated/renderprogs/", 22)); }
static int ph_read(const char *request, unsigned char **bytes, size_t *len)
{
    static const char b[] = "PARAMETER-IMAGE";
    if (!ph_owns(request)) return SH_MB_STOCK_ABSENT;
    *len = sizeof b - 1;
    if (!(*bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, *len))) return SH_MB_STOCK_UNAVAILABLE;
    memcpy(*bytes, b, *len);
    return SH_MB_STOCK_OK;
}

/* A file the product names by its bytes' hash (a look's image) is served with no build listing it, once the product
 * has registered it (its material compiled); nothing else is served without an index entry. */
static void test_product_hashed_served(void)
{
    char missing[MAX_PATH];
    unsigned char *b = NULL;
    size_t n = 0;
    printf("-- a look's derived image is served wherever its material compiled, with no pointer\n");
    CHECK(sh_mb_product_hashed(PH_IMG) && sh_mb_product_hashed("generated/image/snapmapplus/look/c0123456789ABCDEF.bimage"));
    CHECK(sh_mb_product_hashed("generated/decls/particle/snapmapplus/sdk/0123456789abcdef.decl") &&
          sh_mb_product_hashed("generated/decls/table/snapmapplus_sdk_fedcba9876543210.decl"));
    CHECK(!sh_mb_product_hashed("generated/image/snapmapplus/look/0123456789abcde.bimage") &&
          !sh_mb_product_hashed("generated/image/snapmapplus/look/0123456789abcdefa.bimage") &&
          !sh_mb_product_hashed("generated/image/snapmapplus/layered/0123456789abcdef.bimage") &&
          !sh_mb_product_hashed("generated/decls/renderprog/snapmapplus/layered/skinvmtr.decl") &&
          !sh_mb_product_hashed("generated/image/mods/abcdefgh/0123456789abcdef.bimage") && !sh_mb_product_hashed(NULL));
    _snprintf_s(missing, sizeof missing, _TRUNCATE, "%s\\does-not-exist", g_root);
    CHECK(sh_modserve_index_build(missing) == 0);
    sh_modserve_set_product_owner(ph_owns);
    CHECK(sh_modserve_open(PH_IMG, &b, &n) == 0 && !b);              /* no reader: nothing without an index entry */
    sh_modserve_set_product_reader(ph_read);
    CHECK(sh_modserve_open(PH_IMG, &b, &n) == 1 && b && n == 15 && !memcmp(b, "PARAMETER-IMAGE", 15));
    if (b) HeapFree(GetProcessHeap(), 0, b);
    b = NULL;
    CHECK(!sh_modserve_lookup(PH_IMG, NULL));                          /* the product's content, not a mod's */
    CHECK(sh_modserve_open("generated/image/snapmapplus/look/fedcba9876543210.bimage", &b, &n) == 0 && !b);  /* not registered */
    CHECK(sh_modserve_open("generated/renderprogs/x_pc_vulkan.bin", &b, &n) == 0 && !b);   /* owned, not hashed */
    sh_modserve_set_product_reader(NULL);
    sh_modserve_set_product_owner(NULL);
}

/* Shader files: a bundle's pointers at render-program requests are served (DOOM's own file, read from the
 * game), a bundle's own bytes there are not, whatever the bundle. */
#define SP_INC  "decls/renderprogs/sp/shared.inc"
#define SP_OWN  "decls/renderprogs/sp/own.inc"
#define SP_BIN  "generated/renderprogs/sp/own_pc_vulkan.bin"
#define SP_SPV  "generated/spirv/sp/own.fspv"
#define SP_DECL "generated/decls/renderprog/sp/own.decl"
#define SP_MAT  "generated/decls/material/mods/spmod000/skin.decl"
static int sp_read(void *c, const char *source, const char *sha, unsigned char **bytes, size_t *len)
{
    (void)c; (void)sha;
    if (_stricmp(source, SP_INC)) return SH_MB_STOCK_ABSENT;
    *len = 8;
    *bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, *len);
    memcpy(*bytes, "DOOM-INC", *len);
    return SH_MB_STOCK_OK;
}
static void test_shader_pointers_served(void)
{
    static const fx_file sp[] = {
        { SP_MAT, "{ transmap _white }", -1, "material", "mods/spmod000/skin", NULL, '1' },
        { SP_INC, NULL, -1, "file", SP_INC, NULL, '2' },
        { SP_OWN, "MOD-INC", -1, "file", SP_OWN, NULL, '3' },
        { SP_BIN, "MOD-BIN", -1, "raw", SP_BIN, NULL, '4' },
        { SP_SPV, "MOD-SPV", -1, "raw", SP_SPV, NULL, '5' },
        { SP_DECL, "MOD-PROG", -1, "renderProg", "sp/own", NULL, '6' },
    };
    char top[MAX_PATH], root[MAX_PATH], text[64], *slash;
    sh_mb_stock_ops ops;
    printf("-- shader files: a bundle's pointer at a render program's request is served, its own bytes there never\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\shader-pointers\\mods", top);
    mkdirs(root);
    memset(&ops, 0, sizeof ops);
    ops.read = sp_read;
    sh_mb_set_stock_ops(&ops);
    g_fx_restore = SP_INC;
    make_bundle(root, "spmod000", "spmod000", 'e', "\"" SP_OWN "\", \"" SP_BIN "\", \"" SP_SPV "\", \"" SP_DECL "\"", sp,
                (int)(sizeof sp / sizeof sp[0]), NULL);
    g_fx_restore = NULL;
    CHECK(sh_modserve_index_build(root) == 1);
    CHECK(sh_modserve_lookup(SP_MAT, NULL) == 1);
    CHECK(sh_modserve_lookup(SP_INC, NULL) == 1);
    CHECK(provider_text(SP_INC, 0, text, sizeof text) && !strcmp(text, "DOOM-INC"));
    /* named from a program parsed through its registered source, in either spelling */
    CHECK(provider_text("decltree/renderprog/sp/shared.inc", 0, text, sizeof text) && !strcmp(text, "DOOM-INC"));
    CHECK(provider_text("declTree\\renderProg\\sp\\shared.inc", 1, text, sizeof text) && !strcmp(text, "DOOM-INC"));
    CHECK(!sh_modserve_lookup(SP_OWN, NULL) && !sh_modserve_lookup(SP_BIN, NULL) && !sh_modserve_lookup(SP_SPV, NULL) &&
          !sh_modserve_lookup(SP_DECL, NULL));
    CHECK(!sh_modserve_probe_claims(SP_OWN) && !sh_modserve_probe_claims(SP_BIN) && !sh_modserve_probe_claims(SP_DECL));
    CHECK(!provider_text(SP_OWN, 0, text, sizeof text) && !provider_text("decltree/renderprog/sp/own.inc", 0, text, sizeof text));
    CHECK(!provider_text(SP_DECL, 0, text, sizeof text));
    sh_mb_set_stock_ops(NULL);
    sh_modserve_test_reset_registration();
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\plain\\mods", top);
    (void)sh_modserve_index_build(root);
}

static void test_product_decls_planned(void)
{
    static const char *const restores[] = { PD_EMIT, PD_PRT, PD_TAB, PD_PROG, PD_BIN, PD_SURF, NULL };
    static const fx_file pd[] = {
        { PD_FX, "{ type effect }", -1, "fx", "mods/pdmod000/blast",
          "[{\"type\":\"entityDef\",\"name\":\"snapmapplus/effect/mods/pdmod000/blast\"},"
          "{\"type\":\"particle\",\"name\":\"snapmapplus/sdk/0123456789abcdef\"},"
          "{\"type\":\"material\",\"name\":\"models/monsters/pd/body\"}]", '1' },
        { PD_EMIT, NULL, -1, "entityDef", "snapmapplus/effect/mods/pdmod000/blast", NULL, '2' },
        { PD_PRT, NULL, -1, "particle", "snapmapplus/sdk/0123456789abcdef",
          "[{\"type\":\"table\",\"name\":\"snapmapplus_sdk_fedcba9876543210\"}]", '3' },
        { PD_TAB, NULL, -1, "table", "snapmapplus_sdk_fedcba9876543210", NULL, '4' },
        { PD_MAT, "{ ambientprogram snapmapplus/layered/skinvmtr }", -1, "material", "mods/pdmod000/skin",
          "[{\"type\":\"renderProg\",\"name\":\"snapmapplus/layered/skinvmtr\"}]", '5' },
        { PD_PROG, NULL, -1, "renderProg", "snapmapplus/layered/skinvmtr", NULL, '6' },
        { PD_BIN, NULL, -1, "raw", "snapmapplus/layered/skinvmtr.spv", NULL, '9' },
        { PD_SURF, NULL, -1, "material", "models/monsters/pd/body", NULL, '7' },
        { PD_ROW, "{ edit = { model = \"mods/pdmod000/skin\"; } }", -1, "snapEditorEntityDef", "mods/pdmod000/skin",
          "[{\"type\":\"material\",\"name\":\"mods/pdmod000/skin\"}]", '8' },
    };
    char top[MAX_PATH], root[MAX_PATH], h[65], *slash;
    const char *hashes[1];
    sh_modserve_plan map, ed;
    sh_mb_stock_ops ops;
    int ready;
    printf("-- decls the product derives: planned as the mod's own, needs first; a derived decl read before its effect compiled\n");
    CHECK(sh_mb_product_decl(PD_EMIT) && sh_mb_product_decl(PD_PRT) && sh_mb_product_decl(PD_TAB) && sh_mb_product_decl(PD_PROG));
    CHECK(!sh_mb_product_decl(PD_SURF) && !sh_mb_product_decl(PD_FX) &&
          !sh_mb_product_decl("generated/decls/material/snapmapplusx/a.decl") &&
          !sh_mb_product_decl("generated/image/snapmapplus/look/c0123456789abcdef.bimage"));
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\product-decls\\mods", top);
    mkdirs(root);
    memset(&ops, 0, sizeof ops);
    ops.read = pd_read;
    sh_mb_set_stock_ops(&ops);
    sh_modserve_set_product_owner(ph_owns);
    sh_modserve_set_material_filter(pd_filter);
    g_fx_restores = restores;
    make_bundle(root, "pdmod000", "pdmod000", 'd', NULL, pd, (int)(sizeof pd / sizeof pd[0]), NULL);
    g_fx_restores = NULL;
    g_pd_derived = g_pd_compiles = 0;
    CHECK(sh_modserve_index_build(root) == 1);
    sh_modserve_test_reset_registration();
    /* still pointers outside the namespace, served and claimed by the existence probe */
    CHECK(sh_modserve_is_surface(PD_EMIT) == 1 && sh_modserve_is_surface(PD_SURF) == 1);
    CHECK(sh_modserve_probe_claims(PD_EMIT) == 1 && sh_modserve_probe_claims(PD_PRT) == 1);

    /* The map pass: every decl the mod reaches, the product's included, the game's surface not. */
    hashes[0] = hash64('d', h);
    CHECK(sh_modserve_plan_bundles(hashes, 1, &map, NULL) == 6);
    CHECK(step_index(&map, "material", "models/monsters/pd/body") < 0);
    CHECK(step_index(&map, "table", "snapmapplus_sdk_fedcba9876543210") >= 0 &&
          step_index(&map, "table", "snapmapplus_sdk_fedcba9876543210") < step_index(&map, "particle", "snapmapplus/sdk/0123456789abcdef"));
    CHECK(step_index(&map, "particle", "snapmapplus/sdk/0123456789abcdef") >= 0 &&
          step_index(&map, "particle", "snapmapplus/sdk/0123456789abcdef") < step_index(&map, "fx", "mods/pdmod000/blast"));
    CHECK(step_index(&map, "entityDef", "snapmapplus/effect/mods/pdmod000/blast") >= 0 &&
          step_index(&map, "entityDef", "snapmapplus/effect/mods/pdmod000/blast") < step_index(&map, "fx", "mods/pdmod000/blast"));
    CHECK(step_index(&map, "renderProg", "snapmapplus/layered/skinvmtr") >= 0 &&
          step_index(&map, "renderProg", "snapmapplus/layered/skinvmtr") < step_index(&map, "material", "mods/pdmod000/skin"));
    /* Run in a fresh process: the particle and its table are loaded before the effect, and their reads compile it. */
    g_calls[0] = 0;
    g_already = NULL;
    ready = sh_modserve_plan_run(&map, &g_pd_ops, "map");
    CHECK(ready == map.count);
    if (ready != map.count || strstr(g_calls, "UNREAD")) printf("  calls: %s\n", g_calls);
    CHECK(strstr(g_calls, "R:entityDef:snapmapplus/effect/mods/pdmod000/blast;") && strstr(g_calls, "R:particle:snapmapplus/sdk/0123456789abcdef;") &&
          strstr(g_calls, "R:table:snapmapplus_sdk_fedcba9876543210;") && strstr(g_calls, "R:renderProg:snapmapplus/layered/skinvmtr;"));
    /* loaded (kept: the bundle adds an editor row, so all of it is the editor closure), read without a miss */
    CHECK(strstr(g_calls, "P:particle:snapmapplus/sdk/0123456789abcdef;") && !strstr(g_calls, "UNREAD"));
    CHECK(!strstr(g_calls, "models/monsters/pd/body"));
    CHECK(g_pd_derived == 1 && g_pd_compiles == 1);   /* compiled once, by the first read that needed it */
    sh_modserve_plan_free(&map);

    /* The editor pass: the row's closure brings the program, registered before the material that names it. */
    sh_modserve_test_reset_registration();
    CHECK(sh_modserve_plan_editor(&ed) == 3);
    CHECK(step_index(&ed, "renderProg", "snapmapplus/layered/skinvmtr") >= 0 &&
          step_index(&ed, "renderProg", "snapmapplus/layered/skinvmtr") < step_index(&ed, "material", "mods/pdmod000/skin"));
    g_calls[0] = 0;
    CHECK(sh_modserve_plan_run(&ed, &g_pd_ops, "editor") == ed.count && strstr(g_calls, "P:renderProg:snapmapplus/layered/skinvmtr;"));
    sh_modserve_plan_free(&ed);

    /* While a same-salt slice is open, local Toybox rows still need their program and compiled shader. */
    char pinned[65], content[MAX_PATH];
    const char *slice[] = { hash64('a', pinned) };
    _snprintf_s(content, sizeof content, _TRUNCATE, "%s\\content\\served", mt_cache_dir(root));
    make_bundle(content, pinned, "pdmod000", 'a', NULL, pd, 1, NULL);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 2);
    (void)sh_modserve_scope_set(slice, 1, 1);
    sh_modserve_test_reset_registration();
    CHECK(sh_modserve_plan_editor(&ed) == 3 && !ed.blocked);
    CHECK(sh_modserve_lookup("decltree/renderprog/snapmapplus/layered/skinvmtr.decl", NULL));
    CHECK(sh_modserve_lookup(PD_BIN, NULL) && !sh_modserve_lookup(PD_SURF, NULL));
    g_calls[0] = 0;
    CHECK(sh_modserve_plan_run(&ed, &g_pd_ops, "editor") == ed.count && !strstr(g_calls, "UNREAD"));
    sh_modserve_plan_free(&ed);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
    CHECK(!sh_modserve_lookup(PD_PROG, NULL) && !sh_modserve_lookup(PD_BIN, NULL));
    CHECK(sh_modserve_plan_editor(&ed) == 0);
    sh_modserve_plan_free(&ed);
    CHECK(sh_modserve_plan_bundles(hashes, 1, &map, NULL) == 1 && map.blocked == 1);
    sh_modserve_plan_free(&map);
    (void)sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(0);
    sh_modserve_set_product_owner(NULL);
    sh_modserve_set_material_filter(NULL);
    sh_mb_set_stock_ops(NULL);
    sh_modserve_test_reset_registration();
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\plain\\mods", top);
    (void)sh_modserve_index_build(root);
}

/* What a cold hub launch runs, with the engine faked: the parse's map pass, the gate's pre-load pass (the editor
 * rows and their closure, then what the declared builds still lack), then the level load's palette editor pass and
 * map pass. Only the first two register, and the surface is in none of them. */
static void test_launch_preload(void)
{
    char root[MAX_PATH], h[65];
    const char *hashes[1];
    sh_modserve_plan map, ed, map2, ed2;
    rf_seen seen;
    int n;
    printf("-- a hub launch parses at its gate; its level load registers nothing new\n");
    sf_fixture(root, sizeof root);
    CHECK(sh_modserve_index_build(root) == 2);
    memset(&seen, 0, sizeof seen);
    (void)sh_modserve_each_refresh(rf_visit, &seen);
    sh_modserve_test_reset_registration();             /* a cold session */
    hashes[0] = hash64('a', h);

    /* The parse's map pass (modserve_activate_bundles at the launched map's parse). */
    CHECK(sh_modserve_plan_bundles(hashes, 1, &map, NULL) == 3);
    CHECK(sh_modserve_plan_unvisited(&map) == map.count);
    g_calls[0] = 0;
    g_already = NULL;
    CHECK(sh_modserve_plan_run(&map, &g_fake, "map") == map.count);
    CHECK(sh_modserve_plan_unvisited(&map) == 0);
    sh_modserve_plan_free(&map);

    /* The gate's pre-load pass (sh_modserve_launch_preload): the editor rows
     * first, the declared row and the undeclared one, then the declared
     * builds, which the parse's pass already settled. */
    CHECK(sh_modserve_plan_editor(&ed) == 5);
    n = sh_modserve_plan_unvisited(&ed);
    CHECK(n == 3);   /* the rows and the other mod's entityDef; the declared closure belongs to the map pass */
    g_calls[0] = 0;
    CHECK(sh_modserve_plan_run(&ed, &g_fake, "launch") == ed.count);
    CHECK(strstr(g_calls, "R:snapEditorEntityDef:mods/sfmod000/thing;") && strstr(g_calls, "R:snapEditorEntityDef:mods/sfother0/rock;"));
    CHECK(!strstr(g_calls, "models/monsters/sf/body"));
    sh_modserve_plan_free(&ed);
    CHECK(sh_modserve_plan_bundles(hashes, 1, &map, NULL) == 3 && sh_modserve_plan_unvisited(&map) == 0);
    sh_modserve_plan_free(&map);

    /* The level load: its palette's editor pass and a map pass register and load nothing. */
    CHECK(sh_modserve_plan_editor(&ed2) == 5 && sh_modserve_plan_unvisited(&ed2) == 0);
    CHECK(sh_modserve_plan_bundles(hashes, 1, &map2, NULL) == 3 && sh_modserve_plan_unvisited(&map2) == 0);
    g_calls[0] = 0;
    g_registered_count = 0;
    CHECK(sh_modserve_plan_run(&ed2, &g_fake, "editor") == ed2.count);
    CHECK(sh_modserve_plan_run(&map2, &g_fake, "map") == map2.count);
    CHECK(g_calls[0] == 0 && g_registered_count == 0);
    if (g_calls[0]) printf("  in-load calls: %s\n", g_calls);
    sh_modserve_plan_free(&ed2);
    sh_modserve_plan_free(&map2);
    sf_leave();
}

/* ------------------------------------------------------------------ refusals */

/* The engine side of the refusal pass: the archives hold the campaign md6Defs (stock_exists 1), but the engine's
 * own lookup (decl_found) finds only what SnapMap loaded; one parse the engine refuses although the load reports
 * success. */
static char g_console_seen[4096];
static void rf_console(const char *line)
{
    size_t at = strlen(g_console_seen);
    _snprintf_s(g_console_seen + at, sizeof g_console_seen - at, _TRUNCATE, "%s\n", line);
}
static int rf_source(void *c, const char *type, const char *name)
{
    (void)c;
    return !_stricmp(type, "animWeb") && !_stricmp(name, "player/fp_hands_mp");
}
static int rf_stock(void *c, const char *request)
{
    (void)c;
    return !strncmp(request, "generated/decls/md6def/zion/", 28);
}
static int rf_found(void *c, const char *type, const char *name)
{
    (void)c;
    return !_stricmp(type, "md6Def") && !strcmp(name, "zion/snap/known.md6");
}
static int g_rf_loads;
static int rf_load(void *c, const char *type, const char *name, int persist, unsigned *state, unsigned *lifetime)
{
    (void)c; (void)type;
    g_rf_loads++;
    call_log(persist ? "P" : "L", type, name);
    *lifetime = 1;
    *state = 0;
    return !strcmp(name, "mods/dzpack00/throws") ? SH_MODSERVE_LOAD_REFUSED : 1;
}
static void rf_refusal(void *c, char *out, size_t cap)
{
    (void)c;
    strncpy_s(out, cap, "S:\\DOOM\\base\\generated\\decls\\animWeb\\mods\\dzpack00\\throws.decl(9): error : "
              "Could not find animweb decl: 'gone'", _TRUNCATE);
}
static const sh_modserve_engine_ops g_rf = { NULL, rf_source, fake_register, rf_load, rf_stock, NULL, rf_found, rf_refusal };
/* The same engine without the lookup: the archives decide. */
static const sh_modserve_engine_ops g_rf_old = { NULL, rf_source, fake_register, rf_load, rf_stock };

static void rf_reconstruct(void *res) { ((fake_res *)res)->level = 1; }
static void rf_plain(void *res) { ((fake_res *)res)->state = 0; }

static void test_refusals(void)
{
    char top[MAX_PATH], root[MAX_PATH], hash[65], model[200];
    char *slash;
    sh_modserve_plan p;
    const char *hashes[1];
    int unknown = 0, ready;
    static fake_res res;
    unsigned was = 0;
    static const fx_file files[] = {
        { "generated/decls/animweb/mods/dzpack00/med_station.decl",
          "{\n\tprops {\n\t\tmodelInfos {\n\t\t\t\"zion/objects/props_set/kiosks/wallhealthstation.md6\" \"\"\t// modelIndex 0\n\t\t}\n\t}\n}\n",
          -1, "animWeb", "mods/dzpack00/med_station", NULL, '1' },
        { "generated/decls/animweb/mods/dzpack00/turret.decl",
          "{\n\tprops {\n\t\tmodels {\n\t\t\t\"zion/snap/known.md6\"\n\t\t\t\"zion/objects/weapons/turret_campaign.md6\"\n\t\t}\n\t}\n}\n",
          -1, "animWeb", "mods/dzpack00/turret", NULL, '2' },
        { "generated/decls/animweb/mods/dzpack00/fine.decl",
          "{\n\tprops {\n\t\tmodelInfos {\n\t\t\t\"zion/snap/known.md6\" \"\"\n\t\t}\n\t}\n}\n",
          -1, "animWeb", "mods/dzpack00/fine", NULL, '3' },
        { "generated/decls/animweb/mods/dzpack00/throws.decl",
          "{\n\tprops {\n\t\tmodelInfos {\n\t\t\t\"zion/snap/known.md6\" \"\"\n\t\t}\n\t}\n}\n",
          -1, "animWeb", "mods/dzpack00/throws", NULL, '4' },
    };

    /* The error text names the decl's own file, either slash, any case. */
    CHECK(sh_modserve_error_names_decl("S:\\Steam\\steamapps\\common\\DOOM\\base\\generated\\decls\\animWeb\\designsystems\\"
                                       "med_station.decl(21): error : Could not find model 'x.md6' in 'models' block.",
                                       "animWeb", "designsystems/med_station"));
    CHECK(sh_modserve_error_names_decl("generated/decls/md6def/zion/a/b.md6.decl(3): error : x", "md6Def", "zion/a/b.md6"));
    CHECK(!sh_modserve_error_names_decl("generated\\decls\\animWeb\\designsystems\\med_station_heal.decl(23): error : x",
                                        "animWeb", "designsystems/med_station"));
    CHECK(!sh_modserve_error_names_decl("", "animWeb", "a") && !sh_modserve_error_names_decl(NULL, "animWeb", "a"));

    /* A failed in-place load reconstructs the object, whose constructor writes
     * level 1: the level is put back; a load that keeps it is left alone. */
    res.level = 4;
    CHECK(sh_modserve_load_keep_lifetime(&res, rf_reconstruct, &was) == 1 && was == 4 && res.level == 4);
    res.level = 2;
    CHECK(sh_modserve_load_keep_lifetime(&res, rf_plain, &was) == 2 && was == 2 && res.level == 2);

    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\refusals\\mods", top);
    mkdirs(root);
    /* A pack whose animWebs name models (the campaign "SP doors": its own names under its salt). */
    make_bundle(root, "dzpack00 folder", "dzpack00", '9', NULL, files, 4, NULL);
    hash64('9', hash);
    hashes[0] = hash;
    CHECK(sh_modserve_index_build(root) == 1);

    /* The check alone: the engine lookup decides a load. */
    CHECK(HO(model, sh_modserve_animweb_check("generated/decls/animweb/mods/dzpack00/med_station.decl", &g_rf, HO_P(0))) == 1 &&
          !strcmp(model, "zion/objects/props_set/kiosks/wallhealthstation.md6"));
    CHECK(HO(model, sh_modserve_animweb_check("generated/decls/animweb/mods/dzpack00/turret.decl", &g_rf, HO_P(0))) == 1 &&
          !strcmp(model, "zion/objects/weapons/turret_campaign.md6"));
    CHECK(HO(model, sh_modserve_animweb_check("generated/decls/animweb/mods/dzpack00/fine.decl", &g_rf, HO_P(0))) == 0);
    CHECK(HO(model, sh_modserve_animweb_check("generated/decls/md6def/zion/none.md6.decl", &g_rf, HO_P(0))) == -1);
    /* Without the lookup the archives answer, which lets campaign models through. */
    CHECK(HO(model, sh_modserve_animweb_check("generated/decls/animweb/mods/dzpack00/med_station.decl", &g_rf_old, HO_P(0))) == 0);

    g_console_seen[0] = 0;
    sh_modserve_set_console(rf_console);
    CHECK(sh_modserve_plan_bundles(hashes, 1, &p, &unknown) == 4 && unknown == 0);
    log_clear();
    g_calls[0] = 0;
    g_rf_loads = 0;
    ready = sh_modserve_plan_run(&p, &g_rf, "map");
    CHECK(ready == 1);
    CHECK(log_has("map: animWeb 'mods/dzpack00/med_station' (dzpack00) NOT READY: it names model "
                  "'zion/objects/props_set/kiosks/wallhealthstation.md6', which neither a bundle nor the game provides"));
    CHECK(log_has("map: animWeb 'mods/dzpack00/turret' (dzpack00) NOT READY: it names model 'zion/objects/weapons/turret_campaign.md6'"));
    CHECK(log_has("map: animWeb 'mods/dzpack00/fine' (dzpack00) READY"));
    CHECK(log_has("map: animWeb 'mods/dzpack00/throws' (dzpack00) NOT READY: the engine refused its parse: "
                  "S:\\DOOM\\base\\generated\\decls\\animWeb\\mods\\dzpack00\\throws.decl(9): error : Could not find animweb decl: 'gone'; "
                  "withdrawn, not loaded again"));
    /* Never loaded: the two whose models SnapMap cannot load. */
    CHECK(!strstr(g_calls, "mods/dzpack00/med_station") && !strstr(g_calls, "mods/dzpack00/turret"));
    CHECK(g_rf_loads == 2);
    CHECK(strstr(g_console_seen, "Snapmap+ mods: dzpack00: decls/animweb/med_station.decl was "
                                 "not loaded because it names the model zion/objects/props_set/kiosks/wallhealthstation.md6, "
                                 "which SnapMap cannot load (it is campaign-only or missing). Name a model SnapMap has, then "
                                 "press Refresh.\n") != NULL);
    CHECK(strstr(g_console_seen, "Snapmap+ mods: dzpack00: the game could not read decls/animweb/"
                                 "throws.decl: ") != NULL);
    CHECK(!strstr(g_console_seen, "mods/dzpack00/fine"));
    CHECK(!sh_modserve_lookup("generated/decls/animweb/mods/dzpack00/med_station.decl", NULL));
    CHECK(!sh_modserve_lookup("generated/decls/animweb/mods/dzpack00/throws.decl", NULL));
    CHECK(sh_modserve_lookup("generated/decls/animweb/mods/dzpack00/fine.decl", NULL));
    sh_modserve_plan_free(&p);

    /* The next map load with the same bundle parses none of them again. */
    CHECK(sh_modserve_plan_bundles(hashes, 1, &p, &unknown) == 4);
    log_clear();
    g_calls[0] = 0;
    g_rf_loads = 0;
    g_console_seen[0] = 0;
    ready = sh_modserve_plan_run(&p, &g_rf, "map");
    CHECK(ready == 1 && g_rf_loads == 0);
    CHECK(log_has("map: animWeb 'mods/dzpack00/throws' (dzpack00) NOT READY: withdrawn earlier in this session"));
    CHECK(log_has("map: animWeb 'mods/dzpack00/med_station' (dzpack00) NOT READY: withdrawn earlier in this session"));
    CHECK(g_console_seen[0] == 0);
    sh_modserve_plan_free(&p);

    /* A withdrawal by request (the early re-parse's refusal) names the file once. */
    CHECK(sh_modserve_withdraw("generated/decls/animweb/mods/dzpack00/fine.decl", "animWeb", "mods/dzpack00/fine",
                               "the game refused its bytes; the game's own decl is restored") == 1);
    CHECK(log_has("MODS: withdrawn: animWeb 'mods/dzpack00/fine' (dzpack00): the game refused its bytes"));
    CHECK(strstr(g_console_seen, "Snapmap+ mods: dzpack00: decls/animweb/fine.decl was not "
                                 "loaded: the game refused its bytes; the game's own decl is restored. Fix the file and press "
                                 "Refresh in the Mods tab.") != NULL);
    CHECK(!sh_modserve_lookup("generated/decls/animweb/mods/dzpack00/fine.decl", NULL));
    CHECK(sh_modserve_withdraw("generated/decls/animweb/mods/dzpack00/fine.decl", "animWeb", "mods/dzpack00/fine", "again") == 0);
    sh_modserve_set_console(NULL);
}

#define WEB_STOCK_MODEL "zion/test/actor.md6"
#define WEB_STOCK_SOURCE "md6def/" WEB_STOCK_MODEL ".decl"
#define WEB_WITH_STOCK "generated/decls/animweb/mods/webstock/actor.decl"

typedef struct web_model_state { int published, available, scoped, held; } web_model_state;

static int web_model_held(void *ctx, const char *type, const char *name, unsigned *state, unsigned *lifetime)
{
    (void)type; (void)name; (void)state; (void)lifetime;
    return ((web_model_state *)ctx)->held;
}

static int web_model_scoped(void *ctx, const char *name)
{
    web_model_state *state = (web_model_state *)ctx;
    CHECK(state->published && !strcmp(name, WEB_STOCK_MODEL));
    state->scoped++;
    return 1;
}

static int web_model_found(void *ctx, const char *type, const char *name)
{
    web_model_state *state = (web_model_state *)ctx;
    CHECK(!strcmp(type, "md6Def") && !strcmp(name, WEB_STOCK_MODEL));
    return state->published && state->available;
}

static int web_model_register(void *ctx, const char *type, const char *name, const char *path)
{
    if (!strcmp(type, "md6Def")) {
        CHECK(!strcmp(name, WEB_STOCK_MODEL) && !strcmp(path, WEB_STOCK_SOURCE));
        ((web_model_state *)ctx)->published++;
    }
    return fake_register(ctx, type, name, path);
}

static void test_animweb_supplied_stock_model(void)
{
    static const fx_file files[] = {
        { WEB_WITH_STOCK, "{ props { modelInfos { \"" WEB_STOCK_MODEL "\" \"\" } } }",
          -1, "animWeb", "mods/webstock/actor", "[{\"type\":\"md6Def\",\"name\":\"" WEB_STOCK_MODEL "\"}]", '8' },
        { "generated/decls/" WEB_STOCK_SOURCE, "{ }", -1, "md6Def", WEB_STOCK_MODEL, NULL, '9' }
    };
    char root[MAX_PATH], hash[65], model[128];
    const char *hashes[] = {hash64('7', hash)};
    sh_modserve_plan p;
    web_model_state state = {0, 1};
    sh_modserve_engine_ops ops = {&state, fake_source, web_model_register, fake_load, rf_stock, NULL, web_model_found};
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s_model", g_root);
    mkdirs(root);
    g_fx_restore = files[1].path;
    make_bundle(root, "actor", "webstock", '7', NULL, files, 2, NULL);
    g_fx_restore = NULL;
    CHECK(sh_modserve_index_build(root) == 1);
    CHECK(sh_modserve_plan_bundles(hashes, 1, &p, NULL) == 1);
    g_calls[0] = 0;
    CHECK(sh_modserve_plan_run(&p, &ops, "map") == 1 && state.published == 1);
    CHECK(strstr(g_calls, "R:md6Def:" WEB_STOCK_MODEL ";R:animWeb:mods/webstock/actor;"));
    sh_modserve_plan_free(&p);
    CHECK(HO(model, sh_modserve_animweb_check(WEB_WITH_STOCK, &ops, HO_P(0))) == 0 && state.published == 1);
    state.available = 0;
    CHECK(HO(model, sh_modserve_animweb_check(WEB_WITH_STOCK, &ops, HO_P(0))) == 1 && !strcmp(model, WEB_STOCK_MODEL));
    ops.held = web_model_held;
    ops.find_supplied_model = web_model_scoped;
    sh_modserve_scope_enable(1);
    (void)sh_modserve_scope_set(NULL, 0, 1);
    CHECK(HO(model, sh_modserve_animweb_check(WEB_WITH_STOCK, &ops, HO_P(0))) == 1 && !state.scoped);
    g_bundle_extra = "\"requirements\":{\"cvars\":{\"g_useResourceBlackList\":\"0\"}},";
    g_fx_restore = files[1].path;
    make_bundle(root, "actor", "webstock", 'a', NULL, files, 2, NULL);
    g_bundle_extra = NULL;
    g_fx_restore = NULL;
    CHECK(sh_modserve_index_build(root) == 1);
    CHECK(HO(model, sh_modserve_animweb_check(WEB_WITH_STOCK, &ops, HO_P(0))) == 0 && state.scoped == 1);
    state.held = 1;
    CHECK(HO(model, sh_modserve_animweb_check(WEB_WITH_STOCK, &ops, HO_P(0))) == 1 && state.scoped == 1);
    state.held = 0;
    g_bundle_extra = "\"requirements\":{\"cvars\":{\"g_useResourceBlackList\":\"0\"}},";
    make_bundle(root, "actor", "webstock", 'b', NULL, files, 1, NULL);
    g_bundle_extra = NULL;
    g_fx_restore = files[1].path;
    make_bundle(root, "separate", "separ001", '9', NULL, files + 1, 1, NULL);
    g_fx_restore = NULL;
    CHECK(sh_modserve_index_build(root) == 2);
    CHECK(HO(model, sh_modserve_animweb_check(WEB_WITH_STOCK, &ops, HO_P(0))) == 1 && state.scoped == 1);
    (void)sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(0);
    CHECK(HO(model, sh_modserve_animweb_check(WEB_WITH_STOCK, &ops, HO_P(0))) == 1 && state.scoped == 1);
}

static int isolation_load(void *c, const char *type, const char *name, int persist, unsigned *state, unsigned *lifetime)
{
    unsigned char *bytes = NULL;
    size_t len = 0;
    int refused;
    (void)c; (void)persist;
    call_log("L", type, name);
    *state = 0; *lifetime = 1;
    if (_stricmp(type, "md6Def")) return 1;
    if (sh_modserve_open("generated/decls/md6def/mods/isolated/body.md6.decl", &bytes, &len) != 1) return 0;
    refused = len == 3 && !memcmp(bytes, "bad", 3);
    HeapFree(GetProcessHeap(), 0, bytes);
    return refused ? SH_MODSERVE_LOAD_REFUSED : 1;
}

static int cs_identify(void *c, const char *source, char sha[SH_MB_HASH_HEX + 1], unsigned long long *size);
static int cs_read(void *c, const char *source, const char *sha, unsigned char **bytes, size_t *len);

static void check_actor_play(const char *actor, const char *cls, int inert);

static void make_refused_supplement(const char *content, char hash[65])
{
    static const char key[] = "snapmap-plus/composition/1\n1\nisolated\n";
    static const char def[] = SH_MODSERVE_STANDIN_CLASS("idAI2");
    static const char row[] = "{ edit = { entityDef = \"entities/arachnotron\";"
        " displayNameTag = \"#str_sh_unknown\"; displayDescriptionTag = \"#str_sh_unknown_desc\";"
        " flags = { placeable = false; editable = true; isMoveable = true; isDeletable = true; }"
        " renderInfo = { alwaysDrawBounds = true; alwaysDrawLabel = true; }"
        " entRefs = { num = 0; } varRefs = { num = 0; } } }";
    static const char descriptor[] = "{\"name\":\"isolated\",\"snapmap-plus\":{\"format\":2,\"salt\":\"isolated\"}}";
    char dir[MAX_PATH], path[MAX_PATH], *why = NULL;
    sh_mb_bundle built;
    sh_mb_sha256_hex(key, sizeof key - 1, hash);
    snprintf(dir, sizeof dir, "%s\\%s", content, hash);
    snprintf(path, sizeof path, "%s\\mod.json", dir);
    write_file(path, descriptor, sizeof descriptor - 1);
    snprintf(path, sizeof path, "%s\\entities\\arachnotron.decl", dir);
    write_file(path, def, sizeof def - 1);
    snprintf(path, sizeof path, "%s\\decls\\snapeditorentitydef\\" SH_MODSERVE_STANDIN_DIR "\\arachnotron.decl", dir);
    write_file(path, row, sizeof row - 1);
    CHECK(sh_mb_build_composition(dir, "isolated", NULL, &built));
    CHECK(!built.units_of_count && built.file_count == 2);
    if (built.file_count == 2) {
        const sh_mb_file *palette = &built.files[0], *entity = &built.files[1];
        CHECK(!strcmp(palette->ptype, "snapEditorEntityDef") && palette->need_count == 1 &&
              !strcmp(palette->needs[0].name, entity->pname));
        CHECK(!strcmp(entity->ptype, "entityDef") && entity->size == sizeof def - 1 && !entity->need_count);
    }
    CHECK(sh_mb_write(&built, dir, &why));
    free(why);
    sh_mb_free(&built);
    CHECK(mt_folder_as_view(dir));   /* the row's composition is its view */
}

static void test_refused_dependency(void)
{
    char root[MAX_PATH], content[MAX_PATH], top[MAX_PATH], hash[65], other[65], pinned[65], supplement[65];
    const char *rows[] = { hash, other, supplement };
    static const char standin_row[] = "mods/isolated/" SH_MODSERVE_STANDIN_DIR "/arachnotron";
    static const char row_request[] = "generated/decls/snapeditorentitydef/mods/isolated/"
                                      SH_MODSERVE_STANDIN_DIR "/arachnotron.decl";
    sh_modserve_scope_info scope_info;
    char text[4096], edits[4096], cause[256], *one;
    /* derived against the game's text the fake reader serves: an edit derived from other text applies nothing */
    static const char base[] = CONDUCTOR_BASE;
    static const char copy[] = CONDUCTOR_HEAD "\t\t\tnum = 4;\r\n" CONDUCTOR_STOCK_ITEMS
        ITEM(2, "SPAWN_AI_TYPE_IMP 1048576", "mods/isolated/arachnotron")
        ITEM(3, "SPAWN_AI_TYPE_BARON 524288", "mods/isolated/tyrant") CONDUCTOR_TAIL;
    sh_mb_stock_ops stock_ops = { 0 };
    sh_modserve_plan p;
    int unknown, scope = sh_modserve_scope_enabled();
    static const sh_modserve_engine_ops ops = { NULL, rf_source, fake_register, isolation_load };
    fx_file mod[] = {
        { "generated/decls/md6def/mods/isolated/body.md6.decl", "bad", -1, "md6Def", "mods/isolated/body.md6", NULL, '1' },
        { "generated/decls/material2/mods/isolated/skin.decl", "{}", -1, "material2", "mods/isolated/skin", NULL, '2' },
        { "generated/decls/entitydef/mods/isolated/arachnotron.decl", "{ class = \"idAI2\"; }", -1, "entityDef", "mods/isolated/arachnotron",
          "[{\"type\":\"md6Def\",\"name\":\"mods/isolated/body.md6\"},{\"type\":\"material2\",\"name\":\"mods/isolated/skin\"}]", '3' },
        { "generated/decls/snapeditorentitydef/mods/isolated/spawner.decl", "{ edit = { entityDef = \"mods/isolated/placed\"; } }", -1, "snapEditorEntityDef", "mods/isolated/spawner",
          "[{\"type\":\"entityDef\",\"name\":\"mods/isolated/arachnotron\"}]", '4' },
        { "generated/decls/entitydef/mods/isolated/tyrant.decl", "{}", -1, "entityDef", "mods/isolated/tyrant",
          "[{\"type\":\"material2\",\"name\":\"mods/isolated/skin\"}]", '5' },
        { "generated/decls/snapaiencounter/mods/isolated/single.decl", "{ edit = { memberList = { num = 1; item[0] = { memberType = \"1048576\"; } } } }",
          -1, "snapAIEncounter", "mods/isolated/single", NULL, '9' },
        { "generated/decls/entitydef/mods/isolated/placed.decl",
          "{ class = \"idPlaceableSnapAIEncounter\"; edit = { encounterToSpawn = \"mods/isolated/single\"; } }",
          -1, "entityDef", "mods/isolated/placed", NULL, 'a' }
    };
    static const fx_file neighbor[] = {
        { "generated/decls/entitydef/mods/neighbor/healthy.decl", "{}", -1, "entityDef", "mods/neighbor/healthy", NULL, '6' },
        { "generated/decls/entitydef/mods/neighbor/wave.decl", "{}", -1, "entityDef", "mods/neighbor/wave",
          "[{\"type\":\"entityDef\",\"name\":\"mods/isolated/arachnotron\"}]", '7' }
    };
    strcpy_s(top, sizeof top, g_root);
    *strrchr(top, '\\') = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\isolation\\mods", top);
    _snprintf_s(content, sizeof content, _TRUNCATE, "%s\\content\\served", mt_cache_dir(root));
    mkdirs(root);
    hash64('a', hash); hash64('b', other); hash64('c', pinned);
    make_bundle(root, "neighbor", "neighbor", 'b', NULL, neighbor, 2, NULL);
    one = sh_dt_diff(CONDUCTOR, base, strlen(base), copy, strlen(copy), NULL, cause, sizeof cause);
    CHECK(one != NULL);
    _snprintf_s(edits, sizeof edits, _TRUNCATE, "[%s]", one ? one : "");
    free(one);
    stock_ops.identify = cs_identify; stock_ops.read = cs_read;
    sh_mb_set_stock_ops(&stock_ops);
    g_block_edits = edits;
    make_bundle(root, "mixed pack", "isolated", 'a', NULL, mod, 7, NULL);
    mod[0].body = "good"; mod[0].blob = '8';
    make_bundle(content, pinned, "isolated", 'c', NULL, mod, 7, NULL);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 3);
    (void)sh_modserve_scope_set(rows, 2, 1);
    sh_modserve_set_console(rf_console);
    g_console_seen[0] = 0;
    g_calls[0] = 0;
    CHECK(sh_modserve_plan_bundles(rows, 2, &p, &unknown) >= 6 && !unknown);
    (void)sh_modserve_plan_run(&p, &ops, "isolation");
    sh_modserve_plan_free(&p);
    CHECK(!strstr(g_calls, "L:entityDef:mods/isolated/arachnotron;") && strstr(g_calls, "L:entityDef:mods/isolated/tyrant;"));
    check_actor_play("mods/isolated/arachnotron", "idAI2", 1);
    check_actor_play("mods/isolated/tyrant", "idAI2", 0);
    check_actor_play("mods/neighbor/healthy", "idAI2", 0);
    if (log_count_in(g_console_seen, "Snapmap+ mods:") != 1 || !strstr(g_console_seen, "Arachnotron in isolated"))
        fprintf(stderr, "%s", g_console_seen);
    CHECK(log_count_in(g_console_seen, "Snapmap+ mods:") == 1 && strstr(g_console_seen, "Arachnotron in isolated") &&
          strstr(g_console_seen, "press Refresh"));
    CHECK(!sh_modserve_lookup(mod[0].path, NULL) && !sh_modserve_probe_claims(mod[2].path) &&
          !sh_modserve_lookup(mod[3].path, NULL) && !sh_modserve_lookup(neighbor[1].path, NULL));
    CHECK(sh_modserve_lookup(mod[1].path, NULL) && sh_modserve_lookup(mod[4].path, NULL) &&
          sh_modserve_lookup(neighbor[0].path, NULL));
    CHECK(open_text(CONDUCTOR, text, sizeof text) == 1 && strstr(text, "mods/isolated/tyrant") && !strstr(text, "mods/isolated/arachnotron"));
    CHECK(!sh_modserve_lookup(mod[5].path, NULL) && open_text(mod[6].path, text, sizeof text) == 1 &&
          strstr(text, "snapmaps/unknown") && strstr(text, "idPlaceableSnapAIEncounter") && !strstr(text, "encounterToSpawn"));
    CHECK(sh_modserve_root_lacks("isolated", mod[6].pname) == SH_MODMANIFEST_LOCAL_REFUSED);
    CHECK(sh_modserve_root_lacks("isolated", mod[2].pname) == SH_MODMANIFEST_LOCAL_REFUSED);
    CHECK(!sh_modserve_inherit_decl(mod[2].pname));
    CHECK(!sh_modserve_inherit_available(mod[2].pname, 0) && !sh_modserve_inherit_available(mod[6].pname, 0));
    CHECK(sh_modserve_inherit_available(mod[4].pname, 1));
    CHECK(!sh_modserve_root_lacks("isolated", mod[4].pname));
    /* The open map now supplies the refused direct placement from a composition of zero units. */
    make_refused_supplement(content, supplement);
    CHECK(sh_modserve_index_build(root) == 4);
    (void)sh_modserve_scope_set(rows, 3, 1);
    CHECK(sh_modserve_bundle_scope(hash, &scope_info) && scope_info.listed && !scope_info.in_place);
    CHECK(sh_modserve_bundle_scope(supplement, &scope_info) && scope_info.listed && scope_info.in_place);
    CHECK(open_text(mod[2].path, text, sizeof text) == 1 && !strcmp(text, SH_MODSERVE_STANDIN_CLASS("idAI2")));
    CHECK(open_text(row_request, text, sizeof text) == 1 && strstr(text, "mods/isolated/arachnotron"));
    {
        char *names = sh_modserve_mod_inherits();
        CHECK(names && strstr(names, mod[4].pname) && !strstr(names, mod[2].pname));
        free(names);
        CHECK(!sh_modserve_inherit_available(mod[2].pname, 1));
    }
    g_calls[0] = 0;
    CHECK(sh_modserve_plan_bundles(rows, 3, &p, &unknown) > 0 && !unknown);
    (void)sh_modserve_plan_run(&p, &ops, "supplement");
    sh_modserve_plan_free(&p);
    CHECK(sh_modserve_plan_palette(&p) > 0);
    (void)sh_modserve_plan_run(&p, &ops, "editor");
    int row_step = step_index(&p, "snapEditorEntityDef", standin_row);
    CHECK(row_step >= 0 && p.steps[row_step].ready == 1);
    CHECK(strstr(g_calls, "R:snapEditorEntityDef:mods/isolated/" SH_MODSERVE_STANDIN_DIR "/arachnotron;"));
    sh_modserve_plan_free(&p);
    CHECK(open_text(CONDUCTOR, text, sizeof text) == 1 && strstr(text, mod[4].pname) && !strstr(text, mod[2].pname));
    (void)sh_modserve_scope_source(SH_MODSERVE_AT_PLAY);
    CHECK(open_text(CONDUCTOR, text, sizeof text) == 1 && strstr(text, mod[4].pname) && !strstr(text, mod[2].pname));
    CHECK(sh_modserve_level_hides(mod[2].pname) && !sh_modserve_level_hides(mod[4].pname) &&
          !sh_modserve_level_hides(neighbor[0].pname) && !sh_modserve_level_hides("ai/demon/baron_coop"));
    check_actor_play(mod[2].pname, "idAI2", 1);
    check_actor_play(mod[4].pname, "idAI2", 0);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    CHECK(open_text(mod[4].path, text, sizeof text) == 1 && !strcmp(text, "{}"));
    CHECK(open_text(neighbor[0].path, text, sizeof text) == 1 && !strcmp(text, "{}"));
    (void)sh_modserve_scope_set(rows, 2, 1);
    CHECK(!sh_modserve_probe_claims(mod[2].path));
    rows[0] = pinned;
    (void)sh_modserve_scope_set(rows, 2, 1);
    CHECK(sh_modserve_inherit_available(mod[2].pname, 1));
    {
        sh_dt *t = sh_modserve_inherit_decl(mod[2].pname);
        CHECK(t && sh_dt_child(sh_dt_root(t), "class"));
        sh_dt_free(t);
    }
    CHECK(sh_modserve_lookup(mod[0].path, NULL) && sh_modserve_lookup(mod[2].path, NULL) && sh_modserve_lookup(neighbor[1].path, NULL));
    check_actor_play("mods/isolated/arachnotron", "idAI2", 0);
    rows[0] = hash;
    (void)sh_modserve_scope_set(rows, 2, 1);
    CHECK(!sh_modserve_probe_claims(mod[2].path));
    make_bundle(root, "mixed pack", "isolated", 'd', NULL, mod, 7, NULL);
    g_block_edits = NULL;
    hash64('d', hash);
    CHECK(sh_modserve_index_build(root) == 4);
    (void)sh_modserve_scope_set(rows, 3, 1);
    CHECK(open_text(mod[2].path, text, sizeof text) == 1 && !strcmp(text, mod[2].body));
    check_actor_play(mod[2].pname, "idAI2", 0);
    CHECK(!sh_modserve_level_hides(mod[2].pname) && !sh_modserve_level_hides(mod[4].pname));
    (void)sh_modserve_scope_set(rows, 2, 1);
    g_calls[0] = 0;
    CHECK(sh_modserve_plan_bundles(rows, 2, &p, &unknown) >= 6 && !unknown);
    CHECK(sh_modserve_plan_unvisited(&p) > 0 && sh_modserve_plan_run(&p, &ops, "repair") == p.count);
    CHECK(strstr(g_calls, "L:md6Def:mods/isolated/body.md6;") && strstr(g_calls, "L:entityDef:mods/isolated/arachnotron;"));
    check_actor_play("mods/isolated/arachnotron", "idAI2", 0);
    CHECK(open_text(mod[2].path, text, sizeof text) == 1 && !strcmp(text, mod[2].body));
    CHECK(sh_modserve_lookup(mod[3].path, NULL) && sh_modserve_lookup(neighbor[1].path, NULL));
    CHECK(open_text(CONDUCTOR, text, sizeof text) == 1 && strstr(text, "mods/isolated/arachnotron"));
    CHECK(open_text(mod[6].path, text, sizeof text) == 1 && strstr(text, "encounterToSpawn"));
    CHECK(!sh_modserve_root_lacks("isolated", mod[6].pname));
    CHECK(!sh_modserve_root_lacks("isolated", mod[2].pname));
    sh_modserve_plan_free(&p);
    sh_modserve_set_console(NULL);
    (void)sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(scope);
    sh_mb_set_stock_ops(NULL);
}

/* ------------------------------------------------------------------ first parse of a permanent decl (lane P52) */

/* The menu collectibles' unlockModel 'spidermastermind' is permanent (level 4), and the md6Def it names was created
 * by this map pass at level 1: as a decl created by reference (state 2) when the bundle arrived after boot, or parsed
 * through the provider before the Init promotion (state 0) when it was installed at boot. DeclSourceFind knows
 * neither decl, so the plan reaches the load. */
typedef struct pf_res { const char *type, *name; unsigned level, state; int parses; } pf_res;
static pf_res g_pf[2];
static int pf_source(void *c, const char *type, const char *name) { (void)c; (void)type; (void)name; return 0; }
static int pf_stock(void *c, const char *request) { (void)c; (void)request; return 1; }
static int pf_load(void *c, const char *type, const char *name, int persist, unsigned *state, unsigned *lifetime)
{
    int i;
    (void)c;
    for (i = 0; i < 2; ++i) {
        pf_res *r = &g_pf[i];
        if (_stricmp(r->type, type) || strcmp(r->name, name)) continue;
        /* As op_load decides it. */
        if (sh_modserve_load_left_to_engine(r->level, r->state, persist)) {
            *state = r->state;
            *lifetime = r->level;
            return SH_MODSERVE_LOAD_LEFT;
        }
        call_log(persist ? "P" : "L", type, name);
        r->state = 0;
        r->parses++;
        *state = r->state;
        *lifetime = r->level;
        return 1;
    }
    return 0;
}
static const sh_modserve_engine_ops g_pf_ops = { NULL, pf_source, fake_register, pf_load, pf_stock };

static void test_permanent_first_parse(void)
{
    char top[MAX_PATH], root[MAX_PATH], hash[65];
    char *slash;
    sh_modserve_plan p;
    const char *hashes[1];
    int unknown = 0, ready;
    static const fx_file files[] = {
        { "generated/decls/unlockmodel/mods/pfspider/spidermastermind.decl",
          "{\n\tedit = {\n\t\tunlockModel = \"mods/pfspider/spider_mastermind.md6\";\n\t}\n}\n",
          -1, "unlockModel", "mods/pfspider/spidermastermind", NULL, '1' },
        { "generated/decls/md6def/mods/pfspider/spider_mastermind.md6.decl",
          "{\n\tinit = {\n\t}\n}\n",
          -1, "md6Def", "mods/pfspider/spider_mastermind.md6", NULL, '2' },
    };

    int round;

    /* The decision: every permanent decl that has not failed, and only in a
     * pass that does not keep its decls. */
    CHECK(sh_modserve_load_left_to_engine(4, 0x02, 0) == 1);       /* created by reference */
    CHECK(sh_modserve_load_left_to_engine(4, 0xc2, 0) == 1);       /* upper state bits are not the parse */
    CHECK(sh_modserve_load_left_to_engine(4, 0x00, 0) == 1);       /* parsed (the second crash) */
    CHECK(sh_modserve_load_left_to_engine(4, 0x50, 0) == 1);
    CHECK(sh_modserve_load_left_to_engine(4, 0x01, 0) == 0);       /* failed or defaulted: not left to the engine */
    CHECK(sh_modserve_load_left_to_engine(4, 0x03, 0) == 0);
    CHECK(sh_modserve_load_left_to_engine(1, 0x00, 0) == 0);       /* map-scoped: purged with what it names */
    CHECK(sh_modserve_load_left_to_engine(1, 0x02, 0) == 0);
    CHECK(sh_modserve_load_left_to_engine(2, 0x00, 0) == 0);
    CHECK(sh_modserve_load_left_to_engine(4, 0x00, 1) == 0);       /* the editor pass keeps its closure */
    CHECK(sh_modserve_load_left_to_engine(4, 0x02, 1) == 0);

    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;

    /* Round 0: installed during a play hold (the unlockModel only referenced).
     * Round 1: installed before boot (the unlockModel parsed at boot). */
    for (round = 0; round < 2; ++round) {
        unsigned before = round ? 0x00 : 0x02;
        char digit = round ? '7' : '8';
        char line[400];
        _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\firstparse%d\\mods", top, round);
        mkdirs(root);
        g_bundle_extra = NULL;
        /* The second time the unlockModel is what the real bundle ships: a
         * pointer to the game's own bytes under the same name. */
        g_fx_restore = round ? "generated/decls/unlockmodel/mods/pfspider/spidermastermind.decl" : NULL;
        make_bundle(root, "pfspider folder", "pfspider", digit, NULL, files, 2, NULL);
        g_fx_restore = NULL;
        g_bundle_extra = NULL;
        hash64(digit, hash);
        hashes[0] = hash;
        CHECK(sh_modserve_index_build(root) == 1);
        sh_modserve_test_reset_registration();   /* a new session: nothing remembered as ready */
        /* The refresh and the early re-parse ask this before re-parsing a permanent decl. */
        CHECK(sh_modserve_is_restore("generated/decls/unlockmodel/mods/pfspider/spidermastermind.decl") == round);
        CHECK(sh_modserve_is_restore("generated/decls/md6def/mods/pfspider/spider_mastermind.md6.decl") == 0);
        CHECK(sh_modserve_is_restore("generated/decls/unlockmodel/nothing.decl") == 0);
        g_pf[0].type = "unlockModel"; g_pf[0].name = "mods/pfspider/spidermastermind";
        g_pf[0].level = 4; g_pf[0].state = before; g_pf[0].parses = 0;
        g_pf[1].type = "md6Def"; g_pf[1].name = "mods/pfspider/spider_mastermind.md6";
        g_pf[1].level = 1; g_pf[1].state = 0x00; g_pf[1].parses = 0;

        /* Round 1's unlockModel is a surface (the game's bytes at the game's name): no plan holds it at all. */
        CHECK(sh_modserve_plan_bundles(hashes, 1, &p, &unknown) == (round ? 1 : 2) && unknown == 0);
        CHECK((step_index(&p, "unlockModel", "mods/pfspider/spidermastermind") < 0) == round);
        log_clear();
        g_calls[0] = 0;
        ready = sh_modserve_plan_run(&p, &g_pf_ops, "map");
        CHECK(ready == (round ? 1 : 2));
        /* The map pass never parses the permanent collectible... */
        CHECK(g_pf[0].parses == 0 && g_pf[0].state == before && g_pf[0].level == 4);
        CHECK(!strstr(g_calls, "L:unlockModel:mods/pfspider/spidermastermind;") && (!round || !strstr(g_calls, "unlockModel")));
        _snprintf_s(line, sizeof line, _TRUNCATE, "map: unlockModel 'mods/pfspider/spidermastermind' (pfspider) left to the game: "
                    "permanent, %s (state 0x%02x lifetime 4); the provider serves these bytes whenever the game parses it",
                    round ? "already parsed" : "not parsed yet", before);
        CHECK(log_has(line) == !round);
        CHECK(!log_has("map: unlockModel 'mods/pfspider/spidermastermind' (pfspider) READY"));
        /* ...while the map-scoped md6Def is still loaded with the bundle's bytes. */
        CHECK(g_pf[1].parses == 1 &&
              strstr(g_calls, "L:md6Def:mods/pfspider/spider_mastermind.md6;"));
        CHECK(log_has("map: md6Def 'mods/pfspider/spider_mastermind.md6' (pfspider) READY: "
                      "state 0x00 lifetime 1"));
        /* The provider still serves the shadow for the game's own parse. */
        CHECK(sh_modserve_lookup("generated/decls/unlockmodel/mods/pfspider/spidermastermind.decl", NULL));
        sh_modserve_plan_free(&p);

        /* The next map load skips both quietly. */
        CHECK(sh_modserve_plan_bundles(hashes, 1, &p, &unknown) == (round ? 1 : 2));
        CHECK(sh_modserve_plan_unvisited(&p) == 0);
        log_clear();
        g_calls[0] = 0;
        ready = sh_modserve_plan_run(&p, &g_pf_ops, "map");
        CHECK(ready == (round ? 1 : 2) && g_calls[0] == 0 && g_pf[0].parses == 0 && g_pf[1].parses == 1);
        CHECK(!log_has("left to the game"));
        sh_modserve_plan_free(&p);
    }
}

/* ------------------------------------------------------------------ registration re-parses a held decl */

/* DeclRegisterFile re-parses an existing resource of the registered name on the spot (VK FUN_141559a30 ->
 * FUN_141561af0 -> DeclParseSource), and an unlockModel's model field is set by DeclFind(md6Def, name, create) at
 * the level the pass creates objects at. A map pass that re-parses a permanent unlockModel therefore binds it to a
 * level-1 md6Def that the START MISSION purge frees (the shell map load after Play faulted reading it, VK RVA
 * 0x33a130). This fake engine binds the same way, so the test fails if a pass that does not keep its decls
 * re-parses a permanent decl by registration. */
typedef struct hr_res {
    const char *type, *name;
    unsigned level, state;
    int held;              /* the engine has a resource of this name */
    int parses;
    unsigned bound_level;  /* the unlockModel: level of the md6Def it points at, 0 null */
} hr_res;
static hr_res g_hr[3];     /* 0 the unlockModel, 1 its md6Def, 2 a map-scoped animWeb */
static int hr_source(void *c, const char *type, const char *name) { (void)c; (void)type; (void)name; return 0; }
static int hr_stock(void *c, const char *request) { (void)c; (void)request; return 1; }
static hr_res *hr_find(const char *type, const char *name)
{
    int i;
    for (i = 0; i < 3; ++i)
        if (g_hr[i].type && !_stricmp(g_hr[i].type, type) && !strcmp(g_hr[i].name, name)) return &g_hr[i];
    return NULL;
}
static void hr_parse(hr_res *r)
{
    r->parses++;
    r->state = 0;
    /* The unlockModel's parse resolves its model through DeclFind(create). The
     * decl existence probe admits a name a bundle serves (sh_modserve_probe_claims),
     * so the md6Def is created then, at the level of the pass: 1 in a map pass. */
    if (r == &g_hr[0]) {
        if (!g_hr[1].held) { g_hr[1].held = 1; g_hr[1].level = 1; g_hr[1].state = 2; }
        r->bound_level = g_hr[1].level;
    }
}
static int hr_register(void *c, const char *type, const char *name, const char *reg)
{
    hr_res *r = hr_find(type, name);
    (void)c; (void)reg;
    call_log("R", type, name);
    if (r && r->held) hr_parse(r);            /* FUN_141559a30: an existing resource is re-parsed */
    return 1;
}
static int hr_load(void *c, const char *type, const char *name, int persist, unsigned *state, unsigned *lifetime)
{
    hr_res *r = hr_find(type, name);
    (void)c;
    if (!r) return 0;
    if (!r->held) { r->held = 1; r->level = 1; r->state = 2; }
    if (sh_modserve_load_left_to_engine(r->level, r->state, persist)) {
        *state = r->state;
        *lifetime = r->level;
        return SH_MODSERVE_LOAD_LEFT;
    }
    call_log("L", type, name);
    hr_parse(r);
    *state = r->state;
    *lifetime = r->level;
    return 1;
}
static int hr_held(void *c, const char *type, const char *name, unsigned *state, unsigned *lifetime)
{
    hr_res *r = hr_find(type, name);
    (void)c;
    *state = *lifetime = 0;
    if (!r || !r->held) return 0;
    *state = r->state;
    *lifetime = r->level;
    return 1;
}
static const sh_modserve_engine_ops g_hr_ops = { NULL, hr_source, hr_register, hr_load, hr_stock,
                                                 NULL, NULL, NULL, hr_held };
static const sh_modserve_engine_ops g_hr_ops_unaware = { NULL, hr_source, hr_register, hr_load, hr_stock };

static void hr_reset(unsigned unlock_level, unsigned unlock_state, int map_scoped_held)
{
    memset(g_hr, 0, sizeof g_hr);
    g_hr[0].type = "unlockModel"; g_hr[0].name = "mods/hrspider/spidermastermind";
    g_hr[0].level = unlock_level; g_hr[0].state = unlock_state; g_hr[0].held = 1;
    g_hr[1].type = "md6Def"; g_hr[1].name = "mods/hrspider/spider_mastermind.md6";
    g_hr[2].type = "animWeb"; g_hr[2].name = "mods/hrspider/airlock";
    g_hr[2].held = map_scoped_held; g_hr[2].level = 1; g_hr[2].state = 0;
    g_calls[0] = 0;
    sh_modserve_test_reset_registration();   /* a new session: nothing remembered as registered */
}

static void test_registration_reparse_of_held_permanent(void)
{
    char top[MAX_PATH], root[MAX_PATH], hash[65];
    char *slash;
    sh_modserve_plan p;
    const char *hashes[1];
    int unknown = 0, ready;
    static const fx_file files[] = {
        { "generated/decls/unlockmodel/mods/hrspider/spidermastermind.decl",
          "{\n\tedit = {\n\t\tunlockModel = \"mods/hrspider/spider_mastermind.md6\";\n\t}\n}\n",
          -1, "unlockModel", "mods/hrspider/spidermastermind", NULL, '1' },
        { "generated/decls/md6def/mods/hrspider/spider_mastermind.md6.decl",
          "{\n\tinit = {\n\t}\n}\n",
          -1, "md6Def", "mods/hrspider/spider_mastermind.md6", NULL, '2' },
        { "generated/decls/animweb/mods/hrspider/airlock.decl",
          "{\n}\n", -1, "animWeb", "mods/hrspider/airlock", NULL, '3' },
    };

    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\heldreparse\\mods", top);
    mkdirs(root);
    g_bundle_extra = NULL;
    /* The unlockModel carrying its own bytes (a surface, the game's bytes
     * under its name, is never planned at all). */
    g_fx_restore = NULL;
    make_bundle(root, "hrspider folder", "hrspider", '6', NULL, files, 3, NULL);
    g_fx_restore = NULL;
    g_bundle_extra = NULL;
    hash64('6', hash);
    hashes[0] = hash;
    CHECK(sh_modserve_index_build(root) == 1);

    /* The hazard itself, with an engine interface that cannot answer `held`: the
     * registration re-parses the permanent unlockModel and binds it to the md6Def
     * the pass created at level 1 (the live crash). */
    hr_reset(4, 0x00, 1);
    CHECK(sh_modserve_plan_bundles(hashes, 1, &p, &unknown) == 3 && unknown == 0);
    log_clear();
    (void)sh_modserve_plan_run(&p, &g_hr_ops_unaware, "map");
    CHECK(strstr(g_calls, "R:unlockModel:mods/hrspider/spidermastermind;") != NULL);
    CHECK(g_hr[0].parses == 1 && g_hr[0].bound_level == 1);
    sh_modserve_plan_free(&p);

    /* The fix: a map pass leaves the held permanent decl unregistered and unparsed. */
    hr_reset(4, 0x00, 1);
    CHECK(sh_modserve_plan_bundles(hashes, 1, &p, &unknown) == 3);
    log_clear();
    ready = sh_modserve_plan_run(&p, &g_hr_ops, "map");
    CHECK(ready == 3);
    CHECK(!strstr(g_calls, "R:unlockModel:mods/hrspider/spidermastermind;") && !strstr(g_calls, "L:unlockModel:mods/hrspider/spidermastermind;"));
    CHECK(g_hr[0].parses == 0 && g_hr[0].bound_level == 0 && g_hr[0].level == 4);
    CHECK(log_has("map: unlockModel 'mods/hrspider/spidermastermind' (hrspider) left to the game: permanent, already parsed "
                  "(state 0x00 lifetime 4); not registered by this pass, whose registration would re-parse it in place"));
    CHECK(!log_has("map: unlockModel 'mods/hrspider/spidermastermind' (hrspider) READY"));
    /* The md6Def, new to the engine, is registered and loaded (level 1). */
    CHECK(strstr(g_calls, "R:md6Def:mods/hrspider/spider_mastermind.md6;") != NULL);
    CHECK(g_hr[1].held && g_hr[1].level == 1);
    /* A held map-scoped decl is still registered: what it binds dies with it. */
    CHECK(strstr(g_calls, "R:animWeb:mods/hrspider/airlock;") != NULL && g_hr[2].parses >= 1);
    /* The provider still serves the shadow for the game's own parse. */
    CHECK(sh_modserve_lookup("generated/decls/unlockmodel/mods/hrspider/spidermastermind.decl", NULL));
    sh_modserve_plan_free(&p);

    /* The next map load asks again (nothing was remembered as registered) and leaves it again. */
    CHECK(sh_modserve_plan_bundles(hashes, 1, &p, &unknown) == 3);
    log_clear();
    g_calls[0] = 0;
    ready = sh_modserve_plan_run(&p, &g_hr_ops, "map");
    CHECK(ready == 3 && g_hr[0].parses == 0 && !strstr(g_calls, "unlockModel"));
    sh_modserve_plan_free(&p);

    /* Created by reference but never parsed (state 2): the same. */
    hr_reset(4, 0x02, 0);
    CHECK(sh_modserve_plan_bundles(hashes, 1, &p, &unknown) == 3);
    log_clear();
    ready = sh_modserve_plan_run(&p, &g_hr_ops, "map");
    CHECK(ready == 3 && g_hr[0].parses == 0);
    CHECK(log_has("map: unlockModel 'mods/hrspider/spidermastermind' (hrspider) left to the game: permanent, not parsed yet "
                  "(state 0x02 lifetime 4); not registered by this pass"));
    /* Not held before: the animWeb is registered (and then loaded at level 1). */
    CHECK(strstr(g_calls, "R:animWeb:mods/hrspider/airlock;") != NULL);
    sh_modserve_plan_free(&p);

    /* A permanent decl whose parse failed is registered. */
    hr_reset(4, 0x01, 0);
    CHECK(sh_modserve_plan_bundles(hashes, 1, &p, &unknown) == 3);
    log_clear();
    (void)sh_modserve_plan_run(&p, &g_hr_ops, "map");
    CHECK(strstr(g_calls, "R:unlockModel:mods/hrspider/spidermastermind;") != NULL);
    sh_modserve_plan_free(&p);

    /* A map-scoped unlockModel (level 1) is registered too: it is purged with what it names. */
    hr_reset(1, 0x00, 0);
    CHECK(sh_modserve_plan_bundles(hashes, 1, &p, &unknown) == 3);
    log_clear();
    (void)sh_modserve_plan_run(&p, &g_hr_ops, "map");
    CHECK(strstr(g_calls, "R:unlockModel:mods/hrspider/spidermastermind;") != NULL);
    sh_modserve_plan_free(&p);
    sh_modserve_test_reset_registration();
}

/* sh_modserve_each_bundle_extra: admitted bundles with an extra object only,
 * root folders before compositions, then by salt, then by folder. */
static char g_extra_seen[1024];
static void collect_extra(void *c, const char *id, const char *hash, int place, const char *extra)
{
    (void)c;
    CHECK(hash && strlen(hash) == 64);
    CHECK(extra && extra[0] == '{' && strstr(extra, "\"strings\""));
    _snprintf_s(g_extra_seen + strlen(g_extra_seen), sizeof g_extra_seen - strlen(g_extra_seen), _TRUNCATE,
                "%s%s;", id, place ? "(place)" : "");
}

static void test_bundle_extra(void)
{
    static const fx_file z[] = { { "generated/decls/entitydef/mods/zedmod00/a.decl", "x", -1, "entityDef", "mods/zedmod00/a", NULL, '1' } };
    static const fx_file a1[] = { { "generated/decls/entitydef/mods/abemod00/a1.decl", "x", -1, "entityDef", "mods/abemod00/a1", NULL, '2' } };
    static const fx_file a2[] = { { "generated/decls/entitydef/mods/abemod00/a2.decl", "x", -1, "entityDef", "mods/abemod00/a2", NULL, '3' } };
    static const fx_file bad[] = { { "generated/decls/entitydef/mods/badsize0/a.decl", "x", 99, "entityDef", "mods/badsize0/a", NULL, '4' } };
    static const fx_file plain[] = { { "generated/decls/entitydef/mods/plainmod/a.decl", "x", -1, "entityDef", "mods/plainmod/a", NULL, '5' } };
    static const fx_file old[] = { { "generated/decls/entitydef/mods/aaaold00/a.decl", "x", -1, "entityDef", "mods/aaaold00/a", NULL, '6' } };
    char top[MAX_PATH], mods[MAX_PATH], *slash;
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\extra_mods", top);
    mkdirs(mods);
    g_bundle_extra = "\"strings\": {\"en\": {\"zed_name\": \"Zed\"}},";
    make_bundle(mods, "zedmod00", "zedmod00", '7', NULL, z, 1, NULL);
    g_bundle_extra = "\"strings\": {\"en\": {\"abe_name\": \"Abe 2\"}},";
    make_bundle(mods, "abemod00", "abemod00", '8', NULL, a2, 1, NULL);
    g_bundle_extra = "\"hud\": {}, \"strings\": {\"en\": {\"abe_name\": \"Abe 1\"}},";
    make_bundle(mt_cache_dir(mods), "content\\served\\9999999999999999999999999999999999999999999999999999999999999999", "abemod00", '9', NULL, a1, 1, NULL);
    g_bundle_extra = "\"strings\": {\"en\": {\"bad_name\": \"Bad\"}},";
    make_bundle(mods, "badsize0", "badsize0", '0', NULL, bad, 1, NULL);
    g_bundle_extra = "\"strings\": {\"en\": {\"old_name\": \"Old\"}},";
    make_bundle(mt_cache_dir(mods), "content\\served\\ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "aaaold00", 'f', NULL, old, 1, NULL);
    g_bundle_extra = NULL;
    make_bundle(mods, "plainmod", "plainmod", 'e', NULL, plain, 1, NULL);
    CHECK(sh_modserve_index_build(mods) == 5);
    g_extra_seen[0] = 0;
    CHECK(sh_modserve_each_bundle_extra(collect_extra, NULL) == 4);
    /* Root folders first, then compositions; by salt, then folder. */
    CHECK(!strcmp(g_extra_seen, "abemod00;zedmod00;aaaold00(place);abemod00(place);"));
    if (strcmp(g_extra_seen, "abemod00;zedmod00;aaaold00(place);abemod00(place);"))
        fprintf(stderr, "bundle extra order: %s\n", g_extra_seen);
}

static void remove_tree_w(const wchar_t *dir)
{
    wchar_t pattern[MAX_PATH], path[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    _snwprintf_s(pattern, MAX_PATH, _TRUNCATE, L"%s\\*", dir);
    h = FindFirstFileW(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s\\%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree_w(path);
            else DeleteFileW(path);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir);
}

static void remove_tree(const char *dir)
{
    wchar_t w[MAX_PATH];
    fx_wide(dir, w, MAX_PATH);
    if (w[0]) remove_tree_w(w);
}

/* ------------------------------------------------------------------ map scope */

#define SC_COOP   "generated/decls/entitydef/player/coop.decl"
#define SC_IMAGE  "generated/image/models/hands/arms.bimage"
#define SC_SET    "generated/decls/snapeditorsettings/default.decl"
#define SC_ROWDEF "generated/decls/entitydef/monster/hellknight.decl"
#define SC_ROW    "generated/decls/snapeditorentitydef/mods/rrows000/knight.decl"
#define SC_NEW    "generated/decls/entitydef/mods/nnames00/thing.decl"
#define SC_DECL   "generated/decls/entitydef/monster/revenant.decl"
#define SC_MAPED  "generated/decls/snapeditorsettings/other.decl"

typedef struct scope_seen { char order[2048]; } scope_seen;
static int scope_refresh(void *context, const sh_modserve_refresh_item *it)
{
    scope_seen *s = (scope_seen *)context;
    size_t at = strlen(s->order);
    _snprintf_s(s->order + at, sizeof s->order - at, _TRUNCATE, "%s:%s:gone=%d:gates=%d;", it->bundle_id, it->name, it->gone,
                it->gates_live);
    return it->gates_live ? 1 : 0;   /* as the engine: a gated change waits */
}

/* Two layers: a map serves the bundles it declares by hash, then the game. An undeclared bundle offers its names in
 * the editor and with no map open, never its shadows, and serves nothing in Play; a mod.json "scope" does not
 * choose, and editor-time content serves in every map. */
static void test_scope(void)
{
    static const fx_file hands[] = {
        { SC_COOP, "entityDef coop { hands }", -1, "entityDef", "player/coop", NULL, '1' },
        { SC_IMAGE, "ARMS", -1, "image", "models/hands/arms", NULL, '2' },
    };
    static const fx_file editor[] = { { SC_SET, "settings {}", -1, "snapEditorSettings", "default", NULL, '3' } };
    static const fx_file declared[] = { { SC_DECL, "entityDef rev {}", -1, "entityDef", "monster/revenant", NULL, '4' } };
    static const fx_file maped[] = { { SC_MAPED, "settings {}", -1, "snapEditorSettings", "other", NULL, '5' } };
    static const fx_file rows[] = {
        { SC_ROWDEF, "entityDef hk {}", -1, "entityDef", "monster/hellknight", NULL, '6' },
        { SC_ROW, "{ entityDef \"monster/hellknight\" }", -1, "snapEditorEntityDef", "mods/rrows000/knight", NULL, '7' },
    };
    static const fx_file names[] = { { SC_NEW, "entityDef t {}", -1, "entityDef", "mods/nnames00/thing", NULL, '8' } };
    char top[MAX_PATH], root[MAX_PATH], h_hands[65], h_rows[65], h_maped[65], h_none[65];
    const char *list[2];
    char *slash;
    sh_modserve_gates r;
    sh_modserve_scope_info si;
    scope_seen seen;
    sh_modserve_diff d;
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\scope\\mods", top);
    mkdirs(root);
    g_bundle_extra = "\"requirements\": {\"cvars\": {\"r_fancy\": true}, \"commands\": {\"activate\": [\"echo hands on\"], "
                     "\"deactivate\": [\"echo hands off\"]}},\n  ";
    make_bundle(root, "ahands00", "ahands00", '1', "\"" SC_COOP "\", \"" SC_IMAGE "\"", hands, 2, "{\"installedAt\": 100}");
    hash64('1', h_hands);
    g_bundle_extra = NULL;
    make_bundle(root, "eeditor0", "eeditor0", '2', "\"" SC_SET "\"", editor, 1, "{\"installedAt\": 110}");
    make_bundle(root, "ddeclare", "ddeclare", '3', "\"" SC_DECL "\"", declared, 1, "{\"installedAt\": 120}");
    make_bundle(root, "meditor0", "meditor0", '4', "\"" SC_MAPED "\"", maped, 1, "{\"installedAt\": 130}");
    hash64('4', h_maped);
    g_bundle_extra = "\"requirements\": {\"cvars\": {\"g_label\": \"knights\"}},\n  ";
    make_bundle(root, "rrows000", "rrows000", '5', "\"" SC_ROWDEF "\"", rows, 2, "{\"installedAt\": 140}");
    hash64('5', h_rows);
    g_bundle_extra = NULL;
    make_bundle(root, "nnames00", "nnames00", '6', NULL, names, 1, "{\"installedAt\": 150}");
    hash64('9', h_none);

    printf("-- map scope: a map serves the bundles it declares, then the game\n");
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    sh_modserve_scope_enable(0);
    log_clear();
    CHECK(sh_modserve_index_build(root) == 6);
    /* The new shadows this table brings are pending as at any rescan: settle them first. */
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    /* Off: everything serves. */
    CHECK(sh_modserve_lookup(SC_COOP, NULL) && sh_modserve_lookup(SC_IMAGE, NULL) && sh_modserve_lookup(SC_MAPED, NULL));
    CHECK(log_has("MODS: scope: eeditor0 shadows editor-time content (" SC_SET "); its editor tweaks serve in every map"));
    CHECK(log_has("MODS: scope: meditor0 shadows editor-time content (" SC_MAPED "); its editor tweaks serve in every map"));
    CHECK(log_count("MODS: scope:") == 2);
    g_report[0] = 0;
    sh_modserve_scope_report(report_line, NULL);
    CHECK(strstr(g_report, "scope: map scope is off; every bundle serves in every map\n") != NULL);
    CHECK(!sh_modserve_scope_relevant());

    /* On, no map open: undeclared shadows are withdrawn, names and
     * editor-time content serve. */
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_scope_enabled() && !sh_modserve_scope_map_open() && sh_modserve_scope_relevant());
    CHECK(sh_modserve_inherit_available("mods/nnames00/thing", 0));
    CHECK(!sh_modserve_inherit_available("mods/nnames00/thing", 1));
    CHECK(!sh_modserve_lookup(SC_COOP, NULL) && !sh_modserve_lookup(SC_IMAGE, NULL) && !sh_modserve_lookup(SC_ROWDEF, NULL));
    CHECK(!sh_modserve_lookup(SC_DECL, NULL));
    CHECK(sh_modserve_lookup_indexed(SC_COOP, NULL) == 1);
    {
        unsigned char *bytes = NULL;
        size_t len = 0;
        CHECK(sh_modserve_open(SC_COOP, &bytes, &len) == 0 && !bytes);
        CHECK(sh_modserve_probe_claims(SC_COOP) == 0);
    }
    CHECK(sh_modserve_lookup(SC_SET, NULL) && sh_modserve_lookup(SC_MAPED, NULL) && sh_modserve_lookup(SC_NEW, NULL) &&
          sh_modserve_lookup(SC_ROW, NULL));
    /* The engine is told to read the game's bytes again: gone, no gate. */
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    CHECK(strstr(seen.order, "ahands00:player/coop:gone=1:gates=1;") && strstr(seen.order, "ahands00:models/hands/arms:gone=1:gates=1;"));
    CHECK(strstr(seen.order, "rrows000:monster/hellknight:gone=1") && strstr(seen.order, "ddeclare:monster/revenant:gone=1"));
    CHECK(!strstr(seen.order, "eeditor0") && !strstr(seen.order, "meditor0") && !strstr(seen.order, "nnames00"));
    sh_modserve_last_diff(&d);
    CHECK(d.pending == 0);
    /* No early-decl offer for a withdrawn shadow. */
    {
        unopened_seen u;
        memset(&u, 0, sizeof u);
        sh_modserve_each_unopened_shadow(unopened_visit, &u);
        CHECK(!strstr(u.order, "player/coop"));
    }
    /* No map: no undeclared bundle's requirement applies: ahands00's is not live, and rrows000's row registers without
     * its own (g_label stays the game's). */
    CHECK(sh_modserve_requirements_apply(&g_gates, "hub", &r) == 0 && r.commands == 0 && !strcmp(g_text_val[1], "0") &&
          !strcmp(g_text_val[3], ""));
    CHECK(sh_modserve_bundle_scope(h_rows, &si) && !si.listed && si.requirements && !si.requirements_live);
    {
        /* its row is not held back for that: the editor's pass registers it, and nothing is blocked */
        sh_modserve_plan p;
        gates_reset(1, 1, SH_MODSERVE_GATE_SET);
        CHECK(sh_modserve_plan_editor(&p) >= 1 && step_index(&p, "snapEditorEntityDef", "mods/rrows000/knight") >= 0);
        CHECK(sh_modserve_plan_run_gated(&p, &g_ev, &g_gates_nodrain, "editor", &r) >= 1 && p.blocked == 0);
        CHECK(p.steps[step_index(&p, "snapEditorEntityDef", "mods/rrows000/knight")].ready == 1);
        sh_modserve_plan_free(&p);
    }
    CHECK(sh_modserve_bundle_scope(h_hands, &si) && si.scope == SH_MODSERVE_SCOPE_MAP && !si.listed && !si.shadows_live &&
          si.shadows == 2 && si.requirements && !si.requirements_live && si.rank == -1 && !si.inert && si.newest);
    g_report[0] = 0;
    sh_modserve_scope_report(report_line, NULL);
    CHECK(strstr(g_report, "scope: ahands00 (0 names, 2 shadows, 0 surfaces, requirements): not declared "
                           "(no map is open): its names serve for the Toybox and its surfaces serve; its shadows do not; its "
                           "requirements apply only in maps that use it\n") != NULL);
    CHECK(strstr(g_report, "scope: eeditor0 (0 names, 1 shadow, 0 surfaces): editor-time content ("
                           SC_SET "): its editor tweaks serve in every map; the rest only in maps that declare it\n") != NULL);
    CHECK(strstr(g_report, "scope: nnames00 (1 name, 0 shadows, 0 surfaces): not declared (no map is "
                           "open): its names serve for the Toybox") != NULL);
    CHECK(strstr(g_report, "scope: rrows000 (1 name, 1 shadow, 0 surfaces, requirements): not declared "
                           "(no map is open): its names serve for the Toybox and its surfaces serve; its shadows do not; its "
                           "requirements apply only in maps that use it\n") != NULL);
    CHECK(strstr(g_report, "serving: 0 path(s) from mods the open map uses, ") != NULL);

    /* A map that declares nothing, in the editor: the same layers. */
    CHECK(sh_modserve_scope_set(NULL, 0, 1) == 0);
    CHECK(sh_modserve_scope_map_open() && !sh_modserve_lookup(SC_ROWDEF, NULL) && sh_modserve_lookup(SC_NEW, NULL));
    g_events[0] = 0;
    CHECK(sh_modserve_requirements_apply(&g_gates, "map", &r) == 0 && !strcmp(g_text_val[3], "") && !strcmp(g_text_val[1], "0"));
    CHECK(ev_first("C:echo hands on") < 0);
    /* Its Play: the same, so the editor and the map's Play agree (the editor keeps a Toybox mod's requirements live
     * only for a map that uses it). */
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) > 0);
    CHECK(sh_modserve_requirements_apply(&g_gates, "play", &r) >= 0 && !strcmp(g_text_val[3], ""));
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR) > 0);
    CHECK(sh_modserve_requirements_apply(&g_gates, "editor", &r) >= 0 && !strcmp(g_text_val[3], ""));
    {
        /* The map places the row's object, so it declares rrows000: its requirement applies, and the row the
         * editor read without it is offered to be read again (first opened while not live). */
        unsigned char *bytes = NULL;
        size_t n = 0;
        unopened_seen u;
        const char *one[1];
        CHECK(sh_modserve_open(SC_ROW, &bytes, &n) == 1);   /* the editor reads the row without the requirement */
        HeapFree(GetProcessHeap(), 0, bytes);
        one[0] = h_rows;
        CHECK(sh_modserve_scope_set(one, 1, 1) >= 1);
        CHECK(sh_modserve_requirements_apply(&g_gates, "editor", &r) >= 0 && !strcmp(g_text_val[3], "knights"));
        memset(&u, 0, sizeof u);
        (void)sh_modserve_each_unopened_shadow(unopened_visit, &u);
        CHECK(strstr(u.order, "snapEditorEntityDef:mods/rrows000/knight:rrows000;") != NULL);
        CHECK(sh_modserve_scope_set(NULL, 0, 1) >= 1);
        CHECK(sh_modserve_requirements_apply(&g_gates, "editor", &r) >= 0 && !strcmp(g_text_val[3], ""));
    }
    g_report[0] = 0;
    sh_modserve_scope_report(report_line, NULL);
    CHECK(strstr(g_report, "scope: ahands00 (0 names, 2 shadows, 0 surfaces, requirements): not declared "
                           "by the open map: its names serve") != NULL);

    /* The map declares ahands00 (its row's hash): its shadows serve, marked to be re-parsed and reloaded. */
    list[0] = h_hands;
    CHECK(sh_modserve_scope_set(list, 1, 1) == 1);
    CHECK(sh_modserve_lookup(SC_COOP, NULL) && sh_modserve_lookup(SC_IMAGE, NULL));
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    CHECK(strstr(seen.order, "ahands00:player/coop:gone=0:gates=0;") != NULL);   /* waits for its gate */
    g_events[0] = 0;
    log_clear();
    CHECK(sh_modserve_requirements_apply(&g_gates, "map load", &r) == 1 && !strcmp(g_text_val[1], "1"));
    CHECK(ev_first("S:r_fancy=1") >= 0 && ev_first("C:echo hands on") > ev_first("S:r_fancy=1"));
    CHECK(log_has("MODS: requirements: ahands00: command \"echo hands on\""));
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    CHECK(strstr(seen.order, "ahands00:player/coop:gone=0:gates=1;") && strstr(seen.order, "ahands00:models/hands/arms:gone=0:gates=1;"));
    CHECK(sh_modserve_bundle_scope(h_hands, &si) && si.listed && si.rank == 0 && si.shadows_live && si.requirements_live);
    g_report[0] = 0;
    sh_modserve_scope_report(report_line, NULL);
    CHECK(strstr(g_report, "scope: ahands00 (0 names, 2 shadows, 0 surfaces, requirements): declared by "
                           "the open map (row 1): serves everything it carries\n") != NULL);
    /* The same listing again changes nothing. */
    CHECK(sh_modserve_scope_set(list, 1, 1) == 0);
    /* A rescan keeps the listing: the new table serves it at once, nothing pending. */
    CHECK(sh_modserve_index_rescan() == 6 && sh_modserve_lookup(SC_COOP, NULL));
    sh_modserve_last_diff(&d);
    CHECK(d.pending == 0);
    /* A map that declares nothing: the bundle's shadow is withdrawn. */
    CHECK(sh_modserve_scope_set(NULL, 0, 1) == 1 && !sh_modserve_lookup(SC_COOP, NULL));
    list[0] = h_hands;
    CHECK(sh_modserve_scope_set(list, 1, 1) == 1 && sh_modserve_lookup(SC_COOP, NULL));
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    /* The build a map-level row is rewritten to: a local row (the author's own map) follows the root folder; a pinned
     * row never resolves to a local folder. */
    {
        sh_modserve_bundle_ref ref;
        sh_modmanifest_row row;
        memset(&row, 0, sizeof row);
        strcpy_s(row.salt, sizeof row.salt, "ahands00");
        strcpy_s(row.build, sizeof row.build, h_hands);
        CHECK(sh_modserve_row_build(&row, &ref) && !strcmp(ref.hash, h_hands));
        strcpy_s(row.build, sizeof row.build, h_none);
        CHECK(sh_modserve_row_build(&row, &ref) && !strcmp(ref.hash, h_hands));   /* a local row follows the root's build */
        row.pinned = 1;
        CHECK(!sh_modserve_row_build(&row, &ref));   /* a pinned row is its composition only: none is installed */
        strcpy_s(row.build, sizeof row.build, h_hands);
        CHECK(!sh_modserve_row_build(&row, &ref));   /* the root's build at that very hash never stands in */
        row.pinned = 0;
        strcpy_s(row.salt, sizeof row.salt, "rrows000");
        strcpy_s(row.build, sizeof row.build, h_rows);
        CHECK(sh_modserve_row_build(&row, &ref) && !strcmp(ref.id, "rrows000"));
        strcpy_s(row.salt, sizeof row.salt, "nobody.h");
        CHECK(!sh_modserve_row_build(&row, &ref));
    }

    /* Play: the undeclared bundles serve nothing, the declared one all it carries. */
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) >= 2);
    CHECK(sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY);
    CHECK(sh_modserve_lookup(SC_COOP, NULL) && !sh_modserve_lookup(SC_NEW, NULL) && !sh_modserve_lookup(SC_ROW, NULL));
    CHECK(sh_modserve_lookup(SC_SET, NULL));   /* editor-time content serves */
    CHECK(sh_modserve_bundle_scope(h_rows, &si) && si.play && !si.names_live);
    g_report[0] = 0;
    sh_modserve_scope_report(report_line, NULL);
    CHECK(strstr(g_report, "scope: nnames00 (1 name, 0 shadows, 0 surfaces): not declared by the map "
                           "being played: serves nothing\n") != NULL);
    /* A withdrawn name is not re-read: the engine keeps what it parsed. */
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    CHECK(!strstr(seen.order, "nnames00") && !strstr(seen.order, "rrows000"));
    /* Back in the editor: the names serve again, nothing to re-read (the same bytes). */
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR) >= 2 && sh_modserve_lookup(SC_NEW, NULL));
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    CHECK(!strstr(seen.order, "nnames00"));
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR) == 0);

    /* The map closes (the hub): the hands' deactivate line runs and r_fancy
     * is restored; g_label stays, rrows000' row is in the palette. */
    g_events[0] = 0;
    CHECK(sh_modserve_scope_set(NULL, 0, 0) == 1);
    CHECK(!sh_modserve_lookup(SC_COOP, NULL) && !sh_modserve_scope_map_open());
    CHECK(sh_modserve_requirements_apply(&g_gates, "map exit", &r) >= 0);
    CHECK(ev_first("C:echo hands off") >= 0 && !strcmp(g_text_val[1], "0") && !strcmp(g_text_val[3], ""));
    (void)h_maped;

    /* A level load sees an installed mod's names only when its map declares the mod: the engine keeps what the editor
     * registered, and a level load templates every entityDef it holds (level_templates.h). */
    printf("-- map scope: a level load sees only the mods its map declares\n");
    {
        char h_names[65];
        const char *one[1];
        hash64('6', h_names);
        one[0] = h_names;
        CHECK(sh_modserve_level_hides("mods/nnames00/thing") == 1 && sh_modserve_level_hides("mods/NNAMES00/other") == 1);
        /* an editor tweak shadows a stock name; a name under the tweak bundle's own salt is game content */
        CHECK(sh_modserve_level_hides("mods/eeditor0/thing") == 1);
        CHECK(!sh_modserve_level_hides("mods/zzzzzzzz/thing") && !sh_modserve_level_hides("ai/demon/imp") &&
              !sh_modserve_level_hides("mods/nnames00") && !sh_modserve_level_hides(NULL));
        CHECK(sh_modserve_scope_set(one, 1, 1) >= 1 && !sh_modserve_level_hides("mods/nnames00/thing"));
        CHECK(sh_modserve_level_hides("mods/rrows000/knight") == 1);
        CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) >= 0 && !sh_modserve_level_hides("mods/nnames00/thing") &&
              sh_modserve_level_hides("mods/rrows000/knight") == 1);
        CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR) >= 0);
        CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 1 && sh_modserve_level_hides("mods/nnames00/thing") == 1);
        sh_modserve_scope_enable(0);
        CHECK(!sh_modserve_level_hides("mods/nnames00/thing"));
    }

    sh_modserve_scope_enable(0);
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
}

/* A shadow path is served by the provider the open map declares, by hash, also when the static winner is another
 * (two installs of the same bytes); among several declared providers with different bytes the map's row order
 * decides, never the install. */
static void test_scope_providers(void)
{
    static const fx_file bare[] = { { SC_COOP, "entityDef coop { bare }", -1, "entityDef", "player/coop", NULL, '9' } };
    static const fx_file one[] = { { SC_DECL, "entityDef rev { one }", -1, "entityDef", "monster/revenant", NULL, 'a' } };
    static const fx_file two[] = { { SC_DECL, "entityDef rev { two! }", -1, "entityDef", "monster/revenant", NULL, 'b' } };
    char top[MAX_PATH], root[MAX_PATH], h_req[65], h_bare[65], h_one[65], h_two[65];
    const char *list[2];
    char *slash;
    sh_modserve_hit hit;
    sh_modserve_gates r;
    sh_modserve_scope_info si;
    sh_modserve_conflict ci;
    scope_seen seen;
    unsigned char *bytes = NULL;
    size_t len = 0;
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\scope2\\mods", top);
    mkdirs(root);
    g_bundle_extra = "\"requirements\": {\"cvars\": {\"r_fancy\": true}},\n  ";
    make_bundle(root, "abare000", "abare000", 'c', "\"" SC_COOP "\"", bare, 1, "{\"installedAt\": 100}");
    hash64('c', h_bare);
    make_bundle(root, "breq0000", "breq0000", 'd', "\"" SC_COOP "\"", bare, 1, "{\"installedAt\": 200}");
    hash64('d', h_req);
    g_bundle_extra = NULL;
    make_bundle(root, "xone0000", "xone0000", 'e', "\"" SC_DECL "\"", one, 1, "{\"installedAt\": 100}");
    hash64('e', h_one);
    make_bundle(root, "ytwo0000", "ytwo0000", 'f', "\"" SC_DECL "\"", two, 1, "{\"installedAt\": 200}");
    hash64('f', h_two);

    printf("-- map scope: a shadow path is served by the provider the open map declares\n");
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    sh_modserve_scope_enable(0);
    CHECK(sh_modserve_index_build(root) == 4);
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_scope_set(NULL, 0, 1) >= 0);
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    CHECK(!sh_modserve_lookup(SC_COOP, NULL) && !sh_modserve_lookup(SC_DECL, NULL));
    CHECK(sh_modserve_lookup_indexed(SC_COOP, &hit) && !strcmp(hit.bundle_id, "abare000"));   /* the static winner */
    CHECK(sh_modserve_conflict_info(SC_DECL, &ci) && ci.game && !strcmp(ci.served_id, "xone0000"));

    /* Only breq0000 is declared (alex.bare-hands-req attached, alex.bare-hands not): its copy serves, re-parsed. */
    list[0] = h_req;
    CHECK(sh_modserve_scope_set(list, 1, 1) == 1);
    CHECK(sh_modserve_lookup(SC_COOP, &hit) && !strcmp(hit.bundle_id, "breq0000") && strstr(hit.disk_path, "breq0000") != NULL);
    CHECK(sh_modserve_open(SC_COOP, &bytes, &len) == 1 && len == strlen("entityDef coop { bare }") &&
          !memcmp(bytes, "entityDef coop { bare }", len));
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    CHECK(sh_modserve_probe_claims(SC_COOP) == 1);
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    CHECK(strstr(seen.order, "breq0000:player/coop:gone=0") != NULL);
    CHECK(sh_modserve_bundle_scope(h_req, &si) && si.shadows == 1 && si.shadows_live);
    g_report[0] = 0;
    sh_modserve_scope_report(report_line, NULL);
    CHECK(strstr(g_report, "scope: breq0000 (0 names, 1 shadow, 0 surfaces, requirements): declared by the "
                           "open map (row 1): serves everything it carries\n") != NULL);
    CHECK(!strstr(g_report, "serving: " SC_COOP ": ") &&
          strstr(g_report, "serving: 1 path(s) several mods carry with the same bytes; one copy is used when any of them may be\n"));
    CHECK(strstr(g_report, "serving: " SC_DECL ": the game (no mod the map uses provides it); not used: xone0000, "
                           "ytwo0000\n") != NULL);
    CHECK(sh_modserve_requirements_apply(&g_gates, "map", &r) == 1 && !strcmp(g_text_val[1], "1"));
    g_report[0] = 0;
    sh_modserve_requirements_report(report_line, NULL);
    CHECK(strstr(g_report, "requirements: breq0000: cvar r_fancy=1: live\n") != NULL);
    /* abare000 asks the same value but the map does not declare it: not live for it. */
    CHECK(strstr(g_report, "requirements: abare000: cvar r_fancy=1: not active for this map (the open map does not use it; "
                           "the cvar has this value because breq0000 asks it)\n") != NULL);
    CHECK(!strstr(g_report, "abare000: cvar r_fancy=1: live"));
    /* Its gate goes live: the re-parse that waited for it runs. */
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    CHECK(strstr(seen.order, "breq0000:player/coop:gone=0:gates=1;") != NULL);

    /* Moving the declaration to the other copy of the same bytes changes nothing the engine holds. */
    list[0] = h_bare;
    CHECK(sh_modserve_scope_set(list, 1, 1) == 2);
    CHECK(sh_modserve_lookup(SC_COOP, &hit) && !strcmp(hit.bundle_id, "abare000"));
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    CHECK(!strstr(seen.order, "player/coop"));

    /* Different bytes: the declared provider's own file serves. */
    list[0] = h_one;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 1);
    CHECK(sh_modserve_lookup(SC_DECL, &hit) && !strcmp(hit.bundle_id, "xone0000"));
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    CHECK(strstr(seen.order, "xone0000:monster/revenant:gone=0") && strstr(seen.order, "abare000:player/coop:gone=1"));
    /* Both declared: the first of the map's rows, whatever was installed last. */
    list[0] = h_one; list[1] = h_two;
    CHECK(sh_modserve_scope_set(list, 2, 1) >= 1);
    CHECK(sh_modserve_lookup(SC_DECL, &hit) && !strcmp(hit.bundle_id, "xone0000"));
    CHECK(sh_modserve_conflict_info(SC_DECL, &ci) && !ci.game && !strcmp(ci.served_id, "xone0000") &&
          !strcmp(ci.reason, "the first of the map's rows"));
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    CHECK(!strstr(seen.order, "monster/revenant"));   /* the same bytes: not read again */
    {
        /* The map's own choice between the mods that replace the file decides before its rows; a choice naming a
         * mod that does not provide it, and no choice, leave the first row's. */
        const char *slot[1] = { "binary/" SC_DECL }, *key[1] = { "ytwo0000" };
        char got[80];
        long rev = sh_modserve_scope_choice_revision();
        CHECK(sh_modserve_scope_set_choices(slot, key, 1, 1) >= 0 && sh_modserve_scope_choice_revision() != rev);
        CHECK(sh_modserve_scope_choice("binary/" SC_DECL, got, sizeof got) && !strcmp(got, "ytwo0000"));
        CHECK(!sh_modserve_scope_choice("hook/camera", got, sizeof got) && !got[0]);
        CHECK(sh_modserve_lookup(SC_DECL, &hit) && !strcmp(hit.bundle_id, "ytwo0000"));
        CHECK(sh_modserve_conflict_info(SC_DECL, &ci) && !strcmp(ci.served_id, "ytwo0000") &&
              !strcmp(ci.reason, "the mod this map chose"));
        key[0] = "nobody00";
        CHECK(sh_modserve_scope_set_choices(slot, key, 1, 1) >= 0);
        CHECK(sh_modserve_lookup(SC_DECL, &hit) && !strcmp(hit.bundle_id, "xone0000"));
        (void)sh_modserve_scope_set_choices(NULL, NULL, 0, 1);
        CHECK(sh_modserve_lookup(SC_DECL, &hit) && !strcmp(hit.bundle_id, "xone0000"));
    }
    list[0] = h_two; list[1] = h_one;
    CHECK(sh_modserve_scope_set(list, 2, 1) >= 1);
    CHECK(sh_modserve_lookup(SC_DECL, &hit) && !strcmp(hit.bundle_id, "ytwo0000"));
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    CHECK(strstr(seen.order, "ytwo0000:monster/revenant:gone=0") != NULL);   /* other bytes: read again */
    CHECK(sh_modserve_scope_set(NULL, 0, 1) >= 1 && !sh_modserve_lookup(SC_DECL, NULL));

    /* The requirement lines after the map stops using the mods, then after it closes. */
    CHECK(sh_modserve_requirements_apply(&g_gates, "map", &r) == 0 && !strcmp(g_text_val[1], "0"));
    g_report[0] = 0;
    sh_modserve_requirements_report(report_line, NULL);
    CHECK(strstr(g_report, "requirements: breq0000: cvar r_fancy=1: not active for this map (the open map does not use it; "
                           "restored: the cvar is back at the value it displaced)\n") != NULL);
    CHECK(strstr(g_report, "requirements: abare000: cvar r_fancy=1: not active for this map (the open map does not use it)\n") != NULL);
    CHECK(!strstr(g_report, "not applied yet") && !strstr(g_report, ": live"));
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    g_report[0] = 0;
    sh_modserve_requirements_report(report_line, NULL);
    CHECK(strstr(g_report, "requirements: breq0000: cvar r_fancy=1: not active for this map (no map is open; restored") != NULL);

    sh_modserve_scope_enable(0);
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
}

/* ------------------------------------------------------------------ provider precedence by map */

#define AD_P     "generated/decls/entitydef/player/coop.decl"            /* a game name several keys shadow */
#define AD_HELP  "generated/decls/entitydef/mods/zlocal00/helper.decl"
#define AD_THING "generated/decls/entitydef/mods/kfork000/thing.decl"
#define AD_OLD   "generated/decls/entitydef/mods/kfork000/old_only.decl"
#define AD_NEW   "generated/decls/entitydef/mods/kfork000/new_only.decl"
#define AD_ROW   "generated/decls/snapeditorentitydef/mods/kfork000/thing.decl"

/* The serving for one manifest: which bundle serves AD_P for each declaration. */
static void ad_determinism_root(const char *root, int alpha_at, int beta_at, int local)
{
    char state[64];
    static const fx_file alpha[] = {
        { AD_P, "entityDef coop { alpha }", -1, "entityDef", "player/coop",
          "[{\"name\": \"mods/zlocal00/helper\", \"type\": \"entityDef\"}]", '1' },
    };
    static const fx_file beta[] = { { AD_P, "entityDef coop { beta }", -1, "entityDef", "player/coop", NULL, '2' } };
    static const fx_file gamma[] = { { AD_P, "entityDef coop { beta }", -1, "entityDef", "player/coop", NULL, '2' } };
    static const fx_file c1[] = { { SC_DECL, "entityDef rev { c1 }", -1, "entityDef", "monster/revenant", NULL, '4' } };
    static const fx_file c2[] = { { SC_DECL, "entityDef rev { c2 }", -1, "entityDef", "monster/revenant", NULL, '5' } };
    static const fx_file zl[] = {
        { AD_HELP, "entityDef helper {}", -1, "entityDef", "mods/zlocal00/helper", NULL, '6' },
        { AD_P, "entityDef coop { local }", -1, "entityDef", "player/coop", NULL, '7' },
        { SC_DECL, "entityDef rev { local }", -1, "entityDef", "monster/revenant", NULL, '8' },
    };
    mkdirs(root);
    _snprintf_s(state, sizeof state, _TRUNCATE, "{\"installedAt\": %d}", alpha_at);
    make_bundle(root, "alpha", "kalpha00", 'a', "\"" AD_P "\"", alpha, 1, state);
    _snprintf_s(state, sizeof state, _TRUNCATE, "{\"installedAt\": %d}", beta_at);
    make_bundle(root, "beta", "kbeta000", 'b', "\"" AD_P "\"", beta, 1, state);
    make_bundle(root, "gamma", "kgamma00", 'c', "\"" AD_P "\"", gamma, 1, "{\"installedAt\": 50}");
    _snprintf_s(state, sizeof state, _TRUNCATE, "{\"installedAt\": %d}", beta_at);
    make_bundle(root, "c1", "kc100000", 'd', "\"" SC_DECL "\"", c1, 1, state);
    _snprintf_s(state, sizeof state, _TRUNCATE, "{\"installedAt\": %d}", alpha_at);
    make_bundle(root, "c2", "kc200000", 'e', "\"" SC_DECL "\"", c2, 1, state);
    if (local) make_bundle(root, "zlocal00", "zlocal00", 'f', "\"" AD_P "\", \"" SC_DECL "\"", zl, 3, "{\"installedAt\": 999}");
}

/* The text the provider serves for `request`, "" when nothing does. */
static const char *ad_served(const char *request)
{
    static char text[256];
    if (open_text(request, text, sizeof text) != 1) text[0] = 0;
    return text;
}

static void test_additive_determinism(void)
{
    char top[MAX_PATH], roots[2][MAX_PATH], ha[65], hb[65], hc[65], h1[65], h2[65];
    const char *list[3];
    char *slash;
    int pass;
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(roots[0], sizeof roots[0], _TRUNCATE, "%s\\det1\\mods", top);
    _snprintf_s(roots[1], sizeof roots[1], _TRUNCATE, "%s\\det2\\mods", top);
    /* The same bundles, installed in the opposite order; the first machine also has an undeclared local mod. */
    ad_determinism_root(roots[0], 100, 200, 1);
    ad_determinism_root(roots[1], 300, 50, 0);
    hash64('a', ha); hash64('b', hb); hash64('c', hc); hash64('d', h1); hash64('e', h2);
    printf("-- additive: a map's serving follows from its manifest alone\n");
    sh_modserve_scope_enable(1);
    for (pass = 0; pass < 2; ++pass) {
        CHECK(sh_modserve_index_build(roots[pass]) == (pass ? 5 : 6));
        /* alpha needs a name only the undeclared local mod provides: its need
         * does not resolve against the declared set, on either machine. */
        list[0] = ha; list[1] = hb;
        CHECK(sh_modserve_scope_set(list, 2, 1) >= 0);
        CHECK(!strcmp(ad_served(AD_P), "entityDef coop { beta }"));
        list[0] = hb; list[1] = ha;
        CHECK(sh_modserve_scope_set(list, 2, 1) >= 0);
        CHECK(!strcmp(ad_served(AD_P), "entityDef coop { beta }"));
        /* Two declared providers of the bytes beta carries outnumber alpha. */
        list[0] = ha; list[1] = hc; list[2] = hb;
        CHECK(sh_modserve_scope_set(list, 3, 1) >= 0);
        CHECK(!strcmp(ad_served(AD_P), "entityDef coop { beta }"));
        /* Nothing separates c1 and c2 but the rows: the first row serves, whatever the install order. */
        list[0] = h1; list[1] = h2;
        CHECK(sh_modserve_scope_set(list, 2, 1) >= 0);
        CHECK(!strcmp(ad_served(SC_DECL), "entityDef rev { c1 }"));
        list[0] = h2; list[1] = h1;
        CHECK(sh_modserve_scope_set(list, 2, 1) >= 0);
        CHECK(!strcmp(ad_served(SC_DECL), "entityDef rev { c2 }"));
        /* The local mod's shadows never serve in a map that does not declare it. */
        list[0] = h1;
        CHECK(sh_modserve_scope_set(list, 1, 1) >= 0);
        CHECK(!strcmp(ad_served(SC_DECL), "entityDef rev { c1 }") && !ad_served(AD_P)[0]);
        CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) >= 0);
        CHECK(!strcmp(ad_served(SC_DECL), "entityDef rev { c1 }") && !ad_served(AD_P)[0]);
        CHECK(!sh_modserve_lookup(AD_HELP, NULL));   /* not even its names, in Play */
        CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR) >= 0);
        CHECK(sh_modserve_lookup(AD_HELP, NULL) == (pass == 0));   /* in the editor its names serve for the Toybox */
        CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    }
    sh_modserve_scope_enable(0);
}

static void test_additive_same_key(void)
{
    static const fx_file b1[] = {
        { AD_THING, "entityDef thing { one }", -1, "entityDef", "mods/kfork000/thing", NULL, '1' },
        { AD_OLD, "entityDef old {}", -1, "entityDef", "mods/kfork000/old_only", NULL, '2' },
        { AD_ROW, "{ entityDef \"mods/kfork000/thing\" }", -1, "snapEditorEntityDef", "mods/kfork000/thing", NULL, '5' },
    };
    static const fx_file b2[] = {
        { AD_THING, "entityDef thing { two }", -1, "entityDef", "mods/kfork000/thing", NULL, '3' },
        { AD_NEW, "entityDef new {}", -1, "entityDef", "mods/kfork000/new_only", NULL, '4' },
        { AD_ROW, "{ entityDef \"mods/kfork000/thing\" }", -1, "snapEditorEntityDef", "mods/kfork000/thing", NULL, '5' },
    };
    char top[MAX_PATH], root[MAX_PATH], h1[65], h2[65], h3[65], cause[400], out[4][SH_MODSERVE_HASH_HEX + 1];
    const char *list[2], *placed[1] = { "mods/kfork000/thing" };
    char *slash;
    scope_seen seen;
    sh_modserve_scope_info si;
    sh_modserve_bundle_ref ref;
    sh_modserve_plan plan;
    sh_modmanifest_row row;
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\samekey\\mods", top);
    mkdirs(root);
    g_bundle_name = "Fork";
    make_bundle(mt_cache_dir(root), "content\\served\\6666666666666666666666666666666666666666666666666666666666666666", "kfork000", '6', NULL, b1, 3, "{\"installedAt\": 100}");
    make_bundle(root, "fork-b", "kfork000", '7', NULL, b2, 3, "{\"installedAt\": 200}");
    g_bundle_name = NULL;
    hash64('6', h1); hash64('7', h2); hash64('8', h3);
    printf("-- additive: one salt at the root and as a composition, each map served by its own build\n");
    sh_modserve_scope_enable(0);
    log_clear();
    CHECK(sh_modserve_index_build(root) == 2);
    CHECK(log_has("MODS: mod kfork000: builds 6666666666666666 (served\\6666666666666666666666666666666666666666666666666666666666666666) and 7777777777777777 (fork-b) both "
                  "provide paths"));
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    sh_modserve_scope_enable(1);
    /* No map: the root folder's build serves its names, and only its names. */
    CHECK(!strcmp(ad_served(AD_THING), "entityDef thing { two }"));
    CHECK(sh_modserve_lookup(AD_NEW, NULL) && !sh_modserve_lookup(AD_OLD, NULL));
    CHECK(modserve_bundles_for_names(placed, 1, out, 4) == 1 && !strcmp(out[0], h2));
    /* The editor plan registers the root build's row only. */
    CHECK(sh_modserve_plan_editor(&plan) >= 1);
    {
        int k, rows = 0;
        for (k = 0; k < plan.count; ++k) if (!strcmp(plan.steps[k].type, "snapEditorEntityDef")) rows++;
        CHECK(rows == 1);
    }
    sh_modserve_plan_free(&plan);
    g_report[0] = 0;
    sh_modserve_scope_report(report_line, NULL);
    CHECK(strstr(g_report, "scope: Fork is installed 2 times: your own copy and the content maps "
                           "carry. Each map uses its own.\n") != NULL);
    CHECK(strstr(g_report, "scope: Fork (3 names, 0 shadows, 0 surfaces): not declared (no map is "
                           "open): a map's content; it serves only for a map that uses it\n") != NULL);
    CHECK(strstr(g_report, "scope: Fork (3 names, 0 shadows, 0 surfaces): not declared (no map is "
                           "open): its names serve for the Toybox") != NULL);

    /* A clean player's pending prefab serves its named objects, without declaring the map's requirements. */
    {
        char preview[1][SH_MODSERVE_HASH_HEX + 1];
        sh_modserve_scope_set(NULL, 0, 1);
        strcpy_s(preview[0], sizeof preview[0], h1);
        CHECK(sh_modserve_prefab_files(preview, 1) == 1);
        CHECK(sh_modserve_bundle_scope(h1, &si) && !si.listed && si.names_live && !si.requirements_live);
        CHECK(sh_modserve_lookup(AD_OLD, NULL) && !strcmp(ad_served(AD_THING), "entityDef thing { one }"));
        CHECK(!sh_modserve_scope_hashes(NULL, 0));
        CHECK(sh_modserve_prefab_files(NULL, 0) == 1);
        CHECK(!sh_modserve_lookup(AD_OLD, NULL) && !strcmp(ad_served(AD_THING), "entityDef thing { two }"));
        sh_modserve_scope_set(NULL, 0, 0);
    }

    /* Place in map lists its paste's builds in place of the map's and keeps the map's listing: it is set again when
     * the paste ends, once, and is forgotten without being set for another map or a closed one. */
    {
        char now[2][SH_MODSERVE_HASH_HEX + 1];
        const char *mine = h1, *paste = h2;
        CHECK(sh_modserve_scope_prefab_restore(1) == 0);                    /* nothing kept */
        sh_modserve_scope_set(&mine, 1, 1);
        CHECK(sh_modserve_scope_prefab_keep() == 1);
        sh_modserve_scope_set(&paste, 1, 1);
        CHECK(sh_modserve_scope_prefab_keep() == 0);                        /* a second paste: the first listing stays */
        CHECK(sh_modserve_scope_hashes(now, 2) == 1 && !strcmp(now[0], h2));
        CHECK(sh_modserve_scope_prefab_restore(1) == 1);
        CHECK(sh_modserve_scope_hashes(now, 2) == 1 && !strcmp(now[0], h1));
        CHECK(sh_modserve_scope_prefab_restore(1) == 0);
        /* forgotten without being set: a load of another map, or a paste that ends during a Play */
        CHECK(sh_modserve_scope_prefab_keep() == 1);
        sh_modserve_scope_set(&paste, 1, 1);
        CHECK(sh_modserve_scope_prefab_restore(0) == 1);
        CHECK(sh_modserve_scope_hashes(now, 2) == 1 && !strcmp(now[0], h2));
        /* a map that listed nothing is put back to nothing */
        sh_modserve_scope_set(NULL, 0, 1);
        CHECK(sh_modserve_scope_prefab_keep() == 1);
        sh_modserve_scope_set(&paste, 1, 1);
        CHECK(sh_modserve_scope_prefab_restore(1) == 1 && sh_modserve_scope_hashes(NULL, 0) == 0);
        /* the map closed: its listing goes with it */
        sh_modserve_scope_set(&mine, 1, 1);
        CHECK(sh_modserve_scope_prefab_keep() == 1);
        sh_modserve_scope_set(NULL, 0, 0);
        CHECK(sh_modserve_scope_prefab_restore(1) == 0);
    }

    /* Map A pins the composition's build: its bytes, its own names; the other build is inert. */
    list[0] = h1;
    CHECK(sh_modserve_scope_set(list, 1, 1) == 2);
    CHECK(!strcmp(ad_served(AD_THING), "entityDef thing { one }"));
    /* In the editor the root folder's build, inert, still serves the names the composition lacks. */
    CHECK(sh_modserve_lookup(AD_OLD, NULL) && sh_modserve_lookup(AD_NEW, NULL));
    CHECK(sh_modserve_bundle_scope(h2, &si) && si.inert && !si.listed && si.names_live);
    CHECK(sh_modserve_bundle_scope(h1, &si) && si.listed && si.rank == 0);
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    CHECK(strstr(seen.order, "kfork000:mods/kfork000/thing:gone=0") != NULL);   /* the other build's bytes: read again */
    /* The save-time closure keeps the map's pin; the row's own build answers. */
    CHECK(modserve_bundles_for_names(placed, 1, out, 4) == 1 && !strcmp(out[0], h1));
    g_report[0] = 0;
    sh_modserve_scope_report(report_line, NULL);
    CHECK(strstr(g_report, "scope: Fork (3 names, 0 shadows, 0 surfaces): not used here: this map "
                           "uses its own copy of this mod\n") != NULL);
    CHECK(strstr(g_report, "serving: " AD_THING ": Fork, declared (row 1): the only provider; not "
                           "used: Fork\n") != NULL);
    /* The registration plan of the map's bundle names its own paths. */
    list[0] = h1;
    CHECK(sh_modserve_plan_bundles(list, 1, &plan, NULL) >= 2);
    CHECK(step_index(&plan, "entityDef", "mods/kfork000/thing") >= 0 && step_index(&plan, "entityDef", "mods/kfork000/old_only") >= 0);
    CHECK(step_index(&plan, "entityDef", "mods/kfork000/new_only") < 0);
    sh_modserve_plan_free(&plan);
    /* In Play the same. */
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) >= 0 && !strcmp(ad_served(AD_THING), "entityDef thing { one }"));
    CHECK(sh_modserve_lookup(AD_OLD, NULL) && !sh_modserve_lookup(AD_NEW, NULL));   /* in Play the root build serves nothing */
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR) >= 0);

    /* Map B pins the second build. */
    list[0] = h2;
    CHECK(sh_modserve_scope_set(list, 1, 1) == 2);
    CHECK(!strcmp(ad_served(AD_THING), "entityDef thing { two }"));
    CHECK(!sh_modserve_lookup(AD_OLD, NULL) && sh_modserve_lookup(AD_NEW, NULL));
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    CHECK(strstr(seen.order, "kfork000:mods/kfork000/thing:gone=0") != NULL);
    /* Both hashes in one listing (a row and a stale closure) of map A: the first row's build. */
    list[0] = h1; list[1] = h2;
    CHECK(sh_modserve_scope_set(list, 2, 1) == 2 && !strcmp(ad_served(AD_THING), "entityDef thing { one }"));
    CHECK(sh_modserve_bundle_scope(h2, &si) && si.inert);

    /* The row resolver: a local row follows the root folder whatever build it records; a pinned row is its
     * composition only, and a local folder never stands in for it. */
    memset(&row, 0, sizeof row);
    strcpy_s(row.salt, sizeof row.salt, "kfork000");
    strcpy_s(row.build, sizeof row.build, h1);   /* the composition's build: the root holds another */
    CHECK(sh_modserve_row_build(&row, &ref) && !strcmp(ref.hash, h2) && !ref.place[0]);
    CHECK(HO(cause, sh_modserve_row_served(&row, HO_P(0))) == SH_MODSERVE_ROW_SERVED);
    strcpy_s(row.build, sizeof row.build, h2);   /* the root holds this one: the root answers */
    CHECK(sh_modserve_row_build(&row, &ref) && !strcmp(ref.hash, h2) && !ref.place[0]);
    strcpy_s(row.build, sizeof row.build, h3);   /* a build nothing holds: the local row still follows the folder */
    CHECK(sh_modserve_row_build(&row, &ref) && !strcmp(ref.hash, h2) && !ref.place[0]);
    CHECK(HO(cause, sh_modserve_row_served(&row, HO_P(0))) == SH_MODSERVE_ROW_SERVED);
    row.pinned = 1;
    strcpy_s(row.build, sizeof row.build, h1);
    CHECK(sh_modserve_row_build(&row, &ref) && !strcmp(ref.hash, h1) && !strcmp(ref.place, SH_MODSERVE_CONTENT));
    CHECK(HO(cause, sh_modserve_row_served(&row, HO_P(0))) == SH_MODSERVE_ROW_SERVED);
    strcpy_s(row.build, sizeof row.build, h2);   /* the root holds this one, but a pinned row never resolves to it */
    CHECK(!sh_modserve_row_build(&row, &ref));
    CHECK(HO(cause, sh_modserve_row_served(&row, HO_P(0))) == SH_MODSERVE_ROW_MISSING);
    CHECK(!strcmp(cause, "This map uses an earlier version of Fork that is not on this computer."));
    strcpy_s(row.build, sizeof row.build, h3);
    CHECK(!sh_modserve_row_build(&row, &ref));
    CHECK(HO(cause, sh_modserve_row_served(&row, HO_P(0))) == SH_MODSERVE_ROW_MISSING);
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    sh_modserve_scope_enable(0);
}

/* Two builds of one salt whose shared paths need different things: the root folder's md6Def needs skeleton A, a
 * map's composition needs skeleton B and a decl only that copy carries. With that map open the holds keep B and
 * the plan orders the copy's needs first; with no map the root folder's needs answer. */
#define C3_MD6 "generated/decls/md6def/mods/c3mod000/body.md6.decl"
#define C3_ENT "generated/decls/entitydef/mods/c3mod000/thing.decl"
#define C3_DEP "generated/decls/entitydef/mods/c3mod000/dep.decl"
static void test_serving_build_needs(void)
{
    static const fx_file root_files[] = {
        { C3_MD6, "md6Def body { a }", -1, "md6Def", "mods/c3mod000/body.md6",
          "[{\"type\":\"skeleton\",\"name\":\"md6/stock/a.md6skl\"}]", '1' },
        { C3_ENT, "entityDef thing { a }", -1, "entityDef", "mods/c3mod000/thing",
          "[{\"type\":\"md6Def\",\"name\":\"mods/c3mod000/body.md6\"}]", '2' },
    };
    static const fx_file comp_files[] = {
        { C3_MD6, "md6Def body { b }", -1, "md6Def", "mods/c3mod000/body.md6",
          "[{\"type\":\"skeleton\",\"name\":\"md6/stock/b.md6skl\"},"
          "{\"type\":\"entityDef\",\"name\":\"mods/c3mod000/dep\"}]", '3' },
        { C3_ENT, "entityDef thing { b }", -1, "entityDef", "mods/c3mod000/thing",
          "[{\"type\":\"md6Def\",\"name\":\"mods/c3mod000/body.md6\"}]", '4' },
        { C3_DEP, "entityDef dep {}", -1, "entityDef", "mods/c3mod000/dep", NULL, '5' },
    };
    static kh_res body, ska, skb;
    static kh_res *md6s[2], *skels[2];
    static kh_list ld, ls;
    kh_list *head = &ld;
    char top[MAX_PATH], root[MAX_PATH], hroot[65], hplace[65], *slash;
    const char *list[1];
    sh_modserve_holds h;
    sh_modserve_plan plan;
    printf("-- two builds of one salt: holds and plans follow the build the open map serves\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\servingbuild\\mods", top);
    mkdirs(root);
    make_bundle(root, "c3 mod", "c3mod000", '6', NULL, root_files, 2, "{\"installedAt\": 200}");
    make_bundle(mt_cache_dir(root), "content\\served\\7777777777777777777777777777777777777777777777777777777777777777", "c3mod000", '7', NULL, comp_files, 3, "{\"installedAt\": 100}");
    hash64('6', hroot); hash64('7', hplace);
    sh_modserve_scope_enable(0);
    CHECK(sh_modserve_index_build(root) == 2);
    {
        char *display = sh_modserve_bundle_name(hplace);
        CHECK(display && !strcmp(display, "a mod"));
        free(display);
    }
    ld.type = "md6Def"; ld.cls = "idDeclMD6"; ld.next = &ls; ld.entries = md6s; ld.count = 1;
    ls.type = "skeleton"; ls.cls = "idMD6Skel"; ls.next = NULL; ls.entries = skels; ls.count = 2;
    body.name = "MODS\\c3mod000/BODY.md6"; md6s[0] = &body;
    ska.name = "md6/stock/a.md6skl"; skb.name = "md6/stock/b.md6skl"; skels[0] = &ska; skels[1] = &skb;
    sh_modserve_attrib_reset();
    sh_modserve_scope_enable(1);

    /* The map that brought its own copy is open: its build serves the path. */
    list[0] = hplace;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 1);
    body.level = 4; ska.level = 1; skb.level = 1;
    CHECK(sh_modserve_holds_raise(&head, &h) == 1 && !h.reused);
    CHECK(skb.level == 4 && ska.level == 1);
    CHECK(sh_modserve_holds_raise(&head, &h) == 1 && h.reused && !h.raised);
    CHECK(sh_modserve_plan_bundles(list, 1, &plan, NULL) >= 3);
    CHECK(step_index(&plan, "entityDef", "mods/c3mod000/dep") >= 0 &&
          step_index(&plan, "entityDef", "mods/c3mod000/dep") < step_index(&plan, "md6Def", "mods/c3mod000/body.md6"));
    CHECK(step_index(&plan, "md6Def", "mods/c3mod000/body.md6") < step_index(&plan, "entityDef", "mods/c3mod000/thing"));
    sh_modserve_plan_free(&plan);

    /* No map: the root folder's build answers. */
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    ska.level = 1; skb.level = 1;
    CHECK(sh_modserve_holds_raise(&head, &h) == 1 && !h.reused);
    CHECK(ska.level == 4 && skb.level == 1);
    sh_modserve_scope_enable(0);
    sh_modserve_attrib_reset();
}

/* Two builds of one salt, both with requirements (the root folder's build and a composition holding an older one).
 * Paths whose bytes the two builds share have one static winner; every step must be gated by the build that
 * serves its path for the listing, not by the static winner's. */
#define TB_MD6   "generated/decls/md6def/mods/twobuild/gun.md6.decl"
#define TB_ENT   "generated/decls/entitydef/mods/twobuild/gun.decl"
#define TB_SEDEF "generated/decls/snapeditorentitydef/mods/twobuild/gun.decl"
#define TB_OLD   "generated/decls/entitydef/mods/twobuild/old_only.decl"
#define TB_NEW   "generated/decls/entitydef/mods/twobuild/new_only.decl"
static void test_two_builds_requirements(void)
{
    static const fx_file b_old[] = {
        { TB_MD6, "md6Def gun {}", -1, "md6Def", "mods/twobuild/gun.md6", NULL, '1' },
        { TB_ENT, "entityDef gun { old }", -1, "entityDef", "mods/twobuild/gun",
          "[{\"type\":\"md6Def\",\"name\":\"mods/twobuild/gun.md6\"}]", '2' },
        { TB_OLD, "entityDef old_only {}", -1, "entityDef", "mods/twobuild/old_only", NULL, '3' },
        { TB_SEDEF, "{ entityDef \"mods/twobuild/gun\" }", -1, "snapEditorEntityDef", "mods/twobuild/gun",
          "[{\"type\":\"entityDef\",\"name\":\"mods/twobuild/gun\"}]", '5' },
    };
    static const fx_file b_new[] = {
        { TB_MD6, "md6Def gun {}", -1, "md6Def", "mods/twobuild/gun.md6", NULL, '1' },
        { TB_ENT, "entityDef gun { new }", -1, "entityDef", "mods/twobuild/gun",
          "[{\"type\":\"md6Def\",\"name\":\"mods/twobuild/gun.md6\"}]", '6' },
        { TB_NEW, "entityDef new_only {}", -1, "entityDef", "mods/twobuild/new_only", NULL, '4' },
        { TB_SEDEF, "{ entityDef \"mods/twobuild/gun\" }", -1, "snapEditorEntityDef", "mods/twobuild/gun",
          "[{\"type\":\"entityDef\",\"name\":\"mods/twobuild/gun\"}]", '5' },
    };
    char top[MAX_PATH], root[MAX_PATH], h_old[65], h_new[65], h_other[65];
    const char *list[1];
    char *slash;
    int k;
    sh_modserve_plan p;
    sh_modserve_gates r;
    sh_modserve_scope_info si;
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\twobuilds\\mods", top);
    mkdirs(root);
    g_bundle_extra = "\"requirements\": {\"cvars\": {\"g_useResourceBlackList\": \"0\", \"g_useImageBlackList\": \"0\"}},\n  ";
    make_bundle(mt_cache_dir(root), "content\\served\\aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "twobuild", 'a', NULL, b_old, 4, "{\"installedAt\": 100}");
    make_bundle(root, "b-beside", "twobuild", 'b', NULL, b_new, 4, "{\"installedAt\": 200}");
    g_bundle_extra = NULL;
    hash64('a', h_old); hash64('b', h_new); hash64('c', h_other);
    printf("-- the root build and a composition of one salt with requirements: rows ready, gates applied once, each map its build\n");
    sh_modserve_scope_enable(0);
    CHECK(sh_modserve_index_build(root) == 2);
    sh_modserve_scope_enable(1);

    /* No map open (boot, the editor's palette): the root build's rows, all ready, registered without the mod's
     * requirements, which apply only in a map that uses it. */
    CHECK(sh_modserve_scope_set(NULL, 0, 1) >= 0);
    CHECK(sh_modserve_bundle_scope(h_new, &si) && si.newest && !si.requirements_live);
    CHECK(sh_modserve_bundle_scope(h_old, &si) && !si.newest && !si.requirements_live);
    CHECK(!strcmp(ad_served(TB_ENT), "entityDef gun { new }"));
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    log_clear();
    CHECK(sh_modserve_plan_editor(&p) == 3);
    CHECK(step_index(&p, "snapEditorEntityDef", "mods/twobuild/gun") >= 0);
    CHECK(sh_modserve_plan_run_gated(&p, &g_ev, &g_gates_nodrain, "editor", &r) == 3);
    CHECK(p.blocked == 0 && !log_has("BLOCKED"));
    for (k = 0; k < p.count; ++k) CHECK(p.steps[k].ready == 1);
    CHECK(g_gate_sets == 0 && log_count("MODS: editor: requirements applied:") == 0);   /* no cvar touched */
    sh_modserve_plan_free(&p);

    /* A map pinning the composition's build: that build's bytes and names, all ready. */
    list[0] = h_old;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 1);
    CHECK(sh_modserve_bundle_scope(h_old, &si) && si.listed && si.requirements_live);
    CHECK(sh_modserve_bundle_scope(h_new, &si) && si.inert && !si.requirements_live);
    CHECK(!strcmp(ad_served(TB_ENT), "entityDef gun { old }"));
    CHECK(sh_modserve_lookup(TB_OLD, NULL) && sh_modserve_lookup(TB_NEW, NULL));   /* the editor also shows the root's names */
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    log_clear();
    CHECK(sh_modserve_plan_bundles(list, 1, &p, NULL) == 3);
    CHECK(step_index(&p, "entityDef", "mods/twobuild/old_only") >= 0 && step_index(&p, "entityDef", "mods/twobuild/new_only") < 0);
    CHECK(sh_modserve_plan_run_gated(&p, &g_ev, &g_gates_nodrain, "map load", &r) == 3);
    CHECK(p.blocked == 0 && r.live == 2 && !log_has("BLOCKED"));
    CHECK(g_gate_sets == 2);
    sh_modserve_plan_free(&p);

    /* A map pinning the root build: the same, the other way round. */
    list[0] = h_new;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 1);
    CHECK(!strcmp(ad_served(TB_ENT), "entityDef gun { new }"));
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    log_clear();
    CHECK(sh_modserve_plan_bundles(list, 1, &p, NULL) == 3);
    CHECK(sh_modserve_plan_run_gated(&p, &g_ev, &g_gates_nodrain, "map load", &r) == 3);
    CHECK(p.blocked == 0 && !log_has("BLOCKED"));
    sh_modserve_plan_free(&p);

    /* A map pinning a third build that is not installed declares nothing
     * here (the listing holds the builds that serve its rows): the editor
     * serves the root build's names as with no map open. */
    list[0] = h_other;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 0);
    CHECK(!strcmp(ad_served(TB_ENT), "entityDef gun { new }"));
    CHECK(sh_modserve_bundle_scope(h_new, &si) && !si.listed && !si.requirements_live);
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    sh_modserve_scope_enable(0);
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
}

/* Derived edits among the declared bundles only: each bundle's edited copy of the conductor is never served; the
 * game's text with the declared bundles' edits is, never an undeclared local mod's. */
/* The game's whitelist, for a bundle that carries its own copy (a registry file, its diff the bundle's edits). */
#define WL_BASE "{\n\tedit = {\n\t\tvalidEncounters = {\n\t\t\tnum = 2;\n\t\t\titem[0] = \"single_archvile\";\n" \
    "\t\t\titem[1] = \"single_zombie\";\n\t\t}\n\t}\n}\n"
#define TWEAK_ROW "generated/decls/snapeditorentitydef/interactives/use_panel.decl"
#define TWEAK_DEF "{ edit = { entityDef = \"interactives/use_panel\"; categoryNameTag = \"#str_%s\"; displayNameTag = \"#str_%s\"; flags = { placeable = true; } } }"
static const char *cs_base(const char *source)
{
    if (!strcmp(source, TWEAK_ROW)) return "{ edit = { entityDef = \"interactives/use_panel\"; categoryNameTag = \"#str_snapentity_category_interactives\"; displayNameTag = \"#str_panel\"; flags = { placeable = true; } } }";
    if (!_stricmp(source, CONDUCTOR)) return CONDUCTOR_BASE;
    if (!_stricmp(source, WHITELIST)) return WL_BASE;
    if (!strcmp(source, "generated/decls/entitydef/snapmaps/unknown.decl") ||
        !strcmp(source, "generated/decls/entitydef/test/generic.decl")) return "{ class = \"idEntity\"; }";
    if (!strcmp(source, "generated/decls/entitydef/test/actor.decl")) return "{ class = \"idActor\"; }";
    if (!strcmp(source, "generated/decls/entitydef/test/unrelated.decl")) return "{ class = \"idProjectile\"; }";
    if (!strcmp(source, "generated/decls/entitydef/test/invalid.decl")) return "{ class = \"invented\"; }";
    if (!strcmp(source, "generated/decls/entitydef/test/unavailable.decl")) return "{ class = \"unresolved\"; }";
    if (!strcmp(source, "generated/decls/entitydef/test/malformed.decl")) return "{ class = idEntity; }";
    if (!strcmp(source, "generated/decls/entitydef/test/prop_mine.decl"))
        return "{\n\tclass = \"idArcadeScoreBonus\";\n\tedit = {\n\t\thideRenderModel = true;\n"
               "\t\trenderModelInfo = { model = \"models/proxy.lwo\"; }\n"
               "\t\tattachments = { num = 1; item[0] = { renderModel = \"zion/props/arcademine.md6\"; "
               "renderModelScale = { x = 1.5; y = 1.5; z = 1.5; } } }\n\t}\n}\n";
    return NULL;
}
static int cs_identify(void *c, const char *source, char sha[SH_MB_HASH_HEX + 1], unsigned long long *size)
{
    const char *base = cs_base(source);
    (void)c;
    if (!base) return SH_MB_STOCK_ABSENT;
    sh_mb_sha256_hex((const unsigned char *)base, strlen(base), sha);
    *size = strlen(base);
    return SH_MB_STOCK_OK;
}
static int cs_read(void *c, const char *source, const char *sha, unsigned char **bytes, size_t *len)
{
    const char *base = cs_base(source);
    (void)c; (void)sha;
    if (!base) return SH_MB_STOCK_ABSENT;
    *len = strlen(base);
    *bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, *len);
    memcpy(*bytes, base, *len);
    return SH_MB_STOCK_OK;
}

static void test_additive_compose(void)
{
    sh_mb_stock_ops cops;
    static const fx_file cy[] = { { CONDUCTOR, CONDUCTOR_CYBER, -1, "entityDef", "ai/conductor/coop/snapmap_default", NULL, 'c' } };
    static const fx_file gd[] = { { CONDUCTOR, CONDUCTOR_GUARD, -1, "entityDef", "ai/conductor/coop/snapmap_default", NULL, 'd' } };
    static const fx_file sp[] = { { CONDUCTOR, CONDUCTOR_SPIDER, -1, "entityDef", "ai/conductor/coop/snapmap_default", NULL, 'e' } };
    char top[MAX_PATH], root[MAX_PATH], hc[65], hg[65], text[4096];
    const char *list[2];
    char *slash;
    sh_modserve_conflict ci;
    scope_seen seen;
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\compose\\mods", top);
    mkdirs(root);
    {
        /* Each bundle's edits, as the builder derives them from its copy. */
        static const char *const copies[3] = { CONDUCTOR_CYBER, CONDUCTOR_GUARD, CONDUCTOR_SPIDER };
        static char edits[3][4096];
        int k;
        for (k = 0; k < 3; ++k) {
            char cause[200], *one = sh_dt_diff(CONDUCTOR, CONDUCTOR_BASE, strlen(CONDUCTOR_BASE), copies[k], strlen(copies[k]),
                                              NULL, cause, sizeof cause);
            CHECK(one != NULL);
            _snprintf_s(edits[k], sizeof edits[k], _TRUNCATE, "[%s]", one ? one : "");
            free(one);
        }
        g_block_edits = edits[0];
        make_bundle(root, "cy", "kcy00000", '1', "\"" CONDUCTOR "\"", cy, 1, "{\"installedAt\": 100}");
        g_block_edits = edits[1];
        make_bundle(root, "gd", "kgd00000", '2', "\"" CONDUCTOR "\"", gd, 1, "{\"installedAt\": 200}");
        g_block_edits = edits[2];
        make_bundle(root, "sp", "ksp00000", '3', "\"" CONDUCTOR "\"", sp, 1, "{\"installedAt\": 300}");
        g_block_edits = NULL;
    }
    hash64('1', hc); hash64('2', hg);
    printf("-- additive: lists compose among the declared bundles only\n");
    memset(&cops, 0, sizeof cops);
    cops.identify = cs_identify;
    cops.read = cs_read;
    sh_mb_set_stock_ops(&cops);
    sh_modserve_scope_enable(0);
    CHECK(sh_modserve_index_build(root) == 3);
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    /* Off: nothing is generated and no copy is served; the game's file answers. */
    CHECK(open_text(CONDUCTOR, text, sizeof text) != 1);
    sh_modserve_scope_enable(1);
    list[0] = hc; list[1] = hg;
    CHECK(sh_modserve_scope_set(list, 2, 1) >= 2);
    CHECK(open_text(CONDUCTOR, text, sizeof text) == 1 && strstr(text, "cyberdem_hell") && strstr(text, "talismanguard/hammer") &&
          !strstr(text, "spider_mastermind_base"));
    /* The conductor is generated (modregistry.h): the game's list plus the
     * declared bundles' items, the spawn-type bits assigned per map; the
     * copies themselves are no conflict, since none is served. */
    CHECK(!sh_modserve_conflict_info(CONDUCTOR, &ci));
    /* One declared: the game's list plus its rows, at the bits this map assigns. */
    list[0] = hg;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 1);
    CHECK(open_text(CONDUCTOR, text, sizeof text) == 1 && strstr(text, "num = 4;") &&
          strstr(text, "aiType = \"524288\";\r\n\t\t\t\tentityDef = \"ai/demon/talismanguard/hammer\"") &&
          strstr(text, "aiType = \"1048576\";\r\n\t\t\t\tentityDef = \"ai/demon/talismanguard/staff\"") &&
          !strstr(text, "cyberdem"));
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    CHECK(strstr(seen.order, "ai/conductor/coop/snapmap_default:gone=0") != NULL);   /* other bytes than the composed text */
    /* The same pair again: the memoized text, the same bytes. */
    list[0] = hc; list[1] = hg;
    CHECK(sh_modserve_scope_set(list, 2, 1) >= 1);
    CHECK(open_text(CONDUCTOR, text, sizeof text) == 1 && strstr(text, "talismanguard/hammer") && !strstr(text, "spider_mastermind"));
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    {
        /* A bundle whose conductor edits are its block's, and which also carries its own copy of another registry file
         * (the encounter whitelist): both apply, the copy's diff never replaces the block's edits (a two-demon pack lost
         * its conductor rows otherwise, leaving its demons with no type in the author's own map). */
        static const fx_file wl[] = { { WHITELIST, WL_A, -1, "snapPropertyInspector_WhiteListEncounterDecl",
                                         "single_encounters_white_list_inspector", NULL, 'w' } };
        static char edits[4096];
        char wroot[MAX_PATH], hw[65], cause[200], *one;
        const char *only[1];
        _snprintf_s(wroot, sizeof wroot, _TRUNCATE, "%s\\compose-both\\mods", top);
        mkdirs(wroot);
        one = sh_dt_diff(CONDUCTOR, CONDUCTOR_BASE, strlen(CONDUCTOR_BASE), CONDUCTOR_GUARD, strlen(CONDUCTOR_GUARD), NULL,
                         cause, sizeof cause);
        CHECK(one != NULL);
        _snprintf_s(edits, sizeof edits, _TRUNCATE, "[%s]", one ? one : "");
        free(one);
        g_block_edits = edits;
        make_bundle(wroot, "both", "kbo00000", '9', "\"" WHITELIST "\"", wl, 1, "{\"installedAt\": 400}");
        {
            /* another installed mod edits the whitelist, which makes it a file the product generates */
            static char wedits[4096];
            static const fx_file none[] = { { CONDUCTOR, CONDUCTOR_SPIDER, -1, "entityDef", "ai/conductor/coop/snapmap_default", NULL, 'e' } };
            one = sh_dt_diff(WHITELIST, WL_BASE, strlen(WL_BASE), WL_B, strlen(WL_B), NULL, cause, sizeof cause);
            CHECK(one != NULL);
            _snprintf_s(wedits, sizeof wedits, _TRUNCATE, "[%s]", one ? one : "");
            free(one);
            g_block_edits = wedits;
            make_bundle(wroot, "other", "kot00000", '8', "\"" CONDUCTOR "\"", none, 1, "{\"installedAt\": 500}");
        }
        g_block_edits = NULL;
        CHECK(sh_modserve_index_build(wroot) == 2);
        hash64('9', hw);
        only[0] = hw;
        log_clear();
        CHECK(sh_modserve_scope_set(only, 1, 1) >= 1);
        CHECK(open_text(WHITELIST, text, sizeof text) == 1);
        CHECK(log_has("carries its own " WHITELIST));
        CHECK(open_text(CONDUCTOR, text, sizeof text) == 1 && strstr(text, "talismanguard/hammer"));
        CHECK(open_text(WHITELIST, text, sizeof text) == 1 && strstr(text, "single_cyberdemon"));
        CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
        CHECK(sh_modserve_index_build(root) == 3);
    }
    /* Converted first-generation packages (their Toybox rows shadow editor decls) follow the declared rule like any
     * mod: in Play of a map that declares neither, nothing of them serves; a map that declares both composes them. */
    {
        static const fx_file lg1[] = {
            { CONDUCTOR, CONDUCTOR_GUARD, -1, "entityDef", "ai/conductor/coop/snapmap_default", NULL, 'd' },
            { "generated/decls/snapeditorentitydef/demons/guard_enc.decl", "{ }", -1, "snapEditorEntityDef", "demons/guard_enc", NULL, '6' },
        };
        static const fx_file lg2[] = {
            { CONDUCTOR, CONDUCTOR_SPIDER, -1, "entityDef", "ai/conductor/coop/snapmap_default", NULL, 'e' },
            { "generated/decls/snapeditorentitydef/demons/spider_enc.decl", "{ }", -1, "snapEditorEntityDef", "demons/spider_enc", NULL, '7' },
        };
        char groot[MAX_PATH];
        _snprintf_s(groot, sizeof groot, _TRUNCATE, "%s\\compose-legacy\\mods", top);
        mkdirs(groot);
        make_bundle(groot, "localgua", "localgua", '4',
                    "\"" CONDUCTOR "\", \"generated/decls/snapeditorentitydef/demons/guard_enc.decl\"", lg1, 2, NULL);
        make_bundle(groot, "localsp1", "localsp1", '5',
                    "\"" CONDUCTOR "\", \"generated/decls/snapeditorentitydef/demons/spider_enc.decl\"", lg2, 2, NULL);
        g_bundle_extra = NULL;
        char h4[65], h5[65];
        const char *both[2];
        sh_modserve_scope_info gi;
        CHECK(sh_modserve_index_build(groot) == 2);
        hash64('4', h4); hash64('5', h5);
        CHECK(sh_modserve_bundle_scope(h4, &gi) && gi.scope == SH_MODSERVE_SCOPE_ALWAYS);
        CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) >= 0 && sh_modserve_scope_set(NULL, 0, 1) >= 0);
        CHECK(open_text(CONDUCTOR, text, sizeof text) != 1 || (!strstr(text, "talismanguard/staff") && !strstr(text, "spider_mastermind_base")));
        CHECK(sh_modserve_bundle_scope(h4, &gi) && !gi.names_live);
        both[0] = h4; both[1] = h5;
        CHECK(sh_modserve_scope_set(both, 2, 1) >= 1);
        CHECK(open_text(CONDUCTOR, text, sizeof text) == 1 && strstr(text, "talismanguard/staff") && strstr(text, "spider_mastermind_base"));
        CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    }
    sh_modserve_scope_enable(0);
    sh_mb_set_stock_ops(NULL);
}

/* The serving index: a mod is its salt, whatever its folder is called; the root holds one build per salt; a pinned
 * row is served by its composition (the content cache) at its hash, the author's own map (a local row) by the
 * root's at any hash; a folder in an unsupported shape or whose build failed serves nothing, with a plain cause. */
#define SP_THING "generated/decls/entitydef/mods/kown0000/thing.decl"
static void sp_modjson(const char *root, const char *folder, const char *text)
{
    char path[MAX_PATH];
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s\\mod.json", root, folder);
    write_file(path, text, strlen(text));
}

static void test_salt_and_root(void)
{
    static const fx_file mine[] = {
        { SP_THING, "entityDef thing { mine }", -1, "entityDef", "mods/kown0000/thing", NULL, '1' },
    };
    static const fx_file theirs[] = {
        { SP_THING, "entityDef thing { downloaded }", -1, "entityDef", "mods/kown0000/thing", NULL, '2' },
    };
    static const fx_file stray[] = {
        { SP_THING, "entityDef thing { stray }", -1, "entityDef", "mods/kown0000/thing", NULL, '3' },
    };
    char top[MAX_PATH], root[MAX_PATH], path[MAX_PATH], hm[65], hd[65], hx[65], cause[400];
    char *slash;
    sh_modserve_bundle_ref ref;
    sh_modserve_scope_info si;
    sh_modserve_hit hit;
    sh_modmanifest_row row;
    const char *list[1];
    printf("-- one shape: the salt, the root and compositions, earlier shapes refused\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\saltplace\\mods", top);
    mkdirs(root);
    hash64('a', hm); hash64('b', hd); hash64('c', hx);
    /* The author's folder, named as they like; the build a downloaded map
     * pinned, as a composition of the content cache. */
    g_bundle_name = "Doors Pack";
    make_bundle(root, "My doors (work)", "kown0000", 'a', NULL, mine, 1, "{\"installedAt\": 100}");
    g_bundle_name = "Published Doors";
    make_bundle(mt_cache_dir(root), "content\\served\\bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", "kown0000", 'b', NULL, theirs, 1, "{\"installedAt\": 900}");
    /* A copy of the author's folder (same salt, built later): one build per salt at the root. */
    g_bundle_name = "Doors Pack";
    make_bundle(root, "My doors (copy)", "kown0000", 'e', NULL, stray, 1, "{\"installedAt\": 300}");
    g_bundle_name = NULL;
    /* Folders not in the current shape, unbuilt or failed. */
    sp_modjson(root, "format-one", "{\"name\": \"Old\", \"snapmap-plus\": {\"format\": 1, \"key\": \"old\", \"bundle\": \""
               "0000000000000000000000000000000000000000000000000000000000000000\", \"files\": []}}");
    sp_modjson(root, "retired-id", "{\"id\": \"local.thing\", \"name\": \"Retired\"}");
    sp_modjson(root, "hud-schema", "{\"name\": \"Hud\", \"hud\": {\"schema\": 1}}");
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\package-only\\package.json", root);
    write_file(path, "{}", 2);
    sp_modjson(root, "bad-salt", "{\"name\": \"Bad\", \"snapmap-plus\": {\"format\": 2, \"salt\": \"1abcdefg\"}}");
    sp_modjson(root, "salted-only", "{\"name\": \"Salted\", \"snapmap-plus\": {\"format\": 2, \"salt\": \"saltonly\"}}");
    sp_modjson(root, "failed", "{\"name\":\"Failed\",\"snapmap-plus\":{\"format\":2,\"salt\":\"failedmd\"}}");
    {
        const char *failure = "{\"format\":2,\"salt\":\"failedmd\",\"rules\":8,"
                              "\"cause\":\"generated/decls/entitydef/mods/failedmd/a.decl: parse error\"}";
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\failed\\" SH_MB_BUILD_MANIFEST, root);
        write_file(path, failure, strlen(failure));
    }
    sp_modjson(root, "fresh", "{\"name\": \"Fresh\"}");
    {
        /* A build whose files sit under another salt's namespace. */
        static const fx_file other[] = {
            { SP_THING, "entityDef thing { other }", -1, "entityDef", "mods/kown0000/thing", NULL, '4' },
        };
        make_bundle(root, "elsewhere", "zother00", 'd', NULL, other, 1, NULL);
    }
    sh_modserve_scope_enable(0);
    log_clear();
    CHECK(sh_modserve_index_build(root) == 2);
    CHECK(log_has("bundle 'My doors (copy)' skipped: it is a copy of your folder My doors (work); Refresh "
                  "in the Mods tab makes it a new mod") && !log_has("the same salt"));
    CHECK(log_has("bundle 'format-one' skipped: " "Run the Snapmap+ installer to update this mod from an earlier version."));
    CHECK(log_has("bundle 'retired-id' skipped: " SH_MB_EARLIER));
    CHECK(log_has("bundle 'hud-schema' skipped: " SH_MB_EARLIER));
    CHECK(log_has("bundle 'package-only' skipped: " "Run the Snapmap+ installer to update this mod from an earlier version."));
    CHECK(log_has("bundle 'bad-salt' skipped: The part of mod.json Snapmap+ writes is damaged. Delete the \"snapmap-plus\" "
                  "block and press Refresh to build the mod again."));
    CHECK(log_has("bundle 'salted-only' skipped: not built yet (Refresh in the Mods tab builds it)"));
    CHECK(log_has("bundle 'failed' skipped: not built: generated/decls/entitydef/mods/failedmd/a.decl: parse error"));
    CHECK(log_has("bundle 'fresh' skipped: not built yet (Refresh in the Mods tab builds it)"));
    /* The mod folder cannot name another salt's file: it would be a native/ path under mods/. */
    CHECK(log_has("bundle 'elsewhere' skipped: The mod's build data is damaged (native/" SP_THING "). "
                  "Press Refresh to build the mod again."));
    CHECK(!log_has("repair"));
    sh_modserve_scope_enable(1);

    /* No map: the root folder's build serves; a composition only for its map. */
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    CHECK(!strcmp(ad_served(SP_THING), "entityDef thing { mine }"));
    CHECK(sh_modserve_bundle_scope(hm, &si) && si.newest && !si.in_place && si.names_live);
    CHECK(sh_modserve_bundle_scope(hd, &si) && !si.newest && si.in_place && !si.names_live);
    {
        char *published = sh_modserve_bundle_name(hd), *local = sh_modserve_bundle_name(hm);
        CHECK(published && !strcmp(published, "Published Doors") && local && !strcmp(local, "Doors Pack"));
        free(local);
        free(published);
    }

    /* A local row (the player's own map) follows the root folder whatever build it records. */
    memset(&row, 0, sizeof row);
    strcpy_s(row.salt, sizeof row.salt, "kown0000");
    row.name = (char *)"Doors Pack";   /* borrowed: this test never frees the row */
    strcpy_s(row.build, sizeof row.build, hm);
    CHECK(sh_modserve_row_build(&row, &ref) && !strcmp(ref.hash, hm) && !ref.place[0] && !strcmp(ref.id, "kown0000") &&
          !strcmp(ref.folder, "My doors (work)") && !strcmp(ref.name, "Doors Pack"));
    strcpy_s(row.build, sizeof row.build, hd);
    CHECK(sh_modserve_row_build(&row, &ref) && !strcmp(ref.hash, hm) && !ref.place[0]);
    strcpy_s(row.build, sizeof row.build, hx);
    CHECK(sh_modserve_row_build(&row, &ref) && !strcmp(ref.hash, hm));
    CHECK(HO(cause, sh_modserve_row_served(&row, HO_P(0))) == SH_MODSERVE_ROW_SERVED);
    /* A pinned row is its composition only: at the composition's hash it resolves there, at the root's own hash or
     * any other it is missing (a local folder never stands in for a map's units). */
    row.pinned = 1;
    strcpy_s(row.build, sizeof row.build, hd);
    CHECK(sh_modserve_row_build(&row, &ref) && !strcmp(ref.hash, hd) && !strcmp(ref.place, SH_MODSERVE_CONTENT) &&
          !strcmp(ref.folder, "served\\bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"));
    strcpy_s(row.build, sizeof row.build, hm);
    CHECK(!sh_modserve_row_build(&row, &ref));
    strcpy_s(row.build, sizeof row.build, hx);
    CHECK(!sh_modserve_row_build(&row, &ref));
    CHECK(HO(cause, sh_modserve_row_served(&row, HO_P(0))) == SH_MODSERVE_ROW_MISSING &&
          !strcmp(cause, "This map uses an earlier version of Doors Pack that is not on this computer."));
    row.pinned = 0;
    /* The map's listing serves the composition of the declared build. */
    list[0] = hd;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 1);
    CHECK(!strcmp(ad_served(SP_THING), "entityDef thing { downloaded }"));
    CHECK(sh_modserve_lookup(SP_THING, &hit) && strstr(hit.disk_path, "\\content\\files\\" ));   /* its blob */
    CHECK(sh_modserve_bundle_scope(hm, &si) && si.inert);
    /* A salt whose only folder is skipped: the folder's cause. */
    memset(&row, 0, sizeof row);
    strcpy_s(row.salt, sizeof row.salt, "saltonly");
    strcpy_s(row.build, sizeof row.build, hx);
    CHECK(HO(cause, sh_modserve_row_served(&row, HO_P(0))) == SH_MODSERVE_ROW_MISSING &&
          !strcmp(cause, "This map uses Salted, which is installed but cannot be used: not built yet (Refresh in the Mods tab "
                         "builds it)."));
    /* A row that names no salt. */
    memset(&row, 0, sizeof row);
    CHECK(HO(cause, sh_modserve_row_served(&row, HO_P(0))) == SH_MODSERVE_ROW_MISSING &&
          !strcmp(cause, "This map names a mod this version does not read."));
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    sh_modserve_scope_enable(0);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\saltplace", top);
    remove_tree(path);
    CHECK(sh_modserve_index_build(g_root) >= 0);
}

/* The Workshop's area: its release folders, outside mods\, read after the mods folder. A salt with a folder in mods\
 * serves from there (your own copy, Edit this mod here); a salt only the Workshop holds serves from its release. */
static char g_ws_folders[2][MAX_PATH];
static size_t ws_source(sh_modserve_workshop_fn fn, void *context)
{
    fn(context, "kown0000", g_ws_folders[0]);
    fn(context, "wsonly00", g_ws_folders[1]);
    return 2;
}

static void test_workshop_area(void)
{
    static const fx_file mine[] = {
        { SP_THING, "entityDef thing { mine }", -1, "entityDef", "mods/kown0000/thing", NULL, '1' },
    };
    static const fx_file release[] = {
        { SP_THING, "entityDef thing { release }", -1, "entityDef", "mods/kown0000/thing", NULL, '2' },
    };
    static const fx_file only[] = {
        { "generated/decls/entitydef/mods/wsonly00/crate.decl", "entityDef crate { workshop }", -1, "entityDef",
          "mods/wsonly00/crate", NULL, '3' },
    };
    char top[MAX_PATH], root[MAX_PATH], ws[MAX_PATH], path[MAX_PATH], hw[65], *dir, *slash;
    sh_modserve_bundle_ref ref;
    sh_modmanifest_row row;
    printf("-- the Workshop's area: read after mods\\, a folder of the same mod there serves instead\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\wsarea\\mods", top);
    _snprintf_s(ws, sizeof ws, _TRUNCATE, "%s\\wsarea\\workshop", top);
    mkdirs(root);
    mkdirs(ws);
    g_bundle_name = "Doors Pack";
    make_bundle(root, "My doors", "kown0000", 'a', NULL, mine, 1, NULL);
    /* Workshop paths can be replaced before the new table is installed.
     * Use real payload hashes, as on a downloaded release. */
    sh_mb_sha256_hex(release[0].body, strlen(release[0].body), hw);
    g_fx_sha = hw;
    make_bundle(ws, "kown0000", "kown0000", 'b', NULL, release, 1, NULL);
    g_bundle_name = "Crates";
    sh_mb_sha256_hex(only[0].body, strlen(only[0].body), hw);
    make_bundle(ws, "wsonly00", "wsonly00", 'c', NULL, only, 1, NULL);
    g_fx_sha = NULL;
    g_bundle_name = NULL;
    _snprintf_s(g_ws_folders[0], sizeof g_ws_folders[0], _TRUNCATE, "%s\\kown0000", ws);
    _snprintf_s(g_ws_folders[1], sizeof g_ws_folders[1], _TRUNCATE, "%s\\wsonly00", ws);
    sh_modserve_set_workshop_source(ws_source);
    sh_modserve_scope_enable(0);
    log_clear();
    CHECK(sh_modserve_index_build(root) == 2);
    CHECK(log_has("your folder My doors of this mod serves instead of its Workshop release"));
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    CHECK(!strcmp(ad_served(SP_THING), "entityDef thing { mine }"));
    CHECK(!strcmp(ad_served("generated/decls/entitydef/mods/wsonly00/crate.decl"), "entityDef crate { workshop }"));
    CHECK(sh_modserve_salt_area("kown0000") == SH_MODSERVE_AREA_MODS);
    CHECK(sh_modserve_salt_area("WSONLY00") == SH_MODSERVE_AREA_WORKSHOP);
    CHECK(sh_modserve_salt_area("nobody00") == 0);
    /* The profile choice applies to the stable identity. Neither a subscribed
     * copy nor a local copy can silently reactivate the other source. */
    {
        const char *old_root = sh_ms_root();
        CHECK(sh_ms_set_root(root));
        CHECK(sh_ms_set_disabled("wsonly00", 1));
        CHECK(sh_modserve_index_build(root) == 1);
        CHECK(sh_modserve_salt_area("wsonly00") == 0 && sh_modserve_salt_area("kown0000") == SH_MODSERVE_AREA_MODS);
        CHECK(sh_ms_set_disabled("kown0000", 1));
        CHECK(sh_modserve_index_build(root) == 0);
        CHECK(!sh_modserve_salt_area("wsonly00") && !sh_modserve_salt_area("kown0000"));
        CHECK(sh_ms_set_disabled("wsonly00", 0));
        CHECK(sh_modserve_index_build(root) == 1);
        CHECK(!sh_modserve_salt_area("kown0000") && sh_modserve_salt_area("wsonly00") == SH_MODSERVE_AREA_WORKSHOP);
        CHECK(sh_ms_set_disabled("kown0000", 0) && !sh_ms_disabled(NULL));
        CHECK(sh_modserve_index_build(root) == 2);
        CHECK(sh_ms_set_root(old_root));
    }
    /* a local row of the Workshop's mod resolves to its release folder, by its absolute path */
    memset(&row, 0, sizeof row);
    strcpy_s(row.salt, sizeof row.salt, "wsonly00");
    row.name = (char *)"Crates";
    strcpy_s(row.build, sizeof row.build, hash64('c', hw));
    CHECK(sh_modserve_row_build(&row, &ref) && ref.workshop && !ref.place[0] && !strcmp(ref.folder, g_ws_folders[1]));
    dir = sh_modserve_ref_dir(&ref, root);
    CHECK(dir && !strcmp(dir, g_ws_folders[1]));
    free(dir);
    strcpy_s(row.salt, sizeof row.salt, "kown0000");
    CHECK(sh_modserve_row_build(&row, &ref) && !ref.workshop && !strcmp(ref.folder, "My doors"));
    dir = sh_modserve_ref_dir(&ref, root);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\My doors", root);
    CHECK(dir && !strcmp(dir, path));
    free(dir);
    /* the folder in mods\ goes: the Workshop's release serves */
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\My doors", root);
    remove_tree(path);
    sh_modserve_scope_enable(0);
    CHECK(sh_modserve_index_build(root) == 2);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    CHECK(!strcmp(ad_served(SP_THING), "entityDef thing { release }"));
    CHECK(sh_modserve_salt_area("kown0000") == SH_MODSERVE_AREA_WORKSHOP);
    {
        sh_modserve_hit previous;
        CHECK(sh_modserve_lookup(SP_THING, &previous));
        if (previous.disk_path) {
            const char *other = "entityDef thing { changed }";
            CHECK(strlen(other) == strlen(release[0].body));
            write_file(previous.disk_path, other, strlen(other));
            CHECK(strcmp(ad_served(SP_THING), other) != 0);
        }
    }
    sh_modserve_set_workshop_source(NULL);
    sh_modserve_scope_enable(0);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\wsarea", top);
    remove_tree(path);
    CHECK(sh_modserve_index_build(g_root) >= 0);
}

/* mods\maps\ holds per-map downloads the index never reads: a folder holding a mod.json
 * below it yields no bundle and nothing in the listing, while a mod below another organizing folder (mapsets\)
 * indexes as any other. */
static void test_retired_places_not_read(void)
{
    static const fx_file gone[] = {
        { "generated/decls/entitydef/mods/rpmaps00/thing.decl", "entityDef thing { retired }", -1, "entityDef",
          "mods/rpmaps00/thing", NULL, '1' },
    };
    static const fx_file kept[] = {
        { "generated/decls/entitydef/mods/rpsets00/thing.decl", "entityDef thing { kept }", -1, "entityDef",
          "mods/rpsets00/thing", NULL, '2' },
    };
    char top[MAX_PATH], root[MAX_PATH], h_gone[65], h_kept[65], path[MAX_PATH];
    char *slash;
    sh_modserve_stats st;
    printf("-- a mod below mods\\maps\\ is not read; one below another organizing folder is\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\retiredmaps\\mods", top);
    mkdirs(root);
    make_bundle(root, "maps\\X\\rpmaps00", "rpmaps00", '1', NULL, gone, 1, "{\"installedAt\": 100}");
    make_bundle(root, "mapsets\\Y\\rpsets00", "rpsets00", '2', NULL, kept, 1, "{\"installedAt\": 100}");
    hash64('1', h_gone); hash64('2', h_kept);
    sh_modserve_scope_enable(0);
    log_clear();
    CHECK(sh_modserve_index_build(root) == 1);
    sh_modserve_get_stats(&st);
    CHECK(st.bundles_seen == 1 && st.bundles_admitted == 1);
    CHECK(sh_modserve_bundle_state(h_gone, NULL) == 0 && sh_modserve_bundle_state(h_kept, NULL) == 1);
    CHECK(!sh_modserve_lookup("generated/decls/entitydef/mods/rpmaps00/thing.decl", NULL));
    CHECK(!strcmp(ad_served("generated/decls/entitydef/mods/rpsets00/thing.decl"), "entityDef thing { kept }"));
    CHECK(!log_has("rpmaps00") && !log_has("maps\\X"));   /* not skipped, not reported: never looked at */
    g_report[0] = 0;
    sh_modserve_scope_report(report_line, NULL);
    CHECK(!strstr(g_report, "rpmaps00") && strstr(g_report, "rpsets00") != NULL);
    sh_modserve_scope_enable(0);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\retiredmaps", top);
    remove_tree(path);
    CHECK(sh_modserve_index_build(g_root) >= 0);
}

/* A local row whose mod folder is not here resolves to the stand-in composition of its salt, named
 * by the composition hash of none (SHA-256 of "snapmap-plus/composition/1\n1\n<salt>\n"); the root folder, once
 * installed, wins again. */
static void test_local_row_standin(void)
{
    static const fx_file stood[] = {
        { "generated/decls/entitydef/mods/lstand00/crate.decl", "entityDef crate { standin }", -1, "entityDef",
          "mods/lstand00/crate", NULL, '3' },
    };
    static const fx_file own[] = {
        { "generated/decls/entitydef/mods/lstand00/crate.decl", "entityDef crate { own }", -1, "entityDef",
          "mods/lstand00/crate", NULL, '4' },
    };
    char top[MAX_PATH], root[MAX_PATH], folder[160], none[65], path[MAX_PATH];
    unsigned char text[64];
    char *slash, *cause = NULL;
    size_t n;
    sh_modmanifest_row row;
    sh_modserve_bundle_ref ref;
    printf("-- a local row whose mod is not here resolves to its stand-in composition (Q8)\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\localstandin\\mods", top);
    mkdirs(root);
    n = (size_t)_snprintf_s((char *)text, sizeof text, _TRUNCATE, "snapmap-plus/composition/1\n1\n%s\n", "lstand00");
    sh_mb_sha256_hex(text, n, none);
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "content\\served\\%s", none);
    make_bundle(mt_cache_dir(root), folder, "lstand00", '3', NULL, stood, 1, NULL);
    sh_modserve_scope_enable(0);
    CHECK(sh_modserve_index_build(root) == 1);
    memset(&row, 0, sizeof row);
    strcpy_s(row.salt, sizeof row.salt, "lstand00");
    strcpy_s(row.build, sizeof row.build, SH_MODMANIFEST_LOCAL_BUILD);
    memset(&ref, 0, sizeof ref);
    CHECK(sh_modserve_row_build(&row, &ref) && !strcmp(ref.hash, none) && !strcmp(ref.place, SH_MODSERVE_CONTENT));
    sh_modserve_bundle_ref_free(&ref);
    CHECK(sh_modserve_row_served_for(&row, NULL, &cause) == SH_MODSERVE_ROW_SERVED);
    free(cause);
    cause = NULL;
    /* The mod installed: the root folder serves the local row again, never the stand-ins. */
    make_bundle(root, "lstand00", "lstand00", '4', NULL, own, 1, "{\"installedAt\": 100}");
    CHECK(sh_modserve_index_build(root) == 2);   /* both admitted: the stand-ins stay, unused */
    memset(&ref, 0, sizeof ref);
    CHECK(sh_modserve_row_build(&row, &ref) && !ref.place[0] && !strcmp(ref.folder, "lstand00"));
    sh_modserve_bundle_ref_free(&ref);
    /* A pinned row never resolves to a stand-in composition of none. */
    row.pinned = 1;
    strcpy_s(row.build, sizeof row.build, "5555555555555555555555555555555555555555555555555555555555555555");
    CHECK(!sh_modserve_row_build(&row, NULL));
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\localstandin", top);
    remove_tree(path);
    CHECK(sh_modserve_index_build(g_root) >= 0);
}

/* The list walks take the engine's resource lock; a callback runs after it is released. */
static CRITICAL_SECTION g_fake_cs;
static CRITICAL_SECTION *g_fake_lock_slot = &g_fake_cs;
static HANDLE g_lock_taken;
static int g_held_in_cb, g_cb_calls;
static void ad_lock_cb(void *context, const char *list_class, void *resource, const char *name)
{
    (void)context; (void)list_class; (void)resource; (void)name;
    g_cb_calls++;
    if (g_fake_cs.RecursionCount > 0 && (DWORD)(uintptr_t)g_fake_cs.OwningThread == GetCurrentThreadId()) g_held_in_cb++;
}
static int ad_list_named(const char *name, void *context)
{
    return name && !strcmp(name, (const char *)context);
}
static DWORD WINAPI ad_lock_holder(LPVOID p)
{
    (void)p;
    EnterCriticalSection(&g_fake_cs);
    SetEvent(g_lock_taken);
    Sleep(250);
    LeaveCriticalSection(&g_fake_cs);
    return 0;
}

static void test_resource_lock(void)
{
    typedef struct named_res { unsigned char pad[8]; const char *name; unsigned char rest[0x30]; } named_res;
    static named_res nr[2];
    static fake_res *ents[2];
    static fake_list la;
    fake_list *head = &la;
    sh_modserve_watermark w;
    HANDLE t;
    double t0;
    printf("-- additive: the resource list walks hold the engine's lock\n");
    InitializeCriticalSection(&g_fake_cs);
    nr[0].name = "a"; nr[1].name = "b";
    ents[0] = (fake_res *)&nr[0]; ents[1] = (fake_res *)&nr[1];
    la.name = "anim"; la.next = NULL; la.entries = ents; la.count = 2;
    sh_modserve_set_resource_lock(&g_fake_lock_slot);
    {
        char original[] = "first";
        nr[0].name = original;
        char *snapshot = sh_modserve_resource_names(&la);
        strcpy_s(original, sizeof original, "next");
        CHECK(snapshot && !strcmp(snapshot, "first\nb\n"));
        free(snapshot);
        nr[0].name = "a";
    }
    g_cb_calls = g_held_in_cb = 0;
    CHECK(sh_modserve_resource_each(&head, NULL, ad_lock_cb, NULL) == 1 && g_cb_calls == 2 && g_held_in_cb == 0);
    {
        fake_list other = la;
        other.name = "image";
        other.count = 1;
        la.next = &other;
        g_cb_calls = 0;
        CHECK(sh_modserve_resource_each(&head, ad_list_named, ad_lock_cb, "image") == 1);
        CHECK(g_cb_calls == 1 && g_held_in_cb == 0);
        la.next = NULL;
    }
    CHECK(g_fake_cs.RecursionCount == 0);
    /* Another thread holds the lock (a list add in flight): the walk waits for it. */
    g_lock_taken = CreateEventA(NULL, TRUE, FALSE, NULL);
    t = CreateThread(NULL, 0, ad_lock_holder, NULL, 0, NULL);
    WaitForSingleObject(g_lock_taken, 5000);
    t0 = now_ns();
    CHECK(sh_modserve_watermark_take(&head, &w) == 1 && w.n == 2);
    CHECK(now_ns() - t0 >= 150e6);
    sh_modserve_watermark_free(&w);
    WaitForSingleObject(t, 5000);
    CloseHandle(t);
    CloseHandle(g_lock_taken);
    CHECK(g_fake_cs.RecursionCount == 0);
    sh_modserve_set_resource_lock(NULL);
    DeleteCriticalSection(&g_fake_cs);
}

/* The asset rule (sh_modserve_row_served): a row is served by the admitted folder at its hash that provides every
 * name it lists; with no folder at that hash it is missing (worded as any missing mod, also when the key is
 * installed at another hash), and when the folder lacks a name it is incomplete, naming the first missing names. */
static void test_row_served(void)
{
    char tmp[MAX_PATH], root[MAX_PATH], top[MAX_PATH], cause[400], *slash;
    sh_modmanifest_row row;
    char *names[5];
    static const fx_file HG[] = {
        { "generated/decls/entitydef/mods/localhel/hell_guard_combo_enc.decl", "{ inherit = \"x\"; }", -1,
          "entityDef", "mods/localhel/hell_guard_combo_enc", NULL, '1' },
        { "generated/decls/entitydef/mods/localhel/hell_guard_shield.decl", "{ inherit = \"y\"; }", -1,
          "entityDef", "mods/localhel/hell_guard_shield", NULL, '2' },
    };
    static const fx_file HG_NEW[] = {   /* recreated: the same paths, new bytes */
        { "generated/decls/entitydef/mods/localhel/hell_guard_combo_enc.decl", "{ inherit = \"x2\"; }", -1,
          "entityDef", "mods/localhel/hell_guard_combo_enc", NULL, '3' },
        { "generated/decls/entitydef/mods/localhel/hell_guard_shield.decl", "{ inherit = \"y2\"; }", -1,
          "entityDef", "mods/localhel/hell_guard_shield", NULL, '4' },
    };
    GetTempPathA(sizeof tmp, tmp);
    _snprintf_s(root, sizeof root, _TRUNCATE, "%smodserve_rows_%lu\\mods", tmp, GetCurrentProcessId());
    strcpy_s(top, sizeof top, root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    remove_tree(top);
    mkdirs(root);
    memset(&row, 0, sizeof row);
    strcpy_s(row.salt, sizeof row.salt, "localhel");
    hash64('d', row.build);                 /* the build the map was saved with */
    names[0] = "mods/localhel/hell_guard_combo_enc";
    names[1] = "MODS/localhel/hell_guard_shield";   /* names fold case */
    row.names = names;
    row.name_count = 2;
    /* No folder of the salt: missing. */
    sh_modmanifest_list placed = { &row, 1 };
    const char *unrelated[] = { "snapmaps/unknown" };
    CHECK(sh_modserve_index_build(root) >= 0);
    CHECK(!sh_modserve_paste_ready(&placed, (const char *const *)names, 1));
    CHECK(sh_modserve_paste_ready(&placed, unrelated, 1));
    CHECK(HO(cause, sh_modserve_row_served(&row, HO_P(0))) == SH_MODSERVE_ROW_MISSING);
    CHECK(!strcmp(cause, "This map uses a mod that is not installed."));
    CHECK(HO(cause, sh_modserve_row_served_for(&row, "prefab", HO_P(0))) == SH_MODSERVE_ROW_MISSING &&
          !strcmp(cause, "This prefab uses a mod that is not installed."));

    /* The folder at the row's hash: served. */
    g_bundle_name = "Hell Guards";
    make_bundle(root, "localhel", "localhel", 'd', NULL, HG, 2, NULL);
    CHECK(sh_modserve_index_build(root) == 1);
    CHECK(sh_modserve_paste_ready(&placed, (const char *const *)names, 2));
    CHECK(HO(cause, sh_modserve_row_served(&row, HO_P(0))) == SH_MODSERVE_ROW_SERVED && !cause[0]);

    /* Recreated with the same salt and paths but new bytes (a new hash): the player's own map saved before the
     * author edited and rebuilt the folder follows the root at any build, in the editor, at Play and from My Maps
     * alike. */
    remove_tree(top);
    mkdirs(root);
    make_bundle(root, "hand-made", "localhel", 'e', NULL, HG_NEW, 2, NULL);
    CHECK(sh_modserve_index_build(root) == 1);
    {
        sh_modserve_bundle_ref ref;
        char e_hash[65];
        hash64('e', e_hash);
        CHECK(HO(cause, sh_modserve_row_served(&row, HO_P(0))) == SH_MODSERVE_ROW_SERVED && !cause[0]);
        CHECK(sh_modserve_row_build(&row, &ref) && !strcmp(ref.hash, e_hash) && !strcmp(ref.folder, "hand-made"));
        CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) >= 0);
        CHECK(HO(cause, sh_modserve_row_served(&row, HO_P(0))) == SH_MODSERVE_ROW_SERVED);
        CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR) >= 0);
        /* A pinned row is its composition only: no composition is installed, so the folder never serves it. */
        row.pinned = 1;
        CHECK(!sh_modserve_row_build(&row, &ref));
        CHECK(HO(cause, sh_modserve_row_served(&row, HO_P(0))) == SH_MODSERVE_ROW_MISSING);
        CHECK(!strcmp(cause, "This map uses an earlier version of Hell Guards that is not on this computer."));
        row.pinned = 0;
    }

    /* The folder at the hash that lacks one listed path: incomplete, naming it. */
    remove_tree(top);
    mkdirs(root);
    make_bundle(root, "localhel", "localhel", 'd', NULL, HG + 1, 1, NULL);
    CHECK(sh_modserve_index_build(root) == 1);
    CHECK(sh_modserve_paste_ready(&placed, (const char *const *)names + 1, 1));
    CHECK(!sh_modserve_paste_ready(&placed, (const char *const *)names, 2));
    CHECK(HO(cause, sh_modserve_row_served(&row, HO_P(0))) == SH_MODSERVE_ROW_INCOMPLETE);
    /* Named under the mod, never by its salt. */
    CHECK(!strcmp(cause, "Hell Guards is installed but does not provide "
                         "hell_guard_combo_enc, which this map uses."));
    /* More than three missing: the first three and the count. */
    names[2] = "mods/localhel/a";
    names[3] = "mods/localhel/b";
    names[4] = "mods/localhel/c";
    row.name_count = 5;
    CHECK(HO(cause, sh_modserve_row_served_for(&row, "prefab", HO_P(0))) == SH_MODSERVE_ROW_INCOMPLETE);
    CHECK(!strcmp(cause, "Hell Guards is installed but does not provide "
                         "hell_guard_combo_enc, a, b and 1 more, "
                         "which this prefab uses."));
    /* A row that lists no names (a map-level row) is served by its build alone. */
    row.name_count = 0;
    CHECK(HO(cause, sh_modserve_row_served(&row, HO_P(0))) == SH_MODSERVE_ROW_SERVED);
    /* Another salt's folder providing the names does not serve the row. */
    remove_tree(top);
    mkdirs(root);
    g_bundle_name = NULL;
    row.name_count = 2;
    {
        static const fx_file OTHER[] = {
            { "generated/decls/entitydef/mods/localoth/x.decl", "{ }", -1, "entityDef", "mods/localoth/x", NULL, '5' },
        };
        make_bundle(root, "localoth", "localoth", 'c', NULL, OTHER, 1, NULL);
    }
    CHECK(sh_modserve_index_build(root) == 1);
    CHECK(sh_modserve_row_served(&row, NULL) == SH_MODSERVE_ROW_MISSING);
    remove_tree(top);
    CHECK(sh_modserve_index_build(g_root) >= 0);
}

/* No file at one of DOOM's own names pulls its mod into a map's save closure, however the map reaches it. A DOOM
 * binary replacement (native/), a decl edit of a DOOM name and an editor tweak (local) are declared by a row only. */
typedef struct dep_seen { char names[512]; int bundles; } dep_seen;
static void dep_visit(void *context, const char *id, const char *hash, unsigned long long size,
                      const char *name)
{
    dep_seen *s = (dep_seen *)context;
    (void)hash; (void)size;
    if (name) { strcat_s(s->names, sizeof s->names, name); strcat_s(s->names, sizeof s->names, ";"); }
    else s->bundles++;
    (void)id;
}

/* A composition of the content cache (cache\content\served\<composition hash>) serves a map that declares it by that
 * hash, in the editor and in Play, and nothing else (R-LV2: the scope found a declared build at the root and in the
 * map's place only, so a pinned row's composition resolved but never served). */
static void test_composition_serves_its_map(void)
{
    char top[MAX_PATH], root[MAX_PATH], served[MAX_PATH], text[64];
    char *slash;
    const char *list[1];
    int was_on = sh_modserve_scope_enabled(), was_mode = sh_modserve_scope_mode_get();
    static const char CHASH[] = "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd";
    static const fx_file comp[] = {
        { "generated/decls/entitydef/mods/dcompos1/x.decl", "COMPOSED", -1, "entityDef", "mods/dcompos1/x", NULL, 'd' },
    };
    printf("-- a content cache composition serves the map that declares it\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\compmap\\mods", top);
    _snprintf_s(served, sizeof served, _TRUNCATE, "%s\\content\\served", mt_cache_dir(root));
    mkdirs(served);
    g_bundle_extra = "\"editor\":{\"tiles\":{\"unknown/unknown\":{\"order\":-99}}},";
    make_bundle(served, CHASH, "dcompos1", 'd', NULL, comp, 1, NULL);
    g_bundle_extra = NULL;
    {
        char work[128];
        snprintf(work, sizeof work, "%s.staging-123-456789", CHASH);
        make_bundle(served, work, "dcompos1", 'd', NULL, comp, 1, NULL);
        snprintf(work, sizeof work, "%s.old-456789", CHASH);
        make_bundle(served, work, "dcompos1", 'd', NULL, comp, 1, NULL);
    }
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 1);
    {
        sh_modserve_stats stats;
        sh_modserve_get_stats(&stats);
        CHECK(stats.bundles_seen == 1);
    }
    list[0] = CHASH;
    (void)sh_modserve_scope_set(list, 1, 1);
    CHECK(open_text("generated/decls/snapeditorentitydef/unknown/unknown.decl", text, sizeof text) == 0);
    CHECK(open_text("generated/decls/entitydef/mods/dcompos1/x.decl", text, sizeof text) && !strcmp(text, "COMPOSED"));
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) >= 0);
    CHECK(open_text("generated/decls/entitydef/mods/dcompos1/x.decl", text, sizeof text) && !strcmp(text, "COMPOSED"));
    {
        /* The row's sidecar names the view in force: a new composition of the row is a new view, and a sidecar that
         * names no view (a generation that is no file name, no "virtual", other builder rules) leaves the row with
         * nothing here. No folder of files beside it is ever read. */
        static const char invalid[] = "{\"complete\":true,\"virtual\":true,\"generation\":\"../unrelated\"}";
        static const char folder[] = "{\"complete\":true,\"generation\":\"1234567890abcdef1234567890abcdef\"}";
        fx_file newer = comp[0];
        char generation[128], side[MAX_PATH * 2], rules[256];
        newer.body = "HYDRATED";
        make_bundle(served, CHASH, "dcompos1", 'd', NULL, &newer, 1, NULL);
        CHECK(sh_modserve_index_build(root) == 1);
        CHECK(open_text("generated/decls/entitydef/mods/dcompos1/x.decl", text, sizeof text) && !strcmp(text, "HYDRATED"));
        snprintf(side, sizeof side, "%s\\%s.json", served, CHASH);
        write_file(side, invalid, strlen(invalid));
        CHECK(sh_modserve_index_build(root) == 0);
        snprintf(generation, sizeof generation, "%s.g-1234567890abcdef1234567890abcdef", CHASH);
        make_bundle(served, generation, "dcompos1", 'd', NULL, &newer, 1, NULL);
        write_file(side, folder, strlen(folder));
        CHECK(sh_modserve_index_build(root) == 0);
        snprintf(rules, sizeof rules, "{\"complete\":true,\"rules\":%d,\"virtual\":true,\"generation\":\"%032x\"}", SH_MB_RULES + 1, 1u);
        write_file(side, rules, strlen(rules));
        CHECK(sh_modserve_index_build(root) == 0);
        make_bundle(served, CHASH, "dcompos1", 'd', NULL, &newer, 1, NULL);
        CHECK(sh_modserve_index_build(root) == 1);
    }
    /* A map that does not declare it: nothing of it serves. */
    (void)sh_modserve_scope_set(NULL, 0, 1);
    CHECK(!open_text("generated/decls/entitydef/mods/dcompos1/x.decl", text, sizeof text));
    (void)sh_modserve_scope_mode(was_mode);
    (void)sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(was_on);
    CHECK(sh_modserve_index_build(g_root) >= 6);
}

/* In the editor, the root folder's build of a salt the map declares by a composition is inert but serves the
 * names under its salt that the composition does not carry (the Toybox shows the installed version's objects); on a
 * path both carry the composition wins; in Play the root build serves nothing. */
static void test_composition_overlay(void)
{
    char top[MAX_PATH], root[MAX_PATH], served[MAX_PATH], text[64];
    char *slash;
    const char *list[1];
    sh_modserve_scope_info si;
    int was_on = sh_modserve_scope_enabled(), was_mode = sh_modserve_scope_mode_get();
    static const char CHASH[] = "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd";
    static const char RHASH[] = "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee";
    static const fx_file comp[] = {
        { "generated/decls/entitydef/mods/dcompos1/x.decl", "COMPOSED", -1, "entityDef", "mods/dcompos1/x", NULL, 'd' },
    };
    static const fx_file local[] = {
        { "generated/decls/entitydef/mods/dcompos1/x.decl", "LOCAL-X", -1, "entityDef", "mods/dcompos1/x", NULL, 'e' },
        { "generated/decls/entitydef/mods/dcompos1/y.decl", "LOCAL-Y", -1, "entityDef", "mods/dcompos1/y",
          "[{\"type\":\"skeleton\",\"name\":\"md6/mesh/y.md6skl\"}]", 'e' },
        { "generated/skeleton/md6/mesh/y.bmd6skl", NULL, 0, "skeleton", "md6/mesh/y.md6skl", NULL, 'e' },
        { "generated/decls/snapeditorentitydef/mods/dcompos1/y.decl", "ROW-Y", -1, "snapEditorEntityDef",
          "mods/dcompos1/y", "[{\"type\":\"entityDef\",\"name\":\"mods/dcompos1/y\"}]", 'e' },
    };
    printf("-- the installed version of a composition's salt serves the names the composition lacks, in the editor only\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\overlaymap\\mods", top);
    _snprintf_s(served, sizeof served, _TRUNCATE, "%s\\content\\served", mt_cache_dir(root));
    mkdirs(served);
    g_bundle_extra = NULL;
    make_bundle(served, CHASH, "dcompos1", 'd', NULL, comp, 1, NULL);
    g_fx_restore = local[2].path;
    make_bundle(root, "dcompos1", "dcompos1", 'e', NULL, local, _countof(local), NULL);
    g_fx_restore = NULL;
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 2);
    list[0] = CHASH;
    (void)sh_modserve_scope_set(list, 1, 1);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    /* The editor: the composition's own path is the composition's; the extra name is the installed version's. */
    CHECK(open_text("generated/decls/entitydef/mods/dcompos1/x.decl", text, sizeof text) && !strcmp(text, "COMPOSED"));
    CHECK(open_text("generated/decls/entitydef/mods/dcompos1/y.decl", text, sizeof text) && !strcmp(text, "LOCAL-Y"));
    CHECK(sh_modserve_lookup(local[2].path, NULL));
    CHECK(sh_modserve_bundle_scope(RHASH, &si) && si.inert && si.names_live && !si.shadows_live && !si.requirements_live);
    /* Play: the installed version serves nothing. */
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) >= 0);
    CHECK(open_text("generated/decls/entitydef/mods/dcompos1/x.decl", text, sizeof text) && !strcmp(text, "COMPOSED"));
    CHECK(!open_text("generated/decls/entitydef/mods/dcompos1/y.decl", text, sizeof text));
    CHECK(!sh_modserve_lookup(local[2].path, NULL));
    CHECK(sh_modserve_bundle_scope(RHASH, &si) && si.inert && !si.names_live);
    (void)sh_modserve_scope_mode(was_mode);
    (void)sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(was_on);
    CHECK(sh_modserve_index_build(g_root) >= 6);
}

/* The refresh's items, as "<name>:gone=<0|1>;". */
typedef struct sn_seen { char order[4096]; } sn_seen;
static int sn_visit(void *context, const sh_modserve_refresh_item *it)
{
    sn_seen *s = (sn_seen *)context;
    size_t at = strlen(s->order);
    _snprintf_s(s->order + at, sizeof s->order - at, _TRUNCATE, "%s:gone=%d;", it->name ? it->name : "", it->gone);
    return 1;
}

/* A pinned row's composition is made with stand-ins while its unit downloads, then again in full at that hash when
 * the unit arrives. The stand-in's names are the product's: the rescan's refresh does not ask the engine to read
 * the stand-in's row again. */
static void test_standin_names_after_real(void)
{
    char top[MAX_PATH], root[MAX_PATH], served[MAX_PATH], path[MAX_PATH];
    char *slash;
    const char *lists[1];
    sn_seen seen;
    int was_on = sh_modserve_scope_enabled();
    static const char CHASH[] = "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd";
    static const char STANDIN_REQ[] =
        "generated/decls/snapeditorentitydef/mods/estand01/" SH_MODSERVE_STANDIN_DIR "/snapmaps/placeable/tyrant.decl";
    static const fx_file stood[] = {
        { "generated/decls/snapeditorentitydef/mods/estand01/" SH_MODSERVE_STANDIN_DIR "/snapmaps/placeable/tyrant.decl",
          "{ standin }", -1, "snapEditorEntityDef", "mods/estand01/" SH_MODSERVE_STANDIN_DIR "/snapmaps/placeable/tyrant",
          NULL, '7' },
        { "generated/decls/entitydef/mods/estand01/snapmaps/placeable/tyrant.decl", "{ inherit = \"snapmaps/unknown\"; }",
          -1, "entityDef", "mods/estand01/snapmaps/placeable/tyrant", NULL, '6' },
    };
    static const fx_file real[] = {
        { "generated/decls/entitydef/mods/estand01/snapmaps/placeable/tyrant.decl", "{ real }", -1, "entityDef",
          "mods/estand01/snapmaps/placeable/tyrant", NULL, '8' },
        { "generated/decls/snapeditorentitydef/mods/estand01/snapmaps/placeable/tyrant.decl", "{ real row }", -1,
          "snapEditorEntityDef", "mods/estand01/snapmaps/placeable/tyrant", NULL, '9' },
    };
    printf("-- the stand-ins' own names: not read again once the real composition serves\n");
    CHECK(sh_modserve_standin_name(STANDIN_REQ) && sh_modserve_standin_name("mods/x/" SH_MODSERVE_STANDIN_DIR "/a") &&
          sh_modserve_standin_name("decls/snapEditorEntityDef/" SH_MODSERVE_STANDIN_DIR "/snapmaps/x.decl") &&
          !sh_modserve_standin_name(real[0].path) && !sh_modserve_standin_name("mods/x/a" SH_MODSERVE_STANDIN_DIR "/b") &&
          !sh_modserve_standin_name(NULL));
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\standinmap\\mods", top);
    _snprintf_s(served, sizeof served, _TRUNCATE, "%s\\content\\served", mt_cache_dir(root));
    mkdirs(served);
    /* The unit is not here yet: the row's composition is its stand-ins, and the engine reads their row. */
    g_block_edits = "[], \"units_of\": [\"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc\"]";
    make_bundle(served, CHASH, "estand01", '7', NULL, stood, 2, NULL);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 1);
    lists[0] = CHASH;
    (void)sh_modserve_scope_set(lists, 1, 1);
    memset(&seen, 0, sizeof seen);
    (void)sh_modserve_each_refresh(sn_visit, &seen);
    {
        char got[64];
        CHECK(open_text(STANDIN_REQ, got, sizeof got) == 1);
        CHECK(open_text(stood[1].path, got, sizeof got) == 1);
    }
    /* The unit arrived: the composition is made again in full at its hash, without the stand-ins. */
    make_bundle(served, CHASH, "estand01", '8', NULL, real, 2, NULL);
    g_block_edits = NULL;
    (void)sh_modserve_index_rescan();
    (void)sh_modserve_scope_set(lists, 1, 1);
    memset(&seen, 0, sizeof seen);
    (void)sh_modserve_each_refresh(sn_visit, &seen);
    printf("   refresh offered: %s\n", seen.order);
    CHECK(strstr(seen.order, "mods/estand01/snapmaps/placeable/tyrant:gone=0;") != NULL);   /* the real def */
    CHECK(strstr(seen.order, SH_MODSERVE_STANDIN_DIR) == NULL);
    (void)sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(was_on);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\standinmap", top);
    remove_tree(path);
    CHECK(sh_modserve_index_build(g_root) >= 6);
}

static char g_direct_test_actor[160], g_direct_test_row[96];
static int g_direct_covered, g_direct_offers;

static int direct_test_exists(const char *name)
{
    return !strcmp(name, "snapmaps/unknown") || !strcmp(name, "mods/route999/has_tile") ||
           !strcmp(name, "mods/route999/thing") || (g_direct_covered && !strcmp(name, "mods/route999/wanderer"));
}

static int direct_test_admit(const char *actor, const char *row)
{
    g_direct_offers++;
    char path[256], target[200];
    unsigned char *body = NULL;
    size_t len = 0;
    strcpy_s(g_direct_test_actor, sizeof g_direct_test_actor, actor);
    strcpy_s(g_direct_test_row, sizeof g_direct_test_row, row);
    snprintf(path,sizeof path,"decltree/snapeditorentitydef/%s.decl",row);
    CHECK(sh_modserve_probe_claims(path));
    snprintf(path,sizeof path,"generated/decls/snapeditorentitydef/%s.decl",row);
    snprintf(target,sizeof target,"entityDef = \"%s\"",actor);
    CHECK(sh_modserve_open(path,&body,&len)==1 && body && len && strstr((char *)body,target) &&
          !strstr((char *)body,"flags") && strstr((char *)body,"inherit = \"unknown/unknown\""));
    if (body) HeapFree(GetProcessHeap(),0,body);
    return 1;
}

static void check_actor_play(const char *actor, const char *cls, int inert)
{
    static const char pose[] = "{ inherit = \"original\"; class = \"idAI2\"; edit = {"
        "spawnPosition = { x = -1200; y = 1000; z = 0.25; }"
        "spawnOrientation = { mat = { mat[0] = { x = 1; } mat[1] = { y = 1; } } }"
        "actorConstants = { health = 700; } aiEditable = { behaviors = { decl = \"my/brain\"; } } } }";
    char *owner = NULL;
    const char *projected = sh_modserve_actor_play_text(actor, cls, pose, &owner);
    if (inert) {
        CHECK(owner && projected == owner && strstr(projected,"inherit = \"snapmaps/unknown\";") &&
              strstr(projected,"class = \"idEntity\";") && strstr(projected,"x = -1200;") &&
              strstr(projected,"z = 0.25;") && strstr(projected,"spawnOrientation") && strstr(projected,"mat[1]") &&
              !strstr(projected,"idAI2") && !strstr(projected,"actorConstants") && !strstr(projected,"my/brain"));
    } else CHECK(projected == pose && !owner);
    free(owner);
}

static void test_direct_actor_rows(void)
{
#define ACTOR(name, text) {"generated/decls/entitydef/mods/route999/" name ".decl", text, -1, "entityDef", "mods/route999/" name, NULL, '1'}
    static const fx_file defs[] = {
        ACTOR("wanderer", "{ inherit = \"entities/unusual/base\"; }"),
        ACTOR("unusual/base", "{ class = \"idAI2\"; }"),
        ACTOR("has_tile", "{ class = \"idAI2\"; }"),
        ACTOR("thing", "{ class = \"idEntity\"; }"),
        ACTOR("foreign", "{ inherit = \"mods/route888/unusual/base\"; }"),
        ACTOR("cycle", "{ inherit = \"entities/cycle\"; }"),
        ACTOR("absent", SH_MODSERVE_STANDIN_CLASS("idAI2"))
    };
#undef ACTOR
    static const fx_file other[] = {{"generated/decls/entitydef/mods/route888/unusual/base.decl",
        "{ class = \"idAI2\"; }", -1,"entityDef","mods/route888/unusual/base",NULL,'2'}};
    static const fx_file older[] = {{"generated/decls/entitydef/mods/route999/wanderer.decl",
        "{ class = \"idProjectile\"; }", -1,"entityDef","mods/route999/wanderer",NULL,'3'},
        {"generated/decls/entitydef/mods/route999/absent.decl", SH_MODSERVE_STANDIN_CLASS("idAI2"),
          -1,"entityDef","mods/route999/absent",NULL,'3'},
        {"generated/decls/snapeditorentitydef/mods/route999/" SH_MODSERVE_STANDIN_DIR "/absent.decl", "{}",
          -1,"snapEditorEntityDef","mods/route999/" SH_MODSERVE_STANDIN_DIR "/absent",NULL,'3'}};
#define E(cls, name) "{\"entityDef\":{\"className\":\"" cls "\",\"inherit\":\"" name "\"}}"
    static const char map[] = "{\"entities\":[" E("idAI2","mods/route999/wanderer") "," E("idAI2","mods/route999/has_tile")
        "," E("idAI2","mods/route999/wanderer") "," E("idAI2","mods/route999/wanderer")
        "," E("idAI2","mods/route999/thing") "," E("idAI2","mods/route999/cycle") "," E("idAI2","mods/route999/foreign")
        "," E("idAI2","mods/route999/missing") "," E("idEntity","mods/route999/unusual/base")
        "," E("idAI2","mods/route888/unusual/base") "],\"unrelated\":" E("idAI2","mods/route999/unusual/base") "}";
#undef E
    char root[MAX_PATH], served[MAX_PATH], previous[65], hash[65];
    const char *hashes[]={hash};
    snprintf(root,sizeof root,"%s-direct\\mods",g_root);
    mkdirs(root);
    make_bundle(root,"named","route999",'a',NULL,defs,(int)(sizeof defs/sizeof defs[0]),NULL);
    make_bundle(root,"foreign","route888",'b',NULL,other,1,NULL);
    snprintf(served,sizeof served,"%s\\content\\served",mt_cache_dir(root));
    mkdirs(served);
    make_bundle(served,hash64('d',previous),"route999",'d',NULL,older,(int)(sizeof older/sizeof older[0]),NULL);
    CHECK(sh_modserve_index_build(root)==3);
    sh_modserve_scope_enable(1);
    sh_modserve_scope_set(NULL,0,1);
    CHECK(sh_modserve_direct_actor_rows(map,sizeof map-1,direct_test_exists,direct_test_admit)==0);
    hash64('a',hash);
    sh_modserve_scope_set(hashes,1,1);
    CHECK(sh_modserve_direct_actor_rows(map,sizeof map-1,direct_test_exists,direct_test_admit)==1);
    CHECK(!strcmp(g_direct_test_actor,"mods/route999/wanderer"));
    CHECK(sh_modserve_iterator_uses("mods/route999/wanderer"));
    CHECK(sh_modserve_iterator_uses("mods/route999/has_tile"));
    CHECK(sh_modserve_iterator_uses("mods/route999/unusual/base")); /* edited direct placement before reload */
    CHECK(sh_modserve_iterator_uses("mods/route999/thing")); /* The map overrides its generic parent with idAI2. */
    CHECK(!sh_modserve_iterator_uses("mods/route999/cycle"));
    CHECK(!sh_modserve_iterator_uses("mods/route999/foreign"));
    CHECK(!sh_modserve_iterator_uses("mods/route999/missing"));
    CHECK(!sh_modserve_iterator_uses("ai/demon/baron_coop"));
    check_actor_play("mods/route999/wanderer","idAI2",0);
    check_actor_play("mods/route999/absent","idAI2",0);
    CHECK(!sh_modserve_level_hides("mods/route999/absent"));
    check_actor_play("mods/route999/missing","idAI2",1);
    check_actor_play("mods/route888/unusual/base","idAI2",1);
    check_actor_play("mods/route999/missing","idEntity",0);
    check_actor_play("ai/demon/baron_coop","idAI2",0);
    check_actor_play("snapmaps/unknown","idAI2",0);
    CHECK(g_direct_offers == 1 && sh_modserve_actor_enabled(g_direct_test_row));
    CHECK(sh_modserve_direct_actor_rows(map,sizeof map-1,direct_test_exists,direct_test_admit)==0 && g_direct_offers==2);
    g_direct_covered=1;
    CHECK(sh_modserve_refresh_actor_rows(direct_test_exists,direct_test_admit)==1 && !sh_modserve_actor_enabled(g_direct_test_row));
    g_direct_covered=0;
    CHECK(sh_modserve_refresh_actor_rows(direct_test_exists,direct_test_admit)==1 && g_direct_offers==3);
    sh_modserve_scope_set(NULL,0,1);
    CHECK(sh_modserve_refresh_actor_rows(direct_test_exists,direct_test_admit)==1 && !sh_modserve_has_actor_rows());
    CHECK(!sh_modserve_iterator_uses("mods/route999/wanderer") && !sh_modserve_iterator_uses("mods/route999/has_tile"));
    CHECK(!sh_modserve_iterator_uses("mods/route999/thing"));
    sh_modserve_scope_set(hashes,1,1);
    CHECK(sh_modserve_refresh_actor_rows(direct_test_exists,direct_test_admit)==1 && g_direct_offers==4);
    CHECK(sh_modserve_direct_actor_rows("{}",2,direct_test_exists,direct_test_admit)==1 && !sh_modserve_has_actor_rows());
    CHECK(!sh_modserve_actor_enabled(g_direct_test_row));
    CHECK(sh_modserve_restore_actor_rows(direct_test_exists,direct_test_admit)==1 && sh_modserve_actor_enabled(g_direct_test_row));
    hashes[0]=previous;
    sh_modserve_scope_set(hashes,1,1);
    check_actor_play("mods/route999/absent","idAI2",1);
    CHECK(sh_modserve_level_hides("mods/route999/absent"));
    CHECK(!sh_modserve_iterator_uses("mods/route999/absent"));
    CHECK(sh_modserve_refresh_actor_rows(direct_test_exists,direct_test_admit)==1 && !sh_modserve_has_actor_rows());
    hashes[0]=hash;
    sh_modserve_scope_set(hashes,1,1);
    CHECK(sh_modserve_refresh_actor_rows(direct_test_exists,direct_test_admit)==1 && sh_modserve_actor_enabled(g_direct_test_row));
    char named[MAX_PATH], request[256];
    snprintf(request,sizeof request,"decltree/snapeditorentitydef/%s.decl",g_direct_test_row);
    snprintf(named,sizeof named,"%s\\named",root);
    remove_tree(named);
    CHECK(sh_modserve_index_build(root)==2);
    check_actor_play("mods/route999/wanderer","idAI2",1);
    make_bundle(root,"named","route999",'a',NULL,defs,(int)(sizeof defs/sizeof defs[0]),"{\"validated\": false, \"firstCause\": \"damaged source\"}");
    (void)sh_modserve_index_build(root);
    check_actor_play("mods/route999/wanderer","idAI2",1);
    make_bundle(root,"named","route999",'a',NULL,defs,(int)(sizeof defs/sizeof defs[0]),NULL);
    (void)sh_modserve_index_build(root);
    check_actor_play("mods/route999/wanderer","idAI2",0);
    remove_tree(named);
    (void)sh_modserve_index_build(root);
    CHECK(sh_modserve_refresh_actor_rows(direct_test_exists,direct_test_admit)==1 && !sh_modserve_probe_claims(request));
    CHECK(!sh_modserve_direct_actor_rows(NULL,0,direct_test_exists,direct_test_admit));
    CHECK(!sh_modserve_probe_claims("decltree/snapeditorentitydef/custom/direct_actors/missing.decl"));
    sh_modserve_scope_enable(0);
    remove_tree(root);
    CHECK(sh_modserve_index_build(g_root)>=6);
}

/* A local or portable prefab can borrow only its verified build before the first object is placed.
 * A 64-parent chain and a cycle exercise the same lookup used by the map-load path. */
static void test_direct_actor_prefab(void)
{
    static const char map[] = "{\"entities\":[{\"entityDef\":{\"className\":\"idAI2\",\"inherit\":\"mods/chain001/actor0\"}}]}";
    static const char cycle[] = "{\"entities\":[{\"entityDef\":{\"className\":\"idAI2\",\"inherit\":\"mods/chain001/loop\"}}]}";
    static const char other[] = "{\"entities\":[{\"entityDef\":{\"className\":\"idAI2\",\"inherit\":\"mods/other002/actor\"}}]}";
    static fx_file files[66];
    static char paths[66][96], names[66][48], bodies[66][76];
    static const fx_file foreign = {"generated/decls/entitydef/mods/other002/actor.decl", "{ class = \"idAI2\"; }",
        -1, "entityDef", "mods/other002/actor", NULL, 'b'};
    char root[MAX_PATH], served[MAX_PATH], hash[65], stored[65], before[96], foreign_id[96];
    const char *one[] = {hash};
    sh_modmanifest_row row = {0};
    sh_modmanifest_list rows = {0};
    snprintf(root, sizeof root, "%s-prefab\\mods", g_root);
    mkdirs(root);
    for (int i = 0; i < 66; ++i) {
        if (i == 65) strcpy_s(names[i], sizeof names[i], "mods/chain001/loop");
        else snprintf(names[i], sizeof names[i], "mods/chain001/actor%d", i);
        snprintf(paths[i], sizeof paths[i], "generated/decls/entitydef/%s.decl", names[i]);
        if (i == 64) strcpy_s(bodies[i], sizeof bodies[i], "{ class = \"idEntity\"; }");
        else if (i == 65) strcpy_s(bodies[i], sizeof bodies[i], "{ inherit = \"mods/chain001/loop\"; }");
        else snprintf(bodies[i], sizeof bodies[i], "{ inherit = \"mods/chain001/actor%d\"; }", i + 1);
        files[i] = (fx_file){paths[i], bodies[i], -1, "entityDef", names[i], NULL, 'a'};
    }
    make_bundle(root, "different", "other002", 'b', NULL, &foreign, 1, NULL);
    make_bundle(root, "chain", "chain001", 'a', NULL, files, 66, NULL);
    snprintf(served, sizeof served, "%s\\content\\served", mt_cache_dir(root));
    mkdirs(served);
    hash64('d',stored);
    make_bundle(served, stored, "chain001", 'd', NULL, files, 66, NULL);
    CHECK(sh_modserve_index_build(root) == 3);
    sh_modserve_scope_enable(1);
    hash64('b',hash);
    sh_modserve_scope_set(one,1,1);
    CHECK(sh_modserve_direct_actor_rows(other,sizeof other-1,direct_test_exists,direct_test_admit));
    strcpy_s(foreign_id,sizeof foreign_id,g_direct_test_row);
    strcpy_s(row.salt,sizeof row.salt,"chain001");
    strcpy_s(row.build,sizeof row.build,SH_MODMANIFEST_LOCAL_BUILD);
    rows.rows=&row;
    rows.count=1;
    CHECK(sh_modserve_prefab_actor_rows(map,sizeof map-1,&rows,direct_test_exists,direct_test_admit));
    strcpy_s(before,sizeof before,g_direct_test_row);
    CHECK(sh_modserve_actor_prefab_pending() && sh_modserve_actor_enabled(before) && sh_modserve_actor_enabled(foreign_id));
    CHECK(!sh_modserve_iterator_uses("mods/chain001/actor0") && sh_modserve_iterator_uses("mods/other002/actor"));
    CHECK(sh_modserve_finish_actor_rows(NULL,0,direct_test_exists,direct_test_admit));
    CHECK(!sh_modserve_actor_prefab_pending() && !sh_modserve_actor_enabled(before) && sh_modserve_actor_enabled(foreign_id));
    CHECK(!sh_modserve_prefab_actor_rows(cycle,sizeof cycle-1,&rows,direct_test_exists,direct_test_admit));
    CHECK(!sh_modserve_finish_actor_rows(NULL,0,direct_test_exists,direct_test_admit));
    row.pinned=1;
    hash64('9', row.build);
    CHECK(sh_modserve_prefab_files((const char (*)[65])&stored,1)==1);
    CHECK(!sh_modserve_prefab_actor_rows(map,sizeof map-1,&rows,direct_test_exists,direct_test_admit));
    CHECK(!sh_modserve_actor_enabled(before) && sh_modserve_actor_enabled(foreign_id));
    strcpy_s(row.build,sizeof row.build,stored);
    CHECK(sh_modserve_prefab_actor_rows(map,sizeof map-1,&rows,direct_test_exists,direct_test_admit));
    CHECK(sh_modserve_refresh_actor_rows(direct_test_exists,direct_test_admit)==0 && sh_modserve_actor_enabled(before));
    strcpy_s(hash,sizeof hash,stored);
    sh_modserve_scope_set(one,1,1);
    sh_modserve_prefab_files(NULL,0);
    (void)sh_modserve_finish_actor_rows(map,sizeof map-1,direct_test_exists,direct_test_admit);
    CHECK(!sh_modserve_actor_prefab_pending() && sh_modserve_actor_enabled(before) && !sh_modserve_actor_enabled(foreign_id));
    CHECK(sh_modserve_iterator_uses("mods/chain001/actor0") && !sh_modserve_iterator_uses("mods/other002/actor"));
    CHECK(!sh_modserve_direct_actor_rows(map,sizeof map-1,direct_test_exists,direct_test_admit) && sh_modserve_actor_enabled(before));
    sh_modserve_direct_actor_rows(NULL,0,direct_test_exists,direct_test_admit);
    sh_modserve_scope_enable(0);
    remove_tree(root);
    CHECK(sh_modserve_index_build(g_root)>=6);
}

static int direct_test_derives(const char *cls, const char *base)
{
    if (!strcmp(base, "unresolved")) return -1;
    if (!strcmp(cls, "idAI2")) return !strcmp(base, "idActor") || !strcmp(base, "idEntity");
    if (!strcmp(cls, "idProp2")) return !strcmp(base, "idEntity") || !strcmp(base, "idAnimatedEntity");
    if (!strcmp(cls, "idArcadeScoreBonus")) return !strcmp(base, "idEntity") || !strcmp(base, "idProp2");
    return 0;
}

static void test_direct_actor_class_override(void)
{
    static const struct { const char *cls, *parent; int row, iterator; } cases[] = {
        {"idAI2", "test/generic", 1, 1},
        {"idAI2", "test/actor", 1, 1},
        {"idAI2", "snapmaps/unknown", 0, 1},
        {"idAI2", "test/unrelated", 0, 0},
        {"idAI2", "test/invalid", 0, 0},
        {"idAI2", "test/unavailable", 0, 0},
        {"idAI2", "test/malformed", 0, 0},
        {"idAI2", "test/missing", 0, 0},
        {"idEntity", "test/generic", 1, 0},
        {"idProp2", "test/generic", 1, 0},
        {"idProp2", "test/unrelated", 0, 0},
        {"idWorldspawn", "test/generic", 0, 0},
        {"idSnapEntity", "test/generic", 0, 0}
    };
    sh_mb_stock_ops stock = {0};
    stock.identify = cs_identify;
    stock.read = cs_read;
    sh_mb_set_stock_ops(&stock);
    sh_modserve_set_actor_derives(direct_test_derives);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        char map[256];
        int before = g_direct_offers;
        int len = snprintf(map, sizeof map, "{\"entities\":[{\"entityDef\":{\"className\":\"%s\",\"inherit\":\"%s\"}}]}",
                           cases[i].cls, cases[i].parent);
        CHECK(sh_modserve_uses_stock_actor(map, len, direct_test_exists) == cases[i].row);
        CHECK(sh_modserve_direct_actor_rows(map, len, direct_test_exists, direct_test_admit) == cases[i].row);
        CHECK(g_direct_offers == before + cases[i].row);
        if (cases[i].row) CHECK(!strcmp(g_direct_test_actor, cases[i].parent));
        if (!strcmp(cases[i].cls, "idAI2"))
            CHECK(sh_modserve_iterator_uses(cases[i].parent) == cases[i].iterator);
        sh_modserve_direct_actor_rows(NULL, 0, direct_test_exists, direct_test_admit);
    }
    /* Non-AI campaign entityDef with hideRenderModel=true resolves attachments[0].renderModel + scale on the derived row,
     * suppresses unknown/unknown's permanent bounds/label gizmo, and never enters For Each AI. */
    {
        char path[256];
        unsigned char *body = NULL;
        size_t len = 0;
        CHECK(sh_modserve_ensure_actor_row("idArcadeScoreBonus", "test/prop_mine", direct_test_exists, direct_test_admit) == 1);
        CHECK(!sh_modserve_iterator_uses("test/prop_mine"));
        snprintf(path, sizeof path, "generated/decls/snapeditorentitydef/%s.decl", g_direct_test_row);
        CHECK(sh_modserve_open(path, &body, &len) == 1 && body != NULL);
        if (body) {
            CHECK(strstr((const char *)body, "renderModelName = \"zion/props/arcademine.md6\";") != NULL);
            CHECK(strstr((const char *)body, "x = 1.5;") != NULL);
            CHECK(strstr((const char *)body, "alwaysDrawBounds = false;") != NULL);
            CHECK(strstr((const char *)body, "alwaysDrawLabel = false;") != NULL);
            HeapFree(GetProcessHeap(), 0, body);
        }
        sh_modserve_direct_actor_rows(NULL, 0, direct_test_exists, direct_test_admit);
    }
    sh_modserve_set_actor_derives(NULL);
    CHECK(sh_modserve_iterator_uses("test/generic") && !sh_modserve_iterator_uses("test/actor"));
    sh_mb_set_stock_ops(NULL);
}

static void test_enemy_behavior(void)
{
    enum { parents = 64 };
    static const char salt[] = "enemies1";
    static const char actor[] = "mods/enemies1/actors/one";
    static const char behavior[] = "mods/enemies1/decisions/one";
    static const fx_file files[] = {
        {"generated/decls/entitydef/mods/enemies1/actors/one.decl", "{ inherit = \"entities/actors/base\"; }",
         -1, "entityDef", "mods/enemies1/actors/one", NULL, '1'},
        {"generated/decls/entitydef/mods/enemies1/actors/base.decl",
         "{ edit = { aiEditable = { behaviors = { decl = \"decls/aibehavior/decisions/one\"; } } } }",
         -1, "entityDef", "mods/enemies1/actors/base", NULL, '2'},
        {"generated/decls/aibehavior/mods/enemies1/decisions/one.decl", "{}", -1, "aiBehavior",
         "mods/enemies1/decisions/one", NULL, '3'},
        {"generated/decls/entitydef/mods/enemies1/actors/stock.decl",
         "{ inherit = \"entities/actors/base\"; edit = { aiEditable = { behaviors = { decl = \"ai/default\"; } } } }",
         -1, "entityDef", "mods/enemies1/actors/stock", NULL, '4'},
        {"generated/decls/entitydef/mods/enemies1/actors/missing.decl",
         "{ edit = { aiEditable = { behaviors = { decl = \"mods/enemies1/actors/base\"; } } } }",
         -1, "entityDef", "mods/enemies1/actors/missing", NULL, '5'},
        {"generated/decls/entitydef/mods/enemies1/actors/loop.decl", "{ inherit = \"entities/actors/loop2\"; }",
         -1, "entityDef", "mods/enemies1/actors/loop", NULL, '6'},
        {"generated/decls/entitydef/mods/enemies1/actors/loop2.decl", "{ inherit = \"entities/actors/LOOP\"; }",
         -1, "entityDef", "mods/enemies1/actors/loop2", NULL, '7'},
        {"generated/decls/entitydef/mods/enemies1/actors/orphan.decl", "{ inherit = \"entities/actors/absent\"; }",
         -1, "entityDef", "mods/enemies1/actors/orphan", NULL, '8'}
    };
    fx_file combined[_countof(files) + parents];
    char paths[parents][96], names[parents][64], bodies[parents][64];
    char root[MAX_PATH], top[MAX_PATH], hash[65], *resolved, *slash;
    const char *pins[] = {hash};
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\enemy-behavior\\mods", top);
    mkdirs(root);
    hash64('a', hash);
    memcpy(combined, files, sizeof files);
    for (int i = 0; i < parents; ++i) {
        snprintf(names[i], sizeof names[i], "mods/enemies1/chain/%d", i);
        snprintf(paths[i], sizeof paths[i], "generated/decls/entitydef/%s.decl", names[i]);
        if (i + 1 < parents) snprintf(bodies[i], sizeof bodies[i], "{ inherit = \"entities/chain/%d\"; }", i + 1);
        else strcpy_s(bodies[i], sizeof bodies[i], "{ inherit = \"entities/actors/base\"; }");
        combined[_countof(files) + i] = (fx_file){paths[i], bodies[i], -1, "entityDef", names[i], NULL, '9'};
    }
    make_bundle(root, salt, salt, 'a', NULL, combined, (int)_countof(combined), NULL);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 1);
    sh_modserve_scope_set(NULL, 0, 1);
    CHECK(!sh_modserve_enemy_behavior(salt, actor));
    sh_modserve_scope_set(pins, 1, 1);
    resolved = sh_modserve_enemy_behavior(salt, actor);
    CHECK(resolved && !strcmp(resolved, behavior));
    free(resolved);
    CHECK(!sh_modserve_enemy_behavior(salt, "mods/enemies1/actors/stock"));
    CHECK(!sh_modserve_enemy_behavior(salt, "mods/enemies1/actors/missing"));
    CHECK(!sh_modserve_enemy_behavior("othersalt", actor));
    CHECK(!sh_modserve_enemy_behavior(salt, "mods/enemies1/actors/loop"));
    CHECK(!sh_modserve_enemy_behavior(salt, "mods/enemies1/actors/orphan"));
    resolved = sh_modserve_enemy_behavior(salt, names[0]);
    CHECK(resolved && !strcmp(resolved, behavior));
    free(resolved);
    sh_modserve_scope_enable(0);
    CHECK(sh_modserve_index_build(g_root) >= 6);
}

static void test_custom_static_model(void)
{
    const char *binary = "mods/propmesh/models/crate.bmodel";
    const char *cooked = "cooked/model/mods/propmesh/models/crate.bmodel";
    const char *placements[] = {binary, "mods/propmesh/models/crate.lwo", cooked};
    const char *clip = "md6/mods/propmesh/crate_hull.lwo";
    const char *cm = "generated/cm/md6/mods/propmesh/crate_hull.bcm";
    const fx_file mesh[] = {{cooked, "CRATE", -1, "model", cooked, NULL, '1'},
                            {cm, "BCM8", -1, "cm", cm, NULL, '2'}};
    char root[MAX_PATH], bytes[16];
    sh_modserve_hit hit;
    snprintf(root, sizeof root, "%s\\..\\custom-static\\mods", g_root);
    make_bundle(root, "propmesh", "propmesh", 'a', NULL, mesh, 2, NULL);
    CHECK(sh_modserve_index_build(root) == 1);
    dep_seen clips = {0};
    CHECK(sh_modserve_root_carries("propmesh", clip) == 1);
    CHECK(modserve_bundles_for_names_visit(&clip, 1, dep_visit, &clips) == 1 && strstr(clips.names, clip));
    CHECK(sh_modserve_lookup(binary, &hit) == 1 && !strcmp(hit.bundle_id, "propmesh"));
    CHECK(open_text(binary, bytes, sizeof bytes) == 1 && !strcmp(bytes, "CRATE"));
    CHECK(open_text(cooked, bytes, sizeof bytes) == 1 && !strcmp(bytes, "CRATE"));
    CHECK(sh_modserve_lookup("mods/othermod/models/crate.bmodel", &hit) == 0);
    for (size_t i = 0; i < _countof(placements); ++i) {
        dep_seen seen = {0};
        CHECK(sh_modserve_static_model_same(cooked, placements[i]));
        CHECK(sh_modserve_root_carries("propmesh", placements[i]) == 1);
        CHECK(modserve_bundles_for_names_visit(&placements[i], 1, dep_visit, &seen) == 1 &&
              strstr(seen.names, placements[i]));
    }
    CHECK(!sh_modserve_static_model_same(cooked, "mods/othermod/models/crate.bmodel"));
    CHECK(sh_modserve_index_build(g_root) >= 6);
}

static void test_shared_stock_dependencies(void)
{
#define SHARED_MESH "cooked/model/models/props/card.bmodel"
    static const fx_file key[] = {
        {"generated/decls/entitydef/mods/keypack1/key.decl", "{}", -1, "entityDef", "mods/keypack1/key",
         "[{\"type\":\"model\",\"name\":\"" SHARED_MESH "\"}]", '1'},
        {SHARED_MESH, NULL, 0, "model", SHARED_MESH, NULL, '5'},
        {"generated/decls/entitydef/mods/keypack1/linked.decl", "{}", -1, "entityDef", "mods/keypack1/linked",
         "[{\"type\":\"entityDef\",\"name\":\"mods/aliasmod/stock\"}]", '3'}
    };
    static const fx_file alias = {"generated/decls/entitydef/mods/aliasmod/stock.decl", NULL, 0, "entityDef",
                                  "mods/aliasmod/stock", NULL, '4'};
    static const fx_file changed = {SHARED_MESH, "CHANGED", -1, "model", SHARED_MESH, NULL, '7'};
    const char *object[] = {"mods/keypack1/key"}, *linked[] = {"mods/keypack1/linked"};
    char owner[65], replacement[65], bytes[40];
    char out[3][SH_MODSERVE_HASH_HEX + 1], root[MAX_PATH];
    const char *pins[] = {replacement, owner};
    int local_winners = 0;
    hash64('a', owner); hash64('d', replacement);
    for (int round = 0; round < 2; ++round) {
        const char *other = round ? "aaacopy1" : "zzzcopy1";
        dep_seen seen = {0};
        sh_modserve_hit hit;
        fx_file different = key[1];
        int local;
        _snprintf_s(root, sizeof root, _TRUNCATE, "%s-stock-%d", g_root, round);
        g_fx_restore = SHARED_MESH;
        if (round) make_bundle(root, other, other, 'b', NULL, &key[1], 1, NULL);
        make_bundle(root, "keypack1", "keypack1", 'a', NULL, key, _countof(key), NULL);
        if (!round) make_bundle(root, other, other, 'b', NULL, &key[1], 1, NULL);
        g_fx_restore = alias.path;
        g_fx_stock_source = "generated/decls/entitydef/stock/source.decl";
        make_bundle(root, "aliasmod", "aliasmod", 'c', NULL, &alias, 1, NULL);
        g_fx_restore = g_fx_stock_source = NULL;
        CHECK(sh_modserve_index_build(root) == 3);
        local = sh_modserve_lookup_indexed(SHARED_MESH, &hit);
        CHECK(local);
        local = local && !strcmp(hit.bundle_id, "keypack1");
        local_winners += local;
        CHECK(!sh_modserve_lookup("generated/decls/env/snapmap/base.decl", NULL));
        CHECK(!sh_modserve_replaces_resource("generated/decls/env/snapmap/base.decl"));
        CHECK(sh_modserve_lookup(SHARED_MESH, &hit) && hit.is_stock && !strcmp(hit.stock_source, SHARED_MESH));
        CHECK(!sh_modserve_replaces_resource(SHARED_MESH));
        CHECK(sh_modserve_lookup(alias.path, &hit) && hit.is_stock && strcmp(hit.stock_source, alias.path));
        CHECK(sh_modserve_replaces_resource(alias.path));
        CHECK(modserve_bundles_for_names(object, 1, out, 3) == 1 && !strcmp(out[0], owner));
        CHECK(modserve_bundles_for_names_visit(object, 1, dep_visit, &seen) == 1);
        CHECK(strstr(seen.names, object[0]) && seen.bundles == 0);
        /* A mod is whole in itself: a file that names another mod's name brings that mod into no map, and
         * neither does a DOOM file two mods point at (the object's own build holds its own pointer). */
        CHECK(modserve_bundles_for_names(linked, 1, out, 3) == 1 && !strcmp(out[0], owner));
        memset(&seen, 0, sizeof seen);
        CHECK(modserve_bundles_for_names_visit(linked, 1, dep_visit, &seen) == 1 && strstr(seen.names, linked[0]) &&
              seen.bundles == 0);

        /* Another mod's pointer at the same DOOM path with another fingerprint changes nothing either, whichever
         * of the two the index serves at that path. */
        different.blob = '8';
        g_fx_restore = SHARED_MESH;
        make_bundle(root, other, other, 'b', NULL, &different, 1, NULL);
        g_fx_restore = NULL;
        CHECK(sh_modserve_index_rescan() == 3);
        CHECK(modserve_bundles_for_names(object, 1, out, 3) == 1 && !strcmp(out[0], owner));
        CHECK(modserve_bundles_for_names(linked, 1, out, 3) == 1 && !strcmp(out[0], owner));

        /* A map's explicitly attached edit still supplies its replacement bytes. */
        make_bundle(root, "replace1", "replace1", 'd', "\"" SHARED_MESH "\"", &changed, 1, NULL);
        CHECK(sh_modserve_index_rescan() == 4);
        sh_modserve_scope_enable(1);
        sh_modserve_scope_set(pins, 2, 1);
        CHECK(open_text(SHARED_MESH, bytes, sizeof bytes) == 1 && !strcmp(bytes, "CHANGED"));
        CHECK(sh_modserve_lookup(SHARED_MESH, &hit) && !hit.is_stock);
        CHECK(sh_modserve_replaces_resource(SHARED_MESH));
        CHECK(modserve_bundles_for_names(object, 1, out, 3) == 1 && !strcmp(out[0], owner));
        CHECK(open_text(SHARED_MESH, bytes, sizeof bytes) == 1 && !strcmp(bytes, "CHANGED"));
        sh_modserve_scope_set(NULL, 0, 0);
        sh_modserve_scope_enable(0);
    }
    CHECK(local_winners == 1);
    CHECK(sh_modserve_index_build(g_root) >= 6);
#undef SHARED_MESH
}

static void test_dependency_names(void)
{
    char top[MAX_PATH], root[MAX_PATH], out[4][SH_MODSERVE_HASH_HEX + 1], ha[65], hc[65];
    char *slash;
    dep_seen seen;
    static const fx_file ivy[] = {
        { "cooked/model/models/modular/airlock/air_lock_shell.bmodel", "AIRLOCKBYTES", -1, "model",
          "cooked/model/models/modular/airlock/air_lock_shell.bmodel", NULL, 'a' },
    };
    static const fx_file jo[] = { { LIFT, "JOLIFT", -1, "snapEditorEntityDef", "func/lift", NULL, 'b' } };
    static const fx_file kay[] = { { SHADOW, "entityDef kay {}", -1, "entityDef", "monster/imp", NULL, 'c' } };
    printf("-- dependency names: models in edit state, editor-time shadows\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\deps\\mods", top);
    mkdirs(root);
    g_bundle_extra = NULL;
    make_bundle(root, "ivyairlo", "ivyairlo", 'a',
                "\"cooked/model/models/modular/airlock/air_lock_shell.bmodel\"", ivy, 1, NULL);
    make_bundle(root, "joeditor", "joeditor", 'b', "\"" LIFT "\"", jo, 1, NULL);
    make_bundle(root, "kaygame0", "kaygame0", 'c', "\"" SHADOW "\"", kay, 1, NULL);
    hash64('a', ha); hash64('c', hc);
    CHECK(sh_modserve_index_build(root) == 3);

    {
        const char *lwo[] = { "models/modular/airlock/air_lock_shell.lwo" };
        const char *upper[] = { "MODELS/Modular/Airlock/Air_Lock_Shell.LWO" };
        const char *cooked[] = { "cooked/model/models/modular/airlock/air_lock_shell.bmodel" };
        const char *other[] = { "models/modular/other/thing.lwo" };
        const char *lift[] = { "func/lift" };
        const char *imp[] = { "monster/imp" };
        const char *all[] = { "func/lift", "models/modular/airlock/air_lock_shell.lwo", "monster/imp", "snapmaps/props/stock" };
        CHECK(modserve_bundles_for_names(lwo, 1, out, 4) == 0);      /* a replaced DOOM model pulls nothing */
        CHECK(modserve_bundles_for_names(upper, 1, out, 4) == 0);
        CHECK(modserve_bundles_for_names(cooked, 1, out, 4) == 0);
        CHECK(modserve_bundles_for_names(other, 1, out, 4) == 0);
        CHECK(modserve_bundles_for_names(lift, 1, out, 4) == 0);   /* an editor-time shadow is no dependency */
        CHECK(modserve_bundles_for_names(imp, 1, out, 4) == 0);    /* a decl edit of DOOM's name pulls nothing */
        memset(&seen, 0, sizeof seen);
        CHECK(modserve_bundles_for_names_visit(all, 4, dep_visit, &seen) == 0);
        CHECK(!strstr(seen.names, "air_lock_shell") && !strstr(seen.names, "monster/imp"));
        CHECK(!strstr(seen.names, "func/lift") && !strstr(seen.names, "stock") && seen.bundles == 0);
        (void)hc;
    }
    CHECK(sh_modserve_index_build(g_root) >= 6);
}

/* A bank of 42 bytes: BKHD (id `bank_id`) and a HIRC holding one Event `event` and one Sound object 0x1234. */
static void ns_bank(unsigned char out[42], uint32_t bank_id, uint32_t event)
{
    uint32_t v;
    memset(out, 0, 42);
    memcpy(out, "BKHD", 4); v = 8; memcpy(out + 4, &v, 4); v = 0x71; memcpy(out + 8, &v, 4); memcpy(out + 12, &bank_id, 4);
    memcpy(out + 16, "HIRC", 4); v = 18; memcpy(out + 20, &v, 4); v = 2; memcpy(out + 24, &v, 4);
    out[28] = 4; v = 4; memcpy(out + 29, &v, 4); memcpy(out + 33, &event, 4);      /* the Event: its id only */
    out[37] = 2; v = 0; memcpy(out + 38, &v, 4);                                    /* a Sound with an empty body */
}

/* A sound decl's event takes the namespace at serve, and a namespace a file spells is mapped to the mod's, length
 * for length. */
static void test_namespace_maps(void)
{
    unsigned char a[42], b2[42], text[] = "x mods/oldsalt1/a mods/oldsalt1/b/roar_oldsalt1 #str_oldsalt1_k xoldsalt1/ "
                                          "mods/oldsalt12/z a_oldsalt1x";
    uint32_t from = sh_mb_fnv1_lower("play_hit", 8), to = sh_mb_fnv1_lower("play_hit_bbank000", 17), other = 0x1234;
    printf("-- the namespace of sound events and of spelled names\n");
    {
        unsigned char bank[] = {
            'B','K','H','D', 8,0,0,0, 113,0,0,0, 100,0,0,0,
            'H','I','R','C', 87,0,0,0, 3,0,0,0,
            3, 23,0,0,0, 1,0,0,0, 3,4, 2,0,0,0, 0, 1,15,100,0,0,0, 0, 4, 100,0,0,0,
            3, 27,0,0,0, 2,0,0,0, 3,4, 3,0,0,0, 0, 0, 1,15,0,0,0,0,100,0,0,0, 4, 150,0,0,0,
            3, 18,0,0,0, 3,0,0,0, 3,1, 4,0,0,0, 0, 0, 0, 4, 100,0,0,0
        };
        unsigned char expected[sizeof bank];
        uint32_t new_bank = sh_mb_fnv1_lower("test.bank", 9);
        memcpy(expected, bank, sizeof bank);
        memcpy(expected + 12, &new_bank, 4);
        memcpy(expected + 28 + 5 + 23 - 4, &new_bank, 4);
        CHECK(sh_modserve_bank_patch_id(bank, sizeof bank, "test.bank") && !memcmp(bank, expected, sizeof bank));
    }
    /* the event a mod's sound decl posts is its bank's own event carried on over _<salt>: one id for both */
    CHECK(sh_mb_sound_event(from, "bbank000") == to && sh_mb_sound_event(from, "BBANK000") == to);
    CHECK(sh_mb_fnv1_continue(sh_mb_fnv1_lower("play_", 5), "hit", 3) == from);
    ns_bank(a, 7, from);
    ns_bank(b2, 7, to);
    CHECK(sh_mb_bank_salt_events(a, sizeof a, "bbank000") == 1 && !memcmp(a, b2, sizeof a));
    /* every event takes the namespace, whether a sound decl of the mod names it or not: the served bank is a
     * function of the bank and the salt alone */
    ns_bank(a, 7, other);
    ns_bank(b2, 7, sh_mb_sound_event(other, "bbank000"));
    CHECK(sh_mb_bank_salt_events(a, sizeof a, "bbank000") == 1 && !memcmp(a, b2, sizeof a));
    CHECK(sh_mb_bank_salt_events(a, sizeof a, "") == 0 && sh_mb_bank_salt_events(a, sizeof a, NULL) == 0);
    a[20] = 0xFF;                                                                   /* a damaged HIRC size */
    CHECK(sh_mb_bank_salt_events(a, sizeof a, "bbank000") == 0);
    CHECK(sh_modserve_respell(text, sizeof text - 1, "oldsalt1", "newsalt1") == 4);
    CHECK(!strcmp((const char *)text, "x mods/newsalt1/a mods/newsalt1/b/roar_newsalt1 #str_newsalt1_k xoldsalt1/ "
                                      "mods/oldsalt12/z a_oldsalt1x"));
    CHECK(sh_modserve_respell(text, sizeof text - 1, "newsalt1", "newsalt1") == 0);
    {
        /* Served: a bank written with its event outside the namespace (play_hit) is the bank written inside it
         * (play_hit_bbank000), so the two serve the same bytes under the same stem; and a script of the mod that
         * posts play_hit by name means that event. */
        static const char DECL[] = "sound mods/bbank000/hit_bbank000 {\r\n\tinherit = \"default\";\r\n}";
        static const fx_file files[] = {
            { "sound/soundbanks/pc/bbank000_sfx.bnk", NULL, 42, "soundBank", "sound/soundbanks/pc/bbank000_sfx.bnk", NULL, '1' },
            { "generated/decls/sound/mods/bbank000/hit_bbank000.decl", DECL, -1, "sound", "mods/bbank000/hit_bbank000", NULL, '2' },
        };
        char top[MAX_PATH], root[MAX_PATH], path[MAX_PATH], sha[65], req[160], *slash;
        unsigned char *bytes = NULL;
        size_t len = 0;
        sh_modserve_hit hit;
        strcpy_s(top, sizeof top, g_root);
        slash = strrchr(top, '\\');
        if (slash) *slash = 0;
        _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\nsbanks\\mods", top);
        mkdirs(root);
        make_bundle(root, "bbank000", "bbank000", '5', NULL, files, 2, NULL);
        ns_bank(a, sh_mb_fnv1_lower("bbank000_sfx", 12), from);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\bbank000\\sounds\\sfx.bnk", root);
        write_file(path, (const char *)a, sizeof a);
        sh_modserve_scope_enable(0);
        log_clear();
        CHECK(sh_modserve_index_build(root) == 1);
        ns_bank(b2, sh_mb_fnv1_lower("bbank000_sfx", 12), to);
        sh_mb_sha256_hex(b2, sizeof b2, sha);
        _snprintf_s(req, sizeof req, _TRUNCATE, "sound/soundbanks/pc/bbank000_sfx.%.16s.bnk", sha);
        CHECK(sh_modserve_lookup(req, &hit));
        CHECK(sh_modserve_open(req, &bytes, &len) == 1 && len == sizeof b2 && !memcmp(bytes + 16, b2 + 16, sizeof b2 - 16));
        if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
        CHECK(sh_modserve_own_event("bbank000", from) && sh_modserve_own_event("BBANK000", from));
        CHECK(!sh_modserve_own_event("bbank000", to) && !sh_modserve_own_event("bbank000", other) &&
              !sh_modserve_own_event("another0", from) && !sh_modserve_own_event(NULL, from));
        /* Force publication three times so the owning arena of the original
         * bank is retired. The event map and served bytes must survive. */
        for (int k = 0; k < 3; k++) {
            log_clear();
            CHECK(sh_modserve_index_build(root) == 1 && log_has("reused serving transforms for 1 of 1"));
            (void)sh_modserve_index_retire();
            CHECK(sh_modserve_own_event("bbank000", from) && sh_modserve_lookup(req, &hit));
        }
        bytes = NULL;
        CHECK(sh_modserve_open_disk(req, &bytes, &len) == 1 && len == sizeof b2 && !memcmp(bytes + 16, b2 + 16, sizeof b2 - 16));
        if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
        write_file(hit.disk_path, "bad", 3);
        log_clear();
        int changed = -1;
        CHECK(sh_modserve_index_commit(sh_modserve_index_prepare(), &changed) == 1 &&
              log_has("reused serving transforms for 0 of 1"));
        bytes = NULL;
        CHECK(sh_modserve_open_disk(req, &bytes, &len) == 1 && len == sizeof b2 && !memcmp(bytes + 16, b2 + 16, sizeof b2 - 16));
        if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
        /* The new write time belongs to the repaired copy. No future scan
         * should need to generate the same bank again. */
        log_clear();
        CHECK(sh_modserve_index_commit(sh_modserve_index_prepare(), &changed) == 1 && !changed &&
              log_has("reused serving transforms for 1 of 1"));
        const char *previous = sh_ms_root();
        CHECK(sh_ms_set_root(root) && sh_modserve_index_boot() == 1);
        log_clear();
        CHECK(sh_modserve_index_boot() == 1 && log_has("serving snapshots: 1 restored"));
        CHECK(sh_modserve_own_event("bbank000", from) && !sh_modserve_own_event("bbank000", to));
        CHECK(sh_modserve_lookup(req, &hit) && hit.size == sizeof b2);
        CHECK(sh_ms_set_root(previous));
        sh_modserve_scope_enable(0);
    }
}

/* Per-build bank stems: a bundle's bank is served under <stem>.<hash16>.bnk with its BKHD id rewritten, and its
 * decl naming the bank follows; another build of the key is another bank to Wwise. */
static void test_bank_stems(void)
{
    static const char DECL[] = "sound mods/bbank000/hit_bbank000 {\r\n\tbank = \"bbank000_sfx.bnk\";\r\n\tevent = \"play_hit_bbank000\";\r\n}";
    static const fx_file files[] = {
        { "sound/soundbanks/pc/bbank000_sfx.bnk", NULL, 24, "soundBank", "sound/soundbanks/pc/bbank000_sfx.bnk", NULL, '1' },
        { "generated/decls/sound/mods/bbank000/hit_bbank000.decl", DECL, -1, "sound", "mods/bbank000/hit_bbank000", NULL, '2' },
    };
    char top[MAX_PATH], root[MAX_PATH], path[MAX_PATH], req[160], h[65], stem[64];
    unsigned char bank[24], *bytes = NULL;
    size_t len = 0;
    uint32_t v, id;
    char *slash, *t;
    int pass;
    printf("-- additive: bank stems keyed by the bank's own hash\n");
    /* The text rewrite alone. */
    t = sh_modserve_bank_rename_text("a = \"bbank000_sfx\"; c = \"x/bbank000_sfx.bnk\"; d = \"BBANK000_SFX.bnk\"; e = \"bbank000_sfxy\";",
                                     strlen("a = \"bbank000_sfx\"; c = \"x/bbank000_sfx.bnk\"; d = \"BBANK000_SFX.bnk\"; e = \"bbank000_sfxy\";"),
                                     "bbank000_sfx", "bbank000_sfx.1111111111111111", &len);
    CHECK(t && !strcmp(t, "a = \"bbank000_sfx.1111111111111111\"; c = \"x/bbank000_sfx.1111111111111111.bnk\"; "
                          "d = \"bbank000_sfx.1111111111111111.bnk\"; e = \"bbank000_sfxy\";"));
    free(t);
    CHECK(sh_modserve_bank_rename_text("nothing here", 12, "bbank000_sfx", "bbank000_sfx.1", &len) == NULL);
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\banks\\mods", top);
    mkdirs(root);
    for (pass = 0; pass < 2; pass++) {
        char digit = pass ? '6' : '5';
        memset(bank, 0, sizeof bank);
        memcpy(bank, "BKHD", 4);
        v = 16; memcpy(bank + 4, &v, 4);
        v = 0x71; memcpy(bank + 8, &v, 4);
        v = sh_mb_fnv1_lower("bbank000_sfx", 12); memcpy(bank + 12, &v, 4);
        make_bundle(root, "bbank000", "bbank000", digit, NULL, files, 2, NULL);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\bbank000\\sounds\\sfx.bnk", root);
        write_file(path, (const char *)bank, sizeof bank);
        sh_modserve_scope_enable(0);
        log_clear();
        CHECK(sh_modserve_index_build(root) == 1);
        /* The bank file's own hash names it: both builds carry the same bank. */
        _snprintf_s(stem, sizeof stem, _TRUNCATE, "bbank000_sfx.%.16s", hash64('1', h));
        _snprintf_s(req, sizeof req, _TRUNCATE, "sound/soundbanks/pc/%s.bnk", stem);
        CHECK(!sh_modserve_lookup("sound/soundbanks/pc/bbank000_sfx.bnk", NULL));
        {
            sh_modserve_hit hit;
            CHECK(sh_modserve_lookup(req, &hit) && hit.disk_path && strstr(hit.disk_path, "\\cache\\served\\banks\\bbank000_sfx.1111111111111111.bnk") && hit.size == 24);
        }
        CHECK(log_has("bank bbank000_sfx.bnk served as bbank000_sfx."));
        CHECK(sh_modserve_open(req, &bytes, &len) == 1 && len == 24 && !memcmp(bytes, "BKHD", 4));
        if (bytes) {
            memcpy(&id, bytes + 12, 4);
            CHECK(id == sh_mb_fnv1_lower(stem, strlen(stem)) && id != sh_mb_fnv1_lower("bbank000_sfx", 12));
            HeapFree(GetProcessHeap(), 0, bytes);
            bytes = NULL;
        }
        {
            char want[200];
            _snprintf_s(want, sizeof want, _TRUNCATE, "bank = \"%s.bnk\";", stem);
            CHECK(strstr(ad_served("generated/decls/sound/mods/bbank000/hit_bbank000.decl"), want) != NULL);
        }
    }
    /* The served copies no build needs any more, and a temporary a crashed
     * write left, are removed; the bank the table serves stays. */
    {
        char stray[MAX_PATH], tmp[MAX_PATH], live[MAX_PATH];
        sh_modserve_hit hit;
        CHECK(sh_modserve_lookup(req, &hit) && hit.disk_path);
        strcpy_s(live, sizeof live, hit.disk_path);
        _snprintf_s(stray, sizeof stray, _TRUNCATE, "%s\\served\\files\\0123456789abcdef.decl", mt_cache_dir(root));
        _snprintf_s(tmp, sizeof tmp, _TRUNCATE, "%s.77.tmp", live);
        for (t = stray; *t; ++t) if (*t == '/') *t = '\\';
        write_file(stray, "old", 3);
        write_file(tmp, "part", 4);
        {
            /* A game serving another mods folder (the player's own, or a mark named for another folder) does not stop the
             * prune of this one. */
            HANDLE other = CreateMutexW(NULL, FALSE, L"Local\\snapmap-plus-served");
            HANDLE elsewhere = CreateMutexW(NULL, FALSE, L"Local\\snapmap-plus-served-0123456789abcdef");
            CHECK(other && elsewhere);
            CHECK(sh_modserve_served_prune() == 2);
            CloseHandle(other);
            CloseHandle(elsewhere);
        }
        CHECK(GetFileAttributesA(stray) == INVALID_FILE_ATTRIBUTES && GetFileAttributesA(tmp) == INVALID_FILE_ATTRIBUTES);
        CHECK(GetFileAttributesA(live) != INVALID_FILE_ATTRIBUTES);
        CHECK(sh_modserve_open(req, &bytes, &len) == 1 && len == 24);
        if (bytes) { HeapFree(GetProcessHeap(), 0, bytes); bytes = NULL; }
    }
}

/* Index tables two builds back are freed at a pass's start once nothing holds
 * them: not while a plan or a provider call is alive. What a later question
 * needs (which bytes the engine already read) is carried into the new table. */
static void test_index_retire(void)
{
    static const fx_file files[] = {
        { "generated/decls/entitydef/mods/retire00/thing.decl", "entityDef thing {}", -1, "entityDef",
          "mods/retire00/thing", NULL, '1' },
    };
    char top[MAX_PATH], root[MAX_PATH], *slash, *t;
    unsigned char *bytes = NULL;
    size_t len = 0;
    sh_modserve_plan plan;
    int i;
    printf("-- index tables two builds back are freed once nothing holds them\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s%s", top, "/retire/mods");
    for (t = root; *t; ++t) if (*t == '/') *t = '\\';
    mkdirs(root);
    make_bundle(root, "retire", "retire00", '7', NULL, files, 1, NULL);
    sh_modserve_scope_enable(0);
    CHECK(sh_modserve_index_build(root) == 1);
    CHECK(sh_modserve_open("generated/decls/entitydef/mods/retire00/thing.decl", &bytes, &len) == 1);
    if (bytes) { HeapFree(GetProcessHeap(), 0, bytes); bytes = NULL; }
    for (i = 0; i < 3; ++i) CHECK(sh_modserve_index_build(root) == 1);
    /* A plan names the published table's strings: nothing is freed. */
    CHECK(sh_modserve_plan_editor(&plan) >= 0);
    CHECK(sh_modserve_index_retire() == 0);
    sh_modserve_plan_free(&plan);
    log_clear();
    CHECK(sh_modserve_index_retire() >= 2);
    CHECK(log_has("MODS: index: ") && log_has("earlier table(s) freed"));
    CHECK(sh_modserve_index_retire() == 0);
    CHECK(sh_modserve_open("generated/decls/entitydef/mods/retire00/thing.decl", &bytes, &len) == 1 && len == 18);
    if (bytes) { HeapFree(GetProcessHeap(), 0, bytes); bytes = NULL; }
    sh_modserve_attrib_reset();
}

/* An undeclared folder mixing an editor tweak with an addition and a cvar requirement (modbundle_test test_classes
 * builds one): the tweak serves in every map, Play included; the addition and the requirement follow the declared
 * rule, so in Play of a map that declares nothing they are off. Declared, everything serves. */
#define MX_SET  "generated/decls/snapeditorsettings/mixed.decl"
#define MX_NEW  "generated/decls/entitydef/mods/xmixed00/thing.decl"
#define PU_NEW  "generated/decls/entitydef/mods/ypure000/thing.decl"
static void layout_doc(const char *root, const char *folder, const char *json)
{
    char dir[MAX_PATH], path[MAX_PATH];
    snprintf(dir, sizeof dir, "%s\\%s\\editor", root, folder);
    mkdirs(dir);
    snprintf(path, sizeof path, "%s\\toybox.json", dir);
    write_file(path, json, strlen(json));
}

static const char *layout_prefs;
static char *read_layout_prefs(void) { return _strdup(layout_prefs); }

static void test_owned_editor_layout(void)
{
    char root[MAX_PATH], text[8192];
    snprintf(root, sizeof root, "%s\\..\\owned-layout\\mods", g_root);
    mkdirs(root);
    const char *intrinsic = "{ inherit = \"prop/prop_base\"; edit = { entityDef = \"snapmaps/unknown\"; } }";
    fx_file rows[] = {
        {"generated/decls/snapeditorentitydef/mods/amber000/materials/body.decl", intrinsic,
         -1, "snapEditorEntityDef", "mods/amber000/materials/body", NULL, '3'},
        {"generated/decls/snapeditorentitydef/mods/amber000/other.decl", intrinsic,
         -1, "snapEditorEntityDef", "mods/amber000/other", NULL, '4'}
    };
    make_bundle(root, "owner", "amber000", '1', "", rows, 2, NULL);
    layout_doc(root, "owner",
        "{\"tiles\":{\"materials/body\":{\"entity\":\"entities/body\",\"tab\":\"snapmap-plus/custom\",\"order\":0},"
        "\"other\":{\"entity\":\"entities/body\",\"tab\":\"shared/ci\",\"order\":-9}}}");
    sh_modserve_scope_enable(1);
    sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    CHECK(sh_modserve_index_build(root) == 1);
    CHECK(open_text(rows[0].path, text, sizeof text) && strstr(text, "categoryNameTag = \"#str_sh_category_1\"") &&
          strstr(text, "metaCategoryNameTag = \"#str_snapentity_metacategory_toybox\"") && strstr(text, "sortPriority = 0;"));
    CHECK(open_text(rows[1].path, text, sizeof text) && strstr(text, "#str_smp_tab_") && strstr(text, "sortPriority = -9;"));
    make_bundle(root, "patch", "blue0000", '2', "", NULL, 0, NULL);
    layout_doc(root, "patch",
        "{\"tiles\":{\"mods/amber000/materials/body\":{\"tab\":\"#str_snapentity_category_props\"},"
        "\"mods/amber000/other\":{\"order\":17}}}");
    CHECK(sh_modserve_index_build(root) == 2);
    CHECK(open_text(rows[0].path, text, sizeof text) && strstr(text, "#str_snapentity_category_props") &&
          !strstr(text, "#str_sh_category_1") && strstr(text, "sortPriority = 0;"));
    CHECK(open_text(rows[1].path, text, sizeof text) && strstr(text, "#str_smp_tab_") && strstr(text, "sortPriority = 17;"));
    /* Hiding a mod-only tile during local Play does not change the
     * editor definition the engine already has. */
    rf_seen seen = {0};
    sh_modserve_scope_set(NULL, 0, 1);
    (void)sh_modserve_each_refresh(rf_visit, &seen);
    sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
    CHECK(!open_text(rows[0].path, text, sizeof text));
    sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    CHECK(open_text(rows[0].path, text, sizeof text) && strstr(text, "#str_snapentity_category_props"));
    CHECK(sh_modserve_each_refresh(rf_visit, &seen) == 0);
    char hash[65];
    const char *active[] = {hash64('1', hash)};
    sh_modserve_scope_set(active, 1, 1);
    sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
    CHECK(open_text(rows[0].path, text, sizeof text) && strstr(text, "snapmaps/unknown") &&
          !strstr(text, "categoryNameTag") && !strstr(text, "sortPriority"));
    CHECK(sh_modserve_each_refresh(rf_visit, &seen) == 2);
    sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    CHECK(sh_modserve_each_refresh(rf_visit, &seen) == 2);
    layout_doc(root, "patch", "{}");
    CHECK(sh_modserve_index_build(root) == 2);
    CHECK(open_text(rows[0].path, text, sizeof text) && strstr(text, "#str_sh_category_1"));
    CHECK(open_text(rows[1].path, text, sizeof text) && strstr(text, "sortPriority = -9;"));
    sh_modserve_scope_enable(0);
    CHECK(sh_modserve_index_build(g_root) >= 0);
}

#define BOX_PICKER "generated/decls/snappropertyinspector_blockingvolumerendermodel/blocking_volume_model_inspector.decl"
static const char box_stock[] =
    "{ edit = { renderModelInfoList = { num = 1; item[0] = { renderModelMaterial = \"stock/stone\"; } } } }";

static int box_id(void *ctx, const char *req, char sha[SH_MB_HASH_HEX + 1], unsigned long long *size)
{
    (void)ctx;
    if (strcmp(req, BOX_PICKER)) return SH_MB_STOCK_ABSENT;
    sh_mb_sha256_hex(box_stock, strlen(box_stock), sha);
    if (size) *size = strlen(box_stock);
    return SH_MB_STOCK_OK;
}

static int box_read(void *ctx, const char *req, const char *sha, unsigned char **bytes, size_t *len)
{
    (void)ctx; (void)sha;
    if (strcmp(req, BOX_PICKER)) return SH_MB_STOCK_ABSENT;
    *len = strlen(box_stock);
    *bytes = HeapAlloc(GetProcessHeap(), 0, *len);
    if (!*bytes) return SH_MB_STOCK_UNAVAILABLE;
    memcpy(*bytes, box_stock, *len);
    return SH_MB_STOCK_OK;
}

static void test_blocking_materials(void)
{
    char root[MAX_PATH], text[4096] = {0};
    const char *doc = "{\"blocking_materials\":{\"night\":{\"material\":\"materials/night\","
        "\"icon\":\"materials/icons/night\",\"category\":\"skyboxes\",\"title\":\"night\",\"description\":\"stars\"}}}";
    sh_mb_stock_ops ops = {0};
    ops.identify = box_id;
    ops.read = box_read;
    sh_mb_set_stock_ops(&ops);
    snprintf(root, sizeof root, "%s\\..\\box-layout\\mods", g_root);
    mkdirs(root);
    make_bundle(root, "z", "amber000", '1', "", NULL, 0, NULL);
    make_bundle(root, "a", "blue0000", '2', "", NULL, 0, NULL);
    layout_doc(root, "z", doc);
    layout_doc(root, "a", doc);
    sh_modserve_scope_enable(1);
    sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    CHECK(sh_modserve_index_build(root) == 2);
    CHECK(open_text(BOX_PICKER, text, sizeof text) == 1 && strstr(text, "num = 3;") &&
          strstr(text, "stock/stone") && strstr(text, "item[2]") && strstr(text, "#str_amber000_stars") &&
          strstr(text, "mods/blue0000/icons/night") && strstr(text, "#str_snapeditor_blocking_category05"));
    const char *a = strstr(text, "mods/amber000/night"), *b = strstr(text, "mods/blue0000/night");
    CHECK(a && b && a < b);
    CHECK(sh_modserve_blocking_material_listed("MODS/amber000/night"));
    CHECK(!sh_modserve_blocking_material_listed("mods/amber000/icons/night"));
    sh_modserve_scope_set(NULL, 0, 1);
    CHECK(sh_modserve_scope_hashes(NULL, 0) == 0);
    sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
    CHECK(open_text(BOX_PICKER, text, sizeof text) == 0);
    sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    layout_doc(root, "z", "{}");
    CHECK(sh_modserve_index_build(root) == 2);
    CHECK(!sh_modserve_blocking_material_listed("mods/amber000/night"));
    CHECK(sh_modserve_blocking_material_listed("mods/blue0000/night"));
    layout_doc(root, "a", "{}");
    CHECK(sh_modserve_index_build(root) == 2 && !open_text(BOX_PICKER, text, sizeof text));
    sh_mb_set_stock_ops(NULL);
    sh_modserve_scope_enable(0);
    CHECK(sh_modserve_index_build(g_root) >= 0);
}

static void test_editor_layout(void)
{
    char root[MAX_PATH], text[8192], path[MAX_PATH], parked[MAX_PATH], ha[65], hb[65];
    char *slash;
    const char *unknown = "generated/decls/snapeditorentitydef/unknown/unknown.decl";
    const char *timeline = "generated/decls/snapeditorentitydef/custom/timeline.decl";
    const char *absent = "generated/decls/snapeditorentitydef/absent/row.decl";
    strcpy_s(root, sizeof root, g_root);
    slash = strrchr(root, '\\');
    if (slash) *slash = 0;
    strcat_s(root, sizeof root, "\\layout\\mods");
    mkdirs(root);
    fx_file owned = {"generated/decls/snapeditorentitydef/mods/amber000/inherited.decl",
        "{ inherit = \"unknown/unknown\"; edit = { entityDef = \"snapmaps/unknown\"; } }",
        -1, "snapEditorEntityDef", "mods/amber000/inherited", NULL, '3'};
    make_bundle(root, "z-folder", "amber000", '1', "", &owned, 1, NULL);
    make_bundle(root, "a-folder", "blue0000", '2', "", NULL, 0, NULL);
    layout_doc(root, "z-folder",
        "{\"tiles\":{\"unknown/unknown\":{\"tab\":\"shared/ci\",\"order\":-7},\"absent/row\":{\"tab\":\"snapmap-plus/custom\"}}}");
    layout_doc(root, "a-folder",
        "{\"tiles\":{\"unknown/unknown\":{\"tab\":\"other\",\"title\":\"caption\"},"
        "\"custom/timeline\":{\"description\":\"clock\"},\"mods/amber000/inherited\":{\"icon\":\"materials/icons/widget\"}}}");
    layout_prefs = "{}";
    sh_editor_sheets_set_preferences(read_layout_prefs);
    {
        const char *json = "{\"settings\":{\"details\":{\"scope\":\"editor\",\"title\":\"title\",\"default\":false}},"
            "\"sheets\":{\"unknown/unknown\":{\"extra\":{\"title\":\"extrasheet\",\"properties\":{\"displayName\":{}},"
            "\"when\":{\"details\":true}}}}}";
        snprintf(path, sizeof path, "%s\\a-folder\\editor\\panels.json", root);
        write_file(path, json, strlen(json));
    }
    hash64('1', ha); hash64('2', hb);
    sh_modserve_scope_enable(1);
    sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    CHECK(sh_modserve_index_build(root) == 2);
    {
        size_t len = 0;
        char *base = sh_modserve_editor_row_native("unknown/unknown", &len);
        CHECK(base && len == strlen(base) && strstr(base, "displayName") && strstr(base, "#str_sh_category_1") &&
              !strstr(base, "#str_blue0000_caption"));
        free(base);
        base = sh_modserve_editor_row_native("mods/amber000/inherited", &len);
        CHECK(base && strstr(base, "propertySheets") && strstr(base, "clipModelInfo.size") && !strstr(base, "widget"));
        free(base);
        CHECK(open_text(owned.path, text, sizeof text) && strstr(text, "mods/blue0000/icons/widget"));
        CHECK(!sh_modserve_editor_row_native("absent/row", &len) && !len);
    }
    for (int i = 0; i < 3; i++) {
        const char *list[] = {i == 1 ? ha : hb, i == 1 ? hb : ha};
        sh_modserve_scope_set(list, i ? 2 : 0, i != 0);
        CHECK(open_text(unknown, text, sizeof text) == 1 && strstr(text, "#str_smp_tab_") &&
              strstr(text, "#str_blue0000_caption") && strstr(text, "sortPriority = -7;") && strstr(text, "snapmaps/unknown"));
        CHECK(open_text(timeline, text, sizeof text) == 1 && strstr(text, "#str_blue0000_clock"));
        CHECK(open_text(absent, text, sizeof text) == 0);
    }
    CHECK(open_text(unknown, text, sizeof text) == 1 && !strstr(text, "extrasheet"));
    layout_prefs = "{\"blue0000/details\":true}";
    CHECK(sh_modserve_editor_preferences_changed() == 1);
    CHECK(open_text(unknown, text, sizeof text) == 1 && strstr(text, "extrasheet"));
    CHECK(sh_modserve_editor_preferences_changed() == 0);
    layout_prefs = "{}";
    CHECK(sh_modserve_editor_preferences_changed() == 1);
    CHECK(open_text(unknown, text, sizeof text) == 1 && !strstr(text, "extrasheet"));
    sh_editor_sheets_set_preferences(NULL);
    sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
    CHECK(open_text(unknown, text, sizeof text) == 0);
    sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    snprintf(path, sizeof path, "%s\\z-folder", root);
    snprintf(parked, sizeof parked, "%s\\.removed", root);
    CHECK(MoveFileA(path, parked));
    CHECK(sh_modserve_index_build(root) == 1 && open_text(unknown, text, sizeof text) == 1 &&
          strstr(text, "#str_blue0000_tab_") && strstr(text, "sortPriority = 1;"));
    sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(0);
    CHECK(sh_modserve_index_build(g_root) >= 0);
}

static char *replace_baked_field(const ov_baked_decl_t *row, const char *field, const char *value)
{
    const char *p = strstr(row->text, field);
    p = p ? strchr(p, '"') : NULL;
    const char *q = p ? strchr(p + 1, '"') : NULL;
    if (!q) return NULL;
    char *copy = malloc(row->len + strlen(value) + 2);
    if (!copy) return NULL;
    size_t prefix = (size_t)(p + 1 - row->text);
    memcpy(copy, row->text, prefix);
    strcpy(copy + prefix, value);
    size_t suffix = row->len - (size_t)(q - row->text);
    memcpy(copy + prefix + strlen(value), q, suffix);
    copy[prefix + strlen(value) + suffix] = 0;
    return copy;
}

static void test_all_baked_tile_merges(void)
{
    enum { count = sizeof g_ov_baked_decls / sizeof *g_ov_baked_decls };
    char root[MAX_PATH], paths[count][256], shadows[2048] = "", text[8192];
    fx_file a[count], b[count];
    snprintf(root, sizeof root, "%s\\..\\baked-merge\\mods", g_root);
    mkdirs(root);
    for (int i = 0; i < count; i++) {
        const ov_baked_decl_t *row = &g_ov_baked_decls[i];
        const char *p = strstr(row->name, "snapeditorentitydef/") + strlen("snapeditorentitydef/");
        snprintf(paths[i], sizeof paths[i], "%.*s", (int)strlen(p) - 5, p);
        fx_file file = {row->name, NULL, -1, "snapEditorEntityDef", paths[i], NULL, 'a'};
        a[i] = b[i] = file;
        a[i].body = replace_baked_field(row, "displayNameTag", "#str_sh_unknown");
        b[i].body = replace_baked_field(row, "categoryNameTag", "#str_snapentity_category_demons");
        b[i].blob = 'b';
        CHECK(a[i].body && b[i].body);
        snprintf(shadows + strlen(shadows), sizeof shadows - strlen(shadows), "%s\"%s\"", i ? "," : "", row->name);
    }
    make_bundle(root, "zzz", "amber000", '1', shadows, a, count, NULL);
    make_bundle(root, "aaa", "blue0000", '2', shadows, b, count, NULL);
    CHECK(sh_modserve_index_build(root) == 2);
    for (int i = 0; i < count; i++) {
        CHECK(open_text(a[i].path, text, sizeof text) == 1 && strstr(text, "categoryNameTag = \"#str_snapentity_category_demons\"") &&
              strstr(text, "displayNameTag = \"#str_sh_unknown\"") && strstr(text, "entityDef = "));
        free((void *)a[i].body);
        free((void *)b[i].body);
    }
    CHECK(sh_modserve_index_build(g_root) >= 0);
}

static void test_editor_tweak_composition(void)
{
    char root[MAX_PATH], alpha[MAX_PATH], parked[MAX_PATH], text[4096], a[512], b[512], *slash;
    const char *list[2];
    char ha[65], hb[65];
    fx_file fa = { TWEAK_ROW, a, -1, "snapEditorEntityDef", "interactives/use_panel", NULL, 'a' };
    fx_file fb = { TWEAK_ROW, b, -1, "snapEditorEntityDef", "interactives/use_panel", NULL, 'b' };
    sh_mb_stock_ops ops = {0};
    ops.identify = cs_identify;
    ops.read = cs_read;
    sh_mb_set_stock_ops(&ops);
    strcpy_s(root, sizeof root, g_root);
    slash = strrchr(root, '\\');
    if (slash) *slash = 0;
    strcat_s(root, sizeof root, "\\tweaks\\mods");
    mkdirs(root);
    snprintf(a, sizeof a, TWEAK_DEF, "tab", "panel");
    snprintf(b, sizeof b, TWEAK_DEF, "tab", "caption");
    g_bundle_extra = "\"strings\":{\"en\":{\"tab\":\"Equipment\"}},";
    make_bundle(root, "z-folder", "amber000", '1', "\"" TWEAK_ROW "\"", &fa, 1, NULL);
    g_bundle_extra = "\"strings\":{\"en\":{\"tab\":\"Equipment\",\"caption\":\"Panel\"}},";
    make_bundle(root, "a-folder", "blue0000", '2', "\"" TWEAK_ROW "\"", &fb, 1, NULL);
    g_bundle_extra = NULL;
    hash64('1', ha); hash64('2', hb);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 2);
    for (int order = 0; order < 3; order++) {
        list[0] = order == 1 ? ha : hb;
        list[1] = order == 1 ? hb : ha;
        sh_modserve_scope_set(list, order ? 2 : 0, order != 0);
        CHECK(open_text(TWEAK_ROW, text, sizeof text) == 1 && strstr(text, "#str_amber000_tab") &&
              strstr(text, "#str_blue0000_caption") && strstr(text, "placeable = true") && !strstr(text, "#str_blue0000_tab"));
        /* Stacking is composition at one of DOOM's paths, not a dependency: the tile two mods tweak, placed in a
         * map, puts neither mod in the map (mods are isolated; modserve.c ms_placed_need). */
        {
            const char *placed[] = { "interactives/use_panel" };
            char out[2][SH_MODSERVE_HASH_HEX + 1];
            CHECK(modserve_bundles_for_names(placed, 1, out, 2) == 0);
        }
    }
    sh_modserve_scope_set(NULL, 0, 0);
    snprintf(alpha, sizeof alpha, "%s\\z-folder", root);
    snprintf(parked, sizeof parked, "%s\\.removed", root);
    CHECK(MoveFileA(alpha, parked));
    CHECK(sh_modserve_index_build(root) == 1 && open_text(TWEAK_ROW, text, sizeof text) == 1 &&
          strstr(text, "#str_blue0000_tab") && !strstr(text, "#str_amber000_tab"));
    CHECK(MoveFileA(parked, alpha));
    CHECK(sh_modserve_index_build(root) == 2 && open_text(TWEAK_ROW, text, sizeof text) == 1 &&
          strstr(text, "#str_amber000_tab") && strstr(text, "#str_blue0000_caption"));
    sh_modserve_scope_enable(0);
    sh_mb_set_stock_ops(NULL);
}

static void test_mixed_editor_bundle(void)
{
    static const fx_file mixed[] = {
        { MX_SET, "settings {}", -1, "snapEditorSettings", "mixed", NULL, '1' },
        { MX_NEW, "entityDef t {}", -1, "entityDef", "mods/xmixed00/thing", NULL, '2' },
    };
    static const fx_file pure[] = { { PU_NEW, "entityDef u {}", -1, "entityDef", "mods/ypure000/thing", NULL, '3' } };
    char top[MAX_PATH], root[MAX_PATH], h_mixed[65];
    const char *list[1];
    char *slash;
    sh_modserve_gates r;
    sh_modserve_scope_info si;
    scope_seen seen;
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\mixed\\mods", top);
    mkdirs(root);
    g_bundle_extra = "\"requirements\": {\"cvars\": {\"g_label\": \"mixed\"}},\n  ";
    make_bundle(root, "xmixed00", "xmixed00", '7', "\"" MX_SET "\"", mixed, 2, "{\"installedAt\": 100}");
    hash64('7', h_mixed);
    g_bundle_extra = NULL;
    make_bundle(root, "ypure000", "ypure000", '8', NULL, pure, 1, "{\"installedAt\": 110}");
    printf("-- editor tweaks: a mixed folder's tweak serves in every map, its addition only where declared\n");
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    sh_modserve_scope_enable(0);
    log_clear();
    CHECK(sh_modserve_index_build(root) == 2);
    memset(&seen, 0, sizeof seen);
    sh_modserve_each_refresh(scope_refresh, &seen);
    CHECK(log_has("MODS: scope: xmixed00 shadows editor-time content (" MX_SET "); its editor tweaks serve in every "
                  "map this editor opens, the rest only in maps that declare it"));
    sh_modserve_scope_enable(1);
    /* No map: the tweak and the Toybox names serve; the cvar is not accepted. */
    strcpy_s(g_text_val[3], sizeof g_text_val[3], "stock");
    CHECK(sh_modserve_lookup(MX_SET, NULL) && sh_modserve_lookup(MX_NEW, NULL) && sh_modserve_lookup(PU_NEW, NULL));
    CHECK(sh_modserve_requirements_apply(&g_gates, "hub", &r) >= 0 && !strcmp(g_text_val[3], "stock"));
    CHECK(sh_modserve_bundle_scope(h_mixed, &si) && si.scope == SH_MODSERVE_SCOPE_ALWAYS && si.automatic &&
          si.shadows_live && si.names_live && !si.requirements_live);
    /* Play of a map that declares nothing: only the tweak. */
    CHECK(sh_modserve_scope_set(NULL, 0, 1) >= 0);
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) >= 0 && sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY);
    CHECK(sh_modserve_lookup(MX_SET, NULL));
    CHECK(!sh_modserve_lookup(MX_NEW, NULL) && !sh_modserve_lookup(PU_NEW, NULL));
    CHECK(sh_modserve_requirements_apply(&g_gates, "play", &r) >= 0 && !strcmp(g_text_val[3], "stock"));
    CHECK(sh_modserve_bundle_scope(h_mixed, &si) && si.play && si.shadows_live && !si.names_live && !si.requirements_live);
    /* Declared: everything it carries, its cvar included. */
    list[0] = h_mixed;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 0);
    CHECK(sh_modserve_lookup(MX_SET, NULL) && sh_modserve_lookup(MX_NEW, NULL) && !sh_modserve_lookup(PU_NEW, NULL));
    CHECK(sh_modserve_requirements_apply(&g_gates, "play", &r) >= 0 && !strcmp(g_text_val[3], "mixed"));
    CHECK(sh_modserve_bundle_scope(h_mixed, &si) && si.listed && si.names_live && si.requirements_live);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    (void)sh_modserve_scope_set(NULL, 0, 0);
    (void)sh_modserve_requirements_apply(&g_gates, "hub", &r);
    sh_modserve_scope_enable(0);
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
}

static void test_long_index_path(const char *root)
{
    char group[244], dir[1024], material[1200], parked[1200];
    wchar_t previous[32768], wroot[MAX_PATH];
    DWORD n = GetCurrentDirectoryW(32768, previous);
    int converted = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, root, -1, wroot, MAX_PATH);
    CHECK(converted && n && n < 32768);
    if (!converted || !n || n >= 32768) return;
    wchar_t *remote = sh_mb_wpath("\\\\server\\share\\cache\\content");
    CHECK(remote && !wcscmp(remote, L"\\\\?\\UNC\\server\\share\\cache\\content"));
    free(remote);
    int entered = SetCurrentDirectoryW(wroot);
    CHECK(entered);
    if (!entered) return;
    memset(group, 'm', sizeof group - 1);
    group[sizeof group - 1] = 0;
    snprintf(dir, sizeof dir, "%s\xe9\xac\xbc", group);
    snprintf(material, sizeof material, "%s\\entities\\p.decl", dir);
    snprintf(parked, sizeof parked, "%s\\parked", dir);
    wchar_t *short_dir = sh_mb_wpath("plain"), *long_dir = sh_mb_wpath(dir);
    wchar_t *file = sh_mb_wpath(material), *hold = sh_mb_wpath(parked);
    CHECK(file && wcslen(file) > MAX_PATH);
    int moved = short_dir && long_dir && file && hold && MoveFileW(short_dir, long_dir);
    CHECK(moved);
    if (moved) {
        CHECK(sh_modserve_index_build(".") == 2);
        CHECK(!strcmp(ad_served("generated/decls/entitydef/mods/uplain00/p.decl"), "entityDef p {}"));
        CHECK(MoveFileW(file, hold));
        log_clear();
        CHECK(sh_modserve_index_build(".") == 1 && log_has("is missing from the folder"));
        CHECK(MoveFileW(hold, file));
        CHECK(MoveFileW(long_dir, short_dir));
    }
    CHECK(SetCurrentDirectoryW(previous));
    free(short_dir); free(long_dir); free(file); free(hold);
}

/* A store whose root holds a character outside ASCII: index the store's own root and its cached composition. */
static void test_store_root_utf8(void)
{
    static const fx_file plain[] = {
        { "generated/decls/entitydef/mods/uplain00/p.decl", "entityDef p {}", -1, "entityDef", "mods/uplain00/p", NULL, '6' },
    };
    static const fx_file placed[] = {
        { "generated/decls/entitydef/mods/usnap000/x.decl", "entityDef x { good }", -1, "entityDef", "mods/usnap000/x", NULL, '2' },
    };
    char top[MAX_PATH], root[MAX_PATH], path[MAX_PATH], h8[65];
    char *slash, *accent;
    printf("-- the store root holds a non-ASCII character: a composition is read\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    accent = sh_mb_utf8(L"sm\x00e9");   /* "sme" with an acute accent, in UTF-8 */
    CHECK(accent && strlen(accent) == 4);
    if (!accent) return;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\%s\\mods", top, accent);
    free(accent);
    mkdirs(root);
    make_bundle(root, "plain", "uplain00", '7', NULL, plain, 1, NULL);
    make_bundle(mt_cache_dir(root), "content\\served\\8888888888888888888888888888888888888888888888888888888888888888", "usnap000", '8', NULL, placed, 1, NULL);
    hash64('8', h8);

    /* The boot resolves the store's root, as the product's boot does. */
    CHECK(sh_ms_set_root(root));
    log_clear();
    CHECK(sh_modserve_index_boot() == 2);
    sh_modserve_scope_enable(0);
    /* The boot publication hands off one local buffer to the provider.
     * The normal cache supplies the repeat. Pinned bytes never enter it. */
    CHECK(!strcmp(ad_served("generated/decls/entitydef/mods/uplain00/p.decl"), "entityDef p {}"));
    CHECK(!strcmp(ad_served("generated/decls/entitydef/mods/uplain00/p.decl"), "entityDef p {}"));
    sh_modserve_boot_reads_done();
    CHECK(log_has("startup reads: 1 hits, 14 bytes staged"));
    log_clear();
    sh_modserve_boot_reads_done();
    CHECK(!log_has("startup reads:"));
    CHECK(sh_modserve_index_rescan() == 2);   /* the rescan reuses the boot's root */
    {
        sh_modserve_bundle_ref ref;
        sh_modmanifest_row row;
        CHECK(!strcmp(ad_served("generated/decls/entitydef/mods/uplain00/p.decl"), "entityDef p {}"));
        memset(&row, 0, sizeof row);
        strcpy_s(row.salt, sizeof row.salt, "usnap000");
        strcpy_s(row.build, sizeof row.build, h8);
        row.pinned = 1;
        CHECK(sh_modserve_row_build(&row, &ref) && !strcmp(ref.place, SH_MODSERVE_CONTENT) && !strcmp(ref.hash, h8));
    }
    test_long_index_path(root);
    sh_ms_set_root(NULL);
    strcpy_s(path, sizeof path, root);
    slash = strrchr(path, '\\');
    if (slash) *slash = 0;
    remove_tree(path);
    CHECK(sh_modserve_index_build(g_root) >= 5);
}

/* ------------------------------------------------------------------ what a kept pass looks up */

/* An in-editor pass registers while the previous map's level-1 objects are alive; a decl it keeps binds to them
 * through the engine's lookup. The ResourceLookup detour notes each return while a pass is open, and the close
 * raises what is still listed at level 1, then empties the set. */
static void test_pass_lookups(void)
{
    static kh_res old_skel, old_mat, stock, freed, later;
    static kh_res *skels[4], *mats[4];
    static kh_list ls, lm, bad;
    kh_list *head = &ls;
    sh_modserve_lookups out;
    int i;
    old_skel.name = "md6/old/body.md6skl"; old_skel.level = 1;
    old_mat.name = "models/old/body"; old_mat.level = 1;
    stock.name = "models/stock/permanent"; stock.level = 4;
    freed.name = "models/old/freed"; freed.level = 1;
    later.name = "models/old/later"; later.level = 1;
    ls.type = "md6skl"; ls.cls = "idMD6Skel"; ls.next = &lm; ls.entries = skels; ls.count = 1;
    lm.type = "material"; lm.cls = "idMaterial"; lm.next = NULL; lm.entries = mats; lm.count = 3;
    skels[0] = &old_skel;
    mats[0] = &old_mat; mats[1] = &stock; mats[2] = &later;
    /* Outside a pass: nothing is recorded and a close raises nothing. */
    CHECK(!sh_modserve_lookups_recording());
    sh_modserve_lookups_note(&old_skel);
    CHECK(sh_modserve_lookups_close(&head, &out) == 0 && out.raised == 0 && old_skel.level == 1);
    /* A pass: what it looks up is raised with it, once each; a stock object
     * already at 4 costs nothing; an object no longer listed is left alone. */
    sh_modserve_lookups_open();
    CHECK(sh_modserve_lookups_recording());
    for (i = 0; i < 3; ++i) { sh_modserve_lookups_note(&old_skel); sh_modserve_lookups_note(&old_mat); }
    sh_modserve_lookups_note(&stock);
    sh_modserve_lookups_note(&freed);
    sh_modserve_lookups_note(NULL);
    CHECK(sh_modserve_lookups_close(&head, &out) == 1);
    CHECK(out.looked_up == 4 && out.live == 3 && out.raised == 2 && out.lists == 2 && !out.overflow);
    CHECK(old_skel.level == 4 && old_mat.level == 4 && stock.level == 4 && freed.level == 1 && later.level == 1);
    CHECK(strstr(out.first, "md6/old/body.md6skl") && strstr(out.first, "models/old/body") && !strstr(out.first, "stock"));
    CHECK(!sh_modserve_lookups_recording());
    /* The set cleared: the next pass starts empty, and a lookup after the
     * close is not carried into it. */
    sh_modserve_lookups_note(&later);
    sh_modserve_lookups_open();
    CHECK(sh_modserve_lookups_close(&head, &out) == 1 && out.looked_up == 0 && out.raised == 0 && later.level == 1);
    /* Many distinct lookups grow the set; each is raised once. */
    {
        static kh_res many[5000];
        static kh_res *many_e[5000];
        static kh_list lmany;
        for (i = 0; i < 5000; ++i) { many[i].name = "models/many"; many[i].level = 1; many_e[i] = &many[i]; }
        lmany.type = "material"; lmany.cls = "idMaterial"; lmany.next = NULL; lmany.entries = many_e; lmany.count = 5000;
        lm.next = &lmany;
        sh_modserve_lookups_open();
        for (i = 0; i < 5000; ++i) { sh_modserve_lookups_note(&many[i]); sh_modserve_lookups_note(&many[4999 - i]); }
        CHECK(sh_modserve_lookups_close(&head, &out) == 1 && out.looked_up == 5000 && out.raised == 5000);
        for (i = 0; i < 5000 && many[i].level == 4; ++i) {}
        CHECK(i == 5000);
        lm.next = NULL;
    }
    /* Lists that do not read as lists: the close reports it, nothing more is
     * raised, and the set still clears. */
    bad.type = "bad"; bad.cls = "bad"; bad.next = NULL; bad.entries = NULL; bad.count = 2;
    lm.next = &bad;
    later.level = 1;
    sh_modserve_lookups_open();
    sh_modserve_lookups_note(&later);
    (void)sh_modserve_lookups_close(&head, &out);
    CHECK(out.looked_up == 1 && !sh_modserve_lookups_recording());
    lm.next = NULL;
    later.level = 1;
    sh_modserve_lookups_open();
    CHECK(sh_modserve_lookups_close(&head, &out) == 1 && out.looked_up == 0 && later.level == 1);
}

/* ------------------------------------------------------------------ what kept objects load */

/* The stand-ins call the engine side's load-nesting detours (enter/leave around ResourceGenericLoad, ResourceLookup's
 * result) as the hooks do. A Play's spawn loads the gore md6Def, its mesh and material, keeping none; a later pass
 * keeps the md6Def by name and the close follows the recorded pairs to the mesh and the material. */
static void test_load_attribution(void)
{
    static kh_res def, mesh, mat, img, stock, perm, other, child, found, outside, gone, nest[70];
    static kh_res *defs[2], *meshes[2], *mats[8], *imgs[2], *nests[70];
    static kh_list ld, lmesh, lmat, limg, lnest, bad;
    kh_list *head = &ld;
    sh_modserve_attrib out;
    int i, kept, depth, d0;
    sh_modserve_attrib_reset();
    def.name = "zion/gore/chainsaw1_scientist_right_bloody.md6"; def.level = 1;
    mesh.name = "md6/gore/chainsaw1_scientist_right_bloody.md6mesh"; mesh.level = 1;
    mat.name = "models/monsters/unwilling/unwilling_scientist_chainsaw"; mat.level = 1;
    img.name = "models/monsters/unwilling/blood.tga"; img.level = 1;
    stock.name = "models/stock/permanent"; stock.level = 4;
    perm.name = "models/stock/engine_own"; perm.level = 4;
    other.name = "models/map/unrelated"; other.level = 1;
    child.name = "models/kept/child"; child.level = 1;
    found.name = "models/kept/found"; found.level = 1;
    outside.name = "models/outside"; outside.level = 1;
    gone.name = "models/gone"; gone.level = 1;
    ld.type = "md6Def"; ld.cls = "idDeclMD6"; ld.next = &lmesh; ld.entries = defs; ld.count = 1;
    lmesh.type = "baseModel"; lmesh.cls = "idMD6Model"; lmesh.next = &lmat; lmesh.entries = meshes; lmesh.count = 1;
    lmat.type = "material"; lmat.cls = "idMaterial"; lmat.next = &limg; lmat.entries = mats; lmat.count = 6;
    limg.type = "image"; limg.cls = "idImage"; limg.next = NULL; limg.entries = imgs; limg.count = 2;
    defs[0] = &def; meshes[0] = &mesh; imgs[0] = &img; imgs[1] = &perm;
    mats[0] = &mat; mats[1] = &stock; mats[2] = &other; mats[3] = &child; mats[4] = &found; mats[5] = &outside;

    /* The Play: nested loads and a lookup inside the material's load are
     * recorded; a lookup outside any load is not; nothing is kept. */
    CHECK(sh_modserve_attrib_depth() == 0);
    d0 = sh_modserve_attrib_enter(&def, 0, &kept);
    CHECK(d0 == 0 && !kept && sh_modserve_attrib_depth() == 1);
    depth = sh_modserve_attrib_enter(&mesh, 0, &kept);
    CHECK(depth == 1 && !kept);
    {
        int dm = sh_modserve_attrib_enter(&mat, 0, &kept);
        sh_modserve_attrib_found(&img);
        sh_modserve_attrib_found(&stock);
        sh_modserve_attrib_found(&mat);      /* itself: no pair */
        sh_modserve_attrib_leave(dm);
    }
    sh_modserve_attrib_leave(depth);
    sh_modserve_attrib_leave(d0);
    CHECK(sh_modserve_attrib_depth() == 0);
    sh_modserve_attrib_found(&other);
    CHECK(sh_modserve_attrib_close(&head, 0, &out) == 1);
    CHECK(out.pairs == 4 && out.raised == 0 && out.followed == 0 && out.kept == 0 && out.lists == 4 && !out.overflow);
    CHECK(def.level == 1 && mesh.level == 1 && mat.level == 1 && img.level == 1 && other.level == 1);

    /* A pass keeps the md6Def by name: the close follows the pairs from it,
     * transitively; the stock material stays as it is, the unrelated one at 1. */
    def.level = 4;
    sh_modserve_kept_add(&def);
    CHECK(sh_modserve_kept_has(&def) && !sh_modserve_kept_has(&mesh));
    CHECK(sh_modserve_attrib_close(&head, 0, &out) == 1);
    CHECK(out.pairs == 4 && out.followed == 4 && out.raised == 3 && out.kept == 5);
    CHECK(mesh.level == 4 && mat.level == 4 && img.level == 4 && stock.level == 4 && other.level == 1);
    CHECK(strstr(out.first, "chainsaw1_scientist_right_bloody.md6mesh") && strstr(out.first, "unwilling_scientist_chainsaw") &&
          !strstr(out.first, "stock") && !strstr(out.first, "unrelated"));
    CHECK(sh_modserve_kept_has(&mat) && sh_modserve_kept_has(&img) && !sh_modserve_kept_has(&other));
    /* A rerun raises nothing; the followed pairs are not kept. */
    CHECK(sh_modserve_attrib_close(&head, 0, &out) == 1 && out.raised == 0 && out.followed == 0 && out.pairs == 0);
    /* A permanent object's pairs are not kept past a close: the engine's own
     * level-4 objects are never raised, so nothing could follow them. */
    d0 = sh_modserve_attrib_enter(&perm, 0, &kept);
    sh_modserve_attrib_found(&other);
    sh_modserve_attrib_leave(d0);
    CHECK(sh_modserve_attrib_close(&head, 0, &out) == 1 && out.pairs == 1 && out.raised == 0);
    CHECK(sh_modserve_attrib_close(&head, 0, &out) == 1 && out.pairs == 0 && other.level == 1);

    /* A kept object's load: what it loads and looks up is kept as it loads,
     * the loaded child when its own load returns; a lookup outside is not. */
    d0 = sh_modserve_attrib_enter(&def, 0, &kept);
    CHECK(!kept);                            /* nothing open around it */
    depth = sh_modserve_attrib_enter(&child, 0, &kept);
    CHECK(kept && child.level == 1);         /* raised when its load returns */
    sh_modserve_attrib_leave(depth);
    CHECK(sh_modserve_attrib_keep(&child) == 1 && child.level == 4);
    sh_modserve_attrib_found(&found);
    CHECK(found.level == 4 && sh_modserve_kept_has(&found));
    sh_modserve_attrib_leave(d0);
    sh_modserve_attrib_found(&outside);
    CHECK(outside.level == 1 && !sh_modserve_kept_has(&outside));
    CHECK(sh_modserve_attrib_keep(&outside) == 0 && outside.level == 1);
    CHECK(sh_modserve_attrib_close(&head, 0, &out) == 1 && out.raised_at_load == 2 && out.raised == 0);

    /* A load that allocates from a map heap is never raised, by any keep: the map's next load releases what it
     * allocated (the gore skeleton's joints). The keep names it; once it loads again in process heap 0 it is. */
    {
        static kh_res gore;
        char left[300];
        gore.name = "md6/gore/chainsaw1_scientist_right_bloody.md6skl"; gore.level = 1;
        mats[6] = &gore; lmat.count = 7;
        CHECK(sh_modserve_left_to_map(left, sizeof left) == 0);
        d0 = sh_modserve_attrib_enter(&def, 0, &kept);
        depth = sh_modserve_attrib_enter(&gore, 2, &kept);
        CHECK(kept);
        sh_modserve_attrib_leave(depth);
        CHECK(sh_modserve_attrib_keep(&gore) == 0 && gore.level == 1);
        sh_modserve_attrib_leave(d0);
        CHECK(sh_modserve_attrib_close(&head, 0, &out) == 1 && out.raised == 0 && gore.level == 1);
        CHECK(sh_modserve_left_to_map(left, sizeof left) == 2 && strstr(left, "right_bloody.md6skl"));
        CHECK(sh_modserve_left_to_map(left, sizeof left) == 0 && !left[0]);
        /* The one keep every level write uses refuses it and names it, and
         * keeps a resource no map heap owns. */
        CHECK(!sh_modserve_keepable(&gore) && sh_modserve_keep(&gore) == 0 && gore.level == 1);
        CHECK(sh_modserve_left_to_map(left, sizeof left) == 2 && strstr(left, "right_bloody.md6skl"));
        {
            CHECK(sh_modserve_tracking_needed(0, 0, 0) == 0);
            CHECK(sh_modserve_tracking_needed(0, 0, 1) == SH_MODSERVE_TRACK_LOAD);
            CHECK(sh_modserve_tracking_needed(1, 0, 0) == (SH_MODSERVE_TRACK_LOAD | SH_MODSERVE_TRACK_CONTENT));
            CHECK(sh_modserve_tracking_needed(0, 1, 0) == (SH_MODSERVE_TRACK_LOAD | SH_MODSERVE_TRACK_CONTENT));
            CHECK(sh_modserve_tracking_needed(2, 0, 1) == (SH_MODSERVE_TRACK_LOAD | SH_MODSERVE_TRACK_CONTENT));
            static kh_res preloaded;
            kh_list source_list = {0};
            preloaded.list = &source_list;
            source_list.cls = "idMD6Anim";
            preloaded.level = 1;
            CHECK(sh_modserve_temporary_load_moves(&preloaded, 2, 0));
            CHECK(!sh_modserve_temporary_load_moves(&preloaded, 0, 1));
            source_list.cls = "idDeclMD6";
            CHECK(sh_modserve_temporary_load_moves(&preloaded, 2, 1));
            CHECK(!sh_modserve_temporary_load_moves(&preloaded, 2, 0));
            preloaded.level = 2;
            CHECK(!sh_modserve_temporary_load_moves(&preloaded, 2, 1));
            source_list.cls = "idImage";
            preloaded.level = 1;
            CHECK(!sh_modserve_temporary_load_moves(&preloaded, 2, 1));
            preloaded.list = NULL;
            preloaded.name = "ai/demon/cyberdemon";
            preloaded.level = 1;
            CHECK(!sh_modserve_palette_reference(&preloaded, 0) && preloaded.level == 1);
            CHECK(sh_modserve_palette_reference(&preloaded, 1) && preloaded.level == 4);
            CHECK(sh_modserve_palette_reference(&preloaded, 0));
            preloaded.state = 2;
            CHECK(!sh_modserve_palette_reference(&preloaded, 0) && !sh_modserve_palette_reference(&preloaded, 1));
            preloaded.state = 0;
            preloaded.level = 2;
            CHECK(!sh_modserve_palette_reference(&preloaded, 1) && preloaded.level == 2);
            CHECK(sh_modserve_left_to_map(NULL, 0) == 1);
            static kh_res plain;
            plain.name = "models/plain"; plain.level = 1;
            CHECK(sh_modserve_keepable(&plain) && sh_modserve_keep(&plain) == 1 && plain.level == 4 &&
                  sh_modserve_kept_has(&plain));
            CHECK(sh_modserve_keep(&plain) == 1 && plain.level == 4 && sh_modserve_left_to_map(NULL, 0) == 0);
            plain.level = 2;
            depth = sh_modserve_attrib_enter(&plain, 0, &kept);
            sh_modserve_attrib_leave(depth);
            CHECK(!sh_modserve_attrib_keep(&plain) && !sh_modserve_keep(&plain) && plain.level == 2);
            CHECK(sh_modserve_left_to_map(NULL, 0) == 2);
        }
        /* The holds by name and a pass's lookups leave it too. */
        sh_modserve_lookups_open();
        sh_modserve_lookups_note(&gore);
        CHECK(sh_modserve_lookups_close(&head, NULL) == 1 && gore.level == 1);
        CHECK(sh_modserve_left_to_map(NULL, 0) == 1);
        /* Loaded again in process heap 0 (a pass's scope): kept. */
        d0 = sh_modserve_attrib_enter(&def, 0, &kept);
        depth = sh_modserve_attrib_enter(&gore, 0, &kept);
        sh_modserve_attrib_leave(depth);
        CHECK(kept && sh_modserve_attrib_keep(&gore) == 1 && gore.level == 4);
        sh_modserve_attrib_leave(d0);
        /* Kept at level 4, a later load of it with a map's heap selected
         * moves to process heap 0; process heap 0, an unknown heap, a
         * resource the product does not keep, or one back at level 1 do not. */
        CHECK(sh_modserve_kept_has(&gore) && sh_modserve_kept_load_moves(&gore, 2) == 1);
        CHECK(sh_modserve_kept_load_moves(&gore, 0) == 0 && sh_modserve_kept_load_moves(&gore, -1) == 0);
        CHECK(sh_modserve_kept_load_moves(&outside, 2) == 0 && sh_modserve_kept_load_moves(NULL, 2) == 0);
        CHECK(stock.level == 4 && !sh_modserve_kept_has(&perm) && sh_modserve_kept_load_moves(&perm, 2) == 0);
        /* An unknown heap (-1) neither marks nor clears. */
        gore.level = 1;
        CHECK(sh_modserve_kept_load_moves(&gore, 2) == 0);
        depth = sh_modserve_attrib_enter(&gore, -1, &kept);
        sh_modserve_attrib_leave(depth);
        CHECK(sh_modserve_attrib_close(&head, 0, &out) == 1 && gore.level == 4 && sh_modserve_left_to_map(NULL, 0) == 0);
        lmat.count = 6;
    }

    /* Depth: 70 nested loads; past the bound nothing is attributed, the
     * depth is still counted, and a leave restores it however deep the load
     * that skipped its own leave was (the detour's __finally). */
    for (i = 0; i < 70; ++i) { nest[i].name = "models/nest"; nest[i].level = 1; nests[i] = &nest[i]; }
    lnest.type = "material"; lnest.cls = "idMaterial"; lnest.next = NULL; lnest.entries = nests; lnest.count = 70;
    limg.next = &lnest;
    d0 = sh_modserve_attrib_enter(&def, 0, &kept);
    for (i = 0; i < 70; ++i) (void)sh_modserve_attrib_enter(&nest[i], 0, &kept);
    CHECK(sh_modserve_attrib_depth() == 71);
    sh_modserve_attrib_leave(d0 + 3);        /* a throw out of the fourth load */
    CHECK(sh_modserve_attrib_depth() == 3);
    sh_modserve_attrib_leave(d0);
    CHECK(sh_modserve_attrib_depth() == 0);
    CHECK(sh_modserve_attrib_close(&head, 0, &out) == 1);
    for (i = 0; i < SH_MODSERVE_NEST_MAX; ++i) CHECK(nest[i].level == 4);
    for (i = SH_MODSERVE_NEST_MAX; i < 70; ++i) CHECK(nest[i].level == 1);
    limg.next = NULL;

    /* A kept address no list holds any longer is dropped: a resource the
     * engine later creates there is not kept. */
    sh_modserve_kept_add(&gone);
    CHECK(sh_modserve_kept_has(&gone));
    CHECK(sh_modserve_attrib_close(&head, 0, &out) == 1 && !sh_modserve_kept_has(&gone));
    mats[6] = &gone; lmat.count = 7;
    CHECK(sh_modserve_attrib_close(&head, 0, &out) == 1 && gone.level == 1);

    /* Before the purge the pairs are forgotten: a parent kept after it does
     * not reach what an earlier load of that address recorded. */
    other.level = 1; outside.level = 1;
    d0 = sh_modserve_attrib_enter(&other, 0, &kept);
    sh_modserve_attrib_found(&outside);
    sh_modserve_attrib_leave(d0);
    CHECK(sh_modserve_attrib_close(&head, 1, &out) == 1 && out.pairs >= 1 && out.raised == 0 && outside.level == 1);
    sh_modserve_kept_add(&other);
    CHECK(sh_modserve_attrib_close(&head, 0, &out) == 1 && out.pairs == 0 && out.followed == 0 && outside.level == 1);
    other.level = 1;
    CHECK(sh_modserve_attrib_close(&head, 0, &out) == 1 && other.level == 4);   /* kept itself: raised */

    /* Bounds: past a million pairs recording stops and the close says so;
     * the close then starts afresh. */
    {
        static kh_res parents[1025], children[1024];
        for (i = 0; i < (1 << 20) + 8; ++i)
            (void)sh_modserve_attrib_note(&parents[i / 1024], &children[i % 1024]);
    }
    CHECK(sh_modserve_attrib_close(&head, 0, &out) == 1 && out.overflow && out.pairs == (1u << 20));
    CHECK(sh_modserve_attrib_close(&head, 0, &out) == 1 && !out.overflow && out.pairs == 0);

    /* Lists that do not read as lists: the close reports it and raises nothing. */
    bad.type = "bad"; bad.cls = "bad"; bad.next = NULL; bad.entries = NULL; bad.count = 2;
    limg.next = &bad;
    outside.level = 1;
    sh_modserve_kept_add(&outside);
    CHECK(sh_modserve_attrib_close(&head, 0, &out) == 0 && outside.level == 1);
    limg.next = NULL;
    sh_modserve_attrib_reset();
}

static void test_sparse_attribution(void)
{
    const char *names[] = {"root", "left", "right", "late", "child", "old", "forgotten"};
    for (int sparse = 0; sparse <= 1; ++sparse) {
        kh_res res[16] = {0}, *entries[16];
        kh_list list = {0}, *head = &list;
        sh_modserve_attrib out;
        int roots = 1;
        list.type = "material"; list.cls = "idMaterial"; list.entries = entries; list.count = 16;
        sh_modserve_attrib_reset();
        for (int i = 0; i < list.count; ++i) {
            entries[i] = &res[i]; res[i].list = &list; res[i].level = 1;
            res[i].name = i < 7 ? names[i] : "unrelated";
        }
        sh_modserve_attrib_note(&res[0], &res[1]);
        sh_modserve_attrib_note(&res[0], &res[2]);
        sh_modserve_attrib_note(&res[1], &res[2]);
        sh_modserve_attrib_note(&res[2], &res[1]);
        sh_modserve_attrib_note(&res[3], &res[4]);
        sh_modserve_attrib_note(&res[5], &res[6]);
        CHECK(sh_modserve_keep(&res[0]));
        if (sparse) for (int i = 7; i < list.count; ++i) roots += sh_modserve_keep(&res[i]);
        CHECK(sh_modserve_attrib_close(&head, 0, &out));
        CHECK(out.pairs == 6 && out.followed == 2 && out.raised == 2 && out.kept == roots + 2);
        CHECK(!out.overflow && out.lists == 1 && !strcmp(out.first, "left, right"));
        CHECK(res[1].level == 4 && res[2].level == 4 && res[3].level == 1);
        CHECK(sh_modserve_keep(&res[3]));
        CHECK(sh_modserve_attrib_close(&head, 1, &out) && out.pairs == 2 && out.followed == 1);
        CHECK(out.raised == 1 && !strcmp(out.first, "child") && res[4].level == 4);
        CHECK(sh_modserve_keep(&res[5]));
        CHECK(sh_modserve_attrib_close(&head, 0, &out) && out.pairs == 0 && out.raised == 0 && res[6].level == 1);
        sh_modserve_attrib_reset();
    }
}

static void test_decal_atlas_lifetime(void)
{
    kh_list atlas = {0}, images = {0};
    kh_res decal = {0}, image = {0}, parent = {0};
    kh_res *decals[] = {&decal}, *textures[] = {&image};
    kh_list *head = &atlas;
    sh_modserve_watermark mark;
    sh_modserve_raised raised;
    sh_modserve_attrib attrib;
    int kept, depth;

    sh_modserve_attrib_reset();
    atlas.type = "decalatlas"; atlas.cls = "idLightAtlasResource"; atlas.entries = decals; atlas.next = &images;
    images.type = "image"; images.cls = "idImage"; images.entries = textures;
    decal.list = &atlas; decal.name = "mods/testatlas/blood"; decal.level = 1;
    image.list = &images; image.name = "mods/testatlas/blood"; image.level = 1;
    parent.level = 4;
    CHECK(sh_modserve_watermark_take(&head, &mark) == 1);
    atlas.count = images.count = 1;
    CHECK(sh_modserve_watermark_raise(&head, &mark, &raised) == 1 && raised.created == 2 && raised.raised == 1);
    CHECK(decal.level == 1 && image.level == 4 && !sh_modserve_kept_has(&decal));
    sh_modserve_watermark_free(&mark);

    sh_modserve_kept_add(&parent);
    depth = sh_modserve_attrib_enter(&parent, 0, &kept);
    sh_modserve_attrib_found(&decal);
    sh_modserve_attrib_leave(depth);
    CHECK(sh_modserve_attrib_close(&head, 0, &attrib) == 1 && attrib.pairs == 0);
    CHECK(!sh_modserve_keepable(&decal) && !sh_modserve_keep(&decal) && decal.level == 1);
    decal.level = 4;
    sh_modserve_kept_add(&decal);
    CHECK(!sh_modserve_keep(&decal) && !sh_modserve_kept_has(&decal) && decal.level == 4);
    sh_modserve_attrib_reset();
}

#include "hands_subweb.h"

static const char HS_STOCK_MP[] =
"{\n"
"\tprops {\n"
"\t\tmodelInfos {\n"
"\t\t\t\"zion/player/human/base/mp.md6\" \"\"\n"
"\t\t\t\"zion/objects/weapons/stock_a.md6\" \"\"\n"
"\t\t}\n"
"\t}\n"
"\tsubWebs {\n"
"\t\tsubWeb \"stock_one\" {\n"
"\t\t\tnode \"idle\" { blendTrees { tree { modelIndex 0 } tree { modelIndex 1 } } }\n"
"\t\t}\n"
"\t}\n"
"}\n";

static const char HS_STOCK_D1[] =
"{\n"
"\tprops {\n"
"\t\tmodelInfos {\n"
"\t\t\t\"zion/player/human/base/mp.md6\" \"\"\n"
"\t\t\t\"zion/objects/weapons/stock_a.md6\" \"\"\n"
"\t\t}\n"
"\t}\n"
"\tsubWebs {\n"
"\t\tsubWeb \"stock_one_d1\" {\n"
"\t\t\tnode \"idle\" { blendTrees { tree { modelIndex 0 } tree { modelIndex 1 } } }\n"
"\t\t}\n"
"\t}\n"
"}\n";

static int hs_stock_id(void *ctx, const char *req, char sha[SH_MB_HASH_HEX + 1], unsigned long long *size)
{
    const char *src = NULL;
    (void)ctx;
    if (!_stricmp(req, SH_HS_TARGET_MP) || !_stricmp(req, SH_HS_TARGET_SP)) src = HS_STOCK_MP;
    else if (!_stricmp(req, SH_HS_TARGET_MP_D1) || !_stricmp(req, SH_HS_TARGET_SP_D1)) src = HS_STOCK_D1;
    else return SH_MB_STOCK_ABSENT;
    sh_mb_sha256_hex(src, strlen(src), sha);
    if (size) *size = strlen(src);
    return SH_MB_STOCK_OK;
}

static int hs_probe_reads;

static int hs_stock_read(void *ctx, const char *req, const char *sha, unsigned char **bytes, size_t *len)
{
    const char *src = NULL;
    unsigned char *buf;
    (void)ctx;
    (void)sha;
    if (hs_probe_reads) {
        extern SRWLOCK g_build_lock, g_scope_lock;
        check_lock_released(&g_build_lock);
        check_lock_released(&g_scope_lock);
        hs_probe_reads++;
    }
    if (!_stricmp(req, SH_HS_TARGET_MP) || !_stricmp(req, SH_HS_TARGET_SP)) src = HS_STOCK_MP;
    else if (!_stricmp(req, SH_HS_TARGET_MP_D1) || !_stricmp(req, SH_HS_TARGET_SP_D1)) src = HS_STOCK_D1;
    else return SH_MB_STOCK_ABSENT;
    *len = strlen(src);
    buf = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, *len + 1);
    if (!buf) return SH_MB_STOCK_UNAVAILABLE;
    memcpy(buf, src, *len + 1);
    *bytes = buf;
    return SH_MB_STOCK_OK;
}

static void hs_write_str(const char *path, const char *s)
{
    write_file(path, s, strlen(s));
}

static int hs_stock_exists(void *ctx, const char *req)
{
    (void)ctx;
    return !_stricmp(req, SH_HS_TARGET_MP) || !_stricmp(req, SH_HS_TARGET_MP_D1) ||
           !_stricmp(req, SH_HS_TARGET_SP) || !_stricmp(req, SH_HS_TARGET_SP_D1) ? 1 : 0;
}

static int hud_stock_exists(void *ctx, const char *req)
{
    (void)ctx;
    return !_stricmp(req,"generated/decls/renderprog/guiblend.decl");
}

static int hud_script_check(const char *file, int entry, const char *text, size_t len,
                            int *line, char **what, char **todo)
{
    (void)line; (void)what; (void)todo;
    return entry && strstr(file, ".lua") && len >= 5 && !memcmp(text,"api=1",5);
}

static void count_hud(void *ctx, const char *salt, int kind, const mpj *row)
{
    CHECK(!strcmp(salt,"visor123"));
    if (kind == HUD_FONT) {
        sh_custom_font *f = sh_font_load(row,salt);
        CHECK(f && f->count == 1 && sh_font_lookup(f,'A'));
        sh_font_release(f);
    }
    *(int *)ctx |= 1 << kind;
}

/* A real build with no entities and no top-level scripts. Each choice
 * alone must locate the bundle before the map has any active rows. */
static void test_hud_modserve(void)
{
    char root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH], out[1][65], *why = NULL;
    int mode = sh_modserve_scope_mode_get(), on = sh_modserve_scope_enabled();
    strcpy_s(root,sizeof root,g_root);
    char *slash = strrchr(root,'\\');
    if (slash) *slash = 0;
    strcat_s(root,sizeof root,"\\hudmods");
    snprintf(dir,sizeof dir,"%s\\visor",root);
    snprintf(path,sizeof path,"%s\\scripts\\huds",dir); mkdirs(path);
    snprintf(path,sizeof path,"%s\\scripts\\crosshairs",dir); mkdirs(path);
    snprintf(path,sizeof path,"%s\\fonts",dir); mkdirs(path);
    snprintf(path,sizeof path,"%s\\mod.json",dir);
    hs_write_str(path,"{\"name\":\"Visor\",\"player_huds\":[{\"name\":\"Mask\",\"id\":\"mask\","
                      "\"script\":\"scripts/huds/mask.lua\"}],\"crosshairs\":[{\"name\":\"Ring\",\"id\":\"ring\","
                      "\"script\":\"scripts/crosshairs/ring.lua\"}]}");
    snprintf(path,sizeof path,"%s\\scripts\\huds\\mask.lua",dir);
    hs_write_str(path,"api=1\nprint('mask')\n");
    snprintf(path,sizeof path,"%s\\scripts\\crosshairs\\ring.lua",dir);
    hs_write_str(path,"api=1\nprint('ring')\n");
    snprintf(path,sizeof path,"%s\\fonts\\pixel.json",dir);
    hs_write_str(path,"{\"texture\":\"fonts/pixel.tga\",\"atlas_width\":1,\"atlas_height\":1,"
                      "\"line_height\":2,\"glyphs\":{\"A\":{\"x\":0,\"y\":0,\"w\":1,\"h\":1,\"advance\":1}}}");
    snprintf(path,sizeof path,"%s\\fonts\\pixel.tga",dir);
    const char grey[] = {0,0,3,0,0,0,0,0,0,0,0,0,1,0,1,0,8,32,127};
    write_file(path,grey,sizeof grey);
    sh_mb_bundle b = {0};
    sh_mb_resolver res = {0};
    res.stock = hud_stock_exists;
    sh_mb_set_script_check(hud_script_check);
    CHECK(sh_mb_build(dir,"visor123",&res,&b));
    sh_mb_set_script_check(NULL);
    if (b.errors) { fprintf(stderr,"%s\n",b.first_cause); sh_mb_free(&b); return; }
    CHECK(sh_mb_write(&b,dir,&why));
    free(why);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root)==1);
    sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    sh_modserve_scope_set(NULL,0,1);
    int kinds = 0;
    sh_modserve_each_hud(0,count_hud,&kinds);
    CHECK(kinds == 7);
    const char *names[] = {"mods/visor123/player_huds/mask","mods/visor123/crosshairs/ring","mods/visor123/fonts/pixel"};
    for (int k = 0; k < 3; k++)
        CHECK(modserve_bundles_for_names(names+k,1,out,1)==1 && !strcmp(out[0],b.hash));
    sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
    CHECK(!sh_modserve_script_files("visor123",NULL,NULL));
    const char *pins[] = {b.hash};
    sh_modserve_scope_set(pins,1,1);
    kinds = 0;
    sh_modserve_each_hud(1,count_hud,&kinds);
    CHECK(kinds == 7 && sh_modserve_script_files("visor123",NULL,NULL)==2);
    sh_modserve_scope_mode(mode);
    sh_modserve_scope_set(NULL,0,0);
    sh_modserve_scope_enable(on);
    sh_mb_free(&b);
}

static void test_hands_subweb_modserve(void)
{
    char top[MAX_PATH], root[MAX_PATH], dir_a[MAX_PATH], dir_b[MAX_PATH], p[MAX_PATH];
    char *slash, *why = NULL;
    sh_mb_bundle ba, bb;
    sh_mb_stock_ops sops;
    sh_mb_resolver res;
    sh_modserve_hit hit;
    char text[4096];
    const char *one[1], *both[2];

    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\hs_mods", top);
    _snprintf_s(dir_a, sizeof dir_a, _TRUNCATE, "%s\\mod_alpha", root);
    _snprintf_s(dir_b, sizeof dir_b, _TRUNCATE, "%s\\mod_beta", root);
    mkdirs(dir_a);
    mkdirs(dir_b);

    /* Mod A has a weapon pickup. Mod B contributes only a hands web. */
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\decls\\weapon", dir_a); mkdirs(p);
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\decls\\weapon\\alpha.decl", dir_a);
    hs_write_str(p, "{ edit = {} }\n");
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\decls\\snapeditorentitydef", dir_a); mkdirs(p);
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\decls\\snapeditorentitydef\\alpha.decl", dir_a);
    hs_write_str(p, "{ edit = {} }\n");
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\meshes", dir_a); mkdirs(p);
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\decls\\hands_subweb", dir_a); mkdirs(p);
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\mod.json", dir_a);
    hs_write_str(p, "{\"name\":\"Mod Alpha\",\"hands_subwebs\":[\"decls/hands_subweb/alpha.decl\"]}\n");
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\meshes\\alpha_gun.md6.decl", dir_a);
    hs_write_str(p, "{\n\tinit { }\n}\n");
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\decls\\hands_subweb\\alpha.decl", dir_a);
    hs_write_str(p,
        "{\n"
        "\tmodelInfos {\n"
        "\t\t\"meshes/alpha_gun.md6\" \"\"\n"
        "\t}\n"
        "\tsubWebs {\n"
        "\t\tsubWeb \"alpha_web\" {\n"
        "\t\t\tnode \"idle\" { blendTrees { tree { modelIndex 0 } tree { modelIndex 1 } } }\n"
        "\t\t}\n"
        "\t}\n"
        "}\n");

    /* Mod B */
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\meshes", dir_b); mkdirs(p);
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\decls\\hands_subweb", dir_b); mkdirs(p);
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\mod.json", dir_b);
    hs_write_str(p, "{\"name\":\"Mod Beta\",\"hands_subwebs\":[\"decls/hands_subweb/beta.decl\"]}\n");
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\meshes\\beta_gun.md6.decl", dir_b);
    hs_write_str(p, "{\n\tinit { }\n}\n");
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\decls\\hands_subweb\\beta.decl", dir_b);
    hs_write_str(p,
        "{\n"
        "\tmodelInfos {\n"
        "\t\t\"meshes/beta_gun.md6\" \"\"\n"
        "\t}\n"
        "\tsubWebs {\n"
        "\t\tsubWeb \"beta_web\" {\n"
        "\t\t\tnode \"idle\" { blendTrees { tree { modelIndex 0 } tree { modelIndex 1 } } }\n"
        "\t\t}\n"
        "\t}\n"
        "}\n");

    memset(&sops, 0, sizeof sops);
    sops.identify = hs_stock_id;
    sops.read = hs_stock_read;
    sh_mb_set_stock_ops(&sops);
    memset(&res, 0, sizeof res);
    res.stock = hs_stock_exists;
    memset(&ba, 0, sizeof ba);
    memset(&bb, 0, sizeof bb);

    if (!sh_mb_build(dir_a, "hsmodaaa", &res, &ba) || ba.errors)
        fprintf(stderr, "  hs ba build err=%u cause=%s\n", ba.errors, ba.first_cause ? ba.first_cause : "(none)");
    CHECK(ba.errors == 0 && ba.hash[0] != 0);
    CHECK(ba.registries && strstr(ba.registries, "\"handsSubwebs\"") &&
          strstr(ba.registries, "mods/hsmodaaa/alpha_gun.md6") &&
          strstr(ba.registries, "\"alpha_web\""));
    CHECK(sh_mb_write(&ba, dir_a, &why) == 1);
    free(why); why = NULL;

    if (!sh_mb_build(dir_b, "hsmodbbb", &res, &bb) || bb.errors)
        fprintf(stderr, "  hs bb build err=%u cause=%s\n", bb.errors, bb.first_cause ? bb.first_cause : "(none)");
    CHECK(bb.errors == 0 && bb.hash[0] != 0);
    CHECK(bb.registries && strstr(bb.registries, "\"handsSubwebs\"") &&
          strstr(bb.registries, "mods/hsmodbbb/beta_gun.md6") &&
          strstr(bb.registries, "\"beta_web\""));
    CHECK(sh_mb_write(&bb, dir_b, &why) == 1);
    free(why); why = NULL;

    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 2);

    /* Vanilla map scope: no hands_subweb mods declared -> stock served untouched (no hit) */
    sh_modserve_scope_set(NULL, 0, 1);
    CHECK(!sh_modserve_lookup(SH_HS_TARGET_MP, &hit));
    CHECK(!sh_modserve_lookup(SH_HS_TARGET_MP_D1, &hit));

    /* A placed pickup does not install the gameplay hands in the editor.
     * Entering Play must replace that memo even with an identical listing. */
    int mode = sh_modserve_scope_mode_get();
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    one[0] = ba.hash;
    sh_modserve_scope_set(one, 1, 1);
    CHECK(!sh_modserve_lookup(SH_HS_TARGET_MP, &hit));
    CHECK(!sh_modserve_lookup(SH_HS_TARGET_SP, &hit));
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) > 0);
    text[0] = 0;
    CHECK(open_text(SH_HS_TARGET_MP, text, sizeof text) == 1);
    CHECK(strstr(text, "\"mods/hsmodaaa/alpha_gun.md6\" \"\"\t// modelIndex 2") != NULL);
    CHECK(strstr(text, "subWeb \"alpha_web\"") != NULL);
    CHECK(strstr(text, "tree { modelIndex 0 } tree { modelIndex 2 }") != NULL);
    CHECK(strstr(text, "subWeb \"beta_web\"") == NULL);
    text[0] = 0;
    CHECK(open_text(SH_HS_TARGET_MP_D1, text, sizeof text) == 1);
    CHECK(strstr(text, "subWeb \"stock_one_d1\"") != NULL);
    CHECK(strstr(text, "subWeb \"alpha_web\"") != NULL);
    text[0] = 0;
    CHECK(open_text(SH_HS_TARGET_SP, text, sizeof text) == 1);
    CHECK(strstr(text, "subWeb \"alpha_web\"") != NULL);
    text[0] = 0;
    CHECK(open_text(SH_HS_TARGET_SP_D1, text, sizeof text) == 1);
    CHECK(strstr(text, "subWeb \"alpha_web\"") != NULL);

    /* Two-mod scope (Mod A + Mod B): seamless composition with non-colliding indices 2 and 3 */
    both[0] = ba.hash;
    both[1] = bb.hash;
    sh_modserve_scope_set(both, 2, 1);
    text[0] = 0;
    CHECK(open_text(SH_HS_TARGET_MP, text, sizeof text) == 1);
    CHECK(strstr(text, "\"mods/hsmodaaa/alpha_gun.md6\" \"\"\t// modelIndex 2") != NULL);
    CHECK(strstr(text, "\"mods/hsmodbbb/beta_gun.md6\" \"\"\t// modelIndex 3") != NULL);
    {
        const char *sa = strstr(text, "subWeb \"alpha_web\"");
        const char *sb = strstr(text, "subWeb \"beta_web\"");
        CHECK(sa && sb && sa < sb);
        CHECK(sa && strstr(sa, "tree { modelIndex 0 } tree { modelIndex 2 }") != NULL);
        CHECK(sb && strstr(sb, "tree { modelIndex 0 } tree { modelIndex 3 }") != NULL);
    }

    /* Prepare an unrelated addition. All registry source reads must occur
     * without game locks and the selected subwebs must survive publication. */
    {
        static const fx_file extra[] = {
            { B_THING, "entityDef thing {}", -1, "entityDef", "mods/bobskins/thing", NULL, '3' },
        };
        make_bundle(root, "other", "bobskins", 'd', NULL, extra, 1, NULL);
        hs_probe_reads = 1;
        sh_modserve_prepared *prepared = sh_modserve_index_prepare();
        CHECK(prepared && hs_probe_reads > 1);
        int changed = 0;
        CHECK(sh_modserve_index_commit(prepared, &changed) == 3 && changed);
        hs_probe_reads = 0;
        text[0] = 0;
        CHECK(open_text(SH_HS_TARGET_MP, text, sizeof text) == 1 &&
              strstr(text, "alpha_web") && strstr(text, "beta_web"));
    }

    /* Returning to edit removes only A. Re-entering Play restores both. */
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR) > 0);
    CHECK(open_text(SH_HS_TARGET_MP, text, sizeof text) == 1 &&
          !strstr(text, "alpha_web") && strstr(text, "beta_web"));
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) > 0);
    CHECK(open_text(SH_HS_TARGET_MP, text, sizeof text) == 1 &&
          strstr(text, "alpha_web") && strstr(text, "beta_web"));
    (void)sh_modserve_scope_mode(mode);
    /* Back to vanilla map: zero bleed */
    sh_modserve_scope_set(NULL, 0, 1);
    CHECK(!sh_modserve_lookup(SH_HS_TARGET_MP, &hit));

    sh_modserve_scope_enable(0);
    sh_mb_set_stock_ops(NULL);
    sh_mb_free(&ba);
    sh_mb_free(&bb);
    printf("-- additive hands_subwebs: builds, composes across mods onto fp_hands_mp/d1, zero vanilla bleed\n");
}

static void audit107_retire_in_file_cb(void *ctx, const char *req, uint64_t sz, const char *id, const char *hash)
{
    int *blocked = (int *)ctx;
    (void)req; (void)sz; (void)id; (void)hash;
    if (sh_modserve_index_retire() == 0) (*blocked)++;
}

static void audit107_retire_in_line_cb(void *ctx, const char *line)
{
    int *blocked = (int *)ctx;
    (void)line;
    if (sh_modserve_index_retire() == 0) (*blocked)++;
}

static void test_audit_107_serving(void)
{
    static const fx_file f_a[] = {
        { "generated/decls/entitydef/stock/shared_enemy.decl",
          "entityDef stock/shared_enemy {\n\tlist = {\n\t\titem[0] = \"from_a\";\n\t}\n}\n",
          -1, "entityDef", "stock/shared_enemy", NULL, 'a' },
    };
    static const fx_file f_b1[] = {
        { "generated/decls/entitydef/stock/shared_enemy.decl",
          "entityDef stock/shared_enemy {\n\tlist = {\n\t\titem[0] = \"from_b_v1\";\n\t}\n}\n",
          -1, "entityDef", "stock/shared_enemy", NULL, 'b' },
        { "generated/decls/entitydef/mods/aud107b0/extra.decl",
          "entityDef mods/aud107b0/extra {}", -1, "entityDef", "mods/aud107b0/extra", NULL, 'e' },
    };
    static const fx_file f_b2[] = {
        { "generated/decls/entitydef/stock/shared_enemy.decl",
          "entityDef stock/shared_enemy {\n\tlist = {\n\t\titem[0] = \"from_b_v2\";\n\t}\n}\n",
          -1, "entityDef", "stock/shared_enemy", NULL, 'c' },
        { "generated/decls/entitydef/mods/aud107b0/extra.decl",
          "entityDef mods/aud107b0/extra {}", -1, "entityDef", "mods/aud107b0/extra", NULL, 'e' },
    };
    static const fx_file f_b3[] = {
        { "generated/decls/entitydef/mods/aud107b0/extra.decl",
          "entityDef mods/aud107b0/extra {}", -1, "entityDef", "mods/aud107b0/extra", NULL, 'e' },
    };
    static const fx_file f_b4[] = {
        { "generated/decls/entitydef/mods/aud107b0/extra.decl",
          "entityDef mods/aud107b0/extra {}", -1, "entityDef", "mods/aud107b0/extra", NULL, 'e' },
        { "generated/decls/entitydef/mods/aud107b0/added_during_play.decl",
          "entityDef mods/aud107b0/added_during_play {}", -1, "entityDef", "mods/aud107b0/added_during_play", NULL, 'd' },
    };
    static const char sh_shadow[] = "\"generated/decls/entitydef/stock/shared_enemy.decl\"";
    char top[MAX_PATH], root[MAX_PATH], *slash, *t;
    char hash_a[65], hash_b[65];
    const char *list_b[1];
    const char *list_ab[2];
    sh_modserve_diff d;
    rf_seen seen;
    sh_modserve_plan plan;
    unsigned char *bytes = NULL;
    size_t len = 0;
    int blocked = 0, i;

    printf("-- audit #107 regressions: reader guards, scoped ms_diff, refresh_new pending, composed rescan carryover\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s%s", top, "/audit107/mods");
    for (t = root; *t; ++t) if (*t == '/') *t = '\\';
    mkdirs(root);
    hash64('a', hash_a);
    hash64('b', hash_b);
    make_bundle(root, "mod_a", "aud107a0", 'a', sh_shadow, f_a, 1, "{\"installedAt\": 200}");
    make_bundle(root, "mod_b", "aud107b0", 'b', sh_shadow, f_b1, 2, "{\"installedAt\": 100}");

    /* #1: public index iterators/reports hold g_readers so sh_modserve_index_retire cannot UAF them. */
    sh_modserve_scope_enable(1);
    for (i = 0; i < 4; ++i) CHECK(sh_modserve_index_build(root) == 2);
    blocked = 0;
    sh_modserve_each_served(audit107_retire_in_file_cb, &blocked);
    CHECK(blocked > 0);
    blocked = 0;
    sh_modserve_each_served_here(audit107_retire_in_file_cb, &blocked);
    CHECK(blocked > 0);
    blocked = 0;
    CHECK(sh_modserve_scope_report(audit107_retire_in_line_cb, &blocked) > 0 && blocked > 0);
    blocked = 0;
    CHECK(sh_modserve_requirements_report(audit107_retire_in_line_cb, &blocked) > 0 && blocked > 0);
    CHECK(sh_modserve_index_retire() >= 2);

    /* #8(a): composed shadow (scope_body != NULL) preserves opens across unchanged rescan. */
    list_ab[0] = hash_a; list_ab[1] = hash_b;
    (void)sh_modserve_scope_set(list_ab, 2, 1);
    CHECK(sh_modserve_open("generated/decls/entitydef/stock/shared_enemy.decl", &bytes, &len) == 1);
    if (bytes) { HeapFree(GetProcessHeap(), 0, bytes); bytes = NULL; }
    CHECK(sh_modserve_open_count("generated/decls/entitydef/stock/shared_enemy.decl") == 1);
    CHECK(sh_modserve_index_build(root) == 2);
    CHECK(sh_modserve_open_count("generated/decls/entitydef/stock/shared_enemy.decl") == 1);

    /* #4: static winner is mod_a, map declares only mod_b; editing mod_b's shadow must mark changed & refresh. */
    list_b[0] = hash_b;
    (void)sh_modserve_scope_set(list_b, 1, 1);
    memset(&seen, 0, sizeof seen);
    (void)sh_modserve_each_refresh(rf_visit, &seen); /* settle any prior scope marks */
    make_bundle(root, "mod_b", "aud107b0", 'b', sh_shadow, f_b2, 2, "{\"installedAt\": 100}");
    CHECK(sh_modserve_index_build(root) == 2);
    sh_modserve_last_diff(&d);
    CHECK(d.changed >= 1 && d.changed_decls >= 1 && d.pending >= 1);
    memset(&seen, 0, sizeof seen);
    CHECK(sh_modserve_each_refresh(rf_visit, &seen) >= 1 && strstr(seen.order, "stock/shared_enemy") != NULL);

    /* #4 deletion case: removing mod_b's shadow while undeclared mod_a remains must refresh back to stock (gone=1). */
    make_bundle(root, "mod_b", "aud107b0", 'b', NULL, f_b3, 1, "{\"installedAt\": 100}");
    CHECK(sh_modserve_index_build(root) == 2);
    sh_modserve_last_diff(&d);
    CHECK(d.changed >= 1 && d.pending >= 1);
    memset(&seen, 0, sizeof seen);
    CHECK(sh_modserve_each_refresh(rf_visit, &seen) >= 1 && strstr(seen.order, "stock/shared_enemy") != NULL);

    /* #7: adding a new gameplay decl to a registered mod sets sh_modserve_refresh_new_pending() > 0 until planned. */
    {
        CHECK(sh_modserve_plan_bundles(list_b, 1, &plan, NULL) >= 0);
        CHECK(sh_modserve_plan_run(&plan, &g_fake, "audit107") >= 1);
        sh_modserve_plan_free(&plan);
    }
    make_bundle(root, "mod_b", "aud107b0", 'b', NULL, f_b4, 2, "{\"installedAt\": 100}");
    CHECK(sh_modserve_index_build(root) == 2);
    CHECK(sh_modserve_refresh_new_pending() == 1);
    CHECK(sh_modserve_plan_refresh(&plan) == 1 && plan.count == 1);
    sh_modserve_plan_free(&plan);
    CHECK(sh_modserve_refresh_new_pending() == 0);

    (void)sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(0);
    sh_modserve_attrib_reset();
}

static void test_stock_restore_not_root_attributed(void)
{
    char top[MAX_PATH], root[MAX_PATH], *slash;
    char h_props[65], h_swf[65], h_spider[65], h_missing[65];
    char out[4][SH_MODSERVE_HASH_HEX + 1], cause[512];
    dep_seen seen;
    sh_modmanifest_row row;
    static const char *const restores[] = {
        "cooked/model/models/props/industrial/crate_a.bmodel",
        "generated/decls/material/lights/industrial_glow.decl",
        "generated/swf/hud/campaign_marquee.bswf",
        "generated/decls/material/decals/blood_splat_sp.decl",
        NULL
    };
    static const fx_file f_props[] = {
        { "cooked/model/models/props/industrial/crate_a.bmodel", NULL, 0,
          "model", "cooked/model/models/props/industrial/crate_a.bmodel", NULL, '1' },
        { "generated/decls/material/lights/industrial_glow.decl", NULL, 0,
          "material", "lights/industrial_glow", NULL, '2' },
        { "generated/decls/entitydef/mods/n8wq03lp/prop_crane.decl", "{}", -1,
          "entityDef", "mods/n8wq03lp/prop_crane",
          "[{\"type\":\"model\",\"name\":\"cooked/model/models/props/industrial/crate_a.bmodel\"}]", '3' }
    };
    static const fx_file f_swf[] = {
        { "generated/swf/hud/campaign_marquee.bswf", NULL, 0,
          "swf", "generated/swf/hud/campaign_marquee.bswf", NULL, '4' }
    };
    static const fx_file f_spider[] = {
        { "generated/decls/material/decals/blood_splat_sp.decl", NULL, 0,
          "material", "decals/blood_splat_sp", NULL, '5' }
    };
    const char *vanilla[] = {
        "models/props/industrial/crate_a.lwo",
        "cooked/model/models/props/industrial/crate_a.bmodel",
        "lights/industrial_glow",
        "generated/swf/hud/campaign_marquee.bswf",
        "decals/blood_splat_sp"
    };
    const char *custom[] = { "mods/n8wq03lp/prop_crane" };

    printf("-- stock-restore surface pointers: never direct root attribution, honest earlier-version cause\n");
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\stock_restore_attrib\\mods", top);
    remove_tree(root);
    mkdirs(root);

    hash64('a', h_props);
    hash64('b', h_swf);
    hash64('c', h_spider);
    hash64('f', h_missing);

    g_fx_restores = restores;
    g_bundle_name = "Industrial Props";
    make_bundle(root, "n8wq03lp", "n8wq03lp", 'a', NULL, f_props, _countof(f_props), NULL);
    g_bundle_name = "SP SWF";
    make_bundle(root, "k1c8k1hx", "k1c8k1hx", 'b', NULL, f_swf, _countof(f_swf), NULL);
    g_bundle_name = "Spider Mastermind";
    make_bundle(root, "lwh78lzd", "lwh78lzd", 'c', NULL, f_spider, _countof(f_spider), NULL);
    g_bundle_name = NULL;
    g_fx_restores = NULL;

    CHECK(sh_modserve_index_build(root) == 3);

    /* Directly placed stock/campaign names at DOOM's own paths never pull mods carrying is_restore pointers. */
    CHECK(modserve_bundles_for_names(vanilla, _countof(vanilla), out, 4) == 0);
    memset(&seen, 0, sizeof seen);
    CHECK(modserve_bundles_for_names_visit(vanilla, _countof(vanilla), dep_visit, &seen) == 0 && seen.bundles == 0);

    /* Placing an actual custom mod entity still attributes its owning mod cleanly. */
    CHECK(modserve_bundles_for_names(custom, 1, out, 4) == 1 && !strcmp(out[0], h_props));

    /* Pinned row whose mod is installed locally at another version says "an earlier version ... not on this computer". */
    memset(&row, 0, sizeof row);
    strcpy_s(row.salt, sizeof row.salt, "n8wq03lp");
    strcpy_s(row.build, sizeof row.build, h_missing);
    row.name = (char *)"Industrial Props";
    row.pinned = 1;
    CHECK(HO(cause, sh_modserve_row_served_for(&row, "map", HO_P(0))) == SH_MODSERVE_ROW_MISSING);
    CHECK(!strcmp(cause, "This map uses an earlier version of Industrial Props that is not on this computer."));

    /* Pinned row whose mod is NOT installed locally still says "which is not installed." */
    strcpy_s(row.salt, sizeof row.salt, "uninst00");
    row.name = (char *)"Missing Pack";
    CHECK(HO(cause, sh_modserve_row_served_for(&row, "map", HO_P(0))) == SH_MODSERVE_ROW_MISSING);
    CHECK(!strcmp(cause, "This map uses Missing Pack, which is not installed."));

    remove_tree(root);
    CHECK(sh_modserve_index_build(g_root) >= 6);
}

static int cm_container(void *c, const char *source, const char *sha256, char *out, size_t cap)
{
    (void)c; (void)sha256;
    if (!source || !out || !cap) return SH_MB_STOCK_ABSENT;
    if (strstr(source, "snap_only")) strcpy_s(out, cap, "snap_gameresources");
    else strcpy_s(out, cap, "gameresources");
    return SH_MB_STOCK_OK;
}

static int cm_stock_read(void *c, const char *source, const char *sha, unsigned char **bytes, size_t *len)
{
    static const char web_body[] =
        "{ props { modelInfos { \"zion/characters/monsters/cyberdemon/base/cyberdemon_head_gore_horn.md6\" \"\" } } }";
    const char *body = "{ }";
    (void)c; (void)sha;
    if (!source || !bytes || !len) return SH_MB_STOCK_ABSENT;
    if (!_stricmp(source, "generated/decls/animweb/zion/syncmelee/cyberdemon.decl")) body = web_body;
    *len = strlen(body);
    *bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, *len);
    if (!*bytes) return SH_MB_STOCK_UNAVAILABLE;
    memcpy(*bytes, body, *len);
    return SH_MB_STOCK_OK;
}

static int cm_model_found(void *ctx, const char *type, const char *name)
{
    web_model_state *state = (web_model_state *)ctx;
    CHECK(!strcmp(type, "md6Def") &&
          !strcmp(name, "zion/characters/monsters/cyberdemon/base/cyberdemon_head_gore_horn.md6"));
    return state->published && state->available;
}

static int cm_model_register(void *ctx, const char *type, const char *name, const char *path)
{
    if (!strcmp(type, "md6Def")) {
        CHECK(!strcmp(name, "zion/characters/monsters/cyberdemon/base/cyberdemon_head_gore_horn.md6") &&
              !strcmp(path, "md6def/zion/characters/monsters/cyberdemon/base/cyberdemon_head_gore_horn.md6.decl"));
        ((web_model_state *)ctx)->published++;
    }
    return fake_register(ctx, type, name, path);
}

static void test_campaign_map_entitydef_and_animweb_planned(void)
{
    static const char *const restores[] = {
        "generated/decls/entitydef/ai/demon/cyberdemon.decl",
        "generated/decls/entitydef/zion/syncmelee/cyberdemon.decl",
        "generated/decls/entitydef/ai/demon/cyberdemon/attachments/head_gore_horn.decl",
        "generated/decls/animweb/zion/syncmelee/cyberdemon.decl",
        "generated/decls/md6def/zion/characters/monsters/cyberdemon/base/cyberdemon_head_gore_horn.md6.decl",
        "generated/decls/renderparm/doublehelixcolor.decl",
        "generated/decls/renderprog/doublehelix.decl",
        "generated/decls/table/c4flickertable.decl",
        "generated/decls/material/models/monsters/cyberdemon/cyberdemon_body.decl",
        "generated/decls/entitydef/snap_only/imp.decl",
        "generated/decls/renderparm/snap_only_parm.decl",
        "generated/decls/entitydef/ai/unrelated_copy.decl",
        NULL
    };
    static const char *const closures[] = {
        "generated/decls/entitydef/ai/demon/cyberdemon.decl",
        "generated/decls/entitydef/zion/syncmelee/cyberdemon.decl",
        "generated/decls/entitydef/ai/demon/cyberdemon/attachments/head_gore_horn.decl",
        "generated/decls/animweb/zion/syncmelee/cyberdemon.decl",
        "generated/decls/md6def/zion/characters/monsters/cyberdemon/base/cyberdemon_head_gore_horn.md6.decl",
        "generated/decls/renderparm/doublehelixcolor.decl",
        "generated/decls/renderprog/doublehelix.decl",
        "generated/decls/table/c4flickertable.decl",
        "generated/decls/material/models/monsters/cyberdemon/cyberdemon_body.decl",
        NULL
    };
    static const fx_file f_cyber[] = {
        { "generated/decls/snapeditorentitydef/mods/cybboss0/cyberdemon_boss_enc.decl",
          "{ edit = { entityDef = \"mods/cybboss0/ai/demon/cyberdemon_boss\"; } }", -1,
          "snapEditorEntityDef", "mods/cybboss0/cyberdemon_boss_enc",
          "[{\"type\":\"entityDef\",\"name\":\"mods/cybboss0/ai/demon/cyberdemon_boss\"}]", '1' },
        { "generated/decls/entitydef/mods/cybboss0/ai/demon/cyberdemon_boss.decl",
          "{\n\tinherit = \"ai/demon/cyberdemon\";\n}\n", -1,
          "entityDef", "mods/cybboss0/ai/demon/cyberdemon_boss",
          "[{\"type\":\"entityDef\",\"name\":\"ai/demon/cyberdemon\"},"
          "{\"type\":\"entityDef\",\"name\":\"snap_only/imp\"}]", '2' },
        { "generated/decls/entitydef/ai/demon/cyberdemon.decl",
          "{ edit = { } }", -1, "entityDef", "ai/demon/cyberdemon",
          "[{\"type\":\"entityDef\",\"name\":\"zion/syncmelee/cyberdemon\"},"
          "{\"type\":\"material\",\"name\":\"models/monsters/cyberdemon/cyberdemon_body\"}]", '3' },
        { "generated/decls/entitydef/zion/syncmelee/cyberdemon.decl",
          "{ class = \"idSyncEntity\"; }", -1, "entityDef", "zion/syncmelee/cyberdemon",
          "[{\"type\":\"entityDef\",\"name\":\"ai/demon/cyberdemon/attachments/head_gore_horn\"},"
          "{\"type\":\"animWeb\",\"name\":\"zion/syncmelee/cyberdemon\"}]", '4' },
        { "generated/decls/entitydef/ai/demon/cyberdemon/attachments/head_gore_horn.decl",
          "{ class = \"idAnimatedEntity\"; }", -1, "entityDef",
          "ai/demon/cyberdemon/attachments/head_gore_horn", "[]", '5' },
        { "generated/decls/animweb/zion/syncmelee/cyberdemon.decl",
          "{ props { modelInfos { \"zion/characters/monsters/cyberdemon/base/cyberdemon_head_gore_horn.md6\" \"\" } } }",
          -1, "animWeb", "zion/syncmelee/cyberdemon",
          "[{\"type\":\"md6Def\",\"name\":\"zion/characters/monsters/cyberdemon/base/cyberdemon_head_gore_horn.md6\"}]", '6' },
        { "generated/decls/md6def/zion/characters/monsters/cyberdemon/base/cyberdemon_head_gore_horn.md6.decl",
          "{ }", -1, "md6Def",
          "zion/characters/monsters/cyberdemon/base/cyberdemon_head_gore_horn.md6", "[]", '7' },
        { "generated/decls/renderparm/doublehelixcolor.decl",
          "{ Vec4 }", -1, "renderParm", "doublehelixcolor", "[]", 'a' },
        { "generated/decls/renderprog/doublehelix.decl",
          "{ }", -1, "renderProg", "doublehelix", "[]", 'b' },
        { "generated/decls/table/c4flickertable.decl",
          "{ { 1, 0.4, 1 } }", -1, "table", "c4flickertable", "[]", 'f' },
        { "generated/decls/material/models/monsters/cyberdemon/cyberdemon_body.decl",
          "{ }", -1, "material", "models/monsters/cyberdemon/cyberdemon_body", "[]", '8' },
        { "generated/decls/entitydef/snap_only/imp.decl",
          "{ }", -1, "entityDef", "snap_only/imp", "[]", '9' },
        { "generated/decls/renderparm/snap_only_parm.decl",
          "{ Vec4 }", -1, "renderParm", "snap_only_parm", "[]", 'c' },
        { "generated/decls/entitydef/ai/unrelated_copy.decl",
          "{ class = \"idProp2\"; }", -1, "entityDef", "ai/unrelated_copy", "[]", 'e' }
    };
    char root[MAX_PATH], h[65];
    const char *hashes[1];
    sh_mb_stock_ops sops;
    sh_modserve_plan ed, map;
    web_model_state state = {0, 1};
    sh_modserve_engine_ops ops = {&state, fake_source, cm_model_register, fake_load, rf_stock, NULL, cm_model_found};

    printf("-- campaign map decls: entityDef/animWeb/md6Def/renderParm/renderProg/table planned on activation, material and snap_gameresources skipped\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s_campmap", g_root);
    mkdirs(root);
    hashes[0] = hash64('d', h);

    memset(&sops, 0, sizeof sops);
    sops.container = cm_container;
    sops.read = cm_stock_read;
    sh_mb_set_stock_ops(&sops);

    g_fx_restores = restores;
    g_fx_closures = closures;
    make_bundle(root, "cybboss0", "cybboss0", 'd', NULL, f_cyber, _countof(f_cyber), NULL);
    g_fx_restores = NULL;
    g_fx_closures = NULL;

    CHECK(sh_modserve_index_build(root) == 1);

    /* Editor plan registers the row, its custom entityDef, and its direct campaign parent only. */
    CHECK(sh_modserve_plan_editor(&ed) == 3);
    CHECK(step_index(&ed, "entityDef", "zion/syncmelee/cyberdemon") < 0);
    CHECK(step_index(&ed, "animWeb", "zion/syncmelee/cyberdemon") < 0);
    CHECK(step_index(&ed, "md6Def", "zion/characters/monsters/cyberdemon/base/cyberdemon_head_gore_horn.md6") < 0);
    sh_modserve_plan_free(&ed);

    /* Map plan includes campaign-only entityDefs, animWebs, md6Defs, renderParms, renderProgs and tables (a
     * material's register expression finds a table only when a source names it, below lifecycle state 2),
     * while excluding material surfaces and snap_gameresources decls. */
    CHECK(sh_modserve_plan_bundles(hashes, 1, &map, NULL) == 9);
    CHECK(step_index(&map, "table", "c4flickertable") >= 0);
    CHECK(step_index(&map, "renderParm", "doublehelixcolor") >= 0);
    CHECK(step_index(&map, "renderProg", "doublehelix") >= 0);
    CHECK(step_index(&map, "md6Def", "zion/characters/monsters/cyberdemon/base/cyberdemon_head_gore_horn.md6") >= 0);
    CHECK(step_index(&map, "animWeb", "zion/syncmelee/cyberdemon") >= 0);
    CHECK(step_index(&map, "entityDef", "ai/demon/cyberdemon/attachments/head_gore_horn") >= 0);
    CHECK(step_index(&map, "entityDef", "zion/syncmelee/cyberdemon") >= 0);
    CHECK(step_index(&map, "material", "models/monsters/cyberdemon/cyberdemon_body") < 0);
    CHECK(step_index(&map, "entityDef", "snap_only/imp") < 0);
    CHECK(step_index(&map, "renderParm", "snap_only_parm") < 0);
    CHECK(step_index(&map, "entityDef", "ai/unrelated_copy") < 0);
    CHECK(step_index(&map, "renderParm", "doublehelixcolor") < step_index(&map, "renderProg", "doublehelix"));
    CHECK(step_index(&map, "md6Def", "zion/characters/monsters/cyberdemon/base/cyberdemon_head_gore_horn.md6") <
          step_index(&map, "animWeb", "zion/syncmelee/cyberdemon"));
    CHECK(step_index(&map, "animWeb", "zion/syncmelee/cyberdemon") <
          step_index(&map, "entityDef", "zion/syncmelee/cyberdemon"));

    /* Running the map plan registers the campaign md6Def surface before parsing the animWeb. */
    g_calls[0] = 0;
    CHECK(sh_modserve_plan_run(&map, &ops, "map") == 9 && state.published == 1);
    CHECK(strstr(g_calls, "R:md6Def:zion/characters/monsters/cyberdemon/base/cyberdemon_head_gore_horn.md6;") <
          strstr(g_calls, "R:animWeb:zion/syncmelee/cyberdemon;"));
    sh_modserve_plan_free(&map);

    sh_mb_set_stock_ops(NULL);
    remove_tree(root);
    CHECK(sh_modserve_index_build(g_root) >= 6);
}

/* What an entity's definition needs registered before it parses, for decl types outside the five the map plan
 * registers: the engine finds a parent with a lookup that only sees registered sources below lifecycle state 2,
 * so a campaign-only parent is planned ahead of its child whatever its type; a campaign decl a typed field
 * merely names is loaded by the engine's own creating lookup and needs no step. */
static void test_campaign_parent_of_any_type_planned(void)
{
    static const char *const stock[] = {
        "generated/decls/damage/campaign/base.decl",
        "generated/decls/damage/campaign/named.decl",
        "generated/decls/material/campaign/skin.decl",
        NULL
    };
    static const fx_file f_pack[] = {
        { "generated/decls/snapeditorentitydef/mods/prtpack0/row.decl",
          "{ edit = { entityDef = \"mods/prtpack0/thing\"; } }", -1,
          "snapEditorEntityDef", "mods/prtpack0/row",
          "[{\"type\":\"entityDef\",\"name\":\"mods/prtpack0/thing\"}]", '1' },
        { "generated/decls/entitydef/mods/prtpack0/thing.decl",
          "{ class = \"idProp2\"; }", -1, "entityDef", "mods/prtpack0/thing",
          "[{\"type\":\"damage\",\"name\":\"mods/prtpack0/hit\"}]", '2' },
        { "generated/decls/damage/mods/prtpack0/hit.decl",
          "{\n\tinherit = \"campaign/base\";\n}\n", -1, "damage", "mods/prtpack0/hit",
          "[{\"type\":\"damage\",\"name\":\"campaign/base\"},{\"type\":\"damage\",\"name\":\"campaign/named\"},"
          "{\"type\":\"material\",\"name\":\"campaign/skin\"}]", '3' },
        { "generated/decls/damage/campaign/base.decl", "{ }", -1, "damage", "campaign/base", "[]", '4' },
        { "generated/decls/damage/campaign/named.decl", "{ }", -1, "damage", "campaign/named", "[]", '5' },
        { "generated/decls/material/campaign/skin.decl", "{ }", -1, "material", "campaign/skin", "[]", '6' }
    };
    char root[MAX_PATH], h[65];
    const char *hashes[1];
    sh_mb_stock_ops sops;
    sh_modserve_plan map;

    printf("-- campaign parents: a campaign-only parent of any decl type is planned before its child\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s_campparent", g_root);
    mkdirs(root);
    hashes[0] = hash64('f', h);

    memset(&sops, 0, sizeof sops);
    sops.container = cm_container;
    sops.read = cm_stock_read;
    sh_mb_set_stock_ops(&sops);

    g_fx_restores = stock;
    g_fx_closures = stock;
    make_bundle(root, "prtpack0", "prtpack0", 'f', NULL, f_pack, _countof(f_pack), NULL);
    g_fx_restores = NULL;
    g_fx_closures = NULL;

    CHECK(sh_modserve_index_build(root) == 1);
    CHECK(sh_modserve_plan_bundles(hashes, 1, &map, NULL) > 0);
    CHECK(step_index(&map, "damage", "mods/prtpack0/hit") >= 0);
    CHECK(step_index(&map, "damage", "campaign/base") >= 0);
    CHECK(step_index(&map, "damage", "campaign/base") < step_index(&map, "damage", "mods/prtpack0/hit"));
    CHECK(step_index(&map, "damage", "campaign/named") < 0);
    CHECK(step_index(&map, "material", "campaign/skin") < 0);
    sh_modserve_plan_free(&map);

    sh_mb_set_stock_ops(NULL);
    remove_tree(root);
    CHECK(sh_modserve_index_build(g_root) >= 6);
}

static int collect_preview_raw(void *ctx, const char *type, const char *name, const char *request, const char *bundle_id)
{
    char *buf = (char *)ctx;
    size_t len = strlen(buf);
    (void)name;
    (void)bundle_id;
    _snprintf_s(buf + len, 1024 - len, _TRUNCATE, "%s:%s;", type, request);
    return 0;
}

static void test_editor_blacklist_preview_permissions(void)
{
    static const char *restores[] = {
        "generated/decls/md6def/zion/characters/monsters/talisman_guard/base/talisman_guard.md6.decl",
        "generated/decls/material/models/monsters/spidermastermind/spidermastermind_body.decl",
        "generated/basemodel/md6/characters/monsters/spider_mastermind/base/assets/mesh/spider_mastermind.bmd6model",
        "generated/image/models/monsters/spidermastermind/brain_damage.bimage",
        NULL
    };
    static const fx_file f_preview[] = {
        { "generated/decls/snapeditorentitydef/mods/prvmod00/smm_enc.decl",
          "{ entityDef = \"mods/prvmod00/smm\"; }", -1,
          "snapEditorEntityDef", "mods/prvmod00/smm_enc", "[]", '1' },
        { "generated/decls/entitydef/mods/prvmod00/smm.decl",
          "{ class = \"idAI2\"; }", -1,
          "entityDef", "mods/prvmod00/smm", "[]", '2' },
        { "generated/decls/md6def/zion/characters/monsters/talisman_guard/base/talisman_guard.md6.decl",
          "{ }", -1,
          "md6Def", "zion/characters/monsters/talisman_guard/base/talisman_guard.md6", "[]", '3' },
        { "generated/decls/material/models/monsters/spidermastermind/spidermastermind_body.decl",
          "{ }", -1,
          "material", "models/monsters/spidermastermind/spidermastermind_body", "[]", '4' },
        { "generated/basemodel/md6/characters/monsters/spider_mastermind/base/assets/mesh/spider_mastermind.bmd6model",
          "MMBM", 4,
          "baseModel", "md6/characters/monsters/spider_mastermind/base/assets/mesh/spider_mastermind.md6mesh", "[]", '5' },
        { "generated/image/models/monsters/spidermastermind/brain_damage.bimage",
          "BIMG", 4,
          "image", "models/monsters/spidermastermind/brain_damage", "[]", '6' }
    };
    char root[MAX_PATH], seen[1024] = "";

    printf("-- editor blacklist preview permissions and boot preview surface reload\n");
    int was_on = sh_modserve_scope_enabled(), was_mode = sh_modserve_scope_mode_get();
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s_blpreview", g_root);
    mkdirs(root);

    g_fx_restores = restores;
    g_bundle_extra = "\"requirements\":{\"cvars\":{\"g_useImageBlackList\":\"0\",\"g_useResourceBlackList\":\"0\"}},";
    make_bundle(root, "prvmod00", "prvmod00", 'b', NULL, f_preview, _countof(f_preview), NULL);
    g_bundle_extra = NULL;
    g_fx_restores = NULL;

    CHECK(sh_modserve_index_build(root) == 1);
    /* Before any map declares prvmod00, its cvar gates remain off, yet editor preview permits its supplied surfaces. */
    CHECK(sh_modserve_editor_permits_resource("zion/characters/monsters/talisman_guard/base/talisman_guard.md6") == 1);
    CHECK(sh_modserve_editor_permits_resource("md6Def/zion/characters/monsters/talisman_guard/base/talisman_guard.md6") == 1);
    CHECK(sh_modserve_editor_permits_resource("models/monsters/spidermastermind/spidermastermind_body") == 1);
    CHECK(sh_modserve_editor_permits_resource("models/monsters/oliviasguard/unowned") == 0);
    CHECK(sh_modserve_editor_permits_image("models/monsters/spidermastermind/brain_damage") == 1);
    CHECK(sh_modserve_editor_permits_image("models/monsters/spidermastermind/brain_damage.bimage") == 1);
    CHECK(sh_modserve_editor_permits_image("models/monsters/spidermastermind/brain_damage$smoothness=models/other") == 1);
    CHECK(sh_modserve_editor_permits_image("models/monsters/cyberdemon/unowned") == 0);

    CHECK(sh_modserve_each_ungated_raw_preview(collect_preview_raw, seen, 0) == 0);
    seen[0] = 0;
    CHECK(sh_modserve_each_ungated_raw_preview(collect_preview_raw, seen, 1) == 2);
    CHECK(strstr(seen, "baseModel:generated/basemodel/md6/characters/monsters/spider_mastermind/base/assets/mesh/spider_mastermind.bmd6model;") != NULL);
    CHECK(strstr(seen, "image:generated/image/models/monsters/spidermastermind/brain_damage.bimage;") != NULL);

    sh_modserve_scope_enable(1);
    (void)sh_modserve_scope_set(NULL, 0, 1);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
    CHECK(!sh_modserve_lookup(f_preview[4].path, NULL));
    CHECK(sh_modserve_each_ungated_raw_preview(collect_preview_raw, seen, 1) == 0);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    CHECK(sh_modserve_each_ungated_raw_preview(collect_preview_raw, seen, 1) == 2);
    (void)sh_modserve_scope_set(NULL, 0, 0);
    (void)sh_modserve_scope_mode(was_mode);
    sh_modserve_scope_enable(was_on);

    remove_tree(root);
    CHECK(sh_modserve_index_build(g_root) >= 6);
}

static int render_joins;
static sh_render_system *last_renderer;
static void test_render_join(sh_render_system *renderer, unsigned char a, unsigned char b, unsigned char c)
{
    CHECK(a == 0 && b == 0 && c == 0);
    render_joins++;
    last_renderer = renderer;
}

static void test_render_reload_batch(void)
{
    sh_render_sync_fn table[17] = { 0 };
    sh_render_system renderer = { table }, *slot = NULL;
    int pass = 0;
    table[16] = test_render_join;
    CHECK(!sh_render_reload_ready(&pass, 1, &slot));
    CHECK(!render_joins && pass < 0);
    slot = &renderer;
    pass = 0;
    CHECK(!sh_render_reload_ready(&pass, -1, &slot));
    CHECK(!sh_render_reload_ready(&pass, 0, &slot));
    CHECK(!render_joins && pass == 0);
    CHECK(sh_render_reload_ready(&pass, 1, &slot));
    CHECK(sh_render_reload_ready(&pass, 1, &slot));
    CHECK(render_joins == 1 && last_renderer == &renderer);
    pass = 0;
    CHECK(sh_render_reload_ready(&pass, 1, &slot) && render_joins == 2);
}

static const char *pin_source;
static char pin_sha[65];
static int pin_scans;

static char *resolve_pin(const char *sha, uint64_t size)
{
    CHECK(!strcmp(sha, pin_sha) && size == 2);
    return pin_source ? _strdup(pin_source) : NULL;
}

static void rescan_pin(void) { pin_scans++; }

static void test_pinned_source(void)
{
    static const fx_file view[] = {
        {"generated/decls/entitydef/mods/view0000/box.decl", "{}", -1,
         "entityDef", "mods/view0000/box", NULL, '2'}
    };
    char root[MAX_PATH], top[MAX_PATH], content[MAX_PATH], hash[65], local[MAX_PATH], blob[HO_TEXT];
    const char *pins[] = {hash}, *req = view[0].path;
    unsigned char *buf;
    size_t len;
    sh_modserve_hit hit;
    strcpy_s(top, sizeof top, g_root);
    *strrchr(top, '\\') = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\pinview\\mods", top);
    _snprintf_s(local, sizeof local, _TRUNCATE, "%s\\pinview\\external.decl", top);
    _snprintf_s(content, sizeof content, _TRUNCATE, "%s\\content\\served", mt_cache_dir(root));
    mkdirs(root);
    hash64('c', hash);
    sh_mb_sha256_hex("{}", 2, pin_sha);
    g_fx_sha = pin_sha;
    make_bundle(content, hash, "view0000", 'c', NULL, view, 1, NULL);
    g_fx_sha = NULL;
    strcpy_s(blob, sizeof blob, mt_composed(root, hash, "entities\\box.decl"));
    sh_modserve_scope_enable(1);
    sh_modserve_test_cache(0);
    sh_modserve_set_blob_source(resolve_pin, rescan_pin);
    pin_source = NULL; /* A miss uses the normal cache path. */
    CHECK(sh_modserve_index_build(root) == 1 && pin_scans);
    (void)sh_modserve_scope_set(pins, 1, 1);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
    CHECK(sh_modserve_lookup(req, &hit) && !_stricmp(hit.disk_path, blob));
    CHECK(DeleteFileA(blob));
    write_file(local, "{}", 2);
    pin_source = local; /* A sweep removed the link after the index was built. */
    CHECK(sh_modserve_open(req, &buf, &len) == 1 && len == 2 && !memcmp(buf, "{}", 2));
    if (buf) HeapFree(GetProcessHeap(), 0, buf);
    CHECK(sh_modserve_index_build(root) == 1);
    CHECK(sh_modserve_lookup(req, &hit) && !_stricmp(hit.disk_path, local));
    write_file(local, "[]", 2);
    CHECK(sh_modserve_open(req, &buf, &len) == -1 && !buf && !len);
    CHECK(DeleteFileA(local));
    CHECK(sh_modserve_open(req, &buf, &len) == -1 && !buf && !len);
    write_file(blob, "{}", 2);
    pin_source = blob; /* The repair arrived without another index build. */
    CHECK(sh_modserve_open(req, &buf, &len) == 1 && len == 2 && !memcmp(buf, "{}", 2));
    if (buf) HeapFree(GetProcessHeap(), 0, buf);
    pin_source = NULL;
    sh_modserve_set_blob_source(NULL, NULL);
    sh_modserve_test_cache(1);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    (void)sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(0);
}

static void test_play_cache_toybox(void)
{
    static const fx_file view[] = {
        {"generated/decls/snapeditorentitydef/mods/view0000/tile.decl", "{}", -1,
         "snapEditorEntityDef", "mods/view0000/tile", NULL, '1'},
        {"generated/decls/entitydef/mods/view0000/box.decl", "{}", -1,
         "entityDef", "mods/view0000/box", NULL, '2'}
    };
    static const fx_file local[] = {
        {"generated/decls/snapeditorentitydef/mods/root0000/tile.decl", "{}", -1,
         "snapEditorEntityDef", "mods/root0000/tile", NULL, '3'}
    };
    char root[MAX_PATH], top[MAX_PATH], content[MAX_PATH], hash[65], found[1][65];
    const char *rows[] = { hash }, *placed[] = { view[1].pname };
    sh_modserve_plan plan;
    strcpy_s(top, sizeof top, g_root);
    *strrchr(top, '\\') = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\palview\\mods", top);
    _snprintf_s(content, sizeof content, _TRUNCATE, "%s\\content\\served", mt_cache_dir(root));
    mkdirs(root);
    hash64('c', hash);
    make_bundle(content, hash, "view0000", 'c', NULL, view, 2, NULL);
    make_bundle(root, "Local", "root0000", 'a', NULL, local, 1, NULL);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 2);
    (void)sh_modserve_scope_set(rows, 1, 1);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
    CHECK(sh_modserve_plan_palette(&plan) == 1);
    sh_modserve_plan_free(&plan);
    sh_modserve_palette_rebuilt();
    CHECK(sh_modserve_palette_admit(view[0].pname, 0));
    CHECK(!sh_modserve_palette_admit(view[0].pname, 1));
    CHECK(modserve_bundles_for_names(placed, 1, found, 1) == 1);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    CHECK(sh_modserve_plan_editor(&plan) == 1 && step_index(&plan, "snapEditorEntityDef", local[0].pname) >= 0);
    sh_modserve_plan_free(&plan);
    (void)sh_modserve_scope_set(NULL, 0, 0);
    CHECK(sh_modserve_plan_palette(&plan) == 1 && step_index(&plan, "snapEditorEntityDef", view[0].pname) < 0);
    sh_modserve_plan_free(&plan);
    CHECK(sh_modserve_retired_rows());
    sh_modserve_palette_rebuilt();
    CHECK(!sh_modserve_retired_rows());
    CHECK(!modserve_bundles_for_names(placed, 1, found, 1));
    CHECK(!sh_modserve_palette_admit(view[0].pname, 0));
    CHECK(!sh_modserve_palette_admit(view[0].pname, 1));
    CHECK(!sh_modserve_palette_admit("mods/retired0/tile", 1));
    CHECK(sh_modserve_palette_admit(local[0].pname, 1));
    CHECK(sh_modserve_palette_admit("stock/box", 1));
    sh_modserve_scope_enable(0);
    CHECK(!sh_modserve_palette_admit(view[0].pname, 1));
}

static int live_ws_refresh_visit(void *context, const sh_modserve_refresh_item *it)
{
    scope_seen *s = (scope_seen *)context;
    size_t at = strlen(s->order);
    _snprintf_s(s->order + at, sizeof s->order - at, _TRUNCATE, "%s:%s:gone=%d:gates=%d;",
                it->bundle_id, it->name, it->gone, it->gates_live);
    if (!it->gates_live) return 0;
    if (!it->gone && it->request) {
        char buf[128];
        CHECK(open_text(it->request, buf, sizeof buf) == 1);
    }
    return 1;
}

static int live_ws_unopened_settle(void *context, const char *type, const char *name, const char *request,
                                   const char *bundle_id)
{
    unopened_seen *u = (unopened_seen *)context;
    size_t at = strlen(u->order);
    (void)request;
    _snprintf_s(u->order + at, sizeof u->order - at, _TRUNCATE, "%s:%s:%s;", type, name, bundle_id);
    return 1;
}

/* Reproduces subscribing to a Workshop mod with blacklist cvar requirements after a 0-unit stand-in of the same salt
 * had already served its entityDef earlier in the session: in Editor mode, the subscribed mod's Toybox closure
 * refreshes immediately without waiting for map declaration (preventing SnapPaletteBuild from pairing real
 * allowsDecals=true rows with stale stand-in _empty models), preserves opened_ungated so placement later re-parses
 * under live gates, keeps gameplay-only undeclared mods gated, and refreshes req_lost_to losers without stalling. */
static void test_live_workshop_toybox_refresh(void)
{
    static const char SHASH[] = "348b1e57ffb28a91348b1e57ffb28a91348b1e57ffb28a91348b1e57ffb28a91";
    static const fx_file standin_comp[] = {
        { "generated/decls/entitydef/mods/k8csmprp/giant_cosmic_cacodemon.decl",
          SH_MODSERVE_STANDIN_CLASS("idEntity"), -1, "entityDef", "mods/k8csmprp/giant_cosmic_cacodemon", NULL, '1' },
        { "generated/decls/snapeditorentitydef/mods/k8csmprp/" SH_MODSERVE_STANDIN_DIR "/giant_cosmic_cacodemon.decl",
          "{ inherit = \"unknown/unknown\"; edit = { entityDef = \"mods/k8csmprp/giant_cosmic_cacodemon\"; allowsDecals = false; } }",
          -1, "snapEditorEntityDef", "mods/k8csmprp/" SH_MODSERVE_STANDIN_DIR "/giant_cosmic_cacodemon",
          "[{\"type\":\"entityDef\",\"name\":\"mods/k8csmprp/giant_cosmic_cacodemon\"}]", '2' },
    };
    static const fx_file ws_real[] = {
        { "generated/decls/entitydef/mods/k8csmprp/giant_cosmic_cacodemon.decl",
          "entityDef real_caco { model = \"models/props/flesh/flesh_gore_nest_a.lwo\"; }", -1,
          "entityDef", "mods/k8csmprp/giant_cosmic_cacodemon", NULL, '3' },
        { "generated/decls/snapeditorentitydef/mods/k8csmprp/giant_cosmic_cacodemon.decl",
          "{ inherit = \"prop/static/base\"; edit = { entityDef = \"mods/k8csmprp/giant_cosmic_cacodemon\"; } }", -1,
          "snapEditorEntityDef", "mods/k8csmprp/giant_cosmic_cacodemon",
          "[{\"type\":\"entityDef\",\"name\":\"mods/k8csmprp/giant_cosmic_cacodemon\"}]", '4' },
    };
    static const fx_file game_v1[] = {
        { "generated/decls/entitydef/mods/gonly000/helper.decl", "entityDef h1 {}", -1,
          "entityDef", "mods/gonly000/helper", NULL, '5' },
    };
    static const fx_file game_v2[] = {
        { "generated/decls/entitydef/mods/gonly000/helper.decl", "entityDef h2 {}", -1,
          "entityDef", "mods/gonly000/helper", NULL, '6' },
    };
    static const fx_file win_mod[] = {
        { "generated/decls/entitydef/mods/cwin0000/a.decl", "entityDef a {}", -1,
          "entityDef", "mods/cwin0000/a", NULL, '7' },
    };
    char top[MAX_PATH], root[MAX_PATH], content[MAX_PATH], standin_dir[MAX_PATH], text[128];
    char h_ws[65], h_game1[65], h_game2[65], h_win[65];
    const char *rows_init[2];
    const char *rows_declared[2];
    scope_seen seen;
    unopened_seen u;
    sh_modserve_gates gates;
    int was_on = sh_modserve_scope_enabled(), was_mode = sh_modserve_scope_mode_get();

    printf("-- live Workshop subscribe refreshes undeclared Toybox entityDefs before SnapPaletteBuild\n");
    strcpy_s(top, sizeof top, g_root);
    *strrchr(top, '\\') = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\livews\\mods", top);
    _snprintf_s(content, sizeof content, _TRUNCATE, "%s\\content\\served", mt_cache_dir(root));
    _snprintf_s(standin_dir, sizeof standin_dir, _TRUNCATE, "%s\\%s", content, SHASH);
    mkdirs(root);
    mkdirs(content);

    g_bundle_extra = NULL;
    make_bundle(content, SHASH, "k8csmprp", 'a', NULL, standin_comp, 2, NULL);
    g_bundle_extra = "\"requirements\": {\"cvars\": {\"r_fancy\": true}},\n  ";
    make_bundle(root, "gonly000", "gonly000", 'b', NULL, game_v1, 1, NULL);
    hash64('b', h_game1);
    g_bundle_extra = "\"requirements\": {\"cvars\": {\"r_fancy\": false}},\n  ";
    make_bundle(root, "cwin0000", "cwin0000", 'e', NULL, win_mod, 1, NULL);
    hash64('e', h_win);
    g_bundle_extra = NULL;

    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 3);
    memset(&seen, 0, sizeof seen);
    (void)sh_modserve_each_refresh(scope_refresh, &seen);

    /* 1. Earlier map parsed the 0-unit stand-in entityDef and gonly000's helper, then switched to an empty map. */
    rows_init[0] = SHASH;
    rows_init[1] = h_game1;
    (void)sh_modserve_scope_set(rows_init, 2, 1);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    CHECK(open_text(standin_comp[0].path, text, sizeof text) == 1 && strstr(text, "snapmaps/unknown") != NULL);
    CHECK(open_text(game_v1[0].path, text, sizeof text) == 1);
    (void)sh_modserve_scope_set(NULL, 0, 1);
    memset(&seen, 0, sizeof seen);
    (void)sh_modserve_each_refresh(scope_refresh, &seen);

    /* 2. Subscribe to k8csmprp live (with blacklist requirements) while undeclared (req_off == 1); drop stand-in. */
    remove_tree(standin_dir);
    g_bundle_extra = "\"requirements\": {\"cvars\": {\"r_fancy\": true}},\n  ";
    make_bundle(root, "k8csmprp", "k8csmprp", 'c', NULL, ws_real, 2, NULL);
    hash64('c', h_ws);
    make_bundle(root, "gonly000", "gonly000", 'd', NULL, game_v2, 1, NULL);
    hash64('d', h_game2);
    g_bundle_extra = NULL;

    CHECK(sh_modserve_index_rescan() == 3);
    /* Editor closure of k8csmprp is immediately pending and gates_live=1 even though undeclared (req_off=1). */
    CHECK(sh_modserve_refresh_editor_pending() == 1);
    memset(&seen, 0, sizeof seen);
    CHECK(sh_modserve_each_refresh_part(live_ws_refresh_visit, &seen, SH_MODSERVE_PART_EDITOR) == 1);
    CHECK(strstr(seen.order, "k8csmprp:mods/k8csmprp/giant_cosmic_cacodemon:gone=0:gates=1;") != NULL);
    CHECK(sh_modserve_refresh_editor_pending() == 0);

    /* Non-editor-closure undeclared mod gonly000 still waits for its requirement gates (gates=0). */
    memset(&seen, 0, sizeof seen);
    CHECK(sh_modserve_each_refresh_part(live_ws_refresh_visit, &seen, SH_MODSERVE_PART_REST) >= 1);
    CHECK(strstr(seen.order, "gonly000:mods/gonly000/helper:gone=0:gates=0;") != NULL);

    /* While k8csmprp is still undeclared (req_live=0), unopened_shadow does not spin on the preview-refreshed decl. */
    memset(&u, 0, sizeof u);
    (void)sh_modserve_each_unopened_shadow(live_ws_unopened_settle, &u);
    CHECK(strstr(u.order, "giant_cosmic_cacodemon") == NULL);

    /* 3. Once placed in a map so k8csmprp is declared and req_live=1, unopened_shadow offers it once under live gates. */
    rows_declared[0] = h_ws;
    CHECK(sh_modserve_scope_set(rows_declared, 1, 1) >= 1);
    CHECK(sh_modserve_requirements_apply(&g_gates, "editor", &gates) == 1);
    memset(&u, 0, sizeof u);
    (void)sh_modserve_each_unopened_shadow(live_ws_unopened_settle, &u);
    CHECK(strstr(u.order, "entityDef:mods/k8csmprp/giant_cosmic_cacodemon:k8csmprp;") != NULL);
    memset(&u, 0, sizeof u);
    (void)sh_modserve_each_unopened_shadow(live_ws_unopened_settle, &u);
    CHECK(strstr(u.order, "giant_cosmic_cacodemon") == NULL);

    /* 4. When cwin0000 (r_fancy=0) is declared ahead of gonly000 (r_fancy=1, req_lost_to!=0), gonly000's pending
     *    refresh runs with gates=1 instead of waiting forever on a lost cvar conflict. */
    rows_declared[0] = h_win;
    rows_declared[1] = h_game2;
    CHECK(sh_modserve_scope_set(rows_declared, 2, 1) >= 1);
    CHECK(sh_modserve_requirements_apply(&g_gates, "map", &gates) >= 0);
    memset(&seen, 0, sizeof seen);
    CHECK(sh_modserve_each_refresh_part(live_ws_refresh_visit, &seen, SH_MODSERVE_PART_REST) == 1);
    CHECK(strstr(seen.order, "gonly000:mods/gonly000/helper:gone=0:gates=1;") != NULL);

    (void)sh_modserve_scope_mode(was_mode);
    (void)sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(was_on);
    CHECK(sh_modserve_index_build(g_root) >= 6);
}

static void test_placement_module(void)
{
    static const fx_file files[] = {
        { "maps/modules/mods/khmod000/room.decl", "{}", -1, "snapModule", "maps/modules/mods/khmod000/room.decl",
          "[{\"type\":\"env\",\"name\":\"mods/khmod000/room_env\"}]", '1' },
        { "generated/decls/env/mods/khmod000/room_env.decl", "{}", -1, "env", "mods/khmod000/room_env", NULL, '2' },
        { "generated/decls/env/mods/khmod000/other_env.decl", "{}", -1, "env", "mods/khmod000/other_env", NULL, '3' },
        { "generated/decls/snapmoduleinfo/mods/khmod000/room.decl", "{}", -1, "snapModuleInfo", "mods/khmod000/room",
          "[{\"type\":\"env\",\"name\":\"mods/khmod000/sky\"}]", '4' },
        { "generated/decls/env/mods/khmod000/sky.decl", "{}", -1, "env", "mods/khmod000/sky", NULL, '5' },
    };
    char top[MAX_PATH], root[MAX_PATH], hash[65], *slash;
    const char *list[] = { hash }, *names[] = { "maps/modules/mods/khmod000/room.decl" };
    int mode = sh_modserve_scope_mode_get(), on = sh_modserve_scope_enabled();
    sh_modserve_plan plan;
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\placingmods\\mods", top);
    mkdirs(root);
    g_bundle_extra = "\"requirements\":{\"cvars\":{\"g_useResourceBlackList\":\"0\"}},";
    make_bundle(root, "khmod000", "khmod000", 'd', NULL, files, 5, NULL);
    g_bundle_extra = NULL;
    hash64('d', hash);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 1);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    (void)sh_modserve_scope_set(list, 1, 1);
    CHECK(sh_modserve_placement_begin(names, 1));
    CHECK(sh_modserve_placement_active());
    CHECK(sh_modserve_plan_bundles(list, 1, &plan, NULL) >= 0);
    CHECK(sh_modserve_placement_prune(&plan) == 1);
    CHECK(sh_modserve_placement_tracks("generated/decls/env/mods/khmod000/sky.decl"));
    CHECK(!sh_modserve_placement_tracks("generated/decls/env/mods/khmod000/other_env.decl"));
    int room = 0, sky = 0;
    for (int i = 0; i < plan.count; ++i) {
        room |= !strcmp(plan.steps[i].name, "mods/khmod000/room_env");
        sky |= !strcmp(plan.steps[i].name, "mods/khmod000/sky");
    }
    CHECK(room && sky);
    sh_modserve_plan_free(&plan);
    sh_modserve_placement_end();
    CHECK(sh_modserve_placement_tracks("generated/decls/env/mods/khmod000/other_env.decl"));
    sh_modserve_map_preview_roots(names, 1);
    CHECK(sh_modserve_plan_bundles(list, 1, &plan, NULL) == 4);
    CHECK(sh_modserve_map_prune(&plan) == 1 && plan.count == 3);
    CHECK(step_index(&plan, "env", "mods/khmod000/other_env") == -1);
    sh_modserve_plan_free(&plan);
    const char *missing[] = { "mods/khmod000/unresolved" };
    sh_modserve_map_preview_roots(missing, 1);
    CHECK(sh_modserve_plan_bundles(list, 1, &plan, NULL) == 4 && !sh_modserve_map_prune(&plan));
    sh_modserve_plan_free(&plan);
    sh_modserve_map_preview_roots(names, 1);
    (void)sh_modserve_scope_set(list, 1, 1);
    CHECK(sh_modserve_plan_bundles(list, 1, &plan, NULL) == 4);
    CHECK(sh_modserve_map_prune(&plan) == 0);
    sh_modserve_plan_free(&plan);
    (void)sh_modserve_scope_mode(mode);
    (void)sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(on);
    CHECK(sh_modserve_index_build(g_root) >= 6);
}

static void test_placement_registries(void)
{
    static const char conductor[] = CONDUCTOR_HEAD "\t\t\tnum = 3;\r\n" CONDUCTOR_STOCK_ITEMS
        ITEM(2, "524288", "mods/placer00/summon") CONDUCTOR_TAIL;
    static const fx_file files[] = {
        { "generated/decls/entitydef/mods/placer00/a.decl", "entityDef a {}", -1,
          "entityDef", "mods/placer00/a", "[{\"type\":\"weapon\",\"name\":\"mods/placer00/gun\"}]", '1' },
        { "generated/decls/snapeditorentitydef/mods/placer00/tile.decl", "{ edit = { entityDef = \"mods/placer00/a\"; } }", -1,
          "snapEditorEntityDef", "mods/placer00/tile", "[{\"type\":\"entityDef\",\"name\":\"mods/placer00/a\"}]", '2' },
        { "generated/decls/weapon/mods/placer00/gun.decl", "{}", -1, "weapon", "mods/placer00/gun", NULL, '3' },
        { "generated/decls/weapon/mods/placer00/other.decl", "{}", -1, "weapon", "mods/placer00/other", NULL, '4' },
        { CONDUCTOR, conductor, -1, "entityDef", "ai/conductor/coop/snapmap_default",
          "[{\"type\":\"entityDef\",\"name\":\"mods/placer00/shared\"},"
          "{\"type\":\"entityDef\",\"name\":\"mods/placer00/summon\"},"
          "{\"type\":\"entityDef\",\"name\":\"mods/placer00/actor\"}]", '5' },
        { "generated/decls/entitydef/mods/placer00/shared.decl", "entityDef shared {}", -1,
          "entityDef", "mods/placer00/shared", NULL, '6' },
        { "generated/decls/entitydef/mods/placer00/actor.decl", "entityDef actor {}", -1,
          "entityDef", "mods/placer00/actor", "[{\"type\":\"entityDef\",\"name\":\"mods/placer00/summon\"}]", '7' },
        { "generated/decls/snapeditorentitydef/mods/placer00/demon.decl", "{}", -1,
          "snapEditorEntityDef", "mods/placer00/demon", "[{\"type\":\"entityDef\",\"name\":\"mods/placer00/actor\"}]", '8' },
        { "generated/decls/md6def/mods/placer00/hands.md6.decl", "{}", -1, "md6Def", "mods/placer00/hands.md6", NULL, '9' },
        { "generated/decls/entitydef/mods/placer00/suit.decl", "{}", -1, "entityDef", "mods/placer00/suit", NULL, 'a' },
        { "generated/decls/material/mods/placer00/reticle.decl", "{}", -1, "material", "mods/placer00/reticle", NULL, 'b' },
        { "generated/decls/entitydef/mods/placer00/summon.decl", "{}", -1, "entityDef", "mods/placer00/summon", NULL, 'c' },
    };
    char top[MAX_PATH], root[MAX_PATH], hash[65], *slash, cause[200], edits[4096];
    const char *list[] = { hash }, *names[] = { "mods/placer00/tile", "mods/placer00/a", "mods/placer00/other",
                                                "mods/placer00/demon" };
    int mode = sh_modserve_scope_mode_get(), on = sh_modserve_scope_enabled();
    sh_modserve_plan plan;
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\placingregs\\mods", top);
    mkdirs(root);
    char *one = sh_dt_diff(CONDUCTOR, CONDUCTOR_BASE, strlen(CONDUCTOR_BASE), conductor,
                           strlen(conductor), NULL, cause, sizeof cause);
    CHECK(one != NULL);
    _snprintf_s(edits, sizeof edits, _TRUNCATE, "[%s]", one ? one : "");
    free(one);
    g_block_edits = edits;
    g_bundle_extra = "\"requirements\":{\"cvars\":{\"g_useResourceBlackList\":\"0\"}},"
                     "\"crosshairs\":[{\"id\":\"ring\",\"name\":\"Ring\",\"material\":\"materials/reticle\"}],"
                     "\"player_skins\":[{\"id\":\"blue\",\"name\":\"Blue\",\"first_person\":\"meshes/hands.md6\","
                     "\"third_person\":\"entities/suit\"}],";
    make_bundle(root, "placer00", "placer00", 'f', "\"" CONDUCTOR "\"", files, 12, NULL);
    sh_mb_stock_ops ops = {0};
    ops.identify = cs_identify;
    ops.read = cs_read;
    sh_mb_set_stock_ops(&ops);
    g_bundle_extra = NULL;
    g_block_edits = NULL;
    hash64('f', hash);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 1);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    (void)sh_modserve_scope_set(list, 1, 1);
    for (size_t n = 1; n <= 4; ++n) {
        CHECK(sh_modserve_placement_begin(names, n));
        CHECK(sh_modserve_placement_active());
        CHECK(sh_modserve_plan_bundles(list, 1, &plan, NULL) >= 0);
        /* An unplaced actor listed by the conductor stays out until its own tile is selected. */
        CHECK(sh_modserve_placement_prune(&plan) == 3 + (n < 3) + 2 * (n < 4));
        int shared = 0, gun = 0, other = 0, actor = 0, summon = 0;
        for (int i = 0; i < plan.count; ++i) {
            shared |= !strcmp(plan.steps[i].name, "mods/placer00/shared");
            gun |= !strcmp(plan.steps[i].name, "mods/placer00/gun");
            other |= !strcmp(plan.steps[i].name, "mods/placer00/other");
            actor |= !strcmp(plan.steps[i].name, "mods/placer00/actor");
            summon |= !strcmp(plan.steps[i].name, "mods/placer00/summon");
        }
        CHECK(shared && gun && other == (n >= 3) && actor == (n == 4));
        CHECK(summon == (n == 4));
        sh_modserve_plan_free(&plan);
        sh_modserve_placement_end();
    }
    const char *choices[] = { "mods/placer00/player_skins/blue", "mods/placer00/crosshairs/ring" };
    CHECK(sh_modserve_placement_begin(choices, 2) && sh_modserve_placement_active());
    CHECK(sh_modserve_plan_bundles(list, 1, &plan, NULL) >= 0);
    CHECK(sh_modserve_placement_prune(&plan) == 5);
    int hands = 0, suit = 0, reticle = 0;
    for (int i = 0; i < plan.count; ++i) {
        hands |= !strcmp(plan.steps[i].name, "mods/placer00/hands.md6");
        suit |= !strcmp(plan.steps[i].name, "mods/placer00/suit");
        reticle |= !strcmp(plan.steps[i].name, "mods/placer00/reticle");
    }
    CHECK(hands && suit && reticle);
    sh_modserve_plan_free(&plan);
    sh_modserve_placement_end();
    CHECK(sh_modserve_plan_bundles(list, 1, &plan, NULL) >= 0);
    CHECK(sh_modserve_placement_prune(&plan) == 0 && plan.count >= 4);
    sh_modserve_plan_free(&plan);
    (void)sh_modserve_scope_mode(mode);
    (void)sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(on);
    sh_mb_set_stock_ops(NULL);
    CHECK(sh_modserve_index_build(g_root) >= 6);
}

static void test_placement_scope(void)
{
    static const fx_file files[] = {
        { "generated/decls/entitydef/mods/placer00/a.decl", "entityDef a {}", -1,
          "entityDef", "mods/placer00/a", "[{\"type\":\"entityDef\",\"name\":\"mods/placer00/common\"}]", '1' },
        { "generated/decls/snapeditorentitydef/mods/placer00/a.decl", "{ edit = { entityDef = \"mods/placer00/a\"; } }", -1,
          "snapEditorEntityDef", "mods/placer00/a", "[{\"type\":\"entityDef\",\"name\":\"mods/placer00/a\"}]", '2' },
        { "generated/decls/entitydef/mods/placer00/b.decl", "entityDef b {}", -1,
          "entityDef", "mods/placer00/b", "[{\"type\":\"entityDef\",\"name\":\"mods/placer00/common\"}]", '3' },
        { "generated/decls/snapeditorentitydef/mods/placer00/b.decl", "{ edit = { entityDef = \"mods/placer00/b\"; } }", -1,
          "snapEditorEntityDef", "mods/placer00/b", "[{\"type\":\"entityDef\",\"name\":\"mods/placer00/b\"}]", '4' },
        { "generated/decls/entitydef/mods/placer00/common.decl", "entityDef common {}", -1,
          "entityDef", "mods/placer00/common", NULL, '5' },
    };
    char top[MAX_PATH], root[MAX_PATH], hash[65], data[256], objects[5], *slash;
    const char *list[] = { hash }, *names[] = { "mods/placer00/a", "mods/placer00/b" };
    int mode = sh_modserve_scope_mode_get(), on = sh_modserve_scope_enabled(), misses = 0;
    sh_modserve_gates gates;
    sh_modserve_plan plan;
    sh_modserve_preview p, child;
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\placing\\mods", top);
    mkdirs(root);
    g_bundle_extra = "\"requirements\": {\"cvars\": {\"g_useResourceBlackList\": \"0\", \"g_useImageBlackList\": \"0\"}},\n  ";
    make_bundle(root, "placer00", "placer00", 'f', NULL, files, 5, NULL);
    g_bundle_extra = NULL;
    hash64('f', hash);
    gates_reset(1, 1, SH_MODSERVE_GATE_SET);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 1);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    (void)sh_modserve_scope_set(NULL, 0, 1);
    for (int i = 0; i < 5; ++i) {
        sh_modserve_preview_begin(&p);
        CHECK(open_text(files[i].path, data, sizeof data) == 1);
        if (i == 1) sh_modserve_preview_miss();
        if (i == 2) {
            sh_modserve_preview_begin(&child);
            sh_modserve_preview_denied();
            sh_modserve_preview_end(&child, NULL, 0);
        }
        sh_modserve_preview_end(&p, &objects[i], 1);
    }
    (void)sh_modserve_scope_set(list, 1, 1);
    (void)sh_modserve_requirements_apply(&g_gates, "editor placement", &gates);
    /* Picking up A from an empty map can omit B. A second distinct
     * prefab from that same pack must retain A as well as B. */
    CHECK(sh_modserve_paste_begin(NULL, 0, names, 1));
    CHECK(sh_modserve_placement_active());
    CHECK(!sh_modserve_paste_begin(NULL, 0, names + 1, 1));
    CHECK(!sh_modserve_placement_active());
    sh_modserve_placement_end();
    CHECK(sh_modserve_placement_active());
    /* A nested paste can finish without a usable live listing. */
    CHECK(!sh_modserve_placement_begin(names, 0));
    CHECK(!sh_modserve_placement_active());
    sh_modserve_placement_end();
    CHECK(sh_modserve_placement_active());
    CHECK(sh_modserve_plan_bundles(list, 1, &plan, NULL) >= 0);
    CHECK(sh_modserve_placement_prune(&plan) == 1 && plan.count == 2);
    sh_modserve_plan_free(&plan);
    sh_modserve_placement_end();
    CHECK(sh_modserve_paste_begin(names, 1, names + 1, 1));
    CHECK(sh_modserve_plan_bundles(list, 1, &plan, NULL) >= 0);
    CHECK(sh_modserve_placement_prune(&plan) == 0 && plan.count == 3);
    sh_modserve_plan_free(&plan);
    sh_modserve_placement_end();
    const char *mixed[] = { names[0], "mods/placer00/unknown", "stock/door" };
    CHECK(!sh_modserve_paste_begin(names, 1, mixed, 2) && !sh_modserve_placement_active());
    sh_modserve_placement_end();
    CHECK(!sh_modserve_paste_begin(names, 1, mixed + 2, 1) && !sh_modserve_placement_active());
    sh_modserve_placement_end();
    CHECK(!sh_modserve_paste_begin(names, 1, NULL, 0) && !sh_modserve_placement_active());
    sh_modserve_placement_end();
    CHECK(sh_modserve_placement_begin(names, 1));
    CHECK(sh_modserve_placement_active());
    CHECK(sh_modserve_preview_matches(files[0].path, objects, NULL) == 1);
    CHECK(sh_modserve_preview_matches(files[1].path, objects+1, &misses) == 1 && misses == 1);
    CHECK(sh_modserve_preview_matches(files[1].path, objects+2, NULL) < 0);
    CHECK(sh_modserve_plan_bundles(list, 1, &plan, NULL) >= 0);
    CHECK(sh_modserve_placement_prune(&plan) == 1 && plan.count == 2);
    sh_modserve_plan_free(&plan);
    unopened_seen u = {0};
    CHECK(sh_modserve_each_unopened_shadow(live_ws_unopened_settle, &u) == 3);
    sh_modserve_placement_end();
    CHECK(!sh_modserve_placement_active());
    /* Reopening the first map must not repay the second tile's work.
     * A new listing or a map that actually uses it must still offer it. */
    sh_modserve_map_preview_roots(names, 1);
    CHECK(sh_modserve_each_map_shadow(live_ws_unopened_settle, &u) == 0);
    sh_modserve_map_preview_roots(names, 2);
    CHECK(sh_modserve_placement_begin(names, 2));
    CHECK(sh_modserve_preview_matches(files[2].path, objects+2, NULL) < 0);
    CHECK(sh_modserve_preview_matches(files[3].path, objects+3, NULL) == 0);
    CHECK(sh_modserve_plan_bundles(list, 1, &plan, NULL) >= 0);
    CHECK(sh_modserve_placement_prune(&plan) == 0 && plan.count == 3);
    sh_modserve_plan_free(&plan);
    (void)sh_modserve_scope_set(NULL, 0, 1);
    CHECK(!sh_modserve_placement_active());
    sh_modserve_placement_end();
    (void)sh_modserve_scope_mode(mode);
    (void)sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(on);
    CHECK(sh_modserve_index_build(g_root) >= 6);
}

static void test_catalog_load(void)
{
    static const fx_file files[] = {
        { "generated/decls/snapeditorentitydef/mods/preview0/tile.decl", "{}", -1, "snapEditorEntityDef",
          "mods/preview0/tile", "[{\"type\":\"entityDef\",\"name\":\"mods/preview0/tile\"},"
          "{\"type\":\"md6Def\",\"name\":\"mods/preview0/preview.md6\"},"
          "{\"type\":\"material\",\"name\":\"mods/preview0/icon\"}]", '1' },
        { "generated/decls/entitydef/mods/preview0/tile.decl", "{}", -1, "entityDef", "mods/preview0/tile",
          "[{\"type\":\"aiBehavior\",\"name\":\"mods/preview0/brain\"}]", '2' },
        { "generated/decls/md6def/mods/preview0/preview.md6.decl", "{}", -1, "md6Def",
          "mods/preview0/preview.md6", NULL, '3' },
        { "generated/decls/material/mods/preview0/icon.decl", "{}", -1, "material", "mods/preview0/icon", NULL, '4' },
        { "generated/decls/aibehavior/mods/preview0/brain.decl", "{}", -1, "aiBehavior", "mods/preview0/brain", NULL, '5' }
    };
    char root[MAX_PATH], hash[65];
    const char *list[] = {hash};
    sh_modserve_plan p;
    strcpy_s(root, sizeof root, g_root);
    *strrchr(root, '\\') = 0;
    strcat_s(root, sizeof root, "\\catalog\\mods");
    make_bundle(root, "preview0", "preview0", 'b', NULL, files, 5, NULL);
    hash64('b', hash);
    CHECK(sh_modserve_index_build(root) == 1);
    CHECK(sh_modserve_plan_preview(&p) == 5);
    g_calls[0] = 0;
    CHECK(sh_modserve_plan_run(&p, &g_fake, "editor") == 5);
    CHECK(strstr(g_calls, "R:md6Def:") && !strstr(g_calls, "P:md6Def:"));
    CHECK(strstr(g_calls, "R:aiBehavior:") && !strstr(g_calls, "P:aiBehavior:"));
    CHECK(!sh_modserve_plan_unvisited(&p));
    CHECK(strstr(g_calls, "P:entityDef:") && strstr(g_calls, "P:material:") && strstr(g_calls, "P:snapEditorEntityDef:"));
    sh_modserve_plan_free(&p);
    CHECK(sh_modserve_plan_bundles(list, 1, &p, NULL) == 4);
    CHECK(sh_modserve_plan_unvisited(&p) == 2);
    g_calls[0] = 0;
    CHECK(sh_modserve_plan_run(&p, &g_fake, "map") == 4);
    CHECK(strstr(g_calls, "P:md6Def:") && strstr(g_calls, "brain"));
    sh_modserve_plan_free(&p);
    CHECK(sh_modserve_index_build(g_root) >= 6);
}

int sh_modserve_test_mesh_ready(void);

static void test_placement_mesh(void)
{
    const char *names[] = { "mods/meshprep/a" };
    fx_file files[] = {
        { "generated/decls/snapeditorentitydef/mods/meshprep/tile.decl",
          "{ edit = { entityDef = \"mods/meshprep/a\"; } }", -1, "snapEditorEntityDef", "mods/meshprep/tile",
          "[{\"type\":\"entityDef\",\"name\":\"mods/meshprep/a\"},"
          "{\"type\":\"baseModel\",\"name\":\"md6/mods/meshprep/a.md6mesh\"}]", '2' },
        { "generated/basemodel/md6/mods/meshprep/a.bmd6model", NULL, -1,
          "baseModel", "md6/mods/meshprep/a.md6mesh", "[{\"type\":\"image\",\"name\":\"mods/meshprep/a\"}]", '3' },
        { "generated/image/mods/meshprep/a.bimage", NULL, -1, "image", "mods/meshprep/a", NULL, '4' },
        { "generated/decls/entitydef/mods/meshprep/a.decl", "{}", -1, "entityDef", "mods/meshprep/a", NULL, '5' }
    };
    int mode = sh_modserve_scope_mode_get(), on = sh_modserve_scope_enabled();
    char top[MAX_PATH], root[MAX_PATH], hash[65], sha[65], *slash;
    const char *list[] = { hash };
    size_t size = SH_MODSERVE_CACHE_FILE + 7, len = 0;
    unsigned char *bytes = NULL;
    char *mesh = malloc(size + 1);
    if (!mesh) { CHECK(0); return; }
    memset(mesh, 'M', size);
    mesh[size] = 0;
    files[1].body = files[2].body = mesh;
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\prefetch\\mods", top);
    mkdirs(root);
    g_bundle_extra = "\"requirements\": {\"cvars\": {\"g_useResourceBlackList\": \"0\"}},\n  ";
    sh_mb_sha256_hex(mesh, size, sha);
    g_fx_sha = sha;
    make_bundle(root, "meshprep", "meshprep", 'c', NULL, files, 4, NULL);
    g_bundle_extra = g_fx_sha = NULL;
    hash64('c', hash);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 1);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    (void)sh_modserve_scope_set(NULL, 0, 1);
    CHECK(sh_modserve_open(files[1].path, &bytes, &len) == 1 && len == size);
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    sh_modserve_prepare_mesh(names, 1);
    sh_modserve_cancel_mesh();
    CHECK(!sh_modserve_test_mesh_ready());
    sh_modserve_prepare_mesh(names, 1);
    CHECK(sh_modserve_test_mesh_ready());
    (void)sh_modserve_scope_set(list, 1, 1);
    (void)sh_modserve_placement_begin(names, 1);
    CHECK(sh_modserve_placement_active());
    sh_modserve_stats before, after;
    sh_modserve_get_stats(&before);
    CHECK(sh_modserve_open(files[1].path, &bytes, &len) == 1 && bytes && len == size && !memcmp(bytes, mesh, len));
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    CHECK(sh_modserve_test_mesh_ready());
    CHECK(sh_modserve_open(files[2].path, &bytes, &len) == 1 && bytes && len == size && !memcmp(bytes, mesh, len));
    sh_modserve_get_stats(&after);
    CHECK(after.cache_hits == before.cache_hits + 2 && !sh_modserve_test_mesh_ready());
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    sh_modserve_placement_end();
    sh_modserve_prepare_mesh(names, 1);
    CHECK(sh_modserve_test_mesh_ready());
    (void)sh_modserve_scope_mode(mode);
    (void)sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(on);
    CHECK(sh_modserve_index_build(g_root) >= 6 && !sh_modserve_test_mesh_ready());
    free(mesh);
}

static void test_startup_snapshots(void)
{
    static const fx_file rows[] = {
        { A_ENT, "{ material = \"materials/blue\"; }", -1, "entityDef", "mods/alexpink/imp", NULL, '4' },
        { A_SEDEF, "{ edit = { entityDef = \"entities/imp\"; displayNameTag = \"#str_tile\"; } }", -1,
          "snapEditorEntityDef", "mods/alexpink/imp", "[{\"type\":\"entityDef\",\"name\":\"mods/alexpink/imp\"}]", '5' },
    };
    char root[MAX_PATH], path[MAX_PATH], src[MAX_PATH], text[128], output[MAX_PATH] = {0};
    const char *previous = sh_ms_root(), *entity = rows[0].pname;
    int scoped = sh_modserve_scope_enabled();
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s-snapshot", g_root);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\served\\alexpink.idx", mt_cache_dir(root));
    _snprintf_s(src, sizeof src, _TRUNCATE, "%s\\rows\\entities\\imp.decl", root);
    g_bundle_extra = "\"strings\":{\"en\":{\"tile\":\"First\"}},";
    make_bundle(root, "rows", "alexpink", 'a', NULL, rows, 2, NULL);
    g_bundle_extra = NULL;
    CHECK(sh_ms_set_root(root));
    for (int pass = 0; pass < 8; ++pass) {
        if (pass == 2) write_file(path, "truncated", 9);
        if (pass == 3 && output[0]) CHECK(DeleteFileA(output));
        if (pass == 4) {
            static const char edit[] = "{ material = \"materials/teal\"; }";
            CHECK(sizeof edit - 1 == strlen(rows[0].body));
            write_file(src, edit, sizeof edit - 1);
        }
        if (pass == 6) {
            FILE *file = NULL;
            CHECK(!fopen_s(&file, path, "r+b") && file);
            if (file) {
                CHECK(!fseek(file, -1, SEEK_END));
                int last = fgetc(file);
                CHECK(last != EOF && !fseek(file, -1, SEEK_END) && fputc(last ^ 1, file) != EOF);
                fclose(file);
            }
        }
        if (pass == 7) {
            static const char meta[] = "{\"name\":\"Renamed\",\"strings\":{\"en\":{\"tile\":\"New\"}},"
                                       "\"snapmap-plus\":{\"format\":2,\"salt\":\"alexpink\"}}";
            _snprintf_s(src, sizeof src, _TRUNCATE, "%s\\rows\\mod.json", root);
            write_file(src, meta, sizeof meta - 1);
        }
        log_clear();
        CHECK(sh_modserve_index_boot() == 1);
        CHECK(log_has(pass == 1 || pass == 5 ? "serving snapshots: 1 restored" : "serving snapshots: 0 restored, 1 saved"));
        CHECK(log_has("inputs=0 outputs=0") == (pass == 1 || pass == 5));
        sh_modserve_hit hit;
        CHECK(open_text(A_ENT, text, sizeof text) == 1 && strstr(text, pass < 4 ? "mods/alexpink/blue" : "mods/alexpink/teal"));
        if (!pass && sh_modserve_lookup(A_ENT, &hit) && hit.disk_path && strstr(hit.disk_path, "\\served\\files\\"))
            strcpy_s(output, sizeof output, hit.disk_path);
        CHECK(output[0]);
        char *title = NULL;
        sh_modserve_placed_labels(&entity, 1, &title);
        CHECK(title && !strcmp(title, pass == 7 ? "New" : "First"));
        free(title);
        sh_modserve_boot_reads_done();
        CHECK(log_has("startup reads: 1 hits"));
    }
    sh_modserve_plan plan = {0};
    CHECK(sh_modserve_plan_preview(&plan) == 2);
    CHECK(sh_modserve_plan_run(&plan, &g_fake, "switch") == 2);
    sh_modserve_plan_free(&plan);
    /* Refresh output path after pass 4/7 rewrites, then prove a disabled pack's
     * .idx snapshot and transformed served\files output survive a full boot prune. */
    {
        sh_modserve_hit cur_hit;
        if (sh_modserve_lookup(A_ENT, &cur_hit) && cur_hit.disk_path)
            strcpy_s(output, sizeof output, cur_hit.disk_path);
    }
    CHECK(sh_ms_set_disabled("alexpink", 1));
    CHECK(sh_modserve_index_commit(sh_modserve_index_prepare_switch(), NULL) == 0 && !sh_modserve_lookup(A_ENT, NULL));
    CHECK(sh_modserve_index_boot() == 0);
    sh_modserve_boot_reads_done();
    CHECK(GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesA(output) != INVALID_FILE_ATTRIBUTES);
    CHECK(sh_ms_set_disabled("alexpink", 0));
    log_clear();
    CHECK(sh_modserve_index_commit(sh_modserve_index_prepare_switch(), NULL) == 1 && log_has("serving snapshots: 1 restored"));
    CHECK(!sh_modserve_refresh_new_pending());
    CHECK(sh_modserve_plan_preview(&plan) == 2);
    sh_modserve_plan_free(&plan);
    CHECK(open_text(A_ENT, text, sizeof text) == 1 && strstr(text, "mods/alexpink/teal"));
    /* The existing row and its dependency must survive rebasing onto a new
     * index even when the other build sorts before it. */
    static const fx_file other[] = {
        { B_THING, "entityDef thing {}", -1, "entityDef", "mods/bobskins/thing", NULL, '3' },
    };
    make_bundle(root, "another", "bobskins", 'b', NULL, other, 1, NULL);
    CHECK(sh_modserve_index_commit(sh_modserve_index_prepare_switch(), NULL) == 2);
    CHECK(sh_modserve_lookup(B_THING, NULL));
    CHECK(open_text(A_ENT, text, sizeof text) == 1 && strstr(text, "mods/alexpink/teal"));
    char *title = NULL;
    sh_modserve_placed_labels(&entity, 1, &title);
    CHECK(title && !strcmp(title, "New"));
    free(title);
    int changed = 1;
    CHECK(sh_modserve_index_commit(sh_modserve_index_prepare(), &changed) == 2 && !changed);
    /* Uninstalling a mod folder prunes its orphan <salt>.idx snapshot on the next boot prune. */
    {
        char bob_idx[MAX_PATH], bob_dir[MAX_PATH];
        _snprintf_s(bob_idx, sizeof bob_idx, _TRUNCATE, "%s\\served\\bobskins.idx", mt_cache_dir(root));
        _snprintf_s(bob_dir, sizeof bob_dir, _TRUNCATE, "%s\\another", root);
        CHECK(sh_modserve_index_boot() == 2);
        sh_modserve_boot_reads_done();
        CHECK(GetFileAttributesA(bob_idx) != INVALID_FILE_ATTRIBUTES);
        remove_tree(bob_dir);
        CHECK(sh_modserve_index_boot() == 1);
        sh_modserve_boot_reads_done();
        CHECK(GetFileAttributesA(bob_idx) == INVALID_FILE_ATTRIBUTES);
        make_bundle(root, "another", "bobskins", 'b', NULL, other, 1, NULL);
        CHECK(sh_modserve_index_commit(sh_modserve_index_prepare_switch(), NULL) == 2);
    }
    /* Unprepared zzstock0 composition never claims an earlier version is missing,
     * even when another zzstock0 composition is currently mounted in the index. */
    {
        char comp_hash[65], other_hash[65], comp_sub[MAX_PATH], mf[MAX_PATH], mj[512], *cause = NULL;
        sh_modmanifest_row stock_row = {0};
        hash64('7', comp_hash);
        hash64('8', other_hash);
        _snprintf_s(comp_sub, sizeof comp_sub, _TRUNCATE, "%s\\zzstock_mounted", root);
        mkdirs(comp_sub);
        _snprintf_s(mf, sizeof mf, _TRUNCATE, "%s\\mod.json", comp_sub);
        _snprintf_s(mj, sizeof mj, _TRUNCATE,
                    "{\"name\":\"DOOM campaign content\",\"snapmap-plus\":{\"format\":2,\"salt\":\"zzstock0\"}}");
        write_file(mf, mj, strlen(mj));
        _snprintf_s(mf, sizeof mf, _TRUNCATE, "%s\\" SH_MB_BUILD_MANIFEST, comp_sub);
        _snprintf_s(mj, sizeof mj, _TRUNCATE,
                    "{\"format\":2,\"salt\":\"zzstock0\",\"build\":\"%s\",\"stock\":["
                    "{\"path\":\"native/generated/image/stock/0.bimage\","
                    "\"source\":\"generated/image/stock/0.bimage\",\"sha256\":\"%s\"}]}",
                    comp_hash, comp_hash);
        write_file(mf, mj, strlen(mj));
        CHECK(sh_modserve_index_commit(sh_modserve_index_prepare(), NULL) == 3);
        strcpy_s(stock_row.salt, sizeof stock_row.salt, "zzstock0");
        strcpy_s(stock_row.build, sizeof stock_row.build, other_hash);
        stock_row.name = _strdup("DOOM campaign content");
        stock_row.pinned = 1;
        CHECK(sh_modserve_row_served(&stock_row, &cause) == SH_MODSERVE_ROW_MISSING);
        CHECK(cause && strstr(cause, "could not be prepared on this computer") &&
              !strstr(cause, "earlier version") && !strstr(cause, "not installed"));
        free(cause);
        free(stock_row.name);
        remove_tree(comp_sub);
        CHECK(sh_modserve_index_commit(sh_modserve_index_prepare(), NULL) == 2);
    }
    /* A matching manifest in the previous index cannot vouch for a
     * disabled pack's files. A truncated input must block reactivation. */
    CHECK(sh_ms_set_disabled("alexpink", 1));
    CHECK(sh_modserve_index_commit(sh_modserve_index_prepare_switch(), NULL) == 1);
    _snprintf_s(src, sizeof src, _TRUNCATE, "%s\\rows\\entities\\imp.decl", root);
    write_file(src, "bad", 3);
    CHECK(sh_ms_set_disabled("alexpink", 0));
    CHECK(sh_modserve_index_commit(sh_modserve_index_prepare_switch(), NULL) == 1);
    CHECK(!sh_modserve_lookup(A_ENT, NULL) && sh_modserve_lookup(B_THING, NULL));
    CHECK(sh_ms_set_root(previous));
    sh_modserve_scope_enable(scoped);
}

/* Boot prunes derived files. Require an explicit, disposable copy of a profile. */
static int index_bench(const char *profile, const char *salt)
{
    char root[MAX_PATH], marker[MAX_PATH];
    if (_snprintf_s(root, sizeof root, _TRUNCATE, "%s\\mods", profile) < 0 ||
        _snprintf_s(marker, sizeof marker, _TRUNCATE, "%s\\.index-bench", profile) < 0 ||
        GetFileAttributesA(marker) == INVALID_FILE_ATTRIBUTES || GetFileAttributesA(root) == INVALID_FILE_ATTRIBUTES ||
        !sh_ms_set_root(root)) {
        fprintf(stderr, "Use --index-bench with a temporary profile containing mods\\ and a .index-bench marker.\n");
        return 2;
    }
    g_index_bench = 1;
    int admitted = sh_modserve_index_boot();
    sh_modserve_plan plan = {0};
    int preview = sh_modserve_plan_preview(&plan), staged = 0;
    for (int i = 0; i < plan.count; ++i) staged += plan.steps[i].source_only;
    sh_modserve_plan_free(&plan);
    int palette = sh_modserve_plan_palette(&plan);
    sh_modserve_plan_free(&plan);
    sh_modserve_boot_reads_done();
    printf("index bench: %d admitted, %d preview steps (%d source only), %d palette steps\n",
           admitted, preview, staged, palette);
    if (salt) {
        if (!sh_modserve_salt_area(salt) || sh_ms_disabled(salt)) return 2;
        for (int disabled = 1; disabled >= 0; --disabled) {
            double start = now_ns();
            if (!sh_ms_set_disabled(salt, disabled)) return 2;
            sh_modserve_prepared *p = sh_modserve_index_prepare_switch();
            double prepared = now_ns();
            int changed = 0, n = sh_modserve_index_commit(p, &changed);
            printf("%s: prepare %.2f ms, commit %.2f ms, %d admitted\n", disabled ? "disable" : "enable",
                   (prepared - start) / 1e6, (now_ns() - prepared) / 1e6, n);
            if (!changed || n != admitted - disabled || !!sh_modserve_salt_area(salt) == disabled) {
                sh_ms_set_disabled(salt, 0);
                return 1;
            }
        }
    }
    return admitted <= 0 || preview < 0 || palette < 0;
}

static int mixed_case_rows_provider(const char *salt, const char *mod_name, const char *default_category_tag,
                                    const char *request, const char *text, size_t len,
                                    int (*add_decl)(void *ctx, const sh_modserve_gen_decl *decl),
                                    int (*add_string)(void *ctx, const char *key, const char *text), void *ctx)
{
    const char *pin_nt = "entityDef";
    const char *pin_nn = "mods/mxpin000/tile/in/TransformPlayer";
    const char *row_nt[2] = { "snapEditorEntityDef", "entityDef" };
    const char *row_nn[2] = { "mods/mxpin000/tile/in/TransformPlayer", "mods/mxpin000/tile" };
    sh_modserve_gen_decl d;
    (void)salt; (void)mod_name; (void)default_category_tag; (void)text; (void)len; (void)add_string;
    if (!request || strcmp(request, "generated/decls/entitydef/mods/mxpin000/tile.decl") != 0) return 0;
    memset(&d, 0, sizeof d);
    d.request = "generated/decls/entitydef/mods/mxpin000/tile/in/TransformPlayer.decl";
    d.text = "{\n\tinherit = \"snapmaps/action/logic/fire\";\n}\n";
    CHECK(add_decl(ctx, &d) == 1);
    memset(&d, 0, sizeof d);
    d.request = "generated/decls/snapeditorentitydef/mods/mxpin000/tile/in/TransformPlayer.decl";
    d.text = "{\n\tinherit = \"action/input_base\";\n\tedit = { entityDef = \"mods/mxpin000/tile/in/TransformPlayer\"; }\n}\n";
    d.need_types = &pin_nt;
    d.need_names = &pin_nn;
    d.need_count = 1;
    CHECK(add_decl(ctx, &d) == 1);
    memset(&d, 0, sizeof d);
    d.request = "generated/decls/snapeditorentitydef/mods/mxpin000/tile.decl";
    d.text = "{\n\tinherit = \"prop/prop_base\";\n\tedit = { entityDef = \"mods/mxpin000/tile\"; }\n}\n";
    d.need_types = row_nt;
    d.need_names = row_nn;
    d.need_count = 2;
    CHECK(add_decl(ctx, &d) == 1);
    return 1;
}

static void test_mixed_case_generated_entity_rows(void)
{
    static const fx_file files[] = {
        { "generated/decls/entitydef/mods/mxpin000/tile.decl", "{\n\tinherit = \"snapmaps/props/new/barrel01\";\n}\n",
          -1, "entityDef", "mods/mxpin000/tile", NULL, '1' },
    };
    char top[MAX_PATH], root[MAX_PATH], *slash;
    sh_modserve_plan p;
    sh_modserve_hit hit;
    int i;
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) *slash = 0;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\mxpin\\mods", top);
    mkdirs(root);
    make_bundle(root, "mxpin000", "mxpin000", '2', NULL, files, 1, NULL);
    sh_modserve_set_entity_rows_provider(mixed_case_rows_provider);
    CHECK(sh_modserve_index_build(root) == 1);
    sh_modserve_set_entity_rows_provider(NULL);
    CHECK(sh_modserve_lookup("generated/decls/snapeditorentitydef/mods/mxpin000/tile/in/transformplayer.decl", &hit));
    CHECK(sh_modserve_lookup("generated/decls/snapeditorentitydef/mods/mxpin000/tile/in/TransformPlayer.decl", &hit));
    CHECK(sh_modserve_plan_editor(&p) > 0);
    for (i = 0; i < p.count; ++i) {
        const char * c;
        for (c = p.steps[i].reg_path; c && *c; ++c)
            CHECK(!(*c >= 'A' && *c <= 'Z'));
    }
    sh_modserve_plan_free(&p);
}

int main(int argc, char **argv)
{
    char top[MAX_PATH];
    char *slash;
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "--index-bench"))
        return index_bench(argv[2], argc == 4 ? argv[3] : NULL);
    build_fixture();
    test_render_reload_batch();
    test_index_listeners();
    test_empty_index();
    test_early_defaults();
    test_callback_lock_cleanup();
    test_prepared_index();
    test_parallel_transforms();
    test_product_hashed_served();

    test_index_and_isolation();
    test_unopened_shadows();
    test_unopened_after_rescan();
    test_read_whole_is_text();
    test_lookup();
    test_precedence();
    test_probe();
    test_plan();
    test_plan_run();
    test_bundles_for_names();
    test_cost();
    test_rescan();
    test_requirements();
    test_ungated_raw();
    test_surface_gated_reload();
    test_surface_built_after_boot();
    test_requirements_general();
    test_requirements_by_map();
    test_many_providers();
    test_many_composed();
    test_refresh();
    test_deep_inheritance_refresh();
    test_conflicts();
    test_editor_refs();
    test_watermark();
    test_kept_holds();
    test_held_models();
    test_pass_lookups();
    test_load_attribution();
    test_sparse_attribution();
    test_decal_atlas_lifetime();
    test_editor_closure();
    test_renderparm_first();
    test_surfaces_never_parsed();
    test_product_decls_planned();
    test_shader_pointers_served();
    test_launch_preload();
    test_refusals();
    test_animweb_supplied_stock_model();
    test_refused_dependency();
    test_permanent_first_parse();
    test_registration_reparse_of_held_permanent();
    test_bundle_extra();
    test_scope();
    test_mixed_editor_bundle();
    test_editor_tweak_composition();
    test_owned_editor_layout();
    test_blocking_materials();
    test_editor_layout();
    test_all_baked_tile_merges();
    test_scope_providers();
    test_additive_determinism();
    test_additive_same_key();
    test_two_builds_requirements();
    test_serving_build_needs();
    test_additive_compose();
    test_salt_and_root();
    test_workshop_area();
    test_retired_places_not_read();
    test_local_row_standin();
    test_resource_lock();
    test_row_served();
    test_dependency_names();
    test_enemy_behavior();
    test_direct_actor_rows();
    test_direct_actor_prefab();
    test_direct_actor_class_override();
    test_static_model_refresh();
    test_standin_names_after_real();
    test_composition_serves_its_map();
    test_composition_overlay();
    test_bank_stems();
    test_namespace_maps();
    test_index_retire();
    test_custom_static_model();
    test_shared_stock_dependencies();
    test_store_root_utf8();
    test_placed_captions();
    test_plan_cycle();
    test_hud_modserve();
    test_hands_subweb_modserve();
    test_audit_107_serving();
    test_stock_restore_not_root_attributed();
    test_campaign_map_entitydef_and_animweb_planned();
    test_campaign_parent_of_any_type_planned();
    test_editor_blacklist_preview_permissions();
    test_pinned_source();
    test_play_cache_toybox();
    test_live_workshop_toybox_refresh();
    test_placement_scope();
    test_placement_registries();
    test_placement_module();
    test_placement_mesh();
    test_catalog_load();
    test_prepared_cost();
    test_component_reuse();
    test_startup_snapshots();
    test_mixed_case_generated_entity_rows();
    strcpy_s(top, sizeof top, g_root);
    slash = strrchr(top, '\\');
    if (slash) { *slash = 0; remove_tree(top); }
    if (g_failed) {
        fprintf(stderr, "modserve_test: %d check(s) failed\n--- log ---\n%s", g_failed, g_log);
        return 1;
    }
    printf("modserve_test: all checks passed\n");
    return 0;
}
