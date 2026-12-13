/* Active and pending wounds. The legacy pure harness embeds this part in its host. */
#if !defined(SH_SCRIPT_PURE) || defined(SH_AI_EMBED_BODY)
#include <string.h>
#include <stdlib.h>
#include "../../script_api_common.h"
#include "../../script_api_reflect.h"
#ifndef SH_SCRIPT_PURE
static int at(const sh_rf_host *h, const void *obj, const char *cls, const char *path, sh_rf_loc *out)
{
    char err[160];
    return obj && cls && sh_rf_resolve(h, obj, cls, path, out, err, sizeof err);
}

static const void *read_ptr(const sh_rf_host *h, const uint8_t *addr)
{
    const void *p = NULL;
    return h->read(h->ctx, addr, (void *)&p, sizeof p) ? p : NULL;
}

static int class_has_field(const sh_rf_host *h, const char *cls, const char *name)
{
    sh_rf_field f;
    return cls && sh_rf_find_field(h, cls, name, &f);
}

#endif
/* ---- wounds_open ---- */

static int push_wounds(lua_State *L, const sh_rf_host *h, const sh_rf_loc *comp, const char *field, int k)
{
    sh_rf_loc list;
    long long n;
    uint32_t i;
    if (!at(h, comp->addr, comp->type, field, &list)) return k;
    n = list.kind == SH_RF_LIST ? sh_rf_count(h, &list) : -1;
    for (i = 0; n > 0 && i < (uint32_t)n; i++) {
        sh_rf_loc el, node;
        char err[160];
        const void *pn;
        const char *name;
        if (!sh_rf_element(h, &list, i, &el, err, sizeof err)) break;
        if (at(h, el.addr, el.type, "woundNode", &node)) {
            pn = node.kind == SH_RF_POINTER ? read_ptr(h, node.addr) : NULL;
            name = pn ? sh_script_reflect_name_of(pn) : NULL;
            if (name && name[0]) {
                int j, dup = 0;
                for (j = 1; j <= k && !dup; j++) {      /* one entry a node: a wound pending and open */
                    lua_rawgeti(L, -1, j);
                    dup = !strcmp(lua_tostring(L, -1), name);
                    lua_pop(L, 1);
                }
                if (!dup) { lua_pushstring(L, name); lua_rawseti(L, -2, ++k); }
            }
            sh_rf_loc_free(&node);
        }
        sh_rf_loc_free(&el);
    }
    sh_rf_loc_free(&list);
    return k;
}

/* e:wounds_open() -> { node, ... } (open first, then those about to show) | nil, why */
static int l_wounds_open(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "wounds_open", NULL);
    const sh_rf_host *h = sh_script_reflect_host();
    const char *cls;
    sh_rf_loc comp;
    int k = 0;
    if (!ent) { lua_pushnil(L); lua_pushstring(L, "the entity is gone"); return 2; }
    if (!h) { lua_pushnil(L); lua_pushstring(L, "the game's type information could not be read in this session"); return 2; }
    cls = sh_script_reflect_class_of(ent);
    if (!class_has_field(h, cls, "goreComponent") || !at(h, ent, cls, "goreComponent", &comp)) {
        lua_pushnil(L);
        lua_pushstring(L, "this entity has no gore component");
        return 2;
    }
    lua_newtable(L);
    k = push_wounds(L, h, &comp, "activeWounds", k);
    k = push_wounds(L, h, &comp, "pendingWounds", k);
    sh_rf_loc_free(&comp);
    (void)k;
    return 1;
}

#include "script_api_ai_body.gen.h"

void sh_ai_body_register(void)
{
    sh_script_api_add_rows(k_api_ai_body, K_API_AI_BODY_COUNT);
}
#endif
