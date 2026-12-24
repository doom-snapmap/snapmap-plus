/* modmodule_test -- a multiplayer map served as a SnapMap module from a bundle, over a synthetic install.
 *
 * Covers module typing and the snapModuleInfo request, the builder (authored decls, copies of game files as pointers,
 * restored stock decls, the loose .pages pointer), refusals of uninstalled or malformed content, and serving.
 * SH_MODMODULE_SOURCE and SH_MODMODULE_DOOM name a source mod folder and the install for a real-game build;
 * SH_MODMODULE_PREFAB may name a module prefab that must name the bundle's module. */
#include "heap_out.h"
#include "../src/backend/modauthor.h"
#include "module_catalog.h"
#include "sdk_module_compiler.h"
#include "../src/backend/modbundle.h"
#include "../src/backend/modlibrary.h"
#include "../src/backend/modserve.h"
#include "../src/backend/modstock.h"
#include "../src/backend/script/script_compile.h"
#include "../src/backend/module_prefab_map.h"
#include "../src/backend/modmanifest.h"
#include "../src/backend/mp_json.h"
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

/* The manifest reader activates bundles through the engine side (modserve_engine.c). */
int modserve_activate_bundles(const char *const *bundle_hashes, int n) { (void)bundle_hashes; (void)n; return 0; }

/* ------------------------------------------------------------ fixtures ---- */

#define MP        "maps/game/mp/t_arena/t_arena"
#define S_MODEL   MP "/_combo/_world.bmodel"
#define S_CM      MP "/_combo/world.bcm"
#define S_AAS     "generated/" MP "/t_arena.baas_monster48"
#define S_SBSP    MP "/t_arena.sbsp"
#define S_AMB     MP "/t_arena.ambientsh"
#define S_TOME    MP "/_combo/_world.tome"
#define S_PROBE   MP "/lightprobes/light_probe_1_compressed.bimage"
#define S_MAT     "generated/decls/material/textures/t_arena/wall.decl"
#define S_MEGA    MP "/mega.decl"
#define S_PAGES   "virtualtextures/maps/game/mp/t_arena/t_arena.pages"

#define ID        "tarenaaa"
#define MOD       "maps/modules/mods/" ID "/arena"
#define R_DECL    MOD ".decl"
#define R_INFO    "generated/decls/snapmoduleinfo/mods/" ID "/arena.decl"
#define R_MODEL   "maps/modules/palettes/mega_blessed/mods/" ID "/arena.bmodel"
#define R_CM      MOD "/_combo/world.bcm"
#define R_AAS     "generated/" MOD "/arena.baas_monster48"
#define R_SBSP    MOD "/arena.sbsp"
#define R_AMB     MOD "/arena.ambientsh"
#define R_TOME    MOD "/_combo/_world.tome"
#define R_PROBE   MOD "/lightprobes/light_probe_1_compressed.bimage"
#define R_MEGA    "generated/decls/material/" S_MEGA ".decl"

/* Write the file of the engine request `request` where the mod folder holds it: its author path. */
static void put_req(const char *dir, const char *request, const void *p, size_t n)
{
    char *at = sh_ma_path(ID, request), *c;
    if (!at) return;
    for (c = at; *c; c++) if (*c == '/') *c = '\\';
    put_rel(dir, at, p, n);
    free(at);
}

static const char MAT_TEXT[] = "{\r\n\tdiffusemap \"textures/t_arena/wall\"\r\n}\r\n";
static const char MEGA_TEXT[] = "{\r\nlandPageFile \"maps/game/mp/t_arena/t_arena\"\r\n}\r\n";
static const char MODULE_TEXT[] =
    "{\r\n\tedit = {\r\nmodule = {\r\n\tname = \"modules/mods/" ID "/arena.map\";\r\n"
    "\tportals = {\r\n\t\tnum = 1;\r\n\t}\r\n\tentities = {\r\n\t\tnum = 1;\r\n\t\titem[0] = {\r\n"
    "\t\t\tname = \"light_probe_1\";\r\n\t\t\ttext = \"{\\r\\n\\t\\tinherit = \\\"light/probe\\\";\\r\\n\\t}\";\r\n"
    "\t\t}\r\n\t}\r\n}\r\n\t}\r\n}\r\n";
static const char INFO_TEXT[] = "{\r\n\tedit = {\r\n\t\tmoduleType = \"MODULE_TYPE_C\";\r\n\t}\r\n}\r\n";
static unsigned char MODEL[400], CM[300], AAS[200], SBSP[120], AMB[160], TOME[90], PROBE[250], PAGES[180], JUNK[64];

static void make_install(const char *d)
{
    size_t i;
    for (i = 0; i < sizeof MODEL; i++) MODEL[i] = (unsigned char)(i * 7 + 1);
    for (i = 0; i < sizeof CM; i++) CM[i] = (unsigned char)(i * 5 + 2);
    for (i = 0; i < sizeof AAS; i++) AAS[i] = (unsigned char)(i * 3 + 3);
    for (i = 0; i < sizeof SBSP; i++) SBSP[i] = (unsigned char)(i ^ 0x33);
    for (i = 0; i < sizeof AMB; i++) AMB[i] = (unsigned char)(i ^ 0x44);
    for (i = 0; i < sizeof TOME; i++) TOME[i] = (unsigned char)(255 - i);
    for (i = 0; i < sizeof PROBE; i++) PROBE[i] = (unsigned char)(i * 11 + 4);
    for (i = 0; i < sizeof PAGES; i++) PAGES[i] = (unsigned char)(i ^ 0xa5);
    for (i = 0; i < sizeof JUNK; i++) JUNK[i] = (unsigned char)(i * 13 + 99);
    {
        entry g[] = {
            { S_MODEL, MODEL, sizeof MODEL, 0, 1 },
            { S_CM,    CM, sizeof CM, 1, 0 },
            { S_AAS,   AAS, sizeof AAS, 1, 1 },
            { S_SBSP,  SBSP, sizeof SBSP, 0, 0 },
            { S_AMB,   AMB, sizeof AMB, 0, 0 },
            { S_TOME,  TOME, sizeof TOME, 1, 0 },
            { S_PROBE, PROBE, sizeof PROBE, 0, 0 },
            { S_MAT,   (const unsigned char *)MAT_TEXT, sizeof MAT_TEXT - 1, 0, 0 },
            { S_MEGA,  (const unsigned char *)MEGA_TEXT, sizeof MEGA_TEXT - 1, 1, 0 },
        };
        entry s[] = { { "generated/decls/material/textures/snap/only.decl", (const unsigned char *)MAT_TEXT, sizeof MAT_TEXT - 1, 0, 0 } };
        write_container(d, "gameresources", g, (int)(sizeof g / sizeof g[0]));
        write_container(d, "snap_gameresources", s, 1);
    }
    put_rel(d, S_PAGES, PAGES, sizeof PAGES);   /* loose, at the install root like a real .pages */
}

static int stock_exists(void *ctx, const char *request) { (void)ctx; return sh_modstock_exists(request); }
static const sh_mb_resolver RESOLVER = { stock_exists, NULL };

static const sh_mb_file *find(const sh_mb_bundle *b, const char *request)
{
    size_t i;
    for (i = 0; i < b->file_count; i++) if (!strcmp(b->files[i].request, request)) return &b->files[i];
    return NULL;
}

/* A module mod: its two authored decls and copies of the game files it reuses, under its own names (the build turns
 * each identical copy into a borrow) or, for a restore, at the game's own name. */
static void make_module_mod(const char *dir, const char *decl_req, int with_info, const char *module_text)
{
    mt_write(dir, "mod.json", "{\"name\":\"Arena\",\"snapmap-plus\":{\"format\":2,\"salt\":\"" ID "\"}}");
    put_req(dir, R_MODEL, MODEL, sizeof MODEL);
    put_req(dir, R_CM, CM, sizeof CM);
    put_req(dir, R_AAS, AAS, sizeof AAS);
    put_req(dir, R_SBSP, SBSP, sizeof SBSP);
    put_req(dir, R_AMB, AMB, sizeof AMB);
    put_req(dir, R_TOME, TOME, sizeof TOME);
    put_req(dir, R_PROBE, PROBE, sizeof PROBE);
    put_req(dir, S_MAT, MAT_TEXT, sizeof MAT_TEXT - 1);
    put_req(dir, R_MEGA, MEGA_TEXT, sizeof MEGA_TEXT - 1);
    put_req(dir, S_PAGES, PAGES, sizeof PAGES);
    put_req(dir, decl_req, module_text, strlen(module_text));
    if (with_info) put_req(dir, R_INFO, INFO_TEXT, sizeof INFO_TEXT - 1);
}

static int slot_disagreements(const char *json, size_t len, const char *ref, size_t ref_len);

static void test_slots(void)
{
    static const char good[] =
        "{\"entities\":[{\"uniqueId\":0,\"entityDef\":{\"inherit\":\"cap\"}},{\"uniqueId\":1,\"entityDef\":{\"inherit\":\"cap\"}}],"
        "\"references\":{\"entityEntRefs\":{\"keyValues\":[0,1,2],\"values\":[-1,-1]},\"entityVarRefs\":{\"keyValues\":[0,0,0],\"values\":[]}}}";
    static const char bad[] =
        "{\"entities\":[{\"uniqueId\":0,\"entityDef\":{\"inherit\":\"cap\"}},{\"uniqueId\":1,\"entityDef\":{\"inherit\":\"cap\"}}],"
        "\"references\":{\"entityEntRefs\":{\"keyValues\":[0,1,1],\"values\":[-1]},\"entityVarRefs\":{\"keyValues\":[0,0,0],\"values\":[]}}}";
    CHECK(slot_disagreements(good, sizeof good - 1, NULL, 0) == 0);
    CHECK(slot_disagreements(bad, sizeof bad - 1, NULL, 0) == 2);
    CHECK(slot_disagreements(bad, sizeof bad - 1, good, sizeof good - 1) == 2);
    CHECK(slot_disagreements(good, sizeof good - 1, bad, sizeof bad - 1) == 2);
}

/* --------------------------------------------------------------- names ---- */

static void test_names(void)
{
    char type[64], name[512], info[512];
    CHECK(HO(name, sh_mb_logical_name(R_DECL, type, HO_P(0))) && !strcmp(type, "snapModule") && !strcmp(name, R_DECL));
    CHECK(HO(name, sh_mb_logical_name("maps/modules/classic/classic_90.decl", type, HO_P(0))) &&
          !strcmp(type, "snapModule"));
    /* The render model and the palette's own mega material are not modules. */
    CHECK(HO(name, sh_mb_logical_name(R_MODEL, type, HO_P(0))) && !strcmp(type, "model"));
    CHECK(HO(name, sh_mb_logical_name("maps/modules/palettes/mega_blessed/mega.decl", type, HO_P(0))) &&
          !strcmp(type, "material") && !strcmp(name, "maps/modules/palettes/mega_blessed/mega.decl"));
    CHECK(HO(name, sh_mb_logical_name(R_INFO, type, HO_P(0))) && !strcmp(type, "snapModuleInfo") &&
          !strcmp(name, "mods/" ID "/arena"));
    CHECK(HO(name, sh_mb_logical_name(R_MEGA, type, HO_P(0))) && !strcmp(type, "material") && !strcmp(name, S_MEGA));
    CHECK(HOS(info, sh_mb_module_info_request(R_DECL)) && !strcmp(info, R_INFO));
    CHECK(HOS(info, sh_mb_module_info_request("Maps/Modules/Mods/" ID "/Arena.decl")) && !strcmp(info, R_INFO));
    CHECK(!HOS(info, sh_mb_module_info_request(R_MODEL)));
    CHECK(!HOS(info, sh_mb_module_info_request("maps/modules/palettes/mega_blessed/mega.decl")));
    CHECK(!HOS(info, sh_mb_module_info_request("maps/game/mp/x.decl")));

    CHECK(sh_mb_pointer_only_kind(R_SBSP) && sh_mb_pointer_only_kind(R_AMB) && sh_mb_pointer_only_kind(R_TOME) &&
          sh_mb_pointer_only_kind(S_PAGES) && sh_mb_pointer_only_kind("X/Y.SBSP"));
    CHECK(!sh_mb_pointer_only_kind(R_PROBE) && !sh_mb_pointer_only_kind(R_CM) && !sh_mb_pointer_only_kind("a.sbsp/b.decl"));
    CHECK(!sh_mb_extension_allowed(R_SBSP) && !sh_mb_extension_allowed(S_PAGES));

    CHECK(sh_mb_stock_restore(S_MAT, S_MAT));
    CHECK(sh_mb_stock_restore(R_MEGA, S_MEGA));
    CHECK(sh_mb_stock_restore(S_PAGES, S_PAGES));
    CHECK(!sh_mb_stock_restore(R_CM, S_CM));                                   /* an alias, not a restore */
    CHECK(!sh_mb_stock_restore("generated/decls/material/" S_MEGA, S_MEGA));   /* missing the ".decl" the engine adds */
    CHECK(!sh_mb_stock_restore("generated/decls/notatype/" S_MEGA ".decl", S_MEGA));
    CHECK(!sh_mb_stock_restore("generated/decls/material/" S_MAT ".decl", S_MAT));   /* a generated source is not own-path */
    CHECK(!sh_mb_stock_restore(R_MEGA, NULL) && !sh_mb_stock_restore("", ""));
}

/* ------------------------------------------------------------- builder ---- */

static void test_builder(const char *tmp, const char *install)
{
    char dir[MAX_PATH * 2], path[MAX_PATH * 2], h[65];
    sh_mb_bundle b, back;
    const sh_mb_file *f;
    size_t i;

    sh_modstock_set_install(install);
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\arena", tmp);
    make_module_mod(dir, R_DECL, 1, MODULE_TEXT);
    CHECK(sh_mb_build(dir, "tarenaaa", &RESOLVER, &b));
    if (b.errors) fprintf(stderr, "  module build refused: %s\n", sh_mb_first_cause(&b));
    CHECK(b.errors == 0 && b.file_count == 12 && b.stock_count == 10);
    CHECK(b.total_size == sizeof MODULE_TEXT - 1 + sizeof INFO_TEXT - 1);
    f = find(&b, R_DECL);
    CHECK(f && !f->stock && f->is_module && !f->is_decl && !strcmp(f->ptype, "snapModule") && !strcmp(f->pname, R_DECL));
    CHECK(f && f->need_count == 0);
    f = find(&b, R_INFO);
    CHECK(f && !f->stock && f->is_decl && !strcmp(f->ptype, "snapModuleInfo"));
    f = find(&b, R_SBSP);
    CHECK(f && f->stock && !strcmp(f->stock_source, S_SBSP) && f->size == sizeof SBSP);
    f = find(&b, R_TOME);
    CHECK(f && f->stock && !strcmp(f->stock_source, S_TOME));
    f = find(&b, R_PROBE);
    CHECK(f && f->stock && !strcmp(f->ptype, "file"));   /* a probe image is requested by its path */
    f = find(&b, R_MODEL);
    CHECK(f && f->stock && !strcmp(f->ptype, "model"));
    f = find(&b, S_PAGES);
    sh_mb_sha256_hex(PAGES, sizeof PAGES, h);
    CHECK(f && f->stock && !strcmp(f->blob, h) && f->size == sizeof PAGES);
    /* Restored stock decls: outside the namespace, no shadows entry, typed. */
    f = find(&b, S_MAT);
    CHECK(f && f->stock && f->is_decl && !f->shadowed && !strcmp(f->ptype, "material"));
    f = find(&b, R_MEGA);
    CHECK(f && f->stock && f->is_decl && !strcmp(f->pname, S_MEGA) && !strcmp(f->stock_source, S_MEGA));
    CHECK(b.shadow_count == 0);
    CHECK(b.canonical && strstr(b.canonical, "\"provides\":{\"name\":\"" R_DECL "\",\"type\":\"snapModule\"}"));
    {
        char cause[HO_TEXT];
        CHECK(HO(cause, sh_mb_write(&b, dir, HO_P(0))));
    }
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\mod.json", dir);
    CHECK(sh_mb_load(path, &back));
    CHECK(!strcmp(back.hash, b.hash) && back.stock_count == 10 && back.file_count == 12);
    f = find(&back, R_DECL);
    CHECK(f && f->is_module);
    for (i = 0; i < back.file_count; i++) if (back.files[i].stock) CHECK(back.files[i].size == 0 || back.files[i].stock_source);
    sh_mb_free(&back);
    sh_mb_free(&b);

    /* Real worlds can carry Lua alongside the room. Check the same compiler
     * the acceptance build uses, including refusal of broken source. */
    {
        static const char good[] = "api = 1\nlocal room = 1\n";
        static const char bad[] = "api = 1\nlocal room = )\n";
        _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\scripted_room", tmp);
        make_module_mod(dir, R_DECL, 1, MODULE_TEXT);
        put_rel(dir, "scripts/room.lua", good, sizeof good - 1);
        CHECK(sh_mb_build(dir, "tarenaaa", &RESOLVER, &b));
        CHECK(b.errors == 0 && find(&b, R_DECL) && find(&b, "mods/" ID "/scripts/room.lua"));
        sh_mb_free(&b);
        put_rel(dir, "scripts/room.lua", bad, sizeof bad - 1);
        CHECK(!sh_mb_build(dir, "tarenaaa", &RESOLVER, &b));
        CHECK_CAUSE(b, "room.lua");
        sh_mb_free(&b);
    }

    /* A carried copy of an installed .sbsp is a pointer; one with other bytes is refused. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\arena_copy", tmp);
    make_module_mod(dir, R_DECL, 1, MODULE_TEXT);
    put_req(dir, MOD "/copy.sbsp", SBSP, sizeof SBSP);
    CHECK(sh_mb_build(dir, "tarenaaa", &RESOLVER, &b));
    CHECK(b.errors == 0 && (f = find(&b, MOD "/copy.sbsp")) && f->stock && !strcmp(f->stock_source, S_SBSP));
    sh_mb_free(&b);
    {
        static const char *const kinds[] = { MOD "/arena2.sbsp", MOD "/arena2.ambientsh", MOD "/_combo/x.tome",
                                             "virtualtextures/mods/" ID "/arena.pages", NULL };
        int k;
        for (k = 0; kinds[k]; k++) {
            _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\arena_carry%d", tmp, k);
            make_module_mod(dir, R_DECL, 1, MODULE_TEXT);
            put_req(dir, kinds[k], JUNK, sizeof JUNK);
            CHECK(!sh_mb_build(dir, "tarenaaa", &RESOLVER, &b));
            CHECK(b.errors == 1);
            CHECK_CAUSE(b, "can only be an unchanged copy of the game");
            sh_mb_free(&b);
        }
    }
    /* Without the stock reader the carried kind is refused at the walk. */
    {
        _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\arena_noreader", tmp);
        mt_write(dir, "mod.json", "{\"name\":\"Arena\"}");
        put_req(dir, MOD "/arena.sbsp", SBSP, sizeof SBSP);
        sh_mb_set_stock_ops(NULL);
        CHECK(!sh_mb_build(dir, "tarenaaa", NULL, &b));
        CHECK(b.errors >= 1);
        CHECK_CAUSE(b, "invalid sound or lighting data");
        sh_mb_free(&b);
        sh_modstock_register();
        sh_modstock_set_install(install);
    }
    /* A module without its snapModuleInfo. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\arena_noinfo", tmp);
    make_module_mod(dir, R_DECL, 0, MODULE_TEXT);
    CHECK(!sh_mb_build(dir, "tarenaaa", &RESOLVER, &b));
    CHECK(b.errors == 1);
    CHECK_CAUSE(b, "a snapModule needs its snapModuleInfo decls/snapmoduleinfo/arena.decl in the same mod");
    sh_mb_free(&b);
    /* A module outside maps/modules/mods/<id>/ is at a path DOOM does not hold under native/: refused with its folder, then its missing snapModuleInfo. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\arena_ns", tmp);
    make_module_mod(dir, "maps/modules/other/" ID "/arena.decl", 0, MODULE_TEXT);
    CHECK(!sh_mb_build(dir, "tarenaaa", &RESOLVER, &b));
    CHECK(b.errors == 2);
    CHECK_CAUSE(b, "native/maps/modules/other/" ID "/arena.decl is not one of DOOM's files, so it is the mod's own; move it to map-modules/other/" ID "/arena.decl.");
    sh_mb_free(&b);
    /* A malformed module decl. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\arena_bad", tmp);
    make_module_mod(dir, R_DECL, 1, "{\r\n\tedit = {\r\n");
    CHECK(!sh_mb_build(dir, "tarenaaa", &RESOLVER, &b));
    CHECK(b.errors == 1);
    CHECK_CAUSE(b, "is not a well-formed decl");
    sh_mb_free(&b);
}

/* ------------------------------------------------------------- serving ---- */

typedef struct visit_ctx { int calls; char id[80]; } visit_ctx;
static void visit(void *context, const char *bundle_id, const char *bundle_hash, unsigned long long size,
                  const char *name)
{
    visit_ctx *v = (visit_ctx *)context;
    (void)bundle_hash; (void)size;
    if (name) { v->calls++; strcpy_s(v->id, sizeof v->id, bundle_id); }
}

static void test_serving(const char *tmp, const char *install)
{
    char dir[MAX_PATH * 2], store[MAX_PATH * 2], key[HO_TEXT + 1], cause[HO_TEXT], hash[65];
    sh_ms_install_stats st;
    sh_mb_bundle b;
    sh_modserve_hit hit;
    unsigned char *bytes = NULL;
    size_t len = 0;
    sh_modserve_plan plan;
    const char *names[1] = { "Maps/Modules/Mods/" ID "/Arena.decl" };
    const char *hashes[1];
    visit_ctx v = { 0, "" };
    int i, mat = 0, mega = 0, info = 0;

    sh_modstock_set_install(install);
    _snprintf_s(store, sizeof store, _TRUNCATE, "%s\\store", tmp);
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\src", tmp);
    make_module_mod(dir, R_DECL, 1, MODULE_TEXT);
    CHECK(sh_ms_set_root(store));
    CHECK(HO2(key, cause, sh_ms_install_from_folder(dir, &RESOLVER, HO_P(0), &st, &b, HO_P(1))));
    if (!key[0]) fprintf(stderr, "  install refused: %s\n", cause);
    CHECK(st.stock_files == 10 && st.copied == 12);
    strcpy_s(hash, sizeof hash, b.hash);
    sh_mb_free(&b);
    CHECK(sh_modserve_index_build(store) == 1);

    /* The private module palette's question (grid_room_native.c). */
    CHECK(sh_modserve_module_served(R_DECL) == 1);
    CHECK(!sh_module_admit(R_DECL,NULL));
    CHECK(sh_modserve_module_served("MAPS\\MODULES\\MODS\\" ID "\\ARENA.DECL") == 1);
    CHECK(sh_modserve_module_served(R_INFO) == 0);          /* the info is a decl, not a module */
    CHECK(sh_modserve_module_served(R_CM) == 0);
    CHECK(sh_modserve_module_served("maps/modules/classic/classic_90.decl") == 0);
    CHECK(sh_modserve_lookup(R_CM, NULL) == 1 && sh_modserve_lookup("decltree/snapmoduleinfo/mods/" ID "/arena.decl", NULL) == 1);

    /* Pointers are answered with the installed bytes; the module decl with its own. */
    CHECK(sh_modserve_lookup(R_SBSP, &hit) && hit.is_stock && !strcmp(hit.stock_source, S_SBSP));
    CHECK(sh_modserve_open(R_SBSP, &bytes, &len) == 1 && len == sizeof SBSP && !memcmp(bytes, SBSP, len));
    HeapFree(GetProcessHeap(), 0, bytes);
    CHECK(sh_modserve_open(R_AAS, &bytes, &len) == 1 && len == sizeof AAS && !memcmp(bytes, AAS, len));
    HeapFree(GetProcessHeap(), 0, bytes);
    CHECK(sh_modserve_open(S_PAGES, &bytes, &len) == 1 && len == sizeof PAGES);
    HeapFree(GetProcessHeap(), 0, bytes);
    CHECK(sh_modserve_open(R_DECL, &bytes, &len) == 1 && len == sizeof MODULE_TEXT - 1);
    HeapFree(GetProcessHeap(), 0, bytes);
    CHECK(sh_modserve_open("decltree/material/" S_MEGA ".decl", &bytes, &len) == 1 && len == sizeof MEGA_TEXT - 1);
    HeapFree(GetProcessHeap(), 0, bytes);

    /* A saved map's moduleName names the bundle (save closure). */
    CHECK(modserve_bundles_for_names_visit(names, 1, visit, &v) == 1 && v.calls == 1 && !strcmp(v.id, ID));

    /* The map plan: the info only. The restored materials are surfaces (the
     * game's bytes at the game's names): no pass registers them; the provider
     * serves them when the game parses them (ADD-L11). */
    hashes[0] = hash;
    CHECK(sh_modserve_plan_bundles(hashes, 1, &plan, NULL) == 1);
    for (i = 0; i < plan.count; i++) {
        const sh_modserve_step *s = &plan.steps[i];
        if (!strcmp(s->name, "textures/t_arena/wall")) mat = 1;
        if (!strcmp(s->name, S_MEGA)) mega = 1;
        if (!strcmp(s->name, "mods/" ID "/arena")) info = !s->shadow && !strcmp(s->type, "snapModuleInfo");
    }
    CHECK(!mat && !mega && info);
    CHECK(sh_modserve_is_surface(S_MAT) && sh_modserve_is_surface(R_MEGA) && !sh_modserve_is_surface(R_INFO));
    sh_modserve_plan_free(&plan);
}

static int module_bank(const char *event, char *bank, size_t cap)
{
    if (_stricmp(event, "play_arena_bell")) return 0;
    strcpy_s(bank, cap, "arena_bell_bank");
    return 1;
}

static void test_compiled_room(const char *tmp)
{
    char dir[512],store[512],cause[HO_TEXT],key[HO_TEXT];
    sh_mb_bundle b={0};sh_ms_install_stats st={0};
    sh_module_row row={0},*items=NULL;
    snprintf(dir,sizeof dir,"%s\\module_source",tmp);
    snprintf(store,sizeof store,"%s\\rooms",tmp);
    mt_write(dir,"mod.json","{\"name\":\"Room\",\"snapmap-plus\":{\"format\":2,\"salt\":\"" ID "\"}}");
    mt_write(dir,"map-modules\\arena.decl","{\n type module\n title \"Annex\"\n source room\n portals none\n ambient true\n"
             " entity {\n id bell\n at { 0, 0, 64 }\n parent \"info/null\"\n soundShader \"play_arena_bell\"\n }\n}\n");
    sh_mb_set_bank_need(module_bank);
    mt_write(dir,"editor\\toybox.json","{\"modules\":{\"map-modules/arena\":{\"order\":12,\"tab\":\"rooms\"}},\"tabs\":{\"rooms\":{\"title\":\"Rooms\"}}}");
    CHECK(sh_ms_set_root(store));
    CHECK(HO2(key,cause,sh_ms_install_from_folder(dir,&RESOLVER,HO_P(0),&st,&b,HO_P(1))));
    if(!key[0])fprintf(stderr,"room: %s\n",cause);
    CHECK(b.registries && strstr(b.registries, "arena_bell_bank"));
    sh_mb_set_bank_need(NULL);
    sh_mb_free(&b);
    CHECK(sh_modserve_index_build(store)==1);
    CHECK(sh_modserve_lookup("maps/modules/mods/" ID "/arena/arena_walls_floor.bmodel", NULL) == 1);
    CHECK(sh_modserve_lookup("maps/modules/mods/" ID "/arena/arena_single_surface_walls.bmodel", NULL) == 1);
    for (int d = 0; d < 4; d++) {
        char wall_req[160];
        snprintf(wall_req, sizeof wall_req, "maps/modules/mods/" ID "/arena/arena_wall_%d.bmodel", d);
        CHECK(sh_modserve_lookup(wall_req, NULL) == 1);
    }
    CHECK(sh_module_admit(R_DECL,&row));
    if(*row.reason)fprintf(stderr,"admit: %s\n",row.reason);
    CHECK(!strcmp(row.title,"Annex")&&row.order==12&&!strcmp(row.group,"Rooms"));
    CHECK(sh_module_catalog(&items)==1);
    free(items);
    unsigned char *bytes=NULL;size_t len=0;
    CHECK(sh_module_preview(R_MODEL,0,NULL,&len)==1&&len>0);
    size_t expected_len=len;
    CHECK(sh_module_preview(R_MODEL,4,&bytes,&len)==-1&&!bytes&&len==expected_len);
    CHECK(sh_module_preview(R_MODEL,1024*1024,&bytes,&len)==1&&len==expected_len);free(bytes);
    /* Metadata and geometry checks belong to preparation. Once published,
     * asking again needs no access to the model or its folder. */
    {
        char rev[65], native[65], path[1024], copy[1030];
        uint64_t publication=sh_module_publication();
        sh_modserve_hit hit;
        CHECK(publication && sh_module_revision(R_DECL,rev) && !strcmp(row.revision,rev));
        CHECK(sh_module_native_revision(R_DECL,native) && strlen(native)==64);
        CHECK(sh_modserve_lookup(R_MODEL,&hit) && hit.disk_path);
        strcpy_s(path,sizeof path,hit.disk_path);
        snprintf(copy,sizeof copy,"%s.hold",path);
        CHECK(!rename(path,copy));
        CHECK(sh_module_catalog(&items)==1 && !items[0].reason[0]);
        free(items);
        CHECK(sh_module_admit(R_DECL,&row) && !strcmp(row.title,"Annex"));
        CHECK(!rename(copy,path));
        sh_modserve_prepared *prepared=sh_modserve_index_prepare();
        int changed=-1;
        CHECK(prepared && sh_modserve_index_commit(prepared,&changed)==1 && changed==0);
        CHECK(sh_module_publication()==publication);
        CHECK(sh_modserve_scope_set_choices(NULL,NULL,0,1)>=0);
        CHECK(sh_module_publication()!=publication);
        publication=sh_module_publication();
        char folder[1024];
        snprintf(folder,sizeof folder,"%s\\%s",store,key);
        mt_write(folder,"editor\\toybox.json","{\"modules\":{\"map-modules/arena\":{\"order\":7,\"tab\":\"rooms\"}},\"tabs\":{\"rooms\":{\"title\":\"Annexes\"}}}");
        sh_ms_sync_stats stats={0};
        sh_mb_set_bank_need(module_bank);
        CHECK(sh_ms_sync(&RESOLVER,&stats)&&stats.rebuilt==1);
        sh_mb_set_bank_need(NULL);
        prepared=sh_modserve_index_prepare();
        CHECK(prepared && sh_modserve_index_commit(prepared,&changed)==1 && changed==1);
        CHECK(sh_module_publication()!=publication);
        CHECK(sh_module_admit(R_DECL,&row)&&row.order==7&&!strcmp(row.group,"Annexes"));
        CHECK(sh_module_native_revision(R_DECL,rev)&&!strcmp(native,rev));
    }
    char *canonical=sh_ma_module_identity(ID,"map-modules/arena");
    CHECK(canonical&&!strcmp(canonical,R_DECL));free(canonical);
    canonical=sh_ma_module_identity(ID,"map-modules\\ARENA.decl");
    CHECK(canonical&&!strcmp(canonical,R_DECL));free(canonical);
    CHECK(!sh_ma_module_identity(ID,"maps/modules/mods/other/arena.decl"));
}

/* ------------------------------------------------------ acceptance build ---- */

/* The map validator (RepairAndMigrate's entity check, VK 0x14124f0b0 / GL 0x14124e6e0) requires every entity's
 * entityEntRefs and entityVarRefs slot counts to equal its palette row's. Offline there is no palette, so this checks
 * that entities with one inherit agree on both counts across the map. Returns the number of disagreeing entities. */
typedef struct slot_row { char inherit[160]; long long ent, var; } slot_row;
/* Collect each entity's inherit and slot counts; -1 when the document does not read. */
static int slot_rows(const char *json, size_t len, slot_row *rows, int cap)
{
    mpj *root = json ? mpj_parse(json, len) : NULL, *ents, *refs;
    int i, j, n = 0;
    if (!root || !(ents = mpj_get(root, "entities")) || !(refs = mpj_get(root, "references"))) { mpj_free(root); return -1; }
    for (i = 0; i < ents->n && n < cap; i++, n++) {
        long long u = mpj_int(mpj_get(ents->items[i], "uniqueId"));
        const mpj *inh = mpj_get(mpj_get(ents->items[i], "entityDef"), "inherit");
        strncpy_s(rows[n].inherit, sizeof rows[n].inherit, inh && inh->text ? inh->text : "", _TRUNCATE);
        for (j = 0; j < 2; j++) {
            const mpj *kv = mpj_get(mpj_get(refs, j ? "entityVarRefs" : "entityEntRefs"), "keyValues");
            long long c = kv && u >= 0 && u + 1 < kv->n ? mpj_int(kv->items[u + 1]) - mpj_int(kv->items[u]) : -1;
            if (j) rows[n].var = c; else rows[n].ent = c;
        }
    }
    mpj_free(root);
    return n;
}
/* Entities of `json` whose slot counts are unreadable or differ from another
 * entity with the same inherit in `json` or in the reference map `ref`. */
static int slot_disagreements(const char *json, size_t len, const char *ref, size_t ref_len)
{
    static slot_row rows[1024];
    int n = slot_rows(json, len, rows, 512), m = 0, i, j, bad = 0;
    if (n < 0) return -1;
    if (ref && (m = slot_rows(ref, ref_len, rows + n, 512)) < 0) m = 0;
    for (i = 0; i < n; i++) {
        if (rows[i].ent < 0 || rows[i].var < 0) { bad++; continue; }
        for (j = 0; j < n + m; j++)
            if (j != i && !strcmp(rows[i].inherit, rows[j].inherit) &&
                (rows[i].ent != rows[j].ent || rows[i].var != rows[j].var)) { bad++; break; }
    }
    return bad;
}

static void inspect_prefab(const char *path, const sh_mb_bundle *b, const char *hash)
{
    FILE *f = NULL;
    char *text = NULL, err[256] = "";
    long n = 0;
    sh_mp_summary sum;
    size_t i;
    int named = 0;
    if (fopen_s(&f, path, "rb") || !f) { CHECK(!"prefab readable"); return; }
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    text = (char *)malloc((size_t)n + 1);
    if (text && fread(text, 1, (size_t)n, f) == (size_t)n) text[n] = 0; else { free(text); text = NULL; }
    fclose(f);
    if (!text) { CHECK(!"prefab read"); return; }
    memset(&sum, 0, sizeof sum);
    CHECK(sh_mp_is_module_file(text, (size_t)n) == 1);
    CHECK(sh_mp_inspect(text, (size_t)n, &sum, err, (int)sizeof err) == 1);
    if (err[0]) printf("  prefab: %s\n", err);
    for (i = 0; i < b->file_count && sum.module_count == 1; i++)
        if (b->files[i].is_module && !_stricmp(b->files[i].request, sum.modules[0].name)) named = 1;
    printf("modmodule_test: prefab %s: %d module(s) %s, %d entities, %d door slot(s), environments %d\n", path,
           sum.module_count, sum.module_count ? sum.modules[0].name : "-", sum.entity_count, sum.door_count, sum.env_count);
    CHECK(sum.module_count == 1 && sum.door_count == 1 && named);
    {
        /* SH_MODMODULE_MERGE_INTO: merge the prefab into that map as Load/Place does and
         * write the result to SH_MODMODULE_MERGE_OUT for inspection. */
        char into[MAX_PATH * 2], outp[MAX_PATH * 2];
        DWORD a = GetEnvironmentVariableA("SH_MODMODULE_MERGE_INTO", into, sizeof into);
        DWORD c = GetEnvironmentVariableA("SH_MODMODULE_MERGE_OUT", outp, sizeof outp);
        if (a && a < sizeof into && c && c < sizeof outp) {
            FILE *g = NULL;
            char *map = NULL, *merged = NULL;
            size_t mlen = 0, olen = 0;
            long gn;
            int first = -1, added = 0;
            float at[3] = { 7040, 8448, 0 };
            if (!fopen_s(&g, into, "rb") && g) {
                fseek(g, 0, SEEK_END); gn = ftell(g); fseek(g, 0, SEEK_SET);
                map = (char *)malloc((size_t)gn + 1);
                if (map && fread(map, 1, (size_t)gn, g) == (size_t)gn) { map[gn] = 0; mlen = (size_t)gn; }
                fclose(g);
            }
            err[0] = 0;
            CHECK(map && sh_mp_merge(map, mlen, text, (size_t)n, at, &merged, &olen, &first, &added, err, (int)sizeof err) == 1);
            printf("modmodule_test: merge into %s: first %d, added %d, %zu bytes %s\n", into, first, added, olen, err);
            if (merged) {
                /* SH_MODMODULE_SLOTS_FROM: a map or prefab whose entities give the
                 * reference slot counts (the prefab template's own cap). */
                char refp[MAX_PATH * 2];
                char *ref = NULL;
                size_t rlen = 0;
                DWORD rn = GetEnvironmentVariableA("SH_MODMODULE_SLOTS_FROM", refp, sizeof refp);
                if (rn && rn < sizeof refp && !fopen_s(&g, refp, "rb") && g) {
                    long q;
                    fseek(g, 0, SEEK_END); q = ftell(g); fseek(g, 0, SEEK_SET);
                    ref = (char *)malloc((size_t)q + 1);
                    if (ref && fread(ref, 1, (size_t)q, g) == (size_t)q) { ref[q] = 0; rlen = (size_t)q; }
                    fclose(g);
                }
                {
                    int bad = slot_disagreements(merged, olen, ref, rlen);
                    printf("modmodule_test: merged map reference slots: %d disagreement(s)%s\n", bad,
                           ref ? " (with the reference map)" : "");
                    CHECK(bad == 0);
                }
                free(ref);
            }
            if (merged) {
                /* The map names the mod the way a save does: one manifest row
                 * holding the module name, so a load activates its decls. */
                sh_modmanifest_list rows;
                sh_modmanifest_row row;
                char *named = NULL, werr[192] = "";
                size_t wlen = 0;
                memset(&rows, 0, sizeof rows);
                memset(&row, 0, sizeof row);
                strncpy_s(row.salt, sizeof row.salt, b->id, _TRUNCATE);
                if (b->name) sh_modmanifest_row_set_name(&row, b->name);
                strcpy_s(row.build, sizeof row.build, hash);
                row.size = b->total_size;
                CHECK(sh_modmanifest_row_add_name(&row, sum.modules[0].name));
                CHECK(sh_modmanifest_list_add(&rows, &row));
                named = sh_modmanifest_write(merged, olen, &rows, &wlen, werr, sizeof werr);
                CHECK(named != NULL);
                if (named && !fopen_s(&g, outp, "wb") && g) { fwrite(named, 1, wlen, g); fclose(g); }
                printf("modmodule_test: wrote %s with one manifest row (%zu bytes) %s\n", outp, wlen, werr);
                free(named);
                sh_modmanifest_list_free(&rows);
                sh_modmanifest_row_free(&row);
            }
            free(map); free(merged);
        }
    }
    sh_mp_summary_free(&sum);
    free(text);
}

static void build_acceptance(const char *source, const char *doom, const char *prefab)
{
    sh_mb_bundle b;
    char cause[HO_TEXT];
    size_t i, modules = 0, restores = 0;
    sh_modstock_stats ms;
    double t0 = (double)GetTickCount64();
    sh_modstock_set_install(doom);
    if (!sh_mb_build(source, NULL, &RESOLVER, &b)) {
        fprintf(stderr, "modmodule_test: acceptance: %s\n", sh_mb_first_cause(&b));
        sh_mb_free(&b);
        CHECK(!"acceptance build ran");
        return;
    }
    for (i = 0; i < b.file_count; i++) {
        if (b.files[i].is_module) modules++;
        if (b.files[i].stock && sh_mb_stock_restore(b.files[i].request, b.files[i].stock_source)) restores++;
    }
    sh_modstock_get_stats(&ms);
    printf("modmodule_test: acceptance %s: %u error(s), %u warning(s), %zu files, %u stock pointers (%zu restores), "
           "%llu bytes carried, %llu bytes pointed at, %zu module(s), manifest %zu bytes, %u needs (%u stock, %u unresolved), "
           "hash %s, %.0f ms, %llu bytes hashed\n",
           source, b.errors, b.warnings, b.file_count, b.stock_count, restores, b.total_size, b.stock_bytes, modules,
           b.canonical_len, b.needs.total, b.needs.stock, b.needs.unresolved, b.hash,
           (double)GetTickCount64() - t0, ms.bytes_hashed);
    if (b.errors) printf("  first cause: %s\n", sh_mb_first_cause(&b));
    if (b.warnings) printf("  first warning: %s\n", b.first_warning);
    CHECK(b.errors == 0);
    if (!b.errors) CHECK(HO(cause, sh_mb_write(&b, source, HO_P(0))));
    if (prefab && prefab[0]) inspect_prefab(prefab, &b, b.hash);
    sh_mb_free(&b);
}

int main(void)
{
    char tmp[MAX_PATH], install[MAX_PATH * 2], source[MAX_PATH * 2], doom[MAX_PATH * 2], prefab[MAX_PATH * 2];
    DWORD n;
    CHECK(mt_temp_dir("modmodule", tmp, sizeof tmp));
    _snprintf_s(install, sizeof install, _TRUNCATE, "%s\\doom", tmp);
    make_install(install);
    sh_modstock_register();
    sh_mb_set_script_check(sh_script_compile_check);
    test_names();
    test_slots();
    test_builder(tmp, install);
    test_serving(tmp, install);
    test_compiled_room(tmp);
    sh_modstock_reset();
    mt_remove_tree(tmp);

    n = GetEnvironmentVariableA("SH_MODMODULE_SOURCE", source, sizeof source);
    if (n && n < sizeof source) {
        n = GetEnvironmentVariableA("SH_MODMODULE_DOOM", doom, sizeof doom);
        if (!n || n >= sizeof doom) doom[0] = 0;
        n = GetEnvironmentVariableA("SH_MODMODULE_PREFAB", prefab, sizeof prefab);
        if (!n || n >= sizeof prefab) prefab[0] = 0;
        sh_modstock_register();
        if (doom[0]) build_acceptance(source, doom, prefab);
        else printf("modmodule_test: acceptance skipped (SH_MODMODULE_DOOM must name the install)\n");
        sh_modstock_reset();
    } else {
        printf("modmodule_test: acceptance build skipped (set SH_MODMODULE_SOURCE to a mod folder, SH_MODMODULE_DOOM to the install)\n");
    }
    sh_mb_set_stock_ops(NULL);
    sh_mb_set_script_check(NULL);
    if (g_failed) { fprintf(stderr, "modmodule_test: %d of %d checks failed\n", g_failed, g_checks); return 1; }
    printf("modmodule_test: module names, pointer-only kinds, stock restores, module builds and refusals, serving and plans pass (%d checks)\n",
           g_checks);
    return 0;
}
