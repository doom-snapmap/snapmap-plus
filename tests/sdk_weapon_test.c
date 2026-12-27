/* sdk_weapon_test.c -- unit tests for the real DOOM 2016 `type weapon` SDK compiler
 * (sdk_weapon.c + sdk.c): real idDeclWeapon fields, optional `mod <id>` variants,
 * companion pickup chain (`propItem`, static & drop pickup `entityDef`s, spawner
 * `entityDef`), Toybox `snapEditorEntityDef` rows, `#str_` registration, raw `edit`
 * escape hatch, `toybox false`, and validation diagnostics. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdk.h"
#include "sdk_weapon.h"
#include "sdk_archetypes.h"
#include "modserve.h"

static int g_checks, g_failed;
#define CHECK(x) do { g_checks++; if (!(x)) { g_failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

void backend_log(const char *message) { (void)message; }

static int has(const char *hay, const char *needle)
{
    return hay && needle && strstr(hay, needle) != NULL;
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

static const char *rec_find_str_text(const rec_ctx *c, const char *text)
{
    int i;
    for (i = 0; i < c->nstrs; i++)
        if (c->strs[i].text && !strcmp(c->strs[i].text, text)) return c->strs[i].key;
    return NULL;
}

static void test_full_weapon_family_and_mods(void)
{
    const char *src =
        "{\n"
        "\ttype weapon\n"
        "\tname \"Arc Lance\"\n"
        "\tdescription \"Fires focused arc bolts.\"\n"
        "\tbase \"weapon/player/coop/loadout/pistol_mp_base\"\n"
        "\tviewmodel \"mods/abcd1234/arc_lance_1p.md6\"\n"
        "\tworldmodel \"mods/abcd1234/arc_lance_3p.md6\"\n"
        "\tpickup_model \"mods/abcd1234/arc_lance_world.md6\"\n"
        "\tsubweb \"arc_lance\"\n"
        "\tammo \"ammo/player/coop/loadout/pistol_mp_base\"\n"
        "\tclip 30\n"
        "\tfire_interval 420\n"
        "\tslot 3\n"
        "\tfamily \"WEAPON_FAMILY_PISTOL\"\n"
        "\tsecondary \"NULL\"\n"
        "\tfx \"mods/abcd1234/arc_1p\"\n"
        "\tfx_3rd \"mods/abcd1234/arc_3p\"\n"
        "\treticle \"weaponreticle/mp/pistol_base\"\n"
        "\ticon \"mods/abcd1234/icon_arc_lance\"\n"
        "\tcategory \"Custom Arms\"\n"
        "\tedit {\n"
        "\t\thandsFovScale = 0.65;\n"
        "\t\trecoilAngles = {\n"
        "\t\t\tpitch = -1.2;\n"
        "\t\t}\n"
        "\t}\n"
        "\tmod overcharge {\n"
        "\t\tname \"Arc Lance (Overcharge)\"\n"
        "\t\tdescription \"Adds a high-voltage secondary discharge.\"\n"
        "\t\tsecondary \"mods/abcd1234/arc_overcharge_sec\"\n"
        "\t\tfx \"mods/abcd1234/arc_overcharge_1p\"\n"
        "\t\treticle \"weaponreticle/mp/pistol_charge\"\n"
        "\t\tedit {\n"
        "\t\t\tfiringInterval = 500;\n"
        "\t\t}\n"
        "\t}\n"
        "\tmod silent_aux {\n"
        "\t\tname \"Arc Aux\"\n"
        "\t\ttoybox false\n"
        "\t}\n"
        "}\n";
    const char *req = "generated/decls/entitydef/mods/abcd1234/arc_lance.decl";
    char *out = NULL, *needs = NULL;
    size_t out_len = 0;
    char why[256] = "";
    int r;
    rec_ctx rc;
    const char *wpn, *prop, *pk, *drop, *sedef, *m1_wpn, *m1_sedef, *m2_wpn;
    const char *k_name, *k_desc, *k_cat, *k_m1_name, *k_m1_desc;

    /* type weapon is compiled by sdk_weapon rather than the generic archetype table */
    CHECK(sh_sdk_archetype_find("weapon") == NULL);

    /* sh_sdk_compile on entitydef path emits genuine idSnapMapGameEntity_Spawner */
    r = sh_sdk_compile(req, src, strlen(src), &out, &out_len, why, sizeof why, NULL, &needs);
    CHECK(r == SH_LOOK_CHANGED && out != NULL);
    CHECK(has(out, "class = \"idSnapMapGameEntity_Spawner\";"));
    CHECK(has(out, "entityStatic = \"mods/abcd1234/arc_lance_pickup\";"));
    CHECK(has(out, "entityPinata = \"mods/abcd1234/arc_lance_drop\";"));
    CHECK(has(out, "useableComponentDecl = \"mods/abcd1234/arc_lance\";"));
    CHECK(has(out, "renderModelToUse = \"mods/abcd1234/arc_lance_world.md6\";"));
    /* External needs + synthesized provides reported cleanly */
    CHECK(has(needs, "md6Def mods/abcd1234/arc_lance_1p.md6"));
    CHECK(has(needs, "md6Def mods/abcd1234/arc_lance_3p.md6"));
    CHECK(has(needs, "ammo ammo/player/coop/loadout/pistol_mp_base"));
    CHECK(has(needs, "fx mods/abcd1234/arc_1p"));
    CHECK(has(needs, "fx mods/abcd1234/arc_3p"));
    CHECK(has(needs, "weaponReticle weaponreticle/mp/pistol_base"));
    CHECK(has(needs, "provides weapon mods/abcd1234/arc_lance"));
    CHECK(has(needs, "provides weapon mods/abcd1234/arc_lance_overcharge"));
    CHECK(has(needs, "provides propItem mods/abcd1234/arc_lance"));
    free(out);
    free(needs);

    /* sh_sdk_entity_rows emits full family + strings */
    memset(&rc, 0, sizeof rc);
    sh_sdk_entity_rows("abcd1234", "TestMod", "#str_cat", req, src, strlen(src), rec_add_decl, rec_add_str, &rc);

    wpn = rec_find_decl(&rc, "generated/decls/weapon/mods/abcd1234/arc_lance.decl");
    prop = rec_find_decl(&rc, "generated/decls/propitem/mods/abcd1234/arc_lance.decl");
    pk = rec_find_decl(&rc, "generated/decls/entitydef/mods/abcd1234/arc_lance_pickup.decl");
    drop = rec_find_decl(&rc, "generated/decls/entitydef/mods/abcd1234/arc_lance_drop.decl");
    sedef = rec_find_decl(&rc, "generated/decls/snapeditorentitydef/mods/abcd1234/arc_lance.decl");
    m1_wpn = rec_find_decl(&rc, "generated/decls/weapon/mods/abcd1234/arc_lance_overcharge.decl");
    m1_sedef = rec_find_decl(&rc, "generated/decls/snapeditorentitydef/mods/abcd1234/arc_lance_overcharge.decl");
    m2_wpn = rec_find_decl(&rc, "generated/decls/weapon/mods/abcd1234/arc_lance_silent_aux.decl");

    CHECK(wpn != NULL && prop != NULL && pk != NULL && drop != NULL && sedef != NULL);
    CHECK(m1_wpn != NULL && m1_sedef != NULL && m2_wpn != NULL);
    /* silent_aux had toybox false: no Toybox row or pickup spawner emitted for it */
    CHECK(rec_find_decl(&rc, "generated/decls/snapeditorentitydef/mods/abcd1234/arc_lance_silent_aux.decl") == NULL);

    /* Verify strings registered */
    k_name = rec_find_str_text(&rc, "Arc Lance");
    k_desc = rec_find_str_text(&rc, "Fires focused arc bolts.");
    k_cat  = rec_find_str_text(&rc, "Custom Arms");
    k_m1_name = rec_find_str_text(&rc, "Arc Lance (Overcharge)");
    k_m1_desc = rec_find_str_text(&rc, "Adds a high-voltage secondary discharge.");
    CHECK(k_name && k_desc && k_cat && k_m1_name && k_m1_desc);

    /* Verify genuine DOOM 2016 idDeclWeapon fields (and NO invented fields!) */
    CHECK(has(wpn, "inherit = \"weapon/player/coop/loadout/pistol_mp_base\";"));
    CHECK(has(wpn, "displayName = \"#str_"));
    CHECK(has(wpn, "entityDef = \"mods/abcd1234/arc_lance_drop\";"));
    CHECK(has(wpn, "handsModelMD6 = \"mods/abcd1234/arc_lance_1p.md6\";"));
    CHECK(has(wpn, "thirdPersonMD6 = \"mods/abcd1234/arc_lance_3p.md6\";"));
    CHECK(has(wpn, "weaponEntityDef = \"mods/abcd1234/arc_lance_3p\";"));
    {
        const char *went = rec_find_decl(&rc, "generated/decls/entitydef/mods/abcd1234/arc_lance_3p.decl");
        CHECK(went != NULL);
        CHECK(has(went, "inherit = \"weapons/weaponent\";"));
        CHECK(has(went, "model = \"mods/abcd1234/arc_lance_3p.md6\";"));
    }
    CHECK(has(wpn, "subweb_normal = \"arc_lance\";"));
    CHECK(has(wpn, "initialAmmoDecl = \"ammo/player/coop/loadout/pistol_mp_base\";"));
    CHECK(has(wpn, "validAmmoDecl = \"ammo/player/coop/loadout/pistol_mp_base\";"));
    CHECK(has(wpn, "firingInterval = 420;"));
    CHECK(has(wpn, "noAmmoCache = false;") && has(wpn, "infiniteAmmo = false;"));
    CHECK(has(wpn, "clipSize = 30;") && has(wpn, "ammoPerReload = 30;") && has(wpn, "ammoPerShot = 1;"));
    /* Variants inherit the magazine with the rest of the base weapon. */
    CHECK(!has(m1_wpn, "clipSize") && !has(m2_wpn, "clipSize"));
    CHECK(has(wpn, "weaponSelectionGroup = \"WEAPONSELECTIONGROUP_3\";"));
    CHECK(has(wpn, "snapWeaponFamily = \"WEAPON_FAMILY_PISTOL\";"));
    CHECK(has(wpn, "secondaryFireDecl = NULL;"));
    CHECK(has(wpn, "weaponFX = \"mods/abcd1234/arc_1p\";"));
    CHECK(has(wpn, "thirdPersonWeaponFX = \"mods/abcd1234/arc_3p\";"));
    CHECK(has(wpn, "reticle = \"weaponreticle/mp/pistol_base\";"));
    CHECK(has(wpn, "icon = \"mods/abcd1234/icon_arc_lance\";"));
    CHECK(has(wpn, "iconDetails = \"mods/abcd1234/icon_arc_lance\";"));
    CHECK(has(wpn, "handsFovScale = 0.65;"));
    CHECK(has(wpn, "pitch = -1.2;"));
    /* Ensure zero bogus legacy fields */
    CHECK(!has(wpn, "firstPersonModel") && !has(wpn, "thirdPersonModel") && !has(wpn, "weaponSlot"));

    /* Verify companion propItem + pickups + Toybox row */
    CHECK(has(prop, "inherit = \"weapon/coop/base\";"));
    CHECK(has(prop, "inventoryDecl = \"mods/abcd1234/arc_lance\";"));
    CHECK(has(pk, "inherit = \"coop/pickup/default\";"));
    CHECK(has(pk, "model = \"mods/abcd1234/arc_lance_world.md6\";"));
    CHECK(has(pk, "useableComponentDecl = \"mods/abcd1234/arc_lance\";"));
    CHECK(has(drop, "inherit = \"coop/pickup/default_drop\";"));
    CHECK(has(sedef, "inherit = \"weapons/weapon_base\";"));
    CHECK(has(sedef, "entityDef = \"mods/abcd1234/arc_lance\";"));
    CHECK(has(sedef, "displayNameTag = \"#str_"));
    CHECK(has(sedef, "displayDescriptionTag = \"#str_"));
    CHECK(has(sedef, "renderModelName = \"mods/abcd1234/arc_lance_world.md6\";"));

    /* Verify mod variant weapon inherits primary */
    CHECK(has(m1_wpn, "inherit = \"mods/abcd1234/arc_lance\";"));
    CHECK(has(m1_wpn, "secondaryFireDecl = \"mods/abcd1234/arc_overcharge_sec\";"));
    CHECK(has(m1_wpn, "weaponFX = \"mods/abcd1234/arc_overcharge_1p\";"));
    CHECK(has(m1_wpn, "reticle = \"weaponreticle/mp/pistol_charge\";"));
    CHECK(has(m1_wpn, "firingInterval = 500;"));
    CHECK(has(m2_wpn, "inherit = \"mods/abcd1234/arc_lance\";"));
    CHECK(!has(m2_wpn, "entityDef ="));

    rec_free(&rc);
}

static void test_toybox_off_and_weapon_path_compile(void)
{
    const char *src =
        "{\n"
        "\ttype weapon\n"
        "\tname \"Sidearm\"\n"
        "\tworldmodel \"mods/abcd1234/sidearm_3p.md6\"\n"
        "\ttoybox false\n"
        "}\n";
    char *out = NULL;
    size_t out_len = 0;
    char why[256] = "";
    rec_ctx rc;

    /* Direct compile on generated/decls/weapon/ path emits the idDeclWeapon directly */
    int r = sh_sdk_compile("generated/decls/weapon/mods/abcd1234/sidearm.decl",
                           src, strlen(src), &out, &out_len, why, sizeof why, NULL, NULL);
    CHECK(r == SH_LOOK_CHANGED && out != NULL);
    CHECK(has(out, "inherit = \"weapon/player/coop/loadout/pistol_mp_base\";"));
    CHECK(has(out, "thirdPersonMD6 = \"mods/abcd1234/sidearm_3p.md6\";"));
    free(out);

    /* entity_rows emits primary weapon decl, but NO Toybox row or pickup chain when toybox false */
    memset(&rc, 0, sizeof rc);
    sh_sdk_entity_rows("abcd1234", "TestMod", "#str_cat",
                       "generated/decls/entitydef/mods/abcd1234/sidearm.decl",
                       src, strlen(src), rec_add_decl, rec_add_str, &rc);
    CHECK(rec_find_decl(&rc, "generated/decls/weapon/mods/abcd1234/sidearm.decl") != NULL);
    CHECK(rec_find_decl(&rc, "generated/decls/snapeditorentitydef/mods/abcd1234/sidearm.decl") == NULL);
    CHECK(rec_find_decl(&rc, "generated/decls/propitem/mods/abcd1234/sidearm.decl") == NULL);
    rec_free(&rc);
}

static void test_diagnostics(void)
{
    const char *req = "generated/decls/entitydef/mods/abcd1234/bad.decl";
    char *out = NULL;
    char why[256] = "";
    int r;

    /* Slot out of range */
    r = sh_sdk_compile(req, "{\n\ttype weapon\n\tslot 12\n}\n", 26, &out, NULL, why, sizeof why, NULL, NULL);
    CHECK(r == SH_LOOK_MISTAKE && has(why, "'slot' needs an integer from 0 to 9"));
    free(out); out = NULL;

    const char *bad_clip[] = { "{type weapon, clip 30}", "{type weapon, ammo cells, clip 0}",
        "{type weapon, ammo cells, clip 1.5}", "{type weapon, ammo cells, clip 12, clip 3}" };
    for (int i = 0; i < (int)_countof(bad_clip); ++i) {
        r = sh_sdk_compile(req, bad_clip[i], strlen(bad_clip[i]), &out, NULL, why, sizeof why, NULL, NULL);
        CHECK(r == SH_LOOK_MISTAKE && has(why, "clip"));
        free(out); out = NULL;
    }
    /* Negative fire_interval */
    r = sh_sdk_compile(req, "{\n\ttype weapon\n\tfire_interval -5\n}\n", 35, &out, NULL, why, sizeof why, NULL, NULL);
    CHECK(r == SH_LOOK_MISTAKE && has(why, "'fire_interval' needs a positive duration"));
    free(out); out = NULL;

    /* Unknown field typo suggestion */
    r = sh_sdk_compile(req, "{\n\ttype weapon\n\treticl \"x\"\n}\n", 28, &out, NULL, why, sizeof why, NULL, NULL);
    CHECK(r == SH_LOOK_MISTAKE && has(why, "nearest is 'reticle'"));
    free(out); out = NULL;

    /* Duplicate mod block */
    {
        const char *dup = "{\n\ttype weapon\n\tmod alt { }\n\tmod alt { }\n}\n";
        r = sh_sdk_compile(req, dup, strlen(dup), &out, NULL, why, sizeof why, NULL, NULL);
        CHECK(r == SH_LOOK_MISTAKE && has(why, "duplicate weapon mod 'alt'"));
        free(out); out = NULL;
    }

    /* Unknown field inside mod block */
    {
        const char *badm = "{\n\ttype weapon\n\tmod alt {\n\t\tslot 2\n\t}\n}\n";
        r = sh_sdk_compile(req, badm, strlen(badm), &out, NULL, why, sizeof why, NULL, NULL);
        CHECK(r == SH_LOOK_MISTAKE && has(why, "not a field of a weapon mod"));
        free(out); out = NULL;
    }
}

static void test_weapon_archetype_props(void)
{
    const char *src =
        "{\n"
        "\ttype weapon\n"
        "\tname \"Intro Shotgun\"\n"
        "\tplay_pickup_animation true\n"
        "\tstarting_ammo 16\n"
        "\tmod alt {\n"
        "\t\tname \"Intro Shotgun Alt\"\n"
        "\t\tplay_intro false\n"
        "\t}\n"
        "}\n";
    sh_weapon_result res;
    char why[256] = "";
    int r = sh_sdk_weapon_build("generated/decls/entitydef/mods/abcd1234/intro_sg.decl",
                                src, strlen(src), &res, why, sizeof why, NULL);
    CHECK(r == SH_LOOK_CHANGED);
    CHECK(has(res.weapon_text, "useIntroBringUp = true;"));
    CHECK(has(res.spawner_text, "sh_props = {"));
    CHECK(has(res.spawner_text, "play_pickup_animation = true;"));
    CHECK(has(res.spawner_text, "starting_ammo = 16;"));
    CHECK(res.nvariants == 1);
    if (res.nvariants == 1) {
        CHECK(has(res.variants[0].weapon_text, "useIntroBringUp = false;"));
        CHECK(has(res.variants[0].spawner_text, "play_pickup_animation = false;"));
        CHECK(has(res.variants[0].spawner_text, "starting_ammo = 16;"));
    }
    sh_sdk_weapon_free(&res);
}

#include "sdk_weapon_rig.inc"

int main(void)
{
    test_full_weapon_family_and_mods();
    test_toybox_off_and_weapon_path_compile();
    test_weapon_archetype_props();
    test_rig();
    test_diagnostics();
    printf("sdk_weapon_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
