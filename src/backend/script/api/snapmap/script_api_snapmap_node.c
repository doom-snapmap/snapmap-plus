/* script_api_snapmap_node.c -- see script_node.h. */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>
#include <float.h>
#include "../../../../common/text.h"
#include "script_node.h"
#include "../../script_runtime.h"
#include "../../script_hooks.h"
#include "../../../player_skin.h"
#include "../../../player_hud.h"
#include "../../script_queue.h"
#include "../../script_reason.h"
#include "../../../mp_json.h"
#include "../../../modmap.h"
#include "../../../../third_party/lua/lauxlib.h"

#define MT_NODE      "script node"
#define REG_MISSED   "snapmap-plus.node_missed"   /* node names fire() found nowhere, once each per map */
#define REG_VARS_OFF "snapmap-plus.vars_off"      /* the "variables not readable" line, once per map */

static void copyz(char *dst, size_t cap, const char *src)
{
    size_t n;
    if (!cap) return;
    n = src ? strlen(src) : 0;
    if (n >= cap) n = cap - 1;
    if (n) memcpy(dst, src, n);
    dst[n] = 0;
}

static char fold(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : (c == '\\' ? '/' : c); }

typedef struct node_name { int uid; char *name; } node_name;
typedef struct custom_node_info {
    int              uid;
    char            *display_name;
    char            *node_type;
    sh_node_prop_bag props;
} custom_node_info;
typedef struct var_name { int type; int index; char *name; } var_name;

static SRWLOCK           g_map_lock = SRWLOCK_INIT;
static node_name        *g_nodes;
static int               g_nnodes;
static custom_node_info *g_custom_nodes;
static int               g_ncustom_nodes;
static var_name         *g_vars;
static int               g_nvars;

/* ---- typed sh_props bag & parsers --------------------------------------- */

void sh_node_prop_bag_free(sh_node_prop_bag *bag)
{
    size_t i;
    if (!bag) return;
    for (i = 0; i < bag->count; i++) free(bag->items[i].s);
    free(bag->items);
    bag->items = NULL;
    bag->count = bag->cap = 0;
}

int sh_node_prop_get_bool(const sh_node_prop_bag *bag, const char *name, int *out)
{
    size_t i;
    if (!bag || !name || !name[0]) return 0;
    for (i = 0; i < bag->count; i++) {
        const sh_node_prop_entry *e = &bag->items[i];
        if (_stricmp(e->name, name)) continue;
        if (e->kind == SH_NODE_PROP_BOOL) {
            if (out) *out = e->b ? 1 : 0;
            return 1;
        }
        if (e->kind == SH_NODE_PROP_INT) {
            if (out) *out = e->i != 0 ? 1 : 0;
            return 1;
        }
        if (e->kind == SH_NODE_PROP_STRING && e->s) {
            if (!_stricmp(e->s, "true") || !_stricmp(e->s, "yes") || !strcmp(e->s, "1")) {
                if (out) *out = 1;
                return 1;
            }
            if (!_stricmp(e->s, "false") || !_stricmp(e->s, "no") || !strcmp(e->s, "0")) {
                if (out) *out = 0;
                return 1;
            }
        }
        return 0;
    }
    return 0;
}

int sh_node_prop_get_int(const sh_node_prop_bag *bag, const char *name, int *out)
{
    size_t i;
    if (!bag || !name || !name[0]) return 0;
    for (i = 0; i < bag->count; i++) {
        const sh_node_prop_entry *e = &bag->items[i];
        if (_stricmp(e->name, name)) continue;
        if (e->kind == SH_NODE_PROP_INT) {
            if (out) *out = (int)e->i;
            return 1;
        }
        if (e->kind == SH_NODE_PROP_FLOAT) {
            if (out) *out = (int)llround(e->n);
            return 1;
        }
        if (e->kind == SH_NODE_PROP_STRING && e->s && e->s[0]) {
            char *end = NULL;
            long v = strtol(e->s, &end, 10);
            if (end && end != e->s && *end == 0) {
                if (out) *out = (int)v;
                return 1;
            }
        }
        return 0;
    }
    return 0;
}

static sh_node_prop_entry *bag_slot(sh_node_prop_bag *bag, const char *name)
{
    size_t i;
    sh_node_prop_entry *grown;
    if (!bag || !name || !name[0]) return NULL;
    for (i = 0; i < bag->count; i++) {
        if (!_stricmp(bag->items[i].name, name)) {
            free(bag->items[i].s);
            bag->items[i].s = NULL;
            return &bag->items[i];
        }
    }
    if (bag->count == bag->cap) {
        size_t nc = bag->cap ? bag->cap * 2 : 8;
        grown = (sh_node_prop_entry *)realloc(bag->items, nc * sizeof *grown);
        if (!grown) return NULL;
        bag->items = grown;
        bag->cap = nc;
    }
    i = bag->count++;
    memset(&bag->items[i], 0, sizeof bag->items[i]);
    copyz(bag->items[i].name, sizeof bag->items[i].name, name);
    return &bag->items[i];
}

static int bag_copy_into(sh_node_prop_bag *dst, const sh_node_prop_bag *src)
{
    size_t i;
    if (!dst || !src) return 0;
    for (i = 0; i < src->count; i++) {
        const sh_node_prop_entry *s = &src->items[i];
        sh_node_prop_entry *d = bag_slot(dst, s->name);
        if (!d) return 0;
        d->kind = s->kind;
        d->i = s->i;
        d->n = s->n;
        d->b = s->b;
        memcpy(d->v, s->v, sizeof d->v);
        if (s->s) {
            d->s = _strdup(s->s);
            if (!d->s) return 0;
        }
    }
    return 1;
}

static int decl_ident_ch(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static void skip_decl_ws(const char *s, size_t len, size_t *pos)
{
    while (*pos < len) {
        char c = s[*pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { (*pos)++; continue; }
        if (c == '/' && *pos + 1 < len && s[*pos + 1] == '/') {
            *pos += 2;
            while (*pos < len && s[*pos] != '\n') (*pos)++;
            continue;
        }
        if (c == '/' && *pos + 1 < len && s[*pos + 1] == '*') {
            *pos += 2;
            while (*pos + 1 < len && !(s[*pos] == '*' && s[*pos + 1] == '/')) (*pos)++;
            *pos = (*pos + 2 <= len) ? *pos + 2 : len;
            continue;
        }
        break;
    }
}

static int read_decl_quoted(const char *s, size_t len, size_t *pos, char **out)
{
    size_t cap = 64, n = 0;
    char *buf;
    if (*pos >= len || s[*pos] != '"') return 0;
    (*pos)++;
    buf = (char *)malloc(cap);
    if (!buf) return 0;
    while (*pos < len && s[*pos] != '"') {
        char c = s[(*pos)++];
        if (c == '\\' && *pos < len) {
            char e = s[(*pos)++];
            if (e == 'n') c = '\n';
            else if (e == 'r') c = '\r';
            else if (e == 't') c = '\t';
            else c = e;
        }
        if (n + 2 >= cap) {
            char *nb = (char *)realloc(buf, cap * 2);
            if (!nb) { free(buf); return 0; }
            buf = nb; cap *= 2;
        }
        buf[n++] = c;
    }
    if (*pos < len && s[*pos] == '"') (*pos)++;
    buf[n] = 0;
    *out = buf;
    return 1;
}

static void skip_decl_block(const char *s, size_t len, size_t *pos)
{
    int depth = 1;
    while (*pos < len && depth > 0) {
        skip_decl_ws(s, len, pos);
        if (*pos >= len) break;
        if (s[*pos] == '"') {
            char *tmp = NULL;
            if (read_decl_quoted(s, len, pos, &tmp)) free(tmp);
            continue;
        }
        if (s[*pos] == '{') depth++;
        else if (s[*pos] == '}') depth--;
        (*pos)++;
    }
}

/* Parse a nested `{ x = ..; y = ..; z = ..; }` or `{ r = ..; g = ..; b = ..; a = ..; }` block.
 * `*pos` starts right after '{'. Returns 1 with vec3/color filled, 0 if unrecognized (still consumes to '}'). */
static int parse_decl_nested_vec(const char *s, size_t len, size_t *pos, sh_node_prop_kind *kind, double out[4])
{
    int has_x = 0, has_y = 0, has_z = 0, has_r = 0, has_g = 0, has_b = 0, has_a = 0;
    out[0] = out[1] = out[2] = 0.0;
    out[3] = 1.0;
    while (*pos < len) {
        char k[32], num[64];
        size_t ks, kn = 0, ns;
        double v;
        char *end = NULL;
        skip_decl_ws(s, len, pos);
        if (*pos >= len) break;
        if (s[*pos] == '}') { (*pos)++; break; }
        if (s[*pos] == ';') { (*pos)++; continue; }
        if (!decl_ident_ch(s[*pos])) { (*pos)++; continue; }
        ks = *pos;
        while (*pos < len && decl_ident_ch(s[*pos])) (*pos)++;
        kn = *pos - ks;
        if (kn >= sizeof k) kn = sizeof k - 1;
        memcpy(k, s + ks, kn); k[kn] = 0;
        skip_decl_ws(s, len, pos);
        if (*pos < len && s[*pos] == '=') { (*pos)++; skip_decl_ws(s, len, pos); }
        if (*pos < len && s[*pos] == '{') { (*pos)++; skip_decl_block(s, len, pos); continue; }
        ns = *pos;
        while (*pos < len && s[*pos] != ';' && s[*pos] != '}' && s[*pos] != '\n' && s[*pos] != ' ' && s[*pos] != '\t') (*pos)++;
        if (*pos - ns < sizeof num && *pos > ns) {
            memcpy(num, s + ns, *pos - ns);
            num[*pos - ns] = 0;
            v = strtod(num, &end);
            if (end && end != num && *end == 0) {
                if (!_stricmp(k, "x")) { out[0] = v; has_x = 1; }
                else if (!_stricmp(k, "y")) { out[1] = v; has_y = 1; }
                else if (!_stricmp(k, "z")) { out[2] = v; has_z = 1; }
                else if (!_stricmp(k, "r")) { out[0] = v; has_r = 1; }
                else if (!_stricmp(k, "g")) { out[1] = v; has_g = 1; }
                else if (!_stricmp(k, "b")) { out[2] = v; has_b = 1; }
                else if (!_stricmp(k, "a")) { out[3] = v; has_a = 1; }
            }
        }
        if (*pos < len && s[*pos] == ';') (*pos)++;
    }
    if (has_x && has_y && has_z) { *kind = SH_NODE_PROP_VEC3; return 1; }
    if (has_r && has_g && has_b) { (void)has_a; *kind = SH_NODE_PROP_COLOR; return 1; }
    return 0;
}

int sh_script_node_parse_props_decl(const char *decl_text, size_t len, sh_node_prop_bag *bag)
{
    size_t i = 0;
    int parsed = 0;
    if (!decl_text || !bag) return 0;
    if (!len) len = strlen(decl_text);

    while (i < len) {
        skip_decl_ws(decl_text, len, &i);
        if (i >= len) break;
        if (decl_text[i] == '"') {
            char *tmp = NULL;
            if (read_decl_quoted(decl_text, len, &i, &tmp)) free(tmp);
            continue;
        }
        if (decl_ident_ch(decl_text[i])) {
            size_t s = i;
            while (i < len && decl_ident_ch(decl_text[i])) i++;
            if (i - s == 8 && !_strnicmp(decl_text + s, "sh_props", 8)) {
                size_t j = i;
                skip_decl_ws(decl_text, len, &j);
                if (j < len && decl_text[j] == '=') { j++; skip_decl_ws(decl_text, len, &j); }
                if (j < len && decl_text[j] == '{') {
                    j++;
                    while (j < len) {
                        char key[64];
                        size_t ks, kn;
                        skip_decl_ws(decl_text, len, &j);
                        if (j >= len) break;
                        if (decl_text[j] == '}') { j++; break; }
                        if (decl_text[j] == ';') { j++; continue; }
                        if (!decl_ident_ch(decl_text[j])) { j++; continue; }
                        ks = j;
                        while (j < len && decl_ident_ch(decl_text[j])) j++;
                        kn = j - ks;
                        if (kn >= sizeof key) kn = sizeof key - 1;
                        memcpy(key, decl_text + ks, kn); key[kn] = 0;
                        skip_decl_ws(decl_text, len, &j);
                        if (j < len && decl_text[j] == '=') { j++; skip_decl_ws(decl_text, len, &j); }
                        if (j >= len) break;
                        if (decl_text[j] == '"') {
                            char *sv = NULL;
                            if (read_decl_quoted(decl_text, len, &j, &sv)) {
                                sh_node_prop_entry *e = bag_slot(bag, key);
                                if (e) { e->kind = SH_NODE_PROP_STRING; e->s = sv; parsed++; }
                                else free(sv);
                            }
                        } else if (decl_text[j] == '{') {
                            sh_node_prop_kind vk = SH_NODE_PROP_VEC3;
                            double vv[4];
                            j++;
                            if (parse_decl_nested_vec(decl_text, len, &j, &vk, vv)) {
                                sh_node_prop_entry *e = bag_slot(bag, key);
                                if (e) { e->kind = vk; memcpy(e->v, vv, sizeof vv); parsed++; }
                            }
                        } else {
                            size_t vs = j;
                            char tok[64];
                            while (j < len && decl_text[j] != ';' && decl_text[j] != '}' &&
                                   decl_text[j] != '\n' && decl_text[j] != '\r' &&
                                   decl_text[j] != ' ' && decl_text[j] != '\t') j++;
                            if (j > vs && j - vs < sizeof tok) {
                                memcpy(tok, decl_text + vs, j - vs);
                                tok[j - vs] = 0;
                                if (!_stricmp(tok, "true") || !_stricmp(tok, "false")) {
                                    sh_node_prop_entry *e = bag_slot(bag, key);
                                    if (e) { e->kind = SH_NODE_PROP_BOOL; e->b = !_stricmp(tok, "true"); parsed++; }
                                } else {
                                    char *end = NULL;
                                    double dv = strtod(tok, &end);
                                    if (end && end != tok && *end == 0) {
                                        sh_node_prop_entry *e = bag_slot(bag, key);
                                        if (e) {
                                            if (strchr(tok, '.') || strchr(tok, 'e') || strchr(tok, 'E')) {
                                                e->kind = SH_NODE_PROP_FLOAT;
                                                e->n = dv;
                                            } else {
                                                e->kind = SH_NODE_PROP_INT;
                                                e->i = _strtoi64(tok, NULL, 10);
                                                e->n = dv;
                                            }
                                            parsed++;
                                        }
                                    }
                                }
                            }
                        }
                        skip_decl_ws(decl_text, len, &j);
                        if (j < len && decl_text[j] == ';') j++;
                    }
                    i = j;
                    continue;
                }
            }
            continue;
        }
        i++;
    }
    return parsed;
}

static int parse_props_json(const mpj *obj, sh_node_prop_bag *bag)
{
    int i, parsed = 0;
    if (!obj || obj->type != MPJ_OBJ || !bag) return 0;
    for (i = 0; i < obj->n; i++) {
        const char *k = obj->keys[i];
        const mpj *v = obj->items[i];
        sh_node_prop_entry *e;
        if (!k || !v) continue;
        if (v->type == MPJ_BOOL) {
            e = bag_slot(bag, k);
            if (e) { e->kind = SH_NODE_PROP_BOOL; e->b = v->b != 0; parsed++; }
        } else if (v->type == MPJ_NUM && v->text) {
            e = bag_slot(bag, k);
            if (e) {
                if (strchr(v->text, '.') || strchr(v->text, 'e') || strchr(v->text, 'E')) {
                    e->kind = SH_NODE_PROP_FLOAT;
                    e->n = mpj_num(v);
                } else {
                    e->kind = SH_NODE_PROP_INT;
                    e->i = mpj_int(v);
                    e->n = (double)e->i;
                }
                parsed++;
            }
        } else if (v->type == MPJ_STR && v->text) {
            char *sv = sh_mm_decode(v->text);
            if (sv) {
                e = bag_slot(bag, k);
                if (e) { e->kind = SH_NODE_PROP_STRING; e->s = sv; parsed++; }
                else free(sv);
            }
        } else if (v->type == MPJ_OBJ) {
            const mpj *vx = mpj_get(v, "x"), *vy = mpj_get(v, "y"), *vz = mpj_get(v, "z");
            const mpj *vr = mpj_get(v, "r"), *vg = mpj_get(v, "g"), *vb = mpj_get(v, "b"), *va = mpj_get(v, "a");
            if (vx && vy && vz && mpj_is_num(vx) && mpj_is_num(vy) && mpj_is_num(vz)) {
                e = bag_slot(bag, k);
                if (e) {
                    e->kind = SH_NODE_PROP_VEC3;
                    e->v[0] = mpj_num(vx); e->v[1] = mpj_num(vy); e->v[2] = mpj_num(vz);
                    parsed++;
                }
            } else if (vr && vg && vb && mpj_is_num(vr) && mpj_is_num(vg) && mpj_is_num(vb)) {
                e = bag_slot(bag, k);
                if (e) {
                    e->kind = SH_NODE_PROP_COLOR;
                    e->v[0] = mpj_num(vr); e->v[1] = mpj_num(vg); e->v[2] = mpj_num(vb);
                    e->v[3] = (va && mpj_is_num(va)) ? mpj_num(va) : 1.0;
                    parsed++;
                }
            }
        }
    }
    return parsed;
}

static void map_clear_locked(void)
{
    int i;
    for (i = 0; i < g_nnodes; i++) free(g_nodes[i].name);
    for (i = 0; i < g_ncustom_nodes; i++) {
        free(g_custom_nodes[i].display_name);
        free(g_custom_nodes[i].node_type);
        sh_node_prop_bag_free(&g_custom_nodes[i].props);
    }
    for (i = 0; i < g_nvars; i++) free(g_vars[i].name);
    free(g_nodes);
    free(g_custom_nodes);
    free(g_vars);
    g_nodes = NULL; g_custom_nodes = NULL; g_vars = NULL;
    g_nnodes = g_ncustom_nodes = g_nvars = 0;
}

void sh_script_node_map_clear(void)
{
    AcquireSRWLockExclusive(&g_map_lock);
    map_clear_locked();
    ReleaseSRWLockExclusive(&g_map_lock);
}

static void set_err(char *err, size_t cap, const char *text) { if (err && cap) copyz(err, cap, text); }

static char *str_of(const mpj *v)
{
    return (v && v->type == MPJ_STR && v->text) ? sh_mm_decode(v->text) : NULL;
}

int sh_script_node_map_load(const char *json, size_t len, char *err, size_t err_cap)
{
    static const struct { const char *key; int type; } kinds[] = {
        { "integer", SH_SCRIPT_VAR_INTEGER }, { "number", SH_SCRIPT_VAR_NUMBER },
        { "boolean", SH_SCRIPT_VAR_BOOLEAN }, { "string", SH_SCRIPT_VAR_STRING },
        { "color", SH_SCRIPT_VAR_COLOR }, { "playerResource", SH_SCRIPT_VAR_PLAYER },
        { "teamResource", SH_SCRIPT_VAR_TEAM }, { "cachedEntity", SH_SCRIPT_VAR_CACHED },
        { "customEvent", SH_SCRIPT_VAR_EVENT }, { "persistentInteger", SH_SCRIPT_VAR_PERSIST },
    };
    mpj *root, *ents, *vars;
    node_name *nodes = NULL;
    custom_node_info *cnodes = NULL;
    var_name *vlist = NULL;
    int nn = 0, nc = 0, cc = 0, nv = 0, cv = 0, i, k, ok = 0;

    set_err(err, err_cap, "");
    sh_script_node_map_clear();
    root = json ? mpj_parse(json, len) : NULL;
    if (!root || root->type != MPJ_OBJ) { set_err(err, err_cap, "the map could not be read"); goto done; }
    ents = mpj_get(root, "entities");
    if (!ents || ents->type != MPJ_ARR) { set_err(err, err_cap, "the map lists no entities"); goto done; }
    if (ents->n) {
        nodes = (node_name *)calloc((size_t)ents->n, sizeof *nodes);
        if (!nodes) goto oom;
    }
    for (i = 0; i < ents->n; i++) {
        const mpj *e = ents->items[i], *def, *state, *edit, *jprops, *jtype;
        char *inherit;
        long long uid;
        int is_node;
        if (!e || e->type != MPJ_OBJ) continue;
        def = mpj_get(e, "entityDef");
        uid = mpj_int(mpj_get(e, "uniqueId"));
        if (uid < 0 || uid > 0x7FFFFFFF || !def) continue;
        inherit = str_of(mpj_get(def, "inherit"));
        is_node = inherit && sh_script_node_is_def(inherit, NULL, 0);
        if (is_node) {
            nodes[nn].uid = (int)uid;
            nodes[nn].name = str_of(mpj_get(e, "displayName"));
            if (!nodes[nn].name) nodes[nn].name = _strdup("");
            if (!nodes[nn].name) { free(inherit); goto oom; }
            nn++;
        }
        state = mpj_get(def, "state");
        edit = (state && state->type == MPJ_OBJ) ? mpj_get(state, "edit") : NULL;
        jprops = (edit && edit->type == MPJ_OBJ) ? mpj_get(edit, "sh_props") : NULL;
        jtype = (edit && edit->type == MPJ_OBJ) ? mpj_get(edit, "sh_node_type") : NULL;
        if (jprops || jtype) {
            if (nc == cc) {
                int cap = cc ? cc * 2 : 16;
                custom_node_info *p = (custom_node_info *)realloc(cnodes, (size_t)cap * sizeof *p);
                if (!p) { free(inherit); goto oom; }
                cnodes = p;
                cc = cap;
            }
            memset(&cnodes[nc], 0, sizeof cnodes[nc]);
            cnodes[nc].uid = (int)uid;
            cnodes[nc].display_name = str_of(mpj_get(e, "displayName"));
            if (!cnodes[nc].display_name) cnodes[nc].display_name = _strdup("");
            cnodes[nc].node_type = str_of(jtype);
            if (!cnodes[nc].node_type) cnodes[nc].node_type = _strdup(inherit ? inherit : "");
            if (!cnodes[nc].display_name || !cnodes[nc].node_type) {
                free(cnodes[nc].display_name);
                free(cnodes[nc].node_type);
                free(inherit);
                goto oom;
            }
            if (jprops && jprops->type == MPJ_OBJ)
                parse_props_json(jprops, &cnodes[nc].props);
            nc++;
        }
        free(inherit);
    }
    vars = mpj_get(root, "variables");
    for (k = 0; vars && vars->type == MPJ_OBJ && k < (int)(sizeof kinds / sizeof kinds[0]); k++) {
        const mpj *list = mpj_get(vars, kinds[k].key);
        if (!list || list->type != MPJ_ARR) continue;
        for (i = 0; i < list->n; i++) {
            const mpj *info = list->items[i] ? mpj_get(list->items[i], "info") : NULL;
            char *name = str_of(info ? mpj_get(info, "name") : NULL);
            if (!name) { if (info && mpj_get(info, "name")) goto oom; continue; }
            if (nv == cv) {
                int c = cv ? cv * 2 : 16;
                var_name *p = (var_name *)realloc(vlist, (size_t)c * sizeof *p);
                if (!p) { free(name); goto oom; }
                vlist = p;
                cv = c;
            }
            vlist[nv].type = kinds[k].type;
            vlist[nv].index = i;
            vlist[nv].name = name;
            nv++;
        }
    }
    AcquireSRWLockExclusive(&g_map_lock);
    map_clear_locked();
    g_nodes = nodes; g_nnodes = nn;
    g_custom_nodes = cnodes; g_ncustom_nodes = nc;
    g_vars = vlist; g_nvars = nv;
    ReleaseSRWLockExclusive(&g_map_lock);
    nodes = NULL; cnodes = NULL; vlist = NULL; nn = nc = nv = 0;
    ok = 1;
    goto done;
oom:
    set_err(err, err_cap, "there was not enough memory to read the map");
done:
    for (i = 0; i < nn; i++) free(nodes[i].name);
    for (i = 0; i < nc; i++) {
        free(cnodes[i].display_name);
        free(cnodes[i].node_type);
        sh_node_prop_bag_free(&cnodes[i].props);
    }
    for (i = 0; i < nv; i++) free(vlist[i].name);
    free(nodes);
    free(cnodes);
    free(vlist);
    mpj_free(root);
    return ok;
}

static int custom_node_lookup_uid(int uid, char *type_out, size_t tc, char *disp_out, size_t dc,
                                  sh_node_prop_bag *props_out)
{
    int i, found = 0;
    if (type_out && tc) type_out[0] = 0;
    if (disp_out && dc) disp_out[0] = 0;
    if (uid < 0) return 0;
    AcquireSRWLockShared(&g_map_lock);
    for (i = 0; i < g_ncustom_nodes; i++) {
        if (g_custom_nodes[i].uid != uid) continue;
        if (type_out && tc) copyz(type_out, tc, g_custom_nodes[i].node_type);
        if (disp_out && dc) copyz(disp_out, dc, g_custom_nodes[i].display_name);
        if (props_out) bag_copy_into(props_out, &g_custom_nodes[i].props);
        found = 1;
        break;
    }
    ReleaseSRWLockShared(&g_map_lock);
    return found;
}

char *sh_script_node_name_dup(int uid)
{
    int i;
    char *out = NULL;
    AcquireSRWLockShared(&g_map_lock);
    for (i = 0; i < g_nnodes; i++) {
        if (g_nodes[i].uid != uid) continue;
        out = _strdup(g_nodes[i].name);
        break;
    }
    ReleaseSRWLockShared(&g_map_lock);
    return out;
}

int sh_script_node_var_find(const char *name, int *type, int *index, int *other)
{
    int i, found = 0;
    if (type) *type = -1;
    if (index) *index = -1;
    if (other) *other = -1;
    if (!name) return 0;
    AcquireSRWLockShared(&g_map_lock);
    for (i = 0; i < g_nvars; i++) {
        if (_stricmp(g_vars[i].name, name)) continue;
        if (!found) {
            if (type) *type = g_vars[i].type;
            if (index) *index = g_vars[i].index;
            found = 1;
        } else {
            if (other) *other = g_vars[i].type;
            found = -1;
            break;
        }
    }
    ReleaseSRWLockShared(&g_map_lock);
    return found;
}

int sh_script_node_uid_from_name(const char *game_name)
{
    const char *u, *p;
    long long v = 0;
    if (!game_name) return -1;
    u = strrchr(game_name, '_');
    if (!u || !u[1]) return -1;
    for (p = u + 1; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
        v = v * 10 + (*p - '0');
        if (v > 0x7FFFFFFF) return -1;
    }
    return (int)v;
}

static sh_script_node_ops g_ops;

void sh_script_node_set_ops(const sh_script_node_ops *ops)
{
    if (ops) g_ops = *ops;
    else memset(&g_ops, 0, sizeof g_ops);
}

int sh_script_node_post_input(int mod, sh_script_handle node, sh_script_handle activator, int uid)
{
    char *name = uid >= 0 ? sh_script_node_name_dup(uid) : NULL;
    int r = sh_script_queue_post(mod, SH_SCRIPT_EV_INPUT, node, activator, 0, 0.0f, name ? name : "", NULL);
    free(name);
    return r;
}

typedef struct node_ud { char name[1]; } node_ud;   /* the whole name follows, NUL-terminated */

static const char *var_type_name(int type)
{
    switch (type) {
    case SH_SCRIPT_VAR_INTEGER: return "an Integer";
    case SH_SCRIPT_VAR_NUMBER:  return "a Number";
    case SH_SCRIPT_VAR_BOOLEAN: return "a Boolean";
    case SH_SCRIPT_VAR_STRING:  return "a String";
    case SH_SCRIPT_VAR_COLOR:   return "a Color";
    case SH_SCRIPT_VAR_PLAYER:  return "a Player Resource";
    case SH_SCRIPT_VAR_TEAM:    return "a Team Resource";
    case SH_SCRIPT_VAR_CACHED:  return "a Cached Entity";
    case SH_SCRIPT_VAR_EVENT:   return "a Custom Event";
    case SH_SCRIPT_VAR_PERSIST: return "a Persistent Integer";
    default:                    return "a";
    }
}

/* One line in the mod's log, once per map for `key` in the registry table
 * `reg` (a warning naming the calling script line). */
static void warn_once(lua_State *L, const char *reg, const char *key, const char *text)
{
    char *file = NULL;
    int ln = 0;
    if (lua_getfield(L, LUA_REGISTRYINDEX, reg) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, LUA_REGISTRYINDEX, reg);
    }
    if (lua_getfield(L, -1, key) != LUA_TNIL) { lua_pop(L, 2); return; }
    lua_pop(L, 1);
    lua_pushboolean(L, 1);
    lua_setfield(L, -2, key);
    lua_pop(L, 1);
    sh_script_where_line(L, 1, &file, &ln);
    if (file && ln) lua_pushfstring(L, "%s line %d: %s", file, ln, text);
    else lua_pushstring(L, text);
    free(file);
    lua_warning(L, lua_tostring(L, -1), 0);
    lua_pop(L, 1);
}

static const char *check_node_name(lua_State *L, int arg, const char *call, size_t *len)
{
    size_t n = 0;
    const char *s = lua_type(L, arg) == LUA_TSTRING ? lua_tolstring(L, arg, &n) : NULL;
    if (!s || !n)
        sh_script_refuse(L, "\"%s\" needs the name of a Script node, got %s", call,
                         lua_isnoneornil(L, arg) ? "nothing" : (s ? "an empty name" : luaL_typename(L, arg)));
    *len = n;
    return s;
}

/* node:fire([activator]) */
static int node_fire(lua_State *L)
{
    node_ud *self = (node_ud *)luaL_testudata(L, 1, MT_NODE);
    sh_script_handle act = 0, *nodes = NULL;
    int mod, n = 0, i, fired = 0, cap = SH_SCRIPT_NODE_FIRST;
    if (!self)
        return sh_script_refuse(L, "\"fire\" is called on a Script node, as snapmap.node(\"name\"):fire(); it was called on %s",
                                lua_isnoneornil(L, 1) ? "nothing" : luaL_typename(L, 1));
    if (!lua_isnoneornil(L, 2)) act = (sh_script_handle)sh_script_check_entity(L, 2, "fire");
    /* every check is done: from here on nothing raises */
    mod = sh_script_hooks_mod_find(sh_script_salt(L));
    /* every Script node of the mod in the map: the list grows until it holds them all */
    while (mod >= 0 && g_ops.nodes) {
        sh_script_handle *grown = (sh_script_handle *)realloc(nodes, (size_t)cap * sizeof *nodes);
        if (!grown) { n = 0; break; }
        nodes = grown;
        n = g_ops.nodes(g_ops.context, mod, nodes, cap);
        if (n < cap || cap > INT_MAX / 2) break;
        cap *= 2;
    }
    for (i = 0; i < n; i++) {
        int uid = g_ops.node_uid ? g_ops.node_uid(g_ops.context, nodes[i]) : -1;
        char *name = uid >= 0 ? sh_script_node_name_dup(uid) : NULL;
        int same = name && !_stricmp(name, self->name);
        free(name);
        if (!same) continue;
        if (g_ops.fire && g_ops.fire(g_ops.context, nodes[i], act)) fired++;
    }
    free(nodes);   /* before anything below can raise */
    if (!fired && n >= 0) {
        luaL_Buffer key;
        const char *p;
        int top = lua_gettop(L);
        luaL_buffinit(L, &key);
        for (p = self->name; *p; p++) luaL_addchar(&key, fold(*p));
        luaL_pushresult(&key);
        lua_pushfstring(L, "snapmap.node(\"%s\"):fire() found no Script node of %s named \"%s\" in this map, so nothing fired. "
                           "Place a Script node from %s and name it \"%s\".",
                        self->name, sh_script_mod_name(L), self->name, sh_script_mod_name(L), self->name);
        warn_once(L, REG_MISSED, lua_tostring(L, top + 1), lua_tostring(L, top + 2));
        lua_settop(L, top);
    }
    lua_pushboolean(L, fired > 0);
    lua_pushinteger(L, fired);
    return 2;
}

static int node_tostring(lua_State *L)
{
    node_ud *self = (node_ud *)luaL_checkudata(L, 1, MT_NODE);
    lua_pushfstring(L, "Script node \"%s\"", self->name);
    return 1;
}

static int node_index(lua_State *L)
{
    node_ud *self = (node_ud *)luaL_checkudata(L, 1, MT_NODE);
    const char *key = lua_tostring(L, 2);
    if (key && !strcmp(key, "name")) { lua_pushstring(L, self->name); return 1; }
    lua_pushvalue(L, 2);
    lua_rawget(L, lua_upvalueindex(1));                /* the node's own calls (the API table's node namespace) */
    return 1;
}

static int node_newindex(lua_State *L)
{
    return sh_script_refuse(L, "a Script node from snapmap.node(\"name\") cannot be changed; keep your own values in a table");
}

int sh_script_node_lua_node(lua_State *L)
{
    size_t n = 0;
    const char *name = check_node_name(L, 1, "snapmap.node", &n);
    node_ud *ud = (node_ud *)lua_newuserdatauv(L, sizeof *ud + n, 0);
    memcpy(ud->name, name, n + 1);
    if (luaL_newmetatable(L, MT_NODE)) {
        lua_newtable(L);
        sh_script_api_fill(L, SH_API_NS_NODE);
        lua_pushcclosure(L, node_index, 1); lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, node_newindex); lua_setfield(L, -2, "__newindex");
        lua_pushcfunction(L, node_tostring); lua_setfield(L, -2, "__tostring");
        lua_pushboolean(L, 0); lua_setfield(L, -2, "__metatable");
    }
    lua_setmetatable(L, -2);
    return 1;
}

/* The variable named at arg 1: its type and index, or a refusal. */
static const char *check_var(lua_State *L, const char *call, int *type, int *index)
{
    size_t n = 0;
    int other = -1, found;
    const char *s = lua_type(L, 1) == LUA_TSTRING ? lua_tolstring(L, 1, &n) : NULL;
    if (!s || !n)
        sh_script_refuse(L, "\"%s\" needs the name of a map variable, got %s", call,
                         lua_isnoneornil(L, 1) ? "nothing" : (s ? "an empty name" : luaL_typename(L, 1)));
    if (strlen(s) != n) sh_script_refuse(L, "\"%s\" needs a variable name without zero bytes", call);
    found = sh_script_node_var_find(s, type, index, &other);
    if (found == 0)
        sh_script_refuse(L, "\"%s\": this map has no variable named \"%s\"; "
                         "check the name in the map's variables", call, s);
    if (found < 0)
        sh_script_refuse(L, "\"%s\": this map has more than one variable named \"%s\" (%s and %s variable); "
                         "rename one of them in the editor", call, s, var_type_name(*type), var_type_name(other));
    return s;
}

/* 1 when the map's values can be read for this variable; otherwise its one
 * line (once per map) and 0. */
static int var_ready(lua_State *L, int type, int index, const char *name)
{
    int count = g_ops.var_count ? g_ops.var_count(g_ops.context, type) : -1;
    if (count > index) return 1;
    lua_pushfstring(L, "the map's variable \"%s\" could not be read here, so vars left it alone. "
                       "Map variables are available while the map is played.", name);
    warn_once(L, REG_VARS_OFF, name, lua_tostring(L, -1));
    lua_pop(L, 1);
    return 0;
}

static const char *const components[] = { "r", "g", "b", "a" };

static int resource_slot(lua_State *L, int type, int arg, const char *call)
{
    lua_Integer slot = -1;
    if (type == SH_SCRIPT_VAR_EVENT)
        return sh_script_refuse(L, "Use vars.fire(name, activator) for a Custom Event");
    if (type != SH_SCRIPT_VAR_PLAYER && type != SH_SCRIPT_VAR_TEAM) {
        if (!lua_isnoneornil(L, arg)) return sh_script_refuse(L, "%s only takes a slot for a resource", call);
        return 0;
    }
    if (lua_isinteger(L, arg)) slot = lua_tointeger(L, arg);
    else if (type == SH_SCRIPT_VAR_PLAYER && lua_isuserdata(L, arg) && g_ops.player_slot)
        slot = g_ops.player_slot(g_ops.context, (sh_script_handle)sh_script_check_entity(L, arg, call));
    if (slot < 0 || slot >= (type == SH_SCRIPT_VAR_PLAYER ? 4 : 5))
        return sh_script_refuse(L, "%s needs %s", call, type == SH_SCRIPT_VAR_PLAYER ?
                                "a live player or a player slot from 0 to 3" : "a team slot from 0 to 4");
    return (int)slot;
}

static int l_vars_fire(lua_State *L)
{
    int type, index;
    const char *name = check_var(L, "vars.fire", &type, &index);
    sh_script_handle by = 0;
    if (type != SH_SCRIPT_VAR_EVENT) return sh_script_refuse(L, "vars.fire needs a Custom Event. %s is %s variable", name, var_type_name(type));
    if (!lua_isnoneornil(L, 2)) by = (sh_script_handle)sh_script_check_entity(L, 2, "vars.fire");
    lua_pushboolean(L, g_ops.event && g_ops.event(g_ops.context, index, by));
    return 1;
}

static void push_value(lua_State *L, const sh_script_node_value *v)
{
    switch (v->type) {
    case SH_SCRIPT_VAR_COLOR: {
        int i;
        lua_createtable(L, 0, 4);
        for (i = 0; i < 4; ++i) { lua_pushnumber(L, v->rgba[i]); lua_setfield(L, -2, components[i]); }
        break;
    }
    case SH_SCRIPT_VAR_CACHED:
        if (v->cached) sh_script_push_entity(L, v->cached); else lua_pushnil(L);
        break;
    case SH_SCRIPT_VAR_PLAYER:
    case SH_SCRIPT_VAR_TEAM:
    case SH_SCRIPT_VAR_PERSIST:
    case SH_SCRIPT_VAR_INTEGER: lua_pushinteger(L, (lua_Integer)v->i); break;
    case SH_SCRIPT_VAR_NUMBER:  lua_pushnumber(L, (lua_Number)v->n); break;
    case SH_SCRIPT_VAR_BOOLEAN: lua_pushboolean(L, v->b); break;
    case SH_SCRIPT_VAR_STRING:  lua_pushstring(L, v->s); break;
    default:                    lua_pushnil(L); break;
    }
}

int sh_script_node_lua_vars_get(lua_State *L)
{
    const char *name;
    int type, index;
    sh_script_node_value *v;
    int slot;
    name = check_var(L, "vars.get", &type, &index);
    slot = resource_slot(L, type, 2, "vars.get");
    if (!var_ready(L, type, index, name) || !g_ops.var_get) { lua_pushnil(L); return 1; }
    v = (sh_script_node_value *)calloc(1, sizeof *v);
    if (!v) return luaL_error(L, "not enough memory");
    v->slot = slot;
    if (g_ops.var_get(g_ops.context, type, index, v) && v->type == type) push_value(L, v);
    else lua_pushnil(L);
    free(v->s);
    free(v);
    return 1;
}

int sh_script_node_lua_vars_set(lua_State *L)
{
    const char *name;
    int type, index, ok;
    sh_script_node_value in, *stored;
    name = check_var(L, "vars.set", &type, &index);
    memset(&in, 0, sizeof in);
    in.type = type;
    in.slot = resource_slot(L, type, 3, "vars.set");
    switch (type) {
    case SH_SCRIPT_VAR_CACHED:
        if (!lua_isnil(L, 2)) in.cached = (sh_script_handle)sh_script_check_entity(L, 2, "vars.set");
        break;
    case SH_SCRIPT_VAR_COLOR: {
        int i;
        if (!lua_istable(L, 2)) return sh_script_refuse(L, "vars.set needs a Color with r, g, b and a fields");
        for (i = 0; i < 4; ++i) {
            double component;
            lua_getfield(L, 2, components[i]);
            component = lua_tonumber(L, -1);
            if (lua_type(L, -1) != LUA_TNUMBER || !isfinite(component) || fabs(component) > FLT_MAX)
                return sh_script_refuse(L, "vars.set needs a finite Color component for %s", components[i]);
            in.rgba[i] = (float)component;
            lua_pop(L, 1);
        }
        break;
    }
    case SH_SCRIPT_VAR_PLAYER:
    case SH_SCRIPT_VAR_TEAM:
    case SH_SCRIPT_VAR_PERSIST:
    case SH_SCRIPT_VAR_INTEGER:
        if (lua_isinteger(L, 2)) in.i = (long long)lua_tointeger(L, 2);
        else {
            lua_Number d = lua_type(L, 2) == LUA_TNUMBER ? lua_tonumber(L, 2) : 0.5;
            if (lua_type(L, 2) != LUA_TNUMBER || d != floor(d))
                sh_script_refuse(L, "\"vars.set\": \"%s\" is an Integer variable, so it needs a whole number, got %s",
                                 name, lua_isnoneornil(L, 2) ? "nothing" :
                                 lua_type(L, 2) == LUA_TNUMBER ? luaL_tolstring(L, 2, NULL) : luaL_typename(L, 2));
            if (d < -2147483648.0 || d > 2147483647.0)
                sh_script_refuse(L, "\"vars.set\": \"%s\" is an Integer variable, and %s is too large for it",
                                 name, luaL_tolstring(L, 2, NULL));
            in.i = (long long)d;
        }
        if (in.i < -2147483647LL - 1 || in.i > 2147483647LL)
            sh_script_refuse(L, "\"vars.set\": \"%s\" is an Integer variable, and %s is too large for it", name,
                             luaL_tolstring(L, 2, NULL));
        break;
    case SH_SCRIPT_VAR_NUMBER:
        if (lua_type(L, 2) != LUA_TNUMBER)
            sh_script_refuse(L, "\"vars.set\": \"%s\" is a Number variable, so it needs a number, got %s", name,
                             lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
        in.n = (double)lua_tonumber(L, 2);
        if (in.n != in.n || in.n > 3.4e38 || in.n < -3.4e38)
            sh_script_refuse(L, "\"vars.set\": \"%s\" is a Number variable, and the value given is not a usable number", name);
        break;
    case SH_SCRIPT_VAR_BOOLEAN:
        if (lua_type(L, 2) != LUA_TBOOLEAN)
            sh_script_refuse(L, "\"vars.set\": \"%s\" is a Boolean variable, so it needs true or false, got %s", name,
                             lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
        in.b = lua_toboolean(L, 2);
        break;
    case SH_SCRIPT_VAR_STRING: {
        size_t n = 0;
        const char *s = lua_type(L, 2) == LUA_TSTRING ? lua_tolstring(L, 2, &n) : NULL;
        if (!s)
            sh_script_refuse(L, "\"vars.set\": \"%s\" is a String variable, so it needs text, got %s", name,
                             lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
        if (strlen(s) != n)
            sh_script_refuse(L, "\"vars.set\": \"%s\" is a String variable, and the text given holds a zero byte", name);
        in.s = (char *)s;   /* the script's text, alive for this call */
        break;
    }
    default:
        return sh_script_refuse(L, "\"vars.set\" cannot write \"%s\"", name);
    }
    /* every check is done: from here on nothing raises but memory */
    if (!var_ready(L, type, index, name) || !g_ops.var_set) { lua_pushboolean(L, 0); lua_pushnil(L); return 2; }
    stored = (sh_script_node_value *)calloc(1, sizeof *stored);
    if (!stored) return luaL_error(L, "not enough memory");
    ok = g_ops.var_set(g_ops.context, type, index, &in, stored);
    ok = ok && stored->type == type;
    lua_pushboolean(L, ok);
    if (ok) push_value(L, stored);
    else lua_pushnil(L);
    free(stored->s);
    free(stored);
    return 2;
}

/* Copy the name under the map lock. Lua allocation and user callbacks may
 * re-enter the runtime, so neither is allowed under this lock. */
static int push_change(lua_State *L, int type, int index, int slot)
{
    char *name = NULL;
    int i;
    sh_script_node_value v = {0};
    AcquireSRWLockShared(&g_map_lock);
    for (i = 0; i < g_nvars; ++i)
        if (g_vars[i].type == type && g_vars[i].index == index) { name = _strdup(g_vars[i].name); break; }
    ReleaseSRWLockShared(&g_map_lock);
    lua_pushstring(L, name);
    free(name);
    v.slot = slot < 0 ? 0 : slot;
    if (g_ops.var_get && g_ops.var_get(g_ops.context, type, index, &v)) push_value(L, &v);
    else lua_pushnil(L);
    free(v.s);
    if (slot >= 0) lua_pushinteger(L, slot); else lua_pushnil(L);
    return 3;
}

int sh_snap_push_variable(lua_State *L, void *raw)
{
    const site_snapmap_variable *f = raw;
    return push_change(L, f->p1, f->p2, -1);
}

int sh_snap_push_resource(lua_State *L, void *raw)
{
    const site_snapmap_resource *f = raw;
    return push_change(L, f->p1, f->p2, f->p3);
}

/* ---- custom multi-pin logic node APIs & dispatch ------------------------ */

#define REG_NODE_INPUT_FNS "snapmap-plus.node_input_fns"
#define REG_NODE_INPUT_GC  "snapmap-plus.node_input_gc"
#define MT_NODE_INPUT_GC   "snapmap-plus.node_input_gc_mt"

typedef struct node_input_listener {
    uint32_t   id;
    char      *target;
    char      *pin;
    lua_State *L;
} node_input_listener;

typedef struct cached_prop_entry {
    sh_script_handle handle;
    sh_node_prop_bag bag;
} cached_prop_entry;

static sh_script_logic_node_ops g_ln_ops;
static node_input_listener     *g_in_listeners;
static int                      g_nin_listeners;
static int                      g_cin_listeners;
static uint32_t                 g_next_in_id = 1;
static cached_prop_entry       *g_prop_cache;
static int                      g_nprop_cache;
static int                      g_cprop_cache;

void sh_script_logic_node_set_ops(const sh_script_logic_node_ops *ops)
{
    if (ops) g_ln_ops = *ops;
    else memset(&g_ln_ops, 0, sizeof g_ln_ops);
}

static void prop_cache_clear(void)
{
    int i;
    for (i = 0; i < g_nprop_cache; i++) sh_node_prop_bag_free(&g_prop_cache[i].bag);
    free(g_prop_cache);
    g_prop_cache = NULL;
    g_nprop_cache = g_cprop_cache = 0;
}

static void remove_listeners_for_state(lua_State *L)
{
    int i, w = 0;
    if (!L) return;
    for (i = 0; i < g_nin_listeners; i++) {
        if (g_in_listeners[i].L == L) {
            free(g_in_listeners[i].target);
            free(g_in_listeners[i].pin);
        } else {
            if (w != i) g_in_listeners[w] = g_in_listeners[i];
            w++;
        }
    }
    g_nin_listeners = w;
}

static int node_input_state_gc(lua_State *L)
{
    lua_State *main_L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
    main_L = lua_tothread(L, -1);
    lua_pop(L, 1);
    remove_listeners_for_state(main_L ? main_L : L);
    return 0;
}

static void ensure_node_input_gc(lua_State *L)
{
    if (lua_getfield(L, LUA_REGISTRYINDEX, REG_NODE_INPUT_GC) != LUA_TNIL) {
        lua_pop(L, 1);
        return;
    }
    lua_pop(L, 1);
    lua_newuserdatauv(L, 1, 0);
    if (luaL_newmetatable(L, MT_NODE_INPUT_GC)) {
        lua_pushcfunction(L, node_input_state_gc);
        lua_setfield(L, -2, "__gc");
    }
    lua_setmetatable(L, -2);
    lua_setfield(L, LUA_REGISTRYINDEX, REG_NODE_INPUT_GC);
}

void sh_script_node_reset(void)
{
    int i;
    if (g_ops.reset) g_ops.reset(g_ops.context);
    for (i = 0; i < g_nin_listeners; i++) {
        free(g_in_listeners[i].target);
        free(g_in_listeners[i].pin);
    }
    free(g_in_listeners);
    g_in_listeners = NULL;
    g_nin_listeners = g_cin_listeners = 0;
    g_next_in_id = 1;
    prop_cache_clear();
}

int sh_script_node_input_listener_count(void)
{
    return g_nin_listeners;
}

void sh_script_node_push_props(lua_State *L, const sh_node_prop_bag *bag)
{
    size_t i;
    lua_newtable(L);
    if (!bag) return;
    for (i = 0; i < bag->count; i++) {
        const sh_node_prop_entry *e = &bag->items[i];
        switch (e->kind) {
        case SH_NODE_PROP_INT:
            lua_pushinteger(L, (lua_Integer)e->i);
            break;
        case SH_NODE_PROP_FLOAT:
            lua_pushnumber(L, (lua_Number)e->n);
            break;
        case SH_NODE_PROP_BOOL:
            lua_pushboolean(L, e->b != 0);
            break;
        case SH_NODE_PROP_STRING:
            lua_pushstring(L, e->s ? e->s : "");
            break;
        case SH_NODE_PROP_VEC3:
            lua_newtable(L);
            lua_pushnumber(L, (lua_Number)e->v[0]); lua_setfield(L, -2, "x");
            lua_pushnumber(L, (lua_Number)e->v[1]); lua_setfield(L, -2, "y");
            lua_pushnumber(L, (lua_Number)e->v[2]); lua_setfield(L, -2, "z");
            lua_getfield(L, LUA_REGISTRYINDEX, "snapmap.Vec3");
            lua_setmetatable(L, -2);
            break;
        case SH_NODE_PROP_COLOR:
            lua_newtable(L);
            lua_pushnumber(L, (lua_Number)e->v[0]); lua_setfield(L, -2, "r");
            lua_pushnumber(L, (lua_Number)e->v[1]); lua_setfield(L, -2, "g");
            lua_pushnumber(L, (lua_Number)e->v[2]); lua_setfield(L, -2, "b");
            lua_pushnumber(L, (lua_Number)e->v[3]); lua_setfield(L, -2, "a");
            lua_pushnumber(L, (lua_Number)e->v[0]); lua_rawseti(L, -2, 1);
            lua_pushnumber(L, (lua_Number)e->v[1]); lua_rawseti(L, -2, 2);
            lua_pushnumber(L, (lua_Number)e->v[2]); lua_rawseti(L, -2, 3);
            lua_pushnumber(L, (lua_Number)e->v[3]); lua_rawseti(L, -2, 4);
            break;
        default:
            lua_pushnil(L);
            break;
        }
        lua_setfield(L, -2, e->name);
    }
}

static const sh_node_prop_bag *get_or_build_props(sh_script_handle h,
                                                  const char *parent_decl, size_t parent_len,
                                                  const char *inst_decl, size_t inst_len,
                                                  int uid)
{
    int i;
    cached_prop_entry *slot;
    for (i = 0; i < g_nprop_cache; i++) {
        if (g_prop_cache[i].handle == h) return &g_prop_cache[i].bag;
    }
    if (g_nprop_cache == g_cprop_cache) {
        int nc = g_cprop_cache ? g_cprop_cache * 2 : 16;
        cached_prop_entry *grown = (cached_prop_entry *)realloc(g_prop_cache, (size_t)nc * sizeof *grown);
        if (!grown) return NULL;
        g_prop_cache = grown;
        g_cprop_cache = nc;
    }
    slot = &g_prop_cache[g_nprop_cache++];
    memset(slot, 0, sizeof *slot);
    slot->handle = h;
    if (parent_decl && parent_decl[0])
        sh_script_node_parse_props_decl(parent_decl, parent_len, &slot->bag);
    if (inst_decl && inst_decl[0])
        sh_script_node_parse_props_decl(inst_decl, inst_len, &slot->bag);
    if (uid >= 0)
        custom_node_lookup_uid(uid, NULL, 0, NULL, 0, &slot->bag);
    return &slot->bag;
}

static int l_on_node_input(lua_State *L)
{
    size_t tn = 0, pn = 0;
    const char *target;
    const char *pin;
    char *tdup, *pdup;
    uint32_t id;
    if (sh_script_realm() == SH_API_REALM_CLIENT)
        return 0;
    target = lua_type(L, 1) == LUA_TSTRING ? lua_tolstring(L, 1, &tn) : NULL;
    pin    = lua_type(L, 2) == LUA_TSTRING ? lua_tolstring(L, 2, &pn) : NULL;
    if (!target || !tn)
        return sh_script_refuse(L, "\"on.node_input\" needs a node type or name as its first argument, got %s",
                                lua_isnoneornil(L, 1) ? "nothing" : (target ? "an empty name" : luaL_typename(L, 1)));
    if (!pin || !pn || strlen(pin) != pn)
        return sh_script_refuse(L, "\"on.node_input\" needs an input pin name as its second argument, got %s",
                                lua_isnoneornil(L, 2) ? "nothing" : (pin ? "an empty name" : luaL_typename(L, 2)));
    if (lua_type(L, 3) != LUA_TFUNCTION)
        return sh_script_refuse(L, "\"on.node_input\" needs a handler function as its third argument, got %s",
                                lua_isnoneornil(L, 3) ? "nothing" : luaL_typename(L, 3));

    if (g_nin_listeners == g_cin_listeners) {
        int nc = g_cin_listeners ? g_cin_listeners * 2 : 16;
        node_input_listener *grown = (node_input_listener *)realloc(g_in_listeners, (size_t)nc * sizeof *grown);
        if (!grown) return luaL_error(L, "not enough memory");
        g_in_listeners = grown;
        g_cin_listeners = nc;
    }
    tdup = _strdup(target);
    pdup = _strdup(pin);
    if (!tdup || !pdup) { free(tdup); free(pdup); return luaL_error(L, "not enough memory"); }

    ensure_node_input_gc(L);
    id = g_next_in_id++;
    if (lua_getfield(L, LUA_REGISTRYINDEX, REG_NODE_INPUT_FNS) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, LUA_REGISTRYINDEX, REG_NODE_INPUT_FNS);
    }
    lua_pushvalue(L, 3);
    lua_rawseti(L, -2, (lua_Integer)id);
    lua_pop(L, 1);

    lua_State *main_L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
    main_L = lua_tothread(L, -1);
    lua_pop(L, 1);
    if (!main_L) main_L = L;

    g_in_listeners[g_nin_listeners].id = id;
    g_in_listeners[g_nin_listeners].target = tdup;
    g_in_listeners[g_nin_listeners].pin = pdup;
    g_in_listeners[g_nin_listeners].L = main_L;
    g_nin_listeners++;

    if (g_ln_ops.want_input_hook) g_ln_ops.want_input_hook(g_ln_ops.context);
    return 0;
}

static int l_fire_output(lua_State *L)
{
    sh_script_handle node = (sh_script_handle)sh_script_check_entity(L, 1, "fire_output");
    size_t pn = 0;
    const char *pin = lua_type(L, 2) == LUA_TSTRING ? lua_tolstring(L, 2, &pn) : NULL;
    sh_script_handle act = 0;
    int fired = 0;
    if (!pin || !pn || strlen(pin) != pn)
        return sh_script_refuse(L, "\"fire_output\" needs an output pin name, got %s",
                                lua_isnoneornil(L, 2) ? "nothing" : (pin ? "an empty name" : luaL_typename(L, 2)));
    if (!lua_isnoneornil(L, 3))
        act = (sh_script_handle)sh_script_check_entity(L, 3, "fire_output");
    if (node && g_ln_ops.fire_output)
        fired = g_ln_ops.fire_output(g_ln_ops.context, node, pin, act);
    lua_pushboolean(L, fired != 0);
    return 1;
}

static int l_node_props(lua_State *L)
{
    sh_script_handle node = (sh_script_handle)sh_script_check_entity(L, 1, "node_props");
    const char *pdecl = NULL, *idecl = NULL;
    size_t plen = 0, ilen = 0;
    int uid = -1;
    const sh_node_prop_bag *bag = NULL;
    if (node) {
        if (g_ln_ops.read_decls) {
            if (g_ln_ops.read_decls(g_ln_ops.context, node, &pdecl, &plen, &idecl, &ilen, &uid))
                bag = get_or_build_props(node, pdecl, plen, idecl, ilen, uid);
        } else {
            uid = g_ops.node_uid ? g_ops.node_uid(g_ops.context, node) : -1;
            bag = get_or_build_props(node, NULL, 0, NULL, 0, uid);
        }
    }
    sh_script_node_push_props(L, bag);
    return 1;
}

static int target_matches(const char *pattern, const char *node_type, const char *display_name)
{
    if (!pattern || !pattern[0]) return 0;
    if (!strcmp(pattern, "*")) return 1;
    if (display_name && display_name[0] && !_stricmp(pattern, display_name)) return 1;
    if (node_type && node_type[0]) {
        const char *slash;
        if (!_stricmp(pattern, node_type)) return 1;
        /* Match mod-relative path after "mods/<salt>/" */
        if (!_strnicmp(node_type, "mods/", 5)) {
            slash = strchr(node_type + 5, '/');
            if (slash && slash[1] && !_stricmp(pattern, slash + 1)) return 1;
        }
        /* Match leaf name after last '/' */
        slash = strrchr(node_type, '/');
        if (slash && slash[1] && !_stricmp(pattern, slash + 1)) return 1;
    }
    return 0;
}

typedef struct node_input_call_ctx {
    uint32_t                id;
    sh_script_handle        node;
    sh_script_handle        activator;
    const sh_node_prop_bag *bag;
} node_input_call_ctx;

static int node_input_job(lua_State *L)
{
    node_input_call_ctx *c = (node_input_call_ctx *)lua_touserdata(L, 1);
    if (!c) return 0;
    if (lua_getfield(L, LUA_REGISTRYINDEX, REG_NODE_INPUT_FNS) != LUA_TTABLE) {
        lua_pop(L, 1);
        return 0;
    }
    lua_rawgeti(L, -1, (lua_Integer)c->id);
    lua_remove(L, -2);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        return 0;
    }
    sh_script_push_entity(L, c->node);
    if (c->activator) sh_script_push_entity(L, c->activator);
    else lua_pushnil(L);
    sh_script_node_push_props(L, c->bag);
    lua_call(L, 3, 0);
    return 0;
}

int sh_script_node_dispatch_input(sh_script_handle node, sh_script_handle activator,
                                  const char *node_type, const char *display_name, const char *input_pin,
                                  const char *parent_decl, size_t parent_len,
                                  const char *inst_decl, size_t inst_len)
{
    typedef struct pending_call { uint32_t id; lua_State *L; } pending_call;
    pending_call stack_calls[32];
    pending_call *calls = stack_calls;
    int ncalls = 0, cap = 32, i, invoked = 0;
    int uid = -1;
    const sh_node_prop_bag *bag;
    char nt_buf[160] = { 0 }, disp_buf[160] = { 0 };

    if (!sh_script_on_owner_thread() || !node || !input_pin || !input_pin[0] || !g_nin_listeners) return 0;

    if (g_ops.node_uid) uid = g_ops.node_uid(g_ops.context, node);
    if (uid >= 0) custom_node_lookup_uid(uid, nt_buf, sizeof nt_buf, disp_buf, sizeof disp_buf, NULL);
    if ((!node_type || !node_type[0]) && nt_buf[0]) node_type = nt_buf;
    if ((!display_name || !display_name[0]) && disp_buf[0]) display_name = disp_buf;

    bag = get_or_build_props(node, parent_decl, parent_len, inst_decl, inst_len, uid);

    for (i = 0; i < g_nin_listeners; i++) {
        if (_stricmp(g_in_listeners[i].pin, input_pin)) continue;
        if (!target_matches(g_in_listeners[i].target, node_type, display_name)) continue;
        if (ncalls == cap) {
            int ncap = cap * 2;
            pending_call *grown = (calls == stack_calls)
                ? (pending_call *)malloc((size_t)ncap * sizeof *grown)
                : (pending_call *)realloc(calls, (size_t)ncap * sizeof *grown);
            if (!grown) break;
            if (calls == stack_calls) memcpy(grown, stack_calls, (size_t)ncalls * sizeof *grown);
            calls = grown;
            cap = ncap;
        }
        calls[ncalls].id = g_in_listeners[i].id;
        calls[ncalls].L = g_in_listeners[i].L;
        ncalls++;
    }

    for (i = 0; i < ncalls; i++) {
        node_input_call_ctx ctx;
        ctx.id = calls[i].id;
        ctx.node = node;
        ctx.activator = activator;
        ctx.bag = bag;
        if (sh_script_call_on_state(calls[i].L, node_input_job, &ctx))
            invoked++;
    }
    if (calls != stack_calls) free(calls);
    return invoked;
}

#include "script_api_snapmap_node.gen.h"

int sh_script_node_api_register(void)
{
    static int done;
    if (done) return 1;
    if (!sh_script_api_add_rows(k_api_snapmap_node, K_API_SNAPMAP_NODE_COUNT)) return 0;
    sh_script_api_add_closer(sh_script_node_reset);
    done = 1;
    return 1;
}

/* NodeFireOutput and NodeVarChanged are in src/sdk/sigs/snapmap.json. */

/* Relay DoAction's first 16 bytes, position-independent on both renderers: mov [rsp+8],rbx; push rdi; sub rsp,0x20;
 * mov rbx,rcx; mov rdi,rdx. */
const uint8_t SH_SCRIPT_NODE_RELAY_PROLOGUE[SH_SCRIPT_RELAY_STOLEN] = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x48, 0x8B, 0xFA
};

#ifndef SH_SCRIPT_PURE
#include "../../../backend_log.h"
#include "../../../entity.h"
#include "../../../hook.h"
#include "../../../companion_engine.h"
#include "../../../sdk_logic_node.h"
#include "script_api_snapmap.h"
#include "../../script_api_common.h"

#define ENT_NAME_DATA_OFF     0x388u      /* idEntity: name idStr +0x378, its char data */
#define ENT_TARGETS_DATA_OFF  0x3F0u      /* idEntity: targets idList<idManagedClassPtr<idEntity>> */
#define ENT_TARGETS_COUNT_OFF 0x3F8u
#define ENT_TARGET_STRIDE     0x20u
#define ENT_DECL_OFF          0x6D0u      /* idEntity: idDeclEntityDef* entityDef */
#define DECL_NAME_OFF         0x08u      /* idDecl: atomic name */
#define DECL_TEXT_OFF         0x38u       /* idDecl: char* textSource */
#define DECL_TEXT_LEN_OFF     0x40u       /* idDecl: int textLength */
#define DECL_INHERIT_OFF      0x58u       /* idDeclEntityDef: idAtomicString inherit */
#define GAME_VARS_SLOT        0x720u      /* idGameLocal vtable: the idSnapGameVariables block */
#define GAME_LOGIC_OFF        0x298128u   /* idGameLocal -> SnapMap game; +0x48 the logic manager */
#define LOGIC_MANAGER_OFF     0x48u
#define VARS_INT_OFF          0x138u
#define VARS_INT_BOUNDS_OFF   0x150u
#define VARS_NUM_OFF          0x168u
#define VARS_NUM_BOUNDS_OFF   0x180u
#define VARS_STR_OFF          0x198u
#define VARS_COLOR_OFF        0x1B0u
#define VARS_BOOL_OFF         0x1C8u
#define VARS_PLAYER_OFF       0x1E0u
#define VARS_TEAM_OFF         0x210u
#define VARS_PERSIST_OFF      0x240u
#define VARS_PERSIST_BOUNDS   0x298u
#define VARS_MODEL_OFF        0x7E80u  /* rules entity, variableDataModel */
#define VARS_CACHE_OFF        0xC88u   /* model, cachedEntities */
#define EVENT_VAR_OFF         0xC88u   /* idSnapMapCustomEvent.varInfo */
#define PERSIST_SLOTS         16       /* idStaticList<int,16> */
#define IDSTR_SIZE            0x30u
#define IDSTR_LEN_OFF         0x08u
#define IDSTR_DATA_OFF        0x10u
#define VARS_MAX              100000      /* a larger variable count read from engine memory means the layout is
                                               not the expected one, so nothing is read */

typedef void  (*relay_fn)(void *self, void *activator);
typedef void  (*fire_fn)(void *entity, int event, void *activator);
typedef void  (*listener_fire_fn)(void *listener, void *activator);
typedef void  (*var_changed_fn)(void *logic, int type, int index);
typedef void *(*vars_fn)(void *game);
typedef void  (*idstr_assign_fn)(void *str, const char *text);
typedef void *(*decl_type_fn)(void *reg, const char *name);
typedef void *(*decl_find_fn)(void *mgr, const char *name, unsigned char make_default);

static void           *g_relay_target;
static relay_fn        g_orig_relay;
static void           *g_logic_fire_target;
static relay_fn        g_orig_logic_fire;
static listener_fire_fn g_listener_fire;
static fire_fn         g_fire;
static var_changed_fn  g_var_changed;
static void (*g_resource_changed)(void *logic, int type, int index, int slot);
static void (*g_cache_set)(void *logic, int index, void *entity);
static void (*g_cache_clear)(void *logic, int index);
static void (*g_custom_event)(void *event, void *activator);
static struct {
    void *logic;
    uint8_t *data;
    unsigned mask;
    int32_t original[PERSIST_SLOTS];
} g_persistent;
static idstr_assign_fn g_idstr_assign;
static const uint8_t  *g_decl_anchor;
static decl_type_fn    g_decl_type;
static decl_find_fn    g_decl_find;
static int             g_resolved;
static int             g_commit_failed;
static int             g_lf_commit_failed;
static volatile LONG   g_unrun_logged;   /* a Script node fired while its scripts were not running */
static volatile LONG   g_fault_logged;

static void node_log(const char *fmt, ...)
{
    char *line;
    va_list ap;
    va_start(ap, fmt);
    line = sh_vtextf(fmt, ap);
    va_end(ap);
    if (line) backend_log(line);
    free(line);
}

/* Only access violations are contained; an engine idException must reach
 * the engine's own handler. */
static int av_only(DWORD code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

static int rd_ptr(const void *at, void **out)
{
    __try { *out = *(void *const *)at; return 1; }
    __except (av_only(GetExceptionCode())) { *out = NULL; return 0; }
}

static int rd_u32(const void *at, uint32_t *out)
{
    __try { *out = *(const uint32_t *)at; return 1; }
    __except (av_only(GetExceptionCode())) { *out = 0; return 0; }
}

/* The entity's spawn id, as the handle table records it. */
static uint32_t spawn_id_of(void *entity)
{
    void *gm = sh_entity_gamemgr();
    uint32_t num = 0, id = SH_SCRIPT_SPAWN_ID_NONE;
    if (!gm || !entity || !rd_u32((const uint8_t *)entity + SH_SCRIPT_ENT_NUMBER, &num) ||
        num >= SH_SCRIPT_ENT_NUMBER_WORLD) return SH_SCRIPT_SPAWN_ID_NONE;
    if (!rd_u32((const uint8_t *)gm + SH_SCRIPT_GAME_SPAWN_IDS + (size_t)num * 4, &id)) return SH_SCRIPT_SPAWN_ID_NONE;
    return id;
}

/* The uniqueId at the end of the entity's game name: only the part after its last '_' is copied (at most the ten
 * digits of an int). */
static int entity_uid(void *entity)
{
    char tail[16];
    void *data = NULL;
    size_t i, last = (size_t)-1, k = 0;
    const char *name;
    if (!entity || !rd_ptr((const uint8_t *)entity + ENT_NAME_DATA_OFF, &data) || !data) return -1;
    name = (const char *)data;
    __try {
        for (i = 0; name[i]; i++) if (name[i] == '_') last = i;
        if (last == (size_t)-1) return -1;
        tail[k++] = '_';
        for (i = last + 1; name[i]; i++) {
            if (k + 1 >= sizeof tail) return -1;   /* more digits than an int holds: no uniqueId */
            tail[k++] = name[i];
        }
        tail[k] = 0;
    } __except (av_only(GetExceptionCode())) { return -1; }
    return sh_script_node_uid_from_name(tail);
}

/* 1 when the recorded entityDef chain holds a Script node's name
 * (sh_script_node_in_chain_text). */
static int handle_is_node(sh_script_handle h)
{
    char *names;
    int n = sh_script_handle_names(h, NULL, 0), is;
    if (n <= 0 || !(names = (char *)malloc((size_t)n + 1))) return 0;
    sh_script_handle_names(h, names, (size_t)n + 1);   /* the chain whole */
    is = sh_script_node_in_chain_text(names);
    free(names);
    return is;
}

static void relay_detour(void *self, void *activator)
{
    int mod = -1;
    sh_script_handle node = self ? sh_script_hooks_handle_of(self, &mod) : 0;
    if (node && mod >= 0 && handle_is_node(node)) {
        sh_script_handle act = 0;
        if (activator) {
            uint32_t id = spawn_id_of(activator);
            act = sh_script_handles_find(id, NULL);
            if (!act) act = sh_script_handles_ref(id);
        }
        (void)sh_script_node_post_input(mod, node, act, entity_uid(self));
        return;                                   /* the script decides what the node does */
    }
    if (self) {
        const char *names[9];
        int n = sh_companions_def_chain(self, names, 9);
        if (sh_script_node_in_chain(names, n)) {
            /* A Script node whose scripts are not running here (a client, a stopped mod, or scripts unavailable)
             * does nothing, as its script would not run. */
            if (!InterlockedExchange(&g_unrun_logged, 1))
                node_log("SCRIPTS: a Script node received a signal while its mod's scripts were not running here; "
                         "it did nothing.");
            return;
        }
    }
    g_orig_relay(self, activator);
}

static int op_nodes(void *context, int mod, sh_script_handle *out, int cap)
{
    void *gm = sh_entity_gamemgr();
    int num, n = 0;
    (void)context;
    if (!gm || mod < 0 || !out || cap <= 0) return 0;
    for (num = 0; num < SH_SCRIPT_ENT_NUMBER_WORLD && n < cap; num++) {
        uint32_t id = SH_SCRIPT_SPAWN_ID_NONE;
        sh_script_handle h;
        int m = -1;
        if (!rd_u32((const uint8_t *)gm + SH_SCRIPT_GAME_SPAWN_IDS + (size_t)num * 4, &id)) return n;
        if (id == SH_SCRIPT_SPAWN_ID_NONE || id == SH_SCRIPT_SPAWN_ID_WORLD) continue;
        h = sh_script_handles_find(id, &m);
        /* known, not only live: map_start runs before the first sweep reports the placed nodes */
        if (!h || m != mod || !sh_script_handle_known(h) || !handle_is_node(h)) continue;
        out[n++] = h;
    }
    return n;
}

/* The entity a handle names, through idGameLocal vtable +0x7F8 (script_handles.h); unlike
 * sh_script_handle_entity it also answers before the first sweep reports the entity, as a map_start handler
 * needs. NULL when gone. */
typedef void *(*lookup_fn)(void *gm, const uint32_t *spawn_id);
static void *entity_of(sh_script_handle h)
{
    void *gm = sh_entity_gamemgr(), **vt = NULL, *fn = NULL, *ent = NULL;
    uint32_t id = h ? sh_script_handle_spawn_id(h) : SH_SCRIPT_SPAWN_ID_NONE;
    if (!gm || id == SH_SCRIPT_SPAWN_ID_NONE || !sh_script_handle_known(h)) return NULL;
    if (!rd_ptr(gm, (void **)&vt) || !vt || !rd_ptr((const uint8_t *)vt + SH_SCRIPT_GAME_LOOKUP_SLOT + 8, &fn) || !fn)
        return NULL;
    __try { ent = ((lookup_fn)fn)(gm, &id); }
    __except (av_only(GetExceptionCode())) { ent = NULL; }
    return ent;
}

static int op_node_uid(void *context, sh_script_handle node)
{
    (void)context;
    return entity_uid(entity_of(node));
}

static int op_fire(void *context, sh_script_handle node, sh_script_handle activator)
{
    void *ent = entity_of(node), *act = activator ? entity_of(activator) : NULL;
    (void)context;
    if (!ent || !g_fire) return 0;
    __try { g_fire(ent, SH_SCRIPT_NODE_FIRED, act); }
    __except (av_only(GetExceptionCode())) {
        if (!InterlockedExchange(&g_fault_logged, 1)) node_log("SCRIPTS: firing a Script node's outputs faulted");
        return 0;
    }
    return 1;
}

static void *resolve_target_ref(const uint8_t *ref);

/* The variables block, the logic manager, and the list of `type`. */
static int vars_of(int type, uint8_t **vars, void **logic, uint8_t **data, uint32_t *count)
{
    void *gm = sh_entity_gamemgr(), *game = NULL, **vt = NULL, *fn = NULL;
    size_t off;
    *vars = NULL; *logic = NULL; *data = NULL; *count = 0;
    switch (type) {
    case SH_SCRIPT_VAR_COLOR: off = VARS_COLOR_OFF; break;
    case SH_SCRIPT_VAR_PLAYER: off = VARS_PLAYER_OFF; break;
    case SH_SCRIPT_VAR_TEAM: off = VARS_TEAM_OFF; break;
    case SH_SCRIPT_VAR_CACHED: off = VARS_CACHE_OFF; break;
    case SH_SCRIPT_VAR_PERSIST: off = VARS_PERSIST_OFF; break;
    case SH_SCRIPT_VAR_INTEGER: off = VARS_INT_OFF; break;
    case SH_SCRIPT_VAR_NUMBER:  off = VARS_NUM_OFF; break;
    case SH_SCRIPT_VAR_BOOLEAN: off = VARS_BOOL_OFF; break;
    case SH_SCRIPT_VAR_STRING:  off = VARS_STR_OFF; break;
    default: return 0;
    }
    if (!gm || !rd_ptr((const uint8_t *)gm + GAME_LOGIC_OFF, &game) || !game ||
        !rd_ptr((const uint8_t *)game + LOGIC_MANAGER_OFF, logic) || !*logic) return 0;
    if (!rd_ptr(gm, (void **)&vt) || !vt || !rd_ptr((const uint8_t *)vt + GAME_VARS_SLOT, &fn) || !fn) return 0;
    __try { *vars = (uint8_t *)((vars_fn)fn)(gm); }
    __except (av_only(GetExceptionCode())) { *vars = NULL; }
    if (type == SH_SCRIPT_VAR_CACHED)
        *vars = resolve_target_ref((const uint8_t *)*logic + VARS_MODEL_OFF);
    if (!*vars || !rd_ptr(*vars + off, (void **)data) || !rd_u32(*vars + off + 8, count) ||
        *count > VARS_MAX || (*count && !*data)) return 0;
    if (type == SH_SCRIPT_VAR_PERSIST && *count > PERSIST_SLOTS) return 0;
    return 1;
}

static int op_var_count(void *context, int type)
{
    uint8_t *vars, *data;
    void *logic;
    uint32_t count;
    (void)context;
    return vars_of(type, &vars, &logic, &data, &count) ? (int)count : -1;
}

static int read_value(int type, const uint8_t *data, int index, sh_script_node_value *out)
{
    out->type = type;
    __try {
        switch (type) {
        case SH_SCRIPT_VAR_CACHED: {
            void *ent = resolve_target_ref(data + (size_t)index * ENT_TARGET_STRIDE);
            out->cached = ent ? sh_script_api_handle_of(ent) : 0;
            break;
        }
        case SH_SCRIPT_VAR_COLOR:
            memcpy(out->rgba, data + (size_t)index * sizeof out->rgba, sizeof out->rgba);
            break;
        case SH_SCRIPT_VAR_PLAYER:
        case SH_SCRIPT_VAR_TEAM: {
            int owners = type == SH_SCRIPT_VAR_PLAYER ? 4 : 5;
            if (out->slot < 0 || out->slot >= owners) return 0;
            out->i = ((const int32_t *)data)[index * (owners + 2) + out->slot];
            break;
        }
        case SH_SCRIPT_VAR_PERSIST:
        case SH_SCRIPT_VAR_INTEGER: out->i = ((const int32_t *)data)[index]; break;
        case SH_SCRIPT_VAR_NUMBER:  out->n = ((const float *)data)[index]; break;
        case SH_SCRIPT_VAR_BOOLEAN: out->b = data[index] != 0; break;
        case SH_SCRIPT_VAR_STRING: {
            const uint8_t *str = data + (size_t)index * IDSTR_SIZE;
            uint32_t len = *(const uint32_t *)(str + IDSTR_LEN_OFF);
            const char *text = *(const char *const *)(str + IDSTR_DATA_OFF);
            if (len && !text) return 0;
            out->s = (char *)malloc((size_t)len + 1);   /* the whole text, whatever its length */
            if (!out->s) return 0;
            if (len) memcpy(out->s, text, len);
            out->s[len] = 0;
            break;
        }
        default: return 0;
        }
    } __except (av_only(GetExceptionCode())) { return 0; }
    return 1;
}

static int op_var_get(void *context, int type, int index, sh_script_node_value *out)
{
    uint8_t *vars, *data;
    void *logic;
    uint32_t count;
    (void)context;
    if (!vars_of(type, &vars, &logic, &data, &count) || index < 0 || (uint32_t)index >= count) return 0;
    return read_value(type, data, index, out);
}

static int op_var_set(void *context, int type, int index, const sh_script_node_value *in, sh_script_node_value *stored)
{
    uint8_t *vars, *data, *bounds = NULL;
    void *logic;
    uint32_t count;
    int changed = 0;
    (void)context;
    if (!vars_of(type, &vars, &logic, &data, &count) || index < 0 || (uint32_t)index >= count) return 0;
    if (type == SH_SCRIPT_VAR_STRING && !g_idstr_assign) return 0;
    if (type == SH_SCRIPT_VAR_INTEGER || type == SH_SCRIPT_VAR_NUMBER || type == SH_SCRIPT_VAR_PERSIST) {
        size_t off = type == SH_SCRIPT_VAR_INTEGER ? VARS_INT_BOUNDS_OFF :
                     type == SH_SCRIPT_VAR_NUMBER ? VARS_NUM_BOUNDS_OFF : VARS_PERSIST_BOUNDS;
        uint32_t n;
        if (!rd_ptr(vars + off, (void **)&bounds) || !rd_u32(vars + off + 8, &n) || (uint32_t)index >= n)
            return 0;
    }
    stored->slot = in->slot;
    __try {
        switch (type) {
        case SH_SCRIPT_VAR_CACHED: {
            uint8_t *ref = data + (size_t)index * ENT_TARGET_STRIDE;
            void *before = resolve_target_ref(ref);
            void *after = in->cached ? entity_of(in->cached) : NULL;
            if (!g_cache_set || !g_cache_clear || (in->cached && !after)) return 0;
            if (after) g_cache_set(logic, index, after);
            else g_cache_clear(logic, index);
            changed = before != resolve_target_ref(ref);
            break;
        }
        case SH_SCRIPT_VAR_COLOR: {
            float *slot = (float *)data + index * 4;
            if (memcmp(slot, in->rgba, sizeof in->rgba)) {
                memcpy(slot, in->rgba, sizeof in->rgba);
                changed = 1;
            }
            break;
        }
        case SH_SCRIPT_VAR_PLAYER:
        case SH_SCRIPT_VAR_TEAM: {
            /* value[owners] is followed by the row's own min and max. */
            int owners = type == SH_SCRIPT_VAR_PLAYER ? 4 : 5;
            int32_t *row = (int32_t *)data + index * (owners + 2);
            int32_t v = (int32_t)in->i;
            if (!g_resource_changed || in->slot < 0 || in->slot >= owners) return 0;
            if (v < row[owners]) v = row[owners];
            if (v > row[owners + 1]) v = row[owners + 1];
            if (row[in->slot] != v) {
                row[in->slot] = v;
                g_resource_changed(logic, type, index, in->slot);
            }
            break;
        }
        case SH_SCRIPT_VAR_PERSIST:
        case SH_SCRIPT_VAR_INTEGER: {
            int32_t *slot = (int32_t *)data + index;
            long long v = in->i, lo = LLONG_MIN, hi = LLONG_MAX;
            if (bounds) { lo = ((const int32_t *)bounds)[index * 2]; hi = ((const int32_t *)bounds)[index * 2 + 1]; }
            if (v < lo) v = lo;              /* the stock Operation's order: the minimum, then the maximum */
            if (v > hi) v = hi;
            if (*slot != (int32_t)v) {
                if (type == SH_SCRIPT_VAR_PERSIST) {
                    if (g_persistent.logic != logic || g_persistent.data != data) {
                        g_persistent.logic = logic;
                        g_persistent.data = data;
                        g_persistent.mask = 0;
                    }
                    if (!(g_persistent.mask & (1u << index))) {
                        g_persistent.original[index] = *slot;
                        g_persistent.mask |= 1u << index;
                    }
                }
                *slot = (int32_t)v;
                changed = 1;
            }
            break;
        }
        case SH_SCRIPT_VAR_NUMBER: {
            float *slot = (float *)data + index;
            double v = in->n;
            if (bounds) {
                double lo = ((const float *)bounds)[index * 2], hi = ((const float *)bounds)[index * 2 + 1];
                if (v < lo) v = lo;
                if (v > hi) v = hi;
            }
            if (*slot != (float)v) { *slot = (float)v; changed = 1; }
            break;
        }
        case SH_SCRIPT_VAR_BOOLEAN: {
            uint8_t *slot = data + index;
            uint8_t v = in->b ? 1 : 0;
            if (*slot != v) { *slot = v; changed = 1; }
            break;
        }
        case SH_SCRIPT_VAR_STRING: {
            uint8_t *str = data + (size_t)index * IDSTR_SIZE;
            uint32_t len = *(const uint32_t *)(str + IDSTR_LEN_OFF);
            const char *text = *(const char *const *)(str + IDSTR_DATA_OFF);
            size_t want = strlen(in->s);
            if (len != want || (len && (!text || memcmp(text, in->s, len)))) {
                g_idstr_assign(str, in->s);
                changed = 1;
            }
            break;
        }
        default:
            return 0;
        }
        if (changed && g_var_changed) g_var_changed(logic, type, index);
    } __except (av_only(GetExceptionCode())) {
        if (!InterlockedExchange(&g_fault_logged, 1)) node_log("SCRIPTS: writing a map variable faulted");
        return 0;
    }
    return op_var_get(context, type, index, stored);
}

static void reset_persistent(void *ctx)
{
    uint8_t *vars, *data;
    void *logic;
    uint32_t count, i;
    (void)ctx;
    /* Do not notify scripts or write a replacement map during shutdown. */
    if (g_persistent.mask && vars_of(SH_SCRIPT_VAR_PERSIST, &vars, &logic, &data, &count) &&
        logic == g_persistent.logic && data == g_persistent.data) {
        for (i = 0; i < count; ++i)
            if (g_persistent.mask & (1u << i)) ((int32_t *)data)[i] = g_persistent.original[i];
    }
    memset(&g_persistent, 0, sizeof g_persistent);
}

static int op_player_slot(void *ctx, sh_script_handle player)
{
    void *ent = entity_of(player);
    uint32_t number;
    (void)ctx;
    if (!ent || sh_script_api_kind(ent) != SH_SCRIPT_KIND_PLAYER ||
        !rd_u32((const uint8_t *)ent + SH_SCRIPT_ENT_NUMBER, &number) || number >= 4) return -1;
    return (int)number;
}

static int op_custom_event(void *ctx, int index, sh_script_handle by)
{
    const sh_script_engine *e = sh_script_api_engine();
    void *act = by ? entity_of(by) : NULL;
    int i, count;
    (void)ctx;
    if (!e || !e->resolve || !e->slots || !e->slot_spawn_id || !e->is_class ||
        !g_custom_event || (by && !act)) return 0;
    count = e->slots();
    for (i = 0; i < count; ++i) {
        uint32_t id = e->slot_spawn_id(i), type, var;
        void *ent = id != SH_SCRIPT_SPAWN_ID_NONE ? e->resolve(id) : NULL;
        if (ent && e->is_class(ent, "idSnapMapCustomEvent") == 1 &&
            rd_u32((const uint8_t *)ent + EVENT_VAR_OFF, &type) && type == SH_SCRIPT_VAR_EVENT &&
            rd_u32((const uint8_t *)ent + EVENT_VAR_OFF + 4, &var) && var == (uint32_t)index) {
            /* Fire broadcasts the index to every copy of the event. */
            g_custom_event(ent, act);
            return 1;
        }
    }
    return 0;
}

static const sh_script_node_ops k_engine_ops = {
    NULL, op_nodes, op_node_uid, op_fire, op_var_count, op_var_get, op_var_set,
    op_custom_event, op_player_slot, reset_persistent
};

/* ---- engine-side custom multi-pin logic nodes --------------------------- */

static void *find_entitydef_decl(const char *name)
{
    int32_t disp = 0;
    void *reg = NULL, *mgr = NULL, *decl = NULL;
    if (!name || !name[0] || !g_decl_anchor || !g_decl_type || !g_decl_find) return NULL;
    __try {
        if (memcmp(g_decl_anchor + 0x10, "\x48\x8b\x0d", 3)) return NULL;
        memcpy(&disp, g_decl_anchor + 0x13, 4);
        reg = *(void **)(g_decl_anchor + 0x17 + disp);
        if (!reg) return NULL;
        mgr = g_decl_type(reg, "entityDef");
        if (!mgr) return NULL;
        decl = g_decl_find(mgr, name, 0);
    } __except (av_only(GetExceptionCode())) { decl = NULL; }
    return decl;
}

/* Companion chains deliberately stop outside mods/. Stock palette entities
 * are either the pin decl itself or map instances inheriting it. Match the
 * first stock pin, never a more general action farther up the hierarchy. */
int sh_script_snapmap_matches(void *entity, const char *def)
{
    const char *family = !_strnicmp(def, "snapmaps/action/", 16) ? "snapmaps/action/" : "snapmaps/listener/";
    size_t len = strlen(family);
    void *decl = NULL;
    if (!entity || !rd_ptr((const uint8_t *)entity + ENT_DECL_OFF, &decl)) return 0;
    __try {
        for (int depth = 0; decl && depth < 16; ++depth) {
            const char *name = *(const char *const *)((const uint8_t *)decl + DECL_NAME_OFF);
            const char *parent = *(const char *const *)((const uint8_t *)decl + DECL_INHERIT_OFF);
            if (name && !_strnicmp(name, family, len)) return !_stricmp(name, def);
            if (!parent || !*parent) return 0;
            if (!_strnicmp(parent, family, len)) return !_stricmp(parent, def);
            decl = find_entitydef_decl(parent);
        }
    } __except (av_only(GetExceptionCode())) {}
    return 0;
}

static void read_decl_text_safe(const void *decl, const char **out_text, size_t *out_len)
{
    void *txt = NULL;
    uint32_t n = 0;
    if (out_text) *out_text = NULL;
    if (out_len) *out_len = 0;
    if (!decl) return;
    if (!rd_ptr((const uint8_t *)decl + DECL_TEXT_OFF, &txt) || !txt) return;
    (void)rd_u32((const uint8_t *)decl + DECL_TEXT_LEN_OFF, &n);
    if (out_text) *out_text = (const char *)txt;
    if (out_len) *out_len = (n > 0 && n < 262144u) ? (size_t)n : 0;
}

static void read_entity_decls(void *ent, const char **out_parent, size_t *out_plen,
                              const char **out_inst, size_t *out_ilen)
{
    void *decl = NULL, *inh = NULL, *pdecl = NULL;
    if (out_parent) *out_parent = NULL;
    if (out_plen) *out_plen = 0;
    if (out_inst) *out_inst = NULL;
    if (out_ilen) *out_ilen = 0;
    if (!ent || !rd_ptr((const uint8_t *)ent + ENT_DECL_OFF, &decl) || !decl) return;
    read_decl_text_safe(decl, out_inst, out_ilen);
    if (rd_ptr((const uint8_t *)decl + DECL_INHERIT_OFF, &inh) && inh) {
        pdecl = find_entitydef_decl((const char *)inh);
        if (pdecl) read_decl_text_safe(pdecl, out_parent, out_plen);
    }
}

static int identify_pin_entity(void *ent, int want_output, char *node_type_out, size_t nt_cap,
                               char *pin_out, size_t pn_cap)
{
    const char *names[9];
    int n, i;
    const char *pdecl = NULL, *idecl = NULL;
    size_t plen = 0, ilen = 0;
    if (node_type_out && nt_cap) node_type_out[0] = 0;
    if (pin_out && pn_cap) pin_out[0] = 0;
    if (!ent) return 0;

    n = sh_companions_def_chain(ent, names, 9);
    for (i = 0; i < n; i++) {
        int is_out = 0;
        if (!names[i]) continue;
        if (want_output ? sh_sdk_logic_node_find_output_pin(names[i], node_type_out, nt_cap, pin_out, pn_cap)
                        : sh_sdk_logic_node_find_input_pin(names[i], node_type_out, nt_cap, pin_out, pn_cap))
            return 1;
        if (sh_script_node_parse_pin_path(names[i], node_type_out, nt_cap, pin_out, pn_cap, &is_out) &&
            is_out == want_output)
            return 1;
    }

    read_entity_decls(ent, &pdecl, &plen, &idecl, &ilen);
    for (i = 0; i < 2; i++) {
        const char *txt = (i == 0) ? idecl : pdecl;
        size_t tlen = (i == 0) ? ilen : plen;
        char dir[16] = { 0 }, pn[64] = { 0 }, nt[160] = { 0 };
        if (!txt || !txt[0]) continue;
        if (sh_script_node_decl_key(txt, tlen, "sh_pin_name", pn, sizeof pn) && pn[0]) {
            int is_out = 0;
            if (sh_script_node_decl_key(txt, tlen, "sh_pin_dir", dir, sizeof dir))
                is_out = !_stricmp(dir, "out");
            if (is_out == want_output) {
                (void)sh_script_node_decl_key(txt, tlen, "sh_node_type", nt, sizeof nt);
                copyz(node_type_out, nt_cap, nt);
                copyz(pin_out, pn_cap, pn);
                return 1;
            }
        }
    }
    return 0;
}

static void *resolve_target_ref(const uint8_t *ref)
{
    void *ptr = NULL;
    uint32_t sid = SH_SCRIPT_SPAWN_ID_NONE;
    if (!ref) return NULL;
    if (rd_ptr(ref + 8u, &ptr) && ptr) return ptr;
    if (rd_u32(ref, &sid) && sid != SH_SCRIPT_SPAWN_ID_NONE) {
        sh_script_handle h = sh_script_handles_find(sid, NULL);
        if (!h) h = sh_script_handles_ref(sid);
        if (h) return entity_of(h);
    }
    return NULL;
}

/* Companion lookup stops outside mods/. The player relays and their pins are
 * product declarations, either the entity's own def or its direct parent. */
static int player_relay_decl(void *ent, int action, int hud)
{
    void *decl = NULL;
    if (!ent || !rd_ptr((const uint8_t *)ent + ENT_DECL_OFF, &decl) || !decl) return 0;
    __try {
        const char *name = *(const char *const *)((const uint8_t *)decl + DECL_NAME_OFF);
        const char *parent = *(const char *const *)((const uint8_t *)decl + DECL_INHERIT_OFF);
        if (action) {
            int pin = hud ? sh_player_hud_pin(name) : sh_skin_pin(name);
            return pin ? pin : hud ? sh_player_hud_pin(parent) : sh_skin_pin(parent);
        }
        const char *tile = hud ? SH_HUD_TILE : SH_SKIN_TILE;
        return (name && !_stricmp(name, tile)) || (parent && !_stricmp(parent, tile));
    } __except (av_only(GetExceptionCode())) { return 0; }
}

/* At initial model creation the relay may not yet exist. Never keep
 * a map entity pointer across a spawn or send through a recycled slot. */
static void player_relay_output(int uid, void *player, int hud)
{
    const sh_script_engine *e = sh_script_api_engine();
    if (!e || !e->slots || !e->slot_spawn_id || !e->resolve) return;
    int limit = e->slots();
    for (int i = 0; i < limit; i++) {
        uint32_t id = e->slot_spawn_id(i);
        if (id == SH_SCRIPT_SPAWN_ID_NONE || id == SH_SCRIPT_SPAWN_ID_WORLD) continue;
        void *ent = e->resolve(id);
        if (player_relay_decl(ent, 0, hud) && entity_uid(ent) == uid) {
            sh_script_node_fire_output(ent, 8, player);
            return;
        }
    }
}

void sh_skin_spawn_output(int uid, void *player) { player_relay_output(uid, player, 0); }
void sh_player_hud_output(int uid, void *player) { player_relay_output(uid, player, 1); }

/* These actions share the retail Logic_Fire class. Resolve the
 * receiving relay per wire and forward its original activator exactly once. */
static int player_relay_action(void *pin_ent, void *activator)
{
    int pin = player_relay_decl(pin_ent, 1, 0);
    int hud = !pin;
    if (hud) pin = player_relay_decl(pin_ent, 1, 1);
    if (!pin) return 0;
    void *targets = NULL;
    uint32_t count = 0;
    if (sh_skin_client() || !rd_ptr((const uint8_t *)pin_ent + ENT_TARGETS_DATA_OFF, &targets) ||
        !targets || !rd_u32((const uint8_t *)pin_ent + ENT_TARGETS_COUNT_OFF, &count) || count >= 4096) return 1;
    const sh_script_engine *engine = sh_script_api_engine();
    if (!engine || !engine->resolve) return 1;
    uint32_t *ids = calloc(count, sizeof *ids);
    if (!ids) return 1;
    for (uint32_t i = 0; i < count; i++)
        ids[i] = spawn_id_of(resolve_target_ref((const uint8_t *)targets + i * ENT_TARGET_STRIDE));
    uint32_t act = activator ? spawn_id_of(activator) : SH_SCRIPT_SPAWN_ID_NONE;
    for (uint32_t i = 0; i < count; i++) {
        void *owner = ids[i] != SH_SCRIPT_SPAWN_ID_NONE ? engine->resolve(ids[i]) : NULL;
        if (!owner || !player_relay_decl(owner, 0, hud)) continue;
        void *source = act == SH_SCRIPT_SPAWN_ID_NONE ? NULL : engine->resolve(act);
        if (activator && !source) break;
        sh_node_prop_bag bag = {0};
        const char *key = "default";
        sh_script_node_entity_props(owner, &bag);
        const char *keys[HUD_KINDS] = {0};
        for (size_t k = 0; k < bag.count; k++) {
            if (bag.items[k].kind != SH_NODE_PROP_STRING) continue;
            if (!strcmp(bag.items[k].name, SH_SKIN_FIELD)) key = bag.items[k].s;
            for (int h = 0; hud && h < HUD_KINDS; h++)
                if (!strcmp(bag.items[k].name, hud_fields[h])) keys[h] = bag.items[k].s;
        }
        int applied = hud ? sh_player_hud_input(pin, source, keys) : sh_skin_input(pin, source, key);
#ifdef SH_DIAG
        node_log("Player relay input: pin=%d node=%d player=%d applied=%d", pin, entity_uid(owner),
                 source && sh_script_api_kind(source) == SH_SCRIPT_KIND_PLAYER, applied);
#endif
        sh_node_prop_bag_free(&bag);
        if (applied) sh_script_node_fire_output(owner, 8, source);
    }
    free(ids);
    return 1;
}

static void logic_fire_detour(void *pin_ent, void *activator)
{
    if (pin_ent && sh_script_hooks_on_game_thread() && player_relay_action(pin_ent, activator)) return;
    char node_type[160] = { 0 }, pin_name[64] = { 0 };
    if (pin_ent && sh_script_on_owner_thread() && identify_pin_entity(pin_ent, 0, node_type, sizeof node_type, pin_name, sizeof pin_name)) {
        void *tdata = NULL;
        uint32_t tcount = 0, i;
        sh_script_handle act_h = 0;
        if (activator) {
            uint32_t sid = spawn_id_of(activator);
            act_h = sh_script_handles_find(sid, NULL);
            if (!act_h && sid != SH_SCRIPT_SPAWN_ID_NONE) act_h = sh_script_handles_ref(sid);
        }
        if (rd_ptr((const uint8_t *)pin_ent + ENT_TARGETS_DATA_OFF, &tdata) && tdata &&
            rd_u32((const uint8_t *)pin_ent + ENT_TARGETS_COUNT_OFF, &tcount) && tcount > 0 && tcount < 4096) {
            for (i = 0; i < tcount; i++) {
                void *owner = resolve_target_ref((const uint8_t *)tdata + (size_t)i * ENT_TARGET_STRIDE);
                uint32_t osid;
                sh_script_handle owner_h;
                const char *pdecl = NULL, *idecl = NULL;
                size_t plen = 0, ilen = 0;
                char owner_nt[160] = { 0 };
                if (!owner) continue;
                osid = spawn_id_of(owner);
                owner_h = sh_script_handles_find(osid, NULL);
                if (!owner_h && osid != SH_SCRIPT_SPAWN_ID_NONE) owner_h = sh_script_handles_ref(osid);
                if (!owner_h) continue;
                read_entity_decls(owner, &pdecl, &plen, &idecl, &ilen);
                if (idecl) (void)sh_script_node_decl_key(idecl, ilen, "sh_node_type", owner_nt, sizeof owner_nt);
                if (!owner_nt[0] && pdecl) (void)sh_script_node_decl_key(pdecl, plen, "sh_node_type", owner_nt, sizeof owner_nt);
                (void)sh_script_node_dispatch_input(owner_h, act_h,
                                                    owner_nt[0] ? owner_nt : node_type,
                                                    NULL, pin_name,
                                                    pdecl, plen, idecl, ilen);
            }
        }
        return;
    }
    if (g_orig_logic_fire) g_orig_logic_fire(pin_ent, activator);
}

static int eng_ln_fire_output(void *ctx, sh_script_handle node_h, const char *output_pin, sh_script_handle act_h)
{
    void *ent = entity_of(node_h), *act = act_h ? entity_of(act_h) : NULL;
    void *tdata = NULL;
    uint32_t tcount = 0, i;
    int fired = 0;
    uint32_t *ids, matched = 0;
    (void)ctx;
    const sh_script_engine *e = sh_script_api_engine();
    char def[256];
    int stock = sh_script_snapmap_pin(output_pin, def, sizeof def) && !_strnicmp(def, "snapmaps/listener/", 18);
    if (!ent || !output_pin || !output_pin[0] || !g_listener_fire || (act_h && !act)) return 0;
    if (!rd_ptr((const uint8_t *)ent + ENT_TARGETS_DATA_OFF, &tdata) || !tdata ||
        !rd_u32((const uint8_t *)ent + ENT_TARGETS_COUNT_OFF, &tcount) || tcount == 0 || tcount >= 4096)
        return 0;
    /* A listener may change this wire list or remove another listener.
     * Resolve the matched spawns again after each user callback. */
    if (!e || !e->resolve || !(ids = malloc(tcount * sizeof *ids))) return 0;
    for (i = 0; i < tcount; i++) {
        void *tgt = resolve_target_ref((const uint8_t *)tdata + (size_t)i * ENT_TARGET_STRIDE);
        char nt[160] = { 0 }, pn[64] = { 0 };
        if (!tgt) continue;
        if (!identify_pin_entity(tgt, 1, nt, sizeof nt, pn, sizeof pn) || _stricmp(pn, output_pin)) {
            if (!stock || !e->is_class || e->is_class(tgt, "idSnapMapListener") != 1 ||
                !sh_script_snapmap_matches(tgt, def)) continue;
        }
        ids[matched++] = spawn_id_of(tgt);
    }
    for (i = 0; i < matched; ++i) {
        void *tgt = ids[i] != SH_SCRIPT_SPAWN_ID_NONE ? e->resolve(ids[i]) : NULL;
        if (!tgt) continue;
        if (act_h && !(act = entity_of(act_h))) break;
        __try {
            g_listener_fire(tgt, act);
            fired++;
        } __except (av_only(GetExceptionCode())) {
            if (!InterlockedExchange(&g_fault_logged, 1))
                node_log("SCRIPTS: firing the node's output pin faulted");
        }
    }
    free(ids);
    return fired > 0;
}

static int eng_ln_read_decls(void *ctx, sh_script_handle node_h,
                             const char **out_parent, size_t *out_plen,
                             const char **out_inst, size_t *out_ilen, int *out_uid)
{
    void *ent = entity_of(node_h);
    (void)ctx;
    if (!ent) return 0;
    read_entity_decls(ent, out_parent, out_plen, out_inst, out_ilen);
    if (out_uid) *out_uid = entity_uid(ent);
    return 1;
}

static int commit_logic_fire(void)
{
    void *tramp;
    if (g_orig_logic_fire && hook_is_installed((void *)g_orig_logic_fire)) return 1;
    if (g_lf_commit_failed || !g_logic_fire_target) return 0;
    tramp = hook_prepare(g_logic_fire_target, (void *)logic_fire_detour, SH_SM_LOGIC_FIRE_STOLEN);
    if (!tramp) {
        node_log("SCRIPTS: Logic_Fire::DoAction hook could not be prepared (%s).", hook_last_failure());
        g_lf_commit_failed = 1;
        return 0;
    }
    g_orig_logic_fire = (relay_fn)tramp;
    if (hook_commit(tramp) != B2_PATCH_OK) {
        if (hook_unpatch(tramp)) g_orig_logic_fire = NULL;
        node_log("SCRIPTS: Logic_Fire::DoAction hook could not be installed.");
        g_lf_commit_failed = 1;
        return 0;
    }
    node_log("SCRIPTS: Logic_Fire::DoAction multi-pin hook installed at %p", g_logic_fire_target);
    return 1;
}

static void eng_ln_want_input_hook(void *ctx)
{
    (void)ctx;
    (void)commit_logic_fire();
}

static const sh_script_logic_node_ops k_engine_ln_ops = {
    NULL, eng_ln_fire_output, eng_ln_read_decls, eng_ln_want_input_hook
};

static int relay_prologue_ok(void)
{
    __try { return g_relay_target && !memcmp(g_relay_target, SH_SCRIPT_NODE_RELAY_PROLOGUE, sizeof SH_SCRIPT_NODE_RELAY_PROLOGUE); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static int commit_relay(void)
{
    void *tramp;
    if (g_orig_relay && hook_is_installed((void *)g_orig_relay)) return 1;
    if (g_commit_failed) return 0;
    if (!relay_prologue_ok()) {
        node_log("Script nodes are unavailable: the game's Relay function is not the expected one (another tool may "
                 "have changed it).");
        g_commit_failed = 1;
        return 0;
    }
    tramp = hook_prepare(g_relay_target, (void *)relay_detour, SH_SCRIPT_RELAY_STOLEN);
    if (!tramp) {
        node_log("Script nodes are unavailable: the Relay hook could not be prepared (%s).", hook_last_failure());
        g_commit_failed = 1;
        return 0;
    }
    g_orig_relay = (relay_fn)tramp;
    if (hook_commit(tramp) != B2_PATCH_OK) {
        if (hook_unpatch(tramp)) g_orig_relay = NULL;
        node_log("Script nodes are unavailable: the Relay hook could not be installed.");
        g_commit_failed = 1;
        return 0;
    }
    node_log("SCRIPTS: Script node hook installed at %p", g_relay_target);
    return 1;
}

void sh_script_node_play_begin_ex(const char *json, size_t len, int install_hooks)
{
    char err[160];
    if (!json) {
        sh_script_node_map_clear();
        if (install_hooks) {
            node_log("SCRIPTS: the played map could not be written, so its Script nodes have no names and its variables "
                     "cannot be named this Play.");
        }
    } else if (!sh_script_node_map_load(json, len, err, sizeof err)) {
        node_log("SCRIPTS: the played map's Script nodes and variables could not be read: %s.", err);
    }
    if (!install_hooks || !g_resolved) return;
    (void)commit_relay();
    (void)commit_logic_fire();
}

void sh_script_node_play_begin(const char *json, size_t len)
{
    sh_script_node_play_begin_ex(json, len, 1);
}

int sh_script_node_entity_props(void *entity, sh_node_prop_bag *out)
{
    const char *pdecl = NULL, *idecl = NULL;
    size_t plen = 0, ilen = 0;
    int uid;
    if (!entity || !out) return 0;
    memset(out, 0, sizeof *out);
    read_entity_decls(entity, &pdecl, &plen, &idecl, &ilen);
    if (pdecl && plen) (void)sh_script_node_parse_props_decl(pdecl, plen, out);
    if (idecl && ilen) (void)sh_script_node_parse_props_decl(idecl, ilen, out);
    uid = entity_uid(entity);
    if (uid >= 0) (void)custom_node_lookup_uid(uid, NULL, 0, NULL, 0, out);
    return out->count > 0 ? 1 : 0;
}

int sh_script_node_fire_output(void *ent, int event, void *activator)
{
    if (!ent || !g_fire) return 0;
    __try { g_fire(ent, event, activator); }
    __except (av_only(GetExceptionCode())) { return 0; }
    return 1;
}

void *sh_script_node_fire_address(void)
{
    return (void *)g_fire;
}

int sh_script_node_idstr_assign(void *str, const char *text)
{
    int ok = 1;
    if (!g_idstr_assign || !str || !text) return 0;
    __try { g_idstr_assign(str, text); } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    return ok;
}

int sh_script_node_install(const sig_result *results, size_t count, const uint8_t *module_base)
{
    static const sh_sig_id k_sig[] = { SH_SIG_NodeFireOutput, SH_SIG_NodeVarChanged };
    typedef char k_sig_matches_enum[sizeof k_sig / sizeof k_sig[0] == SH_SCRIPT_NODE_SIG_COUNT ? 1 : -1];
    sig_result r;
    int i;
    if (g_resolved) return 1;
    if (!module_base) return 0;
    if (sh_sig_resolve_id(module_base, SH_SIG_ScriptRelayDoAction, &r) != SIG_OK) {
        node_log("Script nodes are unavailable in this session: the game function they need (%s) was not found in "
                 "this executable.", sh_sig_name(SH_SIG_ScriptRelayDoAction));
        return 0;
    }
    g_relay_target = (void *)r.addr;
    for (i = 0; i < SH_SCRIPT_NODE_SIG_COUNT; i++) {
        if (sh_sig_resolve_id(module_base, k_sig[i], &r) != SIG_OK) {
            node_log("Script nodes are unavailable in this session: the game function they need (%s) was not found "
                     "in this executable.", sh_sig_name(k_sig[i]));
            return 0;
        }
        if (i == SH_SCRIPT_NODE_SIG_FIRE_OUTPUT) g_fire = (fire_fn)r.addr;
        else g_var_changed = (var_changed_fn)r.addr;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_NodeResourceChanged, &r) == SIG_OK)
        g_resource_changed = (void (*)(void *, int, int, int))r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_NodeCustomEventFire, &r) == SIG_OK)
        g_custom_event = (void (*)(void *, void *))r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_NodeCachedEntitySet, &r) == SIG_OK)
        g_cache_set = (void (*)(void *, int, void *))r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_NodeCachedEntityClearCall, &r) == SIG_OK) {
        const uint8_t *call = (const uint8_t *)r.addr;
        int32_t disp;
        memcpy(&disp, call + 1, sizeof disp);
        g_cache_clear = (void (*)(void *, int))(call + 5 + disp);
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_LogicFireDoAction, &r) == SIG_OK)
        g_logic_fire_target = (void *)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_ListenerSimpleFire, &r) == SIG_OK)
        g_listener_fire = (listener_fire_fn)r.addr;
    g_decl_anchor = (const uint8_t *)sig_pointer(results, count, "DeclRegistryAnchor");
    g_decl_type   = (decl_type_fn)sig_pointer(results, count, "DeclTypeByName");
    g_decl_find   = (decl_find_fn)sig_pointer(results, count, "DeclFind");
    g_idstr_assign = (idstr_assign_fn)sig_addr_by_name(results, count, "IdStrAssignCStr");
    if (!relay_prologue_ok()) {
        node_log("Script nodes are unavailable in this session: the game's Relay function is not the expected one "
                 "(another tool may have changed it).");
        return 0;
    }
    if (!sh_script_node_api_register()) {
        node_log("Script nodes are unavailable in this session: the script API table is full.");
        return 0;
    }
    sh_script_node_set_ops(&k_engine_ops);
    sh_script_logic_node_set_ops(&k_engine_ln_ops);
    g_resolved = 1;
    backend_log(g_idstr_assign ? "SCRIPTS: Script nodes resolved; the Relay hook is installed at the first Play with scripts"
                               : "SCRIPTS: Script nodes resolved; String variables cannot be written in this session");
    return 1;
}
#endif /* SH_SCRIPT_PURE */
