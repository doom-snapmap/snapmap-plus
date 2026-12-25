/* modbundle_test.c -- the mod bundle builder: hashes, canonical manifest, logical names, decl needs, refusals,
 * render-program checks, identity, mod.json (author part and builder block), the tree hash and the product record.
 *
 *   modbundle_test.exe <tests\fixtures\mods\alexrimp> [--write-golden]
 */
#include "heap_out.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modbundle.h"
#include "modauthor.h"
#include "mod_test_util.h"
#include "modsalt.h"
#include "strkeys.h"

/* The fixture's salt (its block's), passed to every build. */
#define SALT "alexrimp"

static int failures;
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); failures++; } } while (0)
#define CHECK_CAUSE(b, needle) do { CHECK((b).errors > 0); \
    if (!strstr(sh_mb_first_cause(&(b)), needle)) { fprintf(stderr, "FAIL %s:%d: cause \"%s\" lacks \"%s\"\n", __FILE__, __LINE__, sh_mb_first_cause(&(b)), needle); failures++; } } while (0)

/* The last log lines, for the record's plain messages. */
static char g_log[8][1400];
static unsigned g_logged;
void backend_log(const char *message) { strncpy_s(g_log[g_logged++ % 8], sizeof g_log[0], message, _TRUNCATE); }
static int log_has(const char *needle)
{
    unsigned i, n = g_logged < 8 ? g_logged : 8;
    for (i = 0; i < n; i++) if (strstr(g_log[i], needle)) return 1;
    return 0;
}

/* The fixture's build hash (format 2). A change here is a change of the
 * canonical form or of the fixture. */
#define GOLDEN_HASH "fa44a1d019c8a29f50c730caf4cc8ad2a9b1a29bdd5a2141cb1a62ebecf0be5e"

/* The fixture with only the two blacklist gates as requirements: the
 * general requirements canonicalise them to this text and hash. */
#define GATES_GOLDEN_HASH "58853ef48deb9a4906b2c126262c8678d9f9fc1f9aca2019c05b2a9a97f838d6"
#define GATES_CANONICAL   "{\"cvars\":{\"g_useImageBlackList\":\"0\",\"g_useResourceBlackList\":\"0\"}}"

static int has_need(const sh_mb_file *f, const char *type, const char *name)
{
    size_t i;
    for (i = 0; i < f->need_count; i++)
        if (!strcmp(f->needs[i].type, type) && !strcmp(f->needs[i].name, name)) return 1;
    return 0;
}

static int has_note(const sh_mb_bundle *b, const char *needle)
{
    size_t i;
    for (i = 0; i < b->note_count; i++) if (strstr(b->notes[i], needle)) return 1;
    return 0;
}

static const sh_mb_file *find_file(const sh_mb_bundle *b, const char *request)
{
    size_t i;
    for (i = 0; i < b->file_count; i++) if (!strcmp(b->files[i].request, request)) return &b->files[i];
    return NULL;
}

static void test_sha(void)
{
    char hex[65];
    sh_mb_sha256_hex("", 0, hex);
    CHECK(!strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    sh_mb_sha256_hex("abc", 3, hex);
    CHECK(!strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    {
        char block[200];
        memset(block, 'a', sizeof block);
        sh_mb_sha256_hex(block, 56, hex);   /* padding crosses a block */
        CHECK(!strcmp(hex, "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a"));
        sh_mb_sha256_hex(block, 64, hex);
        CHECK(!strcmp(hex, "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"));
        sh_mb_sha256_hex(block, sizeof block, hex);
        CHECK(!strcmp(hex, "c2a908d98f5df987ade41b5fce213067efbcc21ef2240212a41e54b5e7c28ae5"));
    }
}

static void test_names(void)
{
    char cause[256];
    CHECK(HO(cause, sh_mb_check_request("generated/decls/entitydef/mods/a/b.decl", HO_P(0))));
    CHECK(HO(cause, sh_mb_check_request("maps/my room/a.bmodel", HO_P(0))));
    CHECK(HO(cause, sh_mb_check_request("native/generated/decls/material/models/mapobjects/prop/hell/soulcube_[mesh_(2)].decl", HO_P(0))));
    CHECK(!HO(cause, sh_mb_check_request("generated/../x.decl", HO_P(0))) && strstr(cause, "traversal"));
    CHECK(HO(cause, sh_mb_check_request("generated/decls/unlockable/challenges/pvp/can't_fight_the_power_challenge.decl", HO_P(0))));
    CHECK(!HO(cause, sh_mb_check_request("./x.decl", HO_P(0))));
    CHECK(!HO(cause, sh_mb_check_request("/x.decl", HO_P(0))) && strstr(cause, "absolute"));
    /* A non-ASCII file name: the file and its character, in words (plain_reason.h). */
    CHECK(!HO(cause, sh_mb_check_request("generated/image/mods/a/caf\xc3\xa9.bimage", HO_P(0))) &&
          strstr(cause, "generated/image/mods/a/caf\xc3\xa9.bimage has the character '\xc3\xa9' (U+00E9) in its name; "
                        "the game reads only ASCII file names") != NULL);
    CHECK(!HO(cause, sh_mb_check_request("a/b*c.decl", HO_P(0))) && strstr(cause, "has the character '*' (U+002A)") != NULL);
    CHECK(!HO(cause, sh_mb_check_request("c:/x.decl", HO_P(0))) && strstr(cause, "absolute"));
    CHECK(!HO(cause, sh_mb_check_request("a\\x.decl", HO_P(0))) && strstr(cause, "backslash"));
    CHECK(!HO(cause, sh_mb_check_request("a./x.decl", HO_P(0))));
    CHECK(!HO(cause, sh_mb_check_request("a /x.decl", HO_P(0))));
    CHECK(!HO(cause, sh_mb_check_request(" a/x.decl", HO_P(0))));
    CHECK(!HO(cause, sh_mb_check_request("a//x.decl", HO_P(0))));
    CHECK(!HO(cause, sh_mb_check_request("a/x\"y.decl", HO_P(0))));

    CHECK(sh_mb_extension_allowed("a/b.decl"));
    CHECK(sh_mb_extension_allowed("a/b.bmd6model"));
    CHECK(sh_mb_extension_allowed("a/b.bmd6skl"));
    CHECK(sh_mb_extension_allowed("a/b.bmd6anim"));
    CHECK(sh_mb_extension_allowed("a/b.bimage"));
    CHECK(sh_mb_extension_allowed("a/b.bmodel"));
    CHECK(sh_mb_extension_allowed("a/b.bcm"));
    CHECK(sh_mb_extension_allowed("a/b.baas_monster48"));
    CHECK(sh_mb_extension_allowed("a/b.bnk"));
    CHECK(sh_mb_extension_allowed("a/b.json"));
    CHECK(sh_mb_extension_allowed("a/b.bin"));
    CHECK(sh_mb_extension_allowed("a/b.vspv"));
    CHECK(sh_mb_extension_allowed("a/b.fspv"));
    CHECK(sh_mb_extension_allowed("a/b.cspv"));
    CHECK(sh_mb_extension_allowed("generated/discreteanimation/models/mapobjects/hell/smm_pillar/smm_pillar_breakable.dmodel"));
    CHECK(sh_mb_extension_allowed("generated/mods/abcdefgh/effect/model/hell_banana.pmodel"));
    CHECK(sh_mb_extension_allowed("a/b.mrpr"));
    CHECK(!sh_mb_extension_allowed("a/b.baas_"));
    CHECK(!sh_mb_extension_allowed("a/b.exe"));
    CHECK(!sh_mb_extension_allowed("a/b.txt"));
    CHECK(!sh_mb_extension_allowed("a/b.png"));
    CHECK(!sh_mb_extension_allowed("a.decl/b"));
}

static void ln(const char *req, const char *type, const char *name)
{
    char t[64], n[512];
    int ok = HO(n, sh_mb_logical_name(req, t, HO_P(0)));
    if (!ok || strcmp(t, type) || strcmp(n, name)) {
        fprintf(stderr, "FAIL logical name %s -> %s %s (got %d %s %s)\n", req, type, name, ok, ok ? t : "", ok ? n : "");
        failures++;
    }
}

/* Editor-time content, the model key a placed entity's edit state resolves
 * through, and the editor-only bundle classification. */
static void test_editor_time(void)
{
    char key[HO_TEXT + 1];
    sh_mb_bundle b;
    sh_mb_file files[3];
    CHECK(sh_mb_editor_time("generated/decls/snapeditorentitydef/func/lift.decl"));
    CHECK(sh_mb_editor_time("generated/decls/snappropertyinspector_text/mods/x/y.decl"));
    CHECK(sh_mb_editor_time("generated/decls/snapeditorsettings/default.decl"));
    CHECK(sh_mb_editor_time("generated/decls/snappalette/x.decl"));
    CHECK(sh_mb_editor_time("generated/swf/snapmaps/snap_editor.bswf"));
    CHECK(sh_mb_editor_time("Generated/Decls/SnapEditorEntityDef/func/lift.decl"));
    CHECK(!sh_mb_editor_time("generated/decls/entitydef/monster/imp.decl"));
    CHECK(!sh_mb_editor_time("generated/decls/snapmoduleinfo/x.decl"));
    CHECK(!sh_mb_editor_time("cooked/model/models/modular/airlock/air_lock_shell.bmodel"));
    CHECK(!sh_mb_editor_time(NULL));

    CHECK(HOS(key, sh_mb_model_key("models/modular/airlock/air_lock_shell.lwo")) &&
          !strcmp(key, "cooked/model/models/modular/airlock/air_lock_shell.bmodel"));
    CHECK(HOS(key, sh_mb_model_key("Models/Foo/Bar.LWO")) && !strcmp(key, "cooked/model/models/foo/bar.bmodel"));
    CHECK(HOS(key, sh_mb_model_key("models/foo/bar.ase")) && !strcmp(key, "cooked/model/models/foo/bar.bmodel"));
    CHECK(HOS(key, sh_mb_model_key("cooked/model/models/foo/bar.bmodel")) &&
          !strcmp(key, "cooked/model/models/foo/bar.bmodel"));
    CHECK(HOS(key, sh_mb_model_key("Mods/" SALT "/Models/Crate.BMODEL")) &&
          !strcmp(key, "cooked/model/mods/" SALT "/models/crate.bmodel"));
    CHECK(HOS(key, sh_mb_model_key("maps/modules/example.bmodel")) && !strcmp(key, "maps/modules/example.bmodel"));
    CHECK(!HOS(key, sh_mb_model_key("md6/monsters/imp/imp.md6")));
    CHECK(!HOS(key, sh_mb_model_key("snapmaps/props/thing")));
    CHECK(!HOS(key, sh_mb_model_key("")));

    memset(&b, 0, sizeof b);
    memset(files, 0, sizeof files);
    files[0].request = "generated/decls/snapeditorentitydef/func/lift.decl";
    files[1].request = "generated/decls/snappropertyinspector_text/x.decl";
    files[2].request = "generated/decls/entitydef/monster/imp.decl";
    b.files = files;
    CHECK(!sh_mb_editor_only(&b));            /* nothing in it */
    b.file_count = 2;
    CHECK(sh_mb_editor_only(&b));
    b.requirements = "{\"cvars\":{\"g_x\":\"1\"}}";
    CHECK(!sh_mb_editor_only(&b));            /* a cvar requirement changes play */
    b.requirements = NULL;
    b.file_count = 3;
    CHECK(!sh_mb_editor_only(&b));            /* one gameplay decl */
    CHECK(!sh_mb_editor_only(NULL));
    b.scripts = "{\"node\":true}";
    CHECK(sh_mb_placeable(&b));
    b.scripts = "{\"node\":false}";
    CHECK(!sh_mb_placeable(&b));
    b.scripts = NULL;
    CHECK(!sh_mb_placeable(&b));
    files[0].ptype = "snapEditorEntityDef";
    files[0].cls = SH_MB_CLASS_EDITOR;
    CHECK(!sh_mb_placeable(&b));
    files[1].is_module = 1;
    CHECK(sh_mb_placeable(&b));
    files[1].shadowed = 1;
    CHECK(!sh_mb_placeable(&b));
    files[2].ptype = "snapAIEncounter";
    files[2].pname = "encounter/one";
    CHECK(sh_mb_placeable(&b));
}

static void test_logical_names(void)
{
    char t[64], n[512];
    ln("generated/decls/md6def/mods/alex.pink-imp/imp.md6.decl", "md6Def", "mods/alex.pink-imp/imp.md6");
    ln("generated/decls/entitydef/mods/a/b.decl", "entityDef", "mods/a/b");
    ln("generated/decls/snapeditorentitydef/mods/a/b.decl", "snapEditorEntityDef", "mods/a/b");
    ln("generated/decls/material/mods/a/b.decl", "material", "mods/a/b");
    ln("generated/decls/renderparm/mods/a/b.decl", "renderParm", "mods/a/b");
    CHECK(!HO(n, sh_mb_logical_name("generated/decls/nosuchtype/a.decl", t, HO_P(0))));
    CHECK(!HO(n, sh_mb_logical_name("generated/decls/entitydef/.decl", t, HO_P(0))));
    ln("generated/basemodel/md6/mods/a/assets/mesh/imp.bmd6model", "baseModel", "md6/mods/a/assets/mesh/imp.md6mesh");
    ln("generated/skeleton/md6/mods/a/assets/mesh/imp.bmd6skl", "skeleton", "md6/mods/a/assets/mesh/imp.md6skl");
    ln("cooked/anim/md6/mods/a/motion/idle.bmd6anim", "anim", "md6/mods/a/motion/idle.md6anim");
    ln("generated/image/mods/a/icon.bimage", "image", "mods/a/icon");
    ln("maps/modules/mods/a/x.bmodel", "model", "maps/modules/mods/a/x.bmodel");
    ln("cooked/model/models/mods/a/x.bmodel", "model", "cooked/model/models/mods/a/x.bmodel");
    ln("generated/renderprogs/permutations/mods/a/x_1.decl", "renderProg", "generated/renderprogs/permutations/mods/a/x_1.decl");
    ln("generated/spirv/mods/a/001.vspv", "renderProg", "generated/spirv/mods/a/001.vspv");
    ln("generated/cm/models/mods/a/x.bcm", "cm", "generated/cm/models/mods/a/x.bcm");
    ln("generated/maps/mods/a/x.baas_monster48", "aas", "generated/maps/mods/a/x.baas_monster48");
    ln("generated/anim/md6/mods/a/x.bmd6anim", "anim", "generated/anim/md6/mods/a/x.bmd6anim");
    ln("sound/soundbanks/mods/a/x.bnk", "file", "sound/soundbanks/mods/a/x.bnk");
    ln("maps/mods/a/info.json", "file", "maps/mods/a/info.json");
    ln("maps/modules/mods/a/room.decl", "snapModule", "maps/modules/mods/a/room.decl");
    ln("maps/game/sp/intro/intro/mega.decl", "material", "maps/game/sp/intro/intro/mega.decl");
    ln("maps/game/sp/intro/intro/megafoliagetrans.decl", "material", "maps/game/sp/intro/intro/megafoliagetrans.decl");
    ln("maps/modules/palettes/mega_blessed/mega.decl", "material", "maps/modules/palettes/mega_blessed/mega.decl");
    CHECK(sh_mb_is_map_material_decl("maps/game/sp/intro/intro/mega.decl"));
    CHECK(sh_mb_is_map_material_decl("MAPS/GAME/SP/INTRO/INTRO/MEGAFOLIAGETRANS.DECL"));
    CHECK(sh_mb_is_map_material_decl("maps/modules/palettes/mega_blessed/mega.decl"));
    CHECK(!sh_mb_is_map_material_decl("maps/modules/mods/a/room.decl"));
    CHECK(!sh_mb_is_map_material_decl("maps/modules/sp_hub/room.decl"));
    CHECK(!sh_mb_is_map_material_decl("generated/decls/material/maps/game/sp/intro/intro/mega.decl"));
    CHECK(!sh_mb_is_map_material_decl("maps/.decl"));
    CHECK(!sh_mb_is_map_material_decl("maps/a/.decl"));
    CHECK(!sh_mb_is_map_material_decl(NULL));
    CHECK(!strcmp(sh_mb_decl_type("SnapEditorEntityDef", 19), "snapEditorEntityDef"));
    CHECK(sh_mb_decl_type("material2", 9) == NULL);   /* 13954591 ships "material" decls */
}

static void nr(const char *type, const char *name, int count, const char *first, const char *second)
{
    char *out[2] = {0};
    int n = sh_mb_need_requests(type, name, out, 2);
    if (n != count || (n > 0 && strcmp(out[0], first)) || (n > 1 && strcmp(out[1], second))) {
        fprintf(stderr, "FAIL need requests %s %s (got %d %s %s)\n", type, name, n, n > 0 ? out[0] : "", n > 1 ? out[1] : "");
        failures++;
    }
    free(out[0]);
    free(out[1]);
}

static void test_need_requests(void)
{
    nr("baseModel", "md6/mods/alexrimp/a/assets/mesh/a.md6mesh", 1,
       "generated/basemodel/md6/mods/alexrimp/a/assets/mesh/a.bmd6model", NULL);
    nr("skeleton", "md6/x/Y.md6skl", 1, "generated/skeleton/md6/x/y.bmd6skl", NULL);
    nr("anim", "md6/x/a.md6skl/_default.md6anim", 2, "cooked/anim/md6/x/a.md6skl/_default.bmd6anim",
       "generated/anim/md6/x/a.md6skl/_default.bmd6anim");
    nr("image", "models/monsters/imp/imp.tga", 1, "generated/image/models/monsters/imp/imp.bimage", NULL);
    /* A mod's own image: the image folder, else the decal atlas folder. */
    nr("image", "mods/alexrimp/decals/blood.tga", 2, "generated/image/mods/alexrimp/decals/blood.bimage",
       "generated/decalatlas/mods/alexrimp/decals/blood.bimage");
    nr("image", "env/black_px", 1, "generated/image/env/black_px.bimage", NULL);
    nr("model", "models/a/b.lwo", 2, "cooked/model/models/a/b.bmodel", "generated/model/models/a/b.bmodel");
    /* An md6 collision model ships only under generated/model/ (13954591). */
    nr("model", "md6/mods/local.hell-guard/characters/monsters/talisman_guard/base/assets/collision/killfront_chest_punches.lwo", 2,
       "cooked/model/md6/mods/local.hell_guard/characters/monsters/talisman_guard/base/assets/collision/killfront_chest_punches.bmodel",
       "generated/model/md6/mods/local.hell_guard/characters/monsters/talisman_guard/base/assets/collision/killfront_chest_punches.bmodel");
    nr("model", "maps/modules/x/y.bmodel", 1, "maps/modules/x/y.bmodel", NULL);
    nr("model", "mods/" SALT "/red-crate.lwo", 2, "cooked/model/mods/" SALT "/red_crate.bmodel",
       "cooked/model/mods/" SALT "/red-crate.bmodel");
    nr("model", "cooked/model/mods/" SALT "/models/crate.bmodel", 1, "cooked/model/mods/" SALT "/models/crate.bmodel", NULL);
    nr("cm", "mods/" SALT "/models/crate.bmodel", 1, "generated/cm/mods/" SALT "/models/crate.bcm", NULL);
    nr("cm", "cooked/model/mods/" SALT "/models/crate.bmodel", 1, "generated/cm/mods/" SALT "/models/crate.bcm", NULL);
    nr("cm", "maps/modules/x/y.bmodel", 1, "maps/modules/x/y.bcm", NULL);
    {
        const char *name = "mods/" SALT "/models/crate.bmodel";
        const char *mesh = "cooked/model/mods/" SALT "/models/crate.bmodel";
        char *keys[2] = {0};
        int n = sh_mb_model_keys(name, keys, 2);
        CHECK((n > 0 && !strcmp(keys[0], mesh)) || (n > 1 && !strcmp(keys[1], mesh)));
        sh_mb_requests_free(keys, n);
        n = sh_mb_need_requests("model", name, keys, 2);
        CHECK((n > 0 && !strcmp(keys[0], mesh)) || (n > 1 && !strcmp(keys[1], mesh)));
        sh_mb_requests_free(keys, n);
    }
    nr("md6Def", "mods/alexrimp/imp_copy.md6", 1, "generated/decls/md6def/mods/alexrimp/imp_copy.md6.decl", NULL);
    nr("renderProg", "skinvmtr", 1, "generated/decls/renderprog/skinvmtr.decl", NULL);
    nr("material", "maps/game/sp/intro/intro/mega.decl", 1, "maps/game/sp/intro/intro/mega.decl", NULL);
    nr("material", "MAPS/GAME/SP/INTRO/INTRO/MEGAFOLIAGETRANS.DECL", 1,
       "maps/game/sp/intro/intro/megafoliagetrans.decl", NULL);
    nr("image", "_white", 1, "_white", NULL);
    nr("IMAGE", "_black", 1, "_black", NULL);
    nr("material", "_white", 1, "generated/decls/material/_white.decl", NULL);
    nr("material", "_pointLight", 1, "generated/decls/material/_pointlight.decl", NULL);
    nr("material", "textures/rock", 1, "generated/decls/material/textures/rock.decl", NULL);
    nr("nosuchtype", "x", 0, NULL, NULL);
}

static void collect(void *ctx, const char *type, const char *name, size_t n)
{
    char *out = (char *)ctx;
    size_t used = strlen(out);
    _snprintf_s(out + used, 4096 - used, _TRUNCATE, "%s=%.*s;", type, (int)n, name);
}

static void test_scan(void)
{
    char got[4096];
    const char *ent = "{\r\n\tinherit = \"mods/a/parent\";\r\n\tedit = {\r\n\t\tinherit = \"mods/a/not_top\";\r\n"
                      "\t\trenderModelInfo = {\r\n\t\t\tmodel = \"mods/a/x.md6\";\r\n\t\t}\r\n"
                      "\t\tclipModelName = \"ignored.lwo\";\r\n\t\tmodel2 = \"x\";\r\n\t\t// model = \"commented.md6\";\r\n"
                      "\t\t/* entityDef = \"commented\"; */\r\n\t\tentityDef = \"mods/a/other\";\r\n\t}\r\n}";
    const char *mat = "{\r\ndiffusemap\t\"mods/a/d.tga\"\r\nbumpmap\t\"mods/a/n.tga\"\r\nminlodmap\t_black\r\n"
                      "ambientprogram\tskinvmtr\r\nvirtualmapping\t{ 0.1, 0.2 }\r\nbloommask\t\"mods/a/m.tga\"\r\n}";
    got[0] = 0;
    sh_mb_scan_needs("entityDef", (const unsigned char *)ent, strlen(ent), collect, got);
    CHECK(!strcmp(got, "entityDef=mods/a/parent;md6Def=mods/a/x.md6;entityDef=mods/a/other;"));
    got[0] = 0;
    /* A stock parent is not a need. */
    sh_mb_scan_needs("entityDef", (const unsigned char *)"{ inherit = \"ai/demon/imp\"; }", 29, collect, got);
    CHECK(got[0] == 0);
    {
        const char *rig = "{ init { inherit \"k/parent.md6\" mesh \"k/child.md6mesh\" }"
                          " other { inherit \"k/ignored.md6\" } }";
        sh_mb_scan_needs("md6Def", (const unsigned char *)rig, strlen(rig), collect, got);
        CHECK(!strcmp(got, "md6Def=k/parent.md6;baseModel=k/child.md6mesh;"));
    }
    got[0] = 0;
    sh_mb_scan_needs("material", (const unsigned char *)mat, strlen(mat), collect, got);
    CHECK(!strcmp(got, "image=mods/a/d.tga;image=mods/a/n.tga;renderProg=skinvmtr;image=mods/a/m.tga;"));
    if (strcmp(got, "image=mods/a/d.tga;image=mods/a/n.tga;renderProg=skinvmtr;image=mods/a/m.tga;"))
        fprintf(stderr, "  material scan gave %s\n", got);
    {
        const char *light = "{ lightprojectmap \"borderClamp uncompressed mods/a/project.tga\"\n"
                            "lightfalloffmap mods/a/depth.tga\n lightsatlasmap _lightimageatlas }";
        char *file = NULL;
        got[0] = 0;
        sh_mb_scan_needs("material", (const unsigned char *)light, strlen(light), collect, got);
        CHECK(!strcmp(got, "lightatlas=mods/a/project.tga;lightatlas=mods/a/depth.tga;"));
        CHECK(sh_mb_need_requests("lightatlas", "mods/a/project.tga", &file, 1) == 1 &&
              file && !strcmp(file, "generated/lightatlas/mods/a/project.bimage"));
        free(file);
    }
    {
        const char *decal = "{ decalDiffuseMap \"fullScaleBias decals/sign.tga\"\n"
                            "decalBumpMap decals/sign_n.tga\ndecalSpecularMap \"textures/shared.tga\" }";
        got[0] = 0;
        sh_mb_scan_needs("material", (const unsigned char *)decal, strlen(decal), collect, got);
        CHECK(!strcmp(got, "decalatlas=fullScaleBias decals/sign.tga;decalatlas=decals/sign_n.tga;"
                           "decalatlas=textures/shared.tga;"));
        nr("decalatlas", "fullScaleBias decals/sign.tga", 1, "generated/decalatlas/fullscalebias_decals/sign.bimage", NULL);
        nr("decalatlas", "textures/shared.tga$bc7", 1, "generated/decalatlas/textures/shared.tga$bc7.bimage", NULL);
    }
    /* a material writing layerparms unquoted is a need all the same */
    {
        const char *old = "{ layerparms mods/a/p.tga\n diffusemap \"mods/a/d.tga\" }";
        got[0] = 0;
        sh_mb_scan_needs("material", (const unsigned char *)old, strlen(old), collect, got);
        CHECK(!strcmp(got, "image=mods/a/p.tga;image=mods/a/d.tga;"));
        if (strcmp(got, "image=mods/a/p.tga;image=mods/a/d.tga;")) fprintf(stderr, "  unquoted layerparms scan gave %s\n", got);
        got[0] = 0;
    }
    /* An animWeb: its modelInfos pairs and models list name md6Defs (an alias
     * is not one), a node's ".md6anim" name is an anim, other names are not. */
    {
        const char *web = "{\r\n\tprops {\r\n\t\tmodelInfos {\r\n\t\t\t\"k/a.md6\" \"\"\r\n\t\t\t\"k/b.md6\" \"alias.md6\"\r\n\t\t}\r\n"
                          "\t\tmodels {\r\n\t\t\t\"k/c.md6\"\r\n\t\t\t\"k/d.md6\"\r\n\t\t\t\"k/e.md6\"\r\n\t\t}\r\n\t}\r\n"
                          "\tnode {\r\n\t\tname \"md6/k/use.md6anim\"\r\n\t\tname \"use_node\"\r\n\t}\r\n}";
        const char *want = "md6Def=k/a.md6;md6Def=k/b.md6;md6Def=k/c.md6;md6Def=k/d.md6;md6Def=k/e.md6;anim=md6/k/use.md6anim;";
        got[0] = 0;
        sh_mb_scan_needs("animWeb", (const unsigned char *)web, strlen(web), collect, got);
        CHECK(!strcmp(got, want));
        if (strcmp(got, want)) fprintf(stderr, "  animWeb scan gave %s\n", got);
    }
    {
        const char *af = "{ settings { model \"mods/a/body.md6\" } "
                         "body \"a\" { model custom( \"md6/mods/a/contact.lwo\", (0,0,0), (0,0,0) ) } "
                         "body \"b\" { model box( (0,0,0), (1,1,1) ) } "
                         "other { model custom( \"unused.lwo\", (0,0,0), (0,0,0) ) } }";
        got[0] = 0;
        sh_mb_scan_needs("articulatedFigure", (const unsigned char *)af, strlen(af), collect, got);
        CHECK(!strcmp(got, "md6Def=mods/a/body.md6;cm=generated/cm/md6/mods/a/contact.bcm;"));
    }
    /* An effect names its particles and ribbons (and light and decal
     * materials); a particle or ribbon names its materials; an entityDef
     * names its movies. */
    {
        const char *fx = "{\r\n\tedit = {\r\n\t\tevents = {\r\n\t\t\titem[0] = {\r\n\t\t\t\tdeclPrt = \"player/eyes\";\r\n"
                         "\t\t\t\tdeclRenderParm = \"bloomcolor\";\r\n\t\t\t}\r\n\t\t\titem[1] = {\r\n\t\t\t\tdeclRibbon = \"trail\";\r\n"
                         "\t\t\t\tlightMtr = \"lights/l\";\r\n\t\t\t\tdecalMtr = \"decals/d\";\r\n\t\t\t}\r\n\t\t}\r\n\t}\r\n}";
        const char *prt = "{\r\n\tedit = {\r\n\t\tstages = {\r\n\t\t\titem[0] = {\r\n\t\t\t\tsystemProperties = {\r\n"
                          "\t\t\t\t\tmaterial = \"p/a\";\r\n\t\t\t\t}\r\n\t\t\t\tsystemPropertiesGPU = {\r\n\t\t\t\t\tmaterial = \"p/b\";\r\n"
                          "\t\t\t\t}\r\n\t\t\t}\r\n\t\t}\r\n\t}\r\n}";
        const char *ent = "{\r\n\tedit = {\r\n\t\tguiData = {\r\n\t\t\tswfFile = \"swf/doors/x.swf\";\r\n\t\t}\r\n"
                          "\t\tguiFile = \"swf/screens/y.swf\";\r\n\t\tmaterial = \"not/scanned\";\r\n\t}\r\n}";
        const char *want_fx = "particle=player/eyes;ribbon=trail;material=lights/l;material=decals/d;";
        const char *want_ent = "swf=swf/doors/x.swf;swf=swf/screens/y.swf;";
        char *cand[2] = {0};   /* malloc'd results; the test keeps them */
        got[0] = 0;
        sh_mb_scan_needs("fx", (const unsigned char *)fx, strlen(fx), collect, got);
        CHECK(!strcmp(got, want_fx));
        if (strcmp(got, want_fx)) fprintf(stderr, "  fx scan gave %s\n", got);
        got[0] = 0;
        sh_mb_scan_needs("particle", (const unsigned char *)prt, strlen(prt), collect, got);
        CHECK(!strcmp(got, "material=p/a;material=p/b;"));
        got[0] = 0;
        sh_mb_scan_needs("ribbon", (const unsigned char *)prt, strlen(prt), collect, got);
        CHECK(!strcmp(got, "material=p/a;material=p/b;"));
        got[0] = 0;
        sh_mb_scan_needs("entityDef", (const unsigned char *)ent, strlen(ent), collect, got);
        CHECK(!strcmp(got, want_ent));
        if (strcmp(got, want_ent)) fprintf(stderr, "  entityDef scan gave %s\n", got);
        {
            char *images[SH_MB_NEED_REQUESTS];
            int count = sh_mb_need_requests("image", "mods/sample/map.tga$bc7", images, SH_MB_NEED_REQUESTS);
            /* A name with options is one file: the whole name, its source extension included. */
            CHECK(count == 4 && !strcmp(images[0], "generated/image/mods/sample/map.tga$bc7.bimage") &&
                  !strcmp(images[1], "generated/decalatlas/mods/sample/map.tga$bc7.bimage") &&
                  !strcmp(images[2], "generated/image/mods/sample/map.bimage") &&
                  !strcmp(images[3], "generated/decalatlas/mods/sample/map.bimage"));
            sh_mb_requests_free(images, count);
            count = sh_mb_need_requests("image", "art/Liquids/Smoke 01.tga$bc7$alpha", images, SH_MB_NEED_REQUESTS);
            CHECK(count == 1 && !strcmp(images[0], "generated/image/art/liquids/smoke_01.tga$bc7$alpha.bimage"));
            sh_mb_requests_free(images, count);
            count = sh_mb_need_requests("image", "textures/fixture_mask$bc7", images, SH_MB_NEED_REQUESTS);
            CHECK(count == 1 && !strcmp(images[0], "generated/image/textures/fixture_mask$bc7.bimage"));
            sh_mb_requests_free(images, count);
            count = sh_mb_need_requests("image", "art/liquids/smoke_01.tga", images, SH_MB_NEED_REQUESTS);
            CHECK(count == 1 && !strcmp(images[0], "generated/image/art/liquids/smoke_01.bimage"));
            sh_mb_requests_free(images, count);
            count = sh_mb_need_requests(SH_MB_RENDER_INCLUDE, "Noise/Cells.inc", images, SH_MB_NEED_REQUESTS);
            CHECK(count == 1 && !strcmp(images[0], "decls/renderprogs/noise/cells.inc"));
            sh_mb_requests_free(images, count);
        }
        CHECK(sh_mb_need_requests("swf", "swf/switches/Switch2_Up.swf", cand, 2) == 1 &&
              !strcmp(cand[0], "generated/swf/switches/switch2_up.bswf"));
        CHECK(sh_mb_need_requests("swf", "swf/mods/a-b/gui.swf", cand, 2) == 1 &&
              !strcmp(cand[0], "generated/swf/mods/a-b/gui.bswf"));
        /* what travels with a need: a movie's atlas, and nothing for any other kind */
        {
            char *with[SH_MB_NEED_REQUESTS] = {0};
            CHECK(sh_mb_need_companions("swf", "swf/props/Marquee_BFG.swf", with, SH_MB_NEED_REQUESTS) == 1 &&
                  !strcmp(with[0], "generated/swf/props/marquee_bfg.bimage"));
            sh_mb_requests_free(with, 1);
            CHECK(sh_mb_need_companions("swf", "swf/mods/a-b/gui.swf", with, 1) == 1 &&
                  !strcmp(with[0], "generated/swf/mods/a-b/gui.bimage"));
            sh_mb_requests_free(with, 1);
            CHECK(sh_mb_need_companions("material", "mods/a-b/skin", with, SH_MB_NEED_REQUESTS) == 0 &&
                  sh_mb_need_companions("image", "mods/a-b/skin.tga", with, SH_MB_NEED_REQUESTS) == 0 &&
                  sh_mb_need_companions("swf", "swf/props/x.swf", with, 0) == 0 &&
                  sh_mb_need_companions(NULL, "x", with, 1) == 0 && sh_mb_need_companions("swf", NULL, with, 1) == 0);
        }
    }
}

/* The stock 13954591 names the fixture leans on, plus one shadowable decl. */
static const char *const STOCK[] = {
    "generated/decls/snapeditorentitydef/demons/demon_base.decl",
    "generated/decls/material/textures/guis/snapmaps/entity_icons/demons/imp_enc.decl",
    "generated/decls/entitydef/ai/demon/imp_coop.decl",
    "generated/decls/entitydef/snapmaps/placeablesnapaiencounter/imp.decl",
    "generated/decls/renderprog/skinvmtr.decl",
    "cooked/anim/md6/characters/monsters/imp/base/motion/combat/rage_taunt.bmd6anim",
    "cooked/anim/md6/characters/monsters/imp/base/motion/combat/meleeforward01.bmd6anim",
    "cooked/anim/md6/characters/monsters/imp/base/motion/combat/meleeforward02.bmd6anim",
    "cooked/anim/md6/characters/monsters/imp/base/motion/combat/idle.bmd6anim",
    "generated/decls/entitydef/monster/imp.decl",
    "generated/decls/md6def/monster/imp.md6.decl",
    "generated/decls/md6def/player/mp/tp_body_mp.md6.decl",
    "generated/decls/weapon/weapon/zion/player/sp/pistol.decl",
    "generated/decls/weapon/weapon/zion/player/sp/chainsaw.decl",
    "generated/decls/animweb/player/fp_hands_mp.decl",
    NULL
};
static unsigned g_stock_misses;
static int stock_exists(void *ctx, const char *request)
{
    int i;
    (void)ctx;
    for (i = 0; STOCK[i]; i++) if (!strcmp(STOCK[i], request)) return 1;
    g_stock_misses++;
    return 0;
}
static const sh_mb_resolver RESOLVER = { stock_exists, NULL };

static void test_fixture(const char *fixture, const char *tmp, int write_golden)
{
    sh_mb_bundle b, again;
    char folder[MAX_PATH], path[MAX_PATH], cause[512];
    const sh_mb_file *f;
    size_t i, len = 0, blen_unused = 0;
    unsigned char *text;

    CHECK(sh_mb_build(fixture, NULL, &RESOLVER, &b));
    if (b.errors) fprintf(stderr, "  fixture refused: %s\n", sh_mb_first_cause(&b));
    if (b.warnings) fprintf(stderr, "  fixture warning: %s\n", b.first_warning);
    CHECK(b.warnings == 0);
    CHECK(!strcmp(b.id, SALT) && b.built > 0 && b.validated);
    CHECK(strlen(b.tree) == 64 && !b.prev_hash[0]);
    CHECK(b.file_count == 13);
    CHECK(b.needs.unresolved == 0 && b.needs.stock == 8 && b.needs.local == b.needs.total - 8);
    if (b.needs.stock != 8) fprintf(stderr, "  stock needs %u of %u\n", b.needs.stock, b.needs.total);
    /* Hashes and sizes against an independent file hash. */
    for (i = 0; i < b.file_count; i++) {
        char hex[65];
        unsigned long long size = 0;
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", fixture, b.files[i].path);
        CHECK(sh_mb_sha256_file(path, &size, hex));
        CHECK(!strcmp(hex, b.files[i].blob) && size == b.files[i].size);
        if (i) CHECK(strcmp(b.files[i - 1].path, b.files[i].path) < 0);
    }
    /* md6Def needs: variant A names its new mesh and the stock anims. */
    f = find_file(&b, "generated/decls/md6def/mods/alexrimp/imp_copy.md6.decl");
    CHECK(f && !strcmp(f->ptype, "md6Def") && !strcmp(f->pname, "mods/alexrimp/imp_copy.md6"));
    CHECK(f && f->need_count == 5);
    CHECK(f && has_need(f, "baseModel", "md6/mods/alexrimp/imp_copy/assets/mesh/imp_copy.md6mesh"));
    CHECK(f && has_need(f, "anim", "md6/characters/monsters/imp/base/motion/combat/idle.md6anim"));
    CHECK(f && has_need(f, "anim", "md6/characters/monsters/imp/base/motion/combat/rage_taunt.md6anim"));
    f = find_file(&b, "generated/decls/md6def/mods/alexrimp/imp_copy_b.md6.decl");
    CHECK(f && f->need_count == 5 && has_need(f, "anim", "md6/mods/alexrimp/imp_copy/motion/meleeforward02.md6anim"));
    CHECK(f && has_need(f, "baseModel", "md6/mods/alexrimp/imp_copy_b/assets/mesh/imp_copy_b.md6mesh"));
    /* sedef needs. */
    f = find_file(&b, "generated/decls/snapeditorentitydef/mods/alexrimp/imp_copy.decl");
    CHECK(f && !strcmp(f->ptype, "snapEditorEntityDef"));
    CHECK(f && f->need_count == 4);
    CHECK(f && !has_need(f, "snapEditorEntityDef", "demons/demon_base"));   /* stock parent */
    CHECK(f && has_need(f, "entityDef", "mods/alexrimp/imp_copy"));
    CHECK(f && has_need(f, "md6Def", "mods/alexrimp/imp_copy.md6"));
    CHECK(f && has_need(f, "material", "textures/guis/snapmaps/entity_icons/demons/imp_enc"));
    CHECK(f && has_need(f, "entityDef", "ai/demon/imp_coop"));
    f = find_file(&b, "generated/decls/snapeditorentitydef/mods/alexrimp/imp_copy_b.decl");
    CHECK(f && has_need(f, "material", "mods/alexrimp/imp_icon") && has_need(f, "md6Def", "mods/alexrimp/imp_copy_b.md6"));
    f = find_file(&b, "generated/decls/entitydef/mods/alexrimp/imp_copy.decl");
    CHECK(f && f->need_count == 1 && has_need(f, "md6Def", "mods/alexrimp/imp_copy.md6"));
    f = find_file(&b, "generated/decls/material/mods/alexrimp/imp_icon.decl");
    CHECK(f && f->need_count == 2 && has_need(f, "image", "mods/alexrimp/imp_icon.tga") && has_need(f, "renderProg", "skinvmtr"));
    f = find_file(&b, "generated/basemodel/md6/mods/alexrimp/imp_copy/assets/mesh/imp_copy.bmd6model");
    CHECK(f && !strcmp(f->ptype, "baseModel") && f->need_count == 0);
    /* An author key the builder does not know travels under extra. */
    CHECK(b.extra && !strcmp(b.extra, "{\"strings\":{\"alexrimp_mod_alex_r2_imp\":\"Imp copy\"}}"));
    /* Format 2: no build counter, "id" the salt. */
    CHECK(strstr(b.canonical, "\"author\":\"alex\",\"extra\":{") == b.canonical + 1);
    CHECK(strstr(b.canonical, "\"format\":2,") && strstr(b.canonical, "\"id\":\"" SALT "\",") && !strstr(b.canonical, "\"build\""));
    CHECK(!strchr(b.canonical, '\n') && !strstr(b.canonical, "\": ") && !strstr(b.canonical, ", "));
    {
        char hex[65];
        sh_mb_sha256_hex(b.canonical, b.canonical_len, hex);
        CHECK(!strcmp(hex, b.hash));
    }

    /* Golden canonical text. */
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s.canonical.json", fixture);
    if (write_golden) {
        FILE *g = NULL;
        fopen_s(&g, path, "wb");
        if (g) { fwrite(b.canonical, 1, b.canonical_len, g); fclose(g); }
        printf("golden written: %s (hash %s)\n", path, b.hash);
    } else {
        text = sh_mb_read_file(path, 1 << 20, &len);
        CHECK(text && len == b.canonical_len && !memcmp(text, b.canonical, len));
        free(text);
        CHECK(!strcmp(b.hash, GOLDEN_HASH));
        if (strcmp(b.hash, GOLDEN_HASH)) fprintf(stderr, "  fixture hash %s\n", b.hash);
    }

    /* Two builds give one hash. */
    CHECK(sh_mb_build(fixture, NULL, &RESOLVER, &again));
    CHECK(!strcmp(again.hash, b.hash) && again.canonical_len == b.canonical_len);
    sh_mb_free(&again);

    /* Author key order and whitespace do not change the hash; nor does the
     * folder's name, which is never read. */
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\Any Name At All", tmp);
    CHECK(mt_copy_tree(fixture, folder));
    mt_write(folder, "mod.json", "{\"strings\":{\"english\":{\"mod_alex_r2_imp\":\"Imp copy\"}},"
                                 "\"author\":\"alex\",  \"name\":\"R2 Imp copy\"}");
    CHECK(sh_mb_build(folder, SALT, &RESOLVER, &again));
    CHECK(!strcmp(again.hash, b.hash));
    sh_mb_free(&again);
    /* Without a block a salt must be given. */
    CHECK(!sh_mb_build(folder, NULL, &RESOLVER, &again));
    CHECK_CAUSE(again, "This mod folder has not been scanned yet");
    sh_mb_free(&again);
    /* a package.json is refused as an earlier shape */
    mt_delete(folder, "mod.json");
    mt_write(folder, "package.json", "{\"version\":\"1.0.0\",\"name\":\"R2 Imp copy\",\"author\":\"alex\"}");
    CHECK(!sh_mb_build(folder, SALT, &RESOLVER, &again));
    CHECK_CAUSE(again, SH_MB_EARLIER);
    sh_mb_free(&again);
    mt_delete(folder, "package.json");
    mt_write(folder, "mod.json", "{\"name\":\"R2 Imp copy\",\"author\":\"alex\","
                                 "\"strings\":{\"english\":{\"mod_alex_r2_imp\":\"Imp copy\"}}}");

    /* Write, then read back: the author's bytes are kept and the canonical
     * text derived from mod.json is the golden one. */
    CHECK(HO(cause, sh_mb_write(&b, folder, HO_P(0))));
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\mod.json", folder);
    CHECK(sh_mb_load(path, &again));
    if (again.errors) fprintf(stderr, "  reload: %s\n", sh_mb_first_cause(&again));
    CHECK(!strcmp(again.hash, b.hash) && again.file_count == b.file_count && again.validated && again.built == b.built);
    CHECK(!strcmp(again.id, SALT) && !strcmp(again.tree, b.tree) && again.rules == SH_MB_RULES);
    CHECK(again.canonical_len == b.canonical_len && !memcmp(again.canonical, b.canonical, b.canonical_len));
    sh_mb_free(&again);
    text = sh_mb_read_file(path, 1 << 20, &len);
    {
        char *own = text ? sh_mb_author_bytes((const char *)text, len, &blen_unused, NULL) : NULL;
        static const char pkg[] = "{\"name\":\"R2 Imp copy\",\"author\":\"alex\","
                                  "\"strings\":{\"english\":{\"mod_alex_r2_imp\":\"Imp copy\"}}}";
        CHECK(own && blen_unused == sizeof pkg - 1 && !memcmp(own, pkg, sizeof pkg - 1));
        CHECK(text && strstr((const char *)text, "\"salt\": \"" SALT "\"") && !strstr((const char *)text, "\"build\""));
        free(text);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\" SH_MB_BUILD_MANIFEST, folder);
        text = sh_mb_read_file(path, 1 << 20, &len);
        CHECK(text && strstr((const char *)text, "\"build\": \"") && strstr((const char *)text, "\"tree\": \"") &&
              strstr((const char *)text, "\"sha256\": \"") && !strstr((const char *)text, "\"snapmap-plus\""));
        free(own);
    }
    free(text);

    /* A tampered builder block is refused. */
    {
        size_t mlen = 0;
        unsigned char *mod = sh_mb_read_file(path, 1 << 20, &mlen);
        char *at = mod ? strstr((char *)mod, "\"size\": 3001") : NULL;
        CHECK(at != NULL);
        if (at) {
            at[9] = '2';
            mt_write(folder, SH_MB_BUILD_MANIFEST, (const char *)mod);
            CHECK(!sh_mb_load_folder(folder, &again));
            CHECK_CAUSE(again, "was edited after its last build");
            sh_mb_free(&again);
        }
        free(mod);
    }

    sh_mb_free(&b);
}

typedef struct manifest_reader {
    const char *folder;
    const char *expected;
    HANDLE started;
    volatile LONG stop;
    int failed;
} manifest_reader;

/* A Mods-tab read can observe the unbuilt folder or the committed build. */
static DWORD WINAPI read_during_first_build(void *arg)
{
    manifest_reader *r = (manifest_reader *)arg;
    do {
        sh_mb_bundle b;
        int loaded = sh_mb_load_folder(r->folder, &b);
        if (loaded ? strcmp(b.hash, r->expected) != 0 : strcmp(sh_mb_first_cause(&b), "not built yet") != 0)
            r->failed = 1;
        sh_mb_free(&b);
        SetEvent(r->started);
        Sleep(1);
    } while (!InterlockedCompareExchange(&r->stop, 0, 0));
    return 0;
}

/* "built" is the first successful build of the salt in the folder; a failed
 * build writes only format, salt, rules, built, tree and cause, and serves
 * nothing until fixed; the block records the tree hash. */
static void test_built_and_failed(const char *fixture, const char *tmp)
{
    sh_mb_bundle b, again;
    char folder[MAX_PATH], cause[512], hash1[65], path[MAX_PATH];
    long long built1;
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\numbered", tmp);
    CHECK(mt_copy_tree(fixture, folder));
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\mod.json", folder);
    /* A salted, unbuilt block: "not built yet", with its salt read. */
    CHECK(!sh_mb_load(path, &again) && !strcmp(again.id, SALT));
    CHECK_CAUSE(again, "not built yet");
    sh_mb_free(&again);
    CHECK(sh_mb_build(folder, NULL, &RESOLVER, &b));
    strcpy_s(hash1, sizeof hash1, b.hash);
    built1 = b.built;
    manifest_reader reader = {folder, hash1, CreateEventW(NULL, TRUE, FALSE, NULL), 0, 0};
    HANDLE thread = reader.started ? CreateThread(NULL, 0, read_during_first_build, &reader, 0, NULL) : NULL;
    CHECK(thread && WaitForSingleObject(reader.started, 10000) == WAIT_OBJECT_0);
    CHECK(HO(cause, sh_mb_write(&b, folder, HO_P(0))));
    InterlockedExchange(&reader.stop, 1);
    if (thread) { WaitForSingleObject(thread, INFINITE); CloseHandle(thread); }
    if (reader.started) CloseHandle(reader.started);
    CHECK(!reader.failed && sh_mb_load_folder(folder, &again) && !strcmp(again.hash, hash1));
    sh_mb_free(&again);
    sh_mb_free(&b);
    CHECK(sh_mb_build(folder, NULL, &RESOLVER, &b) && !strcmp(b.hash, hash1) && b.built == built1 && !strcmp(b.prev_hash, hash1));
    sh_mb_free(&b);
    /* Changed content: a new hash, the same "built". */
    Sleep(1100);
    mt_append(folder, "entities\\imp_copy.decl", "\r\n// edited\r\n");
    CHECK(sh_mb_build(folder, NULL, &RESOLVER, &b) && strcmp(b.hash, hash1) && b.built == built1);
    CHECK(HO(cause, sh_mb_write(&b, folder, HO_P(0))));
    sh_mb_free(&b);
    /* A build that fails writes the failed block: the salt, built and cause stay. */
    mt_write(folder, "entities\\broken.decl", "{\r\n\tinherit = \"x;\r\n");
    CHECK(!sh_mb_build(folder, NULL, &RESOLVER, &b) && !strcmp(b.id, SALT) && b.built == built1 && strlen(b.tree) == 64);
    CHECK(HO(cause, sh_mb_write_failed(&b, folder, HO_P(0))));
    sh_mb_free(&b);
    {
        size_t n = 0;
        char *t = sh_mb_read_manifest_file(folder, &n);
        CHECK(t && strstr(t, "\"salt\": \"" SALT "\"") && strstr(t, "\"cause\": \"") && strstr(t, "\"tree\": \"") &&
              !strstr(t, "\"build\"") && !strstr(t, "\"files\""));
        free(t);
    }
    CHECK(!sh_mb_load(path, &again) && !strcmp(again.id, SALT) && again.built == built1 && !again.validated);
    CHECK_CAUSE(again, "not built: ");
    CHECK(strstr(sh_mb_first_cause(&again), "not a well-formed decl") != NULL);
    sh_mb_free(&again);
    CHECK(sh_mb_descriptor_state(folder) == SH_MB_DESC_BUILT);
    /* Fixed: it builds again from the failed block, "built" kept. */
    mt_delete(folder, "entities\\broken.decl");
    CHECK(sh_mb_build(folder, NULL, &RESOLVER, &b) && b.built == built1 && !b.prev_hash[0]);
    sh_mb_free(&b);
    /* A block whose salt differs from the one given is refused. */
    CHECK(!sh_mb_build(folder, "zzzzzzzz", &RESOLVER, &b));
    CHECK_CAUSE(b, "This folder's mod.json belongs to another mod");
    sh_mb_free(&b);
}

/* mod.json: the author's part is kept byte for byte (any formatting, unknown
 * keys, CRLF), a rebuild of unchanged content rewrites nothing, and a
 * manifest gets an author part that reproduces its hash. */
static void test_modjson(const char *fixture, const char *tmp)
{
    static const char author[] =
        "\xef\xbb\xbf{\r\n\t\"name\" :  \"R2 Imp copy\",\r\n\t\"version\": \"1.0.0\",\r\n"
        "\t\"author\": \"alex\",\r\n\t\"strings\": {\"english\": {\"mod_alex_r2_imp\": \"Imp copy\"}},\r\n"
        "\t\"x-notes\": [1, 2, {\"kept\": true}]   \r\n}\r\n";
    sh_mb_bundle b, again;
    char folder[MAX_PATH], path[MAX_PATH], cause[512], tree1[65], tree2[65];
    unsigned char *first, *second;
    size_t n1 = 0, n2 = 0, own_len = 0;
    char *own;
    int had = 0;
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\authored", tmp);
    CHECK(mt_copy_tree(fixture, folder));
    mt_write(folder, "mod.json", author);
    CHECK(sh_mb_tree_hash(folder, tree1));
    CHECK(sh_mb_build(folder, SALT, &RESOLVER, &b));
    CHECK(!strcmp(b.tree, tree1));
    CHECK(HO(cause, sh_mb_write(&b, folder, HO_P(0))));
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\mod.json", folder);
    first = sh_mb_read_file(path, 1 << 20, &n1);
    own = first ? sh_mb_author_bytes((const char *)first, n1, &own_len, &had) : NULL;
    CHECK(had && own && own_len == sizeof author - 1 && !memcmp(own, author, sizeof author - 1));
    free(own);
    /* CRLF in, CRLF out; the block follows the last author member. */
    CHECK(first && strstr((const char *)first, "\"x-notes\": [1, 2, {\"kept\": true}],\r\n\r\n  \"snapmap-plus\": {\r\n    \"format\": 2,"));
    CHECK(b.extra && strstr(b.extra, "\"x-notes\":[1,2,{\"kept\":true}]"));
    /* The tree hash does not see the block. */
    CHECK(sh_mb_tree_hash(folder, tree2) && !strcmp(tree1, tree2));
    CHECK(sh_mb_load(path, &again) && !strcmp(again.hash, b.hash));
    sh_mb_free(&again);
    /* An unchanged rebuild writes the same bytes ("built" kept). */
    sh_mb_free(&b);
    CHECK(sh_mb_build(folder, NULL, &RESOLVER, &b));
    CHECK(HO(cause, sh_mb_write(&b, folder, HO_P(0))));
    second = sh_mb_read_file(path, 1 << 20, &n2);
    CHECK(first && second && n1 == n2 && !memcmp(first, second, n1));
    free(second);
    /* A verification cause is recorded in the block only. */
    CHECK(HO(cause, sh_mb_set_state(folder, 0, "a file was edited", HO_P(0))));
    CHECK(sh_mb_load(path, &again) && !again.validated && !strcmp(sh_mb_state_cause(&again), "a file was edited"));
    sh_mb_free(&again);
    second = sh_mb_read_file(path, 1 << 20, &n2);
    own = second ? sh_mb_author_bytes((const char *)second, n2, &own_len, NULL) : NULL;
    CHECK(own && own_len == sizeof author - 1 && !memcmp(own, author, sizeof author - 1));
    CHECK(second && n1 == n2 && !memcmp(first, second, n1));
    CHECK(!strstr((const char *)second, "\"cause\""));
    free(own);
    free(second);
    CHECK(HO(cause, sh_mb_set_state(folder, 1, "", HO_P(0))));
    CHECK(sh_mb_load(path, &again) && again.validated && !sh_mb_state_cause(&again)[0]);
    sh_mb_free(&again);
    /* Editing the author's part changes the tree hash. */
    mt_write(folder, "mod.json", "{\"version\":\"1.0.1\",\"name\":\"R2 Imp copy\"}");
    CHECK(sh_mb_tree_hash(folder, tree2) && strcmp(tree1, tree2));
    /* Touching a file of the mod changes it too. */
    mt_write(folder, "mod.json", author);
    mt_append(folder, "entities\\imp_copy.decl", "\r\n");
    CHECK(sh_mb_tree_hash(folder, tree2) && strcmp(tree1, tree2));
    /* A file a program still holds open after writing it (an editor) changes the tree hash too: the folder
     * listing keeps the old size and time until the handle closes, the file's own attributes do not. */
    {
        char held[MAX_PATH], before[65], during[65];
        wchar_t wheld[MAX_PATH];
        HANDLE h;
        DWORD wrote = 0;
        CHECK(sh_mb_tree_hash(folder, before));
        _snprintf_s(held, sizeof held, _TRUNCATE, "%s\\entities\\imp_copy.decl", folder);
        MultiByteToWideChar(CP_UTF8, 0, held, -1, wheld, MAX_PATH);
        h = CreateFileW(wheld, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL, NULL);
        CHECK(h != INVALID_HANDLE_VALUE);
        if (h != INVALID_HANDLE_VALUE) {
            SetFilePointer(h, 0, NULL, FILE_END);
            CHECK(WriteFile(h, "// held open\r\n", 15, &wrote, NULL) && wrote == 15);
            CHECK(sh_mb_tree_hash(folder, during) && strcmp(before, during));   /* seen while still open */
            CloseHandle(h);
        }
    }
    free(first);

    /* A bundle with no author text gets a synthesized author part; the
     * written mod.json reloads with the bundle's hash. */
    {
        size_t tlen = 0;
        char *modtext = sh_mb_modjson_text(&b, NULL, 0, &tlen);
        CHECK(modtext && sh_mb_load_text(modtext, tlen, &again));
        if (again.errors) fprintf(stderr, "  synthesized: %s\n", sh_mb_first_cause(&again));
        CHECK(!strcmp(again.hash, b.hash) && again.canonical_len == b.canonical_len &&
              !memcmp(again.canonical, b.canonical, b.canonical_len));
        CHECK(modtext && !strstr(modtext, "\"id\""));
        sh_mb_free(&again);
        free(modtext);
    }
    sh_mb_free(&b);
}

/* Identity: the descriptor states, the salt grammar, the paths check, and
 * sh_mb_salt_modjson (the block a first scan writes, the author's own
 * references following the salt). */
static void test_identity(const char *fixture, const char *tmp)
{
    char folder[MAX_PATH], cause[512], salt[SH_SALT_LEN + 1], other[SH_SALT_LEN + 1];
    sh_mb_bundle b;
    int i;
    /* The salt grammar. */
    CHECK(sh_salt_valid("alexrimp", 8) && sh_salt_valid("a0000000", 8));
    CHECK(!sh_salt_valid("0abcdefg", 8) && !sh_salt_valid("abc-defg", 8) && !sh_salt_valid("abc_defg", 8) &&
          !sh_salt_valid("Abcdefgh", 8) && !sh_salt_valid("abcdefg", 7) && !sh_salt_valid("abcdefghi", 9));
    for (i = 0; i < 64; i++) {
        CHECK(sh_salt_generate(salt) && sh_salt_valid(salt, strlen(salt)));
    }
    CHECK(sh_salt_generate(other) && strcmp(salt, other) != 0);
    /* The states. */
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\states", tmp);
    CHECK(mt_copy_tree(fixture, folder));
    CHECK(sh_mb_descriptor_state(folder) == SH_MB_DESC_BUILT);
    mt_write(folder, "mod.json", "{\"name\":\"x\",\"tags\":[\" Props \",\"Sound__ FX\",\"PROPS\",\"3d\"]}");
    CHECK(sh_mb_build(folder, SALT, &RESOLVER, &b) && b.extra && strstr(b.extra, "\"tags\":[\"props\",\"sound-fx\",\"3d\"]"));
    sh_mb_free(&b);
    {
        const char *invalid[] = { "true", "[1]", "[\"-tag\"]", "[\"bad!\"]", "[\"   \"]",
            "[\"012345678901234567890123456789012\"]", "[\"a\",\"b\",\"c\",\"d\",\"e\",\"f\",\"g\",\"h\",\"i\",\"j\",\"k\",\"l\",\"m\"]" };
        for (i = 0; i < sizeof invalid / sizeof *invalid; i++) {
            char desc[200];
            _snprintf_s(desc, sizeof desc, _TRUNCATE, "{\"name\":\"x\",\"tags\":%s}", invalid[i]);
            mt_write(folder, "mod.json", desc);
            CHECK(!sh_mb_build(folder, SALT, &RESOLVER, &b) && strstr(sh_mb_first_cause(&b), "tags"));
            sh_mb_free(&b);
        }
    }
    mt_write(folder, "mod.json", "{\"name\":\"x\"}");
    CHECK(sh_mb_descriptor_state(folder) == SH_MB_DESC_FRESH);
    mt_write(folder, "mod.json", "{\"name\":\"x\",\"snapmap-plus\":{\"salt\":\"aaaaaaaa\"}}");
    CHECK(sh_mb_descriptor_state(folder) == SH_MB_DESC_BUILT);
    mt_write(folder, "mod.json", "{\"name\":\"x\",\"snapmap-plus\":{\"salt\":\"bad\"}}");
    CHECK(sh_mb_descriptor_state(folder) == SH_MB_DESC_UNREADABLE);
    mt_write(folder, "mod.json", "{\"name\":\"x\",\"snapmap-plus\":{\"salt\":\"aaaaaaaa\",\"build\":3}}");
    CHECK(sh_mb_descriptor_state(folder) == SH_MB_DESC_EARLIER);
    mt_write(folder, "mod.json", "{\"name\":\"x\",\"snapmap-plus\":{\"format\":1,\"key\":\"alex.r2-imp\",\"build\":3}}");
    CHECK(HO(cause, sh_mb_descriptor_state_why(folder, HO_P(0))) == SH_MB_DESC_EARLIER);
    CHECK(!strcmp(cause, SH_MB_EARLIER));
    /* a descriptor a later Snapmap+ wrote says so, not that it is older */
    mt_write(folder, "mod.json", "{\"name\":\"x\",\"snapmap-plus\":{\"format\":3,\"salt\":\"xxxxxxxx\"}}");
    CHECK(HO(cause, sh_mb_descriptor_state_why(folder, HO_P(0))) == SH_MB_DESC_NEWER);
    CHECK(!strcmp(cause, SH_MB_NEWER_SENTENCE));
    CHECK(!strcmp(sh_mb_format_refusal("3", 1), SH_MB_NEWER_SENTENCE));
    CHECK(!strcmp(sh_mb_format_refusal("12", 1), SH_MB_NEWER_SENTENCE));
    CHECK(!strcmp(sh_mb_format_refusal("1", 1), SH_MB_EARLIER));
    CHECK(!strcmp(sh_mb_format_refusal("2.5", 1), SH_MB_EARLIER));
    CHECK(!strcmp(sh_mb_format_refusal("3", 0), SH_MB_EARLIER));
    CHECK(!strcmp(sh_mb_format_refusal(NULL, 0), SH_MB_EARLIER));
    mt_write(folder, "mod.json", "{\"name\":\"x\",\"id\":\"alex.r2-imp\"}");
    CHECK(HO(cause, sh_mb_descriptor_state_why(folder, HO_P(0))) == SH_MB_DESC_RETIRED_KEY);
    CHECK(!strcmp(cause, SH_MB_EARLIER));
    mt_write(folder, "mod.json", "{\"name\":\"x\",\"hud\":{\"schema\":\"snapmap-plus.weapon-hud.v1\",\"weapons\":{}}}");
    CHECK(HO(cause, sh_mb_descriptor_state_why(folder, HO_P(0))) == SH_MB_DESC_RETIRED_KEY && !strcmp(cause, SH_MB_EARLIER));
    mt_write(folder, "mod.json", "{\"name\":\"x\",\"snapmap-plus\":{\"format\":2}}");
    CHECK(sh_mb_descriptor_state(folder) == SH_MB_DESC_UNREADABLE);
    /* The installer's canonical output after retiring a saltless identity. */
    mt_write(folder, "mod.json", "{\"name\":\"Example\",\"snapmap-plus\":{\"format\":2,\"salt\":\"a1234567\",\"campaign_cvars\":{\"g_test\":\"1\"}}}");
    CHECK(sh_mb_descriptor_state(folder) == SH_MB_DESC_BUILT);
    mt_write(folder, "mod.json", "[1]");
    CHECK(sh_mb_descriptor_state(folder) == SH_MB_DESC_UNREADABLE);
    mt_delete(folder, "mod.json");
    CHECK(sh_mb_descriptor_state(folder) == SH_MB_DESC_UNREADABLE);
    mt_write(folder, "package.json", "{\"name\":\"x\"}");
    CHECK(HO(cause, sh_mb_descriptor_state_why(folder, HO_P(0))) == SH_MB_DESC_EARLIER && !strcmp(cause, SH_MB_EARLIER));
    mt_delete(folder, "package.json");

    /* Texts that name another salt's files: the files sit under this mod's salt, so the names resolve to nothing. */
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\otherns", tmp);
    CHECK(mt_copy_tree(fixture, folder));
    mt_write(folder, "mod.json", "{\"name\":\"x\",\"snapmap-plus\":{\"format\":2,\"salt\":\"yyyyyyyy\"}}");
    /* the folder's texts name its files by their folders, so the same folder builds under any salt */
    CHECK(sh_mb_build(folder, NULL, &RESOLVER, &b));
    sh_mb_free(&b);

    /* The block a first scan writes: the author's bytes kept, its own
     * references following the salt. */
    {
        static const char text[] = "{\r\n  \"name\": \"Hell Guards\",\r\n  \"strings\": {\"en\": {\"mods/Hell Guards/title\": \"T\","
                                   " \"mods/hell_guards/x\": \"y\"}},\r\n  \"hud\": {\"weapons\": {\"mods/hell guards/gun\": "
                                   "{\"ammo_display\": \"engine\"}}}\r\n}\r\n";
        size_t n = 0;
        char *out = sh_mb_salt_modjson(text, sizeof text - 1, "hell guards", "hgabcdef", &n);
        CHECK(out && strstr(out, "\"mods/hgabcdef/title\"") && strstr(out, "\"mods/hgabcdef/x\"") &&
              strstr(out, "\"mods/hgabcdef/gun\""));
        CHECK(out && strstr(out, "\"snapmap-plus\": {\r\n    \"format\": 2,\r\n    \"salt\": \"hgabcdef\"\r\n  }"));
        CHECK(out && strstr(out, "{\r\n  \"name\": \"Hell Guards\",\r\n"));
        free(out);
        out = sh_mb_salt_modjson(text, sizeof text - 1, NULL, "hgabcdef", &n);
        CHECK(out && strstr(out, "\"mods/Hell Guards/title\""));
        free(out);
        CHECK(!sh_mb_salt_modjson(text, sizeof text - 1, NULL, "bad-salt", &n));
        /* A copy's previous salt is a namespace segment like any. */
        static const char copy[] = "{\"name\":\"c\",\"strings\":{\"en\":{\"mods/alexrimp/t\":\"x\"}},"
                                   "\"snapmap-plus\":{\"format\":2,\"salt\":\"alexrimp\",\"build\":\"00\"}}";
        out = sh_mb_salt_modjson(copy, sizeof copy - 1, "alexrimp", "qqqqqqqq", &n);
        CHECK(out && strstr(out, "\"mods/qqqqqqqq/t\"") && !strstr(out, "alexrimp") && !strstr(out, "\"build\""));
        free(out);
    }
}

/* The product record: sections replaced and removed one at a time, others
 * kept; an unreadable record is moved aside, not lost. */
static void test_record(const char *tmp)
{
    char root[MAX_PATH], *text = NULL, path[MAX_PATH];
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\recordmods", tmp);
    CHECK(sh_mb_record_get(root, "claims", &text) == 0 && !text);
    CHECK(sh_mb_record_put(root, "claims", "{\"map-1\":{\"claim\":\"c1\",\"secret\":\"s1\"}}"));
    CHECK(sh_mb_record_put(root, "cache", "{\"aa\":\"bb\"}"));
    CHECK(sh_mb_record_put(root, "claims", "{\"map-2\":{\"claim\":\"c2\"}}"));
    CHECK(sh_mb_record_get(root, "claims", &text) == 1 && text && !strcmp(text, "{\"map-2\":{\"claim\":\"c2\"}}"));
    free(text);
    CHECK(sh_mb_record_get(root, "cache", &text) == 1 && text && !strcmp(text, "{\"aa\":\"bb\"}"));
    free(text);
    CHECK(sh_mb_record_put(root, "cache", NULL));
    CHECK(sh_mb_record_get(root, "cache", &text) == 0);
    free(text);
    CHECK(!sh_mb_record_put(root, "format", "2") && !sh_mb_record_put(root, "links", "{not json"));
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\snapmap-plus.json", root);
    text = (char *)sh_mb_read_file(path, 1 << 20, NULL);
    CHECK(text && !strncmp(text, "{\n  \"format\": 1,\n  \"claims\": {", 30));
    free(text);
    mt_write(root, "snapmap-plus.json", "{broken");
    CHECK(sh_mb_record_get(root, "claims", &text) == -1);
    g_logged = 0;
    CHECK(sh_mb_record_put(root, "links", "{}"));
    CHECK(log_has("snapmap-plus.json is not valid JSON; it was kept as ") && log_has("snapmap-plus.json.unreadable-") &&
          log_has("and a new record started"));
    CHECK(sh_mb_record_get(root, "links", &text) == 1);
    free(text);
    {
        WIN32_FIND_DATAA fd;
        char pattern[MAX_PATH];
        HANDLE h;
        _snprintf_s(pattern, sizeof pattern, _TRUNCATE, "%s\\snapmap-plus.json.unreadable-*", root);
        h = FindFirstFileA(pattern, &fd);
        CHECK(h != INVALID_HANDLE_VALUE);
        if (h != INVALID_HANDLE_VALUE) FindClose(h);
    }
}

/* Another program holds the record open without read sharing: for `ms`, or,
 * with INFINITE, until the test releases it (rec_hold_release), so a long hold
 * outlasts every step that must meet it however slowly the machine runs. */
typedef struct rec_hold { const char *path; DWORD ms; HANDLE taken, release; } rec_hold;
static DWORD WINAPI rec_hold_thread(LPVOID p)
{
    rec_hold *r = (rec_hold *)p;
    HANDLE h = CreateFileA(r->path, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    SetEvent(r->taken);
    if (r->ms == INFINITE) WaitForSingleObject(r->release, INFINITE);
    else Sleep(r->ms);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    return 0;
}
static HANDLE rec_hold_start(rec_hold *r, const char *path, DWORD ms)
{
    HANDLE t;
    r->path = path;
    r->ms = ms;
    r->taken = CreateEventA(NULL, TRUE, FALSE, NULL);
    r->release = CreateEventA(NULL, TRUE, FALSE, NULL);
    t = CreateThread(NULL, 0, rec_hold_thread, r, 0, NULL);
    WaitForSingleObject(r->taken, 5000);
    CloseHandle(r->taken);
    return t;
}
static void rec_hold_release(rec_hold *r, HANDLE t)
{
    SetEvent(r->release);
    WaitForSingleObject(t, 5000);
    CloseHandle(t);
    CloseHandle(r->release);
}

/* A read that fails is never followed by a write of what it could not read: a brief hold is waited for, and a long
 * one fails the read with a plain line naming the file, so that section is not written until it reads again. */
static void test_record_read_failure(const char *tmp)
{
    char root[MAX_PATH], path[MAX_PATH], *text = NULL;
    rec_hold r;
    HANDLE t;
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\recordheld", tmp);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\snapmap-plus.json", root);
    CHECK(sh_mb_record_put(root, "claims", "{\"item-1\":{\"claim\":\"c1\"},\"item-2\":{\"claim\":\"c2\"}}"));
    CHECK(sh_mb_record_put(root, "links", "{\"m\":\"l\"}"));
    /* A brief hold: the read waits for it. */
    t = rec_hold_start(&r, path, 300);
    CHECK(sh_mb_record_get(root, "claims", &text) == 1 && text && strstr(text, "item-2"));
    free(text);
    text = NULL;
    rec_hold_release(&r, t);
    /* A long hold: the read fails and says so; no write follows it. */
    t = rec_hold_start(&r, path, INFINITE);
    g_logged = 0;
    CHECK(sh_mb_record_get(root, "claims", &text) == -1 && !text);
    CHECK(log_has("MODS: record: cannot read ") && log_has("recordheld\\snapmap-plus.json (another program has it open); "
                                                          "its \"claims\" section is not written"));
    {
        /* The sentence a caller shows the player: the file and the next step. */
        char why[MAX_PATH * 4 + 240];
        CHECK(sh_mb_record_why() && !strcmp(sh_mb_record_why(), "Snapmap+'s record of your mods could not be saved; close any program that holds files in "
              "your mods folder, then try again.") && !strstr(sh_mb_record_why(), "snapmap-plus.json"));
        sh_mb_record_why_clear();
        CHECK(!sh_mb_record_why());
    }
    g_logged = 0;
    CHECK(!sh_mb_record_put(root, "cache", "{\"aa\":\"bb\"}"));
    CHECK(log_has("the \"cache\" section of ") && log_has("was not written: the record cannot be read (another program"));
    rec_hold_release(&r, t);
    /* Released: the read-modify-write that read nothing is still refused. */
    g_logged = 0;
    CHECK(!sh_mb_record_put(root, "claims", "{\"item-3\":{\"claim\":\"c3\"}}"));
    CHECK(log_has("the \"claims\" section of ") && log_has("was not written: its last read failed, and the write would drop "
                                                            "what it holds"));
    text = (char *)sh_mb_read_file(path, 1 << 20, NULL);
    CHECK(text && strstr(text, "item-1") && strstr(text, "item-2") && !strstr(text, "item-3") && strstr(text, "\"links\""));
    free(text);
    text = NULL;
    /* Read again, the section is written as usual, and nothing was moved aside. */
    CHECK(sh_mb_record_get(root, "claims", &text) == 1 && text && strstr(text, "item-1"));
    free(text);
    CHECK(sh_mb_record_put(root, "claims", "{\"item-1\":{\"claim\":\"c1\"},\"item-2\":{\"claim\":\"c2\"},\"item-3\":{\"claim\":\"c3\"}}"));
    CHECK(sh_mb_record_get(root, "links", &text) == 1 && text && !strcmp(text, "{\"m\":\"l\"}"));
    free(text);
    {
        WIN32_FIND_DATAA fd;
        char pattern[MAX_PATH];
        HANDLE h;
        _snprintf_s(pattern, sizeof pattern, _TRUNCATE, "%s\\snapmap-plus.json.unreadable-*", root);
        h = FindFirstFileA(pattern, &fd);
        CHECK(h == INVALID_HANDLE_VALUE);
        if (h != INVALID_HANDLE_VALUE) FindClose(h);
    }
}

/* Apply one change to a fresh copy and expect a refusal naming `needle`. */
typedef void (*mutate_fn)(const char *folder);
static int g_case;
static void refused(const char *fixture, const char *tmp, mutate_fn mutate, const sh_mb_resolver *r, const char *needle)
{
    sh_mb_bundle b;
    char folder[MAX_PATH], cause[256];
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\case%d", tmp, ++g_case);
    CHECK(mt_copy_tree(fixture, folder));
    mutate(folder);
    CHECK(!sh_mb_build(folder, SALT, r, &b));
    CHECK_CAUSE(b, needle);
    CHECK(!HO(cause, sh_mb_write(&b, folder, HO_P(0))));
    sh_mb_free(&b);
}

static void accepted(const char *fixture, const char *tmp, mutate_fn mutate, sh_mb_bundle *out)
{
    char folder[MAX_PATH];
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\case%d", tmp, ++g_case);
    CHECK(mt_copy_tree(fixture, folder));
    mutate(folder);
    CHECK(sh_mb_build(folder, SALT, &RESOLVER, out));
    if (out->errors) fprintf(stderr, "  case %d refused: %s\n", g_case, sh_mb_first_cause(out));
}

#define DESC(extra) "{\"name\":\"R2 Imp copy\"" extra "}"
static void m_bad_id(const char *f) { mt_write(f, "mod.json", "{\"id\":\"alex.r2-imp\",\"name\":\"x\"}"); }
static void m_key(const char *f) { mt_write(f, "mod.json", "{\"key\":\"alexrimp\",\"name\":\"x\"}"); }
static void m_legacy(const char *f) { mt_write(f, "mod.json", DESC(",\"legacy\":{\"source\":\"overrides\"}")); }
static void m_era_schema(const char *f) { mt_write(f, "mod.json", DESC(",\"schema\":\"snapmap-plus.package.v2\"")); }
static void m_stock_key(const char *f)
{
    mt_write(f, "mod.json", DESC(",\"stock\":{\"generated/image/mods/alexrimp/imp_icon.bimage\":{\"source\":\"x.bimage\"}}"));
}
static void m_hud_schema(const char *f)
{
    mt_write(f, "mod.json", DESC(",\"hud\":{\"schema\":\"snapmap-plus.weapon-hud.v1\",\"weapons\":{}}"));
}
static void m_old_block(const char *f)
{
    mt_write(f, "mod.json", DESC(",\"snapmap-plus\":{\"format\":1,\"key\":\"alexrimp\",\"build\":2,\"bundle\":\"00\"}"));
}
static void m_no_id(const char *f) { mt_write(f, "mod.json", "{\"name\":\"x\"}"); }
static void m_no_name(const char *f) { mt_write(f, "mod.json", "{\"version\":\"1.0.0\"}"); }
static void m_bad_json(const char *f) { mt_write(f, "mod.json", "{\"name\":\"x\",\"name\":\"y\"}"); }
static void m_strings_outside(const char *f) { mt_write(f, "mod.json", DESC(",\"strings\":{\"en\":{\"mods/other/t\":\"x\"}}")); }
static void m_strings_inside(const char *f) { mt_write(f, "mod.json", DESC(",\"strings\":{\"en\":{\"t\":\"x\"}}")); }
static void m_string_edits(const char *f)
{
    mt_write(f, "mod.json", DESC(",\"strings\":{\"en\":{\"t\":\"x\",\"SnapEntity_Demon_Baron\":\"Big\","
                                 "\"sh_bv_navigation_desc\":\"Mine\"}}"));
}
/* The game's rows of every prefix, each written with and without its '#', and an own key written "#str_<name>". */
static void m_string_prefixes(const char *f)
{
    mt_write(f, "mod.json", DESC(",\"strings\":{\"en\":{\"#swf_guis_bfgmarq3\":\"Sign\",\"swf_guis_bfgmarq4\":\"Sign 4\","
                                 "\"#dlc_str_ammo_hellRazerGun\":\"Cells\",\"dlc_weapon_boomerang\":\"Mine\","
                                 "\"#str_snapentity_demon_baron\":\"Big\",\"#str_my_line\":\"Mine\",\"t\":\"x\"}}"));
}
static void m_string_twice(const char *f)
{
    mt_write(f, "mod.json", DESC(",\"strings\":{\"en\":{\"#swf_guis_bfgmarq3\":\"A\",\"swf_guis_bfgmarq3\":\"B\"}}"));
}
static void m_strings_slash(const char *f) { mt_write(f, "mod.json", DESC(",\"strings\":{\"en\":{\"mods/alexrimp/t\":\"x\"}}")); }
static void m_strings_bare(const char *f) { mt_write(f, "mod.json", DESC(",\"strings\":{\"en\":{\"has space\":\"x\"}}")); }
static void m_strings_invalid_value(const char *f) { mt_write(f, "mod.json", DESC(",\"strings\":{\"older\":{\"t\":3}}")); }
static void m_bad_version(const char *f) { mt_write(f, "mod.json", "{\"version\":\"1/2\",\"name\":\"x\"}"); }
static void m_reserved(const char *f) { mt_write(f, "mod.json", DESC(",\"files\":[]")); }
static void m_float(const char *f) { mt_write(f, "mod.json", DESC(",\"hud\":{\"scale\":1.5e1}")); }
static void m_decimal(const char *f) { mt_write(f, "mod.json", DESC(",\"hud\":{\"scale\":-1.5,\"pos\":[0.0,12.25,-0.70710678118654757]}")); }
static void m_bad_cvar(const char *f) { mt_write(f, "mod.json", DESC(",\"requirements\":{\"cvars\":{\"g-god\":\"1\"}}")); }
static void m_bad_cvar_value(const char *f) { mt_write(f, "mod.json", DESC(",\"requirements\":{\"cvars\":{\"r_fov\":90.5}}")); }
static void m_bad_cvar_twice(const char *f) { mt_write(f, "mod.json", DESC(",\"requirements\":{\"cvars\":{\"r_fov\":1,\"R_FOV\":2}}")); }
static void m_bad_req_key(const char *f) { mt_write(f, "mod.json", DESC(",\"requirements\":{\"dlls\":{}}")); }
static void m_bad_line(const char *f) { mt_write(f, "mod.json", DESC(",\"requirements\":{\"commands\":{\"activate\":[\"echo a; quit\"]}}")); }
static void m_bad_line_ctrl(const char *f) { mt_write(f, "mod.json", DESC(",\"requirements\":{\"commands\":{\"deactivate\":[\"echo a\\nquit\"]}}")); }
static void m_bad_line_key(const char *f) { mt_write(f, "mod.json", DESC(",\"requirements\":{\"commands\":{\"start\":[\"echo\"]}}")); }
/* Requirements of any size: 300 lines and 200 cvars, with long names, values
 * and lines. */
static void m_many_reqs(const char *f)
{
    size_t cap = 1u << 20, at = 0;
    char *t = (char *)malloc(cap);
    int i;
    if (!t) return;
    at += (size_t)_snprintf_s(t + at, cap - at, _TRUNCATE, "{\"name\":\"R2 Imp copy\",\"requirements\":{\"commands\":{\"activate\":[");
    for (i = 0; i < 300; i++)
        at += (size_t)_snprintf_s(t + at, cap - at, _TRUNCATE, "%s\"echo line %d %0400d\"", i ? "," : "", i, i);
    at += (size_t)_snprintf_s(t + at, cap - at, _TRUNCATE, "]},\"cvars\":{");
    for (i = 0; i < 200; i++)
        at += (size_t)_snprintf_s(t + at, cap - at, _TRUNCATE, "%s\"sh_a_cvar_name_longer_than_sixty_four_characters_for_the_test_%03d\":\"%0300d\"",
                                  i ? "," : "", i, i);
    _snprintf_s(t + at, cap - at, _TRUNCATE, "}}}");
    mt_write(f, "mod.json", t);
    free(t);
}
static void m_gates_only(const char *f)
{
    mt_write(f, "mod.json", DESC(",\"requirements\":{\"cvars\":{\"g_useImageBlackList\":\"0\",\"g_useResourceBlackList\":\"0\"}}"));
}
static void m_scope_map(const char *f) { mt_write(f, "mod.json", DESC(",\"scope\":\"map\"")); }
static void m_req_general(const char *f)
{
    mt_write(f, "mod.json", DESC(",\"requirements\":{\"commands\":{\"deactivate\":[\"echo bye\"],"
                                 "\"activate\":[\"  echo hi \",\"bind x \\\"say hi\\\"\"]},"
                                 "\"cvars\":{\"r_label\":\"two words\",\"g_god\":true,\"com_maxFps\":120,\"g_off\":false}}"));
}
/* The material's own image carried only in the decal atlas folder. */
static void m_decal_only(const char *f)
{
    char from[MAX_PATH * 2], to[MAX_PATH * 2];
    _snprintf_s(from, sizeof from, _TRUNCATE, "%s\\images\\imp_icon.bimage", f);
    _snprintf_s(to, sizeof to, _TRUNCATE, "%s\\atlases\\decals\\imp_icon.bimage", f);
    mt_mkdirs_for(to);
    CHECK(MoveFileA(from, to));
}
static void m_bad_home(const char *f) { mt_write(f, "mod.json", DESC(",\"homepage\":\"ftp://x\"")); }
static void m_both(const char *f) { mt_write(f, "package.json", DESC("")); }
static void m_no_desc(const char *f) { mt_delete(f, "mod.json"); }
static void m_bad_ext(const char *f) { mt_write(f, "entities\\notes.txt", "x"); }
static void m_outside(const char *f) { mt_write(f, "readme.md", "x"); }
static void m_scenes_x(const char *f) { mt_write(f, "mod.json", DESC(",\"scenes\":{\"mods/alexrimp/n\":{}}")); }
static int extra_refuses(const char *salt, const char *extra, size_t len, char **cause)
{
    (void)len;
    if (!strcmp(salt, SALT) && strstr(extra, "\"scenes\"")) {
        ho_set(cause, "mod.json \"scenes\" is refused: test");
        return 0;
    }
    return 1;
}
static void m_empty(const char *f) { mt_write(f, "images\\empty.bimage", ""); }
static void m_unns_decl(const char *f) { mt_write(f, "native\\generated\\decls\\entitydef\\other\\thing.decl", "{\r\n}"); }
static void m_unns_raw(const char *f) { mt_write(f, "native\\generated\\image\\other\\x.bimage", "bytes"); }
static void m_bad_type(const char *f) { mt_write(f, "decls\\nosuchtype\\x.decl", "{\r\n}"); }
static void m_ill_formed(const char *f) { mt_write(f, "entities\\broken.decl", "{\r\n\tinherit = \"x;\r\n"); }
static void m_missing_need(const char *f)
{
    mt_write(f, "entities\\needy.decl",
             "{\r\n\tinherit = \"mods/alexrimp/nothing_here\";\r\n}");
}
/* A mod is whole in itself: a name in another mod's namespace is refused, whatever kind of need it is (an image
 * that resolves to nothing is otherwise only a warning) and whether or not that mod is installed. */
static void m_foreign_need(const char *f)
{
    mt_write(f, "entities\\borrower.decl", "{\r\n\tinherit = \"mods/othermodx/thing\";\r\n}");
}
static void m_foreign_image(const char *f)
{
    mt_write(f, "materials\\borrowed.decl", "{\r\ndiffusemap\t\"mods/othermodx/skin.tga\"\r\n}\r\n");
}
static void m_shadow_ok(const char *f)
{
    mt_write(f, "mod.json", DESC(""));
    mt_write(f, "native\\generated\\decls\\entitydef\\monster\\imp.decl", "{\r\n\tinherit = \"snapmaps/placeablesnapaiencounter/imp\";\r\n}");
}
/* A shadow whose text keeps a stock animation name the game ships without. */
static void m_shadow_dangling(const char *f)
{
    mt_write(f, "mod.json", DESC(""));
    mt_write(f, "native\\generated\\decls\\md6def\\monster\\imp.md6.decl",
             "{\r\n\tevents {\r\n\t\tanim \"md6/monster/imp/nothing_here.md6anim\" {\r\n\t\t}\r\n\t}\r\n}");
}
static void m_shadow_not_stock(const char *f)
{
    mt_write(f, "mod.json", DESC(""));
    mt_write(f, "native\\generated\\decls\\entitydef\\monster\\not_stock.decl", "{\r\n}");
}
static void m_desc_plain(const char *f) { mt_write(f, "mod.json", DESC("")); }
/* Author keys and a name with a tab: kept as written, built without warnings (the mod store
 * reads the same author part). */
static void m_store_refuses(const char *f)
{
    mt_write(f, "mod.json", "{\"version\":\"1.0.0\",\"name\":\"R2\\tImp\","
                            "\"displayName\":\"x\",\"$schema\":\"y\",\"tags\":[\"a\"]}");
}
/* The same replacement without a "shadows" key. */
static void m_shadow_undeclared(const char *f)
{
    mt_write(f, "mod.json", DESC(""));
    mt_write(f, "native\\generated\\decls\\entitydef\\monster\\imp.decl", "{\r\n\tinherit = \"snapmaps/placeablesnapaiencounter/imp\";\r\n}");
}
/* An intent key ("replaces") the builder does not read. */
static void m_replaces_declared(const char *f)
{
    mt_write(f, "mod.json", DESC(",\"replaces\":[\"generated/decls/entitydef/monster/imp.decl\"]"));
}
static void m_old_player(const char *f)
{
    mt_write(f, "mod.json", DESC(",\"player\":{\"hands\":\"player/fp_hands.md6\"}"));
}
static void m_old_extends(const char *f)
{
    mt_write(f, "mod.json", DESC(",\"extends\":{\"entitydef/ai/conductor/coop/snapmap_default\":\"mods/alexrimp/conductor_entries\"}"));
    mt_write(f, "entities\\conductor_entries.decl",
             "{\r\n\tedit = {\r\n\t\taiTypeList = {\r\n\t\t\tnum = 1;\r\n\t\t\titem[0] = {\r\n\t\t\t\taiType = \"2097152\";\r\n"
             "\t\t\t\tentityDef = \"ai/demon/imp_coop\";\r\n\t\t\t}\r\n\t\t}\r\n\t}\r\n}\r\n");
}
static void m_old_body_events(const char *f)
{
    mt_write(f, "mod.json", DESC(",\"player\":{\"bodyEvents\":\"mods/alexrimp/body_events.md6\"}"));
    mt_write(f, "meshes\\body_events.md6.decl",
             "{\r\n\tevents {\r\n\t}\r\n}\r\n");
}
/* An edited copy outside the decl grammar. */
static void m_copy_unparsed(const char *f)
{
    mt_write(f, "mod.json", DESC(""));
    mt_write(f, "native\\generated\\decls\\entitydef\\monster\\imp.decl", "{\r\n\t= 3;\r\n}");
}
/* A binary at a game name with other bytes. */
static void m_binary_replace(const char *f)
{
    mt_write(f, "mod.json", DESC(""));
    mt_write(f, "native\\cooked\\anim\\md6\\characters\\monsters\\imp\\base\\motion\\combat\\idle.bmd6anim", "not the game's bytes");
}

/* The game's texts of the decls the edits cases copy (a fake installed-content reader). */
static const char *const g_texts[][2] = {
    { "generated/decls/entitydef/monster/imp.decl",
      "{\r\n\tinherit = \"ai/demon/imp\";\r\n\teditorVars {\r\n\t\tplaceable = false;\r\n\t}\r\n}\r\n" },
    { "generated/decls/md6def/monster/imp.md6.decl", "{\r\n\tevents {\r\n\t}\r\n}\r\n" },
    { NULL, NULL }
};
static const char *text_of(const char *source)
{
    int i;
    for (i = 0; g_texts[i][0]; i++) if (!_stricmp(source, g_texts[i][0])) return g_texts[i][1];
    return NULL;
}
static int tx_identify(void *c, const char *source, char sha[SH_MB_HASH_HEX + 1], unsigned long long *size)
{
    const char *t = text_of(source);
    (void)c;
    if (!t) return SH_MB_STOCK_ABSENT;
    sh_mb_sha256_hex(t, strlen(t), sha);
    *size = strlen(t);
    return SH_MB_STOCK_OK;
}
static int tx_read(void *c, const char *source, const char *sha, unsigned char **bytes, size_t *len)
{
    const char *t = text_of(source);
    (void)c; (void)sha;
    if (!t) return SH_MB_STOCK_ABSENT;
    *len = strlen(t);
    *bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, *len + 1);
    if (!*bytes) return SH_MB_STOCK_UNAVAILABLE;
    memcpy(*bytes, t, *len);
    return SH_MB_STOCK_OK;
}
static const sh_mb_stock_ops g_text_ops = { NULL, NULL, tx_identify, NULL, tx_read };

static void m_shadow_not_shipped(const char *f) { mt_write(f, "mod.json", DESC(",\"shadows\":[\"generated/decls/entitydef/monster/imp.decl\"]")); }
static void m_requirements(const char *f)
{
    mt_write(f, "mod.json", DESC(",\"requirements\":{\"cvars\":{\"g_useResourceBlackList\":0,\"g_useImageBlackList\":\"0\"}},"
                                 "\"homepage\":\"https://example.org/imp\",\"description\":{\"hands\":true}"));
}
static void m_nothing(const char *f) { (void)f; }
/* Two levels of mod inheritance: child -> mid -> imp_copy. */
static void m_chain(const char *f)
{
    mt_write(f, "entities\\mid.decl",
             "{\r\n\tinherit = \"mods/alexrimp/imp_copy\";\r\n\tedit = {\r\n\t\thealth = 100;\r\n\t}\r\n}");
    mt_write(f, "entities\\child.decl",
             "{\r\n\tinherit = \"mods/alexrimp/mid\";\r\n\tedit = {\r\n\t}\r\n}");
}
static void m_companions(const char *f)
{
    m_chain(f);
    mt_write(f, "mod.json", DESC(",\"companions\":{\"mods/alexrimp/mid\":[{\"entityDef\":\"mods/alexrimp/child\","
                             "\"origin\":[0.0,10.5,0.0],\"axis\":[[1,0,0],[0,1,0],[0,0,1]]}]}"));
}
/* A scenes entry's spawn entityDef is a need of the scene node's own decl. */
static void m_scenes(const char *f)
{
    m_chain(f);
    mt_write(f, "mod.json", DESC(",\"scenes\":{\"mods/alexrimp/mid\":{\"anchor\":[563.095,16.698,0.352,179.998],"
                             "\"player\":[-33.678,0,0,0],\"spawn\":[{\"entityDef\":\"mods/alexrimp/child\"}]}}"));
}
static void m_scenes_missing(const char *f)
{
    m_chain(f);
    mt_write(f, "mod.json", DESC(",\"scenes\":{\"mods/alexrimp/mid\":{\"spawn\":[{\"entityDef\":\"mods/alexrimp/gone\"}]}}"));
}
static void m_chain_broken(const char *f)
{
    mt_write(f, "entities\\child.decl",
             "{\r\n\tinherit = \"mods/alexrimp/mid\";\r\n}");
}

static void test_refusals(const char *fixture, const char *tmp)
{
    sh_mb_bundle b;
    sh_mb_resolver no_stock = { NULL, NULL };
    /* Earlier shapes and intent keys: refused with the plain reason. */
    refused(fixture, tmp, m_bad_id, &RESOLVER, SH_MB_EARLIER);
    refused(fixture, tmp, m_key, &RESOLVER, SH_MB_EARLIER);
    refused(fixture, tmp, m_legacy, &RESOLVER, SH_MB_EARLIER);
    refused(fixture, tmp, m_era_schema, &RESOLVER, SH_MB_EARLIER);
    refused(fixture, tmp, m_stock_key, &RESOLVER, SH_MB_EARLIER);
    refused(fixture, tmp, m_hud_schema, &RESOLVER, SH_MB_EARLIER);
    refused(fixture, tmp, m_scope_map, &RESOLVER, SH_MB_EARLIER);
    refused(fixture, tmp, m_shadow_not_shipped, &RESOLVER, SH_MB_EARLIER);
    refused(fixture, tmp, m_replaces_declared, &RESOLVER, SH_MB_EARLIER);
    refused(fixture, tmp, m_old_player, &RESOLVER, SH_MB_EARLIER);
    refused(fixture, tmp, m_old_extends, &RESOLVER, SH_MB_EARLIER);
    refused(fixture, tmp, m_old_body_events, &RESOLVER, SH_MB_EARLIER);
    refused(fixture, tmp, m_old_block, &RESOLVER, SH_MB_EARLIER);
    /* The folder's name is never the key: the salt given is. */
    accepted(fixture, tmp, m_no_id, &b);
    CHECK(b.errors == 0 && !strcmp(b.id, SALT));
    sh_mb_free(&b);
    /* Every strings key the author writes is a name of letters, digits and _ (the product puts <salt>_ in front), never a '/'. */
    refused(fixture, tmp, m_strings_outside, &RESOLVER, "the strings key mods/other/t is not one of the game's");
    refused(fixture, tmp, m_strings_slash, &RESOLVER, "the strings key mods/alexrimp/t is not one of the game's");
    refused(fixture, tmp, m_strings_bare, &RESOLVER, "the strings key has space is not one of the game's");
    refused(fixture, tmp, m_strings_invalid_value, &RESOLVER, "mod.json strings needs an object");
    /* Keys the game or Snapmap+ defines are string edits, unprefixed. */
    accepted(fixture, tmp, m_string_edits, &b);
    CHECK(b.errors == 0 && b.registries &&
          strstr(b.registries, "\"stringEdits\":[\"SnapEntity_Demon_Baron\",\"sh_bv_navigation_desc\"],\"strings\":[\"alexrimp_t\"]") &&
          has_note(&b, "changes the text of 2 strings the game or Snapmap+ defines"));
    if (b.registries && !strstr(b.registries, "stringEdits")) fprintf(stderr, "  registries %s\n", b.registries);
    sh_mb_free(&b);
    CHECK(sh_strkey_is_edit("snapentity_demon_baron", 22) && sh_strkey_is_edit("SH_BV_NAVIGATION_DESC", 21) &&
          !sh_strkey_is_edit("sh_snapentity_dynamic", 21) && !sh_strkey_is_edit("alexrimp_t", 10) && !sh_strkey_is_edit("", 0));
    /* The game's table holds every prefix it ships, from every language (strkeys_game.h): a key of any of them is
     * an edit, whole, with or without its '#'; the same name is never read as both #str_<name> and #<name>. */
    {
        static const struct { const char *written; const char *name; int cls; } forms[] = {
            { "#swf_guis_bfgmarq3", "swf_guis_bfgmarq3", SH_STRKEY_RAW }, { "swf_guis_bfgmarq6", "swf_guis_bfgmarq6", SH_STRKEY_RAW },
            { "SWF_GUIS_BFGMARQ4", "SWF_GUIS_BFGMARQ4", SH_STRKEY_RAW },
            { "#dlc_str_ammo_hellRazerGun", "dlc_str_ammo_hellRazerGun", SH_STRKEY_RAW },
            { "dlc_weapon_boomerang", "dlc_weapon_boomerang", SH_STRKEY_RAW },   /* in no English table: another language's */
            { "#str_snapentity_demon_baron", "snapentity_demon_baron", SH_STRKEY_STR },
            { "snapentity_demon_baron", "snapentity_demon_baron", SH_STRKEY_STR },
            { "#str_sh_bv_navigation", "sh_bv_navigation", SH_STRKEY_STR },
            { "#str_my_line", "my_line", SH_STRKEY_OWN }, { "my_line", "my_line", SH_STRKEY_OWN },
            { "swf_guis_not_a_row", "swf_guis_not_a_row", SH_STRKEY_OWN },
            { "#swf_guis_not_a_row", "swf_guis_not_a_row", SH_STRKEY_RAW },
            /* rows Snapmap+ itself adds to a running game's table are not the game's */
            { "box", "box", SH_STRKEY_OWN }, { "str_snapentity_prop_tyrant_statue", "str_snapentity_prop_tyrant_statue", SH_STRKEY_OWN },
        };
        size_t fi;
        for (fi = 0; fi < sizeof forms / sizeof forms[0]; fi++) {
            const char *name = NULL;
            size_t nn = 0;
            int cls = sh_strkey_author(forms[fi].written, strlen(forms[fi].written), &name, &nn);
            CHECK(cls == forms[fi].cls && name && nn == strlen(forms[fi].name) && !strncmp(name, forms[fi].name, nn));
            if (cls != forms[fi].cls) fprintf(stderr, "  key %s: class %d, want %d\n", forms[fi].written, cls, forms[fi].cls);
        }
        CHECK(sh_strkey_is_edit("#swf_guis_bfgmarq3", 18) && sh_strkey_is_edit("#dlc_weapon_boomerang", 21) &&
              !sh_strkey_is_edit("swf_guis_bfgmarq3", 17) && !sh_strkey_is_edit("#", 1));
    }
    accepted(fixture, tmp, m_string_prefixes, &b);
    CHECK(b.errors == 0 && b.registries &&
          strstr(b.registries, "\"stringEdits\":[\"#dlc_str_ammo_hellRazerGun\",\"#dlc_weapon_boomerang\",\"#swf_guis_bfgmarq3\","
                               "\"#swf_guis_bfgmarq4\",\"snapentity_demon_baron\"],\"strings\":[\"alexrimp_my_line\",\"alexrimp_t\"]") &&
          has_note(&b, "changes the text of 5 strings the game or Snapmap+ defines"));
    if (b.registries && !strstr(b.registries, "#swf_guis_bfgmarq4")) fprintf(stderr, "  registries %s\n", b.registries);
    CHECK(b.own_key_count == 2 && !strcmp(b.own_keys[0], "my_line") && !strcmp(b.own_keys[1], "t"));
    sh_mb_free(&b);
    refused(fixture, tmp, m_string_twice, &RESOLVER, "swf_guis_bfgmarq3");
    accepted(fixture, tmp, m_strings_inside, &b);
    CHECK(b.errors == 0 && b.registries && strstr(b.registries, "\"strings\":[\"alexrimp_t\"]"));
    sh_mb_free(&b);
    refused(fixture, tmp, m_no_name, &RESOLVER, "missing its required name");
    refused(fixture, tmp, m_bad_json, &RESOLVER, "invalid JSON");
    /* A mod has no version: a hand-written one is an unknown author key, kept under extra. */
    accepted(fixture, tmp, m_bad_version, &b);
    CHECK(b.errors == 0 && b.extra && strstr(b.extra, "\"version\":\"1/2\"") && !strstr(b.canonical, ",\"version\":"));
    sh_mb_free(&b);
    refused(fixture, tmp, m_reserved, &RESOLVER, "at its top level that Snapmap+ writes itself; remove them");
    refused(fixture, tmp, m_float, &RESOLVER, "not a plain integer or fixed decimal");
    accepted(fixture, tmp, m_decimal, &b);
    CHECK(strstr(b.canonical, "\"pos\":[0.0,12.25,-0.70710678118654757]") != NULL);
    sh_mb_free(&b);
    refused(fixture, tmp, m_bad_cvar, &RESOLVER, "requirements.cvars key g-god is not a cvar name");
    refused(fixture, tmp, m_bad_cvar_value, &RESOLVER, "requirements.cvars.r_fov must be a string, an integer or a boolean");
    refused(fixture, tmp, m_bad_cvar_twice, &RESOLVER, "names r_fov twice");
    refused(fixture, tmp, m_bad_req_key, &RESOLVER, "requirements key dlls is not supported (cvars, commands)");
    refused(fixture, tmp, m_bad_line, &RESOLVER, "requirements.commands.activate[0] must be one console command");
    refused(fixture, tmp, m_bad_line_ctrl, &RESOLVER, "requirements.commands.deactivate[0] must be one console command");
    refused(fixture, tmp, m_bad_line_key, &RESOLVER, "requirements.commands key start is not supported");
    accepted(fixture, tmp, m_decal_only, &b);
    CHECK(b.needs.unresolved == 0 && find_file(&b, "generated/decalatlas/mods/" SALT "/imp_icon.bimage") &&
          !find_file(&b, "generated/image/mods/" SALT "/imp_icon.bimage"));
    sh_mb_free(&b);
    accepted(fixture, tmp, m_many_reqs, &b);
    CHECK(b.requirements && strstr(b.requirements, "\"echo line 299 ") &&
          strstr(b.requirements, "\"sh_a_cvar_name_longer_than_sixty_four_characters_for_the_test_199\":\""));
    sh_mb_free(&b);
    refused(fixture, tmp, m_bad_home, &RESOLVER, "homepage");
    refused(fixture, tmp, m_no_desc, &RESOLVER, "the mod folder has no mod.json");
    refused(fixture, tmp, m_bad_ext, &RESOLVER, "entities/notes.txt: this folder holds .decl files");
    {
        /* Files beside mod.json are ignored and never carried, package.json among them. */
        sh_mb_bundle ok;
        size_t k;
        /* The registered content check's sentence is the build's cause. */
        sh_mb_set_extra_check(extra_refuses);
        refused(fixture, tmp, m_scenes_x, &RESOLVER, "mod.json \"scenes\" is refused: test");
        sh_mb_set_extra_check(NULL);
        accepted(fixture, tmp, m_scenes_x, &ok);
        sh_mb_free(&ok);
        accepted(fixture, tmp, m_outside, &ok);
        for (k = 0; k < ok.file_count; k++) CHECK(strchr(ok.files[k].path, '/') != NULL);
        sh_mb_free(&ok);
        accepted(fixture, tmp, m_both, &ok);
        sh_mb_free(&ok);
    }
    refused(fixture, tmp, m_empty, &RESOLVER, "empty file");
    refused(fixture, tmp, m_unns_decl, &RESOLVER, "native/generated/decls/entitydef/other/thing.decl is not one of DOOM's "
            "files, so it is the mod's own; move it to entities/other/thing.decl.");
    refused(fixture, tmp, m_unns_raw, &RESOLVER, "native/generated/image/other/x.bimage is not one of DOOM's files, so it "
            "is the mod's own; move it to images/other/x.bimage.");
    refused(fixture, tmp, m_bad_type, &RESOLVER, "names no decl type");
    refused(fixture, tmp, m_ill_formed, &RESOLVER, "not a well-formed decl");
    refused(fixture, tmp, m_missing_need, &RESOLVER, "resolves to nothing");
    refused(fixture, tmp, m_foreign_need, &RESOLVER, "names entityDef mods/othermodx/thing, which this mod does not hold: "
                                                     "mods/othermodx/ is not this mod's namespace");
    refused(fixture, tmp, m_foreign_image, &RESOLVER, "mods/othermodx/ is not this mod's namespace");
    /* Additive mods: a native/ file must be at a DOOM path. */
    refused(fixture, tmp, m_shadow_not_stock, &RESOLVER, "native/generated/decls/entitydef/monster/not_stock.decl is not "
            "one of DOOM's files, so it is the mod's own; move it to entities/monster/not_stock.decl.");
    {
        char plain[65];
        accepted(fixture, tmp, m_desc_plain, &b);
        strcpy_s(plain, sizeof plain, b.hash);
        CHECK(b.errors == 0 && b.note_count == 0);
        CHECK(b.warnings == 0);
        sh_mb_free(&b);
        /* Any author key and name are the author's: built, nothing warned. */
        accepted(fixture, tmp, m_store_refuses, &b);
        CHECK(b.errors == 0 && b.warnings == 0);
        CHECK(!has_note(&b, "mod store"));
        sh_mb_free(&b);
        (void)plain;
    }
    refused(fixture, tmp, m_nothing, &no_stock, "could not read the game's files to look for it");

    refused(fixture, tmp, m_chain_broken, &RESOLVER, "needs entityDef mods/alexrimp/mid, which resolves to nothing");
    accepted(fixture, tmp, m_chain, &b);
    {
        const sh_mb_file *child = find_file(&b, "generated/decls/entitydef/mods/alexrimp/child.decl");
        const sh_mb_file *mid = find_file(&b, "generated/decls/entitydef/mods/alexrimp/mid.decl");
        CHECK(child && child->need_count == 1 && has_need(child, "entityDef", "mods/alexrimp/mid"));
        CHECK(mid && mid->need_count == 1 && has_need(mid, "entityDef", "mods/alexrimp/imp_copy"));
        CHECK(strstr(b.canonical, "{\"blob\":\"") && strstr(b.canonical, "\"needs\":[{\"name\":\"mods/alexrimp/mid\",\"type\":\"entityDef\"}]"));
    }
    sh_mb_free(&b);
    accepted(fixture, tmp, m_companions, &b);
    {
        const sh_mb_file *mid = find_file(&b, "generated/decls/entitydef/mods/alexrimp/mid.decl");
        CHECK(mid && mid->need_count == 2 && has_need(mid, "entityDef", "mods/alexrimp/child") &&
              has_need(mid, "entityDef", "mods/alexrimp/imp_copy"));
        CHECK(b.extra && strstr(b.extra, "\"companions\""));
    }
    sh_mb_free(&b);
    accepted(fixture, tmp, m_scenes, &b);
    {
        const sh_mb_file *mid = find_file(&b, "generated/decls/entitydef/mods/alexrimp/mid.decl");
        CHECK(mid && mid->need_count == 2 && has_need(mid, "entityDef", "mods/alexrimp/child") &&
              has_need(mid, "entityDef", "mods/alexrimp/imp_copy"));
        CHECK(b.extra && strstr(b.extra, "\"scenes\""));
    }
    sh_mb_free(&b);
    refused(fixture, tmp, m_scenes_missing, &RESOLVER, "needs entityDef mods/alexrimp/gone, which resolves to nothing");

    /* A decl at a game name is an edited copy: the builder records its structural diff against the game's text (the
     * block's "edits"), read here through a fake installed-content reader. */
    sh_mb_set_stock_ops(&g_text_ops);
    accepted(fixture, tmp, m_shadow_ok, &b);
    {
        const sh_mb_file *imp = find_file(&b, "generated/decls/entitydef/monster/imp.decl");
        CHECK(b.errors == 0 && b.edit_files == 1 && b.edits && imp && imp->edit && imp->shadowed &&
              imp->cls == SH_MB_CLASS_REPLACE && imp->edited && b.classes.replaces == 0 && b.classes.edits == 1 &&
              b.shadow_count == 1);
        CHECK(b.edits && strstr(b.edits, "\"file\":\"generated/decls/entitydef/monster/imp.decl\"") &&
              strstr(b.edits, "\"op\":\"set\",\"path\":[\"inherit\"]") && strstr(b.edits, "\"op\":\"remove\",\"path\":[\"editorVars\"]"));
        if (b.edits && !strstr(b.edits, "\"op\":\"set\",\"path\":[\"inherit\"]")) fprintf(stderr, "  edits: %s\n", b.edits);
    }
    CHECK(has_note(&b, "edits generated/decls/entitydef/monster/imp.decl: 2 operations (1 set, 1 removed,") &&
          has_note(&b, "edits 1 game file: maps that declare this mod get the game's text with these edits"));
    CHECK(strstr(b.canonical, ",\"shadows\":[\"generated/decls/entitydef/monster/imp.decl\"]}") != NULL);
    {
        /* The block's edits survive a write and a load. */
        sh_mb_bundle back;
        char folder[MAX_PATH], path[MAX_PATH], cause[256];
        memset(&back, 0, sizeof back);
        _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\case%d", tmp, g_case);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\mod.json", folder);
        CHECK(HO(cause, sh_mb_write(&b, folder, HO_P(0))) && sh_mb_load(path, &back) && back.edit_files == 1 && back.edits &&
              strstr(back.edits, "generated/decls/entitydef/monster/imp.decl"));
        sh_mb_free(&back);
    }
    {
        /* The same copy again: one hash. */
        sh_mb_bundle undeclared;
        char shadow_hash[65];
        strcpy_s(shadow_hash, sizeof shadow_hash, b.hash);
        accepted(fixture, tmp, m_shadow_undeclared, &undeclared);
        CHECK(undeclared.errors == 0 && undeclared.edit_files == 1 && !strcmp(undeclared.hash, shadow_hash));
        sh_mb_free(&undeclared);
    }
    sh_mb_free(&b);
    /* A copy outside the decl grammar cannot be diffed. */
    refused(fixture, tmp, m_copy_unparsed, &RESOLVER,
            "imp.decl does not parse as a decl (line 2: expected a key, found '='); the product derives the edits from the "
            "whole edited copy of generated/decls/entitydef/monster/imp.decl");
    /* A binary at a DOOM path with other bytes is a replacement, not a refusal. */
    accepted(fixture, tmp, m_binary_replace, &b);
    CHECK(b.errors == 0 && b.shadow_count == 1 && b.classes.replaces == 1 && !b.edits);
    sh_mb_free(&b);
    /* A copy keeping a stock name the game lacks is reported, not refused;
     * the same dangling name in a mod's own decl still refuses (m_missing_need). */
    accepted(fixture, tmp, m_shadow_dangling, &b);
    if (b.errors || b.warnings != 1) fprintf(stderr, "  dangling shadow: %s / %s\n", sh_mb_first_cause(&b), b.first_warning);
    CHECK(b.errors == 0 && b.warnings == 1 && b.needs.unresolved == 1 &&
          strstr(b.first_warning, "resolves to nothing (a replaced stock file") != NULL &&
          find_file(&b, "generated/decls/md6def/monster/imp.md6.decl")->edit &&
          b.edits && strstr(b.edits, "\"op\":\"bag\",\"path\":[\"events\"]"));
    sh_mb_free(&b);
    /* Without a reader the game's text cannot be read: the copy is refused. */
    sh_mb_set_stock_ops(NULL);
    refused(fixture, tmp, m_shadow_ok, &RESOLVER,
            "imp.decl: the game's generated/decls/entitydef/monster/imp.decl cannot be read, so the edits this copy makes "
            "cannot be derived");
    /* Values normalise to strings; unknown keys travel under extra. */
    accepted(fixture, tmp, m_requirements, &b);
    CHECK(b.requirements && !strcmp(b.requirements, GATES_CANONICAL));
    CHECK(b.extra && strstr(b.extra, "\"description\":{\"hands\":true}") && b.homepage);
    sh_mb_free(&b);
    /* A bundle carrying only the two gates: its canonical text and hash. */
    accepted(fixture, tmp, m_gates_only, &b);
    CHECK(b.requirements && !strcmp(b.requirements, GATES_CANONICAL));
    CHECK(strstr(b.canonical, ",\"requirements\":" GATES_CANONICAL "}") != NULL);
    CHECK(!strcmp(b.hash, GATES_GOLDEN_HASH));
    if (strcmp(b.hash, GATES_GOLDEN_HASH)) fprintf(stderr, "  gates-only hash %s\n", b.hash);
    CHECK(!strstr(b.canonical, "scope"));
    sh_mb_free(&b);
    /* Any cvar and any console line: sorted names, string values (true "1",
     * false "0", integers as digits), lines trimmed and in the author's order,
     * "commands" before "cvars". */
    accepted(fixture, tmp, m_req_general, &b);
    CHECK(b.requirements && !strcmp(b.requirements,
          "{\"commands\":{\"activate\":[\"echo hi\",\"bind x \\\"say hi\\\"\"],\"deactivate\":[\"echo bye\"]},"
          "\"cvars\":{\"com_maxFps\":\"120\",\"g_god\":\"1\",\"g_off\":\"0\",\"r_label\":\"two words\"}}"));
    if (b.requirements) printf("modbundle_test: general requirements canonical %s\n", b.requirements);
    CHECK(strcmp(b.hash, GATES_GOLDEN_HASH) != 0);
    sh_mb_free(&b);
    /* The canonicaliser on its own: empty lists vanish, "cvars" stays. */
    {
        static const char *const empty_lists = "{\"commands\":{\"activate\":[],\"deactivate\":[]},\"cvars\":{\"b\":false,\"a\":\"x\"}}";
        static const char *const accented = "{\"cvars\":{\"a\":\"\\u00e9\"}}";
        char cause[HO_TEXT];
        char *c = HOT(char *, cause, sh_mb_requirements_canonical(empty_lists, strlen(empty_lists), HO_P(0)));
        CHECK(c && !strcmp(c, "{\"cvars\":{\"a\":\"x\",\"b\":\"0\"}}"));
        free(c);
        c = HOT(char *, cause, sh_mb_requirements_canonical("{}", 2, HO_P(0)));
        CHECK(c && !strcmp(c, "{\"cvars\":{}}"));
        free(c);
        c = HOT(char *, cause, sh_mb_requirements_canonical(accented, strlen(accented), HO_P(0)));
        CHECK(!c && strstr(cause, "printable ASCII"));
        free(c);
        c = HOT(char *, cause, sh_mb_requirements_canonical("[]", 2, HO_P(0)));
        CHECK(!c && strstr(cause, "must be an object"));
    }

    /* Put the link inside the author tree in the current fixture. */
    {
        char folder[MAX_PATH], target[MAX_PATH], link[MAX_PATH];
        wchar_t wl[MAX_PATH], wt[MAX_PATH];
        _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\case%d", tmp, ++g_case);
        CHECK(mt_copy_tree(fixture, folder));
        _snprintf_s(target, sizeof target, _TRUNCATE, "%s\\mod.json", folder);
        _snprintf_s(link, sizeof link, _TRUNCATE, "%s\\entities\\link.decl", folder);
        MultiByteToWideChar(CP_UTF8, 0, link, -1, wl, MAX_PATH);
        MultiByteToWideChar(CP_UTF8, 0, target, -1, wt, MAX_PATH);
        if (CreateSymbolicLinkW(wl, wt, SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
            CHECK(!sh_mb_build(folder, SALT, &RESOLVER, &b));
            CHECK_CAUSE(b, "symbolic link");
            sh_mb_free(&b);
        } else {
            DWORD error = GetLastError();
            if (error == ERROR_PRIVILEGE_NOT_HELD || error == ERROR_ACCESS_DENIED)
                printf("modbundle_test: symbolic link case skipped (no symlink rights, error %lu)\n", error);
            else {
                fprintf(stderr, "could not create test link %s (error %lu)\n", link, error);
                CHECK(0);
            }
        }
    }
}

/* Decl text compares without its line ends: CRLF equals LF, the final run
 * of line ends is ignored, and any other byte is content. */
static void test_text_same(void)
{
    const unsigned char crlf[] = "{\r\n\tx = 1;\r\n}\r\n", lf[] = "{\n\tx = 1;\n}", more[] = "{\n\tx = 1;\n}\n\n\r\n",
                        other[] = "{\n\tx = 2;\n}\n", lone_cr[] = "{\r\tx = 1;\r\n}\r\n", gap[] = "{\n\n\tx = 1;\n}\n";
    CHECK(sh_mb_text_same(crlf, sizeof crlf - 1, lf, sizeof lf - 1));
    CHECK(sh_mb_text_same(lf, sizeof lf - 1, more, sizeof more - 1));
    CHECK(sh_mb_text_same(crlf, sizeof crlf - 1, crlf, sizeof crlf - 1));
    CHECK(!sh_mb_text_same(crlf, sizeof crlf - 1, other, sizeof other - 1));
    CHECK(!sh_mb_text_same(lone_cr, sizeof lone_cr - 1, lf, sizeof lf - 1));   /* a lone CR is content */
    CHECK(!sh_mb_text_same(gap, sizeof gap - 1, lf, sizeof lf - 1));           /* an inner blank line too */
    CHECK(!sh_mb_text_same(lf, sizeof lf - 1, (const unsigned char *)"{", 1));
    CHECK(sh_mb_text_same((const unsigned char *)"\r\n", 2, (const unsigned char *)"", 0));
}

static void test_md5fold(void)
{
    unsigned char d[16];
    char a[120];
    sh_mb_md5("abc", 3, d);
    CHECK(d[0] == 0x90 && d[1] == 0x01 && d[15] == 0x72);
    CHECK(sh_mb_md5fold("", 0) == 0x3b75655eu);
    CHECK(sh_mb_md5fold("abc", 3) == 0x275fa452u);
    memset(a, 'a', sizeof a);
    CHECK(sh_mb_md5fold(a, 56) == 0x1fc94972u);    /* padding crosses a block */
    CHECK(sh_mb_md5fold(a, 64) == 0x994388a2u);
    CHECK(sh_mb_md5fold(a, 119) == 0x4709fc8au);
}

static void test_spirv_names(void)
{
    char out[512], prog[256], mask[17];
    CHECK(HOS(out, sh_mb_spirv_request("mods/a/tint", ".vspv")) && !strcmp(out, "generated/spirv/mods/a/tint.vspv"));
    CHECK(HOS(out, sh_mb_spirv_request("generated/renderprogs/permutations/mods/a/tint_0000000000000001.decl", ".fspv")) &&
          !strcmp(out, "generated/spirv/generated/renderprogs/permutations/mods/a/tint_0000000000000001.fspv"));
    /* The spellings the archive and the engine use (19- and 17-character names). */
    CHECK(HOS(out, sh_mb_spirv_request("generated/renderprogs/permutations/cyberdemonshockwave_0000000000000001.decl", ".fspv")) &&
          !strcmp(out, "generated/spirv/generated/renderprogs/permutations/cyberdemonshockwave_0000000000/000001.fspv"));
    CHECK(HOS(out, sh_mb_spirv_request("generated/renderprogs/permutations/abcdefghijklmnopq_0000000000000001.decl", ".vspv")) &&
          !strcmp(out, "generated/spirv/generated/renderprogs/permutations/abcdefghijklmnopq_000000000000/0001.vspv"));
    /* 37 characters with the extension stay whole; 38 split. */
    CHECK(HOS(out, sh_mb_spirv_request("mods/a/abcdefghijklmnopqrstuvwxyz012345", ".vspv")) &&
          !strcmp(out, "generated/spirv/mods/a/abcdefghijklmnopqrstuvwxyz012345.vspv"));
    CHECK(HOS(out, sh_mb_spirv_request("mods/a/abcdefghijklmnopqrstuvwxyz0123456", ".vspv")) &&
          !strcmp(out, "generated/spirv/mods/a/abcdefghijklmnopqrstuvwxyz0123/456.vspv"));
    CHECK(HO(prog, sh_mb_rp_permutation("generated/renderprogs/permutations/mods/a/tint_0000000000000001.decl", HO_P(0), mask)) &&
          !strcmp(prog, "mods/a/tint") && !strcmp(mask, "0000000000000001"));
    CHECK(!HO(prog, sh_mb_rp_permutation("generated/renderprogs/permutations/mods/a/x_1.decl", HO_P(0), mask)));
    CHECK(!HO(prog, sh_mb_rp_permutation("generated/renderprogs/permutations/mods/a/tint_000000000000000g.decl", HO_P(0), mask)));
    CHECK(!HO(prog, sh_mb_rp_permutation("generated/renderprogs/permutations/_0000000000000001.decl", HO_P(0), mask)));
    CHECK(!HO(prog, sh_mb_rp_permutation("generated/renderprogs/mods/a/tint_0000000000000001.decl", HO_P(0), mask)));
}

static void rp_put(const char *folder, const char *rel, const void *data, size_t n)
{
    char path[MAX_PATH * 2];
    FILE *f = NULL;
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", folder, rel);
    for (char *p = path + strlen(folder) + 1; *p; p++) if (*p == '/') *p = '\\';
    mt_mkdirs_for(path);
    if (fopen_s(&f, path, "wb") == 0 && f) { fwrite(data, 1, n, f); fclose(f); }
}

static void rp_be32(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16); p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v;
}

#define RP_VS "#version 450 core\nvoid main() { gl_Position = vec4( 0.0 ); }\n"
#define RP_FS "#version 450 core\nlayout( location = 0 ) out vec4 o;\nvoid main() { o = vec4( 1.0 ); }\n"
#define RP_DECL "{\r\n\tparms {\r\n\t\tstageSort\tsortEmit\r\n\t}\r\n}"
#define RP_PERM "{\r\n\tpermutations {\r\n\t\tdefault AMD_VK_EXTENSIONS\r\n\t}\r\n}"
#define RP_MAT "{\r\nstageprogram\t\"programs/tint\"\r\ntransmap\t_white\r\n}\r\n"

/* A cooked program: magic, checksum of `decl`, 16 bytes standing in for the
 * parm blocks, three stage records and the 36-byte trailer. */
static size_t rp_bin(unsigned char *out, const char *decl, unsigned checksum_xor, unsigned magic)
{
    const char *st[3] = { RP_VS, RP_FS, "" };
    size_t pos = 0, k, n = strlen(decl);
    while (n && (decl[n - 1] == '\n' || decl[n - 1] == '\r' || decl[n - 1] == ' ')) n--;
    rp_be32(out, magic);
    rp_be32(out + 4, sh_mb_md5fold(decl, n) ^ checksum_xor);
    pos = 8;
    memset(out + pos, 0, 16); pos += 16;
    for (k = 0; k < 3; k++) {
        size_t ln = strlen(st[k]);
        memset(out + pos, 0xff, 10); out[pos + 8] = 0; out[pos + 9] = (unsigned char)(k == 1 ? 1 : 3); pos += 10;
        out[pos] = (unsigned char)ln; out[pos + 1] = (unsigned char)(ln >> 8); out[pos + 2] = 0; out[pos + 3] = 0; pos += 4;
        memcpy(out + pos, st[k], ln); pos += ln;
    }
    memset(out + pos, 0xff, 36); pos += 36;
    return pos;
}

/* A SPIR-V file: the engine's header and 8 bytes of module. */
static size_t rp_spv(unsigned char *out, const char *stage, unsigned version, unsigned hash_xor, unsigned len_add)
{
    rp_be32(out, version);
    rp_be32(out + 4, sh_mb_md5fold(stage, strlen(stage)) ^ hash_xor);
    rp_be32(out + 8, 0x12345678u);
    rp_be32(out + 12, 8 + len_add);
    memcpy(out + 16, "\x03\x02\x23\x07\x00\x00\x01\x00", 8);
    return 24;
}

enum { RP_OK, RP_BAD_SUM, RP_BAD_MAGIC, RP_BAD_HASH, RP_BAD_VERSION, RP_BAD_LENGTH, RP_NO_FSPV, RP_NO_PERM_SPV,
       RP_NO_PERM, RP_NO_BIN, RP_BARE_NAME, RP_DOT_NAME, RP_INCLUDE, RP_PIPELINES, RP_GLSLBIN, RP_GLSL,
       RP_ORPHAN_PERM, RP_GL_BIN_SUM, RP_GL_BIN_OK, RP_ORPHAN_SPV };

static void rp_rel(char *rel, size_t cap, const char *fmt, const char *name)
{
    char req[512];
    _snprintf_s(req, sizeof req, _TRUNCATE, fmt, name);
    mt_author("trpcases", req, rel, cap);
}

static void rp_case(const char *tmp, int which, const char *needle)
{
    char folder[MAX_PATH];
    unsigned char buf[2048];
    size_t n;
    sh_mb_bundle b;
    const char *prog = which == RP_DOT_NAME ? "mods/trpcases/ti.nt" : "mods/trpcases/tint";
    char rel[512];
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\case%d", tmp, ++g_case);
    CreateDirectoryA(folder, NULL);
    mt_write(folder, "mod.json", "{\"name\":\"render program probe\",\"snapmap-plus\":{\"format\":2,\"salt\":\"trpcases\"}}");
    rp_rel(rel, sizeof rel, "generated/decls/renderprog/%s.decl", prog);
    rp_put(folder, rel, RP_DECL, strlen(RP_DECL));
    if (which != RP_NO_BIN) {
        n = rp_bin(buf, RP_DECL, which == RP_BAD_SUM ? 1u : 0u, which == RP_BAD_MAGIC ? 0xB68800AEu : 0xB68800ADu);
        rp_rel(rel, sizeof rel, "generated/renderprogs/%s_pc_vulkan.bin", prog);
        rp_put(folder, rel, buf, n);
    }
    n = rp_spv(buf, RP_VS, 4, 0, 0);
    rp_rel(rel, sizeof rel, "generated/spirv/%s.vspv", prog);
    rp_put(folder, rel, buf, n);
    if (which != RP_NO_FSPV) {
        n = rp_spv(buf, RP_FS, which == RP_BAD_VERSION ? 3u : 4u, which == RP_BAD_HASH ? 1u : 0u, which == RP_BAD_LENGTH ? 4u : 0u);
        rp_rel(rel, sizeof rel, "generated/spirv/%s.fspv", prog);
        rp_put(folder, rel, buf, n);
    }
    if (which != RP_NO_PERM) {
        const char *pp = which == RP_ORPHAN_PERM ? "mods/trpcases/other" : prog;
        rp_rel(rel, sizeof rel, "generated/renderprogs/permutations/%s_0000000000000001.decl", pp);
        rp_put(folder, rel, RP_PERM, strlen(RP_PERM));
        n = rp_bin(buf, RP_PERM, 0, 0xB68800ADu);
        rp_rel(rel, sizeof rel, "generated/renderprogs/permutations/%s_0000000000000001_pc_vulkan.bin", pp);
        rp_put(folder, rel, buf, n);
        n = rp_spv(buf, RP_VS, 4, 0, 0);
        rp_rel(rel, sizeof rel, "generated/spirv/generated/renderprogs/permutations/%s_0000000000000001.vspv", pp);
        rp_put(folder, rel, buf, n);
        if (which != RP_NO_PERM_SPV) {
            n = rp_spv(buf, RP_FS, 4, 0, 0);
            rp_rel(rel, sizeof rel, "generated/spirv/generated/renderprogs/permutations/%s_0000000000000001.fspv", pp);
            rp_put(folder, rel, buf, n);
        }
    }
    if (which == RP_ORPHAN_PERM) {   /* the program's own permutation, so only the orphan is wrong */
        rp_rel(rel, sizeof rel, "generated/renderprogs/permutations/%s_0000000000000001.decl", prog);
        rp_put(folder, rel, RP_PERM, strlen(RP_PERM));
        n = rp_bin(buf, RP_PERM, 0, 0xB68800ADu);
        rp_rel(rel, sizeof rel, "generated/renderprogs/permutations/%s_0000000000000001_pc_vulkan.bin", prog);
        rp_put(folder, rel, buf, n);
        n = rp_spv(buf, RP_VS, 4, 0, 0);
        rp_rel(rel, sizeof rel, "generated/spirv/generated/renderprogs/permutations/%s_0000000000000001.vspv", prog);
        rp_put(folder, rel, buf, n);
        n = rp_spv(buf, RP_FS, 4, 0, 0);
        rp_rel(rel, sizeof rel, "generated/spirv/generated/renderprogs/permutations/%s_0000000000000001.fspv", prog);
        rp_put(folder, rel, buf, n);
    }
    if (which == RP_GL_BIN_SUM || which == RP_GL_BIN_OK) {
        n = rp_bin(buf, RP_DECL, which == RP_GL_BIN_SUM ? 2u : 0u, 0xB68800ADu);
        rp_put(folder, "programs/tint_pc.bin", buf, n);
    }
    if (which == RP_ORPHAN_SPV) {
        n = rp_spv(buf, RP_FS, 4, 0, 0);
        rp_put(folder, "programs/spirv/unused.fspv", buf, n);
    }
    if (which != RP_DOT_NAME) {
        if (which == RP_BARE_NAME)
            mt_write(folder, "materials\\tintmat.decl",
                     "{\r\nstageprogram\tprograms/tint\r\ntransmap\t_white\r\n}\r\n");
        else
            mt_write(folder, "materials\\tintmat.decl", RP_MAT);
    }
    if (which == RP_INCLUDE) rp_put(folder, "native/decls/renderprogs/global.inc", "x", 1);
    if (which == RP_PIPELINES) rp_put(folder, "native/generated/vulkan_pipelines.bin", "x", 1);
    if (which == RP_GLSLBIN) rp_put(folder, "native/generated/glslbinaries/tint.bin", "x", 1);
    if (which == RP_GLSL) rp_put(folder, "native/generated/glsl/tint.fspv", "x", 1);

    /* An author's folder holds no render program (test_shader_files_ignored): these are the checks a unit's
     * composition still makes of the program files an earlier build carried. */
    if (!needle) {
        CHECK(sh_mb_build_composition(folder, NULL, &RESOLVER, &b));
        if (b.errors) fprintf(stderr, "  render-program case %d refused: %s\n", g_case, sh_mb_first_cause(&b));
        CHECK(b.errors == 0);
        if (which == RP_ORPHAN_SPV) CHECK(b.warnings == 1 && strstr(b.first_warning, "no render program of this mod uses it"));
        else CHECK(b.warnings == 0);
        if (which == RP_OK) {
            const sh_mb_file *p = find_file(&b, "generated/renderprogs/permutations/mods/trpcases/tint_0000000000000001.decl");
            const sh_mb_file *m = find_file(&b, "generated/decls/material/mods/trpcases/tintmat.decl");
            CHECK(p && !strcmp(p->ptype, "renderProg") && !strcmp(p->pname, p->request) && !p->is_decl);
            CHECK(m && has_need(m, "renderProg", "mods/trpcases/tint"));
            CHECK(b.file_count == 9);
        }
    } else {
        CHECK(!sh_mb_build_composition(folder, NULL, &RESOLVER, &b));
        CHECK_CAUSE(b, needle);
    }
    sh_mb_free(&b);
}

/* A mod carries no shader files: every one an author's folder holds, right or wrong, in programs/, decls/renderprog/,
 * under native/ at DOOM's shader paths, is left out of the build without a word, and the rest
 * of the folder builds as if they were not there. */
static void test_shader_files_ignored(const char *tmp)
{
    static const char *const baggage[] = {
        "programs/tint.decl", "programs/tint_pc_vulkan.bin", "programs/tint_pc.bin", "programs/spirv/tint.fspv",
        "programs/permutations/tint_0000000000000001.decl", "programs/spirv/permutations/tint_0000000000000001.vspv",
        "programs/notes.txt", "decls/renderprog/glow.decl",
        "native/decls/renderprogs/water.inc", "native/generated/decls/renderprog/newwater.decl",
        "native/generated/renderprogs/newwater_pc_vulkan.bin",
        "native/generated/renderprogs/permutations/newwater_0000000000000001.decl",
        "native/generated/spirv/newwater.fspv",
        "native/generated/spirv/generated/renderprogs/permutations/newwater_0000000000000001.vspv",
    };
    char folder[MAX_PATH];
    sh_mb_bundle b;
    size_t i;
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\shaders-ignored", tmp);
    CreateDirectoryA(folder, NULL);
    mt_write(folder, "mod.json", "{\"name\":\"shader baggage\",\"snapmap-plus\":{\"format\":2,\"salt\":\"tshaders\"}}");
    /* not one of them is a valid program file: a build that read them would refuse the folder */
    for (i = 0; i < sizeof baggage / sizeof baggage[0]; i++) rp_put(folder, baggage[i], "not a shader", 12);
    mt_write(folder, "materials\\plain.decl", "{\r\ntransmap\t_white\r\n}\r\n");
    CHECK(sh_mb_build(folder, NULL, &RESOLVER, &b));
    if (b.errors) fprintf(stderr, "  shader baggage refused: %s\n", sh_mb_first_cause(&b));
    CHECK(b.errors == 0 && b.warnings == 0 && b.validated);
    CHECK(b.file_count == 1 && find_file(&b, "generated/decls/material/mods/tshaders/plain.decl"));
    for (i = 0; i < b.file_count; i++) CHECK(!sh_ma_shader_request(b.files[i].request));
    sh_mb_free(&b);
    /* the same files in a unit's composition are the unit's: read and checked as before */
    CHECK(!sh_mb_build_composition(folder, NULL, &RESOLVER, &b) && b.errors);
    sh_mb_free(&b);
    for (i = 0; i < sizeof baggage / sizeof baggage[0]; i++) CHECK(sh_ma_shader_file(baggage[i]));
    CHECK(sh_ma_shader_file("Programs\\Tint.DECL") && sh_ma_shader_file("generated/spirv/x.fspv") &&
          sh_ma_shader_file("decls/renderprogs/water.inc"));
    CHECK(!sh_ma_shader_file("materials/plain.decl") && !sh_ma_shader_file("native/generated/decls/material/x.decl") &&
          !sh_ma_shader_file("programs") && !sh_ma_shader_file("programs/") && !sh_ma_shader_file("decls/renderparm/x.decl") &&
          !sh_ma_shader_file("native/generated/image/spirv/x.bimage"));
    mt_write(folder, "rules\\old\\rule.json", "{}");
    CHECK(!sh_mb_build(folder, NULL, &RESOLVER, &b) && b.errors);
    CHECK(sh_mb_first_cause(&b) && strstr(sh_mb_first_cause(&b), "Apply to map"));
    sh_mb_free(&b);
    CHECK(sh_ma_shader_request("generated/renderprogs/newwater_pc_vulkan.bin") && sh_ma_shader_request("decls/renderprogs/a.inc") &&
          sh_ma_shader_request("GENERATED/DECLS/RENDERPROG/x.decl") && !sh_ma_shader_request("generated/decls/renderparm/x.decl") &&
          !sh_ma_shader_request("generated/renderprogs/") && !sh_ma_shader_request(NULL));
}

static void test_renderprogs(const char *tmp)
{
    test_text_same();
    test_md5fold();
    test_spirv_names();
    {
        unsigned char buf[2048];
        size_t off[3], n[3], len = rp_bin(buf, RP_DECL, 0, 0xB68800ADu);
        CHECK(sh_mb_rp_stages(buf, len, off, n) == 1 && n[0] == strlen(RP_VS) && n[1] == strlen(RP_FS) && n[2] == 0 &&
              !memcmp(buf + off[1], RP_FS, n[1]));
        CHECK(sh_mb_rp_stages(buf, len - 1, off, n) == 0);
        CHECK(sh_mb_rp_stages(buf, 20, off, n) == 0);
    }
    test_shader_files_ignored(tmp);
    rp_case(tmp, RP_OK, NULL);
    rp_case(tmp, RP_GL_BIN_OK, NULL);
    rp_case(tmp, RP_ORPHAN_SPV, NULL);
    rp_case(tmp, RP_BAD_SUM, "has checksum");                 /* check 1 */
    rp_case(tmp, RP_BAD_MAGIC, "magic 0xB68800AD missing");
    rp_case(tmp, RP_GL_BIN_SUM, "tint_pc.bin has checksum");
    rp_case(tmp, RP_BAD_HASH, "is not MD5fold of its stage text");   /* check 2 */
    rp_case(tmp, RP_BAD_VERSION, "version is not 4");
    rp_case(tmp, RP_BAD_LENGTH, "header length");
    rp_case(tmp, RP_NO_FSPV, "tint.fspv (its fragment stage)");     /* check 3 */
    rp_case(tmp, RP_NO_PERM_SPV, "permutations/mods/trpcases/tint_0000000000000001.fspv (its fragment stage)");
    rp_case(tmp, RP_NO_PERM, "ships no permutation decl");
    rp_case(tmp, RP_NO_BIN, "tint_pc_vulkan.bin: Vulkan needs the cooked program");
    rp_case(tmp, RP_ORPHAN_PERM, "permutation of mods/trpcases/other, which this mod does not include");
    rp_case(tmp, RP_BARE_NAME, "must be quoted");                   /* check 6 */
    rp_case(tmp, RP_DOT_NAME, "'.' in its last component");
    rp_case(tmp, RP_INCLUDE, "shared render-program include");      /* check 7 */
    rp_case(tmp, RP_PIPELINES, "pipeline warm-up list");
    rp_case(tmp, RP_GLSLBIN, "driver's binary cache");
    rp_case(tmp, RP_GLSL, "debug dump of generated GLSL");
}

/* A fake installed game for the classification cells: two entries with bytes. */
typedef struct fake_entry { const char *source; const char *text; } fake_entry;
static const fake_entry FAKE[] = {
    { "generated/image/stock/rock.bimage", "ROCK-BYTES-0123456789" },
    { "generated/decls/entitydef/stock/crate.decl", "{\r\n\tinherit = \"ai/demon/imp_coop\";\r\n}" },
    { "generated/decls/entitydef/monster/imp.decl", "{\r\n\tinherit = \"ai/demon/imp\";\r\n}" },
    { "generated/decls/entitydef/player/coop.decl",
      "{\r\n\tinherit = \"player/mp\";\r\n\teditorVars {\r\n\t\tplaceable = false;\r\n\t}\r\n\tedit = {\r\n"
      "\t\tmasterWeaponList = {\r\n\t\t\tnum = 1;\r\n\t\t\titem[0] = \"weapon/a\";\r\n\t\t}\r\n\t}\r\n}" },
    { "generated/decls/aifsmmanager/states/spidermastermind.decl",
      "{\r\n\tedit = {\r\n\t\tsubGraphs = {\r\n\t\t\tsubGraph = {\r\n\t\t\t\tobject = {\r\n\t\t\t\t\tname = \"spiderMastermind\";\r\n"
      "\t\t\t\t\tisRoot = false;\r\n\t\t\t\t}\r\n\t\t\t}\r\n\t\t\tsubGraph = {\r\n\t\t\t\tobject = {\r\n"
      "\t\t\t\t\tname = \"smm_wounded\";\r\n\t\t\t\t}\r\n\t\t\t}\r\n\t\t}\r\n\t}\r\n}" },
    { NULL, NULL }
};
static const fake_entry *fake_find(const char *source)
{
    int i;
    for (i = 0; FAKE[i].source; i++) if (!strcmp(FAKE[i].source, source)) return &FAKE[i];
    return NULL;
}
static int fake_same(const fake_entry *e, unsigned long long size, const char *sha)
{
    char h[65];
    sh_mb_sha256_hex(e->text, strlen(e->text), h);
    return strlen(e->text) == size && !strcmp(h, sha);
}
static int fake_match(void *ctx, const char *request, unsigned long long size, const char *sha, const unsigned char *head,
                      size_t head_len, char **source)
{
    const fake_entry *own = fake_find(request);
    int i;
    (void)head;
    (void)head_len;
    (void)ctx;
    if (own && fake_same(own, size, sha)) { ho_set(source, own->source); return SH_MB_STOCK_OK; }
    for (i = 0; FAKE[i].source; i++)
        if (fake_same(&FAKE[i], size, sha)) { ho_set(source, FAKE[i].source); return SH_MB_STOCK_OK; }
    return SH_MB_STOCK_ABSENT;
}
static int fake_identify(void *ctx, const char *source, char sha[65], unsigned long long *size)
{
    const fake_entry *e = fake_find(source);
    (void)ctx;
    if (!e) return SH_MB_STOCK_ABSENT;
    sh_mb_sha256_hex(e->text, strlen(e->text), sha);
    *size = strlen(e->text);
    return SH_MB_STOCK_OK;
}
static int fake_verify(void *ctx, const char *source, const char *sha, unsigned long long *size)
{
    const fake_entry *e = fake_find(source);
    char h[65];
    (void)ctx;
    if (!e) return SH_MB_STOCK_ABSENT;
    sh_mb_sha256_hex(e->text, strlen(e->text), h);
    if (strcmp(h, sha)) return SH_MB_STOCK_MISMATCH;
    if (size) *size = strlen(e->text);
    return SH_MB_STOCK_OK;
}
static int fake_read(void *ctx, const char *source, const char *sha, unsigned char **bytes, size_t *len)
{
    const fake_entry *e = fake_find(source);
    unsigned long long size = 0;
    int r = fake_verify(ctx, source, sha, &size);
    if (r != SH_MB_STOCK_OK) return r;
    *bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, (size_t)size + 1);
    if (!*bytes) return SH_MB_STOCK_UNAVAILABLE;
    memcpy(*bytes, e->text, (size_t)size);
    *len = (size_t)size;
    return SH_MB_STOCK_OK;
}
#define STOCK_BANK "sound/soundbanks/pc/doom_ui.bnk"
static int fake_stock_exists(void *ctx, const char *request)
{
    if (!strcmp(request, STOCK_BANK)) return 1;
    if (!strncmp(request, "generated/decls/aifsmmanager/states/", 36) && !fake_find(request)) return 0;
    return fake_find(request) ? 1 : stock_exists(ctx, request);
}
static const sh_mb_resolver FAKE_RESOLVER = { fake_stock_exists, NULL };

static int fake_container_snap(void *ctx, const char *source, const char *sha, char *out, size_t cap)
{
    (void)ctx; (void)sha;
    if (!fake_find(source)) return SH_MB_STOCK_ABSENT;
    strcpy_s(out, cap, "snap_gameresources");
    return SH_MB_STOCK_OK;
}

static int has_warning(const sh_mb_bundle *b, const char *needle)
{
    size_t i;
    for (i = 0; i < b->warning_list_count; i++) if (strstr(b->warning_list[i], needle)) return 1;
    return 0;
}

/* A native/ copy of DOOM's own bytes warns, and so does a text that writes the mod's engine name; the namespace a
 * binary spells is the block's "spelled", read back from mod.json. */
static void test_native_and_spelled(const char *tmp)
{
    static const sh_mb_stock_ops ops = { NULL, fake_match, fake_identify, fake_verify, fake_read, fake_container_snap };
    sh_mb_bundle b, back;
    char folder[MAX_PATH], cause[512];
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\native_same", tmp);
    mt_write(folder, "mod.json", "{\"name\": \"Native\"}");
    mt_write(folder, "native\\generated\\image\\stock\\rock.bimage", FAKE[0].text);
    mt_write(folder, "meshes\\crate.bmodel", "bin\x01mods/oldsalt1/crate_skin\x02");
    mt_write(folder, "entities\\crate.decl", "{\r\n\tinherit = \"mods/" SALT "/base\";\r\n}");
    mt_write(folder, "entities\\base.decl", "{\r\n}");
    sh_mb_set_stock_ops(&ops);
    CHECK(sh_mb_build(folder, SALT, &FAKE_RESOLVER, &b));
    if (b.errors) fprintf(stderr, "  native_same refused: %s\n", sh_mb_first_cause(&b));
    CHECK(has_warning(&b, "native/generated/image/stock/rock.bimage is the same as DOOM's own file, so the mod does not "
                          "need it."));
    CHECK(has_warning(&b, "entities/crate.decl line 2 writes mods/" SALT "/base, the engine's spelling"));
    CHECK(!strcmp(b.spelled, "oldsalt1"));
    CHECK(HO(cause, sh_mb_write(&b, folder, HO_P(0))));
    memset(&back, 0, sizeof back);
    CHECK(sh_mb_load_folder(folder, &back) && !strcmp(back.spelled, "oldsalt1"));
    sh_mb_free(&back);
    sh_mb_free(&b);
    /* a folder that is none of the mod's: each file is named, in the form for a DOOM path or not */
    mt_write(folder, "generated\\image\\stock\\rock.bimage", FAKE[0].text);
    mt_write(folder, "entites\\imp.decl", "{\r\n}");
    CHECK(!sh_mb_build(folder, SALT, &FAKE_RESOLVER, &b));
    CHECK(b.errors == 2);
    CHECK(strstr(sh_mb_first_cause(&b), "This mod was not built: entites/imp.decl is in none of the mod's folders") ||
          strstr(sh_mb_first_cause(&b), "This mod was not built: generated/image/stock/rock.bimage is DOOM's own file, "
                                        "outside native/. If you changed it, move it to "
                                        "native/generated/image/stock/rock.bimage"));
    sh_mb_free(&b);
    sh_mb_set_stock_ops(NULL);
}

static void test_editor_effect_and_material(const char *tmp)
{
    char folder[MAX_PATH];
    sh_mb_bundle b;
    snprintf(folder, sizeof folder, "%s\\night", tmp);
    mt_write(folder, "mod.json", "{\"name\":\"Night\"}");
    mt_write(folder, "entities\\fog.decl", "{ class = \"idEntityFx\"; edit = {} }");
    mt_write(folder, "effects\\mist.decl", "{ edit = {} }");
    mt_write(folder, "editor\\view.json", "{\"tiles\":{\"fog\":{\"entity\":\"entities/fog\",\"fx\":\"effects/mist\"}}}");
    CHECK(sh_mb_build(folder, SALT, &FAKE_RESOLVER, &b));
    const sh_mb_file *tile = find_file(&b, "generated/decls/snapeditorentitydef/mods/" SALT "/fog.decl");
    CHECK(tile && has_need(tile, "fx", "mods/" SALT "/mist"));
    sh_mb_free(&b);
    mt_write(folder, "editor\\view.json", "{\"blocking_materials\":{\"bad\":{\"material\":\"materials/night\","
             "\"icon\":\"materials/icon\",\"title\":\"night\",\"description\":\"info\",\"category\":\"skies\"}}}");
    CHECK(!sh_mb_build(folder, SALT, &FAKE_RESOLVER, &b) && strstr(sh_mb_first_cause(&b), "blocking_materials.bad"));
    sh_mb_free(&b);
}

static void test_pickup_references(const char *tmp)
{
    static const sh_mb_stock_ops ops = { NULL, fake_match, fake_identify, fake_verify, fake_read, fake_container_snap };
    char folder[MAX_PATH];
    snprintf(folder, sizeof folder, "%s\\pickup", tmp);
    mt_write(folder, "mod.json", "{\"name\":\"Pickup\"}");
    mt_write(folder, "decls\\weapon\\inventory\\own.decl", "{ edit = {} }");
    mt_write(folder, "decls\\propitem\\pickup\\item.decl", "{ edit = { inventoryDecl = \"decls/weapon/inventory/own\"; } }");
    mt_write(folder, "entities\\prop.decl", "{ class = \"idProp2\"; }");
    mt_write(folder, "entities\\placed.decl", "{ inherit = \"entities/prop\"; edit = { useableComponentDecl = \"pickup/item\";"
             " renderModelInfo = { model = \"monster/imp.md6\"; } } }");
    mt_write(folder, "editor\\tiles.json", "{\"tiles\":{\"weapons/test\":{\"entity\":\"entities/placed\","
             "\"template\":\"editor/templates/placed.decl\"}}}");
    mt_write(folder, "decls\\snapeditorentitydef\\pickup_base.decl", "{ edit = { propertySheets = { num = 1; item[0] = {"
             " properties = { num = 3; item[0] = { path = \"filter\"; } item[1] = { path = \"lootData.lootStyle\"; }"
             " item[2] = { path = \"useableComponentDecl\"; } } } } } }");
    mt_write(folder, "editor\\templates\\placed.decl", "{ inherit = \"decls/snapeditorentitydef/pickup_base\";"
             " edit = { renderInfo = { alternateRenderModelPath = \"renderModelToUse\"; }"
             " propertySheets = { item[0] = { properties = { "
             "num = 4; item[3] = { inspector = \"missing_picker\"; } } } } } }");
    sh_mb_set_stock_ops(&ops);
    sh_mb_bundle b;
    int built = sh_mb_build(folder, SALT, &FAKE_RESOLVER, &b);
    if (!built) fprintf(stderr, "pickup fixture: %s\n", sh_mb_first_cause(&b));
    CHECK(built);
    CHECK(has_warning(&b, "missing_picker"));
    CHECK(has_warning(&b, "placed prop's renderModelInfo.model"));
    CHECK(has_warning(&b, "omits the spawner property filter"));
    CHECK(has_warning(&b, "stores the spawner property lootData.lootStyle at lootStyle"));
    CHECK(!has_warning(&b, "omits the spawner property useableComponentDecl"));
    const sh_mb_file *entity = find_file(&b, "generated/decls/entitydef/mods/" SALT "/placed.decl");
    const sh_mb_file *prop = find_file(&b, "generated/decls/propitem/mods/" SALT "/pickup/item.decl");
    CHECK(entity && has_need(entity, "propItem", "mods/" SALT "/pickup/item"));
    CHECK(prop && has_need(prop, "weapon", "mods/" SALT "/inventory/own"));
    sh_mb_free(&b);
    mt_write(folder, "editor\\templates\\placed.decl", "{ inherit = \"decls/snapeditorentitydef/pickup_base\"; edit = {} }");
    CHECK(sh_mb_build(folder, SALT, &FAKE_RESOLVER, &b));
    CHECK(has_warning(&b, "omits the spawner property filter"));
    CHECK(has_warning(&b, "stores the spawner property lootData.lootStyle at lootStyle"));
    sh_mb_free(&b);
    sh_mb_set_stock_ops(NULL);
}

static void cache_path(const char *folder, char *out, size_t cap)
{
    _snprintf_s(out, cap, _TRUNCATE, "%s\\.build\\files.cache", folder);
}

static int same_report(const sh_mb_bundle *a, const sh_mb_bundle *b)
{
    size_t i;
    if (strcmp(a->hash, b->hash) || strcmp(a->canonical, b->canonical) || strcmp(a->spelled, b->spelled)) return 0;
    if (a->note_count != b->note_count || a->warning_list_count != b->warning_list_count) return 0;
    for (i = 0; i < a->note_count; i++) if (strcmp(a->notes[i], b->notes[i])) return 0;
    for (i = 0; i < a->warning_list_count; i++) if (strcmp(a->warning_list[i], b->warning_list[i])) return 0;
    return 1;
}

/* The file cache: a build of an unchanged folder reads no file an earlier build read (one another program holds shut
 * still builds) and is the same build; a file that changed is read again, and it alone; a cache that is damaged, or
 * made under other rules, is not used. A file of pixels is hashed and never scanned for names. */
static void test_file_cache(const char *fixture, const char *tmp)
{
    sh_mb_bundle first, b;
    char folder[MAX_PATH], other[MAX_PATH], cache[MAX_PATH], mesh[MAX_PATH], cause[512], hash3[65];
    unsigned hits = 9, misses = 0, hits2, misses2;
    HANDLE held;
    printf("-- the file cache: an unchanged folder is not read again, a changed file is, a damaged cache is not used\n");
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\cached", tmp);
    _snprintf_s(mesh, sizeof mesh, _TRUNCATE, "%s\\meshes\\crate.bmodel", folder);
    cache_path(folder, cache, sizeof cache);
    CHECK(mt_copy_tree(fixture, folder));
    /* pixels spell no name: the mesh's namespace is the one the build reports */
    mt_write(folder, "images\\pix.bimage", "pix\x01mods/zzzzzzzz/painted\x02");
    mt_write(folder, "meshes\\crate.bmodel", "bin\x01mods/oldsalt1/crate_skin\x02");
    CHECK(sh_mb_build(folder, NULL, &RESOLVER, &first));
    if (first.errors) fprintf(stderr, "  cached refused: %s\n", sh_mb_first_cause(&first));
    sh_mb_cache_stats(&first, &hits, &misses);
    CHECK(hits == 0 && misses == first.file_count && !strcmp(first.spelled, "oldsalt1"));
    CHECK(!mt_exists(cache));
    CHECK(HO(cause, sh_mb_write(&first, folder, HO_P(0))));
    CHECK(mt_exists(cache));
    /* saved somewhere else, the build takes no cache with it */
    _snprintf_s(other, sizeof other, _TRUNCATE, "%s\\cached_copy", tmp);
    CHECK(mt_copy_tree(folder, other));
    cache_path(other, cache, sizeof cache);
    DeleteFileA(cache);
    CHECK(HO(cause, sh_mb_write(&first, other, HO_P(0))) && !mt_exists(cache));
    cache_path(folder, cache, sizeof cache);

    /* unchanged: the same build, with the mesh held shut by another program */
    held = CreateFileA(mesh, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(held != INVALID_HANDLE_VALUE);
    CHECK(sh_mb_build(folder, NULL, &RESOLVER, &b));
    if (b.errors) fprintf(stderr, "  cached rebuild refused: %s\n", sh_mb_first_cause(&b));
    sh_mb_cache_stats(&b, &hits2, &misses2);
    CHECK(hits2 > 0 && hits2 + misses2 == b.file_count && same_report(&first, &b));
    CHECK(HO(cause, sh_mb_write(&b, folder, HO_P(0))));
    sh_mb_free(&b);
    /* held, a build with no cache cannot read it */
    CHECK(DeleteFileA(cache));
    CHECK(!sh_mb_build(folder, NULL, &RESOLVER, &b));
    CHECK_CAUSE(b, "cannot read meshes/crate.bmodel");
    sh_mb_free(&b);
    CloseHandle(held);
    CHECK(sh_mb_build(folder, NULL, &RESOLVER, &b) && same_report(&first, &b));
    sh_mb_cache_stats(&b, &hits, &misses);
    CHECK(hits == 0);
    CHECK(HO(cause, sh_mb_write(&b, folder, HO_P(0))) && mt_exists(cache));
    sh_mb_free(&b);

    /* one file changed, its size kept: it is read again, and only it */
    mt_write(folder, "meshes\\crate.bmodel", "bin\x01mods/newsalt2/crate_skin\x02");
    CHECK(sh_mb_build(folder, NULL, &RESOLVER, &b));
    sh_mb_cache_stats(&b, &hits, &misses);
    CHECK(hits == hits2 - 1 && misses == misses2 + 1 && !strcmp(b.spelled, "newsalt2") && strcmp(b.hash, first.hash));
    strcpy_s(hash3, sizeof hash3, b.hash);
    CHECK(HO(cause, sh_mb_write(&b, folder, HO_P(0))));
    sh_mb_free(&b);
    CHECK(sh_mb_build(folder, NULL, &RESOLVER, &b) && !strcmp(b.hash, hash3) && !strcmp(b.spelled, "newsalt2"));
    sh_mb_cache_stats(&b, &hits, &misses);
    CHECK(hits == hits2 && misses == misses2);
    sh_mb_free(&b);

    {
        /* what a build takes from the folder's last manifest (when it was first built, the last build's hash) comes
         * from the cache while that manifest is the one the cache was saved beside, and from the manifest itself
         * once another hand has written it */
        size_t n = 0;
        char *man = sh_mb_read_manifest_file(folder, &n), mpath[MAX_PATH];
        FILE *fp = NULL;
        long long built3;
        CHECK(sh_mb_build(folder, NULL, &RESOLVER, &b) && !strcmp(b.prev_hash, hash3) && b.built > 0);
        built3 = b.built;
        sh_mb_free(&b);
        _snprintf_s(mpath, sizeof mpath, _TRUNCATE, "%s\\" SH_MB_BUILD_MANIFEST, folder);
        Sleep(30);
        CHECK(man && !fopen_s(&fp, mpath, "wb") && fp);
        if (fp) { fwrite(man, 1, n, fp); fclose(fp); }
        free(man);
        CHECK(sh_mb_build(folder, NULL, &RESOLVER, &b) && !strcmp(b.prev_hash, hash3) && b.built == built3);
        sh_mb_free(&b);
    }

    /* a failed build keeps what the files that read gave */
    mt_write(folder, "entities\\broken.decl", "{\r\n\tinherit = \"x;\r\n");
    CHECK(!sh_mb_build(folder, NULL, &RESOLVER, &b));
    CHECK(HO(cause, sh_mb_write_failed(&b, folder, HO_P(0))));
    sh_mb_free(&b);
    mt_delete(folder, "entities\\broken.decl");
    CHECK(sh_mb_build(folder, NULL, &RESOLVER, &b) && !strcmp(b.hash, hash3));
    sh_mb_cache_stats(&b, &hits, &misses);
    CHECK(hits == hits2 && misses == misses2);
    CHECK(HO(cause, sh_mb_write(&b, folder, HO_P(0))));
    sh_mb_free(&b);

    {
        /* Losing a whole dependency record leaves a syntactically valid
         * prefix. The row digest must catch that, too. */
        size_t len = 0;
        char *text = (char *)sh_mb_read_file(cache, 1u << 24, &len);
        char *edge = text ? strstr(text, "\nN\t") : NULL;
        FILE *fp = NULL;
        CHECK(edge && !fopen_s(&fp, cache, "wb") && fp);
        if (fp) { fwrite(text, 1, (size_t)(edge - text) + 1, fp); fclose(fp); }
        free(text);
        CHECK(sh_mb_build(folder, NULL, &RESOLVER, &b) && !strcmp(b.hash, hash3));
        sh_mb_cache_stats(&b, &hits, &misses);
        CHECK(hits == 0 && misses == b.file_count);
        CHECK(HO(cause, sh_mb_write(&b, folder, HO_P(0))));
        sh_mb_free(&b);
    }
    {
        /* a cache made under other rules is not read */
        size_t n = 0;
        char *text = (char *)sh_mb_read_file(cache, 1u << 24, &n), *bumped;
        static const char head[] = "snapmap-plus files 1\t";
        CHECK(text && !strncmp(text, head, sizeof head - 1));
        bumped = text ? (char *)malloc(n + 2) : NULL;
        if (bumped) {
            FILE *fp = NULL;
            memcpy(bumped, head, sizeof head - 1);
            bumped[sizeof head - 1] = '9';
            memcpy(bumped + sizeof head, text + sizeof head - 1, n - (sizeof head - 1));
            CHECK(!fopen_s(&fp, cache, "wb") && fp);
            if (fp) { fwrite(bumped, 1, n + 1, fp); fclose(fp); }
        }
        free(bumped);
        free(text);
        CHECK(sh_mb_build(folder, NULL, &RESOLVER, &b) && !strcmp(b.hash, hash3));
        sh_mb_cache_stats(&b, &hits, &misses);
        CHECK(hits == 0);
        sh_mb_free(&b);
    }
    {
        /* nor one that is damaged: a record cut short, a hash that is no hash */
        FILE *fp = NULL;
        char line[256];
        _snprintf_s(line, sizeof line, _TRUNCATE, "snapmap-plus files 1\t%d\t%s\t%064d\nF\tmeshes/crate.bmodel\t29\t1\tnothex\tb\t-\t\n",
                    SH_MB_RULES, SALT, 0);
        CHECK(!fopen_s(&fp, cache, "wb") && fp);
        if (fp) { fputs(line, fp); fclose(fp); }
        CHECK(sh_mb_build(folder, NULL, &RESOLVER, &b) && !strcmp(b.hash, hash3));
        sh_mb_cache_stats(&b, &hits, &misses);
        CHECK(hits == 0 && misses == b.file_count);
        CHECK(HO(cause, sh_mb_write(&b, folder, HO_P(0))));
        sh_mb_free(&b);
        CHECK(sh_mb_build(folder, NULL, &RESOLVER, &b) && !strcmp(b.hash, hash3));
        sh_mb_cache_stats(&b, &hits, &misses);
        CHECK(hits == hits2);
        sh_mb_free(&b);
    }
    sh_mb_free(&first);
}

static int count_class(const sh_mb_bundle *b, int cls)
{
    size_t i;
    int n = 0;
    for (i = 0; i < b->file_count; i++) n += b->files[i].cls == cls;
    return n;
}

/* Every cell of the classification (add, borrow, surface, edited copy, editor type) with the derived shadows and facts
 * written and read back, plus the player entity and the FSM states as edits. */
static void test_classes(const char *fixture, const char *tmp)
{
    static const sh_mb_stock_ops ops = { NULL, fake_match, fake_identify, fake_verify, fake_read };
    sh_mb_bundle b, back;
    const sh_mb_file *f;
    char folder[MAX_PATH], cause[512], path[MAX_PATH];
    unsigned char *text;
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\classes", tmp);
    CHECK(mt_copy_tree(fixture, folder));
    mt_write(folder, "images\\rock_copy.bimage", FAKE[0].text);   /* borrow */
    mt_write(folder, "native\\generated\\image\\stock\\rock.bimage", FAKE[0].text);                     /* surface */
    mt_write(folder, "native\\generated\\decls\\entitydef\\monster\\imp.decl",                           /* replacement */
             "{\r\n\tinherit = \"snapmaps/placeablesnapaiencounter/imp\";\r\n}");
    mt_write(folder, "native\\generated\\decls\\snapeditorentitydef\\demons\\demon_base.decl",            /* editor, game name */
             "{\r\n\tedit = {\r\n\t\tsortPriority = 1;\r\n\t}\r\n}");
    sh_mb_set_stock_ops(&ops);
    CHECK(sh_mb_build(folder, SALT, &FAKE_RESOLVER, &b));
    if (b.errors) fprintf(stderr, "  classes refused: %s\n", sh_mb_first_cause(&b));
    f = find_file(&b, "generated/image/mods/alexrimp/rock_copy.bimage");
    CHECK(f && f->cls == SH_MB_CLASS_BORROW && f->stock && !strcmp(f->stock_source, FAKE[0].source) && !f->shadowed);
    f = find_file(&b, "generated/image/stock/rock.bimage");
    CHECK(f && f->cls == SH_MB_CLASS_SURFACE && f->stock && !f->shadowed);
    f = find_file(&b, "generated/decls/entitydef/monster/imp.decl");
    CHECK(f && f->cls == SH_MB_CLASS_REPLACE && !f->stock && f->shadowed && f->edit);
    f = find_file(&b, "generated/decls/snapeditorentitydef/demons/demon_base.decl");
    CHECK(f && f->cls == SH_MB_CLASS_EDITOR && f->shadowed && !f->edit);
    /* An editor type under the key is a Toybox row the mod adds: it travels. */
    f = find_file(&b, "generated/decls/snapeditorentitydef/mods/alexrimp/imp_copy.decl");
    CHECK(f && f->cls == SH_MB_CLASS_ADD && !f->shadowed);
    f = find_file(&b, "generated/decls/snapeditorentitydef/mods/alexrimp/imp_copy_b.decl");
    CHECK(f && f->cls == SH_MB_CLASS_ADD && !f->shadowed);
    f = find_file(&b, "generated/decls/entitydef/mods/alexrimp/imp_copy.decl");
    CHECK(f && f->cls == SH_MB_CLASS_ADD);
    CHECK(b.classes.adds == 13 && b.classes.borrows == 1 && b.classes.surfaces == 1 && b.classes.replaces == 0 &&
          b.classes.edits == 1 && b.classes.editor == 1);
    CHECK(count_class(&b, SH_MB_CLASS_EDITOR) == 1 && count_class(&b, SH_MB_CLASS_NONE) == 0);
    {
        char line[160];
        sh_mb_classes_text(&b.classes, line, sizeof line);
        CHECK(!strcmp(line, "13 adds, 1 borrows, 1 edits, 0 replaces, 1 editor, 1 surfaces"));
    }
    CHECK(has_note(&b, "surfaces 1 game file") && !has_note(&b, "surfaces generated/"));
    /* The shadows are exactly the files at game names outside the namespace. */
    CHECK(b.shadow_count == 2 && !strcmp(b.shadows[0], "generated/decls/entitydef/monster/imp.decl") &&
          !strcmp(b.shadows[1], "generated/decls/snapeditorentitydef/demons/demon_base.decl"));
    CHECK(has_note(&b, "edits generated/decls/entitydef/monster/imp.decl: 1 operation (1 set,") &&
          !has_note(&b, "edits generated/decls/snapeditorentitydef") && b.edit_files == 1);
    /* The builder block carries the derived facts; loading reads the salt and
     * recomputes the classes from the same files. */
    CHECK(HO(cause, sh_mb_write(&b, folder, HO_P(0))));
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\" SH_MB_BUILD_MANIFEST, folder);
    text = sh_mb_read_file(path, 1 << 20, NULL);
    CHECK(text && strstr((const char *)text, "\"salt\": \"alexrimp\"") &&
          !strstr((const char *)text, "\"origin\"") && !strstr((const char *)text, "\"key\"") &&
          strstr((const char *)text, "\"classes\": {") && strstr((const char *)text, "\"edits\": 1") && strstr((const char *)text, "\"replaces\": 0") &&
          strstr((const char *)text, "\"editor\": [") && strstr((const char *)text, "\"registries\": {") &&
          strstr((const char *)text, "\"edits\": [") &&
          strstr((const char *)text, "\"surfaces\": 1") && !strstr((const char *)text, "noops") &&
          !strstr((const char *)text, "\"generated/decls/snapeditorentitydef/mods/"));
    free(text);
    CHECK(sh_mb_load_folder(folder, &back));
    if (back.errors) fprintf(stderr, "  classes reload: %s\n", sh_mb_first_cause(&back));
    CHECK(!strcmp(back.hash, b.hash) && !strcmp(back.id, SALT) && back.classes.adds == 13 && back.classes.borrows == 1 &&
          back.classes.surfaces == 1 && back.classes.replaces == 0 && back.classes.edits == 1 && back.classes.editor == 1 &&
          back.edit_files == 1);
    sh_mb_free(&back);
    /* The player entity, a game file several mods edit: an edited copy's
     * field sets, removed blocks and added blocks are its edits; nothing is
     * declared and nothing at its name is served. */
    {
        char reg[MAX_PATH];
        _snprintf_s(reg, sizeof reg, _TRUNCATE, "%s\\classes-coop", tmp);
        CHECK(mt_copy_tree(fixture, reg));
        mt_write(reg, "native\\generated\\decls\\entitydef\\player\\coop.decl",
                 "{\r\n\tinherit = \"player/mp\";\r\n\tedit = {\r\n\t\thandsModelMPUseDoomHands = \"player/fp_hands.md6\";\r\n"
                 "\t\tdamageGroups = {\r\n\t\t\titem[0] = {\r\n\t\t\t\tdamageScale = 1.5;\r\n\t\t\t}\r\n\t\t}\r\n\t}\r\n}");
        CHECK(sh_mb_build(reg, SALT, &FAKE_RESOLVER, &back) && back.classes.replaces == 0 && back.classes.edits == 1 &&
              back.edit_files == 1);
        if (back.errors) fprintf(stderr, "  coop refused: %s\n", sh_mb_first_cause(&back));
        CHECK(back.edits && strstr(back.edits, "\"op\":\"remove\",\"path\":[\"editorVars\"]") &&
              strstr(back.edits, "\"op\":\"remove\",\"path\":[\"edit\",\"masterWeaponList\"]") &&
              strstr(back.edits, "\"op\":\"set\",\"path\":[\"edit\",\"handsModelMPUseDoomHands\"]") &&
              strstr(back.edits, "\"op\":\"set\",\"path\":[\"edit\",\"damageGroups\"]"));
        CHECK(has_note(&back, "edits generated/decls/entitydef/player/coop.decl: 4 operations (2 set, 2 removed,"));
        sh_mb_free(&back);
        {
            /* An md6 collision model is placed by a name the game ships under generated/model/. */
            char *keys[2] = {0};   /* malloc'd results; the test keeps them */
            CHECK(sh_mb_model_keys("md6/monsters/x/collision/death.lwo", keys, 2) == 2 &&
                  !strcmp(keys[0], "cooked/model/md6/monsters/x/collision/death.bmodel") &&
                  !strcmp(keys[1], "generated/model/md6/monsters/x/collision/death.bmodel"));
            CHECK(sh_mb_model_keys("models/a/b.bmodel", keys, 2) == 1 && !strcmp(keys[0], "models/a/b.bmodel"));
            CHECK(sh_mb_model_keys("textures/a.tga", keys, 2) == 0);
        }
    }
    /* A rebuild keeps the hash; pointers come from the files' bytes only. */
    {
        char h1[65];
        strcpy_s(h1, sizeof h1, b.hash);
        sh_mb_free(&b);
        CHECK(sh_mb_build(folder, SALT, &FAKE_RESOLVER, &b) && !strcmp(b.hash, h1) && !strcmp(b.prev_hash, h1));
    }
    sh_mb_free(&b);
    sh_mb_set_stock_ops(NULL);
    /* A stock sound bank is never a replacement (Wwise loads every stock
     * bank before mods are read). */
    {
        unsigned char bank[24];
        uint32_t v;
        _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\classes_bank", tmp);
        CHECK(mt_copy_tree(fixture, folder));
        memset(bank, 0, sizeof bank);
        memcpy(bank, "BKHD", 4);
        v = 16; memcpy(bank + 4, &v, 4);
        v = 0x71; memcpy(bank + 8, &v, 4);
        v = sh_mb_fnv1_lower("doom_ui", 7); memcpy(bank + 12, &v, 4);
        rp_put(folder, "native\\sound\\soundbanks\\pc\\doom_ui.bnk", bank, sizeof bank);
        CHECK(!sh_mb_build(folder, SALT, &FAKE_RESOLVER, &b));
        CHECK_CAUSE(b, "so a mod cannot replace one");
        sh_mb_free(&b);
    }
    /* AI FSM states: the spider's new root graph takes the stock graph's
     * name and the stock graph is renamed; keyed by each subGraph's
     * object.name, that is one keyed replace and one keyed add. */
    {
        char fsm[MAX_PATH];
        sh_mb_set_stock_ops(&ops);
        _snprintf_s(fsm, sizeof fsm, _TRUNCATE, "%s\\classes_fsm", tmp);
        CHECK(mt_copy_tree(fixture, fsm));
        mt_write(fsm, "native\\generated\\decls\\aifsmmanager\\states\\spidermastermind.decl",
                 "{\r\n\tedit = {\r\n\t\tsubGraphs = {\r\n\t\t\tsubGraph = {\r\n\t\t\t\tobject = {\r\n\t\t\t\t\tname = \"spiderMastermind\";\r\n"
                 "\t\t\t\t\tisRoot = false;\r\n\t\t\t\t\tfsmType = \"idAIFSM\";\r\n\t\t\t\t}\r\n\t\t\t}\r\n\t\t\tsubGraph = {\r\n"
                 "\t\t\t\tobject = {\r\n\t\t\t\t\tname = \"spiderMastermind_attacks\";\r\n\t\t\t\t\tisRoot = false;\r\n\t\t\t\t}\r\n"
                 "\t\t\t}\r\n\t\t\tsubGraph = {\r\n\t\t\t\tobject = {\r\n\t\t\t\t\tname = \"smm_wounded\";\r\n\t\t\t\t}\r\n"
                 "\t\t\t}\r\n\t\t}\r\n\t}\r\n}");
        CHECK(sh_mb_build(fsm, SALT, &FAKE_RESOLVER, &b) && b.edit_files == 1);
        if (b.errors) fprintf(stderr, "  fsm refused: %s\n", sh_mb_first_cause(&b));
        CHECK(b.edits && strstr(b.edits, "\"op\":\"keyed\",\"path\":[\"edit\",\"subGraphs\"],\"word\":\"subGraph\",\"name\":\"spiderMastermind\"") &&
              strstr(b.edits, "\"name\":\"spiderMastermind_attacks\"") && !strstr(b.edits, "smm_wounded") &&
              !strstr(b.edits, "\"op\":\"unkey\""));
        sh_mb_free(&b);
        sh_mb_set_stock_ops(NULL);
    }
}

static void test_rekey(void)
{
    char out[512], *t = NULL;
    size_t n = 0, c;

    /* Decl text: inherit, model, material, image and sound references, the
     * cooked spelling, any case; nothing inside a longer name. */
    {
        static const char decl[] =
            "entityDef mods/cyber-probe/probe {\n"
            "\tinherit = \"mods/cyber-probe/base\";\n"
            "\tmodel = \"mods/cyber_probe/models/probe.lwo\";\n"
            "\tmaterial = \"MODS/Cyber-Probe/skin\";\n"
            "\ttransmap generated/image/mods/cyber_probe/fx/glow\n"
            "\tsnd_idle = \"mods/cyber-probe/sounds/hum\";\n"
            "\tother = \"mods/cyber-probe2/x\"; again = \"xmods/cyber-probe/y\"; stock = \"mods/cyber-probes/z\";\n"
            "\tbare = \"mods/cyber-probe\";\n"
            "}\n";
        c = sh_mb_rekey_text(decl, sizeof decl - 1, "cyber-probe", "cyber_probe_k3j9", &t, &n);
        CHECK(c == 7 && t && n == strlen(t));
        CHECK(t && strstr(t, "entityDef mods/cyber_probe_k3j9/probe {") && strstr(t, "\"mods/cyber_probe_k3j9/base\"") &&
              strstr(t, "\"mods/cyber_probe_k3j9/models/probe.lwo\"") && strstr(t, "\"MODS/cyber_probe_k3j9/skin\"") &&
              strstr(t, "generated/image/mods/cyber_probe_k3j9/fx/glow") && strstr(t, "\"mods/cyber_probe_k3j9/sounds/hum\"") &&
              strstr(t, "\"mods/cyber_probe_k3j9\""));
        CHECK(t && strstr(t, "\"mods/cyber-probe2/x\"") && strstr(t, "\"xmods/cyber-probe/y\"") && strstr(t, "\"mods/cyber-probes/z\""));
        free(t);
        t = NULL;
        /* Counting only, and nothing to do. */
        CHECK(sh_mb_rekey_text(decl, sizeof decl - 1, "cyber-probe", "k", NULL, NULL) == 7);
        CHECK(sh_mb_rekey_text("{ inherit = \"mods/other/x\"; }", 29, "cyber-probe", "k", &t, &n) == 0 && !t && !n);
    }
    /* Paths: a folder segment right after "mods", written or cooked; never the leaf. */
    CHECK(HO(out, sh_mb_rekey_path("generated/decls/entitydef/mods/cyber-probe/probe.decl", "cyber-probe", "cp_k3j9", HO_P(0))) == 1 &&
          !strcmp(out, "generated/decls/entitydef/mods/cp_k3j9/probe.decl"));
    CHECK(HO(out, sh_mb_rekey_path("generated/image/mods/cyber_probe/fx/glow.bimage", "cyber-probe", "cp_k3j9", HO_P(0))) == 1 &&
          !strcmp(out, "generated/image/mods/cp_k3j9/fx/glow.bimage"));
    CHECK(HO(out, sh_mb_rekey_path("mods/Cyber-Probe/", "cyber-probe", "cp_k3j9", HO_P(0))) == 1 && !strcmp(out, "mods/cp_k3j9/"));
    CHECK(HO(out, sh_mb_rekey_path("generated/decls/entitydef/mods/cyber-probe", "cyber-probe", "cp_k3j9", HO_P(0))) == 0);
    CHECK(HO(out, sh_mb_rekey_path("generated/decls/entitydef/cyber-probe/x.decl", "cyber-probe", "cp_k3j9", HO_P(0))) == 0 && !out[0]);
    CHECK(HO(out, sh_mb_rekey_path("a/mods/cyber-probe/b", "cyber-probe", "cp_k3j9", HO_P(0))) == 1 && !strcmp(out, "a/mods/cp_k3j9/b"));

}

/* A bare word naming a mod resource with '-' in it: the engine's breakable
 * and material lexers split it at '-' (a spider breakable and its materials'
 * transmap stages). Quoted, the same name is fine. */
#define BARE_BREAKABLE "decls\\breakable\\breakable\\gibs.decl"
static const char g_spider_breakable[] =
    "{\r\n\tbouncyness\t\t\t\t0.300000\r\n\tgravity\t\t\t\t\t0.000000 0.000000 -750.000000\r\n"
    "\texplosion {\r\n\t\tfx\t\t\t\t\t\t\tmods/alexrimp/fx/gore/smm-wound_pop\r\n"
    "\t\tposition\t\t\t\t\t\t0.000000 0.000000 -6.000000\r\n\t}\r\n}\r\n";
static void m_bare_hyphen(const char *f) { mt_write(f, BARE_BREAKABLE, g_spider_breakable); }
static void m_quoted_hyphen(const char *f)
{
    mt_write(f, BARE_BREAKABLE, "{\r\n\texplosion {\r\n\t\tfx \"mods/alexrimp/fx/gore/smm-wound_pop\"\r\n\t}\r\n}\r\n");
}
typedef struct bare_hit { int n, line[4]; char name[4][128]; } bare_hit;
static void bare_cb(void *ctx, int line, const char *name, size_t len)
{
    bare_hit *h = (bare_hit *)ctx;
    if (h->n < 4) { h->line[h->n] = line; _snprintf_s(h->name[h->n], 128, _TRUNCATE, "%.*s", (int)len, name); }
    h->n++;
}

static void test_bare_hyphen(const char *fixture, const char *tmp)
{
    static const char mat[] =
        "{\r\n\tstage {\r\n\t\ttransmap1\tmods/local.spider-mastermind/models/effects/misc/skull_beam$bc7\r\n"
        "\t}\r\n\ttransmap\tmods/local.rocks/ok_no_hyphen\r\n\teditorimage \"mods/local.spider-mastermind/x\"\r\n"
        "\t// mods/local.spider-mastermind/in_a_comment\r\n}\r\n";
    bare_hit h;
    sh_mb_bundle b;
    memset(&h, 0, sizeof h);
    CHECK(sh_mb_scan_bare_hyphen((const unsigned char *)mat, strlen(mat), bare_cb, &h) == 1);
    CHECK(h.n == 1 && h.line[0] == 3 && !strcmp(h.name[0], "mods/local.spider-mastermind/models/effects/misc/skull_beam$bc7"));
    memset(&h, 0, sizeof h);
    CHECK(sh_mb_scan_bare_hyphen((const unsigned char *)g_spider_breakable, strlen(g_spider_breakable), bare_cb, &h) == 1);
    CHECK(h.n == 1 && h.line[0] == 5 && !strcmp(h.name[0], "mods/alexrimp/fx/gore/smm-wound_pop"));
    refused(fixture, tmp, m_bare_hyphen, &RESOLVER,
            "decls/breakable/breakable/gibs.decl line 5: "
            "'mods/alexrimp/fx/gore/smm-wound_pop' is written without quotes and contains '-', "
            "which the game splits at the hyphen; quote it (a decl name), or for a raw file use '_'");
    accepted(fixture, tmp, m_quoted_hyphen, &b);
    CHECK(b.errors == 0);
    sh_mb_free(&b);
}

static void m_rumble(const char *folder)
{
    const char *tables[] = {"low", "high", "left", "right"};
    char path[128];
    size_t i;
    for (i = 0; i < sizeof tables / sizeof *tables; i++) {
        _snprintf_s(path, sizeof path, _TRUNCATE, "decls\\table\\%s.decl", tables[i]);
        mt_write(folder, path, "{ clamp { 0, 1 } }");
    }
    mt_write(folder, "decls\\rumble\\hit.decl",
        "{ edit = { rumbleLow = \"decls/table/low\"; rumbleHigh = \"decls/table/high\"; "
        "rumbleLeftTrigger = \"decls/table/left\"; rumbleRightTrigger = \"decls/table/right\"; } }");
    mt_write(folder, "mod.json", "{\"name\":\"Impact\",\"animation_events\":[\"meshes/impact.md6\"],"
        "\"snapmap-plus\":{\"format\":2,\"salt\":\"alexrimp\"}}");
    mt_write(folder, "meshes\\impact.md6.decl", "{\n init {\n inherit \"player/mp/tp_body_mp.md6\"\n }\n"
        " events {\n anim \"animations/imp_copy/motion/idle.md6anim\" {\n"
        " event \"ae_setControllerRumble\" {\n frame 3\n rumble \"decls/rumble/hit\"\n }\n }\n }\n}");
}

static void test_rumble(const char *fixture, const char *tmp)
{
    sh_mb_bundle b;
    const sh_mb_file *model, *rumble;
    accepted(fixture, tmp, m_rumble, &b);
    model = find_file(&b, "generated/decls/md6def/mods/alexrimp/impact.md6.decl");
    rumble = find_file(&b, "generated/decls/rumble/mods/alexrimp/hit.decl");
    CHECK(!b.errors && model && has_need(model, "rumble", "mods/alexrimp/hit"));
    CHECK(b.registries && strstr(b.registries, "\"clipEvents\"") &&
          strstr(b.registries, "md6/mods/alexrimp/imp_copy/motion/idle.md6anim"));
    CHECK(rumble && has_need(rumble, "table", "mods/alexrimp/low") && has_need(rumble, "table", "mods/alexrimp/high") &&
          has_need(rumble, "table", "mods/alexrimp/left") && has_need(rumble, "table", "mods/alexrimp/right"));
    sh_mb_free(&b);
}

static void m_registries(const char *f)
{
    mt_write(f, "mod.json", DESC(""));
    mt_write(f, "decls\\snapaiencounter\\imp_enc.decl", "{\r\n\tedit = {\r\n\t}\r\n}");
}
static void test_registries(const char *fixture, const char *tmp)
{
    sh_mb_bundle b;
    accepted(fixture, tmp, m_registries, &b);
    CHECK(b.errors == 0 && b.registries && strstr(b.registries, "\"conductor\":[\"mods/alexrimp/imp_enc\"]") &&
          !b.edits);
    if (b.errors || !b.registries) fprintf(stderr, "  registries: %s\n", b.registries ? b.registries : sh_mb_first_cause(&b));
    sh_mb_free(&b);
}

static void put_be32_at(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

static void put_le32_at(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

/* Minimal valid cooked static .bmodel carrying one material table entry. */
static void write_cooked_bmodel(const char *folder, const char *rel, const char *mat)
{
    unsigned char buf[512];
    size_t ml = strlen(mat), at = 0;
    memset(buf, 0, sizeof buf);
    put_be32_at(buf + 0, 0x1a4c4d42u); /* magic */
    put_be32_at(buf + 8, 0u);          /* 0 geometry surface records */
    at = 12;
    put_be32_at(buf + at, 1u);         /* 1 material table entry */
    at += 4;
    put_le32_at(buf + at, (uint32_t)ml);
    at += 4;
    memcpy(buf + at, mat, ml);
    at += ml;
    at += 12;                          /* 12-byte surface material trailer */
    rp_put(folder, rel, buf, at);
}

/* Minimal valid cooked skinned .bmd6model carrying a skeleton header and one material table entry. */
static void write_cooked_bmd6model(const char *folder, const char *rel, const char *skl, const char *mat)
{
    unsigned char buf[1024];
    size_t sl = strlen(skl), ml = strlen(mat), at = 0;
    memset(buf, 0, sizeof buf);
    put_be32_at(buf + 0, 0x2b024d4du); /* MM header */
    at = 12;
    put_le32_at(buf + at, (uint32_t)sl);
    at += 4;
    memcpy(buf + at, skl, sl);
    at += sl;
    at += 25;                          /* header skip */
    put_le32_at(buf + at, 0u);         /* empty string */
    at += 4;
    at += 2;                           /* u16 count = 0 */
    at += 24;                          /* skip 24 */
    put_be32_at(buf + at, 0u);         /* joint string count = 0 */
    at += 4;
    at += 36;                          /* skip 36 */
    put_be32_at(buf + at, 0u);         /* mesh block count = 0 */
    at += 4;
    put_be32_at(buf + at, 1u);         /* 1 material table entry */
    at += 4;
    put_le32_at(buf + at, (uint32_t)ml);
    at += 4;
    memcpy(buf + at, mat, ml);
    at += ml;
    at += 12;                          /* 12-byte surface material trailer */
    put_be32_at(buf + at, 0x2b024d4du);/* trailing MM magic */
    at += 4;
    rp_put(folder, rel, buf, at);
}

static int hs_stock_exists(void *ctx, const char *req)
{
    (void)ctx;
    return strstr(req, "mods/") ? 0 : 1;
}

/* Bug 1 & Bug 2 regression checks:
 * 1) A copied mod (new salt != b.spelled) whose cooked .bmodel and .bmd6model binaries embed mods/<old_salt>/...
 *    material and skeleton names builds with 0 errors and records material, skeleton, and default-clip anim needs
 *    under mods/<new_salt>/... (both cold and from files.cache).
 * 2) Zero-republish hands_subwebs recovery in sh_mb_build_composition when mod.json lacks "hands_subwebs", while
 *    normal local authoring sh_mb_build stays strict. */
static void test_respelled_models_and_hs_recovery(const char *tmp)
{
    static const sh_mb_resolver hs_resolver = { hs_stock_exists, NULL };
    sh_mb_bundle b, cached;
    const sh_mb_file *bmodel, *bmd6, *md6def, *weap;
    char folder[MAX_PATH], comp[MAX_PATH], cause[512];
    unsigned hits = 0, misses = 0;

    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\waw_copy_respell", tmp);
    mt_write(folder, "mod.json", "{\"name\": \"WaW Weapons (my copy)\"}");
    write_cooked_bmodel(folder, "meshes\\bazooka\\pickup.bmodel",
                        "mods/waw2016p/surfaces/pickup/mc_mtl_usa_bazooka");
    write_cooked_bmd6model(folder, "meshes\\bazooka\\view.bmd6model",
                           "md6/mods/waw2016p/bazooka/view.md6skl",
                           "mods/waw2016p/surfaces/gun/mtl_usa_bazooka_view");
    mt_write(folder, "meshes\\bazooka\\view.bmd6skl", "SKLBYTES");
    mt_write(folder, "animations\\bazooka\\view.md6skl\\_default.bmd6anim", "ANIMBYTES");
    mt_write(folder, "meshes\\bazooka\\view.md6.decl",
             "{\r\n\tinit {\r\n\t\tmesh \"meshes/bazooka/view.md6mesh\"\r\n\t}\r\n}\r\n");
    mt_write(folder, "materials\\surfaces\\pickup\\mc_mtl_usa_bazooka.decl", "{\r\n}\r\n");
    mt_write(folder, "materials\\surfaces\\gun\\mtl_usa_bazooka_view.decl", "{\r\n}\r\n");
    mt_write(folder, "entities\\bazooka_pickup.decl",
             "{\r\n\tedit = {\r\n\t\trenderModelInfo = {\r\n\t\t\tmodel = \"meshes/bazooka/pickup.lwo\";\r\n\t\t}\r\n\t}\r\n}\r\n");

    CHECK(sh_mb_build(folder, "copyslt1", &RESOLVER, &b));
    if (b.errors) fprintf(stderr, "  waw_copy_respell refused: %s\n", sh_mb_first_cause(&b));
    CHECK(b.errors == 0 && b.needs.unresolved == 0);
    CHECK(!strcmp(b.id, "copyslt1") && !strcmp(b.spelled, "waw2016p"));

    bmodel = find_file(&b, "cooked/model/mods/copyslt1/bazooka/pickup.bmodel");
    CHECK(bmodel && has_need(bmodel, "material", "mods/copyslt1/surfaces/pickup/mc_mtl_usa_bazooka"));
    CHECK(bmodel && !has_need(bmodel, "material", "mods/waw2016p/surfaces/pickup/mc_mtl_usa_bazooka"));

    bmd6 = find_file(&b, "generated/basemodel/md6/mods/copyslt1/bazooka/view.bmd6model");
    CHECK(bmd6 && has_need(bmd6, "material", "mods/copyslt1/surfaces/gun/mtl_usa_bazooka_view"));
    CHECK(bmd6 && !has_need(bmd6, "material", "mods/waw2016p/surfaces/gun/mtl_usa_bazooka_view"));

    md6def = find_file(&b, "generated/decls/md6def/mods/copyslt1/bazooka/view.md6.decl");
    CHECK(md6def && has_need(md6def, "baseModel", "md6/mods/copyslt1/bazooka/view.md6mesh"));
    CHECK(md6def && has_need(md6def, "skeleton", "md6/mods/copyslt1/bazooka/view.md6skl"));
    CHECK(md6def && has_need(md6def, "anim", "md6/mods/copyslt1/bazooka/view.md6skl/_default.md6anim"));

    /* Save files.cache and verify a cached rebuild preserves identical respelled needs. */
    CHECK(HO(cause, sh_mb_write(&b, folder, HO_P(0))));
    CHECK(sh_mb_build(folder, NULL, &RESOLVER, &cached));
    sh_mb_cache_stats(&cached, &hits, &misses);
    CHECK(cached.errors == 0 && hits > 0 && same_report(&b, &cached));
    sh_mb_free(&cached);
    sh_mb_free(&b);

    /* A referenced subweb belongs to both the local build and the composed unit. */
    _snprintf_s(comp, sizeof comp, _TRUNCATE, "%s\\waw_hs_comp", tmp);
    mt_write(comp, "mod.json", "{\"name\": \"Legacy Composed\",\"snapmap-plus\":{\"format\":2,\"salt\":\"waw2016p\"}}");
    mt_write(comp, "meshes\\ppsh\\view.md6.decl", "{\r\n}\r\n");
    mt_write(comp, "decls\\hands_subweb\\waw_ppsh41.decl",
             "{\r\n\tmodelInfos {\r\n\t\t\"player/fp_hands.md6\" \"\"\r\n\t\t\"meshes/ppsh/view.md6\" \"w\"\r\n\t}\r\n"
             "\tsubWebs {\r\n\t\tsubWeb \"waw_ppsh41\" {\r\n\t\t}\r\n\t}\r\n}\r\n");
    mt_write(comp, "decls\\weapon\\weapon\\player\\ppsh41.decl",
             "{\r\n\tedit = {\r\n\t\tsubweb_normal = \"waw_ppsh41\";\r\n\t}\r\n}\r\n");

    /* With no registration list the weapon declaration identifies its own fragment. */
    CHECK(sh_mb_build(comp, "waw2016p", &hs_resolver, &b) && b.errors == 0);
    CHECK(b.registries && strstr(b.registries, "\"handsSubwebs\":[{\"request\":\"mods/waw2016p/hands_subweb/waw_ppsh41.decl\""));
    weap = find_file(&b, "generated/decls/weapon/mods/waw2016p/weapon/player/ppsh41.decl");
    CHECK(weap && has_need(weap, "handsSubweb", "mods/waw2016p/hands_subweb/waw_ppsh41.decl"));
    sh_mb_free(&b);

    /* Unit composition build (from_unit == 1) auto-recovers carried handsSubweb fragments and weapon needs. */
    CHECK(sh_mb_build_composition(comp, "waw2016p", &hs_resolver, &b) && b.errors == 0);
    CHECK(b.registries && strstr(b.registries, "\"handsSubwebs\":[{\"request\":\"mods/waw2016p/hands_subweb/waw_ppsh41.decl\""));
    weap = find_file(&b, "generated/decls/weapon/mods/waw2016p/weapon/player/ppsh41.decl");
    CHECK(weap && has_need(weap, "handsSubweb", "mods/waw2016p/hands_subweb/waw_ppsh41.decl"));
    sh_mb_free(&b);
}

typedef struct wm_entry {
    const char *source;
    const unsigned char *bytes;
    size_t len;
    const char *where;
} wm_entry;

static wm_entry g_wm_entries[64];
static size_t g_wm_count;
static unsigned g_wm_container_queries;

static void wm_add_entry(const char *source, const void *bytes, size_t len, const char *where)
{
    if (g_wm_count >= sizeof g_wm_entries / sizeof g_wm_entries[0]) return;
    g_wm_entries[g_wm_count].source = source;
    g_wm_entries[g_wm_count].bytes = (const unsigned char *)bytes;
    g_wm_entries[g_wm_count].len = len;
    g_wm_entries[g_wm_count].where = where;
    g_wm_count++;
}

static const wm_entry *wm_find(const char *source)
{
    size_t i;
    for (i = 0; i < g_wm_count; i++)
        if (!_stricmp(g_wm_entries[i].source, source)) return &g_wm_entries[i];
    return NULL;
}

static int wm_same(const wm_entry *e, unsigned long long size, const char *sha)
{
    char h[65];
    sh_mb_sha256_hex(e->bytes, e->len, h);
    return e->len == size && !strcmp(h, sha);
}

static int wm_match(void *ctx, const char *request, unsigned long long size, const char *sha,
                    const unsigned char *head, size_t head_len, char **source)
{
    const wm_entry *own = wm_find(request);
    size_t i;
    (void)ctx; (void)head; (void)head_len;
    if (own && wm_same(own, size, sha)) { ho_set(source, own->source); return SH_MB_STOCK_OK; }
    for (i = 0; i < g_wm_count; i++)
        if (wm_same(&g_wm_entries[i], size, sha)) { ho_set(source, g_wm_entries[i].source); return SH_MB_STOCK_OK; }
    return SH_MB_STOCK_ABSENT;
}

static int wm_identify(void *ctx, const char *source, char sha[65], unsigned long long *size)
{
    const wm_entry *e = wm_find(source);
    (void)ctx;
    if (!e) return SH_MB_STOCK_ABSENT;
    sh_mb_sha256_hex(e->bytes, e->len, sha);
    *size = e->len;
    return SH_MB_STOCK_OK;
}

static int wm_verify(void *ctx, const char *source, const char *sha, unsigned long long *size)
{
    const wm_entry *e = wm_find(source);
    char h[65];
    (void)ctx;
    if (!e) return SH_MB_STOCK_ABSENT;
    sh_mb_sha256_hex(e->bytes, e->len, h);
    if (strcmp(h, sha)) return SH_MB_STOCK_MISMATCH;
    if (size) *size = e->len;
    return SH_MB_STOCK_OK;
}

static int wm_read(void *ctx, const char *source, const char *sha, unsigned char **bytes, size_t *len)
{
    const wm_entry *e = wm_find(source);
    unsigned long long size = 0;
    int r = wm_verify(ctx, source, sha, &size);
    if (r != SH_MB_STOCK_OK) return r;
    *bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, (size_t)size + 1);
    if (!*bytes) return SH_MB_STOCK_UNAVAILABLE;
    memcpy(*bytes, e->bytes, (size_t)size);
    *len = (size_t)size;
    return SH_MB_STOCK_OK;
}

static int wm_container(void *ctx, const char *source, const char *sha, char *out, size_t cap)
{
    const wm_entry *e = wm_find(source);
    (void)ctx; (void)sha;
    g_wm_container_queries++;
    if (!e) return SH_MB_STOCK_ABSENT;
    strcpy_s(out, cap, e->where);
    return SH_MB_STOCK_OK;
}

static int wm_list(void *ctx, const char *prefix, void (*fn)(void *fn_ctx, const char *path), void *fn_ctx)
{
    size_t i, pn = strlen(prefix);
    (void)ctx;
    for (i = 0; i < g_wm_count; i++)
        if (!_strnicmp(g_wm_entries[i].source, prefix, pn)) fn(fn_ctx, g_wm_entries[i].source);
    return SH_MB_STOCK_OK;
}

static int wm_stock_exists(void *ctx, const char *request)
{
    if (wm_find(request)) return 1;
    return stock_exists(ctx, request);
}

/* Build a cooked static .bmodel (0x1a4c4d42 or 0x1b4c4d42) with inline surface materials, inline patch
 * materials, and an optional trailing remap table (0 entries for *_world.bmodel). */
static size_t build_inline_bmodel_bytes(unsigned char *buf, size_t cap, uint32_t magic,
                                        const char *const *surf_mats, size_t nsurf,
                                        const char *const *patch_mats, size_t npatch,
                                        const char *const *remap_mats, size_t nremap)
{
    size_t at = 0, i, j;
    memset(buf, 0, cap);
    put_be32_at(buf + 0, magic);
    put_be32_at(buf + 8, (uint32_t)nsurf);
    at = 12;
    for (i = 0; i < nsurf; i++) {
        const char *m = surf_mats[i] ? surf_mats[i] : "";
        size_t ml = strlen(m);
        put_le32_at(buf + at, (uint32_t)ml); at += 4;
        memcpy(buf + at, m, ml); at += ml;
        if (magic == 0x1b4c4d42u) { put_be32_at(buf + at, 7u); at += 4; }
        put_be32_at(buf + at + 8, (uint32_t)npatch); at += 12;
        for (j = 0; j < npatch; j++) {
            const char *pm = patch_mats[j] ? patch_mats[j] : "";
            size_t pl = strlen(pm);
            put_le32_at(buf + at, (uint32_t)pl); at += 4;
            memcpy(buf + at, pm, pl); at += pl;
        }
        put_be32_at(buf + at + 0, 1u);         /* 1 vertex (48 bytes) */
        put_be32_at(buf + at + 4, 3u);         /* 3 indices (6 bytes) */
        put_be32_at(buf + at + 8, 0x1801fu);   /* vertex layout marker */
        at += 52 + 48 + 6;
        put_be32_at(buf + at + 28, magic);     /* surface trailer magic */
        at += 32;
    }
    put_be32_at(buf + at, (uint32_t)nremap);
    at += 4;
    for (i = 0; i < nremap; i++) {
        const char *rm = remap_mats[i];
        size_t rl = strlen(rm);
        put_le32_at(buf + at, (uint32_t)rl); at += 4;
        memcpy(buf + at, rm, rl); at += rl;
        at += 12;
    }
    return at;
}

static int stock_ptrs_have(const sh_mb_stock_ptr *ptrs, size_t count, const char *path)
{
    size_t i;
    for (i = 0; i < count; i++)
        if (ptrs[i].path && !strcmp(ptrs[i].path, path)) return 1;
    return 0;
}

/* Exercises:
 *   1. 0x1a4c4d42 and 0x1b4c4d42 .bmodels with 0 trailing remap entries, inline surface + patch materials,
 *      salt respelling on carried binaries, and local O(1) deduplication across repeated surfaces;
 *   2. Malformed/truncated .bmodels adding zero partial material needs;
 *   3. Raw .decl-suffixed map megatexture materials (maps/game/.../mega.decl, megafoliagetrans.decl) keeping
 *      f->is_decl == 0 while scanning their decl bodies to pull in Campaign-only renderProg
 *      outsideUniqueTransFoliage and its Vulkan/OpenGL .bin, SPIR-V and permutation closure. */
static void test_world_bmodel_and_map_mega_materials(const char *tmp)
{
    static const sh_mb_stock_ops wm_ops = { NULL, wm_match, wm_identify, wm_verify, wm_read, wm_container, wm_list };
    static const sh_mb_resolver wm_resolver = { wm_stock_exists, NULL };
    static const char mega_decl[] = "{\r\n\tdiffusemap\t_white\r\n}\r\n";
    static const char mega_decl_lf[] = "{\n\tdiffusemap\t_white\n}\n";
    static const char megatrans_decl[] = "{\r\n\ttransmap\t_white\r\n}\r\n";
    static const char megafoliage_decl[] =
        "{\r\n\tstageprogram\t\"outsideUniqueTransFoliage\"\r\n\ttransmap\t\"maps/intro/foliage.tga\"\r\n}\r\n";
    static const unsigned char foliage_img[] = "FOLIAGE-BIMAGE-BYTES";
    static const char foliage_prog[] = "{\r\n parms { $foliagetint }\r\n // $commentOnly\r\n}";
    unsigned char world_bmodel[16384], local_bmodel[16384];
    unsigned char prog_vk[2048], prog_gl[2048], prog_vs[64], prog_fs[64];
    unsigned char perm_vk[2048], perm_gl[2048], perm_vs[64], perm_fs[64];
    size_t world_len, local_len, prog_vk_n, prog_gl_n, prog_vs_n, prog_fs_n;
    size_t perm_vk_n, perm_gl_n, perm_vs_n, perm_fs_n;
    char *perm_vspv_req, *perm_fspv_req, *why = NULL;
    const char *world_surfs[40];
    const char *world_patches[2] = {
        "maps/game/sp/intro/intro/megatrans.decl",
        "maps/game/sp/intro/intro/megafoliagetrans.decl"
    };
    sh_mb_stock_ptr *ptrs = NULL;
    size_t pcount = 0, i;
    unsigned queries_before, queries_delta;
    sh_mb_bundle b;
    const sh_mb_file *f;
    char folder[MAX_PATH];

    g_wm_count = 0;
    prog_vk_n = rp_bin(prog_vk, foliage_prog, 0, 0xB68800ADu);
    prog_gl_n = rp_bin(prog_gl, foliage_prog, 0, 0xB68800ADu);
    prog_vs_n = rp_spv(prog_vs, RP_VS, 4, 0, 0);
    prog_fs_n = rp_spv(prog_fs, RP_FS, 4, 0, 0);
    perm_vk_n = rp_bin(perm_vk, RP_PERM, 0, 0xB68800ADu);
    perm_gl_n = rp_bin(perm_gl, RP_PERM, 0, 0xB68800ADu);
    perm_vs_n = rp_spv(perm_vs, RP_VS, 4, 0, 0);
    perm_fs_n = rp_spv(perm_fs, RP_FS, 4, 0, 0);

    perm_vspv_req = sh_mb_spirv_request(
        "generated/renderprogs/permutations/outsideuniquetransfoliage_0000000000000001.decl", ".vspv");
    perm_fspv_req = sh_mb_spirv_request(
        "generated/renderprogs/permutations/outsideuniquetransfoliage_0000000000000001.decl", ".fspv");
    CHECK(perm_vspv_req && perm_fspv_req);

    /* 40 surfaces repeating the same 2 inline materials + 2 inline patch materials, 0 trailing remap entries. */
    for (i = 0; i < 40; i++)
        world_surfs[i] = (i & 1) ? "maps/game/sp/intro/intro/megafoliagetrans.decl"
                                 : "maps/game/sp/intro/intro/mega.decl";
    world_len = build_inline_bmodel_bytes(world_bmodel, sizeof world_bmodel, 0x1b4c4d42u,
                                          world_surfs, 40, world_patches, 2, NULL, 0);

    wm_add_entry("maps/game/sp/intro/intro/_combo/_world.bmodel", world_bmodel, world_len, "gameresources");
    wm_add_entry("maps/game/sp/intro/intro/mega.decl", mega_decl, sizeof mega_decl - 1, "gameresources");
    wm_add_entry("maps/game/sp/intro/intro/megatrans.decl", megatrans_decl, sizeof megatrans_decl - 1, "gameresources");
    wm_add_entry("maps/game/sp/intro/intro/megafoliagetrans.decl", megafoliage_decl, sizeof megafoliage_decl - 1,
                 "gameresources");
    wm_add_entry("generated/image/maps/intro/foliage.bimage", foliage_img, sizeof foliage_img - 1, "gameresources");
    wm_add_entry("generated/decls/renderparm/foliagetint.decl", "{ Vec4 }", 8, "gameresources");
    wm_add_entry("generated/decls/renderparm/commentonly.decl", "{ Vec4 }", 8, "gameresources");
    wm_add_entry("generated/decls/renderprog/outsideuniquetransfoliage.decl", foliage_prog, sizeof foliage_prog - 1,
                 "gameresources");
    wm_add_entry("generated/renderprogs/outsideuniquetransfoliage_pc_vulkan.bin", prog_vk, prog_vk_n,
                 "gameresources");
    wm_add_entry("generated/renderprogs/outsideuniquetransfoliage_pc.bin", prog_gl, prog_gl_n, "gameresources");
    wm_add_entry("generated/spirv/outsideuniquetransfoliage.vspv", prog_vs, prog_vs_n, "gameresources");
    wm_add_entry("generated/spirv/outsideuniquetransfoliage.fspv", prog_fs, prog_fs_n, "gameresources");
    wm_add_entry("generated/renderprogs/permutations/outsideuniquetransfoliage_0000000000000001.decl",
                 RP_PERM, strlen(RP_PERM), "gameresources");
    wm_add_entry("generated/renderprogs/permutations/outsideuniquetransfoliage_0000000000000001_pc_vulkan.bin",
                 perm_vk, perm_vk_n, "gameresources");
    wm_add_entry("generated/renderprogs/permutations/outsideuniquetransfoliage_0000000000000001_pc.bin",
                 perm_gl, perm_gl_n, "gameresources");
    wm_add_entry(perm_vspv_req, perm_vs, perm_vs_n, "gameresources");
    wm_add_entry(perm_fspv_req, perm_fs, perm_fs_n, "gameresources");

    sh_mb_set_stock_ops(&wm_ops);

    /* 1) Stock closure on _world.bmodel: extracts inline surface & patch materials, follows raw .decl map
     *    materials, and pulls in Campaign renderProg outsideUniqueTransFoliage + all Vulkan/OpenGL binaries. */
    CHECK(sh_mb_stock_closure("maps/game/sp/intro/intro/_combo/_world.bmodel", &ptrs, &pcount, &why));
    if (why) fprintf(stderr, "  world stock_closure failed: %s\n", why);
    CHECK(pcount == 16);
    CHECK(stock_ptrs_have(ptrs, pcount, "generated/decls/renderparm/foliagetint.decl"));
    CHECK(stock_ptrs_have(ptrs, pcount, "maps/game/sp/intro/intro/_combo/_world.bmodel"));
    CHECK(stock_ptrs_have(ptrs, pcount, "maps/game/sp/intro/intro/mega.decl"));
    CHECK(stock_ptrs_have(ptrs, pcount, "maps/game/sp/intro/intro/megatrans.decl"));
    CHECK(stock_ptrs_have(ptrs, pcount, "maps/game/sp/intro/intro/megafoliagetrans.decl"));
    CHECK(stock_ptrs_have(ptrs, pcount, "generated/image/maps/intro/foliage.bimage"));
    CHECK(stock_ptrs_have(ptrs, pcount, "generated/decls/renderprog/outsideuniquetransfoliage.decl"));
    CHECK(stock_ptrs_have(ptrs, pcount, "generated/renderprogs/outsideuniquetransfoliage_pc_vulkan.bin"));
    CHECK(stock_ptrs_have(ptrs, pcount, "generated/renderprogs/outsideuniquetransfoliage_pc.bin"));
    CHECK(stock_ptrs_have(ptrs, pcount, "generated/spirv/outsideuniquetransfoliage.vspv"));
    CHECK(stock_ptrs_have(ptrs, pcount, "generated/spirv/outsideuniquetransfoliage.fspv"));
    CHECK(stock_ptrs_have(ptrs, pcount,
          "generated/renderprogs/permutations/outsideuniquetransfoliage_0000000000000001.decl"));
    CHECK(stock_ptrs_have(ptrs, pcount,
          "generated/renderprogs/permutations/outsideuniquetransfoliage_0000000000000001_pc_vulkan.bin"));
    CHECK(stock_ptrs_have(ptrs, pcount,
          "generated/renderprogs/permutations/outsideuniquetransfoliage_0000000000000001_pc.bin"));
    CHECK(stock_ptrs_have(ptrs, pcount, perm_vspv_req));
    CHECK(stock_ptrs_have(ptrs, pcount, perm_fspv_req));
    sh_mb_stock_ptrs_free(ptrs, pcount);
    free(why);

    /* A map page material and a VMTR patch use different native request names.
     * Both must survive the stock world and the author's model-only bundle. */
    {
        static const char mega[] = "maps/game/mp/mp_graphite/mp_graphite/mega.decl";
        static const char patch[] = "models/mapobjects/ca/ca_mp_graphite_big_door/ca_mp_graphite_big_door";
        static const char source[] = "generated/decls/material/models/mapobjects/ca/"
                                     "ca_mp_graphite_big_door/ca_mp_graphite_big_door.decl";
        static const char pages[] = "{\nlandPageFile \"maps/game/mp/mp_graphite/mp_graphite\"\n}";
        static const char world[] = "maps/game/mp/mp_graphite/mp_graphite/_combo/_world.bmodel";
        const char *surfaces[] = {mega}, *patches[] = {patch};
        size_t saved = g_wm_count;
        local_len = build_inline_bmodel_bytes(local_bmodel, sizeof local_bmodel, 0x1b4c4d42u,
                                              surfaces, 1, patches, 1, NULL, 0);
        wm_add_entry(world, local_bmodel, local_len, "gameresources");
        wm_add_entry(mega, pages, sizeof pages - 1, "gameresources");
        wm_add_entry(source, mega_decl, sizeof mega_decl - 1, "gameresources");
        ptrs = NULL; pcount = 0; why = NULL;
        CHECK(sh_mb_stock_closure(world, &ptrs, &pcount, &why));
        CHECK(stock_ptrs_have(ptrs, pcount, mega) && stock_ptrs_have(ptrs, pcount, source));
        sh_mb_stock_ptrs_free(ptrs, pcount); free(why); why = NULL;
        _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\graphite", tmp);
        mt_write(folder, "mod.json", "{\"name\":\"Graphite\"}");
        rp_put(folder, "meshes\\panel.bmodel", local_bmodel, local_len);
        CHECK(sh_mb_build(folder, "wldslt01", &wm_resolver, &b));
        f = find_file(&b, "cooked/model/mods/wldslt01/panel.bmodel");
        CHECK(f && has_need(f, "material", mega) && has_need(f, "material", patch));
        CHECK(find_file(&b, mega) && find_file(&b, source));
        sh_mb_free(&b);
        g_wm_count = saved;
    }

    /* 2) Local deduplication + 0x1a4c4d42 inline surface & patch respelling + f->is_decl == 0 invariant:
     *    32 surfaces repeating 3 distinct material strings (plus 1 patch material) must invoke container
     *    lookup only once per unique material during model scanning, never 32+ times. */
    {
        const char *local_surfs[32];
        const char *local_patches[1] = { "mods/waw2016p/surfaces/patch_trim" };
        for (i = 0; i < 32; i++) {
            local_surfs[i] = (i % 2 == 0) ? "maps/game/sp/intro/intro/megafoliagetrans.decl"
                                          : "mods/waw2016p/surfaces/inline_wall";
        }
        local_len = build_inline_bmodel_bytes(local_bmodel, sizeof local_bmodel, 0x1a4c4d42u,
                                              local_surfs, 32, local_patches, 1, NULL, 0);

        _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\world_bmodel_mod", tmp);
        mt_write(folder, "mod.json", "{\"name\": \"World BModel Test\"}");
        rp_put(folder, "meshes\\chunk\\piece.bmodel", local_bmodel, local_len);
        mt_write(folder, "materials\\surfaces\\inline_wall.decl", "{\r\n}\r\n");
        mt_write(folder, "materials\\surfaces\\patch_trim.decl", "{\r\n}\r\n");
        /* LF-normalized copy of mega.decl becomes a stock surface pointer (mb_decl_text), while an edited
         * megatrans.decl becomes a direct idFileSystem shadow replacement without permutation-edit refusal. */
        mt_write(folder, "native\\maps\\game\\sp\\intro\\intro\\mega.decl", mega_decl_lf);
        mt_write(folder, "native\\maps\\game\\sp\\intro\\intro\\megatrans.decl",
                 "{\r\n\ttransmap\t_black\r\n}\r\n");

        queries_before = g_wm_container_queries;
        CHECK(sh_mb_build(folder, "wldslt01", &wm_resolver, &b));
        queries_delta = g_wm_container_queries - queries_before;
        if (b.errors) fprintf(stderr, "  world_bmodel_mod refused: %s\n", sh_mb_first_cause(&b));
        CHECK(b.errors == 0 && b.needs.unresolved == 0);
        /* Without local dedup, 32 surfaces * (1 surf + 1 patch) = 64 optional-need probes alone; with dedup
         * the entire build including campaign renderProg closure runs in well under 40 container queries. */
        CHECK(queries_delta < 40);

        f = find_file(&b, "cooked/model/mods/wldslt01/chunk/piece.bmodel");
        CHECK(f && f->need_count == 3);
        CHECK(f && has_need(f, "material", "mods/wldslt01/surfaces/inline_wall"));
        CHECK(f && has_need(f, "material", "mods/wldslt01/surfaces/patch_trim"));
        CHECK(f && has_need(f, "material", "maps/game/sp/intro/intro/megafoliagetrans.decl"));

        /* Every maps/.../mega*.decl keeps f->is_decl == 0 (opened via idFileSystem, never DeclRegisterFile)
         * while carrying ptype == "material" and scanned dependencies. */
        f = find_file(&b, "maps/game/sp/intro/intro/megafoliagetrans.decl");
        CHECK(f && !f->is_decl && f->stock && f->closure && !strcmp(f->ptype, "material") &&
              !strcmp(f->pname, "maps/game/sp/intro/intro/megafoliagetrans.decl"));
        CHECK(f && has_need(f, "renderProg", "outsideUniqueTransFoliage") &&
              has_need(f, "image", "maps/intro/foliage.tga"));

        f = find_file(&b, "maps/game/sp/intro/intro/mega.decl");
        CHECK(f && !f->is_decl && f->stock && f->cls == SH_MB_CLASS_SURFACE && !strcmp(f->ptype, "material"));

        f = find_file(&b, "maps/game/sp/intro/intro/megatrans.decl");
        CHECK(f && !f->is_decl && !f->stock && f->shadowed && f->cls == SH_MB_CLASS_REPLACE && !f->edited &&
              !strcmp(f->ptype, "material"));

        f = find_file(&b, "generated/decls/renderprog/outsideuniquetransfoliage.decl");
        CHECK(f && has_need(f, "renderParm", "foliagetint") && !has_need(f, "renderParm", "commentOnly"));
        CHECK(find_file(&b, "generated/renderprogs/outsideuniquetransfoliage_pc_vulkan.bin") != NULL);
        CHECK(find_file(&b, perm_vspv_req) != NULL);
        sh_mb_free(&b);
    }

    /* 3) Truncated or malformed .bmodels (truncated mid-surface, truncated remap table, or trailing garbage)
     *    must reject the whole model cleanly and add zero partial material needs. */
    {
        char bad_folder[MAX_PATH];
        unsigned char extra_byte[16384];
        _snprintf_s(bad_folder, sizeof bad_folder, _TRUNCATE, "%s\\world_bmodel_bad", tmp);
        mt_write(bad_folder, "mod.json", "{\"name\": \"Malformed BModel Test\"}");

        /* Truncated before trailing remap count after valid first surface: must add 0 partial needs. */
        rp_put(bad_folder, "meshes\\bad\\trunc.bmodel", world_bmodel, world_len - 5);
        memcpy(extra_byte, world_bmodel, world_len);
        extra_byte[world_len] = 0x7f;
        rp_put(bad_folder, "meshes\\bad\\trailing.bmodel", extra_byte, world_len + 1);

        CHECK(sh_mb_build(bad_folder, "wldbad01", &wm_resolver, &b) && b.errors == 0);
        f = find_file(&b, "cooked/model/mods/wldbad01/bad/trunc.bmodel");
        CHECK(f && f->need_count == 0);
        f = find_file(&b, "cooked/model/mods/wldbad01/bad/trailing.bmodel");
        CHECK(f && f->need_count == 0);
        CHECK(!find_file(&b, "maps/game/sp/intro/intro/mega.decl"));
        sh_mb_free(&b);
    }

    sh_mb_set_stock_ops(NULL);
    g_wm_count = 0;
    free(perm_vspv_req);
    free(perm_fspv_req);
}

static int rc_bank_need(const char *decl_name, char *bank, size_t cap)
{
    if (!strcmp(decl_name, "play_arcademine_idle")) {
        strcpy_s(bank, cap, "amb_arcade_sp");
        return 1;
    }
    if (!strcmp(decl_name, "play_arcademine_arm")) {
        strcpy_s(bank, cap, "props_arcade_sp");
        return 1;
    }
    return 0;
}

/* Exercises the full reflection-driven closure rules:
 *   1. idProp2 polymorphic damageComponentDecl (propBreakable -> explodeDamage, smokeParticle -> .pmodel with
 *      38+ char 30-byte leaf split), physicsAttributes (propAttribs), useableComponentDecl (propArcadeMode),
 *      thinkComponentDecl (propCoopRotateBob), and attachments.item[0].renderModel (anyModel);
 *   2. Reflected idSoundShader* fields (sound_loop, activationSound) recording MB_SOUND_EVENT so skipped
 *      campaign Wwise .bnk banks load automatically;
 *   3. Direct Asset-Browser static .lwo and maps/.../*.bmodel placement bringing sibling .bcm clip models,
 *      inline Entity State component probes, and multi-type field spans (projectileDef -> projectile). */
static void test_reflected_campaign_closure_and_sound_banks(const char *tmp)
{
    static const sh_mb_stock_ops rc_ops = { NULL, wm_match, wm_identify, wm_verify, wm_read, wm_container, wm_list };
    static const sh_mb_resolver rc_resolver = { wm_stock_exists, NULL };
    static const char mine_def[] =
        "{\n"
        "\tclass = \"idProp2\";\n"
        "\tedit = {\n"
        "\t\trenderModelInfo = { model = \"models/props/arcademine.lwo\"; }\n"
        "\t\tphysicsAttributes = \"barrels_arcade\";\n"
        "\t\tdamageComponentDecl = \"barrel/arcade_score_bonus\";\n"
        "\t\tsound_loop = \"play_arcademine_idle\";\n"
        "\t\tattachments = {\n"
        "\t\t\tnum = 1;\n"
        "\t\t\titem[0] = { renderModel = \"models/props/arcademine_cap.lwo\"; }\n"
        "\t\t}\n"
        "\t}\n"
        "}\n";
    static const char mine_breakable[] =
        "{\n"
        "\tedit = {\n"
        "\t\texplodeDamage = \"damage/barrel/arcade_score_barrel\";\n"
        "\t\tsmokeParticle = \"particles/arcade_smoke\";\n"
        "\t\tactivationSound = \"play_arcademine_arm\";\n"
        "\t}\n"
        "}\n";
    static const char mine_attribs[] = "{\n\tedit = { sound_bounce = \"play_arcademine_idle\"; }\n}\n";
    static const char mine_damage[] = "{\n\tedit = { maxDamage = 200; }\n}\n";
    static const char mine_particle[] =
        "{\n"
        "\tedit = {\n"
        "\t\tstages = {\n"
        "\t\t\titem[0] = {\n"
        "\t\t\t\tsystemProperties = {\n"
        "\t\t\t\t\tstaticData = \"models/effects/particles/orbital_portal_door_rectang_horizont_1_02_max.lwo\";\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        "}\n";
    static const char pickup_def[] =
        "{\n"
        "\tclass = \"idProp2\";\n"
        "\tedit = {\n"
        "\t\tuseableComponentDecl = \"arcade_score_bonus\";\n"
        "\t\tthinkComponentDecl = \"pickup_rotate_bob\";\n"
        "\t}\n"
        "}\n";
    static const char arcade_use[] =
        "{\n\tedit = { arcadeModeScoreBonusHazard = \"envhazard/barrels/arcade_score_bonus\"; }\n}\n";
    static const char rotate_think[] = "{\n\tedit = {}\n}\n";
    static const unsigned char stub_bin[] = "STUB-BINARY-PAYLOAD";
    sh_mb_stock_ptr *ptrs = NULL;
    size_t pcount = 0;
    char *why = NULL;
    char folder[MAX_PATH];
    sh_mb_bundle b;

    g_wm_count = 0;
    wm_add_entry("generated/decls/entitydef/envhazard/barrels/arcade_score_bonus.decl",
                 mine_def, sizeof mine_def - 1, "gameresources");
    wm_add_entry("generated/decls/propbreakable/barrel/arcade_score_bonus.decl",
                 mine_breakable, sizeof mine_breakable - 1, "gameresources");
    wm_add_entry("generated/decls/propattribs/barrels_arcade.decl",
                 mine_attribs, sizeof mine_attribs - 1, "gameresources");
    wm_add_entry("generated/decls/damage/damage/barrel/arcade_score_barrel.decl",
                 mine_damage, sizeof mine_damage - 1, "gameresources");
    wm_add_entry("generated/decls/particle/particles/arcade_smoke.decl",
                 mine_particle, sizeof mine_particle - 1, "gameresources");
    wm_add_entry("generated/models/effects/particles/orbital_portal_door_rectang_ho/rizont_1_02_max.pmodel",
                 stub_bin, sizeof stub_bin - 1, "gameresources");
    wm_add_entry("cooked/model/models/props/arcademine.bmodel",
                 stub_bin, sizeof stub_bin - 1, "gameresources");
    wm_add_entry("generated/cm/models/props/arcademine.bcm",
                 stub_bin, sizeof stub_bin - 1, "gameresources");
    wm_add_entry("cooked/model/models/props/arcademine_cap.bmodel",
                 stub_bin, sizeof stub_bin - 1, "gameresources");
    wm_add_entry("generated/cm/models/props/arcademine_cap.bcm",
                 stub_bin, sizeof stub_bin - 1, "gameresources");
    wm_add_entry("generated/decls/entitydef/prop/pickup/arcade_score_bonus.decl",
                 pickup_def, sizeof pickup_def - 1, "gameresources");
    wm_add_entry("generated/decls/proparcademode/arcade_score_bonus.decl",
                 arcade_use, sizeof arcade_use - 1, "gameresources");
    wm_add_entry("generated/decls/propcooprotatebob/pickup_rotate_bob.decl",
                 rotate_think, sizeof rotate_think - 1, "gameresources");
    wm_add_entry("maps/game/mp/mp_basin/mp_basin/func_dynamic_1201.bmodel",
                 stub_bin, sizeof stub_bin - 1, "gameresources");
    wm_add_entry("maps/game/mp/mp_basin/mp_basin/func_dynamic_1201.bcm",
                 stub_bin, sizeof stub_bin - 1, "gameresources");

    sh_mb_set_stock_ops(&rc_ops);

    /* 1) Stock closure on prop/pickup/arcade_score_bonus pulls propArcadeMode, propCoopRotateBob, and the
     *    linked envhazard/barrels/arcade_score_bonus chain (propBreakable, propAttribs, damage, particle,
     *    30-char split .pmodel, attachment model, and .bcm collision meshes). */
    CHECK(sh_mb_stock_closure("prop/pickup/arcade_score_bonus", &ptrs, &pcount, &why));
    if (why) fprintf(stderr, "  arcade_score_bonus closure failed: %s\n", why);
    CHECK(pcount == 13);
    CHECK(stock_ptrs_have(ptrs, pcount, "generated/decls/entitydef/prop/pickup/arcade_score_bonus.decl"));
    CHECK(stock_ptrs_have(ptrs, pcount, "generated/decls/proparcademode/arcade_score_bonus.decl"));
    CHECK(stock_ptrs_have(ptrs, pcount, "generated/decls/propcooprotatebob/pickup_rotate_bob.decl"));
    CHECK(stock_ptrs_have(ptrs, pcount, "generated/decls/entitydef/envhazard/barrels/arcade_score_bonus.decl"));
    CHECK(stock_ptrs_have(ptrs, pcount, "generated/decls/propbreakable/barrel/arcade_score_bonus.decl"));
    CHECK(stock_ptrs_have(ptrs, pcount, "generated/decls/propattribs/barrels_arcade.decl"));
    CHECK(stock_ptrs_have(ptrs, pcount, "generated/decls/damage/damage/barrel/arcade_score_barrel.decl"));
    CHECK(stock_ptrs_have(ptrs, pcount, "generated/decls/particle/particles/arcade_smoke.decl"));
    CHECK(stock_ptrs_have(ptrs, pcount,
          "generated/models/effects/particles/orbital_portal_door_rectang_ho/rizont_1_02_max.pmodel"));
    CHECK(stock_ptrs_have(ptrs, pcount, "cooked/model/models/props/arcademine.bmodel"));
    CHECK(stock_ptrs_have(ptrs, pcount, "generated/cm/models/props/arcademine.bcm"));
    CHECK(stock_ptrs_have(ptrs, pcount, "cooked/model/models/props/arcademine_cap.bmodel"));
    CHECK(stock_ptrs_have(ptrs, pcount, "generated/cm/models/props/arcademine_cap.bcm"));
    sh_mb_stock_ptrs_free(ptrs, pcount);
    free(why);
    why = NULL;

    /* 2) Direct Asset-Browser static .lwo and maps/.../*.bmodel brush-model placement pull sibling .bcm files,
     *    and inline Entity State component names resolve via mb_stock_probe_types. */
    CHECK(sh_mb_stock_closure("models/props/arcademine.lwo", &ptrs, &pcount, &why));
    CHECK(pcount == 2 &&
          stock_ptrs_have(ptrs, pcount, "cooked/model/models/props/arcademine.bmodel") &&
          stock_ptrs_have(ptrs, pcount, "generated/cm/models/props/arcademine.bcm"));
    sh_mb_stock_ptrs_free(ptrs, pcount);
    free(why);
    why = NULL;

    CHECK(sh_mb_stock_closure("maps/game/mp/mp_basin/mp_basin/func_dynamic_1201.bmodel", &ptrs, &pcount, &why));
    CHECK(pcount == 2 &&
          stock_ptrs_have(ptrs, pcount, "maps/game/mp/mp_basin/mp_basin/func_dynamic_1201.bmodel") &&
          stock_ptrs_have(ptrs, pcount, "maps/game/mp/mp_basin/mp_basin/func_dynamic_1201.bcm"));
    sh_mb_stock_ptrs_free(ptrs, pcount);
    free(why);
    why = NULL;

    CHECK(sh_mb_stock_closure("barrel/arcade_score_bonus", &ptrs, &pcount, &why));
    CHECK(pcount == 4 &&
          stock_ptrs_have(ptrs, pcount, "generated/decls/propbreakable/barrel/arcade_score_bonus.decl") &&
          stock_ptrs_have(ptrs, pcount, "generated/decls/damage/damage/barrel/arcade_score_barrel.decl") &&
          stock_ptrs_have(ptrs, pcount, "generated/decls/particle/particles/arcade_smoke.decl"));
    sh_mb_stock_ptrs_free(ptrs, pcount);
    free(why);
    why = NULL;

    /* 3) Mod build inheriting envhazard/barrels/arcade_score_bonus + multi-type projectileDef -> projectile +
     *    custom maps/.../*.bcm clipModelInfo: pulls campaign closure and auto-registers skipped Wwise banks
     *    from sound_loop and activationSound. */
    sh_mb_set_bank_need(rc_bank_need);
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\rc_closure_mod", tmp);
    mt_write(folder, "mod.json", "{\"name\": \"Reflected Closure Mod\"}");
    mt_write(folder, "decls\\projectile\\bolt.decl", "{\n\tedit = {}\n}\n");
    mt_write(folder, "entities\\custom_mine.decl",
             "{\n"
             "\tinherit = \"envhazard/barrels/arcade_score_bonus\";\n"
             "\tedit = {\n"
             "\t\tprojectileDef = \"mods/rcclos01/bolt\";\n"
             "\t\tclipModelInfo = {\n"
             "\t\t\ttype = \"CLIPMODEL_CUSTOM\";\n"
             "\t\t\tclipModelName = \"maps/game/mp/mp_basin/mp_basin/func_dynamic_1201.bcm\";\n"
             "\t\t}\n"
             "\t}\n"
             "}\n");
    CHECK(sh_mb_build(folder, "rcclos01", &rc_resolver, &b));
    if (b.errors) fprintf(stderr, "  rc_closure_mod refused: %s\n", sh_mb_first_cause(&b));
    CHECK(b.errors == 0 && b.needs.unresolved == 0);
    CHECK(find_file(&b, "generated/decls/propbreakable/barrel/arcade_score_bonus.decl") != NULL);
    CHECK(find_file(&b, "generated/decls/propattribs/barrels_arcade.decl") != NULL);
    CHECK(find_file(&b, "maps/game/mp/mp_basin/mp_basin/func_dynamic_1201.bcm") != NULL);
    CHECK(b.registries && strstr(b.registries, "\"banks\":[\"amb_arcade_sp\",\"props_arcade_sp\"]") != NULL);
    sh_mb_free(&b);

    /* 4) Cross-archive bridge: a campaign entityDef ("gameresources") referencing a shared md6Def
     *    ("snap_gameresources") that still names a stripped campaign-only clip ("gameresources") closes
     *    over the campaign clip without adding the shared snap_gameresources md6Def to the manifest. */
    {
        static const char camp_demon[] =
            "{\n\tedit = { renderModelInfo = { model = \"zion/monsters/shared_boss.md6\"; } }\n}\n";
        static const char snap_md6[] =
            "{\n"
            "\tinit { mesh \"md6/monsters/shared_boss.md6mesh\" }\n"
            "\taliases {\n"
            "\t\talias {\n"
            "\t\t\tname \"pain/twitch/gut\"\n"
            "\t\t\tanim \"md6/monsters/pain/twitch/additive/gut.md6anim\"\n"
            "\t\t}\n"
            "\t}\n"
            "}\n";
        wm_add_entry("generated/decls/entitydef/ai/demon/shared_boss.decl",
                     camp_demon, sizeof camp_demon - 1, "gameresources");
        wm_add_entry("generated/decls/md6def/zion/monsters/shared_boss.md6.decl",
                     snap_md6, sizeof snap_md6 - 1, "snap_gameresources");
        wm_add_entry("generated/basemodel/md6/monsters/shared_boss.bmd6model",
                     stub_bin, sizeof stub_bin - 1, "snap_gameresources");
        wm_add_entry("cooked/anim/md6/monsters/pain/twitch/additive/gut.bmd6anim",
                     stub_bin, sizeof stub_bin - 1, "gameresources");

        wm_add_entry("generated/decls/entitydef/coop/pickup/test_native.decl",
                     camp_demon, sizeof camp_demon - 1, "snap_gameresources");
        CHECK(sh_mb_stock_closure("coop/pickup/test_native", &ptrs, &pcount, &why));
        CHECK(!pcount && !ptrs && !why);

        /* Native trigger editorVars use a material from gameresources. Selecting the material as an asset
         * still needs it, while placing the ordinary trigger needs no campaign unit. */
        static const char trigger_def[] = "{\n editorVars { material = \"textures/common/trigger\"; }\n}\n";
        static const char trigger_mat[] = "generated/decls/material/textures/common/trigger.decl";
        wm_add_entry("generated/decls/entitydef/snapmaps/triggers/box/box.decl",
                     trigger_def, sizeof trigger_def - 1, "snap_gameresources");
        wm_add_entry(trigger_mat, "{}", 2, "gameresources");
        CHECK(sh_mb_stock_closure("snapmaps/triggers/box/box", &ptrs, &pcount, &why));
        CHECK(!pcount && !ptrs && !why);
        CHECK(sh_mb_stock_closure("textures/common/trigger", &ptrs, &pcount, &why));
        CHECK(pcount == 1 && stock_ptrs_have(ptrs, pcount, trigger_mat) && !why);
        sh_mb_stock_ptrs_free(ptrs, pcount);

        CHECK(sh_mb_stock_closure("ai/demon/shared_boss", &ptrs, &pcount, &why));
        CHECK(pcount == 2 &&
              stock_ptrs_have(ptrs, pcount, "generated/decls/entitydef/ai/demon/shared_boss.decl") &&
              stock_ptrs_have(ptrs, pcount, "cooked/anim/md6/monsters/pain/twitch/additive/gut.bmd6anim") &&
              !stock_ptrs_have(ptrs, pcount, "generated/decls/md6def/zion/monsters/shared_boss.md6.decl"));
        sh_mb_stock_ptrs_free(ptrs, pcount);
        free(why);
        why = NULL;
    }

    /* 5) Campaign material register-expression curve tables (c4flickertable[time * 2]) and campaign
     *    renderProg ($doublehelixcolor) close over gameresources-only tables and renderParms while
     *    skipping snap_gameresources ones. */
    {
        static const char c4_mat[] =
            "{\n"
            "\tprogram doublehelix\n"
            "\tred c4flickertable[ time * 2.0 ] * snaptable[ time ]\n"
            "}\n";
        static const char dh_prog[] =
            "{\n"
            "\tparms { $doublehelixcolor $snapparm }\n"
            "}\n";
        static const char c4_tab[] = "{ { 0, 1, 0, 1 } }\n";
        static const char dh_parm[] = "{ Vec4 }\n";
        wm_add_entry("generated/decls/material/models/weapons/c4/c4_armed.decl",
                     c4_mat, sizeof c4_mat - 1, "gameresources");
        wm_add_entry("generated/decls/table/c4flickertable.decl",
                     c4_tab, sizeof c4_tab - 1, "gameresources");
        wm_add_entry("generated/decls/table/snaptable.decl",
                     c4_tab, sizeof c4_tab - 1, "snap_gameresources");
        wm_add_entry("generated/decls/renderprog/doublehelix.decl",
                     dh_prog, sizeof dh_prog - 1, "gameresources");
        wm_add_entry("generated/renderprogs/doublehelix_pc_vulkan.bin",
                     stub_bin, sizeof stub_bin - 1, "gameresources");
        wm_add_entry("generated/renderprogs/permutations/doublehelix_0000000000000001.decl",
                     "{}\n", 3, "gameresources");
        wm_add_entry("generated/renderprogs/permutations/doublehelix_0000000000000001_pc_vulkan.bin",
                     stub_bin, sizeof stub_bin - 1, "gameresources");
        wm_add_entry("generated/decls/renderparm/doublehelixcolor.decl",
                     dh_parm, sizeof dh_parm - 1, "gameresources");
        wm_add_entry("generated/decls/renderparm/snapparm.decl",
                     dh_parm, sizeof dh_parm - 1, "snap_gameresources");

        CHECK(sh_mb_stock_closure("models/weapons/c4/c4_armed", &ptrs, &pcount, &why));
        if (why) fprintf(stderr, "  c4_armed closure failed: %s\n", why);
        CHECK(stock_ptrs_have(ptrs, pcount, "generated/decls/material/models/weapons/c4/c4_armed.decl") &&
              stock_ptrs_have(ptrs, pcount, "generated/decls/table/c4flickertable.decl") &&
              !stock_ptrs_have(ptrs, pcount, "generated/decls/table/snaptable.decl") &&
              stock_ptrs_have(ptrs, pcount, "generated/decls/renderprog/doublehelix.decl") &&
              stock_ptrs_have(ptrs, pcount, "generated/decls/renderparm/doublehelixcolor.decl") &&
              !stock_ptrs_have(ptrs, pcount, "generated/decls/renderparm/snapparm.decl"));
        sh_mb_stock_ptrs_free(ptrs, pcount);
        free(why);
        why = NULL;
    }

    /* 6) Shipped DOOM 2016 stock particle materials using unquoted slash-named stageProgram /
     *    blendProgram tokens (gpuparticle/add, particle/distortion, particle/liquiddistort)
     *    compose cleanly inside a zzstock0 stock composition without tripping authored-mod
     *    bare-program quoting rules. */
    {
        static const char snow_mat[] =
            "{\n"
            "\tsort postProcess\n"
            "\t{\n"
            "\t\tblend add\n"
            "\t\tstageProgram gpuparticle/add\n"
            "\t\ttransmap textures/effects/particles/snow_flake.tga\n"
            "\t}\n"
            "}\n";
        static const char splash_mat[] =
            "{\n"
            "\t{\n"
            "\t\tstageprogram particle/liquidblend\n"
            "\t\tblendprogram particle/liquiddistort\n"
            "\t}\n"
            "}\n";
        static const char gp_prog[] = "{\n\tparms {}\n}\n";
        char comp_dir[MAX_PATH];
        sh_mb_bundle cb;
        wm_add_entry("generated/decls/material/textures/effects/particles/gpu_snow2.decl",
                     snow_mat, sizeof snow_mat - 1, "gameresources");
        wm_add_entry("generated/decls/material/textures/effects/particles/liquid/splash.decl",
                     splash_mat, sizeof splash_mat - 1, "gameresources");
        wm_add_entry("generated/image/textures/effects/particles/snow_flake.bimage",
                     stub_bin, sizeof stub_bin - 1, "gameresources");
        wm_add_entry("generated/decls/renderprog/gpuparticle/add.decl",
                     gp_prog, sizeof gp_prog - 1, "snap_gameresources");
        wm_add_entry("generated/decls/renderprog/particle/liquidblend.decl",
                     gp_prog, sizeof gp_prog - 1, "snap_gameresources");
        wm_add_entry("generated/decls/renderprog/particle/liquiddistort.decl",
                     gp_prog, sizeof gp_prog - 1, "snap_gameresources");

        CHECK(sh_mb_stock_closure("textures/effects/particles/gpu_snow2", &ptrs, &pcount, &why));
        if (why) fprintf(stderr, "  gpu_snow2 stock closure failed: %s\n", why);
        CHECK(stock_ptrs_have(ptrs, pcount, "generated/decls/material/textures/effects/particles/gpu_snow2.decl"));
        sh_mb_stock_ptrs_free(ptrs, pcount);
        free(why);
        why = NULL;

        _snprintf_s(comp_dir, sizeof comp_dir, _TRUNCATE, "%s\\stock-gpu-snow", tmp);
        CreateDirectoryA(comp_dir, NULL);
        mt_write(comp_dir, "mod.json",
                 "{\"name\":\"DOOM campaign content\",\"snapmap-plus\":{\"format\":2,\"salt\":\"zzstock0\"}}");
        rp_put(comp_dir, "native/generated/decls/material/textures/effects/particles/gpu_snow2.decl",
               snow_mat, sizeof snow_mat - 1);
        rp_put(comp_dir, "native/generated/decls/material/textures/effects/particles/liquid/splash.decl",
               splash_mat, sizeof splash_mat - 1);
        rp_put(comp_dir, "native/generated/image/textures/effects/particles/snow_flake.bimage",
               stub_bin, sizeof stub_bin - 1);
        CHECK(sh_mb_build_module_composition(comp_dir, "zzstock0", &rc_resolver, &cb, NULL));
        if (cb.errors) fprintf(stderr, "  zzstock0 gpu_snow2 composition refused: %s\n", sh_mb_first_cause(&cb));
        CHECK(cb.errors == 0 && cb.validated);
        sh_mb_free(&cb);
    }

    sh_mb_set_bank_need(NULL);
    sh_mb_set_stock_ops(NULL);
    g_wm_count = 0;
}

int main(int argc, char **argv)
{
    char tmp[MAX_PATH];
    const char *fixture = argc > 1 ? argv[1] : "fixtures\\mods\\alexrimp";
    int write_golden = argc > 2 && !strcmp(argv[2], "--write-golden");
    char full[MAX_PATH];
    if (!GetFullPathNameA(fixture, sizeof full, full, NULL)) return 2;
    if (!mt_temp_dir("modbundle", tmp, sizeof tmp)) { fprintf(stderr, "no temp dir\n"); return 2; }
    test_sha();
    test_names();
    test_editor_time();
    test_logical_names();
    test_need_requests();
    test_scan();
    test_fixture(full, tmp, write_golden);
    test_built_and_failed(full, tmp);
    test_modjson(full, tmp);
    test_identity(full, tmp);
    test_record(tmp);
    test_record_read_failure(tmp);
    test_refusals(full, tmp);
    test_classes(full, tmp);
    test_native_and_spelled(tmp);
    test_editor_effect_and_material(tmp);
    test_pickup_references(tmp);
    test_rekey();
    test_registries(full, tmp);
    test_rumble(full, tmp);
    test_bare_hyphen(full, tmp);
    test_renderprogs(tmp);
    test_file_cache(full, tmp);
    test_respelled_models_and_hs_recovery(tmp);
    test_world_bmodel_and_map_mega_materials(tmp);
    test_reflected_campaign_closure_and_sound_banks(tmp);
    mt_remove_tree(tmp);
    if (failures) { fprintf(stderr, "modbundle_test: %d failure(s)\n", failures); return 1; }
    printf("modbundle_test: hashes, canonical form, logical names, needs, %d refusal/acceptance cases, built, failed blocks, "
           "identity, mod.json round trip, tree hash and product record pass\n", g_case);
    return 0;
}
