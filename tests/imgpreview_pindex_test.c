/* imgpreview_pindex_test.c -- the catalog reads <stem>.pindex and dispatches each row to .resources or .patch,
 * falls back to <stem>.index, and serves the Asset Workbench catalogs and the ext 41 assets slot. Synthetic
 * containers are written to a temporary base folder; with doom=<game dir> the installed 13954591 archives are
 * also swept (read-only). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/backend/imgpreview.c"
#include "../src/backend/raw_deflate.h"
#include "../src/backend/asset_inspect.h"

static int failures;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } \
} while (0)

static wchar_t g_root[MAX_PATH];
void backend_log(const char *msg) { (void)msg; }
const wchar_t *sh_host_dir(void) { return g_root; }
const char *sh_megapreview_name_at(int index) { (void)index; return NULL; }
int sh_preview_publish(unsigned long generation, const unsigned char *rgba, unsigned w, unsigned h)
{ (void)generation; (void)rgba; (void)w; (void)h; return SH_PREVIEW_PUBLISHED; }

/* ---- fixture writers ---- */

typedef struct { const char *type, *name; unsigned long long off; unsigned usz, csz; unsigned char sel; } row_t;

static void put_le32(unsigned char *p, unsigned v)
{ p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24); }
static void put_be32(unsigned char *p, unsigned v)
{ p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16); p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v; }
static void put_be64(unsigned char *p, unsigned long long v)
{ for (int i = 7; i >= 0; --i) { p[i] = (unsigned char)v; v >>= 8; } }

static unsigned char g_buf[64 * 1024];

static size_t build_index(const row_t *rows, int n)
{
    memset(g_buf, 0, sizeof g_buf);
    g_buf[0] = 0x05; memcpy(g_buf + 1, "SER", 3);
    put_be32(g_buf + 0x20, (unsigned)n);
    size_t o = 0x28;
    for (int i = 0; i < n; ++i) {
        const char *f[3] = { rows[i].type, rows[i].name, "payload/path" };
        for (int k = 0; k < 3; ++k) {
            unsigned l = (unsigned)strlen(f[k]);
            put_le32(g_buf + o, l); o += 4;
            memcpy(g_buf + o, f[k], l); o += l;
        }
        put_be64(g_buf + o, rows[i].off);
        put_be32(g_buf + o + 8, rows[i].usz);
        put_be32(g_buf + o + 12, rows[i].csz);
        g_buf[o + 20] = rows[i].sel;
        /* 21 fixed bytes, then the next row's 4-byte prefix; the final row stops at 21. */
        o += (i + 1 < n) ? 25 : 21;
    }
    return o;
}

static void base_path(wchar_t *out, size_t cap, const wchar_t *leaf)
{
    _snwprintf_s(out, cap, _TRUNCATE, L"%ls\\base\\%ls", g_root, leaf);
}

static int write_file(const wchar_t *leaf, const void *bytes, size_t n)
{
    wchar_t p[MAX_PATH];
    base_path(p, MAX_PATH, leaf);
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD put = 0;
    int ok = WriteFile(h, bytes, (DWORD)n, &put, NULL) && put == (DWORD)n;
    CloseHandle(h);
    return ok;
}

static void remove_file(const wchar_t *leaf)
{
    wchar_t p[MAX_PATH];
    base_path(p, MAX_PATH, leaf);
    DeleteFileW(p);
}

static int write_index(const wchar_t *leaf, const row_t *rows, int n)
{
    return write_file(leaf, g_buf, build_index(rows, n));
}

/* A raw-DEFLATE stored block holding `s`: BFINAL set, or (sync) a non-final block followed by the empty
 * stored block a Z_SYNC_FLUSH ends with. */
static size_t deflate_stored(unsigned char *out, const char *s, int sync)
{
    unsigned n = (unsigned)strlen(s);
    size_t o = 0;
    out[o++] = sync ? 0x00 : 0x01;
    out[o++] = (unsigned char)n; out[o++] = (unsigned char)(n >> 8);
    out[o++] = (unsigned char)~n; out[o++] = (unsigned char)(~n >> 8);
    memcpy(out + o, s, n); o += n;
    if (sync) { out[o++] = 0x00; out[o++] = 0x00; out[o++] = 0x00; out[o++] = 0xFF; out[o++] = 0xFF; }
    return o;
}

/* ---- helpers ---- */

static int list_has(const char *list, const char *name)
{
    size_t n = strlen(name);
    for (const char *p = list; p && *p; ) {
        const char *e = strchr(p, '\n');
        size_t l = e ? (size_t)(e - p) : strlen(p);
        if (l == n && _strnicmp(p, name, n) == 0) return 1;
        p = e ? e + 1 : p + l;
    }
    return 0;
}

static int list_count(const char *list)
{
    int n = 0;
    for (const char *p = list; p && *p; ++p) n += *p == '\n';
    return n;
}

static int read_text(int kind, const char *name, char *out, size_t cap, sh_imgpreview_record *rec)
{
    unsigned char *bytes = NULL;
    size_t len = 0;
    int r = sh_imgpreview_read_record(kind, name, 1u << 20, rec, &bytes, &len);
    out[0] = 0;
    if (r == SH_IMGPREVIEW_READ_OK) {
        size_t c = len < cap - 1 ? len : cap - 1;
        memcpy(out, bytes, c); out[c] = 0;
    }
    free(bytes);
    return r;
}

static char *slot(int op, int kind, const char *name, const char *stage, const char *action, const char *args, int *ok)
{
    sh_assets_call call;
    memset(&call, 0, sizeof call);
    call.op = op; call.kind = kind; call.name = name; call.stage = stage; call.action = action; call.args = args;
    *ok = sh_assets_slot(NULL, &call);
    return call.out;
}

/* ---- the synthetic containers ---- */

#define OLD_DECL   "decl old"
#define NEW_DECL   "decl patched and longer"
#define PLAIN_DECL "plain { value = 1; }"
#define DEFL_DECL  "deflated stored block"
#define SYNC_DECL  "sync flushed stored block"
#define CAMP_DECL  "campaign copy"
#define LATIN_DECL "caf\xe9 { }"
#define BIN_DECL   "\x01\x02\x00\x03"

static unsigned char g_snapRes[4096], g_snapPatch[4096], g_campRes[1024];
static size_t g_snapResLen, g_snapPatchLen, g_campResLen;

static unsigned long long add(unsigned char *buf, size_t *len, const void *bytes, size_t n)
{
    unsigned long long at = *len;
    memcpy(buf + *len, bytes, n);
    *len += n;
    return at;
}

static void write_containers(int with_pindex, int with_patch, unsigned char bad_selector)
{
    sh_imgpreview_shutdown();   /* the catalog holds the containers open */
    unsigned char defl[128], sync[128];
    size_t dl = deflate_stored(defl, DEFL_DECL, 0), sl = deflate_stored(sync, SYNC_DECL, 1);
    g_snapResLen = g_snapPatchLen = g_campResLen = 0;
    unsigned long long oldAt   = add(g_snapRes, &g_snapResLen, OLD_DECL, sizeof OLD_DECL - 1);
    unsigned long long plainAt = add(g_snapRes, &g_snapResLen, PLAIN_DECL, sizeof PLAIN_DECL - 1);
    unsigned long long anyAt   = add(g_snapRes, &g_snapResLen, "x", 1);
    unsigned long long latinAt = add(g_snapRes, &g_snapResLen, LATIN_DECL, sizeof LATIN_DECL - 1);
    unsigned long long binAt   = add(g_snapRes, &g_snapResLen, BIN_DECL, sizeof BIN_DECL - 1);
    unsigned long long newAt   = add(g_snapPatch, &g_snapPatchLen, NEW_DECL, sizeof NEW_DECL - 1);
    unsigned long long deflAt  = add(g_snapPatch, &g_snapPatchLen, defl, dl);
    unsigned long long syncAt  = add(g_snapPatch, &g_snapPatchLen, sync, sl);
    unsigned long long campAt  = add(g_campRes, &g_campResLen, CAMP_DECL, sizeof CAMP_DECL - 1);

    const row_t snapPindex[] = {
        { "material", "materials/patched", newAt, sizeof NEW_DECL - 1, sizeof NEW_DECL - 1, 1 },
        { "material", "materials/plain", plainAt, sizeof PLAIN_DECL - 1, sizeof PLAIN_DECL - 1, 0 },
        { "material", "materials/deflated", deflAt, sizeof DEFL_DECL - 1, (unsigned)dl, 1 },
        { "material", "materials/synced", syncAt, sizeof SYNC_DECL - 1, (unsigned)sl, bad_selector ? bad_selector : 1 },
        { "material", "materials/latin", latinAt, sizeof LATIN_DECL - 1, sizeof LATIN_DECL - 1, 0 },
        { "material", "materials/binary", binAt, sizeof BIN_DECL - 1, sizeof BIN_DECL - 1, 0 },
        { "material", "lights/spot", anyAt, 1, 1, 0 },
        { "lightatlas", "lights/spot", anyAt, 1, 1, 1 },
        { "lightatlas", "lights/falloff", anyAt, 1, 1, 1 },
        { "model", "maps/modules/hell/hell_90/hell_90_volume_flight.bmodel", anyAt, 1, 1, 0 },
        { "model", "maps/modules/palettes/mega_blessed/hell/room.bmodel", anyAt, 1, 1, 0 },
        { "model", "maps/test/room.bmodel", anyAt, 1, 1, 0 },
        { "model", "models/fx/plane.lwo", anyAt, 1, 1, 0 },
        { "staticParticleModel", "models/fx/plane.lwo", anyAt, 1, 1, 0 },
        { "staticParticleModel", "models/fx/only.lwo", anyAt, 1, 1, 0 },
        { "env", "env/hell", anyAt, 1, 1, 0 },
        { "snapTileImage", "tiles/door", anyAt, 1, 1, 0 },
        { "weaponReticle", "reticle/shotgun", anyAt, 1, 1, 0 },
        { "syncInteractions", "sync/glory", anyAt, 1, 1, 0 },
        { "table", "tables/pain", anyAt, 1, 1, 0 },
        { "goreGraph", "gore/graph", anyAt, 1, 1, 0 },
        { "faction", "factions/demon", anyAt, 1, 1, 0 },
        { "articulatedFigure", "af/imp", anyAt, 1, 1, 0 },
        { "snapAIEncounterTable", "enc/table", anyAt, 1, 1, 0 },
        { "transsortatlas", "textures/particles/smoke_atlas", anyAt, 1, 1, 0 },
        { "file", "env/probes/hall.bimage", anyAt, 1, 1, 0 },
        { "file", "scripts/not_an_image.txt", anyAt, 1, 1, 0 }
    };
    /* The plain index names the pre-patch bytes in .resources only. */
    const row_t snapIndex[] = {
        { "material", "materials/patched", oldAt, sizeof OLD_DECL - 1, sizeof OLD_DECL - 1, 0 },
        { "material", "materials/plain", plainAt, sizeof PLAIN_DECL - 1, sizeof PLAIN_DECL - 1, 0 }
    };
    const row_t campIndex[] = {
        { "material", "materials/patched", campAt, sizeof CAMP_DECL - 1, sizeof CAMP_DECL - 1, 0 },
        { "material", "materials/campaign_only", campAt, sizeof CAMP_DECL - 1, sizeof CAMP_DECL - 1, 0 },
        { "model", "maps/game/arena.bmodel", campAt, 1, 1, 0 },
        { "ebolt", "ebolt/arc", campAt, 1, 1, 0 }
    };
    CHECK(write_file(L"snap_gameresources.resources", g_snapRes, g_snapResLen));
    remove_file(L"snap_gameresources.patch");
    remove_file(L"snap_gameresources.pindex");
    if (with_patch) CHECK(write_file(L"snap_gameresources.patch", g_snapPatch, g_snapPatchLen));
    if (with_pindex) CHECK(write_index(L"snap_gameresources.pindex", snapPindex, (int)(sizeof snapPindex / sizeof snapPindex[0])));
    CHECK(write_index(L"snap_gameresources.index", snapIndex, (int)(sizeof snapIndex / sizeof snapIndex[0])));
    CHECK(write_file(L"gameresources.resources", g_campRes, g_campResLen));
    CHECK(write_index(L"gameresources.index", campIndex, (int)(sizeof campIndex / sizeof campIndex[0])));
}

static void make_dirs(void)
{
    wchar_t p[MAX_PATH];
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base", g_root);           CreateDirectoryW(p, NULL);
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base\\video", g_root);    CreateDirectoryW(p, NULL);
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base\\video\\intro", g_root); CreateDirectoryW(p, NULL);
    CHECK(write_file(L"video\\intro\\logo.bik", "BIKi", 4));
    CHECK(write_file(L"video\\intro\\load.bk2", "KB2j", 4));
    CHECK(write_file(L"video\\notes.txt", "not a video", 11));
}

static void check_pindex_catalog(void)
{
    char text[256];
    sh_imgpreview_record rec;
    write_containers(1, 1, 0);
    sh_imgpreview_shutdown();

    /* Patched rows return the .patch bytes; plain rows the .resources bytes. */
    CHECK(read_text(SH_ASSET_MATERIAL, "materials/patched", text, sizeof text, &rec) == SH_IMGPREVIEW_READ_OK);
    CHECK(strcmp(text, NEW_DECL) == 0);
    CHECK(rec.patched == 1 && rec.box == 0 && strcmp(rec.type, "material") == 0);
    CHECK(sh_archive_box_pindex(SH_ARCHIVE_SNAP) == 1 && sh_archive_handle(SH_ARCHIVE_SNAP, 1) != INVALID_HANDLE_VALUE &&
          sh_archive_box_pindex(SH_ARCHIVE_CAMPAIGN) == 0 && sh_archive_handle(SH_ARCHIVE_CAMPAIGN, 1) == INVALID_HANDLE_VALUE);
    CHECK(read_text(SH_ASSET_MATERIAL, "materials/plain", text, sizeof text, &rec) == SH_IMGPREVIEW_READ_OK);
    CHECK(strcmp(text, PLAIN_DECL) == 0 && rec.patched == 0);
    /* Compressed patch rows inflate, in both the final-block and the sync-flush form. */
    CHECK(read_text(SH_ASSET_MATERIAL, "materials/deflated", text, sizeof text, &rec) == SH_IMGPREVIEW_READ_OK);
    CHECK(strcmp(text, DEFL_DECL) == 0 && rec.usz != rec.csz);
    CHECK(read_text(SH_ASSET_MATERIAL, "materials/synced", text, sizeof text, &rec) == SH_IMGPREVIEW_READ_OK);
    CHECK(strcmp(text, SYNC_DECL) == 0);
    /* The old entry point reads the same bytes. */
    {
        unsigned char *b = NULL; size_t n = 0;
        CHECK(sh_imgpreview_read_payload(SH_ASSET_MATERIAL, "materials/patched", 1024, &b, &n) == 1);
        CHECK(n == sizeof NEW_DECL - 1 && b && memcmp(b, NEW_DECL, n) == 0);
        free(b);
        CHECK(sh_imgpreview_read_payload(SH_ASSET_MATERIAL, "materials/patched", 4, &b, &n) == 0 && !b);
    }
    CHECK(read_text(SH_ASSET_MATERIAL, "materials/patched", text, 4, NULL) == SH_IMGPREVIEW_READ_OK);
    {
        unsigned char *b = NULL; size_t n = 0;
        CHECK(sh_imgpreview_read_record(SH_ASSET_MATERIAL, "materials/patched", 4, &rec, &b, &n) == SH_IMGPREVIEW_READ_TOO_LARGE);
        CHECK(!b && rec.usz == sizeof NEW_DECL - 1);
        CHECK(sh_imgpreview_read_record(SH_ASSET_MATERIAL, "materials/none", 1024, &rec, &b, &n) == SH_IMGPREVIEW_READ_MISSING);
    }

    /* Source preference: a Campaign flag reads the Campaign row even when SnapMap has the name. */
    CHECK(read_text(SH_ASSET_MATERIAL | SH_ASSET_FLAG_CAMPAIGN, "materials/patched", text, sizeof text, &rec) == SH_IMGPREVIEW_READ_OK);
    CHECK(strcmp(text, CAMP_DECL) == 0 && rec.box == 1 && rec.hidden == 1);
    CHECK(read_text(SH_ASSET_MATERIAL | SH_ASSET_FLAG_SNAPMAP, "materials/patched", text, sizeof text, &rec) == SH_IMGPREVIEW_READ_OK);
    CHECK(strcmp(text, NEW_DECL) == 0 && rec.box == 0);
    CHECK(read_text(SH_ASSET_MATERIAL | SH_ASSET_FLAG_SNAPMAP, "materials/campaign_only", text, sizeof text, &rec) == SH_IMGPREVIEW_READ_OK);
    CHECK(rec.box == 1);

    /* Brush models: module pieces leave the listing, other brush models and palette modules stay. */
    char *bm = sh_imgpreview_list(SH_ASSET_BMODEL);
    CHECK(bm && !list_has(bm, "maps/modules/hell/hell_90/hell_90_volume_flight.bmodel"));
    CHECK(bm && list_has(bm, "maps/test/room.bmodel") && list_has(bm, "maps/game/arena.bmodel"));
    sh_iface_text_free(bm);
    char *mods = sh_imgpreview_list(SH_ASSET_MODULE);
    CHECK(mods && list_has(mods, "maps/modules/palettes/mega_blessed/hell/room.bmodel"));
    sh_iface_text_free(mods);
    CHECK(sh_imgpreview_lookup(SH_ASSET_BMODEL, "maps/modules/hell/hell_90/hell_90_volume_flight.bmodel", &rec) == 1);
    CHECK(rec.hidden == 1);

    /* Lights: the material's own atlas image is not listed again; an atlas-only light is, and its
     * qualifier kind lists it alone. A light name resolves to its material first. */
    char *lights = sh_imgpreview_list(SH_ASSET_LIGHT | SH_ASSET_FLAG_SNAPMAP);
    CHECK(lights && list_has(lights, "lights/spot") && list_has(lights, "lights/falloff") && list_count(lights) == 2);
    sh_iface_text_free(lights);
    char *atlas = sh_imgpreview_list(SH_ASSET_LIGHTATLAS);
    CHECK(atlas && list_has(atlas, "lights/falloff") && list_count(atlas) == 1);
    sh_iface_text_free(atlas);
    CHECK(sh_imgpreview_has(SH_ASSET_LIGHT, "lights/spot") && !sh_imgpreview_has(SH_ASSET_LIGHT, "lights/falloff"));
    CHECK(sh_imgpreview_lookup(SH_ASSET_LIGHT, "lights/spot", &rec) && strcmp(rec.type, "material") == 0);
    CHECK(sh_imgpreview_lookup(SH_ASSET_LIGHT, "lights/falloff", &rec) && strcmp(rec.type, "lightatlas") == 0 && rec.patched == 1);

    /* Models: a particle mesh with its own model row is that model; one without is listed, and qualified. */
    char *models = sh_imgpreview_list(SH_ASSET_MODEL);
    CHECK(models && list_has(models, "models/fx/plane.lwo") && list_has(models, "models/fx/only.lwo") && list_count(models) == 2);
    sh_iface_text_free(models);
    char *mesh = sh_imgpreview_list(SH_ASSET_PARTMESH);
    CHECK(mesh && list_has(mesh, "models/fx/only.lwo") && list_count(mesh) == 1);
    sh_iface_text_free(mesh);
    CHECK(sh_imgpreview_lookup(SH_ASSET_MODEL, "models/fx/plane.lwo", &rec) && strcmp(rec.type, "model") == 0);
    CHECK(sh_imgpreview_lookup(SH_ASSET_MODEL, "models/fx/only.lwo", &rec) && strcmp(rec.type, "staticParticleModel") == 0);

    /* Workbench catalogs, merged types included. */
    struct { int kind; const char *name; } cats[] = {
        { SH_ASSET_ENV, "env/hell" }, { SH_ASSET_ICON, "tiles/door" }, { SH_ASSET_ICON, "reticle/shotgun" },
        { SH_ASSET_SYNC, "sync/glory" }, { SH_ASSET_TABLE, "tables/pain" }, { SH_ASSET_GORE, "gore/graph" },
        { SH_ASSET_AI, "factions/demon" }, { SH_ASSET_SKELETON, "af/imp" }, { SH_ASSET_ENCOUNTER, "enc/table" },
        { SH_ASSET_EBOLT | SH_ASSET_FLAG_CAMPAIGN, "ebolt/arc" }
    };
    for (int i = 0; i < (int)(sizeof cats / sizeof cats[0]); ++i) {
        char *l = sh_imgpreview_list(cats[i].kind);
        CHECK(l && list_has(l, cats[i].name));
        sh_iface_text_free(l);
    }
    char *none = sh_imgpreview_list(SH_ASSET_EBOLT | SH_ASSET_FLAG_SNAPMAP);
    CHECK(none && list_count(none) == 0);
    sh_iface_text_free(none);
    CHECK(sh_imgpreview_list(SH_ASSET_COUNT) == NULL);

    /* transsortatlas and file/*.bimage are indexed under SH_ASSET_IMAGE; non-.bimage file rows stay out. */
    {
        char *imgs = sh_imgpreview_list(SH_ASSET_IMAGE | SH_ASSET_FLAG_SNAPMAP);
        CHECK(imgs && list_has(imgs, "textures/particles/smoke_atlas") && list_has(imgs, "env/probes/hall.bimage"));
        CHECK(imgs && !list_has(imgs, "scripts/not_an_image.txt"));
        sh_iface_text_free(imgs);
        CHECK(sh_imgpreview_lookup(SH_ASSET_IMAGE, "textures/particles/smoke_atlas", &rec) &&
              strcmp(rec.type, "transsortatlas") == 0);
        CHECK(sh_imgpreview_lookup(SH_ASSET_IMAGE, "env/probes/hall.bimage", &rec) &&
              strcmp(rec.type, "file") == 0);
    }

    /* Videos: loose .bik and .bk2 files only, by catalog name; nothing else resolves to a path. */
    char *vid = sh_imgpreview_list(SH_ASSET_VIDEO | SH_ASSET_FLAG_SNAPMAP);
    CHECK(vid && list_has(vid, "video/intro/logo.bik") && list_has(vid, "video/intro/load.bk2") && list_count(vid) == 2);
    sh_iface_text_free(vid);
    vid = sh_imgpreview_list(SH_ASSET_VIDEO | SH_ASSET_FLAG_CAMPAIGN);
    CHECK(vid && list_count(vid) == 0);
    sh_iface_text_free(vid);
    {
        wchar_t p[MAX_PATH];
        CHECK(sh_imgpreview_loose_path(SH_ASSET_VIDEO, "VIDEO/intro/LOGO.bik", p, MAX_PATH) == 1);
        CHECK(wcsstr(p, L"\\base\\video\\intro\\logo.bik") != NULL);
        CHECK(GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES);
        CHECK(sh_imgpreview_loose_path(SH_ASSET_VIDEO, "video/intro/load.bk2", p, MAX_PATH) == 1);
        CHECK(wcsstr(p, L"\\base\\video\\intro\\load.bk2") != NULL);
        CHECK(GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES);
        CHECK(sh_imgpreview_loose_path(SH_ASSET_VIDEO, "video/notes.txt", p, MAX_PATH) == 0 && p[0] == 0);
        CHECK(sh_imgpreview_loose_path(SH_ASSET_VIDEO, "video/intro/../../snap_gameresources.index", p, MAX_PATH) == 0);
        CHECK(sh_imgpreview_loose_path(SH_ASSET_MATERIAL, "video/intro/logo.bik", p, MAX_PATH) == 0);
    }
}

static void check_assets_slot(void)
{
    int ok = 0;
    char *out;

    out = slot(SH_ASSETS_DECL_TEXT, SH_ASSET_MATERIAL, "materials/patched", NULL, NULL, NULL, &ok);
    CHECK(ok && out && strstr(out, "\"text\":\"" NEW_DECL "\"") && strstr(out, "\"patched\":true") &&
          strstr(out, "\"source\":\"snapmap\"") && strstr(out, "\"binary\":false"));
    sh_iface_text_free(out);
    out = slot(SH_ASSETS_DECL_TEXT, SH_ASSET_MATERIAL | SH_ASSET_FLAG_CAMPAIGN, "materials/patched", NULL, NULL, NULL, &ok);
    CHECK(ok && out && strstr(out, CAMP_DECL) && strstr(out, "\"source\":\"campaign\""));
    sh_iface_text_free(out);
    out = slot(SH_ASSETS_DECL_TEXT, SH_ASSET_MATERIAL, "materials/latin", NULL, NULL, NULL, &ok);
    CHECK(ok && out && strstr(out, "caf\xc3\xa9") && strstr(out, "\"encoding\":\"latin-1\""));
    sh_iface_text_free(out);
    out = slot(SH_ASSETS_DECL_TEXT, SH_ASSET_MATERIAL, "materials/binary", NULL, NULL, NULL, &ok);
    CHECK(ok && out && strstr(out, "\"binary\":true") && !strstr(out, "\"text\""));
    sh_iface_text_free(out);
    out = slot(SH_ASSETS_DECL_TEXT, SH_ASSET_MATERIAL, "materials/none", NULL, NULL, NULL, &ok);
    CHECK(!ok && out && strcmp(out, "This asset is not in the game's files.") == 0);
    sh_iface_text_free(out);
    out = slot(SH_ASSETS_DECL_TEXT, SH_ASSET_VIDEO, "video/intro/logo.bik", NULL, NULL, NULL, &ok);
    CHECK(ok && out && strstr(out, "\"source\":\"loose\"") && strstr(out, "\"bytes\":4") && strstr(out, "\"binary\":true"));
    sh_iface_text_free(out);
    out = slot(SH_ASSETS_DECL_TEXT, SH_ASSET_MATERIAL | SH_ASSET_FLAG_SNAPMAP | SH_ASSET_FLAG_CAMPAIGN, "materials/plain", NULL, NULL, NULL, &ok);
    CHECK(!ok && out);
    sh_iface_text_free(out);

    out = slot(SH_ASSETS_STAGES, 0, NULL, NULL, NULL, NULL, &ok);
    CHECK(ok && out && strstr(out, "{\"id\":\"core\",\"actions\":[\"info\",\"hex\",\"inherit_context\"]}") &&
          strstr(out, "{\"id\":\"material\",\"actions\":[") &&
          strstr(out, "{\"id\":\"model\",\"actions\":[") && strstr(out, "\"rig_joints\"") &&
          strstr(out, "{\"id\":\"audio\",\"actions\":[") &&
          strstr(out, "{\"id\":\"fx\",\"actions\":[") &&
          strstr(out, "{\"id\":\"env\",\"actions\":[") &&
          strstr(out, "{\"id\":\"media\",\"actions\":[") &&
          strstr(out, "{\"id\":\"gameplay\",\"actions\":["));
    sh_iface_text_free(out);

    out = slot(SH_ASSETS_INSPECT, SH_ASSET_LIGHT, "lights/falloff", "core", "info", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"type\":\"lightatlas\"") && strstr(out, "\"listed\":true"));
    sh_iface_text_free(out);
    out = slot(SH_ASSETS_INSPECT, SH_ASSET_MATERIAL, "materials/plain", "core", "hex", "{\"offset\":2,\"length\":3}", &ok);
    CHECK(ok && out && strstr(out, "\"hex\":\"61 69 6E\"") && strstr(out, "\"offset\":2") && strstr(out, "\"length\":3"));
    sh_iface_text_free(out);
    out = slot(SH_ASSETS_INSPECT, SH_ASSET_MATERIAL, "materials/plain", "core", "hex", "{\"offset\":999}", &ok);
    CHECK(ok && out && strstr(out, "\"length\":0") && strstr(out, "\"hex\":\"\""));
    sh_iface_text_free(out);
    out = slot(SH_ASSETS_INSPECT, SH_ASSET_MATERIAL, "materials/plain", "core", "hex", "[1]", &ok);
    CHECK(!ok && out && strstr(out, "valid JSON object"));
    sh_iface_text_free(out);
    out = slot(SH_ASSETS_INSPECT, SH_ASSET_MATERIAL, "materials/plain", "nostage", "info", NULL, &ok);
    CHECK(!ok && out && strstr(out, "No Workbench stage"));
    sh_iface_text_free(out);
    out = slot(SH_ASSETS_INSPECT, SH_ASSET_MATERIAL, "materials/plain", "material", "info", NULL, &ok);
    CHECK(!ok && out && strstr(out, "has no action"));
    sh_iface_text_free(out);
    out = slot(SH_ASSETS_INSPECT, SH_ASSET_MATERIAL, "", "core", "info", NULL, &ok);
    CHECK(!ok && out && strcmp(out, "Choose an asset first.") == 0);
    sh_iface_text_free(out);
    out = slot(99, 0, NULL, NULL, NULL, NULL, &ok);
    CHECK(!ok && out);
    sh_iface_text_free(out);
}

static void check_fallbacks(void)
{
    char text[256];
    sh_imgpreview_record rec;

    /* No .pindex: the plain index and its pre-patch bytes. */
    write_containers(0, 1, 0);
    sh_imgpreview_shutdown();
    CHECK(read_text(SH_ASSET_MATERIAL, "materials/patched", text, sizeof text, &rec) == SH_IMGPREVIEW_READ_OK);
    CHECK(strcmp(text, OLD_DECL) == 0 && rec.patched == 0 && sh_archive_box_pindex(SH_ARCHIVE_SNAP) == 0);

    /* A .pindex without its .patch cannot be read; the plain index is used. */
    write_containers(1, 0, 0);
    sh_imgpreview_shutdown();
    CHECK(read_text(SH_ASSET_MATERIAL, "materials/patched", text, sizeof text, &rec) == SH_IMGPREVIEW_READ_OK);
    CHECK(strcmp(text, OLD_DECL) == 0 && sh_archive_box_pindex(SH_ARCHIVE_SNAP) == 0);

    /* A row selecting an unknown file rejects the whole .pindex. */
    write_containers(1, 1, 2);
    sh_imgpreview_shutdown();
    CHECK(read_text(SH_ASSET_MATERIAL, "materials/patched", text, sizeof text, &rec) == SH_IMGPREVIEW_READ_OK);
    CHECK(strcmp(text, OLD_DECL) == 0 && sh_archive_box_pindex(SH_ARCHIVE_SNAP) == 0);
    CHECK(read_text(SH_ASSET_MATERIAL, "materials/synced", text, sizeof text, &rec) == SH_IMGPREVIEW_READ_MISSING);

    /* A plain .index row may not select .patch. */
    {
        const row_t bad[] = { { "material", "materials/x", 0, 1, 1, 1 } };
        size_t n = build_index(bad, 1);
        g_recCount = 0;
        CHECK(imgpreview_parse_box_index(0, g_buf, n, 0) == 0 && g_recCount == 0);
        CHECK(imgpreview_parse_box_index(0, g_buf, n, 1) == 1 && g_recCount == 1 && g_rec[0].patch == 1);
        g_recCount = 0;
    }
    sh_imgpreview_shutdown();
}

/* ---- the installed 13954591 archives (read-only) ---- */

typedef struct { char name[256]; int kind; unsigned long long off; unsigned usz, csz; } plain_row;

static unsigned long long test_be64(const unsigned char *p)
{
    unsigned long long v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
    return v;
}

static unsigned char *test_read_index_file(const wchar_t *path, size_t *out_len)
{
    *out_len = 0;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > (64ll << 20)) { CloseHandle(h); return NULL; }
    unsigned char *buf = (unsigned char *)malloc((size_t)sz.QuadPart);
    DWORD got = 0;
    if (!buf || !ReadFile(h, buf, (DWORD)sz.QuadPart, &got, NULL) || got != (DWORD)sz.QuadPart) {
        free(buf); CloseHandle(h); return NULL;
    }
    CloseHandle(h);
    *out_len = (size_t)got;
    return buf;
}

/* An independent reader for the plain .index, the oracle for "patched rows read their patched bytes": its
 * image and clip-model rows (on 13954591 the patch changes image bytes and clip-model sizes; patched
 * materials are byte-identical). */
static plain_row *read_plain_rows(const wchar_t *path, int *count)
{
    size_t len = 0;
    unsigned char *d = test_read_index_file(path, &len);
    plain_row *rows = NULL;
    int n = 0, cap = 0;
    *count = 0;
    if (!d) return NULL;
    unsigned total = be32(d + 0x20);
    size_t o = 0x24;
    for (unsigned i = 0; i < total && o + 4 <= len; ++i) {
        o += 4;
        unsigned l[3]; const unsigned char *f[3];
        for (int k = 0; k < 3; ++k) { l[k] = le32(d + o); o += 4; f[k] = d + o; o += l[k]; }
        if (o + 21 > len) break;
        int kind = (l[0] == 5 && memcmp(f[0], "image", 5) == 0) ? SH_ASSET_IMAGE :
                   (l[0] == 2 && memcmp(f[0], "cm", 2) == 0) ? SH_ASSET_CLIPMODEL : -1;
        if (kind >= 0 && l[1] < 256) {
            if (n == cap) { cap = cap ? cap * 2 : 4096; rows = (plain_row *)realloc(rows, (size_t)cap * sizeof *rows); }
            memcpy(rows[n].name, f[1], l[1]); rows[n].name[l[1]] = 0;
            rows[n].kind = kind;
            rows[n].off = test_be64(d + o); rows[n].usz = be32(d + o + 8); rows[n].csz = be32(d + o + 12);
            n++;
        }
        o += 21;
    }
    free(d);
    *count = n;
    return rows;
}

static unsigned char *read_at(HANDLE h, unsigned long long off, unsigned csz, unsigned usz)
{
    LARGE_INTEGER li; li.QuadPart = (LONGLONG)off;
    unsigned char *raw = (unsigned char *)malloc(csz ? csz : 1), *out = NULL;
    DWORD got = 0;
    if (!raw || !SetFilePointerEx(h, li, NULL, FILE_BEGIN) || !ReadFile(h, raw, csz, &got, NULL) || got != csz) {
        free(raw); return NULL;
    }
    if (csz == usz) return raw;
    out = (unsigned char *)malloc(usz);
    if (out && sh_inflate_raw(raw, csz, out, usz) != usz) { free(out); out = NULL; }
    free(raw);
    return out;
}

static void check_installed(const char *doom)
{
    _snwprintf_s(g_root, MAX_PATH, _TRUNCATE, L"%hs", doom);
    wchar_t probe[MAX_PATH];
    _snwprintf_s(probe, MAX_PATH, _TRUNCATE, L"%ls\\base\\snap_gameresources.pindex", g_root);
    if (GetFileAttributesW(probe) == INVALID_FILE_ATTRIBUTES) {
        printf("installed archives: skipped (no .pindex under %s\\base)\n", doom);
        return;
    }
    sh_imgpreview_shutdown();
    ULONGLONG started = GetTickCount64();
    char *mods = sh_imgpreview_list(SH_ASSET_MODULE);
    CHECK(mods != NULL);
    sh_iface_text_free(mods);
    CHECK(sh_archive_box_pindex(SH_ARCHIVE_SNAP) == 1 && sh_archive_box_pindex(SH_ARCHIVE_CAMPAIGN) == 1 &&
          sh_archive_handle(SH_ARCHIVE_SNAP, 1) != INVALID_HANDLE_VALUE &&
          sh_archive_handle(SH_ARCHIVE_CAMPAIGN, 1) != INVALID_HANDLE_VALUE);

    /* Every patched row reads and decodes to its recorded size. */
    int patched = 0, compressed = 0, bad = 0;
    unsigned long long bytes = 0;
    for (int i = 0; i < g_recCount; ++i) {
        const rec_t *r = &g_rec[i];
        if (!r->patch || !r->usz || r->kind == SH_ASSET_LIGHT || r->usz > SH_ASSETS_READ_MAX) continue;
        size_t n = 0;
        unsigned char *b = read_payload(r, &n);
        patched++;
        compressed += r->csz != r->usz;
        if (!b || n != r->usz) { bad++; if (bad < 5) fprintf(stderr, "patched row failed: %s\n", r->name); }
        bytes += n;
        free(b);
    }
    CHECK(patched > 1000 && bad == 0);

    /* Patched rows whose bytes differ from the .index original: the catalog returns the patched bytes. */
    int compared = 0, differ = 0;
    static const wchar_t *stems[2] = { L"snap_gameresources", L"gameresources" };
    for (int b = 0; b < 2; ++b) {
        int plainCount = 0;
        wchar_t idx[MAX_PATH];
        _snwprintf_s(idx, MAX_PATH, _TRUNCATE, L"%ls\\base\\%ls.index", g_root, stems[b]);
        plain_row *plain = read_plain_rows(idx, &plainCount);
        CHECK(plain && plainCount > 1000);
        for (int i = 0; plain && i < plainCount && compared < 800 && differ < 40; ++i) {
            const rec_t *r = find_rec_box(plain[i].name, plain[i].kind, b);
            if (!r || !r->patch || plain[i].usz > (16u << 20) || r->usz > (16u << 20)) continue;
            unsigned char *before = read_at(sh_archive_handle((uint8_t)b, 0), plain[i].off, plain[i].csz, plain[i].usz);
            unsigned char *after = NULL;
            size_t n = 0;
            sh_imgpreview_record rec;
            int got = sh_imgpreview_read_record(plain[i].kind | (b ? SH_ASSET_FLAG_CAMPAIGN : SH_ASSET_FLAG_SNAPMAP),
                                                plain[i].name, SH_ASSETS_READ_MAX, &rec, &after, &n);
            CHECK(before != NULL && got == SH_IMGPREVIEW_READ_OK && rec.patched == 1 && rec.box == b && n == r->usz);
            if (!(before != NULL && got == SH_IMGPREVIEW_READ_OK && rec.patched == 1 && rec.box == b && n == r->usz))
                fprintf(stderr, "  row %s: before=%d got=%d patched=%d box=%d n=%u usz=%u plain usz=%u csz=%u\n",
                        plain[i].name, before != NULL, got, rec.patched, rec.box, (unsigned)n, r->usz, plain[i].usz, plain[i].csz);
            if (before && after && (n != plain[i].usz || memcmp(before, after, n) != 0)) differ++;
            compared++;
            free(before); free(after);
        }
        free(plain);
    }
    CHECK(compared > 0 && differ >= 10);

    /* The atlas-only light that motivated the qualifier, and a lightatlas image's bimage magic. */
    {
        unsigned char *b = NULL; size_t n = 0;
        sh_imgpreview_record rec;
        CHECK(sh_imgpreview_read_record(SH_ASSET_LIGHT, "lights/falloff_exponential", 1u << 20, &rec, &b, &n) == SH_IMGPREVIEW_READ_OK);
        CHECK(rec.patched == 1 && strcmp(rec.type, "lightatlas") == 0 && n > 8 && b && memcmp(b + 4, "\x07MIB", 4) == 0);
        free(b);
    }
    char *bm = sh_imgpreview_list(SH_ASSET_BMODEL | SH_ASSET_FLAG_SNAPMAP);
    int bmSnap = list_count(bm);
    CHECK(bm && bmSnap < 50 && !strstr(bm, "maps/modules/"));
    sh_iface_text_free(bm);
    char *lt = sh_imgpreview_list(SH_ASSET_LIGHTATLAS), *pm = sh_imgpreview_list(SH_ASSET_PARTMESH);
    char *vid = sh_imgpreview_list(SH_ASSET_VIDEO | SH_ASSET_FLAG_SNAPMAP);
    CHECK(list_count(lt) > 20 && list_count(pm) > 20 && list_count(vid) > 0);
    printf("installed archives: %d records; %d patched rows (%d compressed, %llu bytes) read, %d failed; "
           "%d patched image/clip rows compared with their .index bytes, %d differ; %d SnapMap brush models; %d atlas-only lights; "
           "%d particle meshes; %d videos; %llu ms\n",
           g_recCount, patched, compressed, bytes, bad, compared, differ, bmSnap, list_count(lt), list_count(pm),
           list_count(vid), (unsigned long long)(GetTickCount64() - started));
    sh_iface_text_free(lt); sh_iface_text_free(pm); sh_iface_text_free(vid);
    sh_imgpreview_shutdown();
}

int main(int argc, char **argv)
{
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf_s(g_root, MAX_PATH, _TRUNCATE, L"%lsimgpx-%lu", tmp, GetCurrentProcessId());
    CreateDirectoryW(g_root, NULL);
    make_dirs();

    check_pindex_catalog();
    check_assets_slot();
    check_fallbacks();
    sh_imgpreview_shutdown();

    /* Remove the fixture tree. */
    {
        const wchar_t *leaves[] = { L"snap_gameresources.resources", L"snap_gameresources.patch",
            L"snap_gameresources.pindex", L"snap_gameresources.index", L"gameresources.resources",
            L"gameresources.index", L"video\\intro\\logo.bik", L"video\\intro\\load.bk2", L"video\\notes.txt" };
        wchar_t p[MAX_PATH];
        for (int i = 0; i < (int)(sizeof leaves / sizeof leaves[0]); ++i) remove_file(leaves[i]);
        _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base\\video\\intro", g_root); RemoveDirectoryW(p);
        _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base\\video", g_root);        RemoveDirectoryW(p);
        _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base", g_root);               RemoveDirectoryW(p);
        RemoveDirectoryW(g_root);
    }

    for (int i = 1; i < argc; ++i)
        if (strncmp(argv[i], "doom=", 5) == 0) check_installed(argv[i] + 5);
        else if (strcmp(argv[i], "nodoom") == 0) printf("installed archives: skipped (no -Doom)\n");

    if (failures) {
        fprintf(stderr, "imgpreview_pindex_test: %d failure(s)\n", failures);
        return 1;
    }
    puts("imgpreview_pindex_test: OK");
    return 0;
}
