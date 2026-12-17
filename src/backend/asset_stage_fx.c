/* Asset Workbench stage "fx" (Track 4): FX, particle, ribbon, flare and electric-bolt decls as structured JSON
 * for the Workbench's timeline and simulators, and a small decoded sprite for a particle, ribbon, flare or
 * bolt material.
 *
 * Actions (asset_inspect.h, STAGE_CONTRACT.md):
 *   parse   {}                        -> {kind, record identity, inherit, ...per kind, assets, materials, sprite?}
 *   sprite  {material, size 16..512}  -> {material, image, program, blend, width, height, w, h, rgba (base64)}
 *
 * The decls are DOOM 2016's text form (`key = value;`, `key = { ... }`, `item[n] = { ... }`, an optional
 * top-level `inherit = "parent";`). The decl writer leaves out a field that holds its reset value, so a field
 * missing from the text is reported with the value the engine's reset gives it in build 13954591: fx action
 * duration 2 s, colour and size 1, fades 0; particle stage baseColor 1, brightness 1, fadeColor 0, fade in
 * 0.1 and fade out 0.25 of the life, size 4 units growing over the life (PARAMETRIC_EVAL), aspect 1, life
 * 1.5 s, 100 particles, endless cycles, speed integrated over the life (PARAMETRIC_INTEGRATE), a 90 degree
 * cone and a box distribution. Fields with no known reset (spawnBunching, ribbon and bolt fields) take what
 * the stock decls imply: spawnBunching 1, colours 1, other numbers 0.
 *
 * Runs on the asset worker thread; reads installed archives only; every allocation is bounded and freed. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "asset_inspect.h"
#include "bcn.h"
#include "vt_channel.h"

/* ---- Decl tree ---- */

#define FXD_MAX_NODES   (1 << 19)      /* a 4 MiB decl at worst; the largest stock fx is 81 KB */
#define FXD_MAX_DEPTH   40
#define FXD_CHAIN       4              /* the decl and at most three inherited parents */
#define FX_MAX_ITEMS    512            /* fx actions or particle stages reported */
#define FX_MAX_MATS     32             /* distinct materials described per decl */
#define FX_MAX_ASSETS   256            /* distinct referenced assets */
#define FX_MAX_PARAMS   40             /* flattened parameter leaves per fx action */
#define FX_SPRITE_DEF   64
#define FX_SPRITE_MIN   16
#define FX_SPRITE_MAX   512
#define FX_MAT_READ_MAX (256u * 1024u)
#define FX_IMG_READ_MAX (32u * 1024u * 1024u)

typedef struct fxd_node {
    const char *key;  unsigned klen;   /* the key without its [n] */
    int         index;                 /* n of key[n], else -1 */
    const char *val;  unsigned vlen;   /* a leaf's value (quotes removed) */
    int         block;                 /* 1 for key = { ... } */
    int         child, last, next;     /* first child, last child, next sibling (-1 none) */
} fxd_node;

typedef struct fxd_tree {
    fxd_node *n;
    int       count, cap;
    int       oom;
} fxd_tree;

static int fxd_add(fxd_tree *t, int parent)
{
    if (t->count >= t->cap) {
        int cap = t->cap ? t->cap * 2 : 256;
        if (cap > FXD_MAX_NODES) cap = FXD_MAX_NODES;
        if (t->count >= cap) { t->oom = 1; return -1; }
        fxd_node *p = (fxd_node *)realloc(t->n, (size_t)cap * sizeof *p);
        if (!p) { t->oom = 1; return -1; }
        t->n = p;
        t->cap = cap;
    }
    int id = t->count++;
    fxd_node *nd = &t->n[id];
    memset(nd, 0, sizeof *nd);
    nd->index = -1;
    nd->child = nd->last = nd->next = -1;
    if (parent >= 0) {
        fxd_node *pa = &t->n[parent];
        if (pa->last >= 0) t->n[pa->last].next = id; else pa->child = id;
        pa->last = id;
    }
    return id;
}

enum { TK_END, TK_LB, TK_RB, TK_EQ, TK_SEMI, TK_STR, TK_WORD };

typedef struct { const char *p, *e; } fxd_lex;

static int fxd_next(fxd_lex *lx, const char **s, unsigned *n)
{
    for (;;) {
        while (lx->p < lx->e && ((unsigned char)*lx->p <= ' ' || *lx->p == ',')) lx->p++;
        if (lx->e - lx->p >= 2 && lx->p[0] == '/' && lx->p[1] == '/') {
            while (lx->p < lx->e && *lx->p != '\n') lx->p++;
            continue;
        }
        if (lx->e - lx->p >= 2 && lx->p[0] == '/' && lx->p[1] == '*') {
            lx->p += 2;
            while (lx->e - lx->p >= 2 && !(lx->p[0] == '*' && lx->p[1] == '/')) lx->p++;
            lx->p = lx->e - lx->p >= 2 ? lx->p + 2 : lx->e;
            continue;
        }
        break;
    }
    if (lx->p >= lx->e) return TK_END;
    char c = *lx->p;
    *s = lx->p; *n = 1;
    if (c == '{') { lx->p++; return TK_LB; }
    if (c == '}') { lx->p++; return TK_RB; }
    if (c == '=') { lx->p++; return TK_EQ; }
    if (c == ';') { lx->p++; return TK_SEMI; }
    if (c == '"') {
        const char *b = ++lx->p;
        while (lx->p < lx->e && *lx->p != '"') {
            if (*lx->p == '\\' && lx->e - lx->p >= 2) lx->p++;
            lx->p++;
        }
        *s = b; *n = (unsigned)(lx->p - b);
        if (lx->p < lx->e) lx->p++;
        return TK_STR;
    }
    const char *b = lx->p;
    while (lx->p < lx->e && (unsigned char)*lx->p > ' ' && *lx->p != '{' && *lx->p != '}' && *lx->p != '='
           && *lx->p != ';' && *lx->p != '"' && *lx->p != ',') lx->p++;
    *s = b; *n = (unsigned)(lx->p - b);
    return TK_WORD;
}

static void fxd_key(fxd_node *nd, const char *s, unsigned n)
{
    nd->key = s; nd->klen = n;
    if (n >= 3 && s[n - 1] == ']') {
        unsigned open = n - 1;
        while (open > 0 && s[open] != '[') open--;
        if (s[open] == '[' && open > 0 && open + 1 < n - 1) {
            int v = 0, ok = 1;
            for (unsigned i = open + 1; i < n - 1; i++) {
                if (s[i] < '0' || s[i] > '9' || v > 100000000) { ok = 0; break; }
                v = v * 10 + (s[i] - '0');
            }
            if (ok) { nd->klen = open; nd->index = v; }
        }
    }
}

/* Parses entries until the closing brace (or the end at depth 0). Lenient: `key value` without `=`, a
 * missing `;`, and an anonymous `{` are accepted, as the decl reader does. */
static void fxd_block(fxd_tree *t, fxd_lex *lx, int parent, int depth)
{
    const char *s; unsigned n;
    for (;;) {
        if (t->oom) return;
        int tk = fxd_next(lx, &s, &n);
        if (tk == TK_END || tk == TK_RB) return;
        if (tk == TK_SEMI || tk == TK_EQ) continue;
        if (tk == TK_LB) {
            int id = fxd_add(t, parent);
            if (id < 0) return;
            t->n[id].block = 1;
            if (depth < FXD_MAX_DEPTH) fxd_block(t, lx, id, depth + 1);
            continue;
        }
        /* a key */
        int id = fxd_add(t, parent);
        if (id < 0) return;
        fxd_key(&t->n[id], s, n);
        fxd_lex save = *lx;
        const char *vs; unsigned vn;
        int v = fxd_next(lx, &vs, &vn);
        if (v == TK_EQ) { save = *lx; v = fxd_next(lx, &vs, &vn); }
        if (v == TK_LB) {
            t->n[id].block = 1;
            if (depth < FXD_MAX_DEPTH) fxd_block(t, lx, id, depth + 1);
        } else if (v == TK_STR || v == TK_WORD) {
            t->n[id].val = vs; t->n[id].vlen = vn;
        } else {
            *lx = save;      /* a bare key: leave the brace or semicolon for the loop */
        }
    }
}

/* Parses text into the tree under a fresh root and returns the decl's top block (the first anonymous
 * block, or the root when the text has none). */
static int fxd_parse(fxd_tree *t, const char *text, size_t len)
{
    fxd_lex lx = { text, text + len };
    int root = fxd_add(t, -1);
    if (root < 0) return -1;
    t->n[root].block = 1;
    fxd_block(t, &lx, root, 0);
    for (int c = t->n[root].child; c >= 0; c = t->n[c].next)
        if (t->n[c].block && t->n[c].klen == 0 && !t->n[c].key) return c;
    return root;
}

static int fxd_keyis(const fxd_node *nd, const char *key)
{
    size_t n = strlen(key);
    return nd->key && nd->klen == n && _strnicmp(nd->key, key, n) == 0;
}

static int fxd_child(const fxd_tree *t, int node, const char *key, int index)
{
    if (node < 0) return -1;
    for (int c = t->n[node].child; c >= 0; c = t->n[c].next)
        if (t->n[c].index == index && fxd_keyis(&t->n[c], key)) return c;
    return -1;
}

/* A view is one node per level of the inherit chain: the decl's own first, then its parents'. */
typedef struct { int n[FXD_CHAIN]; } fxv;

static fxv fxv_none(void) { fxv v; for (int i = 0; i < FXD_CHAIN; i++) v.n[i] = -1; return v; }
static int fxv_ok(fxv v) { for (int i = 0; i < FXD_CHAIN; i++) if (v.n[i] >= 0) return 1; return 0; }

static fxv fxv_child(const fxd_tree *t, fxv v, const char *key, int index)
{
    fxv r;
    for (int i = 0; i < FXD_CHAIN; i++) r.n[i] = fxd_child(t, v.n[i], key, index);
    return r;
}

/* `a/b[2]/c` from v. */
static fxv fxv_at(const fxd_tree *t, fxv v, const char *path)
{
    char seg[64];
    while (*path && fxv_ok(v)) {
        const char *slash = strchr(path, '/');
        size_t n = slash ? (size_t)(slash - path) : strlen(path);
        if (n >= sizeof seg) return fxv_none();
        memcpy(seg, path, n); seg[n] = 0;
        int index = -1;
        char *br = strchr(seg, '[');
        if (br) { index = atoi(br + 1); *br = 0; }
        v = fxv_child(t, v, seg, index);
        path += n + (slash ? 1 : 0);
    }
    return v;
}

/* The first level that has the node as a leaf. */
static const fxd_node *fxv_leaf(const fxd_tree *t, fxv v)
{
    for (int i = 0; i < FXD_CHAIN; i++)
        if (v.n[i] >= 0 && !t->n[v.n[i]].block) return &t->n[v.n[i]];
    return NULL;
}

static int fxd_num(const fxd_node *nd, double *out)
{
    char b[64];
    if (!nd || !nd->val || !nd->vlen || nd->vlen >= sizeof b) return 0;
    memcpy(b, nd->val, nd->vlen); b[nd->vlen] = 0;
    char *end = NULL;
    double d = strtod(b, &end);
    if (end == b) {
        if (_stricmp(b, "true") == 0) d = 1;
        else if (_stricmp(b, "false") == 0) d = 0;
        else return 0;
    }
    if (!isfinite(d)) return 0;
    *out = d;
    return 1;
}

static double fxv_num(const fxd_tree *t, fxv v, const char *path, double def)
{
    double d;
    return fxd_num(fxv_leaf(t, fxv_at(t, v, path)), &d) ? d : def;
}

static int fxv_has(const fxd_tree *t, fxv v, const char *path) { return fxv_ok(fxv_at(t, v, path)); }

static int fxv_bool(const fxd_tree *t, fxv v, const char *path, int def)
{
    const fxd_node *nd = fxv_leaf(t, fxv_at(t, v, path));
    if (!nd || !nd->val) return def;
    if (nd->vlen == 4 && _strnicmp(nd->val, "true", 4) == 0) return 1;
    if (nd->vlen == 5 && _strnicmp(nd->val, "false", 5) == 0) return 0;
    double d;
    return fxd_num(nd, &d) ? d != 0 : def;
}

/* A leaf string (empty when absent). */
static int fxv_str(const fxd_tree *t, fxv v, const char *path, char *out, size_t cap)
{
    const fxd_node *nd = fxv_leaf(t, fxv_at(t, v, path));
    out[0] = 0;
    if (!nd || !nd->val || !cap) return 0;
    size_t n = nd->vlen < cap - 1 ? nd->vlen : cap - 1;
    memcpy(out, nd->val, n); out[n] = 0;
    return 1;
}

/* The array length of `num` in an item list, or the highest item index + 1 when `num` is missing. */
static int fxv_count(const fxd_tree *t, fxv list, const char *key)
{
    double d;
    const fxd_node *nd = fxv_leaf(t, fxv_child(t, list, "num", -1));
    int n = fxd_num(nd, &d) && d > 0 ? (int)d : 0;
    for (int i = 0; i < FXD_CHAIN; i++) {
        if (list.n[i] < 0) continue;
        for (int c = t->n[list.n[i]].child; c >= 0; c = t->n[c].next)
            if (t->n[c].index >= n && fxd_keyis(&t->n[c], key)) n = t->n[c].index + 1;
    }
    return n > FX_MAX_ITEMS ? FX_MAX_ITEMS : n;
}

/* ---- JSON ---- */

static void jnum(sh_text_buf *o, double v)
{
    char b[48];
    if (!isfinite(v)) v = 0;
    if (v == 0) v = 0;          /* no -0 */
    _snprintf_s(b, sizeof b, _TRUNCATE, "%.6g", v);
    sh_text_append_str(o, b);
}

static void jkey(sh_text_buf *o, const char *k, int comma) { sh_asset_json_key(o, k, comma); }
static void jstr(sh_text_buf *o, const char *s) { sh_asset_json_string(o, s); }
static void jstrn(sh_text_buf *o, const char *s, size_t n) { sh_json_append_quoted(o, s ? s : "", s ? n : 0); }
static void jbool(sh_text_buf *o, int b) { sh_text_append_str(o, b ? "true" : "false"); }
static void jkv_num(sh_text_buf *o, const char *k, double v) { jkey(o, k, 1); jnum(o, v); }
static void jkv_str(sh_text_buf *o, const char *k, const char *s) { jkey(o, k, 1); jstr(o, s); }
static void jkv_bool(sh_text_buf *o, const char *k, int b) { jkey(o, k, 1); jbool(o, b); }

/* An {x,y,z,w} or {r,g,b,a} colour with a default per channel. */
static void j_color(sh_text_buf *o, const fxd_tree *t, fxv v, double def)
{
    static const char *xyzw[4] = { "x", "y", "z", "w" }, *rgba[4] = { "r", "g", "b", "a" };
    sh_text_append(o, "[", 1);
    for (int i = 0; i < 4; i++) {
        if (i) sh_text_append(o, ",", 1);
        double d = fxv_num(t, v, xyzw[i], def);
        jnum(o, fxv_has(t, v, xyzw[i]) ? d : fxv_num(t, v, rgba[i], def));
    }
    sh_text_append(o, "]", 1);
}

static void j_vec3(sh_text_buf *o, const fxd_tree *t, fxv v, double def)
{
    sh_text_append(o, "[", 1);
    jnum(o, fxv_num(t, v, "x", def)); sh_text_append(o, ",", 1);
    jnum(o, fxv_num(t, v, "y", def)); sh_text_append(o, ",", 1);
    jnum(o, fxv_num(t, v, "z", def));
    sh_text_append(o, "]", 1);
}

/* calcType -> the short names the page evaluates (asset_stage_fx.js parmAt). */
static const char *calc_short(const char *c, const char *def)
{
    if (!c || !c[0]) return def;
    if (strstr(c, "INTEGRATE_MINMAX")) return "minmax";
    if (strstr(c, "INTEGRATE")) return "integrate";
    if (strstr(c, "EVAL")) return "eval";
    if (strstr(c, "CURVE")) return "curve";
    if (strstr(c, "MINMAX")) return "generic";
    return "generic";
}

/* One particle parm: {val0, val1, variance, calc, table}. A field the text leaves out keeps the reset. */
static void j_parm(sh_text_buf *o, const fxd_tree *t, fxv v, double d0, double d1, const char *calc)
{
    char c[64];
    fxv_str(t, v, "calcType", c, sizeof c);
    sh_text_append(o, "{", 1);
    jkey(o, "val0", 0); jnum(o, fxv_num(t, v, "val0", d0));
    jkv_num(o, "val1", fxv_num(t, v, "val1", d1));
    jkv_num(o, "variance", fxv_num(t, v, "variance", 0));
    jkv_str(o, "calc", calc_short(c, calc));
    jkv_num(o, "table", fxv_num(t, v, "tableIdx", -1));
    sh_text_append(o, "}", 1);
}

/* ---- Referenced assets ---- */

/* Decl keys that name another asset, and the Assets tab type that lists it. */
static const struct { const char *key; const char *type; } g_refkeys[] = {
    { "declPrt", "particle" },      { "sound", "sound" },            { "stopSound", "sound" },
    { "lightMtr", "light" },        { "declRibbon", "ribbon" },      { "declFlare", "flare" },
    { "decalMtr", "material" },     { "modelName", "model" },        { "customMaterial", "material" },
    { "overlay", "material" },      { "declEnv", "env" },            { "advancedShakeDecl", "screenShake" },
    { "viewShakeDecl", "screenShake" }, { "triggerDef", "entityDef" }, { "damageDecl", "damage" },
    { "intensityTable", "table" },  { "offsetTableX", "table" },     { "offsetTableY", "table" },
    { "offsetTableZ", "table" },    { "rotateTableYaw", "table" },   { "rotateTablePitch", "table" },
    { "rotateTableRoll", "table" }, { "sizeTable", "table" },        { "customTable1", "table" },
    { "colorTable", "table" },      { "jitterTable", "table" },      { "jitterFalloffTable", "table" },
    { "material", "material" },     { "mtr", "material" },           { "staticData", "model" },
    { NULL, NULL }
};

static const char *ref_type(const fxd_node *nd)
{
    for (int i = 0; g_refkeys[i].key; i++)
        if (fxd_keyis(nd, g_refkeys[i].key)) return g_refkeys[i].type;
    return NULL;
}

typedef struct { char type[16]; char key[24]; char path[256]; int count; } fx_asset;
typedef struct { fx_asset *a; int n; } fx_assets;

static int assets_add(fx_assets *as, const char *type, const char *key, size_t klen, const char *path, size_t plen)
{
    if (!plen || plen >= sizeof as->a[0].path || path[0] == '_') return -1;
    for (int i = 0; i < as->n; i++)
        if (strcmp(as->a[i].type, type) == 0 && strlen(as->a[i].path) == plen
            && _strnicmp(as->a[i].path, path, plen) == 0) { as->a[i].count++; return i; }
    if (as->n >= FX_MAX_ASSETS) return -1;
    fx_asset *e = &as->a[as->n];
    strncpy_s(e->type, sizeof e->type, type, _TRUNCATE);
    if (klen >= sizeof e->key) klen = sizeof e->key - 1;
    memcpy(e->key, key, klen); e->key[klen] = 0;
    memcpy(e->path, path, plen); e->path[plen] = 0;
    e->count = 1;
    return as->n++;
}

static void j_assets(sh_text_buf *o, const fx_assets *as)
{
    jkey(o, "assets", 1);
    sh_text_append(o, "[", 1);
    for (int i = 0; i < as->n; i++) {
        if (i) sh_text_append(o, ",", 1);
        sh_text_append(o, "{", 1);
        jkey(o, "type", 0); jstr(o, as->a[i].type);
        jkv_str(o, "path", as->a[i].path);
        jkv_str(o, "key", as->a[i].key);
        jkv_num(o, "count", as->a[i].count);
        sh_text_append(o, "}", 1);
    }
    sh_text_append(o, "]", 1);
}

/* ---- Materials: program, blend and the image a sprite decodes ---- */

typedef struct {
    char name[256];
    char program[64];
    char image[256];
    char pages_stem[256];
    double tiling[4], tint[4], factor;
    char mask[256];
    int  image_kind;     /* SH_ASSET_IMAGE or SH_ASSET_LIGHTATLAS */
    int  is_vt;          /* decoded via vt_channel.h instead of a .bimage record */
    int  found;          /* the material decl exists */
    int  has_image;      /* its image key names an indexed image or readable VT */
    const char *blend;   /* "add", "alpha" or "distort" */
} fx_mat;

/* Image keys a material names, albedo-like first (imgpreview's order), then light falloff/projection. */
static const char *const g_mapkeys[] = { "texturemap", "transmap", "transsortmap", "transatlasmap",
    "virtualtransmap", "basecolormap", "albedomap", "diffusemap", "colormap", "sparediffusemap",
    "lightprojectmap", "lightfalloffmap", NULL };

static const char *blend_of(const char *program)
{
    char low[64];
    size_t n = strlen(program);
    if (n >= sizeof low) n = sizeof low - 1;
    for (size_t i = 0; i < n; i++) low[i] = (char)((program[i] >= 'A' && program[i] <= 'Z') ? program[i] + 32 : program[i]);
    low[n] = 0;
    if (strstr(low, "distort")) return "distort";
    if (strstr(low, "add")) return "add";
    if (strstr(low, "electrical") || strstr(low, "lensflare") || strstr(low, "laser")) return "add";
    return "alpha";
}

/* Normalizes a map value: strips leading sampler words ("borderClamp uncompressed x"), quotes,
 * trailing ';', and converts '\' to '/'. Empty for built-ins ("_black", "_transsortimageatlas"). */
static void fx_map_name(const char *value, char *out, size_t cap)
{
    char tmp[256];
    size_t n = 0;
    const char *last = value;
    for (const char *p = value; *p; ++p)
        if ((*p == ' ' || *p == '\t') && p[1] && p[1] != ' ' && p[1] != '\t') last = p + 1;
    for (const char *p = last; *p && n + 1 < sizeof tmp; ++p) {
        if (*p == '"' || *p == ';') continue;
        tmp[n++] = *p == '\\' ? '/' : *p;
    }
    tmp[n] = 0;
    if (!tmp[0] || tmp[0] == '_' || tmp[0] == '{') tmp[0] = 0;
    strncpy_s(out, cap, tmp, _TRUNCATE);
}

static void fx_pages_stem(const char *value, char *out, size_t cap)
{
    char tmp[256];
    fx_map_name(value, tmp, sizeof tmp);
    const char *p = tmp;
    if (_strnicmp(p, "virtualtextures/", 16) == 0) p += 16;
    size_t n = strlen(p);
    if (n > 6 && _stricmp(p + n - 6, ".pages") == 0) n -= 6;
    if (n >= cap) n = cap ? cap - 1 : 0;
    if (cap) { memcpy(out, p, n); out[n] = 0; }
}

static int lookup_image_kind(int kind_flags, const char *name, sh_imgpreview_record *rec)
{
    char alt[256];
    if (!name[0]) return 0;
    if (sh_imgpreview_lookup(kind_flags, name, rec)) return 1;
    size_t n = strlen(name);
    if (n > 4 && n < sizeof alt && _stricmp(name + n - 4, ".tga") == 0) {
        memcpy(alt, name, n - 4); alt[n - 4] = 0;
        if (sh_imgpreview_lookup(kind_flags, alt, rec)) return 1;
    } else if (n + 4 < sizeof alt) {
        _snprintf_s(alt, sizeof alt, _TRUNCATE, "%s.tga", name);
        if (sh_imgpreview_lookup(kind_flags, alt, rec)) return 1;
    }
    return 0;
}

/* An indexed image (including transsortatlas and file/*.bimage) or lightatlas for a map value. */
static int image_resolve(int flags, const char *value, char *out, size_t cap, int *out_kind)
{
    sh_imgpreview_record rec;
    char clean[256];
    fx_map_name(value, clean, sizeof clean);
    if (!clean[0]) return 0;
    if (lookup_image_kind(SH_ASSET_IMAGE | flags, clean, &rec)) {
        strncpy_s(out, cap, rec.name, _TRUNCATE);
        if (out_kind) *out_kind = SH_ASSET_IMAGE;
        return 1;
    }
    if (lookup_image_kind(SH_ASSET_LIGHTATLAS | flags, clean, &rec)) {
        strncpy_s(out, cap, rec.name, _TRUNCATE);
        if (out_kind) *out_kind = SH_ASSET_LIGHTATLAS;
        return 1;
    }
    return 0;
}

static void material_probe_vt(fx_mat *m)
{
    sh_vt_channel_info vti;
    if (m->has_image) return;
    if (sh_vt_channel_read(m->name, m->pages_stem[0] ? m->pages_stem : NULL,
                           SH_VT_PLANE_ALBEDO, 0, NULL, NULL, NULL, &vti) && vti.available) {
        m->has_image = 1;
        m->is_vt = 1;
        if (!m->image[0])
            strncpy_s(m->image, sizeof m->image, m->pages_stem[0] ? m->pages_stem : m->name, _TRUNCATE);
    }
}

/* Reads a compiled material decl (`key<ws>value` per line) for its stage program, image or VT page. */
static void material_describe(int flags, const char *name, fx_mat *m)
{
    memset(m, 0, sizeof *m);
    strncpy_s(m->name, sizeof m->name, name, _TRUNCATE);
    m->blend = "alpha";
    m->tiling[0] = m->tiling[1] = m->factor = 1;
    for (int c = 0; c < 4; ++c) m->tint[c] = 1;
    unsigned char *bytes = NULL;
    size_t len = 0;
    if (sh_imgpreview_read_record(SH_ASSET_MATERIAL | flags, name, FX_MAT_READ_MAX, NULL, &bytes, &len)
        != SH_IMGPREVIEW_READ_OK) {
        /* A direct image name (a flare or ribbon may name one) or atlas-only VT material still has a sprite. */
        m->has_image = image_resolve(flags, name, m->image, sizeof m->image, &m->image_kind);
        material_probe_vt(m);
        return;
    }
    m->found = 1;
    int best = 1000;
    size_t i = 0;
    while (i < len) {
        size_t s = i;
        while (i < len && bytes[i] != '\n') ++i;
        size_t e = i;
        if (i < len) ++i;
        while (s < e && (bytes[s] == ' ' || bytes[s] == '\t')) ++s;
        while (e > s && (bytes[e - 1] == '\r' || bytes[e - 1] == ' ' || bytes[e - 1] == '\t')) --e;
        if (e <= s || bytes[s] == '{' || bytes[s] == '}' || (e - s >= 2 && bytes[s] == '/' && bytes[s + 1] == '/')) continue;
        size_t k = s;
        while (k < e && bytes[k] != ' ' && bytes[k] != '\t' && bytes[k] != '=') ++k;
        size_t v = k;
        while (v < e && (bytes[v] == ' ' || bytes[v] == '\t' || bytes[v] == '=')) ++v;
        if (k == s || v >= e) continue;
        size_t klen = k - s;
        char key[64];
        if (klen >= sizeof key) continue;
        for (size_t c = 0; c < klen; ++c) {
            char ch = (char)bytes[s + c];
            key[c] = (ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch;
        }
        key[klen] = 0;
        char raw[256];
        size_t vlen = e - v;
        if (vlen >= sizeof raw) vlen = sizeof raw - 1;
        memcpy(raw, bytes + v, vlen); raw[vlen] = 0;
        if ((!strcmp(key, "stageprogram") && !m->program[0]) || !strcmp(key, "blendprogram")) {
            char clean[64];
            size_t cn = 0;
            for (const char *p = raw; *p && *p != ' ' && *p != '\t' && *p != ';' && cn + 1 < sizeof clean; ++p)
                if (*p != '"') clean[cn++] = *p;
            clean[cn] = 0;
            /* The blend pass can consume displacement even when the stage is named liquidblend. */
            if (!strcmp(key, "blendprogram")) {
                if (!strcmp(blend_of(clean), "distort")) m->blend = "distort";
            } else strncpy_s(m->program, sizeof m->program, clean, _TRUNCATE);
            continue;
        }
        if (!strcmp(key, "tiling") || !strcmp(key, "color2")) {
            double v[4];
            if (sscanf_s(raw, " { %lf , %lf , %lf , %lf", v, v + 1, v + 2, v + 3) == 4)
                memcpy(!strcmp(key, "tiling") ? m->tiling : m->tint, v, sizeof v);
            continue;
        }
        if (!strcmp(key, "factor")) {
            double scale;
            if (sscanf_s(raw, "%lf", &scale) == 1) m->factor = scale;
            continue;
        }
        if (!strcmp(key, "ribbonmask")) {
            fx_map_name(raw, m->mask, sizeof m->mask);
            continue;
        }
        if (strcmp(key, "landpagefile") == 0 && !m->pages_stem[0]) {
            fx_pages_stem(raw, m->pages_stem, sizeof m->pages_stem);
            continue;
        }
        if (klen < 4 || strcmp(key + klen - 3, "map") != 0) continue;
        char clean[256];
        fx_map_name(raw, clean, sizeof clean);
        if (!clean[0]) continue;
        int rank = 500;
        for (int idx = 0; g_mapkeys[idx]; idx++) if (strcmp(key, g_mapkeys[idx]) == 0) { rank = idx; break; }
        if (rank >= best) continue;
        char img[256];
        int kind = 0;
        /* The .tga can be a separate opaque image at the same stem. An atlas
         * sampler needs the cooked luminance/alpha record for this material. */
        int resolved = 0;
        if (!strcmp(key, "transsortmap") || !strcmp(key, "transatlasmap")) {
            size_t n = strlen(clean);
            char stem[256];
            strcpy_s(stem, sizeof stem, clean);
            if (n > 4 && !_stricmp(stem + n - 4, ".tga")) stem[n - 4] = 0;
            sh_imgpreview_record rec;
            if (sh_imgpreview_lookup(SH_ASSET_IMAGE | flags, stem, &rec) && rec.type && !_stricmp(rec.type, "transsortatlas")) {
                strncpy_s(img, sizeof img, rec.name, _TRUNCATE);
                kind = SH_ASSET_IMAGE;
                resolved = 1;
            }
        }
        if (resolved || image_resolve(flags, raw, img, sizeof img, &kind)) {
            best = rank;
            strncpy_s(m->image, sizeof m->image, img, _TRUNCATE);
            m->image_kind = kind;
            m->has_image = 1;
        } else if (!m->image[0]) {
            strncpy_s(m->image, sizeof m->image, clean, _TRUNCATE);   /* named, but packed where we cannot read */
        }
    }
    material_probe_vt(m);
    if (strcmp(m->blend, "distort")) m->blend = blend_of(m->program);
    free(bytes);
}

typedef struct { fx_mat *m; int n; } fx_mats;

static const fx_mat *mats_add(fx_mats *ms, int flags, const char *name)
{
    if (!name || !name[0] || name[0] == '_') return NULL;
    for (int i = 0; i < ms->n; i++) if (_stricmp(ms->m[i].name, name) == 0) return &ms->m[i];
    if (ms->n >= FX_MAX_MATS) return NULL;
    material_describe(flags, name, &ms->m[ms->n]);
    return &ms->m[ms->n++];
}

static void j_mats(sh_text_buf *o, const fx_mats *ms)
{
    jkey(o, "materials", 1);
    sh_text_append(o, "[", 1);
    for (int i = 0; i < ms->n; i++) {
        const fx_mat *m = &ms->m[i];
        if (i) sh_text_append(o, ",", 1);
        sh_text_append(o, "{", 1);
        jkey(o, "name", 0); jstr(o, m->name);
        jkv_bool(o, "found", m->found);
        jkv_str(o, "program", m->program);
        jkv_str(o, "blend", m->blend);
        jkv_str(o, "image", m->image);
        jkv_bool(o, "sprite", m->has_image);
        jkv_num(o, "factor", m->factor);
        jkv_str(o, "mask", m->mask);
        for (int j = 0; j < 2; ++j) {
            jkey(o, j ? "tint" : "tiling", 1);
            for (int c = 0; c < 4; ++c) {
                sh_text_append(o, c ? "," : "[", 1);
                jnum(o, j ? m->tint[c] : m->tiling[c]);
            }
            sh_text_append(o, "]", 1);
        }
        sh_text_append(o, "}", 1);
    }
    sh_text_append(o, "]", 1);
}

/* ---- Sprites: one decoded, downscaled mip of a material's image as base64 RGBA ---- */

static unsigned be32(const unsigned char *p) { return ((unsigned)p[0] << 24) | ((unsigned)p[1] << 16) | ((unsigned)p[2] << 8) | p[3]; }
static unsigned le32(const unsigned char *p) { return p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24); }

/* .bimage: format code LE at +0x20; mip records from +0x2A: BE level, face, width, height, size, data. */
#define BIM_MIP0 0x2Au
#define BIM_HEAD 0x14u
typedef struct { unsigned level, face, w, h, size; size_t data; } fx_mip;

static int bim_mip(const unsigned char *b, size_t n, size_t at, fx_mip *m)
{
    if (at > n || n - at < BIM_HEAD) return 0;
    m->level = be32(b + at); m->face = be32(b + at + 4);
    m->w = be32(b + at + 8); m->h = be32(b + at + 12); m->size = be32(b + at + 16);
    m->data = at + BIM_HEAD;
    return m->w && m->h && m->w <= 16384 && m->h <= 16384 && m->size <= n - m->data;
}

/* Face 0 of the smallest mip whose longer side is still at least `want`. */
static int bim_pick(const unsigned char *b, size_t n, unsigned want, fx_mip *out, unsigned *w0, unsigned *h0)
{
    fx_mip m, nx;
    if (!bim_mip(b, n, BIM_MIP0, &m) || m.level != 0 || m.face != 0) return 0;
    *w0 = m.w; *h0 = m.h;
    size_t at = m.data + m.size;
    while ((m.w > want || m.h > want) && bim_mip(b, n, at, &nx)) {
        at = nx.data + nx.size;
        if (nx.face != 0) continue;
        unsigned w = m.w > 1 ? m.w / 2 : 1, h = m.h > 1 ? m.h / 2 : 1;
        if (nx.level != m.level + 1 || nx.w != w || nx.h != h || (w < want && h < want)) break;
        m = nx;
    }
    *out = m;
    return 1;
}

static void b64(sh_text_buf *o, const unsigned char *p, size_t n)
{
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char q[4];
    sh_text_append(o, "\"", 1);
    for (size_t i = 0; i < n; i += 3) {
        unsigned v = (unsigned)p[i] << 16 | (i + 1 < n ? (unsigned)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        q[0] = T[(v >> 18) & 63]; q[1] = T[(v >> 12) & 63];
        q[2] = i + 1 < n ? T[(v >> 6) & 63] : '=';
        q[3] = i + 2 < n ? T[v & 63] : '=';
        sh_text_append(o, q, 4);
    }
    sh_text_append(o, "\"", 1);
}

/* Appends {material, image, program, blend, width, height, w, h, rgba} or returns 0 with a sentence. */
static int sprite_json(sh_text_buf *o, int flags, const fx_mat *m, unsigned want, char *why, size_t why_cap)
{
    if (!m->has_image) {
        if (!m->found && !m->image[0]) return sh_asset_fail(why, why_cap, "This material is not in the game's files.");
        if (m->image[0]) return sh_asset_fail(why, why_cap, "This material's texture is packed in an atlas the Workbench cannot read yet.");
        return sh_asset_fail(why, why_cap, "This material has no texture to preview.");
    }
    unsigned char *bim = NULL, *rgba = NULL, *thumb = NULL;
    size_t blen = 0;
    unsigned w0 = 0, h0 = 0, sw = 0, sh = 0, pitch = 0;
    int ok = 0;
    if (m->is_vt) {
        sh_vt_channel_info vti;
        if (!sh_vt_channel_read(m->name, m->pages_stem[0] ? m->pages_stem : NULL,
                                SH_VT_PLANE_ALBEDO, want, &rgba, &sw, &sh, &vti) || !rgba || !sw || !sh) {
            free(rgba);
            return sh_asset_fail(why, why_cap, "This material's virtual texture could not be read.");
        }
        w0 = vti.rect[2] > 0 ? (unsigned)vti.rect[2] : sw;
        h0 = vti.rect[3] > 0 ? (unsigned)vti.rect[3] : sh;
        pitch = sw;
    } else {
        int img_kind = m->image_kind ? m->image_kind : SH_ASSET_IMAGE;
        if (sh_imgpreview_read_record(img_kind | flags, m->image, FX_IMG_READ_MAX, NULL, &bim, &blen) != SH_IMGPREVIEW_READ_OK)
            return sh_asset_fail(why, why_cap, "This material's texture could not be read.");
        fx_mip mip;
        if (blen < 0x40 || memcmp(bim + 4, "\x07MIB", 4) != 0 || !bim_pick(bim, blen, want, &mip, &w0, &h0)) {
            free(bim);
            return sh_asset_fail(why, why_cap, "This material's texture could not be read.");
        }
        unsigned fmt = le32(bim + 0x20);
        size_t need = bcn_rgba_size(mip.w, mip.h);
        rgba = need ? (unsigned char *)malloc(need) : NULL;
        if (!rgba) { free(bim); return sh_asset_fail(why, why_cap, "There was not enough memory to show this asset."); }
        if (!bcn_decode(fmt, bim + mip.data, mip.size, mip.w, mip.h, rgba)) {
            free(rgba); free(bim);
            return sh_asset_fail(why, why_cap, "This texture uses a format the Workbench cannot read yet.");
        }
        sw = mip.w; sh = mip.h; pitch = BCN_PAD(mip.w);
    }
    unsigned dw = sw, dh = sh;
    if (dw > want || dh > want) {
        if (dw >= dh) { dh = dh * want / dw; dw = want; } else { dw = dw * want / dh; dh = want; }
        if (!dw) dw = 1;
        if (!dh) dh = 1;
    }
    thumb = (unsigned char *)malloc((size_t)dw * dh * 4u);
    if (thumb) {
        for (unsigned y = 0; y < dh; y++) {
            unsigned y0 = y * sh / dh, y1 = (y + 1) * sh / dh;
            if (y1 <= y0) y1 = y0 + 1;
            for (unsigned x = 0; x < dw; x++) {
                unsigned x0 = x * sw / dw, x1 = (x + 1) * sw / dw;
                if (x1 <= x0) x1 = x0 + 1;
                unsigned acc[4] = { 0, 0, 0, 0 }, c = 0;
                for (unsigned yy = y0; yy < y1; yy++)
                    for (unsigned xx = x0; xx < x1; xx++) {
                        const unsigned char *s = rgba + ((size_t)yy * pitch + xx) * 4u;
                        acc[0] += s[0]; acc[1] += s[1]; acc[2] += s[2]; acc[3] += s[3]; c++;
                    }
                unsigned char *d = thumb + ((size_t)y * dw + x) * 4u;
                for (int k = 0; k < 4; k++) d[k] = (unsigned char)(acc[k] / (c ? c : 1));
            }
        }
        sh_text_append(o, "{", 1);
        jkey(o, "material", 0); jstr(o, m->name);
        jkv_str(o, "image", m->image);
        jkv_str(o, "program", m->program);
        jkv_str(o, "blend", m->blend);
        jkv_num(o, "width", w0);
        jkv_num(o, "height", h0);
        jkv_num(o, "w", dw);
        jkv_num(o, "h", dh);
        jkey(o, "rgba", 1);
        b64(o, thumb, (size_t)dw * dh * 4u);
        sh_text_append(o, "}", 1);
        ok = 1;
    }
    free(thumb); free(rgba); free(bim);
    return ok ? 1 : sh_asset_fail(why, why_cap, "There was not enough memory to show this asset.");
}

/* ---- One parsed decl and its inherit chain ---- */

typedef struct {
    fxd_tree       t;
    unsigned char *bytes[FXD_CHAIN];
    char           inherit[FXD_CHAIN][256];
    int            levels;
    fxv            top, edit;
    int            flags;        /* the selection's source flag, applied to every lookup */
} fx_decl;

static void decl_free(fx_decl *d)
{
    for (int i = 0; i < FXD_CHAIN; i++) free(d->bytes[i]);
    free(d->t.n);
}

/* Parses the selection and up to three `inherit` parents of the same kind. */
static int decl_load(const sh_asset_request *req, fx_decl *d, sh_imgpreview_record *rec, char *why, size_t why_cap)
{
    memset(d, 0, sizeof *d);
    d->top = d->edit = fxv_none();
    d->flags = req->kind & ~SH_ASSET_KIND_MASK;
    size_t len = 0;
    if (!sh_asset_read(req, SH_ASSETS_DECL_MAX, rec, &d->bytes[0], &len, why, why_cap)) return 0;
    d->top.n[0] = fxd_parse(&d->t, (const char *)d->bytes[0], len);
    d->levels = 1;
    for (int lv = 1; lv < FXD_CHAIN && !d->t.oom; lv++) {
        char parent[256];
        fxv one = fxv_none();
        one.n[0] = d->top.n[lv - 1];
        if (!fxv_str(&d->t, one, "inherit", parent, sizeof parent) || !parent[0]) break;
        int loop = 0;
        for (int k = 0; k < lv; k++) if (_stricmp(d->inherit[k], parent) == 0) loop = 1;
        if (loop || _stricmp(parent, req->name) == 0) break;
        strncpy_s(d->inherit[lv - 1], sizeof d->inherit[lv - 1], parent, _TRUNCATE);
        size_t plen = 0;
        if (sh_imgpreview_read_record(req->kind, parent, SH_ASSETS_DECL_MAX, NULL, &d->bytes[lv], &plen)
            != SH_IMGPREVIEW_READ_OK) break;
        d->top.n[lv] = fxd_parse(&d->t, (const char *)d->bytes[lv], plen);
        d->levels = lv + 1;
    }
    if (d->t.oom) { decl_free(d); return sh_asset_fail(why, why_cap, "This declaration is too large to read here."); }
    d->edit = fxv_child(&d->t, d->top, "edit", -1);
    return 1;
}

static void j_head(sh_text_buf *o, const sh_imgpreview_record *rec, const fx_decl *d, const char *kind)
{
    sh_text_append(o, "{", 1);
    sh_asset_json_record(o, rec);
    jkv_str(o, "kind", kind);
    jkey(o, "inherit", 1);
    sh_text_append(o, "[", 1);
    for (int i = 0; i + 1 < d->levels; i++) { if (i) sh_text_append(o, ",", 1); jstr(o, d->inherit[i]); }
    sh_text_append(o, "]", 1);
}

/* Walks every leaf under a node (one chain level) and records each asset reference. */
static void collect_refs(const fxd_tree *t, int node, fx_assets *as, int *idx, int *nidx, int cap, int depth)
{
    if (node < 0 || depth > FXD_MAX_DEPTH) return;
    for (int c = t->n[node].child; c >= 0; c = t->n[c].next) {
        const fxd_node *nd = &t->n[c];
        if (nd->block) { collect_refs(t, c, as, idx, nidx, cap, depth + 1); continue; }
        const char *type = ref_type(nd);
        if (!type || !nd->val || !nd->vlen) continue;
        int at = assets_add(as, type, nd->key, nd->klen, nd->val, nd->vlen);
        if (at >= 0 && idx && *nidx < cap) {
            int seen = 0;
            for (int k = 0; k < *nidx; k++) if (idx[k] == at) seen = 1;
            if (!seen) idx[(*nidx)++] = at;
        }
    }
}

/* ---- fx ---- */

static const struct { const char *type; const char *label; int lane; } g_fxtypes[] = {
    { "FX_PARTICLE", "Particle", 0 },          { "FX_SOUND", "Sound", 1 },
    { "FX_LIGHT", "Light", 2 },                { "FX_RIBBON", "Ribbon", 3 },
    { "FX_DECAL", "Decal", 4 },                { "FX_DECAL2", "Decal", 4 },
    { "FX_FLARE", "Flare", 4 },                { "FX_SCREEN_SHAKE", "Screen shake", 4 },
    { "FX_CONTROLLER_SHAKE", "Controller rumble", 4 },
    { "FX_MODEL", "Model", 5 },                { "FX_RENDERPARM", "Render parm", 5 },
    { "FX_ENV_CHANGE", "Environment change", 5 }, { "FX_ENV_OVERRIDE", "Environment override", 5 },
    { "FX_SCREEN_OVERLAY", "Screen overlay", 5 }, { "FX_SCREEN_FLASH", "Screen flash", 5 },
    { "FX_BLUR_GAUSSIAN", "Blur", 5 },         { "FX_BLUR_RADIAL", "Radial blur", 5 },
    { "FX_FADE_PARENT", "Fade parent", 5 },    { "FX_HURT_TRIGGER", "Hurt trigger", 5 },
    { "FX_DEPTH_OF_FIELD", "Depth of field", 5 },
    { NULL, NULL, 5 }
};

static void j_strlist(sh_text_buf *o, const fxd_tree *t, fxv list, int skip_none)
{
    sh_text_append(o, "[", 1);
    int n = fxv_count(t, list, "item"), first = 1;
    for (int i = 0; i < n; i++) {
        const fxd_node *nd = fxv_leaf(t, fxv_child(t, list, "item", i));
        if (!nd || !nd->val) continue;
        if (skip_none && nd->vlen == 7 && memcmp(nd->val, "FX_NONE", 7) == 0) continue;
        if (!first) sh_text_append(o, ",", 1);
        jstrn(o, nd->val, nd->vlen);
        first = 0;
    }
    sh_text_append(o, "]", 1);
}

/* Flattens a parameter block's leaves (`radius.x`, `lightMtr`) for the inspector. */
static void flatten(sh_text_buf *o, const fxd_tree *t, int node, char *prefix, size_t plen, int *count, int depth)
{
    if (node < 0 || depth > 6) return;
    for (int c = t->n[node].child; c >= 0 && *count < FX_MAX_PARAMS; c = t->n[c].next) {
        const fxd_node *nd = &t->n[c];
        if (!nd->key) continue;
        char seg[96];
        if (nd->index >= 0) _snprintf_s(seg, sizeof seg, _TRUNCATE, "%.*s[%d]", (int)nd->klen, nd->key, nd->index);
        else _snprintf_s(seg, sizeof seg, _TRUNCATE, "%.*s", (int)nd->klen, nd->key);
        size_t at = strlen(prefix);
        _snprintf_s(prefix + at, plen - at, _TRUNCATE, "%s%s", at ? "." : "", seg);
        if (nd->block) flatten(o, t, c, prefix, plen, count, depth + 1);
        else if (nd->val) {
            if (*count) sh_text_append(o, ",", 1);
            sh_text_append(o, "[", 1);
            jstr(o, prefix); sh_text_append(o, ",", 1); jstrn(o, nd->val, nd->vlen);
            sh_text_append(o, "]", 1);
            (*count)++;
        }
        prefix[at] = 0;
    }
}

static int parse_fx(const sh_asset_request *req, sh_text_buf *o, char *why, size_t why_cap)
{
    sh_imgpreview_record rec;
    fx_decl d;
    if (!decl_load(req, &d, &rec, why, why_cap)) return 0;
    fx_asset *store = (fx_asset *)calloc(FX_MAX_ASSETS, sizeof *store);
    if (!store) { decl_free(&d); return sh_asset_fail(why, why_cap, "There was not enough memory to show this asset."); }
    fx_assets as = { store, 0 };
    const fxd_tree *t = &d.t;
    fxv list = fxv_child(t, d.edit, "editEvents", -1);
    int n = fxv_count(t, list, "item");
    double end = 0, span = 0;
    int any_loop = 0, shown = 0;

    j_head(o, &rec, &d, "fx");
    jkey(o, "actions", 1);
    sh_text_append(o, "[", 1);
    for (int i = 0; i < n; i++) {
        fxv it = fxv_child(t, list, "item", i);
        if (!fxv_ok(it)) continue;
        char type[64], name[128], group[128], origin[64], rot[64];
        fxv_str(t, it, "type", type, sizeof type);
        fxv_str(t, it, "name", name, sizeof name);
        fxv_str(t, it, "group", group, sizeof group);
        fxv_str(t, it, "originType", origin, sizeof origin);
        fxv_str(t, it, "rotationType", rot, sizeof rot);
        const char *label = NULL;
        int lane = 5;
        for (int k = 0; g_fxtypes[k].type; k++)
            if (_stricmp(type, g_fxtypes[k].type) == 0) { label = g_fxtypes[k].label; lane = g_fxtypes[k].lane; break; }
        /* delay = { x = min; y = max; } seconds (or a bare number) */
        double dmin, dmax;
        if (fxv_has(t, it, "delay/x") || fxv_has(t, it, "delay/y")) {
            dmin = fxv_num(t, it, "delay/x", 0);
            dmax = fxv_num(t, it, "delay/y", dmin);
        } else {
            dmin = dmax = fxv_num(t, it, "delay", 0);
        }
        if (dmin < 0) dmin = 0;
        if (dmax < dmin) dmax = dmin;
        double dur = fxv_num(t, it, "duration", 2);
        int infinite = dur < 0 || dur >= 10000;
        int looping = fxv_bool(t, it, "looping", 0);
        double fin = fxv_num(t, it, "fadeInTime", 0), fout = fxv_num(t, it, "fadeOutTime", 0);
        if (looping) any_loop = 1;
        if (!infinite) {
            double e = dmax + dur + (fout > 0 ? fout : 0);
            if (e > end) end = e;
            if (e > span) span = e;
        } else if (dmax + 2 > span) {
            span = dmax + 2;
        }

        if (shown++) sh_text_append(o, ",", 1);
        sh_text_append(o, "{", 1);
        jkey(o, "index", 0); jnum(o, i);
        jkv_str(o, "name", name);
        jkv_str(o, "group", group);
        jkv_str(o, "type", type);
        jkv_str(o, "label", label ? label : (type[0] ? type : "Action"));
        jkv_num(o, "lane", lane);
        jkv_num(o, "start", dmin);
        jkv_num(o, "startMax", dmax);
        jkv_num(o, "duration", infinite ? 0 : dur);
        jkv_bool(o, "infinite", infinite);
        jkv_bool(o, "looping", looping);
        jkv_bool(o, "restart", fxv_bool(t, it, "restart", 0));
        jkv_num(o, "fadeIn", fin);
        jkv_num(o, "fadeOut", fout);
        jkv_num(o, "size", fxv_num(t, it, "size", 1));
        jkv_bool(o, "hasColor", fxv_has(t, it, "color"));
        jkey(o, "color", 1); j_color(o, t, fxv_child(t, it, "color", -1), 1);
        jkey(o, "offset", 1); j_vec3(o, t, fxv_child(t, it, "offset", -1), 0);
        jkey(o, "startOn", 1); j_strlist(o, t, fxv_child(t, it, "startCondition", -1), 1);
        jkey(o, "stopOn", 1); j_strlist(o, t, fxv_child(t, it, "stopCondition", -1), 1);
        jkey(o, "extra", 1); j_strlist(o, t, fxv_child(t, it, "extraCondition", -1), 0);
        jkey(o, "tags", 1); j_strlist(o, t, fxv_child(t, it, "tagNames", -1), 0);
        jkv_str(o, "origin", origin);
        jkv_str(o, "rotation", rot);
        /* the assets this action names, as indexes into `assets` */
        int idx[16], nidx = 0;
        for (int lv = 0; lv < FXD_CHAIN; lv++) collect_refs(t, it.n[lv], &as, idx, &nidx, 16, 0);
        jkey(o, "refs", 1);
        sh_text_append(o, "[", 1);
        for (int k = 0; k < nidx; k++) { if (k) sh_text_append(o, ",", 1); jnum(o, idx[k]); }
        sh_text_append(o, "]", 1);
        /* the type's own parameter block, flattened */
        jkey(o, "params", 1);
        sh_text_append(o, "[", 1);
        int pc = 0;
        for (int lv = 0; lv < FXD_CHAIN && !pc; lv++) {
            int node = it.n[lv];
            for (int c = node >= 0 ? t->n[node].child : -1; c >= 0; c = t->n[c].next) {
                const fxd_node *nd = &t->n[c];
                if (!nd->block || nd->klen < 6 || _strnicmp(nd->key + nd->klen - 5, "Parms", 5) != 0) continue;
                char prefix[192] = { 0 };
                flatten(o, t, c, prefix, sizeof prefix, &pc, 0);
            }
        }
        sh_text_append(o, "]", 1);
        sh_text_append(o, "}", 1);
    }
    sh_text_append(o, "]", 1);
    if (span < 0.5) span = end > 0 ? end : 0.5;
    jkv_num(o, "duration", end);
    jkv_num(o, "span", span);
    jkv_bool(o, "looping", any_loop);
    j_assets(o, &as);
    sh_text_append(o, "}", 1);
    free(store);
    decl_free(&d);
    return 1;
}

/* ---- particle ---- */

static void j_bounds(sh_text_buf *o, const fxd_tree *t, fxv b)
{
    fxv lo = fxv_at(t, b, "b/b[0]"), hi = fxv_at(t, b, "b/b[1]");
    if (!fxv_ok(lo) && !fxv_ok(hi)) { sh_text_append_str(o, "null"); return; }
    sh_text_append(o, "[", 1);
    j_vec3(o, t, lo, 0);
    sh_text_append(o, ",", 1);
    j_vec3(o, t, hi, 0);
    sh_text_append(o, "]", 1);
}

static void j_stage_cpu(sh_text_buf *o, const fxd_tree *t, fxv st)
{
    fxv sp = fxv_child(t, st, "systemProperties", -1), ca = fxv_child(t, st, "colorAttributes", -1);
    jkv_num(o, "count", fxv_num(t, sp, "totalParticles", 100));
    jkv_num(o, "cycles", fxv_num(t, sp, "cycles", 0));
    jkey(o, "life", 1); j_parm(o, t, fxv_child(t, sp, "particleLife", -1), 1.5, 1.5, "generic");
    jkey(o, "deadTime", 1); j_parm(o, t, fxv_child(t, sp, "deadTime", -1), 0, 0, "generic");
    jkv_num(o, "bunching", fxv_num(t, sp, "spawnBunching", 1));
    jkv_num(o, "timeOffset", fxv_num(t, sp, "timeOffset", 0));
    jkv_bool(o, "isLight", fxv_bool(t, sp, "isLight", 0));
    char flip[48];
    fxv_str(t, sp, "textureFlipS", flip, sizeof flip); jkv_str(o, "flipS", flip);
    fxv_str(t, sp, "textureFlipT", flip, sizeof flip); jkv_str(o, "flipT", flip);
    /* colour: baseColor[0..3] over life, faded from and to fadeColor */
    jkey(o, "color", 1);
    sh_text_append(o, "[", 1);
    for (int c = 0; c < 4; c++) {
        char p[32];
        _snprintf_s(p, sizeof p, _TRUNCATE, "baseColor/baseColor[%d]", c);
        if (c) sh_text_append(o, ",", 1);
        j_parm(o, t, fxv_at(t, ca, p), 1, 1, "generic");
    }
    sh_text_append(o, "]", 1);
    jkey(o, "fadeColor", 1); j_color(o, t, fxv_child(t, ca, "fadeColor", -1), 0);
    jkv_num(o, "fadeIn", fxv_num(t, ca, "fadeInFraction", 0.1));
    jkv_num(o, "fadeOut", fxv_num(t, ca, "fadeOutFraction", 0.25));
    jkey(o, "brightness", 1); j_parm(o, t, fxv_child(t, ca, "brightness", -1), 1, 1, "generic");
    /* size and shape */
    jkey(o, "size", 1); j_parm(o, t, fxv_at(t, st, "size/size/size[0]"), 4, 4, "eval");
    jkey(o, "aspect", 1); j_parm(o, t, fxv_at(t, st, "size/aspectRatio"), 1, 1, "generic");
    char ty[48];
    fxv orient = fxv_child(t, st, "orientation", -1);
    jkey(o, "orientation", 1);
    sh_text_append(o, "{", 1);
    fxv_str(t, orient, "type", ty, sizeof ty);
    jkey(o, "type", 0); jstr(o, ty[0] ? ty : "POR_VIEW");
    jkv_num(o, "segmentLength", fxv_num(t, orient, "segmentLength", 0));
    jkv_num(o, "numTrails", fxv_num(t, orient, "numTrails", 0));
    sh_text_append(o, "}", 1);
    jkey(o, "rotation", 1); j_parm(o, t, fxv_at(t, st, "rotation/rotation/rotation[0]"), 0, 0, "generic");
    jkey(o, "initialAngle", 1); j_parm(o, t, fxv_at(t, st, "initialRotation/initialAngle/initialAngle[0]"), 0, 0, "generic");
    /* motion */
    jkey(o, "speed", 1);
    sh_text_append(o, "[", 1);
    for (int a = 0; a < 3; a++) {
        char p[32];
        _snprintf_s(p, sizeof p, _TRUNCATE, "speed/speed/speed[%d]", a);
        if (a) sh_text_append(o, ",", 1);
        j_parm(o, t, fxv_at(t, st, p), 0, 0, "integrate");
    }
    sh_text_append(o, "]", 1);
    jkey(o, "offset", 1);
    sh_text_append(o, "[", 1);
    for (int a = 0; a < 3; a++) {
        char p[32];
        _snprintf_s(p, sizeof p, _TRUNCATE, "offset/offset/offset[%d]", a);
        if (a) sh_text_append(o, ",", 1);
        j_parm(o, t, fxv_at(t, st, p), 0, 0, "generic");
    }
    sh_text_append(o, "]", 1);
    jkey(o, "spawn", 1);
    sh_text_append(o, "[", 1);
    for (int a = 0; a < 3; a++) {
        char p[64];
        _snprintf_s(p, sizeof p, _TRUNCATE, "spawnLocation/spawnLocation/spawnLocation[%d]", a);
        if (a) sh_text_append(o, ",", 1);
        j_parm(o, t, fxv_at(t, st, p), 0, 0, "integrate");
    }
    sh_text_append(o, "]", 1);
    jkey(o, "acceleration", 1);
    sh_text_append(o, "[", 1);
    for (int a = 0; a < 3; a++) {
        char p[48];
        _snprintf_s(p, sizeof p, _TRUNCATE, "acceleration/acceleration/acceleration[%d]", a);
        if (a) sh_text_append(o, ",", 1);
        j_parm(o, t, fxv_at(t, st, p), 0, 0, "generic");
    }
    sh_text_append(o, "]", 1);
    fxv dir = fxv_child(t, st, "direction", -1);
    fxv_str(t, dir, "type", ty, sizeof ty);
    jkey(o, "direction", 1);
    sh_text_append(o, "{", 1);
    jkey(o, "type", 0); jstr(o, ty[0] ? ty : "PDIR_CONE");
    jkv_num(o, "angle", fxv_num(t, dir, "parms/parms[0]", 90));
    sh_text_append(o, "}", 1);
    fxv dist = fxv_child(t, st, "distribution", -1);
    fxv_str(t, dist, "type", ty, sizeof ty);
    jkey(o, "distribution", 1);
    sh_text_append(o, "{", 1);
    jkey(o, "type", 0); jstr(o, ty[0] ? ty : "PDIST_RECT");
    jkey(o, "size", 1);
    sh_text_append(o, "[", 1);
    for (int a = 0; a < 3; a++) {
        char p[32];
        _snprintf_s(p, sizeof p, _TRUNCATE, "size/size[%d]", a);
        if (a) sh_text_append(o, ",", 1);
        j_parm(o, t, fxv_at(t, dist, p), 0, 0, "generic");
    }
    sh_text_append(o, "]}", 2);
    fxv grav = fxv_child(t, st, "gravity", -1);
    jkey(o, "gravity", 1); j_parm(o, t, fxv_child(t, grav, "gravity", -1), 0, 0, "generic");
    jkv_bool(o, "gravityWorld", fxv_bool(t, grav, "world", 0));
    /* texture animation */
    fxv ta = fxv_child(t, st, "texAnimation", -1);
    fxv_str(t, ta, "type", ty, sizeof ty);
    jkey(o, "tex", 1);
    sh_text_append(o, "{", 1);
    jkey(o, "type", 0); jstr(o, ty);
    jkv_num(o, "columns", fxv_num(t, ta, "numColumns", 1));
    jkv_num(o, "rows", fxv_num(t, ta, "numRows", 1));
    jkv_num(o, "startFrame", fxv_num(t, ta, "startFrame", 0));
    jkey(o, "rate", 1); j_parm(o, t, fxv_child(t, ta, "rate", -1), 0, 0, "generic");
    sh_text_append(o, "}", 1);
}

/* A GPU stage, normalised to the CPU stage's members. GPU resets are not read; what the text leaves out
 * is taken from the CPU stage's resets. */
static void j_stage_gpu(sh_text_buf *o, const fxd_tree *t, fxv st)
{
    fxv sp = fxv_child(t, st, "systemPropertiesGPU", -1), cg = fxv_child(t, st, "colorGPU", -1);
    fxv geo = fxv_child(t, st, "geometryGPU", -1);
    jkv_num(o, "count", fxv_num(t, sp, "totalGpuParticles", 100));
    jkv_num(o, "cycles", fxv_num(t, sp, "cycles", 0));
    jkey(o, "life", 1); j_parm(o, t, fxv_child(t, sp, "particleLife", -1), 1.5, 1.5, "generic");
    jkey(o, "deadTime", 1); j_parm(o, t, fxv_child(t, sp, "deadTime", -1), 0, 0, "generic");
    jkv_num(o, "bunching", fxv_num(t, sp, "spawnBunching", 1));
    jkv_num(o, "timeOffset", 0);
    jkv_bool(o, "isLight", 0);
    jkv_str(o, "flipS", "");
    jkv_str(o, "flipT", "");
    static const char *ch[4] = { "x", "y", "z", "w" };
    jkey(o, "color", 1);
    sh_text_append(o, "[", 1);
    for (int c = 0; c < 4; c++) {
        char a[32], b[32];
        _snprintf_s(a, sizeof a, _TRUNCATE, "initialColor/%s", ch[c]);
        _snprintf_s(b, sizeof b, _TRUNCATE, "finalColor/%s", ch[c]);
        double v0 = fxv_num(t, cg, a, 1), v1 = fxv_num(t, cg, b, v0);
        if (c) sh_text_append(o, ",", 1);
        sh_text_append(o, "{", 1);
        jkey(o, "val0", 0); jnum(o, v0);
        jkv_num(o, "val1", v1);
        jkv_num(o, "variance", 0);
        jkv_str(o, "calc", "eval");
        jkv_num(o, "table", -1);
        sh_text_append(o, "}", 1);
    }
    sh_text_append(o, "]", 1);
    jkey(o, "fadeColor", 1); j_color(o, t, fxv_child(t, cg, "fadeColor", -1), 0);
    jkv_num(o, "fadeIn", fxv_num(t, cg, "fadeInFraction", 0.1));
    jkv_num(o, "fadeOut", fxv_num(t, cg, "fadeOutFraction", 0.25));
    double ob = fxv_num(t, cg, "initialOverbright", 1);
    sh_text_append_str(o, ",\"brightness\":{\"val0\":");
    jnum(o, ob);
    sh_text_append_str(o, ",\"val1\":");
    jnum(o, fxv_num(t, cg, "finalOverbright", ob));
    sh_text_append_str(o, ",\"variance\":0,\"calc\":\"eval\",\"table\":-1}");
    double s0 = fxv_num(t, geo, "sizeInitial/x", 4), s1 = fxv_num(t, geo, "sizeFinal/x", s0);
    sh_text_append_str(o, ",\"size\":{\"val0\":");
    jnum(o, s0);
    sh_text_append_str(o, ",\"val1\":");
    jnum(o, s1);
    sh_text_append_str(o, ",\"variance\":");
    jnum(o, fxv_num(t, geo, "sizeVariation/x", 0));
    sh_text_append_str(o, ",\"calc\":\"eval\",\"table\":-1}");
    double ay = fxv_num(t, geo, "sizeInitial/y", s0);
    sh_text_append_str(o, ",\"aspect\":{\"val0\":");
    jnum(o, s0 != 0 ? ay / s0 : 1);
    sh_text_append_str(o, ",\"val1\":");
    jnum(o, s0 != 0 ? ay / s0 : 1);
    sh_text_append_str(o, ",\"variance\":0,\"calc\":\"generic\",\"table\":-1}");
    char ty[48];
    fxv_str(t, geo, "orientationType", ty, sizeof ty);
    sh_text_append_str(o, ",\"orientation\":{\"type\":");
    jstr(o, strstr(ty, "TRAIL") ? "POR_TRAIL" : "POR_VIEW");
    sh_text_append_str(o, ",\"segmentLength\":0,\"numTrails\":0}");
    sh_text_append_str(o, ",\"rotation\":{\"val0\":0,\"val1\":0,\"variance\":0,\"calc\":\"generic\",\"table\":-1}");
    sh_text_append_str(o, ",\"initialAngle\":{\"val0\":-180,\"val1\":180,\"variance\":0,\"calc\":\"generic\",\"table\":-1}");
    /* velocity: scale per axis, launched from the distribution's direction */
    fxv vel = fxv_child(t, st, "velocityGPU", -1), acc = fxv_child(t, st, "accelerationGPU", -1);
    static const char *ax[3] = { "x", "y", "z" };
    jkey(o, "speed", 1);
    sh_text_append(o, "[", 1);
    for (int a = 0; a < 3; a++) {
        char p[32], q[32];
        _snprintf_s(p, sizeof p, _TRUNCATE, "scale/%s", ax[a]);
        _snprintf_s(q, sizeof q, _TRUNCATE, "offset/%s", ax[a]);
        double v = fxv_num(t, vel, p, 0);
        if (a) sh_text_append(o, ",", 1);
        sh_text_append_str(o, "{\"val0\":");
        jnum(o, v);
        sh_text_append_str(o, ",\"val1\":");
        jnum(o, v);
        sh_text_append_str(o, ",\"variance\":0,\"calc\":\"integrate\",\"table\":-1,\"bias\":");
        jnum(o, fxv_num(t, vel, q, 0));
        sh_text_append(o, "}", 1);
    }
    sh_text_append(o, "]", 1);
    fxv dg = fxv_child(t, st, "distributionGPU", -1);
    jkey(o, "offset", 1);
    sh_text_append(o, "[", 1);
    for (int a = 0; a < 3; a++) {
        char p[32];
        _snprintf_s(p, sizeof p, _TRUNCATE, "offset/%s", ax[a]);
        double v = fxv_num(t, dg, p, 0);
        if (a) sh_text_append(o, ",", 1);
        sh_text_append_str(o, "{\"val0\":");
        jnum(o, v);
        sh_text_append_str(o, ",\"val1\":");
        jnum(o, v);
        sh_text_append_str(o, ",\"variance\":0,\"calc\":\"generic\",\"table\":-1}");
    }
    sh_text_append(o, "]", 1);
    jkey(o, "acceleration", 1);
    sh_text_append(o, "[", 1);
    for (int a = 0; a < 3; a++) {
        double v = fxv_num(t, acc, a == 0 ? "acceleration/x" : a == 1 ? "acceleration/y" : "acceleration/z", 0);
        if (a) sh_text_append(o, ",", 1);
        /* a constant acceleration: drawn as half a x age^2 by the page (calc "accel") */
        sh_text_append_str(o, "{\"val0\":");
        jnum(o, v);
        sh_text_append_str(o, ",\"val1\":");
        jnum(o, v);
        sh_text_append_str(o, ",\"variance\":0,\"calc\":\"accel\",\"table\":-1}");
    }
    sh_text_append(o, "]", 1);
    fxv_str(t, dg, "type", ty, sizeof ty);
    const char *dt = strstr(ty, "SPHERE_SURFACE") ? "PDIST_SPHERE_SURFACE" : strstr(ty, "SPHERE") ? "PDIST_SPHERE"
                   : strstr(ty, "CYLINDER_SURFACE") ? "PDIST_CYLINDER_SURFACE" : strstr(ty, "CYLINDER") ? "PDIST_CYLINDER"
                   : strstr(ty, "SURFACE") ? "PDIST_RECT_SURFACE" : "PDIST_RECT";
    fxv_str(t, vel, "type", ty, sizeof ty);
    sh_text_append_str(o, ",\"direction\":{\"type\":");
    jstr(o, ty[0] ? "PDIR_OUTWARD" : "PDIR_SPEED");
    sh_text_append_str(o, ",\"angle\":90}");
    sh_text_append_str(o, ",\"distribution\":{\"type\":");
    jstr(o, dt);
    jkey(o, "size", 1);
    sh_text_append(o, "[", 1);
    for (int a = 0; a < 3; a++) {
        char p[32];
        _snprintf_s(p, sizeof p, _TRUNCATE, "scale/%s", ax[a]);
        double v = fxv_num(t, dg, p, 0);
        if (a) sh_text_append(o, ",", 1);
        sh_text_append_str(o, "{\"val0\":");
        jnum(o, v);
        sh_text_append_str(o, ",\"val1\":");
        jnum(o, v);
        sh_text_append_str(o, ",\"variance\":0,\"calc\":\"generic\",\"table\":-1}");
    }
    sh_text_append_str(o, "]}");
    sh_text_append_str(o, ",\"gravity\":{\"val0\":0,\"val1\":0,\"variance\":0,\"calc\":\"generic\",\"table\":-1},\"gravityWorld\":false");
    fxv ta = fxv_child(t, st, "texAnimationGPU", -1);
    fxv_str(t, ta, "type", ty, sizeof ty);
    jkey(o, "tex", 1);
    sh_text_append(o, "{", 1);
    jkey(o, "type", 0); jstr(o, ty);
    jkv_num(o, "columns", fxv_num(t, ta, "numColumns", 1));
    jkv_num(o, "rows", fxv_num(t, ta, "numRows", 1));
    jkv_num(o, "startFrame", fxv_num(t, ta, "startFrame", 0));
    jkey(o, "rate", 1); j_parm(o, t, fxv_child(t, ta, "rate", -1), 0, 0, "generic");
    sh_text_append(o, "}", 1);
}

/* A table decl's curve as [[x, y], ...]: `{ [clamp] [snap] min a max b left c right d {x:y, x:y, ...} }`. The
 * page samples it for PARTICLE_CALC_CURVE_* parms (value = val0 * table(life fraction) + val1). null when the
 * table is missing or has no points. */
#define FX_TABLE_POINTS 64
static void j_table_curve(sh_text_buf *o, int flags, const char *name, size_t nlen)
{
    char nm[256];
    unsigned char *b = NULL;
    size_t n = 0;
    sh_imgpreview_record rec;
    if (!nlen || nlen >= sizeof nm) { sh_text_append_str(o, "null"); return; }
    memcpy(nm, name, nlen); nm[nlen] = 0;
    if (sh_imgpreview_read_record(SH_ASSET_TABLE | flags, nm, 64u * 1024u, &rec, &b, &n) != SH_IMGPREVIEW_READ_OK || !b) {
        free(b);
        sh_text_append_str(o, "null");
        return;
    }
    /* the innermost block holds the points */
    size_t open = n, close = n;
    for (size_t i = 0; i < n; i++) {
        if (b[i] == '{') open = i;
        else if (b[i] == '}' && open < n && i > open) { close = i; break; }
    }
    int count = 0;
    if (open < n && close < n) {
        char *p = (char *)b + open + 1, *end = (char *)b + close;
        sh_text_append(o, "[", 1);
        while (p < end && count < FX_TABLE_POINTS) {
            char *q;
            double x = strtod(p, &q);
            if (q == p) { p++; continue; }
            p = q;
            while (p < end && (*p == ' ' || *p == '	')) p++;
            if (p >= end || *p != ':') break;
            p++;
            double y = strtod(p, &q);
            if (q == p) break;
            p = q;
            if (count++) sh_text_append(o, ",", 1);
            sh_text_append(o, "[", 1); jnum(o, x); sh_text_append(o, ",", 1); jnum(o, y); sh_text_append(o, "]", 1);
            while (p < end && *p != ',') p++;
            if (p < end) p++;
        }
        sh_text_append(o, "]", 1);
    }
    if (!count) {
        if (open < n && close < n) { o->n -= 2; if (o->p) o->p[o->n] = 0; }   /* the empty "[]" */
        sh_text_append_str(o, "null");
    }
    free(b);
}

static int parse_particle(const sh_asset_request *req, sh_text_buf *o, char *why, size_t why_cap)
{
    sh_imgpreview_record rec;
    fx_decl d;
    if (!decl_load(req, &d, &rec, why, why_cap)) return 0;
    fx_asset *store = (fx_asset *)calloc(FX_MAX_ASSETS, sizeof *store);
    fx_mat *mstore = (fx_mat *)calloc(FX_MAX_MATS, sizeof *mstore);
    if (!store || !mstore) {
        free(store); free(mstore); decl_free(&d);
        return sh_asset_fail(why, why_cap, "There was not enough memory to show this asset.");
    }
    fx_assets as = { store, 0 };
    fx_mats ms = { mstore, 0 };
    const fxd_tree *t = &d.t;
    fxv stages = fxv_child(t, d.edit, "stages", -1);
    int n = fxv_count(t, stages, "item");
    const fx_mat *primary = NULL;

    j_head(o, &rec, &d, "particle");
    double msd = fxv_num(t, d.edit, "maxSystemDuration", 0);
    jkv_num(o, "maxSystemDuration", msd / 1000.0);
    jkey(o, "bounds", 1); j_bounds(o, t, fxv_child(t, d.edit, "bounds", -1));
    /* tables the stages' curve parms index (tableIdx) */
    fxv tables = fxv_child(t, d.edit, "tableDecls", -1);
    int nt = fxv_count(t, tables, "item");
    jkey(o, "tables", 1);
    sh_text_append(o, "[", 1);
    for (int i = 0; i < nt; i++) {
        const fxd_node *nd = fxv_leaf(t, fxv_child(t, tables, "item", i));
        if (i) sh_text_append(o, ",", 1);
        if (nd && nd->val) { jstrn(o, nd->val, nd->vlen); assets_add(&as, "table", "tableDecls", 10, nd->val, nd->vlen); }
        else jstr(o, "");
    }
    sh_text_append(o, "]", 1);
    jkey(o, "tableCurves", 1);
    sh_text_append(o, "[", 1);
    for (int i = 0; i < nt && i < 16; i++) {
        const fxd_node *nd = fxv_leaf(t, fxv_child(t, tables, "item", i));
        if (i) sh_text_append(o, ",", 1);
        if (nd && nd->val) j_table_curve(o, d.flags, nd->val, nd->vlen);
        else sh_text_append_str(o, "null");
    }
    sh_text_append(o, "]", 1);
    jkey(o, "stages", 1);
    sh_text_append(o, "[", 1);
    int shown = 0;
    for (int i = 0; i < n; i++) {
        fxv st = fxv_child(t, stages, "item", i);
        if (!fxv_ok(st)) continue;
        int gpu = fxv_bool(t, st, "gpuStage", 0) || (fxv_has(t, st, "systemPropertiesGPU") && !fxv_has(t, st, "systemProperties"));
        char name[128], mat[256], mesh[256];
        fxv_str(t, st, "stageName", name, sizeof name);
        fxv_str(t, st, gpu ? "systemPropertiesGPU/material" : "systemProperties/material", mat, sizeof mat);
        if (!mat[0]) fxv_str(t, st, gpu ? "systemProperties/material" : "systemPropertiesGPU/material", mat, sizeof mat);
        fxv_str(t, st, "systemProperties/staticData", mesh, sizeof mesh);
        const fx_mat *m = mats_add(&ms, d.flags, mat);
        if (mat[0]) assets_add(&as, "material", "material", 8, mat, strlen(mat));
        if (mesh[0]) assets_add(&as, "model", "staticData", 10, mesh, strlen(mesh));
        if (m && m->has_image && !primary) primary = m;

        if (shown++) sh_text_append(o, ",", 1);
        sh_text_append(o, "{", 1);
        jkey(o, "index", 0); jnum(o, i);
        jkv_str(o, "name", name);
        jkv_bool(o, "gpu", gpu);
        jkv_str(o, "material", mat);
        jkv_str(o, "mesh", mesh);
        jkv_str(o, "blend", m ? m->blend : "alpha");
        jkv_str(o, "program", m ? m->program : "");
        jkey(o, "bounds", 1); j_bounds(o, t, fxv_child(t, st, "bounds", -1));
        if (gpu) j_stage_gpu(o, t, st); else j_stage_cpu(o, t, st);
        sh_text_append(o, "}", 1);
    }
    sh_text_append(o, "]", 1);
    if (!primary && ms.n) primary = &ms.m[0];
    jkv_str(o, "primaryMaterial", primary ? primary->name : "");
    j_mats(o, &ms);
    j_assets(o, &as);
    if (primary && primary->has_image) {
        size_t at = o->n;
        char sw[SH_ASSETS_WHY_MAX];
        jkey(o, "sprite", 1);
        if (!sprite_json(o, d.flags, primary, FX_SPRITE_DEF, sw, sizeof sw)) { o->n = at; if (o->p) o->p[at] = 0; }
    }
    sh_text_append(o, "}", 1);
    free(mstore); free(store);
    decl_free(&d);
    return 1;
}

/* ---- ribbon, flare, ebolt ---- */

/* Every leaf under `edit` (and its parents' when inherited), as {"a.b": value} with numbers as numbers. */
static void j_fields(sh_text_buf *o, const fxd_tree *t, fxv edit)
{
    jkey(o, "fields", 1);
    sh_text_append(o, "[", 1);
    int count = 0;
    /* The first level that has an edit block: the decl's own text (inherited values reach the
     * structured members, not this list). */
    for (int lv = 0; lv < FXD_CHAIN; lv++) {
        if (edit.n[lv] < 0) continue;
        char prefix[192] = { 0 };
        flatten(o, t, edit.n[lv], prefix, sizeof prefix, &count, 0);
        break;
    }
    sh_text_append(o, "]", 1);
}

static int parse_ribbon(const sh_asset_request *req, sh_text_buf *o, char *why, size_t why_cap)
{
    sh_imgpreview_record rec;
    fx_decl d;
    if (!decl_load(req, &d, &rec, why, why_cap)) return 0;
    fx_asset *store = (fx_asset *)calloc(FX_MAX_ASSETS, sizeof *store);
    fx_mat *mstore = (fx_mat *)calloc(FX_MAX_MATS, sizeof *mstore);
    if (!store || !mstore) {
        free(store); free(mstore); decl_free(&d);
        return sh_asset_fail(why, why_cap, "There was not enough memory to show this asset.");
    }
    fx_assets as = { store, 0 };
    fx_mats ms = { mstore, 0 };
    const fxd_tree *t = &d.t;
    fxv e = d.edit;
    char mat[256], vis[64];
    fxv_str(t, e, "material", mat, sizeof mat);
    fxv_str(t, e, "visibility", vis, sizeof vis);
    const fx_mat *m = mats_add(&ms, d.flags, mat);
    if (mat[0]) assets_add(&as, "material", "material", 8, mat, strlen(mat));

    j_head(o, &rec, &d, "ribbon");
    jkv_str(o, "material", mat);
    jkv_str(o, "blend", m ? m->blend : "alpha");
    jkv_num(o, "startWidth", fxv_num(t, e, "startWidth", 0));
    jkv_num(o, "endWidth", fxv_num(t, e, "endWidth", 0));
    jkv_num(o, "duration", fxv_num(t, e, "duration", 0) / 1000.0);     /* milliseconds in the decl */
    jkv_num(o, "maxLength", fxv_num(t, e, "maxLength", 0));
    jkey(o, "color", 1); j_color(o, t, fxv_child(t, e, "color", -1), 1);
    jkv_num(o, "fadeIn", fxv_num(t, e, "fadeInFraction", 0));
    jkv_num(o, "fadeOut", fxv_num(t, e, "fadeOutFraction", 0));
    jkey(o, "gravity", 1); j_vec3(o, t, fxv_child(t, e, "gravity", -1), 0);
    jkey(o, "velocity", 1); j_vec3(o, t, fxv_child(t, e, "velocity", -1), 0);
    jkv_num(o, "drag", fxv_num(t, e, "drag", 0));
    jkv_num(o, "nodeSubdivision", fxv_num(t, e, "nodeSubdivision", 0));
    jkv_num(o, "minNodeDistance", fxv_num(t, e, "minNodeDistance", 0));
    jkv_bool(o, "textureRepeat", fxv_bool(t, e, "textureRepeat", 0));
    jkv_num(o, "textureRepeatDistance", fxv_num(t, e, "textureRepeatDistance", 0));
    jkv_str(o, "visibility", vis);
    jkey(o, "turbulence", 1);
    sh_text_append(o, "{", 1);
    jkey(o, "frequency", 0); jnum(o, fxv_num(t, e, "turbulence/frequency", 0));
    jkv_num(o, "magnitude", fxv_num(t, e, "turbulence/magnitude", 0));
    jkv_num(o, "velocity", fxv_num(t, e, "turbulence/velocity", 0));
    jkv_bool(o, "electric", fxv_bool(t, e, "turbulenceAsElectricity", 0));
    jkv_num(o, "electricMin", fxv_num(t, e, "turbulenceAsElectricityTimeMin", 0));
    jkv_num(o, "electricMax", fxv_num(t, e, "turbulenceAsElectricityTimeMax", 0));
    sh_text_append(o, "}", 1);
    jkey(o, "helix", 1);
    sh_text_append(o, "{", 1);
    jkey(o, "radius", 0); jnum(o, fxv_num(t, e, "helix/radius", 0));
    jkv_num(o, "velocity", fxv_num(t, e, "helix/velocity", 0));
    jkv_num(o, "rotationScale", fxv_num(t, e, "helix/rotationScale", 0));
    jkv_bool(o, "useLength", fxv_bool(t, e, "helix/useLength", 0));
    sh_text_append(o, "}", 1);
    j_fields(o, t, e);
    j_mats(o, &ms);
    j_assets(o, &as);
    if (m && m->has_image) {
        size_t at = o->n;
        char sw[SH_ASSETS_WHY_MAX];
        jkey(o, "sprite", 1);
        if (!sprite_json(o, d.flags, m, FX_SPRITE_DEF, sw, sizeof sw)) { o->n = at; if (o->p) o->p[at] = 0; }
    }
    sh_text_append(o, "}", 1);
    free(mstore); free(store);
    decl_free(&d);
    return 1;
}

static int parse_flare(const sh_asset_request *req, sh_text_buf *o, char *why, size_t why_cap)
{
    sh_imgpreview_record rec;
    fx_decl d;
    if (!decl_load(req, &d, &rec, why, why_cap)) return 0;
    fx_asset *store = (fx_asset *)calloc(FX_MAX_ASSETS, sizeof *store);
    fx_mat *mstore = (fx_mat *)calloc(FX_MAX_MATS, sizeof *mstore);
    if (!store || !mstore) {
        free(store); free(mstore); decl_free(&d);
        return sh_asset_fail(why, why_cap, "There was not enough memory to show this asset.");
    }
    fx_assets as = { store, 0 };
    fx_mats ms = { mstore, 0 };
    const fxd_tree *t = &d.t;
    fxv list = fxv_child(t, d.edit, "subflares", -1);
    int n = fxv_count(t, list, "item");
    const fx_mat *primary = NULL;

    j_head(o, &rec, &d, "flare");
    jkv_num(o, "brightness", fxv_num(t, d.edit, "brightness", 1));
    jkv_bool(o, "altView", fxv_bool(t, d.edit, "useAltViewVecCalc", 0));
    jkv_num(o, "viewAngleFade", fxv_num(t, d.edit, "viewAngleFade", 0));
    jkey(o, "subflares", 1);
    sh_text_append(o, "[", 1);
    int shown = 0;
    for (int i = 0; i < n; i++) {
        fxv sf = fxv_child(t, list, "item", i);
        if (!fxv_ok(sf)) continue;
        char mtr[256];
        fxv_str(t, sf, "mtr", mtr, sizeof mtr);
        const fx_mat *m = mats_add(&ms, d.flags, mtr);
        if (mtr[0]) assets_add(&as, "material", "mtr", 3, mtr, strlen(mtr));
        if (m && m->has_image && !primary) primary = m;
        if (shown++) sh_text_append(o, ",", 1);
        sh_text_append(o, "{", 1);
        jkey(o, "index", 0); jnum(o, i);
        jkv_str(o, "material", mtr);
        jkv_str(o, "blend", m ? m->blend : "add");
        jkv_num(o, "width", fxv_num(t, sf, "width", 0));
        jkv_num(o, "height", fxv_num(t, sf, "height", 0));
        jkv_num(o, "position", fxv_num(t, sf, "position", 0));
        jkv_num(o, "minScaleX", fxv_num(t, sf, "minScaleX", 0));
        jkv_num(o, "minScaleY", fxv_num(t, sf, "minScaleY", 0));
        jkv_num(o, "viewScaleX", fxv_num(t, sf, "viewScaleX", 0));
        jkv_num(o, "viewScaleY", fxv_num(t, sf, "viewScaleY", 0));
        jkv_num(o, "coneAngle", fxv_num(t, sf, "coneAngle", 0));
        jkey(o, "color", 1); j_color(o, t, fxv_child(t, sf, "color", -1), 1);
        sh_text_append(o, "}", 1);
    }
    sh_text_append(o, "]", 1);
    if (!primary && ms.n) primary = &ms.m[0];
    jkv_str(o, "primaryMaterial", primary ? primary->name : "");
    j_mats(o, &ms);
    j_assets(o, &as);
    if (primary && primary->has_image) {
        size_t at = o->n;
        char sw[SH_ASSETS_WHY_MAX];
        jkey(o, "sprite", 1);
        if (!sprite_json(o, d.flags, primary, FX_SPRITE_DEF, sw, sizeof sw)) { o->n = at; if (o->p) o->p[at] = 0; }
    }
    sh_text_append(o, "}", 1);
    free(mstore); free(store);
    decl_free(&d);
    return 1;
}

static int parse_ebolt(const sh_asset_request *req, sh_text_buf *o, char *why, size_t why_cap)
{
    sh_imgpreview_record rec;
    fx_decl d;
    if (!decl_load(req, &d, &rec, why, why_cap)) return 0;
    fx_asset *store = (fx_asset *)calloc(FX_MAX_ASSETS, sizeof *store);
    fx_mat *mstore = (fx_mat *)calloc(FX_MAX_MATS, sizeof *mstore);
    if (!store || !mstore) {
        free(store); free(mstore); decl_free(&d);
        return sh_asset_fail(why, why_cap, "There was not enough memory to show this asset.");
    }
    fx_assets as = { store, 0 };
    fx_mats ms = { mstore, 0 };
    const fxd_tree *t = &d.t;
    fxv e = d.edit;
    char mat[256], jt[256], jf[256];
    fxv_str(t, e, "material", mat, sizeof mat);
    fxv_str(t, e, "jitterTable", jt, sizeof jt);
    fxv_str(t, e, "jitterFalloffTable", jf, sizeof jf);
    const fx_mat *m = mats_add(&ms, d.flags, mat);
    if (mat[0]) assets_add(&as, "material", "material", 8, mat, strlen(mat));
    if (jt[0]) assets_add(&as, "table", "jitterTable", 11, jt, strlen(jt));
    if (jf[0]) assets_add(&as, "table", "jitterFalloffTable", 18, jf, strlen(jf));

    j_head(o, &rec, &d, "ebolt");
    jkv_str(o, "material", mat);
    jkv_str(o, "blend", m ? m->blend : "add");
    jkv_num(o, "startWidth", fxv_num(t, e, "startWidth", 0));
    jkv_num(o, "endWidth", fxv_num(t, e, "endWidth", 0));
    jkv_num(o, "maxDeviation", fxv_num(t, e, "maxDeviation", 0));
    jkv_num(o, "subdivisions", fxv_num(t, e, "subdivisions", 0));
    jkv_num(o, "brightness", fxv_num(t, e, "brightness", 1));
    jkey(o, "color", 1); j_color(o, t, fxv_child(t, e, "color", -1), 1);
    jkv_bool(o, "gradient", fxv_bool(t, e, "applyGradient", 0));
    jkv_num(o, "branchProbability", fxv_num(t, e, "branchProbability", 0));
    jkv_num(o, "maxBranchLevels", fxv_num(t, e, "maxBranchLevels", 0));
    jkv_num(o, "branchStartWidth", fxv_num(t, e, "branchStartWidth", 0));
    jkv_num(o, "branchEndWidth", fxv_num(t, e, "branchEndWidth", 0));
    jkey(o, "branchLength", 1);
    sh_text_append(o, "[", 1);
    jnum(o, fxv_num(t, e, "branchLength/x", 0)); sh_text_append(o, ",", 1);
    jnum(o, fxv_num(t, e, "branchLength/y", 0));
    sh_text_append(o, "]", 1);
    jkv_num(o, "branchSubdivisions", fxv_num(t, e, "branchSubdivisions", 0));
    jkv_num(o, "maxBranchDeviation", fxv_num(t, e, "maxBranchDeviation", 0));
    jkv_num(o, "maxBranchAngle", fxv_num(t, e, "maxBranchAngle", 0));
    jkv_str(o, "jitterTable", jt);
    jkv_str(o, "jitterFalloffTable", jf);
    jkv_num(o, "jitterSpeed", fxv_num(t, e, "jitterSpeed", 0));
    jkey(o, "jitterLeft", 1);
    sh_text_append(o, "[", 1);
    jnum(o, fxv_num(t, e, "jitterLeftMag/x", 0)); sh_text_append(o, ",", 1);
    jnum(o, fxv_num(t, e, "jitterLeftMag/y", 0));
    sh_text_append(o, "]", 1);
    jkey(o, "jitterUp", 1);
    sh_text_append(o, "[", 1);
    jnum(o, fxv_num(t, e, "jitterUpMag/x", 0)); sh_text_append(o, ",", 1);
    jnum(o, fxv_num(t, e, "jitterUpMag/y", 0));
    sh_text_append(o, "]", 1);
    jkv_num(o, "duration", fxv_num(t, e, "durationTime", 0) / 1000.0);
    j_fields(o, t, e);
    j_mats(o, &ms);
    j_assets(o, &as);
    if (m && m->has_image) {
        size_t at = o->n;
        char sw[SH_ASSETS_WHY_MAX];
        jkey(o, "sprite", 1);
        if (!sprite_json(o, d.flags, m, FX_SPRITE_DEF, sw, sizeof sw)) { o->n = at; if (o->p) o->p[at] = 0; }
    }
    sh_text_append(o, "}", 1);
    free(mstore); free(store);
    decl_free(&d);
    return 1;
}

/* ---- Actions ---- */

static int fx_parse(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    switch (req->kind & SH_ASSET_KIND_MASK) {
    case SH_ASSET_FX:       return parse_fx(req, out, why, why_cap);
    case SH_ASSET_PARTICLE: return parse_particle(req, out, why, why_cap);
    case SH_ASSET_RIBBON:   return parse_ribbon(req, out, why, why_cap);
    case SH_ASSET_FLARE:    return parse_flare(req, out, why, why_cap);
    case SH_ASSET_EBOLT:    return parse_ebolt(req, out, why, why_cap);
    default:
        return sh_asset_fail(why, why_cap, "The FX view reads FX, particles, ribbons, flares and electric bolts only.");
    }
}

/* args: {"material": "...", "size": 16..128}. The selection's source flag picks the row. */
static int fx_sprite(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    char name[256];
    long long size = FX_SPRITE_DEF;
    if (!sh_asset_arg_string(req, "material", name, sizeof name) || !name[0])
        return sh_asset_fail(why, why_cap, "Choose a material to preview.");
    sh_asset_arg_int(req, "size", FX_SPRITE_MIN, FX_SPRITE_MAX, &size);
    fx_mat m;
    material_describe(req->kind & ~SH_ASSET_KIND_MASK, name, &m);
    return sprite_json(out, req->kind & ~SH_ASSET_KIND_MASK, &m, (unsigned)size, why, why_cap);
}

static const sh_asset_action g_fx_actions[] = {
    { "parse",  fx_parse  },
    { "sprite", fx_sprite },
    { NULL, NULL }
};

const sh_asset_stage sh_asset_stage_fx = { "fx", g_fx_actions };
