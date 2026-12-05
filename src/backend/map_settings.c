/* The open map's Snapmap+ settings: read from the map's member at load,
 * written back at save, held in between (map_settings.h). */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "map_settings.h"
#include "map_carrier.h"
#include "config_json.h"
#include "../common/text.h"

void backend_log(const char *message);

#define MS_RENDER 0
#define MS_BOUNDS 1
#define MS_VALUE_MAX 192

void sh_map_settings_default(sh_map_settings *s)
{
    if (!s) return;
    sh_map_render_default(&s->render);
    sh_map_bounds_default(&s->bounds);
}

/* The member's "settings" part (map_carrier.h): 1 with `s` holding it (an
 * absent key is that setting off), 0 when the map has no such part. A value
 * that does not read is off and counted in *refused. */
static int ms_member(const char *json, size_t len, sh_map_settings *s, unsigned *refused)
{
    static const char *const keys[2] = {"render", "bounds"};
    int i;
    for (i = 0; i < 2; i++) {
        const char *body = NULL;
        size_t n = 0;
        char text[MS_VALUE_MAX + 1];
        int got = sh_carrier_object_string(json, json + len, keys[i], &body, &n);
        if (got == 0) continue;
        if (got < 0 || n == 0 || n > MS_VALUE_MAX || memchr(body, '\\', n)) { (*refused)++; continue; }
        memcpy(text, body, n);
        text[n] = 0;
        if (i == MS_RENDER) {
            sh_map_render r;
            if (sh_map_render_decode(text, &r) && sh_map_render_valid(&r)) s->render = r;
            else (*refused)++;
        } else {
            sh_map_bounds b;
            if (sh_map_bounds_decode(text, &b) && sh_map_bounds_valid(&b)) s->bounds = b;
            else (*refused)++;
        }
    }
    return 1;
}

void sh_map_settings_read(const char *json, size_t len, sh_map_settings *out, sh_map_settings_report *report)
{
    sh_map_settings_report r;
    sh_map_settings s;
    memset(&r, 0, sizeof r);
    sh_map_settings_default(&s);
    if (json && len) r.member = ms_member(json, len, &s, &r.refused);
    if (out) *out = s;
    if (report) *report = r;
}

/* The row text for a setting that is on; NULL when it is off. */
static const char *ms_text(int which, const sh_map_settings *s, char *buf, size_t cap)
{
    if (which == MS_RENDER) return sh_map_render_encode(&s->render, buf, cap) ? buf : NULL;
    if (!sh_map_bounds_overrides(&s->bounds)) return NULL;
    return sh_map_bounds_encode(&s->bounds, buf, cap) ? buf : NULL;
}

/* Format the "settings" carrier JSON object into *out_json (malloc'd, *out_len bytes).
 * Returns SH_CARRIER_PART_SET when any field is active, SH_CARRIER_PART_REMOVE when none,
 * or SH_CARRIER_PART_KEEP on OOM. */
static int ms_format_part(const sh_map_settings *settings, const char *values, size_t values_n,
                          const char *comments, size_t comments_n,
                          char **out_json, size_t *out_len, unsigned *written)
{
    char text[2][MS_VALUE_MAX + 1], value[2 * MS_VALUE_MAX + 48];
    const char *want[2];
    int i;
    size_t vn = 0;
    unsigned nwritten = 0;
    if (out_json) *out_json = NULL;
    if (out_len) *out_len = 0;
    if (written) *written = 0;
    if (!settings) return SH_CARRIER_PART_KEEP;
    for (i = 0; i < 2; i++) {
        want[i] = ms_text(i, settings, text[i], sizeof text[i]);
        /* The encodings are digits and separators; anything else is not written. */
        if (want[i] && (strchr(want[i], '"') || strchr(want[i], '\\'))) want[i] = NULL;
    }
    if (want[0] || want[1]) {
        vn = (size_t)_snprintf_s(value, sizeof value, _TRUNCATE, "{%s%s%s%s%s%s%s}",
                                 want[0] ? "\"render\":\"" : "", want[0] ? want[0] : "", want[0] ? "\"" : "",
                                 want[0] && want[1] ? "," : "",
                                 want[1] ? "\"bounds\":\"" : "", want[1] ? want[1] : "", want[1] ? "\"" : "");
        nwritten = (want[0] ? 1u : 0u) + (want[1] ? 1u : 0u);
    }
    if (values_n || comments_n) {
        sh_text_buf all = {0};
        int has_prev = vn > 0;
        sh_text_append(&all, vn ? value : "{", vn ? vn - 1 : 1);
        if (values_n) {
            sh_text_append_str(&all, has_prev ? ",\"values\":" : "\"values\":");
            sh_text_append(&all, values, values_n);
            has_prev = 1;
            ++nwritten;
        }
        if (comments_n) {
            sh_text_append_str(&all, has_prev ? ",\"declComments\":" : "\"declComments\":");
            sh_text_append(&all, comments, comments_n);
            ++nwritten;
        }
        sh_text_append_str(&all, "}");
        if (all.oom) { free(all.p); return SH_CARRIER_PART_KEEP; }
        if (out_json) *out_json = all.p; else free(all.p);
        if (out_len) *out_len = all.n;
        if (written) *written = nwritten;
        return SH_CARRIER_PART_SET;
    }
    if (vn) {
        char *copy = (char *)malloc(vn + 1);
        if (!copy) return SH_CARRIER_PART_KEEP;
        memcpy(copy, value, vn + 1);
        if (out_json) *out_json = copy; else free(copy);
        if (out_len) *out_len = vn;
        if (written) *written = nwritten;
        return SH_CARRIER_PART_SET;
    }
    return SH_CARRIER_PART_REMOVE;
}

static char *ms_put(const char *json, size_t len, const sh_map_settings *settings, const char *values, size_t values_n,
                    const char *comments, size_t comments_n, size_t *out_len, sh_map_settings_report *report)
{
    sh_map_settings_report r;
    char err[160] = "";
    char *part = NULL, *result = NULL;
    size_t part_len = 0, put_len = 0;
    int op;
    memset(&r, 0, sizeof r);
    if (out_len) *out_len = 0;
    if (!json || !len || !settings) { r.failed = 1; goto done; }
    op = ms_format_part(settings, values, values_n, comments, comments_n, &part, &part_len, &r.written);
    if (op == SH_CARRIER_PART_KEEP) { r.failed = 1; goto done; }
    result = sh_carrier_put(json, len, "settings", op == SH_CARRIER_PART_SET ? part : NULL, part_len,
                            &put_len, err, sizeof err);
    free(part);
    if (result) {
        if (out_len) *out_len = put_len;
    } else if (err[0]) {
        r.failed = 1;
    }
done:
    if (report) *report = r;
    return result;
}


char *sh_map_settings_put(const char *json, size_t len, const sh_map_settings *settings,
                          size_t *out_len, sh_map_settings_report *report)
{
    size_t from, to, n = 0, cn = 0;
    const char *values = NULL, *comments = NULL;
    if (json && sh_carrier_part(json, len, "settings", &from, &to) == 1) {
        sh_carrier_object_member(json + from, json + to, "values", &values, &n);
        sh_carrier_object_member(json + from, json + to, "declComments", &comments, &cn);
    }
    return ms_put(json, len, settings, values, n, comments, cn, out_len, report);
}

static sh_json_object g_values, g_next_values, g_last_values;
static sh_json_object g_decl_comments, g_next_decl_comments, g_last_decl_comments;
static SRWLOCK g_lock = SRWLOCK_INIT;
static sh_map_settings g_current = {{0}, {0}};
static sh_map_settings g_pending = {{0}, {0}};
static sh_map_settings g_previous = {{0}, {0}};
static int g_previous_valid;

static void ms_describe(const sh_map_settings *s, char *out, size_t cap)
{
    _snprintf_s(out, cap, _TRUNCATE, "Unlock View Distance %s, Unlock Map Bounds %s",
                sh_map_render_unlocked(&s->render) ? "on" : "off",
                sh_map_bounds_overrides(&s->bounds) ? "on" : "off");
}

void sh_map_settings_prepare_load(const char *json, size_t len)
{
    sh_map_settings s;
    sh_map_settings_report r;
    char line[320], what[96];
    const char *raw = NULL, *craw = NULL;
    size_t n = 0, cn = 0;
    sh_json_object next = {0}, next_comments = {0};
    sh_map_settings_read(json, len, &s, &r);
    if (json && sh_carrier_object_member(json, json + len, "values", &raw, &n) == 1 &&
        !sh_json_parse_object(raw, n, 8, &next)) ++r.refused;
    if (json && sh_carrier_object_member(json, json + len, "declComments", &craw, &cn) == 1 &&
        !sh_json_parse_object(craw, cn, 16, &next_comments)) ++r.refused;
    AcquireSRWLockExclusive(&g_lock);
    sh_json_object_free(&g_next_values);
    g_next_values = next;
    sh_json_object_free(&g_next_decl_comments);
    g_next_decl_comments = next_comments;
    g_pending = s;
    ReleaseSRWLockExclusive(&g_lock);
    if (r.member) {
        ms_describe(&s, what, sizeof what);
        _snprintf_s(line, sizeof line, _TRUNCATE, "SETTINGS: map read: %s (from the snapmap-plus member); %u unreadable",
                    what, r.refused);
        backend_log(line);
    }
}

void sh_map_settings_loaded(int ok)
{
    if (!ok) return;
    AcquireSRWLockExclusive(&g_lock);
    sh_json_object_free(&g_last_values);
    g_last_values = g_values;
    g_values = g_next_values;
    memset(&g_next_values, 0, sizeof g_next_values);
    sh_json_object_free(&g_last_decl_comments);
    g_last_decl_comments = g_decl_comments;
    g_decl_comments = g_next_decl_comments;
    memset(&g_next_decl_comments, 0, sizeof g_next_decl_comments);
    g_previous = g_current;
    g_previous_valid = 1;
    g_current = g_pending;
    ReleaseSRWLockExclusive(&g_lock);
}

void sh_map_settings_current(sh_map_settings *out)
{
    if (!out) return;
    AcquireSRWLockShared(&g_lock);
    *out = g_current;
    ReleaseSRWLockShared(&g_lock);
}

void sh_map_settings_set_render(const sh_map_render *render)
{
    if (!render || !sh_map_render_valid(render)) return;
    AcquireSRWLockExclusive(&g_lock);
    g_current.render = *render;
    ReleaseSRWLockExclusive(&g_lock);
}

void sh_map_settings_set_bounds(const sh_map_bounds *bounds)
{
    if (!bounds || !sh_map_bounds_valid(bounds)) return;
    AcquireSRWLockExclusive(&g_lock);
    g_current.bounds = *bounds;
    ReleaseSRWLockExclusive(&g_lock);
}

int sh_map_settings_bool(const char *salt, const char *id, int default_value)
{
    char *key = sh_textf("%s/%s", salt, id);
    const char *value;
    int result = default_value;
    if (!key) return result;
    AcquireSRWLockShared(&g_lock);
    value = sh_json_object_get(&g_values, key);
    if (value && (!strcmp(value, "true") || !strcmp(value, "false"))) result = !strcmp(value, "true");
    ReleaseSRWLockShared(&g_lock);
    free(key);
    return result;
}

int sh_map_settings_get_value(const char *salt, const char *id, sh_setting_type type,
                              const sh_setting_range *range,
                              const sh_setting_option *options, size_t option_count,
                              const sh_setting_value *default_value, sh_setting_value *out)
{
    char *key;
    const char *raw;
    int authored = 0;
    if (!out) return 0;
    sh_setting_value_init(out, type);
    if (default_value && default_value->type == type) (void)sh_setting_value_copy(out, default_value);
    if (!salt || !id) return 0;
    key = sh_textf("%s/%s", salt, id);
    if (!key) return 0;
    AcquireSRWLockShared(&g_lock);
    raw = sh_json_object_get(&g_values, key);
    if (raw) {
        sh_setting_value parsed;
        sh_setting_value_init(&parsed, type);
        if (sh_setting_value_parse_json(type, raw, strlen(raw), range, options, option_count, &parsed)) {
            sh_setting_value_free(out);
            *out = parsed;
            authored = 1;
        } else {
            sh_setting_value_free(&parsed);
        }
    }
    ReleaseSRWLockShared(&g_lock);
    free(key);
    return authored;
}

long long sh_map_settings_int(const char *salt, const char *id, long long default_value)
{
    sh_setting_value def, out;
    long long result;
    sh_setting_value_init(&def, SH_SETTING_INT);
    def.i = default_value;
    sh_setting_value_init(&out, SH_SETTING_INT);
    (void)sh_map_settings_get_value(salt, id, SH_SETTING_INT, NULL, NULL, 0, &def, &out);
    result = out.i;
    sh_setting_value_free(&out);
    return result;
}

double sh_map_settings_float(const char *salt, const char *id, double default_value)
{
    sh_setting_value def, out;
    double result;
    sh_setting_value_init(&def, SH_SETTING_FLOAT);
    def.f = default_value;
    sh_setting_value_init(&out, SH_SETTING_FLOAT);
    (void)sh_map_settings_get_value(salt, id, SH_SETTING_FLOAT, NULL, NULL, 0, &def, &out);
    result = out.f;
    sh_setting_value_free(&out);
    return result;
}

char *sh_map_settings_string(const char *salt, const char *id, const char *default_value)
{
    sh_setting_value def, out;
    char *result;
    sh_setting_value_init(&def, SH_SETTING_STRING);
    def.s = (char *)(default_value ? default_value : "");
    sh_setting_value_init(&out, SH_SETTING_STRING);
    (void)sh_map_settings_get_value(salt, id, SH_SETTING_STRING, NULL, NULL, 0, &def, &out);
    result = out.s ? out.s : sh_text("");
    return result;
}

int sh_map_settings_vec3(const char *salt, const char *id, sh_setting_vec3 default_value, sh_setting_vec3 *out)
{
    sh_setting_value def, val;
    int authored;
    if (!out) return 0;
    sh_setting_value_init(&def, SH_SETTING_VEC3);
    def.v3 = default_value;
    sh_setting_value_init(&val, SH_SETTING_VEC3);
    authored = sh_map_settings_get_value(salt, id, SH_SETTING_VEC3, NULL, NULL, 0, &def, &val);
    *out = val.v3;
    sh_setting_value_free(&val);
    return authored;
}

int sh_map_settings_color(const char *salt, const char *id, sh_setting_color default_value, sh_setting_color *out)
{
    sh_setting_value def, val;
    int authored;
    if (!out) return 0;
    sh_setting_value_init(&def, SH_SETTING_COLOR);
    def.col = default_value;
    sh_setting_value_init(&val, SH_SETTING_COLOR);
    authored = sh_map_settings_get_value(salt, id, SH_SETTING_COLOR, NULL, NULL, 0, &def, &val);
    *out = val.col;
    sh_setting_value_free(&val);
    return authored;
}

char *sh_map_settings_get_json(const char *salt, const char *id)
{
    char *key, *copy = NULL;
    const char *raw;
    if (!salt || !id) return NULL;
    key = sh_textf("%s/%s", salt, id);
    if (!key) return NULL;
    AcquireSRWLockShared(&g_lock);
    raw = sh_json_object_get(&g_values, key);
    if (raw) copy = sh_text(raw);
    ReleaseSRWLockShared(&g_lock);
    free(key);
    return copy;
}

int sh_map_settings_apply_values(const sh_json_object *changes)
{
    sh_json_object next = {0};
    size_t i;
    int ok = 0;
    if (!changes) return 0;
    AcquireSRWLockExclusive(&g_lock);
    for (i = 0; i < g_values.count; ++i) {
        const sh_json_member *m = &g_values.members[i];
        const char *override = sh_json_object_get(changes, m->key);
        if (override && !strcmp(override, "null")) continue;
        if (!sh_json_object_set_n(&next, m->key, m->key_length, m->value_json, 8)) goto done;
    }
    for (i = 0; i < changes->count; ++i) {
        const sh_json_member *m = &changes->members[i];
        if (!strcmp(m->value_json, "null")) continue;
        if (!sh_json_object_set_n(&next, m->key, m->key_length, m->value_json, 8)) goto done;
    }
    sh_json_object_free(&g_values);
    g_values = next;
    memset(&next, 0, sizeof next);
    ok = 1;
done:
    ReleaseSRWLockExclusive(&g_lock);
    sh_json_object_free(&next);
    return ok;
}

int sh_map_settings_apply_bools(const sh_json_object *changes)
{
    return sh_map_settings_apply_values(changes);
}

char *sh_map_settings_snapshot_json(size_t *out_len)
{
    char *out;
    size_t n = 0;
    if (out_len) *out_len = 0;
    AcquireSRWLockShared(&g_lock);
    if (g_values.count) out = sh_json_serialize_object(&g_values, 0, &n);
    else { out = sh_text("{}"); n = out ? 2 : 0; }
    ReleaseSRWLockShared(&g_lock);
    if (out && out_len) *out_len = n;
    return out;
}

int sh_map_settings_apply_decl_comments(const sh_json_object *changes)
{
    sh_json_object next = {0};
    size_t i;
    int ok = 0;
    if (!changes) return 0;
    AcquireSRWLockExclusive(&g_lock);
    for (i = 0; i < g_decl_comments.count; ++i) {
        const sh_json_member *m = &g_decl_comments.members[i];
        const char *override = sh_json_object_get(changes, m->key);
        if (override && !strcmp(override, "null")) continue;
        if (!sh_json_object_set_n(&next, m->key, m->key_length, m->value_json, 16)) goto done;
    }
    for (i = 0; i < changes->count; ++i) {
        const sh_json_member *m = &changes->members[i];
        if (!strcmp(m->value_json, "null")) continue;
        if (!sh_json_object_set_n(&next, m->key, m->key_length, m->value_json, 16)) goto done;
    }
    sh_json_object_free(&g_decl_comments);
    g_decl_comments = next;
    memset(&next, 0, sizeof next);
    ok = 1;
done:
    ReleaseSRWLockExclusive(&g_lock);
    sh_json_object_free(&next);
    return ok;
}

char *sh_map_settings_decl_comments_json(size_t *out_len)
{
    char *out;
    size_t n = 0;
    if (out_len) *out_len = 0;
    AcquireSRWLockShared(&g_lock);
    if (g_decl_comments.count) out = sh_json_serialize_object(&g_decl_comments, 0, &n);
    else { out = sh_text("{}"); n = out ? 2 : 0; }
    ReleaseSRWLockShared(&g_lock);
    if (out && out_len) *out_len = n;
    return out;
}

void sh_map_settings_reset(void)
{
    AcquireSRWLockExclusive(&g_lock);
    sh_map_settings_default(&g_current);
    sh_json_object_free(&g_values);
    sh_json_object_free(&g_last_values);
    sh_json_object_free(&g_next_values);
    sh_json_object_free(&g_decl_comments);
    sh_json_object_free(&g_last_decl_comments);
    sh_json_object_free(&g_next_decl_comments);
    g_previous_valid = 0;
    ReleaseSRWLockExclusive(&g_lock);
}

int sh_map_settings_restore_previous(void)
{
    int ok;
    AcquireSRWLockExclusive(&g_lock);
    ok = g_previous_valid;
    if (ok) {
        g_current = g_previous;
        sh_json_object_free(&g_values);
        g_values = g_last_values;
        memset(&g_last_values, 0, sizeof g_last_values);
        sh_json_object_free(&g_decl_comments);
        g_decl_comments = g_last_decl_comments;
        memset(&g_last_decl_comments, 0, sizeof g_last_decl_comments);
    }
    g_previous_valid = 0;
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

int sh_map_settings_save_part(char **out_json, size_t *out_len, unsigned *written)
{
    sh_map_settings s;
    char *values = NULL, *comments = NULL;
    size_t vn = 0, cn = 0;
    int op;
    if (out_json) *out_json = NULL;
    if (out_len) *out_len = 0;
    if (written) *written = 0;
    AcquireSRWLockShared(&g_lock);
    s = g_current;
    if (g_values.count) values = sh_json_serialize_object(&g_values, 0, &vn);
    if (g_values.count && !values) {
        ReleaseSRWLockShared(&g_lock);
        backend_log("SETTINGS: could not serialize the map's authored settings");
        return SH_CARRIER_PART_KEEP;
    }
    if (g_decl_comments.count) comments = sh_json_serialize_object(&g_decl_comments, 0, &cn);
    if (g_decl_comments.count && !comments) {
        ReleaseSRWLockShared(&g_lock);
        free(values);
        backend_log("SETTINGS: could not serialize the map's declaration comments");
        return SH_CARRIER_PART_KEEP;
    }
    ReleaseSRWLockShared(&g_lock);
    op = ms_format_part(&s, values, vn, comments, cn, out_json, out_len, written);
    free(values);
    free(comments);
    return op;
}

void sh_map_settings_save_log(unsigned written, int failed)
{
    sh_map_settings s;
    char line[320], what[96];
    if (!written && !failed) return;
    sh_map_settings_current(&s);
    ms_describe(&s, what, sizeof what);
    _snprintf_s(line, sizeof line, _TRUNCATE, "SETTINGS: map saved: %s; %u setting(s) in the snapmap-plus member%s",
                what, written, failed ? "; FAILED: the saved text did not read, it carries what it had" : "");
    backend_log(line);
}

char *sh_map_settings_on_save(const char *json, size_t len, size_t *out_len)
{
    sh_map_settings s;
    sh_map_settings_report r;
    char *out, line[320], what[96];
    char *values = NULL, *comments = NULL;
    size_t vn = 0, cn = 0;
    AcquireSRWLockShared(&g_lock);
    s = g_current;
    if (g_values.count) values = sh_json_serialize_object(&g_values, 0, &vn);
    if (g_values.count && !values) {
        ReleaseSRWLockShared(&g_lock);
        backend_log("SETTINGS: could not serialize the map's authored settings");
        return NULL;
    }
    if (g_decl_comments.count) comments = sh_json_serialize_object(&g_decl_comments, 0, &cn);
    if (g_decl_comments.count && !comments) {
        ReleaseSRWLockShared(&g_lock);
        free(values);
        backend_log("SETTINGS: could not serialize the map's declaration comments");
        return NULL;
    }
    ReleaseSRWLockShared(&g_lock);
    out = ms_put(json, len, &s, values, vn, comments, cn, out_len, &r);
    free(values);
    free(comments);
    if (r.written || r.failed) {
        ms_describe(&s, what, sizeof what);
        _snprintf_s(line, sizeof line, _TRUNCATE, "SETTINGS: map saved: %s; %u setting(s) in the snapmap-plus member%s",
                    what, r.written, r.failed ? "; FAILED: the saved text did not read, it carries what it had" : "");
        backend_log(line);
    }
    return out;
}
