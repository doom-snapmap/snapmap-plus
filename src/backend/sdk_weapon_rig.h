/* The SDK and the folder builder read the same weapon rig. The parser owns
 * all atoms. This view is valid for the lifetime of the sdk_doc. */
#pragma once
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "sdkparse.h"
#include "sha256.h"

typedef struct wr_rig {
    const sdk_group *group;
    const sdk_atom *model, *hands, *body, *attach, *muzzle;
    char key[32], view[96], hands_def[96], body_def[96], web[96];
} wr_rig;

typedef struct wr_cue { const char *name, *event, *operand; int visual; } wr_cue;
static const wr_cue wr_cues[] = {
    { "fire",   "ae_fireWeaponRight",   NULL, 0 },
    { "reload", "ae_reloadWeaponRight", NULL, 0 },
    { "sound",  "ae_sound", "sound", 0 },
    { "hide",   "ae_hideMesh", "string", 1 },
    { "show",   "ae_showMesh", "string", 1 },
    { "fx",     "ae_startFX", "fxCondition_t", 1 },
    { "event",  "ae_notify", "string", 0 },
    { NULL }
};

static const wr_cue *wr_cue_type(const sdk_atom *key)
{
    for (const wr_cue *c = wr_cues; c->name; ++c)
        if (sdk_is(key, c->name)) return c;
    return NULL;
}

static int wr_name(const sdk_atom *a)
{
    if (!a || (a->kind != SDK_A_STRING && a->kind != SDK_A_WORD) || !a->n) return 0;
    for (size_t i = 0; i < a->n; ++i)
        if ((unsigned char)a->p[i] < 32 || a->p[i] == '"' || a->p[i] == '\\') return 0;
    return 1;
}

static int wr_ext(const sdk_atom *a, const char *ext)
{
    size_t n = strlen(ext);
    return wr_name(a) && a->n > n && !_strnicmp(a->p + a->n - n, ext, n);
}

static int wr_state(const sdk_atom *a)
{
    if (!wr_name(a)) return 0;
    for (size_t i = 0; i < a->n; ++i)
        if (!isalnum((unsigned char)a->p[i]) && a->p[i] != '_') return 0;
    return 1;
}

static int wr_validate_clip(const sdk_doc *d, const sdk_item *clip, char *why, size_t cap)
{
    if (clip->count != 3 || !wr_state(clip->atoms+1) || clip->atoms[2].kind != SDK_A_GROUP) {
        sdk_say(why, cap, d, clip->line, "Write clip followed by a state name and its animation block.");
        return 0;
    }
    const sdk_group *g = clip->atoms[2].group;
    for (size_t i = 0; i < g->count; ++i) {
        const sdk_item *it = &g->items[i];
        const sdk_atom *k = it->atoms, *a = it->count > 1 ? k + 1 : NULL;
        if (sdk_is(k, "at")) {
            if (!a || a->kind != SDK_A_NUMBER || !(a->num >= 1 && a->num <= 65535) || a->num != floor(a->num)) {
                sdk_say(why, cap, d, it->line, "Give 'at' a whole frame number starting at 1.");
                return 0;
            }
            const wr_cue *c = it->count >= 3 ? wr_cue_type(k+2) : NULL;
            if (!c || it->count != (c->operand ? 4u : 3u) || (c->operand && !wr_name(k+3))) {
                sdk_say(why, cap, d, it->line, "Use fire or reload alone, or sound, hide, show, fx or event with one name.");
                return 0;
            }
            if (sdk_is(k+2, "fx") && (!wr_state(k+3) || k[3].n < 4 || strncmp(k[3].p, "FX_", 3))) {
                sdk_say(why, cap, d, it->line, "Name the weapon's FX_ condition for this fx cue.");
                return 0;
            }
            continue;
        }
        if (it->count != 2) goto bad;
        if (sdk_is(k, "animation") || sdk_is(k, "view_animation")) {
            if (!wr_ext(a, ".md6anim") || a->game ||
                !((a->n > 11 && !_strnicmp(a->p, "animations/", 11)) ||
                  (a->n > 9 && !_strnicmp(a->p, "md6/mods/", 9)))) {
                sdk_say(why, cap, d, it->line, "Name a clip of this mod, such as \"animations/rifle/fire.md6anim\".");
                return 0;
            }
        } else if (sdk_is(k, "fps")) {
            if (a->kind != SDK_A_NUMBER || !(a->num > 0 && isfinite(a->num))) {
                sdk_say(why, cap, d, it->line, "Give fps a positive number of frames per second.");
                return 0;
            }
        } else if (sdk_is(k, "loop")) {
            if (!sdk_is(a, "yes") && !sdk_is(a, "no")) {
                sdk_say(why, cap, d, it->line, "Use loop yes or loop no for this animation.");
                return 0;
            }
        } else goto bad;
        for (size_t j = 0; j < i; ++j) {
            const sdk_atom *other = g->items[j].atoms;
            if (k->n == other->n && !_strnicmp(k->p, other->p, k->n)) goto bad;
        }
        continue;
bad:
        sdk_say(why, cap, d, it->line, "Use animation, view_animation, fps and loop once per clip and add cues with 'at'.");
        return 0;
    }
    if (!sdk_find(g, "animation")) {
        sdk_say(why, cap, d, clip->line, "Give this clip an animation.");
        return 0;
    }
    return 1;
}

static int wr_parse(wr_rig *r, const sdk_doc *d, const sdk_group *g, char *why, size_t cap)
{
    size_t clips = 0;
    r->group = g;
    for (size_t i = 0; i < g->count; ++i) {
        const sdk_item *it = g->items + i;
        const sdk_atom *k = it->atoms;
        if (sdk_is(k, "clip")) {
            if (!wr_validate_clip(d, it, why, cap)) return 0;
            for (size_t j = 0; j < i; ++j) {
                const sdk_atom *p = g->items[j].atoms;
                if (sdk_is(p, "clip") && p[1].n == k[1].n && !_strnicmp(p[1].p, k[1].p, k[1].n)) {
                    sdk_say(why, cap, d, it->line, "Define each clip state once.");
                    return 0;
                }
            }
            ++clips;
            continue;
        }
        const sdk_atom **field = sdk_is(k, "model") ? &r->model : sdk_is(k, "hands") ? &r->hands :
            sdk_is(k, "body") ? &r->body : sdk_is(k, "attach") ? &r->attach : sdk_is(k, "muzzle") ? &r->muzzle : NULL;
        if (!field || *field || it->count != 2 || !wr_name(k+1)) {
            sdk_say(why, cap, d, it->line, "Use model, hands, body, attach and muzzle once each, followed by named clips.");
            return 0;
        }
        if ((field == &r->model || field == &r->hands || field == &r->body) && !wr_ext(k+1, ".md6")) {
            sdk_say(why, cap, d, it->line, "Give this model its .md6 name.");
            return 0;
        }
        *field = k + 1;
    }
    if (!r->model || !clips) {
        sdk_say(why, cap, d, g->line, "Give the viewmodel a model and at least one named clip.");
        return 0;
    }
    return 1;
}

/* Additive subweb names share a single game namespace. Include the mod's
 * salt and the whole normalized ID, including its subdirectories. */
static void wr_names(wr_rig *r, const char *weapon)
{
    sh_sha256 h;
    char hex[33];
    const char *slash = !_strnicmp(weapon, "mods/", 5) ? strchr(weapon + 5, '/') : NULL;
    int n = slash ? (int)(slash - weapon + 1) : 0;
    sh_sha256_init(&h);
    for (const char *s = weapon; *s; ++s) {
        char c = *s == '\\' ? '/' : (char)tolower((unsigned char)*s);
        sh_sha256_update(&h, &c, 1);
    }
    sh_sha256_hex(&h, hex, 16);
    snprintf(r->key, sizeof r->key, "wpn_%.16s", hex);
    snprintf(r->view, sizeof r->view, "%.*s_rig/%s/view.md6", n, weapon, r->key);
    snprintf(r->hands_def, sizeof r->hands_def, "%.*s_rig/%s/hands.md6", n, weapon, r->key);
    snprintf(r->body_def, sizeof r->body_def, "%.*s_rig/%s/body.md6", n, weapon, r->key);
    snprintf(r->web, sizeof r->web, "%.*shands_subweb/_rig/%s.decl", n, weapon, r->key);
}
