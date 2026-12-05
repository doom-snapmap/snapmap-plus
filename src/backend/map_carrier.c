/* The "snapmap-plus" root member of a saved map (map_carrier.h): find it,
 * read its parts, strip it, and write it back last at the root. Text only;
 * no engine dependency. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "map_carrier.h"
#include "config_json.h"
#include "map_shards.h"

#define CR_ERR(...) do { if (err && err_cap) _snprintf_s(err, err_cap, _TRUNCATE, __VA_ARGS__); } while (0)

#define CR_PARTS 3
static const char *const cr_parts[CR_PARTS] = {"mods", "settings", "nav"};

static size_t cr_ws(const char *s, size_t n, size_t i)
{
    while (i < n && sh_shard_is_ws(s[i])) i++;
    return i;
}

/* Past the string starting at s[i] == '"'; 0 when unterminated. */
static size_t cr_string(const char *s, size_t n, size_t i)
{
    const char *p, *q;
    if (i >= n || s[i] != '"') return 0;
    p = s + i + 1;
    for (;;) {
        q = (const char *)memchr(p, '"', (size_t)(s + n - p));
        if (!q) return 0;
        {
            /* An odd run of backslashes before the quote escapes it. */
            size_t bs = 0;
            while (q - bs > s + i + 1 && q[-1 - (ptrdiff_t)bs] == '\\') bs++;
            if (!(bs & 1)) return (size_t)(q - s) + 1;
        }
        p = q + 1;
    }
}

/* Past one value starting at s[i] (no leading whitespace); 0 when malformed. */
static size_t cr_value(const char *s, size_t n, size_t i)
{
    size_t depth = 0;
    if (i >= n) return 0;
    if (s[i] == '"') return cr_string(s, n, i);
    if (s[i] != '{' && s[i] != '[') {
        size_t start = i;
        while (i < n && s[i] != ',' && s[i] != '}' && s[i] != ']' && !sh_shard_is_ws(s[i])) i++;
        return i > start ? i : 0;
    }
    while (i < n) {
        char c = s[i];
        if (c == '"') {
            size_t e = cr_string(s, n, i);
            if (!e) return 0;
            i = e;
            continue;
        }
        if (c == '{' || c == '[') depth++;
        else if (c == '}' || c == ']') {
            if (depth == 0) return 0;
            if (--depth == 0) return i + 1;
        }
        i++;
    }
    return 0;
}

typedef struct cr_member {
    size_t key_from, key_to;      /* key body, no quotes */
    size_t value_from, value_to;
    size_t prev_end;              /* end of the previous member's value, or the '{' + 1 */
    size_t next_key;              /* start of the next member's key, 0 when last */
} cr_member;

typedef int (*cr_visit_fn)(void *ctx, const char *s, const cr_member *m);

/* Walk the members of the object starting at s[i] == '{'. Returns the index
 * past its '}', 0 when malformed. The visitor sees each member once its
 * successor is known; returning 0 stops the walk (still a success). */
static size_t cr_object(const char *s, size_t n, size_t i, cr_visit_fn visit, void *ctx)
{
    cr_member m, pending;
    int have = 0;
    if (i >= n || s[i] != '{') return 0;
    memset(&m, 0, sizeof m);
    m.prev_end = i + 1;
    i = cr_ws(s, n, i + 1);
    if (i < n && s[i] == '}') return i + 1;
    for (;;) {
        size_t k_end;
        if (i >= n || s[i] != '"') return 0;
        k_end = cr_string(s, n, i);
        if (!k_end) return 0;
        if (have) {
            pending.next_key = i;
            if (visit && !visit(ctx, s, &pending)) visit = NULL;
            have = 0;
        }
        m.key_from = i + 1;
        m.key_to = k_end - 1;
        i = cr_ws(s, n, k_end);
        if (i >= n || s[i] != ':') return 0;
        i = cr_ws(s, n, i + 1);
        m.value_from = i;
        m.value_to = cr_value(s, n, i);
        if (!m.value_to) return 0;
        m.next_key = 0;
        pending = m;
        have = 1;
        m.prev_end = m.value_to;
        i = cr_ws(s, n, m.value_to);
        if (i < n && s[i] == ',') { i = cr_ws(s, n, i + 1); continue; }
        if (i < n && s[i] == '}') {
            if (visit) (void)visit(ctx, s, &pending);
            return i + 1;
        }
        return 0;
    }
}

static int cr_key_is(const char *s, const cr_member *m, const char *key)
{
    size_t kl = strlen(key);
    return m->key_to - m->key_from == kl && !memcmp(s + m->key_from, key, kl);
}

typedef struct cr_root_ctx { sh_carrier_view *v; } cr_root_ctx;

static int cr_root_visit(void *ctx, const char *s, const cr_member *m)
{
    sh_carrier_view *v = ((cr_root_ctx *)ctx)->v;
    if (!cr_key_is(s, m, SH_CARRIER_KEY)) return 1;
    if (v->members++ == 0) {
        v->value_from = m->value_from;
        v->value_to = m->value_to;
        if (m->prev_end > 0 && s[m->prev_end - 1] != '{') {
            /* Not the first member: from the end of the one before it. */
            v->cut_from = m->prev_end;
            v->cut_to = m->value_to;
        } else {
            v->cut_from = m->key_from - 1;
            v->cut_to = m->next_key ? m->next_key : m->value_to;
        }
    }
    return 1;
}

typedef struct cr_inner_ctx { sh_carrier_view *v; int format_seen; int bad; } cr_inner_ctx;

static int cr_inner_visit(void *ctx, const char *s, const cr_member *m)
{
    cr_inner_ctx *c = (cr_inner_ctx *)ctx;
    sh_carrier_view *v = c->v;
    char first = s[m->value_from];
    if (cr_key_is(s, m, "format")) {
        if (c->format_seen++) { c->bad = 1; return 0; }
        if (m->value_to - m->value_from == 1 && first >= '0' && first <= '9')
            v->format = first - '0';
        return 1;
    }
    if (cr_key_is(s, m, "mods")) {
        if (first != '[' || v->mods.present) { c->bad = 1; return 0; }
        v->mods.present = 1; v->mods.from = m->value_from; v->mods.to = m->value_to;
    } else if (cr_key_is(s, m, "settings")) {
        if (first != '{' || v->settings.present) { c->bad = 1; return 0; }
        v->settings.present = 1; v->settings.from = m->value_from; v->settings.to = m->value_to;
    } else if (cr_key_is(s, m, "nav")) {
        if (first != '[' || v->nav.present) { c->bad = 1; return 0; }
        v->nav.present = 1; v->nav.from = m->value_from; v->nav.to = m->value_to;
    }
    return 1;
}

int sh_carrier_view_read(const char *json, size_t len, sh_carrier_view *view)
{
    sh_carrier_view v;
    cr_root_ctx rc;
    size_t i, end;
    memset(&v, 0, sizeof v);
    if (view) memset(view, 0, sizeof *view);
    if (!json || !len) return 0;
    /* The common case: a map that never names the key is not walked. */
    if (!sh_shard_find(json, len, "\"" SH_CARRIER_KEY "\"", SH_CARRIER_KEY_LEN + 2)) {
        i = cr_ws(json, len, 0);
        return i < len && json[i] == '{';
    }
    rc.v = &v;
    i = cr_ws(json, len, 0);
    end = cr_object(json, len, i, cr_root_visit, &rc);
    if (!end || cr_ws(json, len, end) != len) {
        memset(&v, 0, sizeof v);
        if (view) *view = v;
        return 0;
    }
    if (!v.members) { if (view) *view = v; return 1; }
    v.state = SH_CARRIER_PRESENT;
    if (v.members > 1) {
        v.state = SH_CARRIER_MALFORMED;
        _snprintf_s(v.why, sizeof v.why, _TRUNCATE, "the map has %u members named %s", v.members, SH_CARRIER_KEY);
    } else if (json[v.value_from] != '{') {
        v.state = SH_CARRIER_MALFORMED;
        strcpy_s(v.why, sizeof v.why, "it is not an object");
    } else {
        cr_inner_ctx ic;
        memset(&ic, 0, sizeof ic);
        ic.v = &v;
        if (!cr_object(json, v.value_to, v.value_from, cr_inner_visit, &ic) || ic.bad) {
            v.state = SH_CARRIER_MALFORMED;
            v.format = 0;
            strcpy_s(v.why, sizeof v.why, "a part has the wrong type or appears twice");
        } else if (v.format != SH_CARRIER_FORMAT[0] - '0') {
            v.state = SH_CARRIER_MALFORMED;
            strcpy_s(v.why, sizeof v.why, "its format is not one this Snapmap+ reads");
        }
    }
    if (v.state == SH_CARRIER_MALFORMED) {
        memset(&v.mods, 0, sizeof v.mods);
        memset(&v.settings, 0, sizeof v.settings);
        memset(&v.nav, 0, sizeof v.nav);
    }
    if (view) *view = v;
    return 1;
}

int sh_carrier_part(const char *json, size_t len, const char *part, size_t *from, size_t *to)
{
    sh_carrier_view v;
    const sh_carrier_span *sp;
    if (!sh_carrier_view_read(json, len, &v) || v.state == SH_CARRIER_ABSENT) return 0;
    if (v.state == SH_CARRIER_MALFORMED) return -1;
    if (!part) return 0;
    if (!strcmp(part, "mods")) sp = &v.mods;
    else if (!strcmp(part, "settings")) sp = &v.settings;
    else if (!strcmp(part, "nav")) sp = &v.nav;
    else return 0;
    if (!sp->present) return 0;
    if (from) *from = sp->from;
    if (to) *to = sp->to;
    return 1;
}

void sh_carrier_describe(const sh_carrier_view *v, char *out, size_t cap)
{
    if (!out || !cap) return;
    out[0] = 0;
    if (!v || v->state == SH_CARRIER_ABSENT) return;
    if (v->state == SH_CARRIER_MALFORMED) {
        _snprintf_s(out, cap, _TRUNCATE, "%s member refused (%s); the map loads without it", SH_CARRIER_KEY, v->why);
        return;
    }
    _snprintf_s(out, cap, _TRUNCATE, "%s member, %zu bytes: %s%s%s%s", SH_CARRIER_KEY,
                v->value_to - v->value_from,
                v->mods.present ? "mods " : "",
                v->settings.present ? "settings " : "", v->nav.present ? "nav " : "",
                (v->mods.present || v->settings.present || v->nav.present) ? "" : "no parts");
}

static char *cr_cut(const char *json, size_t len, size_t from, size_t to, size_t *out_len)
{
    char *out = (char *)HeapAlloc(GetProcessHeap(), 0, len - (to - from) + 1);
    if (!out) return NULL;
    memcpy(out, json, from);
    memcpy(out + from, json + to, len - to);
    out[len - (to - from)] = 0;
    if (out_len) *out_len = len - (to - from);
    return out;
}

char *sh_carrier_strip(const char *json, size_t len, size_t *out_len)
{
    sh_carrier_view view;
    sh_carrier_view_read(json, len, &view);
    return sh_carrier_strip_view(json, len, &view, out_len);
}

char *sh_carrier_strip_view(const char *json, size_t len, const sh_carrier_view *view, size_t *out_len)
{
    sh_carrier_view next;
    char *owned = NULL;
    if (out_len) *out_len = 0;
    for (unsigned count = 0; view->members && count < 64; count++) {
        char *cut = cr_cut(json, len, view->cut_from, view->cut_to, &len);
        if (owned) HeapFree(GetProcessHeap(), 0, owned);
        if (!cut) return NULL;
        owned = cut;
        json = cut;
        if (view->members == 1) break;
        sh_carrier_view_read(json, len, &next);
        view = &next;
    }
    if (owned && out_len) *out_len = len;
    return owned;
}

static __inline char cr_virt_at(const char *json, size_t cut_from, size_t cut_to, size_t idx)
{
    return idx < cut_from ? json[idx] : json[idx + (cut_to - cut_from)];
}

static void cr_emit_virt(char *out, size_t *w, const char *json, size_t cut_from, size_t cut_to,
                         size_t from_v, size_t to_v)
{
    size_t skip = cut_to - cut_from;
    if (from_v < cut_from) {
        size_t first_end = to_v < cut_from ? to_v : cut_from;
        size_t n = first_end - from_v;
        if (n) { memcpy(out + *w, json + from_v, n); *w += n; }
    }
    if (to_v > cut_from) {
        size_t second_start = from_v > cut_from ? from_v : cut_from;
        size_t n = to_v - second_start;
        if (n) { memcpy(out + *w, json + second_start + skip, n); *w += n; }
    }
}

char *sh_carrier_put_all(const char *json, size_t len, const sh_carrier_put_spec *spec,
                         size_t *out_len, char *err, size_t err_cap)
{
    sh_carrier_view v;
    const sh_carrier_part_op *ops[CR_PARTS];
    const char *pv[CR_PARTS] = {NULL, NULL, NULL};
    size_t pl[CR_PARTS] = {0, 0, 0}, need, w, close, before, i;
    int any_op = 0, any = 0, empty_root;
    char *base = NULL, *out = NULL;
    const char *src;
    size_t src_len, cut_from = 0, cut_to = 0;
    if (out_len) *out_len = 0;
    if (err && err_cap) err[0] = 0;
    if (!spec) return NULL;
    ops[0] = &spec->mods;
    ops[1] = &spec->settings;
    ops[2] = &spec->nav;
    for (i = 0; i < CR_PARTS; i++) {
        if (ops[i]->op != SH_CARRIER_PART_KEEP &&
            ops[i]->op != SH_CARRIER_PART_SET &&
            ops[i]->op != SH_CARRIER_PART_REMOVE) {
            CR_ERR("invalid part operation");
            return NULL;
        }
        if (ops[i]->op != SH_CARRIER_PART_KEEP) any_op = 1;
    }
    if (!any_op) return NULL;
    if (!json || !len || !sh_carrier_view_read(json, len, &v)) { CR_ERR("the map text did not read"); return NULL; }
    if (v.state == SH_CARRIER_PRESENT) {
        const sh_carrier_span *sp[CR_PARTS] = {&v.mods, &v.settings, &v.nav};
        for (i = 0; i < CR_PARTS; i++)
            if (sp[i]->present) { pv[i] = json + sp[i]->from; pl[i] = sp[i]->to - sp[i]->from; }
    }
    for (i = 0; i < CR_PARTS; i++) {
        if (ops[i]->op == SH_CARRIER_PART_SET) {
            pv[i] = ops[i]->value;
            pl[i] = ops[i]->value ? ops[i]->value_len : 0;
        } else if (ops[i]->op == SH_CARRIER_PART_REMOVE) {
            pv[i] = NULL;
            pl[i] = 0;
        }
        if (pv[i]) any = 1;
    }

    if (v.members > 1) {
        base = sh_carrier_strip_view(json, len, &v, &src_len);
        if (!base) { CR_ERR("no memory to rewrite the map"); return NULL; }
        src = base;
        cut_from = cut_to = src_len;
    } else if (v.members == 1) {
        if (!any) {
            out = cr_cut(json, len, v.cut_from, v.cut_to, out_len);
            if (!out) CR_ERR("no memory to rewrite the map");
            return out;
        }
        src = json;
        cut_from = v.cut_from;
        cut_to = v.cut_to;
        src_len = len - (cut_to - cut_from);
    } else {
        if (!any) return NULL;               /* nothing to carry, nothing carried */
        src = json;
        src_len = len;
        cut_from = cut_to = len;
    }
    if (!any) {
        if (out_len) *out_len = src_len;
        return base;
    }
    /* The root's closing brace, and whether the root has any member. */
    close = src_len;
    while (close > 0 && sh_shard_is_ws(cr_virt_at(src, cut_from, cut_to, close - 1))) close--;
    if (close == 0 || cr_virt_at(src, cut_from, cut_to, close - 1) != '}') {
        if (base) HeapFree(GetProcessHeap(), 0, base);
        CR_ERR("the map text does not end its root object");
        return NULL;
    }
    close--;
    before = close;
    while (before > 0 && sh_shard_is_ws(cr_virt_at(src, cut_from, cut_to, before - 1))) before--;
    empty_root = (before > 0 && cr_virt_at(src, cut_from, cut_to, before - 1) == '{');

    need = src_len + 64 + SH_CARRIER_KEY_LEN;
    for (i = 0; i < CR_PARTS; i++) if (pv[i]) need += pl[i] + 16;
    out = (char *)HeapAlloc(GetProcessHeap(), 0, need);
    if (!out) {
        if (base) HeapFree(GetProcessHeap(), 0, base);
        CR_ERR("no memory to write the member");
        return NULL;
    }
    w = 0;
#define CR_EMIT(p, n) do { memcpy(out + w, (p), (n)); w += (n); } while (0)
#define CR_LIT(s) CR_EMIT((s), sizeof(s) - 1)
    cr_emit_virt(out, &w, src, cut_from, cut_to, 0, before);
    if (!empty_root) CR_LIT(",");
    CR_LIT("\"" SH_CARRIER_KEY "\":{\"format\":" SH_CARRIER_FORMAT);
    for (i = 0; i < CR_PARTS; i++) {
        if (!pv[i]) continue;
        CR_LIT(",\"");
        CR_EMIT(cr_parts[i], strlen(cr_parts[i]));
        CR_LIT("\":");
        CR_EMIT(pv[i], pl[i]);
    }
    CR_LIT("}");
    cr_emit_virt(out, &w, src, cut_from, cut_to, before, src_len);
#undef CR_LIT
#undef CR_EMIT
    out[w] = 0;
    if (base) HeapFree(GetProcessHeap(), 0, base);
    if (w == len && !memcmp(out, json, len)) {
        HeapFree(GetProcessHeap(), 0, out);
        return NULL;                           /* already that */
    }
    if (out_len) *out_len = w;
    return out;
}

char *sh_carrier_put(const char *json, size_t len, const char *part, const char *value, size_t value_len,
                     size_t *out_len, char *err, size_t err_cap)
{
    sh_carrier_put_spec spec;
    sh_carrier_part_op *dst = NULL;
    memset(&spec, 0, sizeof spec);
    if (part && !strcmp(part, "mods")) dst = &spec.mods;
    else if (part && !strcmp(part, "settings")) dst = &spec.settings;
    else if (part && !strcmp(part, "nav")) dst = &spec.nav;
    if (!dst) {
        if (out_len) *out_len = 0;
        CR_ERR("unknown part");
        return NULL;
    }
    dst->op = value ? SH_CARRIER_PART_SET : SH_CARRIER_PART_REMOVE;
    dst->value = value;
    dst->value_len = value ? value_len : 0;
    return sh_carrier_put_all(json, len, &spec, out_len, err, err_cap);
}

int sh_carrier_array_next(const char **cursor, const char *end, const char **elem, size_t *elem_len)
{
    const char *base = *cursor;
    size_t n = (size_t)(end - base), i = cr_ws(base, n, 0), after;
    if (i >= n) return -1;
    if (base[i] == '[') {
        i = cr_ws(base, n, i + 1);
        if (i < n && base[i] == ']') { *cursor = base + i + 1; return 0; }
    } else if (base[i] == ',') {
        i = cr_ws(base, n, i + 1);
    } else if (base[i] == ']') {
        *cursor = base + i + 1;
        return 0;
    } else return -1;
    after = cr_value(base, n, i);
    if (!after) return -1;
    *elem = base + i;
    *elem_len = after - i;
    i = cr_ws(base, n, after);
    if (i >= n || (base[i] != ',' && base[i] != ']')) return -1;
    *cursor = base + i;
    return 1;
}

typedef struct cr_find_ctx { const char *key; const char *value; size_t value_len; int found; } cr_find_ctx;

static int cr_find_visit(void *ctx, const char *s, const cr_member *m)
{
    cr_find_ctx *c = (cr_find_ctx *)ctx;
    if (!cr_key_is(s, m, c->key)) return 1;
    c->value = s + m->value_from;
    c->value_len = m->value_to - m->value_from;
    c->found = 1;
    return 0;
}

int sh_carrier_object_member(const char *obj, const char *end, const char *key, const char **value,
                             size_t *value_len)
{
    cr_find_ctx c;
    size_t n = (size_t)(end - obj), i;
    memset(&c, 0, sizeof c);
    c.key = key;
    i = cr_ws(obj, n, 0);
    if (!cr_object(obj, n, i, cr_find_visit, &c)) return -1;
    if (c.found) {
        if (value) *value = c.value;
        if (value_len) *value_len = c.value_len;
    }
    return c.found;
}

int sh_carrier_object_string(const char *obj, const char *end, const char *key, const char **body,
                             size_t *body_len)
{
    const char *v = NULL;
    size_t n = 0;
    int got = sh_carrier_object_member(obj, end, key, &v, &n);
    if (got != 1) return got;
    if (*v != '"' || n < 2) return -1;
    if (body) *body = v + 1;
    if (body_len) *body_len = n - 2;
    return 1;
}

static int cr_word(const char *s, size_t n, const char *word)
{
    return n == strlen(word) && memcmp(s, word, n) == 0;
}

static int cr_id(const char *s, size_t n, const char *punct)
{
    if (!n) return 0;
    for (size_t i = 0; i < n; i++)
        if (!(s[i] >= 'a' && s[i] <= 'z') && !(s[i] >= 'A' && s[i] <= 'Z') &&
            !sh_shard_is_digit(s[i]) && !memchr(punct, s[i], strlen(punct))) return 0;
    return 1;
}

static int cr_salt(const char *s, size_t n)
{
    if (n != 8 || s[0] < 'a' || s[0] > 'z') return 0;
    for (size_t i = 1; i < n; i++)
        if (!(s[i] >= 'a' && s[i] <= 'z') && !sh_shard_is_digit(s[i])) return 0;
    return 1;
}

static int cr_old_row(const char *obj, size_t n, int salt_only)
{
    const char *id, *mod;
    size_t id_len, mod_len;
    if (sh_carrier_object_string(obj, obj+n, "id", &id, &id_len) == 1 &&
        id_len && cr_id(id,1,"") && cr_id(id,id_len,"._-") &&
        sh_carrier_object_member(obj, obj+n, "bundle", NULL, NULL) == 1) return 1;
    if (sh_carrier_object_string(obj, obj+n, "mod", &mod, &mod_len) != 1) return 0;
    return (mod_len > 8 && mod[8] == '@' && cr_salt(mod,8)) || (salt_only && cr_salt(mod,mod_len));
}

static int cr_number(const char *s, size_t n)
{
    if (n < 1 || n > 7) return 0;
    for (size_t i = 0; i < n; i++) if (!sh_shard_is_digit(s[i])) return 0;
    return 1;
}

/* Read one dotted suffix backwards. Module and package names can themselves contain dots. */
static int cr_suffix(const char *start, const char **end, int digest)
{
    const char *last = *end, *s = last;
    while (s > start && s[-1] != '.') s--;
    if (s == start) return 0;
    if (digest) {
        if (last - s != 16) return 0;
        for (const char *p=s; p<last; p++)
            if (!sh_shard_is_digit(*p) && !(*p >= 'a' && *p <= 'f')) return 0;
    } else if (!cr_number(s,(size_t)(last-s))) return 0;
    *end = s-1;
    return 1;
}

static int cr_old_setting(const char *v, size_t n, int bounds)
{
    size_t i;
    int digit=0;
    if (n<3 || v[0]<'1' || v[0]>(bounds?'1':'4') || v[1]!=';') return 0;
    for (i=2;i<n;i++) {
        if (v[i]>='0' && v[i]<='9') digit=1;
        else if (!v[i] || !strchr("+-.eE; ",v[i])) return 0;
    }
    return digit;
}

static int cr_hex(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (!sh_shard_is_digit(s[i]) && !(s[i] >= 'a' && s[i] <= 'f')) return 0;
    return 1;
}

static int cr_old_variable(const char *name, size_t n, const char *v, size_t vn)
{
    const char *end = name+n, *start, *dot;
    if (cr_word(name,n,"smp.render.v1") || cr_word(name,n,"smp.bounds.v1"))
        return cr_old_setting(v,vn,cr_word(name,n,"smp.bounds.v1"));
    if (n==97 && !memcmp(name,"smpref.delivery.",16) && name[80]=='.' && vn)
        return cr_hex(name+16,64) && cr_hex(name+81,16);
    if (n>8 && !memcmp(name,"smpbind.",8) && vn) {
        start = name+8;
        if (!cr_suffix(start,&end,1) || !cr_suffix(start,&end,0)) return 0;
        return cr_number(start,(size_t)(end-start));
    }
    if (n>8 && !memcmp(name,"smpmod1.",8)) {
        size_t decoded;
        char *row;
        int old;
        start = name+8;
        dot = memchr(start,'.',(size_t)(end-start));
        if (!dot || !cr_number(start,(size_t)(dot-start)) || !cr_number(dot+1,(size_t)(end-dot-1)) ||
            !vn || v[cr_ws(v,vn,0)]!='{') return 0;
        row = malloc(vn+1);
        if (!row) return 1;
        old = sh_native_json_decode_string(v-1,vn+2,row,vn+1,&decoded) && cr_old_row(row,decoded,0);
        free(row);
        return old;
    }
    if (n>6 && !memcmp(name,"smpkg.",6)) {
        start = name+6;
        return cr_suffix(start,&end,1) && cr_suffix(start,&end,0) && cr_suffix(start,&end,0) &&
               cr_id(start,(size_t)(end-start),"._-");
    }
    if (n>7 && !memcmp(name,"smnav1.",7)) {
        start = name+7;
        if (!cr_suffix(start,&end,1) || !cr_suffix(start,&end,1) ||
            !cr_suffix(start,&end,0) || !cr_suffix(start,&end,0)) return 0;
        dot=end;
        while (dot>start && dot[-1]!='.') dot--;
        return dot>start && cr_id(dot,(size_t)(end-dot),"_-") &&
               cr_id(start,(size_t)(dot-1-start),"./_-") && memchr(start,'/',(size_t)(dot-1-start));
    }
    return 0;
}

static int cr_old_variables(const char *json, size_t n)
{
    const char *vars, *rows, *end, *row;
    size_t vn, rn, count;
    if (!sh_shard_find(json,n,"\"smp",4) && !sh_shard_find(json,n,"\"smnav1.",8)) return 0;
    if (sh_carrier_object_member(json,json+n,"variables",&vars,&vn)!=1 ||
        sh_carrier_object_member(vars,vars+vn,"string",&rows,&rn)!=1) return 0;
    end=rows+rn;
    while (sh_carrier_array_next(&rows,end,&row,&count)==1) {
        const char *info,*name,*type,*value;
        size_t in,nn,tn,valn;
        if (sh_carrier_object_member(row,row+count,"info",&info,&in)==1 &&
            sh_carrier_object_string(info,info+in,"~type",&type,&tn)==1 && cr_word(type,tn,"snapVarInfo_t") &&
            sh_carrier_object_string(info,info+in,"name",&name,&nn)==1 &&
            sh_carrier_object_string(row,row+count,"initialValue",&value,&valn)==1 &&
            cr_old_variable(name,nn,value,valn)) return 1;
    }
    return 0;
}

int sh_map_old_shape_view(const char *json, size_t len, const sh_carrier_view *view)
{
    const char *block, *end, *rows, *elem;
    size_t n, en;
    int earlier;   /* a member of an earlier format: any setting, navigation set or mod row in it is that format's */
    if (!json || !len || !view) return SH_MAP_OLD_NONE;
    if (cr_old_variables(json,len)) return SH_MAP_OLD_VARIABLES;
    if (view->members!=1 || view->format<1 || view->format>SH_CARRIER_FORMAT[0]-'0') return SH_MAP_OLD_NONE;
    block=json+view->value_from;
    end=json+view->value_to;
    earlier = view->format < SH_CARRIER_FORMAT[0]-'0';
    if (earlier) {
        const char *settings,*value;
        size_t sn,vn;
        if (sh_carrier_object_member(block,end,"settings",&settings,&sn)==1 &&
            ((sh_carrier_object_string(settings,settings+sn,"bounds",&value,&vn)==1 && cr_old_setting(value,vn,1)) ||
             (sh_carrier_object_string(settings,settings+sn,"render",&value,&vn)==1 && cr_old_setting(value,vn,0))))
            return SH_MAP_OLD_FORMAT;
        if (sh_carrier_object_member(block,end,"nav",&rows,&n)==1) {
            const char *nav_end=rows+n;
            while (sh_carrier_array_next(&rows,nav_end,&elem,&en)==1) {
                if (sh_carrier_object_string(elem,elem+en,"module",&value,&vn)==1 && vn &&
                    sh_carrier_object_string(elem,elem+en,"class",&value,&vn)==1 && vn &&
                    sh_carrier_object_string(elem,elem+en,"digest",&value,&vn)==1 && vn &&
                    sh_carrier_object_member(elem,elem+en,"data",NULL,NULL)==1) return SH_MAP_OLD_FORMAT;
            }
        }
    }
    if (sh_carrier_object_member(block,end,"mods",&rows,&n)==1) {
        const char *mods_end=rows+n;
        while (sh_carrier_array_next(&rows,mods_end,&elem,&en)==1)
            if (cr_old_row(elem,en,earlier)) return earlier ? SH_MAP_OLD_FORMAT : SH_MAP_OLD_ROWS;
    }
    return SH_MAP_OLD_NONE;
}

int sh_map_old_shape(const char *json, size_t len)
{
    sh_carrier_view view;
    sh_carrier_view_read(json, len, &view);
    return sh_map_old_shape_view(json, len, &view);
}
