/* asset_stage_gameplay_test.c -- the Asset Workbench "gameplay" stage's `analyze` action: table curves, both decl
 * spellings, inherit chains (found, missing, looping), family stats with their inherited source, derived stats
 * that follow weapon -> ammo -> projectile -> damage, item lists, Related assets verified against the catalog,
 * and a SnapMap tile's property sheet IDs resolved through inherit. Synthetic containers are written to a
 * temporary base folder; with doom=<game dir> real installed decls of each family are analyzed too (read-only).
 * dump=<kind>:<name> prints one analysis from the installed archives. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/backend/imgpreview.c"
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

/* ---- fixture writers (the .pindex row layout imgpreview reads) ---- */

typedef struct { const char *type, *name; const char *text; size_t len; } fixture;

static void put_le32(unsigned char *p, unsigned v)
{ p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24); }
static void put_be32(unsigned char *p, unsigned v)
{ p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16); p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v; }
static void put_be64(unsigned char *p, unsigned long long v)
{ for (int i = 7; i >= 0; --i) { p[i] = (unsigned char)v; v >>= 8; } }

static unsigned char g_index[64 * 1024], g_res[64 * 1024];

static int write_file(const wchar_t *leaf, const void *bytes, size_t n)
{
    wchar_t p[MAX_PATH];
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base\\%ls", g_root, leaf);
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
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base\\%ls", g_root, leaf);
    DeleteFileW(p);
}

/* One container: every fixture's bytes in <stem>.resources, rows in <stem>.<ext>. */
static void write_container(const wchar_t *stem, const wchar_t *ext, const fixture *rows, int n)
{
    wchar_t leaf[64];
    size_t r = 0, o = 0x28;
    memset(g_index, 0, sizeof g_index);
    g_index[0] = 0x05; memcpy(g_index + 1, "SER", 3);
    put_be32(g_index + 0x20, (unsigned)n);
    for (int i = 0; i < n; ++i) {
        size_t len = rows[i].len ? rows[i].len : strlen(rows[i].text);
        unsigned long long at = r;
        CHECK(r + len <= sizeof g_res);
        memcpy(g_res + r, rows[i].text, len);
        r += len;
        const char *f[3] = { rows[i].type, rows[i].name, "payload/path" };
        for (int k = 0; k < 3; ++k) {
            unsigned l = (unsigned)strlen(f[k]);
            put_le32(g_index + o, l); o += 4;
            memcpy(g_index + o, f[k], l); o += l;
        }
        put_be64(g_index + o, at);
        put_be32(g_index + o + 8, (unsigned)len);
        put_be32(g_index + o + 12, (unsigned)len);
        g_index[o + 20] = 0;
        o += (i + 1 < n) ? 25 : 21;
    }
    _snwprintf_s(leaf, 64, _TRUNCATE, L"%ls.resources", stem);
    CHECK(write_file(leaf, g_res, r));
    _snwprintf_s(leaf, 64, _TRUNCATE, L"%ls.%ls", stem, ext);
    CHECK(write_file(leaf, g_index, o));
}

static char *slot(int op, int kind, const char *name, const char *stage, const char *action, const char *args, int *ok)
{
    sh_assets_call call;
    memset(&call, 0, sizeof call);
    call.op = op; call.kind = kind; call.name = name; call.stage = stage; call.action = action; call.args = args;
    *ok = sh_assets_slot(NULL, &call);
    return call.out;
}

static char *analyze(int kind, const char *name, int *ok)
{
    return slot(SH_ASSETS_INSPECT, kind, name, "gameplay", "analyze", NULL, ok);
}

/* ---- synthetic decls ---- */

static const char WEAPON[] =
    "{\n"
    "\tinherit = \"weapon/test/base\";\n"
    "\t// a line comment with = and { braces }\n"
    "\tedit = {\n"
    "\t\tdisplayName = \"#str_test_shotgun\";\n"
    "\t\tinitialAmmoDecl = \"ammo/test/shells\";\n"
    "\t\tvalidAmmoClips = {\n"
    "\t\t\tnum = 2;\n"
    "\t\t\titem[0] = { validAmmoDecl = \"ammo/test/shells\"; clipSize = 8; }\n"
    "\t\t\titem[1] = { validAmmoDecl = \"ammo/test/absent\"; clipSize = 4; }\n"
    "\t\t}\n"
    "\t\t/* a block comment */ reticle = \"reticle/shotgun\";\n"
    "\t\thandsModelMD6 = \"models/weapons/shotgun.md6\";\n"
    "\t\tweaponFX = \"fx/shotgun_muzzle\";\n"
    "\t\tweaponSelectionGroup = \"WEAPONSELECTIONGROUP_SHOTGUN\";\n"
    "\t\tkickback = ( 1 2 3 );\n"
    "\t}\n"
    "}\n";
static const char WEAPON_BASE[] =
    "{ edit = { firingInterval = 900; triggerMode = \"TRIGGER_MODE_AUTO\"; spreadParams = { spread = 6.5; }"
    " weaponFX = \"fx/base_muzzle\"; } }";
static const char AMMO[] = "{ edit = { maxCount = 50; count = 20; projectileDecl = \"projectile/test/pellet\"; } }";
static const char PROJECTILE[] =
    "{ edit = { damageDecl = \"damage/test/pellet\"; splashDamageDecl = \"damage/test/splash\";"
    " notHitscanInfo = { speed = 3000; } } }";
static const char DAMAGE[] = "{ edit = { damageParms = { minDamage = 5; maxDamage = 10; radius = 32; } } }";
static const char SPLASH[] = "{ inherit = \"damage/test/pellet\"; edit = { damageParms = { maxDamage = 40; } } }";
static const char LOOP_A[] = "{ inherit = \"damage/test/loop_b\"; edit = { damageParms = { minDamage = 1; } } }";
static const char LOOP_B[] = "{ inherit = \"damage/test/loop_a\"; }";
static const char ORPHAN[] = "{ inherit = \"damage/test/gone\"; edit = { damageParms = { maxDamage = 7; } } }";
static const char TABLE_KEYED[] = "{ clamp snap min 0 max 1 left 0 right 1 {0:0, 0.5:1, 1:0.25} }";
static const char TABLE_SPLINE[] = "{ spline clamp min 0.25 max 1 {0.5, 1, 0.75} }";
static const char TABLE_PLAIN[] = "{ { 0, 1 } }";
static const char TABLE_EMPTY[] = "{ min 0 max 1 left 0 right 1 { } }";
static const char BREAKABLE[] =
    "{\n\tmodel\tmodels/fx/plane.lwo\n\tbouncyness\t0.4\n\tgravity\t0 0 -750.0\n"
    "\ttrail {\n\t\tparticleTrail\tparticles/smoke\n\t}\n}\n";
static const char SNAP[] =
    "{\n\tinherit = \"snap/door_base\";\n\tedit = {\n"
    "\t\tdisplayNameTag = \"#str_door\";\n\t\tentityDef = \"ent/door\";\n"
    "\t\tpreviewImage = \"textures/door_icon\";\n"
    "\t\tinputs = { num = 1; item[0] = \"open\"; }\n"
    "\t}\n}\n";
static const char SNAP_BASE[] =
    "{ edit = { categoryNameTag = \"#str_cat_doors\"; propertySheets = { num = 2;"
    " item[0] = { titleTag = \"#str_general\"; properties = { num = 2;"
    " item[0] = { path = \"locked\"; inspector = \"bool\"; } item[1] = { path = \"speed\"; } } }"
    " item[1] = { properties = { num = 1; item[0] = { path = \"color\"; } } } } } }";
static const char ENTITY[] = "{ class = \"idMover\"; edit = { renderModelInfo = { model = \"models/fx/plane.lwo\"; } } }";
static const char ENCOUNTER[] =
    "{ edit = { displayStringId = \"#str_imps\"; memberList = { num = 2;"
    " item[0] = { memberType = \"AI_IMP\"; numToSpawn = 3; }"
    " item[1] = { memberType = \"AI_ZOMBIE\"; numToSpawn = 2; maxNumActive = 1; } } } }";
static const char FSM[] =
    "{ edit = { layers = { layer = \"imp_combat\"; }"
    " subGraphs = { subGraph = { object = { object = { name = \"FSM_one\"; } }"
    " nodes = { node = { object = { object = { name = \"a\"; } } } node = { object = { object = { name = \"b\"; } } } } }"
    " subGraph = { object = { object = { name = \"FSM_two\"; } }"
    " nodes = { node = { object = { object = { name = \"c\"; } } } } } } } }";
static const char BINARY[] = "{\x01\x00\x02}";
static const char BINARY_RICH[] =
    "BMDC\x00\x00\x00\x01"
    "fx/shotgun_muzzle\x00\x00\x00"
    "models/fx/plane.lwo\x00"
    "binary_tag_string\x00\x00\x00\x00\x00\x00\x00\x00"
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

static const fixture g_snap[] = {
    { "weapon", "weapon/test/shotgun", WEAPON, 0 },
    { "weapon", "weapon/test/base", WEAPON_BASE, 0 },
    { "ammo", "ammo/test/shells", AMMO, 0 },
    { "projectile", "projectile/test/pellet", PROJECTILE, 0 },
    { "damage", "damage/test/pellet", DAMAGE, 0 },
    { "damage", "damage/test/splash", SPLASH, 0 },
    { "damage", "damage/test/loop_a", LOOP_A, 0 },
    { "damage", "damage/test/loop_b", LOOP_B, 0 },
    { "damage", "damage/test/orphan", ORPHAN, 0 },
    { "table", "tables/keyed", TABLE_KEYED, 0 },
    { "table", "tables/spline", TABLE_SPLINE, 0 },
    { "table", "tables/plain", TABLE_PLAIN, 0 },
    { "table", "tables/empty", TABLE_EMPTY, 0 },
    { "breakable", "breakable/test/shell", BREAKABLE, 0 },
    { "snapEditorEntityDef", "snap/door", SNAP, 0 },
    { "snapEditorEntityDef", "snap/door_base", SNAP_BASE, 0 },
    { "entityDef", "ent/door", ENTITY, 0 },
    { "entityDef", "ent/mine",
      "{\n\tclass = \"idArcadeScoreBonus\";\n\tedit = {\n\t\thideRenderModel = true;\n"
      "\t\trenderModelInfo = { model = \"models/fx/plane.lwo\"; }\n"
      "\t\tattachments = { num = 1; item[0] = { renderModel = \"models/weapons/shotgun.md6\"; } }\n\t}\n}\n", 0 },
    { "entityDef", "ent/world", "{\n\tclass = \"idWorldspawn\";\n}\n", 0 },
    { "snapAIEncounter", "enc/imps", ENCOUNTER, 0 },
    { "aiFSMManager", "states/test", FSM, 0 },
    { "weapon", "weapon/test/binary", BINARY, sizeof BINARY - 1 },
    { "weapon", "weapon/test/binary_rich", BINARY_RICH, sizeof BINARY_RICH - 1 },
    { "weaponReticle", "reticle/shotgun", "x", 0 },
    { "md6Def", "models/weapons/shotgun.md6", "x", 0 },
    { "fx", "fx/shotgun_muzzle", "x", 0 },
    { "fx", "fx/base_muzzle", "x", 0 },
    { "model", "models/fx/plane.lwo", "x", 0 },
    { "particle", "particles/smoke", "x", 0 },
    { "material", "textures/door_icon", "x", 0 }
};
static const fixture g_camp[] = {
    { "material", "textures/campaign_only", "x", 0 }
};

static void write_fixtures(void)
{
    wchar_t p[MAX_PATH];
    sh_imgpreview_shutdown();
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base", g_root);
    CreateDirectoryW(p, NULL);
    write_container(L"snap_gameresources", L"index", g_snap, (int)(sizeof g_snap / sizeof g_snap[0]));
    write_container(L"gameresources", L"index", g_camp, (int)(sizeof g_camp / sizeof g_camp[0]));
}

static void remove_fixtures(void)
{
    wchar_t p[MAX_PATH];
    sh_imgpreview_shutdown();
    remove_file(L"snap_gameresources.resources");
    remove_file(L"snap_gameresources.index");
    remove_file(L"gameresources.resources");
    remove_file(L"gameresources.index");
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base", g_root);
    RemoveDirectoryW(p);
    RemoveDirectoryW(g_root);
}

/* `needle` occurs in `hay` before `after` does (both present). */
static int before(const char *hay, const char *needle, const char *after)
{
    const char *a = hay ? strstr(hay, needle) : NULL, *b = hay ? strstr(hay, after) : NULL;
    return a && b && a < b;
}

static void check_stages_list(void)
{
    int ok = 0;
    char *out = slot(SH_ASSETS_STAGES, 0, NULL, NULL, NULL, NULL, &ok);
    CHECK(ok && out && strstr(out, "{\"id\":\"gameplay\",\"actions\":[\"analyze\",\"placement\"]}"));
    sh_iface_text_free(out);

    out = slot(SH_ASSETS_INSPECT, SH_ASSET_ENTITYDEF, "ent/mine", "gameplay", "placement", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"className\":\"idArcadeScoreBonus\"") &&
          strstr(out, "\"model\":\"models/weapons/shotgun.md6\"") &&
          strstr(out, "\"placeable\":true"));
    sh_iface_text_free(out);

    out = analyze(SH_ASSET_ENTITYDEF, "ent/mine", &ok);
    CHECK(ok && out && strstr(out, "\"entityPlacement\":{\"className\":\"idArcadeScoreBonus\","
                                   "\"model\":\"models/weapons/shotgun.md6\",\"placeable\":true}"));
    sh_iface_text_free(out);

    out = slot(SH_ASSETS_INSPECT, SH_ASSET_ENTITYDEF, "ent/world", "gameplay", "placement", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"className\":\"idWorldspawn\"") && strstr(out, "\"placeable\":false"));
    sh_iface_text_free(out);
}

static void check_tables(void)
{
    int ok = 0;
    char *out = analyze(SH_ASSET_TABLE, "tables/keyed", &ok);
    CHECK(ok && out);
    CHECK(out && strstr(out, "\"dialect\":\"table\"") && strstr(out, "\"form\":\"keyed\""));
    CHECK(out && strstr(out, "\"clamp\":true") && strstr(out, "\"snap\":true") && strstr(out, "\"spline\":false"));
    CHECK(out && strstr(out, "\"min\":0,\"max\":1,\"left\":0,\"right\":1"));
    CHECK(out && strstr(out, "\"count\":3,\"vmin\":0,\"vmax\":1"));
    CHECK(out && strstr(out, "\"times\":[0,0.5,1]") && strstr(out, "\"values\":[0,1,0.25]"));
    CHECK(out && strstr(out, "\"overridePath\":\"native/generated/decls/table/tables/keyed.decl\""));
    CHECK(out && !strstr(out, "\"stats\""));
    sh_iface_text_free(out);

    out = analyze(SH_ASSET_TABLE, "tables/spline", &ok);
    CHECK(ok && out && strstr(out, "\"form\":\"plain\"") && strstr(out, "\"spline\":true") && strstr(out, "\"clamp\":true"));
    CHECK(out && strstr(out, "\"min\":0.25,\"max\":1,\"count\":3") && !strstr(out, "\"left\"") && !strstr(out, "\"times\""));
    CHECK(out && strstr(out, "\"values\":[0.5,1,0.75]") && strstr(out, "\"vmin\":0.5,\"vmax\":1"));
    sh_iface_text_free(out);

    out = analyze(SH_ASSET_TABLE, "tables/plain", &ok);
    CHECK(ok && out && strstr(out, "\"form\":\"plain\"") && strstr(out, "\"values\":[0,1]") && strstr(out, "\"clamp\":false"));
    sh_iface_text_free(out);

    out = analyze(SH_ASSET_TABLE, "tables/empty", &ok);
    CHECK(ok && out && strstr(out, "\"form\":\"empty\"") && strstr(out, "\"count\":0") && strstr(out, "\"values\":[]"));
    sh_iface_text_free(out);
}

static void check_weapon(void)
{
    int ok = 0;
    char *out = analyze(SH_ASSET_WEAPON, "weapon/test/shotgun", &ok);
    CHECK(ok && out);
    if (!out) return;
    CHECK(strstr(out, "\"family\":\"weapon\"") && strstr(out, "\"dialect\":\"assign\""));
    CHECK(strstr(out, "\"inherit\":{\"name\":\"weapon/test/base\",\"found\":true,\"type\":\"weapon\",\"path\":\"weapon/test/base\"}"));
    CHECK(strstr(out, "\"chain\":[\"weapon/test/base\"]"));
    CHECK(strstr(out, "\"overridePath\":\"native/generated/decls/weapon/weapon/test/shotgun.decl\""));
    /* Own stats, then inherited ones carry their source; the comment's text is not a member. */
    CHECK(strstr(out, "{\"label\":\"Display name\",\"key\":\"edit/displayName\",\"value\":\"#str_test_shotgun\"}"));
    CHECK(strstr(out, "{\"label\":\"Fire interval (ms)\",\"key\":\"edit/firingInterval\",\"value\":\"900\",\"from\":\"weapon/test/base\"}"));
    CHECK(strstr(out, "\"key\":\"edit/spreadParams/spread\",\"value\":\"6.5\",\"from\":\"weapon/test/base\""));
    CHECK(strstr(out, "\"key\":\"edit/validAmmoClips/item[0]/clipSize\",\"value\":\"8\""));
    CHECK(strstr(out, "\"value\":\"ammo/test/shells\",\"ref\":{\"type\":\"ammo\",\"path\":\"ammo/test/shells\"}"));
    CHECK(strstr(out, "\"value\":\"reticle/shotgun\",\"ref\":{\"type\":\"icon\",\"path\":\"reticle/shotgun\"}"));
    CHECK(strstr(out, "\"value\":\"models/weapons/shotgun.md6\",\"ref\":{\"type\":\"model\""));
    /* The own weaponFX wins over the parent's. */
    CHECK(strstr(out, "\"key\":\"edit/weaponFX\",\"value\":\"fx/shotgun_muzzle\",\"ref\""));
    CHECK(!strstr(out, "\"comment"));
    /* Derived: ammo -> projectile -> damage, each read from its decl. */
    CHECK(strstr(out, "{\"label\":\"Projectile\",\"key\":\"edit/projectileDecl\",\"value\":\"projectile/test/pellet\""));
    CHECK(strstr(out, "{\"label\":\"Projectile speed\",\"key\":\"edit/notHitscanInfo/speed\",\"value\":\"3000\",\"from\":\"projectile/test/pellet\"}"));
    CHECK(strstr(out, "{\"label\":\"Damage\",\"key\":\"edit/damageDecl\",\"value\":\"5 - 10\",\"from\":\"damage/test/pellet\"}"));
    CHECK(strstr(out, "{\"label\":\"Damage radius\",\"key\":\"edit/damageParms/radius\",\"value\":\"32\""));
    /* Splash inherits minDamage 5 from the pellet and overrides maxDamage. */
    CHECK(strstr(out, "{\"label\":\"Splash damage\",\"key\":\"edit/damageDecl\",\"value\":\"5 - 40\",\"from\":\"damage/test/splash\"}"));
    /* The ammo clip list: both rows, the missing ammo kept as text. */
    CHECK(strstr(out, "\"title\":\"Ammo clips\""));
    CHECK(strstr(out, "\"columns\":[\"Ammo\",\"Clip type\",\"Size\"]"));
    CHECK(strstr(out, "[{\"value\":\"ammo/test/shells\",\"ref\":{\"type\":\"ammo\",\"path\":\"ammo/test/shells\"}},\"\",\"8\"]"));
    CHECK(strstr(out, "[\"ammo/test/absent\",\"\",\"4\"]"));
    CHECK(strstr(out, "\"count\":2,\"truncated\":false"));
    /* Related: verified catalog rows only, the decl's own values first, then the parent's; never the parent
     * through `inherit`, never a missing name or an enum. */
    CHECK(strstr(out, "{\"type\":\"ammo\",\"path\":\"ammo/test/shells\",\"key\":\"edit/initialAmmoDecl\"}"));
    CHECK(strstr(out, "{\"type\":\"icon\",\"path\":\"reticle/shotgun\",\"key\":\"edit/reticle\"}"));
    CHECK(strstr(out, "{\"type\":\"fx\",\"path\":\"fx/base_muzzle\",\"key\":\"edit/weaponFX\",\"from\":\"weapon/test/base\"}"));
    CHECK(before(out, "\"path\":\"fx/shotgun_muzzle\",\"key\"", "\"path\":\"fx/base_muzzle\",\"key\""));
    CHECK(!strstr(out, "ammo/test/absent\",\"key\"") && !strstr(out, "\"path\":\"weapon/test/base\",\"key\""));
    CHECK(!strstr(out, "WEAPONSELECTIONGROUP_SHOTGUN\",\"ref\""));
    CHECK(strstr(out, "\"relatedTruncated\":false"));
    sh_iface_text_free(out);
}

static void check_chains(void)
{
    int ok = 0;
    char *out = analyze(SH_ASSET_DAMAGE, "damage/test/loop_a", &ok);
    CHECK(ok && out && strstr(out, "\"chain\":[\"damage/test/loop_b\"]") && strstr(out, "\"chainLoop\":true"));
    sh_iface_text_free(out);
    out = analyze(SH_ASSET_DAMAGE, "damage/test/orphan", &ok);
    CHECK(ok && out && strstr(out, "\"inherit\":{\"name\":\"damage/test/gone\",\"found\":false}"));
    CHECK(out && strstr(out, "\"chain\":[]") && strstr(out, "\"chainMissing\":\"damage/test/gone\""));
    CHECK(out && strstr(out, "{\"label\":\"Max damage\",\"key\":\"edit/damageParms/maxDamage\",\"value\":\"7\"}"));
    sh_iface_text_free(out);
    out = analyze(SH_ASSET_DAMAGE, "damage/test/pellet", &ok);
    CHECK(ok && out && strstr(out, "\"inherit\":null") && strstr(out, "\"chain\":[]") && strstr(out, "\"stats\":[{\"label\":\"Min damage\""));
    sh_iface_text_free(out);
    /* Binary decls produce structured inspection summaries instead of flat rejections. */
    out = analyze(SH_ASSET_WEAPON, "weapon/test/binary", &ok);
    CHECK(ok && out && strstr(out, "\"dialect\":\"binary\"") && strstr(out, "\"binary\":true"));
    CHECK(out && strstr(out, "\"binaryInfo\":{\"bytes\":5,\"magic\":\"unknown\",\"magicHex\":\"7b 01 00 02 7d\",\"nulCount\":1"));
    CHECK(out && strstr(out, "\"hexBytesShown\":5,\"hexTruncated\":false,\"hexPreview\":\"0000: 7b 01 00 02 7d"));
    sh_iface_text_free(out);
    out = analyze(SH_ASSET_WEAPON, "weapon/test/binary_rich", &ok);
    CHECK(ok && out && strstr(out, "\"dialect\":\"binary\"") && strstr(out, "\"magic\":\"idBinaryModel (BMDC)\""));
    CHECK(out && strstr(out, "\"strings\":[\"BMDC\",\"fx/shotgun_muzzle\",\"models/fx/plane.lwo\",\"binary_tag_string\""));
    CHECK(out && strstr(out, "\"hexBytesShown\":256,\"hexTruncated\":true"));
    CHECK(out && strstr(out, "{\"type\":\"fx\",\"path\":\"fx/shotgun_muzzle\",\"key\":\"binaryString\"}"));
    CHECK(out && strstr(out, "{\"type\":\"model\",\"path\":\"models/fx/plane.lwo\",\"key\":\"binaryString\"}"));
    sh_iface_text_free(out);
    out = analyze(SH_ASSET_WEAPON, "weapon/test/none", &ok);
    CHECK(!ok && out && strcmp(out, "This asset is not in the game's files.") == 0);
    sh_iface_text_free(out);
}

static void check_breakable(void)
{
    int ok = 0;
    char *out = analyze(SH_ASSET_BREAKABLE, "breakable/test/shell", &ok);
    CHECK(ok && out && strstr(out, "\"dialect\":\"line\""));
    CHECK(out && strstr(out, "{\"label\":\"Model\",\"key\":\"model\",\"value\":\"models/fx/plane.lwo\",\"ref\":{\"type\":\"model\",\"path\":\"models/fx/plane.lwo\"}}"));
    CHECK(out && strstr(out, "{\"label\":\"Gravity\",\"key\":\"gravity\",\"value\":\"0 0 -750.0\"}"));
    CHECK(out && strstr(out, "{\"label\":\"Bounciness\",\"key\":\"bouncyness\",\"value\":\"0.4\"}"));
    CHECK(out && strstr(out, "\"key\":\"trail/particleTrail\",\"value\":\"particles/smoke\",\"ref\":{\"type\":\"particle\""));
    sh_iface_text_free(out);
}

static void check_snapdef(void)
{
    int ok = 0;
    char *out = analyze(SH_ASSET_SNAPDEF, "snap/door", &ok);
    CHECK(ok && out);
    if (!out) return;
    CHECK(strstr(out, "\"family\":\"snapDef\""));
    CHECK(strstr(out, "\"value\":\"ent/door\",\"ref\":{\"type\":\"entityDef\",\"path\":\"ent/door\"}"));
    CHECK(strstr(out, "\"key\":\"edit/previewImage\",\"value\":\"textures/door_icon\",\"ref\":{\"type\":\"material\""));
    CHECK(strstr(out, "{\"label\":\"Category\",\"key\":\"edit/categoryNameTag\",\"value\":\"#str_cat_doors\",\"from\":\"snap/door_base\"}"));
    CHECK(strstr(out, "{\"label\":\"Entity class\",\"key\":\"class\",\"value\":\"idMover\",\"from\":\"ent/door\"}"));
    CHECK(strstr(out, "\"title\":\"Inputs\"") && strstr(out, "\"rows\":[[\"open\"]]"));
    /* The sheets the tile inherits, with the editor's own page and property ids. */
    CHECK(strstr(out, "\"sheets\":[{\"id\":\"native/locked\",\"properties\":[\"locked\",\"speed\"]},"
                      "{\"id\":\"native/color\",\"properties\":[\"color\"]}]"));
    CHECK(!strstr(out, "\"sheetsNote\""));
    sh_iface_text_free(out);
    out = analyze(SH_ASSET_SNAPDEF | SH_ASSET_FLAG_SNAPMAP, "snap/door_base", &ok);
    CHECK(ok && out && strstr(out, "\"sheets\":[{\"id\":\"native/locked\""));
    sh_iface_text_free(out);
}

static void check_encounter(void)
{
    int ok = 0;
    char *out = analyze(SH_ASSET_ENCOUNTER, "enc/imps", &ok);
    CHECK(ok && out && strstr(out, "\"family\":\"encounter\""));
    CHECK(out && strstr(out, "{\"label\":\"Members\",\"key\":\"edit/memberList/num\",\"value\":\"2\"}"));
    CHECK(out && strstr(out, "\"columns\":[\"AI type\",\"Spawn\",\"Max active\",\"Archetype\"]"));
    CHECK(out && strstr(out, "\"rows\":[[\"AI_IMP\",\"3\",\"\",\"\"],[\"AI_ZOMBIE\",\"2\",\"1\",\"\"]]"));
    CHECK(out && strstr(out, "\"related\":[]"));
    sh_iface_text_free(out);
}

/* A node graph: counted members, and the first of a repeated block. */
static void check_fsm(void)
{
    int ok = 0;
    char *out = analyze(SH_ASSET_AI, "states/test", &ok);
    CHECK(ok && out && strstr(out, "\"family\":\"ai\""));
    CHECK(out && strstr(out, "{\"label\":\"State graphs\",\"key\":\"edit/subGraphs/subGraph/object/object/name\",\"value\":\"2\"}"));
    CHECK(out && strstr(out, "{\"label\":\"States\",\"key\":\"edit/subGraphs/subGraph/nodes/node/object/object/name\",\"value\":\"3\"}"));
    CHECK(out && strstr(out, "{\"label\":\"First graph\",\"key\":\"edit/subGraphs/subGraph/object/object/name\",\"value\":\"FSM_one\"}"));
    CHECK(out && strstr(out, "{\"label\":\"Layer\",\"key\":\"edit/layers/layer\",\"value\":\"imp_combat\"}"));
    sh_iface_text_free(out);
}

/* ---- the installed archives ---- */

static int g_installed_ok;
static int g_sweep_limit = 60;   /* decls per family; sweep=all analyzes every installed one */

static void analyze_installed(int kind, const char *name, const char *must1, const char *must2)
{
    int ok = 0;
    char *out = analyze(kind, name, &ok);
    int pass = ok && out && (!must1 || strstr(out, must1)) && (!must2 || strstr(out, must2));
    if (!pass) fprintf(stderr, "installed %s: %s\n", name, out ? out : "(null)");
    CHECK(pass);
    g_installed_ok += pass;
    sh_iface_text_free(out);
}

/* Every installed decl of one kind analyzes, and its JSON is well formed in the cheap sense (balanced). */
static int sweep_kind(int kind, int limit, int *refs)
{
    char *list = sh_imgpreview_list(kind);
    int done = 0;
    for (char *p = list; p && *p && done < limit; ) {
        char *e = strchr(p, '\n');
        if (e) *e = 0;
        int ok = 0;
        char *out = analyze(kind, p, &ok);
        int depth = 0, instr = 0, bad = !ok || !out;
        for (const char *c = out; c && *c && !bad; ++c) {
            if (instr) { if (*c == '\\') { if (c[1]) ++c; } else if (*c == '"') instr = 0; continue; }
            if (*c == '"') instr = 1;
            else if (*c == '{' || *c == '[') depth++;
            else if (*c == '}' || *c == ']') bad |= --depth < 0;
            else if ((unsigned char)*c >= 0x80) bad = 1;
        }
        if (bad || depth || instr) {
            fprintf(stderr, "sweep failed on %s: %s\n", p, out ? out : "(null)");
            failures++;
        }
        if (out && strstr(out, "\"ref\":{")) (*refs)++;
        sh_iface_text_free(out);
        done++;
        p = e ? e + 1 : p + strlen(p);
    }
    sh_iface_text_free(list);
    return done;
}

static void check_installed(const char *doom)
{
    wchar_t probe[MAX_PATH];
    _snwprintf_s(g_root, MAX_PATH, _TRUNCATE, L"%hs", doom);
    _snwprintf_s(probe, MAX_PATH, _TRUNCATE, L"%ls\\base\\snap_gameresources.resources", g_root);
    if (GetFileAttributesW(probe) == INVALID_FILE_ATTRIBUTES) {
        printf("installed archives: skipped (no archives under %s\\base)\n", doom);
        return;
    }
    sh_imgpreview_shutdown();
    ULONGLONG started = GetTickCount64();

    /* One known decl per required family. */
    analyze_installed(SH_ASSET_TABLE, "ambient_glow_pulse", "\"form\":\"", "\"values\":[");
    analyze_installed(SH_ASSET_WEAPON, "weapon/zion/player/sp/shotgun", "\"family\":\"weapon\"", "\"label\":\"Projectile\"");
    analyze_installed(SH_ASSET_DAMAGE, "damage/player/mp/loadout/combat_shotgun", "\"label\":\"Max damage\"", NULL);
    analyze_installed(SH_ASSET_PROJECTILE, "projectile/player/mp/loadout/combat_shotgun", "\"label\":\"Damage\"", NULL);
    analyze_installed(SH_ASSET_SNAPDEF, "doors/classic_cap_01", "\"sheets\":[{\"id\":\"native/", NULL);
    analyze_installed(SH_ASSET_ENCOUNTER, "director_adaptive/horde_imp_town", "\"title\":\"Members\"", NULL);

    /* A bounded sweep of every gameplay family: each analysis succeeds and is well formed. */
    static const int kinds[] = {
        SH_ASSET_SNAPDEF, SH_ASSET_ENTITYDEF, SH_ASSET_PERK, SH_ASSET_PROJECTILE, SH_ASSET_WEAPON, SH_ASSET_AMMO,
        SH_ASSET_UPGRADE, SH_ASSET_DAMAGE, SH_ASSET_EXPLOSION, SH_ASSET_STATUSEFFECT, SH_ASSET_THROWABLE,
        SH_ASSET_INVENTORY, SH_ASSET_LOOTDROP, SH_ASSET_ENCOUNTER, SH_ASSET_CALLOUT, SH_ASSET_SCREENSHAKE,
        SH_ASSET_RUMBLE, SH_ASSET_TABLE, SH_ASSET_IMPACT, SH_ASSET_BREAKABLE, SH_ASSET_SYNC, SH_ASSET_GORE, SH_ASSET_AI
    };
    int total = 0, refs = 0;
    for (int i = 0; i < (int)(sizeof kinds / sizeof kinds[0]); ++i) total += sweep_kind(kinds[i], g_sweep_limit, &refs);
    CHECK(total > 1000 && refs > 100);
    printf("installed archives: %d named decls analyzed; %d decls swept across %d families, %d with verified references; %llu ms\n",
           g_installed_ok, total, (int)(sizeof kinds / sizeof kinds[0]), refs,
           (unsigned long long)(GetTickCount64() - started));
    sh_imgpreview_shutdown();
}

static void dump(const char *doom, const char *spec)
{
    const char *colon = strchr(spec, ':');
    int ok = 0;
    if (!doom || !colon) return;
    _snwprintf_s(g_root, MAX_PATH, _TRUNCATE, L"%hs", doom);
    char *out = analyze(atoi(spec), colon + 1, &ok);
    printf("%s %s\n", ok ? "OK" : "FAILED", out ? out : "(null)");
    sh_iface_text_free(out);
}

int main(int argc, char **argv)
{
    wchar_t tmp[MAX_PATH];
    const char *doom = NULL;
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf_s(g_root, MAX_PATH, _TRUNCATE, L"%lsgameplayx-%lu", tmp, GetCurrentProcessId());
    CreateDirectoryW(g_root, NULL);
    write_fixtures();

    check_stages_list();
    check_tables();
    check_weapon();
    check_chains();
    check_breakable();
    check_snapdef();
    check_encounter();
    check_fsm();
    remove_fixtures();

    for (int i = 1; i < argc; ++i) {
        if (strncmp(argv[i], "doom=", 5) == 0) doom = argv[i] + 5;
        else if (strcmp(argv[i], "nodoom") == 0) printf("installed archives: skipped (no -Doom)\n");
        else if (strcmp(argv[i], "sweep=all") == 0) g_sweep_limit = 1 << 30;
    }
    for (int i = 1; i < argc; ++i) if (strncmp(argv[i], "dump=", 5) == 0) dump(doom, argv[i] + 5);
    for (int i = 1; doom && i < argc; ++i) if (strncmp(argv[i], "dump=", 5) == 0) doom = NULL;
    if (doom) check_installed(doom);

    if (failures) {
        fprintf(stderr, "asset_stage_gameplay_test: %d failure(s)\n", failures);
        return 1;
    }
    puts("asset_stage_gameplay_test: OK");
    return 0;
}
