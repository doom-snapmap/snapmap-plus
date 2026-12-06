/* sdk_archetypes_test.c -- Unit tests for E3 data-driven Level 1 entityDef archetypes,
 * Toybox snapEditorEntityDef generation, `edit { ... }` escape-hatch deep merging,
 * and author-friendly field validation diagnostics. Offline; no live DOOM. */
#define WIN32_LEAN_AND_MEAN
#include "heap_out.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdk.h"
#include "sdk_archetypes.h"
#include "sdk_logic_node.h"
#include "sdkparse.h"
#include "sdkvalues.h"
#include "modprog.h"
#include "modserve.h"

static int g_failed, g_checks;
#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)

void backend_log(const char *message) { (void)message; }

/* Captured SDK decl registrations (snapEditorEntityDef, etc.). */
typedef struct reg_entry {
    char  type[40];
    char  name[96];
    char *text;
} reg_entry;

static reg_entry g_regs[128];
static int g_nregs;

static void clear_regs(void)
{
    int i;
    for (i = 0; i < g_nregs; i++) free(g_regs[i].text);
    g_nregs = 0;
}

static const char *capture_reg(const char *type, const char *text)
{
    const char *name = sh_modprog_register_decl(type, text);
    if (name && g_nregs < 128) {
        snprintf(g_regs[g_nregs].type, sizeof g_regs[g_nregs].type, "%s", type);
        snprintf(g_regs[g_nregs].name, sizeof g_regs[g_nregs].name, "%s", name);
        g_regs[g_nregs].text = _strdup(text);
        g_nregs++;
    }
    return name;
}

typedef struct rec_decl {
    char  request[288];
    char *text;
    int   need_count;
} rec_decl;

typedef struct rec_str {
    char  key[128];
    char *text;
} rec_str;

typedef struct rec_ctx {
    rec_decl decls[32];
    int      ndecls;
    rec_str  strs[32];
    int      nstrs;
} rec_ctx;

static int rec_add_decl(void *vctx, const sh_modserve_gen_decl *d)
{
    rec_ctx *c = (rec_ctx *)vctx;
    if (c->ndecls >= 32) return 0;
    snprintf(c->decls[c->ndecls].request, sizeof c->decls[0].request, "%s", d->request);
    c->decls[c->ndecls].text = _strdup(d->text);
    c->decls[c->ndecls].need_count = d->need_count;
    c->ndecls++;
    return 1;
}

static int rec_add_str(void *vctx, const char *key, const char *text)
{
    rec_ctx *c = (rec_ctx *)vctx;
    if (c->nstrs >= 32) return 0;
    snprintf(c->strs[c->nstrs].key, sizeof c->strs[0].key, "%s", key);
    c->strs[c->nstrs].text = _strdup(text);
    c->nstrs++;
    return 1;
}

static void rec_free(rec_ctx *c)
{
    int i;
    for (i = 0; i < c->ndecls; i++) free(c->decls[i].text);
    for (i = 0; i < c->nstrs; i++) free(c->strs[i].text);
    memset(c, 0, sizeof *c);
}

static const char *rec_find_decl(const rec_ctx *c, const char *req)
{
    int i;
    for (i = 0; i < c->ndecls; i++)
        if (!_stricmp(c->decls[i].request, req)) return c->decls[i].text;
    return NULL;
}

static int rec_count_sedefs_for_entity(const rec_ctx *c, const char *entity_def)
{
    char needle[256];
    int i, count = 0;
    snprintf(needle, sizeof needle, "entityDef = \"%s\";", entity_def);
    for (i = 0; i < c->ndecls; i++) {
        if (!_strnicmp(c->decls[i].request, "generated/decls/snapeditorentitydef/", 36) &&
            c->decls[i].text && strstr(c->decls[i].text, needle))
            count++;
    }
    return count;
}

static const char *rec_find_str_text(const rec_ctx *c, const char *text)
{
    int i;
    for (i = 0; i < c->nstrs; i++)
        if (c->strs[i].text && !strcmp(c->strs[i].text, text)) return c->strs[i].key;
    return NULL;
}

static void count_modprog_cb(void *ctx, const char *path)
{
    int *count = (int *)ctx;
    (void)path;
    (*count)++;
}

typedef struct res {
    int    r;
    char  *out;
    size_t n;
    char   why[400];
    char  *notes;
    char  *needs;
} res;

static res compile_decl(const char *path, const char *text)
{
    res x;
    memset(&x, 0, sizeof x);
    x.r = sh_sdk_compile(path, text, strlen(text), &x.out, &x.n, x.why, sizeof x.why, &x.notes, &x.needs);
    return x;
}

static void release_res(res *x)
{
    free(x->out);
    free(x->notes);
    free(x->needs);
    memset(x, 0, sizeof *x);
}

static int has(const char *text, const char *needle)
{
    return text && needle && strstr(text, needle) != NULL;
}

static int has_sedef_need(const char *needs)
{
    return needs && strstr(needs, "snapEditorEntityDef ") != NULL;
}

static void test_registry(void)
{
    static const char *const REQUIRED[] = {
        "prop", "light", "trigger", "volume", "pickup", "fx_emitter", "door", "hazard", "entity"
    };
    size_t i;
    CHECK(sh_sdk_archetype_count() >= sizeof(REQUIRED) / sizeof(REQUIRED[0]));
    for (i = 0; i < sizeof(REQUIRED) / sizeof(REQUIRED[0]); i++) {
        const sh_sdk_archetype *a = sh_sdk_archetype_find(REQUIRED[i]);
        CHECK(a != NULL);
        if (a) {
            CHECK(a->base_decl != NULL && a->base_decl[0] != 0);
            CHECK(a->fields != NULL && a->field_count > 0);
        }
    }
    CHECK(sh_sdk_archetype_find("not_a_real_archetype") == NULL);
    CHECK(sh_sdk_archetype_at(0) != NULL);
    CHECK(sh_sdk_archetype_at(sh_sdk_archetype_count()) == NULL);
}

static void test_level1_archetypes_and_toybox(void)
{
    const char *sedef;
    rec_ctx rc;
    res x;

    sdk_set_register(capture_reg);

    /* 1. type light (5-line zero-Lua world tile) */
    {
        const char *req = "generated/decls/entitydef/mods/abcd1234/torch_light.decl";
        const char *src =
            "{\n"
            "\ttype light\n"
            "\tname \"Torch Light\"\n"
            "\tcolor { 1, 0.55, 0.2 }\n"
            "\tintensity 3.5\n"
            "\tradius 320\n"
            "\tcast_shadows yes\n"
            "}\n";
        clear_regs();
        x = compile_decl(req, src);
        if (x.r != SH_LOOK_CHANGED) fprintf(stderr, "  light compile r=%d why='%s'\n", x.r, x.why);
        CHECK(x.r == SH_LOOK_CHANGED);
        CHECK(has(x.out, "inherit = \"snapmaps/light/user_dynamic_point\";"));
        CHECK(has(x.out, "class = \"idSnapMapGameEntity_Light\";"));
        CHECK(has(x.out, "displayName = \"Torch Light\";"));
        CHECK(has(x.out, "lightColorParam = {"));
        CHECK(has(x.out, "r = 1;") && has(x.out, "g = 0.55;") && has(x.out, "b = 0.2;") && has(x.out, "a = 1;"));
        CHECK(has(x.out, "lightIntensity = 3.5;"));
        CHECK(has(x.out, "lightRadius = {") && has(x.out, "x = 320;") && has(x.out, "z = 320;"));
        CHECK(has(x.out, "castShadows = true;"));
        CHECK(has(x.out, "startOn = true;"));
        CHECK(g_nregs == 0 && !has_sedef_need(x.needs));
        release_res(&x);

        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("abcd1234", "TestMod", "#str_cat", req, src, strlen(src), rec_add_decl, rec_add_str, &rc);
        CHECK(rec_count_sedefs_for_entity(&rc, "mods/abcd1234/torch_light") == 1);
        sedef = rec_find_decl(&rc, "generated/decls/snapeditorentitydef/mods/abcd1234/torch_light.decl");
        CHECK(sedef != NULL);
        CHECK(has(sedef, "inherit = \"light/user_point\";"));
        CHECK(has(sedef, "entityDef = \"mods/abcd1234/torch_light\";"));
        CHECK(has(sedef, "displayNameTag = \"#str_sh_arch_"));
        CHECK(has(sedef, "categoryNameTag = \"#str_snapentity_category_fx\";"));
        CHECK(rec_find_str_text(&rc, "Torch Light") != NULL);
        rec_free(&rc);
    }

    /* 2. type prop */
    {
        const char *req = "generated/decls/entitydef/mods/abcd1234/hell_pillar.decl";
        const char *src =
            "{\n"
            "\ttype prop\n"
            "\tname \"Hell Pillar\"\n"
            "\tmodel native(\"models/mapobjects/hell/pillar_01.lwo\")\n"
            "\tscale { 1.5, 1.5, 2 }\n"
            "\tcollision yes\n"
            "\tphysics CLIPMODEL_BOX\n"
            "}\n";
        clear_regs();
        x = compile_decl(req, src);
        CHECK(x.r == SH_LOOK_CHANGED);
        CHECK(has(x.out, "class = \"idProp_Coop\";"));
        CHECK(has(x.out, "model = \"models/mapobjects/hell/pillar_01.lwo\";"));
        CHECK(has(x.out, "x = 1.5;") && has(x.out, "z = 2;"));
        CHECK(has(x.out, "isSolid = true;"));
        CHECK(has(x.out, "type = \"CLIPMODEL_BOX\";"));
        CHECK(g_nregs == 0 && !has_sedef_need(x.needs));
        release_res(&x);

        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("abcd1234", "TestMod", "#str_cat", req, src, strlen(src), rec_add_decl, rec_add_str, &rc);
        CHECK(rec_count_sedefs_for_entity(&rc, "mods/abcd1234/hell_pillar") == 1);
        sedef = rec_find_decl(&rc, "generated/decls/snapeditorentitydef/mods/abcd1234/hell_pillar.decl");
        CHECK(sedef && has(sedef, "inherit = \"prop/prop_base\";") && has(sedef, "entityDef = \"mods/abcd1234/hell_pillar\";"));
        rec_free(&rc);
    }

    /* 3. type trigger */
    {
        const char *req = "generated/decls/entitydef/mods/abcd1234/arena_gate.decl";
        const char *src =
            "{\n"
            "\ttype trigger\n"
            "\tname \"Arena Gate Trigger\"\n"
            "\tbounds { 256, 64, 128 }\n"
            "\tfilter players\n"
            "\tvisible no\n"
            "}\n";
        clear_regs();
        x = compile_decl(req, src);
        CHECK(x.r == SH_LOOK_CHANGED);
        CHECK(has(x.out, "inherit = \"snapmaps/triggers/box/box\";"));
        CHECK(has(x.out, "class = \"idVolume_Trigger_Editable\";"));
        CHECK(has(x.out, "clipModelInfo = {") && has(x.out, "x = 256;") && has(x.out, "y = 64;") && has(x.out, "z = 128;"));
        CHECK(has(x.out, "renderModelInfo = {") && has(x.out, "scale = {"));
        CHECK(has(x.out, "snapUserFilter = \"players\";"));
        CHECK(has(x.out, "isVisible = false;"));
        CHECK(g_nregs == 0 && !has_sedef_need(x.needs));
        release_res(&x);

        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("abcd1234", "TestMod", "#str_cat", req, src, strlen(src), rec_add_decl, rec_add_str, &rc);
        CHECK(rec_count_sedefs_for_entity(&rc, "mods/abcd1234/arena_gate") == 1);
        sedef = rec_find_decl(&rc, "generated/decls/snapeditorentitydef/mods/abcd1234/arena_gate.decl");
        CHECK(sedef && has(sedef, "inherit = \"triggers/box/box\";"));
        rec_free(&rc);
    }

    /* 4. type volume (water + low gravity) */
    {
        const char *req = "generated/decls/entitydef/mods/abcd1234/acid_pool.decl";
        const char *src =
            "{\n"
            "\ttype volume\n"
            "\tname \"Acid Pool\"\n"
            "\tbounds { 512, 512, 160 }\n"
            "\tgravity 0.4\n"
            "\twater yes\n"
            "}\n";
        clear_regs();
        x = compile_decl(req, src);
        CHECK(x.r == SH_LOOK_CHANGED);
        CHECK(has(x.out, "inherit = \"snapmaps/volume/blocking\";"));
        CHECK(has(x.out, "class = \"idVolume_Blocking\";"));
        CHECK(has(x.out, "gravityScale = 0.4;"));
        CHECK(has(x.out, "overrideClipMaterial = \"surfaceonly/liquid\";"));
        CHECK(has(x.out, "isSolid = false;"));
        CHECK(g_nregs == 0 && !has_sedef_need(x.needs));
        release_res(&x);

        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("abcd1234", "TestMod", "#str_cat", req, src, strlen(src), rec_add_decl, rec_add_str, &rc);
        CHECK(rec_count_sedefs_for_entity(&rc, "mods/abcd1234/acid_pool") == 1);
        sedef = rec_find_decl(&rc, "generated/decls/snapeditorentitydef/mods/abcd1234/acid_pool.decl");
        CHECK(sedef && has(sedef, "inherit = \"volume/blocking\";"));
        rec_free(&rc);
    }

    /* 5. type weapon is compiled directly by sdk_weapon (not the generic archetype table) */
    CHECK(sh_sdk_archetype_find("weapon") == NULL);
    clear_regs();
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/pulse_carbine.decl",
        "{\n"
        "\ttype weapon\n"
        "\tname \"Pulse Carbine\"\n"
        "\tbase weapon/player/coop/loadout/pistol_mp_base\n"
        "\tworldmodel mods/abcd1234/pulse_world.md6\n"
        "\tammo ammo/player/coop/loadout/pistol_mp_base\n"
        "\tfire_interval 350\n"
        "\tslot 6\n"
        "}\n");
    CHECK(x.r == SH_LOOK_CHANGED);
    CHECK(has(x.out, "class = \"idSnapMapGameEntity_Spawner\";"));
    CHECK(has(x.out, "entityStatic = \"mods/abcd1234/pulse_carbine_pickup\";"));
    CHECK(has(x.out, "entityPinata = \"mods/abcd1234/pulse_carbine_drop\";"));
    CHECK(has(x.out, "renderModelToUse = \"mods/abcd1234/pulse_world.md6\";"));
    CHECK(has(x.needs, "ammo ammo/player/coop/loadout/pistol_mp_base"));
    CHECK(g_nregs == 0 && !has_sedef_need(x.needs));
    release_res(&x);

    /* 6. type fx_emitter (also tests underscore in `sdk_first_type`!) */
    {
        const char *req = "generated/decls/entitydef/mods/abcd1234/sparks.decl";
        const char *src =
            "{\n"
            "\ttype fx_emitter\n"
            "\tname \"Arc Sparks\"\n"
            "\tfx native(\"fx/snapmaps/fx/ambient_embers_fire\")\n"
            "\tstart_on yes\n"
            "\tscale 1.25\n"
            "}\n";
        clear_regs();
        x = compile_decl(req, src);
        CHECK(x.r == SH_LOOK_CHANGED);
        CHECK(has(x.out, "inherit = \"func/fx\";"));
        CHECK(has(x.out, "class = \"idEntityFx\";"));
        CHECK(has(x.out, "fxEffect = \"fx/snapmaps/fx/ambient_embers_fire\";"));
        CHECK(has(x.out, "startOn = true;"));
        CHECK(has(x.out, "x = 1.25;"));
        CHECK(has(x.needs, "fx fx/snapmaps/fx/ambient_embers_fire"));
        CHECK(g_nregs == 0 && !has_sedef_need(x.needs));
        release_res(&x);

        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("abcd1234", "TestMod", "#str_cat", req, src, strlen(src), rec_add_decl, rec_add_str, &rc);
        CHECK(rec_count_sedefs_for_entity(&rc, "mods/abcd1234/sparks") == 1);
        sedef = rec_find_decl(&rc, "generated/decls/snapeditorentitydef/mods/abcd1234/sparks.decl");
        CHECK(sedef && has(sedef, "inherit = \"fx/fx_base\";"));
        rec_free(&rc);
    }

    /* 7. type pickup, door, hazard */
    {
        const char *req = "generated/decls/entitydef/mods/abcd1234/mega_pack.decl";
        const char *src = "{\n\ttype pickup\n\tname \"Mega Pack\"\n\titem coop/health/mega\n\trespawn_time 15\n}\n";
        clear_regs();
        x = compile_decl(req, src);
        CHECK(x.r == SH_LOOK_CHANGED && has(x.out, "entityStatic = \"coop/health/mega\";") && has(x.out, "respawnDelay = 15;"));
        CHECK(g_nregs == 0 && !has_sedef_need(x.needs));
        release_res(&x);

        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("abcd1234", "TestMod", "#str_cat", req, src, strlen(src), rec_add_decl, rec_add_str, &rc);
        CHECK(rec_count_sedefs_for_entity(&rc, "mods/abcd1234/mega_pack") == 1);
        rec_free(&rc);
    }

    {
        const char *req = "generated/decls/entitydef/mods/abcd1234/boss_door.decl";
        const char *src = "{\n\ttype door\n\tname \"Boss Gate\"\n\tmodel zion/objects/props_set/doors/snapdoors/hell_basic.md6\n\tlocked yes\n}\n";
        clear_regs();
        x = compile_decl(req, src);
        CHECK(x.r == SH_LOOK_CHANGED && has(x.out, "class = \"idInteractable_Obstacle_SnapDoor\";") && has(x.out, "startLocked = true;"));
        CHECK(g_nregs == 0 && !has_sedef_need(x.needs));
        release_res(&x);

        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("abcd1234", "TestMod", "#str_cat", req, src, strlen(src), rec_add_decl, rec_add_str, &rc);
        CHECK(rec_count_sedefs_for_entity(&rc, "mods/abcd1234/boss_door") == 1);
        rec_free(&rc);
    }

    {
        const char *req = "generated/decls/entitydef/mods/abcd1234/lava_jet.decl";
        const char *src = "{\n\ttype hazard\n\tname \"Lava Jet\"\n\tdamage damage/zion/player/coop/hazard_fire\n\tdamage_scale 25\n\tinterval 500\n}\n";
        clear_regs();
        x = compile_decl(req, src);
        CHECK(x.r == SH_LOOK_CHANGED && has(x.out, "damageScale = 25;") && has(x.out, "damageInterval = 500;"));
        CHECK(g_nregs == 0 && !has_sedef_need(x.needs));
        release_res(&x);

        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("abcd1234", "TestMod", "#str_cat", req, src, strlen(src), rec_add_decl, rec_add_str, &rc);
        CHECK(rec_count_sedefs_for_entity(&rc, "mods/abcd1234/lava_jet") == 1);
        rec_free(&rc);
    }

    clear_regs();
    sdk_set_register(NULL);
}

static void test_edit_escape_hatch(void)
{
    res x, y;
    const char *src =
        "{\n"
        "\ttype light\n"
        "\tname \"Spotlight\"\n"
        "\tcolor { 0.2, 0.8, 1 }\n"
        "\tintensity 2\n"
        "\tedit {\n"
        "\t\tlightIntensity = 9.5;\n"
        "\t\tcastShadows = true;\n"
        "\t\tlightType = \"LIGHT_SPOT\";\n"
        "\t\tspotCone = {\n"
        "\t\t\tinner = 20;\n"
        "\t\t\touter = 45;\n"
        "\t\t}\n"
        "\t\trenderParms = {\n"
        "\t\t\tnum = 1;\n"
        "\t\t\titem[0] = {\n"
        "\t\t\t\tparm = \"bloomcolor\";\n"
        "\t\t\t\tvalue = \"{ 0.2, 0.8, 1, 1 }\";\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        "}\n";

    /* Override defaults & mapped fields + deep merge custom nested blocks */
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/spot.decl", src);
    CHECK(x.r == SH_LOOK_CHANGED);
    CHECK(has(x.out, "displayName = \"Spotlight\";"));
    CHECK(has(x.out, "lightIntensity = 9.5;"));
    CHECK(!has(x.out, "lightIntensity = 2;"));
    CHECK(!has(x.out, "lightIntensity = 1;"));
    CHECK(has(x.out, "castShadows = true;"));
    CHECK(!has(x.out, "castShadows = false;"));
    CHECK(has(x.out, "lightType = \"LIGHT_SPOT\";"));
    CHECK(has(x.out, "spotCone = {") && has(x.out, "inner = 20;") && has(x.out, "outer = 45;"));
    CHECK(has(x.out, "item[0] = {") && has(x.out, "parm = \"bloomcolor\";"));

    /* Determinism: compiling twice produces identical bytes */
    y = compile_decl("generated/decls/entitydef/mods/abcd1234/spot.decl", src);
    CHECK(y.r == SH_LOOK_CHANGED && y.n == x.n && !memcmp(x.out, y.out, x.n));
    release_res(&x);
    release_res(&y);

    /* Deep merge into an existing sub-block created by mapped fields (renderModelInfo) */
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/crate.decl",
        "{\n"
        "\ttype prop\n"
        "\tmodel models/props/crate.lwo\n"
        "\tscale 2\n"
        "\tedit {\n"
        "\t\trenderModelInfo = {\n"
        "\t\t\tacceptsDecals = true;\n"
        "\t\t\tcustomMaterial = native(\"textures/metal/rust\");\n"
        "\t\t}\n"
        "\t}\n"
        "}\n");
    CHECK(x.r == SH_LOOK_CHANGED);
    CHECK(has(x.out, "model = \"models/props/crate.lwo\";"));
    CHECK(has(x.out, "scale = {") && has(x.out, "x = 2;"));
    CHECK(has(x.out, "acceptsDecals = true;"));
    CHECK(has(x.out, "customMaterial = \"textures/metal/rust\";"));
    /* Ensure renderModelInfo was merged into a single block, not duplicated */
    {
        const char *first = x.out ? strstr(x.out, "renderModelInfo = {") : NULL;
        CHECK(first != NULL && strstr(first + 1, "renderModelInfo = {") == NULL);
    }
    release_res(&x);

    /* Toybox opt-out */
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/hidden_light.decl",
        "{\n\ttype light\n\ttoybox no\n}\n");
    CHECK(x.r == SH_LOOK_CHANGED && (x.needs == NULL || !has(x.needs, "snapEditorEntityDef")));
    release_res(&x);
}

/* Every Level 1 archetype takes an optional `description`: the text its Toybox row shows, written via
 * sh_sdk_entity_rows as a `#str_` displayDescriptionTag (with registered English string) and never into the entityDef. */
static void test_description(void)
{
    static const char *const KINDS[] = {
        "prop", "light", "trigger", "volume", "pickup", "fx_emitter", "door", "hazard", "entity"
    };
    char text[400], path[160], sedef_req[192], expect_str[128], expect_tag[160];
    const char *sedef, *desc_key;
    rec_ctx rc;
    size_t i;
    res x;

    sdk_set_register(capture_reg);
    for (i = 0; i < sizeof KINDS / sizeof KINDS[0]; i++) {
        clear_regs();
        snprintf(path, sizeof path, "generated/decls/entitydef/mods/abcd1234/described_%s.decl", KINDS[i]);
        snprintf(sedef_req, sizeof sedef_req, "generated/decls/snapeditorentitydef/mods/abcd1234/described_%s.decl", KINDS[i]);
        snprintf(expect_str, sizeof expect_str, "The mod's %s: 50\\50.", KINDS[i]);
        snprintf(text, sizeof text, "{\n\ttype %s\n\tdescription \"The mod's %s: 50\\50.\"\n\ttoybox yes\n}\n",
                 KINDS[i], KINDS[i]);
        x = compile_decl(path, text);
        if (x.r != SH_LOOK_CHANGED) fprintf(stderr, "  %s description r=%d why='%s'\n", KINDS[i], x.r, x.why);
        CHECK(x.r == SH_LOOK_CHANGED);
        CHECK(!has(x.out, "escription"));
        CHECK(g_nregs == 0 && !has_sedef_need(x.needs));
        release_res(&x);

        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("abcd1234", "TestMod", "#str_cat", path, text, strlen(text), rec_add_decl, rec_add_str, &rc);
        CHECK(rc.ndecls == 1);
        sedef = rec_find_decl(&rc, sedef_req);
        CHECK(sedef != NULL);
        desc_key = rec_find_str_text(&rc, expect_str);
        CHECK(desc_key != NULL);
        if (sedef && desc_key) {
            snprintf(expect_tag, sizeof expect_tag, "\t\tdisplayDescriptionTag = \"#str_%s\";\n", desc_key);
            CHECK(has(sedef, expect_tag));
        }
        rec_free(&rc);
    }

    /* Direct sh_sdk_archetype_emit_toybox escapes backslashes in literal fields. */
    {
        char *raw_sedef = NULL;
        const sh_sdk_archetype *arch = sh_sdk_archetype_find("prop");
        CHECK(arch && sh_sdk_archetype_emit_toybox(arch, "mods/abcd1234/esc", "Esc", "50\\50", NULL, NULL, &raw_sedef, NULL));
        CHECK(raw_sedef && has(raw_sedef, "\t\tdisplayDescriptionTag = \"50\\\\50\";\n"));
        free(raw_sedef);
    }

    /* Without one the row has no description line, and a row that is off takes the field and writes nothing. */
    {
        const char *req = "generated/decls/entitydef/mods/abcd1234/plain_light.decl";
        const char *src = "{\n\ttype light\n\tname \"Plain\"\n}\n";
        const char *name_key;
        clear_regs();
        x = compile_decl(req, src);
        CHECK(x.r == SH_LOOK_CHANGED && g_nregs == 0 && !has_sedef_need(x.needs));
        release_res(&x);

        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("abcd1234", "TestMod", "#str_cat", req, src, strlen(src), rec_add_decl, rec_add_str, &rc);
        sedef = rec_find_decl(&rc, "generated/decls/snapeditorentitydef/mods/abcd1234/plain_light.decl");
        name_key = rec_find_str_text(&rc, "Plain");
        CHECK(sedef != NULL && !has(sedef, "displayDescriptionTag") && name_key != NULL);
        if (sedef && name_key) {
            snprintf(expect_tag, sizeof expect_tag, "\t\tdisplayNameTag = \"#str_%s\";\n", name_key);
            CHECK(has(sedef, expect_tag));
        }
        rec_free(&rc);
    }
    {
        const char *req = "generated/decls/entitydef/mods/abcd1234/hidden_light.decl";
        const char *src = "{\n\ttype light\n\tdescription \"Not listed.\"\n\ttoybox no\n}\n";
        clear_regs();
        x = compile_decl(req, src);
        CHECK(x.r == SH_LOOK_CHANGED && g_nregs == 0 && !has(x.out, "Not listed") && !has_sedef_need(x.needs));
        release_res(&x);

        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("abcd1234", "TestMod", "#str_cat", req, src, strlen(src), rec_add_decl, rec_add_str, &rc);
        CHECK(rc.ndecls == 0 && rc.nstrs == 0);
        rec_free(&rc);
    }

    /* It takes one string. */
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/bad_desc.decl", "{\n\ttype prop\n\tdescription 4\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE && has(x.why, "'description' needs one name or quoted string."));
    release_res(&x);

    sdk_set_register(NULL);
}

/* Regression test: sh_sdk_build_compile + sh_sdk_entity_rows must never emit duplicate
 * snapEditorEntityDef palette rows (neither hashed snapmapplus/sdk/* copies in modprog/needs
 * nor duplicate entityDef references) for type logic_node or toybox: true Level 1 archetypes. */
static void test_no_duplicate_palette_rows(void)
{
    const char *ln_req = "generated/decls/entitydef/mods/n7pw91at/speech_speaker.decl";
    const char *ln_src =
        "{\n"
        "\ttype logic_node\n"
        "\tlabel \"Speech Speaker\"\n"
        "\tdescription \"Plays a baked speech line.\"\n"
        "\tinputs {\n"
        "\t\tplay \"Play\"\n"
        "\t\tstop \"Stop\"\n"
        "\t}\n"
        "\toutputs {\n"
        "\t\ton_played \"On Played\"\n"
        "\t\ton_stopped \"On Stopped\"\n"
        "\t}\n"
        "}\n";
    const char *arch_req = "generated/decls/entitydef/mods/n7pw91at/jump_light.decl";
    const char *arch_src =
        "{\n"
        "\ttype light\n"
        "\tname \"Jump Light\"\n"
        "\ttoybox true\n"
        "}\n";
    char *out = NULL, *notes = NULL, *needs = NULL;
    size_t out_len = 0;
    char why[400] = "";
    int r, mp_sedefs = 0, mp_ents = 0;
    char nt[160] = "", pn[64] = "";
    rec_ctx rc;
    const char *row_sedef, *in_sedef, *out_sedef;

    sh_modprog_reset();
    sh_sdk_logic_node_registry_reset();
    clear_regs();
    sdk_set_register(capture_reg);

    /* 1. Build-compile both logic_node and toybox: true archetype. */
    r = sh_sdk_build_compile(ln_req, ln_src, strlen(ln_src), &out, &out_len, why, sizeof why, &notes, &needs, 0);
    CHECK(r == SH_LOOK_CHANGED && out != NULL);
    CHECK(!has_sedef_need(needs));
    CHECK(!has(needs, "snapmapplus/sdk/"));
    CHECK(has(needs, "provides entityDef mods/n7pw91at/speech_speaker/in/play\n"));
    CHECK(has(needs, "provides entityDef mods/n7pw91at/speech_speaker/in/stop\n"));
    CHECK(has(needs, "provides entityDef mods/n7pw91at/speech_speaker/out/on_played\n"));
    CHECK(has(needs, "provides entityDef mods/n7pw91at/speech_speaker/out/on_stopped\n"));
    /* Runtime pin registry already holds canonical unhashed pin names after build_compile. */
    CHECK(sh_sdk_logic_node_find_input_pin("mods/n7pw91at/speech_speaker/in/play", nt, sizeof nt, pn, sizeof pn) == 1);
    CHECK(!strcmp(nt, "mods/n7pw91at/speech_speaker") && !strcmp(pn, "play"));
    CHECK(sh_sdk_logic_node_find_output_pin("mods/n7pw91at/speech_speaker/out/on_played", nt, sizeof nt, pn, sizeof pn) == 1);
    CHECK(!strcmp(nt, "mods/n7pw91at/speech_speaker") && !strcmp(pn, "on_played"));
    free(out); free(notes); free(needs);
    out = notes = needs = NULL;

    r = sh_sdk_build_compile(arch_req, arch_src, strlen(arch_src), &out, &out_len, why, sizeof why, &notes, &needs, 0);
    CHECK(r == SH_LOOK_CHANGED && out != NULL);
    CHECK(!has_sedef_need(needs));
    CHECK(!has(needs, "snapmapplus/sdk/"));
    free(out); free(notes); free(needs);
    out = notes = needs = NULL;

    /* Zero modprog registrations from either build_compile. */
    CHECK(g_nregs == 0);
    sh_modprog_list("generated/decls/snapeditorentitydef/", count_modprog_cb, &mp_sedefs);
    sh_modprog_list("generated/decls/entitydef/", count_modprog_cb, &mp_ents);
    CHECK(mp_sedefs == 0 && mp_ents == 0);

    /* 2. Serve-time sh_sdk_entity_rows emits each palette row and pin decl exactly once. */
    memset(&rc, 0, sizeof rc);
    sh_sdk_entity_rows("n7pw91at", "SpeechMod", "#str_cat", ln_req, ln_src, strlen(ln_src), rec_add_decl, rec_add_str, &rc);
    sh_sdk_entity_rows("n7pw91at", "SpeechMod", "#str_cat", arch_req, arch_src, strlen(arch_src), rec_add_decl, rec_add_str, &rc);

    CHECK(rec_count_sedefs_for_entity(&rc, "mods/n7pw91at/speech_speaker") == 1);
    CHECK(rec_count_sedefs_for_entity(&rc, "mods/n7pw91at/speech_speaker/in/play") == 1);
    CHECK(rec_count_sedefs_for_entity(&rc, "mods/n7pw91at/speech_speaker/in/stop") == 1);
    CHECK(rec_count_sedefs_for_entity(&rc, "mods/n7pw91at/speech_speaker/out/on_played") == 1);
    CHECK(rec_count_sedefs_for_entity(&rc, "mods/n7pw91at/speech_speaker/out/on_stopped") == 1);
    CHECK(rec_count_sedefs_for_entity(&rc, "mods/n7pw91at/jump_light") == 1);

    row_sedef = rec_find_decl(&rc, "generated/decls/snapeditorentitydef/mods/n7pw91at/speech_speaker.decl");
    in_sedef  = rec_find_decl(&rc, "generated/decls/snapeditorentitydef/mods/n7pw91at/speech_speaker/in/play.decl");
    out_sedef = rec_find_decl(&rc, "generated/decls/snapeditorentitydef/mods/n7pw91at/speech_speaker/out/on_played.decl");
    CHECK(row_sedef && !has(row_sedef, "snapmapplus/sdk/"));
    CHECK(in_sedef && has(in_sedef, "entityDef = \"mods/n7pw91at/speech_speaker/in/play\";"));
    CHECK(out_sedef && has(out_sedef, "entityDef = \"mods/n7pw91at/speech_speaker/out/on_played\";"));
    CHECK(rec_find_decl(&rc, "generated/decls/entitydef/mods/n7pw91at/speech_speaker/in/play.decl") != NULL);
    CHECK(rec_find_decl(&rc, "generated/decls/entitydef/mods/n7pw91at/speech_speaker/out/on_played.decl") != NULL);

    /* Still zero modprog registrations after serve-time row synthesis. */
    mp_sedefs = mp_ents = 0;
    sh_modprog_list("generated/decls/snapeditorentitydef/", count_modprog_cb, &mp_sedefs);
    sh_modprog_list("generated/decls/entitydef/", count_modprog_cb, &mp_ents);
    CHECK(g_nregs == 0 && mp_sedefs == 0 && mp_ents == 0);

    rec_free(&rc);
    clear_regs();
    sdk_set_register(NULL);
}

static void test_diagnostics_and_refusals(void)
{
    res x;

    /* Unknown field with typo suggestion */
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/bad_light.decl",
        "{\n\ttype light\n\tintensit 4\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE);
    CHECK(has(x.why, "bad_light.decl line 3"));
    CHECK(has(x.why, "'intensit' is not a field of a light"));
    CHECK(has(x.why, "nearest is 'intensity'"));
    CHECK(x.out == NULL);
    release_res(&x);

    /* Unknown field without close match */
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/bad_prop.decl",
        "{\n\ttype prop\n\tzzzz_unknown 123\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE);
    CHECK(has(x.why, "'zzzz_unknown' is not a field of a prop."));
    release_res(&x);

    /* Unclosed edit block */
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/unclosed.decl",
        "{\n\ttype light\n\tedit {\n\t\tcastShadows = true;\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE);
    CHECK(has(x.why, "never closed"));
    release_res(&x);

    /* Non-block edit */
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/bad_edit.decl",
        "{\n\ttype light\n\tedit 42\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE);
    CHECK(has(x.why, "'edit' takes a brace block"));
    release_res(&x);

    /* Range / type checks */
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/bad_slot.decl",
        "{\n\ttype weapon\n\tslot 12\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE && has(x.why, "'slot' needs an integer from 0 to 9"));
    release_res(&x);

    x = compile_decl("generated/decls/entitydef/mods/abcd1234/bad_rad.decl",
        "{\n\ttype light\n\tradius -10\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE && has(x.why, "'radius' needs positive numbers"));
    release_res(&x);

    x = compile_decl("generated/decls/entitydef/mods/abcd1234/bad_color.decl",
        "{\n\ttype light\n\tcolor { 1, 2 }\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE && has(x.why, "'color' needs { r, g, b }"));
    release_res(&x);

    /* Non-archetype raw entityDef passes through unchanged */
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/raw.decl",
        "{\n\tinherit = \"light/point\";\n\tedit = {\n\t\tlightIntensity = 2;\n\t}\n}\n");
    CHECK(x.r == SH_LOOK_SAME && x.out == NULL);
    release_res(&x);
}

int main(void)
{
    test_registry();
    test_level1_archetypes_and_toybox();
    test_edit_escape_hatch();
    test_description();
    test_no_duplicate_palette_rows();
    test_diagnostics_and_refusals();
    printf("sdk_archetypes_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
