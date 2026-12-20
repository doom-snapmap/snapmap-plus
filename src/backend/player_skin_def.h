/* Skin identity is independent of the model names and their installation order. */
#ifndef SH_PLAYER_SKIN_DEF_H
#define SH_PLAYER_SKIN_DEF_H

#include <string.h>
#include "mp_json.h"

#define SH_SKIN_PATH "player_skins/"
#define SH_SKIN_STOCK 3
#define SH_SKIN_KEY_CAP 256
#define SH_SKIN_TILE "custom/player_skin"
#define SH_SKIN_FIELD "sh_player_skin"
#define SH_SKIN_SPAWN "sh_apply_on_spawn"

static const char *const sh_skin_keys[] = { "default", "bare_hands", "praetor" };
static const char *const sh_skin_titles[] = { "Default Armor", "Bare Hands", "Praetor Suit" };

static inline int sh_skin_stock(const char *key)
{
    for (int i = 0; key && i < SH_SKIN_STOCK; i++) if (!strcmp(key, sh_skin_keys[i])) return i;
    return -1;
}

static inline const char *sh_skin_string(const mpj *row, const char *field)
{
    const mpj *v = row && row->type == MPJ_OBJ ? mpj_get(row, field) : NULL;
    return v && v->type == MPJ_STR && v->len && strlen(v->text) == v->len ? v->text : NULL;
}

static inline const char *sh_skin_id(const char *salt, const char *key)
{
    size_t n = salt ? strlen(salt) : 0;
    if (!n || !key || strncmp(key, "mods/", 5) || strncmp(key + 5, salt, n) || key[n + 5] != '/' ||
        strncmp(key + n + 6, SH_SKIN_PATH, sizeof SH_SKIN_PATH - 1)) return NULL;
    return key + n + 6 + sizeof SH_SKIN_PATH - 1;
}

static inline const mpj *sh_skin_row(const mpj *extra, const char *id)
{
    const mpj *list = extra ? mpj_get(extra, "player_skins") : NULL;
    for (int i = 0; id && list && list->type == MPJ_ARR && i < list->n; i++) {
        const char *candidate = sh_skin_string(list->items[i], "id");
        if (candidate && !strcmp(candidate, id)) return list->items[i];
    }
    return NULL;
}

static inline mpj *sh_skin_extra(const char *extra)
{
    return extra && strstr(extra, "\"player_skins\"") ? mpj_parse_decoded(extra, strlen(extra), 128) : NULL;
}

static inline int sh_skin_placeable(const char *extra)
{
    mpj *root = sh_skin_extra(extra);
    const mpj *list = root ? mpj_get(root, "player_skins") : NULL;
    int any = list && list->type == MPJ_ARR && list->n;
    mpj_free(root);
    return any;
}

#endif
