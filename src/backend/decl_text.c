/* decl_text.c -- see decl_text.h. Pure C; no engine or filesystem dependency. */
#include "decl_text.h"

#include <stdlib.h>
#include <string.h>
#include <limits.h>

static int is_decl_space(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

int sh_decl_text_well_formed(const unsigned char *text, size_t length)
{
    size_t i;
    long depth = 0;
    int seen_brace = 0;
    int in_quote = 0;
    int escaped = 0;
    int line_comment = 0;
    int block_comment = 0;

    if (!text || length == 0) return 0;
    for (i = 0; i < length; i++) {
        unsigned char c = text[i];
        unsigned char next = i + 1 < length ? text[i + 1] : 0;

        if (c == 0) return 0;
        if (line_comment) {
            if (c == '\n') line_comment = 0;
            continue;
        }
        if (block_comment) {
            if (c == '*' && next == '/') {
                block_comment = 0;
                i++;
            }
            continue;
        }
        if (in_quote) {
            if (c == '\n' || c == '\r') return 0;
            if (escaped) {
                escaped = 0;
            } else if (c == '\\') {
                escaped = 1;
            } else if (c == '"') {
                in_quote = 0;
            }
            continue;
        }
        if (c == '/' && next == '/') {
            line_comment = 1;
            i++;
        } else if (c == '/' && next == '*') {
            block_comment = 1;
            i++;
        } else if (c == '"') {
            in_quote = 1;
        } else if (c == '{') {
            depth++;
            seen_brace = 1;
        } else if (c == '}') {
            if (depth == 0) return 0;
            depth--;
        }
    }
    return seen_brace && depth == 0 && !in_quote && !escaped && !block_comment;
}

/* Own state of a placed entity: its prepared text (inherit chain merged root first, then its own
 * members) less every leaf whose key and value equal its inherit's, and the blocks that leaves empty. */

typedef struct strip_node {
    const unsigned char *key;
    size_t key_length;
    const unsigned char *value;   /* trimmed leaf value; NULL for a block */
    size_t value_length;
    int first_child;              /* -1 when none */
    int next;                     /* next sibling, -1 when last */
    int keep;
} strip_node;

typedef struct strip_tree {
    strip_node *nodes;
    int count;
    int capacity;
} strip_tree;

static size_t strip_skip_space(const unsigned char *t, size_t n, size_t i)
{
    for (;;) {
        while (i < n && is_decl_space(t[i])) i++;
        if (i + 1 < n && t[i] == '/' && t[i + 1] == '/') {
            while (i < n && t[i] != '\n') i++;
            continue;
        }
        if (i + 1 < n && t[i] == '/' && t[i + 1] == '*') {
            size_t j = i + 2;
            while (j + 1 < n && !(t[j] == '*' && t[j + 1] == '/')) j++;
            if (j + 1 >= n) return i;
            i = j + 2;
            continue;
        }
        return i;
    }
}

/* Parse statements until the closing brace (depth > 0) or the end (depth 0).
 * The list's first node index (-1 when empty) goes to *first. Returns 0 on a
 * malformed or truncated text.
 *
 * Accepts all DOOM 2016 entityDef dialects:
 *   - Type-annotated and quoted keys ("idEntity" "" edit = { "bool" "" "noFlood" = true; },
 *     "item[0]" = { ... }): one or more word or "quoted" tokens before '=' or '{', using
 *     the last token (unquoted) as node->key.
 *   - Reset-marked blocks (key = ! { ... }): skips optional '!' before '{'.
 *   - Inline // and block comments inside scalar values outside quotes, trimmed from value_end.
 *   - Optional outer { edit = { ... } } anonymous wrapper block at depth 0 (in strip_parse). */
static int strip_parse_list(strip_tree *tree, const unsigned char *t, size_t n,
                            size_t *pos, int depth, int *first)
{
    int prev = -1;
    size_t i = *pos;
    *first = -1;
    if (depth > 64) return 0;
    for (;;) {
        const unsigned char *last_key = NULL;
        size_t last_key_len = 0;
        int tok_count = 0;
        int had_eq = 0;

        i = strip_skip_space(t, n, i);
        if (i >= n) {
            if (depth > 0) return 0;              /* an unclosed block: truncated text */
            break;
        }
        if (t[i] == '}') {
            if (depth == 0) return 0;
            i++;
            break;
        }
        if (t[i] == ';') { i++; continue; }

        while (i < n && t[i] != '=' && t[i] != '{' && t[i] != '!') {
            if (t[i] == '"') {
                size_t q_start = ++i;
                int closed = 0;
                while (i < n) {
                    if (t[i] == '\n' || t[i] == '\r') return 0;
                    if (t[i] == '\\') {
                        if (i + 1 >= n) return 0;
                        i += 2;
                        continue;
                    }
                    if (t[i] == '"') {
                        last_key = t + q_start;
                        last_key_len = i - q_start;
                        i++;
                        closed = 1;
                        break;
                    }
                    i++;
                }
                if (!closed) return 0;
                tok_count++;
            } else {
                size_t w_start = i;
                while (i < n && !is_decl_space(t[i]) && t[i] != '=' && t[i] != '{' &&
                       t[i] != '}' && t[i] != ';' && t[i] != '"' && t[i] != '!' &&
                       !(i + 1 < n && t[i] == '/' && (t[i + 1] == '/' || t[i + 1] == '*'))) {
                    i++;
                }
                if (i == w_start) return 0;
                last_key = t + w_start;
                last_key_len = i - w_start;
                tok_count++;
            }
            i = strip_skip_space(t, n, i);
        }
        if (tok_count == 0 || last_key_len == 0 || i >= n) return 0;
        if (tree->count == tree->capacity) {
            if (tree->capacity > INT_MAX / (2 * (int)sizeof(strip_node))) return 0;
            int capacity = tree->capacity ? 2 * tree->capacity : 64;
            strip_node *nodes = realloc(tree->nodes, (size_t)capacity * sizeof *nodes);
            if (!nodes) return 0;
            tree->nodes = nodes;
            tree->capacity = capacity;
        }
        int index = tree->count++;
        strip_node *node = &tree->nodes[index];
        node->key = last_key;
        node->key_length = last_key_len;
        node->value = NULL;
        node->value_length = 0;
        node->first_child = -1;
        node->next = -1;
        node->keep = 1;

        if (i < n && t[i] == '=') {
            had_eq = 1;
            i = strip_skip_space(t, n, i + 1);
        }
        if (i < n && t[i] == '!') {
            size_t after_bang = strip_skip_space(t, n, i + 1);
            if (after_bang < n && t[after_bang] == '{') i = after_bang;
            else if (!had_eq) return 0;
        }
        if (i < n && t[i] == '{') {
            int child;
            i++;
            if (!strip_parse_list(tree, t, n, &i, depth + 1, &child)) return 0;
            tree->nodes[index].first_child = child;
        } else {
            if (!had_eq) return 0;
            size_t value_start = i;
            size_t value_end = i;
            int quote = 0, paren = 0;
            while (i < n) {
                unsigned char c = t[i];
                if (quote) {
                    if (c == '\n' || c == '\r') return 0;
                    if (c == '\\') {
                        if (i + 1 >= n) return 0;
                        i += 2;
                        value_end = i;
                        continue;
                    }
                    if (c == '"') quote = 0;
                    i++;
                    value_end = i;
                    continue;
                }
                if (c == '/' && i + 1 < n && t[i + 1] == '/') {
                    i += 2;
                    while (i < n && t[i] != '\n') i++;
                    continue;
                }
                if (c == '/' && i + 1 < n && t[i + 1] == '*') {
                    i += 2;
                    while (i + 1 < n && !(t[i] == '*' && t[i + 1] == '/')) i++;
                    if (i + 1 >= n) return 0;
                    i += 2;
                    continue;
                }
                if (c == '"') { quote = 1; i++; value_end = i; continue; }
                if (c == '(') { paren++; i++; value_end = i; continue; }
                if (c == ')') { if (paren > 0) paren--; i++; value_end = i; continue; }
                if (paren == 0 && (c == ';' || c == '}' || c == '{')) break;
                i++;
                if (!is_decl_space(c)) value_end = i;
            }
            if (quote || paren) return 0;
            if (i < n && t[i] == '{') return 0;
            if (value_end == value_start) return 0;
            tree->nodes[index].value = t + value_start;
            tree->nodes[index].value_length = value_end - value_start;
            if (i < n && t[i] == ';') i++;
        }
        if (prev < 0) *first = index; else tree->nodes[prev].next = index;
        prev = index;
    }
    *pos = i;
    return 1;
}

static int strip_parse(strip_tree *tree, const unsigned char *t, size_t n, int *first)
{
    size_t pos = strip_skip_space(t, n, 0);
    if (pos < n && t[pos] == '{') {
        pos++;
        if (!strip_parse_list(tree, t, n, &pos, 1, first)) return 0;
        pos = strip_skip_space(t, n, pos);
        while (pos < n && t[pos] == ';') pos = strip_skip_space(t, n, pos + 1);
        return pos == n;
    }
    return strip_parse_list(tree, t, n, &pos, 0, first);
}

static int strip_same(const unsigned char *a, size_t al, const unsigned char *b, size_t bl)
{
    return al == bl && (al == 0 || memcmp(a, b, al) == 0);
}

/* Mark the own nodes that differ from the parent list, comparing each with the
 * first parent member of the same key. Returns 1 when any node of this list is
 * kept; a block is kept only through a kept member. */
static int strip_mark(strip_tree *own, int list, const strip_tree *parent, int parent_list)
{
    int any = 0;
    for (int i = list; i >= 0; i = own->nodes[i].next) {
        strip_node *node = &own->nodes[i];
        int match = -1;
        for (int p = parent_list; p >= 0; p = parent->nodes[p].next)
            if (strip_same(parent->nodes[p].key, parent->nodes[p].key_length,
                           node->key, node->key_length)) { match = p; break; }
        if (node->value) {
            node->keep = !(match >= 0 && parent->nodes[match].value &&
                           strip_same(parent->nodes[match].value, parent->nodes[match].value_length,
                                      node->value, node->value_length));
        } else {
            int sub = (match >= 0 && !parent->nodes[match].value) ? parent->nodes[match].first_child : -1;
            node->keep = strip_mark(own, node->first_child, parent, sub);
        }
        any |= node->keep;
    }
    return any;
}

typedef struct strip_out { char *buf; size_t cap, len; int overflow; } strip_out;

static void strip_put(strip_out *o, const void *s, size_t n)
{
    if (o->overflow) return;
    if (o->len + n + 1 > o->cap) { o->overflow = 1; return; }
    if (o->buf) memcpy(o->buf + o->len, s, n);
    o->len += n;
    if (o->buf) o->buf[o->len] = '\0';
}

static void strip_emit(strip_out *o, const strip_tree *tree, int list, int depth)
{
    for (int i = list; i >= 0; i = tree->nodes[i].next) {
        const strip_node *node = &tree->nodes[i];
        if (!node->keep) continue;
        if (o->len) strip_put(o, "\n", 1);
        for (int d = 0; d < depth; d++) strip_put(o, "\t", 1);
        strip_put(o, node->key, node->key_length);
        if (node->value) {
            strip_put(o, " = ", 3);
            strip_put(o, node->value, node->value_length);
            strip_put(o, ";", 1);
        } else {
            strip_put(o, " = {", 4);
            strip_emit(o, tree, node->first_child, depth + 1);
            strip_put(o, "\n", 1);
            for (int d = 0; d < depth; d++) strip_put(o, "\t", 1);
            strip_put(o, "}", 1);
        }
    }
}

/* Overlay a derived block one member at a time. All indices belong to one arena.
 * The next sibling is saved before relinking a node from the derived list. */
static void strip_overlay(strip_node *nodes, int *base, int derived)
{
    while (derived >= 0) {
        strip_node *field = &nodes[derived];
        int next = field->next;
        int *slot = base;
        while (*slot >= 0 && !(nodes[*slot].key_length == field->key_length &&
               !_strnicmp((const char *)nodes[*slot].key, (const char *)field->key, field->key_length)))
            slot = &nodes[*slot].next;
        if (*slot >= 0 && !nodes[*slot].value && !field->value) {
            strip_overlay(nodes, &nodes[*slot].first_child, field->first_child);
        } else {
            field->next = *slot >= 0 ? nodes[*slot].next : -1;
            *slot = derived;
        }
        derived = next;
    }
}

char *sh_decl_text_effective_edit(const char *const *layers, const size_t *lengths, size_t count, size_t *length)
{
    strip_tree tree = {0};
    int edit, first;
    char *text = NULL;
    strip_out out = {NULL, (size_t)-1, 0, 0};
    *length = 0;
    if (!strip_parse(&tree, (const unsigned char *)"edit = {}", 9, &edit)) goto done;
    /* The resolver encounters the child first. Apply the oldest ancestor first. */
    while (count) {
        --count;
        if (!strip_parse(&tree, (const unsigned char *)layers[count], lengths[count], &first)) goto done;
        for (int i = first; i >= 0; i = tree.nodes[i].next) {
            strip_node *n = &tree.nodes[i];
            if (n->key_length != 4 || _strnicmp((const char *)n->key, "edit", 4)) continue;
            if (n->value) goto done;
            strip_overlay(tree.nodes, &tree.nodes[edit].first_child, n->first_child);
        }
    }
    strip_emit(&out, &tree, edit, 0);
    out.cap = out.len + 1;
    out.buf = text = malloc(out.cap);
    if (text) {
        out.len = 0;
        strip_emit(&out, &tree, edit, 0);
        *length = out.len;
    }
done:
    free(tree.nodes);
    return text;
}

int sh_decl_text_own_state(const unsigned char *prepared, size_t prepared_length,
                           const unsigned char *inherited, size_t inherited_length,
                           char *out, size_t capacity, size_t *out_length)
{
    strip_tree own = {0}, parent = {0};
    int own_first = -1, parent_first = -1, ok = 0;
    if (out_length) *out_length = 0;
    if (out && capacity) out[0] = '\0';
    if (!prepared || !prepared_length || !out || capacity < 2) return 0;
    if (!strip_parse(&own, prepared, prepared_length, &own_first) || own_first < 0) goto done;
    if (inherited && inherited_length &&
        !strip_parse(&parent, inherited, inherited_length, &parent_first)) goto done;
    strip_mark(&own, own_first, &parent, parent_first);
    {
        int keep_idx = own_first;
        for (int k = own_first; k >= 0; k = own.nodes[k].next) {
            if (!own.nodes[k].value &&
                strip_same(own.nodes[k].key, own.nodes[k].key_length, (const unsigned char *)"edit", 4)) {
                keep_idx = k;
                break;
            }
        }
        own.nodes[keep_idx].keep = 1;               /* top-level edit (or first statement) is always written */
    }
    {
        strip_out o = { out, capacity, 0, 0 };
        out[0] = '\0';
        strip_emit(&o, &own, own_first, 0);
        if (o.overflow) { out[0] = '\0'; goto done; }
        if (out_length) *out_length = o.len;
        ok = 1;
    }
done:
    free(own.nodes);
    free(parent.nodes);
    return ok;
}

static int strip_has_value(const strip_tree *tree, int list)
{
    for (int i = list; i >= 0; i = tree->nodes[i].next) {
        const strip_node *node = &tree->nodes[i];
        if (node->value || strip_has_value(tree, node->first_child)) return 1;
    }
    return 0;
}

int sh_decl_text_has_edit_state(const unsigned char *text, size_t length)
{
    strip_tree tree = {0};
    int first = -1, found = 0;
    if (!text || !length) return 0;
    if (strip_parse(&tree, text, length, &first)) {
        for (int k = first; k >= 0 && !found; k = tree.nodes[k].next) {
            const strip_node *node = &tree.nodes[k];
            if (!node->value && strip_same(node->key, node->key_length, (const unsigned char *)"edit", 4))
                found = strip_has_value(&tree, node->first_child);
        }
    }
    free(tree.nodes);
    return found;
}

int sh_decl_text_rebase(const unsigned char *prepared, size_t prepared_length,
                        const unsigned char *previous, size_t previous_length,
                        const unsigned char *next, size_t next_length,
                        char *out, size_t capacity, size_t *out_length)
{
    char *shed = NULL;
    size_t shed_length = 0;
    int ok;
    if (out_length) *out_length = 0;
    if (out && capacity) out[0] = '\0';
    if (!prepared || !prepared_length || !out || capacity < 2) return 0;
    if (previous && previous_length && sh_decl_text_has_edit_state(next, next_length)) {
        shed = (char *)malloc(capacity);
        if (shed && sh_decl_text_own_state(prepared, prepared_length, previous, previous_length,
                                           shed, capacity, &shed_length) && shed_length) {
            prepared = (const unsigned char *)shed;
            prepared_length = shed_length;
        }
    }
    ok = sh_decl_text_own_state(prepared, prepared_length, next, next_length, out, capacity, out_length);
    free(shed);
    return ok;
}
