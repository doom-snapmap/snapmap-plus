/* modstock_test -- stock pointers (the "stock" file kind) end to end over synthetic installs: the bridge,
 * the builder, the store and its client, the campaign-only closure and serving. A measurement over the real
 * store runs only when SH_MODSTOCK_DATA names a mods store (the install is SH_MODSTOCK_DOOM). */
#include "heap_out.h"
#include "../src/backend/config_json.h"
#include "../src/backend/modauthor.h"
#include "../src/backend/modnet.h"
#include "../src/backend/modlibrary.h"
#include "../src/backend/modserve.h"
#include "../src/backend/modstock.h"
#include "../src/backend/modunit.h"
#include "../src/backend/modmanifest.h"
#include "mod_test_util.h"
#include "mod_stock_fixture.h"

static int g_failed, g_checks;
#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)
#define CHECK_CAUSE(b, needle) do {                                                    \
    g_checks++;                                                                        \
    if (!strstr(sh_mb_first_cause(&(b)), (needle))) {                                          \
        fprintf(stderr, "%s:%d: first cause '%s' lacks '%s'\n", __FILE__, __LINE__,    \
                sh_mb_first_cause(&(b)), (needle));                                            \
        g_failed++;                                                                    \
    }                                                                                  \
} while (0)

static char g_log[256 * 1024];
static size_t g_log_n;
void backend_log(const char *line)
{
    size_t n = line ? strlen(line) : 0;
    if (n && g_log_n + n + 2 < sizeof g_log) { memcpy(g_log + g_log_n, line, n); g_log_n += n; g_log[g_log_n++] = '\n'; g_log[g_log_n] = 0; }
}

#define P_DECL  "generated/decls/entitydef/monster/stock_a.decl"
#define P_IMAGE "generated/image/stock/b.bimage"
#define P_ANIM  "cooked/anim/stock/c.bmd6anim"
#define P_TOME  "maps/game/x/world.tome"
#define P_LOOSE "generated/cm/loose.bcm"
#define P_PAGES "virtualtextures/t/v.pages"

static const char DECL_A[] = "{\r\n}\r\n";
static unsigned char IMG_B[300], IMG_B2[300], IMG_B3[300], ANIM_C[180], TOME_T[90], LOOSE_L[70], PAGES_P[120], OWN[40];

static void hex_of(const void *p, size_t n, char out[65]) { sh_mb_sha256_hex(p, n, out); }

static void make_installs(const char *d1, const char *d2)
{
    size_t i;
    for (i = 0; i < sizeof IMG_B; i++) { IMG_B[i] = (unsigned char)(i * 7 + 1); IMG_B2[i] = (unsigned char)(i * 11 + 3); IMG_B3[i] = (unsigned char)(i * 13 + 5); }
    for (i = 0; i < sizeof ANIM_C; i++) ANIM_C[i] = (unsigned char)(i * 3 + 9);
    for (i = 0; i < sizeof TOME_T; i++) TOME_T[i] = (unsigned char)(255 - i);
    for (i = 0; i < sizeof LOOSE_L; i++) LOOSE_L[i] = (unsigned char)(i ^ 0x5a);
    for (i = 0; i < sizeof PAGES_P; i++) PAGES_P[i] = (unsigned char)(i ^ 0xa5);
    for (i = 0; i < sizeof OWN; i++) OWN[i] = (unsigned char)(i + 100);
    {
        entry g[] = {
            { P_DECL,  (const unsigned char *)DECL_A, sizeof DECL_A - 1, 0, 0 },
            { P_IMAGE, IMG_B, sizeof IMG_B, 0, 1 },
            { P_ANIM,  ANIM_C, sizeof ANIM_C, 1, 1 },
            { P_TOME,  TOME_T, sizeof TOME_T, 1, 0 },
        };
        entry s[] = { { P_IMAGE, IMG_B2, sizeof IMG_B2, 0, 0 } };
        write_container(d1, "gameresources", g, 4);
        write_container(d1, "snap_gameresources", s, 1);
    }
    put_rel(d1, "base\\" P_LOOSE, LOOSE_L, sizeof LOOSE_L);
    put_rel(d1, P_PAGES, PAGES_P, sizeof PAGES_P);
    {
        /* Another revision: the decl is gone and the image has other bytes. */
        entry g[] = {
            { P_IMAGE, IMG_B3, sizeof IMG_B3, 0, 1 },
            { P_ANIM,  ANIM_C, sizeof ANIM_C, 1, 1 },
            { P_TOME,  TOME_T, sizeof TOME_T, 1, 0 },
        };
        write_container(d2, "gameresources", g, 3);
    }
}

static void test_bridge(const char *d1)
{
    char src[HO_TEXT + 1], h[65], got[65];
    unsigned long long size = 0;
    unsigned char *bytes = NULL;
    size_t len = 0;
    sh_modstock_stats ss;

    sh_modstock_set_install(d1);
    hex_of(IMG_B, sizeof IMG_B, h);
    CHECK(HO(src, sh_modstock_match(P_IMAGE, sizeof IMG_B, h, NULL, 0, HO_P(0))) == SH_MB_STOCK_OK && !strcmp(src, P_IMAGE));
    /* A renamed copy: same size and extension elsewhere. */
    CHECK(HO(src, sh_modstock_match("generated/image/mods/tstock00/b_copy.bimage", sizeof IMG_B, h, NULL, 0, HO_P(0))) == SH_MB_STOCK_OK &&
          !strcmp(src, P_IMAGE));
    /* The other container's bytes at the same path. */
    hex_of(IMG_B2, sizeof IMG_B2, h);
    CHECK(HO(src, sh_modstock_match(P_IMAGE, sizeof IMG_B2, h, NULL, 0, HO_P(0))) == SH_MB_STOCK_OK && !strcmp(src, P_IMAGE));
    /* The .patch store, inflated. */
    hex_of(ANIM_C, sizeof ANIM_C, h);
    CHECK(HO(src, sh_modstock_match(P_ANIM, sizeof ANIM_C, h, NULL, 0, HO_P(0))) == SH_MB_STOCK_OK);
    CHECK(sh_modstock_read(P_ANIM, h, &bytes, &len) == SH_MB_STOCK_OK && len == sizeof ANIM_C && !memcmp(bytes, ANIM_C, len));
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    /* Loose files under base\ and the install root. */
    hex_of(LOOSE_L, sizeof LOOSE_L, h);
    CHECK(HO(src, sh_modstock_match(P_LOOSE, sizeof LOOSE_L, h, NULL, 0, HO_P(0))) == SH_MB_STOCK_OK && !strcmp(src, P_LOOSE));
    hex_of(PAGES_P, sizeof PAGES_P, h);
    CHECK(sh_modstock_verify(P_PAGES, h, &size) == SH_MB_STOCK_OK && size == sizeof PAGES_P);
    CHECK(sh_modstock_read(P_PAGES, h, &bytes, &len) == SH_MB_STOCK_OK && len == sizeof PAGES_P);
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    /* Content no entry holds. */
    hex_of(OWN, sizeof OWN, h);
    CHECK(HO(src, sh_modstock_match("generated/image/mods/tstock00/own.bimage", sizeof OWN, h, NULL, 0, HO_P(0))) == SH_MB_STOCK_ABSENT);
    /* identify takes SnapMap's own container first. */
    CHECK(sh_modstock_identify(P_IMAGE, got, &size) == SH_MB_STOCK_OK && size == sizeof IMG_B2);
    hex_of(IMG_B2, sizeof IMG_B2, h);
    CHECK(!strcmp(got, h));
    hex_of(IMG_B, sizeof IMG_B, h);
    CHECK(sh_modstock_verify(P_IMAGE, h, &size) == SH_MB_STOCK_OK);
    CHECK(sh_modstock_verify(P_IMAGE, "0000000000000000000000000000000000000000000000000000000000000000", NULL) == SH_MB_STOCK_MISMATCH);
    CHECK(sh_modstock_verify("generated/image/stock/none.bimage", h, NULL) == SH_MB_STOCK_ABSENT);
    CHECK(sh_modstock_exists(P_TOME) == 1 && sh_modstock_exists(P_PAGES) == 1 && sh_modstock_exists("x/y.decl") == 0);
    CHECK(sh_modstock_read(P_IMAGE, h, &bytes, &len) == SH_MB_STOCK_OK && len == sizeof IMG_B && !memcmp(bytes, IMG_B, len));
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    sh_modstock_get_stats(&ss);
    CHECK(ss.loaded == 1 && ss.rows == 5 && ss.reads >= 3);
    /* Which part of the install holds a source (the Files view's game files):
     * one archive by name, a name both hold decided by the bytes, a loose file. */
    {
        char where[32];
        CHECK(sh_modstock_container(P_ANIM, NULL, where, sizeof where) == SH_MB_STOCK_OK && !strcmp(where, "gameresources"));
        hex_of(IMG_B2, sizeof IMG_B2, h);
        CHECK(sh_modstock_container(P_IMAGE, h, where, sizeof where) == SH_MB_STOCK_OK && !strcmp(where, "snap_gameresources"));
        hex_of(IMG_B, sizeof IMG_B, h);
        CHECK(sh_modstock_container(P_IMAGE, h, where, sizeof where) == SH_MB_STOCK_OK && !strcmp(where, "gameresources"));
        CHECK(sh_modstock_container(P_LOOSE, NULL, where, sizeof where) == SH_MB_STOCK_OK && !strcmp(where, "loose"));
        CHECK(sh_modstock_container("x/none.decl", NULL, where, sizeof where) == SH_MB_STOCK_ABSENT && !where[0]);
        sh_modstock_register();
        CHECK(sh_mb_stock_container(P_ANIM, NULL, where, sizeof where) && !strcmp(where, "gameresources"));
    }

    /* No installed index: unavailable, never "absent". */
    {
        char empty[MAX_PATH * 2];
        _snprintf_s(empty, sizeof empty, _TRUNCATE, "%s\\..\\nothing-here", d1);
        sh_modstock_set_install(empty);
        CHECK(HO(src, sh_modstock_match(P_IMAGE, sizeof IMG_B, h, NULL, 0, HO_P(0))) == SH_MB_STOCK_UNAVAILABLE);
        CHECK(sh_modstock_exists(P_IMAGE) == -1);
        sh_modstock_get_stats(&ss);
        CHECK(ss.loaded == -1 && ss.cause[0]);
    }
    sh_modstock_set_install(d1);
}

static int stock_exists(void *ctx, const char *request) { (void)ctx; return sh_modstock_exists(request); }
static const sh_mb_resolver RESOLVER = { stock_exists, NULL };

static const sh_mb_file *find(const sh_mb_bundle *b, const char *request)
{
    size_t i;
    for (i = 0; i < b->file_count; i++) if (!strcmp(b->files[i].request, request)) return &b->files[i];
    return NULL;
}

#define REQ_COPY  "generated/image/mods/tstock00/b_copy.bimage"
#define REQ_OWN   "generated/image/mods/tstock00/own.bimage"
#define REQ_TOME  "maps/mods/tstock00/world.tome"
#define SALT_STOCK "tstock00"

/* Where a mod folder holds the file of the engine request `request`: its author path (modauthor.h). */
static char *author_rel(const char *salt, const char *request)
{
    char *at = sh_ma_path(salt, request), *c;
    for (c = at; c && *c; c++) if (*c == '/') *c = '\\';
    return at;
}
static void put_req(const char *dir, const char *salt, const char *request, const void *p, size_t n)
{
    char *at = author_rel(salt, request);
    if (at) put_rel(dir, at, p, n);
    free(at);
}
static void del_req(const char *dir, const char *salt, const char *request)
{
    char *at = author_rel(salt, request);
    if (at) mt_delete(dir, at);
    free(at);
}

static void make_mod(const char *dir, const char *extra_json)
{
    char desc[1024];
    _snprintf_s(desc, sizeof desc, _TRUNCATE,
                "{\"name\":\"Stock test\"%s,\"snapmap-plus\":{\"format\":2,\"salt\":\"" SALT_STOCK "\"}}",
                extra_json ? extra_json : "");
    mt_write(dir, "mod.json", desc);
    put_req(dir, SALT_STOCK, P_IMAGE, IMG_B, sizeof IMG_B);
    put_req(dir, SALT_STOCK, REQ_COPY, IMG_B, sizeof IMG_B);
    put_req(dir, SALT_STOCK, REQ_OWN, OWN, sizeof OWN);
}

static void test_builder(const char *tmp)
{
    char dir[MAX_PATH * 2], h[65], json[512], cause[HO_TEXT];
    sh_mb_bundle b, back;
    const sh_mb_file *f;

    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\mod1", tmp);
    make_mod(dir, NULL);
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b));
    if (b.errors) fprintf(stderr, "  build refused: %s\n", sh_mb_first_cause(&b));
    CHECK(b.file_count == 3 && b.stock_count == 2 && b.total_size == sizeof OWN);
    CHECK(b.stock_bytes == sizeof IMG_B * 2);
    f = find(&b, REQ_COPY);
    CHECK(f && f->stock && f->stock_source && !strcmp(f->stock_source, P_IMAGE));
    /* The installed bytes at the game's own name are a surface, not a shadow. */
    f = find(&b, P_IMAGE);
    CHECK(f && f->stock && !f->shadowed && f->cls == SH_MB_CLASS_SURFACE && b.shadow_count == 0);
    f = find(&b, REQ_COPY);
    CHECK(f && f->cls == SH_MB_CLASS_BORROW);
    CHECK(b.classes.surfaces == 1 && b.classes.borrows == 1 && b.classes.adds == 1);
    f = find(&b, REQ_OWN);
    CHECK(f && !f->stock);
    /* Canonical form: a pointer has stock and neither blob nor size. */
    hex_of(IMG_B, sizeof IMG_B, h);
    _snprintf_s(json, sizeof json, _TRUNCATE, "\"request\":\"%s\",\"stock\":{\"sha256\":\"%s\",\"source\":\"%s\"}}", REQ_COPY, h, P_IMAGE);
    CHECK(b.canonical && strstr(b.canonical, json));
    CHECK(strstr(b.canonical, "{\"needs\":[],\"path\":\"images/b_copy.bimage\"") != NULL);
    CHECK(strstr(b.canonical, "\"stock\":{\"sha256\"") && !strstr(b.canonical, "\"descriptor\""));
    CHECK(HO(cause, sh_mb_write(&b, dir, HO_P(0))));
    {
        char path[MAX_PATH * 2];
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\mod.json", dir);
        CHECK(sh_mb_load(path, &back));
        CHECK(!strcmp(back.hash, b.hash) && back.stock_count == 2 && back.total_size == sizeof OWN);
        sh_mb_free(&back);
    }
    {
        /* A rebuild of the same content keeps its hash. */
        char h1[65];
        strcpy_s(h1, sizeof h1, b.hash);
        sh_mb_free(&b);
        CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && !strcmp(b.hash, h1));
        sh_mb_free(&b);
    }

    /* Refusals. The author's "stock" object is refused. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\mod2", tmp);
    make_mod(dir, ",\"stock\":{\"" REQ_OWN "\":{\"source\":\"" P_IMAGE "\"}}");
    CHECK(!sh_mb_build(dir, NULL, &RESOLVER, &b));
    CHECK_CAUSE(b, SH_MB_EARLIER);
    sh_mb_free(&b);

    /* Without a reader nothing becomes a pointer: the files at game names
     * are then carried replacements. */
    sh_mb_set_stock_ops(NULL);
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\mod7", tmp);
    make_mod(dir, NULL);
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.stock_count == 0 && b.total_size == sizeof IMG_B * 2 + sizeof OWN);
    CHECK(b.canonical && !strstr(b.canonical, "\"stock\""));
    sh_mb_free(&b);
    sh_modstock_register();
}

/* A third install (D3): 100 rows of one image size and extension before the one a copy equals (more than the
 * 64 candidates the matcher considers), a name both archives hold with other bytes, an md6 collision model
 * only under generated/model/, and a stock md6Def naming a clip no archive holds. */

#define D3_MANY      100
#define D3_LATE      "generated/image/z/late.bimage"
#define D3_TWO       "generated/image/two/v.bimage"
#define D3_COLLISION "generated/model/md6/m/collision/c.bmodel"
#define D3_MD6       "generated/decls/md6def/m/x.md6.decl"
static const char MD6_STOCK[] = "{\r\n\tanim \"md6/m/dead.md6anim\" {\r\n\t}\r\n}\r\n";
static unsigned char D3_IMG[D3_MANY][300], LATE_B[300], TWO_SNAP[300], TWO_CAMP[300], COLL_B[64];
static char D3_NAMES[D3_MANY][64];

static void make_install3(const char *d3)
{
    entry g[D3_MANY + 4], s[1];
    int i, k;
    for (i = 0; i < D3_MANY; i++) {
        for (k = 0; k < 300; k++) D3_IMG[i][k] = (unsigned char)(k * 5 + i * 17 + 2);
        _snprintf_s(D3_NAMES[i], sizeof D3_NAMES[i], _TRUNCATE, "generated/image/a/%03d.bimage", i);
        g[i].path = D3_NAMES[i]; g[i].bytes = D3_IMG[i]; g[i].n = 300; g[i].patch = 0; g[i].deflate = 0;
    }
    for (k = 0; k < 300; k++) { LATE_B[k] = (unsigned char)(k ^ 0x3c); TWO_SNAP[k] = (unsigned char)(k * 9 + 4); TWO_CAMP[k] = (unsigned char)(k * 19 + 6); }
    for (k = 0; k < 64; k++) COLL_B[k] = (unsigned char)(k + 33);
    g[D3_MANY].path = D3_LATE;           g[D3_MANY].bytes = LATE_B;      g[D3_MANY].n = 300;
    g[D3_MANY + 1].path = D3_TWO;        g[D3_MANY + 1].bytes = TWO_CAMP; g[D3_MANY + 1].n = 300;
    g[D3_MANY + 2].path = D3_COLLISION;  g[D3_MANY + 2].bytes = COLL_B;   g[D3_MANY + 2].n = sizeof COLL_B;
    g[D3_MANY + 3].path = D3_MD6;        g[D3_MANY + 3].bytes = (const unsigned char *)MD6_STOCK; g[D3_MANY + 3].n = sizeof MD6_STOCK - 1;
    for (i = D3_MANY; i < D3_MANY + 4; i++) { g[i].patch = 0; g[i].deflate = 0; }
    s[0].path = D3_TWO; s[0].bytes = TWO_SNAP; s[0].n = 300; s[0].patch = 0; s[0].deflate = 0;
    write_container(d3, "gameresources", g, D3_MANY + 4);
    write_container(d3, "snap_gameresources", s, 1);
}

static void l1c_mod(const char *dir, const char *rel, const char *text)
{
    mt_write(dir, "mod.json", "{\"snapmap-plus\":{\"format\":2,\"salt\":\"tl1c0000\"},\"name\":\"L1c test\"}");
    mt_write(dir, rel, text);
}

static void test_renamed_names_dead(const char *tmp)
{
    char d3[MAX_PATH * 2], dir[MAX_PATH * 2], src[HO_TEXT + 1], h[65], cut[HO_TEXT + 1];
    unsigned long long size = 0;
    sh_mb_bundle b;
    const sh_mb_file *f;

    /* The key cut, both spellings, wherever a path segment starts. */
    CHECK(HOS(cut, sh_mb_strip_key("generated/image/mods/olivia_pierce_complete/models/a.bimage")) &&
          !strcmp(cut, "generated/image/models/a.bimage"));
    CHECK(HOS(cut, sh_mb_strip_key("generated/decls/md6def/mods/olivia-pierce-complete/zion/x.md6.decl")) &&
          !strcmp(cut, "generated/decls/md6def/zion/x.md6.decl"));
    CHECK(HOS(cut, sh_mb_strip_key("md6/mods/local.hell_guard/characters/A.lwo")) && !strcmp(cut, "md6/characters/a.lwo"));
    CHECK(HOS(cut, sh_mb_strip_key("mods/k/x.decl")) && !strcmp(cut, "x.decl"));
    CHECK(!HOS(cut, sh_mb_strip_key("generated/image/godmods/k/x.bimage")));
    CHECK(!HOS(cut, sh_mb_strip_key("generated/image/mods/x.bimage")));
    CHECK(!HOS(cut, sh_mb_strip_key("generated/image/stock/b.bimage")));

    _snprintf_s(d3, sizeof d3, _TRUNCATE, "%s\\d3", tmp);
    make_install3(d3);
    sh_modstock_set_install(d3);
    /* A renamed copy past 64 same-size candidates is found (budget only). */
    hex_of(LATE_B, sizeof LATE_B, h);
    CHECK(HO(src, sh_modstock_match("generated/image/mods/tl1c0000/q/elsewhere.bimage", 300, h, NULL, 0, HO_P(0))) == SH_MB_STOCK_OK &&
          !strcmp(src, D3_LATE));
    /* The de-namespaced path is tried first, under either key spelling. */
    CHECK(HO(src, sh_modstock_match("generated/image/mods/tl1c0000/z/late.bimage", 300, h, NULL, 0, HO_P(0))) == SH_MB_STOCK_OK &&
          !strcmp(src, D3_LATE));
    /* A name both archives hold with other bytes: the variant whose bytes the
     * copy has is the one named, whichever archive holds it. */
    hex_of(TWO_CAMP, sizeof TWO_CAMP, h);
    CHECK(HO(src, sh_modstock_match("generated/image/mods/tl1c0000/two/v.bimage", 300, h, NULL, 0, HO_P(0))) == SH_MB_STOCK_OK &&
          !strcmp(src, D3_TWO) && sh_modstock_verify(src, h, &size) == SH_MB_STOCK_OK && size == 300);
    hex_of(TWO_SNAP, sizeof TWO_SNAP, h);
    CHECK(HO(src, sh_modstock_match("generated/image/mods/tl1c0000/two/v.bimage", 300, h, NULL, 0, HO_P(0))) == SH_MB_STOCK_OK &&
          !strcmp(src, D3_TWO));
    /* Bytes no row holds stay absent, and the source is left empty. */
    hex_of(D3_IMG[0], 299, h);
    CHECK(HO(src, sh_modstock_match("generated/image/mods/tl1c0000/a/000.bimage", 300, h, NULL, 0, HO_P(0))) == SH_MB_STOCK_ABSENT && !src[0]);

    /* An md6 collision model name resolves to generated/model/, as the game ships it. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\l1c1", tmp);
    l1c_mod(dir, "entities\\death.decl",
            "{\r\n\tedit = {\r\n\t\trenderModelInfo = {\r\n\t\t\tmodel = \"md6/m/collision/c.lwo\";\r\n\t\t}\r\n\t}\r\n}\r\n");
    /* Only the campaign archive holds it, so it is brought along. */
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0 && b.needs.local == 1 && b.needs.unresolved == 0);
    if (b.errors) fprintf(stderr, "  collision model: %s\n", sh_mb_first_cause(&b));
    f = find(&b, D3_COLLISION);
    CHECK(f && f->stock && f->closure && b.stock_count == 1);
    sh_mb_free(&b);

    /* A copied stock md6Def keeping a clip no archive holds: a warning naming
     * the stock decl, not an error. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\l1c2", tmp);
    l1c_mod(dir, "meshes\\m\\x.md6.decl",
            "{\r\n\tanim \"md6/m/dead.md6anim\" {\r\n\t\t// namespaced copy\r\n\t}\r\n}\r\n");
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0 && b.warnings == 1 && b.needs.unresolved == 1);
    CHECK(strstr(b.first_warning, "names anim md6/m/dead.md6anim, which no archive holds; the game's own " D3_MD6
                                  " names it too") != NULL);
    f = find(&b, "generated/decls/md6def/mods/tl1c0000/m/x.md6.decl");
    CHECK(f && !f->stock && f->cls == SH_MB_CLASS_ADD);
    sh_mb_free(&b);
    /* The same text byte for byte under another stem is a borrow: its text is
     * the game's, and the warning names its source. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\l1c3", tmp);
    l1c_mod(dir, "meshes\\other.md6.decl", MD6_STOCK);
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0 && b.warnings == 1 && b.stock_count == 1);
    CHECK(strstr(b.first_warning, "the game's own " D3_MD6 " names it too") != NULL);
    sh_mb_free(&b);
    /* A dead name only the mod introduces stays an error. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\l1c4", tmp);
    l1c_mod(dir, "meshes\\m\\x.md6.decl",
            "{\r\n\tanim \"md6/m/dead.md6anim\" {\r\n\t}\r\n\tanim \"md6/m/mine.md6anim\" {\r\n\t}\r\n}\r\n");
    CHECK(!sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 1 && b.warnings == 1);
    CHECK_CAUSE(b, "needs anim md6/m/mine.md6anim, which resolves to nothing");
    sh_mb_free(&b);
    /* With no stock decl of that stem, a dead clip is the mod's own: an error. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\l1c5", tmp);
    l1c_mod(dir, "meshes\\m\\y.md6.decl",
            "{\r\n\tanim \"md6/m/dead.md6anim\" {\r\n\t\t// not a copy of y\r\n\t}\r\n}\r\n");
    CHECK(!sh_mb_build(dir, NULL, &RESOLVER, &b));
    CHECK_CAUSE(b, "needs anim md6/m/dead.md6anim, which resolves to nothing");
    sh_mb_free(&b);
}

/* A fourth install (D4): an md6Def, its mesh and skeleton only in gameresources (the campaign archive SnapMap
 * never loads), an image only in snap_gameresources and one both archives hold. */

#define K_MD6    "generated/decls/md6def/k/wall.md6.decl"
#define K_MESH   "generated/basemodel/k/wall.bmd6model"
#define K_SKL    "generated/skeleton/k/wall.bmd6skl"
#define K_SNAP   "generated/image/k/snap.bimage"
#define K_BOTH   "generated/image/k/both.bimage"
#define K_WEB    "decls\\animweb\\station.decl"
static const char K_MD6_TEXT[] = "{\r\n\tmesh = \"k/wall.md6mesh\";\r\n\tskeleton = \"k/wall.md6skl\";\r\n"
                                 "\tanim \"k/gone.md6anim\" {\r\n\t}\r\n}\r\n";
/* The engine's own animWeb form, as designsystems/med_station_heal holds it. */
static const char K_WEB_TEXT[] = "{\r\n\tprops {\r\n\t\tmodelInfos {\r\n\t\t\t\"k/wall.md6\" \"\"\r\n\t\t}\r\n\t}\r\n}\r\n";
static unsigned char K_MESH_B[90], K_SKL_B[70], K_SNAP_B[50], K_BOTH_S[60], K_BOTH_G[60];

static void make_install4(const char *d4)
{
    size_t k;
    for (k = 0; k < sizeof K_MESH_B; k++) K_MESH_B[k] = (unsigned char)(k * 3 + 1);
    for (k = 0; k < sizeof K_SKL_B; k++) K_SKL_B[k] = (unsigned char)(k * 5 + 2);
    for (k = 0; k < sizeof K_SNAP_B; k++) K_SNAP_B[k] = (unsigned char)(k * 7 + 3);
    for (k = 0; k < sizeof K_BOTH_S; k++) { K_BOTH_S[k] = (unsigned char)(k * 9 + 4); K_BOTH_G[k] = (unsigned char)(k * 11 + 5); }
    {
        entry g[] = {
            { K_MD6,  (const unsigned char *)K_MD6_TEXT, sizeof K_MD6_TEXT - 1, 0, 0 },
            { K_MESH, K_MESH_B, sizeof K_MESH_B, 0, 0 },
            { K_SKL,  K_SKL_B, sizeof K_SKL_B, 1, 1 },
            { K_BOTH, K_BOTH_G, sizeof K_BOTH_G, 0, 0 },
        };
        entry s[] = {
            { K_SNAP, K_SNAP_B, sizeof K_SNAP_B, 0, 0 },
            { K_BOTH, K_BOTH_S, sizeof K_BOTH_S, 0, 0 },
        };
        write_container(d4, "gameresources", g, 4);
        write_container(d4, "snap_gameresources", s, 2);
    }
}

static int has_note(const sh_mb_bundle *b, const char *needle)
{
    size_t i;
    for (i = 0; i < b->note_count; i++) if (strstr(b->notes[i], needle)) return 1;
    return 0;
}

static char *read_descriptor(const char *dir)
{
    char path[MAX_PATH * 2];
    size_t len = 0;
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\mod.json", dir);
    return (char *)sh_mb_read_file(path, 1 << 20, &len);
}

static void check_written_requirements(const char *text, const char *expected)
{
    sh_json_object doc = {0};
    const char *part = NULL;
    char *canonical = NULL;
    if (text && sh_json_parse_object(text, strlen(text), 64, &doc))
        part = sh_json_object_get(&doc, "requirements");
    if (part) canonical = sh_mb_requirements_canonical(part, strlen(part), NULL);
    CHECK(canonical && !strcmp(canonical, expected));
    free(canonical);
    sh_json_object_free(&doc);
}

static void refresh_requirements(const char *dir, const char *expected, char hash[65])
{
    sh_mb_bundle b;
    char cause[HO_TEXT], tree[65];
    char *text, *original = read_descriptor(dir);
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.requirements && !strcmp(b.requirements, expected));
    CHECK(HO(cause, sh_mb_write(&b, dir, HO_P(0))));
    memcpy(hash, b.hash, sizeof b.hash);
    sh_mb_free(&b);
    text = read_descriptor(dir);
    CHECK(original && text && !strcmp(original, text));
    free(original);
    free(text);
    CHECK(sh_mb_tree_hash(dir, tree));
    CHECK(sh_mb_load_folder(dir, &b) && !strcmp(b.hash, hash) && !strcmp(b.tree, tree) &&
          b.requirements && !strcmp(b.requirements, expected));
    size_t n = 0;
    text = sh_mb_read_unit_source(&b, dir, &n);
    check_written_requirements(text, expected);
    free(text);
    sh_mb_free(&b);
}

static void test_campaign_cvar_ownership(const char *tmp)
{
#define IMAGE_ZERO "\"g_useImageBlackList\":\"0\","
#define IMAGE_ONE "\"g_useImageBlackList\":\"1\","
#define RESOURCE_ZERO "\"g_useResourceBlackList\":\"0\","
#define OPTIONS(gates) "{\"commands\":{\"activate\":[\"echo ready\"]},\"cvars\":{" gates "\"r_fullscreen\":\"0\"}}"
    static const struct { const char *name, *initial, *edited, *after; } cases[] = {
        { "automatic", OPTIONS(""), NULL, OPTIONS("") },
        { "authored-image", OPTIONS(IMAGE_ZERO), NULL, OPTIONS(IMAGE_ZERO) },
        { "authored-conflict", OPTIONS("\"g_useImageBlackList\":1,"), NULL, OPTIONS(IMAGE_ONE) },
        { "explicit-legacy", OPTIONS(IMAGE_ZERO RESOURCE_ZERO), NULL, OPTIONS(IMAGE_ZERO RESOURCE_ZERO) },
        { "author-edit", OPTIONS(""), OPTIONS(IMAGE_ONE RESOURCE_ZERO), OPTIONS(IMAGE_ONE RESOURCE_ZERO) },
    };
    static const char active[] = OPTIONS(IMAGE_ZERO RESOURCE_ZERO);
    size_t i;
    for (i = 0; i < sizeof cases / sizeof *cases; ++i) {
        char dir[MAX_PATH * 2], desc[512], hash[65], repeated[65];
        char *before, *after;
        _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\cvar-%s", tmp, cases[i].name);
        _snprintf_s(desc, sizeof desc, _TRUNCATE,
                    "{\"snapmap-plus\":{\"format\":2,\"salt\":\"tclose00\"},\"name\":\"Closure test\",\"requirements\":%s}",
                    cases[i].initial);
        mt_write(dir, "mod.json", desc);
        mt_write(dir, K_WEB, K_WEB_TEXT);
        mt_write(dir, "decls\\animweb\\second.decl", K_WEB_TEXT);
        mt_write(dir, "materials\\m.decl", "{\r\n\tdiffusemap = \"k/snap\";\r\n}\r\n");
        refresh_requirements(dir, active, hash);
        if (!strcmp(cases[i].name, "automatic")) {
            char *source = read_descriptor(dir);
            size_t n = 0;
            char *copy = source ? sh_mb_salt_modjson(source, strlen(source), "tclose00", "tclose01", &n) : NULL;
            CHECK(copy != NULL);
            if (copy) mt_write(dir, "mod.json", copy);
            free(copy);
            free(source);
        }
        mt_delete(dir, K_WEB);
        refresh_requirements(dir, active, hash);

        if (cases[i].edited) {
            sh_json_object doc = {0};
            char *original = read_descriptor(dir), *edited = NULL;
            if (original && sh_json_parse_object(original, strlen(original), 64, &doc) &&
                sh_json_object_set(&doc, "requirements", cases[i].edited, 64))
                edited = sh_json_serialize_object(&doc, 0, NULL);
            CHECK(edited != NULL);
            if (edited) mt_write(dir, "mod.json", edited);
            free(edited);
            free(original);
            sh_json_object_free(&doc);
        }
        mt_delete(dir, "decls\\animweb\\second.decl");
        mt_delete(dir, SH_MB_BUILD_MANIFEST);
        refresh_requirements(dir, cases[i].after, hash);
        before = read_descriptor(dir);
        refresh_requirements(dir, cases[i].after, repeated);
        after = read_descriptor(dir);
        CHECK(before && after && !strcmp(before, after) && !strcmp(hash, repeated));
        free(before);
        free(after);
    }
#undef OPTIONS
#undef RESOURCE_ZERO
#undef IMAGE_ONE
#undef IMAGE_ZERO
}

static void test_campaign_closure(const char *tmp)
{
    static const char source[] = "{\"snapmap-plus\":{\"format\":2,\"salt\":\"tclose00\"},\"name\":\"Closure test\"}";
    static const char required[] = "{\"cvars\":{\"g_useImageBlackList\":\"0\",\"g_useResourceBlackList\":\"0\"}}";
    char d4[MAX_PATH * 2], dir[MAX_PATH * 2], cause[HO_TEXT], hash[65], tree[65];
    char *written, *again;
    sh_mb_bundle b;
    const sh_mb_file *f;
    const char *chain[] = { K_MD6, K_MESH, K_SKL };
    int i;

    _snprintf_s(d4, sizeof d4, _TRUNCATE, "%s\\d4", tmp);
    make_install4(d4);
    sh_modstock_set_install(d4);
    test_campaign_cvar_ownership(tmp);
    {
        sh_mb_bundle cached = {0};
        snprintf(dir, sizeof dir, "%s\\settings-sidecar", tmp);
        mt_write(dir, "mod.json", source);
        mt_write(dir, K_WEB, K_WEB_TEXT);
        mt_write(dir, "gameplay\\requirements.json",
                 "{\"cvars\":{\"g_useImageBlackList\":1},\"commands\":{\"activate\":[\"echo staged\"]}}");
        CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.requirements && strstr(b.requirements, "echo staged") &&
              strstr(b.requirements, "\"g_useImageBlackList\":\"0\""));
        CHECK(HO(cause, sh_mb_write(&b, dir, HO_P(0))));
        CHECK(sh_mb_load_folder(dir, &cached) && !strcmp(cached.hash, b.hash) && cached.requirements &&
              !strcmp(cached.requirements, b.requirements));
        written = read_descriptor(dir);
        CHECK(written && !strcmp(written, source));
        free(written);
        sh_mb_free(&cached);
        sh_mb_free(&b);
    }
    /* First build adds only identity. The same bundle can publish after save. */
    {
        char fresh[MAX_PATH * 2];
        size_t n;
        snprintf(fresh, sizeof fresh, "%s\\fresh-gates", tmp);
        mt_write(fresh, "mod.json", "{\"name\":\"Fresh\"}");
        mt_write(fresh, K_WEB, K_WEB_TEXT);
        mt_write(fresh, "editor\\strings.json", "{\"hello\":\"Hello\"}");
        CHECK(sh_mb_build(fresh, "tclose00", &RESOLVER, &b));
        CHECK(HO(cause, sh_mb_write(&b, fresh, HO_P(0))));
        written = read_descriptor(fresh);
        CHECK(written && strstr(written, "tclose00") && !strstr(written, "campaign_cvars") &&
              !strstr(written, "requirements") && !strstr(written, "strings"));
        free(written);
        again = sh_mb_read_unit_source(&b, fresh, &n);
        check_written_requirements(again, required);
        CHECK(again && strstr(again, "Hello"));
        free(again);
        sh_mb_free(&b);
        CHECK(sh_mb_load_folder(fresh, &b));
        again = sh_mb_read_unit_source(&b, fresh, &n);
        check_written_requirements(again, required);
        CHECK(again && strstr(again, "Hello"));
        free(again);
        sh_mb_free(&b);
    }

    /* animWeb -> md6Def -> mesh and skeleton: the whole chain becomes
     * pointers at the game's own paths, surfaces carried by nothing; the
     * md6Def's clip no archive holds is the game's own hole, not the mod's. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\close1", tmp);
    mt_write(dir, "mod.json", source);
    mt_write(dir, K_WEB, K_WEB_TEXT);
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0 && b.warnings == 0);
    if (b.errors) fprintf(stderr, "  closure: %s\n", sh_mb_first_cause(&b));
    CHECK(b.file_count == 4 && b.stock_count == 3 && b.total_size == sizeof K_WEB_TEXT - 1);
    CHECK(b.stock_bytes == sizeof K_MD6_TEXT - 1 + sizeof K_MESH_B + sizeof K_SKL_B);
    for (i = 0; i < 3; i++) {
        f = find(&b, chain[i]);
        CHECK(f && f->stock && f->absent && f->closure && f->stock_source && !strcmp(f->stock_source, chain[i]) &&
              f->cls == SH_MB_CLASS_SURFACE);
    }
    f = find(&b, K_MD6);
    CHECK(f && f->need_count == 3);
    CHECK(has_note(&b, "3 game files borrowed for completeness") && has_note(&b, "(first " K_MD6 ")"));
    CHECK(b.canonical && strstr(b.canonical, "\"source\":\"" K_SKL "\"") != NULL);
    CHECK(b.requirements && !strcmp(b.requirements, required));
    CHECK(HO(cause, sh_mb_write(&b, dir, HO_P(0))));
    memcpy(hash, b.hash, sizeof hash);
    written = read_descriptor(dir);
    CHECK(written && !strcmp(written, source));
    {
        size_t n = 0;
        char *effective = sh_mb_read_unit_source(&b, dir, &n), *served = NULL;
        check_written_requirements(effective, required);
        CHECK(sh_mb_campaign_requirements(b.id, source, strlen(source), 1, &served) &&
              served && !strcmp(served, required));
        free(served);
        free(effective);
    }
    {
        size_t len = 0;
        char *packed = sh_mb_modjson_text(&b, NULL, 0, &len);
        sh_mb_bundle loaded = {0};
        CHECK(packed && sh_mb_load_text(packed, len, &loaded) && !strcmp(loaded.hash, hash));
        sh_mb_free(&loaded);
        free(packed);
    }
    sh_mb_free(&b);
    CHECK(sh_mb_tree_hash(dir, tree));
    CHECK(sh_mb_load_folder(dir, &b) && !strcmp(b.hash, hash) && !strcmp(b.tree, tree));
    sh_mb_free(&b);
    /* An author value is replaced, with a warning; other requirements stay. */
    {
        static const char author[] = "\"author\"  :  \"A. Mapper\"";
        static const char command[] = "\"commands\" : { \"activate\" : [ \"echo hi\" ] }";
        static const char other_cvar[] = "\"r_fullscreen\" : 0";
        static const char mixed[] = "{\"commands\":{\"activate\":[\"echo hi\"]},\"cvars\":{\"g_useImageBlackList\":\"0\","
                                    "\"g_useResourceBlackList\":\"0\",\"r_fullscreen\":\"0\"}}";
        char d2[MAX_PATH], desc[512];
        _snprintf_s(d2, sizeof d2, _TRUNCATE, "%s\\close1b", tmp);
        _snprintf_s(desc, sizeof desc, _TRUNCATE, "{\r\n  %s,\r\n  \"snapmap-plus\":{\"format\":2,\"salt\":\"tclose00\"},"
                    "\r\n  \"name\":\"Closure test\",\r\n  \"requirements\":{%s,\"cvars\":{\"g_useImageBlackList\":1,%s}}}\r\n",
                    author, command, other_cvar);
        mt_write(d2, "mod.json", desc);
        mt_write(d2, K_WEB, K_WEB_TEXT);
        CHECK(sh_mb_build(d2, NULL, &RESOLVER, &b) && b.warnings == 1 && b.requirements &&
              !strcmp(b.requirements, mixed));
        CHECK(HO(cause, sh_mb_write(&b, d2, HO_P(0))));
        again = read_descriptor(d2);
        CHECK(again && !strcmp(again, desc));
        CHECK(again && strstr(again, author) && strstr(again, command) && strstr(again, other_cvar) && strstr(again, "\r\n"));
        free(again);
        sh_mb_free(&b);
        mt_write(d2, "mod.json", source);
        CHECK(sh_mb_build(d2, NULL, &RESOLVER, &b));
        {
            const char *changed = "{\"name\":\"Edited during the build\"}";
            mt_write(d2, "mod.json", changed);
            CHECK(!HO(cause, sh_mb_write(&b, d2, HO_P(0))));
            again = read_descriptor(d2);
            CHECK(again && !strcmp(again, changed));
            free(again);
        }
        sh_mb_free(&b);
    }
    /* The builder block marks them as derived pointers; a rebuild derives
     * them again and keeps the hash and the note. */
    {
        size_t len = 0;
        unsigned char *text;
        char path[MAX_PATH * 2];
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\" SH_MB_BUILD_MANIFEST, dir);
        text = sh_mb_read_file(path, 1 << 20, &len);
        CHECK(text && strstr((const char *)text, "\"source\": \"" K_MESH "\"") && strstr((const char *)text, "\"closure\": true") &&
              !strstr((const char *)text, "inAssets"));
        if (text) {
            char legacy[MAX_PATH * 2];
            _snprintf_s(legacy, sizeof legacy, _TRUNCATE, "%s\\close-legacy", tmp);
            mt_write(legacy, "mod.json", source);
            /* Without a projection marker, a legacy manifest requires its
             * descriptor to already carry the settings it hashed. */
            char *plan = strstr((char *)text, "\"campaign_plan\": true,");
            CHECK(plan != NULL);
            if (plan) memset(plan, ' ', strlen("\"campaign_plan\": true,"));
            mt_write(legacy, SH_MB_BUILD_MANIFEST, (const char *)text);
            CHECK(!sh_mb_load_folder(legacy, &b));
            sh_mb_free(&b);
            {
                char *rules = strstr((char *)text, "\"rules\": ");
                if (rules) memcpy(rules + strlen("\"rules\": "), "16", 2);
                CHECK(rules != NULL);
            }
            mt_write(legacy, SH_MB_BUILD_MANIFEST, (const char *)text);
            CHECK(!sh_mb_load_folder(legacy, &b));
            sh_mb_free(&b);
            again = read_descriptor(legacy);
            CHECK(again && !strcmp(again, source));
            free(again);
        }
        free(text);
    }
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0 && b.warnings == 0 && !strcmp(b.hash, hash) && b.stock_count == 3);
    CHECK(has_note(&b, "3 game files borrowed for completeness"));
    CHECK(HO(cause, sh_mb_write(&b, dir, HO_P(0))));
    again = read_descriptor(dir);
    CHECK(written && again && !strcmp(written, again));
    free(again);
    free(written);
    sh_mb_free(&b);

    /* A pre-existing legacy insertion is restored only in memory. */
    {
        char legacy[MAX_PATH * 2], *settings = NULL;
        static const char old[] = "{\"name\":\"Closure test\",\"snapmap-plus\":{\"format\":2,\"salt\":\"tclose00\","
            "\"campaign_cvars\":{\"g_useImageBlackList\":1,\"g_useResourceBlackList\":null}},"
            "\"requirements\":{\"cvars\":{\"g_useImageBlackList\":\"0\",\"g_useResourceBlackList\":\"0\"}}}";
        snprintf(legacy, sizeof legacy, "%s\\restore-legacy", tmp);
        mt_write(legacy, "mod.json", old);
        mt_write(legacy, "materials\\m.decl", "{\n\tdiffusemap = \"k/snap\";\n}\n");
        refresh_requirements(legacy, "{\"cvars\":{\"g_useImageBlackList\":\"1\"}}", hash);
        CHECK(sh_mb_campaign_requirements("tclose00", old, strlen(old), 0, &settings) &&
              settings && !strcmp(settings, "{\"cvars\":{\"g_useImageBlackList\":\"1\"}}"));
        free(settings);
    }
    /* A failed build keeps ownership. Removing the last use then removes the entire generated requirement. */
    mt_write(dir, K_WEB, "{");
    CHECK(!sh_mb_build(dir, NULL, &RESOLVER, &b));
    CHECK(HO(cause, sh_mb_write_failed(&b, dir, HO_P(0))));
    sh_mb_free(&b);
    mt_delete(dir, K_WEB);
    mt_write(dir, "materials\\m.decl", "{\r\n\tdiffusemap = \"k/snap\";\r\n}\r\n");
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && !b.requirements);
    CHECK(HO(cause, sh_mb_write(&b, dir, HO_P(0))));
    sh_mb_free(&b);
    written = read_descriptor(dir);
    CHECK(written && !strstr(written, "\"requirements\"") && !strstr(written, "\"campaign_cvars\""));
    free(written);
    CHECK(sh_mb_load_folder(dir, &b) && !b.requirements);
    sh_mb_free(&b);

    /* Names SnapMap loads on its own (snap_gameresources, or both archives)
     * gain nothing. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\close2", tmp);
    mt_write(dir, "mod.json", source);
    mt_write(dir, "materials\\m.decl",
             "{\r\n\tdiffusemap = \"k/snap\";\r\n\tspecularmap = \"k/both\";\r\n}\r\n");
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0 && b.file_count == 1 && b.stock_count == 0 && b.needs.stock == 2);
    CHECK(!has_note(&b, "borrowed for completeness"));
    CHECK(HO(cause, sh_mb_write(&b, dir, HO_P(0))));
    again = read_descriptor(dir);
    CHECK(again && !strcmp(again, source));
    free(again);
    sh_mb_free(&b);

    /* A name no archive holds still fails as before. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\close3", tmp);
    mt_write(dir, "mod.json", source);
    mt_write(dir, "decls\\animweb\\valid.decl", K_WEB_TEXT);
    mt_write(dir, K_WEB, "{\r\n\tprops {\r\n\t\tmodelInfos {\r\n\t\t\t\"k/none.md6\" \"\"\r\n\t\t}\r\n\t}\r\n}\r\n");
    CHECK(!sh_mb_build(dir, NULL, &RESOLVER, &b));
    CHECK_CAUSE(b, "needs md6Def k/none.md6, which resolves to nothing");
    CHECK(HO(cause, sh_mb_write_failed(&b, dir, HO_P(0))));
    again = read_descriptor(dir);
    CHECK(again && !strcmp(again, source));
    free(again);
    sh_mb_free(&b);

    /* There is no file cap: 4095 carried images and the animWeb still bring the campaign model along. */
    {
        unsigned n;
        _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\close4", tmp);
        mt_write(dir, "mod.json", "{\"snapmap-plus\":{\"format\":2,\"salt\":\"tclose00\"},\"name\":\"Closure test\"}");
        for (n = 0; n < 4095; n++) {
            char rel[96];
            _snprintf_s(rel, sizeof rel, _TRUNCATE, "images\\%04u.bimage", n);
            mt_write(dir, rel, "img");
        }
        mt_write(dir, K_WEB, K_WEB_TEXT);
        CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.file_count > 4096);
        if (sh_mb_first_cause(&b)[0]) fprintf(stderr, "  closure past 4096 files: %s\n", sh_mb_first_cause(&b));
        sh_mb_free(&b);
    }
}

/* The closure is derived from each build's needs: a pointer one build added
 * is gone after the decl that needed it is removed, and the hash changes. */
static void test_closure_recomputed(const char *tmp)
{
    char d4[MAX_PATH * 2], dir[MAX_PATH * 2], path[MAX_PATH * 2], cause[HO_TEXT], hash[65];
    sh_mb_bundle b;
    size_t len = 0;
    unsigned char *text;

    _snprintf_s(d4, sizeof d4, _TRUNCATE, "%s\\d4", tmp);
    sh_modstock_set_install(d4);
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\close5", tmp);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\" SH_MB_BUILD_MANIFEST, dir);
    mt_write(dir, "mod.json", "{\"snapmap-plus\":{\"format\":2,\"salt\":\"tclose00\"},\"name\":\"Closure test\"}");
    mt_write(dir, K_WEB, K_WEB_TEXT);
    mt_write(dir, "materials\\m.decl", "{\r\n\tdiffusemap = \"k/snap\";\r\n}\r\n");
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0 && b.stock_count == 3);
    CHECK(HO(cause, sh_mb_write(&b, dir, HO_P(0))));
    memcpy(hash, b.hash, sizeof hash);
    sh_mb_free(&b);
    /* The product block marks the derived pointers. */
    text = sh_mb_read_file(path, 1 << 20, &len);
    CHECK(text && strstr((const char *)text, "\"closure\": true") && strstr((const char *)text, K_MD6));
    free(text);
    /* An unchanged rebuild derives the same set: same hash. */
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0 && b.stock_count == 3 && !strcmp(b.hash, hash));
    CHECK(has_note(&b, "3 game files borrowed for completeness"));
    CHECK(HO(cause, sh_mb_write(&b, dir, HO_P(0))));
    sh_mb_free(&b);
    /* The animWeb is removed: nothing needs the chain, so it is gone. */
    mt_delete(dir, K_WEB);
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0 && b.file_count == 1 && b.stock_count == 0 &&
          strcmp(b.hash, hash) != 0);
    CHECK(!find(&b, K_MD6) && !find(&b, K_MESH) && !find(&b, K_SKL) && !has_note(&b, "borrowed for completeness"));
    CHECK(HO(cause, sh_mb_write(&b, dir, HO_P(0))));
    sh_mb_free(&b);
    text = sh_mb_read_file(path, 1 << 20, &len);
    CHECK(text && !strstr((const char *)text, K_MD6) && !strstr((const char *)text, "\"closure\""));
    free(text);
}

/* A fifth install (D5), all in gameresources unless noted: a particle and a ribbon (a bare name), their
 * materials (one naming a transparency atlas), a movie and its atlas, two virtual-textured materials (one
 * with an installed virtual-texture row), and a particle SnapMap holds. */

#define E_PRT     "generated/decls/particle/k/eyes.decl"
#define E_RIB     "generated/decls/ribbon/k_trail.decl"
#define E_GLOW    "generated/decls/material/k/glow.decl"
#define E_TRAIL   "generated/decls/material/k/trailmat.decl"
#define E_ATLAS   "generated/transsortatlas/k/beam.bimage"
#define E_SWF     "generated/swf/k/panel.bswf"
#define E_SWFIMG  "generated/swf/k/panel.bimage"
#define E_VT      "generated/decls/material/k/vtmat.decl"
#define E_VTIMG   "generated/image/k/vtimg.bimage"
#define E_VT2     "generated/decls/material/k/vtmat2.decl"
#define E_VT2IMG  "generated/image/k/vtimg2.bimage"
#define E_SNAPPRT "generated/decls/particle/k/snapsparks.decl"
#define E_DUST    "generated/decls/particle/k/dust_motes_a.decl"
#define E_BOKEHM  "generated/decls/material/k/bokeh.decl"
#define E_BOKEHTA "generated/transsortatlas/k/bokeh.bimage"
#define E_BOKEHIM "generated/image/k/bokeh.bimage"
static const char E_PRT_TEXT[] = "{\r\n\tedit = {\r\n\t\tstages = {\r\n\t\t\tnum = 1;\r\n\t\t\titem[0] = {\r\n"
                                 "\t\t\t\tsystemProperties = {\r\n\t\t\t\t\tmaterial = \"k/glow\";\r\n\t\t\t\t}\r\n"
                                 "\t\t\t}\r\n\t\t}\r\n\t}\r\n}\r\n";
static const char E_DUST_TEXT[] = "{\r\n\tedit = {\r\n\t\tstages = {\r\n\t\t\tnum = 1;\r\n\t\t\titem[0] = {\r\n"
                                  "\t\t\t\tsystemProperties = {\r\n\t\t\t\t\tmaterial = \"k/bokeh\";\r\n\t\t\t\t}\r\n"
                                  "\t\t\t}\r\n\t\t}\r\n\t}\r\n}\r\n";
static const char E_BOKEH_TEXT[] = "{\r\nstageprogram\ttranssortblend\r\ntransatlasmap\t\"k/bokeh\"\r\ntransmap\t_transsortimageatlas\r\n}\r\n";
static const char E_RIB_TEXT[] = "{\r\n\tedit = {\r\n\t\tmaterial = \"k/trailmat\";\r\n\t\tduration = 1000;\r\n\t}\r\n}\r\n";
static const char E_GLOW_TEXT[] = "{\r\nstageprogram\ttranssortblend\r\ntransatlasmap\t\"k/beam.tga\"\r\n}\r\n";
static const char E_TRAIL_TEXT[] = "{\r\nstageprogram\tca_ribbonblend\r\n}\r\n";
static const char E_VT_TEXT[] = "{\r\ndiffusemap\t\"k/vtimg\"\r\nusevirtualmapping\t1.000000\r\n}\r\n";
static const char E_VT2_TEXT[] = "{\r\ndiffusemap\t\"k/vtimg2\"\r\nusevirtualmapping\t1.000000\r\n}\r\n";
static const char E_VMTR[] = "26\t// file format version\r\n2\t// num vmtrs\r\n"
                             "//   x      y width  hght flags  timeStamp    mtrCheck\r\n"
                             "     0      0  1920  1920     0          0   -46041280 \"models/other\"\r\n"
                             "  1920      0  1920  1920     0          0  1117842188 \"k/vtmat\"\r\n";
static unsigned char E_ATLAS_B[80], E_SWF_B[40], E_SWFIMG_B[60], E_VTIMG_B[50], E_VT2IMG_B[52];

static void make_install5(const char *d5)
{
    size_t k;
    for (k = 0; k < sizeof E_ATLAS_B; k++) E_ATLAS_B[k] = (unsigned char)(k * 3 + 7);
    for (k = 0; k < sizeof E_SWF_B; k++) E_SWF_B[k] = (unsigned char)(k * 5 + 1);
    for (k = 0; k < sizeof E_SWFIMG_B; k++) E_SWFIMG_B[k] = (unsigned char)(k * 9 + 2);
    for (k = 0; k < sizeof E_VTIMG_B; k++) E_VTIMG_B[k] = (unsigned char)(k * 11 + 3);
    for (k = 0; k < sizeof E_VT2IMG_B; k++) E_VT2IMG_B[k] = (unsigned char)(k * 13 + 4);
    {
        entry g[] = {
            { E_PRT,    (const unsigned char *)E_PRT_TEXT, sizeof E_PRT_TEXT - 1, 0, 0 },
            { E_RIB,    (const unsigned char *)E_RIB_TEXT, sizeof E_RIB_TEXT - 1, 0, 0 },
            { E_GLOW,   (const unsigned char *)E_GLOW_TEXT, sizeof E_GLOW_TEXT - 1, 0, 0 },
            { E_TRAIL,  (const unsigned char *)E_TRAIL_TEXT, sizeof E_TRAIL_TEXT - 1, 0, 0 },
            { E_ATLAS,  E_ATLAS_B, sizeof E_ATLAS_B, 0, 0 },
            { E_SWF,    E_SWF_B, sizeof E_SWF_B, 0, 0 },
            { E_SWFIMG, E_SWFIMG_B, sizeof E_SWFIMG_B, 0, 0 },
            { E_VT,     (const unsigned char *)E_VT_TEXT, sizeof E_VT_TEXT - 1, 0, 0 },
            { E_VTIMG,  E_VTIMG_B, sizeof E_VTIMG_B, 0, 0 },
            { E_VT2,    (const unsigned char *)E_VT2_TEXT, sizeof E_VT2_TEXT - 1, 0, 0 },
            { E_VT2IMG, E_VT2IMG_B, sizeof E_VT2IMG_B, 0, 0 },
            { E_DUST,   (const unsigned char *)E_DUST_TEXT, sizeof E_DUST_TEXT - 1, 0, 0 },
            { E_BOKEHM, (const unsigned char *)E_BOKEH_TEXT, sizeof E_BOKEH_TEXT - 1, 0, 0 },
            { E_BOKEHTA, E_ATLAS_B, sizeof E_ATLAS_B, 0, 0 },
            { E_BOKEHIM, E_VTIMG_B, sizeof E_VTIMG_B, 0, 0 },
        };
        entry s[] = {
            { E_SNAPPRT, (const unsigned char *)E_PRT_TEXT, sizeof E_PRT_TEXT - 1, 0, 0 },
            { E_DUST,    (const unsigned char *)E_DUST_TEXT, sizeof E_DUST_TEXT - 1, 0, 0 },
            { E_BOKEHM,  (const unsigned char *)E_BOKEH_TEXT, sizeof E_BOKEH_TEXT - 1, 0, 0 },
            { E_BOKEHTA, E_ATLAS_B, sizeof E_ATLAS_B, 0, 0 },
        };
        write_container(d5, "gameresources", g, (int)(sizeof g / sizeof g[0]));
        write_container(d5, "snap_gameresources", s, (int)(sizeof s / sizeof s[0]));
    }
    put_rel(d5, "virtualtextures\\_vmtr.vmtr", E_VMTR, sizeof E_VMTR - 1);
}

static void test_closure_effects(const char *tmp)
{
    char d5[MAX_PATH * 2], dir[MAX_PATH * 2];
    sh_mb_bundle b;
    const sh_mb_file *f;
    const char *fx_added[] = { E_PRT, E_RIB, E_GLOW, E_TRAIL, E_ATLAS };
    int i;

    _snprintf_s(d5, sizeof d5, _TRUNCATE, "%s\\d5", tmp);
    make_install5(d5);
    sh_modstock_set_install(d5);

    /* An effect naming a campaign-only particle and ribbon gains them, their materials and the atlas; a
     * particle SnapMap holds adds nothing. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\fx1", tmp);
    mt_write(dir, "mod.json", "{\"snapmap-plus\":{\"format\":2,\"salt\":\"tfx00000\"},\"name\":\"Effect test\"}");
    mt_write(dir, "effects\\glow.decl",
             "{\r\n\tedit = {\r\n\t\tevents = {\r\n\t\t\tnum = 3;\r\n"
             "\t\t\titem[0] = {\r\n\t\t\t\ttype = \"FX_PARTICLE\";\r\n\t\t\t\tdeclPrt = \"k/eyes\";\r\n\t\t\t}\r\n"
             "\t\t\titem[1] = {\r\n\t\t\t\ttype = \"FX_RIBBON\";\r\n\t\t\t\tdeclRibbon = \"k_trail\";\r\n\t\t\t}\r\n"
             "\t\t\titem[2] = {\r\n\t\t\t\ttype = \"FX_PARTICLE\";\r\n\t\t\t\tdeclPrt = \"k/snapsparks\";\r\n\t\t\t}\r\n"
             "\t\t}\r\n\t}\r\n}\r\n");
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0);
    if (b.errors) fprintf(stderr, "  effects: %s\n", sh_mb_first_cause(&b));
    CHECK(b.stock_count == 5 && b.file_count == 6);
    for (i = 0; i < 5; i++) {
        f = find(&b, fx_added[i]);
        CHECK(f && f->stock && f->absent && f->closure && !strcmp(f->stock_source, fx_added[i]));
    }
    CHECK(!find(&b, E_SNAPPRT) && has_note(&b, "5 game files borrowed for completeness"));
    sh_mb_free(&b);

    /* An entityDef whose guiData names a campaign-only movie gains the cooked movie and its atlas. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\swf1", tmp);
    mt_write(dir, "mod.json", "{\"snapmap-plus\":{\"format\":2,\"salt\":\"tfx00000\"},\"name\":\"Movie test\"}");
    mt_write(dir, "entities\\panel.decl",
             "{\r\n\tedit = {\r\n\t\tguiData = {\r\n\t\t\tswfFile = \"swf/k/panel.swf\";\r\n\t\t}\r\n\t}\r\n}\r\n");
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0 && b.stock_count == 2);
    f = find(&b, E_SWF);
    CHECK(f && f->closure && f->ptype && !strcmp(f->ptype, "swf"));
    f = find(&b, E_SWFIMG);
    CHECK(f && f->closure);
    sh_mb_free(&b);

    /* A virtual-textured material with an installed row gains no image (the
     * engine samples its pages); one without a row gains its image. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\vt1", tmp);
    mt_write(dir, "mod.json", "{\"snapmap-plus\":{\"format\":2,\"salt\":\"tfx00000\"},\"name\":\"Virtual texture test\"}");
    mt_write(dir, "decls\\ribbon\\a.decl", "{\r\n\tedit = {\r\n\t\tmaterial = \"k/vtmat\";\r\n\t}\r\n}\r\n");
    mt_write(dir, "decls\\ribbon\\b.decl", "{\r\n\tedit = {\r\n\t\tmaterial = \"k/vtmat2\";\r\n\t}\r\n}\r\n");
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0);
    CHECK(find(&b, E_VT) && find(&b, E_VT2) && !find(&b, E_VTIMG) && find(&b, E_VT2IMG) && b.stock_count == 3);
    sh_mb_free(&b);

    /* A particle no archive holds is reported, not refused. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\fx2", tmp);
    mt_write(dir, "mod.json", "{\"snapmap-plus\":{\"format\":2,\"salt\":\"tfx00000\"},\"name\":\"Effect test\"}");
    mt_write(dir, "effects\\gone.decl",
             "{\r\n\tedit = {\r\n\t\tevents = {\r\n\t\t\tnum = 1;\r\n"
             "\t\t\titem[0] = {\r\n\t\t\t\tdeclPrt = \"k/none\";\r\n\t\t\t}\r\n\t\t}\r\n\t}\r\n}\r\n");
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0 && b.warnings == 1 && b.stock_count == 0);
    CHECK(strstr(b.first_warning, "names particle k/none, which no archive holds") != NULL);
    sh_mb_free(&b);

    /* A SnapMap particle whose material uses transatlasmap (like env/misc/dust_motes_a -> bokeh) resolves its
     * generated/transsortatlas/*.bimage in snap_gameresources without borrowing an unrelated generated/image/*.bimage
     * of the same stem from gameresources. */
    {
        sh_mb_stock_ptr *ptrs = NULL;
        size_t pcount = 99;
        char *why = NULL;
        CHECK(sh_mb_stock_closure("k/dust_motes_a", &ptrs, &pcount, &why) && pcount == 0 && !why);
        sh_mb_stock_ptrs_free(ptrs, pcount);
        free(why);
    }
}

/* A sixth install (D6). SnapMap's archive holds a mesh whose cooked header names its skeleton, the skeleton
 * and its default clip; the campaign archive holds a door model the same way and the door's animWeb. */

#define M6_WEB  "generated/decls/animweb/k6/door_web.decl"
#define M6_MD6  "generated/decls/md6def/k6/door.md6.decl"
#define M6_MESH "generated/basemodel/k6/door.bmd6model"
#define M6_SKL  "generated/skeleton/k6/door.bmd6skl"
#define M6_DEF  "cooked/anim/k6/door.md6skl/_default.bmd6anim"
#define S6_MESH "generated/basemodel/s6/card.bmd6model"
#define S6_SKL  "generated/skeleton/s6/card.bmd6skl"
#define S6_DEF  "cooked/anim/s6/card.md6skl/_default.bmd6anim"
static const char M6_WEB_TEXT[] = "{\r\n\tprops {\r\n\t\tmodelInfos {\r\n\t\t\t\"k6/door.md6\" \"\"\r\n\t\t}\r\n\t}\r\n}\r\n";
static const char M6_MD6_TEXT[] = "{\r\n\tinit {\r\n\t\tmesh \"k6/door.md6mesh\"\r\n\t}\r\n}\r\n";
static unsigned char M6_MESH_B[64], M6_SKL_B[40], M6_DEF_B[36], S6_MESH_B[64], S6_SKL_B[44], S6_DEF_B[38], OWN6_MESH_B[64],
                     NONE6_MESH_B[64];

/* A cooked mesh header: magic and version, two timestamps, the skeleton name
 * as a little-endian u32 length and bytes, then geometry. */
static void m6_mesh(unsigned char *d, size_t n, const char *skeleton)
{
    size_t k, s = strlen(skeleton);
    for (k = 0; k < n; k++) d[k] = (unsigned char)(k * 13 + 7);
    d[0] = 0x2b; d[1] = 0x02; d[2] = 'M'; d[3] = 'M';
    d[12] = (unsigned char)s; d[13] = d[14] = d[15] = 0;
    memcpy(d + 16, skeleton, s);
}

static void make_install6(const char *d6)
{
    size_t k;
    m6_mesh(M6_MESH_B, sizeof M6_MESH_B, "k6/door.md6skl");
    m6_mesh(S6_MESH_B, sizeof S6_MESH_B, "s6/card.md6skl");
    m6_mesh(OWN6_MESH_B, sizeof OWN6_MESH_B, "s6/card.md6skl");
    m6_mesh(NONE6_MESH_B, sizeof NONE6_MESH_B, "s6/nothing.md6skl");
    OWN6_MESH_B[sizeof OWN6_MESH_B - 1] ^= 0x5a;   /* the mod's own geometry */
    for (k = 0; k < sizeof M6_SKL_B; k++) M6_SKL_B[k] = (unsigned char)(k * 3 + 9);
    for (k = 0; k < sizeof M6_DEF_B; k++) M6_DEF_B[k] = (unsigned char)(k * 5 + 1);
    for (k = 0; k < sizeof S6_SKL_B; k++) S6_SKL_B[k] = (unsigned char)(k * 7 + 2);
    for (k = 0; k < sizeof S6_DEF_B; k++) S6_DEF_B[k] = (unsigned char)(k * 11 + 3);
    {
        entry g[] = {
            { M6_WEB,  (const unsigned char *)M6_WEB_TEXT, sizeof M6_WEB_TEXT - 1, 0, 0 },
            { M6_MD6,  (const unsigned char *)M6_MD6_TEXT, sizeof M6_MD6_TEXT - 1, 0, 0 },
            { M6_MESH, M6_MESH_B, sizeof M6_MESH_B, 0, 0 },
            { M6_SKL,  M6_SKL_B, sizeof M6_SKL_B, 1, 0 },
            { M6_DEF,  M6_DEF_B, sizeof M6_DEF_B, 0, 1 },
        };
        entry s[] = {
            { S6_MESH, S6_MESH_B, sizeof S6_MESH_B, 0, 0 },
            { S6_SKL,  S6_SKL_B, sizeof S6_SKL_B, 0, 0 },
            { S6_DEF,  S6_DEF_B, sizeof S6_DEF_B, 0, 0 },
        };
        write_container(d6, "gameresources", g, 5);
        write_container(d6, "snap_gameresources", s, 3);
    }
}

static int has_need(const sh_mb_file *f, const char *type, const char *name)
{
    size_t k;
    for (k = 0; f && k < f->need_count; k++)
        if (!strcmp(f->needs[k].type, type) && !strcmp(f->needs[k].name, name)) return 1;
    return 0;
}

/* An md6Def's needs name its mesh, the skeleton the cooked mesh names and that skeleton's default clip,
 * whether the mesh is SnapMap's (names only), the mod's own or campaign-only (the closure brings all three). */
static void test_whole_models(const char *tmp)
{
    char d6[MAX_PATH * 2], dir[MAX_PATH * 2];
    sh_mb_bundle b;
    const sh_mb_file *f;

    _snprintf_s(d6, sizeof d6, _TRUNCATE, "%s\\d6", tmp);
    make_install6(d6);
    sh_modstock_set_install(d6);

    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\model1", tmp);
    mt_write(dir, "mod.json", "{\"snapmap-plus\":{\"format\":2,\"salt\":\"tmodel00\"},\"name\":\"Model test\"}");
    /* A carried md6Def naming SnapMap's mesh. */
    mt_write(dir, "meshes\\card.md6.decl",
             "{\r\n\tinit {\r\n\t\tmesh \"s6/card.md6mesh\"\r\n\t}\r\n}\r\n");
    /* One naming the mod's own mesh, whose header names SnapMap's skeleton. */
    mt_write(dir, "meshes\\own.md6.decl",
             "{\r\n\tinit {\r\n\t\tmesh \"md6/mods/tmodel00/own.md6mesh\"\r\n\t}\r\n}\r\n");
    put_rel(dir, "meshes\\own.bmd6model", OWN6_MESH_B, sizeof OWN6_MESH_B);
    /* One whose mesh names a skeleton nothing holds: nothing is added for it. */
    mt_write(dir, "meshes\\none.md6.decl",
             "{\r\n\tinit {\r\n\t\tmesh \"md6/mods/tmodel00/none.md6mesh\"\r\n\t}\r\n}\r\n");
    put_rel(dir, "meshes\\none.bmd6model", NONE6_MESH_B, sizeof NONE6_MESH_B);
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0 && b.warnings == 0);
    if (b.errors) fprintf(stderr, "  models: %s\n", sh_mb_first_cause(&b));
    CHECK(b.stock_count == 0 && b.file_count == 5);
    f = find(&b, "generated/decls/md6def/mods/tmodel00/card.md6.decl");
    CHECK(f && f->need_count == 3 && has_need(f, "baseModel", "s6/card.md6mesh") &&
          has_need(f, "skeleton", "s6/card.md6skl") && has_need(f, "anim", "s6/card.md6skl/_default.md6anim"));
    f = find(&b, "generated/decls/md6def/mods/tmodel00/own.md6.decl");
    CHECK(f && f->need_count == 3 && has_need(f, "skeleton", "s6/card.md6skl") &&
          has_need(f, "anim", "s6/card.md6skl/_default.md6anim"));
    f = find(&b, "generated/decls/md6def/mods/tmodel00/none.md6.decl");
    CHECK(f && f->need_count == 1);
    CHECK(b.needs.stock == 5 && b.needs.local == 2 && b.needs.unresolved == 0);
    CHECK(b.canonical && strstr(b.canonical, "s6/card.md6skl/_default.md6anim") != NULL);
    sh_mb_free(&b);

    /* A campaign-only md6Def naming only its mesh: the closure brings the mesh, its skeleton and the clip. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\model2", tmp);
    mt_write(dir, "mod.json", "{\"snapmap-plus\":{\"format\":2,\"salt\":\"tmodel00\"},\"name\":\"Model test\"}");
    mt_write(dir, "decls\\animweb\\door.decl",
             "// the mod's web\r\n{\r\n\tprops {\r\n\t\tmodelInfos {\r\n\t\t\t\"k6/door.md6\" \"\"\r\n\t\t}\r\n\t}\r\n}\r\n");
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0 && b.stock_count == 4);
    f = find(&b, M6_MD6);
    CHECK(f && f->closure && has_need(f, "skeleton", "k6/door.md6skl") && has_need(f, "anim", "k6/door.md6skl/_default.md6anim"));
    CHECK(find(&b, M6_MESH) && find(&b, M6_SKL) && find(&b, M6_DEF) && find(&b, M6_DEF)->closure);
    sh_mb_free(&b);
}

/* The store's own build, with every installed bundle in its resolver, derives the same closure as a bare
 * build: another mod pointing at the same campaign files does not stand in for this one's pointers. */
static void test_closure_store_path(const char *tmp)
{
    char d6[MAX_PATH * 2], store[MAX_PATH * 2], other[MAX_PATH * 2], surf[MAX_PATH * 2], key[HO_TEXT + 1];
    char cause[HO_TEXT], hash[65];
    const char *chain[] = { M6_MD6, M6_MESH, M6_SKL, M6_DEF };
    sh_ms_install_stats st;
    sh_ms_sync_stats ss;
    sh_mb_bundle b;
    const sh_mb_file *f;
    int i;

    _snprintf_s(d6, sizeof d6, _TRUNCATE, "%s\\d6", tmp);
    make_install6(d6);
    sh_modstock_set_install(d6);
    _snprintf_s(store, sizeof store, _TRUNCATE, "%s\\store6", tmp);
    _snprintf_s(other, sizeof other, _TRUNCATE, "%s\\other", store);
    _snprintf_s(surf, sizeof surf, _TRUNCATE, "%s\\surf", store);
    CHECK(sh_ms_set_root(store));
    /* An installed mod that already points at the door's model: it carries
     * the game's own files, which its build turns into pointers. */
    mt_write(other, "mod.json", "{\"snapmap-plus\":{\"format\":2,\"salt\":\"tother06\"},\"name\":\"Other\"}");
    put_req(other, "tother06", M6_MD6, M6_MD6_TEXT, sizeof M6_MD6_TEXT - 1);
    put_req(other, "tother06", M6_MESH, M6_MESH_B, sizeof M6_MESH_B);
    put_req(other, "tother06", M6_SKL, M6_SKL_B, sizeof M6_SKL_B);
    put_req(other, "tother06", M6_DEF, M6_DEF_B, sizeof M6_DEF_B);
    put_rel(other, "images/own.bimage", S6_SKL_B, 8);
    CHECK(HO2(key, cause, sh_ms_install_from_folder(other, &RESOLVER, HO_P(0), &st, NULL, HO_P(1))));
    if (!key[0]) fprintf(stderr, "  other refused: %s\n", cause);
    /* The hand-made folder: the game's animWeb, byte for byte. */
    mt_write(surf, "mod.json", "{\"snapmap-plus\":{\"format\":2,\"salt\":\"tsurf006\"},\"name\":\"Surface\"}");
    put_req(surf, "tsurf006", M6_WEB, M6_WEB_TEXT, sizeof M6_WEB_TEXT - 1);
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.rebuilt == 1 && ss.failed == 0);
    CHECK(sh_mb_load_folder(surf, &b) && b.rules == SH_MB_RULES && b.file_count == 5 && b.stock_count == 5);
    f = find(&b, M6_WEB);
    CHECK(f && f->stock && f->cls == SH_MB_CLASS_SURFACE && !f->closure);
    for (i = 0; i < 4; i++) {
        f = find(&b, chain[i]);
        CHECK(f && f->stock && f->closure && f->stock_source && !strcmp(f->stock_source, chain[i]));
    }
    memcpy(hash, b.hash, sizeof hash);
    sh_mb_free(&b);
    /* A second rescan finds it current; a forced rebuild in place derives the same set and hash. */
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.rebuilt == 0 && ss.failed == 0);
    CHECK(HO2(key, cause, sh_ms_install_from_folder(surf, &RESOLVER, HO_P(0), &st, &b, HO_P(1))));
    CHECK(b.stock_count == 5 && !strcmp(b.hash, hash) && find(&b, M6_SKL) && find(&b, M6_SKL)->closure);
    sh_mb_free(&b);
    sh_ms_set_root(NULL);
}

/* Files below `dir`, recursively. */
static int count_files(const char *dir)
{
    WIN32_FIND_DATAA fd;
    char pattern[MAX_PATH * 2], sub[MAX_PATH * 2];
    HANDLE h;
    int n = 0;
    _snprintf_s(pattern, sizeof pattern, _TRUNCATE, "%s\\*", dir);
    h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            _snprintf_s(sub, sizeof sub, _TRUNCATE, "%s\\%s", dir, fd.cFileName);
            n += count_files(sub);
        } else n++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}

static void test_store(const char *tmp, const char *d1, const char *d2)
{
    char dir[MAX_PATH * 2], store[MAX_PATH * 2], path[MAX_PATH * 2];
    char key[HO_TEXT + 1], key2[HO_TEXT + 1], cause[HO_TEXT], hash[65];
    sh_ms_install_stats st;
    sh_ms_verify_stats vs;
    sh_mb_bundle b;
    unsigned char *bytes = NULL;
    size_t len = 0;
    sh_modserve_hit hit;

    sh_modstock_set_install(d1);
    _snprintf_s(store, sizeof store, _TRUNCATE, "%s\\store", tmp);
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\src1", tmp);
    make_mod(dir, NULL);
    CHECK(sh_ms_set_root(store));
    CHECK(HO2(key, cause, sh_ms_install_from_folder(dir, &RESOLVER, HO_P(0), &st, &b, HO_P(1))));
    if (!key[0]) fprintf(stderr, "  install refused: %s\n", cause);
    CHECK(st.stock_files == 2 && st.copied == 3);
    strcpy_s(hash, sizeof hash, b.hash);
    sh_mb_free(&b);
    /* The install carries all three source files. Derived stock pointers occupy only manifest entries. */
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", store, key);
    CHECK(count_files(path) == 5);   /* source descriptor, build manifest and three files */
    {
        char *text;
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s\\" SH_MB_BUILD_MANIFEST, store, key);
        text = (char *)sh_mb_read_file(path, 1u << 20, NULL);
        CHECK(text && strstr(text, "\"source\": \"" P_IMAGE "\"") && !strstr(text, "inAssets"));
        free(text);
    }
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s\\images\\b_copy.bimage", store, key);
    CHECK(mt_exists(path));
    CHECK(HO(cause, sh_ms_verify(key, &vs, HO_P(0))) && vs.files == 3 && vs.pointers == 2);

    /* Serving: the pointer is answered with the installed bytes. */
    CHECK(sh_modserve_index_build(store) == 1);
    CHECK(sh_modserve_lookup(REQ_COPY, &hit) && hit.is_stock && !strcmp(hit.stock_source, P_IMAGE));
    CHECK(sh_modserve_open(REQ_COPY, &bytes, &len) == 1 && len == sizeof IMG_B && !memcmp(bytes, IMG_B, len));
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    CHECK(sh_modserve_open(REQ_OWN, &bytes, &len) == 1 && len == sizeof OWN);
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    CHECK(sh_modserve_lookup(REQ_OWN, &hit) && !hit.is_stock);

    /* A second mod carrying the same bytes at the shadowed path (built
     * without the reader, so it is carried) is the same file, not a conflict. */
    {
        char other[MAX_PATH * 2];
        _snprintf_s(other, sizeof other, _TRUNCATE, "%s\\src2", tmp);
        mt_write(other, "mod.json", "{\"name\":\"Other\",\"snapmap-plus\":{\"format\":2,\"salt\":\"tother00\"}}");
        put_req(other, "tother00", P_IMAGE, IMG_B, sizeof IMG_B);
        sh_mb_set_stock_ops(NULL);
        CHECK(HO2(key2, cause, sh_ms_install_from_folder(other, &RESOLVER, HO_P(0), &st, NULL, HO_P(1))));   /* carried at a game name: a replacement */
        sh_modstock_register();
        CHECK(st.stock_files == 0 && st.copied == 1);
        CHECK(sh_modserve_index_build(store) == 2);
        CHECK(!sh_modserve_conflict_info(P_IMAGE, NULL));
        CHECK(sh_modserve_open(P_IMAGE, &bytes, &len) == 1 && len == sizeof IMG_B && !memcmp(bytes, IMG_B, len));
        if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    }

    /* Another revision: verification fails with the first cause, and the
     * pointer it cannot answer falls through to the engine. */
    sh_modstock_set_install(d2);
    CHECK(!HO(cause, sh_ms_verify(key, &vs, HO_P(0))));
    CHECK(strstr(cause, " uses the game's file ") != NULL);
    CHECK(sh_modserve_index_build(store) == 1);   /* the failed verification is recorded in mod.json */
    sh_modstock_set_install(d1);
    CHECK(HO(cause, sh_ms_verify(key, &vs, HO_P(0))));
    CHECK(sh_modserve_index_build(store) == 2);
    /* Another revision without those bytes: the copy the folder keeps answers. */
    sh_modstock_set_install(d2);
    CHECK(sh_modserve_open(REQ_COPY, &bytes, &len) == 1 && len == sizeof IMG_B && !memcmp(bytes, IMG_B, len));
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    sh_modstock_set_install(d1);

    sh_ms_set_root(NULL);
    sh_modstock_set_install(d1);
}

static void measure(const char *data, const char *doom)
{
    LARGE_INTEGER fq, t0, t1;
    sh_modstock_stats ss;
    sh_ms_list l;
    size_t i;
    QueryPerformanceFrequency(&fq);
    sh_modstock_set_install(doom);
    QueryPerformanceCounter(&t0);
    CHECK(sh_modstock_exists("generated/decls/md6def/zion/characters/monsters/imp/base/imp_snapeditor.md6.decl") == 1);
    QueryPerformanceCounter(&t1);
    sh_modstock_get_stats(&ss);
    printf("modstock_test: measure: %s: index %u rows, %llu KiB held, loaded in %.1f ms (first question %.1f ms)\n", doom,
           ss.rows, ss.table_bytes >> 10, ss.load_ms, (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)fq.QuadPart);
    printf("modstock_test: measure: %-36s %6s %8s %12s %12s %12s %9s\n", "folder", "files", "pointers", "bytes", "not stored",
           "hashed", "ms");
    sh_ms_set_root(data);
    if (!sh_ms_enumerate(&l)) memset(&l, 0, sizeof l);
    for (i = 0; i < l.count; i++) {
        const sh_mb_bundle *b = &l.items[i].bundle;
        size_t k;
        unsigned ptr = 0, same = 0, renamed = 0;
        unsigned long long bytes = 0, kept = 0, hashed0;
        if (!l.items[i].loaded) { printf("modstock_test: measure: %s: not loadable: %s\n", l.items[i].name, l.items[i].cause); continue; }
        sh_modstock_get_stats(&ss);
        hashed0 = ss.bytes_hashed;
        QueryPerformanceCounter(&t0);
        for (k = 0; k < b->file_count; k++) {
            const sh_mb_file *f = &b->files[k];
            char src[HO_TEXT + 1];
            if (f->stock) { ptr++; continue; }
            bytes += f->size;
            if (HO(src, sh_modstock_match(f->request, f->size, f->blob, NULL, 0, HO_P(0))) == SH_MB_STOCK_OK) {
                ptr++;
                kept += f->size;
                if (!strcmp(src, f->request)) same++;
                else renamed++;
            }
        }
        QueryPerformanceCounter(&t1);
        sh_modstock_get_stats(&ss);
        printf("modstock_test: measure: %-36s %6zu %8u %12llu %12llu %12llu %9.1f  (same path %u, renamed %u)\n", l.items[i].name,
               b->file_count, ptr, bytes, kept, ss.bytes_hashed - hashed0,
               (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)fq.QuadPart, same, renamed);
    }
    sh_ms_list_free(&l);
    sh_ms_set_root(NULL);
    sh_modstock_set_install(NULL);
}

/* A seventh install (D7): campaign programs tw (decl, cooked .bin, SPIR-V and one permutation, CRLF text)
 * and tp (permutation without its .bin) in gameresources; a SnapMap program sw and entityDef. */

#define R7_TW_DECL  "generated/decls/renderprog/tw.decl"
#define R7_TW_BIN   "generated/renderprogs/tw_pc_vulkan.bin"
#define R7_TW_VS    "generated/spirv/tw.vspv"
#define R7_TW_FS    "generated/spirv/tw.fspv"
#define R7_TW_PERM  "generated/renderprogs/permutations/tw_0000000000000001.decl"
#define R7_TW_PBIN  "generated/renderprogs/permutations/tw_0000000000000001_pc_vulkan.bin"
#define R7_TW_PVS   "generated/spirv/generated/renderprogs/permutations/tw_0000000000000001.vspv"
#define R7_TW_PFS   "generated/spirv/generated/renderprogs/permutations/tw_0000000000000001.fspv"
#define R7_SNAP_DEF "generated/decls/entitydef/s7/crate.decl"
static const char R7_DECL[] = "{\r\n\tparms {\r\n\t\tstageSort sortTransSort\r\n\t}\r\n\thlsl_fp {\r\n\t\t#include \"water.inc\"\r\n\t}\r\n}\r\n";
static const char R7_PERM[] = "{\r\n\tpermutations {\r\n\t\tdefault AMD_VK_EXTENSIONS\r\n\t}\r\n\tparms {\r\n"
                              "\t\tstageSort sortTransSort\r\n\t}\r\n\tstate {\r\n\t\tblend GL_ONE GL_ONE_MINUS_SRC_ALPHA\r\n\t}\r\n}\r\n";
static const char R7_DEF[] = "{\r\n\tinherit = \"prop\";\r\n\tedit = {\r\n\t\tsize = 4;\r\n\t}\r\n}\r\n";
#define R7_VS_TEXT "#version 450 core\nvoid main() { gl_Position = vec4( 0.0 ); }\n"
#define R7_FS_TEXT "#version 450 core\nlayout( location = 0 ) out vec4 o;\nvoid main() { o = vec4( 1.0 ); }\n"

typedef struct r7_blob { unsigned char p[512]; size_t n; } r7_blob;
static r7_blob R7B[16];
static int R7N;

static void r7_be32(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16); p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v;
}

/* A cooked program of `decl` (modbundle_test's rp_bin): magic, checksum, 16
 * bytes, three stage records, the 36-byte trailer. */
static const r7_blob *r7_bin(const char *decl)
{
    const char *st[3] = { R7_VS_TEXT, R7_FS_TEXT, "" };
    r7_blob *o = &R7B[R7N++];
    size_t pos, k, n = strlen(decl);
    while (n && (decl[n - 1] == '\n' || decl[n - 1] == '\r' || decl[n - 1] == ' ')) n--;
    r7_be32(o->p, 0xB68800ADu);
    r7_be32(o->p + 4, sh_mb_md5fold(decl, n));
    pos = 8;
    memset(o->p + pos, 0, 16); pos += 16;
    for (k = 0; k < 3; k++) {
        size_t ln = strlen(st[k]);
        memset(o->p + pos, 0xff, 10); o->p[pos + 8] = 0; o->p[pos + 9] = (unsigned char)(k == 1 ? 1 : 3); pos += 10;
        o->p[pos] = (unsigned char)ln; o->p[pos + 1] = (unsigned char)(ln >> 8); o->p[pos + 2] = 0; o->p[pos + 3] = 0; pos += 4;
        memcpy(o->p + pos, st[k], ln); pos += ln;
    }
    memset(o->p + pos, 0xff, 36); pos += 36;
    o->n = pos;
    return o;
}

/* A SPIR-V file: the engine's header and 8 bytes of module. */
static const r7_blob *r7_spv(const char *stage)
{
    r7_blob *o = &R7B[R7N++];
    r7_be32(o->p, 4);
    r7_be32(o->p + 4, sh_mb_md5fold(stage, strlen(stage)));
    r7_be32(o->p + 8, 0x12345678u);
    r7_be32(o->p + 12, 8);
    memcpy(o->p + 16, "\x03\x02\x23\x07\x00\x00\x01\x00", 8);
    o->n = 24;
    return o;
}

#define R7_T(path, text) { path, (const unsigned char *)(text), sizeof text - 1, 0, 0 }
#define R7_B(path, blob) { path, (blob)->p, (blob)->n, 0, 0 }

static void make_install7(const char *d7)
{
    static const unsigned char model[] = {
        0x1b, 0x4c, 0x4d, 0x42, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x0c, 0x00, 0x00, 0x00,
        0x66, 0x69, 0x78, 0x74, 0x75, 0x72, 0x65, 0x2f, 0x73, 0x6b, 0x69, 0x6e, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x80, 0x1f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1b, 0x4c, 0x4d, 0x42,
        0x00, 0x00, 0x00, 0x01, 0x0c, 0x00, 0x00, 0x00, 0x66, 0x69, 0x78, 0x74, 0x75, 0x72, 0x65, 0x2f,
        0x73, 0x6b, 0x69, 0x6e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    const r7_blob *bin, *pbin, *vs, *fs;
    R7N = 0;
    bin = r7_bin(R7_DECL);
    pbin = r7_bin(R7_PERM);
    vs = r7_spv(R7_VS_TEXT);
    fs = r7_spv(R7_FS_TEXT);
    {
        entry g[] = {
            R7_T(R7_TW_DECL, R7_DECL), R7_B(R7_TW_BIN, bin), R7_B(R7_TW_VS, vs), R7_B(R7_TW_FS, fs),
            R7_T(R7_TW_PERM, R7_PERM), R7_B(R7_TW_PBIN, pbin), R7_B(R7_TW_PVS, vs), R7_B(R7_TW_PFS, fs),
            R7_T("generated/decls/entitydef/ai/ordinary.decl", "{ edit = { unused = 1; } }"),
            R7_T("generated/decls/entitydef/ai/campaign_ancestor.decl", "{ class = \"idEntity\"; }"),
            R7_T("generated/decls/entitydef/ai/unrelated.decl", "{ class = \"idProp2\"; }"),
            R7_T("generated/decls/entitydef/ai/campaign_actor.decl", "{ inherit = \"ai/campaign_ancestor\"; edit = { aiConstants = { components = { ptr = { ptr[15] = { componentDecl = \"fixture/shared\"; } } } } fxDecl = \"fixture/first\"; renderModelInfo = { model = \"models/hull.lwo\"; } clipModelInfo = { type = \"CLIPMODEL_RENDERMODEL\"; } } }"),
            R7_T("generated/decls/aicomponent_waveblast/fixture/shared.decl", "{ edit = { shieldEntityDef = \"fixture/shield\"; } }"),
            R7_T("generated/decls/aicomponent_flight/fixture/shared.decl", "{ edit = {} }"),
            R7_T("generated/decls/entitydef/fixture/shield.decl", "{ edit = { renderModelInfo = { model = \"fixture/hull.break\"; } } }"),
            R7_T("generated/discreteanimation/models/fragments.dmodel", "cooked breakable geometry"),
            R7_T("generated/decls/breakable/fixture/hull.decl", "{\n model models/fragments.lwo\n explosion {\n fx fixture\\shatter\n }\n }"),
            R7_T("generated/decls/fx/fixture/shatter.decl", "{ edit = {} }"),
            R7_T("generated/cm/models/hull.bcm", "render-linked collision"),
            R7_T("generated/cm/models/box.bcm", "unrelated collision"),
            R7_T("generated/decls/fx/fixture/first.decl", "{ edit = { modelParms = { modelName = \"models/fixture.lwo\"; } } }"),
            R7_T("generated/decls/material/fixture/skin.decl", "{\n// fixture skin\nstageprogram\ttw\ntransmap1\ttextures/fixture_mask$bc7\n}\n"),
            R7_T("generated/image/textures/fixture_mask$bc7.bimage", "stage image"),
            R7_T("generated/decls/material/fixture/second.decl", "{\nstageprogram\ttwin\n}\n"),
            R7_T("generated/decls/renderprog/twin.decl", R7_DECL), R7_B("generated/renderprogs/twin_pc_vulkan.bin", bin),
            R7_B("generated/spirv/twin.vspv", vs), R7_B("generated/spirv/twin.fspv", fs),
            R7_T("generated/renderprogs/permutations/twin_0000000000000001.decl", R7_PERM),
            R7_B("generated/renderprogs/permutations/twin_0000000000000001_pc_vulkan.bin", pbin),
            R7_B("generated/spirv/generated/renderprogs/permutations/twin_0000000000000001.vspv", vs),
            R7_B("generated/spirv/generated/renderprogs/permutations/twin_0000000000000001.fspv", fs),
            { "cooked/model/models/fixture.bmodel", model, sizeof model, 0 },
            R7_T("generated/decls/renderprog/tp.decl", R7_DECL), R7_B("generated/renderprogs/tp_pc_vulkan.bin", bin),
            R7_B("generated/spirv/tp.vspv", vs), R7_B("generated/spirv/tp.fspv", fs),
            R7_T("generated/renderprogs/permutations/tp_0000000000000001.decl", R7_PERM),
            R7_B("generated/spirv/generated/renderprogs/permutations/tp_0000000000000001.vspv", vs),
            R7_B("generated/spirv/generated/renderprogs/permutations/tp_0000000000000001.fspv", fs),
        };
        entry s[] = {
            R7_T("generated/decls/renderprog/sw.decl", R7_DECL), R7_B("generated/renderprogs/sw_pc_vulkan.bin", bin),
            R7_B("generated/spirv/sw.vspv", vs), R7_B("generated/spirv/sw.fspv", fs),
            R7_T("generated/renderprogs/permutations/sw_0000000000000001.decl", R7_PERM),
            R7_B("generated/renderprogs/permutations/sw_0000000000000001_pc_vulkan.bin", pbin),
            R7_B("generated/spirv/generated/renderprogs/permutations/sw_0000000000000001.vspv", vs),
            R7_B("generated/spirv/generated/renderprogs/permutations/sw_0000000000000001.fspv", fs),
            { "cooked/model/models/hull.bmodel", model, sizeof model, 0 },
            { "cooked/model/models/box.bmodel", model, sizeof model, 0 },
            R7_T("generated/decls/entitydef/ai/ordinary.decl", "{ edit = { stock = 1; } }"),
            R7_T(R7_SNAP_DEF, R7_DEF),
        };
        write_container(d7, "gameresources", g, (int)(sizeof g / sizeof g[0]));
        write_container(d7, "snap_gameresources", s, (int)(sizeof s / sizeof s[0]));
    }
}

/* `text` with every CRLF turned into LF, as an export that normalised line
 * ends writes it, then `tail`. */
static void r7_write_lf(const char *dir, const char *request, const char *text, const char *tail)
{
    char *lf = (char *)malloc(strlen(text) + strlen(tail) + 1), *q = lf;
    const char *p;
    if (!lf) return;
    for (p = text; *p; p++) if (!(p[0] == '\r' && p[1] == '\n')) *q++ = *p;
    strcpy(q, tail);
    put_req(dir, "tident07", request, lf, strlen(lf));
    free(lf);
}

static void r7_write_bytes(const char *dir, const char *request, const r7_blob *blob)
{
    put_req(dir, "tident07", request, blob->p, blob->n);
}

/* Decl-grammar identity is textual: a copy differing only in line ends is the game's file (a pointer),
 * permutation decls included; an edited decl is an edit and an edited permutation is refused. */
static void test_text_identity(const char *tmp)
{
    char d7[MAX_PATH * 2], dir[MAX_PATH * 2], sha[65];
    sh_mb_bundle b;
    const sh_mb_file *f;
    const r7_blob *bin, *pbin, *vs, *fs;

    _snprintf_s(d7, sizeof d7, _TRUNCATE, "%s\\d7", tmp);
    make_install7(d7);
    bin = &R7B[0]; pbin = &R7B[1]; vs = &R7B[2]; fs = &R7B[3];
    sh_modstock_set_install(d7);

    /* The water case: the whole program, its two text decls exported as LF
     * (the program decl without its final newline), its binaries byte for
     * byte. An author's folder holds no shader file (modauthor.h sh_ma_shader_file): the build leaves all eight
     * out without a word. In a unit's composition every file is the game's: eight surfaces, nothing carried. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\text1", tmp);
    mt_write(dir, "mod.json", "{\"name\":\"Text identity\"}");
    r7_write_lf(dir, R7_TW_DECL, "{\r\n\tparms {\r\n\t\tstageSort sortTransSort\r\n\t}\r\n\thlsl_fp {\r\n\t\t#include \"water.inc\"\r\n\t}\r\n}", "");
    r7_write_lf(dir, R7_TW_PERM, R7_PERM, "");
    r7_write_bytes(dir, R7_TW_BIN, bin);
    r7_write_bytes(dir, R7_TW_VS, vs);
    r7_write_bytes(dir, R7_TW_FS, fs);
    r7_write_bytes(dir, R7_TW_PBIN, pbin);
    r7_write_bytes(dir, R7_TW_PVS, vs);
    r7_write_bytes(dir, R7_TW_PFS, fs);
    CHECK(sh_mb_build(dir, "tident07", &RESOLVER, &b) && b.errors == 0 && b.warnings == 0);
    if (b.errors) fprintf(stderr, "  shader files left out: %s\n", sh_mb_first_cause(&b));
    CHECK(b.file_count == 0 && b.stock_count == 0 && !b.edits);
    sh_mb_free(&b);
    CHECK(sh_mb_build_composition(dir, "tident07", &RESOLVER, &b) && b.errors == 0);
    if (b.errors) fprintf(stderr, "  text identity: %s\n", sh_mb_first_cause(&b));
    CHECK(b.file_count == 8 && b.stock_count == 8 && b.total_size == 0 && b.classes.surfaces == 8 && !b.edits);
    f = find(&b, R7_TW_PERM);
    hex_of(R7_PERM, sizeof R7_PERM - 1, sha);
    CHECK(f && f->stock && !f->absent && f->cls == SH_MB_CLASS_SURFACE && f->stock_source &&
          !strcmp(f->stock_source, R7_TW_PERM) && !strcmp(f->blob, sha) && f->size == sizeof R7_PERM - 1);
    f = find(&b, R7_TW_DECL);
    hex_of(R7_DECL, sizeof R7_DECL - 1, sha);
    CHECK(f && f->stock && f->cls == SH_MB_CLASS_SURFACE && !strcmp(f->blob, sha));
    CHECK(b.canonical && strstr(b.canonical, sha) != NULL);
    sh_mb_free(&b);

    /* A SnapMap decl copied with LF and one more final newline: the game's. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\text2", tmp);
    mt_write(dir, "mod.json", "{\"name\":\"Text identity\"}");
    r7_write_lf(dir, R7_SNAP_DEF, R7_DEF, "\n");
    CHECK(sh_mb_build(dir, "tident07", &RESOLVER, &b) && b.errors == 0 && b.stock_count == 1 && b.classes.surfaces == 1);
    f = find(&b, R7_SNAP_DEF);
    hex_of(R7_DEF, sizeof R7_DEF - 1, sha);
    CHECK(f && f->stock && !strcmp(f->blob, sha) && f->cls == SH_MB_CLASS_SURFACE);
    sh_mb_free(&b);

    /* An edited copy of it is still an edit, derived from its text. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\text3", tmp);
    mt_write(dir, "mod.json", "{\"name\":\"Text identity\"}");
    r7_write_lf(dir, R7_SNAP_DEF, "{\n\tinherit = \"prop\";\n\tedit = {\n\t\tsize = 8;\n\t}\n}\n", "");
    CHECK(sh_mb_build(dir, "tident07", &RESOLVER, &b) && b.errors == 0 && b.stock_count == 0 && b.edit_files == 1 && b.classes.edits == 1);
    if (b.errors) fprintf(stderr, "  edited copy: %s\n", sh_mb_first_cause(&b));
    f = find(&b, R7_SNAP_DEF);
    CHECK(f && !f->stock && f->edited && f->edit && strstr(f->edit, "\"set\"") != NULL);
    sh_mb_free(&b);

    /* An edited permutation decl is decl text, not a binary: a composition's refusal says
     * what to do instead. In an author's folder it is a shader file like any other, left out. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\text4", tmp);
    mt_write(dir, "mod.json", "{\"name\":\"Text identity\"}");
    r7_write_lf(dir, R7_TW_PERM, "{\n\tpermutations {\n\t\tdefault AMD_VK_EXTENSIONS\n\t}\n\tstate {\n"
                                 "\t\tblend GL_ONE GL_SRC_ALPHA\n\t}\n}\n", "");
    CHECK(sh_mb_build(dir, "tident07", &RESOLVER, &b) && b.errors == 0 && b.file_count == 0);
    sh_mb_free(&b);
    CHECK(!sh_mb_build_composition(dir, "tident07", &RESOLVER, &b) && b.errors == 1);
    CHECK_CAUSE(b, "edits the game's render-program permutation " R7_TW_PERM);
    CHECK(!strstr(sh_mb_first_cause(&b), "a binary"));
    sh_mb_free(&b);
}

/* The closure follows a material's shader: a campaign-only program comes whole (decl, .bin, SPIR-V and the
 * permutation's), a SnapMap program records only its name, and a missing permutation .bin fails the build. */
static int unit_game(void *ctx, const char *path, char sha[SH_MB_HASH_HEX+1], char *source, size_t cap)
{
    unsigned long long size;
    int present = sh_modstock_exists(path);
    (void)ctx;
    if (present != 1) return present;
    return sh_modstock_identify(path, sha, &size) == SH_MB_STOCK_OK &&
           sh_modstock_container(path, sha, source, cap) == SH_MB_STOCK_OK ? 1 : -1;
}

static void test_campaign_actor_unit(const char *tmp)
{
    static const char *const family[] = { R7_TW_DECL, R7_TW_BIN, R7_TW_VS, R7_TW_FS, R7_TW_PERM,
                                         R7_TW_PBIN, R7_TW_PVS, R7_TW_PFS };
    const sh_unit_env env = {unit_game};
    char archive[MAX_PATH*2], root[MAX_PATH*2], folder[MAX_PATH*2], *cause = NULL;
    const sh_mb_file *f;
    sh_mb_bundle b;
    sh_unit u;
    size_t i;
    _snprintf_s(archive,sizeof archive,_TRUNCATE,"%s\\parent-game",tmp);
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\parent-actors", tmp);
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\actors", root);
    make_install7(archive);
    sh_modstock_set_install(archive);
    mt_write(folder, "mod.json", "{\"name\":\"Campaign parents\",\"\\u0072equirements\":{}}");
    r7_write_lf(folder, "generated/decls/entitydef/mods/tident07/first.decl", "{ inherit = \"ai/campaign_actor\"; }", "");
    r7_write_lf(folder, "generated/decls/entitydef/mods/tident07/second.decl", "{ inherit = \"ai/ordinary\"; edit = { customMaterial = \"fixture/second\"; renderModelInfo = { model = \"models/box.lwo\"; } clipModelInfo = { type = \"CLIPMODEL_BOX\"; } } }", "");
    if (!sh_mb_build(folder,"tident07",&RESOLVER,&b)) {
        fprintf(stderr,"campaign actors: %s\n",sh_mb_first_cause(&b));
        CHECK(0); sh_mb_free(&b); return;
    }
    f = find(&b,"generated/decls/entitydef/mods/tident07/first.decl");
    CHECK(f && has_need(f,"entityDef","ai/campaign_actor"));
    f = find(&b,"generated/decls/entitydef/mods/tident07/second.decl");
    CHECK(f && !has_need(f,"entityDef","ai/ordinary"));
    CHECK(!find(&b,"generated/decls/entitydef/ai/ordinary.decl"));
    /* With no cards, the whole-map unit owns the campaign settings. */
    CHECK(!sh_mb_placeable(&b));
    if (sh_unit_of(&b,folder,SH_UNIT_ROOT_MAP,&env,&u,&cause)) {
        CHECK(u.manifest && strstr(u.manifest, "\"requirements\":{\"cvars\":{\"g_useImageBlackList\":\"0\",\"g_useResourceBlackList\":\"0\"}}"));
        CHECK(u.manifest && !strstr(u.manifest, "\"campaign_cvars\"") && !u.empty && u.files == 0);
        sh_unit_free(&u);
    } else { fprintf(stderr,"map: %s\n",cause ? cause : "?"); CHECK(0); }
    free(cause); cause = NULL;
    if (sh_unit_of(&b,folder,"mods/tident07/first",&env,&u,&cause)) {
        CHECK(u.manifest && !strstr(u.manifest, "\"requirements\""));
        CHECK(u.manifest && !strstr(u.manifest, "\"campaign_cvars\""));
        CHECK(u.manifest && strstr(u.manifest,"ai/campaign_actor.decl") && strstr(u.manifest,"fixture/skin.decl"));
        for (i=0; i<sizeof family/sizeof *family; i++) CHECK(strstr(u.manifest,family[i]));
        CHECK(!strstr(u.manifest,"twin") && !strstr(u.manifest,"fixture/second"));
        CHECK(strstr(u.manifest,"fixture_mask$bc7.bimage"));
        CHECK(strstr(u.manifest,"generated/cm/models/hull.bcm"));
        CHECK(strstr(u.manifest,"aicomponent_waveblast/fixture/shared.decl") && strstr(u.manifest,"entitydef/fixture/shield.decl"));
        CHECK(!strstr(u.manifest,"aicomponent_flight/fixture/shared.decl"));
        CHECK(strstr(u.manifest,"breakable/fixture/hull.decl") && strstr(u.manifest,"fx/fixture/shatter.decl"));
        CHECK(strstr(u.manifest,"generated/discreteanimation/models/fragments.dmodel"));
        sh_unit_free(&u);
    } else { fprintf(stderr,"first: %s\n",cause ? cause : "?"); CHECK(0); }
    free(cause); cause = NULL;
    if (sh_unit_of(&b,folder,"mods/tident07/second",&env,&u,&cause)) {
        CHECK(strstr(u.manifest,"twin_pc_vulkan.bin") && strstr(u.manifest,"twin_0000000000000001_pc_vulkan.bin"));
        CHECK(!strstr(u.manifest,"ai/campaign_actor.decl") && !strstr(u.manifest,R7_TW_BIN));
        CHECK(!strstr(u.manifest,"generated/cm/") && !strstr(u.manifest,"fixture_mask$bc7.bimage"));
        sh_unit_free(&u);
    } else { fprintf(stderr,"second: %s\n",cause ? cause : "?"); CHECK(0); }
    free(cause);
    sh_mb_free(&b);

    r7_write_lf(folder, "generated/decls/entitydef/ai/ordinary.decl", "{ edit = { stock = 1; } }", "");
    r7_write_lf(folder, "generated/decls/entitydef/ai/unrelated.decl", "{ class = \x22idProp2\x22; }", "");
    if (!sh_mb_build(folder, "tident07", &RESOLVER, &b)) { CHECK(0); sh_mb_free(&b); return; }
    CHECK(HO(cause, sh_mb_write(&b, folder, HO_P(0))));
    CHECK(sh_modserve_index_build(root) == 1);
    {
        const char *hash = b.hash;
        sh_modserve_plan plan;
        int unknown, ancestor = -1, parent = -1, child = -1;
        int steps = sh_modserve_plan_bundles(&hash, 1, &plan, &unknown);
        CHECK(steps > 0 && !unknown && !plan.blocked);
        for (int step = 0; step < steps; step++) {
            const char *name = plan.steps[step].name;
            if (!strcmp(name, "ai/campaign_ancestor")) ancestor = step;
            if (!strcmp(name, "ai/campaign_actor")) parent = step;
            if (!strcmp(name, "mods/tident07/first")) child = step;
            CHECK(strcmp(name, "ai/ordinary") && strcmp(name, "ai/unrelated"));
        }
        CHECK(ancestor >= 0 && ancestor < parent && parent < child);
        sh_modserve_plan_free(&plan);
    }
    sh_mb_free(&b);
}

static void test_shader_closure(const char *tmp)
{
    static const char *const whole[] = { R7_TW_DECL, R7_TW_BIN, R7_TW_VS, R7_TW_FS, R7_TW_PERM, R7_TW_PBIN, R7_TW_PVS,
                                         R7_TW_PFS };
    char d7[MAX_PATH * 2], dir[MAX_PATH * 2];
    sh_mb_bundle b;
    const sh_mb_file *f;
    size_t i;

    _snprintf_s(d7, sizeof d7, _TRUNCATE, "%s\\d7s", tmp);
    make_install7(d7);
    sh_modstock_set_install(d7);

    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\shade1", tmp);
    mt_write(dir, "mod.json", "{\"name\":\"Shader closure\"}");
    r7_write_lf(dir, "generated/decls/material/mods/tident07/water.decl", "{\nstageprogram\ttw\n}\n", "");
    CHECK(sh_mb_build(dir, "tident07", &RESOLVER, &b) && b.errors == 0 && b.warnings == 0);
    if (b.errors) fprintf(stderr, "  shader closure: %s\n", sh_mb_first_cause(&b));
    CHECK(b.file_count == 9 && b.stock_count == 8);
    for (i = 0; i < sizeof whole / sizeof whole[0]; i++) {
        f = find(&b, whole[i]);
        CHECK(f && f->stock && f->absent && f->closure && f->cls == SH_MB_CLASS_SURFACE && f->stock_source &&
              !strcmp(f->stock_source, whole[i]));
        if (!f) fprintf(stderr, "  shader closure lacks %s\n", whole[i]);
    }
    CHECK(has_note(&b, "8 game files borrowed for completeness"));
    sh_mb_free(&b);
    /* Stable: a rebuild after writing mod.json derives the same set and hash. */
    {
        char cause[HO_TEXT], hash[65];
        CHECK(sh_mb_build(dir, "tident07", &RESOLVER, &b) && HO(cause, sh_mb_write(&b, dir, HO_P(0))));
        memcpy(hash, b.hash, sizeof hash);
        sh_mb_free(&b);
        CHECK(sh_mb_build(dir, "tident07", &RESOLVER, &b) && b.errors == 0 && b.stock_count == 8 && !strcmp(b.hash, hash));
        sh_mb_free(&b);
    }

    /* SnapMap's own program: the name is a need, nothing is added. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\shade2", tmp);
    mt_write(dir, "mod.json", "{\"name\":\"Shader closure\"}");
    r7_write_lf(dir, "generated/decls/material/mods/tident07/glass.decl", "{\nstageprogram\tsw\n}\n", "");
    CHECK(sh_mb_build(dir, "tident07", &RESOLVER, &b) && b.errors == 0 && b.file_count == 1 && b.stock_count == 0 &&
          b.needs.stock == 1);
    f = find(&b, "generated/decls/material/mods/tident07/glass.decl");
    CHECK(f && f->need_count == 1 && has_need(f, "renderProg", "sw"));
    CHECK(!has_note(&b, "borrowed for completeness"));
    sh_mb_free(&b);

    /* A campaign program whose permutation has no .bin fails the build, so a partial program is never served. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\shade3", tmp);
    mt_write(dir, "mod.json", "{\"name\":\"Shader closure\"}");
    r7_write_lf(dir, "generated/decls/material/mods/tident07/broken.decl", "{\nstageprogram\ttp\n}\n", "");
    CHECK(!sh_mb_build(dir, "tident07", &RESOLVER, &b) && b.errors == 1);
    CHECK_CAUSE(b, "uses the campaign render program tp, but no archive holds its "
                   "generated/renderprogs/permutations/tp_0000000000000001_pc_vulkan.bin");
    sh_mb_free(&b);
}

/* An eighth install (D8): what a campaign material samples and what its program includes.
 *
 * The game's cooked material text writes every texture parm's image as a bare path, whatever the key is called,
 * and quotes only the strings its virtual texture is built from. A name with options is one file, the whole name
 * with its source extension ("k8/smoke.tga$bc7" is generated/image/k8/smoke.tga$bc7.bimage, never
 * k8/smoke$bc7.bimage). A virtual-textured material that also gives one of its source images to a texture parm
 * samples the standalone image too. A program's "#include" of a campaign-only file below decls/renderprogs/ is a
 * file the OpenGL build compiles the program from: the closure brings it and what it includes in turn, as the
 * game's own file, and an include SnapMap's archive holds adds nothing. */
#define K8_MAT    "generated/decls/material/k8/liquid.decl"
#define K8_VT     "generated/image/k8/vt_color.bimage"
#define K8_SMOKE  "generated/image/k8/smoke.tga$bc7.bimage"
#define K8_WRONG  "generated/image/k8/smoke$bc7.bimage"
#define K8_FLOW   "generated/image/k8/flow$bc7.bimage"
#define K8_PLAIN  "generated/image/k8/plain.bimage"
#define K8_ONLYVT "generated/image/k8/vt_only.bimage"
#define S8_IMG    "generated/image/s8/snapimg.bimage"
#define K8_INC    "decls/renderprogs/slime8.inc"
#define K8_INC2   "decls/renderprogs/noise8/cells.inc"
#define S8_INC    "decls/renderprogs/global8.inc"
#define K8_DECL   "generated/decls/renderprog/ip8.decl"
#define K8_BIN    "generated/renderprogs/ip8_pc_vulkan.bin"
#define K8_VS     "generated/spirv/ip8.vspv"
#define K8_FS     "generated/spirv/ip8.fspv"
#define K8_PERM   "generated/renderprogs/permutations/ip8_0000000000000001.decl"
#define K8_PBIN   "generated/renderprogs/permutations/ip8_0000000000000001_pc_vulkan.bin"
#define K8_PVS    "generated/spirv/generated/renderprogs/permutations/ip8_0000000000000001.vspv"
#define K8_PFS    "generated/spirv/generated/renderprogs/permutations/ip8_0000000000000001.fspv"
static const char K8_MAT_TEXT[] =
    "{\r\nstageprogram\tip8\r\ndiffusemap\t\"k8/vt_color\"\r\nbumpmap\t\"k8/vt_only\"\r\n"
    "usevirtualmapping\t1.000000\r\ntransmap\tk8/vt_color\r\nsparediffusemap\tk8/smoke.tga$bc7\r\n"
    "flowmap\tk8/flow$bc7\r\ntilingpatternmap\tk8/plain\r\nenvmap\ts8/snapimg\r\nmaskmap\tk8/missing\r\n}\r\n";
static const char K8_DECL_TEXT[] =
    "{\r\n\tparms {\r\n\t\tstageSort sortTransSort\r\n\t}\r\n\thlsl_fp {\r\n\t\t#include \"slime8.inc\"\r\n"
    "\t\t#include \"global8.inc\"\r\n\t\t// #include \"commented8.inc\"\r\n\t}\r\n}\r\n";
static const char K8_INC_TEXT[] = "#include \"noise8/cells.inc\"\r\nfloat slime8( float x ) { return cells8( x ); }\r\n";
static const char K8_INC2_TEXT[] = "float cells8( float x ) { return x; }\r\n";
static const char S8_INC_TEXT[] = "float global8;\r\n";
static const char K8_VMTR[] = "26\t// file format version\r\n1\t// num vmtrs\r\n"
                              "     0      0  1920  1920     0          0   -46041280 \"k8/liquid\"\r\n";

static void make_install8(const char *d8)
{
    static const unsigned char img[] = "cooked image";
    const r7_blob *bin, *pbin, *vs, *fs;
    R7N = 0;
    bin = r7_bin(K8_DECL_TEXT);
    pbin = r7_bin(R7_PERM);
    vs = r7_spv(R7_VS_TEXT);
    fs = r7_spv(R7_FS_TEXT);
    {
        entry g[] = {
            R7_T(K8_MAT, K8_MAT_TEXT),
            { K8_VT, img, sizeof img - 1, 0, 0 }, { K8_SMOKE, img, sizeof img - 1, 0, 0 },
            { K8_FLOW, img, sizeof img - 1, 0, 0 }, { K8_PLAIN, img, sizeof img - 1, 0, 0 },
            { K8_ONLYVT, img, sizeof img - 1, 0, 0 },
            R7_T(K8_DECL, K8_DECL_TEXT), R7_B(K8_BIN, bin), R7_B(K8_VS, vs), R7_B(K8_FS, fs),
            R7_T(K8_PERM, R7_PERM), R7_B(K8_PBIN, pbin), R7_B(K8_PVS, vs), R7_B(K8_PFS, fs),
            R7_T(K8_INC, K8_INC_TEXT), R7_T(K8_INC2, K8_INC2_TEXT),
        };
        entry s[] = { { S8_IMG, img, sizeof img - 1, 0, 0 }, R7_T(S8_INC, S8_INC_TEXT) };
        write_container(d8, "gameresources", g, (int)(sizeof g / sizeof g[0]));
        write_container(d8, "snap_gameresources", s, (int)(sizeof s / sizeof s[0]));
    }
    put_rel(d8, "virtualtextures\\_vmtr.vmtr", K8_VMTR, sizeof K8_VMTR - 1);
}

static void test_closure_texture_parms(const char *tmp)
{
    static const char *const added[] = { K8_MAT, K8_VT, K8_SMOKE, K8_FLOW, K8_PLAIN, K8_DECL, K8_BIN, K8_VS, K8_FS,
                                         K8_PERM, K8_PBIN, K8_PVS, K8_PFS, K8_INC, K8_INC2 };
    char d8[MAX_PATH * 2], dir[MAX_PATH * 2];
    sh_mb_bundle b;
    const sh_mb_file *f;
    size_t i;

    _snprintf_s(d8, sizeof d8, _TRUNCATE, "%s\\d8", tmp);
    make_install8(d8);
    sh_modstock_set_install(d8);

    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\parm1", tmp);
    mt_write(dir, "mod.json", "{\"snapmap-plus\":{\"format\":2,\"salt\":\"tfx00000\"},\"name\":\"Texture parm test\"}");
    mt_write(dir, "decls\\ribbon\\a.decl", "{\r\n\tedit = {\r\n\t\tmaterial = \"k8/liquid\";\r\n\t}\r\n}\r\n");
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0);
    if (b.errors) fprintf(stderr, "  texture parms: %s\n", sh_mb_first_cause(&b));
    CHECK(b.stock_count == sizeof added / sizeof added[0] && b.file_count == b.stock_count + 1);
    for (i = 0; i < sizeof added / sizeof added[0]; i++) {
        f = find(&b, added[i]);
        CHECK(f && f->stock && f->absent && f->closure && f->stock_source && !strcmp(f->stock_source, added[i]));
        if (!f) fprintf(stderr, "  texture parms: the closure lacks %s\n", added[i]);
    }
    /* Not the name without its extension, not an image only the virtual texture's pages hold, not SnapMap's own
     * image or include, and nothing for a parm whose image no archive holds. */
    CHECK(!find(&b, K8_WRONG) && !find(&b, K8_ONLYVT) && !find(&b, S8_IMG) && !find(&b, S8_INC));
    CHECK(!find(&b, "generated/image/k8/missing.bimage") && !find(&b, "decls/renderprogs/commented8.inc"));
    sh_mb_free(&b);

    /* The game's include is never a mod's file to ship, changed or not: an author's folder that holds a changed
     * copy builds as if it were not there (the closure still points at DOOM's), a composition that holds one is
     * refused. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\parm2", tmp);
    mt_write(dir, "mod.json", "{\"snapmap-plus\":{\"format\":2,\"salt\":\"tfx00000\"},\"name\":\"Texture parm test\"}");
    mt_write(dir, "decls\\ribbon\\a.decl", "{\r\n\tedit = {\r\n\t\tmaterial = \"k8/liquid\";\r\n\t}\r\n}\r\n");
    put_rel(dir, "native\\decls\\renderprogs\\slime8.inc", "float slime8( float x ) { return 0.0; }\r\n", 41);
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0 && b.warnings == 0);
    if (b.errors) fprintf(stderr, "  changed include: %s\n", sh_mb_first_cause(&b));
    f = find(&b, K8_INC);
    CHECK(f && f->stock && f->absent && f->closure && f->stock_source && !strcmp(f->stock_source, K8_INC));
    CHECK(b.stock_count == sizeof added / sizeof added[0] && b.file_count == b.stock_count + 1);
    sh_mb_free(&b);
    CHECK(!sh_mb_build_composition(dir, NULL, &RESOLVER, &b) && b.errors >= 1);
    CHECK_CAUSE(b, "may not ship: a shared render-program include");
    sh_mb_free(&b);

    /* The game's include unchanged is the game's own file: a pointer, as the campaign content's composition
     * holds it once the closure above has brought it. An author's copy of it is left out like the changed one. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\parm3", tmp);
    mt_write(dir, "mod.json", "{\"snapmap-plus\":{\"format\":2,\"salt\":\"tfx00000\"},\"name\":\"Texture parm test\"}");
    mt_write(dir, "decls\\ribbon\\a.decl", "{\r\n\tedit = {\r\n\t\tmaterial = \"k8/liquid\";\r\n\t}\r\n}\r\n");
    put_rel(dir, "native\\decls\\renderprogs\\slime8.inc", K8_INC_TEXT, sizeof K8_INC_TEXT - 1);
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0);
    f = find(&b, K8_INC);
    CHECK(f && f->stock && f->absent && f->closure);
    sh_mb_free(&b);
    CHECK(sh_mb_build_composition(dir, NULL, &RESOLVER, &b) && b.errors == 0);
    if (b.errors) fprintf(stderr, "  unchanged include: %s\n", sh_mb_first_cause(&b));
    f = find(&b, K8_INC);
    CHECK(f && f->stock && !f->absent && !f->closure && f->cls == SH_MB_CLASS_SURFACE && f->stock_source &&
          !strcmp(f->stock_source, K8_INC));
    f = find(&b, K8_INC2);
    CHECK(f && f->stock && f->absent && f->closure);
    CHECK(b.stock_count == sizeof added / sizeof added[0] && b.file_count == b.stock_count + 1);
    sh_mb_free(&b);
}

/* Change only a composed shader's permutation vertex, with both mod trees left intact. */
static void test_program_sync(const char *tmp)
{
    const char *program = "snapmapplus/testframes";
    char store[MAX_PATH], flame[MAX_PATH], plain[MAX_PATH], archive[MAX_PATH], names[8][256];
    snprintf(store, sizeof store, "%s\\prog-store", tmp);
    snprintf(flame, sizeof flame, "%s\\flame", store);
    snprintf(plain, sizeof plain, "%s\\plain", store);
    mt_write(flame, "mod.json", "{\"name\":\"Flame\"}");
    mt_write(flame, "materials\\flame.decl", "{\n stageprogram \"snapmapplus/testframes\"\n}");
    mt_write(plain, "mod.json", "{\"name\":\"Plain\"}");
    mt_write(plain, "entities\\simple.decl", "{\n class = \"idEntity\";\n}");
    CHECK(sh_ms_set_root(store));
    const char *patterns[] = {
        "generated/decls/renderprog/%s.decl", "generated/renderprogs/%s_pc_vulkan.bin",
        "generated/spirv/%s.vspv", "generated/spirv/%s.fspv", "generated/renderprogs/permutations/%s_0000000000000001.decl",
        "generated/renderprogs/permutations/%s_0000000000000001_pc_vulkan.bin",
        "generated/spirv/generated/renderprogs/permutations/%s_0000000000000001.vspv",
        "generated/spirv/generated/renderprogs/permutations/%s_0000000000000001.fspv"
    };
    for (unsigned k = 0; k < 8; ++k) snprintf(names[k], sizeof names[k], patterns[k], program);
    R7N = 0;
    const r7_blob *bin = r7_bin(R7_DECL), *pbin = r7_bin(R7_PERM), *vs = r7_spv(R7_VS_TEXT), *fs = r7_spv(R7_FS_TEXT);
    r7_blob pvs = *vs;
    entry game[] = { R7_T(names[0], R7_DECL), R7_B(names[1], bin), R7_B(names[2], vs), R7_B(names[3], fs),
                     R7_T(names[4], R7_PERM), R7_B(names[5], pbin), R7_B(names[6], (&pvs)), R7_B(names[7], fs) };
    entry snap[] = { R7_T(R7_SNAP_DEF, R7_DEF) };
    for (int revision = 0; revision < 2; ++revision) {
        sh_ms_sync_stats stats;
        snprintf(archive, sizeof archive, "%s\\prog%d", tmp, revision);
        pvs.p[8] = (unsigned char)revision;
        write_container(archive, "gameresources", game, 8);
        write_container(archive, "snap_gameresources", snap, 1);
        sh_modstock_set_install(archive);
        CHECK(sh_ms_sync_pending() == (revision ? 1 : 2));
        g_log_n = 0;
        CHECK(sh_ms_sync(&RESOLVER, &stats) && stats.rebuilt == (revision ? 1u : 2u) && !stats.failed);
        if (stats.failed) fprintf(stderr, "shader sync: %s\n", g_log);
        CHECK(sh_ms_sync_pending() == 0);
        sh_mb_bundle bundle;
        char hash[65];
        sh_mb_sha256_hex(pvs.p, pvs.n, hash);
        CHECK(sh_mb_load_folder(flame, &bundle));
        const sh_mb_file *file = find(&bundle, names[6]);
        CHECK(file && file->stock && !strcmp(file->blob, hash));
        sh_mb_free(&bundle);
    }
    sh_ms_set_root(NULL);
}

/* A file's first bytes rule a same-size entry out before it is decoded: only an entry that starts as the file does
 * is hashed, the answer is the one hashing every entry gives, and a build's files can have the heads read together. */
static void test_head_filter(const char *tmp, const char *d1)
{
    char d3[MAX_PATH * 2], src[HO_TEXT + 1], h[65];
    unsigned char near_late[300];
    const char *copy = "generated/image/mods/tl1c0000/q/elsewhere.bimage";
    unsigned long long size = 300;
    sh_modstock_stats ss;

    _snprintf_s(d3, sizeof d3, _TRUNCATE, "%s\\d3", tmp);
    sh_modstock_reset();
    sh_modstock_set_install(d3);
    /* 103 rows hold 300-byte images (SnapMap's two/v, a/000..a/099, the campaign's two/v, z/late): each head is read,
     * and the one row that starts as the file does is the only one hashed. */
    hex_of(LATE_B, sizeof LATE_B, h);
    CHECK(HO(src, sh_modstock_match(copy, 300, h, LATE_B, SH_MB_STOCK_HEAD, HO_P(0))) == SH_MB_STOCK_OK && !strcmp(src, D3_LATE));
    sh_modstock_get_stats(&ss);
    CHECK(ss.slices_hashed == 1 && ss.heads_read == 103);
    sh_modstock_stats_free(&ss);
    /* The same head over other bytes: the row is considered, its hash decides, and nothing is read again. */
    memcpy(near_late, LATE_B, sizeof near_late);
    near_late[299] ^= 0xff;
    hex_of(near_late, sizeof near_late, h);
    CHECK(HO(src, sh_modstock_match(copy, 300, h, near_late, SH_MB_STOCK_HEAD, HO_P(0))) == SH_MB_STOCK_ABSENT && !src[0]);
    sh_modstock_get_stats(&ss);
    CHECK(ss.slices_hashed == 1 && ss.heads_read == 103);
    sh_modstock_stats_free(&ss);
    /* Fewer first bytes than a row's head rule nothing out: every row up to the match is hashed, as with none. */
    hex_of(D3_IMG[50], 300, h);
    CHECK(HO(src, sh_modstock_match(copy, 300, h, D3_IMG[50], 10, HO_P(0))) == SH_MB_STOCK_OK && !strcmp(src, D3_NAMES[50]));
    sh_modstock_get_stats(&ss);
    CHECK(ss.slices_hashed == 53 && ss.heads_read == 103);
    sh_modstock_stats_free(&ss);

    /* A build names its files first: the heads of every row one of them could copy are read then, and the match
     * that follows reads none. A size no row has, an empty file and a NULL name ask for nothing. */
    sh_modstock_reset();
    sh_modstock_set_install(d3);
    {
        const char *requests[4] = { copy, "generated/image/mods/tl1c0000/q/other.bimage", NULL, "generated/image/mods/tl1c0000/q/none.bimage" };
        unsigned long long sizes[4] = { 300, 300, 300, 0 };
        sh_modstock_expect(requests, sizes, 4);
        sh_modstock_expect(requests, &size, 0);
        sh_modstock_expect(NULL, sizes, 4);
    }
    sh_modstock_get_stats(&ss);
    CHECK(ss.slices_hashed == 0 && ss.heads_read == 103);
    sh_modstock_stats_free(&ss);
    hex_of(LATE_B, sizeof LATE_B, h);
    CHECK(HO(src, sh_modstock_match(copy, 300, h, LATE_B, SH_MB_STOCK_HEAD, HO_P(0))) == SH_MB_STOCK_OK && !strcmp(src, D3_LATE));
    sh_modstock_get_stats(&ss);
    CHECK(ss.slices_hashed == 1 && ss.heads_read == 103);
    sh_modstock_stats_free(&ss);

    /* A compressed row's head is decoded from its first stored bytes: SnapMap's b.bimage (other bytes, stored plain)
     * is ruled out, the campaign's deflated one is hashed and matches. A file shorter than a head is its own head. */
    sh_modstock_reset();
    sh_modstock_set_install(d1);
    hex_of(IMG_B, sizeof IMG_B, h);
    CHECK(HO(src, sh_modstock_match("generated/image/mods/tstock00/b_copy.bimage", sizeof IMG_B, h, IMG_B, SH_MB_STOCK_HEAD, HO_P(0))) ==
          SH_MB_STOCK_OK && !strcmp(src, P_IMAGE));
    sh_modstock_get_stats(&ss);
    CHECK(ss.slices_hashed == 1 && ss.heads_read == 2);
    sh_modstock_stats_free(&ss);
    hex_of(ANIM_C, sizeof ANIM_C, h);
    CHECK(HO(src, sh_modstock_match("cooked/anim/mods/tstock00/c_copy.bmd6anim", sizeof ANIM_C, h, ANIM_C, sizeof ANIM_C, HO_P(0))) ==
          SH_MB_STOCK_OK && !strcmp(src, P_ANIM));
    hex_of(OWN, sizeof OWN, h);
    CHECK(HO(src, sh_modstock_match("generated/image/mods/tstock00/own.bimage", sizeof OWN, h, OWN, sizeof OWN, HO_P(0))) ==
          SH_MB_STOCK_ABSENT);
    sh_modstock_reset();
}

static void bl_put_be32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

static void bl_put_le32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

static size_t bl_make_bmd6model(unsigned char *buf, const char *skl, const char *mat)
{
    size_t sl = strlen(skl), ml = strlen(mat), at = 12;
    memset(buf, 0, 512);
    bl_put_be32(buf + 0, 0x2b024d4du);
    bl_put_le32(buf + at, (uint32_t)sl); at += 4;
    memcpy(buf + at, skl, sl); at += sl;
    at += 25 + 4 + 2 + 24 + 4 + 36 + 4;
    bl_put_be32(buf + at, 1u); at += 4;
    bl_put_le32(buf + at, (uint32_t)ml); at += 4;
    memcpy(buf + at, mat, ml); at += ml + 12;
    bl_put_be32(buf + at, 0x2b024d4du); at += 4;
    return at;
}

static void test_snapmap_blacklist_closure_and_stock_rewrite(const char *tmp)
{
    static const char hg_md6[] =
        "{\r\n\tinit {\r\n\t\tmesh \"md6/characters/monsters/spider_mastermind/base/assets/mesh/spider_mastermind.md6mesh\"\r\n\t}\r\n"
        "\tevents {\r\n\t\tsound \"effects/gore/gore_bolt_on_guts_glorykill\"\r\n\t}\r\n}\r\n";
    static const char smm_mat[] =
        "{\r\n\tdiffusemap\t\"models/monsters/spidermastermind/brain_damage\"\r\n}\r\n";
    static const char cyb_mat[] =
        "{\r\n\tdiffusemap\t\"models/monsters/cyberdemon/cyberdemon_body_d\"\r\n}\r\n";
    static const char required[] = "{\"cvars\":{\"g_useImageBlackList\":\"0\",\"g_useResourceBlackList\":\"0\"}}";
    unsigned char smm_mesh[512], cyb_mesh[512], skl_b[64], img_smm[80], img_cyb[80], dummy[16];
    size_t smm_len, cyb_len, i;
    char dbl[MAX_PATH * 2], dir[MAX_PATH * 2], sdir[MAX_PATH * 2];
    sh_mb_bundle b;
    sh_unit u;
    char *why = NULL;

    for (i = 0; i < sizeof skl_b; i++) skl_b[i] = (unsigned char)(i + 1);
    for (i = 0; i < sizeof img_smm; i++) img_smm[i] = (unsigned char)(i * 3 + 7);
    for (i = 0; i < sizeof img_cyb; i++) img_cyb[i] = (unsigned char)(i * 5 + 11);
    memset(dummy, 0x42, sizeof dummy);
    smm_len = bl_make_bmd6model(smm_mesh, "md6/smm/base.md6skl", "models/monsters/spidermastermind/spidermastermind_body");
    cyb_len = bl_make_bmd6model(cyb_mesh, "md6/smm/base.md6skl", "models/monsters/cyberdemon/cyberdemon_body");

    _snprintf_s(dbl, sizeof dbl, _TRUNCATE, "%s\\dbl", tmp);
    {
        entry g[] = {
            { "generated/image/campaign_unused.bimage", dummy, sizeof dummy, 0, 0 }
        };
        entry s[] = {
            { "generated/decls/md6def/zion/characters/monsters/talisman_guard/base/talisman_guard.md6.decl",
              (const unsigned char *)hg_md6, sizeof hg_md6 - 1, 0, 0 },
            { "generated/basemodel/md6/characters/monsters/spider_mastermind/base/assets/mesh/spider_mastermind.bmd6model",
              smm_mesh, smm_len, 0, 0 },
            { "generated/basemodel/md6/characters/monsters/cyberdemon/base/assets/mesh/cyberdemon.bmd6model",
              cyb_mesh, cyb_len, 0, 0 },
            { "generated/skeleton/md6/smm/base.bmd6skl", skl_b, sizeof skl_b, 0, 0 },
            { "generated/decls/material/models/monsters/spidermastermind/spidermastermind_body.decl",
              (const unsigned char *)smm_mat, sizeof smm_mat - 1, 0, 0 },
            { "generated/decls/material/models/monsters/cyberdemon/cyberdemon_body.decl",
              (const unsigned char *)cyb_mat, sizeof cyb_mat - 1, 0, 0 },
            { "generated/image/models/monsters/spidermastermind/brain_damage.bimage",
              img_smm, sizeof img_smm, 0, 0 },
            { "generated/image/models/monsters/cyberdemon/cyberdemon_body_d.bimage",
              img_cyb, sizeof img_cyb, 0, 0 },
        };
        write_container(dbl, "gameresources", g, 1);
        write_container(dbl, "snap_gameresources", s, 8);
    }
    sh_modstock_set_install(dbl);

    CHECK(sh_mb_snapmap_resource_blacklisted("md6Def", "zion/characters/monsters/talisman_guard/base/talisman_guard.md6") == 1);
    CHECK(sh_mb_snapmap_resource_blacklisted("material", "models/monsters/spidermastermind/spidermastermind_body") == 1);
    CHECK(sh_mb_snapmap_resource_blacklisted("material", "models/characters/mp/Phoenix01/torso") == 1);
    CHECK(sh_mb_snapmap_resource_blacklisted("loadoutArmor", "mp_phoenix_02") == 1);
    CHECK(sh_mb_snapmap_resource_blacklisted("material", "models/monsters/cyberdemon/cyberdemon_body") == 0);
    CHECK(sh_mb_snapmap_image_blacklisted("models/monsters/cyberdemon/cyberdemon_body_d") == 1);
    CHECK(sh_mb_snapmap_image_blacklisted("models/monsters/spidermastermind/brain_damage$smoothness=foo") == 1);
    CHECK(sh_mb_snapmap_image_blacklisted("generated/image/env/default_hdr_prefiltered.bimage") == 1);

    /* A mod referencing snap_gameresources assets blocked by g_useResourceBlackList, g_useImageBlackList or
     * transitive .bmd6model material taint closes over them and records both blacklist cvars. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\bl_mod", tmp);
    mt_write(dir, "mod.json", "{\"snapmap-plus\":{\"format\":2,\"salt\":\"tblmod00\"},\"name\":\"Blacklist closure\"}");
    mt_write(dir, "decls\\animweb\\sync.decl",
             "{\r\n\tprops {\r\n\t\tmodelInfos {\r\n"
             "\t\t\t\"zion/characters/monsters/talisman_guard/base/talisman_guard.md6\" \"\"\r\n"
             "\t\t}\r\n\t}\r\n}\r\n");
    mt_write(dir, "meshes\\cyber_preview.md6.decl",
             "{\r\n\tinit {\r\n"
             "\t\tmesh \"md6/characters/monsters/cyberdemon/base/assets/mesh/cyberdemon.md6mesh\"\r\n"
             "\t}\r\n}\r\n");
    CHECK(sh_mb_build(dir, NULL, &RESOLVER, &b) && b.errors == 0);
    if (b.errors) fprintf(stderr, "  blacklist closure: %s\n", sh_mb_first_cause(&b));
    CHECK(find(&b, "generated/decls/md6def/zion/characters/monsters/talisman_guard/base/talisman_guard.md6.decl") != NULL);
    CHECK(find(&b, "generated/basemodel/md6/characters/monsters/spider_mastermind/base/assets/mesh/spider_mastermind.bmd6model") != NULL);
    CHECK(find(&b, "generated/decls/material/models/monsters/spidermastermind/spidermastermind_body.decl") != NULL);
    CHECK(find(&b, "generated/image/models/monsters/spidermastermind/brain_damage.bimage") != NULL);
    CHECK(find(&b, "generated/image/models/monsters/cyberdemon/cyberdemon_body_d.bimage") != NULL);
    /* Non-tainted mesh and non-resource-blacklisted material are bridged, not added to the manifest. */
    CHECK(find(&b, "generated/basemodel/md6/characters/monsters/cyberdemon/base/assets/mesh/cyberdemon.bmd6model") == NULL);
    CHECK(find(&b, "generated/decls/material/models/monsters/cyberdemon/cyberdemon_body.decl") == NULL);
    CHECK(b.requirements && !strcmp(b.requirements, required));
    sh_mb_free(&b);

    /* Direct stock unit closure for a snap_gameresources blacklisted md6Def is non-empty, and composing a
     * stock decl carrying a missing "effects/..." string under zzstock0 or a mod salt never rewrites it to mods/<salt>/. */
    CHECK(sh_unit_stock("zion/characters/monsters/talisman_guard/base/talisman_guard.md6", &u, &why) && !u.empty && u.pointers == 4);
    free(why);
    sh_unit_free(&u);

    _snprintf_s(sdir, sizeof sdir, _TRUNCATE, "%s\\bl_zzstock", tmp);
    mt_write(sdir, "mod.json",
             "{\"name\":\"DOOM campaign content\","
             "\"requirements\":{\"cvars\":{\"g_useImageBlackList\":\"0\",\"g_useResourceBlackList\":\"0\"}},"
             "\"snapmap-plus\":{\"format\":2,\"salt\":\"zzstock0\"}}");
    put_req(sdir, "zzstock0",
            "generated/decls/md6def/zion/characters/monsters/talisman_guard/base/talisman_guard.md6.decl",
            hg_md6, sizeof hg_md6 - 1);
    CHECK(sh_mb_build_composition(sdir, "zzstock0", &RESOLVER, &b) && b.errors == 0);
    if (b.errors) fprintf(stderr, "  zzstock0 composition: %s\n", sh_mb_first_cause(&b));
    CHECK(b.canonical && !strstr(b.canonical, "mods/zzstock0/"));
    sh_mb_free(&b);
}

/* Every native placement request in the installed SnapMap catalog is vanilla, including its logical spelling. */
static void native_placement(void *context, const char *path)
{
    char type[SH_MB_TYPE_CAP], where[32], *name = NULL;
    if (sh_modstock_container(path, NULL, where, sizeof where) != SH_MB_STOCK_OK || strcmp(where, "snap_gameresources"))
        return;
    if (!sh_mb_logical_name(path, type, &name)) return;
    if (!_stricmp(type, "entityDef") || !_stricmp(type, "snapEditorEntityDef") || !_stricmp(type, "snapModuleInfo") ||
        !_stricmp(type, "snapModule") || !_stricmp(type, "weapon")) {
        const char *spellings[] = {name, path};
        for (int i = 0; i < 2; i++) {
            sh_mb_stock_ptr *p = NULL;
            size_t count = 0;
            char *why = NULL;
            int ok = sh_mb_stock_closure(spellings[i], &p, &count, &why);
            if (!ok || count) fprintf(stderr, "native placement %s: %zu pointers (%s)\n", spellings[i], count, why ? why : "");
            CHECK(ok && count == 0);
            sh_mb_stock_ptrs_free(p, count);
            free(why);
        }
        (*(size_t *)context)++;
    }
    free(name);
}

static void native_catalog(const char *exe)
{
    const char *prefixes[] = {"generated/decls/entitydef/", "generated/decls/snapeditorentitydef/",
                              "generated/decls/snapmoduleinfo/", "maps/modules/", "generated/decls/weapon/"};
    char *dir = _strdup(exe);
    char *slash = dir ? strrchr(dir, '\\') : NULL, *other = dir ? strrchr(dir, '/') : NULL;
    if (!slash || (other && other > slash)) slash = other;
    CHECK(slash != NULL);
    if (!slash) { free(dir); return; }
    *slash = 0;
    sh_modstock_set_install(dir);
    sh_modstock_register();
    for (size_t i = 0; i < sizeof prefixes / sizeof *prefixes; i++) {
        size_t count = 0;
        CHECK(sh_modstock_list(prefixes[i], native_placement, &count) == SH_MB_STOCK_OK && count);
        printf("installed native placements: %s %zu rows\n", prefixes[i], count);
    }
    {
        sh_mb_stock_ptr *ptrs = NULL;
        size_t count = 99;
        char *why = NULL;
        CHECK(sh_mb_stock_closure("env/misc/dust_motes_a", &ptrs, &count, &why) && count == 0 && !why);
        sh_mb_stock_ptrs_free(ptrs, count);
        free(why);
    }
    sh_modstock_reset();
    free(dir);
}

int main(int argc, char **argv)
{
    char tmp[MAX_PATH], d1[MAX_PATH * 2], d2[MAX_PATH * 2], data[MAX_PATH * 2], doom[MAX_PATH * 2];
    DWORD n;
    CHECK(mt_temp_dir("modstock", tmp, sizeof tmp));
    _snprintf_s(d1, sizeof d1, _TRUNCATE, "%s\\d1", tmp);
    _snprintf_s(d2, sizeof d2, _TRUNCATE, "%s\\d2", tmp);
    make_installs(d1, d2);
    sh_modstock_register();
    test_bridge(d1);
    test_builder(tmp);
    test_renamed_names_dead(tmp);
    test_head_filter(tmp, d1);
    test_campaign_closure(tmp);
    test_closure_recomputed(tmp);
    test_closure_effects(tmp);
    test_whole_models(tmp);
    test_closure_store_path(tmp);
    test_text_identity(tmp);
    test_shader_closure(tmp);
    test_closure_texture_parms(tmp);
    test_program_sync(tmp);
    test_campaign_actor_unit(tmp);
    test_snapmap_blacklist_closure_and_stock_rewrite(tmp);
    sh_modstock_set_install(d1);
    test_store(tmp, d1, d2);
    sh_modstock_reset();
    mt_remove_tree(tmp);

    if (argc > 1 && argv[1][0]) native_catalog(argv[1]);
    n = GetEnvironmentVariableA("SH_MODSTOCK_DATA", data, sizeof data);
    if (n && n < sizeof data) {
        n = GetEnvironmentVariableA("SH_MODSTOCK_DOOM", doom, sizeof doom);
        if (n && n < sizeof doom) measure(data, doom);
        else printf("modstock_test: measurement skipped (SH_MODSTOCK_DOOM must name the install)\n");
    } else {
        printf("modstock_test: measurement skipped (set SH_MODSTOCK_DATA to a mods store, SH_MODSTOCK_DOOM to the install)\n");
    }
    sh_mb_set_stock_ops(NULL);
    if (g_failed) { fprintf(stderr, "modstock_test: %d of %d checks failed\n", g_failed, g_checks); return 1; }
    printf("modstock_test: bridge, builder, descriptor pointers, store, upload, download, serving and revision refusals pass (%d checks)\n",
           g_checks);
    return 0;
}
