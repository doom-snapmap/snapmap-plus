/* sdk_logic_node.c -- Snapmap+ `type logic_node` SDK compiler (sdk_logic_node.h). */
#include <windows.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdk_logic_node.h"
#include "sdk.h"
#include "sdkparse.h"
#include "modlook.h"
#include "modprog.h"
#include "sha256.h"

#define DEFAULT_LOGIC_ICON     "textures/guis/snapmaps/entity_icons/logic/relay"
#define DEFAULT_LOGIC_MODEL    "textures/guis/snapmaps/model_icons/logic/relay"
#define DEFAULT_INPUT_ICON     "textures/guis/snapmaps/entity_icons/action/logic/fire"
#define DEFAULT_INPUT_MODEL    "textures/guis/snapmaps/model_icons/action/logic/fire"
#define DEFAULT_OUTPUT_ICON    "textures/guis/snapmaps/entity_icons/listener/logic/logic_fired"
#define DEFAULT_OUTPUT_MODEL   "textures/guis/snapmaps/model_icons/listener/logic/logic_fired"

static void copyz(char *dst, size_t cap, const char *src)
{
    size_t n;
    if (!cap) return;
    n = src ? strlen(src) : 0;
    if (n >= cap) n = cap - 1;
    if (n) memcpy(dst, src, n);
    dst[n] = 0;
}

static int valid_ident(const char *s)
{
    size_t i;
    if (!s || !s[0]) return 0;
    if (!(isalpha((unsigned char)s[0]) || s[0] == '_')) return 0;
    for (i = 1; s[i]; i++)
        if (!(isalnum((unsigned char)s[i]) || s[i] == '_')) return 0;
    return 1;
}

static void append_escaped_decl(sdk_buf *b, const char *s)
{
    const char *p;
    sh_text_append(b, "\"", 1);
    for (p = s ? s : ""; *p; p++) {
        if (*p == '"' || *p == '\\') { sh_text_append(b, "\\", 1); sh_text_append(b, p, 1); }
        else if (*p == '\n') sh_text_append(b, "\\n", 2);
        else if (*p == '\r') sh_text_append(b, "\\r", 2);
        else if (*p == '\t') sh_text_append(b, "\\t", 2);
        else sh_text_append(b, p, 1);
    }
    sh_text_append(b, "\"", 1);
}

static void append_escaped_json(sdk_buf *b, const char *s)
{
    const char *p;
    sh_text_append(b, "\"", 1);
    for (p = s ? s : ""; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') { sh_text_append(b, "\\", 1); sh_text_append(b, p, 1); }
        else if (c == '\n') sh_text_append(b, "\\n", 2);
        else if (c == '\r') sh_text_append(b, "\\r", 2);
        else if (c == '\t') sh_text_append(b, "\\t", 2);
        else if (c < 0x20) sdk_printf(b, "\\u%04x", c);
        else sh_text_append(b, p, 1);
    }
    sh_text_append(b, "\"", 1);
}

static const char *prop_type_name(sh_ln_prop_type t)
{
    switch (t) {
    case SH_LN_PROP_FLOAT:  return "float";
    case SH_LN_PROP_INT:    return "int";
    case SH_LN_PROP_BOOL:   return "bool";
    case SH_LN_PROP_STRING: return "string";
    case SH_LN_PROP_ENUM:   return "enum";
    case SH_LN_PROP_VEC3:   return "vec3";
    case SH_LN_PROP_COLOR:  return "color";
    case SH_LN_PROP_DECL:   return "decl";
    default:                return "string";
    }
}

/* Preprocess unquoted `[` / `]` to `{` / `}` outside strings and comments so
 * `options [ "a", "b" ]` and `default [ 0, 0, 128 ]` parse cleanly through sdk_parse
 * without altering the core SDK grammar for other decl types. */
static char *normalize_brackets(const char *text, size_t len)
{
    char *buf = (char *)malloc(len + 1);
    size_t i = 0;
    if (!buf) return NULL;
    memcpy(buf, text, len);
    buf[len] = 0;
    while (i < len) {
        char c = buf[i];
        if (c == '/' && i + 1 < len && buf[i + 1] == '/') {
            i += 2;
            while (i < len && buf[i] != '\n') i++;
            continue;
        }
        if (c == '/' && i + 1 < len && buf[i + 1] == '*') {
            i += 2;
            while (i + 1 < len && !(buf[i] == '*' && buf[i + 1] == '/')) i++;
            i = (i + 2 <= len) ? i + 2 : len;
            continue;
        }
        if (c == '"') {
            i++;
            while (i < len && buf[i] != '"' && buf[i] != '\n') {
                if (buf[i] == '\\' && i + 1 < len) i++;
                i++;
            }
            if (i < len) i++;
            continue;
        }
        if (c == '[') buf[i] = '{';
        else if (c == ']') buf[i] = '}';
        i++;
    }
    return buf;
}

static int parse_text_atom(const sdk_atom *a, char *dst, size_t cap)
{
    if (!a || (a->kind != SDK_A_WORD && a->kind != SDK_A_STRING)) return 0;
    sdk_text(a, dst, cap);
    return 1;
}

static int parse_bool_atom(const sdk_atom *a, int *out)
{
    if (!a) return 0;
    if (a->kind == SDK_A_WORD) {
        if (sdk_is(a, "true") || sdk_is(a, "yes")) { *out = 1; return 1; }
        if (sdk_is(a, "false") || sdk_is(a, "no")) { *out = 0; return 1; }
        return 0;
    }
    if (a->kind == SDK_A_NUMBER) {
        if (a->num == 1.0) { *out = 1; return 1; }
        if (a->num == 0.0) { *out = 0; return 1; }
    }
    return 0;
}

/* Read `n` numbers from either a nested group `{ a, b, c }` (single item with n atoms
 * or n items with 1 atom each) OR inline atoms starting at `it->atoms[start]`. */
static int parse_vec_vals(const sdk_item *it, size_t start, double *out, int min_n, int max_n, int *got_n)
{
    int n = 0;
    size_t i;
    if (!it || start >= it->count) return 0;
    if (it->count == start + 1 && it->atoms[start].kind == SDK_A_GROUP) {
        const sdk_group *g = it->atoms[start].group;
        for (i = 0; i < g->count; i++) {
            size_t j;
            for (j = 0; j < g->items[i].count; j++) {
                if (g->items[i].atoms[j].kind != SDK_A_NUMBER) return 0;
                if (n >= max_n) return 0;
                out[n++] = g->items[i].atoms[j].num;
            }
        }
    } else {
        for (i = start; i < it->count; i++) {
            if (it->atoms[i].kind != SDK_A_NUMBER) return 0;
            if (n >= max_n) return 0;
            out[n++] = it->atoms[i].num;
        }
    }
    if (n < min_n || n > max_n) return 0;
    *got_n = n;
    return 1;
}

/* ---- in-memory pin & schema registry ------------------------------------ */

typedef struct reg_pin {
    char def_name[128];
    char node_type[160];
    char pin_name[64];
    int  is_output;
} reg_pin;

typedef struct reg_schema {
    char  node_type[160];
    char *json;
} reg_schema;

static SRWLOCK     g_reg_lock = SRWLOCK_INIT;
static reg_pin    *g_reg_pins;
static size_t      g_nreg_pins, g_creg_pins;
static reg_schema *g_reg_schemas;
static size_t      g_nreg_schemas, g_creg_schemas;

static void reg_add_pin(const char *def_name, const char *node_type, const char *pin_name, int is_output)
{
    size_t i;
    if (!def_name || !def_name[0] || !node_type || !pin_name) return;
    AcquireSRWLockExclusive(&g_reg_lock);
    for (i = 0; i < g_nreg_pins; i++) {
        if (!_stricmp(g_reg_pins[i].def_name, def_name) && g_reg_pins[i].is_output == is_output) {
            copyz(g_reg_pins[i].node_type, sizeof g_reg_pins[i].node_type, node_type);
            copyz(g_reg_pins[i].pin_name, sizeof g_reg_pins[i].pin_name, pin_name);
            ReleaseSRWLockExclusive(&g_reg_lock);
            return;
        }
    }
    if (g_nreg_pins == g_creg_pins) {
        size_t nc = g_creg_pins ? g_creg_pins * 2 : 32;
        reg_pin *grown = (reg_pin *)realloc(g_reg_pins, nc * sizeof *grown);
        if (!grown) { ReleaseSRWLockExclusive(&g_reg_lock); return; }
        g_reg_pins = grown;
        g_creg_pins = nc;
    }
    copyz(g_reg_pins[g_nreg_pins].def_name, sizeof g_reg_pins[g_nreg_pins].def_name, def_name);
    copyz(g_reg_pins[g_nreg_pins].node_type, sizeof g_reg_pins[g_nreg_pins].node_type, node_type);
    copyz(g_reg_pins[g_nreg_pins].pin_name, sizeof g_reg_pins[g_nreg_pins].pin_name, pin_name);
    g_reg_pins[g_nreg_pins].is_output = is_output;
    g_nreg_pins++;
    ReleaseSRWLockExclusive(&g_reg_lock);
}

static void reg_set_schema(const char *node_type, const char *json)
{
    size_t i;
    char *dup;
    if (!node_type || !node_type[0] || !json) return;
    dup = _strdup(json);
    if (!dup) return;
    AcquireSRWLockExclusive(&g_reg_lock);
    for (i = 0; i < g_nreg_schemas; i++) {
        if (!_stricmp(g_reg_schemas[i].node_type, node_type)) {
            free(g_reg_schemas[i].json);
            g_reg_schemas[i].json = dup;
            ReleaseSRWLockExclusive(&g_reg_lock);
            return;
        }
    }
    if (g_nreg_schemas == g_creg_schemas) {
        size_t nc = g_creg_schemas ? g_creg_schemas * 2 : 16;
        reg_schema *grown = (reg_schema *)realloc(g_reg_schemas, nc * sizeof *grown);
        if (!grown) { free(dup); ReleaseSRWLockExclusive(&g_reg_lock); return; }
        g_reg_schemas = grown;
        g_creg_schemas = nc;
    }
    copyz(g_reg_schemas[g_nreg_schemas].node_type, sizeof g_reg_schemas[g_nreg_schemas].node_type, node_type);
    g_reg_schemas[g_nreg_schemas].json = dup;
    g_nreg_schemas++;
    ReleaseSRWLockExclusive(&g_reg_lock);
}

static int find_pin_dir(const char *def_name, int is_output, char *node_type_out, size_t nt_cap,
                        char *pin_name_out, size_t pn_cap)
{
    size_t i;
    int found = 0;
    if (node_type_out && nt_cap) node_type_out[0] = 0;
    if (pin_name_out && pn_cap) pin_name_out[0] = 0;
    if (!def_name || !def_name[0]) return 0;
    AcquireSRWLockShared(&g_reg_lock);
    for (i = 0; i < g_nreg_pins; i++) {
        if (g_reg_pins[i].is_output == is_output && !_stricmp(g_reg_pins[i].def_name, def_name)) {
            copyz(node_type_out, nt_cap, g_reg_pins[i].node_type);
            copyz(pin_name_out, pn_cap, g_reg_pins[i].pin_name);
            found = 1;
            break;
        }
    }
    ReleaseSRWLockShared(&g_reg_lock);
    return found;
}

int sh_sdk_logic_node_find_input_pin(const char *def_name, char *node_type_out, size_t nt_cap,
                                     char *pin_name_out, size_t pn_cap)
{
    return find_pin_dir(def_name, 0, node_type_out, nt_cap, pin_name_out, pn_cap);
}

int sh_sdk_logic_node_find_output_pin(const char *def_name, char *node_type_out, size_t nt_cap,
                                      char *pin_name_out, size_t pn_cap)
{
    return find_pin_dir(def_name, 1, node_type_out, nt_cap, pin_name_out, pn_cap);
}

char *sh_sdk_logic_node_schema_dup(const char *node_type)
{
    size_t i;
    char *out = NULL;
    if (!node_type || !node_type[0]) return NULL;
    AcquireSRWLockShared(&g_reg_lock);
    for (i = 0; i < g_nreg_schemas; i++) {
        if (!_stricmp(g_reg_schemas[i].node_type, node_type)) {
            out = _strdup(g_reg_schemas[i].json);
            break;
        }
    }
    ReleaseSRWLockShared(&g_reg_lock);
    return out;
}

char *sh_sdk_logic_node_all_schemas_json(void)
{
    sdk_buf b = { 0 };
    size_t i;
    sdk_printf(&b, "{");
    AcquireSRWLockShared(&g_reg_lock);
    for (i = 0; i < g_nreg_schemas; i++) {
        if (!g_reg_schemas[i].node_type[0] || !g_reg_schemas[i].json) continue;
        if (b.n > 1) sdk_printf(&b, ",");
        append_escaped_json(&b, g_reg_schemas[i].node_type);
        sdk_printf(&b, ":%s", g_reg_schemas[i].json);
    }
    ReleaseSRWLockShared(&g_reg_lock);
    sdk_printf(&b, "}");
    if (b.oom) { free(b.p); return NULL; }
    return b.p ? b.p : _strdup("{}");
}

void sh_sdk_logic_node_registry_reset(void)
{
    size_t i;
    AcquireSRWLockExclusive(&g_reg_lock);
    free(g_reg_pins);
    g_reg_pins = NULL;
    g_nreg_pins = g_creg_pins = 0;
    for (i = 0; i < g_nreg_schemas; i++) free(g_reg_schemas[i].json);
    free(g_reg_schemas);
    g_reg_schemas = NULL;
    g_nreg_schemas = g_creg_schemas = 0;
    ReleaseSRWLockExclusive(&g_reg_lock);
}

void sh_sdk_logic_node_add_runtime_pin(const char *def_name, const char *node_type,
                                       const char *pin_name, int is_output)
{
    reg_add_pin(def_name, node_type, pin_name, is_output);
}

void sh_sdk_logic_node_set_runtime_schema(const char *node_type, const char *json)
{
    reg_set_schema(node_type, json);
}

/* ---- cleanup ------------------------------------------------------------ */

void sh_sdk_logic_node_free(sh_logic_node_result *res)
{
    size_t i, j;
    if (!res) return;
    free(res->entity_def_text);
    free(res->row_sedef_text);
    free(res->schema_json);
    for (i = 0; i < res->ninputs; i++) {
        free(res->inputs[i].def_text);
        free(res->inputs[i].sedef_text);
    }
    free(res->inputs);
    for (i = 0; i < res->noutputs; i++) {
        free(res->outputs[i].def_text);
        free(res->outputs[i].sedef_text);
    }
    free(res->outputs);
    for (i = 0; i < res->nprops; i++) {
        free(res->props[i].def_str);
        for (j = 0; j < res->props[i].noptions; j++) free(res->props[i].options[j]);
        free(res->props[i].options);
    }
    free(res->props);
    for (i = 0; i < res->nstrings; i++) free(res->strings[i].text);
    free(res->strings);
    memset(res, 0, sizeof *res);
}

static int add_string(sh_logic_node_result *res, const char *key, const char *text)
{
    sh_ln_string *grown = (sh_ln_string *)realloc(res->strings, (res->nstrings + 1) * sizeof *grown);
    char *dup;
    if (!grown) return 0;
    res->strings = grown;
    dup = _strdup(text ? text : "");
    if (!dup) return 0;
    copyz(res->strings[res->nstrings].key, sizeof res->strings[res->nstrings].key, key);
    res->strings[res->nstrings].text = dup;
    res->nstrings++;
    return 1;
}

static int parse_pins_block(const sdk_group *g, sh_ln_pin **arr, size_t *count,
                            const char *dir_word, sdk_doc *d, char *why, size_t why_len)
{
    size_t i, j;
    if (!g) return 1;
    for (i = 0; i < g->count; i++) {
        const sdk_item *it = &g->items[i];
        char pname[64], plabel[128];
        sh_ln_pin *grown;
        if (!it->count) continue;
        if (!parse_text_atom(&it->atoms[0], pname, sizeof pname) || !valid_ident(pname)) {
            sdk_say(why, why_len, d, it->line, "each %s pin needs an identifier name (letters, digits, '_').", dir_word);
            return 0;
        }
        if (it->count == 1) {
            copyz(plabel, sizeof plabel, pname);
        } else if (it->count == 2 && parse_text_atom(&it->atoms[1], plabel, sizeof plabel) && plabel[0]) {
            /* explicit label */
        } else {
            sdk_say(why, why_len, d, it->line, "%s pin '%s' takes an optional label string.", dir_word, pname);
            return 0;
        }
        for (j = 0; j < *count; j++) {
            if (!_stricmp((*arr)[j].name, pname)) {
                sdk_say(why, why_len, d, it->line, "duplicate %s pin '%s'.", dir_word, pname);
                return 0;
            }
        }
        grown = (sh_ln_pin *)realloc(*arr, (*count + 1) * sizeof *grown);
        if (!grown) return -1;
        *arr = grown;
        memset(&(*arr)[*count], 0, sizeof (*arr)[*count]);
        copyz((*arr)[*count].name, sizeof (*arr)[*count].name, pname);
        copyz((*arr)[*count].label, sizeof (*arr)[*count].label, plabel);
        (*count)++;
    }
    return 1;
}

static int parse_prop_type(const char *s, sh_ln_prop_type *out)
{
    if (!_stricmp(s, "float") || !_stricmp(s, "number")) { *out = SH_LN_PROP_FLOAT; return 1; }
    if (!_stricmp(s, "int") || !_stricmp(s, "integer")) { *out = SH_LN_PROP_INT; return 1; }
    if (!_stricmp(s, "bool") || !_stricmp(s, "boolean")) { *out = SH_LN_PROP_BOOL; return 1; }
    if (!_stricmp(s, "string")) { *out = SH_LN_PROP_STRING; return 1; }
    if (!_stricmp(s, "enum")) { *out = SH_LN_PROP_ENUM; return 1; }
    if (!_stricmp(s, "vec3")) { *out = SH_LN_PROP_VEC3; return 1; }
    if (!_stricmp(s, "color") || !_stricmp(s, "colour")) { *out = SH_LN_PROP_COLOR; return 1; }
    if (!_stricmp(s, "decl")) { *out = SH_LN_PROP_DECL; return 1; }
    return 0;
}

static int parse_properties_block(const sdk_group *g, sh_ln_prop **arr, size_t *count,
                                  sdk_doc *d, char *why, size_t why_len)
{
    size_t i, j, k;
    if (!g) return 1;
    for (i = 0; i < g->count; i++) {
        const sdk_item *it = &g->items[i];
        char pname[64];
        sh_ln_prop p;
        const sdk_group *pg;
        int has_type = 0, has_def = 0;
        const sdk_item *def_it = NULL;
        size_t def_start = 0, def_end = 0;
        sh_ln_prop *grown;

        if (!it->count) continue;
        if (it->count != 2 || !parse_text_atom(&it->atoms[0], pname, sizeof pname) || !valid_ident(pname) ||
            it->atoms[1].kind != SDK_A_GROUP) {
            sdk_say(why, why_len, d, it->line, "each property must be written as <name> { type ... }.");
            return 0;
        }
        for (j = 0; j < *count; j++) {
            if (!_stricmp((*arr)[j].name, pname)) {
                sdk_say(why, why_len, d, it->line, "duplicate property '%s'.", pname);
                return 0;
            }
        }
        memset(&p, 0, sizeof p);
        copyz(p.name, sizeof p.name, pname);
        copyz(p.label, sizeof p.label, pname);
        p.def_vec[3] = 1.0; /* default color alpha */
        pg = it->atoms[1].group;

        for (j = 0; j < pg->count; j++) {
            const sdk_item *f = &pg->items[j];
            size_t a = 0;
            while (a < f->count) {
                char fk[64], fv[256];
                sdk_text(&f->atoms[a], fk, sizeof fk);
                if (sdk_is(&f->atoms[a], "type")) {
                    if (a + 1 >= f->count || !parse_text_atom(&f->atoms[a + 1], fv, sizeof fv) || !parse_prop_type(fv, &p.type)) {
                        sdk_say(why, why_len, d, f->line,
                                "property '%s' type must be float, int, bool, string, enum, vec3, color or decl.", pname);
                        goto bad_prop;
                    }
                    has_type = 1;
                    a += 2;
                } else if (sdk_is(&f->atoms[a], "label")) {
                    if (a + 1 >= f->count || !parse_text_atom(&f->atoms[a + 1], p.label, sizeof p.label)) {
                        sdk_say(why, why_len, d, f->line, "property '%s' label needs a string.", pname);
                        goto bad_prop;
                    }
                    a += 2;
                } else if (sdk_is(&f->atoms[a], "description")) {
                    if (a + 1 >= f->count || !parse_text_atom(&f->atoms[a + 1], p.description, sizeof p.description)) {
                        sdk_say(why, why_len, d, f->line, "property '%s' description needs a string.", pname);
                        goto bad_prop;
                    }
                    a += 2;
                } else if (sdk_is(&f->atoms[a], "min")) {
                    if (a + 1 >= f->count || f->atoms[a + 1].kind != SDK_A_NUMBER) {
                        sdk_say(why, why_len, d, f->line, "property '%s' min needs a number.", pname);
                        goto bad_prop;
                    }
                    p.has_min = 1;
                    p.min_val = f->atoms[a + 1].num;
                    a += 2;
                } else if (sdk_is(&f->atoms[a], "max")) {
                    if (a + 1 >= f->count || f->atoms[a + 1].kind != SDK_A_NUMBER) {
                        sdk_say(why, why_len, d, f->line, "property '%s' max needs a number.", pname);
                        goto bad_prop;
                    }
                    p.has_max = 1;
                    p.max_val = f->atoms[a + 1].num;
                    a += 2;
                } else if (sdk_is(&f->atoms[a], "options")) {
                    if (a + 1 >= f->count || f->atoms[a + 1].kind != SDK_A_GROUP) {
                        sdk_say(why, why_len, d, f->line, "property '%s' options needs a list [ ... ] or { ... }.", pname);
                        goto bad_prop;
                    }
                    {
                        const sdk_group *og = f->atoms[a + 1].group;
                        for (k = 0; k < og->count; k++) {
                            size_t m;
                            for (m = 0; m < og->items[k].count; m++) {
                                char opt[128];
                                char **ogrown;
                                if (!parse_text_atom(&og->items[k].atoms[m], opt, sizeof opt) || !opt[0]) {
                                    sdk_say(why, why_len, d, og->items[k].line,
                                            "property '%s' options must be strings or identifiers.", pname);
                                    goto bad_prop;
                                }
                                ogrown = (char **)realloc(p.options, (p.noptions + 1) * sizeof *ogrown);
                                if (!ogrown) goto oom_prop;
                                p.options = ogrown;
                                p.options[p.noptions] = _strdup(opt);
                                if (!p.options[p.noptions]) goto oom_prop;
                                p.noptions++;
                            }
                        }
                    }
                    a += 2;
                } else if (sdk_is(&f->atoms[a], "default")) {
                    size_t next = a + 1;
                    if (next >= f->count) {
                        sdk_say(why, why_len, d, f->line, "property '%s' default needs a value.", pname);
                        goto bad_prop;
                    }
                    def_it = f;
                    def_start = next;
                    if (f->atoms[next].kind == SDK_A_GROUP) {
                        def_end = next + 1;
                    } else if (f->atoms[next].kind == SDK_A_NUMBER) {
                        size_t end = next + 1;
                        while (end < f->count && f->atoms[end].kind == SDK_A_NUMBER) end++;
                        def_end = end;
                    } else {
                        def_end = next + 1;
                    }
                    has_def = 1;
                    a = def_end;
                } else {
                    static const char *const k_pfields[] = { "type", "default", "label", "description", "min", "max", "options" };
                    const char *nearest = f->atoms[a].kind == SDK_A_WORD
                        ? sdk_nearest(f->atoms[a].p, f->atoms[a].n, k_pfields, sizeof k_pfields / sizeof k_pfields[0])
                        : NULL;
                    if (nearest) sdk_say(why, why_len, d, f->line, "'%s' is not a property field; the nearest is '%s'.", fk, nearest);
                    else sdk_say(why, why_len, d, f->line, "'%s' is not a property field.", fk);
                    goto bad_prop;
                }
            }
        }

        if (!has_type) {
            sdk_say(why, why_len, d, it->line, "property '%s' must declare 'type'.", pname);
            goto bad_prop;
        }
        if (p.has_min && p.has_max && p.min_val > p.max_val) {
            sdk_say(why, why_len, d, it->line, "property '%s' has min greater than max.", pname);
            goto bad_prop;
        }
        if (p.type == SH_LN_PROP_ENUM && p.noptions == 0) {
            sdk_say(why, why_len, d, it->line, "enum property '%s' must list at least one option.", pname);
            goto bad_prop;
        }

        /* Parse default value against declared type */
        if (has_def && def_it) {
            size_t def_cnt = def_end - def_start;
            switch (p.type) {
            case SH_LN_PROP_FLOAT:
                if (def_cnt != 1 || def_it->atoms[def_start].kind != SDK_A_NUMBER) {
                    sdk_say(why, why_len, d, def_it->line, "float property '%s' default needs a number.", pname);
                    goto bad_prop;
                }
                p.def_num = def_it->atoms[def_start].num;
                break;
            case SH_LN_PROP_INT:
                if (def_cnt != 1 || def_it->atoms[def_start].kind != SDK_A_NUMBER ||
                    def_it->atoms[def_start].num != floor(def_it->atoms[def_start].num)) {
                    sdk_say(why, why_len, d, def_it->line, "int property '%s' default needs a whole number.", pname);
                    goto bad_prop;
                }
                p.def_num = def_it->atoms[def_start].num;
                break;
            case SH_LN_PROP_BOOL:
                if (def_cnt != 1 || !parse_bool_atom(&def_it->atoms[def_start], &p.def_bool)) {
                    sdk_say(why, why_len, d, def_it->line, "bool property '%s' default needs true or false.", pname);
                    goto bad_prop;
                }
                break;
            case SH_LN_PROP_STRING:
            case SH_LN_PROP_DECL: {
                char sbuf[512];
                if (def_cnt != 1 || !parse_text_atom(&def_it->atoms[def_start], sbuf, sizeof sbuf)) {
                    sdk_say(why, why_len, d, def_it->line, "property '%s' default needs a string.", pname);
                    goto bad_prop;
                }
                p.def_str = _strdup(sbuf);
                if (!p.def_str) goto oom_prop;
                break;
            }
            case SH_LN_PROP_ENUM: {
                char sbuf[128];
                int ok_opt = 0;
                if (def_cnt != 1 || !parse_text_atom(&def_it->atoms[def_start], sbuf, sizeof sbuf)) {
                    sdk_say(why, why_len, d, def_it->line, "enum property '%s' default needs an option name.", pname);
                    goto bad_prop;
                }
                for (k = 0; k < p.noptions; k++) {
                    if (!_stricmp(p.options[k], sbuf)) { ok_opt = 1; break; }
                }
                if (!ok_opt) {
                    sdk_say(why, why_len, d, def_it->line,
                            "enum property '%s' default '%s' is not in its options list.", pname, sbuf);
                    goto bad_prop;
                }
                p.def_str = _strdup(p.options[k]);
                if (!p.def_str) goto oom_prop;
                break;
            }
            case SH_LN_PROP_VEC3: {
                sdk_item sub;
                int got = 0;
                sub.line = def_it->line;
                sub.atoms = def_it->atoms + def_start;
                sub.count = def_cnt;
                if (!parse_vec_vals(&sub, 0, p.def_vec, 3, 3, &got)) {
                    sdk_say(why, why_len, d, def_it->line, "vec3 property '%s' default needs 3 numbers.", pname);
                    goto bad_prop;
                }
                break;
            }
            case SH_LN_PROP_COLOR: {
                sdk_item sub;
                int got = 0;
                sub.line = def_it->line;
                sub.atoms = def_it->atoms + def_start;
                sub.count = def_cnt;
                p.def_vec[3] = 1.0;
                if (!parse_vec_vals(&sub, 0, p.def_vec, 3, 4, &got)) {
                    sdk_say(why, why_len, d, def_it->line, "color property '%s' default needs 3 or 4 numbers.", pname);
                    goto bad_prop;
                }
                break;
            }
            }
        } else {
            if (p.type == SH_LN_PROP_ENUM && p.noptions > 0) {
                p.def_str = _strdup(p.options[0]);
                if (!p.def_str) goto oom_prop;
            } else if (p.type == SH_LN_PROP_STRING || p.type == SH_LN_PROP_DECL) {
                p.def_str = _strdup("");
                if (!p.def_str) goto oom_prop;
            }
        }

        grown = (sh_ln_prop *)realloc(*arr, (*count + 1) * sizeof *grown);
        if (!grown) goto oom_prop;
        *arr = grown;
        (*arr)[*count] = p;
        (*count)++;
        continue;

    bad_prop:
        free(p.def_str);
        for (k = 0; k < p.noptions; k++) free(p.options[k]);
        free(p.options);
        return 0;
    oom_prop:
        free(p.def_str);
        for (k = 0; k < p.noptions; k++) free(p.options[k]);
        free(p.options);
        return -1;
    }
    return 1;
}

static void derive_node_type(const char *path, char *out, size_t cap)
{
    char *dn = sh_sdk_decl_name(path);
    if (dn && dn[0]) {
        copyz(out, cap, dn);
        free(dn);
        return;
    }
    free(dn);
    if (path && path[0]) {
        const char *base = path, *s;
        size_t n;
        for (s = path; *s; s++) if (*s == '/' || *s == '\\') base = s + 1;
        n = strlen(base);
        if (n > 5 && !_stricmp(base + n - 5, ".decl")) n -= 5;
        if (n >= cap) n = cap - 1;
        memcpy(out, base, n);
        out[n] = 0;
        for (n = 0; out[n]; n++) out[n] = (char)tolower((unsigned char)out[n]);
    } else {
        copyz(out, cap, "custom_logic_node");
    }
}

static void short_hash_tag(const char *node_type, char hex8[9])
{
    sh_sha256 h;
    char full[17];
    sh_sha256_init(&h);
    sh_sha256_update(&h, "logic_node\n", 11);
    sh_sha256_update(&h, node_type, strlen(node_type));
    sh_sha256_hex(&h, full, 16);
    memcpy(hex8, full, 8);
    hex8[8] = 0;
}

static char *build_pin_entitydef(const char *parent, const char *node_type, const char *pin_name, const char *dir)
{
    sdk_buf b = { 0 };
    sdk_printf(&b, "{\r\n\tinherit = \"%s\";\r\n\tedit = {\r\n", parent);
    sdk_printf(&b, "\t\tsh_node_type = "); append_escaped_decl(&b, node_type); sdk_printf(&b, ";\r\n");
    sdk_printf(&b, "\t\tsh_pin_name = ");  append_escaped_decl(&b, pin_name);  sdk_printf(&b, ";\r\n");
    sdk_printf(&b, "\t\tsh_pin_dir = \"%s\";\r\n", dir);
    sdk_printf(&b, "\t}\r\n}\r\n");
    if (b.oom) { free(b.p); return NULL; }
    return b.p;
}

static char *build_input_sedef(const sh_ln_pin *pin)
{
    sdk_buf b = { 0 };
    sdk_printf(&b,
        "{\r\n"
        "\tinherit = \"action/input_base\";\r\n"
        "\tedit = {\r\n"
        "\t\tpreviewImage = \"" DEFAULT_INPUT_ICON "\";\r\n"
        "\t\tdisplayNameTag = \"#str_%s\";\r\n"
        "\t\tdisplayDescriptionTag = \"#str_%s\";\r\n"
        "\t\trenderInfo = {\r\n"
        "\t\t\tmodelIcon = \"" DEFAULT_INPUT_MODEL "\";\r\n"
        "\t\t}\r\n"
        "\t\tentityDef = \"%s\";\r\n"
        "\t\tfxInfo = {\r\n"
        "\t\t\tstartCondition = \"FX_NONE\";\r\n"
        "\t\t}\r\n"
        "\t}\r\n"
        "}\r\n",
        pin->str_key, pin->desc_key, pin->def_name);
    if (b.oom) { free(b.p); return NULL; }
    return b.p;
}

static char *build_output_sedef(const sh_ln_pin *pin)
{
    sdk_buf b = { 0 };
    sdk_printf(&b,
        "{\r\n"
        "\tinherit = \"listener/output_base\";\r\n"
        "\tedit = {\r\n"
        "\t\tpreviewImage = \"" DEFAULT_OUTPUT_ICON "\";\r\n"
        "\t\tdisplayNameTag = \"#str_%s\";\r\n"
        "\t\tdisplayDescriptionTag = \"#str_%s\";\r\n"
        "\t\trenderInfo = {\r\n"
        "\t\t\tmodelIcon = \"" DEFAULT_OUTPUT_MODEL "\";\r\n"
        "\t\t}\r\n"
        "\t\tentityDef = \"%s\";\r\n"
        "\t\teventInfo = {\r\n"
        "\t\t\tselectedEvent = {\r\n"
        "\t\t\t\tsound = \"play_sfx_snapmaps_pickuplogic\";\r\n"
        "\t\t\t}\r\n"
        "\t\t\tplacedEvent = {\r\n"
        "\t\t\t\tsound = \"play_sfx_snapmaps_putdownlogic\";\r\n"
        "\t\t\t}\r\n"
        "\t\t}\r\n"
        "\t}\r\n"
        "}\r\n",
        pin->str_key, pin->desc_key, pin->def_name);
    if (b.oom) { free(b.p); return NULL; }
    return b.p;
}

static char *build_node_entitydef(const sh_logic_node_result *res, size_t *out_len)
{
    sdk_buf b = { 0 };
    size_t i;
    char num[64];

    sdk_printf(&b, "// Snapmap+ logic_node: %s\r\n", res->node_type);
    sdk_printf(&b, "{\r\n\tinherit = \"snapmaps/logic/relay\";\r\n\tedit = {\r\n");
    sdk_printf(&b, "\t\tsh_node_type = "); append_escaped_decl(&b, res->node_type); sdk_printf(&b, ";\r\n");
    sdk_printf(&b, "\t\tsh_props = {\r\n");
    for (i = 0; i < res->nprops; i++) {
        const sh_ln_prop *p = &res->props[i];
        switch (p->type) {
        case SH_LN_PROP_FLOAT:
            sdk_fmt(num, sizeof num, p->def_num);
            sdk_printf(&b, "\t\t\t%s = %s;\r\n", p->name, num);
            break;
        case SH_LN_PROP_INT:
            sdk_printf(&b, "\t\t\t%s = %lld;\r\n", p->name, (long long)llround(p->def_num));
            break;
        case SH_LN_PROP_BOOL:
            sdk_printf(&b, "\t\t\t%s = %s;\r\n", p->name, p->def_bool ? "true" : "false");
            break;
        case SH_LN_PROP_STRING:
        case SH_LN_PROP_ENUM:
        case SH_LN_PROP_DECL:
            sdk_printf(&b, "\t\t\t%s = ", p->name);
            append_escaped_decl(&b, p->def_str ? p->def_str : "");
            sdk_printf(&b, ";\r\n");
            break;
        case SH_LN_PROP_VEC3: {
            char nx[64], ny[64], nz[64];
            sdk_fmt(nx, sizeof nx, p->def_vec[0]);
            sdk_fmt(ny, sizeof ny, p->def_vec[1]);
            sdk_fmt(nz, sizeof nz, p->def_vec[2]);
            sdk_printf(&b, "\t\t\t%s = {\r\n\t\t\t\tx = %s;\r\n\t\t\t\ty = %s;\r\n\t\t\t\tz = %s;\r\n\t\t\t}\r\n",
                       p->name, nx, ny, nz);
            break;
        }
        case SH_LN_PROP_COLOR: {
            char nr[64], ng[64], nb[64], na[64];
            sdk_fmt(nr, sizeof nr, p->def_vec[0]);
            sdk_fmt(ng, sizeof ng, p->def_vec[1]);
            sdk_fmt(nb, sizeof nb, p->def_vec[2]);
            sdk_fmt(na, sizeof na, p->def_vec[3]);
            sdk_printf(&b,
                       "\t\t\t%s = {\r\n\t\t\t\tr = %s;\r\n\t\t\t\tg = %s;\r\n\t\t\t\tb = %s;\r\n\t\t\t\ta = %s;\r\n\t\t\t}\r\n",
                       p->name, nr, ng, nb, na);
            break;
        }
        }
    }
    sdk_printf(&b, "\t\t}\r\n\t}\r\n}\r\n");
    if (b.oom) { free(b.p); return NULL; }
    if (out_len) *out_len = b.n;
    return b.p;
}

static char *build_row_sedef(const sh_logic_node_result *res, const char *title_key,
                             const char *desc_key, const char *cat_tag)
{
    sdk_buf b = { 0 };
    size_t i;

    const char *model_icon = (!strcmp(res->icon, DEFAULT_LOGIC_ICON)) ? DEFAULT_LOGIC_MODEL : res->icon;

    sdk_printf(&b,
        "{\r\n"
        "\tinherit = \"logic/relay\";\r\n"
        "\tedit = {\r\n"
        "\t\tpreviewImage = \"%s\";\r\n"
        "\t\tdisplayNameTag = \"#str_%s\";\r\n"
        "\t\tdisplayDescriptionTag = \"#str_%s\";\r\n"
        "\t\tcategoryNameTag = \"%s\";\r\n"
        "\t\tentityDef = \"%s\";\r\n"
        "\t\trenderInfo = {\r\n"
        "\t\t\tmodelIcon = \"%s\";\r\n"
        "\t\t}\r\n"
        "\t\tpropertySheets = {\r\n"
        "\t\t\tnum = 1;\r\n"
        "\t\t\titem[0] = {\r\n"
        "\t\t\t\tproperties = {\r\n"
        "\t\t\t\t\tnum = 1;\r\n"
        "\t\t\t\t\titem[0] = {\r\n"
        "\t\t\t\t\t\tpath = \"displayName\";\r\n"
        "\t\t\t\t\t\tdisplayNameTag = \"#str_snapproperty_variable_name\";\r\n"
        "\t\t\t\t\t\tdescriptionTag = \"#str_snapproperty_variable_name_desc\";\r\n"
        "\t\t\t\t\t\tinspector = \"display_name_inspector\";\r\n"
        "\t\t\t\t\t}\r\n"
        "\t\t\t\t}\r\n"
        "\t\t\t}\r\n"
        "\t\t}\r\n",
        res->icon, title_key, desc_key, cat_tag, res->node_type, model_icon);

    sdk_printf(&b, "\t\tinputs = {\r\n\t\t\tnum = %u;\r\n", (unsigned)res->ninputs);
    for (i = 0; i < res->ninputs; i++) {
        sdk_printf(&b, "\t\t\titem[%u] = \"%s\";\r\n", (unsigned)i, res->inputs[i].sedef_name);
    }
    sdk_printf(&b, "\t\t}\r\n");

    sdk_printf(&b, "\t\toutputs = {\r\n\t\t\tnum = %u;\r\n", (unsigned)res->noutputs);
    for (i = 0; i < res->noutputs; i++) {
        sdk_printf(&b, "\t\t\titem[%u] = \"%s\";\r\n", (unsigned)i, res->outputs[i].sedef_name);
    }
    sdk_printf(&b, "\t\t}\r\n\t}\r\n}\r\n");

    if (b.oom) { free(b.p); return NULL; }
    return b.p;
}

static char *build_schema_json(const sh_logic_node_result *res)
{
    sdk_buf b = { 0 };
    size_t i, j;
    char num[64];

    sdk_printf(&b, "{\"nodeType\":"); append_escaped_json(&b, res->node_type);
    sdk_printf(&b, ",\"label\":");    append_escaped_json(&b, res->label);
    sdk_printf(&b, ",\"description\":"); append_escaped_json(&b, res->description);
    sdk_printf(&b, ",\"category\":"); append_escaped_json(&b, res->category);
    sdk_printf(&b, ",\"icon\":");     append_escaped_json(&b, res->icon);
    sdk_printf(&b, ",\"rowSedef\":"); append_escaped_json(&b, res->row_sedef_name);

    sdk_printf(&b, ",\"inputs\":[");
    for (i = 0; i < res->ninputs; i++) {
        if (i) sdk_printf(&b, ",");
        sdk_printf(&b, "{\"name\":"); append_escaped_json(&b, res->inputs[i].name);
        sdk_printf(&b, ",\"label\":"); append_escaped_json(&b, res->inputs[i].label);
        sdk_printf(&b, ",\"entityDef\":"); append_escaped_json(&b, res->inputs[i].def_name);
        sdk_printf(&b, ",\"sedef\":"); append_escaped_json(&b, res->inputs[i].sedef_name);
        sdk_printf(&b, "}");
    }

    sdk_printf(&b, "],\"outputs\":[");
    for (i = 0; i < res->noutputs; i++) {
        if (i) sdk_printf(&b, ",");
        sdk_printf(&b, "{\"name\":"); append_escaped_json(&b, res->outputs[i].name);
        sdk_printf(&b, ",\"label\":"); append_escaped_json(&b, res->outputs[i].label);
        sdk_printf(&b, ",\"entityDef\":"); append_escaped_json(&b, res->outputs[i].def_name);
        sdk_printf(&b, ",\"sedef\":"); append_escaped_json(&b, res->outputs[i].sedef_name);
        sdk_printf(&b, "}");
    }

    sdk_printf(&b, "],\"properties\":[");
    for (i = 0; i < res->nprops; i++) {
        const sh_ln_prop *p = &res->props[i];
        if (i) sdk_printf(&b, ",");
        sdk_printf(&b, "{\"name\":"); append_escaped_json(&b, p->name);
        sdk_printf(&b, ",\"type\":"); append_escaped_json(&b, prop_type_name(p->type));
        sdk_printf(&b, ",\"label\":"); append_escaped_json(&b, p->label);
        if (p->description[0]) {
            sdk_printf(&b, ",\"description\":"); append_escaped_json(&b, p->description);
        }
        sdk_printf(&b, ",\"default\":");
        switch (p->type) {
        case SH_LN_PROP_FLOAT:
            sdk_fmt(num, sizeof num, p->def_num);
            sdk_printf(&b, "%s", num);
            break;
        case SH_LN_PROP_INT:
            sdk_printf(&b, "%lld", (long long)llround(p->def_num));
            break;
        case SH_LN_PROP_BOOL:
            sdk_printf(&b, "%s", p->def_bool ? "true" : "false");
            break;
        case SH_LN_PROP_STRING:
        case SH_LN_PROP_ENUM:
        case SH_LN_PROP_DECL:
            append_escaped_json(&b, p->def_str ? p->def_str : "");
            break;
        case SH_LN_PROP_VEC3: {
            char nx[64], ny[64], nz[64];
            sdk_fmt(nx, sizeof nx, p->def_vec[0]);
            sdk_fmt(ny, sizeof ny, p->def_vec[1]);
            sdk_fmt(nz, sizeof nz, p->def_vec[2]);
            sdk_printf(&b, "{\"x\":%s,\"y\":%s,\"z\":%s}", nx, ny, nz);
            break;
        }
        case SH_LN_PROP_COLOR: {
            char nr[64], ng[64], nb[64], na[64];
            sdk_fmt(nr, sizeof nr, p->def_vec[0]);
            sdk_fmt(ng, sizeof ng, p->def_vec[1]);
            sdk_fmt(nb, sizeof nb, p->def_vec[2]);
            sdk_fmt(na, sizeof na, p->def_vec[3]);
            sdk_printf(&b, "{\"r\":%s,\"g\":%s,\"b\":%s,\"a\":%s}", nr, ng, nb, na);
            break;
        }
        }
        if (p->has_min) { sdk_fmt(num, sizeof num, p->min_val); sdk_printf(&b, ",\"min\":%s", num); }
        if (p->has_max) { sdk_fmt(num, sizeof num, p->max_val); sdk_printf(&b, ",\"max\":%s", num); }
        if (p->noptions > 0) {
            sdk_printf(&b, ",\"options\":[");
            for (j = 0; j < p->noptions; j++) {
                if (j) sdk_printf(&b, ",");
                append_escaped_json(&b, p->options[j]);
            }
            sdk_printf(&b, "]");
        }
        sdk_printf(&b, "}");
    }
    sdk_printf(&b, "]}");
    if (b.oom) { free(b.p); return NULL; }
    return b.p;
}

int sh_sdk_logic_node_build(const char *path, const char *text, size_t len, int register_decls,
                            sh_logic_node_result *out, char *why, size_t why_len, char **needs)
{
    static const char *const k_top_fields[] = {
        "label", "description", "category", "icon", "inputs", "outputs", "properties"
    };
    char kind[32], hex8[9], title_key[96], desc_key[96], cat_key[96], cat_tag[128];
    char *norm = NULL;
    sdk_doc d;
    sdk_buf nb = { 0 };
    size_t i;
    int r;

    if (out) memset(out, 0, sizeof *out);
    if (needs) *needs = NULL;
    if (why && why_len) why[0] = 0;
    if (!text || !out) return SH_LOOK_SAME;
    if (!sdk_first_type(text, len, kind, sizeof kind) || strcmp(kind, "logic_node"))
        return SH_LOOK_SAME;

    norm = normalize_brackets(text, len);
    if (!norm) return SH_LOOK_OOM;

    r = sdk_parse(path, norm, len, &d, why, why_len);
    if (r < 0) { free(norm); return SH_LOOK_OOM; }
    if (r == 0) { free(norm); return SH_LOOK_MISTAKE; }

    derive_node_type(path, out->node_type, sizeof out->node_type);
    copyz(out->icon, sizeof out->icon, DEFAULT_LOGIC_ICON);

    for (i = 1; i < d.root->count; i++) {
        const sdk_item *it = &d.root->items[i];
        char w[64];
        if (!it->count) continue;
        sdk_text(&it->atoms[0], w, sizeof w);
        if (sdk_is(&it->atoms[0], "label") || sdk_is(&it->atoms[0], "name")) {
            if (it->count != 2 || !parse_text_atom(&it->atoms[1], out->label, sizeof out->label)) {
                sdk_say(why, why_len, &d, it->line, "'label' needs one string.");
                goto mistake;
            }
        } else if (sdk_is(&it->atoms[0], "description")) {
            if (it->count != 2 || !parse_text_atom(&it->atoms[1], out->description, sizeof out->description)) {
                sdk_say(why, why_len, &d, it->line, "'description' needs one string.");
                goto mistake;
            }
        } else if (sdk_is(&it->atoms[0], "category")) {
            if (it->count != 2 || !parse_text_atom(&it->atoms[1], out->category, sizeof out->category)) {
                sdk_say(why, why_len, &d, it->line, "'category' needs one string or #str_ tag.");
                goto mistake;
            }
        } else if (sdk_is(&it->atoms[0], "icon")) {
            if (it->count != 2 || !parse_text_atom(&it->atoms[1], out->icon, sizeof out->icon)) {
                sdk_say(why, why_len, &d, it->line, "'icon' needs a material path.");
                goto mistake;
            }
        } else if (sdk_is(&it->atoms[0], "inputs")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_GROUP) {
                sdk_say(why, why_len, &d, it->line, "'inputs' needs a { ... } block.");
                goto mistake;
            }
            r = parse_pins_block(it->atoms[1].group, &out->inputs, &out->ninputs, "input", &d, why, why_len);
            if (r < 0) goto oom;
            if (r == 0) goto mistake;
        } else if (sdk_is(&it->atoms[0], "outputs")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_GROUP) {
                sdk_say(why, why_len, &d, it->line, "'outputs' needs a { ... } block.");
                goto mistake;
            }
            r = parse_pins_block(it->atoms[1].group, &out->outputs, &out->noutputs, "output", &d, why, why_len);
            if (r < 0) goto oom;
            if (r == 0) goto mistake;
        } else if (sdk_is(&it->atoms[0], "properties")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_GROUP) {
                sdk_say(why, why_len, &d, it->line, "'properties' needs a { ... } block.");
                goto mistake;
            }
            r = parse_properties_block(it->atoms[1].group, &out->props, &out->nprops, &d, why, why_len);
            if (r < 0) goto oom;
            if (r == 0) goto mistake;
        } else {
            const char *nearest = it->atoms[0].kind == SDK_A_WORD
                ? sdk_nearest(it->atoms[0].p, it->atoms[0].n, k_top_fields,
                              sizeof k_top_fields / sizeof k_top_fields[0])
                : NULL;
            if (nearest) sdk_say(why, why_len, &d, it->line, "'%s' is not a field of a logic_node; the nearest is '%s'.", w, nearest);
            else sdk_say(why, why_len, &d, it->line, "'%s' is not a field of a logic_node.", w);
            goto mistake;
        }
    }

    /* Defaults for omitted label / description / category */
    if (!out->label[0]) {
        const char *leaf = strrchr(out->node_type, '/');
        copyz(out->label, sizeof out->label, leaf ? leaf + 1 : out->node_type);
    }
    if (!out->description[0]) {
        snprintf(out->description, sizeof out->description, "Custom logic node (%s).", out->label);
    }
    if (!out->category[0]) {
        copyz(out->category, sizeof out->category, "Custom Logic");
    }

    short_hash_tag(out->node_type, hex8);
    snprintf(title_key, sizeof title_key, "sh_ln_%s_title", hex8);
    snprintf(desc_key,  sizeof desc_key,  "sh_ln_%s_desc",  hex8);
    if (!add_string(out, title_key, out->label)) goto oom;
    if (!add_string(out, desc_key, out->description)) goto oom;

    if (!_strnicmp(out->category, "#str_", 5)) {
        copyz(cat_tag, sizeof cat_tag, out->category);
    } else {
        snprintf(cat_key, sizeof cat_key, "sh_ln_%s_cat", hex8);
        snprintf(cat_tag, sizeof cat_tag, "#str_%s", cat_key);
        if (!add_string(out, cat_key, out->category)) goto oom;
    }

    /* Emit and optionally register every input pin entityDef + sedef */
    for (i = 0; i < out->ninputs; i++) {
        sh_ln_pin *pin = &out->inputs[i];
        char desc_text[256];
        snprintf(pin->str_key,  sizeof pin->str_key,  "sh_ln_%s_in_%s",      hex8, pin->name);
        snprintf(pin->desc_key, sizeof pin->desc_key, "sh_ln_%s_in_%s_desc", hex8, pin->name);
        snprintf(desc_text, sizeof desc_text, "Triggers the '%s' input on %s.", pin->label, out->label);
        if (!add_string(out, pin->str_key, pin->label)) goto oom;
        if (!add_string(out, pin->desc_key, desc_text)) goto oom;

        pin->def_text = build_pin_entitydef("snapmaps/action/logic/fire", out->node_type, pin->name, "in");
        if (!pin->def_text) goto oom;
        if (register_decls) {
            const char *rn = sh_modprog_register_decl("entityDef", pin->def_text);
            if (!rn) goto oom;
            copyz(pin->def_name, sizeof pin->def_name, rn);
            reg_add_pin(pin->def_name, out->node_type, pin->name, 0);
            if (needs) sdk_printf(&nb, "entityDef %s\n", pin->def_name);
        } else {
            snprintf(pin->def_name, sizeof pin->def_name, "%s/in/%s", out->node_type, pin->name);
            if (needs) sdk_printf(&nb, "provides entityDef %s\n", pin->def_name);
        }

        pin->sedef_text = build_input_sedef(pin);
        if (!pin->sedef_text) goto oom;
        if (register_decls) {
            const char *rn = sh_modprog_register_decl("snapEditorEntityDef", pin->sedef_text);
            if (!rn) goto oom;
            copyz(pin->sedef_name, sizeof pin->sedef_name, rn);
            if (needs) sdk_printf(&nb, "snapEditorEntityDef %s\n", pin->sedef_name);
        } else {
            snprintf(pin->sedef_name, sizeof pin->sedef_name, "%s/in/%s", out->node_type, pin->name);
        }
    }

    /* Emit and optionally register every output pin entityDef + sedef */
    for (i = 0; i < out->noutputs; i++) {
        sh_ln_pin *pin = &out->outputs[i];
        char desc_text[256];
        snprintf(pin->str_key,  sizeof pin->str_key,  "sh_ln_%s_out_%s",      hex8, pin->name);
        snprintf(pin->desc_key, sizeof pin->desc_key, "sh_ln_%s_out_%s_desc", hex8, pin->name);
        snprintf(desc_text, sizeof desc_text, "Fires when %s raises '%s'.", out->label, pin->label);
        if (!add_string(out, pin->str_key, pin->label)) goto oom;
        if (!add_string(out, pin->desc_key, desc_text)) goto oom;

        pin->def_text = build_pin_entitydef("snapmaps/listener/logic/logic_fired", out->node_type, pin->name, "out");
        if (!pin->def_text) goto oom;
        if (register_decls) {
            const char *rn = sh_modprog_register_decl("entityDef", pin->def_text);
            if (!rn) goto oom;
            copyz(pin->def_name, sizeof pin->def_name, rn);
            reg_add_pin(pin->def_name, out->node_type, pin->name, 1);
            if (needs) sdk_printf(&nb, "entityDef %s\n", pin->def_name);
        } else {
            snprintf(pin->def_name, sizeof pin->def_name, "%s/out/%s", out->node_type, pin->name);
            if (needs) sdk_printf(&nb, "provides entityDef %s\n", pin->def_name);
        }

        pin->sedef_text = build_output_sedef(pin);
        if (!pin->sedef_text) goto oom;
        if (register_decls) {
            const char *rn = sh_modprog_register_decl("snapEditorEntityDef", pin->sedef_text);
            if (!rn) goto oom;
            copyz(pin->sedef_name, sizeof pin->sedef_name, rn);
            if (needs) sdk_printf(&nb, "snapEditorEntityDef %s\n", pin->sedef_name);
        } else {
            snprintf(pin->sedef_name, sizeof pin->sedef_name, "%s/out/%s", out->node_type, pin->name);
        }
    }

    /* Emit node entityDef + Toybox row sedef + JSON schema */
    out->entity_def_text = build_node_entitydef(out, &out->entity_def_len);
    if (!out->entity_def_text) goto oom;

    out->row_sedef_text = build_row_sedef(out, title_key, desc_key, cat_tag);
    if (!out->row_sedef_text) goto oom;
    if (register_decls) {
        const char *rn = sh_modprog_register_decl("snapEditorEntityDef", out->row_sedef_text);
        if (!rn) goto oom;
        copyz(out->row_sedef_name, sizeof out->row_sedef_name, rn);
        if (needs) sdk_printf(&nb, "snapEditorEntityDef %s\n", out->row_sedef_name);
    } else {
        copyz(out->row_sedef_name, sizeof out->row_sedef_name, out->node_type);
        if (needs) sdk_printf(&nb, "provides snapeditorentitydef %s\n", out->row_sedef_name);
    }

    out->schema_json = build_schema_json(out);
    if (!out->schema_json) goto oom;
    if (register_decls) {
        reg_set_schema(out->node_type, out->schema_json);
    }

    if (nb.oom) goto oom;
    if (needs && nb.n) *needs = nb.p;
    else free(nb.p);

    sdk_doc_free(&d);
    free(norm);
    return SH_LOOK_CHANGED;

mistake:
    free(nb.p);
    sh_sdk_logic_node_free(out);
    sdk_doc_free(&d);
    free(norm);
    return SH_LOOK_MISTAKE;

oom:
    free(nb.p);
    sh_sdk_logic_node_free(out);
    sdk_doc_free(&d);
    free(norm);
    return SH_LOOK_OOM;
}

void sh_sdk_logic_node_register_runtime(const sh_logic_node_result *res)
{
    size_t i;
    if (!res || !res->node_type[0]) return;
    for (i = 0; i < res->ninputs; i++) {
        if (res->inputs[i].def_name[0])
            reg_add_pin(res->inputs[i].def_name, res->node_type, res->inputs[i].name, 0);
    }
    for (i = 0; i < res->noutputs; i++) {
        if (res->outputs[i].def_name[0])
            reg_add_pin(res->outputs[i].def_name, res->node_type, res->outputs[i].name, 1);
    }
    if (res->schema_json && res->schema_json[0])
        reg_set_schema(res->node_type, res->schema_json);
}

int sh_sdk_logic_node_compile(const char *path, const char *text, size_t len, char **out, size_t *out_len,
                              char *why, size_t why_len, char **needs)
{
    sh_logic_node_result res;
    int r;
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    /* Toybox row and pin decls are synthesized once at serve time by sh_sdk_entity_rows under
     * canonical mods/<salt>/... names; do not also register hashed snapmapplus/sdk/ copies here. */
    r = sh_sdk_logic_node_build(path, text, len, 0, &res, why, why_len, needs);
    if (r != SH_LOOK_CHANGED) {
        sh_sdk_logic_node_free(&res);
        return r;
    }
    sh_sdk_logic_node_register_runtime(&res);
    if (out) {
        *out = res.entity_def_text;
        res.entity_def_text = NULL;
    }
    if (out_len) *out_len = res.entity_def_len;
    sh_sdk_logic_node_free(&res);
    return SH_LOOK_CHANGED;
}
