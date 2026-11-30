#include "editor_settings.h"
#include "editor_sheets.h"
#include "editor_panel_schema.h"
#include "settings_tab.h"
#include "modserve.h"
#include "config.h"
#include "map_settings.h"
#include "strids.h"
#include "editor_undo.h"
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void backend_log(const char *message);

static int es_parse_number(const char *raw, double *out)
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

static int es_parse_type_field(const sh_json_object *fields, sh_setting_type *out_type)
{
    const char *raw = sh_json_object_get(fields, "type");
    char *name;
    int ok;
    if (!raw) {
        if (out_type) *out_type = SH_SETTING_BOOL;
        return 1;
    }
    name = ep_string(raw);
    if (!name) return 0;
    ok = sh_setting_type_parse(name, out_type);
    free(name);
    return ok;
}

static int es_parse_range(const sh_json_object *fields, sh_setting_type type, sh_setting_range *out)
{
    const char *rmin = sh_json_object_get(fields, "min");
    const char *rmax = sh_json_object_get(fields, "max");
    const char *rstep = sh_json_object_get(fields, "step");
    memset(out, 0, sizeof *out);
    if ((rmin || rmax || rstep) && type != SH_SETTING_INT && type != SH_SETTING_FLOAT) return 0;
    if (rmin) {
        if (!es_parse_number(rmin, &out->min)) return 0;
        out->has_min = 1;
    }
    if (rmax) {
        if (!es_parse_number(rmax, &out->max)) return 0;
        out->has_max = 1;
    }
    if (out->has_min && out->has_max && out->min > out->max) return 0;
    if (rstep) {
        if (!es_parse_number(rstep, &out->step) || out->step <= 0.0) return 0;
        out->has_step = 1;
    }
    return 1;
}

static int es_parse_default(const sh_json_object *fields, sh_setting_type type,
                            const sh_setting_range *range,
                            const sh_setting_option *options, size_t option_count,
                            sh_setting_value *out)
{
    const char *raw = sh_json_object_get(fields, "default");
    sh_setting_value_init(out, type);
    if (!raw) {
        if (type == SH_SETTING_ENUM && options && option_count) {
            out->s = sh_text(options[0].value);
            return out->s != NULL;
        }
        if (type == SH_SETTING_STRING || type == SH_SETTING_DECL) {
            out->s = sh_text("");
            return out->s != NULL;
        }
        if ((type == SH_SETTING_INT || type == SH_SETTING_FLOAT) && range) {
            (void)sh_setting_value_clamp(out, range);
        }
        return 1;
    }
    return sh_setting_value_parse_json(type, raw, strlen(raw), range, options, option_count, out);
}

int sh_editor_settings_validate_schema(const char *settings_json, char *cause, size_t cap)
{
    sh_json_object map = {0}, row = {0};
    sh_setting_option *options = NULL;
    size_t option_count = 0;
    sh_setting_value def_val;
    size_t i, j;
    int ok = 0;
    sh_setting_value_init(&def_val, SH_SETTING_BOOL);
    if (!ep_object(settings_json, &map)) return ep_problem(cause, cap, "settings", "object");
    for (i = 0; i < map.count; ++i) {
        const char *id = map.members[i].key;
        const char *raw_scope, *raw_opts;
        char *scope_s = NULL;
        sh_setting_type type = SH_SETTING_BOOL;
        sh_setting_range range;
        if (strlen(id) != map.members[i].key_length || !ep_identifier(id) ||
            strpbrk(id, "/:#[]") || !ep_object(map.members[i].value_json, &row)) {
            ep_problem(cause, cap, id, "id or object");
            goto done;
        }
        if (!es_parse_type_field(&row, &type)) {
            ep_problem(cause, cap, id, "type");
            goto done;
        }
        if (!es_parse_range(&row, type, &range)) {
            ep_problem(cause, cap, id, "min/max/step");
            goto done;
        }
        raw_opts = sh_json_object_get(&row, "options");
        if (type == SH_SETTING_ENUM) {
            if (!raw_opts || !sh_setting_parse_options_json(raw_opts, strlen(raw_opts), &options, &option_count)) {
                ep_problem(cause, cap, id, "options");
                goto done;
            }
        } else if (raw_opts) {
            ep_problem(cause, cap, id, "options");
            goto done;
        }
        for (j = 0; j < row.count; ++j) {
            const char *key = row.members[j].key;
            const char *value = row.members[j].value_json;
            if (strlen(key) != row.members[j].key_length) {
                ep_problem(cause, cap, id, "field");
                goto done;
            }
            if (!strcmp(key, "type") || !strcmp(key, "default") || !strcmp(key, "options") ||
                !strcmp(key, "min") || !strcmp(key, "max") || !strcmp(key, "step")) {
                continue;
            }
            if (!strcmp(key, "scope")) {
                scope_s = ep_string(value);
                if (!scope_s || (strcmp(scope_s, "map") && strcmp(scope_s, "editor"))) {
                    free(scope_s);
                    ep_problem(cause, cap, id, "scope");
                    goto done;
                }
                free(scope_s);
                continue;
            }
            if (!strcmp(key, "title") || !strcmp(key, "description")) {
                char *s = ep_string(value);
                if (!s || !ep_identifier(s) || !sh_editor_id_valid(!strncmp(s, "#str_", 5) ? s + 5 : s)) {
                    free(s);
                    ep_problem(cause, cap, id, key);
                    goto done;
                }
                free(s);
                continue;
            }
            if (!strcmp(key, "group")) {
                char *s = ep_string(value);
                if (!s || !*s) {
                    free(s);
                    ep_problem(cause, cap, id, "group");
                    goto done;
                }
                free(s);
                continue;
            }
            if (!strcmp(key, "assetKind") || !strcmp(key, "declType")) {
                char *s = ep_string(value);
                if (type != SH_SETTING_DECL || !s || !ep_identifier(s)) {
                    free(s);
                    ep_problem(cause, cap, id, key);
                    goto done;
                }
                free(s);
                continue;
            }
            ep_problem(cause, cap, id, key);
            goto done;
        }
        raw_scope = sh_json_object_get(&row, "scope");
        if (!raw_scope || !sh_json_object_get(&row, "title")) {
            ep_problem(cause, cap, id, "scope or title");
            goto done;
        }
        sh_setting_value_free(&def_val);
        sh_setting_value_init(&def_val, type);
        if (!es_parse_default(&row, type, &range, options, option_count, &def_val)) {
            ep_problem(cause, cap, id, "default");
            goto done;
        }
        sh_setting_free_options(options, option_count);
        options = NULL;
        option_count = 0;
        sh_json_object_free(&row);
    }
    ok = 1;
done:
    sh_setting_value_free(&def_val);
    sh_setting_free_options(options, option_count);
    sh_json_object_free(&row);
    sh_json_object_free(&map);
    return ok;
}

typedef struct setting_row {
    char *key, *label, *help, *caption;
    int draft, base;
} setting_row;

typedef struct settings_group {
    int map_scope, failed;
    const char *locale;
    sh_json_object prefs;
    setting_row *rows;
    size_t count, capacity;
} settings_group;

static settings_group personal, saved = {1};
static int needs_refresh;

void sh_editor_settings_after_close(void)
{
    if (needs_refresh) {
        needs_refresh = 0;
        (void)sh_modserve_refresh_after_rescan(NULL);
    }
}

static void release_rows(void *user)
{
    settings_group *g = (settings_group *)user;
    size_t i;
    for (i = 0; i < g->count; ++i) {
        setting_row *r = &g->rows[i];
        free(r->key);
        free(r->label);
        free(r->help);
        free(r->caption);
    }
    free(g->rows);
    sh_json_object_free(&g->prefs);
    g->rows = NULL;
    g->count = g->capacity = 0;
    g->failed = 0;
}

static int collect_row(settings_group *g, const char *salt, const sh_json_member *m,
                       const sh_json_object *en, const sh_json_object *local)
{
    sh_json_object fields = {0};
    char *title = NULL, *desc = NULL;
    const char *scope, *text, *pref;
    setting_row *r;
    sh_setting_type type = SH_SETTING_BOOL;
    int ok = 0, def;
    if (!ep_object(m->value_json, &fields)) goto done;
    scope = sh_json_object_get(&fields, "scope");
    if (!scope || strcmp(scope, g->map_scope ? "\"map\"" : "\"editor\"")) { ok = 1; goto done; }
    /* The native DOOM Settings panel only renders boolean toggles; non-boolean
     * typed settings are edited in the Snapmap+ WebView Settings tab. */
    if (!es_parse_type_field(&fields, &type)) goto done;
    if (type != SH_SETTING_BOOL) { ok = 1; goto done; }
    if (g->count == g->capacity) {
        size_t cap = g->capacity ? g->capacity * 2 : 16;
        setting_row *next = (setting_row *)realloc(g->rows, cap * sizeof *next);
        if (!next) goto done;
        g->rows = next;
        g->capacity = cap;
    }
    title = ep_string(sh_json_object_get(&fields, "title"));
    desc = ep_string(sh_json_object_get(&fields, "description"));
    if (!title) goto done;
    r = &g->rows[g->count++];
    memset(r, 0, sizeof *r);
    r->key = sh_textf("%s/%s", salt, m->key);
    r->label = ep_tag(salt, title);
    r->help = ep_tag(salt, desc ? desc : title);
    if (!r->key || !r->label || !r->help) goto done;
    text = sh_json_object_get(local, r->label + 5);
    if (!text) text = sh_json_object_get(en, r->label + 5);
    r->caption = sh_strids_label(r->label);
    if (!r->caption) r->caption = text ? ep_string(text) : _strdup(m->key);
    if (!r->caption) goto done;
    text = sh_json_object_get(&fields, "default");
    def = text && !strcmp(text, "true");
    pref = sh_json_object_get(&g->prefs, r->key);
    r->base = r->draft = g->map_scope ? sh_map_settings_bool(salt, m->key, def) :
        pref && (!strcmp(pref, "true") || !strcmp(pref, "false")) ? !strcmp(pref, "true") : def;
    ok = 1;
done:
    sh_json_object_free(&fields);
    free(title);
    free(desc);
    return ok;
}

static void collect(void *ctx, const char *salt, const char *hash, int place, const char *extra)
{
    settings_group *g = (settings_group *)ctx;
    sh_json_object root = {0}, ui = {0}, settings = {0}, strings = {0}, en = {0}, loc = {0};
    size_t i;
    sh_modserve_scope_info scope;
    if (g->map_scope && sh_modserve_scope_enabled() &&
        (!sh_modserve_bundle_scope(hash, &scope) || !scope.listed)) return;
    if (g->failed || place || !ep_object(extra, &root) ||
        !ep_object(sh_json_object_get(&root, "editor"), &ui) ||
        !ep_object(sh_json_object_get(&ui, "settings"), &settings)) goto done;
    ep_object(sh_json_object_get(&root, "strings"), &strings);
    ep_object(sh_json_object_get(&strings, "en"), &en);
    if (strcmp(g->locale, "en")) ep_object(sh_json_object_get(&strings, g->locale), &loc);
    for (i = 0; i < settings.count; ++i) {
        if (!collect_row(g, salt, &settings.members[i], &en, &loc)) { g->failed = 1; break; }
    }
done:
    sh_json_object_free(&root);
    sh_json_object_free(&ui);
    sh_json_object_free(&settings);
    sh_json_object_free(&strings);
    sh_json_object_free(&en);
    sh_json_object_free(&loc);
}

static char *read_preferences(void)
{
    int n = sh_config_get_json("editor.settings", NULL, 0, NULL);
    char *raw = n >= 0 ? (char *)malloc((size_t)n + 1) : NULL;
    if (raw && sh_config_get_json("editor.settings", raw, n + 1, NULL) == n) return raw;
    free(raw);
    return NULL;
}

static void free_typed_entry(sh_editor_setting_entry *e)
{
    if (!e) return;
    free(e->key);
    free(e->salt);
    free(e->id);
    free(e->label_tag);
    free(e->help_tag);
    free(e->caption);
    free(e->description);
    free(e->group);
    free(e->asset_kind);
    sh_setting_free_options(e->options, e->option_count);
    sh_setting_value_free(&e->default_value);
    sh_setting_value_free(&e->value);
    memset(e, 0, sizeof *e);
}

void sh_editor_setting_list_free(sh_editor_setting_list *list)
{
    size_t i;
    if (!list) return;
    for (i = 0; i < list->count; ++i) free_typed_entry(&list->items[i]);
    free(list->items);
    list->items = NULL;
    list->count = list->capacity = 0;
}

typedef struct typed_collect_ctx {
    int map_scope;
    int failed;
    const char *locale;
    sh_json_object prefs;
    sh_editor_setting_list *out;
} typed_collect_ctx;

static char *resolve_localized(const char *tag, const sh_json_object *local,
                               const sh_json_object *en, const char *fallback)
{
    char *lbl = tag ? sh_strids_label(tag) : NULL;
    const char *text;
    if (lbl) return lbl;
    if (tag && !strncmp(tag, "#str_", 5)) {
        text = sh_json_object_get(local, tag + 5);
        if (!text) text = sh_json_object_get(en, tag + 5);
        if (text) {
            lbl = ep_string(text);
            if (lbl) return lbl;
        }
    }
    return fallback ? sh_text(fallback) : sh_text("");
}

static int collect_typed_row(typed_collect_ctx *ctx, const char *salt, const sh_json_member *m,
                             const sh_json_object *en, const sh_json_object *local)
{
    sh_json_object fields = {0};
    sh_editor_setting_entry entry;
    char *title = NULL, *desc = NULL;
    const char *scope, *raw_opts, *raw_group, *raw_kind;
    int ok = 0;
    memset(&entry, 0, sizeof entry);
    if (!ep_object(m->value_json, &fields)) goto done;
    scope = sh_json_object_get(&fields, "scope");
    if (!scope || strcmp(scope, ctx->map_scope ? "\"map\"" : "\"editor\"")) { ok = 1; goto done; }
    if (!es_parse_type_field(&fields, &entry.type)) goto done;
    if (!es_parse_range(&fields, entry.type, &entry.range)) goto done;
    raw_opts = sh_json_object_get(&fields, "options");
    if (entry.type == SH_SETTING_ENUM) {
        if (!raw_opts || !sh_setting_parse_options_json(raw_opts, strlen(raw_opts),
                                                        &entry.options, &entry.option_count)) goto done;
    } else if (raw_opts) {
        goto done;
    }
    title = ep_string(sh_json_object_get(&fields, "title"));
    desc = ep_string(sh_json_object_get(&fields, "description"));
    if (!title) goto done;
    entry.map_scope = ctx->map_scope;
    entry.key = sh_textf("%s/%s", salt, m->key);
    entry.salt = sh_text(salt);
    entry.id = sh_text(m->key);
    entry.label_tag = ep_tag(salt, title);
    entry.help_tag = ep_tag(salt, desc ? desc : title);
    if (!entry.key || !entry.salt || !entry.id || !entry.label_tag || !entry.help_tag) goto done;
    entry.caption = resolve_localized(entry.label_tag, local, en, m->key);
    entry.description = desc ? resolve_localized(entry.help_tag, local, en, "") : sh_text("");
    if (!entry.caption || !entry.description) goto done;
    raw_group = sh_json_object_get(&fields, "group");
    if (raw_group) entry.group = ep_string(raw_group);
    raw_kind = sh_json_object_get(&fields, "assetKind");
    if (!raw_kind) raw_kind = sh_json_object_get(&fields, "declType");
    if (raw_kind) entry.asset_kind = ep_string(raw_kind);
    if (!es_parse_default(&fields, entry.type, &entry.range, entry.options, entry.option_count,
                          &entry.default_value)) goto done;
    sh_setting_value_init(&entry.value, entry.type);
    if (ctx->map_scope) {
        (void)sh_map_settings_get_value(salt, m->key, entry.type, &entry.range,
                                        entry.options, entry.option_count,
                                        &entry.default_value, &entry.value);
    } else {
        const char *pref = sh_json_object_get(&ctx->prefs, entry.key);
        if (!pref || !sh_setting_value_parse_json(entry.type, pref, strlen(pref), &entry.range,
                                                  entry.options, entry.option_count, &entry.value)) {
            if (!sh_setting_value_copy(&entry.value, &entry.default_value)) goto done;
        }
    }
    if (ctx->out->count == ctx->out->capacity) {
        size_t cap = ctx->out->capacity ? ctx->out->capacity * 2 : 16;
        sh_editor_setting_entry *next = (sh_editor_setting_entry *)realloc(ctx->out->items, cap * sizeof *next);
        if (!next) goto done;
        ctx->out->items = next;
        ctx->out->capacity = cap;
    }
    ctx->out->items[ctx->out->count++] = entry;
    memset(&entry, 0, sizeof entry);
    ok = 1;
done:
    free_typed_entry(&entry);
    sh_json_object_free(&fields);
    free(title);
    free(desc);
    return ok;
}

static void collect_typed_cb(void *user, const char *salt, const char *hash, int place, const char *extra)
{
    typed_collect_ctx *ctx = (typed_collect_ctx *)user;
    sh_json_object root = {0}, ui = {0}, settings = {0}, strings = {0}, en = {0}, loc = {0};
    sh_modserve_scope_info scope;
    size_t i;
    if (ctx->map_scope && sh_modserve_scope_enabled() &&
        (!sh_modserve_bundle_scope(hash, &scope) || !scope.listed)) return;
    if (ctx->failed || place || !ep_object(extra, &root) ||
        !ep_object(sh_json_object_get(&root, "editor"), &ui) ||
        !ep_object(sh_json_object_get(&ui, "settings"), &settings)) goto done;
    ep_object(sh_json_object_get(&root, "strings"), &strings);
    ep_object(sh_json_object_get(&strings, "en"), &en);
    if (strcmp(ctx->locale, "en")) ep_object(sh_json_object_get(&strings, ctx->locale), &loc);
    for (i = 0; i < settings.count; ++i) {
        if (!collect_typed_row(ctx, salt, &settings.members[i], &en, &loc)) {
            ctx->failed = 1;
            break;
        }
    }
done:
    sh_json_object_free(&root);
    sh_json_object_free(&ui);
    sh_json_object_free(&settings);
    sh_json_object_free(&strings);
    sh_json_object_free(&en);
    sh_json_object_free(&loc);
}

int sh_editor_settings_collect_typed(int map_scope, sh_editor_setting_list *out)
{
    typed_collect_ctx ctx;
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    memset(&ctx, 0, sizeof ctx);
    ctx.map_scope = map_scope != 0;
    ctx.locale = sh_strids_locale();
    ctx.out = out;
    if (!ctx.map_scope) {
        char *raw = read_preferences();
        if (!ep_object(raw, &ctx.prefs)) {
            free(raw);
            return 0;
        }
        free(raw);
    }
    if (sh_modserve_each_local_editor(collect_typed_cb, &ctx) < 0 || ctx.failed) {
        sh_json_object_free(&ctx.prefs);
        sh_editor_setting_list_free(out);
        return 0;
    }
    sh_json_object_free(&ctx.prefs);
    return 1;
}

static void append_num(sh_text_buf *b, double v)
{
    char buf[64];
    int n;
    if (!isfinite(v)) v = 0.0;
    if (v == 0.0) v = 0.0;
    n = _snprintf_s(buf, sizeof buf, _TRUNCATE, "%.12g", v);
    if (n < 0) { b->oom = 1; return; }
    sh_text_append(b, buf, (size_t)n);
}

char *sh_editor_settings_snapshot_json(int map_scope, size_t *out_len)
{
    sh_editor_setting_list list = {0};
    sh_text_buf b = {0};
    size_t i, j;
    if (out_len) *out_len = 0;
    if (!sh_editor_settings_collect_typed(map_scope, &list)) return NULL;
    sh_text_append_str(&b, "[");
    for (i = 0; i < list.count; ++i) {
        const sh_editor_setting_entry *e = &list.items[i];
        char *val_json = sh_setting_value_to_json(&e->value, NULL);
        char *def_json = sh_setting_value_to_json(&e->default_value, NULL);
        if (!val_json || !def_json) {
            free(val_json);
            free(def_json);
            b.oom = 1;
            break;
        }
        if (i) sh_text_append_str(&b, ",");
        sh_text_append_str(&b, "{\"key\":");
        sh_json_append_quoted(&b, e->key, strlen(e->key));
        sh_text_append_str(&b, ",\"id\":");
        sh_json_append_quoted(&b, e->id, strlen(e->id));
        sh_text_append_str(&b, ",\"label\":");
        sh_json_append_quoted(&b, e->caption, strlen(e->caption));
        sh_text_append_str(&b, ",\"description\":");
        sh_json_append_quoted(&b, e->description ? e->description : "", e->description ? strlen(e->description) : 0);
        sh_text_append_str(&b, ",\"scope\":");
        sh_text_append_str(&b, e->map_scope ? "\"map\"" : "\"editor\"");
        sh_text_append_str(&b, ",\"type\":");
        {
            const char *tn = sh_setting_type_name(e->type);
            sh_json_append_quoted(&b, tn, strlen(tn));
        }
        if (e->group && *e->group) {
            sh_text_append_str(&b, ",\"group\":");
            sh_json_append_quoted(&b, e->group, strlen(e->group));
        }
        if (e->asset_kind && *e->asset_kind) {
            sh_text_append_str(&b, ",\"assetKind\":");
            sh_json_append_quoted(&b, e->asset_kind, strlen(e->asset_kind));
        }
        if (e->range.has_min) { sh_text_append_str(&b, ",\"min\":"); append_num(&b, e->range.min); }
        if (e->range.has_max) { sh_text_append_str(&b, ",\"max\":"); append_num(&b, e->range.max); }
        if (e->range.has_step) { sh_text_append_str(&b, ",\"step\":"); append_num(&b, e->range.step); }
        if (e->option_count) {
            sh_text_append_str(&b, ",\"options\":[");
            for (j = 0; j < e->option_count; ++j) {
                if (j) sh_text_append_str(&b, ",");
                sh_text_append_str(&b, "{\"value\":");
                sh_json_append_quoted(&b, e->options[j].value, strlen(e->options[j].value));
                sh_text_append_str(&b, ",\"label\":");
                sh_json_append_quoted(&b, e->options[j].label, strlen(e->options[j].label));
                sh_text_append_str(&b, "}");
            }
            sh_text_append_str(&b, "]");
        }
        sh_text_append_str(&b, ",\"defaultValue\":");
        sh_text_append_str(&b, def_json);
        sh_text_append_str(&b, ",\"value\":");
        sh_text_append_str(&b, val_json);
        sh_text_append_str(&b, "}");
        free(val_json);
        free(def_json);
    }
    sh_text_append_str(&b, "]");
    sh_editor_setting_list_free(&list);
    if (b.oom || !b.p) { free(b.p); return NULL; }
    if (out_len) *out_len = b.n;
    return b.p;
}

int sh_editor_settings_apply_typed(int map_scope, const sh_json_object *changes)
{
    int ok;
    if (!changes) return 0;
    if (!changes->count) return 1;
    ok = map_scope ? sh_map_settings_apply_values(changes)
                   : sh_config_apply_editor_settings(changes);
    if (ok) {
        if (map_scope) (void)sh_editor_mark_modified_no_undo();
        else if (sh_modserve_editor_preferences_changed() > 0) needs_refresh = 1;
    }
    return ok;
}

int sh_editor_settings_get_typed(const char *salt, const char *id, sh_setting_type type,
                                 const sh_setting_range *range,
                                 const sh_setting_option *options, size_t option_count,
                                 const sh_setting_value *default_value, sh_setting_value *out)
{
    char *raw = NULL, *key = NULL;
    sh_json_object prefs = {0};
    const char *val_json;
    int authored = 0;
    if (!out) return 0;
    sh_setting_value_init(out, type);
    if (default_value && default_value->type == type) (void)sh_setting_value_copy(out, default_value);
    if (!salt || !id) return 0;
    raw = read_preferences();
    key = sh_textf("%s/%s", salt, id);
    if (raw && key && ep_object(raw, &prefs)) {
        val_json = sh_json_object_get(&prefs, key);
        if (val_json) {
            sh_setting_value parsed;
            sh_setting_value_init(&parsed, type);
            if (sh_setting_value_parse_json(type, val_json, strlen(val_json), range,
                                            options, option_count, &parsed)) {
                sh_setting_value_free(out);
                *out = parsed;
                authored = 1;
            } else {
                sh_setting_value_free(&parsed);
            }
        }
    }
    sh_json_object_free(&prefs);
    free(key);
    free(raw);
    return authored;
}

static int begin_group(void *user, void *editor, void *map)
{
    settings_group *g = (settings_group *)user;
    (void)editor;
    (void)map;
    release_rows(g);
    g->locale = sh_strids_locale();
    if (!g->map_scope) {
        char *raw = read_preferences();
        if (!ep_object(raw, &g->prefs)) {
            free(raw);
            return 0;
        }
        free(raw);
    }
    if (sh_modserve_each_local_editor(collect, g) < 0 || g->failed) {
        backend_log("SETTINGS: could not read the installed editor settings");
        release_rows(g);
        return 0;
    }
    if (!g->count) release_rows(g);
    return g->count != 0;
}

static void populate(sh_settings_rows *rows, void *user)
{
    settings_group *g = (settings_group *)user;
    size_t i;
    for (i = 0; i < g->count; ++i) {
        setting_row *r = &g->rows[i];
        sh_settings_bool toggle = {r->caption, r->label, r->help};
        if (!sh_settings_tab_add_bool(rows, &toggle, &r->draft, &r->base)) {
            backend_log("SETTINGS: the native panel could not add an authored toggle");
            break;
        }
    }
}

static int commit(void *user, void *map)
{
    settings_group *g = (settings_group *)user;
    sh_json_object changes = {0};
    size_t i;
    int ok = 0;
    (void)map;
    for (i = 0; i < g->count; ++i) {
        setting_row *r = &g->rows[i];
        if (r->base != r->draft && !sh_json_object_set(&changes, r->key, r->draft ? "true" : "false", 1)) goto done;
    }
    ok = !changes.count || (g->map_scope ? sh_map_settings_apply_bools(&changes) : sh_config_apply_editor_settings(&changes));
    if (ok && changes.count) {
        if (g->map_scope) (void)sh_editor_mark_modified_no_undo();
        else if (sh_modserve_editor_preferences_changed() > 0) needs_refresh = 1;
    }
done:
    if (!ok) backend_log("SETTINGS: the authored toggle changes could not be saved");
    sh_json_object_free(&changes);
    return ok;
}

void sh_editor_settings_prepare(void)
{
    sh_editor_sheets_set_preferences(read_preferences);
}

int sh_editor_settings_register(void)
{
    sh_settings_group editor = {"Editor settings", begin_group, populate, commit, release_rows, &personal};
    sh_settings_group map = {"Map settings", begin_group, populate, commit, release_rows, &saved};
    return sh_settings_tab_register_group(&editor) && sh_settings_tab_register_group(&map);
}
