/* script_api_snapmap_node.c -- see script_node.h. */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>
#include "../../../../common/text.h"
#include "script_node.h"
#include "../../script_runtime.h"
#include "../../script_hooks.h"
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
        return sh_script_refuse(L, "\"fire\" is called on a Script node, as node(\"name\"):fire(); it was called on %s",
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
        lua_pushfstring(L, "node(\"%s\"):fire() found no Script node of %s named \"%s\" in this map, so nothing fired. "
                           "Place a Script node from %s and name it \"%s\".",
                        self->name, sh_script_mod_name(L), self->name, sh_script_mod_name(L), self->name);
        warn_once(L, REG_MISSED, lua_tostring(L, top + 1), lua_tostring(L, top + 2));
        lua_settop(L, top);
    }
    lua_pushinteger(L, fired);
    return 1;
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
    return sh_script_refuse(L, "a Script node from node(\"name\") cannot be changed; keep your own values in a table");
}

int sh_script_node_lua_node(lua_State *L)
{
    size_t n = 0;
    const char *name = check_node_name(L, 1, "node", &n);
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
    found = sh_script_node_var_find(s, type, index, &other);
    if (found == 0)
        sh_script_refuse(L, "\"%s\": this map has no Integer, Number, Boolean or String variable named \"%s\"; "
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

static void push_value(lua_State *L, const sh_script_node_value *v)
{
    switch (v->type) {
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
    name = check_var(L, "vars.get", &type, &index);
    if (!var_ready(L, type, index, name) || !g_ops.var_get) { lua_pushnil(L); return 1; }
    v = (sh_script_node_value *)calloc(1, sizeof *v);
    if (!v) return luaL_error(L, "not enough memory");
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
    switch (type) {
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
    if (!var_ready(L, type, index, name) || !g_ops.var_set) { lua_pushnil(L); return 1; }
    stored = (sh_script_node_value *)calloc(1, sizeof *stored);
    if (!stored) return luaL_error(L, "not enough memory");
    ok = g_ops.var_set(g_ops.context, type, index, &in, stored);
    if (ok && stored->type == type) push_value(L, stored);
    else lua_pushnil(L);
    free(stored->s);
    free(stored);
    return 1;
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

static void push_prop_bag(lua_State *L, const sh_node_prop_bag *bag)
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
    if (!pin || !pn)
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
    if (!pin || !pn)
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
    push_prop_bag(L, bag);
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
    push_prop_bag(L, c->bag);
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

    if (!node || !input_pin || !input_pin[0] || !g_nin_listeners) return 0;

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

/* Build 13954591; each pattern is the only match in each executable (tests/script_node_test.c):
 *   NodeFireOutput  VK 0x140A09AD0  GL 0x140A08CC0  FireOutput(entity, event, activator)
 *   NodeVarChanged  VK 0x140891C60  GL 0x140890BA0  the logic manager's variable-changed(manager, type, index) */
const sig_entry SH_SCRIPT_NODE_SIGNATURES[] = {
    { "NodeFireOutput",
      "4C 89 44 24 18 89 54 24 10 48 83 EC 28 4C 8D 44 24 40 48 8D 54 24 38 E8 ?? ?? ?? ?? 48 83 C4 28 C3",
      0xA09AD0u, 0xA08CC0u },
    { "NodeVarChanged",
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8D 99 80 7E 00 00 8B F2 8B 03 48 8D 53 04 41 8B F8 "
      "3B 02 75 1B 3D FE FF FF 01 74 1C 48 83 7B 08 00 75 15 48 83 3D ?? ?? ?? ?? 00 74 0B 48 8B D3 48 8B CB "
      "E8 ?? ?? ?? ?? 48 8B 4B 08 44 8B C7 8B D6",
      0x891C60u, 0x890BA0u },
    { NULL, NULL, 0, 0 }
};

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

#define ENT_NAME_DATA_OFF     0x388u      /* idEntity: name idStr +0x378, its char data */
#define ENT_TARGETS_DATA_OFF  0x3F0u      /* idEntity: targets idList<idManagedClassPtr<idEntity>> */
#define ENT_TARGETS_COUNT_OFF 0x3F8u
#define ENT_TARGET_STRIDE     0x20u
#define ENT_DECL_OFF          0x6D0u      /* idEntity: idDeclEntityDef* entityDef */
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
#define VARS_BOOL_OFF         0x1C8u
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

/* The variables block, the logic manager, and the list of `type`. */
static int vars_of(int type, uint8_t **vars, void **logic, uint8_t **data, uint32_t *count)
{
    void *gm = sh_entity_gamemgr(), *game = NULL, **vt = NULL, *fn = NULL;
    size_t off;
    *vars = NULL; *logic = NULL; *data = NULL; *count = 0;
    switch (type) {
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
    if (!*vars || !rd_ptr(*vars + off, (void **)data) || !rd_u32(*vars + off + 8, count) ||
        *count > VARS_MAX || (*count && !*data)) return 0;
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
    if ((type == SH_SCRIPT_VAR_INTEGER || type == SH_SCRIPT_VAR_NUMBER) &&
        !rd_ptr(vars + (type == SH_SCRIPT_VAR_INTEGER ? VARS_INT_BOUNDS_OFF : VARS_NUM_BOUNDS_OFF), (void **)&bounds))
        return 0;
    __try {
        switch (type) {
        case SH_SCRIPT_VAR_INTEGER: {
            int32_t *slot = (int32_t *)data + index;
            long long v = in->i, lo = LLONG_MIN, hi = LLONG_MAX;
            if (bounds) { lo = ((const int32_t *)bounds)[index * 2]; hi = ((const int32_t *)bounds)[index * 2 + 1]; }
            if (v < lo) v = lo;              /* the stock Operation's order: the minimum, then the maximum */
            if (v > hi) v = hi;
            if (*slot != (int32_t)v) { *slot = (int32_t)v; changed = 1; }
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
    return read_value(type, data, index, stored);
}

static const sh_script_node_ops k_engine_ops = {
    NULL, op_nodes, op_node_uid, op_fire, op_var_count, op_var_get, op_var_set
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

static void logic_fire_detour(void *pin_ent, void *activator)
{
    char node_type[160] = { 0 }, pin_name[64] = { 0 };
    if (pin_ent && identify_pin_entity(pin_ent, 0, node_type, sizeof node_type, pin_name, sizeof pin_name)) {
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
    (void)ctx;
    if (!ent || !output_pin || !output_pin[0] || !g_listener_fire) return 0;
    if (!rd_ptr((const uint8_t *)ent + ENT_TARGETS_DATA_OFF, &tdata) || !tdata ||
        !rd_u32((const uint8_t *)ent + ENT_TARGETS_COUNT_OFF, &tcount) || tcount == 0 || tcount >= 4096)
        return 0;
    for (i = 0; i < tcount; i++) {
        void *tgt = resolve_target_ref((const uint8_t *)tdata + (size_t)i * ENT_TARGET_STRIDE);
        char nt[160] = { 0 }, pn[64] = { 0 };
        if (!tgt) continue;
        if (!identify_pin_entity(tgt, 1, nt, sizeof nt, pn, sizeof pn)) continue;
        if (_stricmp(pn, output_pin)) continue;
        __try {
            g_listener_fire(tgt, act);
            fired++;
        } __except (av_only(GetExceptionCode())) {
            if (!InterlockedExchange(&g_fault_logged, 1))
                node_log("SCRIPTS: firing a custom logic node's output pin faulted");
        }
    }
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
    sig_result r;
    int i;
    if (g_resolved) return 1;
    if (!module_base) return 0;
    if (sig_resolve_one(module_base, &SH_SCRIPT_SIGNATURES[SH_SCRIPT_SIG_RELAY_DOACTION], &r) != SIG_OK) {
        node_log("Script nodes are unavailable in this session: the game function they need (%s) was not found in "
                 "this executable.", SH_SCRIPT_SIGNATURES[SH_SCRIPT_SIG_RELAY_DOACTION].name);
        return 0;
    }
    g_relay_target = (void *)r.addr;
    for (i = 0; i < SH_SCRIPT_NODE_SIG_COUNT; i++) {
        if (sig_resolve_one(module_base, &SH_SCRIPT_NODE_SIGNATURES[i], &r) != SIG_OK) {
            node_log("Script nodes are unavailable in this session: the game function they need (%s) was not found "
                     "in this executable.", SH_SCRIPT_NODE_SIGNATURES[i].name);
            return 0;
        }
        if (i == SH_SCRIPT_NODE_SIG_FIRE_OUTPUT) g_fire = (fire_fn)r.addr;
        else g_var_changed = (var_changed_fn)r.addr;
    }
    if (sig_resolve_one(module_base, &SH_SNAPMAP_SIGNATURES[SH_SM_SIG_LOGIC_FIRE_DOACTION], &r) == SIG_OK)
        g_logic_fire_target = (void *)r.addr;
    if (sig_resolve_one(module_base, &SH_SNAPMAP_SIGNATURES[SH_SM_SIG_LISTENER_FIRE], &r) == SIG_OK)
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
