/* modenemy.c -- Snapmap+ entityDef Archetype Compilers (`type enemy`,
 * `type entity`, `type weapon`). Pure C; compiles clean author specs into
 * native DOOM 2016 entityDef text and registers derived stock-convention FX
 * and teleport-in decls through sh_modprog_register_decl. */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modenemy.h"
#include "modlook.h"
#include "modprog.h"
#include "sdkparse.h"

typedef struct standin_spec {
    const char *key;
    const char *inherit_def;
    const char *faction;
    const char *monster_type;
    const char *death_stat;
    const char *targeting;
    int         chainsaw_overheat_ms;
    double      default_height;
    double      default_fov;
} standin_spec;

static const standin_spec k_standins[] = {
    { "imp",          "ai/demon/imp_coop",          "demon_imp",          "AI_MONSTER_GENERIC",   "STAT_AI_KILLS_IMP",          "ai/imp",          1000,  76.0, 120.0 },
    { "zombie",       "ai/demon/zombie_earth_coop", "demon_zombie",       "AI_MONSTER_GENERIC",   "STAT_AI_KILLS_ZOMBIE",       "ai/zombie",       1000,  74.0, 110.0 },
    { "hellknight",   "ai/demon/hellknight_coop",   "demon_hellknight",   "AI_MONSTER_HELLKNIGHT","STAT_AI_KILLS_HELLKNIGHT",   "ai/hellknight",   1250, 112.0, 120.0 },
    { "pinky",        "ai/demon/pinky_coop",        "demon_pinky",        "AI_MONSTER_PINKY",     "STAT_AI_KILLS_PINKY",        "ai/pinky",        1250,  86.0, 120.0 },
    { "revenant",     "ai/demon/revenant_coop",     "demon_revenant",     "AI_MONSTER_REVENANT",  "STAT_AI_KILLS_REVENANT",     "ai/revenant",     1250, 118.0, 120.0 },
    { "cacodemon",    "ai/demon/cacodemon_coop",    "demon_cacodemon",    "AI_MONSTER_CACODEMON", "STAT_AI_KILLS_CACODEMON",    "ai/cacodemon",    1250,  96.0, 140.0 },
    { "lostsoul",     "ai/demon/lostsoul_coop",     "demon_lostsoul",     "AI_MONSTER_LOSTSOUL",  "STAT_AI_KILLS_LOSTSOUL",     "ai/lostsoul",     1000,  48.0, 160.0 },
    { "mancubus",     "ai/demon/mancubus_coop",     "demon_mancubus",     "AI_MONSTER_MANCUBUS",  "STAT_AI_KILLS_MANCUBUS",     "ai/mancubus",     1250, 144.0, 120.0 },
    { "baron",        "ai/demon/baron_coop",        "demon_baron",        "AI_MONSTER_BARON",     "STAT_AI_KILLS_BARON",        "ai/baron",        1250, 152.0, 120.0 },
    { "cybermancubus","ai/demon/cybermancubus_coop","demon_cybermancubus","AI_MONSTER_MANCUBUS",  "STAT_AI_KILLS_CYBERMANCUBUS","ai/mancubus",     1250, 144.0, 120.0 },
    { "spectre",      "ai/demon/pinky_spectre_coop","demon_pinky",        "AI_MONSTER_PINKY_SPECTRE","STAT_AI_KILLS_SPECTRE",   "ai/pinky",        1250,  86.0, 120.0 },
    { "summoner",     "ai/demon/archvile_coop",     "demon_archvile",     "AI_MONSTER_ARCHVILE",  "STAT_AI_KILLS_ARCHVILE",     "ai/archvile",     4000, 114.0, 130.0 },
};

static const standin_spec *find_standin(const char *s)
{
    size_t i;
    for (i = 0; i < sizeof k_standins / sizeof k_standins[0]; i++)
        if (!_stricmp(s, k_standins[i].key)) return &k_standins[i];
    return NULL;
}

static const char *monster_type_for_fuel(int fuel, const standin_spec *st)
{
    if (fuel == 1) return "AI_MONSTER_GENERIC";
    if (fuel == 3) return "AI_MONSTER_HELLKNIGHT";
    if (fuel == 5) return "AI_MONSTER_BARON";
    if (fuel == 10) return "AI_MONSTER_CYBERDEMON";
    return st ? st->monster_type : "AI_MONSTER_GENERIC";
}

/* Canonical DOOM 2016 FX_START_DEATH_2 burn-away decl shared by stock SnapMap demons. */
static const char k_stock_burnaway_fx[] =
    "{\n"
    "\tedit = {\n"
    "\t\titems = {\n"
    "\t\t\tnum = 3;\n"
    "\t\t\titem[0] = {\n"
    "\t\t\t\tname = \"death_burn_fade\";\n"
    "\t\t\t\tgroup = \"burnaway\";\n"
    "\t\t\t\ttype = \"FX_RENDERPARM\";\n"
    "\t\t\t\tstartCondition = {\n\t\t\t\t\tnum = 1;\n\t\t\t\t\titem[0] = \"FX_START_DEATH_2\";\n\t\t\t\t}\n"
    "\t\t\t\tdelay = {\n\t\t\t\t\tx = 0.6;\n\t\t\t\t\ty = 0.6;\n\t\t\t\t}\n"
    "\t\t\t\tduration = 1;\n"
    "\t\t\t\tdeclRenderParm = \"deathfadeopacity\";\n"
    "\t\t\t\trenderParmValue = {\n\t\t\t\t\tx = 0;\n\t\t\t\t\ty = 0;\n\t\t\t\t\tz = 0;\n\t\t\t\t\tw = 0;\n\t\t\t\t}\n"
    "\t\t\t\tfadeInTime = 1;\n"
    "\t\t\t}\n"
    "\t\t\titem[1] = {\n"
    "\t\t\t\tname = \"sound_burn_away\";\n"
    "\t\t\t\tgroup = \"burnaway\";\n"
    "\t\t\t\ttype = \"FX_SOUND\";\n"
    "\t\t\t\tstartCondition = {\n\t\t\t\t\tnum = 1;\n\t\t\t\t\titem[0] = \"FX_START_DEATH_2\";\n\t\t\t\t}\n"
    "\t\t\t\tsoundName = \"play_imp_burn_away\";\n"
    "\t\t\t}\n"
    "\t\t\titem[2] = {\n"
    "\t\t\t\tname = \"death_fire_light\";\n"
    "\t\t\t\tgroup = \"burnaway\";\n"
    "\t\t\t\ttype = \"FX_LIGHT\";\n"
    "\t\t\t\tstartCondition = {\n\t\t\t\t\tnum = 1;\n\t\t\t\t\titem[0] = \"FX_START_DEATH_2\";\n\t\t\t\t}\n"
    "\t\t\t\tdelay = {\n\t\t\t\t\tx = 0.8;\n\t\t\t\t\ty = 0.8;\n\t\t\t\t}\n"
    "\t\t\t\tduration = 0.8;\n"
    "\t\t\t\tlightColor = {\n\t\t\t\t\tr = 1;\n\t\t\t\t\tg = 0.35;\n\t\t\t\t\tb = 0.05;\n\t\t\t\t}\n"
    "\t\t\t\tlightRadius = {\n\t\t\t\t\tx = 160;\n\t\t\t\t\ty = 160;\n\t\t\t\t\tz = 160;\n\t\t\t\t}\n"
    "\t\t\t}\n"
    "\t\t}\n"
    "\t}\n"
    "}\n";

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
    int r;
    size_t i;

    r = sdk_parse(path, text, len, &d, why, why_len);
    if (r < 0) return SH_LOOK_OOM;
    if (r == 0) return SH_LOOK_MISTAKE;

    for (i = 1; i < d.root->count; i++) {
        const sdk_item *it = &d.root->items[i];
        char w[64];
        size_t k;
        int known = 0;
        if (!it->count) continue;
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

    /* Derived stock-convention FX_START_DEATH_2 burn-away FX decl when burnaway=yes and no custom fx given. */
    if (burnaway && !fx[0]) {
        const char *reg = sh_modprog_register_decl("fx", k_stock_burnaway_fx);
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
                const char *reg = sh_modprog_register_decl("entityDef", tp_text);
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
        sdk_printf(&b, "\t\tfactionName = \"%s\";\n", st->faction);
        sdk_printf(&b, "\t\ttargetingDecl = \"%s\";\n", targeting[0] ? targeting : st->targeting);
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
        if (health > 0 || dmg[0]) {
            sdk_printf(&b, "\t\tactorEditable = {\n");
            if (health > 0) {
                char hbuf[32];
                sdk_fmt(hbuf, sizeof hbuf, health);
                sdk_printf(&b, "\t\t\thealth = {\n\t\t\t\tcomponents = {\n\t\t\t\t\tAI_HEALTH_HITPOINTS = {\n\t\t\t\t\t\tmax = %s;\n\t\t\t\t\t\tstarting = %s;\n\t\t\t\t\t}\n\t\t\t\t}\n\t\t\t}\n", hbuf, hbuf);
            }
            if (dmg[0]) sdk_printf(&b, "\t\t\tentityDamageComponent = {\n\t\t\t\tentityDamage = \"%s\";\n\t\t\t}\n", dmg);
            sdk_printf(&b, "\t\t}\n");
        }
        sdk_printf(&b, "\t\taiConstants = {\n");
        sdk_printf(&b, "\t\t\taiDeathStat = \"%s\";\n", st->death_stat);
        sdk_printf(&b, "\t\t\tcombat = {\n\t\t\t\tchainsawMSToOverheat = %d;\n\t\t\t}\n", st->chainsaw_overheat_ms);
        if (animweb[0]) sdk_printf(&b, "\t\t\tanimation = {\n\t\t\t\tanimWebDecl = \"%s\";\n\t\t\t}\n", animweb);
        sdk_printf(&b, "\t\t}\n");
        sdk_printf(&b, "\t\taiEditable = {\n");
        sdk_printf(&b, "\t\t\tmovement = {\n\t\t\t\tattackPathBlockers = true;\n\t\t\t}\n");
        {
            char fbuf[32];
            sdk_fmt(fbuf, sizeof fbuf, fov);
            sdk_printf(&b, "\t\t\tperception = {\n\t\t\t\tfieldOfView = {\n\t\t\t\t\tvalue = %s;\n\t\t\t\t}\n\t\t\t}\n", fbuf);
        }
        if (tp_def[0]) sdk_printf(&b, "\t\t\tspawnSettings = {\n\t\t\t\tspawnFXEntityDef = \"%s\";\n\t\t\t}\n", tp_def);
        if (!stagger) sdk_printf(&b, "\t\t\tallowStagger = false;\n");
        if (behavior[0]) sdk_printf(&b, "\t\t\tbehaviors = {\n\t\t\t\tdecl = \"%s\";\n\t\t\t}\n", behavior);
        if (scripted) {
            sdk_printf(&b, "\t\t\ttempMemoryData = {\n\t\t\t\tnum = 1;\n\t\t\t\titem[0] = {\n\t\t\t\t\tkeyName = \"smp_scripted_combat\";\n\t\t\t\t\tintVal = 1;\n\t\t\t\t}\n\t\t\t}\n");
        }
        sdk_printf(&b, "\t\t}\n");
        sdk_printf(&b, "\t\tmonsterType = \"%s\";\n", monster_type_for_fuel(fuel, st));
        sdk_printf(&b, "\t}\n}\n");
    }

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

static int compile_entity(const char *path, const char *text, size_t len, char **out, size_t *out_len,
                          char *why, size_t why_len)
{
    static const sdk_word_id FIELDS[] = {
        SDK_A_BASE, SDK_F_MODEL, SDK_F_MATERIAL, SDK_A_HEALTH, SDK_A_FX, SDK_F_SOUND, SDK_A_SCALE
    };
    sdk_doc d;
    sdk_buf b = { 0 };
    char base[192] = "prop/static", model[192] = "", mat[192] = "", fx[192] = "", snd[192] = "";
    double health = -1.0, scale = -1.0;
    int r;
    size_t i;

    r = sdk_parse(path, text, len, &d, why, why_len);
    if (r < 0) return SH_LOOK_OOM;
    if (r == 0) return SH_LOOK_MISTAKE;

    for (i = 1; i < d.root->count; i++) {
        const sdk_item *it = &d.root->items[i];
        char w[64];
        size_t k;
        int known = 0;
        if (!it->count) continue;
        sdk_text(&it->atoms[0], w, sizeof w);
        for (k = 0; k < sizeof FIELDS / sizeof FIELDS[0]; k++)
            if (sdk_is(&it->atoms[0], sdk_word(FIELDS[k]))) known = 1;
        if (!known) {
            const char *cand[12], *near;
            for (k = 0; k < sizeof FIELDS / sizeof FIELDS[0]; k++) cand[k] = sdk_word(FIELDS[k]);
            near = it->atoms[0].kind == SDK_A_WORD ? sdk_nearest(it->atoms[0].p, it->atoms[0].n, cand, k) : NULL;
            if (near) sdk_say(why, why_len, &d, it->line, "'%s' is not a field of an entity; the nearest is '%s'.", w, near);
            else sdk_say(why, why_len, &d, it->line, "'%s' is not a field of an entity.", w);
            goto mistake;
        }
        if (sdk_is(&it->atoms[0], SDK_W(A_BASE))) {
            if (!parse_text_val(it, base, sizeof base, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(F_MODEL))) {
            if (!parse_text_val(it, model, sizeof model, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(F_MATERIAL))) {
            if (!parse_text_val(it, mat, sizeof mat, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_FX))) {
            if (!parse_text_val(it, fx, sizeof fx, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(F_SOUND))) {
            if (!parse_text_val(it, snd, sizeof snd, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_HEALTH))) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || !(it->atoms[1].num > 0)) {
                sdk_say(why, why_len, &d, it->line, "'health' needs one positive number.");
                goto mistake;
            }
            health = it->atoms[1].num;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_SCALE))) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || !(it->atoms[1].num > 0)) {
                sdk_say(why, why_len, &d, it->line, "'scale' needs one positive number.");
                goto mistake;
            }
            scale = it->atoms[1].num;
        }
    }

    sdk_printf(&b, "// Snapmap+ entity archetype\n{\n\tinherit = \"%s\";\n\tedit = {\n", base);
    if (model[0] || mat[0] || scale > 0) {
        sdk_printf(&b, "\t\trenderModelInfo = {\n");
        if (model[0]) sdk_printf(&b, "\t\t\tmodel = \"%s\";\n", model);
        if (mat[0]) sdk_printf(&b, "\t\t\tcustomMaterial = \"%s\";\n", mat);
        if (scale > 0) {
            char sbuf[32];
            sdk_fmt(sbuf, sizeof sbuf, scale);
            sdk_printf(&b, "\t\t\tscale = {\n\t\t\t\tx = %s;\n\t\t\t\ty = %s;\n\t\t\t\tz = %s;\n\t\t\t}\n", sbuf, sbuf, sbuf);
        }
        sdk_printf(&b, "\t\t}\n");
    }
    if (fx[0]) sdk_printf(&b, "\t\tfxDecl = \"%s\";\n", fx);
    if (snd[0]) sdk_printf(&b, "\t\tsoundShader = \"%s\";\n", snd);
    if (health > 0) {
        char hbuf[32];
        sdk_fmt(hbuf, sizeof hbuf, health);
        sdk_printf(&b, "\t\thealth = %s;\n", hbuf);
    }
    sdk_printf(&b, "\t}\n}\n");
    if (b.oom) { free(b.p); sdk_doc_free(&d); return SH_LOOK_OOM; }
    *out = b.p;
    if (out_len) *out_len = b.n;
    sdk_doc_free(&d);
    return SH_LOOK_CHANGED;
mistake:
    free(b.p);
    sdk_doc_free(&d);
    return SH_LOOK_MISTAKE;
}

static int compile_weapon(const char *path, const char *text, size_t len, char **out, size_t *out_len,
                          char *why, size_t why_len)
{
    static const sdk_word_id FIELDS[] = {
        SDK_A_NAME, SDK_A_BASE, SDK_A_VIEWMODEL, SDK_A_WORLDMODEL, SDK_A_AMMO, SDK_A_SLOT
    };
    sdk_doc d;
    sdk_buf b = { 0 };
    char name[128] = "", base[192] = "weapon/player/coop/loadout/pistol_mp_base";
    char vm[192] = "", wm[192] = "", ammo[192] = "";
    int slot = -1, r;
    size_t i;

    r = sdk_parse(path, text, len, &d, why, why_len);
    if (r < 0) return SH_LOOK_OOM;
    if (r == 0) return SH_LOOK_MISTAKE;

    for (i = 1; i < d.root->count; i++) {
        const sdk_item *it = &d.root->items[i];
        char w[64];
        size_t k;
        int known = 0;
        if (!it->count) continue;
        sdk_text(&it->atoms[0], w, sizeof w);
        for (k = 0; k < sizeof FIELDS / sizeof FIELDS[0]; k++)
            if (sdk_is(&it->atoms[0], sdk_word(FIELDS[k]))) known = 1;
        if (!known) {
            const char *cand[12], *near;
            for (k = 0; k < sizeof FIELDS / sizeof FIELDS[0]; k++) cand[k] = sdk_word(FIELDS[k]);
            near = it->atoms[0].kind == SDK_A_WORD ? sdk_nearest(it->atoms[0].p, it->atoms[0].n, cand, k) : NULL;
            if (near) sdk_say(why, why_len, &d, it->line, "'%s' is not a field of a weapon; the nearest is '%s'.", w, near);
            else sdk_say(why, why_len, &d, it->line, "'%s' is not a field of a weapon.", w);
            goto mistake;
        }
        if (sdk_is(&it->atoms[0], SDK_W(A_NAME))) {
            if (!parse_text_val(it, name, sizeof name, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_BASE))) {
            if (!parse_text_val(it, base, sizeof base, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_VIEWMODEL))) {
            if (!parse_text_val(it, vm, sizeof vm, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_WORLDMODEL))) {
            if (!parse_text_val(it, wm, sizeof wm, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_AMMO))) {
            if (!parse_text_val(it, ammo, sizeof ammo, &d, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], SDK_W(A_SLOT))) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || it->atoms[1].num < 0 || it->atoms[1].num > 9) {
                sdk_say(why, why_len, &d, it->line, "'slot' needs an integer from 0 to 9.");
                goto mistake;
            }
            slot = (int)it->atoms[1].num;
        }
    }

    sdk_printf(&b, "// Snapmap+ weapon archetype\n{\n\tinherit = \"%s\";\n\tedit = {\n", base);
    if (name[0]) sdk_printf(&b, "\t\tdisplayName = \"%s\";\n", name);
    if (vm[0]) sdk_printf(&b, "\t\tfirstPersonModel = \"%s\";\n", vm);
    if (wm[0]) sdk_printf(&b, "\t\tthirdPersonModel = \"%s\";\n", wm);
    if (ammo[0]) sdk_printf(&b, "\t\tammoDecl = \"%s\";\n", ammo);
    if (slot >= 0) sdk_printf(&b, "\t\tweaponSlot = %d;\n", slot);
    sdk_printf(&b, "\t}\n}\n");
    if (b.oom) { free(b.p); sdk_doc_free(&d); return SH_LOOK_OOM; }
    *out = b.p;
    if (out_len) *out_len = b.n;
    sdk_doc_free(&d);
    return SH_LOOK_CHANGED;
mistake:
    free(b.p);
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
    if (!strcmp(kind, SDK_W(KIND_ENTITY)))
        return compile_entity(path, text, len, out, out_len, why, why_len);
    if (!strcmp(kind, SDK_W(KIND_WEAPON)))
        return compile_weapon(path, text, len, out, out_len, why, why_len);
    return SH_LOOK_SAME;
}
