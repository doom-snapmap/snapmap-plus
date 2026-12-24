/* modenemy.c -- Snapmap+ entityDef Enemy Archetype Compiler (`type enemy`).
 * Pure C; compiles clean author specs into native DOOM 2016 entityDef text and
 * registers derived stock-convention FX and teleport-in decls through
 * sdk_register. */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modenemy.h"
#include "modlook.h"
#include "sdkvalues.h"
#include "sdkparse.h"
#include "enemy_placement.h"

typedef struct standin_spec {
    const char *key;
    const char *inherit_def;
    const char *behavior;
    const char *threat;
    int         mappings;
    int         chainsaw_overheat_ms;
    double      default_height;
    double      default_fov;
} standin_spec;

static const standin_spec k_standins[] = {
    { "imp", "ai/demon/imp_coop", "behaviors/zion/imp/demon_imp", "threat/imp", 26, 1000,  76.0, 120.0 },
    { "zombie", "ai/zombie/scientist_coop", "behaviors/zion/zombie/default", "threat/zombie", 23, 1000,  74.0, 110.0 },
    { "hellknight", "ai/demon/hellknight_coop", "behaviors/zion/hellknight/default", "threat/hellknight", 11, 1250, 112.0, 120.0 },
    { "pinky", "ai/demon/pinky_coop", "behaviors/zion/pinky/default", "threat/pinky", 8, 1250,  86.0, 120.0 },
    { "revenant", "ai/demon/revenant_coop", "behaviors/zion/revenant/default", "threat/revenant", 13, 1250, 118.0, 120.0 },
    { "cacodemon", "ai/demon/cacodemon_coop", "behaviors/zion/cacodemon/default", "threat/cacodemon", 8, 1250,  96.0, 140.0 },
    { "lostsoul", "ai/demon/lostsoul_coop", "behaviors/zion/lostsoul/default", "threat/lostsoul", 6, 1000,  48.0, 160.0 },
    { "mancubus", "ai/demon/mancubus_coop", "behaviors/zion/mancubus/cyber", "threat/mancubus", 6, 1250, 144.0, 120.0 },
    { "baron", "ai/demon/baron_coop", "behaviors/zion/baron/default", "threat/baron", 6, 1250, 152.0, 120.0 },
    { "cybermancubus", "ai/demon/mancubus_cyber_coop", "behaviors/zion/mancubus/default", "threat/mancubus_cyber", 6, 1250, 144.0, 120.0 },
    { "spectre", "ai/demon/pinky_spectre_coop", "behaviors/zion/pinky/default", "threat/pinky_spectre", 8, 1250,  86.0, 120.0 },
    { "summoner", "ai/demon/archvile_coop", "behaviors/zion/archvile/default", "threat/archvile", 12, 4000, 114.0, 130.0 },
};

static const standin_spec *find_standin(const char *s)
{
    size_t i;
    for (i = 0; i < sizeof k_standins / sizeof k_standins[0]; i++)
        if (!_stricmp(s, k_standins[i].key)) return &k_standins[i];
    return NULL;
}

static const char *monster_type_for_fuel(int fuel)
{
    if (fuel == 1) return "AI_MONSTER_GENERIC";
    if (fuel == 3) return "AI_MONSTER_HELLKNIGHT";
    if (fuel == 5) return "AI_MONSTER_BARON";
    if (fuel == 10) return "AI_MONSTER_CYBERDEMON";
    return NULL;
}

/* The first death condition can arrive alone. Either fast path cancels
 * its delayed fade. The engine owns shadow and corpse removal. */
#define DEATH_FAST "{ num = 2; item[0] = \"FX_START_DEATH_2\"; item[1] = \"FX_START_DEATH_BFG\"; }"
#define DEATH_RAMP " group = \"burnaway\"; type = \"FX_RENDERPARM\"; fadeInTime = 0.95;" \
    " color = { x = 0; y = 0; z = 0; w = 0; } renderParmParms = { declRenderParm = \"deathfadeopacity\"; }\n"
static const char k_stock_burnaway_fx[] =
    "{ edit = { editEvents = { num = 4;\n"
    "item[0] = { name = \"death_burn_fade\"; duration = 10;" DEATH_RAMP
    " delay = { x = 0.1; y = 0.1; } startCondition = " DEATH_FAST " }\n"
    "item[1] = { name = \"sound_burn_away\"; group = \"burnaway\"; type = \"FX_SOUND\";"
    " startCondition = " DEATH_FAST " soundParms = { sound = \"play_imp_burn_away\"; } }\n"
    "item[2] = { name = \"death_fire_light\"; group = \"burnaway\"; type = \"FX_LIGHT\";"
    " startCondition = " DEATH_FAST " delay = { x = 0.8; y = 0.8; } duration = 0.8;"
    " color = { x = 1; y = 0.12; z = 0.013; } lightParms = { intensity = 5; radius = { x = 160; y = 160; z = 160; } } }\n"
    "item[3] = { name = \"death_post_idle\"; duration = 20;" DEATH_RAMP
    " delay = { x = 3.1; y = 3.1; } startCondition = { num = 1; item[0] = \"FX_START_DEATH_1\"; }"
    " stopCondition = " DEATH_FAST " }\n} } }\n";
#undef DEATH_RAMP
#undef DEATH_FAST

static int parse_yes_no(const sdk_item *it, int *out, sdk_doc *d, char *why, size_t why_len)
{
    char w[64];
    sdk_text(&it->atoms[0], w, sizeof w);
    if (it->count == 2 && sdk_is(&it->atoms[1], SDK_W(V_YES))) { *out = 1; return 1; }
    if (it->count == 2 && sdk_is(&it->atoms[1], SDK_W(V_NO))) { *out = 0; return 1; }
    sdk_say(why, why_len, d, it->line, "'%s' takes yes or no.", w);
    return 0;
}

static int parse_text_val(const sdk_item *it, char *dst, size_t cap, sdk_doc *d, char *why, size_t why_len)
{
    char w[64];
    sdk_text(&it->atoms[0], w, sizeof w);
    if (it->count != 2 || (it->atoms[1].kind != SDK_A_WORD && it->atoms[1].kind != SDK_A_STRING)) {
        sdk_say(why, why_len, d, it->line, "'%s' needs one name or quoted string.", w);
        return 0;
    }
    sdk_text(&it->atoms[1], dst, cap);
    return 1;
}

static void append_need(sdk_buf *nb, const char *type, const char *name)
{
    if (nb && type && name && name[0]) sdk_printf(nb, "%s %s\n", type, name);
}

static int compile_enemy(const char *path, const char *text, size_t len, char **out, size_t *out_len,
                         char *why, size_t why_len, char **needs)
{
    static const sdk_word_id FIELDS[] = {
        SDK_A_NAME, SDK_A_STANDIN, SDK_A_HEALTH, SDK_F_MODEL, SDK_A_ANIMWEB, SDK_A_FX,
        SDK_A_GORE, SDK_A_DAMAGE, SDK_A_BEHAVIOR, SDK_A_TARGETING, SDK_A_FOV,
        SDK_A_CHAINSAW_FUEL, SDK_A_DROPS, SDK_A_BURNAWAY, SDK_A_TELEPORT_IN,
        SDK_A_HEIGHT, SDK_A_STAGGER, SDK_A_SCRIPTED_COMBAT
    };
    sdk_doc d;
    sdk_buf b = { 0 }, nb = { 0 };
    const standin_spec *st = &k_standins[0]; /* imp default */
    char name[128] = "", model[192] = "", animweb[192] = "", fx[192] = "", gore[192] = "";
    char dmg[192] = "", behavior[192] = "", targeting[192] = "";
    double health = -1.0, fov = -1.0, height = -1.0;
    int fuel = -1, drops = 1, burnaway = 1, teleport_in = 1, stagger = 1, scripted = 1;
    enemy_placement place;
    int r;
    size_t i;

    r = sdk_parse(path, text, len, &d, why, why_len);
    if (r < 0) return SH_LOOK_OOM;
    if (r == 0) return SH_LOOK_MISTAKE;
    if (!enemy_placement_read(&d, &place, why, why_len)) goto mistake;

    for (i = 1; i < d.root->count; i++) {
        const sdk_item *it = &d.root->items[i];
        char w[64];
        size_t k;
        int known = 0;
        if (!it->count) continue;
        if (enemy_placement_field(it->atoms) >= 0) continue;
        sdk_text(&it->atoms[0], w, sizeof w);
        for (k = 0; k < sizeof FIELDS / sizeof FIELDS[0]; k++)
            if (sdk_is(&it->atoms[0], sdk_word(FIELDS[k]))) known = 1;
        if (!known) {
            const char *cand[24], *near;
            for (k = 0; k < sizeof FIELDS / sizeof FIELDS[0]; k++) cand[k] = sdk_word(FIELDS[k]);
            near = it->atoms[0].kind == SDK_A_WORD ? sdk_nearest(it->atoms[0].p, it->atoms[0].n, cand, k) : NULL;
            if (near) sdk_say(why, why_len, &d, it->line, "'%s' is not a field of an enemy; the nearest is '%s'.", w, near);
            else sdk_say(why, why_len, &d, it->line, "'%s' is not a field of an enemy.", w);
            goto mistake;
        }
        if (sdk_is(&it->atoms[0], SDK_W(A_NAME))) {
            if (!parse_text_val(it, name, sizeof name, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_STANDIN))) {
            char sk[64];
            if (!parse_text_val(it, sk, sizeof sk, &d, why, why_len)) goto mistake;
            st = find_standin(sk);
            if (!st) {
                sdk_say(why, why_len, &d, it->line,
                        "'%s' is not a stock stand-in (use imp, baron, cacodemon, mancubus, pinky, revenant, hellknight, lostsoul, zombie, cybermancubus, spectre, or summoner).", sk);
                goto mistake;
            }
        } else if (sdk_is(&it->atoms[0], SDK_W(A_HEALTH))) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || !(it->atoms[1].num > 0)) {
                sdk_say(why, why_len, &d, it->line, "'health' needs one positive number.");
                goto mistake;
            }
            health = it->atoms[1].num;
        } else if (sdk_is(&it->atoms[0], SDK_W(F_MODEL))) {
            if (!parse_text_val(it, model, sizeof model, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_ANIMWEB))) {
            if (!parse_text_val(it, animweb, sizeof animweb, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_FX))) {
            if (!parse_text_val(it, fx, sizeof fx, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_GORE))) {
            if (!parse_text_val(it, gore, sizeof gore, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_DAMAGE))) {
            if (!parse_text_val(it, dmg, sizeof dmg, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_BEHAVIOR))) {
            if (!parse_text_val(it, behavior, sizeof behavior, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_TARGETING))) {
            if (!parse_text_val(it, targeting, sizeof targeting, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_FOV))) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || it->atoms[1].num < 10 || it->atoms[1].num > 360) {
                sdk_say(why, why_len, &d, it->line, "'fov' needs a field of view in degrees from 10 to 360.");
                goto mistake;
            }
            fov = it->atoms[1].num;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_HEIGHT))) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || !(it->atoms[1].num > 0)) {
                sdk_say(why, why_len, &d, it->line, "'height' needs a positive height in DOOM units.");
                goto mistake;
            }
            height = it->atoms[1].num;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_CHAINSAW_FUEL))) {
            int f;
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER) {
                sdk_say(why, why_len, &d, it->line, "'chainsaw_fuel' must be 1, 3, 5, or 10.");
                goto mistake;
            }
            f = (int)it->atoms[1].num;
            if (f != 1 && f != 3 && f != 5 && f != 10) {
                sdk_say(why, why_len, &d, it->line, "'chainsaw_fuel' must be 1, 3, 5, or 10.");
                goto mistake;
            }
            fuel = f;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_DROPS))) {
            if (!parse_yes_no(it, &drops, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_BURNAWAY))) {
            if (!parse_yes_no(it, &burnaway, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_TELEPORT_IN))) {
            if (!parse_yes_no(it, &teleport_in, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_STAGGER))) {
            if (!parse_yes_no(it, &stagger, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_SCRIPTED_COMBAT))) {
            if (!parse_yes_no(it, &scripted, &d, why, why_len)) goto mistake;
        }
    }

    if (fov < 0) fov = st->default_fov;
    if (height < 0) height = st->default_height;
    if (place.joint[0] && (!dmg[0] || !targeting[0])) {
        const char *logical = strstr(path, "entitydef/");
        char derived[192];
        logical = logical ? logical + strlen("entitydef/") : path;
        const char *id = !strncmp(logical, "mods/", 5) ? strchr(logical + 5, '/') : NULL;
        size_t n = strlen(logical);
        if (!model[0] || !id || strlen(id) <= 6 || _stricmp(logical + n - 5, ".decl") ||
            snprintf(derived, sizeof derived, "%.*s/_enemy/%.*s", (int)(id - logical), logical,
                     (int)(n - (size_t)(id - logical) - 6), id + 1) >= (int)sizeof derived - 4) {
            sdk_say(why, why_len, &d, d.root->line, "Give this enemy a model and a short entities/ path to use head_joint.");
            goto mistake;
        }
        if (!dmg[0]) strcpy_s(dmg, sizeof dmg, derived);
        if (!targeting[0]) strcpy_s(targeting, sizeof targeting, derived);
        snprintf(model, sizeof model, "%s.md6", derived);
    }

    /* Monster type is on idDeclAIBehavior. Preserve the stand-in's behavior
     * unless the author selects another one. */
    if (fuel > 0 || scripted) {
        const char *type = monster_type_for_fuel(fuel), *reg;
        char decl[512];
        snprintf(decl, sizeof decl, "{ inherit = \"%s\"; edit = { %s%s%s%s } }\n",
                 behavior[0] ? behavior : st->behavior,
                 scripted ? "aiFSMManagerDeclLayersConfig = \"common\"; " : "",
                 type ? "monsterType = \"" : "", type ? type : "", type ? "\";" : "");
        reg = sdk_register("aiBehavior", decl);
        if (!reg) { b.oom = 1; goto done; }
        snprintf(behavior, sizeof behavior, "%s", reg);
        append_need(&nb, "aiBehavior", reg);
    }

    /* Three starts, including a delayed fallback for the first death event. */
    if (burnaway && !fx[0]) {
        const char *reg = sdk_register("fx", k_stock_burnaway_fx);
        if (reg) {
            snprintf(fx, sizeof fx, "%s", reg);
            append_need(&nb, "fx", reg);
        }
    }

    /* Derived height-scaled teleport-in spawn FX entityDef when teleport_in=yes. */
    {
        char tp_def[192] = "";
        if (teleport_in) {
            char tp_text[256], sbuf[32];
            double scalar = height / 144.0;
            if (scalar < 0.1) scalar = 0.1;
            sdk_fmt(sbuf, sizeof sbuf, scalar);
            snprintf(tp_text, sizeof tp_text,
                     "{\n\tinherit = \"zion/ai/spawnfx/default_mancubus\";\n\tedit = {\n\t\tfxSizeScalar = %s;\n\t}\n}\n",
                     sbuf);
            {
                const char *reg = sdk_register("entityDef", tp_text);
                if (reg) {
                    snprintf(tp_def, sizeof tp_def, "%s", reg);
                    append_need(&nb, "entityDef", reg);
                }
            }
        }

        sdk_printf(&b, "// Snapmap+ enemy archetype (standin: %s)\n{\n", st->key);
        sdk_printf(&b, "\tinherit = \"%s\";\n", st->inherit_def);
        sdk_printf(&b, "\tedit = {\n");
        if (name[0]) sdk_printf(&b, "\t\tnpcName = \"%s\";\n", name);
        if (targeting[0]) sdk_printf(&b, "\t\ttargetingDecl = \"%s\";\n", targeting);
        if (model[0]) {
            sdk_printf(&b, "\t\trenderModelInfo = {\n\t\t\tmodel = \"%s\";\n\t\t}\n", model);
        }
        if (fx[0]) sdk_printf(&b, "\t\tfxDecl = \"%s\";\n", fx);
        if (gore[0]) sdk_printf(&b, "\t\tgoreComponent = {\n\t\t\tgoreGraph = \"%s\";\n\t\t}\n", gore);
        /* Mandatory SnapMap co-op conventions: horde tracking + glory-kill outline + loot drops */
        sdk_printf(&b, "\t\tsuperScriptObjects = {\n\t\t\tnum = 1;\n\t\t\titem[0] = {\n\t\t\t\tobject = \"horde_enemy_tracking\";\n\t\t\t}\n\t\t}\n");
        sdk_printf(&b, "\t\toutlineModel = {\n\t\t\tdeclOutline = \"outlines/actoroutlines_coop\";\n\t\t}\n");
        if (drops) {
            sdk_printf(&b,
                "\t\tlootDropComponent = {\n"
                "\t\t\tdroppableItems = {\n"
                "\t\t\t\tnum = 5;\n"
                "\t\t\t\titem[0] = \"zion/coop/ammo_small_explicit\";\n"
                "\t\t\t\titem[1] = \"zion/coop/armor_small_explicit\";\n"
                "\t\t\t\titem[2] = \"zion/coop/health_small_explicit\";\n"
                "\t\t\t\titem[3] = \"zion/coop/ammo_small_glorykill\";\n"
                "\t\t\t\titem[4] = \"zion/coop/health_small_glorykill\";\n"
                "\t\t\t}\n"
                "\t\t}\n");
        } else {
            sdk_printf(&b, "\t\tlootDropComponent = {\n\t\t\tmaxDroppedItems = 0;\n\t\t\tdropRandomLoot = false;\n\t\t\tdroppableItems = {\n\t\t\t\tnum = 0;\n\t\t\t}\n\t\t}\n");
        }
        if (health > 0) {
            char hbuf[32];
            sdk_fmt(hbuf, sizeof hbuf, health);
            sdk_printf(&b, "\t\taiHealth = { components = { components[0] = { max = %s; starting = %s; } } }\n", hbuf, hbuf);
        }
        if (dmg[0]) sdk_printf(&b, "\t\tactorEditable = { entityDamageComponent = { entityDamage = \"%s\"; } }\n", dmg);
        sdk_printf(&b, "\t\taiConstants = {\n");
        /* 13954591: append after the active inherited mappings. Keep the
         * donor's plasma, siphon and default tables intact. The fourth
         * name is the co-op damage decl's threat override. */
        {
            static const char *const names[] = {
                "damage/zion/firearm/sp/bfg_charge_sphere_arc",
                "damage/player/mp/power/bfg_tendril",
                "damage/player/coop/loadout/bfg_mp_base_tendril",
                "damage/zion/firearm/sp/bfg_charge_sphere_arc_zapping"
            };
            const char *reg;
            sdk_buf threat = {0};
            int j;
            sdk_printf(&threat, "{ inherit = \"%s\"; edit = { mappings = { num = %d;\n", st->threat, st->mappings + 4);
            for (j = 0; j < 4; j++)
                sdk_printf(&threat, "item[%d] = { damageDecl = \"%s\"; table = { reactions = { num = 1; "
                           "item[0] = { totalDamageNeeded = 0; reaction = \"PAIN_STUN_LOOP\"; } } } }\n",
                           st->mappings + j, names[j]);
            sdk_printf(&threat, "} } }\n");
            reg = threat.oom ? NULL : sdk_register("aiThreatManagement", threat.p);
            free(threat.p);
            if (!reg) { b.oom = 1; goto done; }
            append_need(&nb, "aiThreatManagement", reg);
            sdk_printf(&b, "\t\t\tthreatManagementDecls = { num = 1; item[0] = { name = \"default\";\n\t\t\t\tdecl = \"%s\"; } }\n", reg);
        }
        sdk_printf(&b, "\t\t\tcombat = {\n\t\t\t\tchainsawMSToOverheat = %d;\n\t\t\t}\n", st->chainsaw_overheat_ms);
        if (animweb[0]) sdk_printf(&b, "\t\t\tanimation = {\n\t\t\t\tanimWebs = { animWebs[0] = \"%s\"; }\n\t\t\t}\n", animweb);
        sdk_printf(&b, "\t\t}\n");
        sdk_printf(&b, "\t\taiEditable = {\n");
        sdk_printf(&b, "\t\t\tmovement = {\n\t\t\t\tattackPathBlockers = true;\n\t\t\t}\n");
        {
            char fbuf[32];
            sdk_fmt(fbuf, sizeof fbuf, fov);
            sdk_printf(&b, "\t\t\tperception = {\n\t\t\t\tfieldOfView = {\n\t\t\t\t\tvalue = %s;\n\t\t\t\t}\n\t\t\t}\n", fbuf);
        }
        if (tp_def[0]) sdk_printf(&b, "\t\t\tspawnSettings = {\n\t\t\t\tspawnFXEntityDef = \"%s\";\n\t\t\t}\n", tp_def);
        if (!stagger) sdk_printf(&b, "\t\t\tstaggerEnabled = false;\n");
        if (behavior[0]) sdk_printf(&b, "\t\t\tbehaviors = {\n\t\t\t\tdecl = \"%s\";\n\t\t\t}\n", behavior);
        if (scripted) {
            sdk_printf(&b, "\t\t\ttempMemoryData = {\n\t\t\t\tnum = 1;\n\t\t\t\titem[0] = {\n\t\t\t\t\tkey = \"smp_scripted_combat\";\n\t\t\t\t\tvalue = 1;\n\t\t\t\t}\n\t\t\t}\n");
        }
        sdk_printf(&b, "\t\t}\n");
        sdk_printf(&b, "\t}\n}\n");
    }

done:
    if (b.oom || nb.oom) { free(b.p); free(nb.p); sdk_doc_free(&d); return SH_LOOK_OOM; }
    *out = b.p;
    if (out_len) *out_len = b.n;
    if (needs && nb.n) *needs = nb.p; else free(nb.p);
    sdk_doc_free(&d);
    return SH_LOOK_CHANGED;
mistake:
    free(b.p);
    free(nb.p);
    sdk_doc_free(&d);
    return SH_LOOK_MISTAKE;
}

int sh_archetype_compile(const char *path, const char *text, size_t len, char **out, size_t *out_len, char *why,
                         size_t why_len, char **needs)
{
    char kind[32];
    *out = NULL;
    if (out_len) *out_len = 0;
    if (needs) *needs = NULL;
    if (why && why_len) why[0] = 0;
    if (!sdk_first_type(text, len, kind, sizeof kind)) return SH_LOOK_SAME;
    if (!strcmp(kind, SDK_W(KIND_ENEMY)))
        return compile_enemy(path, text, len, out, out_len, why, why_len, needs);
    return SH_LOOK_SAME;
}
