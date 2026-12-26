/* sdk_frontier.c -- Generalized Snapmap+ Phase 8 Frontier C Archetype Compiler.
 *
 * Compiles all 15 additive frontier domain archetypes (playable_demon, vehicle,
 * turret, equipment, powerup, status_effect, perk, loot_drop, gui_terminal,
 * music_pack, audiolog, codex_entry, atmosphere_theme, squadmate, wave_director)
 * into vanilla-valid DOOM 2016 decls, companion decls, Toybox snapEditorEntityDef
 * rows/pins, #str_ localization entries, and sh_props runtime metadata.
 *
 * Pure C; zero live-engine calls. */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdk_frontier.h"
#include "sdk.h"
#include "sdk_logic_node.h"
#include "sdkparse.h"
#include "sdkvalues.h"
#include "modenv.h"
#include "modlook.h"
#include "modprog.h"
#include "modserve.h"
#include "sha256.h"

#define SH_SDK_FRONTIER_DEFS_ONLY
#include "sdk_archetype_defs.inc"
#undef SH_SDK_FRONTIER_DEFS_ONLY

#define FRONTIER_DEF_COUNT (sizeof(k_sdk_frontier_defs) / sizeof(k_sdk_frontier_defs[0]))

#define DEFAULT_INPUT_ICON   "textures/guis/snapmaps/entity_icons/logic/input"
#define DEFAULT_INPUT_MODEL  "textures/guis/snapmaps/world_icons/logic/input"
#define DEFAULT_OUTPUT_ICON  "textures/guis/snapmaps/entity_icons/logic/output"
#define DEFAULT_OUTPUT_MODEL "textures/guis/snapmaps/world_icons/logic/output"

/* All 18 shipped DOOM 2016 idStatusEffect* C++ RTTI classes (build 13954591). */
static const char *const k_status_effect_classes[] = {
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
#define STATUS_EFFECT_CLASS_COUNT (sizeof(k_status_effect_classes) / sizeof(k_status_effect_classes[0]))

static const char *const k_valid_teams[] = {
    "TEAM_ONE", "TEAM_TWO", "TEAM_THREE", "TEAM_FOUR", "TEAM_NONE", "TEAM_SPECTATOR"
};
#define VALID_TEAM_COUNT (sizeof(k_valid_teams) / sizeof(k_valid_teams[0]))

static void copyz(char *dst, size_t cap, const char *src)
{
    size_t n;
    if (!dst || !cap) return;
    n = src ? strlen(src) : 0;
    if (n >= cap) n = cap - 1;
    if (n) memcpy(dst, src, n);
    dst[n] = 0;
}

const sh_sdk_frontier_def *sh_sdk_frontier_find(const char *kind)
{
    size_t i;
    if (!kind || !kind[0]) return NULL;
    for (i = 0; i < FRONTIER_DEF_COUNT; i++)
        if (!_stricmp(k_sdk_frontier_defs[i].name, kind)) return &k_sdk_frontier_defs[i];
    return NULL;
}

size_t sh_sdk_frontier_count(void)
{
    return FRONTIER_DEF_COUNT;
}

const sh_sdk_frontier_def *sh_sdk_frontier_at(size_t index)
{
    return index < FRONTIER_DEF_COUNT ? &k_sdk_frontier_defs[index] : NULL;
}

int sh_sdk_frontier_is_kind(const char *kind)
{
    return sh_sdk_frontier_find(kind) != NULL;
}

int sh_sdk_frontier_valid_status_effect_class(const char *cls)
{
    size_t i;
    if (!cls || !cls[0]) return 0;
    for (i = 0; i < STATUS_EFFECT_CLASS_COUNT; i++)
        if (!strcmp(k_status_effect_classes[i], cls)) return 1;
    return 0;
}

const char *sh_sdk_frontier_nearest_status_effect_class(const char *cls)
{
    if (!cls || !cls[0]) return NULL;
    return sdk_nearest(cls, strlen(cls), k_status_effect_classes, STATUS_EFFECT_CLASS_COUNT);
}

static int valid_team_name(const char *team)
{
    size_t i;
    if (!team || !team[0]) return 0;
    for (i = 0; i < VALID_TEAM_COUNT; i++)
        if (!strcmp(k_valid_teams[i], team)) return 1;
    return 0;
}

/* Known stock DOOM 2016 AI actor entityDefs safe to inherit directly at serve time without companion-mod salts. */
static int is_stock_doom_actor(const char *actor)
{
    static const char *const k_stock_actors[] = {
        "ai/demon/imp", "ai/demon/imp_coop", "ai/demon/imp_stone",
        "ai/demon/hellknight", "ai/demon/hellknight_coop",
        "ai/demon/baron", "ai/demon/baron_coop",
        "ai/demon/mancubus_fire", "ai/demon/mancubus_fire_coop",
        "ai/demon/mancubus_goo", "ai/demon/mancubus_goo_coop",
        "ai/demon/cacodemon", "ai/demon/cacodemon_coop",
        "ai/demon/revenant", "ai/demon/revenant_coop",
        "ai/demon/pinky", "ai/demon/pinky_coop", "ai/demon/spectre", "ai/demon/spectre_coop",
        "ai/demon/lostsoul", "ai/demon/lostsoul_coop",
        "ai/demon/archvile", "ai/demon/summoner", "ai/demon/summoner_coop",
        "ai/demon/cyberdemon", "ai/demon/hell_razer", "ai/demon/hell_razer_coop",
        "ai/zombie/unwilling", "ai/zombie/unwilling_coop",
        "ai/zombie/possessed_soldier", "ai/zombie/possessed_soldier_coop",
        "ai/zombie/possessed_security", "ai/zombie/possessed_security_coop",
        "ai/zombie/possessed_engineer", "ai/zombie/possessed_engineer_coop"
    };
    size_t i;
    if (!actor || !actor[0]) return 0;
    for (i = 0; i < sizeof(k_stock_actors) / sizeof(k_stock_actors[0]); i++)
        if (!_stricmp(k_stock_actors[i], actor)) return 1;
    return 0;
}

static void frontier_hash_tag(const char *kind, const char *decl_name, char hex8[9])
{
    sh_sha256 h;
    char full[17];
    sh_sha256_init(&h);
    sh_sha256_update(&h, "frontier\n", 9);
    sh_sha256_update(&h, kind, strlen(kind));
    sh_sha256_update(&h, "\n", 1);
    sh_sha256_update(&h, decl_name, strlen(decl_name));
    sh_sha256_hex(&h, full, 16);
    memcpy(hex8, full, 8);
    hex8[8] = 0;
}

static void emit_decl_escaped(sdk_buf *b, const char *s)
{
    const char *p;
    sdk_printf(b, "\"");
    for (p = s ? s : ""; *p; p++) {
        if (*p == '"' || *p == '\\') sdk_printf(b, "\\%c", *p);
        else if (*p == '\n') sdk_printf(b, "\\n");
        else if (*p == '\r') continue;
        else if (*p == '\t') sdk_printf(b, "\\t");
        else sdk_printf(b, "%c", *p);
    }
    sdk_printf(b, "\"");
}

static void emit_json_escaped(sdk_buf *b, const char *s)
{
    const unsigned char *p;
    sdk_printf(b, "\"");
    for (p = (const unsigned char *)(s ? s : ""); *p; p++) {
        if (*p == '"' || *p == '\\') sdk_printf(b, "\\%c", (char)*p);
        else if (*p == '\n') sdk_printf(b, "\\n");
        else if (*p == '\r') continue;
        else if (*p == '\t') sdk_printf(b, "\\t");
        else if (*p < 0x20) sdk_printf(b, "\\u%04x", (unsigned)*p);
        else sdk_printf(b, "%c", (char)*p);
    }
    sdk_printf(b, "\"");
}

/* Serialize any sdk_group into compact JSON so Lua kits decode structured sub-blocks losslessly. */
static void group_to_json(sdk_buf *b, const sdk_group *g);

static void atom_to_json(sdk_buf *b, const sdk_atom *a)
{
    char buf[256];
    if (!a) { sdk_printf(b, "null"); return; }
    if (a->kind == SDK_A_NUMBER) {
        sdk_fmt(buf, sizeof buf, a->num);
        sdk_printf(b, "%s", buf);
    } else if (a->kind == SDK_A_GROUP) {
        double nums[4];
        int nn = sdk_numbers(a, nums, 4);
        if (nn >= 2 && a->group && a->group->count == (size_t)nn) {
            int k;
            sdk_printf(b, "[");
            for (k = 0; k < nn; k++) {
                if (k) sdk_printf(b, ",");
                sdk_fmt(buf, sizeof buf, nums[k]);
                sdk_printf(b, "%s", buf);
            }
            sdk_printf(b, "]");
        } else {
            group_to_json(b, a->group);
        }
    } else {
        sdk_text(a, buf, sizeof buf);
        if (a->kind == SDK_A_WORD && (!_stricmp(buf, "true") || !_stricmp(buf, "yes")))
            sdk_printf(b, "true");
        else if (a->kind == SDK_A_WORD && (!_stricmp(buf, "false") || !_stricmp(buf, "no")))
            sdk_printf(b, "false");
        else
            emit_json_escaped(b, buf);
    }
}

static void group_to_json(sdk_buf *b, const sdk_group *g)
{
    size_t i;
    int all_single = 1;
    int has_named_blocks = 0;
    if (!g || g->count == 0) { sdk_printf(b, "{}"); return; }
    for (i = 0; i < g->count; i++) {
        const sdk_item *it = &g->items[i];
        if (it->count != 1) all_single = 0;
        if (it->count == 3 && it->atoms[0].kind == SDK_A_WORD && it->atoms[2].kind == SDK_A_GROUP)
            has_named_blocks = 1;
    }
    if (all_single) {
        sdk_printf(b, "[");
        for (i = 0; i < g->count; i++) {
            if (i) sdk_printf(b, ",");
            atom_to_json(b, &g->items[i].atoms[0]);
        }
        sdk_printf(b, "]");
        return;
    }
    /* List of repeated blocks, e.g. `wave { ... } wave { ... }` or `page { ... } page { ... }`. */
    {
        int repeated_word = 0;
        if (g->count >= 1 && g->items[0].count == 2 &&
            g->items[0].atoms[0].kind == SDK_A_WORD && g->items[0].atoms[1].kind == SDK_A_GROUP) {
            char first_key[64];
            size_t same = 0;
            sdk_text(&g->items[0].atoms[0], first_key, sizeof first_key);
            for (i = 0; i < g->count; i++) {
                if (g->items[i].count == 2 && g->items[i].atoms[1].kind == SDK_A_GROUP &&
                    sdk_is(&g->items[i].atoms[0], first_key))
                    same++;
            }
            if (same == g->count && (g->count > 1 || !_stricmp(first_key, "wave") ||
                !_stricmp(first_key, "page") || !_stricmp(first_key, "item") || !_stricmp(first_key, "drop")))
                repeated_word = 1;
        }
        if (repeated_word) {
            sdk_printf(b, "[");
            for (i = 0; i < g->count; i++) {
                if (i) sdk_printf(b, ",");
                group_to_json(b, g->items[i].atoms[1].group);
            }
            sdk_printf(b, "]");
            return;
        }
    }
    if (has_named_blocks) {
        int first = 1;
        sdk_printf(b, "[");
        for (i = 0; i < g->count; i++) {
            const sdk_item *it = &g->items[i];
            char kbuf[64], idbuf[128];
            if (!it->count) continue;
            if (!first) sdk_printf(b, ",");
            first = 0;
            if (it->count == 3 && it->atoms[2].kind == SDK_A_GROUP) {
                size_t j;
                sdk_text(&it->atoms[0], kbuf, sizeof kbuf);
                sdk_text(&it->atoms[1], idbuf, sizeof idbuf);
                sdk_printf(b, "{\"kind\":"); emit_json_escaped(b, kbuf);
                sdk_printf(b, ",\"id\":"); emit_json_escaped(b, idbuf);
                for (j = 0; it->atoms[2].group && j < it->atoms[2].group->count; j++) {
                    const sdk_item *sub = &it->atoms[2].group->items[j];
                    char sk[64];
                    if (sub->count < 2) continue;
                    sdk_text(&sub->atoms[0], sk, sizeof sk);
                    sdk_printf(b, ",");
                    emit_json_escaped(b, sk);
                    sdk_printf(b, ":");
                    atom_to_json(b, &sub->atoms[1]);
                }
                sdk_printf(b, "}");
            } else if (it->count == 2 && it->atoms[1].kind == SDK_A_GROUP) {
                size_t j;
                sdk_text(&it->atoms[0], idbuf, sizeof idbuf);
                sdk_printf(b, "{\"id\":"); emit_json_escaped(b, idbuf);
                for (j = 0; it->atoms[1].group && j < it->atoms[1].group->count; j++) {
                    const sdk_item *sub = &it->atoms[1].group->items[j];
                    char sk[64];
                    if (sub->count < 2) continue;
                    sdk_text(&sub->atoms[0], sk, sizeof sk);
                    sdk_printf(b, ",");
                    emit_json_escaped(b, sk);
                    sdk_printf(b, ":");
                    atom_to_json(b, &sub->atoms[1]);
                }
                sdk_printf(b, "}");
            } else {
                atom_to_json(b, &it->atoms[0]);
            }
        }
        sdk_printf(b, "]");
        return;
    }
    {
        int first = 1;
        sdk_printf(b, "{");
        for (i = 0; i < g->count; i++) {
            const sdk_item *it = &g->items[i];
            char kbuf[128];
            if (it->count < 2) continue;
            if (!first) sdk_printf(b, ",");
            first = 0;
            sdk_text(&it->atoms[0], kbuf, sizeof kbuf);
            emit_json_escaped(b, kbuf);
            sdk_printf(b, ":");
            if (it->count == 2) {
                atom_to_json(b, &it->atoms[1]);
            } else {
                size_t j;
                sdk_printf(b, "[");
                for (j = 1; j < it->count; j++) {
                    if (j > 1) sdk_printf(b, ",");
                    atom_to_json(b, &it->atoms[j]);
                }
                sdk_printf(b, "]");
            }
        }
        sdk_printf(b, "}");
    }
}

static char *group_to_json_str(const sdk_group *g)
{
    sdk_buf b = { 0 };
    group_to_json(&b, g);
    if (b.oom || !b.p) { free(b.p); return NULL; }
    return b.p;
}

static int add_frontier_string(sh_frontier_result *res, const char *key, const char *text)
{
    size_t i;
    sh_frontier_string *grown;
    char *tcopy;
    if (!res || !key || !key[0] || !text) return 0;
    for (i = 0; i < res->nstrings; i++) {
        if (!_stricmp(res->strings[i].key, key)) {
            tcopy = _strdup(text);
            if (!tcopy) return 0;
            free(res->strings[i].text);
            res->strings[i].text = tcopy;
            return 1;
        }
    }
    grown = (sh_frontier_string *)realloc(res->strings, (res->nstrings + 1) * sizeof *grown);
    if (!grown) return 0;
    res->strings = grown;
    tcopy = _strdup(text);
    if (!tcopy) return 0;
    copyz(res->strings[res->nstrings].key, sizeof res->strings[0].key, key);
    res->strings[res->nstrings].text = tcopy;
    res->nstrings++;
    return 1;
}

static int add_companion_decl(sh_frontier_result *res, const char *request, const char *decl_type,
                              const char *decl_name, char *text, const char *need_type,
                              const char *need_name, int serve_emit)
{
    sh_frontier_gen_decl *grown;
    sh_frontier_gen_decl *slot;
    if (!res || !request || !text) { free(text); return 0; }
    grown = (sh_frontier_gen_decl *)realloc(res->companions, (res->ncompanions + 1) * sizeof *grown);
    if (!grown) { free(text); return 0; }
    res->companions = grown;
    slot = &res->companions[res->ncompanions++];
    memset(slot, 0, sizeof *slot);
    copyz(slot->request, sizeof slot->request, request);
    copyz(slot->decl_type, sizeof slot->decl_type, decl_type ? decl_type : "");
    copyz(slot->decl_name, sizeof slot->decl_name, decl_name ? decl_name : "");
    slot->text = text;
    copyz(slot->need_type, sizeof slot->need_type, need_type ? need_type : "");
    copyz(slot->need_name, sizeof slot->need_name, need_name ? need_name : "");
    slot->serve_emit = serve_emit;
    return 1;
}

static char *build_frontier_pin_entitydef(const char *parent, const char *node_type,
                                          const char *pin_name, const char *dir)
{
    sdk_buf b = { 0 };
    sdk_printf(&b, "{\n\tinherit = \"%s\";\n\tedit = {\n", parent);
    sdk_printf(&b, "\t\tsh_node_type = "); emit_decl_escaped(&b, node_type); sdk_printf(&b, ";\n");
    sdk_printf(&b, "\t\tsh_pin_name = ");  emit_decl_escaped(&b, pin_name);  sdk_printf(&b, ";\n");
    sdk_printf(&b, "\t\tsh_pin_dir = \"%s\";\n", dir);
    sdk_printf(&b, "\t}\n}\n");
    if (b.oom || !b.p) { free(b.p); return NULL; }
    return b.p;
}

static char *build_frontier_pin_sedef(const sh_frontier_pin *pin, int is_output)
{
    sdk_buf b = { 0 };
    if (!is_output) {
        sdk_printf(&b,
            "{\n"
            "\tinherit = \"action/input_base\";\n"
            "\tedit = {\n"
            "\t\tpreviewImage = \"" DEFAULT_INPUT_ICON "\";\n"
            "\t\tdisplayNameTag = \"#str_%s\";\n"
            "\t\tdisplayDescriptionTag = \"#str_%s\";\n"
            "\t\trenderInfo = {\n"
            "\t\t\tmodelIcon = \"" DEFAULT_INPUT_MODEL "\";\n"
            "\t\t}\n"
            "\t\tentityDef = \"%s\";\n"
            "\t\tfxInfo = {\n"
            "\t\t\tstartCondition = \"FX_NONE\";\n"
            "\t\t}\n"
            "\t}\n"
            "}\n",
            pin->str_key, pin->desc_key, pin->def_name);
    } else {
        sdk_printf(&b,
            "{\n"
            "\tinherit = \"listener/output_base\";\n"
            "\tedit = {\n"
            "\t\tpreviewImage = \"" DEFAULT_OUTPUT_ICON "\";\n"
            "\t\tdisplayNameTag = \"#str_%s\";\n"
            "\t\tdisplayDescriptionTag = \"#str_%s\";\n"
            "\t\trenderInfo = {\n"
            "\t\t\tmodelIcon = \"" DEFAULT_OUTPUT_MODEL "\";\n"
            "\t\t}\n"
            "\t\tentityDef = \"%s\";\n"
            "\t\teventInfo = {\n"
            "\t\t\tselectedEvent = {\n"
            "\t\t\t\tsound = \"play_sfx_snapmaps_pickuplogic\";\n"
            "\t\t\t}\n"
            "\t\t\tplacedEvent = {\n"
            "\t\t\t\tsound = \"play_sfx_snapmaps_putdownlogic\";\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}\n"
            "}\n",
            pin->str_key, pin->desc_key, pin->def_name);
    }
    if (b.oom || !b.p) { free(b.p); return NULL; }
    return b.p;
}

static int add_frontier_pin(sh_frontier_result *res, int is_output, const char *hex8,
                            const char *pin_name, const char *pin_label)
{
    sh_frontier_pin **arr = is_output ? &res->outputs : &res->inputs;
    size_t *cnt = is_output ? &res->noutputs : &res->ninputs;
    size_t i;
    sh_frontier_pin *grown, *p;
    char desc_text[256];
    const char *dir = is_output ? "out" : "in";

    if (!pin_name || !pin_name[0]) return 0;
    for (i = 0; i < *cnt; i++) {
        if (!_stricmp((*arr)[i].name, pin_name)) return 1;
    }
    grown = (sh_frontier_pin *)realloc(*arr, (*cnt + 1) * sizeof *grown);
    if (!grown) return 0;
    *arr = grown;
    p = &(*arr)[(*cnt)++];
    memset(p, 0, sizeof *p);
    copyz(p->name, sizeof p->name, pin_name);
    copyz(p->label, sizeof p->label, (pin_label && pin_label[0]) ? pin_label : pin_name);
    snprintf(p->str_key, sizeof p->str_key, "sh_fr_%s_%s_%s", hex8, dir, pin_name);
    snprintf(p->desc_key, sizeof p->desc_key, "sh_fr_%s_%s_%s_desc", hex8, dir, pin_name);
    snprintf(p->def_name, sizeof p->def_name, "%s/%s/%s", res->decl_name, dir, pin_name);
    snprintf(p->sedef_name, sizeof p->sedef_name, "%s/%s/%s", res->decl_name, dir, pin_name);
    if (is_output)
        snprintf(desc_text, sizeof desc_text, "Fires when %s signals '%s'.", res->label, p->label);
    else
        snprintf(desc_text, sizeof desc_text, "Triggers '%s' on %s.", p->label, res->label);
    if (!add_frontier_string(res, p->str_key, p->label)) return 0;
    if (!add_frontier_string(res, p->desc_key, desc_text)) return 0;
    p->def_text = build_frontier_pin_entitydef(
        is_output ? "snapmaps/listener/logic/logic_fired" : "snapmaps/action/logic/fire",
        res->decl_name, p->name, dir);
    p->sedef_text = p->def_text ? build_frontier_pin_sedef(p, is_output) : NULL;
    if (!p->def_text || !p->sedef_text) return 0;
    return 1;
}

static int parse_custom_pins(sh_frontier_result *res, int is_output, const char *hex8,
                             const sdk_group *g, const sdk_doc *d, char *why, size_t why_len)
{
    size_t i;
    if (!g) return 1;
    for (i = 0; i < g->count; i++) {
        const sdk_item *it = &g->items[i];
        char pname[64] = "", plabel[128] = "";
        if (!it->count) continue;
        if (it->count == 1 && (it->atoms[0].kind == SDK_A_WORD || it->atoms[0].kind == SDK_A_STRING)) {
            sdk_text(&it->atoms[0], pname, sizeof pname);
            copyz(plabel, sizeof plabel, pname);
        } else if (it->count == 2 && (it->atoms[0].kind == SDK_A_WORD || it->atoms[0].kind == SDK_A_STRING) &&
                   it->atoms[1].kind == SDK_A_STRING) {
            sdk_text(&it->atoms[0], pname, sizeof pname);
            sdk_text(&it->atoms[1], plabel, sizeof plabel);
        } else if (it->count >= 2 && sdk_is(&it->atoms[0], "pin")) {
            sdk_text(&it->atoms[1], pname, sizeof pname);
            copyz(plabel, sizeof plabel, pname);
            if (it->count >= 3 && it->atoms[2].kind == SDK_A_GROUP) {
                const sdk_item *lbl = sdk_find(it->atoms[2].group, "label");
                if (!lbl) lbl = sdk_find(it->atoms[2].group, "name");
                if (lbl && lbl->count >= 2) sdk_text(&lbl->atoms[1], plabel, sizeof plabel);
            }
        } else {
            sdk_say(why, why_len, d, it->line, "each pin entry expects a pin identifier and an optional label.");
            return 0;
        }
        if (!add_frontier_pin(res, is_output, hex8, pname, plabel)) return -1;
    }
    return 1;
}

/* Strip top-level `edit { ... }` or `edit = { ... }` escape-hatch blocks, preserving line numbers. */
typedef struct raw_slice {
    const char *body;
    size_t      len;
} raw_slice;

static int is_ident_ch(char c)
{
    return isalnum((unsigned char)c) || c == '_';
}

static int strip_raw_edit_blocks(const char *path, const char *text, size_t len,
                                 char **clean_out, raw_slice **slices_out, size_t *nslices_out,
                                 char *why, size_t why_len)
{
    char *clean = (char *)malloc(len + 1);
    raw_slice *slices = NULL;
    size_t nslices = 0, cap = 0, i = 0, line = 1;
    int depth = 0;
    const char *base = path ? path : "", *s;
    for (s = base; *s; s++) if (*s == '/' || *s == '\\') base = s + 1;
    if (!clean) return -1;
    memcpy(clean, text, len);
    clean[len] = 0;

    while (i < len) {
        char c = text[i];
        if (c == '\n') { line++; i++; continue; }
        if (c == '/' && i + 1 < len && text[i + 1] == '/') {
            while (i < len && text[i] != '\n') i++;
            continue;
        }
        if (c == '/' && i + 1 < len && text[i + 1] == '*') {
            i += 2;
            while (i + 1 < len && !(text[i] == '*' && text[i + 1] == '/')) {
                if (text[i] == '\n') line++;
                i++;
            }
            i = (i + 2 <= len) ? i + 2 : len;
            continue;
        }
        if (c == '"') {
            i++;
            while (i < len && text[i] != '"' && text[i] != '\n') {
                if (text[i] == '\\' && i + 1 < len) i++;
                i++;
            }
            if (i < len && text[i] == '"') i++;
            continue;
        }
        if (c == '{') { depth++; i++; continue; }
        if (c == '}') { if (depth > 0) depth--; i++; continue; }

        if (depth == 1 && i + 4 <= len && !_strnicmp(text + i, "edit", 4) &&
            (i == 0 || !is_ident_ch(text[i - 1])) &&
            (i + 4 == len || !is_ident_ch(text[i + 4]))) {
            size_t start = i, start_line = line, j = i + 4, open_line = line;
            for (;;) {
                while (j < len && (text[j] == ' ' || text[j] == '\t' || text[j] == '\r' || text[j] == '\n')) {
                    if (text[j] == '\n') open_line++;
                    j++;
                }
                if (j + 1 < len && text[j] == '/' && text[j + 1] == '/') {
                    while (j < len && text[j] != '\n') j++;
                    continue;
                }
                if (j < len && text[j] == '=') { j++; continue; }
                break;
            }
            if (j < len && text[j] == '{') {
                size_t body_start = j + 1, k = j + 1, end_line = open_line;
                int bdepth = 1;
                while (k < len && bdepth > 0) {
                    char bc = text[k];
                    if (bc == '\n') { end_line++; k++; continue; }
                    if (bc == '/' && k + 1 < len && text[k + 1] == '/') {
                        while (k < len && text[k] != '\n') k++;
                        continue;
                    }
                    if (bc == '/' && k + 1 < len && text[k + 1] == '*') {
                        k += 2;
                        while (k + 1 < len && !(text[k] == '*' && text[k + 1] == '/')) {
                            if (text[k] == '\n') end_line++;
                            k++;
                        }
                        k = (k + 2 <= len) ? k + 2 : len;
                        continue;
                    }
                    if (bc == '"') {
                        k++;
                        while (k < len && text[k] != '"' && text[k] != '\n') {
                            if (text[k] == '\\' && k + 1 < len) k++;
                            k++;
                        }
                        if (k < len && text[k] == '"') k++;
                        continue;
                    }
                    if (bc == '{') bdepth++;
                    else if (bc == '}') bdepth--;
                    k++;
                }
                if (bdepth != 0) {
                    if (why && why_len)
                        snprintf(why, why_len, "%s line %u: an 'edit {' block here is never closed; add the '}' that ends it.",
                                 base, (unsigned)start_line);
                    free(clean);
                    free(slices);
                    return 0;
                }
                if (nslices == cap) {
                    size_t ncap = cap ? cap * 2 : 4;
                    raw_slice *grown = (raw_slice *)realloc(slices, ncap * sizeof *grown);
                    if (!grown) { free(clean); free(slices); return -1; }
                    slices = grown;
                    cap = ncap;
                }
                slices[nslices].body = text + body_start;
                slices[nslices].len = (k - 1) - body_start;
                nslices++;
                if (k < len && text[k] == ';') k++;
                for (; start < k; start++) if (clean[start] != '\n') clean[start] = ' ';
                i = k;
                line = end_line;
                continue;
            }
        }
        i++;
    }

    *clean_out = clean;
    *slices_out = slices;
    *nslices_out = nslices;
    return 1;
}

/* Extract the decl type folder from "generated/decls/<folder>/..." or fallback to "entitydef". */
static void extract_decl_folder(const char *path, char *out, size_t cap)
{
    const char *head = "generated/decls/";
    size_t hn = strlen(head), n = path ? strlen(path) : 0, i;
    copyz(out, cap, "entitydef");
    for (i = 0; i + hn <= n; i++) {
        if (!_strnicmp(path + i, head, hn) && (i == 0 || path[i - 1] == '/' || path[i - 1] == '\\')) {
            const char *t = path + i + hn;
            const char *sl = strchr(t, '/');
            if (!sl) sl = strchr(t, '\\');
            if (sl && sl > t) {
                size_t tl = (size_t)(sl - t);
                if (tl >= cap) tl = cap - 1;
                for (n = 0; n < tl; n++) out[n] = (char)tolower((unsigned char)t[n]);
                out[tl] = 0;
            }
            return;
        }
    }
}

/* Extract "<salt>" from "mods/<salt>/..." if present. */
static void extract_mod_salt(const char *decl_name, char *salt_out, size_t cap)
{
    const char *sl;
    if (salt_out && cap) salt_out[0] = 0;
    if (!decl_name || _strnicmp(decl_name, "mods/", 5)) return;
    sl = strchr(decl_name + 5, '/');
    if (sl && sl > decl_name + 5) {
        size_t n = (size_t)(sl - (decl_name + 5));
        if (n >= cap) n = cap - 1;
        memcpy(salt_out, decl_name + 5, n);
        salt_out[n] = 0;
    }
}

/* Convert a mod-folder path like "entities/foo" or "meshes/bar.lwo" when needed, or keep raw. */
static void resolve_own_decl_ref(const char *salt, const char *folder_prefix, const char *raw,
                                 char *out, size_t cap)
{
    size_t fl = folder_prefix ? strlen(folder_prefix) : 0;
    if (!raw || !raw[0]) { copyz(out, cap, ""); return; }
    if (fl && !_strnicmp(raw, folder_prefix, fl) && raw[fl] && salt && salt[0]) {
        snprintf(out, cap, "mods/%s/%s", salt, raw + fl);
        return;
    }
    copyz(out, cap, raw);
}

static int read_bool_atom(const sdk_atom *a, int *out)
{
    char buf[32];
    if (!a) return 0;
    if (a->kind == SDK_A_NUMBER) { *out = (a->num != 0.0) ? 1 : 0; return 1; }
    if (a->kind != SDK_A_WORD && a->kind != SDK_A_STRING) return 0;
    sdk_text(a, buf, sizeof buf);
    if (!_stricmp(buf, "true") || !_stricmp(buf, "yes") || !strcmp(buf, "1")) { *out = 1; return 1; }
    if (!_stricmp(buf, "false") || !_stricmp(buf, "no") || !strcmp(buf, "0")) { *out = 0; return 1; }
    return 0;
}

static int read_vec3_atom(const sdk_atom *a, double out[3])
{
    double v[3];
    int n = sdk_numbers(a, v, 3);
    if (n == 1) { out[0] = out[1] = out[2] = v[0]; return 1; }
    if (n == 3) { out[0] = v[0]; out[1] = v[1]; out[2] = v[2]; return 1; }
    return 0;
}

static int parse_string_list(const sdk_atom *a, char ***items_out, size_t *count_out)
{
    char **items = *items_out;
    size_t count = *count_out;
    char buf[256];
    if (a->kind == SDK_A_STRING || a->kind == SDK_A_WORD) {
        char **g = (char **)realloc(items, (count + 1) * sizeof *g);
        if (!g) return -1;
        sdk_text(a, buf, sizeof buf);
        g[count] = _strdup(buf);
        if (!g[count]) { *items_out = g; return -1; }
        *items_out = g;
        *count_out = count + 1;
        return 1;
    }
    if (a->kind == SDK_A_GROUP && a->group) {
        size_t i, j;
        for (i = 0; i < a->group->count; i++) {
            const sdk_item *it = &a->group->items[i];
            for (j = 0; j < it->count; j++) {
                char **g;
                if (it->atoms[j].kind != SDK_A_STRING && it->atoms[j].kind != SDK_A_WORD) return 0;
                sdk_text(&it->atoms[j], buf, sizeof buf);
                g = (char **)realloc(items, (count + 1) * sizeof *g);
                if (!g) { *items_out = items; *count_out = count; return -1; }
                items = g;
                items[count] = _strdup(buf);
                if (!items[count]) { *items_out = items; *count_out = count; return -1; }
                count++;
            }
        }
        *items_out = items;
        *count_out = count;
        return 1;
    }
    return 0;
}

/* Parsed supersonic frontier attribute bag across all 15 kinds. */
typedef struct frontier_parsed {
    char    base[256];
    char    model[256];
    char    worldmodel[256];
    char    viewmodel[256];
    char    material[256];
    char    animweb[256];
    char    fx[256];
    char    sound[256];
    char    avatar[256];
    char    hud_theme[128];
    char    muzzle_tag[128];
    char    projectile[256];
    char    effect_class[96];
    char    screen_anchor_str[128];
    char    video[256];
    char    speaker[128];
    char    subtitle[512];
    char    reverb_bus[128];
    char    skybox[256];
    char    weather_fx[256];
    char    team[64];
    char    slot[64];
    char    mode[64];
    char    damage_decl[256];
    char    sound_enter[256];
    char    sound_exit[256];
    char    fx_enter[256];
    char    fx_exit[256];
    char    demon_model[256];

    int     has_scale, has_collision, has_health, has_armor, has_duration, has_cooldown;
    int     has_speed_scale, has_gravity_scale, has_flight, has_camera_distance;
    int     has_camera_up, has_camera_right, has_fov, has_yaw_limit, has_pitch_limit;
    int     has_seat_offset, has_screen_anchor_vec, has_follow_radius, has_max_alive;
    int     has_damage_num, has_toybox;
    int     has_walk_speed, has_run_speed, has_sprint_speed;

    double  scale[3];
    int     collision;
    double  health;
    double  armor;
    double  duration;
    double  cooldown;
    double  speed_scale;
    double  gravity_scale;
    double  walk_speed;
    double  run_speed;
    double  sprint_speed;
    int     flight;
    double  camera_distance;
    double  camera_up;
    double  camera_right;
    double  fov;
    double  yaw_limit;
    double  pitch_min, pitch_max;
    double  seat_offset[3];
    double  screen_anchor_vec[3];
    double  follow_radius;
    int     max_alive;
    double  damage_num;
    int     toybox;

    char  **restrict_list;
    size_t  nrestrict;
    char  **codex_pages;
    size_t  ncodex_pages;

    char   *abilities_json;
    char   *pages_json;
    char   *stems_json;
    char   *waves_json;
    char   *drops_json;
    size_t  nwaves;
    size_t  nstems;
    size_t  ndrops;

    const sdk_group *drops_group;
    const sdk_group *inputs_group;
    const sdk_group *outputs_group;
    const sdk_group *locomotion_group;
    const sdk_group *anims_group;
} frontier_parsed;

static void frontier_parsed_free(frontier_parsed *fp)
{
    size_t i;
    if (!fp) return;
    for (i = 0; i < fp->nrestrict; i++) free(fp->restrict_list[i]);
    free(fp->restrict_list);
    for (i = 0; i < fp->ncodex_pages; i++) free(fp->codex_pages[i]);
    free(fp->codex_pages);
    free(fp->abilities_json);
    free(fp->pages_json);
    free(fp->stems_json);
    free(fp->waves_json);
    free(fp->drops_json);
    memset(fp, 0, sizeof *fp);
}

static const char *const k_all_frontier_fields[] = {
    "type", "name", "label", "description", "category", "icon", "image", "toybox",
    "base", "model", "worldmodel", "viewmodel", "material", "scale", "collision",
    "animweb", "fx", "sound", "health", "damage", "fov", "slot", "drops",
    "avatar", "camera_distance", "camera_up", "camera_right", "hud_theme",
    "duration", "cooldown", "armor", "speed_scale", "gravity_scale", "flight",
    "abilities", "yaw_limit", "pitch_limit", "muzzle_tag", "seat_offset",
    "demon_model", "walk_speed", "run_speed", "sprint_speed", "locomotion", "anims",
    "projectile", "effect_class", "restrict", "screen_anchor", "video", "gui",
    "stems", "speaker", "subtitle", "pages", "reverb_bus", "skybox", "weather_fx",
    "team", "follow_radius", "waves", "max_alive", "sound_enter", "sound_exit",
    "fx_enter", "fx_exit", "mode", "inputs", "outputs",
    /* atmosphere_theme also accepts all modenv.c environment fields */
    "fog", "fogdensity", "fogstart", "fogend", "bloom", "exposure",
    "saturation", "tint", "brightness", "vignette", "vignettecolour",
    "grain", "fringe", "blend"
};
#define ALL_FRONTIER_FIELD_COUNT (sizeof(k_all_frontier_fields) / sizeof(k_all_frontier_fields[0]))

static int is_env_only_field(const char *w)
{
    static const char *const k_env_words[] = {
        "fog", "fogdensity", "fogstart", "fogend", "bloom", "exposure",
        "saturation", "tint", "brightness", "vignette", "vignettecolour",
        "grain", "fringe", "blend"
    };
    size_t i;
    for (i = 0; i < sizeof(k_env_words) / sizeof(k_env_words[0]); i++)
        if (!_stricmp(k_env_words[i], w)) return 1;
    return 0;
}

typedef struct demon_anim_kv {
    char name[96];
    char clip[256];
} demon_anim_kv;

static int cmp_cstr_ptr(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static int cmp_demon_anim_kv(const void *a, const void *b)
{
    return strcmp(((const demon_anim_kv *)a)->name, ((const demon_anim_kv *)b)->name);
}

static void normalize_demon_clip(const char *raw, char *out, size_t cap)
{
    if (!raw || !raw[0]) {
        copyz(out, cap, "md6/characters/monsters/mp_revenant/base/motion/combat/idle.md6anim");
        return;
    }
    if (!_strnicmp(raw, "animations/", 11) || !_strnicmp(raw, "md6/", 4)) {
        copyz(out, cap, raw);
        return;
    }
    snprintf(out, cap, "md6/%s", raw);
}

static const char *find_group_clip(const sdk_group *g, const char *k1, const char *k2, char *buf, size_t cap)
{
    const sdk_item *it = g ? sdk_find(g, k1) : NULL;
    if (!it && g && k2) it = sdk_find(g, k2);
    if (!it || it->count < 2) return NULL;
    sdk_text(&it->atoms[1], buf, cap);
    return buf[0] ? buf : NULL;
}

static void emit_animweb_single_node(sdk_buf *b, const char *node_name, const char *delta_mode,
                                     const char *blend_eq, const char *clip_raw, const char *wrap_mode,
                                     const char *const *to_states, size_t nto, int end_rel_first)
{
    char clip[256];
    size_t i;
    normalize_demon_clip(clip_raw, clip, sizeof clip);
    sdk_printf(b, "\t\t\tnode "); emit_decl_escaped(b, node_name); sdk_printf(b, " {\n");
    sdk_printf(b, "\t\t\t\tprops {\n\t\t\t\t\tdelta %s\n\t\t\t\t\tpos ( 0 0 0 )\n\t\t\t\t}\n", delta_mode);
    sdk_printf(b, "\t\t\t\tblendTrees {\n\t\t\t\t\ttree {\n\t\t\t\t\t\tmodelIndex 0\n");
    sdk_printf(b, "\t\t\t\t\t\tblendEq "); emit_decl_escaped(b, blend_eq); sdk_printf(b, "\n");
    sdk_printf(b, "\t\t\t\t\t\tanims {\n\t\t\t\t\t\t\talias {\n\t\t\t\t\t\t\t\tname ");
    emit_decl_escaped(b, clip);
    sdk_printf(b, "\n\t\t\t\t\t\t\t\twrap %s\n\t\t\t\t\t\t\t}\n\t\t\t\t\t\t}\n\t\t\t\t\t}\n\t\t\t\t}\n", wrap_mode);
    sdk_printf(b, "\t\t\t\tedges {\n");
    for (i = 0; i < nto; i++) {
        int rel = (end_rel_first == 2) || (end_rel_first == 1 && i == 0);
        if (!strcmp(to_states[i], node_name)) continue;
        sdk_printf(b, "\t\t\t\t\tedge {\n\t\t\t\t\t\ttoState ");
        emit_decl_escaped(b, to_states[i]);
        sdk_printf(b, "\n\t\t\t\t\t\tblendParms {\n"
                      "\t\t\t\t\t\t\tsrcAnim \"\"\n"
                      "\t\t\t\t\t\t\texceptSrcAnim \"\"\n"
                      "\t\t\t\t\t\t\tdestAnim \"\"\n"
                      "\t\t\t\t\t\t\tsourceStartFrame %d\n"
                      "\t\t\t\t\t\t\tsourceDuration %d\n"
                      "\t\t\t\t\t\t\tdestStartFrame 0\n"
                      "\t\t\t\t\t\t\tdestDuration 6\n"
                      "%s"
                      "\t\t\t\t\t\t}\n\t\t\t\t\t}\n",
                   rel ? 4 : 0, rel ? 6 : 32767,
                   rel ? "\t\t\t\t\t\t\tsourceEndRelative\n" : "");
    }
    sdk_printf(b, "\t\t\t\t}\n\t\t\t}\n");
}

static void emit_animweb_lerp_node(sdk_buf *b, const char *node_name, const char *walk_raw,
                                   const char *run_raw, const char *const *to_states, size_t nto)
{
    char walk_clip[256], run_clip[256];
    size_t i;
    normalize_demon_clip(walk_raw, walk_clip, sizeof walk_clip);
    normalize_demon_clip(run_raw, run_clip, sizeof run_clip);
    sdk_printf(b, "\t\t\tnode "); emit_decl_escaped(b, node_name); sdk_printf(b, " {\n");
    sdk_printf(b, "\t\t\t\tprops {\n\t\t\t\t\tdelta DELTA_DEFAULT\n\t\t\t\t\tpos ( 0 0 0 )\n\t\t\t\t}\n");
    sdk_printf(b, "\t\t\t\tblendTrees {\n\t\t\t\t\ttree {\n\t\t\t\t\t\tmodelIndex 0\n"
                  "\t\t\t\t\t\tblendEq \"Lerp( anim0 * walkRate, anim1 * runRate, walkRunAlpha )\"\n"
                  "\t\t\t\t\t\tanims {\n\t\t\t\t\t\t\talias {\n\t\t\t\t\t\t\t\tname ");
    emit_decl_escaped(b, walk_clip);
    sdk_printf(b, "\n\t\t\t\t\t\t\t\twrap WRAP_REPEAT\n\t\t\t\t\t\t\t}\n\t\t\t\t\t\t\talias {\n\t\t\t\t\t\t\t\tname ");
    emit_decl_escaped(b, run_clip);
    sdk_printf(b, "\n\t\t\t\t\t\t\t\twrap WRAP_REPEAT\n\t\t\t\t\t\t\t}\n\t\t\t\t\t\t}\n\t\t\t\t\t}\n\t\t\t\t}\n");
    sdk_printf(b, "\t\t\t\tedges {\n");
    for (i = 0; i < nto; i++) {
        if (!strcmp(to_states[i], node_name)) continue;
        sdk_printf(b, "\t\t\t\t\tedge {\n\t\t\t\t\t\ttoState ");
        emit_decl_escaped(b, to_states[i]);
        sdk_printf(b, "\n\t\t\t\t\t\tblendParms {\n"
                      "\t\t\t\t\t\t\tsrcAnim \"\"\n"
                      "\t\t\t\t\t\t\texceptSrcAnim \"\"\n"
                      "\t\t\t\t\t\t\tdestAnim \"\"\n"
                      "\t\t\t\t\t\t\tsourceStartFrame 0\n"
                      "\t\t\t\t\t\t\tsourceDuration 32767\n"
                      "\t\t\t\t\t\t\tdestStartFrame 0\n"
                      "\t\t\t\t\t\t\tdestDuration 5\n"
                      "\t\t\t\t\t\t}\n\t\t\t\t\t}\n");
    }
    sdk_printf(b, "\t\t\t\t}\n\t\t\t}\n");
}

static char *build_demon_player_animweb(const char *model_ref, const sdk_group *loco, const sdk_group *anims)
{
    static const char *const k_base_states[] = {
        "Collapse", "Lava", "fall_end", "fall_idle", "idle", "in_air",
        "jump", "kill_card", "ledge_grab", "moving", "moving_back",
        "moving_backward", "moving_forward", "moving_left", "moving_right",
        "spawning", "stationary", "strafe_left", "strafe_right", "turn_left", "turn_right"
    };
    static const char *const k_base_normal[] = {
        "fall_end", "fall_idle", "idle", "jump", "ledge_grab", "moving",
        "moving_back", "spawning", "strafe_left", "strafe_right", "turn_left", "turn_right"
    };
    sdk_buf b = { 0 };
    char c_idle[256] = "", c_wf[256] = "", c_rf[256] = "", c_wb[256] = "", c_rb[256] = "";
    char c_wl[256] = "", c_rl[256] = "", c_wr[256] = "", c_rr[256] = "";
    char c_tl[256] = "", c_tr[256] = "", c_jmp[256] = "", c_fall[256] = "", c_land[256] = "";
    char c_ledge[256] = "", c_spawn[256] = "", c_death[256] = "";
    const char *idle, *wf, *rf, *wb, *rb, *wl, *rl, *wr, *rr, *tl, *tr, *jmp, *fall, *land, *ledge, *spw, *dth;
    demon_anim_kv custom[64];
    size_t ncustom = 0, i, j;
    const char *all_states[96];
    size_t nstates = 0;
    const char *normal_targets[80];
    size_t nnormal_targets = 0;
    static const char *const k_return_targets[] = {
        "idle", "moving", "moving_back", "strafe_left", "strafe_right"
    };

    idle  = find_group_clip(loco, "idle", "combat_idle", c_idle, sizeof c_idle);
    if (!idle) idle = "md6/characters/monsters/mp_revenant/base/motion/combat/idle.md6anim";
    rf    = find_group_clip(loco, "run_forward", "run", c_rf, sizeof c_rf);
    wf    = find_group_clip(loco, "walk_forward", "walk", c_wf, sizeof c_wf);
    if (!wf) wf = rf ? rf : idle;
    if (!rf) rf = wf;
    wb    = find_group_clip(loco, "walk_back", "walk_backward", c_wb, sizeof c_wb);
    rb    = find_group_clip(loco, "run_back", "run_backward", c_rb, sizeof c_rb);
    if (!wb) wb = rb ? rb : wf;
    if (!rb) rb = wb;
    wl    = find_group_clip(loco, "walk_left", "strafe_left", c_wl, sizeof c_wl);
    rl    = find_group_clip(loco, "run_left", NULL, c_rl, sizeof c_rl);
    if (!wl) wl = rl ? rl : wf;
    if (!rl) rl = wl;
    wr    = find_group_clip(loco, "walk_right", "strafe_right", c_wr, sizeof c_wr);
    rr    = find_group_clip(loco, "run_right", NULL, c_rr, sizeof c_rr);
    if (!wr) wr = rr ? rr : wf;
    if (!rr) rr = wr;
    tl    = find_group_clip(loco, "turn_left", NULL, c_tl, sizeof c_tl);
    if (!tl) tl = idle;
    tr    = find_group_clip(loco, "turn_right", NULL, c_tr, sizeof c_tr);
    if (!tr) tr = idle;
    jmp   = find_group_clip(loco, "jump", NULL, c_jmp, sizeof c_jmp);
    if (!jmp) jmp = idle;
    fall  = find_group_clip(loco, "fall_idle", "fall", c_fall, sizeof c_fall);
    if (!fall) fall = jmp;
    land  = find_group_clip(loco, "fall_end", "land", c_land, sizeof c_land);
    if (!land) land = idle;
    ledge = find_group_clip(loco, "ledge_grab", "mantle", c_ledge, sizeof c_ledge);
    if (!ledge) ledge = jmp;
    spw   = find_group_clip(loco, "spawning", "spawn", c_spawn, sizeof c_spawn);
    if (!spw) spw = idle;
    dth   = find_group_clip(loco, "death", NULL, c_death, sizeof c_death);
    if (!dth) dth = idle;

    if (anims) {
        for (i = 0; i < anims->count && ncustom < 64; i++) {
            const sdk_item *it = &anims->items[i];
            char kname[96] = "", kclip[256] = "";
            int clash = 0;
            if (it->count < 2) continue;
            sdk_text(&it->atoms[0], kname, sizeof kname);
            sdk_text(&it->atoms[1], kclip, sizeof kclip);
            if (!kname[0] || !kclip[0]) continue;
            for (j = 0; j < sizeof(k_base_states) / sizeof(k_base_states[0]); j++)
                if (!strcmp(k_base_states[j], kname)) { clash = 1; break; }
            for (j = 0; !clash && j < ncustom; j++)
                if (!strcmp(custom[j].name, kname)) { clash = 1; break; }
            if (clash) continue;
            copyz(custom[ncustom].name, sizeof custom[0].name, kname);
            copyz(custom[ncustom].clip, sizeof custom[0].clip, kclip);
            ncustom++;
        }
        if (ncustom > 1) qsort(custom, ncustom, sizeof custom[0], cmp_demon_anim_kv);
    }

    for (i = 0; i < sizeof(k_base_states) / sizeof(k_base_states[0]); i++)
        all_states[nstates++] = k_base_states[i];
    for (i = 0; i < ncustom; i++)
        all_states[nstates++] = custom[i].name;
    qsort((void *)all_states, nstates, sizeof all_states[0], cmp_cstr_ptr);

    for (i = 0; i < sizeof(k_base_normal) / sizeof(k_base_normal[0]); i++)
        normal_targets[nnormal_targets++] = k_base_normal[i];
    for (i = 0; i < ncustom; i++)
        normal_targets[nnormal_targets++] = custom[i].name;
    qsort((void *)normal_targets, nnormal_targets, sizeof normal_targets[0], cmp_cstr_ptr);

    sdk_printf(&b,
        "// Snapmap+ playable demon animWeb\n"
        "{\n"
        "\tprops {\n"
        "\t\tgridSize 32\n"
        "\t\tsnapToGrid 1\n"
        "\t\tshowGrid 1\n"
        "\t\talwaysShowIntraSubwebLinks 1\n"
        "\t\tdefaultBlendOutWindow 10\n"
        "\t\tdefaultBlendDuration 6\n"
        "\t\tdefaultBlendType BLEND_LINEAR\n"
        "\t\tmodelInfos {\n"
        "\t\t\t");
    emit_decl_escaped(&b, (model_ref && model_ref[0]) ? model_ref : "player/mp/demon/revenant/revenant.md6");
    sdk_printf(&b,
        " \"\"\n"
        "\t\t}\n"
        "\t}\n"
        "\tlayers {\n\t}\n"
        "\tstates {\n");
    for (i = 0; i < nstates; i++) {
        sdk_printf(&b, "\t\tstate "); emit_decl_escaped(&b, all_states[i]); sdk_printf(&b, " {\n\t\t}\n");
    }
    sdk_printf(&b,
        "\t}\n"
        "\tscalars {\n"
        "\t\twalkRate 1\n"
        "\t\trunRate 1\n"
        "\t\twalkRunAlpha 0\n"
        "\t\tledgeGrabIndex 0\n"
        "\t\tledgeGrabAnimRate 1\n"
        "\t\tturnAnimIndex 0\n"
        "\t\tturnAnimRate 1\n"
        "\t}\n"
        "\tsubWebs {\n"
        "\t\tsubWeb \"Death\" {\n"
        "\t\t\tprops {\n\t\t\t\tcolor ( 1 1 1 1 )\n\t\t\t\thub 0\n\t\t\t\tvisible 1\n\t\t\t}\n");
    {
        static const char *const k_death_nodes[] = {
            "Collapse", "Lava", "in_air", "moving_backward",
            "moving_forward", "moving_left", "moving_right", "stationary"
        };
        for (i = 0; i < sizeof(k_death_nodes) / sizeof(k_death_nodes[0]); i++)
            emit_animweb_single_node(&b, k_death_nodes[i], "DELTA_DEFAULT", "anim0", dth, "WRAP_CLAMP", NULL, 0, 0);
    }
    sdk_printf(&b,
        "\t\t}\n"
        "\t\tsubWeb \"Normal\" {\n"
        "\t\t\tprops {\n\t\t\t\tcolor ( 0 1 0 1 )\n\t\t\t\thub 0\n\t\t\t\tvisible 1\n\t\t\t}\n");
    for (i = 0; i < nnormal_targets; i++) {
        const char *nm = normal_targets[i];
        if (!strcmp(nm, "idle"))
            emit_animweb_single_node(&b, nm, "DELTA_DEFAULT", "anim0", idle, "WRAP_REPEAT", normal_targets, nnormal_targets, 0);
        else if (!strcmp(nm, "moving"))
            emit_animweb_lerp_node(&b, nm, wf, rf, normal_targets, nnormal_targets);
        else if (!strcmp(nm, "moving_back"))
            emit_animweb_lerp_node(&b, nm, wb, rb, normal_targets, nnormal_targets);
        else if (!strcmp(nm, "strafe_left"))
            emit_animweb_lerp_node(&b, nm, wl, rl, normal_targets, nnormal_targets);
        else if (!strcmp(nm, "strafe_right"))
            emit_animweb_lerp_node(&b, nm, wr, rr, normal_targets, nnormal_targets);
        else if (!strcmp(nm, "turn_left"))
            emit_animweb_single_node(&b, nm, "DELTA_TURN", "anim0 * turnAnimRate", tl, "WRAP_REPEAT", normal_targets, nnormal_targets, 0);
        else if (!strcmp(nm, "turn_right"))
            emit_animweb_single_node(&b, nm, "DELTA_TURN", "anim0 * turnAnimRate", tr, "WRAP_REPEAT", normal_targets, nnormal_targets, 0);
        else if (!strcmp(nm, "jump"))
            emit_animweb_single_node(&b, nm, "DELTA_DEFAULT", "anim0", jmp, "WRAP_CLAMP", normal_targets, nnormal_targets, 0);
        else if (!strcmp(nm, "fall_idle"))
            emit_animweb_single_node(&b, nm, "DELTA_DEFAULT", "anim0", fall, "WRAP_REPEAT", normal_targets, nnormal_targets, 0);
        else if (!strcmp(nm, "fall_end"))
            emit_animweb_single_node(&b, nm, "DELTA_DEFAULT", "anim0", land, "WRAP_CLAMP", k_return_targets, 5, 1);
        else if (!strcmp(nm, "ledge_grab"))
            emit_animweb_single_node(&b, nm, "DELTA_DEFAULT", "anim0 * ledgeGrabAnimRate", ledge, "WRAP_CLAMP", k_return_targets, 5, 2);
        else if (!strcmp(nm, "spawning"))
            emit_animweb_single_node(&b, nm, "DELTA_DEFAULT", "anim0", spw, "WRAP_CLAMP", k_return_targets, 1, 1);
        else {
            const char *aclip = idle;
            for (j = 0; j < ncustom; j++)
                if (!strcmp(custom[j].name, nm)) { aclip = custom[j].clip; break; }
            emit_animweb_single_node(&b, nm, "DELTA_DEFAULT", "anim0", aclip, "WRAP_CLAMP", k_return_targets, 5, 2);
        }
    }
    sdk_printf(&b,
        "\t\t}\n"
        "\t\tsubWeb \"UI\" {\n"
        "\t\t\tprops {\n\t\t\t\tcolor ( 1 1 1 1 )\n\t\t\t\thub 0\n\t\t\t\tvisible 1\n\t\t\t}\n");
    emit_animweb_single_node(&b, "kill_card", "DELTA_DEFAULT", "anim0", idle, "WRAP_REPEAT", NULL, 0, 0);
    sdk_printf(&b, "\t\t}\n\t}\n}\n");
    if (b.oom || !b.p) { free(b.p); return NULL; }
    return b.p;
}

static char *build_demon_player_goregraph(void)
{
    sdk_buf b = { 0 };
    sdk_printf(&b, "// Snapmap+ playable demon goreGraph\n{\n\tedit = {\n\t\tobject = {\n\t\t}\n\t}\n}\n");
    if (b.oom || !b.p) { free(b.p); return NULL; }
    return b.p;
}

static char *build_demon_player_entitydamage(void)
{
    static const char *const k_groups[] = {
        "default", "head", "neck", "chest", "gut", "stomach", "back", "spine",
        "torso", "torso_high", "torso_mid", "torso_low", "hips", "pelvis", "body",
        "left_arm", "left_upper_arm", "left_lower_arm", "left_forearm", "left_hand", "left_shoulder",
        "right_arm", "right_upper_arm", "right_lower_arm", "right_forearm", "right_hand", "right_shoulder",
        "left_leg", "left_upper_leg", "left_lower_leg", "left_thigh", "left_calf", "left_foot",
        "right_leg", "right_upper_leg", "right_lower_leg", "right_thigh", "right_calf", "right_foot",
        "legs", "arms", "shield", "armor", "weakpoint", "weapon", "tail", "wings", "tentacle"
    };
    sdk_buf b = { 0 };
    size_t i, n = sizeof k_groups / sizeof k_groups[0];
    sdk_printf(&b, "// Snapmap+ playable demon entityDamage\n{\n\tedit = {\n\t\tdamageGroups = {\n\t\t\tnum = %u;\n",
               (unsigned)n);
    for (i = 0; i < n; i++) {
        sdk_printf(&b, "\t\t\titem[%u] = {\n\t\t\t\tgroupName = \"%s\";\n\t\t\t}\n", (unsigned)i, k_groups[i]);
    }
    sdk_printf(&b, "\t\t}\n\t}\n}\n");
    if (b.oom || !b.p) { free(b.p); return NULL; }
    return b.p;
}

static char *build_demon_player_entitydef(const frontier_parsed *fp, const char *model_ref,
                                          const char *animweb_ref, const char *goregraph_ref,
                                          const char *entitydamage_ref)
{
    sdk_buf b = { 0 };
    char hp_str[32], walk_str[32], run_str[32], sprint_str[32], fov_str[32], cam_dist_str[32], cam_up_str[32];
    double mul = fp->has_speed_scale ? fp->speed_scale : 1.0;
    double walk_spd = (fp->has_walk_speed ? fp->walk_speed : 260.0) * mul;
    double run_spd = (fp->has_run_speed ? fp->run_speed : 540.0) * mul;
    double sprint_spd = (fp->has_sprint_speed ? fp->sprint_speed : 680.0) * mul;
    double hp = fp->has_health ? fp->health : 600.0;
    double fov = fp->has_fov ? fp->fov : 100.0;
    double cam_dist = fp->has_camera_distance ? fp->camera_distance : 185.0;
    double cam_up = fp->has_camera_up ? fp->camera_up : 64.0;
    const char *mdl = (model_ref && model_ref[0]) ? model_ref : "player/mp/demon/revenant/revenant.md6";
    const char *aweb = (animweb_ref && animweb_ref[0]) ? animweb_ref : "player/mp/demon/revenant/revenant";
    const char *ggraph = (goregraph_ref && goregraph_ref[0]) ? goregraph_ref : "mp/revenant";
    const char *edmg = (entitydamage_ref && entitydamage_ref[0]) ? entitydamage_ref : "player";

    sdk_fmt(hp_str, sizeof hp_str, hp);
    sdk_fmt(walk_str, sizeof walk_str, walk_spd);
    sdk_fmt(run_str, sizeof run_str, run_spd);
    sdk_fmt(sprint_str, sizeof sprint_str, sprint_spd);
    sdk_fmt(fov_str, sizeof fov_str, fov);
    sdk_fmt(cam_dist_str, sizeof cam_dist_str, cam_dist);
    sdk_fmt(cam_up_str, sizeof cam_up_str, cam_up);

    sdk_printf(&b, "// Snapmap+ playable demon entityDef\n{\n");
    if (fp->base[0] && !_strnicmp(fp->base, "player/", 7)) {
        sdk_printf(&b, "\tinherit = "); emit_decl_escaped(&b, fp->base); sdk_printf(&b, ";\n");
    }
    sdk_printf(&b, "\tclass = \"idDemonPlayer\";\n");
    sdk_printf(&b,
        "\teditorVars {\n"
        "\t\tplaceable = false;\n"
        "\t\tplaceableInLayers = false;\n"
        "\t\tshowInRenderMode = false;\n"
        "\t}\n"
        "\tedit = {\n"
        "\t\tflags = {\n"
        "\t\t\tnoknockback = true;\n"
        "\t\t\ttakedamage = true;\n"
        "\t\t\tskipRenderModelReplication = true;\n"
        "\t\t}\n"
        "\t\trenderModelInfo = {\n"
        "\t\t\tmodel = ");
    emit_decl_escaped(&b, mdl);
    sdk_printf(&b, ";\n");
    if (fp->has_scale) {
        char sx[32], sy[32], sz[32];
        sdk_fmt(sx, sizeof sx, fp->scale[0]);
        sdk_fmt(sy, sizeof sy, fp->scale[1]);
        sdk_fmt(sz, sizeof sz, fp->scale[2]);
        sdk_printf(&b, "\t\t\tscale = {\n\t\t\t\tx = %s;\n\t\t\t\ty = %s;\n\t\t\t\tz = %s;\n\t\t\t}\n", sx, sy, sz);
    }
    sdk_printf(&b,
        "\t\t}\n"
        "\t\tclipModelInfo = {\n"
        "\t\t\ttype = \"CLIPMODEL_CYLINDER\";\n"
        "\t\t\tsize = {\n"
        "\t\t\t\tx = 80;\n"
        "\t\t\t\ty = 80;\n"
        "\t\t\t\tz = 160;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tvalidPlayerKillRecipient = true;\n"
        "\t\ttargetingDecl = \"default\";\n"
        "\t\tfactionName = \"demon\";\n"
        "\t\tactorConstants = {\n"
        "\t\t\tperception = {\n"
        "\t\t\t\teyeOffset = {\n"
        "\t\t\t\t\tz = 105;\n"
        "\t\t\t\t}\n"
        "\t\t\t\tcrouchedEyeOffset = {\n"
        "\t\t\t\t\tz = 105;\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t\tfootstepEffectTable = \"footsteps/mp_baron\";\n"
        "\t\t\tfootstepEffectTable_Sprint = \"footsteps/mp_baron\";\n"
        "\t\t\tfootstepEffectTable_SlowWalk = \"footsteps/mp_baron\";\n"
        "\t\t\tfootstepEffectTable_CrouchWalk = \"footsteps/mp_baron\";\n"
        "\t\t\tfootstepEffectTable_Landing = \"footsteps/mp_baron_landing\";\n"
        "\t\t\tfootstepEffectTable_HeavyLanding = \"footsteps/mp_baron_heavylanding\";\n"
        "\t\t\tfootstepEvents = \"footstepevents/default\";\n"
        "\t\t}\n"
        "\t\tactorEditable = {\n"
        "\t\t\tentityDamageComponent = {\n"
        "\t\t\t\tentityDamage = ");
    emit_decl_escaped(&b, edmg);
    sdk_printf(&b,
        ";\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tgoreComponent = {\n"
        "\t\t\tgoreGraph = ");
    emit_decl_escaped(&b, ggraph);
    sdk_printf(&b,
        ";\n"
        "\t\t}\n"
        "\t\twalkSpeed = %s;\n"
        "\t\trunSpeed = %s;\n"
        "\t\tsprintSpeed = %s;\n"
        "\t\tmaxStepHeight = 18;\n"
        "\t\tmaxJumpHeight = 150;\n"
        "\t\tpencilCollisionAngle = 50;\n"
        "\t\tpencilCollisionTaperRadius = 24;\n"
        "\t\tthirdPersonWalkAnimDatabase = {\n"
        "\t\t\tuseWalkAnimDatabase = true;\n"
        "\t\t\tstates = {\n"
        "\t\t\t\tptr = {\n"
        "\t\t\t\t\tptr[0] = {\n"
        "\t\t\t\t\t\tstateName = \"moving\";\n"
        "\t\t\t\t\t\tsubWebName = \"Normal\";\n"
        "\t\t\t\t\t\tnumWalkFrames = 30;\n"
        "\t\t\t\t\t\ttotalWalkDistance = 180;\n"
        "\t\t\t\t\t\tnumRunFrames = 20;\n"
        "\t\t\t\t\t\ttotalRunDistance = 320;\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t\tptr[1] = {\n"
        "\t\t\t\t\t\tstateName = \"moving_back\";\n"
        "\t\t\t\t\t\tsubWebName = \"Normal\";\n"
        "\t\t\t\t\t\tnumWalkFrames = 30;\n"
        "\t\t\t\t\t\ttotalWalkDistance = 180;\n"
        "\t\t\t\t\t\tnumRunFrames = 20;\n"
        "\t\t\t\t\t\ttotalRunDistance = 320;\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t\tptr[2] = {\n"
        "\t\t\t\t\t\tstateName = \"strafe_left\";\n"
        "\t\t\t\t\t\tsubWebName = \"Normal\";\n"
        "\t\t\t\t\t\tnumWalkFrames = 30;\n"
        "\t\t\t\t\t\ttotalWalkDistance = 180;\n"
        "\t\t\t\t\t\tnumRunFrames = 20;\n"
        "\t\t\t\t\t\ttotalRunDistance = 320;\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t\tptr[3] = {\n"
        "\t\t\t\t\t\tstateName = \"strafe_right\";\n"
        "\t\t\t\t\t\tsubWebName = \"Normal\";\n"
        "\t\t\t\t\t\tnumWalkFrames = 30;\n"
        "\t\t\t\t\t\ttotalWalkDistance = 180;\n"
        "\t\t\t\t\t\tnumRunFrames = 20;\n"
        "\t\t\t\t\t\ttotalRunDistance = 320;\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tturnAnimData = {\n"
        "\t\t\tdegThresholdStart = 20;\n"
        "\t\t\tdegThresholdEnd = 5;\n"
        "\t\t}\n"
        "\t\tdemonHands = {\n"
        "\t\t\tblendAliasList = {\n"
        "\t\t\t\tnum = 2;\n"
        "\t\t\t\titem[0] = \"core/shoot\";\n"
        "\t\t\t\titem[1] = \"core/grapple\";\n"
        "\t\t\t}\n"
        "\t\t\tdeclHandsModel = \"player/mp/demon/revenant/revenant_hands.md6\";\n"
        "\t\t\tdeclAnimWeb = \"player/mp/demon/revenant/revenant_hands\";\n"
        "\t\t\tstartSubWeb = \"Normal\";\n"
        "\t\t\tstartNode = \"bring_up\";\n"
        "\t\t\thandsBobCycleData = {\n"
        "\t\t\t\tanimWebDecl = \"player/mp/demon/revenant/revenant_hands_bob_cycle\";\n"
        "\t\t\t\tbobCycle_default = \"demon/revenant\";\n"
        "\t\t\t}\n"
        "\t\t\thandsBobMinSpeedForSprint = 300;\n"
        "\t\t\tadditiveLag = {\n"
        "\t\t\t\tadditiveLag[0] = {\n"
        "\t\t\t\t\thandsLagData = {\n"
        "\t\t\t\t\t\tlagYawEnable = false;\n"
        "\t\t\t\t\t\tlagPitchEnable = false;\n"
        "\t\t\t\t\t\tlagForwardBackEnable = false;\n"
        "\t\t\t\t\t\tlagStrafeEnable = false;\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t}\n"
        "\t\t\t\tadditiveLag[1] = {\n"
        "\t\t\t\t\thandsLagData = {\n"
        "\t\t\t\t\t\tlagYawEnable = false;\n"
        "\t\t\t\t\t\tlagPitchEnable = false;\n"
        "\t\t\t\t\t\tlagForwardBackEnable = false;\n"
        "\t\t\t\t\t\tlagStrafeEnable = false;\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t\tfxDecl = \"fx/player/mp/demon/revenant/revenant_hands\";\n"
        "\t\t\tmeleeImpactEffect = \"melee/riflebutt\";\n"
        "\t\t\tmeleeTraceOffset = 30;\n"
        "\t\t}\n"
        "\t\tthirdPersonBodyDef = \"player/mp/demonplayer_revenant_tp_body\";\n"
        "\t\tdemonCamera = {\n"
        "\t\t\tpitchRange = {\n"
        "\t\t\t\tminRange = -70;\n"
        "\t\t\t\tmaxRange = 70;\n"
        "\t\t\t}\n"
        "\t\t\tzOffsetMinDistance = 16;\n"
        "\t\t\tzOffsetMaxDistance = %s;\n"
        "\t\t\ttoTargetZOffset = %s;\n"
        "\t\t}\n"
        "\t\tanimWeb = ",
        walk_str, run_str, sprint_str, cam_dist_str, cam_up_str);
    emit_decl_escaped(&b, aweb);
    sdk_printf(&b,
        ";\n"
        "\t\tspawnAnimData = {\n"
        "\t\t\tplayerAnimNode = \"demon_possession_revenant\";\n"
        "\t\t}\n"
        "\t\tplayerProps = \"demon/revenant\";\n"
        "\t\tplayerFov = %s;\n"
        "\t\treticle = \"weaponreticle/mp/revenant\";\n"
        "\t\tdemonHealth = {\n"
        "\t\t\tcomponents = {\n"
        "\t\t\t\tcomponents[0] = {\n"
        "\t\t\t\t\tmax = %s;\n"
        "\t\t\t\t\tdrainLimit = %s;\n"
        "\t\t\t\t\tstarting = %s;\n"
        "\t\t\t\t\tregenInterval = 0;\n"
        "\t\t\t\t\tregenDelay = 0;\n"
        "\t\t\t\t\tdamagedBy = \"DAMAGESRC_BULLET DAMAGESRC_MELEE DAMAGESRC_SPRINT_MELEE DAMAGESRC_FIRE DAMAGESRC_ELECTRICAL DAMAGESRC_FALL DAMAGESRC_CRUSH DAMAGESRC_EXPLOSIVE DAMAGESRC_CHAINSAW DAMAGESRC_ACID DAMAGESRC_PLASMA DAMAGESRC_PLASMA_BARB DAMAGESRC_FIREBALL DAMAGESRC_BFG DAMAGESRC_POISON_GAS DAMAGESRC_SYNCED_FATALITY DAMAGESRC_PUSH_BACK DAMAGESRC_RADIATION DAMAGESRC_STEAM DAMAGESRC_PLASMA_EMP DAMAGESRC_GROUNDPOUND DAMAGESRC_BERSERK DAMAGESRC_GAUSS DAMAGESRC_EMP DAMAGESRC_DEMON_SPECIAL DAMAGESRC_BARREL DAMAGESRC_GLORYKILL_SHOCKWAVE\";\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\thealthModeOverrides = {\n"
        "\t\t\tnum = 0;\n"
        "\t\t}\n"
        "\t\tpoiZOffset = 50;\n"
        "\t}\n"
        "}\n",
        fov_str, hp_str, hp_str, hp_str);
    if (b.oom || !b.p) { free(b.p); return NULL; }
    return b.p;
}

static char *build_statuseffect_decl(const frontier_parsed *fp)
{
    sdk_buf b = { 0 };
    const char *cls = fp->effect_class[0] ? fp->effect_class : "idStatusEffect_Haste";
    long long life_ms = fp->has_duration
        ? (fp->duration > 0.0 ? (long long)llround(fp->duration * 1000.0) : -1ll)
        : 10000ll;
    sdk_printf(&b, "// Snapmap+ statusEffect\n{\n");
    if (fp->base[0]) {
        sdk_printf(&b, "\tinherit = "); emit_decl_escaped(&b, fp->base); sdk_printf(&b, ";\n");
    }
    sdk_printf(&b, "\tedit = {\n");
    sdk_printf(&b, "\t\teffectClass = "); emit_decl_escaped(&b, cls); sdk_printf(&b, ";\n");
    sdk_printf(&b, "\t\tlifeTimeMS = %lld;\n", life_ms);
    if (fp->sound_enter[0]) {
        sdk_printf(&b, "\t\tstartUsingSound = "); emit_decl_escaped(&b, fp->sound_enter); sdk_printf(&b, ";\n");
    }
    if (fp->sound_exit[0]) {
        sdk_printf(&b, "\t\tstopUsingSound = "); emit_decl_escaped(&b, fp->sound_exit); sdk_printf(&b, ";\n");
    }
    sdk_printf(&b, "\t}\n}\n");
    if (b.oom || !b.p) { free(b.p); return NULL; }
    return b.p;
}

static char *build_propstatuseffect_decl(const char *se_decl_name, const frontier_parsed *fp)
{
    sdk_buf b = { 0 };
    const char *items[64];
    size_t n = 0, i, j;
    int weapon_swapping = !_stricmp(fp->effect_class, "idStatusEffect_Berzerk") ||
                          !_stricmp(fp->effect_class, "idStatusEffect_SpecialWeapon");

    items[n++] = se_decl_name;
    if (weapon_swapping) {
        items[n++] = "berzerk/coop_berzerk";
        items[n++] = "carrying_object/mp_flag_carry";
    }
    for (i = 0; i < fp->nrestrict && n < 64; i++) {
        int dup = 0;
        for (j = 0; j < n; j++) if (!_stricmp(items[j], fp->restrict_list[i])) { dup = 1; break; }
        if (!dup) items[n++] = fp->restrict_list[i];
    }

    sdk_printf(&b, "// Snapmap+ propStatusEffect\n{\n\tedit = {\n");
    sdk_printf(&b, "\t\tstatusEffect = "); emit_decl_escaped(&b, se_decl_name); sdk_printf(&b, ";\n");
    sdk_printf(&b, "\t\trestrictedStatusEffects = {\n\t\t\tnum = %u;\n", (unsigned)n);
    for (i = 0; i < n; i++) {
        sdk_printf(&b, "\t\t\titem[%u] = ", (unsigned)i);
        emit_decl_escaped(&b, items[i]);
        sdk_printf(&b, ";\n");
    }
    sdk_printf(&b, "\t\t}\n\t}\n}\n");
    if (b.oom || !b.p) { free(b.p); return NULL; }
    return b.p;
}

static char *build_throwable_decl(const frontier_parsed *fp)
{
    sdk_buf b = { 0 };
    const char *inherit = fp->base[0] ? fp->base : "throwable/frag_grenade";
    long long cd_ms = fp->has_cooldown ? (long long)llround(fp->cooldown * 1000.0) : 8000ll;
    sdk_printf(&b, "// Snapmap+ equipment throwable\n{\n");
    sdk_printf(&b, "\tinherit = "); emit_decl_escaped(&b, inherit); sdk_printf(&b, ";\n");
    sdk_printf(&b, "\tedit = {\n");
    sdk_printf(&b, "\t\tcooldownMS = %lld;\n", cd_ms);
    if (fp->worldmodel[0] || fp->model[0]) {
        sdk_printf(&b, "\t\tworldModel = ");
        emit_decl_escaped(&b, fp->worldmodel[0] ? fp->worldmodel : fp->model);
        sdk_printf(&b, ";\n");
    }
    sdk_printf(&b, "\t}\n}\n");
    if (b.oom || !b.p) { free(b.p); return NULL; }
    return b.p;
}

static char *build_equipment_damage_decl(const frontier_parsed *fp)
{
    sdk_buf b = { 0 };
    char num[32];
    double dmg = fp->has_damage_num ? fp->damage_num : 150.0;
    sdk_fmt(num, sizeof num, dmg);
    sdk_printf(&b,
        "// Snapmap+ equipment non-inventory damage\n"
        "{\n"
        "\tinherit = \"damage/base\";\n"
        "\tedit = {\n"
        "\t\tnonInventoryDamage = true;\n"
        "\t\tminDamage = %s;\n"
        "\t\tmaxDamage = %s;\n"
        "\t}\n"
        "}\n",
        num, num);
    if (b.oom || !b.p) { free(b.p); return NULL; }
    return b.p;
}

static char *build_perk_decl(const sh_frontier_result *res, const frontier_parsed *fp, int is_jumpboots)
{
    sdk_buf b = { 0 };
    sdk_printf(&b, "// Snapmap+ %s\n{\n", is_jumpboots ? "jumpBoots" : "perks");
    if (fp->base[0]) {
        sdk_printf(&b, "\tinherit = "); emit_decl_escaped(&b, fp->base); sdk_printf(&b, ";\n");
    }
    sdk_printf(&b, "\tedit = {\n");
    if (res && res->icon[0]) {
        sdk_printf(&b, "\t\ticon = "); emit_decl_escaped(&b, res->icon); sdk_printf(&b, ";\n");
    }
    sdk_printf(&b, "\t}\n}\n");
    if (b.oom || !b.p) { free(b.p); return NULL; }
    return b.p;
}

static char *build_lootdrop_decl(const frontier_parsed *fp)
{
    sdk_buf b = { 0 };
    const char *items[32];
    size_t n = 0, i;
    if (fp->drops_group) {
        for (i = 0; i < fp->drops_group->count && n < 32; i++) {
            const sdk_item *it = &fp->drops_group->items[i];
            if (it->count >= 2 && it->atoms[it->count - 1].kind == SDK_A_GROUP && it->atoms[it->count - 1].group) {
                const sdk_group *sg = it->atoms[it->count - 1].group;
                const sdk_item *ent_it = sdk_find(sg, "entity");
                if (!ent_it) ent_it = sdk_find(sg, "item");
                if (ent_it && ent_it->count >= 2 && ent_it->atoms[1].p) {
                    static char bufs[32][160];
                    sdk_text(&ent_it->atoms[1], bufs[n], sizeof bufs[n]);
                    items[n] = bufs[n];
                    n++;
                }
            }
        }
    }
    sdk_printf(&b, "// Snapmap+ lootDrop\n{\n");
    if (fp->base[0]) {
        sdk_printf(&b, "\tinherit = "); emit_decl_escaped(&b, fp->base); sdk_printf(&b, ";\n");
    }
    sdk_printf(&b, "\tedit = {\n\t\tmaxDroppedItems = %d;\n",
               fp->has_max_alive ? fp->max_alive : 4);
    sdk_printf(&b, "\t\tdroppableItems = {\n\t\t\tnum = %u;\n", (unsigned)n);
    for (i = 0; i < n; i++) {
        sdk_printf(&b, "\t\t\titem[%u] = {\n\t\t\t\titem = ", (unsigned)i);
        emit_decl_escaped(&b, items[i]);
        sdk_printf(&b, ";\n\t\t\t}\n");
    }
    sdk_printf(&b, "\t\t}\n\t}\n}\n");
    if (b.oom || !b.p) { free(b.p); return NULL; }
    return b.p;
}

static void emit_sh_props(sdk_buf *b, const sh_frontier_result *res, const frontier_parsed *fp)
{
    char num[64];
    sdk_printf(b, "\t\tsh_props = {\n");
    sdk_printf(b, "\t\t\tarchetype_kind = "); emit_decl_escaped(b, res->kind); sdk_printf(b, ";\n");
    if (res->label[0]) {
        sdk_printf(b, "\t\t\tlabel = "); emit_decl_escaped(b, res->label); sdk_printf(b, ";\n");
    }
    if (fp->avatar[0]) {
        sdk_printf(b, "\t\t\tavatar = "); emit_decl_escaped(b, fp->avatar); sdk_printf(b, ";\n");
    }
    if (!strcmp(res->kind, "playable_demon")) {
        char ddef[224];
        snprintf(ddef, sizeof ddef, "%s_demon", res->decl_name);
        sdk_printf(b, "\t\t\tdemon_def = "); emit_decl_escaped(b, ddef); sdk_printf(b, ";\n");
        if (fp->demon_model[0]) {
            sdk_printf(b, "\t\t\tdemon_model = "); emit_decl_escaped(b, fp->demon_model); sdk_printf(b, ";\n");
        }
        if (!fp->animweb[0] && (fp->locomotion_group || fp->anims_group)) {
            char adef[224];
            snprintf(adef, sizeof adef, "%s_animweb", res->decl_name);
            sdk_printf(b, "\t\t\tdemon_animweb = "); emit_decl_escaped(b, adef); sdk_printf(b, ";\n");
        }
    }
    if (fp->mode[0]) {
        sdk_printf(b, "\t\t\tmode = "); emit_decl_escaped(b, fp->mode); sdk_printf(b, ";\n");
    }
    if (fp->slot[0]) {
        sdk_printf(b, "\t\t\tslot = "); emit_decl_escaped(b, fp->slot); sdk_printf(b, ";\n");
    }
    if (fp->hud_theme[0]) {
        sdk_printf(b, "\t\t\thud_theme = "); emit_decl_escaped(b, fp->hud_theme); sdk_printf(b, ";\n");
    }
    if (fp->muzzle_tag[0]) {
        sdk_printf(b, "\t\t\tmuzzle_tag = "); emit_decl_escaped(b, fp->muzzle_tag); sdk_printf(b, ";\n");
    }
    if (fp->projectile[0]) {
        sdk_printf(b, "\t\t\tprojectile = "); emit_decl_escaped(b, fp->projectile); sdk_printf(b, ";\n");
    }
    if (fp->effect_class[0]) {
        sdk_printf(b, "\t\t\teffect_class = "); emit_decl_escaped(b, fp->effect_class); sdk_printf(b, ";\n");
    }
    if (fp->screen_anchor_str[0]) {
        sdk_printf(b, "\t\t\tscreen_anchor = "); emit_decl_escaped(b, fp->screen_anchor_str); sdk_printf(b, ";\n");
    } else if (fp->has_screen_anchor_vec) {
        char sx[32], sy[32], sz[32];
        sdk_fmt(sx, sizeof sx, fp->screen_anchor_vec[0]);
        sdk_fmt(sy, sizeof sy, fp->screen_anchor_vec[1]);
        sdk_fmt(sz, sizeof sz, fp->screen_anchor_vec[2]);
        sdk_printf(b, "\t\t\tscreen_anchor = {\n\t\t\t\tx = %s;\n\t\t\t\ty = %s;\n\t\t\t\tz = %s;\n\t\t\t}\n",
                   sx, sy, sz);
    }
    if (fp->video[0]) {
        sdk_printf(b, "\t\t\tvideo = "); emit_decl_escaped(b, fp->video); sdk_printf(b, ";\n");
    }
    if (fp->speaker[0]) {
        sdk_printf(b, "\t\t\tspeaker = "); emit_decl_escaped(b, fp->speaker); sdk_printf(b, ";\n");
    }
    if (fp->subtitle[0]) {
        sdk_printf(b, "\t\t\tsubtitle = "); emit_decl_escaped(b, fp->subtitle); sdk_printf(b, ";\n");
    }
    if (fp->reverb_bus[0]) {
        sdk_printf(b, "\t\t\treverb_bus = "); emit_decl_escaped(b, fp->reverb_bus); sdk_printf(b, ";\n");
    }
    if (fp->skybox[0]) {
        sdk_printf(b, "\t\t\tskybox = "); emit_decl_escaped(b, fp->skybox); sdk_printf(b, ";\n");
    }
    if (fp->weather_fx[0]) {
        sdk_printf(b, "\t\t\tweather_fx = "); emit_decl_escaped(b, fp->weather_fx); sdk_printf(b, ";\n");
    }
    if (fp->team[0]) {
        sdk_printf(b, "\t\t\tteam = "); emit_decl_escaped(b, fp->team); sdk_printf(b, ";\n");
    }
    if (fp->sound_enter[0]) {
        sdk_printf(b, "\t\t\tsound_enter = "); emit_decl_escaped(b, fp->sound_enter); sdk_printf(b, ";\n");
    }
    if (fp->sound_exit[0]) {
        sdk_printf(b, "\t\t\tsound_exit = "); emit_decl_escaped(b, fp->sound_exit); sdk_printf(b, ";\n");
    }
    if (fp->fx_enter[0]) {
        sdk_printf(b, "\t\t\tfx_enter = "); emit_decl_escaped(b, fp->fx_enter); sdk_printf(b, ";\n");
    }
    if (fp->fx_exit[0]) {
        sdk_printf(b, "\t\t\tfx_exit = "); emit_decl_escaped(b, fp->fx_exit); sdk_printf(b, ";\n");
    }
    if (fp->damage_decl[0]) {
        sdk_printf(b, "\t\t\tdamage_decl = "); emit_decl_escaped(b, fp->damage_decl); sdk_printf(b, ";\n");
    }
    if (fp->has_damage_num) {
        sdk_fmt(num, sizeof num, fp->damage_num);
        sdk_printf(b, "\t\t\tdamage = %s;\n", num);
    }
    if (fp->has_health) {
        sdk_fmt(num, sizeof num, fp->health);
        sdk_printf(b, "\t\t\thealth = %s;\n", num);
    }
    if (fp->has_armor) {
        sdk_fmt(num, sizeof num, fp->armor);
        sdk_printf(b, "\t\t\tarmor = %s;\n", num);
    }
    if (fp->has_duration) {
        sdk_fmt(num, sizeof num, fp->duration);
        sdk_printf(b, "\t\t\tduration = %s;\n", num);
    }
    if (fp->has_cooldown) {
        sdk_fmt(num, sizeof num, fp->cooldown);
        sdk_printf(b, "\t\t\tcooldown = %s;\n", num);
    }
    if (fp->has_speed_scale) {
        sdk_fmt(num, sizeof num, fp->speed_scale);
        sdk_printf(b, "\t\t\tspeed_scale = %s;\n", num);
    }
    if (fp->has_gravity_scale) {
        sdk_fmt(num, sizeof num, fp->gravity_scale);
        sdk_printf(b, "\t\t\tgravity_scale = %s;\n", num);
    }
    if (fp->has_flight) {
        sdk_printf(b, "\t\t\tflight = %s;\n", fp->flight ? "true" : "false");
    }
    if (fp->has_camera_distance) {
        sdk_fmt(num, sizeof num, fp->camera_distance);
        sdk_printf(b, "\t\t\tcamera_distance = %s;\n", num);
    }
    if (fp->has_camera_up) {
        sdk_fmt(num, sizeof num, fp->camera_up);
        sdk_printf(b, "\t\t\tcamera_up = %s;\n", num);
    }
    if (fp->has_camera_right) {
        sdk_fmt(num, sizeof num, fp->camera_right);
        sdk_printf(b, "\t\t\tcamera_right = %s;\n", num);
    }
    if (fp->has_fov) {
        sdk_fmt(num, sizeof num, fp->fov);
        sdk_printf(b, "\t\t\tfov = %s;\n", num);
    }
    if (fp->has_yaw_limit) {
        sdk_fmt(num, sizeof num, fp->yaw_limit);
        sdk_printf(b, "\t\t\tyaw_limit = %s;\n", num);
    }
    if (fp->has_pitch_limit) {
        sdk_fmt(num, sizeof num, fp->pitch_min);
        sdk_printf(b, "\t\t\tpitch_limit_min = %s;\n", num);
        sdk_fmt(num, sizeof num, fp->pitch_max);
        sdk_printf(b, "\t\t\tpitch_limit_max = %s;\n", num);
    }
    if (fp->has_seat_offset) {
        char sx[32], sy[32], sz[32];
        sdk_fmt(sx, sizeof sx, fp->seat_offset[0]);
        sdk_fmt(sy, sizeof sy, fp->seat_offset[1]);
        sdk_fmt(sz, sizeof sz, fp->seat_offset[2]);
        sdk_printf(b, "\t\t\tseat_offset = {\n\t\t\t\tx = %s;\n\t\t\t\ty = %s;\n\t\t\t\tz = %s;\n\t\t\t}\n",
                   sx, sy, sz);
    }
    if (fp->has_follow_radius) {
        sdk_fmt(num, sizeof num, fp->follow_radius);
        sdk_printf(b, "\t\t\tfollow_radius = %s;\n", num);
    }
    if (fp->has_max_alive) {
        sdk_printf(b, "\t\t\tmax_alive = %d;\n", fp->max_alive);
    }
    if (fp->abilities_json) {
        sdk_printf(b, "\t\t\tabilities_json = "); emit_decl_escaped(b, fp->abilities_json); sdk_printf(b, ";\n");
    }
    if (fp->pages_json) {
        sdk_printf(b, "\t\t\tpages_json = "); emit_decl_escaped(b, fp->pages_json); sdk_printf(b, ";\n");
    }
    if (fp->stems_json) {
        sdk_printf(b, "\t\t\tstems_json = "); emit_decl_escaped(b, fp->stems_json); sdk_printf(b, ";\n");
    }
    if (fp->waves_json) {
        sdk_printf(b, "\t\t\twaves_json = "); emit_decl_escaped(b, fp->waves_json); sdk_printf(b, ";\n");
    }
    if (fp->drops_json) {
        sdk_printf(b, "\t\t\tdrops_json = "); emit_decl_escaped(b, fp->drops_json); sdk_printf(b, ";\n");
    }
    if (fp->nrestrict > 0) {
        sdk_buf rj = { 0 };
        size_t i;
        sdk_printf(&rj, "[");
        for (i = 0; i < fp->nrestrict; i++) {
            if (i) sdk_printf(&rj, ",");
            emit_json_escaped(&rj, fp->restrict_list[i]);
        }
        sdk_printf(&rj, "]");
        if (!rj.oom && rj.p) {
            sdk_printf(b, "\t\t\trestrict_json = "); emit_decl_escaped(b, rj.p); sdk_printf(b, ";\n");
        }
        free(rj.p);
    }
    sdk_printf(b, "\t\t}\n");
}

static char *build_frontier_sedef(const sh_sdk_frontier_def *def, const sh_frontier_result *res,
                                  const char *title_key, const char *desc_key, const char *cat_tag)
{
    sdk_buf b = { 0 };
    size_t i;
    const char *icon = res->icon[0] ? res->icon : def->icon_fallback;
    sdk_printf(&b, "// Snapmap+ Frontier Toybox row: %s (%s)\n{\n", res->decl_name, res->kind);
    sdk_printf(&b, "\tinherit = \"%s\";\n", def->sedef_inherit);
    sdk_printf(&b, "\tedit = {\n");
    sdk_printf(&b, "\t\tpreviewImage = "); emit_decl_escaped(&b, icon); sdk_printf(&b, ";\n");
    sdk_printf(&b, "\t\tdisplayNameTag = \"#str_%s\";\n", title_key);
    sdk_printf(&b, "\t\tdisplayDescriptionTag = \"#str_%s\";\n", desc_key);
    sdk_printf(&b, "\t\tmetaCategoryNameTag = \"%s\";\n", def->meta_category_tag);
    sdk_printf(&b, "\t\tcategoryNameTag = "); emit_decl_escaped(&b, cat_tag); sdk_printf(&b, ";\n");
    sdk_printf(&b, "\t\tentityDef = "); emit_decl_escaped(&b, res->decl_name); sdk_printf(&b, ";\n");
    if (res->is_swf_terminal) {
        sdk_printf(&b, "\t\tisSWFObject = true;\n");
    } else if (!strcmp(res->kind, "gui_terminal") && !res->has_custom_model) {
        /* Prevent invisible tag-only kiosk tiles in the SnapMap 3D editor viewport. */
        sdk_printf(&b,
            "\t\trenderInfo = {\n"
            "\t\t\talwaysDrawBounds = true;\n"
            "\t\t\talwaysDrawLabel = true;\n"
            "\t\t\tsize = {\n"
            "\t\t\t\tx = 80;\n"
            "\t\t\t\ty = 80;\n"
            "\t\t\t\tz = 85;\n"
            "\t\t\t}\n"
            "\t\t}\n");
    } else if (!strcmp(def->sedef_inherit, "logic/relay")) {
        sdk_printf(&b, "\t\trenderInfo = {\n\t\t\tmodelIcon = ");
        emit_decl_escaped(&b, icon);
        sdk_printf(&b, ";\n\t\t}\n");
    }
    if (def->placement_flags && def->placement_flags[0]) {
        sdk_printf(&b, "\t\tplacementFlags = \"%s\";\n", def->placement_flags);
    }
    if (res->ninputs > 0) {
        sdk_printf(&b, "\t\tinputs = {\n\t\t\tnum = %u;\n", (unsigned)res->ninputs);
        for (i = 0; i < res->ninputs; i++) {
            sdk_printf(&b, "\t\t\titem[%u] = \"%s\";\n", (unsigned)i, res->inputs[i].sedef_name);
        }
        sdk_printf(&b, "\t\t}\n");
    }
    if (res->noutputs > 0) {
        sdk_printf(&b, "\t\toutputs = {\n\t\t\tnum = %u;\n", (unsigned)res->noutputs);
        for (i = 0; i < res->noutputs; i++) {
            sdk_printf(&b, "\t\t\titem[%u] = \"%s\";\n", (unsigned)i, res->outputs[i].sedef_name);
        }
        sdk_printf(&b, "\t\t}\n");
    }
    sdk_printf(&b, "\t}\n}\n");
    if (b.oom || !b.p) { free(b.p); return NULL; }
    return b.p;
}

static void register_frontier_pins_runtime(const sh_frontier_result *res)
{
    size_t i;
    if (!res || !res->decl_name[0]) return;
    for (i = 0; i < res->ninputs; i++) {
        sh_sdk_logic_node_add_runtime_pin(res->inputs[i].def_name, res->decl_name, res->inputs[i].name, 0);
    }
    for (i = 0; i < res->noutputs; i++) {
        sh_sdk_logic_node_add_runtime_pin(res->outputs[i].def_name, res->decl_name, res->outputs[i].name, 1);
    }
}

void sh_sdk_frontier_free(sh_frontier_result *res)
{
    size_t i;
    if (!res) return;
    free(res->primary_text);
    free(res->row_sedef_text);
    for (i = 0; i < res->ncompanions; i++) free(res->companions[i].text);
    free(res->companions);
    for (i = 0; i < res->ninputs; i++) {
        free(res->inputs[i].def_text);
        free(res->inputs[i].sedef_text);
    }
    free(res->inputs);
    for (i = 0; i < res->noutputs; i++) {
        free(res->outputs[i].def_text);
        free(res->outputs[i].sedef_text);
    }
    free(res->outputs);
    for (i = 0; i < res->nstrings; i++) free(res->strings[i].text);
    free(res->strings);
    memset(res, 0, sizeof *res);
}

int sh_sdk_frontier_build(const char *path, const char *text, size_t len,
                          sh_frontier_result *out, char *why, size_t why_len,
                          char **notes, char **needs)
{
    char kind[64] = "", folder[48] = "", salt[32] = "", hex8[9] = "";
    char title_key[96] = "", desc_key[96] = "", cat_key[96] = "", cat_tag[128] = "";
    const sh_sdk_frontier_def *def;
    char *cleaned = NULL, *dname = NULL;
    raw_slice *raw_edits = NULL;
    size_t nraw_edits = 0, i;
    sdk_doc d;
    frontier_parsed fp;
    sdk_buf nb = { 0 };
    int r;

    if (out) memset(out, 0, sizeof *out);
    if (why && why_len) why[0] = 0;
    if (notes) *notes = NULL;
    if (needs) *needs = NULL;
    if (!out || !text || !len) return SH_LOOK_SAME;

    if (!sdk_first_type(text, len, kind, sizeof kind)) return SH_LOOK_SAME;
    def = sh_sdk_frontier_find(kind);
    if (!def) return SH_LOOK_SAME;

    memset(&fp, 0, sizeof fp);
    memset(&d, 0, sizeof d);

    r = strip_raw_edit_blocks(path, text, len, &cleaned, &raw_edits, &nraw_edits, why, why_len);
    if (r < 0) return SH_LOOK_OOM;
    if (r == 0) return SH_LOOK_MISTAKE;

    r = sdk_parse(path, cleaned, len, &d, why, why_len);
    if (r < 0) { free(cleaned); free(raw_edits); return SH_LOOK_OOM; }
    if (r == 0) { free(cleaned); free(raw_edits); return SH_LOOK_MISTAKE; }

    copyz(out->kind, sizeof out->kind, def->name);
    extract_decl_folder(path, folder, sizeof folder);
    copyz(out->decl_type, sizeof out->decl_type, folder);
    dname = sh_sdk_decl_name(path);
    if (dname) {
        copyz(out->decl_name, sizeof out->decl_name, dname);
        free(dname);
    } else {
        copyz(out->decl_name, sizeof out->decl_name, "mods/local/frontier_item");
    }
    extract_mod_salt(out->decl_name, salt, sizeof salt);
    out->toybox = def->auto_toybox;

    /* Parse and validate all items in d.root. */
    for (i = 0; i < d.root->count; i++) {
        const sdk_item *it = &d.root->items[i];
        char w[64];
        if (!it->count) continue;
        if (it->atoms[0].kind != SDK_A_WORD) {
            sdk_say(why, why_len, &d, it->line, "each entry of '%s' must start with a field name.", def->name);
            goto mistake;
        }
        sdk_text(&it->atoms[0], w, sizeof w);
        if (i == 0 && !_stricmp(w, "type")) continue;
        if (!_stricmp(w, "type")) {
            sdk_say(why, why_len, &d, it->line, "'type' may only appear once as the first line.");
            goto mistake;
        }
        if (is_env_only_field(w)) {
            if (strcmp(def->name, "atmosphere_theme") != 0) {
                sdk_say(why, why_len, &d, it->line, "'%s' is only valid on 'type atmosphere_theme' or 'type environment'.", w);
                goto mistake;
            }
            continue;
        }

        if (!_stricmp(w, "name") || !_stricmp(w, "label")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'%s' expects a title string.", w);
                goto mistake;
            }
            sdk_text(&it->atoms[1], out->label, sizeof out->label);
        } else if (!_stricmp(w, "description")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_STRING) {
                sdk_say(why, why_len, &d, it->line, "'description' expects a quoted text string.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], out->description, sizeof out->description);
        } else if (!_stricmp(w, "category")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'category' expects a category name or #str_ tag.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], out->category, sizeof out->category);
        } else if (!_stricmp(w, "icon") || !_stricmp(w, "image")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'%s' expects an icon material or image path.", w);
                goto mistake;
            }
            sdk_text(&it->atoms[1], out->icon, sizeof out->icon);
        } else if (!_stricmp(w, "toybox")) {
            if (it->count != 2 || !read_bool_atom(&it->atoms[1], &fp.toybox)) {
                sdk_say(why, why_len, &d, it->line, "'toybox' expects yes/no or true/false.");
                goto mistake;
            }
            fp.has_toybox = 1;
            out->toybox = fp.toybox;
        } else if (!_stricmp(w, "base")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'base' expects a parent decl path.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.base, sizeof fp.base);
        } else if (!_stricmp(w, "model")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'model' expects a render model path.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.model, sizeof fp.model);
            out->has_custom_model = fp.model[0] != 0;
        } else if (!_stricmp(w, "worldmodel")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'worldmodel' expects a render model path.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.worldmodel, sizeof fp.worldmodel);
        } else if (!_stricmp(w, "viewmodel")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'viewmodel' expects a 1P model path.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.viewmodel, sizeof fp.viewmodel);
        } else if (!_stricmp(w, "material")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'material' expects a material decl path.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.material, sizeof fp.material);
        } else if (!_stricmp(w, "animweb")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'animweb' expects an animWeb decl path.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.animweb, sizeof fp.animweb);
        } else if (!_stricmp(w, "fx")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'fx' expects an effect decl path.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.fx, sizeof fp.fx);
        } else if (!_stricmp(w, "sound")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'sound' expects a sound event or audio path.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.sound, sizeof fp.sound);
        } else if (!_stricmp(w, "scale")) {
            if (it->count != 2 || !read_vec3_atom(&it->atoms[1], fp.scale) ||
                fp.scale[0] <= 0.0 || fp.scale[1] <= 0.0 || fp.scale[2] <= 0.0) {
                sdk_say(why, why_len, &d, it->line, "'scale' expects a positive number or { x, y, z }.");
                goto mistake;
            }
            fp.has_scale = 1;
        } else if (!_stricmp(w, "collision")) {
            if (it->count != 2 || !read_bool_atom(&it->atoms[1], &fp.collision)) {
                sdk_say(why, why_len, &d, it->line, "'collision' expects yes/no or true/false.");
                goto mistake;
            }
            fp.has_collision = 1;
        } else if (!_stricmp(w, "avatar")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'avatar' expects a 3rd-person entityDef or mesh path.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.avatar, sizeof fp.avatar);
        } else if (!_stricmp(w, "demon_model")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'demon_model' expects a 3rd-person MD6 model path.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.demon_model, sizeof fp.demon_model);
        } else if (!_stricmp(w, "walk_speed")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || !(it->atoms[1].num > 0.0)) {
                sdk_say(why, why_len, &d, it->line, "'walk_speed' expects a positive speed in units/sec.");
                goto mistake;
            }
            fp.walk_speed = it->atoms[1].num;
            fp.has_walk_speed = 1;
        } else if (!_stricmp(w, "run_speed")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || !(it->atoms[1].num > 0.0)) {
                sdk_say(why, why_len, &d, it->line, "'run_speed' expects a positive speed in units/sec.");
                goto mistake;
            }
            fp.run_speed = it->atoms[1].num;
            fp.has_run_speed = 1;
        } else if (!_stricmp(w, "sprint_speed")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || !(it->atoms[1].num > 0.0)) {
                sdk_say(why, why_len, &d, it->line, "'sprint_speed' expects a positive speed in units/sec.");
                goto mistake;
            }
            fp.sprint_speed = it->atoms[1].num;
            fp.has_sprint_speed = 1;
        } else if (!_stricmp(w, "locomotion")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_GROUP || !it->atoms[1].group) {
                sdk_say(why, why_len, &d, it->line, "'locomotion' expects a { ... } block of locomotion clip aliases.");
                goto mistake;
            }
            fp.locomotion_group = it->atoms[1].group;
        } else if (!_stricmp(w, "anims")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_GROUP || !it->atoms[1].group) {
                sdk_say(why, why_len, &d, it->line, "'anims' expects a { ... } block of action clip aliases.");
                goto mistake;
            }
            fp.anims_group = it->atoms[1].group;
        } else if (!_stricmp(w, "health")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || !(it->atoms[1].num > 0.0)) {
                sdk_say(why, why_len, &d, it->line, "'health' expects a positive number.");
                goto mistake;
            }
            fp.health = it->atoms[1].num;
            fp.has_health = 1;
        } else if (!_stricmp(w, "armor")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || !(it->atoms[1].num >= 0.0)) {
                sdk_say(why, why_len, &d, it->line, "'armor' expects a number of 0 or more.");
                goto mistake;
            }
            fp.armor = it->atoms[1].num;
            fp.has_armor = 1;
        } else if (!_stricmp(w, "duration")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || !(it->atoms[1].num >= 0.0)) {
                sdk_say(why, why_len, &d, it->line, "'duration' expects a non-negative duration in seconds.");
                goto mistake;
            }
            fp.duration = it->atoms[1].num;
            fp.has_duration = 1;
        } else if (!_stricmp(w, "cooldown")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || !(it->atoms[1].num >= 0.0)) {
                sdk_say(why, why_len, &d, it->line, "'cooldown' expects a non-negative cooldown in seconds.");
                goto mistake;
            }
            fp.cooldown = it->atoms[1].num;
            fp.has_cooldown = 1;
        } else if (!_stricmp(w, "speed_scale")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || !(it->atoms[1].num > 0.0)) {
                sdk_say(why, why_len, &d, it->line, "'speed_scale' expects a positive speed multiplier.");
                goto mistake;
            }
            fp.speed_scale = it->atoms[1].num;
            fp.has_speed_scale = 1;
        } else if (!_stricmp(w, "gravity_scale")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || !(it->atoms[1].num >= 0.0)) {
                sdk_say(why, why_len, &d, it->line, "'gravity_scale' expects a number of 0 or more.");
                goto mistake;
            }
            fp.gravity_scale = it->atoms[1].num;
            fp.has_gravity_scale = 1;
        } else if (!_stricmp(w, "flight")) {
            if (it->count != 2 || !read_bool_atom(&it->atoms[1], &fp.flight)) {
                sdk_say(why, why_len, &d, it->line, "'flight' expects yes/no or true/false.");
                goto mistake;
            }
            fp.has_flight = 1;
        } else if (!_stricmp(w, "camera_distance")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || !(it->atoms[1].num > 0.0)) {
                sdk_say(why, why_len, &d, it->line, "'camera_distance' expects a positive distance in game units.");
                goto mistake;
            }
            fp.camera_distance = it->atoms[1].num;
            fp.has_camera_distance = 1;
        } else if (!_stricmp(w, "camera_up")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER) {
                sdk_say(why, why_len, &d, it->line, "'camera_up' expects a vertical offset number.");
                goto mistake;
            }
            fp.camera_up = it->atoms[1].num;
            fp.has_camera_up = 1;
        } else if (!_stricmp(w, "camera_right")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER) {
                sdk_say(why, why_len, &d, it->line, "'camera_right' expects a lateral shoulder offset number.");
                goto mistake;
            }
            fp.camera_right = it->atoms[1].num;
            fp.has_camera_right = 1;
        } else if (!_stricmp(w, "fov")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER ||
                it->atoms[1].num < 30.0 || it->atoms[1].num > 140.0) {
                sdk_say(why, why_len, &d, it->line, "'fov' expects a camera field-of-view in degrees between 30 and 140.");
                goto mistake;
            }
            fp.fov = it->atoms[1].num;
            fp.has_fov = 1;
        } else if (!_stricmp(w, "hud_theme")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'hud_theme' expects a HUD theme identifier.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.hud_theme, sizeof fp.hud_theme);
        } else if (!_stricmp(w, "abilities")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_GROUP) {
                sdk_say(why, why_len, &d, it->line, "'abilities' expects a { ... } block of ability slots.");
                goto mistake;
            }
            free(fp.abilities_json);
            fp.abilities_json = group_to_json_str(it->atoms[1].group);
            if (!fp.abilities_json) goto oom;
        } else if (!_stricmp(w, "yaw_limit")) {
            double v[2];
            int nn = (it->count == 2) ? sdk_numbers(&it->atoms[1], v, 2) : 0;
            if (nn == 1 && v[0] >= 0.0 && v[0] <= 180.0) {
                fp.yaw_limit = v[0];
            } else if (nn == 2 && v[1] >= v[0]) {
                fp.yaw_limit = (fabs(v[0]) > fabs(v[1])) ? fabs(v[0]) : fabs(v[1]);
                if (fp.yaw_limit > 180.0) fp.yaw_limit = 180.0;
            } else {
                sdk_say(why, why_len, &d, it->line, "'yaw_limit' expects a half-angle in degrees between 0 and 180.");
                goto mistake;
            }
            fp.has_yaw_limit = 1;
        } else if (!_stricmp(w, "pitch_limit")) {
            double v[2];
            int nn = (it->count == 2) ? sdk_numbers(&it->atoms[1], v, 2) : 0;
            if (nn == 1 && v[0] > 0.0 && v[0] <= 90.0) {
                fp.pitch_min = -v[0];
                fp.pitch_max = v[0];
            } else if (nn == 2 && v[0] <= v[1] && v[0] >= -90.0 && v[1] <= 90.0) {
                fp.pitch_min = v[0];
                fp.pitch_max = v[1];
            } else {
                sdk_say(why, why_len, &d, it->line, "'pitch_limit' expects a positive angle or { min_deg, max_deg } within [-90, 90].");
                goto mistake;
            }
            fp.has_pitch_limit = 1;
        } else if (!_stricmp(w, "muzzle_tag")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'muzzle_tag' expects a bone/tag name.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.muzzle_tag, sizeof fp.muzzle_tag);
        } else if (!_stricmp(w, "seat_offset")) {
            if (it->count != 2 || !read_vec3_atom(&it->atoms[1], fp.seat_offset)) {
                sdk_say(why, why_len, &d, it->line, "'seat_offset' expects a { x, y, z } offset.");
                goto mistake;
            }
            fp.has_seat_offset = 1;
        } else if (!_stricmp(w, "projectile")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'projectile' expects a projectile decl path.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.projectile, sizeof fp.projectile);
        } else if (!_stricmp(w, "damage")) {
            if (it->count != 2) {
                sdk_say(why, why_len, &d, it->line, "'damage' expects a damage number or damage decl path.");
                goto mistake;
            }
            if (it->atoms[1].kind == SDK_A_NUMBER) {
                if (it->atoms[1].num < 0.0) {
                    sdk_say(why, why_len, &d, it->line, "'damage' expects a non-negative number.");
                    goto mistake;
                }
                fp.damage_num = it->atoms[1].num;
                fp.has_damage_num = 1;
            } else if (it->atoms[1].kind == SDK_A_STRING || it->atoms[1].kind == SDK_A_WORD) {
                sdk_text(&it->atoms[1], fp.damage_decl, sizeof fp.damage_decl);
            } else {
                sdk_say(why, why_len, &d, it->line, "'damage' expects a damage number or damage decl path.");
                goto mistake;
            }
        } else if (!_stricmp(w, "slot")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'slot' expects a slot identifier (e.g. \"throwable\" or \"shoulder\").");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.slot, sizeof fp.slot);
            if (!strcmp(def->name, "equipment") &&
                _stricmp(fp.slot, "throwable") && _stricmp(fp.slot, "shoulder") && _stricmp(fp.slot, "aux")) {
                sdk_say(why, why_len, &d, it->line,
                        "equipment 'slot' must be \"throwable\", \"shoulder\", or \"aux\", got \"%s\".", fp.slot);
                goto mistake;
            }
        } else if (!_stricmp(w, "mode")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'mode' expects a mode name.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.mode, sizeof fp.mode);
            if (!strcmp(def->name, "turret") &&
                _stricmp(fp.mode, "mountable") && _stricmp(fp.mode, "autonomous") && _stricmp(fp.mode, "hybrid")) {
                sdk_say(why, why_len, &d, it->line,
                        "turret 'mode' must be \"mountable\", \"autonomous\", or \"hybrid\", got \"%s\".", fp.mode);
                goto mistake;
            }
            if (!strcmp(def->name, "gui_terminal") &&
                _stricmp(fp.mode, "cursor") && _stricmp(fp.mode, "swf") && _stricmp(fp.mode, "video")) {
                sdk_say(why, why_len, &d, it->line,
                        "gui_terminal 'mode' must be \"cursor\", \"swf\", or \"video\", got \"%s\".", fp.mode);
                goto mistake;
            }
            if (!strcmp(def->name, "squadmate") &&
                _stricmp(fp.mode, "ai_actor") && _stricmp(fp.mode, "player_bot")) {
                sdk_say(why, why_len, &d, it->line,
                        "squadmate 'mode' must be \"ai_actor\" or \"player_bot\", got \"%s\".", fp.mode);
                goto mistake;
            }
        } else if (!_stricmp(w, "effect_class")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'effect_class' expects one of DOOM's 18 idStatusEffect* C++ classes.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.effect_class, sizeof fp.effect_class);
            if (!sh_sdk_frontier_valid_status_effect_class(fp.effect_class)) {
                const char *near_cls = sh_sdk_frontier_nearest_status_effect_class(fp.effect_class);
                if (near_cls)
                    sdk_say(why, why_len, &d, it->line,
                            "'%s' is not a valid DOOM 2016 idStatusEffect C++ class; did you mean '%s'?",
                            fp.effect_class, near_cls);
                else
                    sdk_say(why, why_len, &d, it->line,
                            "'%s' is not one of DOOM 2016's 18 idStatusEffect* C++ classes.",
                            fp.effect_class);
                goto mistake;
            }
        } else if (!_stricmp(w, "restrict")) {
            if (it->count != 2) {
                sdk_say(why, why_len, &d, it->line, "'restrict' expects a decl name or { ... } list.");
                goto mistake;
            }
            r = parse_string_list(&it->atoms[1], &fp.restrict_list, &fp.nrestrict);
            if (r < 0) goto oom;
            if (r == 0) {
                sdk_say(why, why_len, &d, it->line, "'restrict' expects statusEffect or item names.");
                goto mistake;
            }
        } else if (!_stricmp(w, "screen_anchor")) {
            if (it->count != 2) {
                sdk_say(why, why_len, &d, it->line, "'screen_anchor' expects a tag/bone name or { x, y, z } offset.");
                goto mistake;
            }
            if (read_vec3_atom(&it->atoms[1], fp.screen_anchor_vec)) {
                fp.has_screen_anchor_vec = 1;
            } else if (it->atoms[1].kind == SDK_A_STRING || it->atoms[1].kind == SDK_A_WORD) {
                sdk_text(&it->atoms[1], fp.screen_anchor_str, sizeof fp.screen_anchor_str);
            } else {
                sdk_say(why, why_len, &d, it->line, "'screen_anchor' expects a tag/bone name or { x, y, z } offset.");
                goto mistake;
            }
        } else if (!_stricmp(w, "video") || !_stricmp(w, "gui")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'%s' expects a Bink2 movie or .bswf path.", w);
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.video, sizeof fp.video);
        } else if (!_stricmp(w, "stems")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_GROUP || !it->atoms[1].group ||
                it->atoms[1].group->count == 0) {
                sdk_say(why, why_len, &d, it->line, "'stems' expects a non-empty { ... } block of music stems.");
                goto mistake;
            }
            fp.nstems = it->atoms[1].group->count;
            free(fp.stems_json);
            fp.stems_json = group_to_json_str(it->atoms[1].group);
            if (!fp.stems_json) goto oom;
        } else if (!_stricmp(w, "speaker")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'speaker' expects a speaker display name or #str_ tag.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.speaker, sizeof fp.speaker);
        } else if (!_stricmp(w, "subtitle")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'subtitle' expects a #str_ key or subtitle text.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.subtitle, sizeof fp.subtitle);
        } else if (!_stricmp(w, "pages")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_GROUP || !it->atoms[1].group) {
                sdk_say(why, why_len, &d, it->line, "'pages' expects a { ... } block of pages.");
                goto mistake;
            }
            if (!strcmp(def->name, "codex_entry")) {
                r = parse_string_list(&it->atoms[1], &fp.codex_pages, &fp.ncodex_pages);
                if (r < 0) goto oom;
                if (r == 0 && it->atoms[1].group) {
                    size_t pi;
                    for (pi = 0; pi < it->atoms[1].group->count; pi++) {
                        const sdk_item *pit = &it->atoms[1].group->items[pi];
                        char pbuf[512] = "";
                        char **grown;
                        if (pit->count >= 2 && pit->atoms[pit->count - 1].kind == SDK_A_GROUP &&
                            pit->atoms[pit->count - 1].group) {
                            const sdk_group *pg = pit->atoms[pit->count - 1].group;
                            const sdk_item * f_it = sdk_find(pg, "body");
                            if (!f_it) f_it = sdk_find(pg, "text");
                            if (!f_it) f_it = sdk_find(pg, "subtitle");
                            if (!f_it) f_it = sdk_find(pg, "title");
                            if (f_it && f_it->count >= 2) sdk_text(&f_it->atoms[1], pbuf, sizeof pbuf);
                            else copyz(pbuf, sizeof pbuf, "Page");
                        } else {
                            r = 0;
                            break;
                        }
                        grown = (char **)realloc(fp.codex_pages, (fp.ncodex_pages + 1) * sizeof *grown);
                        if (!grown) goto oom;
                        fp.codex_pages = grown;
                        fp.codex_pages[fp.ncodex_pages] = _strdup(pbuf);
                        if (!fp.codex_pages[fp.ncodex_pages]) goto oom;
                        fp.ncodex_pages++;
                        r = 1;
                    }
                }
                if (r == 0 || fp.ncodex_pages < 1 || fp.ncodex_pages > 6) {
                    sdk_say(why, why_len, &d, it->line,
                            "codex_entry 'pages' must contain between 1 and 6 pages (idSnapMapGameEntity_CodexMessage engine limit), got %u.",
                            (unsigned)fp.ncodex_pages);
                    goto mistake;
                }
            }
            free(fp.pages_json);
            fp.pages_json = group_to_json_str(it->atoms[1].group);
            if (!fp.pages_json) goto oom;
        } else if (!_stricmp(w, "reverb_bus")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'reverb_bus' expects a Wwise acoustic environment / bus name.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.reverb_bus, sizeof fp.reverb_bus);
        } else if (!_stricmp(w, "skybox")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'skybox' expects a skybox model or material path.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.skybox, sizeof fp.skybox);
        } else if (!_stricmp(w, "weather_fx")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'weather_fx' expects a weather effect decl path.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.weather_fx, sizeof fp.weather_fx);
        } else if (!_stricmp(w, "team")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'team' expects a gameTeam_t such as \"TEAM_ONE\" or \"TEAM_TWO\".");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.team, sizeof fp.team);
            if (!valid_team_name(fp.team)) {
                sdk_say(why, why_len, &d, it->line,
                        "'team' must be one of TEAM_ONE, TEAM_TWO, TEAM_THREE, TEAM_FOUR, TEAM_NONE, or TEAM_SPECTATOR, got \"%s\".",
                        fp.team);
                goto mistake;
            }
        } else if (!_stricmp(w, "follow_radius")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || !(it->atoms[1].num > 0.0)) {
                sdk_say(why, why_len, &d, it->line, "'follow_radius' expects a positive distance in game units.");
                goto mistake;
            }
            fp.follow_radius = it->atoms[1].num;
            fp.has_follow_radius = 1;
        } else if (!_stricmp(w, "max_alive")) {
            double v = 0;
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER ||
                floor(it->atoms[1].num) != it->atoms[1].num) {
                sdk_say(why, why_len, &d, it->line, "'max_alive' expects a whole integer count.");
                goto mistake;
            }
            v = it->atoms[1].num;
            if (!strcmp(def->name, "wave_director") && (v < 1.0 || v > 12.0)) {
                sdk_say(why, why_len, &d, it->line,
                        "wave_director 'max_alive' must be between 1 and 12 (SnapMap active AI cap), got %d.",
                        (int)v);
                goto mistake;
            }
            if (v < 1.0) {
                sdk_say(why, why_len, &d, it->line, "'max_alive' must be at least 1.");
                goto mistake;
            }
            fp.max_alive = (int)v;
            fp.has_max_alive = 1;
        } else if (!_stricmp(w, "waves")) {
            size_t wi;
            if (it->count != 2 || it->atoms[1].kind != SDK_A_GROUP || !it->atoms[1].group ||
                it->atoms[1].group->count == 0) {
                sdk_say(why, why_len, &d, it->line, "'waves' expects a non-empty { ... } block of wave definitions.");
                goto mistake;
            }
            for (wi = 0; wi < it->atoms[1].group->count; wi++) {
                const sdk_item *wit = &it->atoms[1].group->items[wi];
                if (wit->count == 2 && wit->atoms[1].kind == SDK_A_GROUP && wit->atoms[1].group) {
                    const sdk_item *ce = sdk_find(wit->atoms[1].group, "count");
                    const sdk_item *ee = sdk_find(wit->atoms[1].group, "elite_effect");
                    if (ce && (ce->count != 2 || ce->atoms[1].kind != SDK_A_NUMBER || ce->atoms[1].num < 1.0)) {
                        sdk_say(why, why_len, &d, ce->line, "wave 'count' must be a positive integer.");
                        goto mistake;
                    }
                    if (ee && ee->count == 2) {
                        char ecls[96];
                        sdk_text(&ee->atoms[1], ecls, sizeof ecls);
                        if (!_strnicmp(ecls, "idStatusEffect", 14) && !sh_sdk_frontier_valid_status_effect_class(ecls)) {
                            sdk_say(why, why_len, &d, ee->line, "'%s' is not a valid idStatusEffect* class.", ecls);
                            goto mistake;
                        }
                    }
                }
            }
            fp.nwaves = it->atoms[1].group->count;
            free(fp.waves_json);
            fp.waves_json = group_to_json_str(it->atoms[1].group);
            if (!fp.waves_json) goto oom;
        } else if (!_stricmp(w, "drops")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_GROUP || !it->atoms[1].group ||
                it->atoms[1].group->count == 0) {
                sdk_say(why, why_len, &d, it->line, "'drops' expects a non-empty { ... } block of loot entries.");
                goto mistake;
            }
            fp.ndrops = it->atoms[1].group->count;
            fp.drops_group = it->atoms[1].group;
            free(fp.drops_json);
            fp.drops_json = group_to_json_str(it->atoms[1].group);
            if (!fp.drops_json) goto oom;
        } else if (!_stricmp(w, "sound_enter")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'sound_enter' expects a sound event or audio path.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.sound_enter, sizeof fp.sound_enter);
        } else if (!_stricmp(w, "sound_exit")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'sound_exit' expects a sound event or audio path.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.sound_exit, sizeof fp.sound_exit);
        } else if (!_stricmp(w, "fx_enter")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'fx_enter' expects an effect decl path.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.fx_enter, sizeof fp.fx_enter);
        } else if (!_stricmp(w, "fx_exit")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'fx_exit' expects an effect decl path.");
                goto mistake;
            }
            sdk_text(&it->atoms[1], fp.fx_exit, sizeof fp.fx_exit);
        } else if (!_stricmp(w, "inputs")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_GROUP) {
                sdk_say(why, why_len, &d, it->line, "'inputs' expects a { ... } block.");
                goto mistake;
            }
            fp.inputs_group = it->atoms[1].group;
        } else if (!_stricmp(w, "outputs")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_GROUP) {
                sdk_say(why, why_len, &d, it->line, "'outputs' expects a { ... } block.");
                goto mistake;
            }
            fp.outputs_group = it->atoms[1].group;
        } else {
            const char *near_field = sdk_nearest(it->atoms[0].p, it->atoms[0].n,
                                                 k_all_frontier_fields, ALL_FRONTIER_FIELD_COUNT);
            if (near_field)
                sdk_say(why, why_len, &d, it->line, "'%s' is not a field of '%s'; the nearest is '%s'.",
                        w, def->name, near_field);
            else
                sdk_say(why, why_len, &d, it->line, "'%s' is not a field of '%s'.", w, def->name);
            goto mistake;
        }
    }

    /* Per-archetype required-field & cross-field semantic checks. */
    if (!strcmp(def->name, "status_effect") && !fp.effect_class[0]) {
        sdk_say(why, why_len, &d, d.root->line ? d.root->line : 1,
                "status_effect requires 'effect_class' naming one of DOOM 2016's 18 idStatusEffect* classes.");
        goto mistake;
    }
    if (!strcmp(def->name, "powerup") && !fp.effect_class[0]) {
        copyz(fp.effect_class, sizeof fp.effect_class, "idStatusEffect_Haste");
    }
    if (!strcmp(def->name, "codex_entry") && fp.ncodex_pages == 0) {
        sdk_say(why, why_len, &d, d.root->line ? d.root->line : 1,
                "codex_entry requires a 'pages { ... }' block with 1 to 6 pages.");
        goto mistake;
    }
    if (!strcmp(def->name, "music_pack") && fp.nstems == 0) {
        sdk_say(why, why_len, &d, d.root->line ? d.root->line : 1,
                "music_pack requires a 'stems { ... }' block with at least one stem.");
        goto mistake;
    }
    if (!strcmp(def->name, "wave_director")) {
        if (fp.nwaves == 0) {
            sdk_say(why, why_len, &d, d.root->line ? d.root->line : 1,
                    "wave_director requires a 'waves { ... }' block with at least one wave.");
            goto mistake;
        }
        if (!fp.has_max_alive) {
            fp.max_alive = 12;
            fp.has_max_alive = 1;
        }
    }
    if (!strcmp(def->name, "turret") && !fp.mode[0]) {
        copyz(fp.mode, sizeof fp.mode, "mountable");
    }
    if (!strcmp(def->name, "equipment") && !fp.slot[0]) {
        copyz(fp.slot, sizeof fp.slot, "throwable");
    }
    if (!strcmp(def->name, "squadmate")) {
        if (!fp.team[0]) copyz(fp.team, sizeof fp.team, "TEAM_ONE");
        if (!fp.mode[0]) copyz(fp.mode, sizeof fp.mode, "ai_actor");
        if (!fp.has_follow_radius) { fp.follow_radius = 220.0; fp.has_follow_radius = 1; }
    }
    if (!strcmp(def->name, "gui_terminal")) {
        size_t vn = strlen(fp.video);
        int video_is_swf = (vn > 5 && !_stricmp(fp.video + vn - 5, ".bswf")) ||
                           (vn > 4 && !_stricmp(fp.video + vn - 4, ".swf"));
        if (!fp.mode[0]) {
            if (video_is_swf) copyz(fp.mode, sizeof fp.mode, "swf");
            else if (fp.video[0]) copyz(fp.mode, sizeof fp.mode, "video");
            else copyz(fp.mode, sizeof fp.mode, "cursor");
        }
        out->is_swf_terminal = !_stricmp(fp.mode, "swf") || video_is_swf;
    }

    /* Default display metadata. */
    if (!out->label[0]) {
        const char *leaf = strrchr(out->decl_name, '/');
        copyz(out->label, sizeof out->label, leaf ? leaf + 1 : out->decl_name);
    }
    if (!out->description[0]) {
        snprintf(out->description, sizeof out->description, "%s (%s).", out->label, def->default_category);
    }
    if (!out->category[0]) {
        copyz(out->category, sizeof out->category, def->default_category);
    }

    frontier_hash_tag(def->name, out->decl_name, hex8);
    snprintf(title_key, sizeof title_key, "sh_fr_%s_title", hex8);
    snprintf(desc_key, sizeof desc_key, "sh_fr_%s_desc", hex8);
    if (!add_frontier_string(out, title_key, out->label)) goto oom;
    if (!add_frontier_string(out, desc_key, out->description)) goto oom;
    if (!_strnicmp(out->category, "#str_", 5)) {
        copyz(cat_tag, sizeof cat_tag, out->category);
    } else {
        snprintf(cat_key, sizeof cat_key, "sh_fr_%s_cat", hex8);
        snprintf(cat_tag, sizeof cat_tag, "#str_%s", cat_key);
        if (!add_frontier_string(out, cat_key, out->category)) goto oom;
    }

    /* ---- Domain-folder non-entityDef primary compilation ---- */
    if (!_stricmp(folder, "env") && !strcmp(def->name, "atmosphere_theme")) {
        static const char *const k_env_skip[] = {
            "type", "blend", "name", "label", "description", "category", "icon", "image", "toybox",
            "reverb_bus", "skybox", "weather_fx", "sound", "sound_enter", "sound_exit",
            "fx_enter", "fx_exit", "duration", NULL
        };
        sdk_env_parm env_parms[SDK_ENV_MAX];
        sdk_buf b = { 0 };
        double blend = 1.2;
        int np, pi, temp = 0;
        const sdk_item *bl = sdk_find(d.root, SDK_W(E_BLEND));
        if (bl) {
            double x[1];
            if (bl->count != 2 || sdk_numbers(&bl->atoms[1], x, 1) != 1 || x[0] < 0.0) {
                sdk_say(why, why_len, &d, bl->line, "'blend' expects a non-negative fade duration in seconds.");
                goto mistake;
            }
            blend = x[0];
        }
        np = sdk_env_parms(&d, d.root, "an atmosphere_theme", k_env_skip, env_parms, why, why_len);
        if (np < 0) goto mistake;
        sdk_printf(&b, "{\n\tinherit {\n\t\tdefault\n\t}\n\trenderParms {\n");
        {
            char t[32];
            sdk_fmt(t, sizeof t, blend);
            sdk_printf(&b, "\t\tenvBlendTime\t%s\n", t);
        }
        for (pi = 0; pi < np; pi++) {
            int mr = sdk_value_material(&d, env_parms[pi].line, env_parms[pi].parm, &env_parms[pi].v,
                                        &temp, &b, "\n", why, why_len);
            if (mr < 0) { free(b.p); goto oom; }
            if (!mr) { free(b.p); goto mistake; }
        }
        sdk_printf(&b, "\t}\n}\n");
        if (b.oom || !b.p) { free(b.p); goto oom; }
        {
            char *fx_txt = sdk_env_fx_text(env_parms, np, blend);
            const char *fx_name = fx_txt ? sdk_register("fx", fx_txt) : NULL;
            free(fx_txt);
            if (fx_name) {
                sdk_buf hdr = { 0 };
                sdk_printf(&hdr, "%s %s\n", SH_ENV_MARK, fx_name);
                if (fp.reverb_bus[0]) sdk_printf(&hdr, "// sh_reverb_bus: %s\n", fp.reverb_bus);
                if (fp.skybox[0]) sdk_printf(&hdr, "// sh_skybox: %s\n", fp.skybox);
                if (fp.weather_fx[0]) sdk_printf(&hdr, "// sh_weather_fx: %s\n", fp.weather_fx);
                sdk_printf(&hdr, "%s", b.p);
                free(b.p);
                if (hdr.oom || !hdr.p) { free(hdr.p); goto oom; }
                b = hdr;
                if (needs) {
                    char *em = sh_modprog_effect_emitter(fx_name);
                    if (em) sdk_printf(&nb, "fx %s\nentityDef %s\n", fx_name, em);
                    free(em);
                }
            }
        }
        out->primary_text = b.p;
        out->primary_len = b.n;
        out->toybox = 0;
        goto finish_ok;
    }

    if (!_stricmp(folder, "statuseffect") && !strcmp(def->name, "status_effect")) {
        out->primary_text = build_statuseffect_decl(&fp);
        if (!out->primary_text) goto oom;
        out->primary_len = strlen(out->primary_text);
        out->toybox = 0;
        goto finish_ok;
    }

    if ((!_stricmp(folder, "perks") || !_stricmp(folder, "perk") || !_stricmp(folder, "jumpboots")) &&
        !strcmp(def->name, "perk")) {
        out->primary_text = build_perk_decl(out, &fp, !_stricmp(folder, "jumpboots"));
        if (!out->primary_text) goto oom;
        out->primary_len = strlen(out->primary_text);
        out->toybox = 0;
        goto finish_ok;
    }

    if (!_stricmp(folder, "lootdrop") && !strcmp(def->name, "loot_drop")) {
        out->primary_text = build_lootdrop_decl(&fp);
        if (!out->primary_text) goto oom;
        out->primary_len = strlen(out->primary_text);
        out->toybox = 0;
        goto finish_ok;
    }

    if (!_stricmp(folder, "throwable") && !strcmp(def->name, "equipment")) {
        out->primary_text = build_throwable_decl(&fp);
        if (!out->primary_text) goto oom;
        out->primary_len = strlen(out->primary_text);
        out->toybox = 0;
        goto finish_ok;
    }

    if (!_stricmp(folder, "sound") && !strcmp(def->name, "music_pack")) {
        sdk_buf b = { 0 };
        sdk_printf(&b, "// Snapmap+ music_pack: %s\n// sh_stems: %s\n{\n\tedit = {\n\t}\n}\n",
                   out->decl_name, fp.stems_json ? fp.stems_json : "{}");
        if (b.oom || !b.p) { free(b.p); goto oom; }
        out->primary_text = b.p;
        out->primary_len = b.n;
        out->toybox = 0;
        goto finish_ok;
    }

    /* ---- EntityDef compilation (`entities/*.decl`) + Toybox pins + companion decls ---- */
    if (!strcmp(def->name, "playable_demon")) {
        char d_req[288], d_name[224], aw_req[288], aw_name[224], gg_req[288], gg_name[224], ed_req[288], ed_name[224];
        char model_ref[256] = "", animweb_ref[256] = "", md6_need[256] = "";
        const char *need_t = NULL, *need_n = NULL;
        size_t av_len = strlen(fp.avatar);
        if (fp.demon_model[0]) {
            copyz(model_ref, sizeof model_ref, fp.demon_model);
        } else if (av_len > 4 && (!_stricmp(fp.avatar + av_len - 4, ".md6") || !_strnicmp(fp.avatar, "meshes/", 7))) {
            copyz(model_ref, sizeof model_ref, fp.avatar);
        } else {
            copyz(model_ref, sizeof model_ref, "player/mp/demon/revenant/revenant.md6");
        }
        if (!_strnicmp(model_ref, "meshes/", 7) && salt[0]) {
            snprintf(md6_need, sizeof md6_need, "mods/%s/%s", salt, model_ref + 7);
            need_t = "md6Def";
            need_n = md6_need;
        }
        if (fp.animweb[0]) {
            copyz(animweb_ref, sizeof animweb_ref, fp.animweb);
        } else if (fp.locomotion_group || fp.anims_group) {
            snprintf(aw_name, sizeof aw_name, "%s_animweb", out->decl_name);
            snprintf(aw_req, sizeof aw_req, "generated/decls/animweb/%s.decl", aw_name);
            if (!add_companion_decl(out, aw_req, "animWeb", aw_name,
                                    build_demon_player_animweb(model_ref, fp.locomotion_group, fp.anims_group),
                                    need_t, need_n, 1))
                goto oom;
            sdk_printf(&nb, "provides animWeb %s\n", aw_name);
            copyz(animweb_ref, sizeof animweb_ref, aw_name);
        } else {
            copyz(animweb_ref, sizeof animweb_ref, "player/mp/demon/revenant/revenant");
        }
        snprintf(gg_name, sizeof gg_name, "%s_goregraph", out->decl_name);
        snprintf(gg_req, sizeof gg_req, "generated/decls/goregraph/%s.decl", gg_name);
        if (!add_companion_decl(out, gg_req, "goreGraph", gg_name,
                                build_demon_player_goregraph(),
                                NULL, NULL, 1))
            goto oom;
        sdk_printf(&nb, "provides goreGraph %s\n", gg_name);
        snprintf(ed_name, sizeof ed_name, "%s_entitydamage", out->decl_name);
        snprintf(ed_req, sizeof ed_req, "generated/decls/entitydamage/%s.decl", ed_name);
        if (!add_companion_decl(out, ed_req, "entityDamage", ed_name,
                                build_demon_player_entitydamage(),
                                NULL, NULL, 1))
            goto oom;
        sdk_printf(&nb, "provides entityDamage %s\n", ed_name);
        snprintf(d_name, sizeof d_name, "%s_demon", out->decl_name);
        snprintf(d_req, sizeof d_req, "generated/decls/entitydef/%s.decl", d_name);
        if (!add_companion_decl(out, d_req, "entityDef", d_name,
                                build_demon_player_entitydef(&fp, model_ref, animweb_ref, gg_name, ed_name),
                                need_t, need_n, 1))
            goto oom;
        sdk_printf(&nb, "provides entityDef %s\n", d_name);
        if (!add_frontier_pin(out, 0, hex8, "TransformPlayer", "Transform Player") ||
            !add_frontier_pin(out, 0, hex8, "RevertPlayer", "Revert Player") ||
            !add_frontier_pin(out, 0, hex8, "Enable", "Enable") ||
            !add_frontier_pin(out, 0, hex8, "Disable", "Disable") ||
            !add_frontier_pin(out, 1, hex8, "OnTransformed", "On Transformed") ||
            !add_frontier_pin(out, 1, hex8, "OnReverted", "On Reverted") ||
            !add_frontier_pin(out, 1, hex8, "OnDemonKilled", "On Demon Killed"))
            goto oom;
    } else if (!strcmp(def->name, "vehicle")) {
        if (!add_frontier_pin(out, 0, hex8, "MountPlayer", "Mount Vehicle") ||
            !add_frontier_pin(out, 0, hex8, "DismountPlayer", "Dismount Vehicle") ||
            !add_frontier_pin(out, 0, hex8, "Enable", "Enable") ||
            !add_frontier_pin(out, 0, hex8, "Disable", "Disable") ||
            !add_frontier_pin(out, 1, hex8, "OnMounted", "On Mounted") ||
            !add_frontier_pin(out, 1, hex8, "OnDismounted", "On Dismounted") ||
            !add_frontier_pin(out, 1, hex8, "OnDestroyed", "On Destroyed"))
            goto oom;
    } else if (!strcmp(def->name, "turret")) {
        if (!add_frontier_pin(out, 0, hex8, "Enable", "Enable") ||
            !add_frontier_pin(out, 0, hex8, "Disable", "Disable") ||
            !add_frontier_pin(out, 0, hex8, "MountPlayer", "Mount Turret") ||
            !add_frontier_pin(out, 0, hex8, "DismountPlayer", "Dismount Turret") ||
            !add_frontier_pin(out, 0, hex8, "FireOnce", "Fire Once") ||
            !add_frontier_pin(out, 1, hex8, "OnMounted", "On Mounted") ||
            !add_frontier_pin(out, 1, hex8, "OnDismounted", "On Dismounted") ||
            !add_frontier_pin(out, 1, hex8, "OnOverheated", "On Overheated") ||
            !add_frontier_pin(out, 1, hex8, "OnDestroyed", "On Destroyed"))
            goto oom;
    } else if (!strcmp(def->name, "equipment")) {
        char treq[288], dreq[288], dname_buf[224];
        snprintf(treq, sizeof treq, "generated/decls/throwable/%s.decl", out->decl_name);
        snprintf(dname_buf, sizeof dname_buf, "%s_dmg", out->decl_name);
        snprintf(dreq, sizeof dreq, "generated/decls/damage/%s.decl", dname_buf);
        if (!add_companion_decl(out, treq, "throwable", out->decl_name, build_throwable_decl(&fp), NULL, NULL, 1) ||
            !add_companion_decl(out, dreq, "damage", dname_buf, build_equipment_damage_decl(&fp), NULL, NULL, 1))
            goto oom;
        sdk_printf(&nb, "provides throwable %s\nprovides damage %s\n", out->decl_name, dname_buf);
        if (!add_frontier_pin(out, 0, hex8, "GrantEquipment", "Grant Equipment") ||
            !add_frontier_pin(out, 0, hex8, "TriggerEquipment", "Trigger Equipment") ||
            !add_frontier_pin(out, 1, hex8, "OnPickedUp", "On Picked Up") ||
            !add_frontier_pin(out, 1, hex8, "OnUsed", "On Used"))
            goto oom;
    } else if (!strcmp(def->name, "powerup") || !strcmp(def->name, "status_effect")) {
        char sereq[288], psereq[288], psename[224];
        snprintf(sereq, sizeof sereq, "generated/decls/statuseffect/%s.decl", out->decl_name);
        snprintf(psename, sizeof psename, "%s_propse", out->decl_name);
        snprintf(psereq, sizeof psereq, "generated/decls/propstatuseffect/%s.decl", psename);
        if (!add_companion_decl(out, sereq, "statusEffect", out->decl_name, build_statuseffect_decl(&fp),
                                NULL, NULL, 1) ||
            !add_companion_decl(out, psereq, "propStatusEffect", psename,
                                build_propstatuseffect_decl(out->decl_name, &fp),
                                "statusEffect", out->decl_name, 1))
            goto oom;
        sdk_printf(&nb, "provides statusEffect %s\nprovides propStatusEffect %s\n", out->decl_name, psename);
        if (!strcmp(def->name, "powerup")) {
            if (!add_frontier_pin(out, 0, hex8, "GrantPowerup", "Grant Powerup") ||
                !add_frontier_pin(out, 0, hex8, "SpawnPowerup", "Spawn Powerup") ||
                !add_frontier_pin(out, 1, hex8, "OnPickedUp", "On Picked Up") ||
                !add_frontier_pin(out, 1, hex8, "OnExpired", "On Expired"))
                goto oom;
        } else {
            if (!add_frontier_pin(out, 0, hex8, "ApplyEffect", "Apply Effect") ||
                !add_frontier_pin(out, 0, hex8, "RemoveEffect", "Remove Effect") ||
                !add_frontier_pin(out, 1, hex8, "OnApplied", "On Applied") ||
                !add_frontier_pin(out, 1, hex8, "OnExpired", "On Expired"))
                goto oom;
        }
    } else if (!strcmp(def->name, "perk")) {
        char preq[288];
        snprintf(preq, sizeof preq, "generated/decls/perks/%s.decl", out->decl_name);
        if (!add_companion_decl(out, preq, "perks", out->decl_name, build_perk_decl(out, &fp, 0), NULL, NULL, 1))
            goto oom;
        sdk_printf(&nb, "provides perks %s\n", out->decl_name);
        if (!add_frontier_pin(out, 0, hex8, "GrantPerk", "Grant Perk") ||
            !add_frontier_pin(out, 0, hex8, "RevokePerk", "Revoke Perk") ||
            !add_frontier_pin(out, 1, hex8, "OnPerkGranted", "On Perk Granted") ||
            !add_frontier_pin(out, 1, hex8, "OnPerkRevoked", "On Perk Revoked"))
            goto oom;
    } else if (!strcmp(def->name, "loot_drop")) {
        char lreq[288];
        snprintf(lreq, sizeof lreq, "generated/decls/lootdrop/%s.decl", out->decl_name);
        if (!add_companion_decl(out, lreq, "lootDrop", out->decl_name, build_lootdrop_decl(&fp), NULL, NULL, 1))
            goto oom;
        sdk_printf(&nb, "provides lootDrop %s\n", out->decl_name);
        if (!add_frontier_pin(out, 0, hex8, "SpawnLoot", "Spawn Loot") ||
            !add_frontier_pin(out, 0, hex8, "EnableRule", "Enable Rule") ||
            !add_frontier_pin(out, 0, hex8, "DisableRule", "Disable Rule") ||
            !add_frontier_pin(out, 1, hex8, "OnLootSpawned", "On Loot Spawned"))
            goto oom;
    } else if (!strcmp(def->name, "gui_terminal")) {
        if (!add_frontier_pin(out, 0, hex8, "Enable", "Enable") ||
            !add_frontier_pin(out, 0, hex8, "Disable", "Disable") ||
            !add_frontier_pin(out, 0, hex8, "Lock", "Lock") ||
            !add_frontier_pin(out, 0, hex8, "Unlock", "Unlock") ||
            !add_frontier_pin(out, 0, hex8, "OpenTerminal", "Open Terminal") ||
            !add_frontier_pin(out, 1, hex8, "OnUsed", "On Used") ||
            !add_frontier_pin(out, 1, hex8, "OnPurchase", "On Purchase") ||
            !add_frontier_pin(out, 1, hex8, "OnUnlock", "On Unlock") ||
            !add_frontier_pin(out, 1, hex8, "OnCodeAccepted", "On Code Accepted") ||
            !add_frontier_pin(out, 1, hex8, "OnClosed", "On Closed"))
            goto oom;
    } else if (!strcmp(def->name, "music_pack")) {
        if (!add_frontier_pin(out, 0, hex8, "StartDirector", "Start Music Director") ||
            !add_frontier_pin(out, 0, hex8, "PlayAmbient", "Play Ambient") ||
            !add_frontier_pin(out, 0, hex8, "PlayLightCombat", "Play Light Combat") ||
            !add_frontier_pin(out, 0, hex8, "PlayHeavyCombat", "Play Heavy Combat") ||
            !add_frontier_pin(out, 0, hex8, "PlayBoss", "Play Boss") ||
            !add_frontier_pin(out, 0, hex8, "PlayOutro", "Play Outro Sting") ||
            !add_frontier_pin(out, 0, hex8, "Stop", "Stop Music") ||
            !add_frontier_pin(out, 1, hex8, "OnStateChanged", "On State Changed"))
            goto oom;
    } else if (!strcmp(def->name, "audiolog")) {
        if (fp.subtitle[0] && _strnicmp(fp.subtitle, "#str_", 5) != 0) {
            char sub_key[96];
            snprintf(sub_key, sizeof sub_key, "sh_fr_%s_subtitle", hex8);
            if (!add_frontier_string(out, sub_key, fp.subtitle)) goto oom;
        }
        if (!add_frontier_pin(out, 0, hex8, "Play", "Play Audio Log") ||
            !add_frontier_pin(out, 0, hex8, "ResetCollected", "Reset Collected") ||
            !add_frontier_pin(out, 1, hex8, "OnCollected", "On Collected") ||
            !add_frontier_pin(out, 1, hex8, "OnFinished", "On Finished"))
            goto oom;
    } else if (!strcmp(def->name, "codex_entry")) {
        if (!add_frontier_pin(out, 0, hex8, "ShowCodex", "Show Codex") ||
            !add_frontier_pin(out, 1, hex8, "OnShown", "On Shown"))
            goto oom;
    } else if (!strcmp(def->name, "atmosphere_theme")) {
        if (!add_frontier_pin(out, 0, hex8, "ApplyTheme", "Apply Atmosphere Theme") ||
            !add_frontier_pin(out, 0, hex8, "ClearTheme", "Clear Atmosphere Theme") ||
            !add_frontier_pin(out, 1, hex8, "OnApplied", "On Applied") ||
            !add_frontier_pin(out, 1, hex8, "OnCleared", "On Cleared"))
            goto oom;
    } else if (!strcmp(def->name, "squadmate")) {
        if (!add_frontier_pin(out, 0, hex8, "SpawnSquadmate", "Spawn Squadmate") ||
            !add_frontier_pin(out, 0, hex8, "OrderFollow", "Order Follow") ||
            !add_frontier_pin(out, 0, hex8, "OrderHold", "Order Hold Position") ||
            !add_frontier_pin(out, 0, hex8, "OrderFocus", "Order Focus Target") ||
            !add_frontier_pin(out, 0, hex8, "Dismiss", "Dismiss Squadmate") ||
            !add_frontier_pin(out, 1, hex8, "OnSpawned", "On Spawned") ||
            !add_frontier_pin(out, 1, hex8, "OnDowned", "On Downed") ||
            !add_frontier_pin(out, 1, hex8, "OnRevived", "On Revived") ||
            !add_frontier_pin(out, 1, hex8, "OnKilled", "On Killed"))
            goto oom;
    } else if (!strcmp(def->name, "wave_director")) {
        if (!add_frontier_pin(out, 0, hex8, "Start", "Start Waves") ||
            !add_frontier_pin(out, 0, hex8, "Pause", "Pause Director") ||
            !add_frontier_pin(out, 0, hex8, "Resume", "Resume Director") ||
            !add_frontier_pin(out, 0, hex8, "NextWave", "Force Next Wave") ||
            !add_frontier_pin(out, 0, hex8, "Reset", "Reset Director") ||
            !add_frontier_pin(out, 0, hex8, "AddBudget", "Add Threat Budget") ||
            !add_frontier_pin(out, 1, hex8, "OnWaveStart", "On Wave Start") ||
            !add_frontier_pin(out, 1, hex8, "OnWaveCleared", "On Wave Cleared") ||
            !add_frontier_pin(out, 1, hex8, "OnIntermissionStart", "On Intermission Start") ||
            !add_frontier_pin(out, 1, hex8, "OnBossSpawned", "On Boss Spawned") ||
            !add_frontier_pin(out, 1, hex8, "OnAllWavesComplete", "On All Waves Complete") ||
            !add_frontier_pin(out, 1, hex8, "OnDirectorFailed", "On Director Failed"))
            goto oom;
    }

    if (fp.inputs_group) {
        r = parse_custom_pins(out, 0, hex8, fp.inputs_group, &d, why, why_len);
        if (r < 0) goto oom;
        if (r == 0) goto mistake;
    }
    if (fp.outputs_group) {
        r = parse_custom_pins(out, 1, hex8, fp.outputs_group, &d, why, why_len);
        if (r < 0) goto oom;
        if (r == 0) goto mistake;
    }

    if (out->toybox) {
        for (i = 0; i < out->ninputs; i++)
            sdk_printf(&nb, "provides entityDef %s\nprovides snapEditorEntityDef %s\n",
                       out->inputs[i].def_name, out->inputs[i].sedef_name);
        for (i = 0; i < out->noutputs; i++)
            sdk_printf(&nb, "provides entityDef %s\nprovides snapEditorEntityDef %s\n",
                       out->outputs[i].def_name, out->outputs[i].sedef_name);
        sdk_printf(&nb, "provides snapEditorEntityDef %s\n", out->decl_name);
    }

    /* Emit primary entityDef decl text. */
    {
        sdk_buf b = { 0 };
        const char *inherit_decl = fp.base[0] ? fp.base : def->base_decl;
        const char *cls_name = def->class_name;

        if (!strcmp(def->name, "turret") &&
            (!_stricmp(fp.mode, "autonomous") || !_stricmp(fp.mode, "hybrid"))) {
            cls_name = "idAI2";
            if (!fp.base[0]) inherit_decl = "ai/demon/imp_coop";
        } else if (!strcmp(def->name, "gui_terminal") && out->is_swf_terminal) {
            cls_name = "idSnapGuiEntity";
            if (!fp.base[0]) inherit_decl = NULL;
        } else if (!strcmp(def->name, "squadmate")) {
            if (!fp.base[0] && fp.avatar[0] && is_stock_doom_actor(fp.avatar))
                inherit_decl = fp.avatar;
        }

        sdk_printf(&b, "// Snapmap+ Frontier %s: %s\n{\n", def->name, out->decl_name);
        if (inherit_decl && inherit_decl[0]) {
            sdk_printf(&b, "\tinherit = "); emit_decl_escaped(&b, inherit_decl); sdk_printf(&b, ";\n");
        }
        if (cls_name && cls_name[0]) {
            sdk_printf(&b, "\tclass = \"%s\";\n", cls_name);
        }
        sdk_printf(&b, "\tedit = {\n");
        sdk_printf(&b, "\t\tsh_node_type = "); emit_decl_escaped(&b, out->decl_name); sdk_printf(&b, ";\n");

        if (out->is_swf_terminal) {
            sdk_printf(&b, "\t\tactivateOnSpawn = true;\n\t\tshowDistance = 4096;\n");
            if (fp.video[0]) {
                sdk_printf(&b, "\t\tguiFile = "); emit_decl_escaped(&b, fp.video); sdk_printf(&b, ";\n");
            }
        } else if (!strcmp(def->name, "codex_entry")) {
            static const char *const k_page_fields[6] = {
                "message", "secondaryMessage", "message3", "message4", "message5", "message6"
            };
            char sub_tag[128];
            if (fp.subtitle[0]) {
                if (!_strnicmp(fp.subtitle, "#str_", 5)) {
                    copyz(sub_tag, sizeof sub_tag, fp.subtitle);
                } else {
                    char skey[96];
                    snprintf(skey, sizeof skey, "sh_fr_%s_codex_sub", hex8);
                    snprintf(sub_tag, sizeof sub_tag, "#str_%s", skey);
                    if (!add_frontier_string(out, skey, fp.subtitle)) { free(b.p); goto oom; }
                }
            } else {
                snprintf(sub_tag, sizeof sub_tag, "#str_%s", cat_key[0] ? cat_key : desc_key);
            }
            sdk_printf(&b, "\t\theader = {\n\t\t\tconstantValue = "); emit_decl_escaped(&b, sub_tag); sdk_printf(&b, ";\n\t\t}\n");
            sdk_printf(&b, "\t\ttitle = {\n\t\t\tconstantValue = \"#str_%s\";\n\t\t}\n", title_key);
            sdk_printf(&b, "\t\tsubtitle = {\n\t\t\tconstantValue = "); emit_decl_escaped(&b, sub_tag); sdk_printf(&b, ";\n\t\t}\n");
            if (out->icon[0]) {
                sdk_printf(&b, "\t\timage = "); emit_decl_escaped(&b, out->icon); sdk_printf(&b, ";\n");
            }
            for (i = 0; i < fp.ncodex_pages && i < 6; i++) {
                char ptag[128];
                if (!_strnicmp(fp.codex_pages[i], "#str_", 5)) {
                    copyz(ptag, sizeof ptag, fp.codex_pages[i]);
                } else {
                    char pkey[96];
                    snprintf(pkey, sizeof pkey, "sh_fr_%s_page_%u", hex8, (unsigned)(i + 1));
                    snprintf(ptag, sizeof ptag, "#str_%s", pkey);
                    if (!add_frontier_string(out, pkey, fp.codex_pages[i])) { free(b.p); goto oom; }
                }
                sdk_printf(&b, "\t\t%s = {\n\t\t\tconstantValue = ", k_page_fields[i]);
                emit_decl_escaped(&b, ptag);
                sdk_printf(&b, ";\n\t\t}\n");
            }
        } else {
            if (cls_name && !strcmp(cls_name, "idAI2")) {
                sdk_printf(&b,
                    "\t\taiEditable = {\n"
                    "\t\t\ttempMemoryData = {\n"
                    "\t\t\t\tnum = 1;\n"
                    "\t\t\t\titem[0] = {\n"
                    "\t\t\t\t\tkey = \"smp_scripted_combat\";\n"
                    "\t\t\t\t\tvalue = 1;\n"
                    "\t\t\t\t}\n"
                    "\t\t\t}\n"
                    "\t\t}\n"
                    "\t\tlootDropComponent = {\n"
                    "\t\t\tmaxDroppedItems = 0;\n"
                    "\t\t\tdroppableItems = {\n"
                    "\t\t\t\tnum = 0;\n"
                    "\t\t\t}\n"
                    "\t\t}\n");
            }
            if (fp.model[0] || fp.material[0] || fp.has_scale) {
                sdk_printf(&b, "\t\trenderModelInfo = {\n");
                if (fp.model[0]) {
                    sdk_printf(&b, "\t\t\tmodel = "); emit_decl_escaped(&b, fp.model); sdk_printf(&b, ";\n");
                }
                if (fp.material[0]) {
                    char mref[256];
                    resolve_own_decl_ref(salt, "materials/", fp.material, mref, sizeof mref);
                    sdk_printf(&b, "\t\t\tcustomMaterial = "); emit_decl_escaped(&b, mref); sdk_printf(&b, ";\n");
                }
                if (fp.has_scale) {
                    char sx[32], sy[32], sz[32];
                    sdk_fmt(sx, sizeof sx, fp.scale[0]);
                    sdk_fmt(sy, sizeof sy, fp.scale[1]);
                    sdk_fmt(sz, sizeof sz, fp.scale[2]);
                    sdk_printf(&b, "\t\t\tscale = {\n\t\t\t\tx = %s;\n\t\t\t\ty = %s;\n\t\t\t\tz = %s;\n\t\t\t}\n",
                               sx, sy, sz);
                }
                sdk_printf(&b, "\t\t}\n");
            }
            if (fp.has_collision) {
                sdk_printf(&b, "\t\tisSolid = %s;\n", fp.collision ? "true" : "false");
            }
            if (fp.has_health && cls_name && !strcmp(cls_name, "idProp_Coop") &&
                (!strcmp(def->name, "vehicle") || !strcmp(def->name, "turret"))) {
                char hnum[32];
                sdk_fmt(hnum, sizeof hnum, fp.health);
                sdk_printf(&b, "\t\thealth = %s;\n", hnum);
            }
            if (!strcmp(def->name, "powerup")) {
                char psename[224];
                snprintf(psename, sizeof psename, "%s_propse", out->decl_name);
                sdk_printf(&b, "\t\tuseableComponentDecl = "); emit_decl_escaped(&b, psename); sdk_printf(&b, ";\n");
            }
        }

        emit_sh_props(&b, out, &fp);

        for (i = 0; i < nraw_edits; i++) {
            if (raw_edits[i].len > 0) {
                sdk_printf(&b, "%.*s\n", (int)raw_edits[i].len, raw_edits[i].body);
            }
        }
        sdk_printf(&b, "\t}\n}\n");
        if (b.oom || !b.p) { free(b.p); goto oom; }
        out->primary_text = b.p;
        out->primary_len = b.n;
    }

    if (out->toybox) {
        out->row_sedef_text = build_frontier_sedef(def, out, title_key, desc_key, cat_tag);
        if (!out->row_sedef_text) goto oom;
    }

    register_frontier_pins_runtime(out);

finish_ok:
    if (nb.oom) goto oom;
    if (needs && nb.n) *needs = nb.p;
    else free(nb.p);
    frontier_parsed_free(&fp);
    sdk_doc_free(&d);
    free(cleaned);
    free(raw_edits);
    return SH_LOOK_CHANGED;

mistake:
    free(nb.p);
    frontier_parsed_free(&fp);
    sh_sdk_frontier_free(out);
    sdk_doc_free(&d);
    free(cleaned);
    free(raw_edits);
    return SH_LOOK_MISTAKE;

oom:
    free(nb.p);
    frontier_parsed_free(&fp);
    sh_sdk_frontier_free(out);
    sdk_doc_free(&d);
    free(cleaned);
    free(raw_edits);
    return SH_LOOK_OOM;
}

int sh_sdk_frontier_compile(const char *path, const char *text, size_t len,
                            char **out, size_t *out_len, char *why, size_t why_len,
                            char **notes, char **needs)
{
    sh_frontier_result res;
    int r;
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    r = sh_sdk_frontier_build(path, text, len, &res, why, why_len, notes, needs);
    if (r != SH_LOOK_CHANGED) {
        sh_sdk_frontier_free(&res);
        return r;
    }
    if (out) {
        *out = res.primary_text;
        res.primary_text = NULL;
    }
    if (out_len) *out_len = res.primary_len;
    sh_sdk_frontier_free(&res);
    return SH_LOOK_CHANGED;
}

int sh_sdk_frontier_entity_rows(const char *salt, const char *mod_name, const char *default_category_tag,
                                const char *request, const char *text, size_t len,
                                int (*add_decl)(void *ctx, const struct sh_modserve_gen_decl *decl),
                                int (*add_string)(void *ctx, const char *key, const char *text), void *ctx)
{
    char kind[64];
    sh_frontier_result res;
    char why[256] = "";
    int r;
    (void)salt;
    (void)mod_name;
    (void)default_category_tag;
    if (!request || !text || !len || !add_decl) return 0;
    if (!sdk_first_type(text, len, kind, sizeof kind) || !sh_sdk_frontier_is_kind(kind)) return 0;

    r = sh_sdk_frontier_build(request, text, len, &res, why, sizeof why, NULL, NULL);
    if (r == SH_LOOK_CHANGED) {
        size_t i, total_needs = 1 + res.ninputs + res.noutputs + res.ncompanions;
        const char **nt = (const char **)calloc(total_needs, sizeof *nt);
        const char **nn = (const char **)calloc(total_needs, sizeof *nn);
        size_t ni = 0;

        register_frontier_pins_runtime(&res);

        /* 1. Companion decls (puppet, statusEffect, propStatusEffect, throwable, damage, perks, lootDrop). */
        for (i = 0; i < res.ncompanions; i++) {
            const sh_frontier_gen_decl *cd = &res.companions[i];
            sh_modserve_gen_decl d;
            const char *cnt = cd->need_type[0] ? cd->need_type : NULL;
            const char *cnn = cd->need_name[0] ? cd->need_name : NULL;
            if (!cd->serve_emit || !cd->text) continue;
            memset(&d, 0, sizeof d);
            d.request = cd->request;
            d.text = cd->text;
            if (cnt && cnn) {
                d.need_types = &cnt;
                d.need_names = &cnn;
                d.need_count = 1;
            }
            (void)add_decl(ctx, &d);
            if (nt && nn && ni < total_needs && cd->decl_type[0] && cd->decl_name[0]) {
                nt[ni] = cd->decl_type;
                nn[ni] = cd->decl_name;
                ni++;
            }
        }

        /* 2. Input & output pin entityDefs + sedefs + Toybox row sedef when toybox is enabled. */
        if (res.toybox && res.row_sedef_text) {
            char req_buf[288];
            sh_modserve_gen_decl d;

            for (i = 0; i < res.ninputs; i++) {
                const char *pin_nt = "entityDef";
                const char *pin_nn = res.inputs[i].def_name;
                snprintf(req_buf, sizeof req_buf, "generated/decls/entitydef/%s.decl", res.inputs[i].def_name);
                memset(&d, 0, sizeof d);
                d.request = req_buf;
                d.text = res.inputs[i].def_text;
                (void)add_decl(ctx, &d);

                snprintf(req_buf, sizeof req_buf, "generated/decls/snapeditorentitydef/%s.decl", res.inputs[i].sedef_name);
                memset(&d, 0, sizeof d);
                d.request = req_buf;
                d.text = res.inputs[i].sedef_text;
                d.need_types = &pin_nt;
                d.need_names = &pin_nn;
                d.need_count = 1;
                (void)add_decl(ctx, &d);
                if (nt && nn && ni < total_needs) {
                    nt[ni] = "snapEditorEntityDef";
                    nn[ni] = res.inputs[i].sedef_name;
                    ni++;
                }
            }

            for (i = 0; i < res.noutputs; i++) {
                const char *pin_nt = "entityDef";
                const char *pin_nn = res.outputs[i].def_name;
                snprintf(req_buf, sizeof req_buf, "generated/decls/entitydef/%s.decl", res.outputs[i].def_name);
                memset(&d, 0, sizeof d);
                d.request = req_buf;
                d.text = res.outputs[i].def_text;
                (void)add_decl(ctx, &d);

                snprintf(req_buf, sizeof req_buf, "generated/decls/snapeditorentitydef/%s.decl", res.outputs[i].sedef_name);
                memset(&d, 0, sizeof d);
                d.request = req_buf;
                d.text = res.outputs[i].sedef_text;
                d.need_types = &pin_nt;
                d.need_names = &pin_nn;
                d.need_count = 1;
                (void)add_decl(ctx, &d);
                if (nt && nn && ni < total_needs) {
                    nt[ni] = "snapEditorEntityDef";
                    nn[ni] = res.outputs[i].sedef_name;
                    ni++;
                }
            }

            if (nt && nn && ni < total_needs) {
                nt[ni] = "entityDef";
                nn[ni] = res.decl_name;
                ni++;
            }

            snprintf(req_buf, sizeof req_buf, "generated/decls/snapeditorentitydef/%s.decl", res.decl_name);
            memset(&d, 0, sizeof d);
            d.request = req_buf;
            d.text = res.row_sedef_text;
            d.need_types = nt;
            d.need_names = nn;
            d.need_count = (int)ni;
            (void)add_decl(ctx, &d);
        }

        if (add_string) {
            for (i = 0; i < res.nstrings; i++)
                (void)add_string(ctx, res.strings[i].key, res.strings[i].text);
        }

        free(nt);
        free(nn);
    }

    sh_sdk_frontier_free(&res);
    return 1;
}
