#ifndef SH_EDITOR_PANEL_SCHEMA_H
#define SH_EDITOR_PANEL_SCHEMA_H
#include "config_json.h"
#include "mp_json.h"
#include "editor_ids.h"
#include "entity_property_limits.h"
#include "../common/text.h"

static inline int ep_object(const char *raw, sh_json_object *o)
{
    return raw && sh_json_parse_object(raw, strlen(raw), 32, o);
}

static inline int ep_identifier(const char *s)
{
    return s && *s && s[strspn(s, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_./:-[]#@")] == 0;
}

static inline char *ep_string(const char *raw)
{
    size_t n;
    char *s;
    if (!raw || *raw != '"') return NULL;
    n = strlen(raw);
    s = (char *)malloc(n);
    if (s && (!sh_json_decode_string(raw, n, s, n, &n) || strlen(s) != n)) { free(s); s = NULL; }
    return s;
}

static inline char *ep_tag(const char *salt, const char *key)
{
    size_t n = strlen(salt) + strlen(key) + 7;
    char *tag = (char *)malloc(n);
    if (tag && !sh_editor_string_tag(salt, key, tag, n)) { free(tag); return NULL; }
    return tag;
}

static inline int ep_problem(char *cause, size_t cap, const char *id, const char *member)
{
    if (cause && cap) snprintf(cause, cap, "Editor entry '%s' has an invalid '%s'.", id, member);
    return 0;
}

enum ep_kind { EP_SHEET, EP_PROPERTY, EP_SETTING };

static inline int ep_validate(const char *raw, enum ep_kind kind, char *cause, size_t cap)
{
    sh_json_object map = {0}, row = {0};
    size_t i, j;
    int ok = 0;
    if (!ep_object(raw, &map)) return ep_problem(cause, cap, "panel", "object");
    for (i = 0; i < map.count; ++i) {
        const char *id = map.members[i].key;
        if (strlen(id) != map.members[i].key_length || !ep_identifier(id) ||
            (kind == EP_SETTING && strpbrk(id, "/:#[]")) || !ep_object(map.members[i].value_json, &row)) {
            ep_problem(cause, cap, id, "id or object");
            goto done;
        }
        for (j = 0; j < row.count; ++j) {
            const char *key = row.members[j].key, *value = row.members[j].value_json;
            char *s;
            if (strlen(key) != row.members[j].key_length) { ep_problem(cause, cap, id, "field"); goto done; }
            if (kind == EP_SHEET && !strcmp(key, "properties")) {
                if (!ep_validate(value, EP_PROPERTY, cause, cap)) goto done;
                continue;
            }
            if (kind == EP_SHEET && !strcmp(key, "when")) {
                sh_json_object condition = {0};
                int valid = ep_object(value, &condition) && condition.count == 1 &&
                    ep_identifier(condition.members[0].key) && !strpbrk(condition.members[0].key, "/:#[]") &&
                    strlen(condition.members[0].key) == condition.members[0].key_length &&
                    (!strcmp(condition.members[0].value_json, "true") || !strcmp(condition.members[0].value_json, "false"));
                sh_json_object_free(&condition);
                if (!valid) { ep_problem(cause, cap, id, "when"); goto done; }
                continue;
            }
            if (kind == EP_SETTING && !strcmp(key, "default") && (!strcmp(value, "true") || !strcmp(value, "false"))) continue;
            s = ep_string(value);
            if (!ep_identifier(s) ||
                ((!strcmp(key, "title") || !strcmp(key, "description")) &&
                 !sh_editor_id_valid(!_strnicmp(s, "#str_", 5) ? s + 5 : s)) ||
                !( !strcmp(key, "title") || !strcmp(key, "description") ||
                  (kind != EP_SETTING && (!strcmp(key, "before") || !strcmp(key, "after"))) ||
                  (kind == EP_PROPERTY && !strcmp(key, "inspector")) ||
                  (kind == EP_SETTING && !strcmp(key, "scope") && (!strcmp(s, "map") || !strcmp(s, "editor"))) )) {
                free(s);
                ep_problem(cause, cap, id, key);
                goto done;
            }
            free(s);
        }
        if (sh_json_object_get(&row, "before") && sh_json_object_get(&row, "after")) {
            ep_problem(cause, cap, id, "before and after"); goto done;
        }
        if (kind == EP_SETTING && (!sh_json_object_get(&row, "scope") || !sh_json_object_get(&row, "title"))) {
            ep_problem(cause, cap, id, "scope or title"); goto done;
        }
        sh_json_object_free(&row);
    }
    ok = 1;
done:
    sh_json_object_free(&row);
    sh_json_object_free(&map);
    return ok;
}

static inline int sh_editor_sheets_validate(const char *sheets, char *cause, size_t cap)
{
    return ep_validate(sheets, EP_SHEET, cause, cap);
}
static inline int sh_editor_sheets_check_conditions(const char *sheets, const char *settings, char *cause, size_t cap)
{
    sh_json_object pages = {0}, defs = {0}, page = {0}, cond = {0}, decl = {0};
    size_t i;
    int ok = 0;
    if (!ep_object(sheets, &pages)) goto done;
    if (settings && !ep_object(settings, &defs)) goto done;
    for (i = 0; i < pages.count; ++i) {
        const char *raw, *scope;
        if (!ep_object(pages.members[i].value_json, &page)) goto done;
        raw = sh_json_object_get(&page, "when");
        if (raw) {
            if (!ep_object(raw, &cond) || cond.count != 1 ||
                !ep_object(sh_json_object_get(&defs, cond.members[0].key), &decl) ||
                !(scope = sh_json_object_get(&decl, "scope")) || strcmp(scope, "\"editor\"")) {
                if (cause && cap) snprintf(cause, cap, "Sheet '%s' needs an editor setting named '%s'.",
                    pages.members[i].key, cond.count ? cond.members[0].key : "");
                goto done;
            }
            sh_json_object_free(&cond);
            sh_json_object_free(&decl);
        }
        sh_json_object_free(&page);
    }
    ok = 1;
done:
    sh_json_object_free(&page);
    sh_json_object_free(&cond);
    sh_json_object_free(&decl);
    sh_json_object_free(&defs);
    sh_json_object_free(&pages);
    return ok;
}

static inline int sh_editor_settings_validate(const char *settings, char *cause, size_t cap)
{
    return ep_validate(settings, EP_SETTING, cause, cap);
}

static inline int ep_option_text(const mpj *s, size_t cap)
{
    return s && s->type == MPJ_STR && s->len && s->len < cap && strlen(s->text) == s->len;
}

static inline int ep_option_tag(const mpj *s)
{
    return ep_option_text(s, 128) && sh_editor_id_valid(
        !_strnicmp(s->text, "#str_", 5) ? s->text + 5 : s->text);
}

/* One parser for bundle validation and the runtime catalog. The surrounding
 * strict JSON parser already rejects duplicate object members. */
static inline mpj *ep_options(const char *raw)
{
    mpj *list = raw ? mpj_parse_decoded(raw, strlen(raw), 8) : NULL;
    int i, j;
    if (!list || list->type != MPJ_ARR || !list->n || list->n > SH_EPROP_MAX_OPTIONS) goto bad;
    for (i = 0; i < list->n; i++) {
        mpj *row = list->items[i], *key = mpj_get(row, "key"), *value = mpj_get(row, "value");
        mpj *desc = mpj_get(row, "description"), *over = mpj_get(row, "overrides");
        mpj *when = mpj_get(row, "when_selected");
        if (row->type != MPJ_OBJ || !!key == !!value || (over && when) ||
            row->n != 2 + !!desc + !!over + !!when || !ep_option_tag(mpj_get(row, "title")) ||
            (desc && !ep_option_tag(desc))) goto bad;
        if (!value) value = key;
        if (!ep_option_text(value, 128)) goto bad;
        for (j = 0; j < i; j++) {
            mpj *prev = list->items[j];
            if (mpj_str_is(mpj_get(prev, "key"), value->text) ||
                mpj_str_is(mpj_get(prev, "value"), value->text)) goto bad;
        }
        if (!over) over = when;
        if (!over) continue;
        if (over->type != MPJ_OBJ || over->n > SH_EPROP_MAX_OVERRIDES) goto bad;
        for (j = 0; j < over->n; j++) {
            const mpj *v = over->items[j];
            if (!over->klens[j] || over->klens[j] >= 128 || strlen(over->keys[j]) != over->klens[j] ||
                v->type != MPJ_STR || v->len >= 256 || strlen(v->text) != v->len) goto bad;
        }
    }
    return list;
bad:
    mpj_free(list);
    return NULL;
}

static inline int sh_editor_entity_props_validate(const char *props_map, char *cause, size_t cap)
{
    sh_json_object map = {0}, row = {0};
    size_t i, j;
    int ok = 0;
    if (!ep_object(props_map, &map)) return ep_problem(cause, cap, "entity_properties", "object");
    for (i = 0; i < map.count; ++i) {
        const char *id = map.members[i].key;
        const char *raw_type, *raw_def;
        char *type_s = NULL;
        int is_bool = 1, is_num = 0, is_enum = 0;
        if (strlen(id) != map.members[i].key_length || !ep_identifier(id) ||
            strpbrk(id, "/:#[]") || !ep_object(map.members[i].value_json, &row)) {
            ep_problem(cause, cap, id, "id or object");
            goto done;
        }
        raw_type = sh_json_object_get(&row, "type");
        if (raw_type) {
            type_s = ep_string(raw_type);
            if (!type_s ||
                (strcmp(type_s, "bool") && strcmp(type_s, "boolean") &&
                 strcmp(type_s, "int") && strcmp(type_s, "integer") &&
                 strcmp(type_s, "float") && strcmp(type_s, "number") &&
                 strcmp(type_s, "enum"))) {
                free(type_s);
                ep_problem(cause, cap, id, "type");
                goto done;
            }
            is_bool = (!strcmp(type_s, "bool") || !strcmp(type_s, "boolean"));
            is_num  = (!strcmp(type_s, "int") || !strcmp(type_s, "integer") ||
                       !strcmp(type_s, "float") || !strcmp(type_s, "number"));
            is_enum = !strcmp(type_s, "enum");
            free(type_s);
        }
        for (j = 0; j < row.count; ++j) {
            const char *key = row.members[j].key, *value = row.members[j].value_json;
            char *s;
            if (strlen(key) != row.members[j].key_length) { ep_problem(cause, cap, id, "field"); goto done; }
            if (!strcmp(key, "type")) continue;
            if (!strcmp(key, "default")) continue;
            if ((!strcmp(key, "min") || !strcmp(key, "max") || !strcmp(key, "step")) && is_num) {
                sh_json_kind kind;
                if (!sh_json_validate(value, strlen(value), 2, &kind) || kind != SH_JSON_NUMBER) {
                    ep_problem(cause, cap, id, key); goto done;
                }
                continue;
            }
            if (!strcmp(key, "options") && is_enum) {
                mpj *options = ep_options(value);
                if (!options) {
                    ep_problem(cause, cap, id, "options"); goto done;
                }
                mpj_free(options);
                continue;
            }
            if ((!strcmp(key, "when_true") || !strcmp(key, "when_false")) && is_bool) {
                sh_json_object ov = {0};
                size_t k;
                if (!ep_object(value, &ov) || ov.count > 8) {
                    sh_json_object_free(&ov);
                    ep_problem(cause, cap, id, key); goto done;
                }
                for (k = 0; k < ov.count; ++k) {
                    const char *fp = ov.members[k].key;
                    char *fv = ep_string(ov.members[k].value_json);
                    if (!fp || !fp[0] || strlen(fp) != ov.members[k].key_length || strlen(fp) >= 128 ||
                        !fv || strlen(fv) >= 256) {
                        free(fv);
                        sh_json_object_free(&ov);
                        ep_problem(cause, cap, id, key); goto done;
                    }
                    free(fv);
                }
                sh_json_object_free(&ov);
                continue;
            }
            s = ep_string(value);
            if (!ep_identifier(s) ||
                !((!strcmp(key, "title") || !strcmp(key, "description")) &&
                  sh_editor_id_valid(!_strnicmp(s, "#str_", 5) ? s + 5 : s))) {
                free(s);
                ep_problem(cause, cap, id, key);
                goto done;
            }
            free(s);
        }
        if (!sh_json_object_get(&row, "title")) {
            ep_problem(cause, cap, id, "title"); goto done;
        }
        raw_def = sh_json_object_get(&row, "default");
        if (raw_def) {
            sh_json_kind kind;
            if (is_bool) {
                if (strcmp(raw_def, "true") && strcmp(raw_def, "false")) {
                    ep_problem(cause, cap, id, "default"); goto done;
                }
            } else if (is_num) {
                if (!sh_json_validate(raw_def, strlen(raw_def), 2, &kind) || kind != SH_JSON_NUMBER) {
                    ep_problem(cause, cap, id, "default"); goto done;
                }
            } else if (is_enum) {
                if (!sh_json_validate(raw_def, strlen(raw_def), 2, &kind) || kind != SH_JSON_STRING) {
                    ep_problem(cause, cap, id, "default"); goto done;
                }
            }
        }
        if (is_enum && !sh_json_object_get(&row, "options")) {
            ep_problem(cause, cap, id, "options"); goto done;
        }
        sh_json_object_free(&row);
    }
    ok = 1;
done:
    sh_json_object_free(&row);
    sh_json_object_free(&map);
    return ok;
}
#endif
