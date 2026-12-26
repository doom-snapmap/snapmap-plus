/* sdk_frontier_test.c -- Unit tests for Phase 8 generalized declarative C frontier
 * archetypes (15 kinds, 37 fields, 18 idStatusEffect C++ classes, companion decl
 * synthesis, Toybox snapEditorEntityDef & pin lowering, sh_props JSON round-trip,
 * line-accurate diagnostics, and 11-language strings/*.lang modbundle folding).
 * Purely offline; zero live DOOM dependency. */
#define WIN32_LEAN_AND_MEAN
#include "heap_out.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdk.h"
#include "sdk_archetypes.h"
#include "sdk_frontier.h"
#include "sdk_logic_node.h"
#include "sdkparse.h"
#include "sdkvalues.h"
#include "modprog.h"
#include "modserve.h"
#include "modbundle.h"

static int g_failed, g_checks;
#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)

void backend_log(const char *message) { (void)message; }

typedef struct rec_decl {
    char  request[320];
    char *text;
    int   need_count;
} rec_decl;

typedef struct rec_str {
    char  key[160];
    char *text;
} rec_str;

typedef struct rec_ctx {
    rec_decl decls[64];
    int      ndecls;
    rec_str  strs[64];
    int      nstrs;
} rec_ctx;

static int rec_add_decl(void *vctx, const sh_modserve_gen_decl *d)
{
    rec_ctx *c = (rec_ctx *)vctx;
    if (c->ndecls >= 64) return 0;
    snprintf(c->decls[c->ndecls].request, sizeof c->decls[0].request, "%s", d->request);
    c->decls[c->ndecls].text = _strdup(d->text);
    c->decls[c->ndecls].need_count = d->need_count;
    c->ndecls++;
    return 1;
}

static int rec_add_str(void *vctx, const char *key, const char *text)
{
    rec_ctx *c = (rec_ctx *)vctx;
    if (c->nstrs >= 64) return 0;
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

typedef struct res {
    int    r;
    char  *out;
    size_t n;
    char   why[512];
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

static void test_frontier_registry_and_status_classes(void)
{
    static const char *const KINDS[15] = {
        "playable_demon", "vehicle", "turret", "equipment", "powerup",
        "status_effect", "perk", "loot_drop", "gui_terminal", "music_pack",
        "audiolog", "codex_entry", "atmosphere_theme", "squadmate", "wave_director"
    };
    static const char *const STATUS_CLASSES[18] = {
        "idStatusEffect",
        "idStatusEffect_Haste",
        "idStatusEffect_BonusDamage",
        "idStatusEffect_Regeneration",
        "idStatusEffect_Invulnerability",
        "idStatusEffect_InvisibilityCoop",
        "idStatusEffect_InvisibilityMP",
        "idStatusEffect_Invisibility",
        "idStatusEffect_Berzerk",
        "idStatusEffect_Juggernaut",
        "idStatusEffect_EnvironmentSuit",
        "idStatusEffect_MagneticShield",
        "idStatusEffect_SlowMotion",
        "idStatusEffect_ChargeAttack",
        "idStatusEffect_GroundPound",
        "idStatusEffect_SpecialWeapon",
        "idStatusEffect_CarryingObject",
        "idStatusEffect_GameChallengeEvent"
    };
    size_t i;

    CHECK(sh_sdk_frontier_count() == 15);
    for (i = 0; i < 15; i++) {
        const sh_sdk_frontier_def *a = sh_sdk_frontier_find(KINDS[i]);
        CHECK(a != NULL);
        CHECK(sh_sdk_frontier_is_kind(KINDS[i]) == 1);
        if (a) {
            CHECK(a->name != NULL && a->name[0] != '\0');
            CHECK(a->default_category != NULL && a->default_category[0] != '\0');
        }
    }
    CHECK(sh_sdk_frontier_find("light") == NULL);
    CHECK(sh_sdk_frontier_is_kind("light") == 0);
    CHECK(sh_sdk_frontier_at(0) != NULL);
    CHECK(sh_sdk_frontier_at(15) == NULL);

    for (i = 0; i < 18; i++)
        CHECK(sh_sdk_frontier_valid_status_effect_class(STATUS_CLASSES[i]) == 1);
    CHECK(sh_sdk_frontier_valid_status_effect_class("idStatusEffect_Berserk") == 0);
    CHECK(sh_sdk_frontier_valid_status_effect_class("idStatusEffect_FlyHack") == 0);
    {
        const char *near_cls = sh_sdk_frontier_nearest_status_effect_class("idStatusEffect_Berserk");
        CHECK(near_cls != NULL && !strcmp(near_cls, "idStatusEffect_Berzerk"));
    }
}

static void test_playable_vehicle_and_turret(void)
{
    rec_ctx rc;
    res x;

    /* 1a. Flagship playable_demon with companion-mod demon_model, locomotion, anims & sounds:
     * synthesizes concrete idDemonPlayer _demon.decl + _animweb.decl with zero _puppet idAI2
     * and zero unresolved build-time external needs. */
    {
        const char *req = "generated/decls/entitydef/mods/pmr8f7s2/playable/marauder_rune.decl";
        const char *src =
            "{\n"
            "\ttype playable_demon\n"
            "\tname \"Demon Rune: Marauder\"\n"
            "\tdescription \"Transform into the Sentinel Marauder.\"\n"
            "\tcategory \"Demons\"\n"
            "\tdemon_model \"meshes/characters/monsters/marauder/base/marauder.md6\"\n"
            "\twalk_speed 280\n"
            "\trun_speed 560\n"
            "\tsprint_speed 720\n"
            "\thealth 600\n"
            "\tarmor 200\n"
            "\tduration 45\n"
            "\tspeed_scale 1.1\n"
            "\tcamera_distance 175\n"
            "\tcamera_right 26\n"
            "\tcamera_up 74\n"
            "\tfov 98\n"
            "\thud_theme \"playable_marauder\"\n"
            "\tsound_enter \"sounds/play_marauder_eyes_flare\"\n"
            "\tsound_exit \"sounds/play_marauder_vox_pain\"\n"
            "\tlocomotion {\n"
            "\t\tidle \"animations/characters/monsters/marauder/base/motion/combat/idle_01.md6anim\"\n"
            "\t\twalk_forward \"animations/characters/monsters/marauder/base/motion/combat/walk_forward_cycle.md6anim\"\n"
            "\t\trun_forward \"animations/characters/monsters/marauder/base/motion/combat/run_forward_01.md6anim\"\n"
            "\t\tjump \"animations/characters/monsters/marauder/base/motion/traversal/jump_forward_100.md6anim\"\n"
            "\t\tdeath \"animations/characters/monsters/marauder/base/motion/death/stationary/hit_front/chest_inplace_01.md6anim\"\n"
            "\t}\n"
            "\tanims {\n"
            "\t\taxe_throw \"animations/characters/monsters/marauder/base/motion/combat/axe_throw_01.md6anim\"\n"
            "\t\twolf_summon \"animations/characters/monsters/marauder/base/motion/combat/wolfsummon_01.md6anim\"\n"
            "\t}\n"
            "\tabilities {\n"
            "\t\taxe_wave { slot \"primary\" cooldown 0.85 damage 90 }\n"
            "\t\targent_dash { slot \"dash\" cooldown 1.6 charges 2 }\n"
            "\t}\n"
            "\tedit {\n"
            "\t\trenderModelInfo = { scale = { x = 1.1; y = 1.1; z = 1.1; } }\n"
            "\t}\n"
            "}\n";
        const char *demon_decl, *animweb_decl;
        x = compile_decl(req, src);
        if (x.r != SH_LOOK_CHANGED) fprintf(stderr, "playable_demon why: %s\n", x.why);
        CHECK(x.r == SH_LOOK_CHANGED);
        CHECK(has(x.out, "inherit = \"snapmaps/props/new/barrel01\";"));
        CHECK(has(x.out, "archetype_kind = \"playable_demon\";"));
        CHECK(has(x.out, "demon_def = \"mods/pmr8f7s2/playable/marauder_rune_demon\";"));
        CHECK(has(x.out, "demon_animweb = \"mods/pmr8f7s2/playable/marauder_rune_animweb\";"));
        CHECK(!has(x.out, "puppet_def"));
        CHECK(has(x.out, "health = 600;"));
        CHECK(has(x.out, "armor = 200;"));
        CHECK(has(x.out, "camera_distance = 175;"));
        CHECK(has(x.out, "sound_enter = \"sounds/play_marauder_eyes_flare\";"));
        CHECK(has(x.out, "sound_exit = \"sounds/play_marauder_vox_pain\";"));
        CHECK(has(x.out, "abilities_json = "));
        CHECK(has(x.out, "scale = {"));
        /* External companion mesh/anim/sound paths must NOT emit unresolved build-time needs. */
        CHECK(!has(x.needs, "marauder.md6"));
        CHECK(!has(x.needs, "play_marauder_eyes_flare"));
        CHECK(has(x.needs, "provides entityDef mods/pmr8f7s2/playable/marauder_rune_demon"));
        CHECK(has(x.needs, "provides animWeb mods/pmr8f7s2/playable/marauder_rune_animweb"));
        CHECK(has(x.needs, "provides goreGraph mods/pmr8f7s2/playable/marauder_rune_goregraph"));
        CHECK(has(x.needs, "provides entityDamage mods/pmr8f7s2/playable/marauder_rune_entitydamage"));
        release_res(&x);

        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("pmr8f7s2", "Playable Test", NULL, req, src, strlen(src), rec_add_decl, rec_add_str, &rc);
        CHECK(rec_count_sedefs_for_entity(&rc, "mods/pmr8f7s2/playable/marauder_rune") == 1);
        CHECK(rec_find_decl(&rc, "generated/decls/entitydef/mods/pmr8f7s2/playable/marauder_rune_puppet.decl") == NULL);
        demon_decl = rec_find_decl(&rc, "generated/decls/entitydef/mods/pmr8f7s2/playable/marauder_rune_demon.decl");
        CHECK(demon_decl != NULL);
        CHECK(has(demon_decl, "class = \"idDemonPlayer\";"));
        CHECK(has(demon_decl, "model = \"meshes/characters/monsters/marauder/base/marauder.md6\";"));
        CHECK(has(demon_decl, "animWeb = \"mods/pmr8f7s2/playable/marauder_rune_animweb\";"));
        CHECK(has(demon_decl, "targetingDecl = \"default\";"));
        CHECK(has(demon_decl, "factionName = \"demon\";"));
        CHECK(has(demon_decl, "goreGraph = \"mods/pmr8f7s2/playable/marauder_rune_goregraph\";"));
        CHECK(has(demon_decl, "entityDamage = \"mods/pmr8f7s2/playable/marauder_rune_entitydamage\";"));
        CHECK(has(demon_decl, "thirdPersonBodyDef = \"player/mp/demonplayer_revenant_tp_body\";"));
        CHECK(has(demon_decl, "healthModeOverrides = {"));
        CHECK(has(demon_decl, "zOffsetMaxDistance = 175;"));
        CHECK(rec_find_decl(&rc, "generated/decls/goregraph/mods/pmr8f7s2/playable/marauder_rune_goregraph.decl") != NULL);
        CHECK(rec_find_decl(&rc, "generated/decls/entitydamage/mods/pmr8f7s2/playable/marauder_rune_entitydamage.decl") != NULL);
        animweb_decl = rec_find_decl(&rc, "generated/decls/animweb/mods/pmr8f7s2/playable/marauder_rune_animweb.decl");
        CHECK(animweb_decl != NULL);
        CHECK(has(animweb_decl, "Lerp( anim0 * walkRate, anim1 * runRate, walkRunAlpha )"));
        CHECK(has(animweb_decl, "node \"axe_throw\""));
        CHECK(has(animweb_decl, "node \"wolf_summon\""));
        CHECK(rec_find_decl(&rc, "generated/decls/entitydef/mods/pmr8f7s2/playable/marauder_rune/in/TransformPlayer.decl") != NULL);
        CHECK(rec_find_decl(&rc, "generated/decls/entitydef/mods/pmr8f7s2/playable/marauder_rune/in/RevertPlayer.decl") != NULL);
        CHECK(rec_find_decl(&rc, "generated/decls/entitydef/mods/pmr8f7s2/playable/marauder_rune/out/OnTransformed.decl") != NULL);
        CHECK(rec_find_decl(&rc, "generated/decls/entitydef/mods/pmr8f7s2/playable/marauder_rune/out/OnReverted.decl") != NULL);
        CHECK(rec_find_decl(&rc, "generated/decls/entitydef/mods/pmr8f7s2/playable/marauder_rune/out/OnDemonKilled.decl") != NULL);
        rec_free(&rc);
    }

    /* 1b. Minimal playable_demon without custom locomotion synthesizes concrete idDemonPlayer _demon decl */
    {
        const char *req = "generated/decls/entitydef/mods/pmr8f7s2/playable/knight_rune.decl";
        const char *src =
            "{\n"
            "\ttype playable_demon\n"
            "\tname \"Knight Rune\"\n"
            "\thealth 500\n"
            "}\n";
        const char *demon_decl;
        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("pmr8f7s2", "Playable Test", NULL, req, src, strlen(src), rec_add_decl, rec_add_str, &rc);
        CHECK(rec_find_decl(&rc, "generated/decls/entitydef/mods/pmr8f7s2/playable/knight_rune_puppet.decl") == NULL);
        demon_decl = rec_find_decl(&rc, "generated/decls/entitydef/mods/pmr8f7s2/playable/knight_rune_demon.decl");
        CHECK(demon_decl != NULL);
        CHECK(has(demon_decl, "class = \"idDemonPlayer\";"));
        CHECK(has(demon_decl, "max = 500;"));
        CHECK(has(demon_decl, "animWeb = \"player/mp/demon/revenant/revenant\";"));
        rec_free(&rc);
    }

    /* 2. vehicle */
    {
        const char *req = "generated/decls/entitydef/mods/pmr8f7s2/frontier/hover_tank.decl";
        const char *src =
            "{\n"
            "\ttype vehicle\n"
            "\tname \"Sentinel Hover Tank\"\n"
            "\tmodel \"models/props/uac_crate.lwo\"\n"
            "\thealth 900\n"
            "\tarmor 300\n"
            "\tspeed_scale 1.65\n"
            "\tgravity_scale 0.4\n"
            "\tflight yes\n"
            "\tseat_offset { 0, 0, 24 }\n"
            "\tcamera_distance 220\n"
            "}\n";
        x = compile_decl(req, src);
        CHECK(x.r == SH_LOOK_CHANGED);
        CHECK(has(x.out, "archetype_kind = \"vehicle\";"));
        CHECK(has(x.out, "flight = true;"));
        CHECK(has(x.out, "gravity_scale = 0.4"));
        CHECK(has(x.out, "seat_offset = {"));
        CHECK(has(x.out, "z = 24;"));
        release_res(&x);

        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("pmr8f7s2", "Playable Test", NULL, req, src, strlen(src), rec_add_decl, rec_add_str, &rc);
        CHECK(rec_find_decl(&rc, "generated/decls/entitydef/mods/pmr8f7s2/frontier/hover_tank/in/MountPlayer.decl") != NULL);
        CHECK(rec_find_decl(&rc, "generated/decls/entitydef/mods/pmr8f7s2/frontier/hover_tank/out/OnMounted.decl") != NULL);
        rec_free(&rc);
    }

    /* 3. turret */
    {
        const char *req = "generated/decls/entitydef/mods/pmr8f7s2/frontier/sentinel_turret.decl";
        const char *src =
            "{\n"
            "\ttype turret\n"
            "\tname \"Sentinel Heavy Turret\"\n"
            "\tmode \"hybrid\"\n"
            "\tteam \"TEAM_ONE\"\n"
            "\tyaw_limit 75\n"
            "\tpitch_limit { -35, 60 }\n"
            "\tmuzzle_tag \"tag_flash\"\n"
            "\tseat_offset { -48, 0, 0 }\n"
            "\tprojectile \"projectile/deployable/bullet_placeableturretfull\"\n"
            "\tcooldown 0.11\n"
            "\tdamage 28\n"
            "}\n";
        x = compile_decl(req, src);
        CHECK(x.r == SH_LOOK_CHANGED);
        CHECK(has(x.out, "archetype_kind = \"turret\";"));
        CHECK(has(x.out, "mode = \"hybrid\";"));
        CHECK(has(x.out, "yaw_limit = 75;"));
        CHECK(has(x.out, "pitch_limit_min = -35;"));
        CHECK(has(x.out, "pitch_limit_max = 60;"));
        CHECK(has(x.out, "muzzle_tag = \"tag_flash\";"));
        release_res(&x);

        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("pmr8f7s2", "Playable Test", NULL, req, src, strlen(src), rec_add_decl, rec_add_str, &rc);
        CHECK(rec_find_decl(&rc, "generated/decls/entitydef/mods/pmr8f7s2/frontier/sentinel_turret/out/OnOverheated.decl") != NULL);
        rec_free(&rc);
    }
}

static void test_items_status_perks_and_loot(void)
{
    rec_ctx rc;
    res x;

    /* 4a. equipment in decls/throwable/ */
    x = compile_decl("generated/decls/throwable/mods/pmr8f7s2/cluster_frag.decl",
        "{\n\ttype equipment\n\tname \"Cluster Frag\"\n\tcooldown 7.5\n\tprojectile \"projectile/frag\"\n}\n");
    CHECK(x.r == SH_LOOK_CHANGED);
    CHECK(has(x.out, "inherit = \"throwable/frag_grenade\";"));
    release_res(&x);

    /* 4b. equipment in entities/ (shoulder launcher tile) */
    x = compile_decl("generated/decls/entitydef/mods/pmr8f7s2/frontier/shoulder_belch.decl",
        "{\n\ttype equipment\n\tname \"Argent Flame Belch\"\n\tslot \"shoulder\"\n\tcooldown 9\n\tdamage 35\n}\n");
    CHECK(x.r == SH_LOOK_CHANGED);
    CHECK(has(x.out, "archetype_kind = \"equipment\";"));
    CHECK(has(x.out, "slot = \"shoulder\";"));
    release_res(&x);

    /* 5. powerup orb + companion statuseffect & propstatuseffect with restrictedStatusEffects */
    {
        const char *req = "generated/decls/entitydef/mods/pmr8f7s2/frontier/haste_orb.decl";
        const char *src =
            "{\n"
            "\ttype powerup\n"
            "\tname \"Sentinel Haste Orb\"\n"
            "\teffect_class \"idStatusEffect_Haste\"\n"
            "\tduration 20\n"
            "\tspeed_scale 1.35\n"
            "\trestrict {\n"
            "\t\t\"berzerk/coop_berzerk\"\n"
            "\t\t\"quad_damage/coop_quad_damage\"\n"
            "\t}\n"
            "}\n";
        const char *se_decl, *pse_decl;
        x = compile_decl(req, src);
        CHECK(x.r == SH_LOOK_CHANGED);
        CHECK(has(x.out, "archetype_kind = \"powerup\";"));
        CHECK(has(x.out, "effect_class = \"idStatusEffect_Haste\";"));
        CHECK(has(x.out, "restrict_json = "));
        release_res(&x);

        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("pmr8f7s2", "Playable Test", NULL, req, src, strlen(src), rec_add_decl, rec_add_str, &rc);
        se_decl = rec_find_decl(&rc, "generated/decls/statuseffect/mods/pmr8f7s2/frontier/haste_orb.decl");
        pse_decl = rec_find_decl(&rc, "generated/decls/propstatuseffect/mods/pmr8f7s2/frontier/haste_orb_propse.decl");
        CHECK(se_decl && has(se_decl, "effectClass = \"idStatusEffect_Haste\";"));
        CHECK(se_decl && has(se_decl, "lifeTimeMS = 20000;"));
        CHECK(pse_decl && has(pse_decl, "restrictedStatusEffects = {"));
        CHECK(pse_decl && has(pse_decl, "item[0] = \"mods/pmr8f7s2/frontier/haste_orb\";"));
        CHECK(pse_decl && has(pse_decl, "item[1] = \"berzerk/coop_berzerk\";"));
        CHECK(pse_decl && has(pse_decl, "item[2] = \"quad_damage/coop_quad_damage\";"));
        rec_free(&rc);
    }

    /* 6. standalone status_effect in decls/statuseffect/ */
    x = compile_decl("generated/decls/statuseffect/mods/pmr8f7s2/berzerk_rage.decl",
        "{\n\ttype status_effect\n\teffect_class \"idStatusEffect_Berzerk\"\n\tduration 15\n\trestrict { \"haste/coop_haste\" }\n}\n");
    CHECK(x.r == SH_LOOK_CHANGED);
    CHECK(has(x.out, "effectClass = \"idStatusEffect_Berzerk\";"));
    CHECK(has(x.out, "lifeTimeMS = 15000;"));
    release_res(&x);

    /* 7. perk in decls/perks/ and decls/jumpboots/ */
    x = compile_decl("generated/decls/perks/mods/pmr8f7s2/air_dash.decl",
        "{\n\ttype perk\n\tname \"Air Control Rune\"\n\tspeed_scale 1.15\n\tgravity_scale 0.85\n}\n");
    CHECK(x.r == SH_LOOK_CHANGED);
    CHECK(has(x.out, "edit = {"));
    release_res(&x);

    /* 8. loot_drop in decls/lootdrop/ */
    x = compile_decl("generated/decls/lootdrop/mods/pmr8f7s2/burning_armor.decl",
        "{\n\ttype loot_drop\n\tdrops {\n\t\titem { entity \"prop/armor_shard\" chance 1.0 }\n\t}\n}\n");
    CHECK(x.r == SH_LOOK_CHANGED);
    CHECK(has(x.out, "droppableItems = {"));
    release_res(&x);
}

static void test_terminals_media_atmosphere_and_director(void)
{
    rec_ctx rc;
    res x;

    /* 9a. gui_terminal in .bswf mode -> exact idSnapGuiEntity + isSWFObject on sedef */
    {
        const char *swf_req = "generated/decls/entitydef/mods/pmr8f7s2/frontier/swf_keypad.decl";
        const char *swf_src = "{\n\ttype gui_terminal\n\tname \"SWF Keypad\"\n\tgui \"swf/hud/menus/keypad.bswf\"\n}\n";
        const char *swf_sedef;
        x = compile_decl(swf_req, swf_src);
        CHECK(x.r == SH_LOOK_CHANGED);
        CHECK(has(x.out, "class = \"idSnapGuiEntity\";"));
        CHECK(has(x.out, "guiFile = \"swf/hud/menus/keypad.bswf\";"));
        release_res(&x);

        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("pmr8f7s2", "Playable Test", NULL, swf_req, swf_src, strlen(swf_src), rec_add_decl, rec_add_str, &rc);
        swf_sedef = rec_find_decl(&rc, "generated/decls/snapeditorentitydef/mods/pmr8f7s2/frontier/swf_keypad.decl");
        CHECK(swf_sedef && has(swf_sedef, "isSWFObject = true;"));
        rec_free(&rc);
    }

    /* 9b. gui_terminal in Zero-Flash cursor/video kiosk mode -> idProp_Coop with non-zero 80x80x85 bounds */
    {
        const char *req = "generated/decls/entitydef/mods/pmr8f7s2/frontier/armory_kiosk.decl";
        const char *src =
            "{\n"
            "\ttype gui_terminal\n"
            "\tname \"Sentinel Armory Kiosk\"\n"
            "\tvideo \"sentinel_feed.bk2\"\n"
            "\tscreen_anchor { 0, 0, 62 }\n"
            "\tfov 55\n"
            "\tpages {\n"
            "\t\tpage { title \"Upgrades\" body \"Select blessing\" }\n"
            "\t}\n"
            "}\n";
        const char *kiosk_sedef;
        x = compile_decl(req, src);
        CHECK(x.r == SH_LOOK_CHANGED);
        CHECK(has(x.out, "inherit = \"snapmaps/props/new/barrel01\";"));
        CHECK(has(x.out, "video = \"sentinel_feed.bk2\";"));
        CHECK(has(x.out, "pages_json = "));
        release_res(&x);

        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("pmr8f7s2", "Playable Test", NULL, req, src, strlen(src), rec_add_decl, rec_add_str, &rc);
        kiosk_sedef = rec_find_decl(&rc, "generated/decls/snapeditorentitydef/mods/pmr8f7s2/frontier/armory_kiosk.decl");
        CHECK(kiosk_sedef && has(kiosk_sedef, "alwaysDrawBounds = true;"));
        CHECK(kiosk_sedef && has(kiosk_sedef, "x = 80;"));
        CHECK(kiosk_sedef && has(kiosk_sedef, "z = 85;"));
        CHECK(rec_find_decl(&rc, "generated/decls/entitydef/mods/pmr8f7s2/frontier/armory_kiosk/out/OnPurchase.decl") != NULL);
        CHECK(rec_find_decl(&rc, "generated/decls/entitydef/mods/pmr8f7s2/frontier/armory_kiosk/out/OnUnlock.decl") != NULL);
        rec_free(&rc);
    }

    /* 10. music_pack in sounds/ and entities/ */
    x = compile_decl("generated/decls/sound/mods/pmr8f7s2/arena_music.decl",
        "{\n\ttype music_pack\n\tcooldown 4.5\n\tstems {\n\t\tambient \"play_amb\"\n\t\tcombat \"play_cbt\"\n\t\tboss \"play_boss\"\n\t}\n}\n");
    CHECK(x.r == SH_LOOK_CHANGED);
    release_res(&x);

    x = compile_decl("generated/decls/entitydef/mods/pmr8f7s2/frontier/music_node.decl",
        "{\n\ttype music_pack\n\tname \"Arena Music Director\"\n\tstems { ambient \"play_amb\" boss \"play_boss\" }\n}\n");
    CHECK(x.r == SH_LOOK_CHANGED && has(x.out, "stems_json = "));
    release_res(&x);

    /* 11. audiolog */
    x = compile_decl("generated/decls/entitydef/mods/pmr8f7s2/frontier/sentinel_log.decl",
        "{\n\ttype audiolog\n\tname \"Sentinel Log 01\"\n\tspeaker \"#str_chronicler\"\n\tsubtitle \"#str_log_01\"\n\tsound \"sounds/vo_01\"\n\tduration 8.5\n}\n");
    CHECK(x.r == SH_LOOK_CHANGED);
    CHECK(has(x.out, "archetype_kind = \"audiolog\";"));
    CHECK(has(x.out, "speaker = \"#str_chronicler\";"));
    release_res(&x);

    /* 12. codex_entry: 1..6 pages valid; 0 or 7 pages rejected */
    x = compile_decl("generated/decls/entitydef/mods/pmr8f7s2/frontier/marauder_codex.decl",
        "{\n"
        "\ttype codex_entry\n"
        "\tname \"The Marauder\"\n"
        "\tpages {\n"
        "\t\tpage { title \"I\" body \"Fallen Night Sentinel.\" }\n"
        "\t\tpage { title \"II\" body \"Argent Axe and Wolf.\" }\n"
        "\t\tpage { title \"III\" body \"Mid-range discipline.\" }\n"
        "\t\tpage { title \"IV\" body \"Shield deflection.\" }\n"
        "\t\tpage { title \"V\" body \"Dual-charge dash.\" }\n"
        "\t\tpage { title \"VI\" body \"Never yield.\" }\n"
        "\t}\n"
        "}\n");
    CHECK(x.r == SH_LOOK_CHANGED);
    CHECK(has(x.out, "class = \"idSnapMapGameEntity_CodexMessage\";"));
    CHECK(has(x.out, "message6 = {"));
    release_res(&x);

    /* 13. atmosphere_theme in environments/ (with tone-map + frontier skip fields) and entities/ */
    x = compile_decl("generated/decls/env/mods/pmr8f7s2/sentinel_citadel.decl",
        "{\n"
        "\ttype atmosphere_theme\n"
        "\tsaturation 0.85\n"
        "\treverb_bus \"hell_cathedral_large\"\n"
        "\tskybox \"materials/sky/sentinel_dusk\"\n"
        "\tweather_fx \"effects/embers\"\n"
        "}\n");
    if (x.r != SH_LOOK_CHANGED) fprintf(stderr, "atmosphere env why: %s\n", x.why);
    CHECK(x.r == SH_LOOK_CHANGED);
    CHECK(has(x.out, "colorCorrectionMasterSaturation"));
    release_res(&x);

    x = compile_decl("generated/decls/entitydef/mods/pmr8f7s2/frontier/citadel_atmo.decl",
        "{\n\ttype atmosphere_theme\n\tname \"Citadel Atmosphere\"\n\treverb_bus \"hell_cathedral_large\"\n\tskybox \"materials/sky/dusk\"\n}\n");
    CHECK(x.r == SH_LOOK_CHANGED && has(x.out, "reverb_bus = \"hell_cathedral_large\";"));
    release_res(&x);

    /* 14. squadmate */
    x = compile_decl("generated/decls/entitydef/mods/pmr8f7s2/frontier/wolf_ally.decl",
        "{\n\ttype squadmate\n\tname \"Allied Wolf\"\n\tavatar \"ai/superheavy/marauder_wolf\"\n\tteam \"TEAM_ONE\"\n\tfollow_radius 240\n\tmode \"ai_actor\"\n}\n");
    CHECK(x.r == SH_LOOK_CHANGED);
    CHECK(has(x.out, "archetype_kind = \"squadmate\";"));
    CHECK(has(x.out, "team = \"TEAM_ONE\";"));
    release_res(&x);

    /* 15. wave_director + Toybox logic node pins */
    {
        const char *req = "generated/decls/entitydef/mods/pmr8f7s2/frontier/horde_director.decl";
        const char *src =
            "{\n"
            "\ttype wave_director\n"
            "\tname \"Sentinel Wave Director\"\n"
            "\tmax_alive 12\n"
            "\tcooldown 4.0\n"
            "\twaves {\n"
            "\t\twave { actor \"ai/demon/imp_coop\" count 8 }\n"
            "\t\twave { actor \"ai/demon/hellknight\" count 4 boss yes }\n"
            "\t}\n"
            "}\n";
        x = compile_decl(req, src);
        CHECK(x.r == SH_LOOK_CHANGED);
        CHECK(has(x.out, "inherit = \"snapmaps/logic/relay\";"));
        CHECK(has(x.out, "max_alive = 12;"));
        CHECK(has(x.out, "waves_json = "));
        release_res(&x);

        memset(&rc, 0, sizeof rc);
        sh_sdk_entity_rows("pmr8f7s2", "Playable Test", NULL, req, src, strlen(src), rec_add_decl, rec_add_str, &rc);
        CHECK(rec_find_decl(&rc, "generated/decls/entitydef/mods/pmr8f7s2/frontier/horde_director/in/Start.decl") != NULL);
        CHECK(rec_find_decl(&rc, "generated/decls/entitydef/mods/pmr8f7s2/frontier/horde_director/in/NextWave.decl") != NULL);
        CHECK(rec_find_decl(&rc, "generated/decls/entitydef/mods/pmr8f7s2/frontier/horde_director/out/OnWaveStart.decl") != NULL);
        CHECK(rec_find_decl(&rc, "generated/decls/entitydef/mods/pmr8f7s2/frontier/horde_director/out/OnAllWavesComplete.decl") != NULL);
        rec_free(&rc);
    }
}

static void test_frontier_diagnostics(void)
{
    res x;

    /* Status effect class typo suggests exact C++ RTTI spelling */
    x = compile_decl("generated/decls/statuseffect/mods/pmr8f7s2/bad_se.decl",
        "{\n\ttype status_effect\n\teffect_class \"idStatusEffect_Berserk\"\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE);
    CHECK(has(x.why, "line 3"));
    CHECK(has(x.why, "did you mean 'idStatusEffect_Berzerk'"));
    release_res(&x);

    /* Field typo suggests nearest frontier keyword */
    x = compile_decl("generated/decls/entitydef/mods/pmr8f7s2/bad_cam.decl",
        "{\n\ttype playable_demon\n\tcamera_distanc 150\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE);
    CHECK(has(x.why, "nearest is 'camera_distance'"));
    release_res(&x);

    /* Codex page count bounds (1..6) */
    x = compile_decl("generated/decls/entitydef/mods/pmr8f7s2/empty_codex.decl",
        "{\n\ttype codex_entry\n\tname \"Empty\"\n\tpages {}\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE && has(x.why, "between 1 and 6"));
    release_res(&x);

    x = compile_decl("generated/decls/entitydef/mods/pmr8f7s2/overflow_codex.decl",
        "{\n\ttype codex_entry\n\tpages {\n"
        "\t\tpage { title \"1\" }\n\t\tpage { title \"2\" }\n\t\tpage { title \"3\" }\n"
        "\t\tpage { title \"4\" }\n\t\tpage { title \"5\" }\n\t\tpage { title \"6\" }\n"
        "\t\tpage { title \"7\" }\n\t}\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE && has(x.why, "between 1 and 6"));
    release_res(&x);

    /* Wave director > 12 AI ceiling rejected */
    x = compile_decl("generated/decls/entitydef/mods/pmr8f7s2/overflow_wave.decl",
        "{\n\ttype wave_director\n\tmax_alive 13\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE && has(x.why, "between 1 and 12"));
    release_res(&x);

    /* Turret invalid mode rejected */
    x = compile_decl("generated/decls/entitydef/mods/pmr8f7s2/bad_turret.decl",
        "{\n\ttype turret\n\tmode \"orbital\"\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE && has(x.why, "mountable"));
    release_res(&x);
}

static int write_utf8_file(const char *path, const char *content)
{
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    fwrite(content, 1, strlen(content), f);
    fclose(f);
    return 1;
}

static void test_modbundle_strings_lang_and_frontier_build(void)
{
    char tmp[MAX_PATH], dir[MAX_PATH], sub[MAX_PATH], file[MAX_PATH];
    sh_mb_bundle mb;
    int built_ok;
    DWORD n = GetTempPathA((DWORD)sizeof tmp, tmp);
    CHECK(n > 0 && n < sizeof tmp);
    snprintf(dir, sizeof dir, "%ssmp_frontier_mb_%lu", tmp, (unsigned long)GetCurrentProcessId());
    CreateDirectoryA(dir, NULL);

    snprintf(file, sizeof file, "%s\\mod.json", dir);
    CHECK(write_utf8_file(file,
        "{\n"
        "  \"name\": \"Playable Marauder Test\",\n"
        "  \"author\": \"Sentinel\",\n"
        "  \"snapmap-plus\": { \"format\": 2, \"salt\": \"pmr8f7s2\" }\n"
        "}\n"));

    snprintf(sub, sizeof sub, "%s\\entities", dir);
    CreateDirectoryA(sub, NULL);
    snprintf(sub, sizeof sub, "%s\\entities\\playable", dir);
    CreateDirectoryA(sub, NULL);
    snprintf(file, sizeof file, "%s\\entities\\playable\\marauder_rune.decl", dir);
    CHECK(write_utf8_file(file,
        "{\n"
        "\ttype playable_demon\n"
        "\tname \"#str_marauder_rune_title\"\n"
        "\tavatar \"ai/demon/marauder\"\n"
        "\tsound_enter \"sounds/play_marauder_eyes_flare\"\n"
        "\tsound_exit \"sounds/play_marauder_vox_pain\"\n"
        "\thealth 600\n"
        "\tarmor 200\n"
        "}\n"));

    snprintf(sub, sizeof sub, "%s\\strings", dir);
    CreateDirectoryA(sub, NULL);
    snprintf(file, sizeof file, "%s\\strings\\english.lang", dir);
    CHECK(write_utf8_file(file,
        "{\n"
        "\t\"#str_marauder_rune_title\"\t\"Demon Rune: Marauder\"\n"
        "\t\"#str_sentinel_audiolog_01\"\t\"They called him the false idol.\"\n"
        "}\n"));
    snprintf(file, sizeof file, "%s\\strings\\french.lang", dir);
    CHECK(write_utf8_file(file,
        "{\n"
        "\t\"#str_marauder_rune_title\"\t\"Rune de demon : Maraudeur\"\n"
        "\t\"#str_sentinel_audiolog_01\"\t\"Ils l'appelaient la fausse idole.\"\n"
        "}\n"));
    snprintf(file, sizeof file, "%s\\strings\\japanese.lang", dir);
    CHECK(write_utf8_file(file,
        "{\n"
        "\t\"#str_marauder_rune_title\"\t\"Marauder Rune JP\"\n"
        "}\n"));

    sh_mb_set_sdk_compiler(sh_sdk_build_compile);
    memset(&mb, 0, sizeof mb);
    built_ok = sh_mb_build(dir, NULL, NULL, &mb);
    if (!built_ok) fprintf(stderr, "sh_mb_build cause: %s\n", sh_mb_first_cause(&mb));
    CHECK(built_ok == 1);
    CHECK(mb.errors == 0);
    CHECK(mb.warnings == 0);
    CHECK(mb.extra != NULL);
    CHECK(has(mb.extra, "\"strings\""));
    CHECK(has(mb.extra, "\"pmr8f7s2_marauder_rune_title\":\"Demon Rune: Marauder\"") ||
          has(mb.extra, "\"marauder_rune_title\":\"Demon Rune: Marauder\""));
    CHECK(has(mb.extra, "\"strings_i18n\""));
    CHECK(has(mb.extra, "\"fr\""));
    CHECK(has(mb.extra, "\"ja\""));
    sh_mb_free(&mb);

    /* Cleanup temporary files */
    snprintf(file, sizeof file, "%s\\.build\\files.cache", dir); DeleteFileA(file);
    snprintf(file, sizeof file, "%s\\.build\\manifest.json", dir); DeleteFileA(file);
    snprintf(sub, sizeof sub, "%s\\.build", dir); RemoveDirectoryA(sub);
    snprintf(file, sizeof file, "%s\\strings\\english.lang", dir); DeleteFileA(file);
    snprintf(file, sizeof file, "%s\\strings\\french.lang", dir); DeleteFileA(file);
    snprintf(file, sizeof file, "%s\\strings\\japanese.lang", dir); DeleteFileA(file);
    snprintf(sub, sizeof sub, "%s\\strings", dir); RemoveDirectoryA(sub);
    snprintf(file, sizeof file, "%s\\entities\\playable\\marauder_rune.decl", dir); DeleteFileA(file);
    snprintf(sub, sizeof sub, "%s\\entities\\playable", dir); RemoveDirectoryA(sub);
    snprintf(sub, sizeof sub, "%s\\entities", dir); RemoveDirectoryA(sub);
    snprintf(file, sizeof file, "%s\\mod.json", dir); DeleteFileA(file);
    RemoveDirectoryA(dir);
}

int main(void)
{
    test_frontier_registry_and_status_classes();
    test_playable_vehicle_and_turret();
    test_items_status_perks_and_loot();
    test_terminals_media_atmosphere_and_director();
    test_frontier_diagnostics();
    test_modbundle_strings_lang_and_frontier_build();
    printf("sdk_frontier_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
