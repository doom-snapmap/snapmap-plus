/* modregistry.c -- see modregistry.h. The per-map apply of the declared bundles' derived edits (decl_tree.c) and the
 * conductor's spawn-type bits; no engine calls and no index access (the serving index, modserve.c, collects the
 * sources and serves the result). */
#include <windows.h>
#include <ctype.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../common/text.h"
#include "modregistry.h"
#include "decl_tree.h"
#include "mp_json.h"

int sh_modregistry_stock_bit(unsigned value)
{
    return (value && value <= (1u << 18) && !(value & (value - 1))) || value == (1u << 30);
}

const char *const SH_MR_GROWN_LISTS[SH_MR_GROWN_LIST_COUNT] = {
    "generated/decls/snappropertyinspector_whitelistencounterdecl/single_encounters_white_list_inspector.decl",
    "generated/decls/snappropertyinspector_whitelistencounterdecllist/single_encounters_white_list_list_inspector.decl",
    "generated/decls/snappropertyinspector_whitelistencounterdecllist/boss_encounters_white_list_list_inspector.decl",
};

const char *const SH_MR_UNIVERSAL_AMMO_TABLES[SH_MR_UNIVERSAL_AMMO_COUNT] = {
    "generated/decls/propuniversalammo/coop/ammopickup_small.decl",
    "generated/decls/propuniversalammo/coop/ammopickup_med.decl",
    "generated/decls/propuniversalammo/coop/ammopickup_single.decl",
    "generated/decls/propuniversalammo/coop/ammopickup_shell.decl",
    "generated/decls/propuniversalammo/coop/ammopickup_shell_10.decl",
    "generated/decls/propuniversalammo/coop/ammopickup_bullet.decl",
    "generated/decls/propuniversalammo/coop/ammopickup_bullet_20.decl",
    "generated/decls/propuniversalammo/coop/ammopickup_cell.decl",
    "generated/decls/propuniversalammo/coop/ammopickup_cell_30.decl",
    "generated/decls/propuniversalammo/coop/ammopickup_rocket.decl",
    "generated/decls/propuniversalammo/coop/ammopickup_fuel.decl",
    "generated/decls/propuniversalammo/coop/ammopickup_bfg.decl",
};

/* spawnAIType_t, 13954591 (reference/enumvals_schema.json; the four readers
 * of an AI's type treat it as 32 bits). */
static const struct { const char *name; unsigned bit; } MR_SPAWN_FLAGS[] = {
    { "SPAWN_AI_TYPE_ZOMBIE_SCIENTIST", 1u << 0 }, { "SPAWN_AI_TYPE_ZOMBIE_SECURITY", 1u << 1 },
    { "SPAWN_AI_TYPE_IMP", 1u << 2 }, { "SPAWN_AI_TYPE_HELL_SOLDIER", 1u << 3 },
    { "SPAWN_AI_TYPE_SHOTGUN_SOLDIER", 1u << 4 }, { "SPAWN_AI_TYPE_BEAM_DEMON", 1u << 5 },
    { "SPAWN_AI_TYPE_HELL_KNIGHT", 1u << 6 }, { "SPAWN_AI_TYPE_BARON", 1u << 7 },
    { "SPAWN_AI_TYPE_MANCUBUS", 1u << 8 }, { "SPAWN_AI_TYPE_CYBER_MANCUBUS", 1u << 9 },
    { "SPAWN_AI_TYPE_ARCHVILE", 1u << 10 }, { "SPAWN_AI_TYPE_REVENANT", 1u << 11 },
    { "SPAWN_AI_TYPE_CACODEMON", 1u << 12 }, { "SPAWN_AI_TYPE_PINKY", 1u << 13 },
    { "SPAWN_AI_TYPE_SPECTRE", 1u << 14 }, { "SPAWN_AI_TYPE_LOST_SOUL", 1u << 15 },
    { "SPAWN_AI_TYPE_ZOMBIE_WELDER", 1u << 16 }, { "SPAWN_AI_TYPE_ANY_ZOMBIE", 1u << 17 },
    { "SPAWN_AI_TYPE_ZOMBIE_UNWILLING", 1u << 18 }, { "SPAWN_AI_TYPE_ANY", 1u << 30 },
};

int sh_modregistry_spawn_flag(const char *word, size_t n, unsigned *bit)
{
    size_t i;
    for (i = 0; word && i < sizeof MR_SPAWN_FLAGS / sizeof MR_SPAWN_FLAGS[0]; ++i)
        if (strlen(MR_SPAWN_FLAGS[i].name) == n && !_strnicmp(word, MR_SPAWN_FLAGS[i].name, n)) {
            if (bit) *bit = MR_SPAWN_FLAGS[i].bit;
            return 1;
        }
    return 0;
}

int sh_modregistry_type_words(const char *value, size_t n, unsigned *own, unsigned *standin)
{
    size_t i = 0;
    unsigned mine = 0, like = 0;
    while (value && i < n) {
        size_t s, m;
        while (i < n && (value[i] == ' ' || value[i] == '\t')) i++;
        s = i;
        while (i < n && value[i] != ' ' && value[i] != '\t') i++;
        m = i - s;
        if (!m) continue;
        if (m < 11 && strspn(value + s, "0123456789") >= m) {
            char nb[16];
            unsigned v;
            memcpy(nb, value + s, m);
            nb[m] = 0;
            v = (unsigned)strtoul(nb, NULL, 10);
            if (sh_modregistry_stock_bit(v)) like |= v;
            else if (v && !mine) mine = v;
        } else {
            unsigned b = 0;
            if (sh_modregistry_spawn_flag(value + s, m, &b)) like |= b;
        }
    }
    if (own) *own = mine;
    if (standin) *standin = like;
    return mine != 0;
}
/* ------------------------------------------------------------------ small text */

typedef struct mr_buf { char *p; size_t n, cap; int oom; } mr_buf;

static void mr_put(mr_buf *b, const char *s, size_t n)
{
    if (b->oom || !n) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 1024;
        char *g;
        while (cap < b->n + n + 1) cap *= 2;
        g = (char *)realloc(b->p, cap);
        if (!g) { b->oom = 1; return; }
        b->p = g;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

static void mr_puts(mr_buf *b, const char *s) { mr_put(b, s, strlen(s)); }

static char *mr_done(mr_buf *b, size_t *out_len)
{
    if (b->oom) { free(b->p); return NULL; }
    if (!b->p) { b->p = (char *)malloc(1); if (!b->p) return NULL; b->p[0] = 0; }
    if (out_len) *out_len = b->n;
    return b->p;
}

static char *mr_strdup(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    char *d = (char *)malloc(n + 1);
    if (d) { if (n) memcpy(d, s, n); d[n] = 0; }
    return d;
}

/* Decl text tokens: words, strings, braces, '=' and ';'; comments skipped. */
enum { MT_END, MT_WORD, MT_STR, MT_LB, MT_RB, MT_EQ, MT_SEMI, MT_OTHER };
typedef struct mr_tok { int kind; size_t at, n; } mr_tok;

static mr_tok mr_next(const char *t, size_t len, size_t *pos)
{
    mr_tok k = { MT_END, 0, 0 };
    size_t i = *pos;
    for (;;) {
        while (i < len && (t[i] == ' ' || t[i] == '\t' || t[i] == '\r' || t[i] == '\n')) i++;
        if (i + 1 < len && t[i] == '/' && t[i + 1] == '/') { while (i < len && t[i] != '\n') i++; continue; }
        if (i + 1 < len && t[i] == '/' && t[i + 1] == '*') {
            i += 2;
            while (i + 1 < len && !(t[i] == '*' && t[i + 1] == '/')) i++;
            i = i + 2 <= len ? i + 2 : len;
            continue;
        }
        break;
    }
    k.at = i;
    if (i >= len) { *pos = len; k.at = len; return k; }
    if (t[i] == '"') {
        for (++i; i < len && t[i] != '"'; ++i) if (t[i] == '\\' && i + 1 < len) ++i;
        if (i < len) ++i;
        k.kind = MT_STR;
    } else if (t[i] == '{') { k.kind = MT_LB; ++i; }
    else if (t[i] == '}') { k.kind = MT_RB; ++i; }
    else if (t[i] == '=') { k.kind = MT_EQ; ++i; }
    else if (t[i] == ';') { k.kind = MT_SEMI; ++i; }
    else if (strchr("()", t[i])) { k.kind = MT_OTHER; ++i; }
    else {
        while (i < len && !strchr(" \t\r\n{}=;\"()", t[i])) i++;
        k.kind = MT_WORD;
    }
    k.n = i - k.at;
    *pos = i;
    return k;
}

static int mr_word_is(const char *t, const mr_tok *k, const char *w)
{
    size_t n = strlen(w);
    return k->kind == MT_WORD && k->n == n && !_strnicmp(t + k->at, w, n);
}

/* The block `name = {` (or `name {`) at `depth` below the outermost brace:
 * *open is the '{' offset and *close the matching '}' offset. 1 found. */
static int mr_find_block(const char *t, size_t len, size_t from, size_t to, const char *name, int want_depth,
                         size_t *open, size_t *close)
{
    size_t pos = from;
    int depth = 0;
    mr_tok prev = { MT_END, 0, 0 }, prev2 = { MT_END, 0, 0 };
    for (;;) {
        mr_tok k = mr_next(t, to < len ? to : len, &pos);
        if (k.kind == MT_END) return 0;
        if (k.kind == MT_LB) {
            int named = (prev.kind == MT_EQ && mr_word_is(t, &prev2, name)) || mr_word_is(t, &prev, name);
            depth++;
            if (named && depth == want_depth + 1) {
                int d = 1;
                *open = k.at;
                for (;;) {
                    mr_tok q = mr_next(t, to < len ? to : len, &pos);
                    if (q.kind == MT_END) return 0;
                    if (q.kind == MT_LB) d++;
                    else if (q.kind == MT_RB && --d == 0) { *close = q.at; return 1; }
                }
            }
        } else if (k.kind == MT_RB) depth--;
        prev2 = prev;
        prev = k;
    }
}

/* ------------------------------------------------------------------ conductor */

int sh_modregistry_conductor_rows(const char *text, size_t len,
                                  void (*fn)(void *context, const char *ai_type, const char *entity_def),
                                  void *context)
{
    size_t open, close, pos;
    int depth = 0, count = 0;
    char *ai = NULL, *def = NULL;
    mr_tok prev = { MT_END, 0, 0 }, prev2 = { MT_END, 0, 0 };
    if (!text || !mr_find_block(text, len, 0, len, "aiTypeList", 2, &open, &close)) return -1;
    pos = open + 1;
    for (;;) {
        mr_tok k = mr_next(text, close, &pos);
        if (k.kind == MT_END) break;
        if (k.kind == MT_LB) { if (++depth == 1) { free(ai); free(def); ai = def = NULL; } }
        else if (k.kind == MT_RB) {
            if (depth-- == 1) { if (fn) fn(context, ai ? ai : "", def ? def : ""); count++; }
        } else if (k.kind == MT_STR && depth == 1 && prev.kind == MT_EQ && prev2.kind == MT_WORD) {
            size_t n = k.n >= 2 ? k.n - 2 : 0;
            char **dst = NULL;
            /* The values whole, whatever their length. */
            if (prev2.n == 6 && !_strnicmp(text + prev2.at, "aiType", 6)) dst = &ai;
            else if (prev2.n == 9 && !_strnicmp(text + prev2.at, "entityDef", 9)) dst = &def;
            if (dst) { free(*dst); *dst = sh_textn(text + k.at + 1, n); }
        }
        prev2 = prev;
        prev = k;
    }
    free(ai);
    free(def);
    return count;
}

char *sh_modregistry_rewrite_bits(const char *text, size_t len, const unsigned *from, const unsigned *to, int n,
                                  size_t *out_len)
{
    size_t pos = 0, copied = 0;
    int changed = 0;
    mr_buf b = { NULL, 0, 0, 0 };
    mr_tok prev = { MT_END, 0, 0 }, prev2 = { MT_END, 0, 0 };
    if (!text) return NULL;
    for (;;) {
        mr_tok k = mr_next(text, len, &pos);
        if (k.kind == MT_END) break;
        if (k.kind == MT_STR && prev.kind == MT_EQ && (mr_word_is(text, &prev2, "memberType") || mr_word_is(text, &prev2, "aiType"))) {
            /* Space-separated flag names and numbers inside the quotes. */
            size_t i = k.at + 1, e = k.at + k.n - 1;
            while (i < e) {
                size_t s = i, m;
                char nb[16];
                while (i < e && text[i] != ' ') i++;
                m = i - s;
                if (m && m < sizeof nb && strspn(text + s, "0123456789") >= m) {
                    unsigned v;
                    int q;
                    memcpy(nb, text + s, m);
                    nb[m] = 0;
                    v = (unsigned)strtoul(nb, NULL, 10);
                    for (q = 0; q < n; ++q)
                        if (from[q] == v && to[q] != v) {
                            char w[16];
                            mr_put(&b, text + copied, s - copied);
                            _snprintf_s(w, sizeof w, _TRUNCATE, "%u", to[q]);
                            mr_puts(&b, w);
                            copied = i;
                            changed = 1;
                            break;
                        }
                }
                while (i < e && text[i] == ' ') i++;
            }
        }
        prev2 = prev;
        prev = k;
    }
    if (!changed) { free(b.p); return NULL; }
    mr_put(&b, text + copied, len - copied);
    return mr_done(&b, out_len);
}

/* Inside a JSON string: the length of a blank at `i` (a space, or an escaped
 * tab, newline or return), 0 for none. */
static size_t mr_json_blank(const char *t, size_t len, size_t i)
{
    if (i < len && t[i] == ' ') return 1;
    if (i + 1 < len && t[i] == '\\' && (t[i + 1] == 't' || t[i + 1] == 'n' || t[i + 1] == 'r')) return 2;
    return 0;
}

char *sh_modregistry_rewrite_edits(const char *edits, size_t len, const unsigned *from, const unsigned *to, int n,
                                   size_t *out_len)
{
    size_t i = 0, copied = 0;
    int changed = 0;
    mr_buf b = { NULL, 0, 0, 0 };
    if (!edits || n <= 0) return NULL;
    while (i < len) {
        static const char *const keys[] = { "memberType", "aiType" };
        size_t kn = 0, j, w;
        int q;
        for (q = 0; q < 2 && !kn; ++q) {
            size_t l = strlen(keys[q]);
            if (i + l <= len && !_strnicmp(edits + i, keys[q], l) &&
                (i == 0 || !(isalnum((unsigned char)edits[i - 1]) || edits[i - 1] == '_') ||
                 (i >= 2 && edits[i - 2] == '\\' && strchr("tnr", edits[i - 1]))) &&
                (i + l == len || !(isalnum((unsigned char)edits[i + l]) || edits[i + l] == '_')))
                kn = l;
        }
        if (!kn) { i++; continue; }
        j = i + kn;
        while ((w = mr_json_blank(edits, len, j)) != 0) j += w;
        if (j >= len || edits[j] != '=') { i = j > i ? j : i + 1; continue; }
        j++;
        while ((w = mr_json_blank(edits, len, j)) != 0) j += w;
        if (j + 1 >= len || edits[j] != '\\' || edits[j + 1] != '"') { i = j; continue; }
        j += 2;
        /* The value's words up to its closing \" */
        while (j < len && !(edits[j] == '\\' && j + 1 < len && edits[j + 1] == '"')) {
            size_t s = j, m;
            if ((w = mr_json_blank(edits, len, j)) != 0) { j += w; continue; }
            while (j < len && edits[j] != ' ' && edits[j] != '\\') j++;
            m = j - s;
            if (m && m < 11 && strspn(edits + s, "0123456789") >= m) {
                char nb[16];
                unsigned v;
                int k;
                memcpy(nb, edits + s, m);
                nb[m] = 0;
                v = (unsigned)strtoul(nb, NULL, 10);
                for (k = 0; k < n; ++k)
                    if (from[k] == v && to[k] != v) {
                        char out[16];
                        mr_put(&b, edits + copied, s - copied);
                        _snprintf_s(out, sizeof out, _TRUNCATE, "%u", to[k]);
                        mr_puts(&b, out);
                        copied = j;
                        changed = 1;
                        break;
                    }
            }
            if (!m && j < len && edits[j] == '\\') j += 2;   /* another escape inside the value */
        }
        i = j;
    }
    if (!changed) { free(b.p); return NULL; }
    mr_put(&b, edits + copied, len - copied);
    return mr_done(&b, out_len);
}

char *sh_modregistry_append_list(const char *text, size_t len, const char *list, const char *const *names, int n,
                                 size_t *out_len)
{
    size_t open, close, pos, line_start, num_at = 0, num_len = 0;
    int count = 0, added = 0, k, num = -1;
    char indent[64];
    mr_buf b = { NULL, 0, 0, 0 };
    mr_tok prev = { MT_END, 0, 0 }, prev2 = { MT_END, 0, 0 };
    if (!text || !list || n <= 0 || !mr_find_block(text, len, 0, len, list, 2, &open, &close)) return NULL;
    /* The list's num, its items' count and their indentation. */
    indent[0] = 0;
    pos = open + 1;
    for (;;) {
        mr_tok t = mr_next(text, close, &pos);
        if (t.kind == MT_END) break;
        if (t.kind == MT_WORD && prev.kind == MT_EQ && mr_word_is(text, &prev2, "num")) {
            num_at = t.at;
            num_len = t.n;
            num = atoi(text + t.at);
        }
        if (t.kind == MT_WORD && t.n > 5 && !_strnicmp(text + t.at, "item[", 5)) {
            size_t s = t.at;
            count++;
            while (s > open && text[s - 1] != '\n') s--;
            if (t.at - s < sizeof indent) { memcpy(indent, text + s, t.at - s); indent[t.at - s] = 0; }
        }
        prev2 = prev;
        prev = t;
    }
    if (!indent[0]) {          /* an empty list: one level deeper than its closing brace */
        size_t s = close;
        while (s > open && text[s - 1] != '\n') s--;
        if (close - s + 1 < sizeof indent) { memcpy(indent, text + s, close - s); indent[close - s] = '\t'; indent[close - s + 1] = 0; }
    }
    /* New items go on their own lines before the closing brace's line, or just
     * before the brace when the list closes on a line of its own content. */
    line_start = close;
    while (line_start > open && text[line_start - 1] != '\n') line_start--;
    for (pos = line_start; pos < close; ++pos)
        if (text[pos] != ' ' && text[pos] != '\t') { line_start = close; break; }
    if (num < 0) num = count;
    {
        mr_buf items = { NULL, 0, 0, 0 };
        int inline_close = line_start == close && (close == 0 || text[close - 1] != '\n');
        for (k = 0; k < n; ++k) {
            const char *nm = names[k];
            size_t l = nm ? strlen(nm) : 0, at;
            int held = 0, d;
            char line[640];
            if (!l) continue;
            for (at = open; at + l + 2 <= close && !held; ++at)
                held = text[at] == '"' && text[at + l + 1] == '"' && !_strnicmp(text + at + 1, nm, l);
            for (d = 0; d < k && !held; ++d) held = names[d] && !_stricmp(names[d], nm);
            if (held) continue;
            if (inline_close) _snprintf_s(line, sizeof line, _TRUNCATE, "item[%d] = \"%s\"; ", num + added, nm);
            else _snprintf_s(line, sizeof line, _TRUNCATE, "%sitem[%d] = \"%s\";\n", indent, num + added, nm);
            mr_puts(&items, line);
            added++;
        }
        if (!added) { free(items.p); return NULL; }
        if (num_at && num_at < line_start) {
            char nb[16];
            _snprintf_s(nb, sizeof nb, _TRUNCATE, "%d", num + added);
            mr_put(&b, text, num_at);
            mr_puts(&b, nb);
            mr_put(&b, text + num_at + num_len, line_start - (num_at + num_len));
        } else mr_put(&b, text, line_start);
        mr_put(&b, items.p, items.n);
        free(items.p);
    }
    mr_put(&b, text + line_start, len - line_start);
    return mr_done(&b, out_len);
}

const char *sh_modregistry_flag_name(unsigned bit, char *buf, size_t cap)
{
    int b;
    for (b = SH_MR_BIT_FIRST; b <= SH_MR_BIT_LAST; ++b)
        if (bit == (1u << b)) {
            if (!buf || !cap) return NULL;
            _snprintf_s(buf, cap, _TRUNCATE, "SPAWN_AI_TYPE_MOD_%d", b);
            return buf;
        }
    return NULL;
}

int sh_modregistry_decl_string(const char *text, size_t len, const char *key, char *buf, size_t cap)
{
    size_t pos = 0;
    mr_tok prev = { MT_END, 0, 0 }, prev2 = { MT_END, 0, 0 };
    if (buf && cap) buf[0] = 0;
    if (!text || !key || !buf || !cap) return 0;
    for (;;) {
        mr_tok k = mr_next(text, len, &pos);
        if (k.kind == MT_END) return 0;
        if (k.kind == MT_STR && prev.kind == MT_EQ && mr_word_is(text, &prev2, key)) {
            size_t n = k.n >= 2 ? k.n - 2 : 0;
            if (n >= cap) n = cap - 1;
            memcpy(buf, text + k.at + 1, n);
            buf[n] = 0;
            return 1;
        }
        prev2 = prev;
        prev = k;
    }
}

int sh_modregistry_placeable_encounter(const char *text, size_t len, char *buf, size_t cap)
{
    char cls[64];
    if (buf && cap) buf[0] = 0;
    if (!sh_modregistry_decl_string(text, len, "class", cls, sizeof cls) || _stricmp(cls, "idPlaceableSnapAIEncounter"))
        return 0;
    return sh_modregistry_decl_string(text, len, "encounterToSpawn", buf, cap) && buf[0];
}

char *sh_modregistry_append_flags(const char *text, size_t len, const sh_mr_flag *flags, int n, size_t *out_len)
{
    size_t open, close, pos, line_start, num_at = 0, num_len = 0;
    int count = 0, added = 0, k, num = -1;
    char indent[64];
    mr_buf b = { NULL, 0, 0, 0 }, items = { NULL, 0, 0, 0 };
    mr_tok prev = { MT_END, 0, 0 }, prev2 = { MT_END, 0, 0 };
    if (!text || !flags || n <= 0 || !mr_find_block(text, len, 0, len, "values", 2, &open, &close)) return NULL;
    indent[0] = 0;
    pos = open + 1;
    for (;;) {
        mr_tok t = mr_next(text, close, &pos);
        if (t.kind == MT_END) break;
        if (t.kind == MT_WORD && prev.kind == MT_EQ && mr_word_is(text, &prev2, "num")) {
            num_at = t.at;
            num_len = t.n;
            num = atoi(text + t.at);
        }
        if (t.kind == MT_WORD && t.n > 5 && !_strnicmp(text + t.at, "item[", 5)) {
            size_t s = t.at;
            count++;
            while (s > open && text[s - 1] != '\n') s--;
            if (t.at - s < sizeof indent) { memcpy(indent, text + s, t.at - s); indent[t.at - s] = 0; }
        }
        prev2 = prev;
        prev = t;
    }
    if (!indent[0]) {          /* an empty list: one level deeper than its closing brace */
        size_t s = close;
        while (s > open && text[s - 1] != '\n') s--;
        if (close - s + 1 < sizeof indent) { memcpy(indent, text + s, close - s); indent[close - s] = '\t'; indent[close - s + 1] = 0; }
    }
    /* New items go on their own lines before the closing brace's line. */
    line_start = close;
    while (line_start > open && text[line_start - 1] != '\n') line_start--;
    for (pos = line_start; pos < close; ++pos)
        if (text[pos] != ' ' && text[pos] != '\t') return NULL;
    if (num < 0) num = count;
    for (k = 0; k < n; ++k) {
        const char *v = flags[k].value;
        size_t l = v ? strlen(v) : 0, at;
        int held = 0, d;
        char line[1024];
        if (!l) continue;
        for (at = open; at + l + 2 <= close && !held; ++at)
            held = text[at] == '"' && text[at + l + 1] == '"' && !_strnicmp(text + at + 1, v, l);
        for (d = 0; d < k && !held; ++d) held = flags[d].value && !_stricmp(flags[d].value, v);
        if (held) continue;
        _snprintf_s(line, sizeof line, _TRUNCATE, "%sitem[%d] = {\n%s\tenumValue = \"%s\";\n", indent, num + added,
                    indent, v);
        mr_puts(&items, line);
        if (flags[k].label && flags[k].label[0]) {
            _snprintf_s(line, sizeof line, _TRUNCATE, "%s\tlabel = \"%s\";\n", indent, flags[k].label);
            mr_puts(&items, line);
        }
        if (flags[k].description && flags[k].description[0]) {
            _snprintf_s(line, sizeof line, _TRUNCATE, "%s\tdescription = \"%s\";\n", indent, flags[k].description);
            mr_puts(&items, line);
        }
        _snprintf_s(line, sizeof line, _TRUNCATE, "%s}\n", indent);
        mr_puts(&items, line);
        added++;
    }
    if (!added || items.oom) { free(items.p); return NULL; }
    if (num_at && num_at < line_start) {
        char nb[16];
        _snprintf_s(nb, sizeof nb, _TRUNCATE, "%d", num + added);
        mr_put(&b, text, num_at);
        mr_puts(&b, nb);
        mr_put(&b, text + num_at + num_len, line_start - (num_at + num_len));
    } else mr_put(&b, text, line_start);
    mr_put(&b, items.p, items.n);
    free(items.p);
    mr_put(&b, text + line_start, len - line_start);
    return mr_done(&b, out_len);
}

/* ------------------------------------------------------------------ weapon inspectors & snapWeaponFamily */

static const char *const MR_WPN_FAMILY_STOCK[] = {
    "WEAPON_FAMILY_NONE",
    "WEAPON_FAMILY_COMBAT_SHOTGUN",
    "WEAPON_FAMILY_SUPER_SHOTGUN",
    "WEAPON_FAMILY_PLASMA_RIFLE",
    "WEAPON_FAMILY_ROCKET_LAUNCHER",
    "WEAPON_FAMILY_HEAVY_ASSAULT_RIFLE",
    "WEAPON_FAMILY_POWER_WEAPONS",
    "WEAPON_FAMILY_CHAINGUN",
    "WEAPON_FAMILY_REPEATER",
    "WEAPON_FAMILY_VORTEX_RIFLE",
    "WEAPON_FAMILY_FLARE_RIFLE",
    "WEAPON_FAMILY_LIGHTNING_GUN",
    "WEAPON_FAMILY_GAUSS_RIFLE",
    "WEAPON_FAMILY_BFG",
    "WEAPON_FAMILY_PISTOL",
    "WEAPON_FAMILY_STATIC_RIFLE",
    "WEAPON_FAMILY_CHAINSAW",
};

int sh_modregistry_weapon_family_stock(const char *word, size_t n)
{
    size_t i;
    if (!word || !n) return 1;
    if (n == 2 && word[0] == '-' && word[1] == '1') return 1;
    for (i = 0; i < sizeof MR_WPN_FAMILY_STOCK / sizeof MR_WPN_FAMILY_STOCK[0]; ++i)
        if (strlen(MR_WPN_FAMILY_STOCK[i]) == n && !_strnicmp(word, MR_WPN_FAMILY_STOCK[i], n)) return 1;
    if (n < 11 && strspn(word, "0123456789") >= n) {
        char nb[16];
        unsigned long v;
        memcpy(nb, word, n);
        nb[n] = 0;
        v = strtoul(nb, NULL, 10);
        if (v < (1ul << SH_MR_WPN_BIT_FIRST)) return 1;
        return 0;
    }
    return 0;
}

static int mr_wpn_family_key_field(const char *t, const mr_tok *k)
{
    return mr_word_is(t, k, "snapWeaponFamily") || mr_word_is(t, k, "weaponFamily");
}

static void mr_wpn_family_scan(const char *text, size_t len,
                               void (*fn)(void *ctx, const char *tok, size_t n), void *ctx)
{
    size_t pos = 0;
    mr_tok prev = { MT_END, 0, 0 }, prev2 = { MT_END, 0, 0 };
    if (!text) return;
    for (;;) {
        mr_tok k = mr_next(text, len, &pos);
        if (k.kind == MT_END) break;
        if (prev.kind == MT_EQ && mr_wpn_family_key_field(text, &prev2)) {
            if (k.kind == MT_STR && k.n >= 2) {
                size_t i = k.at + 1, e = k.at + k.n - 1;
                while (i < e) {
                    size_t s, m;
                    while (i < e && (text[i] == ' ' || text[i] == '\t')) i++;
                    s = i;
                    while (i < e && text[i] != ' ' && text[i] != '\t') i++;
                    m = i - s;
                    if (m && !sh_modregistry_weapon_family_stock(text + s, m)) fn(ctx, text + s, m);
                }
            } else if (k.kind == MT_WORD && k.n > 0) {
                if (!sh_modregistry_weapon_family_stock(text + k.at, k.n)) fn(ctx, text + k.at, k.n);
            }
        }
        prev2 = prev;
        prev = k;
    }
}

char *sh_modregistry_rewrite_weapon_families(const char *text, size_t len, const char *const *from,
                                             const unsigned *to, int n, size_t *out_len)
{
    size_t pos = 0, copied = 0;
    int changed = 0;
    mr_buf b = { NULL, 0, 0, 0 };
    mr_tok prev = { MT_END, 0, 0 }, prev2 = { MT_END, 0, 0 };
    if (!text || !from || !to || n <= 0) return NULL;
    for (;;) {
        mr_tok k = mr_next(text, len, &pos);
        if (k.kind == MT_END) break;
        if (prev.kind == MT_EQ && mr_wpn_family_key_field(text, &prev2)) {
            if (k.kind == MT_STR && k.n >= 2) {
                size_t i = k.at + 1, e = k.at + k.n - 1;
                while (i < e) {
                    size_t s, m;
                    int q;
                    while (i < e && (text[i] == ' ' || text[i] == '\t')) i++;
                    s = i;
                    while (i < e && text[i] != ' ' && text[i] != '\t') i++;
                    m = i - s;
                    if (!m) continue;
                    for (q = 0; q < n; ++q) {
                        if (from[q] && strlen(from[q]) == m && !_strnicmp(text + s, from[q], m)) {
                            char w[16];
                            size_t wl;
                            _snprintf_s(w, sizeof w, _TRUNCATE, "%u", to[q]);
                            wl = strlen(w);
                            if (wl != m || memcmp(text + s, w, m) != 0) {
                                mr_put(&b, text + copied, s - copied);
                                mr_put(&b, w, wl);
                                copied = i;
                                changed = 1;
                            }
                            break;
                        }
                    }
                }
            } else if (k.kind == MT_WORD && k.n > 0) {
                int q;
                for (q = 0; q < n; ++q) {
                    if (from[q] && strlen(from[q]) == k.n && !_strnicmp(text + k.at, from[q], k.n)) {
                        char w[20];
                        _snprintf_s(w, sizeof w, _TRUNCATE, "\"%u\"", to[q]);
                        mr_put(&b, text + copied, k.at - copied);
                        mr_puts(&b, w);
                        copied = k.at + k.n;
                        changed = 1;
                        break;
                    }
                }
            }
        }
        prev2 = prev;
        prev = k;
    }
    if (!changed) { free(b.p); return NULL; }
    mr_put(&b, text + copied, len - copied);
    return mr_done(&b, out_len);
}

/* Append every string in `vals[0..n)` to `list` without deduplicating `vals` (keeps parallel arrays aligned). */
static char *mr_append_raw_list(const char *text, size_t len, const char *list, const char *const *vals, int n,
                                size_t *out_len)
{
    size_t open, close, pos, line_start, num_at = 0, num_len = 0;
    int count = 0, k, num = -1, inline_close;
    char indent[64];
    mr_buf b = { NULL, 0, 0, 0 }, items = { NULL, 0, 0, 0 };
    mr_tok prev = { MT_END, 0, 0 }, prev2 = { MT_END, 0, 0 };
    if (!text || !list || !vals || n <= 0 || !mr_find_block(text, len, 0, len, list, 2, &open, &close)) return NULL;
    indent[0] = 0;
    pos = open + 1;
    for (;;) {
        mr_tok t = mr_next(text, close, &pos);
        if (t.kind == MT_END) break;
        if (t.kind == MT_WORD && prev.kind == MT_EQ && mr_word_is(text, &prev2, "num")) {
            num_at = t.at;
            num_len = t.n;
            num = atoi(text + t.at);
        }
        if (t.kind == MT_WORD && t.n > 5 && !_strnicmp(text + t.at, "item[", 5)) {
            size_t s = t.at;
            count++;
            while (s > open && text[s - 1] != '\n') s--;
            if (t.at - s < sizeof indent) { memcpy(indent, text + s, t.at - s); indent[t.at - s] = 0; }
        }
        prev2 = prev;
        prev = t;
    }
    if (!indent[0]) {
        size_t s = close;
        while (s > open && text[s - 1] != '\n') s--;
        if (close - s + 1 < sizeof indent) { memcpy(indent, text + s, close - s); indent[close - s] = '\t'; indent[close - s + 1] = 0; }
    }
    line_start = close;
    while (line_start > open && text[line_start - 1] != '\n') line_start--;
    for (pos = line_start; pos < close; ++pos)
        if (text[pos] != ' ' && text[pos] != '\t') { line_start = close; break; }
    if (num < 0) num = count;
    inline_close = line_start == close && (close == 0 || text[close - 1] != '\n');
    for (k = 0; k < n; ++k) {
        const char *v = vals[k] ? vals[k] : "";
        char line[640];
        if (inline_close) _snprintf_s(line, sizeof line, _TRUNCATE, "item[%d] = \"%s\"; ", num + k, v);
        else _snprintf_s(line, sizeof line, _TRUNCATE, "%sitem[%d] = \"%s\";\n", indent, num + k, v);
        mr_puts(&items, line);
    }
    if (items.oom) { free(items.p); return NULL; }
    if (num_at && num_at < line_start) {
        char nb[16];
        _snprintf_s(nb, sizeof nb, _TRUNCATE, "%d", num + n);
        mr_put(&b, text, num_at);
        mr_puts(&b, nb);
        mr_put(&b, text + num_at + num_len, line_start - (num_at + num_len));
    } else mr_put(&b, text, line_start);
    mr_put(&b, items.p, items.n);
    free(items.p);
    mr_put(&b, text + line_start, len - line_start);
    return mr_done(&b, out_len);
}

char *sh_modregistry_append_weapons(const char *text, size_t len, const sh_mr_weapon *weapons, int n,
                                    size_t *out_len)
{
    size_t v_open, v_close, cur_len = 0, next_len = 0;
    const char **inv = NULL, **disp = NULL, **desc = NULL;
    char *cur = NULL, *next = NULL;
    int k, m = 0;
    if (!text || !weapons || n <= 0) return NULL;
    if (!mr_find_block(text, len, 0, len, "validInventoryItems", 2, &v_open, &v_close)) return NULL;
    inv = (const char **)calloc((size_t)n, sizeof *inv);
    disp = (const char **)calloc((size_t)n, sizeof *disp);
    desc = (const char **)calloc((size_t)n, sizeof *desc);
    if (!inv || !disp || !desc) { free((void *)inv); free((void *)disp); free((void *)desc); return NULL; }
    for (k = 0; k < n; ++k) {
        const char *wn = weapons[k].weapon;
        size_t l = wn ? strlen(wn) : 0, at;
        int held = 0, d;
        if (!l) continue;
        for (at = v_open; at + l + 2 <= v_close && !held; ++at)
            held = text[at] == '"' && text[at + l + 1] == '"' && !_strnicmp(text + at + 1, wn, l);
        for (d = 0; d < m && !held; ++d) held = !_stricmp(inv[d], wn);
        if (held) continue;
        inv[m] = wn;
        disp[m] = (weapons[k].display_name && weapons[k].display_name[0]) ? weapons[k].display_name : wn;
        desc[m] = (weapons[k].description && weapons[k].description[0]) ? weapons[k].description : "";
        m++;
    }
    if (!m) { free((void *)inv); free((void *)disp); free((void *)desc); return NULL; }
    cur = mr_append_raw_list(text, len, "validInventoryItems", inv, m, &cur_len);
    if (cur) {
        next = mr_append_raw_list(cur, cur_len, "displayNames", disp, m, &next_len);
        if (next) { free(cur); cur = next; cur_len = next_len; }
        next = mr_append_raw_list(cur, cur_len, "descriptionList", desc, m, &next_len);
        if (next) { free(cur); cur = next; cur_len = next_len; }
    }
    free((void *)inv);
    free((void *)disp);
    free((void *)desc);
    if (cur && out_len) *out_len = cur_len;
    return cur;
}

char *sh_modregistry_append_weapon_spawners(const char *text, size_t len, const sh_mr_weapon *weapons, int n,
                                            size_t *out_len)
{
    size_t open, close, pos, line_start, num_at = 0, num_len = 0;
    int count = 0, added = 0, k, num = -1;
    char indent[64];
    mr_buf b = { NULL, 0, 0, 0 }, items = { NULL, 0, 0, 0 };
    mr_tok prev = { MT_END, 0, 0 }, prev2 = { MT_END, 0, 0 };
    if (!text || !weapons || n <= 0 || !mr_find_block(text, len, 0, len, "validSpawnables", 2, &open, &close)) return NULL;
    indent[0] = 0;
    pos = open + 1;
    for (;;) {
        mr_tok t = mr_next(text, close, &pos);
        if (t.kind == MT_END) break;
        if (t.kind == MT_WORD && prev.kind == MT_EQ && mr_word_is(text, &prev2, "num")) {
            num_at = t.at;
            num_len = t.n;
            num = atoi(text + t.at);
        }
        if (t.kind == MT_WORD && t.n > 5 && !_strnicmp(text + t.at, "item[", 5)) {
            size_t s = t.at;
            count++;
            while (s > open && text[s - 1] != '\n') s--;
            if (t.at - s < sizeof indent) { memcpy(indent, text + s, t.at - s); indent[t.at - s] = 0; }
        }
        prev2 = prev;
        prev = t;
    }
    if (!indent[0]) {
        size_t s = close;
        while (s > open && text[s - 1] != '\n') s--;
        if (close - s + 1 < sizeof indent) { memcpy(indent, text + s, close - s); indent[close - s] = '\t'; indent[close - s + 1] = 0; }
    }
    line_start = close;
    while (line_start > open && text[line_start - 1] != '\n') line_start--;
    for (pos = line_start; pos < close; ++pos)
        if (text[pos] != ' ' && text[pos] != '\t') return NULL;
    if (num < 0) num = count;
    for (k = 0; k < n; ++k) {
        const char *es = weapons[k].entity_static;
        const char *ep, *dn;
        size_t l = es ? strlen(es) : 0, at;
        int held = 0, d;
        char line[1024];
        if (!l) continue;
        for (at = open; at + l + 2 <= close && !held; ++at)
            held = text[at] == '"' && text[at + l + 1] == '"' && !_strnicmp(text + at + 1, es, l);
        for (d = 0; d < k && !held; ++d)
            held = weapons[d].entity_static && !_stricmp(weapons[d].entity_static, es);
        if (held) continue;
        ep = (weapons[k].entity_pinata && weapons[k].entity_pinata[0]) ? weapons[k].entity_pinata : es;
        dn = (weapons[k].display_name && weapons[k].display_name[0]) ? weapons[k].display_name :
             (weapons[k].weapon && weapons[k].weapon[0] ? weapons[k].weapon : es);
        _snprintf_s(line, sizeof line, _TRUNCATE,
                    "%sitem[%d] = {\n%s\tdisplayName = \"%s\";\n%s\tentityStatic = \"%s\";\n"
                    "%s\tentityPinata = \"%s\";\n%s}\n",
                    indent, num + added, indent, dn, indent, es, indent, ep, indent);
        mr_puts(&items, line);
        added++;
    }
    if (!added || items.oom) { free(items.p); return NULL; }
    if (num_at && num_at < line_start) {
        char nb[16];
        _snprintf_s(nb, sizeof nb, _TRUNCATE, "%d", num + added);
        mr_put(&b, text, num_at);
        mr_puts(&b, nb);
        mr_put(&b, text + num_at + num_len, line_start - (num_at + num_len));
    } else mr_put(&b, text, line_start);
    mr_put(&b, items.p, items.n);
    free(items.p);
    mr_put(&b, text + line_start, len - line_start);
    return mr_done(&b, out_len);
}

/* ------------------------------------------------------------------ universal ammo composition */

static int mr_contains_ci(const char *hay, const char *needle)
{
    size_t hl, nl, i;
    if (!hay || !needle) return 0;
    nl = strlen(needle);
    if (!nl) return 1;
    hl = strlen(hay);
    if (nl > hl) return 0;
    for (i = 0; i + nl <= hl; ++i) {
        if (!_strnicmp(hay + i, needle, nl)) return 1;
    }
    return 0;
}

int sh_modregistry_ammo_pool_from_hint(const char *hint)
{
    if (!hint || !hint[0]) return SH_MR_AMMO_POOL_OTHER;
    if (mr_contains_ci(hint, "bfg")) return SH_MR_AMMO_POOL_BFG;
    if (mr_contains_ci(hint, "chainsaw") || mr_contains_ci(hint, "fuel")) return SH_MR_AMMO_POOL_FUEL;
    if (mr_contains_ci(hint, "shotgun") || mr_contains_ci(hint, "shell") ||
        mr_contains_ci(hint, "12gauge") || mr_contains_ci(hint, "double_barrel"))
        return SH_MR_AMMO_POOL_SHELL;
    if (mr_contains_ci(hint, "rocket")) return SH_MR_AMMO_POOL_ROCKET;
    if (mr_contains_ci(hint, "cell") || mr_contains_ci(hint, "plasma") ||
        mr_contains_ci(hint, "gauss") || mr_contains_ci(hint, "lightning") ||
        mr_contains_ci(hint, "vortex") || mr_contains_ci(hint, "flare") ||
        mr_contains_ci(hint, "static_cannon") || mr_contains_ci(hint, "static_rifle") ||
        mr_contains_ci(hint, "sniper"))
        return SH_MR_AMMO_POOL_CELL;
    if (mr_contains_ci(hint, "bullet") || mr_contains_ci(hint, "pistol") ||
        mr_contains_ci(hint, "ammoclip_mg") || mr_contains_ci(hint, "mg_") ||
        mr_contains_ci(hint, "chaingun") || mr_contains_ci(hint, "assault") ||
        mr_contains_ci(hint, "repeater") || mr_contains_ci(hint, "killburst") ||
        mr_contains_ci(hint, "smg"))
        return SH_MR_AMMO_POOL_BULLET;
    return SH_MR_AMMO_POOL_OTHER;
}

char *sh_modregistry_append_universal_ammo(const char *text, size_t len, const sh_mr_ammo_item *items, int n,
                                           size_t *out_len)
{
    size_t open, close, pos, line_start, num_at = 0, num_len = 0;
    int count = 0, max_idx = -1, added = 0, k, num = -1, depth = 0, base_idx;
    char indent[64];
    mr_buf b = { NULL, 0, 0, 0 }, block = { NULL, 0, 0, 0 };
    mr_tok prev = { MT_END, 0, 0 }, prev2 = { MT_END, 0, 0 };
    if (!text || !items || n <= 0 || !mr_find_block(text, len, 0, len, "ammoItems", 2, &open, &close)) return NULL;
    indent[0] = 0;
    pos = open + 1;
    for (;;) {
        mr_tok t = mr_next(text, close, &pos);
        if (t.kind == MT_END) break;
        if (t.kind == MT_LB) { depth++; }
        else if (t.kind == MT_RB) { if (depth > 0) depth--; }
        else if (depth == 0) {
            if (t.kind == MT_WORD && prev.kind == MT_EQ && mr_word_is(text, &prev2, "num")) {
                num_at = t.at;
                num_len = t.n;
                num = atoi(text + t.at);
            }
            if (t.kind == MT_WORD && t.n > 5 && !_strnicmp(text + t.at, "item[", 5)) {
                int idx = atoi(text + t.at + 5);
                size_t s = t.at;
                count++;
                if (idx > max_idx) max_idx = idx;
                while (s > open && text[s - 1] != '\n') s--;
                if (t.at - s < sizeof indent) { memcpy(indent, text + s, t.at - s); indent[t.at - s] = 0; }
            }
        }
        prev2 = prev;
        prev = t;
    }
    if (!indent[0]) {
        size_t s = close;
        while (s > open && text[s - 1] != '\n') s--;
        if (close - s + 1 < sizeof indent) {
            memcpy(indent, text + s, close - s);
            indent[close - s] = '\t';
            indent[close - s + 1] = 0;
        }
    }
    line_start = close;
    while (line_start > open && text[line_start - 1] != '\n') line_start--;
    for (pos = line_start; pos < close; ++pos)
        if (text[pos] != ' ' && text[pos] != '\t') { line_start = close; break; }
    base_idx = (num >= 0) ? ((max_idx + 1 > num) ? (max_idx + 1) : num)
                          : ((max_idx + 1 > count) ? (max_idx + 1) : count);
    for (k = 0; k < n; ++k) {
        const char *at_name = items[k].ammo_type;
        size_t l = at_name ? strlen(at_name) : 0, at;
        int held = 0, d;
        char line[768];
        if (!l) continue;
        for (at = open; at + l + 2 <= close && !held; ++at)
            held = text[at] == '"' && text[at + l + 1] == '"' && !_strnicmp(text + at + 1, at_name, l);
        for (d = 0; d < k && !held; ++d)
            held = items[d].ammo_type && !_stricmp(items[d].ammo_type, at_name);
        if (held) continue;
        _snprintf_s(line, sizeof line, _TRUNCATE, "%sitem[%d] = {\n%s\tammoType = \"%s\";\n",
                    indent, base_idx + added, indent, at_name);
        mr_puts(&block, line);
        if (items[k].count > 0) {
            _snprintf_s(line, sizeof line, _TRUNCATE, "%s\tcount = %d;\n", indent, items[k].count);
            mr_puts(&block, line);
        }
        if (items[k].bonus_count > 0) {
            _snprintf_s(line, sizeof line, _TRUNCATE, "%s\tbonusCount = %d;\n", indent, items[k].bonus_count);
            mr_puts(&block, line);
        }
        _snprintf_s(line, sizeof line, _TRUNCATE, "%s}\n", indent);
        mr_puts(&block, line);
        added++;
    }
    if (!added || block.oom) { free(block.p); return NULL; }
    if (num_at && num_at < line_start) {
        char nb[16];
        _snprintf_s(nb, sizeof nb, _TRUNCATE, "%d", base_idx + added);
        mr_put(&b, text, num_at);
        mr_puts(&b, nb);
        mr_put(&b, text + num_at + num_len, line_start - (num_at + num_len));
    } else {
        /* Some stock tables (e.g. ammopickup_single.decl) inherit num from their parent
         * without writing num locally; emit num explicitly so the engine parses new items. */
        char nline[96];
        _snprintf_s(nline, sizeof nline, _TRUNCATE, "\n%snum = %d;", indent, base_idx + added);
        mr_put(&b, text, open + 1);
        mr_puts(&b, nline);
        mr_put(&b, text + open + 1, line_start - (open + 1));
    }
    mr_put(&b, block.p, block.n);
    free(block.p);
    mr_put(&b, text + line_start, len - line_start);
    return mr_done(&b, out_len);
}

/* ------------------------------------------------------------------ generation */

static void mr_line(sh_mr_result *r, const char *fmt, ...)
{
    char *buf;
    va_list ap;
    char **g;
    va_start(ap, fmt);
    buf = sh_vtextf(fmt, ap);
    va_end(ap);
    if (!buf) return;
    g = (char **)realloc(r->lines, sizeof(char *) * (size_t)(r->nlines + 1));
    if (!g) { free(buf); return; }
    r->lines = g;
    r->lines[r->nlines++] = buf;
}

static int mr_grow(void **arr, int n, size_t elem)
{
    void *g = realloc(*arr, elem * (size_t)(n + 1));
    if (!g) return 0;
    *arr = g;
    return 1;
}

/* The numbers in a memberType value that are not stock bits. */
static int mr_custom_numbers(const char *text, size_t len, unsigned *out, int cap)
{
    size_t pos = 0;
    int n = 0;
    mr_tok prev = { MT_END, 0, 0 }, prev2 = { MT_END, 0, 0 };
    for (;;) {
        mr_tok k = mr_next(text, len, &pos);
        if (k.kind == MT_END) break;
        if (k.kind == MT_STR && prev.kind == MT_EQ && mr_word_is(text, &prev2, "memberType")) {
            size_t i = k.at + 1, e = k.at + k.n - 1;
            while (i < e) {
                size_t s = i, m;
                while (i < e && text[i] != ' ') i++;
                m = i - s;
                if (m && m < 11 && strspn(text + s, "0123456789") >= m) {
                    char nb[16];
                    unsigned v;
                    int q, seen = 0;
                    memcpy(nb, text + s, m);
                    nb[m] = 0;
                    v = (unsigned)strtoul(nb, NULL, 10);
                    for (q = 0; q < n; ++q) seen |= out[q] == v;
                    if (!seen && !sh_modregistry_stock_bit(v) && n < cap) out[n++] = v;
                }
                while (i < e && text[i] == ' ') i++;
            }
        }
        prev2 = prev;
        prev = k;
    }
    return n;
}

static int mr_entry_cmp(const void *a, const void *b)
{
    const sh_mr_entry *x = (const sh_mr_entry *)a, *y = (const sh_mr_entry *)b;
    int c;
    if (x->source != y->source) return x->source < y->source ? -1 : 1;
    c = _stricmp(x->encounter ? x->encounter : x->def, y->encounter ? y->encounter : y->def);
    if (c) return c;
    c = _stricmp(x->def, y->def);
    return c ? c : (x->authored < y->authored ? -1 : x->authored > y->authored);
}

static int mr_count(const char *text, size_t len, const char *needle)
{
    size_t n = strlen(needle), i;
    int c = 0;
    for (i = 0; n && i + n <= len; i++) {
        if (text[i] != needle[0] || memcmp(text + i, needle, n)) continue;
        c++;
        i += n - 1;
    }
    return c;
}

/* The body's clip blocks, counted by structure: an `anim "<clip>" {` block directly inside the top-level `events`
 * block. An alias row names its clip without a block and may span lines, so a line test miscounts it; quoted text is
 * skipped and `//` comments run to the line end. */
int sh_modregistry_body_clips(const char *text, size_t len)
{
    size_t i = 0;
    int depth = 0, in_events = 0, c = 0;
    while (i < len) {
        char ch = text[i];
        if (ch == '"') {
            for (i++; i < len && text[i] != '"'; i++) if (text[i] == '\\' && i + 1 < len) i++;
            i++;
            continue;
        }
        if (ch == '/' && i + 1 < len && text[i + 1] == '/') {
            while (i < len && text[i] != '\n') i++;
            continue;
        }
        if (ch == '{') { depth++; i++; continue; }
        if (ch == '}') { if (depth == 2) in_events = 0; if (depth > 0) depth--; i++; continue; }
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_') {
            size_t w = i, j;
            while (i < len && ((text[i] >= 'a' && text[i] <= 'z') || (text[i] >= 'A' && text[i] <= 'Z') ||
                               (text[i] >= '0' && text[i] <= '9') || text[i] == '_')) i++;
            j = i;
            while (j < len && (text[j] == ' ' || text[j] == '\t' || text[j] == '\r' || text[j] == '\n')) j++;
            if (depth == 1 && i - w == 6 && !memcmp(text + w, "events", 6) && j < len && text[j] == '{') in_events = 1;
            else if (depth == 2 && in_events && i - w == 4 && !memcmp(text + w, "anim", 4) && j < len && text[j] == '"') {
                size_t k = j + 1;
                while (k < len && text[k] != '"') { if (text[k] == '\\' && k + 1 < len) k++; k++; }
                k++;
                while (k < len && (text[k] == ' ' || text[k] == '\t' || text[k] == '\r' || text[k] == '\n')) k++;
                if (k < len && text[k] == '{') c++;
            }
            continue;
        }
        i++;
    }
    return c;
}


/* ------------------------------------------------------------------ apply */

typedef struct mr_apply_ctx { sh_mr_result *r; int target; } mr_apply_ctx;

static void mr_apply_line(void *context, const char *text)
{
    mr_apply_ctx *c = (mr_apply_ctx *)context;
    mr_line(c->r, "%s", text);
}

static void mr_apply_clash(void *context, const char *slot, const int *sources, int n, int serving, int by_choice)
{
    mr_apply_ctx *c = (mr_apply_ctx *)context;
    sh_mr_clash *k;
    int i;
    if (!mr_grow((void **)&c->r->clashes, c->r->nclashes, sizeof *c->r->clashes)) return;
    k = &c->r->clashes[c->r->nclashes];
    memset(k, 0, sizeof *k);
    if (!(k->slot = mr_strdup(slot))) return;
    c->r->nclashes++;
    k->target = c->target;
    for (i = 0; i < n && i < SH_MR_CLASH_SOURCES; ++i) k->sources[k->n++] = sources[i];
    k->serving = serving;
    k->by_choice = by_choice;
}

/* A scalar's value without its quotes, whole (malloc'd), or NULL. */
static char *mr_unquote(const sh_dt_node *n)
{
    const char *v = n && !n->block ? n->val : "";
    size_t len = n && !n->block ? n->val_n : 0;
    if (len >= 2 && v[0] == '"' && v[len - 1] == '"') { v++; len -= 2; }
    return sh_textn(v, len);
}

char *sh_mr_weapon_family_parent(const char *text, size_t len)
{
    sh_dt *tree = sh_dt_parse(text, len, NULL, 0);
    sh_dt_node *root = tree ? sh_dt_root(tree) : NULL;
    sh_dt_node *edit = root ? sh_dt_child(root, "edit") : NULL;
    char *parent = NULL;
    if (edit && edit->block && !sh_dt_child(edit, "snapWeaponFamily"))
        parent = mr_unquote(sh_dt_child(root, "inherit"));
    sh_dt_free(tree);
    return parent;
}

/* The bit a map pinned for a source's encounter (a choice SH_MR_PIN "<bit>/<encounter>" keyed by the source's
 * salt), 0 for none. */
static unsigned mr_pin(const sh_mr_choice *choices, int nchoices, const char *key, const char *encounter)
{
    size_t pl = strlen(SH_MR_PIN);
    int i;
    for (i = 0; encounter && key && i < nchoices; ++i) {
        const char *s = choices[i].slot;
        char *end;
        long b;
        if (!s || !choices[i].key || _strnicmp(s, SH_MR_PIN, pl) || _stricmp(choices[i].key, key)) continue;
        b = strtol(s + pl, &end, 10);
        if (*end != '/' || b < SH_MR_BIT_FIRST || b > SH_MR_BIT_LAST || _stricmp(end + 1, encounter)) continue;
        return 1u << b;
    }
    return 0;
}

/* Every member of this encounter requests exactly this custom type. Mixed encounters retain their other members. */
static int mr_only_member(const sh_mr_decl *d, unsigned bit)
{
    size_t pos = 0;
    mr_tok prev = { MT_END, 0, 0 }, field = prev;
    int seen = 0;
    char value[16];
    int len = _snprintf_s(value, sizeof value, _TRUNCATE, "%u", bit);
    for (;;) {
        mr_tok t = mr_next(d->text, d->len, &pos);
        if (t.kind == MT_END) return seen;
        if (t.kind == MT_STR && prev.kind == MT_EQ && mr_word_is(d->text, &field, "memberType")) {
            const char *s = d->text + t.at + 1, *end = s + t.n - 2;
            while (s < end && isspace((unsigned char)*s)) ++s;
            while (s < end && isspace((unsigned char)end[-1])) --end;
            if (end - s != len || memcmp(s, value, (size_t)len)) return 0;
            seen = 1;
        }
        field = prev; prev = t;
    }
}

/* Keep native registrations and remove only added entries whose selected entity cannot load. */
static void mr_drop_unavailable(sh_dt *t, const sh_mr_source *src, int n, int authored)
{
    sh_dt_node *list = sh_dt_at(sh_dt_root(t), "edit/aiTypeList");
    int i;
    if (!list) return;
    for (i = list->nkids - 1; i >= 0; --i) {
        sh_dt_node *it = list->kids[i];
        char *name;
        if (!it->block || it->src < 0 || it->src >= n || !src[it->src].entity_unavailable) continue;
        name = mr_unquote(sh_dt_child(it, "entityDef"));
        if (name && src[it->src].entity_unavailable(src[it->src].context, name)) {
            const sh_mr_source *s = &src[it->src];
            if (authored && s->single_actor) {
                char *a = mr_unquote(sh_dt_child(it, "aiType"));
                unsigned bit = 0, like = 0;
                if (a && sh_modregistry_type_words(a, strlen(a), &bit, &like) && bit) {
                    int k;
                    for (k = 0; k < s->ndecls; ++k)
                        if (!s->decls[k].score && mr_only_member(&s->decls[k], bit))
                            s->single_actor(s->context, s->decls[k].id, name);
                }
                free(a);
            }
            sh_dt_remove_child(list, i);
        }
        free(name);
    }
}

static int mr_conductor(sh_dt *t, const sh_mr_source *src, int n, const sh_mr_choice *choices, int nchoices,
                        sh_mr_result *r)
{
    unsigned taken = 0;
    sh_dt_node *list = sh_dt_at(sh_dt_root(t), "edit/aiTypeList");
    sh_dt_node **items = NULL;
    int i, nitems = 0;
    if (!list) { mr_line(r, "conductor: the generated text has no edit/aiTypeList; no spawn-type bit is assigned"); return 1; }
    items = (sh_dt_node **)calloc((size_t)(list->nkids + 1), sizeof *items);
    if (!items) return 0;
    for (i = 0; i < list->nkids; ++i) {
        sh_dt_node *it = list->kids[i], *ai, *def;
        char *a, *d;
        unsigned v, own = 0, like = 0;
        int q, dup = -1;
        if (!it->block || it->src < 0) continue;
        ai = sh_dt_child(it, "aiType");
        def = sh_dt_child(it, "entityDef");
        a = mr_unquote(ai);
        d = mr_unquote(def);
        if (!a || !d) { free(a); free(d); free(items); return 0; }
        /* SPAWN_AI_TYPE_* names or stock bits alone: the game's own type */
        if (!sh_modregistry_type_words(a, strlen(a), &own, &like)) { free(a); free(d); continue; }
        v = own;
        if (!d[0]) {
            mr_line(r, "conductor: %s adds an aiTypeList item with aiType %s and no entityDef; it keeps that number",
                    src[it->src].who, a);
            free(a); free(d);
            continue;
        }
        free(a);
        for (q = 0; q < r->nentries && dup < 0; ++q)
            if (r->entries[q].source == it->src && r->entries[q].authored == (unsigned)v) dup = q;
        items[nitems++] = it;
        if (dup >= 0) { free(d); continue; }   /* one number listed twice by a source: one bit */
        if (!mr_grow((void **)&r->entries, r->nentries, sizeof *r->entries)) { free(d); free(items); return 0; }
        {
            sh_mr_entry *e = &r->entries[r->nentries++];
            const sh_mr_source *so = &src[it->src];
            int dd;
            memset(e, 0, sizeof *e);
            e->source = it->src;
            e->authored = (unsigned)v;
            e->standin = like;
            e->def = d;
            /* The encounter that names the number orders the entry. */
            for (dd = 0; dd < so->ndecls; ++dd) {
                unsigned nums[8];
                int k, nn;
                if (so->decls[dd].score) continue;
                nn = mr_custom_numbers(so->decls[dd].text, so->decls[dd].len, nums, 8);
                for (k = 0; k < nn; ++k)
                    if (nums[k] == (unsigned)v && (!e->encounter || _stricmp(so->decls[dd].name, e->encounter) < 0)) {
                        char *name = mr_strdup(so->decls[dd].name);
                        if (name) { free(e->encounter); e->encounter = name; }
                    }
            }
        }
    }
    if (r->nentries) qsort(r->entries, (size_t)r->nentries, sizeof *r->entries, mr_entry_cmp);
    /* The map's pins first: a pinned bit stays with its demon while it is free. */
    for (i = 0; i < r->nentries; ++i) {
        sh_mr_entry *e = &r->entries[i];
        unsigned pin = mr_pin(choices, nchoices, src[e->source].key, e->encounter);
        if (pin && !(taken & pin)) { e->bit = pin; e->pinned = 1; taken |= pin; }
    }
    /* A pin no listed demon claims is a demon of this map whose content is not here (its mod's folder is absent,
     * modmanifest.c keeps its pin at a save): its type stays out of the others' reach while a free one is left, so
     * the map's AI Filters and the demon keep their type when the content is back. */
    {
        unsigned reserved = 0;
        size_t pl = strlen(SH_MR_PIN);
        int c, b;
        for (c = 0; c < nchoices; ++c) {
            const char *slot = choices[c].slot;
            char *end;
            long bit;
            int claimed = 0;
            if (!slot || !choices[c].key || _strnicmp(slot, SH_MR_PIN, pl)) continue;
            bit = strtol(slot + pl, &end, 10);
            if (*end != '/' || bit < SH_MR_BIT_FIRST || bit > SH_MR_BIT_LAST) continue;
            for (i = 0; i < r->nentries && !claimed; ++i)
                claimed = r->entries[i].encounter && src[r->entries[i].source].key &&
                          !_stricmp(src[r->entries[i].source].key, choices[c].key) &&
                          !_stricmp(r->entries[i].encounter, end + 1);
            if (!claimed && !(taken & (1u << bit))) reserved |= 1u << bit;
        }
        for (i = 0; i < r->nentries && reserved; ++i) {
            sh_mr_entry *e = &r->entries[i];
            if (e->pinned) continue;
            for (b = SH_MR_BIT_FIRST; b <= SH_MR_BIT_LAST && !e->bit; ++b)
                if (!((taken | reserved) & (1u << b))) { e->bit = 1u << b; taken |= e->bit; }
        }
        if (reserved) {
            int kept = 0;
            for (b = SH_MR_BIT_FIRST; b <= SH_MR_BIT_LAST; ++b) kept += (reserved >> b) & 1;
            mr_line(r, "conductor: %d type(s) kept for the map's demons whose content is not here", kept);
        }
    }
    for (i = 0; i < r->nentries; ++i) {
        sh_mr_entry *e = &r->entries[i];
        int q, b, with = -1;
        if (e->pinned || e->bit) continue;
        for (b = SH_MR_BIT_FIRST; b <= SH_MR_BIT_LAST && !e->bit; ++b)
            if (!(taken & (1u << b))) { e->bit = 1u << b; taken |= e->bit; }
        if (e->bit) continue;
        /* No free type left: the first ported demon standing in for the same stock demon shares it, else the
         * first ported demon (a degrade, never a refusal). */
        for (q = 0; q < r->nentries && with < 0; ++q)
            if (q != i && !r->entries[q].shared && r->entries[q].bit && e->standin &&
                r->entries[q].standin == e->standin) with = q;
        for (q = 0; q < r->nentries && with < 0; ++q)
            if (q != i && !r->entries[q].shared && r->entries[q].bit) with = q;
        if (with < 0) with = 0;
        e->bit = r->entries[with].bit;
        e->shared = 1;
        mr_line(r, "conductor: a map gives at most %d ported demons a spawn type of their own; %s (%s) of %s shares the "
                "type of %s, so the AI Filter and type-based modifiers use the shared class",
                SH_MR_BIT_LAST - SH_MR_BIT_FIRST + 1, e->encounter ? e->encounter : "its encounter", e->def,
                src[e->source].who, r->entries[with].def);
    }
    /* The items take their bits. */
    for (i = 0; i < nitems; ++i) {
        sh_dt_node *ai = sh_dt_child(items[i], "aiType");
        char *a, bit[24];
        unsigned v;
        int q;
        if (!(a = mr_unquote(ai))) { free(items); return 0; }
        (void)sh_modregistry_type_words(a, strlen(a), &v, NULL);
        free(a);
        for (q = 0; q < r->nentries; ++q)
            if (r->entries[q].source == items[i]->src && r->entries[q].authored == (unsigned)v) {
                _snprintf_s(bit, sizeof bit, _TRUNCATE, "\"%u\"", r->entries[q].bit);
                if (!sh_dt_set_value(t, ai, bit, strlen(bit))) { free(items); return 0; }
                break;
            }
    }
    free(items);
    for (i = 0; i < r->nentries; ++i) {
        const char *like = NULL;
        size_t f;
        for (f = 0; f < sizeof MR_SPAWN_FLAGS / sizeof MR_SPAWN_FLAGS[0] && !like; ++f)
            if (r->entries[i].standin & MR_SPAWN_FLAGS[f].bit) like = MR_SPAWN_FLAGS[f].name;
        mr_line(r, "conductor: aiType %u -> %s (%s, %s, authored %u%s%s%s)", r->entries[i].bit, r->entries[i].def,
                src[r->entries[i].source].who, r->entries[i].encounter ? r->entries[i].encounter : "no encounter",
                r->entries[i].authored, like ? ", stands in for " : "", like ? like : "",
                r->entries[i].pinned ? ", pinned by the map" : "");
    }
    return 1;
}

static int mr_remap_sources(const sh_mr_source *src, int n, sh_dt_source *ds, char **rewritten, sh_mr_result *r)
{
    unsigned *from, *to, shared = 0;
    int i, s, ok = 0;
    if (!r->nentries) return 1;
    from = (unsigned *)calloc((size_t)r->nentries, 2 * sizeof *from);
    if (!from) return 0;
    to = from + r->nentries;
    for (i = 0; i < r->nentries; ++i)
        if (r->entries[i].shared) shared |= r->entries[i].bit;
    for (s = 0; s < n; ++s) {
        int m = 0, d;
        size_t len;
        for (i = 0; i < r->nentries; ++i) {
            const sh_mr_entry *e = &r->entries[i];
            if (e->source != s) continue;
            from[m] = e->authored;
            to[m++] = e->bit;
            if (!(e->bit & shared)) continue;
            /* Only a member that names one actor can select that actor ahead of the native type draw. */
            for (d = 0; d < src[s].ndecls; ++d) {
                const sh_mr_decl *decl = &src[s].decls[d];
                if (decl->score || !mr_only_member(decl, e->authored)) continue;
                if (!mr_grow((void **)&r->singles, r->nsingles, sizeof *r->singles)) goto done;
                r->singles[r->nsingles].file = decl->id;
                r->singles[r->nsingles++].actor = e->def;
            }
        }
        if (!m) continue;
        if (ds[s].edits) {
            char *replacement = sh_modregistry_rewrite_edits(ds[s].edits, ds[s].edits_len, from, to, m, &len);
            if (replacement) {
                free(rewritten[s]);
                ds[s].edits = rewritten[s] = replacement;
                ds[s].edits_len = len;
            }
        }
        for (d = 0; d < src[s].ndecls; ++d) {
            char *tx;
            if (src[s].decls[d].score != SH_MR_DECL_ENCOUNTER && src[s].decls[d].score != SH_MR_DECL_SCORE) continue;
            tx = sh_modregistry_rewrite_bits(src[s].decls[d].text, src[s].decls[d].len, from, to, m, &len);
            if (!tx) continue;
            if (!mr_grow((void **)&r->rewrites, r->nrewrites, sizeof *r->rewrites)) { free(tx); goto done; }
            r->rewrites[r->nrewrites].id = src[s].decls[d].id;
            r->rewrites[r->nrewrites].text = tx;
            r->rewrites[r->nrewrites++].len = len;
            mr_line(r, "conductor: %s's %s %s served with the assigned bit", src[s].who,
                    src[s].decls[d].score == SH_MR_DECL_SCORE ? "score" : "encounter", src[s].decls[d].name);
        }
    }
    ok = 1;
done:
    free(from);
    return ok;
}

/* The conductor as served: each aiTypeList item a source added holds its
 * assigned type alone (the stand-in's words beside it are the product's to
 * read, never the game's: a served stock word would make the port that demon). */
static int mr_conductor_serve(sh_dt *t)
{
    sh_dt_node *list = sh_dt_at(sh_dt_root(t), "edit/aiTypeList");
    int i;
    for (i = 0; list && i < list->nkids; ++i) {
        sh_dt_node *it = list->kids[i], *ai;
        char *a, bit[24];
        unsigned own = 0;
        if (!it->block || it->src < 0 || !(ai = sh_dt_child(it, "aiType"))) continue;
        if (!(a = mr_unquote(ai))) return 0;
        if (sh_modregistry_type_words(a, strlen(a), &own, NULL)) {
            _snprintf_s(bit, sizeof bit, _TRUNCATE, "\"%u\"", own);
            if (!sh_dt_set_value(t, ai, bit, strlen(bit))) { free(a); return 0; }
        }
        free(a);
    }
    return 1;
}

/* The flag picker offers each entry's type (one value per bit), labelled with its encounter's strings. */
static int mr_grow_flags(sh_mr_result *out, const sh_mr_source *src, int k, const sh_mr_target *targets)
{
    typedef struct { char name[32], label[256], desc[256]; } mr_flag_text;
    sh_mr_flag *flags = (sh_mr_flag *)calloc((size_t)out->nentries, sizeof *flags);
    mr_flag_text *txt = (mr_flag_text *)calloc((size_t)out->nentries, sizeof *txt);
    int i, nf = 0;
    if (!flags || !txt) { free(flags); free(txt); return 0; }
    for (i = 0; i < out->nentries; ++i) {
        const sh_mr_entry *e = &out->entries[i];
        const sh_mr_source *s = &src[e->source];
        int d;
        if (e->shared || !sh_modregistry_flag_name(e->bit, txt[nf].name, sizeof txt[nf].name)) continue;
        for (d = 0; e->encounter && d < s->ndecls; ++d)
            if (!s->decls[d].score && s->decls[d].name && !_stricmp(s->decls[d].name, e->encounter)) {
                (void)sh_modregistry_decl_string(s->decls[d].text, s->decls[d].len, "displayStringId", txt[nf].label,
                                                 sizeof txt[nf].label);
                (void)sh_modregistry_decl_string(s->decls[d].text, s->decls[d].len, "descriptionStringId",
                                                 txt[nf].desc, sizeof txt[nf].desc);
                break;
            }
        flags[nf].value = txt[nf].name;
        flags[nf].label = txt[nf].label;
        flags[nf].description = txt[nf].desc;
        nf++;
    }
    if (nf) {
        size_t glen = 0;
        const char *base = out->text[k] ? out->text[k] : targets[k].text;
        size_t blen = out->text[k] ? out->len[k] : targets[k].len;
        char *g = base ? sh_modregistry_append_flags(base, blen, flags, nf, &glen) : NULL, *game;
        if (g) {
            free(out->text[k]);
            out->text[k] = g;
            out->len[k] = glen;
            game = sh_dt_game_name(targets[k].request);
            mr_line(out, "%s: the AI Filter's Include AI offers the map's %d ported demon type(s) too",
                    game ? game : targets[k].request, nf);
            free(game);
        }
    }
    free(flags);
    free(txt);
    return 1;
}

const char *sh_modregistry_spawn_picker(const char *name)
{
    const char *path;
    if (!name || _strnicmp(name, "mods/", 5)) return NULL;
    path = strchr(name + 5, '/');
    if (!path || path == name + 5) return NULL;
    if (!_stricmp(path, "/spawn_behaviors/melee")) return SH_MR_SPAWN_MELEE;
    if (!_stricmp(path, "/spawn_behaviors/ranged")) return SH_MR_SPAWN_RANGED;
    return NULL;
}

/* Only copy the two string tokens. A contributor cannot change the
 * inspector's mask, its count mode or any existing numeric selection. */
static int mr_spawn_choices(sh_dt *base, const sh_mr_decl *decl)
{
    sh_dt *extra = sh_dt_parse(decl->text, decl->len, NULL, 0);
    sh_dt_node *src = extra ? sh_dt_at(sh_dt_root(extra), "edit/localizedEnumStrings") : NULL;
    sh_dt_node *dst = sh_dt_at(sh_dt_root(base), "edit/localizedEnumStrings");
    int i, j, added = 0;
    if (!src || !src->list || !dst || !dst->list) goto done;
    for (i = 0; i < src->nkids; ++i) {
        sh_dt_node *item = src->kids[i], *label, *desc;
        if (!item->block) continue;
        label = sh_dt_child(item, "enumString");
        desc = sh_dt_child(item, "enumDescString");
        if (!label || label->block || label->val_n <= 2 || label->val[0] != '"' ||
            (desc && (desc->block || !desc->val_n || desc->val[0] != '"'))) continue;
        for (j = 0; j < dst->nkids; ++j) {
            sh_dt_node *old = sh_dt_child(dst->kids[j], "enumString");
            if (old && old->val_n == label->val_n && !_strnicmp(old->val, label->val, label->val_n)) break;
        }
        if (j == dst->nkids) {
            sh_dt_node *fields[2] = { label, desc };
            sh_dt_node entry = *item;
            entry.kids = fields;
            entry.nkids = desc ? 2 : 1;
            /* The decl writer renumbers dense lists and emits their new num. */
            if (!sh_dt_copy_child(base, dst, &entry)) { added = -1; break; }
            ++added;
        }
    }
done:
    sh_dt_free(extra);
    return added;
}

static int mr_grow_spawn(const sh_mr_source *src, int n, const sh_mr_target *target, sh_dt **tree)
{
    sh_dt *base = *tree;
    int i, d, changed = 0;
    if (_stricmp(target->request, SH_MR_SPAWN_MELEE) && _stricmp(target->request, SH_MR_SPAWN_RANGED)) return 1;
    for (i = 0; i < n; ++i) for (d = 0; d < src[i].ndecls; ++d) {
        const sh_mr_decl *decl = &src[i].decls[d];
        const char *picker;
        int added;
        if (decl->score != SH_MR_DECL_SPAWN_INSP || !decl->text) continue;
        picker = sh_modregistry_spawn_picker(decl->name);
        if (!picker || _stricmp(target->request, picker)) continue;
        if (!base) base = sh_dt_parse(target->text, target->len, NULL, 0);
        if (!base) return 1;
        added = mr_spawn_choices(base, decl);
        if (added < 0) { if (!*tree) sh_dt_free(base); return 0; }
        if (added) changed = 1;
    }
    if (changed) *tree = base;
    else if (!*tree) sh_dt_free(base);
    return 1;
}

static int mr_is_grown_list(const char *request)
{
    int i;
    for (i = 0; request && i < SH_MR_GROWN_LIST_COUNT; ++i) if (!_stricmp(request, SH_MR_GROWN_LISTS[i])) return 1;
    return 0;
}

typedef struct mr_wf_collect {
    sh_mr_result *r;
    int source;
    int start;
    int oom;
} mr_wf_collect;

static void mr_wf_add_tok(void *vctx, const char *tok, size_t n)
{
    mr_wf_collect *c = (mr_wf_collect *)vctx;
    char *copy;
    int i;
    if (c->oom || !tok || !n) return;
    for (i = c->start; i < c->r->nweapon_families; ++i)
        if (strlen(c->r->weapon_families[i].authored) == n &&
            !_strnicmp(c->r->weapon_families[i].authored, tok, n)) return;
    copy = (char *)malloc(n + 1);
    if (!copy) { c->oom = 1; return; }
    for (i = 0; i < (int)n; ++i) copy[i] = (char)tolower((unsigned char)tok[i]);
    copy[n] = 0;
    if (!mr_grow((void **)&c->r->weapon_families, c->r->nweapon_families, sizeof *c->r->weapon_families)) {
        free(copy);
        c->oom = 1;
        return;
    }
    {
        sh_mr_weapon_family *wf = &c->r->weapon_families[c->r->nweapon_families++];
        memset(wf, 0, sizeof *wf);
        wf->source = c->source;
        wf->authored = copy;
    }
}

static int mr_wf_cmp(const void *a, const void *b)
{
    const sh_mr_weapon_family *x = (const sh_mr_weapon_family *)a;
    const sh_mr_weapon_family *y = (const sh_mr_weapon_family *)b;
    if (x->source != y->source) return x->source < y->source ? -1 : 1;
    return _stricmp(x->authored, y->authored);
}

static unsigned mr_wf_preferred_ext_id(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    unsigned long v;
    unsigned id;
    if (!n || n >= 11 || strspn(s, "0123456789") < n) return 0;
    v = strtoul(s, NULL, 10);
    if ((v & SH_MR_WPN_EXT_TAG) == 0u || (v & 0xFFFFu) != 0u || v > (unsigned long)SH_MR_WPN_EXT_VALUE(SH_MR_WPN_EXT_MAX))
        return 0;
    id = (unsigned)((v >> 16) & 0x3FFFu);
    return (id >= SH_MR_WPN_EXT_MIN && id <= SH_MR_WPN_EXT_MAX) ? id : 0;
}

int sh_mr_weapon_filter_contains(const sh_mr_weapon_filter *filter, unsigned family)
{
    if (!filter || family == (unsigned)-1) return 0;
    if (!SH_MR_WPN_IS_EXT(family)) return (filter->stock & family) != 0;
    for (int i = 0; i < filter->count; i++) if (filter->families[i] == family) return 1;
    return 0;
}

/* The enum parser accepts one decimal or a list of named stock bits. A list containing a
 * decimal and stock names loses the decimal. Give such a picker one numeric set handle. */
static int mr_picker_filter(sh_mr_result *r, const char *body, size_t size, char **replacement, size_t *length)
{
    size_t pos = 0;
    mr_tok key;
    while ((key = mr_next(body, size, &pos)).kind != MT_END) {
        if (!mr_word_is(body, &key, "weaponFamily")) continue;
        if (mr_next(body, size, &pos).kind != MT_EQ) continue;
        mr_tok val = mr_next(body, size, &pos);
        if (val.kind != MT_STR || val.n < 3) continue;
        sh_mr_weapon_filter f = {0};
        const char *p = body + val.at + 1, *end = p + val.n - 2;
        while (p < end) {
            while (p < end && isspace((unsigned char)*p)) p++;
            const char *word = p;
            while (p < end && !isspace((unsigned char)*p)) p++;
            size_t n = (size_t)(p - word);
            if (!n) break;
            unsigned value = 0;
            size_t i;
            for (i = 0; i < sizeof MR_WPN_FAMILY_STOCK / sizeof *MR_WPN_FAMILY_STOCK; i++)
                if (n == strlen(MR_WPN_FAMILY_STOCK[i]) && !_strnicmp(word, MR_WPN_FAMILY_STOCK[i], n)) break;
            if (i < sizeof MR_WPN_FAMILY_STOCK / sizeof *MR_WPN_FAMILY_STOCK)
                value = i ? 1u << (i - 1) : (unsigned)-1;
            else {
                char *next;
                value = (unsigned)strtoul(word, &next, 10);
                if (next != p) { free(f.families); return 1; }
            }
            if (value == (unsigned)-1 || value <= 65535) f.stock |= value;
            else if (!sh_mr_weapon_filter_contains(&f, value)) {
                if (!mr_grow((void **)&f.families, f.count, sizeof *f.families)) { free(f.families); return 0; }
                f.families[f.count++] = value;
            }
        }
        if (!f.count || (f.count == 1 && !f.stock)) { free(f.families); return 1; }
        unsigned handle = SH_MR_WPN_FILTER_TAG + (unsigned)r->nweapon_filters;
        mr_buf text = {0};
        char decimal[20];
        if (f.stock == (unsigned)-1) {
            free(f.families);
            strcpy_s(decimal, sizeof decimal, "\"-1\"");
        } else {
            if (!SH_MR_WPN_IS_FILTER(handle) ||
                !mr_grow((void **)&r->weapon_filters, r->nweapon_filters, sizeof f)) { free(f.families); return 0; }
            r->weapon_filters[r->nweapon_filters++] = f;
            snprintf(decimal, sizeof decimal, "\"%u\"", handle);
        }
        mr_put(&text, body, val.at);
        mr_puts(&text, decimal);
        mr_put(&text, body + val.at + val.n, size - val.at - val.n);
        char *result = mr_done(&text, length);
        if (!result) return 0;
        free(*replacement);
        *replacement = result;
        return 1;
    }
    return 1;
}

/* Operate on each contributor's decoded entries before the decl tree merges or chooses between them. */
static int mr_family_edits(const sh_mr_source *s, mr_wf_collect *collect, const char **from,
                           unsigned *to, int n, char **rewritten)
{
    const char *weapon = "generated/decls/weapon/";
    const char *inspector = "generated/decls/snappropertyinspector_weaponcomponentfromentity/";
    if (!s->edits || (!strstr(s->edits, weapon) && !strstr(s->edits, inspector))) return 1;
    mpj *edits = mpj_parse_decoded(s->edits, s->edits_len, 0);
    int changed = 0, ok = edits && edits->type == MPJ_ARR;
    for (int i = 0; ok && i < edits->n; i++) {
        mpj *file = mpj_get(edits->items[i], "file"), *ops = mpj_get(edits->items[i], "ops");
        if (!file || file->type != MPJ_STR || !ops || ops->type != MPJ_ARR ||
            (strncmp(file->text, weapon, strlen(weapon)) && strncmp(file->text, inspector, strlen(inspector)))) continue;
        for (int j = 0; j < ops->n; j++) {
            mpj *entry = mpj_get(ops->items[j], "entry");
            if (!entry || entry->type != MPJ_STR) continue;
            if (collect) {
                mr_wpn_family_scan(entry->text, entry->len, mr_wf_add_tok, collect);
                if (collect->oom) { ok = 0; break; }
            } else {
                size_t len = 0;
                char *body = sh_modregistry_rewrite_weapon_families(entry->text, entry->len, from, to, n, &len);
                if (!body) continue;
                free(entry->text);
                entry->text = body;
                entry->len = len;
                changed = 1;
            }
        }
    }
    if (ok && changed) ok = (*rewritten = mpj_dump_canonical(edits, NULL, NULL, 0)) != NULL;
    mpj_free(edits);
    return ok;
}

static int mr_weapon_families(const sh_mr_source *src, int n, sh_mr_result *r, char **rewritten)
{
    unsigned taken[(SH_MR_WPN_EXT_MAX + 32u) / 32u];
    unsigned next_free = SH_MR_WPN_EXT_MIN;
    int s, d, i;
    const char **from = NULL;
    unsigned *to = NULL;
    int ok = 0;
    memset(taken, 0, sizeof taken);
    for (s = 0; s < n; ++s) {
        mr_wf_collect col;
        col.r = r;
        col.source = s;
        col.start = r->nweapon_families;
        col.oom = 0;
        for (d = 0; d < src[s].ndecls; ++d) {
            int kind = src[s].decls[d].score;
            if (kind != SH_MR_DECL_WEAPON && kind != SH_MR_DECL_WEAPON_INSP) continue;
            mr_wpn_family_scan(src[s].decls[d].text, src[s].decls[d].len, mr_wf_add_tok, &col);
            if (col.oom) return 0;
        }
        if (!mr_family_edits(&src[s], &col, NULL, NULL, 0, NULL)) return 0;
        if (r->nweapon_families - col.start > 1)
            qsort(r->weapon_families + col.start, (size_t)(r->nweapon_families - col.start),
                  sizeof *r->weapon_families, mr_wf_cmp);
    }
    if (!r->nweapon_families) return 1;
    /* Pass 1: preserve valid authored extended IDs SH_MR_WPN_EXT_VALUE(1..16383) when free. */
    for (i = 0; i < r->nweapon_families; ++i) {
        unsigned pref = mr_wf_preferred_ext_id(r->weapon_families[i].authored);
        if (pref && !((taken[pref >> 5] >> (pref & 31u)) & 1u)) {
            r->weapon_families[i].bit = SH_MR_WPN_EXT_VALUE(pref);
            taken[pref >> 5] |= 1u << (pref & 31u);
        }
    }
    /* Pass 2: assign lowest free extended ID (1..16383) for legacy single-bit, symbolic, or colliding families. */
    for (i = 0; i < r->nweapon_families; ++i) {
        sh_mr_weapon_family *wf = &r->weapon_families[i];
        if (wf->bit) continue;
        while (next_free <= SH_MR_WPN_EXT_MAX && ((taken[next_free >> 5] >> (next_free & 31u)) & 1u))
            next_free++;
        if (next_free <= SH_MR_WPN_EXT_MAX) {
            wf->bit = SH_MR_WPN_EXT_VALUE(next_free);
            taken[next_free >> 5] |= 1u << (next_free & 31u);
            next_free++;
        } else {
            unsigned id = SH_MR_WPN_EXT_MIN + ((unsigned)i % SH_MR_WPN_EXT_MAX);
            wf->bit = SH_MR_WPN_EXT_VALUE(id);
            wf->shared = 1;
            mr_line(r, "weapon family: a map gives at most %u custom weapon families their own ID; %s's '%s' shares %u",
                    SH_MR_WPN_EXT_MAX, src[wf->source].who ? src[wf->source].who : "mod", wf->authored, wf->bit);
        }
    }
    for (i = 0; i < r->nweapon_families; ++i) {
        const sh_mr_weapon_family *wf = &r->weapon_families[i];
        mr_line(r, "weapon family: id %u -> %s (authored %s%s)", wf->bit,
                src[wf->source].who ? src[wf->source].who : "mod", wf->authored,
                wf->shared ? ", shared" : "");
    }
    from = (const char **)calloc((size_t)r->nweapon_families, sizeof *from);
    to = (unsigned *)calloc((size_t)r->nweapon_families, sizeof *to);
    if (!from || !to) goto done;
    for (s = 0; s < n; ++s) {
        int m = 0;
        for (i = 0; i < r->nweapon_families; ++i) {
            if (r->weapon_families[i].source != s) continue;
            from[m] = r->weapon_families[i].authored;
            to[m++] = r->weapon_families[i].bit;
        }
        if (!m) continue;
        if (!mr_family_edits(&src[s], NULL, from, to, m, &rewritten[s])) goto done;
        for (d = 0; d < src[s].ndecls; ++d) {
            int kind = src[s].decls[d].score;
            size_t len = 0;
            char *tx;
            if (kind != SH_MR_DECL_WEAPON && kind != SH_MR_DECL_WEAPON_INSP) continue;
            tx = sh_modregistry_rewrite_weapon_families(src[s].decls[d].text, src[s].decls[d].len, from, to, m, &len);
            if (kind == SH_MR_DECL_WEAPON_INSP && !mr_picker_filter(r, tx ? tx : src[s].decls[d].text,
                    tx ? len : src[s].decls[d].len, &tx, &len)) { free(tx); goto done; }
            if (!tx) continue;
            if (!mr_grow((void **)&r->rewrites, r->nrewrites, sizeof *r->rewrites)) { free(tx); goto done; }
            r->rewrites[r->nrewrites].id = src[s].decls[d].id;
            r->rewrites[r->nrewrites].text = tx;
            r->rewrites[r->nrewrites++].len = len;
            mr_line(r, "weapon family: %s's %s %s served with assigned snapWeaponFamily ID",
                    src[s].who ? src[s].who : "mod",
                    kind == SH_MR_DECL_WEAPON_INSP ? "weapon inspector" : "weapon",
                    src[s].decls[d].name ? src[s].decls[d].name : "");
        }
    }
    ok = 1;
done:
    free((void *)from);
    free(to);
    return ok;
}

typedef struct mr_ammo_rec {
    char *name;
    int   pool;
    int   capacity;
} mr_ammo_rec;

static int mr_decl_int_range(const char *text, size_t from, size_t to, const char *key, int *out)
{
    size_t pos = from;
    mr_tok prev = { MT_END, 0, 0 }, prev2 = { MT_END, 0, 0 };
    if (!text || !key || !out || from >= to) return 0;
    for (;;) {
        mr_tok k = mr_next(text, to, &pos);
        if (k.kind == MT_END) return 0;
        if (k.kind == MT_WORD && prev.kind == MT_EQ && mr_word_is(text, &prev2, key)) {
            char nb[32];
            size_t n = k.n < sizeof nb - 1 ? k.n : sizeof nb - 1;
            memcpy(nb, text + k.at, n);
            nb[n] = 0;
            if ((nb[0] >= '0' && nb[0] <= '9') || (nb[0] == '-' && nb[1] >= '0' && nb[1] <= '9')) {
                *out = atoi(nb);
                return 1;
            }
        }
        prev2 = prev;
        prev = k;
    }
}

static int mr_decl_str_range(const char *text, size_t from, size_t to, const char *key, char *buf, size_t cap)
{
    size_t pos = from;
    mr_tok prev = { MT_END, 0, 0 }, prev2 = { MT_END, 0, 0 };
    if (buf && cap) buf[0] = 0;
    if (!text || !key || !buf || !cap || from >= to) return 0;
    for (;;) {
        mr_tok k = mr_next(text, to, &pos);
        if (k.kind == MT_END) return 0;
        if (k.kind == MT_STR && prev.kind == MT_EQ && mr_word_is(text, &prev2, key)) {
            size_t n = k.n >= 2 ? k.n - 2 : 0;
            if (n >= cap) n = cap - 1;
            memcpy(buf, text + k.at + 1, n);
            buf[n] = 0;
            return 1;
        }
        prev2 = prev;
        prev = k;
    }
}

static const sh_mr_decl *mr_find_ammo_decl(const sh_mr_source *s, const char *ammo_name)
{
    int d;
    if (!s || !ammo_name || !ammo_name[0]) return NULL;
    for (d = 0; d < s->ndecls; ++d) {
        if (s->decls[d].score == SH_MR_DECL_AMMO && s->decls[d].name &&
            !_stricmp(s->decls[d].name, ammo_name))
            return &s->decls[d];
    }
    return NULL;
}

static int mr_ammo_rec_add(mr_ammo_rec **recs, int *nrecs, const sh_mr_source *s,
                           const char *ammo_name, int pool, int cap_hint)
{
    const sh_mr_decl *ad;
    int i, cap = cap_hint > 0 ? cap_hint : 0;
    if (!ammo_name || !ammo_name[0]) return 1;
    ad = mr_find_ammo_decl(s, ammo_name);
    if (ad && ad->text) {
        int val = 0;
        char hint[256] = "";
        if (mr_decl_int_range(ad->text, 0, ad->len, "maxCount", &val) && val > 0) cap = val;
        else if (!cap && mr_decl_int_range(ad->text, 0, ad->len, "count", &val) && val > 0) cap = val;
        if (pool == SH_MR_AMMO_POOL_OTHER &&
            sh_modregistry_decl_string(ad->text, ad->len, "ammoType", hint, sizeof hint))
            pool = sh_modregistry_ammo_pool_from_hint(hint);
        if (pool == SH_MR_AMMO_POOL_OTHER &&
            sh_modregistry_decl_string(ad->text, ad->len, "sharedAmmoPoolDecl", hint, sizeof hint))
            pool = sh_modregistry_ammo_pool_from_hint(hint);
        if (pool == SH_MR_AMMO_POOL_OTHER &&
            sh_modregistry_decl_string(ad->text, ad->len, "inherit", hint, sizeof hint))
            pool = sh_modregistry_ammo_pool_from_hint(hint);
    }
    if (pool == SH_MR_AMMO_POOL_OTHER) pool = sh_modregistry_ammo_pool_from_hint(ammo_name);
    for (i = 0; i < *nrecs; ++i) {
        if (!_stricmp((*recs)[i].name, ammo_name)) {
            if ((*recs)[i].pool == SH_MR_AMMO_POOL_OTHER && pool != SH_MR_AMMO_POOL_OTHER)
                (*recs)[i].pool = pool;
            if ((*recs)[i].capacity <= 0 && cap > 0)
                (*recs)[i].capacity = cap;
            return 1;
        }
    }
    if (!mr_grow((void **)recs, *nrecs, sizeof **recs)) return 0;
    (*recs)[*nrecs].name = mr_strdup(ammo_name);
    if (!(*recs)[*nrecs].name) return 0;
    (*recs)[*nrecs].pool = pool;
    (*recs)[*nrecs].capacity = cap;
    (*nrecs)++;
    return 1;
}

static int mr_collect_weapon_ammo(const sh_mr_source *src, int n, mr_ammo_rec **out_recs, int *out_n)
{
    mr_ammo_rec *recs = NULL;
    int nrecs = 0, s, d;
    *out_recs = NULL;
    *out_n = 0;
    for (s = 0; s < n; ++s) {
        if (src[s].editor_only) continue;
        for (d = 0; d < src[s].ndecls; ++d) {
            const sh_mr_decl *wd = &src[s].decls[d];
            char init_ammo[512] = "", hint[256] = "";
            char first_clip_ammo[512] = "", first_clip_type[128] = "";
            int first_clip_size = 0, init_clip_size = 0;
            int wpool = SH_MR_AMMO_POOL_OTHER, init_pool = SH_MR_AMMO_POOL_OTHER;
            size_t vopen = 0, vclose = 0;
            if (wd->score != SH_MR_DECL_WEAPON || !wd->text) continue;
            /* Demon weapons have clips too. Only a player weapon should
             * change universal pickups. Honor explicit player conversions
             * that kept the original AI path. */
            const char *path = wd->name;
            if (path && !_strnicmp(path, "mods/", 5)) {
                path = strchr(path + 5, '/');
                if (path) ++path;
            }
            if (sh_modregistry_decl_string(wd->text, wd->len, "snapWeaponFamily", hint, sizeof hint))
                wpool = sh_modregistry_ammo_pool_from_hint(hint);
            else if (path && !_strnicmp(path, "weapon/ai/", 10) &&
                     !sh_modregistry_decl_string(wd->text, wd->len, "handsModelMD6", hint, sizeof hint))
                continue;
            if (wpool == SH_MR_AMMO_POOL_OTHER &&
                sh_modregistry_decl_string(wd->text, wd->len, "weaponAnimSet", hint, sizeof hint))
                wpool = sh_modregistry_ammo_pool_from_hint(hint);
            if (wpool == SH_MR_AMMO_POOL_OTHER &&
                sh_modregistry_decl_string(wd->text, wd->len, "killStat", hint, sizeof hint))
                wpool = sh_modregistry_ammo_pool_from_hint(hint);
            if (wpool == SH_MR_AMMO_POOL_OTHER &&
                sh_modregistry_decl_string(wd->text, wd->len, "inherit", hint, sizeof hint))
                wpool = sh_modregistry_ammo_pool_from_hint(hint);
            (void)sh_modregistry_decl_string(wd->text, wd->len, "initialAmmoDecl", init_ammo, sizeof init_ammo);

            if (mr_find_block(wd->text, wd->len, 0, wd->len, "validAmmoClips", 2, &vopen, &vclose)) {
                size_t pos = vopen + 1;
                int depth = 0, item_idx = 0;
                size_t item_open = 0;
                for (;;) {
                    mr_tok tk = mr_next(wd->text, vclose, &pos);
                    if (tk.kind == MT_END) break;
                    if (tk.kind == MT_LB) {
                        if (++depth == 1) item_open = tk.at + 1;
                    } else if (tk.kind == MT_RB && depth > 0) {
                        if (--depth == 0) {
                            char adecl[512] = "", ctype[128] = "";
                            int csize = 0, cpool;
                            (void)mr_decl_str_range(wd->text, item_open, tk.at, "validAmmoDecl", adecl, sizeof adecl);
                            (void)mr_decl_str_range(wd->text, item_open, tk.at, "clipType", ctype, sizeof ctype);
                            (void)mr_decl_int_range(wd->text, item_open, tk.at, "clipSize", &csize);
                            cpool = sh_modregistry_ammo_pool_from_hint(ctype);
                            if (item_idx == 0 && adecl[0]) {
                                strncpy_s(first_clip_ammo, sizeof first_clip_ammo, adecl, _TRUNCATE);
                                strncpy_s(first_clip_type, sizeof first_clip_type, ctype, _TRUNCATE);
                                first_clip_size = csize;
                            }
                            if (init_ammo[0] && adecl[0] && !_stricmp(init_ammo, adecl)) {
                                if (cpool != SH_MR_AMMO_POOL_OTHER) init_pool = cpool;
                                if (csize > 0) init_clip_size = csize;
                            }
                            item_idx++;
                        }
                    }
                }
            }

            /* Register fireMode 0's primary ammo decl (initialAmmoDecl, else validAmmoClips[0]).
             * Per idWeapon::AddAmmoToClip, matching fireMode 0 mirrors refills to fireMode 1. */
            if (init_ammo[0]) {
                int pool = (init_pool != SH_MR_AMMO_POOL_OTHER) ? init_pool :
                           (first_clip_type[0] ? sh_modregistry_ammo_pool_from_hint(first_clip_type) : wpool);
                if (pool == SH_MR_AMMO_POOL_OTHER) pool = wpool;
                if (!mr_ammo_rec_add(&recs, &nrecs, &src[s], init_ammo, pool,
                                     init_clip_size > 0 ? init_clip_size : first_clip_size))
                    goto oom;
            } else if (first_clip_ammo[0]) {
                int pool = sh_modregistry_ammo_pool_from_hint(first_clip_type);
                if (pool == SH_MR_AMMO_POOL_OTHER) pool = wpool;
                if (!mr_ammo_rec_add(&recs, &nrecs, &src[s], first_clip_ammo, pool, first_clip_size))
                    goto oom;
            }
        }
    }
    *out_recs = recs;
    *out_n = nrecs;
    return 1;
oom:
    for (s = 0; s < nrecs; ++s) free(recs[s].name);
    free(recs);
    return 0;
}

static int mr_ammo_default_cap(int pool)
{
    switch (pool) {
        case SH_MR_AMMO_POOL_SHELL:  return 20;
        case SH_MR_AMMO_POOL_BULLET: return 100;
        case SH_MR_AMMO_POOL_CELL:   return 100;
        case SH_MR_AMMO_POOL_ROCKET: return 15;
        case SH_MR_AMMO_POOL_FUEL:   return 7;
        case SH_MR_AMMO_POOL_BFG:    return 3;
        default:                     return 20;
    }
}

static int mr_compose_universal_ammo_target(const char *request, const char *base, size_t blen,
                                            const mr_ammo_rec *recs, int nrecs,
                                            char **out_text, size_t *out_len)
{
    sh_mr_ammo_item *items;
    int i, m = 0, table_idx = -1;
    *out_text = NULL;
    *out_len = 0;
    if (!request || !base || !recs || nrecs <= 0) return 1;
    for (i = 0; i < SH_MR_UNIVERSAL_AMMO_COUNT; ++i) {
        if (!_stricmp(request, SH_MR_UNIVERSAL_AMMO_TABLES[i])) { table_idx = i; break; }
    }
    if (table_idx < 0) return 1;
    items = (sh_mr_ammo_item *)calloc((size_t)nrecs, sizeof *items);
    if (!items) return 0;
    for (i = 0; i < nrecs; ++i) {
        int cap = recs[i].capacity > 0 ? recs[i].capacity : mr_ammo_default_cap(recs[i].pool);
        int want = 0, cnt = 1, bonus = 0;
        switch (table_idx) {
            case 0: /* small */
                want = 1;
                cnt = cap / 4;
                if (cnt < 1) cnt = 1;
                break;
            case 1: /* med */
                want = 1;
                cnt = (cap + 1) / 2;
                if (cnt < 1) cnt = 1;
                if (recs[i].pool == SH_MR_AMMO_POOL_BFG) bonus = 1;
                break;
            case 2: /* single */
                want = 1;
                cnt = 1;
                break;
            case 3: /* shell */
                want = (recs[i].pool == SH_MR_AMMO_POOL_SHELL);
                cnt = 1;
                break;
            case 4: /* shell_10 */
                want = (recs[i].pool == SH_MR_AMMO_POOL_SHELL);
                cnt = 10;
                break;
            case 5: /* bullet */
                want = (recs[i].pool == SH_MR_AMMO_POOL_BULLET);
                cnt = 1;
                break;
            case 6: /* bullet_20 */
                want = (recs[i].pool == SH_MR_AMMO_POOL_BULLET);
                cnt = 20;
                break;
            case 7: /* cell */
                want = (recs[i].pool == SH_MR_AMMO_POOL_CELL);
                cnt = 1;
                break;
            case 8: /* cell_30 */
                want = (recs[i].pool == SH_MR_AMMO_POOL_CELL);
                cnt = 30;
                break;
            case 9: /* rocket */
                want = (recs[i].pool == SH_MR_AMMO_POOL_ROCKET);
                cnt = 1;
                break;
            case 10: /* fuel */
                want = (recs[i].pool == SH_MR_AMMO_POOL_FUEL);
                cnt = 1;
                break;
            case 11: /* bfg */
                want = (recs[i].pool == SH_MR_AMMO_POOL_BFG);
                cnt = 1;
                break;
            default:
                break;
        }
        if (!want) continue;
        items[m].ammo_type = recs[i].name;
        items[m].count = cnt;
        items[m].bonus_count = bonus;
        m++;
    }
    if (m > 0) {
        *out_text = sh_modregistry_append_universal_ammo(base, blen, items, m, out_len);
    }
    free(items);
    return 1;
}

int sh_modregistry_generate_ex(const sh_mr_source *src, int n, const sh_mr_target *targets, int ntargets,
                               const sh_mr_choice *choices, int nchoices, const char *const *grown, int ngrown,
                               const sh_mr_weapon *grown_weapons, int ngrown_weapons, sh_mr_result *out)
{
    sh_dt_source *ds = NULL;
    sh_dt_choice *dc = NULL;
    char **rewritten = NULL;   /* per source: its edits with the assigned types (malloc'd), or NULL */
    mr_ammo_rec *ammo_recs = NULL;
    int nammo_recs = 0;
    int i, k;
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    out->ntargets = ntargets > 0 ? ntargets : 0;
    out->nsources = n > 0 ? n : 0;
    rewritten = (char **)calloc((size_t)(n > 0 ? n : 1), sizeof(char *));
    if (!rewritten || (n > 0 && src && !mr_weapon_families(src, n, out, rewritten))) goto oom;
    if (ntargets <= 0) goto done;
    if (n > 0 && src && !mr_collect_weapon_ammo(src, n, &ammo_recs, &nammo_recs)) goto oom;
    out->text = (char **)calloc((size_t)ntargets, sizeof(char *));
    out->len = (size_t *)calloc((size_t)ntargets, sizeof(size_t));
    out->used = (unsigned char **)calloc((size_t)ntargets, sizeof(unsigned char *));
    ds = (sh_dt_source *)calloc((size_t)(n > 0 ? n : 1), sizeof *ds);
    dc = (sh_dt_choice *)calloc((size_t)(nchoices > 0 ? nchoices : 1), sizeof *dc);
    if (!out->text || !out->len || !out->used || !ds || !dc || !rewritten) goto oom;
    for (i = 0; i < n; ++i) {
        ds[i].key = src[i].key;
        ds[i].who = src[i].who;
        ds[i].edits = rewritten[i] ? rewritten[i] : src[i].edits;
        ds[i].edits_len = rewritten[i] ? strlen(rewritten[i]) : src[i].edits_len;
        ds[i].rule_filter = src[i].rule_filter;
        ds[i].rules = src[i].rules;
        ds[i].absent = src[i].absent;
        ds[i].absent_count = src[i].absent_count;
    }
    for (i = 0; i < nchoices; ++i) { dc[i].slot = choices[i].slot; dc[i].key = choices[i].key; }
    /* The types first: the conductor with the sources' own edits assigns them (its lines are said once, below). */
    for (k = 0; k < ntargets; ++k) {
        sh_dt *t;
        if (!targets[k].text || _stricmp(targets[k].request, SH_MB_REGISTRY_CONDUCTOR)) continue;
        t = sh_dt_apply(targets[k].request, targets[k].text, targets[k].len, ds, n, dc, nchoices, NULL);
        if (t) mr_drop_unavailable(t, src, n, 1);
        if (t && !mr_conductor(t, src, n, choices, nchoices, out)) { sh_dt_free(t); goto oom; }
        sh_dt_free(t);
    }
    if (!mr_remap_sources(src, n, ds, rewritten, out)) goto oom;
    for (k = 0; k < ntargets; ++k) {
        mr_apply_ctx ctx;
        sh_dt_report rep;
        sh_dt *t;
        out->used[k] = (unsigned char *)calloc((size_t)(n > 0 ? n : 1), 1);
        if (!out->used[k]) goto oom;
        if (!targets[k].text) {
            char *game = sh_dt_game_name(targets[k].request);
            for (i = 0; i < n; ++i)
                if (src[i].edits && strstr(src[i].edits, targets[k].request)) {
                    mr_line(out, "%s: the game's text could not be read; the game's own file serves and no mod's edits "
                            "apply", game ? game : targets[k].request);
                    break;
                }
            free(game);
            continue;
        }
        ctx.r = out;
        ctx.target = k;
        memset(&rep, 0, sizeof rep);
        rep.line = mr_apply_line;
        rep.clash = mr_apply_clash;
        rep.context = &ctx;
        rep.used = out->used[k];
        t = sh_dt_apply(targets[k].request, targets[k].text, targets[k].len, ds, n, dc, nchoices, &rep);
        if (t && !_stricmp(targets[k].request, SH_MB_REGISTRY_CONDUCTOR)) {
            mr_drop_unavailable(t, src, n, 0);
            if (!mr_conductor_serve(t)) { sh_dt_free(t); goto oom; }
        }
        if (!mr_grow_spawn(src, n, &targets[k], &t)) { sh_dt_free(t); goto oom; }
        if (t) {
            out->text[k] = sh_dt_text(t, &out->len[k]);
            sh_dt_free(t);
            if (!out->text[k]) goto oom;
        }
        if (ngrown > 0 && mr_is_grown_list(targets[k].request)) {
            size_t glen = 0;
            const char *base = out->text[k] ? out->text[k] : targets[k].text;
            size_t blen = out->text[k] ? out->len[k] : targets[k].len;
            char *g = sh_modregistry_append_list(base, blen, "validEncounters", grown, ngrown, &glen), *game;
            if (g) {
                free(out->text[k]);
                out->text[k] = g;
                out->len[k] = glen;
                game = sh_dt_game_name(targets[k].request);
                mr_line(out, "%s: offers the installed mods' single-demon encounters too (%d listed)",
                        game ? game : targets[k].request, ngrown);
                free(game);
            }
        }
        if (ngrown_weapons > 0 && grown_weapons && !_stricmp(targets[k].request, SH_MR_WEAPON_INSPECTOR)) {
            size_t glen = 0;
            const char *base = out->text[k] ? out->text[k] : targets[k].text;
            size_t blen = out->text[k] ? out->len[k] : targets[k].len;
            char *g = sh_modregistry_append_weapons(base, blen, grown_weapons, ngrown_weapons, &glen), *game;
            if (g) {
                free(out->text[k]);
                out->text[k] = g;
                out->len[k] = glen;
                game = sh_dt_game_name(targets[k].request);
                mr_line(out, "%s: offers the installed mods' weapons too (%d listed)",
                        game ? game : targets[k].request, ngrown_weapons);
                free(game);
            }
        }
        if (ngrown_weapons > 0 && grown_weapons && !_stricmp(targets[k].request, SH_MR_WEAPON_SPAWNER_INSPECTOR)) {
            size_t glen = 0;
            const char *base = out->text[k] ? out->text[k] : targets[k].text;
            size_t blen = out->text[k] ? out->len[k] : targets[k].len;
            char *g = sh_modregistry_append_weapon_spawners(base, blen, grown_weapons, ngrown_weapons, &glen), *game;
            if (g) {
                free(out->text[k]);
                out->text[k] = g;
                out->len[k] = glen;
                game = sh_dt_game_name(targets[k].request);
                mr_line(out, "%s: offers the installed mods' weapon pickups too (%d listed)",
                        game ? game : targets[k].request, ngrown_weapons);
                free(game);
            }
        }
        if (nammo_recs > 0) {
            size_t glen = 0;
            const char *base = out->text[k] ? out->text[k] : targets[k].text;
            size_t blen = out->text[k] ? out->len[k] : targets[k].len;
            char *g = NULL;
            if (!mr_compose_universal_ammo_target(targets[k].request, base, blen, ammo_recs, nammo_recs, &g, &glen))
                goto oom;
            if (g) {
                char *game = sh_dt_game_name(targets[k].request);
                free(out->text[k]);
                out->text[k] = g;
                out->len[k] = glen;
                mr_line(out, "%s: composed custom weapon ammo (%d decl(s) scanned)",
                        game ? game : targets[k].request, nammo_recs);
                free(game);
            }
        }
        if (grown && out->nentries && !_stricmp(targets[k].request, SH_MR_FLAG_PICKER) &&
            !mr_grow_flags(out, src, k, targets)) goto oom;
        if (!out->text[k]) continue;
        static const char inspector[] = "generated/decls/snappropertyinspector_weaponcomponentfromentity/";
        if (!strncmp(targets[k].request, inspector, sizeof inspector - 1) &&
            !mr_picker_filter(out, out->text[k], out->len[k], &out->text[k], &out->len[k])) goto oom;
        if (!_stricmp(targets[k].request, SH_MB_REGISTRY_BODY)) {
            int srcs = 0;   /* sources whose edits name the body (identical ones merge) */
            for (i = 0; i < n; ++i) srcs += src[i].edits && strstr(src[i].edits, SH_MB_REGISTRY_BODY) != NULL;
            out->body_clips = sh_modregistry_body_clips(out->text[k], out->len[k]);
            out->body_aliases = mr_count(out->text[k], out->len[k], "alias {");
            mr_line(out, "player body: the merged body holds %d clip%s and %d alias%s, %zu bytes, from %d source%s",
                    out->body_clips, out->body_clips == 1 ? "" : "s", out->body_aliases, out->body_aliases == 1 ? "" : "es",
                    out->len[k], srcs, srcs == 1 ? "" : "s");
        }
    }
done:
    for (i = 0; i < nammo_recs; ++i) free(ammo_recs[i].name);
    free(ammo_recs);
    for (i = 0; rewritten && i < n; ++i) free(rewritten[i]);
    free(rewritten);
    free(ds);
    free(dc);
    return 1;
oom:
    for (i = 0; i < nammo_recs; ++i) free(ammo_recs[i].name);
    free(ammo_recs);
    for (i = 0; rewritten && i < n; ++i) free(rewritten[i]);
    free(rewritten);
    free(ds);
    free(dc);
    sh_modregistry_result_free(out);
    return 0;
}

int sh_modregistry_generate(const sh_mr_source *src, int n, const sh_mr_target *targets, int ntargets,
                            const sh_mr_choice *choices, int nchoices, const char *const *grown, int ngrown,
                            sh_mr_result *out)
{
    return sh_modregistry_generate_ex(src, n, targets, ntargets, choices, nchoices, grown, ngrown, NULL, 0, out);
}

void sh_modregistry_result_free(sh_mr_result *r)
{
    int i;
    if (!r) return;
    for (i = 0; i < r->ntargets; ++i) {
        if (r->text) free(r->text[i]);
        if (r->used) free(r->used[i]);
    }
    for (i = 0; i < r->nrewrites; ++i) free(r->rewrites[i].text);
    for (i = 0; i < r->nlines; ++i) free(r->lines[i]);
    for (i = 0; i < r->nentries; ++i) { free(r->entries[i].def); free(r->entries[i].encounter); }
    for (i = 0; i < r->nweapon_families; ++i) free(r->weapon_families[i].authored);
    for (i = 0; i < r->nweapon_filters; ++i) free(r->weapon_filters[i].families);
    free(r->weapon_filters);
    for (i = 0; i < r->nclashes; ++i) free(r->clashes[i].slot);
    free(r->text); free(r->len); free(r->used);
    free(r->entries); free(r->weapon_families); free(r->singles); free(r->rewrites); free(r->clashes); free(r->lines);
    memset(r, 0, sizeof *r);
}

/* ------------------------------------------------------------------ choices */

int sh_modregistry_slot_valid(const char *slot)
{
    size_t i, n = slot ? strlen(slot) : 0;
    int parts = 1;
    if (!n || slot[0] == '/' || slot[n - 1] == '/') return 0;
    for (i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)slot[i];
        if (c <= 0x20 || c >= 0x7f || c == '"' || c == '\\') return 0;
        if (c == '/') { if (slot[i + 1] == '/') return 0; parts++; }
    }
    if (parts >= 3) return 1;
    return parts == 2 && (!strncmp(slot, SH_MR_SLOT_BINARY, sizeof SH_MR_SLOT_BINARY - 1) ||
                          !strncmp(slot, SH_MR_SLOT_CVAR, sizeof SH_MR_SLOT_CVAR - 1) ||
                          !strncmp(slot, SH_MR_SLOT_HOOK, sizeof SH_MR_SLOT_HOOK - 1));
}
