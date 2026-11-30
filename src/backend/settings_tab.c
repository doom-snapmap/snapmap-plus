/* Snapmap+ tab of the native Settings / Properties panel (build 13954591). Populate(panel, category) VK 0x1282db0
 * builds only categories 0 and 1 and its shared tail divides by the row count (FUN 0x1284810), so rows are injected
 * after the panel clear call (VK 0x1282e23). The count 2 is compiled into the category cycle (VK 0x118f2d0), notch
 * select (VK 0x118f360) and Populate's notch loops; the SWF has 17 notch sprites (VK 0x127ecb0). Apply / Reset copy
 * the whole profile controller (editor+0x204d8), so map-owned drafts are committed here. The panel has no label-only
 * row: native Populate adds one title (RenderAddTitle VK 0x12807b0, GL 0x127fd60) before the rows, so the tab adds one. */
#include "settings_tab.h"
#include "config_json.h"
#include "../common/text.h"
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int st_is_ws(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static void st_trim(const char *s, size_t len, const char **out_p, size_t *out_n)
{
    size_t a = 0, b = len;
    while (a < b && st_is_ws(s[a])) ++a;
    while (b > a && st_is_ws(s[b - 1])) --b;
    *out_p = s + a;
    *out_n = b - a;
}

static int st_parse_int64(const char *s, size_t n, long long *out)
{
    char buf[64], *end = NULL;
    size_t i;
    long long v;
    if (!s || !n || n >= sizeof buf) return 0;
    i = 0;
    if (s[i] == '-') ++i;
    if (i >= n) return 0;
    for (; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') return 0;
    }
    memcpy(buf, s, n);
    buf[n] = 0;
    errno = 0;
    v = strtoll(buf, &end, 10);
    if (errno == ERANGE || !end || *end != 0) return 0;
    if (out) *out = v;
    return 1;
}

static int st_parse_double(const char *s, size_t n, double *out)
{
    char buf[128], *end = NULL;
    double v;
    sh_json_kind kind;
    if (!s || !n || n >= sizeof buf) return 0;
    if (!sh_json_validate(s, n, 2, &kind) || kind != SH_JSON_NUMBER) return 0;
    memcpy(buf, s, n);
    buf[n] = 0;
    errno = 0;
    v = strtod(buf, &end);
    if (errno == ERANGE || !end || *end != 0 || !isfinite(v)) return 0;
    if (v == 0.0) v = 0.0;
    if (out) *out = v;
    return 1;
}

static char *st_decode_json_string(const char *s, size_t n)
{
    char *out;
    size_t decoded = 0;
    if (!s || n < 2 || s[0] != '"') return NULL;
    out = (char *)malloc(n + 1);
    if (!out) return NULL;
    if (!sh_json_decode_string(s, n, out, n + 1, &decoded) || strlen(out) != decoded) {
        free(out);
        return NULL;
    }
    return out;
}

static void st_append_double(sh_text_buf *b, double v)
{
    char buf[64];
    int len;
    if (!isfinite(v)) v = 0.0;
    if (v == 0.0) v = 0.0;
    len = _snprintf_s(buf, sizeof buf, _TRUNCATE, "%.12g", v);
    if (len < 0) { b->oom = 1; return; }
    sh_text_append(b, buf, (size_t)len);
}

int sh_setting_type_parse(const char *name, sh_setting_type *out)
{
    sh_setting_type t;
    if (!name || !*name) return 0;
    if (!strcmp(name, "bool") || !strcmp(name, "boolean")) t = SH_SETTING_BOOL;
    else if (!strcmp(name, "int") || !strcmp(name, "integer")) t = SH_SETTING_INT;
    else if (!strcmp(name, "float") || !strcmp(name, "number")) t = SH_SETTING_FLOAT;
    else if (!strcmp(name, "string")) t = SH_SETTING_STRING;
    else if (!strcmp(name, "enum")) t = SH_SETTING_ENUM;
    else if (!strcmp(name, "vec3")) t = SH_SETTING_VEC3;
    else if (!strcmp(name, "color")) t = SH_SETTING_COLOR;
    else if (!strcmp(name, "decl") || !strcmp(name, "asset")) t = SH_SETTING_DECL;
    else return 0;
    if (out) *out = t;
    return 1;
}

const char *sh_setting_type_name(sh_setting_type type)
{
    switch (type) {
    case SH_SETTING_BOOL:   return "bool";
    case SH_SETTING_INT:    return "int";
    case SH_SETTING_FLOAT:  return "float";
    case SH_SETTING_STRING: return "string";
    case SH_SETTING_ENUM:   return "enum";
    case SH_SETTING_VEC3:   return "vec3";
    case SH_SETTING_COLOR:  return "color";
    case SH_SETTING_DECL:   return "decl";
    default:                return "bool";
    }
}

void sh_setting_value_init(sh_setting_value *v, sh_setting_type type)
{
    if (!v) return;
    memset(v, 0, sizeof *v);
    v->type = type;
    if (type == SH_SETTING_COLOR) {
        v->col.r = 1.0;
        v->col.g = 1.0;
        v->col.b = 1.0;
        v->col.a = 1.0;
    }
}

void sh_setting_value_free(sh_setting_value *v)
{
    if (!v) return;
    free(v->s);
    v->s = NULL;
}

int sh_setting_value_copy(sh_setting_value *dst, const sh_setting_value *src)
{
    if (!dst || !src) return 0;
    sh_setting_value tmp = *src;
    tmp.s = NULL;
    if (src->s) {
        tmp.s = sh_text(src->s);
        if (!tmp.s) return 0;
    }
    sh_setting_value_free(dst);
    *dst = tmp;
    return 1;
}

int sh_setting_value_equal(const sh_setting_value *a, const sh_setting_value *b)
{
    if (!a || !b || a->type != b->type) return 0;
    switch (a->type) {
    case SH_SETTING_BOOL:
        return (a->b != 0) == (b->b != 0);
    case SH_SETTING_INT:
        return a->i == b->i;
    case SH_SETTING_FLOAT:
        return fabs(a->f - b->f) <= 1e-9;
    case SH_SETTING_STRING:
    case SH_SETTING_ENUM:
    case SH_SETTING_DECL: {
        const char *sa = a->s ? a->s : "";
        const char *sb = b->s ? b->s : "";
        return strcmp(sa, sb) == 0;
    }
    case SH_SETTING_VEC3:
        return fabs(a->v3.x - b->v3.x) <= 1e-9 &&
               fabs(a->v3.y - b->v3.y) <= 1e-9 &&
               fabs(a->v3.z - b->v3.z) <= 1e-9;
    case SH_SETTING_COLOR:
        return fabs(a->col.r - b->col.r) <= 1e-9 &&
               fabs(a->col.g - b->col.g) <= 1e-9 &&
               fabs(a->col.b - b->col.b) <= 1e-9 &&
               fabs(a->col.a - b->col.a) <= 1e-9;
    default:
        return 0;
    }
}

int sh_setting_value_clamp(sh_setting_value *v, const sh_setting_range *range)
{
    if (!v) return 0;
    if (v->type == SH_SETTING_INT && range) {
        if (range->has_min && isfinite(range->min)) {
            long long lo = (long long)ceil(range->min);
            if (v->i < lo) v->i = lo;
        }
        if (range->has_max && isfinite(range->max)) {
            long long hi = (long long)floor(range->max);
            if (v->i > hi) v->i = hi;
        }
        return 1;
    }
    if (v->type == SH_SETTING_FLOAT) {
        if (!isfinite(v->f)) return 0;
        if (range) {
            if (range->has_min && isfinite(range->min) && v->f < range->min) v->f = range->min;
            if (range->has_max && isfinite(range->max) && v->f > range->max) v->f = range->max;
        }
        if (v->f == 0.0) v->f = 0.0;
        return 1;
    }
    if (v->type == SH_SETTING_VEC3) {
        if (!isfinite(v->v3.x) || !isfinite(v->v3.y) || !isfinite(v->v3.z)) return 0;
        return 1;
    }
    if (v->type == SH_SETTING_COLOR) {
        double *ch[4] = {&v->col.r, &v->col.g, &v->col.b, &v->col.a};
        int k;
        for (k = 0; k < 4; ++k) {
            if (!isfinite(*ch[k])) return 0;
            if (*ch[k] < 0.0) *ch[k] = 0.0;
            if (*ch[k] > 1.0) *ch[k] = 1.0;
        }
        return 1;
    }
    return 1;
}

static int st_option_matches(const char *s, const sh_setting_option *options, size_t count)
{
    size_t i;
    if (!options || !count) return 1;
    for (i = 0; i < count; ++i) {
        if (options[i].value && strcmp(options[i].value, s) == 0) return 1;
    }
    return 0;
}

int sh_setting_value_parse_json(sh_setting_type type, const char *json, size_t len,
                                const sh_setting_range *range,
                                const sh_setting_option *options, size_t option_count,
                                sh_setting_value *out)
{
    const char *p;
    size_t n;
    sh_setting_value v;
    if (!json || !out) return 0;
    st_trim(json, len, &p, &n);
    if (!n) return 0;
    sh_setting_value_init(&v, type);

    switch (type) {
    case SH_SETTING_BOOL:
        if (n == 4 && !memcmp(p, "true", 4)) v.b = 1;
        else if (n == 5 && !memcmp(p, "false", 5)) v.b = 0;
        else return 0;
        break;
    case SH_SETTING_INT:
        if (!st_parse_int64(p, n, &v.i)) return 0;
        if (range) {
            if (range->has_min && (double)v.i < range->min) return 0;
            if (range->has_max && (double)v.i > range->max) return 0;
        }
        break;
    case SH_SETTING_FLOAT:
        if (!st_parse_double(p, n, &v.f)) return 0;
        if (range) {
            if (range->has_min && v.f < range->min) return 0;
            if (range->has_max && v.f > range->max) return 0;
        }
        break;
    case SH_SETTING_STRING:
    case SH_SETTING_DECL:
        v.s = st_decode_json_string(p, n);
        if (!v.s) return 0;
        break;
    case SH_SETTING_ENUM:
        v.s = st_decode_json_string(p, n);
        if (!v.s) return 0;
        if (!st_option_matches(v.s, options, option_count)) {
            sh_setting_value_free(&v);
            return 0;
        }
        break;
    case SH_SETTING_VEC3: {
        sh_json_object obj = {0};
        const char *sx, *sy, *sz;
        size_t i;
        int ok = 0;
        if (!sh_json_parse_object(p, n, 4, &obj)) return 0;
        for (i = 0; i < obj.count; ++i) {
            const char *k = obj.members[i].key;
            if (strcmp(k, "x") && strcmp(k, "y") && strcmp(k, "z")) goto vec3_done;
        }
        sx = sh_json_object_get(&obj, "x");
        sy = sh_json_object_get(&obj, "y");
        sz = sh_json_object_get(&obj, "z");
        if (!sx || !sy || !sz) goto vec3_done;
        if (!st_parse_double(sx, strlen(sx), &v.v3.x) ||
            !st_parse_double(sy, strlen(sy), &v.v3.y) ||
            !st_parse_double(sz, strlen(sz), &v.v3.z)) goto vec3_done;
        ok = 1;
vec3_done:
        sh_json_object_free(&obj);
        if (!ok) return 0;
        break;
    }
    case SH_SETTING_COLOR: {
        sh_json_object obj = {0};
        const char *sr, *sg, *sb, *sa;
        size_t i;
        int ok = 0;
        if (!sh_json_parse_object(p, n, 4, &obj)) return 0;
        for (i = 0; i < obj.count; ++i) {
            const char *k = obj.members[i].key;
            if (strcmp(k, "r") && strcmp(k, "g") && strcmp(k, "b") && strcmp(k, "a")) goto color_done;
        }
        sr = sh_json_object_get(&obj, "r");
        sg = sh_json_object_get(&obj, "g");
        sb = sh_json_object_get(&obj, "b");
        sa = sh_json_object_get(&obj, "a");
        if (!sr || !sg || !sb) goto color_done;
        if (!st_parse_double(sr, strlen(sr), &v.col.r) ||
            !st_parse_double(sg, strlen(sg), &v.col.g) ||
            !st_parse_double(sb, strlen(sb), &v.col.b)) goto color_done;
        if (sa) {
            if (!st_parse_double(sa, strlen(sa), &v.col.a)) goto color_done;
        } else {
            v.col.a = 1.0;
        }
        if (v.col.r < 0.0 || v.col.r > 1.0 || v.col.g < 0.0 || v.col.g > 1.0 ||
            v.col.b < 0.0 || v.col.b > 1.0 || v.col.a < 0.0 || v.col.a > 1.0) goto color_done;
        ok = 1;
color_done:
        sh_json_object_free(&obj);
        if (!ok) return 0;
        break;
    }
    default:
        return 0;
    }

    sh_setting_value_free(out);
    *out = v;
    return 1;
}

char *sh_setting_value_to_json(const sh_setting_value *v, size_t *out_len)
{
    sh_text_buf b = {0};
    char num[64];
    int len;
    if (out_len) *out_len = 0;
    if (!v) return NULL;
    switch (v->type) {
    case SH_SETTING_BOOL:
        sh_text_append_str(&b, v->b ? "true" : "false");
        break;
    case SH_SETTING_INT:
        len = _snprintf_s(num, sizeof num, _TRUNCATE, "%lld", v->i);
        if (len < 0) { free(b.p); return NULL; }
        sh_text_append(&b, num, (size_t)len);
        break;
    case SH_SETTING_FLOAT:
        st_append_double(&b, v->f);
        break;
    case SH_SETTING_STRING:
    case SH_SETTING_ENUM:
    case SH_SETTING_DECL: {
        const char *s = v->s ? v->s : "";
        sh_json_append_quoted(&b, s, strlen(s));
        break;
    }
    case SH_SETTING_VEC3:
        sh_text_append_str(&b, "{\"x\":");
        st_append_double(&b, v->v3.x);
        sh_text_append_str(&b, ",\"y\":");
        st_append_double(&b, v->v3.y);
        sh_text_append_str(&b, ",\"z\":");
        st_append_double(&b, v->v3.z);
        sh_text_append_str(&b, "}");
        break;
    case SH_SETTING_COLOR:
        sh_text_append_str(&b, "{\"r\":");
        st_append_double(&b, v->col.r);
        sh_text_append_str(&b, ",\"g\":");
        st_append_double(&b, v->col.g);
        sh_text_append_str(&b, ",\"b\":");
        st_append_double(&b, v->col.b);
        sh_text_append_str(&b, ",\"a\":");
        st_append_double(&b, v->col.a);
        sh_text_append_str(&b, "}");
        break;
    default:
        free(b.p);
        return NULL;
    }
    if (b.oom || !b.p) { free(b.p); return NULL; }
    if (out_len) *out_len = b.n;
    return b.p;
}

int sh_setting_validate_json_value(sh_setting_type type, const char *json, size_t len,
                                   const sh_setting_range *range,
                                   const sh_setting_option *options, size_t option_count)
{
    sh_setting_value v;
    int ok;
    sh_setting_value_init(&v, type);
    ok = sh_setting_value_parse_json(type, json, len, range, options, option_count, &v);
    sh_setting_value_free(&v);
    return ok;
}

void sh_setting_free_options(sh_setting_option *options, size_t count)
{
    size_t i;
    if (!options) return;
    for (i = 0; i < count; ++i) {
        free(options[i].value);
        free(options[i].label);
    }
    free(options);
}

/* Parse a JSON array of enum options: either ["a","b"] or [{"value":"a","label":"Alpha"}]. */
int sh_setting_parse_options_json(const char *json, size_t len,
                                  sh_setting_option **out_options, size_t *out_count)
{
    const char *p, *end;
    size_t n, count = 0, cap = 0;
    sh_setting_option *list = NULL;
    sh_json_kind kind;
    if (out_options) *out_options = NULL;
    if (out_count) *out_count = 0;
    if (!json || !len) return 0;
    st_trim(json, len, &p, &n);
    if (!sh_json_validate(p, n, 8, &kind) || kind != SH_JSON_ARRAY) return 0;
    if (n < 2 || p[0] != '[' || p[n - 1] != ']') return 0;
    end = p + n - 1;
    ++p;
    while (p < end && st_is_ws(*p)) ++p;
    if (p == end) return 0; /* empty option list is invalid for an enum */

    for (;;) {
        const char *item_start = p;
        const char *item_end = NULL;
        char *val = NULL, *lbl = NULL;
        if (*p == '"') {
            const char *q = p + 1;
            while (q < end) {
                if (*q == '\\') { q += 2; continue; }
                if (*q == '"') { ++q; break; }
                ++q;
            }
            item_end = q;
            val = st_decode_json_string(item_start, (size_t)(item_end - item_start));
            lbl = val ? sh_text(val) : NULL;
        } else if (*p == '{') {
            int depth = 0, in_str = 0;
            const char *q = p;
            sh_json_object obj = {0};
            const char *rv, *rl;
            while (q < end) {
                if (in_str) {
                    if (*q == '\\') { q += 2; continue; }
                    if (*q == '"') in_str = 0;
                } else {
                    if (*q == '"') in_str = 1;
                    else if (*q == '{') ++depth;
                    else if (*q == '}' && --depth == 0) { ++q; break; }
                }
                ++q;
            }
            item_end = q;
            if (!sh_json_parse_object(item_start, (size_t)(item_end - item_start), 4, &obj)) goto fail;
            rv = sh_json_object_get(&obj, "value");
            rl = sh_json_object_get(&obj, "label");
            if (rv) val = st_decode_json_string(rv, strlen(rv));
            if (rl) lbl = st_decode_json_string(rl, strlen(rl));
            else if (val) lbl = sh_text(val);
            sh_json_object_free(&obj);
        } else {
            goto fail;
        }
        if (!val || !lbl) {
            free(val);
            free(lbl);
            goto fail;
        }
        /* Reject duplicate option values. */
        {
            size_t j;
            for (j = 0; j < count; ++j) {
                if (!strcmp(list[j].value, val)) {
                    free(val);
                    free(lbl);
                    goto fail;
                }
            }
        }
        if (count == cap) {
            size_t next_cap = cap ? cap * 2 : 8;
            sh_setting_option *next = (sh_setting_option *)realloc(list, next_cap * sizeof *next);
            if (!next) { free(val); free(lbl); goto fail; }
            list = next;
            cap = next_cap;
        }
        list[count].value = val;
        list[count].label = lbl;
        ++count;

        p = item_end;
        while (p < end && st_is_ws(*p)) ++p;
        if (p == end) break;
        if (*p != ',') goto fail;
        ++p;
        while (p < end && st_is_ws(*p)) ++p;
        if (p == end) goto fail;
    }

    if (out_options) *out_options = list;
    else sh_setting_free_options(list, count);
    if (out_count) *out_count = count;
    return 1;
fail:
    sh_setting_free_options(list, count);
    return 0;
}

int sh_settings_tab_wrap(int category,int delta,int count)
{
    long long c;
    if(count<1)return 0;
    c=((long long)category+delta)%count;
    if(c<0)c+=count;
    return (int)c;
}

/* The byte checks the install makes at the two Populate call sites; pure so a test runs them on the executables. */
int sh_settings_tab_check_dirty(uintptr_t call,uintptr_t *target)
{
    static const unsigned char dirty_prefix[]={0x48,0x89,0x5c,0x24,8,0x57,0x48,0x83,0xec,0x20,0x8b,0x51,8,0x48,0x8b,0xf9};
    int32_t rel;
    if(*(const unsigned char*)call!=0xe8)return 0;
    memcpy(&rel,(const void*)(call+1),4);*target=call+5+(intptr_t)rel;
    return !memcmp((const void*)*target,dirty_prefix,sizeof dirty_prefix);
}
int sh_settings_tab_check_clear(uintptr_t call,uintptr_t clear)
{
    int32_t rel;
    if(*(const unsigned char*)call!=0xe8)return 0;
    memcpy(&rel,(const void*)(call+1),4);
    return call+5+(intptr_t)rel==clear;
}

#ifndef SH_SETTINGS_TAB_PURE
#include "grid_room_editor.h"
#include "editor_settings.h"
#include "hook.h"
#include "patch.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <string.h>

void backend_log(const char *message);

#define ROW_ID_BASE 0x534d5400u
#define TAB_CATEGORY 2

typedef void (*state_fn)(void *,void *);
typedef void (*populate_fn)(void *,int);
typedef void (*controller_fn)(void *);
typedef unsigned char (*dirty_fn)(void *);
typedef void (*title_fn)(void *,const char *);
typedef void (*toggle_fn)(void *,unsigned,const char *,const uint32_t *,const uint32_t *,
    unsigned char,unsigned char,const char *,const char *);
typedef void (*toggle_set_fn)(void *,unsigned char);
typedef uint32_t (*hash_fn)(const char *);
typedef void (*clear_fn)(void *);
typedef void (*category_fn)(void *,void *,void *,int);
typedef void (*repopulate_fn)(void *,int);
typedef void (*ui_event_fn)(void *,const int *,unsigned char);
typedef void *(*lookup_fn)(void *,void *,const char *,const char *,const char *,void *,void *,void *);
typedef void *(*sprite_fn)(void *);
typedef void (*destroy_fn)(void *);
typedef int (*label_fn)(void *,const char *);
typedef void (*play_fn)(void *,int);
typedef void (*visible_fn)(void *,unsigned char,unsigned char);

static state_fn g_enter,g_exit;
static populate_fn g_populate;
static controller_fn g_apply,g_reset;
static dirty_fn g_dirty;
static title_fn g_title;
static toggle_fn g_toggle;
static hash_fn g_hash;
static clear_fn g_clear;
static void *g_cycle_tramp,*g_select_tramp;
static repopulate_fn g_repopulate;
static ui_event_fn g_ui_event;
static lookup_fn g_lookup;
static sprite_fn g_sprite;
static destroy_fn g_destroy;
static label_fn g_label;
static play_fn g_play;
static visible_fn g_visible;
static sh_patch_handle g_clear_patch;
static void *g_clear_relay;

static sh_settings_tab_mode g_mode;
static LONG g_faulted;
static void *g_editor,*g_map,*g_panel,*g_manager;
static int g_session,g_count=2,g_inject;

typedef struct group_slot {sh_settings_group desc;int active;} group_slot;
static group_slot *g_groups;
static int g_group_count;

typedef struct row_slot {
    int *draft, *base;
    int group;
    void *widget;
} row_slot;
static row_slot *g_rows;
static int g_row_count, g_row_capacity;
struct sh_settings_rows {void *panel;int group;};

int sh_settings_tab_register_group(const sh_settings_group *group)
{
    group_slot *groups;
    if (!group || !group->populate || g_session || g_group_count == INT_MAX) return 0;
    groups = (group_slot *)realloc(g_groups, (1u + (size_t)g_group_count) * sizeof *groups);
    if (!groups) return 0;
    g_groups = groups;
    g_groups[g_group_count].desc=*group;g_groups[g_group_count].active=0;g_group_count++;
    return 1;
}
static int active(void)
{
    unsigned char *e=(unsigned char*)g_editor;
    return g_mode!=SH_SETTINGS_TAB_OFF&&g_session&&!InterlockedCompareExchange(&g_faulted,0,0)&&e&&
        e[8]&&*(void**)(e+0x204c8)==g_map&&*(int*)(e+0x23618)==5;
}
static void fault(const char *where)
{
    if(!InterlockedExchange(&g_faulted,1)) {
        char line[128];snprintf(line,sizeof line,"SETTINGS: Snapmap+ tab disabled after an engine exception in %s",where);
        backend_log(line);
    }
}
static int row_changed(const row_slot *r)
{
    return (*r->draft != 0) != (*r->base != 0);
}
static void row_keep(row_slot *r){*r->base=*r->draft;}
static void row_revert(row_slot *r){*r->draft=*r->base;}
static void refresh_values(void)
{
    int i;
    for(i=0;i<g_row_count;i++)if(g_rows[i].widget) {
        unsigned char *v=(unsigned char*)g_rows[i].widget;
        unsigned char on=(unsigned char)(*g_rows[i].draft!=0);
        if(v[0xd0]!=on)(*(toggle_set_fn*)(*(uintptr_t*)v+0x28))(v,on);
        v[0xc8]=(unsigned char)row_changed(&g_rows[i]);
    }
}

int sh_settings_tab_add_bool(sh_settings_rows *rows,const sh_settings_bool *row,int *draft,int *base)
{
    uint32_t label,help;unsigned char *panel,*v;int i,before,after;unsigned id;
    if(!rows||!row||!draft||!base||!g_toggle||!g_hash)return 0;
    for(i=0;i<g_row_count;i++)if(g_rows[i].draft==draft)break;
    if(i==g_row_count) {
        if (g_row_count == g_row_capacity) {
            int cap;
            row_slot *next;
            if (g_row_capacity > INT_MAX / 2) return 0;
            cap = g_row_capacity ? g_row_capacity * 2 : 32;
            next = (row_slot *)realloc(g_rows, (size_t)cap * sizeof *next);
            if (!next) return 0;
            g_rows = next;
            g_row_capacity = cap;
        }
        g_row_count++;
    }
    memset(&g_rows[i],0,sizeof g_rows[i]);
    g_rows[i].draft=draft;g_rows[i].base=base;
    g_rows[i].group=rows->group;
    label=g_hash(row->label);help=g_hash(row->help);
    panel=(unsigned char*)rows->panel;id=ROW_ID_BASE+(unsigned)i;
    before=*(int*)(panel+0x200);
    /* NULL texts keep the widget's own #str_snapproperty_boolean_true/false. */
    g_toggle(panel,id,row->name,&label,&help,1,(unsigned char)(*base!=0),NULL,NULL);
    after=*(int*)(panel+0x200);
    if(after!=before+1||after<1)return 0;
    v=(*(unsigned char***)(panel+0x1f8))[after-1];
    if(!v||*(unsigned*)(v+0x40)!=id)return 0;
    g_rows[i].widget=v;
    return 1;
}

/* Every active group's rows, in registration order. A header title is only
 * added to an empty panel (the tab's own category): a title placed after rows
 * would be drawn over them. Group titles are not drawn (see the header). */
static void add_groups(void *panel,const char *heading)
{
    int i;
    __try {
        if(heading)g_title(panel,heading);
        for(i=0;i<g_group_count;i++)if(g_groups[i].active) {
            sh_settings_rows rows;rows.panel=panel;rows.group=i;
            g_groups[i].desc.populate(&rows,g_groups[i].desc.user);
        }
    } __except(EXCEPTION_EXECUTE_HANDLER){fault("populate");}
}

/* Replaces the panel clear call inside native Populate only. */
static void clear_relay(void *panel)
{
    g_clear(panel);
    if(g_inject==2&&panel==g_panel&&active())add_groups(panel,SH_SETTINGS_TAB_TITLE);
}

static void show_tab_notch(void *panel,int category)
{
    unsigned char value[16];void *sprite;
    memset(value,0,sizeof value);
    __try {
        g_lookup(*(void**)((unsigned char*)panel+8),value,"categories","category_nav","notch_2",NULL,NULL,NULL);
        sprite=g_sprite(value);g_destroy(value);
        if(!sprite)return;
        g_play(sprite,g_label(sprite,category==TAB_CATEGORY?"on":"idle"));
        g_visible(sprite,1,1);
    } __except(EXCEPTION_EXECUTE_HANDLER){fault("notch");}
}

static void populate(void *panel,int category)
{
    int i;
    g_panel=panel;
    for(i=0;i<g_row_count;i++)g_rows[i].widget=NULL;
    g_inject=0;
    if(active()) {
        if(g_mode==SH_SETTINGS_TAB_CATEGORY&&g_count>TAB_CATEGORY&&category==TAB_CATEGORY)g_inject=2;
    }
    g_populate(panel,category);
    g_inject=0;
    __try {
        if(!active())return;
        if(g_mode==SH_SETTINGS_TAB_GROUP_END&&category==0) {
            void *list;
            add_groups(panel,NULL);
            list=*(void**)((unsigned char*)panel+0x258);
            if(list)((void(*)(void*))(*(void***)list)[3])(list);
        }
        if(g_mode==SH_SETTINGS_TAB_CATEGORY&&g_count>TAB_CATEGORY)show_tab_notch(panel,category);
        refresh_values();
    } __except(EXCEPTION_EXECUTE_HANDLER){fault("populate tail");}
}

static void enter(void *state,void *editor)
{
    int i,any=0;
    g_session=0;g_editor=editor;g_panel=NULL;g_row_count=0;g_count=2;
    __try {
        unsigned char *e=(unsigned char*)editor;
        g_map=*(void**)(e+0x204c8);
        g_manager=*(void**)(*(unsigned char**)(e+0x21088)+0x9e0);
        if(g_mode!=SH_SETTINGS_TAB_OFF&&!InterlockedCompareExchange(&g_faulted,0,0)&&g_map)
            for(i=0;i<g_group_count;i++) {
                g_groups[i].active=!g_groups[i].desc.begin||
                    g_groups[i].desc.begin(g_groups[i].desc.user,editor,g_map);
                any|=g_groups[i].active;
            }
        g_session=any;
        if(g_session&&g_mode==SH_SETTINGS_TAB_CATEGORY)g_count=3;
        /* A category remembered from a session with the tab must not reach
         * native Populate when this session has none. */
        if(*(int*)((unsigned char*)state+0xc)<0||*(int*)((unsigned char*)state+0xc)>=g_count)
            *(int*)((unsigned char*)state+0xc)=0;
    } __except(EXCEPTION_EXECUTE_HANDLER){fault("enter");g_session=0;g_count=2;}
    g_enter(state,editor);
}
static void leave(void *state,void *editor)
{
    int i;
    __try {
        for(i=0;i<g_group_count;i++)if(g_groups[i].active&&g_groups[i].desc.end)g_groups[i].desc.end(g_groups[i].desc.user);
    } __except(EXCEPTION_EXECUTE_HANDLER){fault("exit");}
    for(i=0;i<g_group_count;i++)g_groups[i].active=0;
    g_session=0;g_panel=NULL;g_map=NULL;g_row_count=0;g_count=2;
    g_exit(state,editor);
    sh_editor_settings_after_close();
}

static int changed(void *panel,void *widget,int action)
{
    unsigned id;int handled=0;(void)action;
    __try {
        id=*(unsigned*)((unsigned char*)widget+0x40);
        if (id < ROW_ID_BASE || id - ROW_ID_BASE >= (unsigned)g_row_count) return 0;
        handled=1;id-=ROW_ID_BASE;
        if(active()&&panel==g_panel&&(int)id<g_row_count&&widget==g_rows[id].widget) {
            row_slot *r=&g_rows[id];
            *r->draft=((unsigned char*)widget)[0xd0]!=0;
            refresh_values();
        }
    } __except(EXCEPTION_EXECUTE_HANDLER){fault("change");}
    return handled;
}
static int group_changed(int group)
{
    int i;for(i=0;i<g_row_count;i++)if(g_rows[i].group==group&&row_changed(&g_rows[i]))return 1;
    return 0;
}
static unsigned char dirty(void *manager)
{
    unsigned char result=g_dirty(manager);int i;
    __try {
        if(manager==g_manager&&active())
            for(i=0;i<g_group_count;i++)if(g_groups[i].active&&group_changed(i))return 1;
    } __except(EXCEPTION_EXECUTE_HANDLER){fault("dirty");}
    return result;
}
static void apply(void *controller)
{
    int i,j;
    g_apply(controller);
    __try {
        if(!active()||controller!=(unsigned char*)g_editor+0x204d8)return;
        for(i=0;i<g_group_count;i++)if(g_groups[i].active&&group_changed(i)) {
            if(g_groups[i].desc.commit&&!g_groups[i].desc.commit(g_groups[i].desc.user,g_map))continue;
            for(j=0;j<g_row_count;j++)if(g_rows[j].group==i)row_keep(&g_rows[j]);
        }
        refresh_values();
    } __except(EXCEPTION_EXECUTE_HANDLER){fault("apply");}
}
static void reset(void *controller)
{
    int i;
    g_reset(controller);
    __try {
        if(!active()||controller!=(unsigned char*)g_editor+0x204d8)return;
        for(i=0;i<g_row_count;i++)row_revert(&g_rows[i]);
        refresh_values();
    } __except(EXCEPTION_EXECUTE_HANDLER){fault("reset");}
}

/* Replacements for the two category selectors; their trampolines are never
 * executed. Event 0x31 is the native category-change sound. */
static void category_cycle(void *state,void *editor,void *manager,int delta)
{
    static const int event=0x31;int c;
    g_ui_event(editor,&event,0);
    c=sh_settings_tab_wrap(*(int*)((unsigned char*)state+0xc),delta,g_count);
    *(int*)((unsigned char*)state+0xc)=c;
    g_repopulate(manager,c);
}
static void category_select(void *state,void *editor,void *manager,int index)
{
    static const int event=0x31;
    if(index<0||index>=g_count||*(int*)((unsigned char*)state+0xc)==index)return;
    g_ui_event(editor,&event,0);
    *(int*)((unsigned char*)state+0xc)=index;
    g_repopulate(manager,index);
}

static void *near_relay(uintptr_t call,void *handler)
{
    SYSTEM_INFO info;uintptr_t step,center,delta;
    GetSystemInfo(&info);step=info.dwAllocationGranularity;center=call&~(step-1);
    for(delta=step;delta<0x7fff0000u;delta+=step) {
        uintptr_t candidates[]={center>=delta?center-delta:0,center+delta};int i;
        for(i=0;i<2;i++) {
            MEMORY_BASIC_INFORMATION mbi;unsigned char *relay;DWORD old;uintptr_t address=candidates[i];
            if(address<(uintptr_t)info.lpMinimumApplicationAddress||address>(uintptr_t)info.lpMaximumApplicationAddress||
               !VirtualQuery((void*)address,&mbi,sizeof mbi)||mbi.State!=MEM_FREE)continue;
            relay=(unsigned char*)VirtualAlloc((void*)address,4096,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);
            if(!relay)continue;
            relay[0]=0xff;relay[1]=0x25;memset(relay+2,0,4);memcpy(relay+6,&handler,8);
            if(!VirtualProtect(relay,4096,PAGE_EXECUTE_READ,&old)){VirtualFree(relay,0,MEM_RELEASE);return NULL;}
            FlushInstructionCache(GetCurrentProcess(),relay,14);return relay;
        }
    }
    return NULL;
}

/* Redirect Populate's clear call through a relay; verify it targets the clear. */
static int install_injection(const sig_result *results,size_t count)
{
    const sig_result *site=sig_ok(results,count,"SettingsPanelClearCall"),*clear=sig_ok(results,count,"SettingsPanelClear");
    unsigned char before[5],after[5];int32_t rel;intptr_t distance;
    if(!site||!clear)return 0;
    if(!sh_settings_tab_check_clear(site->addr,clear->addr))return 0;
    memcpy(before,(void*)site->addr,5);
    g_clear=(clear_fn)clear->addr;
    g_clear_relay=near_relay(site->addr,(void*)clear_relay);if(!g_clear_relay)return 0;
    distance=(intptr_t)g_clear_relay-(intptr_t)(site->addr+5);
    if(distance<INT32_MIN||distance>INT32_MAX)goto fail;
    rel=(int32_t)distance;after[0]=0xe8;memcpy(after+1,&rel,4);
    if(code_patch_call_sig(site,before,after,&g_clear_patch)!=B2_PATCH_OK)goto fail;
    return 1;
fail:
    if(!g_clear_patch.live){VirtualFree(g_clear_relay,0,MEM_RELEASE);g_clear_relay=NULL;}
    return 0;
}

static int install_category(const sig_result *results,size_t count)
{
    static const char *names[]={"SettingsCategoryCycle","SettingsCategorySelect","SettingsRepopulate",
        "EditorUiEvent","SwfNestedValue","SwfSpriteInstance","SwfValueDestroy","SwfFrameLabel",
        "SwfPlayFrame","SwfSpriteSetVisible"};
    const sig_result *r[10];unsigned i;
    for(i=0;i<10;i++){r[i]=sig_ok(results,count,names[i]);if(!r[i])return 0;}
    g_repopulate=(repopulate_fn)r[2]->addr;g_ui_event=(ui_event_fn)r[3]->addr;
    g_lookup=(lookup_fn)r[4]->addr;g_sprite=(sprite_fn)r[5]->addr;g_destroy=(destroy_fn)r[6]->addr;
    g_label=(label_fn)r[7]->addr;g_play=(play_fn)r[8]->addr;g_visible=(visible_fn)r[9]->addr;
    /* Whole-instruction prologues: cycle 5+5+1+4, select 4+2+5+5 bytes. */
    g_cycle_tramp=hook_prepare((void*)r[0]->addr,(void*)category_cycle,15);
    g_select_tramp=g_cycle_tramp?hook_prepare((void*)r[1]->addr,(void*)category_select,16):NULL;
    if(!g_cycle_tramp||!g_select_tramp)goto fail;
    if(hook_commit(g_cycle_tramp)!=B2_PATCH_OK||hook_commit(g_select_tramp)!=B2_PATCH_OK)goto fail;
    return 1;
fail:
    if(g_select_tramp&&hook_unpatch(g_select_tramp))g_select_tramp=NULL;
    if(g_cycle_tramp&&hook_unpatch(g_cycle_tramp))g_cycle_tramp=NULL;
    return 0;
}

int sh_settings_tab_install(const sig_result *results,size_t count)
{
    static const char *names[]={"RenderSettingsEnter","RenderSettingsExit","RenderSettingsPopulate",
        "RenderSettingsApply","RenderSettingsReset","RenderSettingsDirtyCall","RenderAddTitle","StridsHash"};
    const sig_result *r[8];void **originals[]={(void**)&g_enter,(void**)&g_exit,(void**)&g_populate,
        (void**)&g_apply,(void**)&g_reset,(void**)&g_dirty};
    void *handlers[]={(void*)enter,(void*)leave,(void*)populate,(void*)apply,(void*)reset,(void*)dirty};
    const size_t stolen[]={15,16,20,16,20,16};unsigned i;uintptr_t address;
    if(g_mode!=SH_SETTINGS_TAB_OFF)return 1;
    for(i=0;i<6;i++)if(*originals[i])return 0;
    for(i=0;i<8;i++){r[i]=sig_ok(results,count,names[i]);if(!r[i])goto unavailable;}
    g_title=(title_fn)r[6]->addr;g_hash=(hash_fn)r[7]->addr;
    {const sig_result *toggle=sig_ok(results,count,"RenderAddToggle");g_toggle=toggle?(toggle_fn)toggle->addr:NULL;}
    if(!g_toggle)backend_log("SETTINGS: toggle rows unavailable on this build");
    for(i=0;i<6;i++) {
        address=r[i]->addr;
        if(i==5) {
            if(!sh_settings_tab_check_dirty(address,&address))goto fail;
        }
        *originals[i]=hook_prepare((void*)address,handlers[i],stolen[i]);if(!*originals[i])goto fail;
    }
    for(i=0;i<6;i++)if(hook_commit(*originals[i])!=B2_PATCH_OK)goto fail;
    /* The property-change detour is shared with the Grid Room inspector and
     * installs on its own, so the tab does not depend on that inspector. */
    if(!sh_native_property_hook_install(results,count)||!sh_grid_editor_set_property_handler(changed))goto fail;
    /* Without the third category the rows go to the end of category 0: rows
     * injected before its native title would push that title over them. */
    g_mode=SH_SETTINGS_TAB_GROUP_END;
    if(install_injection(results,count)) {
        if(install_category(results,count))g_mode=SH_SETTINGS_TAB_CATEGORY;
        else if(code_unpatch(&g_clear_patch)==B2_PATCH_OK){VirtualFree(g_clear_relay,0,MEM_RELEASE);g_clear_relay=NULL;}
    }
    backend_log(g_mode==SH_SETTINGS_TAB_CATEGORY?"SETTINGS: Snapmap+ tab installed as a third category":
                "SETTINGS: Snapmap+ settings installed at the end of the first category");
    return 1;
fail:
    for(i=6;i-->0;)if(*originals[i]&&hook_unpatch(*originals[i]))*originals[i]=NULL;
unavailable:
    backend_log("SETTINGS: Snapmap+ settings tab unavailable (panel hooks missing or already owned)");
    return 0;
}
#endif
