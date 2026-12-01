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
#include "sdkparse.h"
#include "sdkvalues.h"
#include "modprog.h"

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

static const char *find_reg(const char *type, const char *name)
{
    int i;
    for (i = 0; i < g_nregs; i++)
        if (!_stricmp(g_regs[i].type, type) && !strcmp(g_regs[i].name, name))
            return g_regs[i].text;
    return NULL;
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

/* Extracts the first registered snapEditorEntityDef name from `needs`. */
static int first_sedef_need(const char *needs, char *out, size_t cap)
{
    const char *p = needs ? strstr(needs, "snapEditorEntityDef ") : NULL;
    const char *e;
    size_t n;
    if (!p) return 0;
    p += 20;
    e = strchr(p, '\n');
    n = e ? (size_t)(e - p) : strlen(p);
    if (n >= cap) n = cap - 1;
    memcpy(out, p, n);
    out[n] = 0;
    return n > 0;
}

static void test_registry(void)
{
    static const char *const REQUIRED[] = {
        "prop", "light", "trigger", "volume", "weapon", "pickup", "fx_emitter", "door", "hazard", "entity"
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
    char sedef_name[96];
    const char *sedef;
    res x;

    sdk_set_register(capture_reg);

    /* 1. type light (5-line zero-Lua world tile) */
    clear_regs();
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/torch_light.decl",
        "{\n"
        "\ttype light\n"
        "\tname \"Torch Light\"\n"
        "\tcolor { 1, 0.55, 0.2 }\n"
        "\tintensity 3.5\n"
        "\tradius 320\n"
        "\tcast_shadows yes\n"
        "}\n");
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
    CHECK(first_sedef_need(x.needs, sedef_name, sizeof sedef_name));
    sedef = find_reg("snapEditorEntityDef", sedef_name);
    CHECK(sedef != NULL);
    CHECK(has(sedef, "inherit = \"light/user_point\";"));
    CHECK(has(sedef, "entityDef = \"mods/abcd1234/torch_light\";"));
    CHECK(has(sedef, "displayNameTag = \"Torch Light\";"));
    CHECK(has(sedef, "categoryNameTag = \"#str_snapentity_category_fx\";"));
    release_res(&x);

    /* 2. type prop */
    clear_regs();
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/hell_pillar.decl",
        "{\n"
        "\ttype prop\n"
        "\tname \"Hell Pillar\"\n"
        "\tmodel native(\"models/mapobjects/hell/pillar_01.lwo\")\n"
        "\tscale { 1.5, 1.5, 2 }\n"
        "\tcollision yes\n"
        "\tphysics CLIPMODEL_BOX\n"
        "}\n");
    CHECK(x.r == SH_LOOK_CHANGED);
    CHECK(has(x.out, "class = \"idProp_Coop\";"));
    CHECK(has(x.out, "model = \"models/mapobjects/hell/pillar_01.lwo\";"));
    CHECK(has(x.out, "x = 1.5;") && has(x.out, "z = 2;"));
    CHECK(has(x.out, "isSolid = true;"));
    CHECK(has(x.out, "type = \"CLIPMODEL_BOX\";"));
    CHECK(first_sedef_need(x.needs, sedef_name, sizeof sedef_name));
    sedef = find_reg("snapEditorEntityDef", sedef_name);
    CHECK(sedef && has(sedef, "inherit = \"prop/prop_base\";") && has(sedef, "entityDef = \"mods/abcd1234/hell_pillar\";"));
    release_res(&x);

    /* 3. type trigger */
    clear_regs();
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/arena_gate.decl",
        "{\n"
        "\ttype trigger\n"
        "\tname \"Arena Gate Trigger\"\n"
        "\tbounds { 256, 64, 128 }\n"
        "\tfilter players\n"
        "\tvisible no\n"
        "}\n");
    CHECK(x.r == SH_LOOK_CHANGED);
    CHECK(has(x.out, "inherit = \"snapmaps/triggers/box/box\";"));
    CHECK(has(x.out, "class = \"idVolume_Trigger_Editable\";"));
    CHECK(has(x.out, "clipModelInfo = {") && has(x.out, "x = 256;") && has(x.out, "y = 64;") && has(x.out, "z = 128;"));
    CHECK(has(x.out, "renderModelInfo = {") && has(x.out, "scale = {"));
    CHECK(has(x.out, "snapUserFilter = \"players\";"));
    CHECK(has(x.out, "isVisible = false;"));
    CHECK(first_sedef_need(x.needs, sedef_name, sizeof sedef_name));
    sedef = find_reg("snapEditorEntityDef", sedef_name);
    CHECK(sedef && has(sedef, "inherit = \"triggers/box/box\";"));
    release_res(&x);

    /* 4. type volume (water + low gravity) */
    clear_regs();
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/acid_pool.decl",
        "{\n"
        "\ttype volume\n"
        "\tname \"Acid Pool\"\n"
        "\tbounds { 512, 512, 160 }\n"
        "\tgravity 0.4\n"
        "\twater yes\n"
        "}\n");
    CHECK(x.r == SH_LOOK_CHANGED);
    CHECK(has(x.out, "inherit = \"snapmaps/volume/blocking\";"));
    CHECK(has(x.out, "class = \"idVolume_Blocking\";"));
    CHECK(has(x.out, "gravityScale = 0.4;"));
    CHECK(has(x.out, "overrideClipMaterial = \"surfaceonly/liquid\";"));
    CHECK(has(x.out, "isSolid = false;"));
    CHECK(first_sedef_need(x.needs, sedef_name, sizeof sedef_name));
    sedef = find_reg("snapEditorEntityDef", sedef_name);
    CHECK(sedef && has(sedef, "inherit = \"volume/blocking\";"));
    release_res(&x);

    /* 5. type weapon */
    clear_regs();
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/rail_cannon.decl",
        "{\n"
        "\ttype weapon\n"
        "\tname \"Rail Cannon\"\n"
        "\tbase_weapon weapon/player/coop/loadout/gauss_cannon_mp_base\n"
        "\tmodel zion/objects/weapons/gauss_cannon/gauss_world.md6\n"
        "\tdamage damage/weapons/gauss_direct\n"
        "\tammo ammo/shared/cells\n"
        "\tfire_rate 0.75\n"
        "\tslot 6\n"
        "}\n");
    CHECK(x.r == SH_LOOK_CHANGED);
    CHECK(has(x.out, "inherit = \"weapon/player/coop/loadout/gauss_cannon_mp_base\";"));
    CHECK(has(x.out, "displayName = \"Rail Cannon\";"));
    CHECK(has(x.out, "thirdPersonModel = \"zion/objects/weapons/gauss_cannon/gauss_world.md6\";"));
    CHECK(has(x.out, "weaponFeedbackDamage = \"damage/weapons/gauss_direct\";"));
    CHECK(has(x.out, "ammoDecl = \"ammo/shared/cells\";"));
    CHECK(has(x.out, "fireRate = 0.75;"));
    CHECK(has(x.out, "weaponSlot = 6;"));
    CHECK(has(x.needs, "damage damage/weapons/gauss_direct"));
    CHECK(has(x.needs, "ammo ammo/shared/cells"));
    CHECK(first_sedef_need(x.needs, sedef_name, sizeof sedef_name));
    sedef = find_reg("snapEditorEntityDef", sedef_name);
    CHECK(sedef && has(sedef, "inherit = \"weapons/weapon_base\";"));
    release_res(&x);

    /* 6. type fx_emitter (also tests underscore in `sdk_first_type`!) */
    clear_regs();
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/sparks.decl",
        "{\n"
        "\ttype fx_emitter\n"
        "\tname \"Arc Sparks\"\n"
        "\tfx native(\"fx/snapmaps/fx/ambient_embers_fire\")\n"
        "\tstart_on yes\n"
        "\tscale 1.25\n"
        "}\n");
    CHECK(x.r == SH_LOOK_CHANGED);
    CHECK(has(x.out, "inherit = \"func/fx\";"));
    CHECK(has(x.out, "class = \"idEntityFx\";"));
    CHECK(has(x.out, "fxEffect = \"fx/snapmaps/fx/ambient_embers_fire\";"));
    CHECK(has(x.out, "startOn = true;"));
    CHECK(has(x.out, "x = 1.25;"));
    CHECK(has(x.needs, "fx fx/snapmaps/fx/ambient_embers_fire"));
    CHECK(first_sedef_need(x.needs, sedef_name, sizeof sedef_name));
    sedef = find_reg("snapEditorEntityDef", sedef_name);
    CHECK(sedef && has(sedef, "inherit = \"fx/fx_base\";"));
    release_res(&x);

    /* 7. type pickup, door, hazard */
    clear_regs();
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/mega_pack.decl",
        "{\n\ttype pickup\n\tname \"Mega Pack\"\n\titem coop/health/mega\n\trespawn_time 15\n}\n");
    CHECK(x.r == SH_LOOK_CHANGED && has(x.out, "entityStatic = \"coop/health/mega\";") && has(x.out, "respawnDelay = 15;"));
    CHECK(first_sedef_need(x.needs, sedef_name, sizeof sedef_name));
    release_res(&x);

    clear_regs();
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/boss_door.decl",
        "{\n\ttype door\n\tname \"Boss Gate\"\n\tmodel zion/objects/props_set/doors/snapdoors/hell_basic.md6\n\tlocked yes\n}\n");
    CHECK(x.r == SH_LOOK_CHANGED && has(x.out, "class = \"idInteractable_Obstacle_SnapDoor\";") && has(x.out, "startLocked = true;"));
    CHECK(first_sedef_need(x.needs, sedef_name, sizeof sedef_name));
    release_res(&x);

    clear_regs();
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/lava_jet.decl",
        "{\n\ttype hazard\n\tname \"Lava Jet\"\n\tdamage damage/zion/player/coop/hazard_fire\n\tdamage_scale 25\n\tinterval 500\n}\n");
    CHECK(x.r == SH_LOOK_CHANGED && has(x.out, "damageScale = 25;") && has(x.out, "damageInterval = 500;"));
    CHECK(first_sedef_need(x.needs, sedef_name, sizeof sedef_name));
    release_res(&x);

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

/* Every Level 1 archetype takes an optional `description`: the text its Toybox row shows, written as the row's
 * displayDescriptionTag and never into the entityDef. */
static void test_description(void)
{
    static const char *const KINDS[] = {
        "prop", "light", "trigger", "volume", "weapon", "pickup", "fx_emitter", "door", "hazard", "entity"
    };
    char sedef_name[96], text[400], path[160];
    const char *sedef;
    size_t i;
    res x;

    sdk_set_register(capture_reg);
    for (i = 0; i < sizeof KINDS / sizeof KINDS[0]; i++) {
        clear_regs();
        snprintf(path, sizeof path, "generated/decls/entitydef/mods/abcd1234/described_%s.decl", KINDS[i]);
        /* an SDK string runs to the next quote, so a backslash is the one character the row's text must escape */
        snprintf(text, sizeof text, "{\n\ttype %s\n\tdescription \"The mod's %s: 50\\50.\"\n\ttoybox yes\n}\n",
                 KINDS[i], KINDS[i]);
        x = compile_decl(path, text);
        if (x.r != SH_LOOK_CHANGED) fprintf(stderr, "  %s description r=%d why='%s'\n", KINDS[i], x.r, x.why);
        CHECK(x.r == SH_LOOK_CHANGED);
        CHECK(!has(x.out, "escription"));
        CHECK(first_sedef_need(x.needs, sedef_name, sizeof sedef_name));
        sedef = find_reg("snapEditorEntityDef", sedef_name);
        CHECK(sedef != NULL);
        snprintf(text, sizeof text, "\t\tdisplayDescriptionTag = \"The mod's %s: 50\\\\50.\";\n", KINDS[i]);
        CHECK(has(sedef, text));
        release_res(&x);
    }

    /* Without one the row has no description line, and a row that is off takes the field and writes nothing. */
    clear_regs();
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/plain_light.decl", "{\n\ttype light\n\tname \"Plain\"\n}\n");
    CHECK(x.r == SH_LOOK_CHANGED && first_sedef_need(x.needs, sedef_name, sizeof sedef_name));
    sedef = find_reg("snapEditorEntityDef", sedef_name);
    CHECK(sedef != NULL && !has(sedef, "displayDescriptionTag") && has(sedef, "\t\tdisplayNameTag = \"Plain\";\n"));
    release_res(&x);
    clear_regs();
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/hidden_light.decl",
                     "{\n\ttype light\n\tdescription \"Not listed.\"\n\ttoybox no\n}\n");
    CHECK(x.r == SH_LOOK_CHANGED && g_nregs == 0 && !has(x.out, "Not listed"));
    release_res(&x);

    /* It takes one string. */
    x = compile_decl("generated/decls/entitydef/mods/abcd1234/bad_desc.decl", "{\n\ttype prop\n\tdescription 4\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE && has(x.why, "'description' needs one name or quoted string."));
    release_res(&x);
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
    test_diagnostics_and_refusals();
    printf("sdk_archetypes_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
