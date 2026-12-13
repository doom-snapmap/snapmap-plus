/* Generic per-entity native Object Properties panel integration (build 13954591, VK + GL). */
#include "entity_properties.h"
#include "editor_panel_schema.h"
#include "config_json.h"
#include "../common/text.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef SH_ENTITY_PROPS_PURE
#include <windows.h>
#include "hook.h"
#include "engine_globals.h"
#include "engine_build.h"
#include "grid_room_editor.h"
#include "modserve.h"
#include "editor_undo.h"
#include "apply_engine.h"
#include "iface_engine.h"
#include "safe_read.h"
#include "strids.h"
#include "process_heap_scope.h"
void backend_log(const char *message);
#endif

/* ======================================================== pure helpers */

static int ep_ieq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    return _stricmp(a, b) == 0;
}

static int ep_is_ws(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

void sh_entity_prop_catalog_free(sh_entity_prop_catalog *cat)
{
    if (!cat) return;
    free(cat->items);
    cat->items = NULL;
    cat->count = 0;
    cat->cap = 0;
}

int sh_entity_prop_resolve_target(const char *salt, const char *tile_id, char *out, size_t cap)
{
    int n;
    if (!tile_id || !tile_id[0] || !out || cap < 2) return 0;
    out[0] = 0;
    if (_strnicmp(tile_id, "native:", 7) == 0) {
        const char *rest = tile_id + 7;
        if (!rest[0] || strlen(rest) >= cap) return 0;
        strncpy_s(out, cap, rest, _TRUNCATE);
        return 1;
    }
    if (_strnicmp(tile_id, "mods/", 5) == 0 || !salt || !salt[0]) {
        if (strlen(tile_id) >= cap) return 0;
        strncpy_s(out, cap, tile_id, _TRUNCATE);
        return 1;
    }
    n = _snprintf_s(out, cap, _TRUNCATE, "mods/%s/%s", salt, tile_id);
    return n > 0 && (size_t)n < cap;
}

static int ep_ends_i(const char *s, size_t n, const char *suf)
{
    size_t sl = strlen(suf);
    return n >= sl && _strnicmp(s + n - sl, suf, sl) == 0;
}

int sh_entity_prop_resolve_value(const char *salt, const char *raw, char *out, size_t cap)
{
    static const char *const k_mod_folders[] = {
        "materials/", "effects/", "environments/", "particles/",
        "entities/", "images/", "virtual-textures/", "programs/"
    };
    size_t i, len;
    int n;

    if (!raw || !out || cap < 2) return 0;
    out[0] = 0;
    len = strlen(raw);
    if (!len) return 1;

    if (len > 7 && _strnicmp(raw, "native:", 7) == 0) {
        if (len - 7 >= cap) return 0;
        strncpy_s(out, cap, raw + 7, _TRUNCATE);
        return 1;
    }
    if (salt && salt[0]) {
        if (len > 7 && _strnicmp(raw, "meshes/", 7) == 0) {
            const char *rest = raw + 7;
            size_t rlen = len - 7;
            if (ep_ends_i(rest, rlen, ".md6mesh") || ep_ends_i(rest, rlen, ".md6skl")) {
                n = _snprintf_s(out, cap, _TRUNCATE, "md6/mods/%s/%s", salt, rest);
            } else {
                n = _snprintf_s(out, cap, _TRUNCATE, "mods/%s/%s", salt, rest);
            }
            return n > 0 && (size_t)n < cap;
        }
        if (len > 6 && _strnicmp(raw, "decls/", 6) == 0) {
            const char *slash = strchr(raw + 6, '/');
            if (slash && slash[1]) {
                n = _snprintf_s(out, cap, _TRUNCATE, "mods/%s/%s", salt, slash + 1);
                return n > 0 && (size_t)n < cap;
            }
        }
        for (i = 0; i < sizeof k_mod_folders / sizeof k_mod_folders[0]; ++i) {
            size_t fl = strlen(k_mod_folders[i]);
            if (len > fl && _strnicmp(raw, k_mod_folders[i], fl) == 0) {
                n = _snprintf_s(out, cap, _TRUNCATE, "mods/%s/%s", salt, raw + fl);
                return n > 0 && (size_t)n < cap;
            }
        }
    }
    if (len >= cap) return 0;
    strncpy_s(out, cap, raw, _TRUNCATE);
    return 1;
}

static void ep_parse_override_map(const char *salt, const char *raw_obj,
                                  sh_entity_prop_override *dst, size_t *dst_count)
{
    sh_json_object ov = {0};
    size_t i;
    *dst_count = 0;
    if (!raw_obj || !ep_object(raw_obj, &ov)) return;
    for (i = 0; i < ov.count && *dst_count < SH_EPROP_MAX_OVERRIDES; ++i) {
        const char *fp = ov.members[i].key;
        char *fv = ep_string(ov.members[i].value_json);
        char resolved[256];
        if (fp && fp[0] && strlen(fp) < sizeof dst[0].path && fv &&
            sh_entity_prop_resolve_value(salt, fv, resolved, sizeof resolved)) {
            sh_entity_prop_override *slot = &dst[(*dst_count)++];
            strncpy_s(slot->path, sizeof slot->path, fp, _TRUNCATE);
            strncpy_s(slot->value, sizeof slot->value, resolved, _TRUNCATE);
        }
        free(fv);
    }
    sh_json_object_free(&ov);
}

static int catalog_push_or_replace(sh_entity_prop_catalog *cat, const sh_entity_prop_def *def)
{
    size_t i;
    for (i = 0; i < cat->count; ++i) {
        if (ep_ieq(cat->items[i].entity_def, def->entity_def) &&
            ep_ieq(cat->items[i].key, def->key)) {
            cat->items[i] = *def;
            return 1;
        }
    }
    if (cat->count == cat->cap) {
        size_t ncap = cat->cap ? cat->cap * 2u : 16u;
        sh_entity_prop_def *next = (sh_entity_prop_def *)realloc(cat->items, ncap * sizeof *next);
        if (!next) return 0;
        cat->items = next;
        cat->cap = ncap;
    }
    cat->items[cat->count++] = *def;
    return 1;
}

static int ep_parse_number_raw(const char *raw, double *out)
{
    char buf[128], *end = NULL;
    size_t n;
    double v;
    sh_json_kind kind;
    if (!raw) return 0;
    n = strlen(raw);
    if (!n || n >= sizeof buf) return 0;
    if (!sh_json_validate(raw, n, 2, &kind) || kind != SH_JSON_NUMBER) return 0;
    memcpy(buf, raw, n);
    buf[n] = 0;
    errno = 0;
    v = strtod(buf, &end);
    if (errno == ERANGE || !end || *end != 0 || !isfinite(v)) return 0;
    if (out) *out = v;
    return 1;
}

int sh_entity_prop_catalog_add_editor_json(sh_entity_prop_catalog *cat, const char *salt,
                                           const char *editor_json)
{
    sh_json_object root = {0}, targets = {0}, props = {0}, row = {0};
    const char *raw_ep;
    size_t ti, pi;
    int added = 0;

    if (!cat || !editor_json || !editor_json[0]) return 0;
    if (!ep_object(editor_json, &root)) return -1;
    raw_ep = sh_json_object_get(&root, "entity_properties");
    if (!raw_ep) {
        sh_json_object_free(&root);
        return 0;
    }
    if (!ep_object(raw_ep, &targets)) {
        sh_json_object_free(&root);
        return -1;
    }

    for (ti = 0; ti < targets.count; ++ti) {
        char resolved_def[256];
        const char *tile_id = targets.members[ti].key;
        if (!sh_entity_prop_resolve_target(salt, tile_id, resolved_def, sizeof resolved_def))
            continue;
        if (!ep_object(targets.members[ti].value_json, &props))
            continue;

        for (pi = 0; pi < props.count; ++pi) {
            sh_entity_prop_def def;
            const char *pkey = props.members[pi].key;
            const char *raw_type, *raw_title, *raw_desc, *raw_def;
            char *s;

            if (!pkey || !pkey[0] || strlen(pkey) >= sizeof def.key) continue;
            if (!ep_object(props.members[pi].value_json, &row)) continue;

            memset(&def, 0, sizeof def);
            strncpy_s(def.entity_def, sizeof def.entity_def, resolved_def, _TRUNCATE);
            strncpy_s(def.key, sizeof def.key, pkey, _TRUNCATE);
            def.type = SH_EPROP_BOOL;

            raw_type = sh_json_object_get(&row, "type");
            if (raw_type) {
                s = ep_string(raw_type);
                if (!s) { sh_json_object_free(&row); continue; }
                if (!strcmp(s, "bool") || !strcmp(s, "boolean")) def.type = SH_EPROP_BOOL;
                else if (!strcmp(s, "int") || !strcmp(s, "integer")) def.type = SH_EPROP_INT;
                else if (!strcmp(s, "float") || !strcmp(s, "number")) def.type = SH_EPROP_FLOAT;
                else if (!strcmp(s, "enum")) def.type = SH_EPROP_ENUM;
                else { free(s); sh_json_object_free(&row); continue; }
                free(s);
            }

            raw_title = sh_json_object_get(&row, "title");
            s = raw_title ? ep_string(raw_title) : NULL;
            if (!s || !s[0]) { free(s); sh_json_object_free(&row); continue; }
            {
                char *tag = ep_tag(salt ? salt : "", s);
                free(s);
                if (!tag) { sh_json_object_free(&row); continue; }
                strncpy_s(def.title_tag, sizeof def.title_tag, tag, _TRUNCATE);
                free(tag);
            }

            raw_desc = sh_json_object_get(&row, "description");
            if (raw_desc) {
                s = ep_string(raw_desc);
                if (s && s[0]) {
                    char *tag = ep_tag(salt ? salt : "", s);
                    if (tag) {
                        strncpy_s(def.desc_tag, sizeof def.desc_tag, tag, _TRUNCATE);
                        free(tag);
                    }
                }
                free(s);
            }

            raw_def = sh_json_object_get(&row, "default");
            if (raw_def) {
                if (def.type == SH_EPROP_BOOL) {
                    def.default_bool = (strcmp(raw_def, "true") == 0) ? 1 : 0;
                } else if (def.type == SH_EPROP_INT) {
                    double dv = 0.0;
                    if (ep_parse_number_raw(raw_def, &dv)) def.default_int = (long long)llround(dv);
                } else if (def.type == SH_EPROP_FLOAT) {
                    double dv = 0.0;
                    if (ep_parse_number_raw(raw_def, &dv)) def.default_float = dv;
                } else if (def.type == SH_EPROP_ENUM) {
                    s = ep_string(raw_def);
                    if (s) {
                        strncpy_s(def.default_str, sizeof def.default_str, s, _TRUNCATE);
                        free(s);
                    }
                }
            }

            if (def.type == SH_EPROP_BOOL) {
                ep_parse_override_map(salt, sh_json_object_get(&row, "when_true"),
                                      def.when_true, &def.when_true_count);
                ep_parse_override_map(salt, sh_json_object_get(&row, "when_false"),
                                      def.when_false, &def.when_false_count);
            }

            if (catalog_push_or_replace(cat, &def)) added++;
            sh_json_object_free(&row);
        }
        sh_json_object_free(&props);
    }

    sh_json_object_free(&targets);
    sh_json_object_free(&root);
    return added;
}

size_t sh_entity_prop_catalog_find(const sh_entity_prop_catalog *cat, const char *entity_def_name,
                                   size_t *out_indices, size_t max_out)
{
    size_t i, found = 0;
    if (!cat || !entity_def_name || !entity_def_name[0]) return 0;
    for (i = 0; i < cat->count; ++i) {
        if (ep_ieq(cat->items[i].entity_def, entity_def_name)) {
            if (out_indices && found < max_out) out_indices[found] = i;
            found++;
        }
    }
    return found;
}

static sh_node_prop_entry *bag_upsert_slot(sh_node_prop_bag *bag, const char *key)
{
    size_t i;
    if (!bag || !key || !key[0]) return NULL;
    for (i = 0; i < bag->count; ++i) {
        if (ep_ieq(bag->items[i].name, key)) {
            free(bag->items[i].s);
            bag->items[i].s = NULL;
            return &bag->items[i];
        }
    }
    if (bag->count == bag->cap) {
        size_t ncap = bag->cap ? bag->cap * 2u : 8u;
        sh_node_prop_entry *next = (sh_node_prop_entry *)realloc(bag->items, ncap * sizeof *next);
        if (!next) return NULL;
        bag->items = next;
        bag->cap = ncap;
    }
    {
        sh_node_prop_entry *e = &bag->items[bag->count++];
        memset(e, 0, sizeof *e);
        strncpy_s(e->name, sizeof e->name, key, _TRUNCATE);
        return e;
    }
}

int sh_entity_props_bag_copy(sh_node_prop_bag *dst, const sh_node_prop_bag *src)
{
    size_t i;
    if (!dst) return 0;
    sh_node_prop_bag_free(dst);
    if (!src || !src->count) return 1;
    dst->items = (sh_node_prop_entry *)calloc(src->count, sizeof *dst->items);
    if (!dst->items) return 0;
    dst->cap = src->count;
    for (i = 0; i < src->count; ++i) {
        dst->items[i] = src->items[i];
        dst->items[i].s = NULL;
        if (src->items[i].s) {
            dst->items[i].s = sh_text(src->items[i].s);
            if (!dst->items[i].s) {
                dst->count = i + 1;
                sh_node_prop_bag_free(dst);
                return 0;
            }
        }
        dst->count = i + 1;
    }
    return 1;
}

int sh_entity_props_bag_set_bool(sh_node_prop_bag *bag, const char *key, int val)
{
    sh_node_prop_entry *e = bag_upsert_slot(bag, key);
    if (!e) return 0;
    e->kind = SH_NODE_PROP_BOOL;
    e->b = val ? 1 : 0;
    e->i = e->b;
    e->n = (double)e->b;
    return 1;
}

int sh_entity_props_bag_set_int(sh_node_prop_bag *bag, const char *key, long long val)
{
    sh_node_prop_entry *e = bag_upsert_slot(bag, key);
    if (!e) return 0;
    e->kind = SH_NODE_PROP_INT;
    e->i = val;
    e->n = (double)val;
    e->b = val != 0 ? 1 : 0;
    return 1;
}

int sh_entity_props_bag_set_float(sh_node_prop_bag *bag, const char *key, double val)
{
    sh_node_prop_entry *e = bag_upsert_slot(bag, key);
    if (!e) return 0;
    e->kind = SH_NODE_PROP_FLOAT;
    e->n = isfinite(val) ? val : 0.0;
    e->i = (long long)e->n;
    e->b = e->n != 0.0 ? 1 : 0;
    return 1;
}

int sh_entity_props_bag_set_string(sh_node_prop_bag *bag, const char *key, const char *val)
{
    sh_node_prop_entry *e = bag_upsert_slot(bag, key);
    if (!e) return 0;
    e->kind = SH_NODE_PROP_STRING;
    e->s = sh_text(val ? val : "");
    return e->s != NULL;
}

/* Skip whitespace and // or /* comments in decl text. */
static size_t skip_decl_ws(const char *s, size_t n, size_t p)
{
    while (p < n) {
        if (ep_is_ws(s[p])) { p++; continue; }
        if (p + 1 < n && s[p] == '/' && s[p + 1] == '/') {
            p += 2;
            while (p < n && s[p] != '\n') p++;
            continue;
        }
        if (p + 1 < n && s[p] == '/' && s[p + 1] == '*') {
            p += 2;
            while (p + 1 < n && !(s[p] == '*' && s[p + 1] == '/')) p++;
            p = (p + 1 < n) ? (p + 2) : n;
            continue;
        }
        break;
    }
    return p;
}

/* Return the closing brace of a block, or the end of an unwrapped statement body. */
static size_t decl_body_end(const char *s, size_t n, size_t p, int wrapped)
{
    int depth = wrapped;
    while (p < n) {
        char c = s[p];
        if (c == '"') {
            p++;
            while (p < n && s[p] != '"') {
                if (s[p] == '\\' && p + 1 < n) p += 2;
                else p++;
            }
            if (p == n) return SIZE_MAX;
            p++;
            continue;
        }
        if (p + 1 < n && c == '/' && s[p + 1] == '/') {
            p += 2;
            while (p < n && s[p] != '\n') p++;
            continue;
        }
        if (p + 1 < n && c == '/' && s[p + 1] == '*') {
            p += 2;
            while (p + 1 < n && !(s[p] == '*' && s[p + 1] == '/')) p++;
            if (p + 1 >= n) return SIZE_MAX;
            p += 2;
            continue;
        }
        if (c == '{') depth++;
        else if (c == '}') {
            if (!depth) return SIZE_MAX;
            if (--depth == 0 && wrapped) return p;
        }
        p++;
    }
    return !wrapped && !depth ? n : SIZE_MAX;
}

/* Locate a named block `name = { ... }` (or `name { ... }`) at depth 1 inside `[body_start, body_end)`.
 * On match, sets *stmt_start (including leading horizontal indent on the same line), *open_brace,
 * *close_brace, and *stmt_end (including optional trailing ';' and one trailing newline). */
static int find_direct_block(const char *s, size_t body_start, size_t body_end, const char *name,
                             size_t *stmt_start, size_t *open_brace, size_t *close_brace, size_t *stmt_end)
{
    size_t name_len = strlen(name);
    size_t p = body_start;
    int depth = 0;

    while (p < body_end) {
        char c = s[p];
        if (c == '"') {
            p++;
            while (p < body_end && s[p] != '"') {
                if (s[p] == '\\' && p + 1 < body_end) p += 2;
                else p++;
            }
            if (p < body_end) p++;
            continue;
        }
        if (p + 1 < body_end && c == '/' && s[p + 1] == '/') {
            p += 2;
            while (p < body_end && s[p] != '\n') p++;
            continue;
        }
        if (p + 1 < body_end && c == '/' && s[p + 1] == '*') {
            p += 2;
            while (p + 1 < body_end && !(s[p] == '*' && s[p + 1] == '/')) p++;
            p = (p + 1 < body_end) ? (p + 2) : body_end;
            continue;
        }
        if (c == '{') { depth++; p++; continue; }
        if (c == '}') { if (depth > 0) depth--; p++; continue; }

        if (depth == 0 && (isalpha((unsigned char)c) || c == '_')) {
            size_t id_start = p;
            while (p < body_end && (isalnum((unsigned char)s[p]) || s[p] == '_')) p++;
            if (p - id_start == name_len && _strnicmp(s + id_start, name, name_len) == 0) {
                size_t q = skip_decl_ws(s, body_end, p);
                if (q < body_end && s[q] == '=') q = skip_decl_ws(s, body_end, q + 1);
                if (q < body_end && s[q] == '{') {
                    size_t close = decl_body_end(s, body_end, q + 1, 1);
                    if (close < body_end) {
                        size_t ls = id_start;
                        size_t le = close + 1;
                        while (ls > body_start && (s[ls - 1] == ' ' || s[ls - 1] == '\t')) ls--;
                        while (le < body_end && (s[le] == ' ' || s[le] == '\t')) le++;
                        if (le < body_end && s[le] == ';') le++;
                        while (le < body_end && (s[le] == ' ' || s[le] == '\t')) le++;
                        if (le < body_end && s[le] == '\r') le++;
                        if (le < body_end && s[le] == '\n') le++;
                        if (stmt_start)  *stmt_start  = ls;
                        if (open_brace)  *open_brace  = q;
                        if (close_brace) *close_brace = close;
                        if (stmt_end)    *stmt_end    = le;
                        return 1;
                    }
                }
            }
            continue;
        }
        p++;
    }
    return 0;
}

static void append_escaped_decl_string(sh_text_buf *b, const char *s)
{
    const char *p = s ? s : "";
    sh_text_append(b, "\"", 1);
    while (*p) {
        if (*p == '\\' || *p == '"') {
            sh_text_append(b, "\\", 1);
            sh_text_append(b, p, 1);
        } else if (*p == '\n') {
            sh_text_append(b, "\\n", 2);
        } else if (*p == '\r') {
            sh_text_append(b, "\\r", 2);
        } else if (*p == '\t') {
            sh_text_append(b, "\\t", 2);
        } else {
            sh_text_append(b, p, 1);
        }
        p++;
    }
    sh_text_append(b, "\"", 1);
}

static void append_sh_props_block(sh_text_buf *b, const sh_node_prop_bag *bag, const char *nl)
{
    size_t i;
    char numbuf[128];
    if (!bag || !bag->count) return;
    sh_text_append_str(b, "\t\tsh_props = {");
    sh_text_append_str(b, nl);
    for (i = 0; i < bag->count; ++i) {
        const sh_node_prop_entry *e = &bag->items[i];
        sh_text_append_str(b, "\t\t\t");
        sh_text_append_str(b, e->name);
        sh_text_append_str(b, " = ");
        switch (e->kind) {
        case SH_NODE_PROP_BOOL:
            sh_text_append_str(b, e->b ? "true" : "false");
            break;
        case SH_NODE_PROP_INT:
            _snprintf_s(numbuf, sizeof numbuf, _TRUNCATE, "%lld", e->i);
            sh_text_append_str(b, numbuf);
            break;
        case SH_NODE_PROP_FLOAT:
            _snprintf_s(numbuf, sizeof numbuf, _TRUNCATE, "%.9g", isfinite(e->n) ? e->n : 0.0);
            if (!strchr(numbuf, '.') && !strchr(numbuf, 'e') && !strchr(numbuf, 'E')) {
                strncat_s(numbuf, sizeof numbuf, ".0", _TRUNCATE);
            }
            sh_text_append_str(b, numbuf);
            break;
        case SH_NODE_PROP_STRING:
            append_escaped_decl_string(b, e->s ? e->s : "");
            break;
        case SH_NODE_PROP_VEC3:
            _snprintf_s(numbuf, sizeof numbuf, _TRUNCATE, "{ x = %.9g; y = %.9g; z = %.9g; }",
                        e->v[0], e->v[1], e->v[2]);
            sh_text_append_str(b, numbuf);
            break;
        case SH_NODE_PROP_COLOR:
            _snprintf_s(numbuf, sizeof numbuf, _TRUNCATE, "{ r = %.9g; g = %.9g; b = %.9g; a = %.9g; }",
                        e->v[0], e->v[1], e->v[2], e->v[3]);
            sh_text_append_str(b, numbuf);
            break;
        }
        sh_text_append_str(b, ";");
        sh_text_append_str(b, nl);
    }
    sh_text_append_str(b, "\t\t}");
    sh_text_append_str(b, nl);
}

char *sh_entity_props_patch_decl(const char *decl_text, const sh_node_prop_bag *bag)
{
    const char *src = decl_text ? decl_text : "";
    size_t len = strlen(src);
    const char *nl = (strstr(src, "\r\n") != NULL) ? "\r\n" : "\n";
    sh_text_buf out = {0};
    size_t first = skip_decl_ws(src, len, 0);
    int wrapped = first < len && src[first] == '{';
    size_t body_start = wrapped ? first + 1 : 0;
    size_t body_end = decl_body_end(src, len, body_start, wrapped);
    size_t edit_stmt_s = 0, edit_open = 0, edit_close = 0, edit_stmt_e = 0;

    if (body_end == SIZE_MAX) return NULL;
    if (find_direct_block(src, body_start, body_end, "edit",
                          &edit_stmt_s, &edit_open, &edit_close, &edit_stmt_e)) {
        size_t sp_s = 0, sp_o = 0, sp_c = 0, sp_e = 0;
        if (find_direct_block(src, edit_open + 1, edit_close, "sh_props",
                              &sp_s, &sp_o, &sp_c, &sp_e)) {
            sh_text_append(&out, src, sp_s);
            if (bag && bag->count) append_sh_props_block(&out, bag, nl);
            sh_text_append(&out, src + sp_e, len - sp_e);
        } else {
            size_t ins = edit_close;
            while (ins > edit_open + 1 && (src[ins - 1] == ' ' || src[ins - 1] == '\t')) ins--;
            sh_text_append(&out, src, ins);
            if (bag && bag->count) {
                if (ins > edit_open + 1 && src[ins - 1] != '\n') sh_text_append_str(&out, nl);
                append_sh_props_block(&out, bag, nl);
            }
            sh_text_append(&out, src + ins, len - ins);
        }
    } else {
        if (!bag || !bag->count) return sh_text(src);
        size_t ins = body_end;
        while (ins > body_start && (src[ins - 1] == ' ' || src[ins - 1] == '\t')) ins--;
        sh_text_append(&out, src, ins);
        if (ins > body_start && src[ins - 1] != '\n') sh_text_append_str(&out, nl);
        sh_text_append_str(&out, wrapped ? "\tedit = {" : "edit = {");
        sh_text_append_str(&out, nl);
        append_sh_props_block(&out, bag, nl);
        sh_text_append_str(&out, wrapped ? "\t}" : "}");
        sh_text_append_str(&out, nl);
        sh_text_append(&out, src + ins, len - ins);
    }

    if (out.oom || !out.p) { free(out.p); return NULL; }
    return out.p;
}

static const uint8_t *ep_decal_inspector(const void *property_editor, const void *decal_vtable)
{
    const uint8_t *pe = (const uint8_t *)property_editor;
    const uint8_t *const *inspectors;
    int i, count;
    if (!pe || !decal_vtable) return NULL;
    inspectors = *(const uint8_t *const *const *)(pe + 8);
    count = *(const int *)(pe + 0x10);
    for (i = 0; inspectors && i < count; ++i) {
        const uint8_t *instance = inspectors[i];
        if (instance && *(const void *const *)instance == decal_vtable)
            return instance + 8; /* idSnapPropertyInspector::Model<idSnapDecalInspector> */
    }
    return NULL;
}

/* Native Decal Apply reads the selection even if the picker never changed.
 * Check the actual rows on this sheet. The fallback has no distinct index. */
void *sh_entity_props_decal_original(void *property_editor, const void *decal_vtable,
                                    const void *confirmed_widget)
{
    const uint8_t *decal = ep_decal_inspector(property_editor, decal_vtable);
    const uint8_t *widget, *picker, *rows;
    const char *name;
    void *original;
    int j, n;
    if (!decal) return NULL;
    widget = *(const uint8_t *const *)(decal + 0x568);
    original = *(void *const *)(decal + 0x608);
    if (!widget || !original || widget == confirmed_widget) return NULL;
    picker = *(const uint8_t *const *)(widget + 0xd8);
    if (!picker || *(const int *)(picker + 8) != 0) return NULL;
    rows = *(const uint8_t *const *)(picker + 0x10);
    n = *(const int *)(picker + 0x18);
    name = *(const char *const *)((const uint8_t *)original + 8);
    if (!rows || n <= 0 || !name || !*name) return NULL;
    for (j = 0; j < n; ++j) {
        const char *choice = *(const char *const *)(rows + (size_t)j * 0x30 + 0x10);
        if (choice && !_stricmp(choice, name)) return NULL;
    }
    return original;
}

/* ======================================================== engine hooks */
#ifndef SH_ENTITY_PROPS_PURE

#define EP_ROW_ID_BASE       0x53455000u /* 'SEP\0' disjoint from Grid (0x53475244) and Settings (0x53505400). */
#define EP_MAX_SESSION_ROWS  32

/* Engine offsets (build 13954591, VK + GL identical). */
#define EP_PE_ENT_ID_OFF     0x28u
#define EP_PE_PANEL_OFF      0x30u
#define EP_PE_SHEET_IDX_OFF  0x38u
#define EP_PE_EDITOR_OFF     0x40u

#define EP_ED_MAP_OFF        0x204C8u
#define EP_ED_GRID_MGR_OFF   0x204D0u
#define EP_MAP_ENTS_OFF      0x6A0u
#define EP_MAP_ENTS_COUNT_OFF 0x6A8u
#define EP_ENT_SEDEF_OFF     0x08u
#define EP_SEDEF_NAME_OFF    0x08u
#define EP_ENT_DEFSUB_OFF    0x158u
#define EP_DEFSUB_LEN_OFF    0x138u
#define EP_DEFSUB_PTR_OFF    0x140u
#define EP_COMMON_VT_TYPEINFO 0x258u

typedef void     (*ep_populate_fn)(void *prop_editor, void *panel);
typedef void     (*ep_prop_editor_fn)(void *prop_editor);
typedef void     (*ep_add_toggle_fn)(void *panel, int id, const char *name, const uint32_t *label,
                                     const uint32_t *help, unsigned char enabled, unsigned char val,
                                     const char *on_txt, const char *off_txt);
typedef void     (*ep_toggle_set_fn)(void *widget, unsigned char val);
typedef uint32_t (*ep_hash_fn)(const char *s);
typedef void     (*ep_decl_rebuild_fn)(void *defsub, const char *src, int one);
typedef unsigned char (*ep_tree_set_str_fn)(void *tree, const char *path, const char *val, void *typeinfo_sys);
typedef void    *(*ep_edit_entity_fn)(void *grid_mgr, int eid);
typedef void     (*ep_apply_tree_fn)(void *ent, void *tree);
typedef void    *(*ep_deshare_fn)(void *slot);
typedef void     (*ep_read_render_model_fn)(void *ent, void *tree);

static ep_populate_fn          g_orig_populate;
static const void             *g_decal_vtable;
static const void             *g_decal_picker, *g_confirmed_picker;
typedef struct ep_decal_apply { void *tree, *material; } ep_decal_apply;
static __declspec(thread) ep_decal_apply g_decal_apply;

/* Only the synchronous GridApplyEntityTree for this property editor. The
 * inspector has just written entity+0x408, even for an unrelated edit. */
void sh_entity_props_before_tree(void *entity, void *tree)
{
    if (entity && tree && tree == g_decal_apply.tree && g_decal_apply.material)
        *(void **)((uint8_t *)entity + 0x408) = g_decal_apply.material;
}
static ep_prop_editor_fn       g_orig_apply;
static ep_prop_editor_fn       g_orig_revert_all;
static ep_prop_editor_fn       g_orig_cancel;
static ep_add_toggle_fn        g_add_toggle;
static ep_hash_fn              g_hash;
static ep_decl_rebuild_fn      g_decl_rebuild;
static ep_tree_set_str_fn      g_tree_set_str;
static ep_edit_entity_fn       g_edit_entity;
static ep_apply_tree_fn        g_apply_tree;
static ep_deshare_fn           g_deshare;
static ep_read_render_model_fn g_read_render_model;
static void                  **g_common_slot;
static sh_process_heap_api     g_heap_api;
static LONG                    g_faulted;

static sh_entity_prop_catalog g_catalog;

typedef struct ep_row_state {
    sh_entity_prop_def def;
    int                orig_bool;
    int                draft_bool;
    int                had_in_orig;
    void              *widget;
} ep_row_state;

typedef struct ep_session {
    int              active;
    void            *prop_editor;
    void            *map;
    void            *panel;
    int              entity_id;
    int              last_sheet;
    int              applied;
    int              dirty_ever;
    char             sedef_name[256];
    sh_node_prop_bag orig_bag;
    ep_row_state     rows[EP_MAX_SESSION_ROWS];
    size_t           row_count;
} ep_session;

static ep_session g_session;

static void ep_fault(const char *where)
{
    if (!InterlockedExchange(&g_faulted, 1)) {
        char msg[160];
        _snprintf_s(msg, sizeof msg, _TRUNCATE,
                    "ENTITY_PROPS: native custom properties disabled after an engine exception in %s",
                    where ? where : "?");
        backend_log(msg);
    }
}

static void ep_session_clear(void)
{
    sh_node_prop_bag_free(&g_session.orig_bag);
    memset(&g_session, 0, sizeof g_session);
}

static void ep_catalog_collect_cb(void *ctx, const char *salt, const char *hash,
                                  int place, const char *extra)
{
    sh_entity_prop_catalog *cat = (sh_entity_prop_catalog *)ctx;
    sh_json_object root = {0};
    const char *editor_raw;
    (void)hash;
    if (!cat || place || !salt || !extra || !extra[0]) return;
    if (!ep_object(extra, &root)) return;
    editor_raw = sh_json_object_get(&root, "editor");
    if (editor_raw) {
        (void)sh_entity_prop_catalog_add_editor_json(cat, salt, editor_raw);
    }
    sh_json_object_free(&root);
}

static void ep_reload_catalog(void)
{
    sh_entity_prop_catalog_free(&g_catalog);
    (void)sh_modserve_each_local_editor(ep_catalog_collect_cb, &g_catalog);
}

static int ep_resolve_entity(void *prop_editor, void **out_map, int *out_ent_id,
                             void **out_defsub, char *out_sedef, size_t sedef_cap)
{
    uint8_t *pe = (uint8_t *)prop_editor;
    void *editor = NULL, *map = NULL, *ents = NULL, *ent = NULL, *sedef = NULL, *defsub = NULL;
    const char *name = NULL;
    int eid = -1;

    if (!pe) return 0;
    if (!sh_read_ptr(pe + EP_PE_EDITOR_OFF, &editor) || !editor) return 0;
    if (!sh_read_i32(pe + EP_PE_ENT_ID_OFF, &eid) || eid < 0 || eid >= 1000000) return 0;
    if (!sh_read_ptr((const uint8_t *)editor + EP_ED_MAP_OFF, &map) || !map) return 0;
    if (!sh_read_ptr((const uint8_t *)map + EP_MAP_ENTS_OFF, &ents) || !ents) return 0;
    if (!sh_read_ptr((const uint8_t *)ents + (size_t)eid * sizeof(void *), &ent) || !ent) return 0;
    if (!sh_read_ptr((const uint8_t *)ent + EP_ENT_SEDEF_OFF, &sedef) || !sedef) return 0;
    if (!sh_read_ptr((const uint8_t *)sedef + EP_SEDEF_NAME_OFF, &name) || !name) return 0;
    if (!sh_read_ptr((const uint8_t *)ent + EP_ENT_DEFSUB_OFF, &defsub) || !defsub) return 0;

    if (out_map) *out_map = map;
    if (out_ent_id) *out_ent_id = eid;
    if (out_defsub) *out_defsub = defsub;
    if (out_sedef && sedef_cap) {
        out_sedef[0] = 0;
        __try {
            if (name[0]) strncpy_s(out_sedef, sedef_cap, name, _TRUNCATE);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return 0;
        }
    }
    return 1;
}

static char *ep_read_defsub_text(void *defsub)
{
    int len = 0;
    void *ptr = NULL;
    char *buf;
    if (!defsub || !sh_read_i32((const uint8_t *)defsub + EP_DEFSUB_LEN_OFF, &len) ||
        len < 0 || len > 4 * 1024 * 1024) return NULL;
    if (!len) return sh_text("");
    if (!sh_read_ptr((const uint8_t *)defsub + EP_DEFSUB_PTR_OFF, &ptr) || !ptr) return NULL;
    buf = (char *)malloc((size_t)len + 1u);
    if (!buf) return NULL;
    if (!sh_safe_read(ptr, buf, (size_t)len) || memchr(buf, 0, (size_t)len - 1u)) {
        free(buf);
        return NULL;
    }
    buf[len] = 0;
    return buf;
}

static void *ep_deshare_defsub_by_id(void *map, int eid)
{
    void *ents = NULL, *ent = NULL, *defsub = NULL;
    uint32_t count = 0;
    if (!map || eid < 0 || eid >= 1000000) return NULL;
    if (!sh_read_ptr((const uint8_t *)map + EP_MAP_ENTS_OFF, &ents) || !ents) return NULL;
    if (!sh_read_u32((const uint8_t *)map + EP_MAP_ENTS_COUNT_OFF, &count) || (uint32_t)eid >= count) return NULL;
    if (!sh_apply_engine_deshare((void **)ents + eid)) return NULL;
    if (!sh_read_ptr((const uint8_t *)ents + (size_t)eid * sizeof(void *), &ent) || !ent) return NULL;
    if (!sh_read_ptr((const uint8_t *)ent + EP_ENT_DEFSUB_OFF, &defsub) || !defsub) return NULL;
    return defsub;
}

static void ep_apply_field_overrides(void *prop_editor, void *map, int eid,
                                     const ep_row_state *rows, size_t row_count, int use_orig)
{
    void *tree = NULL, *editor = NULL, *grid_mgr = NULL, *ents = NULL, *common = NULL, *ti = NULL;
    void *edit_ent = NULL, *deshared = NULL;
    int any_ov = 0, applied = 0;
    size_t i, j;
    sh_process_heap_scope heap;
    int entered = 0;

    if (!prop_editor || !map || eid < 0 || !rows || !row_count) return;
    if (!g_tree_set_str || !g_edit_entity || !g_apply_tree || !g_deshare || !g_read_render_model || !g_common_slot)
        return;

    for (i = 0; i < row_count; ++i) {
        if (rows[i].def.when_true_count > 0 || rows[i].def.when_false_count > 0) {
            any_ov = 1;
            break;
        }
    }
    if (!any_ov) return;

    if (!sh_read_ptr((const uint8_t *)prop_editor, &tree) || !tree) return;
    if (!sh_read_ptr((const uint8_t *)prop_editor + EP_PE_EDITOR_OFF, &editor) || !editor) return;
    if (!sh_read_ptr((const uint8_t *)editor + EP_ED_GRID_MGR_OFF, &grid_mgr) || !grid_mgr) return;
    if (!sh_read_ptr((const uint8_t *)map + EP_MAP_ENTS_OFF, &ents) || !ents) return;
    if (!sh_read_ptr((const uint8_t *)g_common_slot, &common) || !common) return;

    entered = sh_process_heap_enter(&g_heap_api, &heap);
    if (!entered) return;
    __try {
        typedef void *(*get_typeinfo_fn)(void *);
        void **vt = *(void ***)common;
        get_typeinfo_fn get_ti = vt ? (get_typeinfo_fn)vt[EP_COMMON_VT_TYPEINFO / sizeof(void *)] : NULL;
        ti = get_ti ? get_ti(common) : NULL;
        if (ti) {
            for (i = 0; i < row_count; ++i) {
                const ep_row_state *r = &rows[i];
                int val = use_orig ? r->orig_bool : r->draft_bool;
                const sh_entity_prop_override *ovs = val ? r->def.when_true : r->def.when_false;
                size_t nov = val ? r->def.when_true_count : r->def.when_false_count;
                for (j = 0; j < nov; ++j) {
                    if (g_tree_set_str(tree, ovs[j].path, ovs[j].value, ti)) {
                        applied = 1;
                    }
                }
            }
            if (applied) {
                edit_ent = g_edit_entity(grid_mgr, eid);
                if (edit_ent) g_apply_tree(edit_ent, tree);
                deshared = g_deshare((uint8_t *)ents + (size_t)eid * sizeof(void *));
                if (deshared) g_read_render_model(deshared, tree);
            }
        }
    } __finally {
        (void)sh_process_heap_leave(&heap);
    }
}

static void ep_write_defsub_bag(void *defsub, const sh_node_prop_bag *bag)
{
    char *cur, *patched;
    sh_process_heap_scope heap;
    int entered;
    if (!defsub || !g_decl_rebuild) return;
    cur = ep_read_defsub_text(defsub);
    if (!cur) return;
    /* Prepared editor text can include the inherit's fields. Save the same instance
     * delta as the native source editor, so a toggle cannot pin inherited values. */
    if (cur[0]) sh_iface_declsource_own_state(defsub, cur, (int)strlen(cur));
    patched = sh_entity_props_patch_decl(cur, bag);
    if (patched && strcmp(patched, cur) != 0) {
        entered = sh_process_heap_enter(&g_heap_api, &heap);
        if (entered) {
            __try { g_decl_rebuild(defsub, patched, 1); }
            __finally { (void)sh_process_heap_leave(&heap); }
        }
    }
    free(patched);
    free(cur);
}

static int ep_row_dirty(const ep_row_state *r)
{
    return (r->draft_bool != 0) != (r->orig_bool != 0);
}

static void ep_refresh_widgets(void)
{
    size_t i;
    for (i = 0; i < g_session.row_count; ++i) {
        uint8_t *w = (uint8_t *)g_session.rows[i].widget;
        unsigned char on;
        if (!w) continue;
        on = (unsigned char)(g_session.rows[i].draft_bool != 0);
        if (w[0xD0] != on) {
            (*(ep_toggle_set_fn *)(*(uintptr_t *)w + 0x28))(w, on);
        }
        w[0xC8] = (unsigned char)ep_row_dirty(&g_session.rows[i]);
    }
}

static int ep_property_changed(void *panel, void *widget, int action)
{
    unsigned id;
    size_t idx;
    if (InterlockedCompareExchange(&g_faulted, 0, 0) || !widget) return 0;
    __try {
        /* A picker confirms with 100 even when the user picks row zero. */
        if (action == 100 && widget == g_decal_picker) g_confirmed_picker = widget;
        else if (action == -100 && g_confirmed_picker == widget) g_confirmed_picker = NULL;
        id = *(const unsigned *)((const uint8_t *)widget + 0x40u);
        if (id < EP_ROW_ID_BASE || id - EP_ROW_ID_BASE >= EP_MAX_SESSION_ROWS) return 0;
        idx = (size_t)(id - EP_ROW_ID_BASE);
        if (g_session.active && panel == g_session.panel && idx < g_session.row_count &&
            widget == g_session.rows[idx].widget) {
            ep_row_state *r = &g_session.rows[idx];
            if (action == -100) {
                r->draft_bool = r->orig_bool;
            } else {
                r->draft_bool = (((const uint8_t *)widget)[0xD0] != 0) ? 1 : 0;
            }
            if (ep_row_dirty(r)) g_session.dirty_ever = 1;
            ep_refresh_widgets();
        }
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ep_fault("changed");
        return 1;
    }
}

static void detour_obj_props_populate(void *prop_editor, void *panel)
{
    void *map = NULL, *defsub = NULL;
    int eid = -1, sheet_idx = 0;
    char sedef_name[256] = "";
    size_t matches[EP_MAX_SESSION_ROWS], nmatch = 0, i;

    g_decal_picker = g_confirmed_picker = NULL;
    g_orig_populate(prop_editor, panel);
    if (InterlockedCompareExchange(&g_faulted, 0, 0)) return;
    if (!prop_editor || !panel || !g_add_toggle || !g_hash) return;

    __try {
        const uint8_t *decal = ep_decal_inspector(prop_editor, g_decal_vtable);
        if (decal) g_decal_picker = *(const void *const *)(decal + 0x568);
        if (!sh_read_i32((const uint8_t *)prop_editor + EP_PE_SHEET_IDX_OFF, &sheet_idx)) return;
        if (!ep_resolve_entity(prop_editor, &map, &eid, &defsub, sedef_name, sizeof sedef_name)) return;
        if (!sedef_name[0]) return;

        ep_reload_catalog();
        nmatch = sh_entity_prop_catalog_find(&g_catalog, sedef_name, matches, EP_MAX_SESSION_ROWS);
        if (nmatch == 0) {
            if (g_session.active && g_session.prop_editor == prop_editor) ep_session_clear();
            return;
        }
        if (nmatch > EP_MAX_SESSION_ROWS) nmatch = EP_MAX_SESSION_ROWS;

        /* Start a fresh edit session if this is a new entity/editor or reopened after Accept. */
        if (!g_session.active ||
            g_session.prop_editor != prop_editor ||
            g_session.map != map ||
            g_session.entity_id != eid ||
            !ep_ieq(g_session.sedef_name, sedef_name) ||
            (sheet_idx <= 0 && g_session.last_sheet <= 0 && g_session.applied)) {
            char *decl_text;
            ep_session_clear();
            g_session.active = 1;
            g_session.prop_editor = prop_editor;
            g_session.map = map;
            g_session.entity_id = eid;
            strncpy_s(g_session.sedef_name, sizeof g_session.sedef_name, sedef_name, _TRUNCATE);

            decl_text = ep_read_defsub_text(defsub);
            if (decl_text && decl_text[0]) {
                (void)sh_script_node_parse_props_decl(decl_text, strlen(decl_text), &g_session.orig_bag);
            }
            free(decl_text);

            g_session.row_count = 0;
            for (i = 0; i < nmatch; ++i) {
                const sh_entity_prop_def *d = &g_catalog.items[matches[i]];
                int val = d->default_bool;
                int had = 0;
                if (d->type != SH_EPROP_BOOL) continue; /* Native toggle injection for bool rows. */
                if (sh_node_prop_get_bool(&g_session.orig_bag, d->key, &val)) {
                    had = 1;
                } else {
                    val = d->default_bool;
                }
                g_session.rows[g_session.row_count].def = *d;
                g_session.rows[g_session.row_count].orig_bool = val ? 1 : 0;
                g_session.rows[g_session.row_count].draft_bool = val ? 1 : 0;
                g_session.rows[g_session.row_count].had_in_orig = had;
                g_session.rows[g_session.row_count].widget = NULL;
                g_session.row_count++;
            }
        }

        g_session.panel = panel;
        g_session.last_sheet = sheet_idx;
        g_session.applied = 0;
        for (i = 0; i < g_session.row_count; ++i) g_session.rows[i].widget = NULL;

        /* Inject custom controls only on the first property sheet (or all-sheets view). */
        if (sheet_idx > 0) return;

        for (i = 0; i < g_session.row_count; ++i) {
            ep_row_state *r = &g_session.rows[i];
            uint32_t label = g_hash(r->def.title_tag);
            uint32_t help = g_hash(r->def.desc_tag[0] ? r->def.desc_tag : r->def.title_tag);
            char *caption = sh_strids_label(r->def.title_tag);
            unsigned id = EP_ROW_ID_BASE + (unsigned)i;
            uint8_t *p = (uint8_t *)panel;
            int before = *(int *)(p + 0x200u);
            int after;
            uint8_t *v;

            g_add_toggle(panel, (int)id, (caption && caption[0]) ? caption : r->def.key,
                         &label, &help, 1, (unsigned char)(r->orig_bool != 0), NULL, NULL);
            free(caption);
            after = *(int *)(p + 0x200u);
            if (after == before + 1 && after >= 1) {
                v = (*(uint8_t ***)(p + 0x1F8u))[after - 1];
                if (v && *(unsigned *)(v + 0x40u) == id) {
                    r->widget = v;
                }
            }
        }
        ep_refresh_widgets();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ep_fault("populate");
        ep_session_clear();
    }
}

static void detour_obj_props_apply(void *prop_editor)
{
    void *map = NULL, *defsub = NULL;
    int eid = -1;
    char sedef_name[256] = "";
    sh_node_prop_bag saved_bag;
    int had_entity = 0, session_match = 0, any_changed = 0;
    ep_decal_apply previous = g_decal_apply, decal = {0};
    size_t i;

    memset(&saved_bag, 0, sizeof saved_bag);

    /* Capture existing sh_props BEFORE GridApplyEntityTree regenerates defsub decl text. */
    if (!InterlockedCompareExchange(&g_faulted, 0, 0) && prop_editor) {
        __try {
            decal.tree = *(void **)prop_editor;
            decal.material = sh_entity_props_decal_original(prop_editor, g_decal_vtable, g_confirmed_picker);
            had_entity = ep_resolve_entity(prop_editor, &map, &eid, &defsub, sedef_name, sizeof sedef_name);
            if (had_entity && defsub) {
                char *before_text = ep_read_defsub_text(defsub);
                if (before_text && before_text[0]) {
                    (void)sh_script_node_parse_props_decl(before_text, strlen(before_text), &saved_bag);
                }
                free(before_text);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ep_fault("apply-pre");
            had_entity = 0;
        }
    }

    g_decal_apply = decal;
    __try {
        g_orig_apply(prop_editor);
    } __finally {
        g_decal_apply = previous;
    }

    if (InterlockedCompareExchange(&g_faulted, 0, 0) || !had_entity || !defsub) {
        sh_node_prop_bag_free(&saved_bag);
        return;
    }

    __try {
        session_match = g_session.active && g_session.prop_editor == prop_editor &&
                        g_session.map == map && g_session.entity_id == eid;
        if (session_match) {
            for (i = 0; i < g_session.row_count; ++i) {
                ep_row_state *r = &g_session.rows[i];
                if (ep_row_dirty(r)) any_changed = 1;
                if (r->had_in_orig || ep_row_dirty(r) || r->draft_bool != r->def.default_bool) {
                    (void)sh_entity_props_bag_set_bool(&saved_bag, r->def.key, r->draft_bool);
                }
            }
            ep_apply_field_overrides(prop_editor, map, eid, g_session.rows, g_session.row_count, 0);
            g_session.applied = 1;
        }

        if (saved_bag.count > 0 || (session_match && any_changed)) {
            void *live_defsub = ep_deshare_defsub_by_id(map, eid);
            ep_write_defsub_bag(live_defsub, &saved_bag);
        }
        if (session_match && (any_changed || g_session.dirty_ever)) {
            (void)sh_editor_mark_modified_no_undo();
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ep_fault("apply-post");
    }
    sh_node_prop_bag_free(&saved_bag);
}

static void detour_obj_props_revert_all(void *prop_editor)
{
    void *map = NULL, *defsub = NULL;
    int eid = -1;
    int session_match = 0;
    sh_node_prop_bag restore_bag;

    memset(&restore_bag, 0, sizeof restore_bag);
    if (!InterlockedCompareExchange(&g_faulted, 0, 0) && prop_editor) {
        __try {
            if (ep_resolve_entity(prop_editor, &map, &eid, &defsub, NULL, 0) && defsub) {
                session_match = g_session.active && g_session.prop_editor == prop_editor &&
                                g_session.map == map && g_session.entity_id == eid;
                if (session_match) {
                    (void)sh_entity_props_bag_copy(&restore_bag, &g_session.orig_bag);
                } else {
                    char *cur = ep_read_defsub_text(defsub);
                    if (cur && cur[0]) {
                        (void)sh_script_node_parse_props_decl(cur, strlen(cur), &restore_bag);
                    }
                    free(cur);
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ep_fault("revert-pre");
            defsub = NULL;
        }
    }

    g_orig_revert_all(prop_editor);

    if (!InterlockedCompareExchange(&g_faulted, 0, 0) && map && eid >= 0) {
        __try {
            if (session_match) {
                ep_apply_field_overrides(prop_editor, map, eid, g_session.rows, g_session.row_count, 1);
            }
            if (restore_bag.count > 0 || session_match) {
                void *live_defsub = ep_deshare_defsub_by_id(map, eid);
                if (live_defsub) {
                    ep_write_defsub_bag(live_defsub, &restore_bag);
                }
            }
            if (session_match) ep_session_clear();
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ep_fault("revert-post");
        }
    }
    sh_node_prop_bag_free(&restore_bag);
}

static void detour_obj_props_cancel(void *prop_editor)
{
    void *map = NULL, *defsub = NULL;
    int eid = -1;
    int session_match = 0;

    g_orig_cancel(prop_editor);
    if (InterlockedCompareExchange(&g_faulted, 0, 0) || !prop_editor) return;

    __try {
        if (ep_resolve_entity(prop_editor, &map, &eid, &defsub, NULL, 0) && defsub) {
            session_match = g_session.active && g_session.prop_editor == prop_editor &&
                            g_session.map == map && g_session.entity_id == eid;
            if (session_match) {
                /* If a sheet switch wrote draft sh_props before cancel, restore original snapshot. */
                if (g_session.applied) {
                    ep_apply_field_overrides(prop_editor, map, eid, g_session.rows, g_session.row_count, 1);
                    ep_write_defsub_bag(ep_deshare_defsub_by_id(map, eid), &g_session.orig_bag);
                }
                ep_session_clear();
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ep_fault("cancel");
    }
}

int sh_entity_props_install(const sig_result *results, size_t count, const uint8_t *module_base)
{
    const sig_result *s_pop, *s_apply, *s_rev, *s_cancel, *s_toggle, *s_hash, *s_rebuild;
    const sig_result *s_tstr, *s_eent, *s_atree, *s_deshare, *s_rmodel;
    if (g_orig_populate && hook_is_installed((void *)g_orig_populate)) return 1;
    if (!sh_native_property_hook_install(results, count)) return 0;

    s_pop     = sig_ok(results, count, "ObjectPropertiesPopulate");
    s_apply   = sig_ok(results, count, "ObjectPropertiesApply");
    s_rev     = sig_ok(results, count, "ObjectPropertiesRevertAll");
    s_cancel  = sig_ok(results, count, "ObjectPropertiesCancel");
    s_toggle  = sig_ok(results, count, "RenderAddToggle");
    s_hash    = sig_ok(results, count, "StridsHash");
    s_rebuild = sig_ok(results, count, "DeclSourceRebuild");
    if (!s_pop || !s_apply || !s_rev || !s_cancel || !s_toggle || !s_hash || !s_rebuild) return 0;

    {
        uint32_t rva = SH_RVA(0x235bc60u, 0x23759b0u);
        g_decal_vtable = module_base && rva ? module_base + rva : NULL;
    }
    g_add_toggle   = (ep_add_toggle_fn)s_toggle->addr;
    g_hash         = (ep_hash_fn)s_hash->addr;
    g_decl_rebuild = (ep_decl_rebuild_fn)s_rebuild->addr;

    s_tstr    = sig_ok(results, count, "GridTreeSetString");
    s_eent    = sig_ok(results, count, "GridEditEntity");
    s_atree   = sig_ok(results, count, "GridApplyEntityTree");
    s_deshare = sig_ok(results, count, "EntityDeshare");
    s_rmodel  = sig_ok(results, count, "GridReadRenderModel");
    if (s_tstr && s_eent && s_atree && s_deshare && s_rmodel && module_base) {
        g_tree_set_str      = (ep_tree_set_str_fn)s_tstr->addr;
        g_edit_entity       = (ep_edit_entity_fn)s_eent->addr;
        g_apply_tree        = (ep_apply_tree_fn)s_atree->addr;
        g_deshare           = (ep_deshare_fn)s_deshare->addr;
        g_read_render_model = (ep_read_render_model_fn)s_rmodel->addr;
        g_common_slot       = (void **)glb_resolve(module_base, "validator_manager", NULL);
    }
    memset(&g_heap_api, 0, sizeof g_heap_api);
    {
        const sig_result *s_mg = sig_ok(results, count, "MemLocalGet");
        const sig_result *s_mp = sig_ok(results, count, "MemLocalPushHeap");
        const sig_result *s_mo = sig_ok(results, count, "MemLocalPopHeap");
        if (s_mg && s_mp && s_mo) {
            g_heap_api.get  = (void *(*)(void))s_mg->addr;
            g_heap_api.push = (void (*)(void *, int))s_mp->addr;
            g_heap_api.pop  = (void (*)(void *))s_mo->addr;
        }
    }

    g_orig_populate   = (ep_populate_fn)hook_prepare((void *)s_pop->addr, (void *)detour_obj_props_populate, 17);
    g_orig_apply      = (ep_prop_editor_fn)hook_prepare((void *)s_apply->addr, (void *)detour_obj_props_apply, 15);
    g_orig_revert_all = (ep_prop_editor_fn)hook_prepare((void *)s_rev->addr, (void *)detour_obj_props_revert_all, 15);
    g_orig_cancel     = (ep_prop_editor_fn)hook_prepare((void *)s_cancel->addr, (void *)detour_obj_props_cancel, 15);

    if (g_orig_populate && g_orig_apply && g_orig_revert_all && g_orig_cancel &&
        hook_commit((void *)g_orig_populate) == B2_PATCH_OK &&
        hook_commit((void *)g_orig_apply) == B2_PATCH_OK &&
        hook_commit((void *)g_orig_revert_all) == B2_PATCH_OK &&
        hook_commit((void *)g_orig_cancel) == B2_PATCH_OK &&
        sh_grid_editor_set_property_handler(ep_property_changed)) {
        backend_log("ENTITY_PROPS: native per-entity custom properties installed");
        return 1;
    }

    if (g_orig_cancel && hook_unpatch((void *)g_orig_cancel)) g_orig_cancel = NULL;
    if (g_orig_revert_all && hook_unpatch((void *)g_orig_revert_all)) g_orig_revert_all = NULL;
    if (g_orig_apply && hook_unpatch((void *)g_orig_apply)) g_orig_apply = NULL;
    if (g_orig_populate && hook_unpatch((void *)g_orig_populate)) g_orig_populate = NULL;
    return 0;
}

#endif /* !SH_ENTITY_PROPS_PURE */
