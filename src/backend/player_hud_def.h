/* HUD catalog identities are stable across author, unit and network views. */
#ifndef SH_PLAYER_HUD_DEF_H
#define SH_PLAYER_HUD_DEF_H
#include <string.h>
#include <stdio.h>
#include "mp_json.h"

#define SH_HUD_TILE "custom/player_hud"
#define SH_HUD_THEME_FIELD "sh_player_hud"
#define SH_HUD_CROSS_FIELD "sh_player_crosshair"
#define SH_HUD_FONT_FIELD "sh_player_font"
#define SH_HUD_SPAWN "sh_apply_on_spawn"
#define SH_HUD_KEY_CAP 256
#define SH_HUD_SLOTS 4
enum { HUD_THEME, HUD_CROSS, HUD_FONT, HUD_KINDS };
typedef struct sh_hud_keys { char value[HUD_KINDS][SH_HUD_KEY_CAP]; } sh_hud_keys;
static const char *const hud_catalogs[] = { "player_huds", "crosshairs", "fonts" };
static const char *const hud_fields[] = { SH_HUD_THEME_FIELD, SH_HUD_CROSS_FIELD, SH_HUD_FONT_FIELD };
#define HUD_STOCK(X) \
    X(HUD_THEME,default,"Default (DOOM 2016)") \
    X(HUD_THEME,minimal,"Minimal") \
    X(HUD_THEME,hidden,"No HUD") \
    X(HUD_CROSS,default,"Theme / Weapon Default") \
    X(HUD_CROSS,hidden,"Hidden") \
    X(HUD_CROSS,dot,"Dot") \
    X(HUD_CROSS,cross,"Cross") \
    X(HUD_CROSS,circle,"Circle") \
    X(HUD_CROSS,chevron,"Chevron") \
    X(HUD_FONT,default,"Theme Default") \
    X(HUD_FONT,tt_supermolot,"TT Supermolot") \
    X(HUD_FONT,tt_supermolot_bold,"TT Supermolot Bold") \
    X(HUD_FONT,tt_supermolot_light,"TT Supermolot Light") \
    X(HUD_FONT,tt_supermolot_thin,"TT Supermolot Thin") \
    X(HUD_FONT,tt_supermolot_thin_mono,"TT Supermolot Thin Mono") \
    X(HUD_FONT,eurostileconreg,"Eurostile Condensed") \
    X(HUD_FONT,square721_cn_tl,"Square 721 Condensed") \
    X(HUD_FONT,square721_ex_tl,"Square 721 Extended") \
    X(HUD_FONT,pragmatica_book,"Pragmatica Book") \
    X(HUD_FONT,venacti_rg,"Venacti")
#define HUD_OPTION(k,id,name) { k, #id, name, "#str_sh_" #k "_" #id },
static const struct { int kind; const char *key, *label, *tag; } hud_stock[] = { HUD_STOCK(HUD_OPTION) };
#undef HUD_OPTION

static inline const char *hud_string(const mpj *row, const char *key)
{
    const mpj *v = mpj_get(row, key);
    return v && v->type == MPJ_STR && v->len && strlen(v->text) == v->len ? v->text : NULL;
}

static inline int hud_has_catalog(const char *s)
{
    return s && (strstr(s, "\"player_huds\"") || strstr(s, "\"crosshairs\"") || strstr(s, "\"fonts\""));
}

static inline mpj *hud_extra(const char *s)
{
    return hud_has_catalog(s) ? mpj_parse_decoded(s, strlen(s), 128) : NULL;
}

static inline int hud_placeable(const char *s)
{
    mpj *root = hud_extra(s);
    int any = 0;
    for (int k = 0; root && k < HUD_KINDS; k++) {
        const mpj *list = mpj_get(root, hud_catalogs[k]);
        if (list && list->type == MPJ_ARR && list->n) any = 1;
    }
    mpj_free(root);
    return any;
}

static inline const mpj *hud_row(const mpj *extra, int kind, const char *id)
{
    const mpj *list = mpj_get(extra, hud_catalogs[kind]);
    for (int i = 0; id && list && list->type == MPJ_ARR && i < list->n; i++)
        if (mpj_str_is(mpj_get(list->items[i], "id"), id)) return list->items[i];
    return NULL;
}

/* Bare paths are allowed only while resolving a root inside its own unit. */
static inline const char *hud_id(const char *salt, const char *key, int kind, int bare)
{
    if (!key || !salt) return NULL;
    size_t n = strlen(salt), m = strlen(hud_catalogs[kind]);
    if (!strncmp(key, "mods/", 5)) {
        if (strncmp(key + 5, salt, n) || key[n + 5] != '/') return NULL;
        key += n + 6;
    } else if (!bare) return NULL;
    else if (!strncmp(key, "asset/", 6)) key += 6;
    return !strncmp(key, hud_catalogs[kind], m) && key[m] == '/' && key[m+1] ? key+m+1 : NULL;
}

static inline const char *hud_material(const mpj *row, int kind, const char *salt, char *buf, size_t cap)
{
    if (kind != HUD_FONT) return hud_string(row, "material");
    const char *id = hud_string(row, "id");
    if (!id || snprintf(buf, cap, "mods/%s/__sh_fonts/%s", salt, id) >= (int)cap) return NULL;
    return buf;
}
#endif
