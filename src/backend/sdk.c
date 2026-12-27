/* sdk.c -- the Graphics SDK's compilers, one entry point (sdk.h). */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdk.h"
#include "modeffect.h"
#include "modenv.h"
#include "modlook.h"
#include "modprog.h"
#include "modwound.h"
#include "modenemy.h"
#include "enemy_placement.h"
#include "sdk_archetypes.h"
#include "sdk_frontier.h"
#include "sdk_logic_node.h"
#include "sdk_weapon.h"
#include "sdkparse.h"
#include "sdkvalues.h"
#include "modserve.h"

/* The offset of the type folder after "generated/decls/" in `path`, or -1. */
static long type_at(const char *path)
{
    const char *head = "generated/decls/";
    size_t hn = strlen(head), n = path ? strlen(path) : 0, i;
    for (i = 0; i + hn <= n; i++)
        if (!_strnicmp(path + i, head, hn) && (i == 0 || path[i - 1] == '/' || path[i - 1] == '\\')) return (long)(i + hn);
    return -1;
}

static const char *sh_sdk_decl_type(const char *path)
{
    long at = type_at(path);
    const char *t;
    if (at < 0) return NULL;
    t = path + at;
    if (!_strnicmp(t, "material/", 9) || !_strnicmp(t, "material2/", 10)) return "material";
    if (!_strnicmp(t, "fx/", 3)) return "fx";
    if (!_strnicmp(t, "env/", 4)) return "env";
    if (!_strnicmp(t, "gorewounds/", 11)) return "gorewounds";
    if (!_strnicmp(t, "entitydef/", 10)) return "entitydef";
    if (!_strnicmp(t, "weapon/", 7)) return "weapon";
    if (!_strnicmp(t, "statuseffect/", 13)) return "statuseffect";
    if (!_strnicmp(t, "perks/", 6) || !_strnicmp(t, "perk/", 5)) return "perks";
    if (!_strnicmp(t, "jumpboots/", 10)) return "jumpboots";
    if (!_strnicmp(t, "lootdrop/", 9)) return "lootdrop";
    if (!_strnicmp(t, "throwable/", 10)) return "throwable";
    if (!_strnicmp(t, "sound/", 6)) return "sound";
    return NULL;
}

char *sh_sdk_decl_name(const char *path)
{
    long at = type_at(path);
    const char *s, *e;
    char *out;
    size_t n, i;
    if (at < 0) return NULL;
    s = strchr(path + at, '/');
    if (!s) return NULL;
    s++;
    n = strlen(s);
    if (n > 5 && !_stricmp(s + n - 5, ".decl")) n -= 5;
    e = s + n;
    if (!(out = (char *)malloc(n + 1))) return NULL;
    for (i = 0; s + i < e; i++) out[i] = s[i] == '\\' ? '/' : (char)tolower((unsigned char)s[i]);
    out[n] = 0;
    return out;
}

/* Joins two note texts (either may be NULL); frees both. */
static char *join(char *a, char *b)
{
    size_t an, bn;
    char *r;
    if (!a) return b;
    if (!b) return a;
    an = strlen(a);
    bn = strlen(b);
    r = (char *)malloc(an + bn + 1);
    if (r) { memcpy(r, a, an); memcpy(r + an, b, bn + 1); }
    free(a);
    free(b);
    return r;
}

static int sdk_compile(const char *path, const char *text, size_t len, char **out, size_t *out_len, char *why,
                       size_t why_len, char **notes, char **needs, int author)
{
    const char *type = sh_sdk_decl_type(path);
    *out = NULL;
    if (out_len) *out_len = 0;
    if (notes) *notes = NULL;
    if (needs) *needs = NULL;
    if (why && why_len) why[0] = 0;
    if (!type) return SH_LOOK_SAME;
    if (!strcmp(type, "fx")) return sh_effect_compile(path, text, len, out, out_len, why, why_len, notes, needs);
    if (!strcmp(type, "env")) {
        int fr = sh_sdk_frontier_compile(path, text, len, out, out_len, why, why_len, notes, needs);
        if (fr != SH_LOOK_SAME) return fr;
        return sh_env_compile(path, text, len, out, out_len, why, why_len, needs, notes);
    }
    if (!strcmp(type, "gorewounds")) return sh_wound_compile(path, text, len, out, out_len, why, why_len);
    if (!strcmp(type, "weapon")) return sh_sdk_weapon_compile(path, text, len, out, out_len, why, why_len, needs);
    if (!strcmp(type, "statuseffect") || !strcmp(type, "perks") || !strcmp(type, "jumpboots") ||
        !strcmp(type, "lootdrop") || !strcmp(type, "throwable") || !strcmp(type, "sound")) {
        return sh_sdk_frontier_compile(path, text, len, out, out_len, why, why_len, notes, needs);
    }
    if (!strcmp(type, "entitydef")) {
        char kind[64];
        if (sdk_first_type(text, len, kind, sizeof kind)) {
            if (!strcmp(kind, "logic_node"))
                return sh_sdk_logic_node_compile(path, text, len, out, out_len, why, why_len, needs);
            if (!strcmp(kind, "weapon"))
                return sh_sdk_weapon_compile(path, text, len, out, out_len, why, why_len, needs);
            if (sh_sdk_frontier_is_kind(kind))
                return sh_sdk_frontier_compile(path, text, len, out, out_len, why, why_len, notes, needs);
        }
        {
            int ar = sh_sdk_archetypes_compile(path, text, len, out, out_len, why, why_len, needs);
            if (ar != SH_LOOK_SAME) return ar;
        }
        return sh_archetype_compile(path, text, len, out, out_len, why, why_len, needs);
    }
    {
        /* a material: its values that change over time, then its type */
        char *v = NULL, *l = NULL, *ln = NULL;
        size_t vn = 0, lnn = 0;
        if (author && text && sh_modprog_is_earlier_material(text, len)) {
            const char *base = strrchr(path, '/');
            if (why && why_len)
                snprintf(why, why_len, "%s uses an earlier material format. Run the Snapmap+ installer to update it.",
                         base ? base + 1 : path);
            return SH_LOOK_MISTAKE;
        }
        int rv = sdk_values_material_text(path, text, len, &v, &vn, why, why_len), rl;
        if (rv == 2) return SH_LOOK_MISTAKE;
        if (rv < 0) return SH_LOOK_OOM;
        rl = sh_look_compile_notes(path, rv == 1 ? v : text, rv == 1 ? vn : len, &l, &lnn, why, why_len,
                                   notes ? &ln : NULL);
        if (rl == SH_LOOK_MISTAKE || rl == SH_LOOK_OOM) { free(v); free(l); free(ln); return rl; }
        if (notes) *notes = join(*notes, ln);
        if (rl == SH_LOOK_CHANGED) { free(v); *out = l; if (out_len) *out_len = lnn; return SH_LOOK_CHANGED; }
        if (rv == 1) { *out = v; if (out_len) *out_len = vn; return SH_LOOK_CHANGED; }
        return SH_LOOK_SAME;
    }
}

int sh_sdk_compile(const char *path, const char *text, size_t len, char **out, size_t *out_len, char *why,
                   size_t why_len, char **notes, char **needs)
{
    return sdk_compile(path, text, len, out, out_len, why, why_len, notes, needs, 1);
}

int sh_sdk_build_compile(const char *path, const char *text, size_t len, char **out, size_t *out_len, char *why,
                         size_t why_len, char **notes, char **needs, int from_unit)
{
    return sdk_compile(path, text, len, out, out_len, why, why_len, notes, needs, !from_unit);
}

int sh_sdk_serve_compile(const char *path, const char *text, size_t len, char **out, size_t *out_len, char *why,
                         size_t why_len)
{
    return sh_sdk_build_compile(path, text, len, out, out_len, why, why_len, NULL, NULL, 1);
}

void sh_sdk_entity_rows(const char *salt, const char *mod_name, const char *default_category_tag,
                        const char *request, const char *text, size_t len,
                        sh_modserve_gen_add_decl_fn add_decl,
                        sh_modserve_gen_add_string_fn add_string, void *ctx)
{
    char kind[64];
    (void)salt;
    (void)mod_name;
    (void)default_category_tag;
    if (!request || !text || !len || !add_decl) return;
    if (!sdk_first_type(text, len, kind, sizeof kind)) return;

    /* The builder already included this enemy's encounter and row in the
     * selected unit. Resolve its labels with the other SDK strings. */
    if (!strcmp(kind, "enemy")) {
        sdk_doc doc;
        enemy_placement place;
        char why[200];
        if (!add_string || sdk_parse(request, text, len, &doc, why, sizeof why) != 1) return;
        char *actor = sh_sdk_decl_name(request);
        if (actor && enemy_placement_read(&doc, &place, why, sizeof why) && place.toybox) {
            char key[512];
            const char *leaf = strrchr(actor, '/');
            const char *title = *place.title ? place.title : leaf ? leaf + 1 : actor;
            if (enemy_string_key(key, sizeof key, actor, "title", place.title))
                (void)add_string(ctx, key, title);
            if (enemy_string_key(key, sizeof key, actor, "description", place.description))
                (void)add_string(ctx, key, *place.description ? place.description : title);
            if (*place.category && enemy_string_key(key, sizeof key, actor, "category", place.category))
                (void)add_string(ctx, key, place.category);
            if (*place.tab && enemy_string_key(key, sizeof key, actor, "tab", place.tab))
                (void)add_string(ctx, key, place.tab);
        }
        free(actor);
        sdk_doc_free(&doc);
        return;
    }

    if (!strcmp(kind, "logic_node")) {
        sh_logic_node_result res;
        char why[256] = "";
        int r = sh_sdk_logic_node_build(request, text, len, 0, &res, why, sizeof why, NULL);
        if (r == SH_LOOK_CHANGED) {
            size_t i, total_needs = 1 + res.ninputs + res.noutputs;
            const char **nt = (const char **)calloc(total_needs, sizeof *nt);
            const char **nn = (const char **)calloc(total_needs, sizeof *nn);
            size_t ni = 0;
            sh_sdk_logic_node_register_runtime(&res);

            for (i = 0; i < res.ninputs; i++) {
                char req_buf[256];
                sh_modserve_gen_decl d;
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
                char req_buf[256];
                sh_modserve_gen_decl d;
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
                nn[ni] = res.node_type;
                ni++;
            }

            {
                char req_buf[256];
                sh_modserve_gen_decl d;
                snprintf(req_buf, sizeof req_buf, "generated/decls/snapeditorentitydef/%s.decl", res.node_type);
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
        sh_sdk_logic_node_free(&res);
        return;
    }

    if (!strcmp(kind, "weapon")) {
        sh_weapon_result res;
        char why[256] = "";
        int r = sh_sdk_weapon_build(request, text, len, &res, why, sizeof why, NULL);
        if (r == SH_LOOK_CHANGED) {
            char req_buf[288];
            sh_modserve_gen_decl d;
            size_t i;

            /* 1. Primary `weapon` decl (`generated/decls/weapon/<name>.decl`). */
            snprintf(req_buf, sizeof req_buf, "generated/decls/weapon/%s.decl", res.weapon_name);
            memset(&d, 0, sizeof d);
            d.request = req_buf;
            d.text = res.weapon_text;
            (void)add_decl(ctx, &d);

            if (res.weaponent_text && res.weaponent_name[0]) {
                snprintf(req_buf, sizeof req_buf, "generated/decls/entitydef/%s.decl", res.weaponent_name);
                memset(&d, 0, sizeof d);
                d.request = req_buf;
                d.text = res.weaponent_text;
                (void)add_decl(ctx, &d);
            }

            /* 2. Companion pickup chain + Toybox row when `toybox` is enabled. */
            if (res.toybox) {
                const char *prop_nt = "weapon", *prop_nn = res.weapon_name;
                const char *pk_nt = "propItem", *pk_nn = res.weapon_name;
                const char *row_nt[5] = { "entityDef", "weapon", "propItem", "entityDef", "entityDef" };
                const char *row_nn[5] = { res.weapon_name, res.weapon_name, res.weapon_name,
                                          res.pickup_name, res.drop_name };

                snprintf(req_buf, sizeof req_buf, "generated/decls/propitem/%s.decl", res.weapon_name);
                memset(&d, 0, sizeof d);
                d.request = req_buf;
                d.text = res.propitem_text;
                d.need_types = &prop_nt;
                d.need_names = &prop_nn;
                d.need_count = 1;
                (void)add_decl(ctx, &d);

                snprintf(req_buf, sizeof req_buf, "generated/decls/entitydef/%s.decl", res.pickup_name);
                memset(&d, 0, sizeof d);
                d.request = req_buf;
                d.text = res.pickup_text;
                d.need_types = &pk_nt;
                d.need_names = &pk_nn;
                d.need_count = 1;
                (void)add_decl(ctx, &d);

                snprintf(req_buf, sizeof req_buf, "generated/decls/entitydef/%s.decl", res.drop_name);
                memset(&d, 0, sizeof d);
                d.request = req_buf;
                d.text = res.drop_text;
                d.need_types = &pk_nt;
                d.need_names = &pk_nn;
                d.need_count = 1;
                (void)add_decl(ctx, &d);

                snprintf(req_buf, sizeof req_buf, "generated/decls/snapeditorentitydef/%s.decl", res.weapon_name);
                memset(&d, 0, sizeof d);
                d.request = req_buf;
                d.text = res.sedef_text;
                d.need_types = row_nt;
                d.need_names = row_nn;
                d.need_count = 5;
                (void)add_decl(ctx, &d);
            }

            /* 3. Optional `mod <id>` variant `weapon` decls (and companion pickup chains when toybox). */
            for (i = 0; i < res.nvariants; i++) {
                const sh_wpn_variant *v = &res.variants[i];
                const char *par_nt = "weapon", *par_nn = res.weapon_name;

                snprintf(req_buf, sizeof req_buf, "generated/decls/weapon/%s.decl", v->weapon_name);
                memset(&d, 0, sizeof d);
                d.request = req_buf;
                d.text = v->weapon_text;
                d.need_types = &par_nt;
                d.need_names = &par_nn;
                d.need_count = 1;
                (void)add_decl(ctx, &d);

                if (v->toybox) {
                    const char *vp_nt = "weapon", *vp_nn = v->weapon_name;
                    const char *vpk_nt = "propItem", *vpk_nn = v->weapon_name;
                    const char *vsp_nt[3] = { "propItem", "entityDef", "entityDef" };
                    const char *vsp_nn[3] = { v->weapon_name, v->pickup_name, v->drop_name };
                    const char *vrow_nt[2] = { "entityDef", "weapon" };
                    const char *vrow_nn[2] = { v->weapon_name, v->weapon_name };

                    snprintf(req_buf, sizeof req_buf, "generated/decls/propitem/%s.decl", v->weapon_name);
                    memset(&d, 0, sizeof d);
                    d.request = req_buf;
                    d.text = v->propitem_text;
                    d.need_types = &vp_nt;
                    d.need_names = &vp_nn;
                    d.need_count = 1;
                    (void)add_decl(ctx, &d);

                    snprintf(req_buf, sizeof req_buf, "generated/decls/entitydef/%s.decl", v->pickup_name);
                    memset(&d, 0, sizeof d);
                    d.request = req_buf;
                    d.text = v->pickup_text;
                    d.need_types = &vpk_nt;
                    d.need_names = &vpk_nn;
                    d.need_count = 1;
                    (void)add_decl(ctx, &d);

                    snprintf(req_buf, sizeof req_buf, "generated/decls/entitydef/%s.decl", v->drop_name);
                    memset(&d, 0, sizeof d);
                    d.request = req_buf;
                    d.text = v->drop_text;
                    d.need_types = &vpk_nt;
                    d.need_names = &vpk_nn;
                    d.need_count = 1;
                    (void)add_decl(ctx, &d);

                    snprintf(req_buf, sizeof req_buf, "generated/decls/entitydef/%s.decl", v->weapon_name);
                    memset(&d, 0, sizeof d);
                    d.request = req_buf;
                    d.text = v->spawner_text;
                    d.need_types = vsp_nt;
                    d.need_names = vsp_nn;
                    d.need_count = 3;
                    (void)add_decl(ctx, &d);

                    snprintf(req_buf, sizeof req_buf, "generated/decls/snapeditorentitydef/%s.decl", v->weapon_name);
                    memset(&d, 0, sizeof d);
                    d.request = req_buf;
                    d.text = v->sedef_text;
                    d.need_types = vrow_nt;
                    d.need_names = vrow_nn;
                    d.need_count = 2;
                    (void)add_decl(ctx, &d);
                }
            }

            if (add_string) {
                for (i = 0; i < res.nstrings; i++)
                    (void)add_string(ctx, res.strings[i].key, res.strings[i].text);
            }
        }
        sh_sdk_weapon_free(&res);
        return;
    }

    if (sh_sdk_frontier_is_kind(kind)) {
        (void)sh_sdk_frontier_entity_rows(salt, mod_name, default_category_tag, request, text, len,
                                          add_decl, add_string, ctx);
        return;
    }

    {
        sh_sdk_archetype_row row;
        if (sh_sdk_archetype_build_toybox_row(request, text, len, &row)) {
            const char *nt = "entityDef";
            const char *nn = row.def_name;
            sh_modserve_gen_decl d;
            int i;
            memset(&d, 0, sizeof d);
            d.request = row.row_request;
            d.text = row.row_text;
            d.need_types = &nt;
            d.need_names = &nn;
            d.need_count = 1;
            (void)add_decl(ctx, &d);
            if (add_string) {
                for (i = 0; i < row.nstrings; i++)
                    (void)add_string(ctx, row.string_keys[i], row.string_texts[i]);
            }
            sh_sdk_archetype_row_free(&row);
        }
    }
}
