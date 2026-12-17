/* Asset Workbench stage "gameplay" (Track 7, Gameplay & Logic: structured decl reads).
 *
 * One action, `analyze` (no args), reads the selected gameplay decl from the installed archives and answers:
 *   - "table": a `table` decl's curve: flags (clamp, snap, spline), min/max/left/right, the keyed t:v points or
 *     the plain value list, and the value range;
 *   - for every other decl: the inherit parent and its resolved chain, the family's key stats (each with the
 *     ancestor it was inherited from), derived stats that follow a reference (weapon -> ammo -> projectile ->
 *     damage), item lists (ammo clips, encounter members, ...), and every value that names an installed asset
 *     the Workbench lists (verified with sh_imgpreview_lookup), as Related assets;
 *   - for a snapEditorEntityDef: the tile's property sheet page and property IDs, read the way the editor's
 *     native tile resolves them (inherit through sh_editor_sheets_inherit, then sh_editor_sheet_ids), from the
 *     game's own copies;
 *   - "overridePath": where an edited copy of this decl goes in a mod folder (native/<the engine request>).
 *
 * Both decl spellings are read: `key = value;` blocks, and the line form without `=` that breakables use. The
 * stat keys per family come from a census of every installed decl of that type (build 13954591). Every read is
 * bounded by SH_ASSETS_DECL_MAX per decl, at most GP_CHAIN_MAX ancestors per chain, a fixed number of reference
 * probes and related links. Runs on the asset worker thread; touches no engine state. */

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "asset_inspect.h"
#include "decl_tree.h"
#include "editor_sheets.h"

#define GP_CHAIN_MAX     8       /* ancestors read above the selected decl */
#define GP_SHEET_DEPTH   48      /* the editor's own inherit depth for a tile (editor_layout.inc) */
#define GP_DEPTH_MAX     64      /* nested blocks a field path keeps */
#define GP_PATH_MAX      1024
#define GP_FIELDS_MAX    200000
#define GP_VALUE_MAX     512     /* longest value kept for a field */
#define GP_NAME_MAX      256
#define GP_PROBES_MAX    1500    /* distinct values tried as asset names */
#define GP_RELATED_MAX   48
#define GP_LIST_ROWS     64
#define GP_TABLE_MAX     4096    /* curve points kept */
#define GP_BIN_STR_MAX   64      /* printable ASCII runs kept for a binary decl */
#define GP_BIN_STR_LEN   192
#define GP_BIN_HEX_MAX   256     /* bytes shown in the bounded hex preview */

/* ---- the JS type id of each catalog kind (qualifier kinds name the catalog that lists them) ---- */

static const char *const g_type_ids[SH_ASSET_COUNT] = {
    "material", "image", "model", "sound", "fx", "particle", "decal", "snapDef", "entityDef", "module",
    "bmodel", "clipmodel", "material", "sound", "perk", "swf", "light", "projectile", "weapon", "animation",
    "env", "skin", "ribbon", "flare", "ebolt", "icon", "font", "video", "ammo", "upgrade",
    "damage", "explosion", "statusEffect", "throwable", "inventory", "lootDrop", "encounter", "callout",
    "screenShake", "rumble", "table", "impact", "breakable", "sync", "gore", "ai", "skeleton", "light", "model"
};

static const char *gp_type_id(int kind)
{
    kind &= SH_ASSET_KIND_MASK;
    return kind >= 0 && kind < SH_ASSET_COUNT ? g_type_ids[kind] : NULL;
}

/* ---- tokens ---- */

enum { GP_EOF = 0, GP_WORD = 'w', GP_STR = 's' };
typedef struct { const char *p; size_t n; int kind; int nl; } gp_tok;   /* kind: GP_WORD, GP_STR or the punct */
typedef struct { const char *s, *e; } gp_lex;

static int gp_is_punct(int c) { return c == '{' || c == '}' || c == '=' || c == ';' || c == '(' || c == ')' || c == ','; }

static void gp_next(gp_lex *lx, gp_tok *t)
{
    const char *s = lx->s, *e = lx->e;
    int nl = 0;
    for (;;) {
        while (s < e && (unsigned char)*s <= ' ') { if (*s == '\n') nl = 1; s++; }
        if (s + 1 < e && s[0] == '/' && s[1] == '/') { while (s < e && *s != '\n') s++; continue; }
        if (s + 1 < e && s[0] == '/' && s[1] == '*') {
            s += 2;
            while (s + 1 < e && !(s[0] == '*' && s[1] == '/')) { if (*s == '\n') nl = 1; s++; }
            s = s + 1 < e ? s + 2 : e;
            continue;
        }
        break;
    }
    t->nl = nl;
    t->p = s;
    if (s >= e) { t->kind = GP_EOF; t->n = 0; lx->s = e; return; }
    if (*s == '"') {
        const char *q = s + 1;
        while (q < e && *q != '"') { if (*q == '\\' && q + 1 < e) q++; q++; }
        if (q < e) q++;
        t->kind = GP_STR; t->n = (size_t)(q - s); lx->s = q;
        return;
    }
    if (gp_is_punct((unsigned char)*s)) { t->kind = (unsigned char)*s; t->n = 1; lx->s = s + 1; return; }
    const char *q = s;
    while (q < e && (unsigned char)*q > ' ' && *q != '"' && !gp_is_punct((unsigned char)*q) &&
           !(q + 1 < e && q[0] == '/' && (q[1] == '/' || q[1] == '*')))
        q++;
    if (q == s) q++;   /* a lone '/' */
    t->kind = GP_WORD; t->n = (size_t)(q - s); lx->s = q;
}

static void gp_peek(const gp_lex *lx, gp_tok *t) { gp_lex c = *lx; gp_next(&c, t); }

/* ---- a decl flattened to (path, value) fields ---- */

typedef struct { char *key; char *val; } gp_field;
typedef struct { gp_field *f; int n, cap; int oom; int assign; } gp_flat;

static void gp_flat_free(gp_flat *fl)
{
    for (int i = 0; i < fl->n; i++) { free(fl->f[i].key); free(fl->f[i].val); }
    free(fl->f);
    memset(fl, 0, sizeof *fl);
}

/* Copies n bytes as printable ASCII (anything else becomes '?'), so the JSON stays plain. */
static char *gp_dup_ascii(const char *s, size_t n)
{
    char *d = (char *)malloc(n + 1);
    if (!d) return NULL;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        d[i] = (c >= 0x20 && c < 0x7F) ? (char)c : (c == '\t' ? ' ' : '?');
    }
    d[n] = 0;
    return d;
}

static void gp_add(gp_flat *fl, const char *path, size_t path_n, const char *val, size_t val_n)
{
    if (fl->oom || fl->n >= GP_FIELDS_MAX) return;
    if (fl->n == fl->cap) {
        int cap = fl->cap ? fl->cap * 2 : 64;
        gp_field *f = (gp_field *)realloc(fl->f, (size_t)cap * sizeof *f);
        if (!f) { fl->oom = 1; return; }
        fl->f = f; fl->cap = cap;
    }
    if (val_n > GP_VALUE_MAX) val_n = GP_VALUE_MAX;
    gp_field *f = &fl->f[fl->n];
    f->key = gp_dup_ascii(path, path_n);
    f->val = gp_dup_ascii(val, val_n);
    if (!f->key || !f->val) { free(f->key); free(f->val); fl->oom = 1; return; }
    fl->n++;
}

typedef struct { char p[GP_PATH_MAX]; size_t len[GP_DEPTH_MAX]; int depth; size_t n; int over; } gp_path;

static void gp_push(gp_path *pa, const char *seg, size_t n)
{
    if (pa->depth >= GP_DEPTH_MAX || pa->over) { pa->over++; return; }
    pa->len[pa->depth++] = pa->n;
    if (pa->n && pa->n + 1 < sizeof pa->p) pa->p[pa->n++] = '/';
    if (pa->n + n >= sizeof pa->p) n = sizeof pa->p - pa->n - 1;
    memcpy(pa->p + pa->n, seg, n);
    pa->n += n;
    pa->p[pa->n] = 0;
}

static void gp_pop(gp_path *pa)
{
    if (pa->over) { pa->over--; return; }
    if (pa->depth <= 0) return;
    pa->n = pa->len[--pa->depth];
    pa->p[pa->n] = 0;
}

/* The member path of `key` below the current block: "edit/damageParms/maxDamage". */
static size_t gp_join(const gp_path *pa, const char *key, size_t n, char *out, size_t cap)
{
    size_t o = 0;
    if (pa->n && pa->n + 1 < cap) { memcpy(out, pa->p, pa->n); o = pa->n; out[o++] = '/'; }
    if (o + n >= cap) n = cap - o - 1;
    memcpy(out + o, key, n);
    o += n;
    out[o] = 0;
    return o;
}

/* A string token's contents (quotes off); any other token as written. */
static void gp_unquote(const gp_tok *t, const char **p, size_t *n)
{
    *p = t->p; *n = t->n;
    if (t->kind == GP_STR && t->n >= 2) { *p = t->p + 1; *n = t->n - 2; }
}

/* Flattens both decl spellings: `key = value;`, `key = { }`, `key { }`, `key "name" { }`, and the line form
 * `key value` (a statement ends at ';', '}' or a new line). The outer braces are the decl's own. */
static void gp_flatten(const char *text, size_t len, gp_flat *fl)
{
    gp_lex lx = { text, text + len };
    gp_tok t, u;
    gp_path pa;
    char key[GP_PATH_MAX];
    sh_text_buf val = {0};
    int root = 0;
    memset(&pa, 0, sizeof pa);
    memset(fl, 0, sizeof *fl);
    for (const char *c = text; c < text + len; c++) if (*c == '=') { fl->assign = 1; break; }
    for (;;) {
        gp_next(&lx, &t);
        if (t.kind == GP_EOF || fl->oom) break;
        if (t.kind == '{') { if (!root) root = 1; else gp_push(&pa, "_", 1); continue; }
        if (t.kind == '}') { gp_pop(&pa); continue; }
        if (t.kind != GP_WORD && t.kind != GP_STR) continue;
        const char *kp; size_t kn;
        gp_unquote(&t, &kp, &kn);
        gp_peek(&lx, &u);
        int had_eq = u.kind == '=';
        if (had_eq) { gp_next(&lx, &u); gp_peek(&lx, &u); }
        if (u.kind == '{') { gp_next(&lx, &u); gp_push(&pa, kp, kn); continue; }
        if (u.kind == GP_STR && t.kind == GP_WORD) {
            /* A named block: `anim "clip" {`. */
            gp_lex look = lx;
            gp_tok s, b;
            gp_next(&look, &s);
            gp_next(&look, &b);
            if (b.kind == '{') {
                char seg[GP_PATH_MAX];
                size_t sn = kn < sizeof seg - 2 ? kn : sizeof seg - 2;
                memcpy(seg, kp, sn);
                seg[sn++] = ' ';
                size_t rest = s.n < sizeof seg - sn - 1 ? s.n : sizeof seg - sn - 1;
                memcpy(seg + sn, s.p, rest);
                lx = look;
                gp_push(&pa, seg, sn + rest);
                continue;
            }
        }
        /* A value statement. */
        val.n = 0;
        if (val.p) val.p[0] = 0;
        int paren = 0, count = 0, single_str = 0;
        const char *sp = NULL; size_t sn = 0;
        for (;;) {
            gp_peek(&lx, &u);
            if (u.kind == GP_EOF) break;
            if (paren == 0 && u.kind == ';') { gp_next(&lx, &u); break; }
            if (paren == 0 && u.kind == '}') break;
            /* A new line ends a statement, unless the value has not started after an `=`. A bare member
             * (`LeftFoot`) is a key with no value. */
            if (paren == 0 && u.nl && (count || !had_eq)) break;
            if (paren == 0 && u.kind == '{') {
                if (!count) { gp_next(&lx, &u); gp_push(&pa, kp, kn); count = -1; }
                break;
            }
            gp_next(&lx, &u);
            if (u.kind == '(') paren++;
            if (u.kind == ')' && paren) paren--;
            if (count) sh_text_append(&val, " ", 1);
            sh_text_append(&val, u.p, u.n);
            if (!count && u.kind == GP_STR) { single_str = 1; gp_unquote(&u, &sp, &sn); }
            else single_str = 0;
            count++;
        }
        if (val.oom) { fl->oom = 1; break; }
        if (count < 0) continue;
        size_t n = gp_join(&pa, kp, kn, key, sizeof key);
        if (single_str && count == 1) gp_add(fl, key, n, sp, sn);
        else gp_add(fl, key, n, val.p ? val.p : "", val.n);
    }
    free(val.p);
}

static const char *gp_flat_get(const gp_flat *fl, const char *path)
{
    for (int i = 0; i < fl->n; i++) if (_stricmp(fl->f[i].key, path) == 0) return fl->f[i].val;
    return NULL;
}

/* ---- the selected decl and its inherit chain ---- */

typedef struct {
    int n;                                   /* levels: 0 is the decl itself */
    char name[GP_CHAIN_MAX + 1][GP_NAME_MAX];
    gp_flat flat[GP_CHAIN_MAX + 1];
    char missing[GP_NAME_MAX];               /* an inherit the archives do not hold */
    int cycle, cut;                          /* an inherit loop; the chain is longer than GP_CHAIN_MAX */
} gp_chain;

static void gp_chain_free(gp_chain *c)
{
    for (int i = 0; i < c->n; i++) gp_flat_free(&c->flat[i]);
    c->n = 0;
}

static void gp_copy_name(char *out, const char *s)
{
    size_t n = strlen(s);
    if (n >= GP_NAME_MAX) n = GP_NAME_MAX - 1;
    memcpy(out, s, n);
    out[n] = 0;
}

/* Reads `name` of `kind` (with its source flag) whole. 1 with *text owned; 0 when absent or unreadable. */
static int gp_read(int kind, const char *name, unsigned char **text, size_t *len, sh_imgpreview_record *rec)
{
    sh_imgpreview_record local;
    *text = NULL; *len = 0;
    return sh_imgpreview_read_record(kind, name, SH_ASSETS_DECL_MAX, rec ? rec : &local, text, len)
        == SH_IMGPREVIEW_READ_OK;
}

/* Level 0 from `text`; ancestors through `inherit`, read with the same kind. */
static void gp_chain_load(gp_chain *c, int kind, const char *name, const char *text, size_t len)
{
    memset(c, 0, sizeof *c);
    gp_copy_name(c->name[0], name);
    gp_flatten(text, len, &c->flat[0]);
    c->n = 1;
    for (;;) {
        const char *parent = gp_flat_get(&c->flat[c->n - 1], "inherit");
        if (!parent || !parent[0]) break;
        for (int i = 0; i < c->n; i++) if (_stricmp(c->name[i], parent) == 0) { c->cycle = 1; return; }
        if (c->n > GP_CHAIN_MAX) { c->cut = 1; return; }
        unsigned char *bytes = NULL;
        size_t n = 0;
        if (!gp_read(kind, parent, &bytes, &n, NULL)) { gp_copy_name(c->missing, parent); return; }
        gp_copy_name(c->name[c->n], parent);
        gp_flatten((const char *)bytes, n, &c->flat[c->n]);
        free(bytes);
        c->n++;
    }
}

/* Reads `name` of `kind` and its chain; 0 when the decl is not installed. */
static int gp_chain_read(gp_chain *c, int kind, const char *name)
{
    unsigned char *bytes = NULL;
    size_t n = 0;
    memset(c, 0, sizeof *c);
    if (!name || !name[0] || !gp_read(kind, name, &bytes, &n, NULL)) return 0;
    gp_chain_load(c, kind, name, (const char *)bytes, n);
    free(bytes);
    return 1;
}

/* The nearest level's value of `path` (and that level, when asked). */
static const char *gp_get(const gp_chain *c, const char *path, int *level)
{
    for (int i = 0; i < c->n; i++) {
        const char *v = gp_flat_get(&c->flat[i], path);
        if (v) { if (level) *level = i; return v; }
    }
    return NULL;
}

/* ---- references: values that name an asset the Workbench lists ---- */

typedef struct { int kind; char name[GP_NAME_MAX]; } gp_ref;

/* A value worth looking up: one token with a lower-case letter, not a string-table tag or NULL. */
static int gp_ref_candidate(const char *v)
{
    size_t n = strlen(v);
    int lower = 0;
    if (n < 2 || n >= GP_NAME_MAX || v[0] == '#' || _stricmp(v, "NULL") == 0) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)v[i];
        if (c <= ' ' || c == '"' || c == '(' || c == ')' || c == '?') return 0;
        if (c >= 'a' && c <= 'z') lower = 1;
    }
    return lower;
}

/* Key hints, in order: a member whose name contains `sub` names one of `kinds` first. */
static const struct { const char *sub; signed char kinds[4]; } g_hints[] = {
    { "impacteffect", { SH_ASSET_IMPACT, -1 } },
    { "sound",        { SH_ASSET_SOUND, -1 } },
    { "snd",          { SH_ASSET_SOUND, -1 } },
    { "stinger",      { SH_ASSET_SOUND, -1 } },
    { "particle",     { SH_ASSET_PARTICLE, -1 } },
    { "ribbon",       { SH_ASSET_RIBBON, -1 } },
    { "fx",           { SH_ASSET_FX, -1 } },
    { "md6",          { SH_ASSET_MODEL, -1 } },
    { "model",        { SH_ASSET_MODEL, SH_ASSET_BMODEL, SH_ASSET_CLIPMODEL, -1 } },
    { "skin",         { SH_ASSET_SKIN, -1 } },
    { "anim",         { SH_ASSET_ANIMATION, -1 } },
    { "reticle",      { SH_ASSET_ICON, -1 } },
    { "icon",         { SH_ASSET_MATERIAL, SH_ASSET_IMAGE, SH_ASSET_ICON, -1 } },
    { "image",        { SH_ASSET_MATERIAL, SH_ASSET_IMAGE, SH_ASSET_ICON, -1 } },
    { "material",     { SH_ASSET_MATERIAL, SH_ASSET_IMAGE, -1 } },
    { "mtr",          { SH_ASSET_MATERIAL, -1 } },
    { "decal",        { SH_ASSET_MATERIAL, SH_ASSET_DECALATLAS, -1 } },
    { "table",        { SH_ASSET_TABLE, -1 } },
    { "rumble",       { SH_ASSET_TABLE, SH_ASSET_RUMBLE, -1 } },
    { "shake",        { SH_ASSET_SCREENSHAKE, -1 } },
    { "damage",       { SH_ASSET_DAMAGE, -1 } },
    { "projectile",   { SH_ASSET_PROJECTILE, -1 } },
    { "ammo",         { SH_ASSET_AMMO, -1 } },
    { "weapon",       { SH_ASSET_WEAPON, -1 } },
    { "entity",       { SH_ASSET_ENTITYDEF, -1 } },
    { "gore",         { SH_ASSET_GORE, -1 } },
    { "wound",        { SH_ASSET_GORE, -1 } },
    { "sync",         { SH_ASSET_SYNC, -1 } },
    { "encounter",    { SH_ASSET_ENCOUNTER, -1 } },
    { "explosion",    { SH_ASSET_EXPLOSION, -1 } },
    { "statuseffect", { SH_ASSET_STATUSEFFECT, -1 } },
    { "loot",         { SH_ASSET_LOOTDROP, -1 } },
    { "droppable",    { SH_ASSET_LOOTDROP, -1 } },
    { "perk",         { SH_ASSET_PERK, -1 } },
    { "upgrade",      { SH_ASSET_UPGRADE, -1 } },
    { "throwable",    { SH_ASSET_THROWABLE, -1 } },
    { "inventory",    { SH_ASSET_INVENTORY, -1 } },
    { "faction",      { SH_ASSET_AI, -1 } },
    { "behavior",     { SH_ASSET_AI, -1 } },
    { "fsm",          { SH_ASSET_AI, -1 } },
    { "articulatedfigure", { SH_ASSET_SKELETON, -1 } },
    { "skeleton",     { SH_ASSET_SKELETON, -1 } },
    { "env",          { SH_ASSET_ENV, -1 } },
    { "flare",        { SH_ASSET_FLARE, -1 } },
    { "callout",      { SH_ASSET_CALLOUT, -1 } },
    { "item",         { SH_ASSET_INVENTORY, -1 } }
};

/* Every other listed catalog, for a path-shaped value no hint placed. */
static const signed char g_general[] = {
    SH_ASSET_ENTITYDEF, SH_ASSET_FX, SH_ASSET_PARTICLE, SH_ASSET_MODEL, SH_ASSET_DAMAGE, SH_ASSET_PROJECTILE,
    SH_ASSET_AMMO, SH_ASSET_WEAPON, SH_ASSET_TABLE, SH_ASSET_IMPACT, SH_ASSET_GORE, SH_ASSET_SYNC, SH_ASSET_RUMBLE,
    SH_ASSET_SCREENSHAKE, SH_ASSET_STATUSEFFECT, SH_ASSET_EXPLOSION, SH_ASSET_LOOTDROP, SH_ASSET_PERK,
    SH_ASSET_UPGRADE, SH_ASSET_INVENTORY, SH_ASSET_THROWABLE, SH_ASSET_ENCOUNTER, SH_ASSET_CALLOUT, SH_ASSET_AI,
    SH_ASSET_SKELETON, SH_ASSET_BREAKABLE, SH_ASSET_ANIMATION, SH_ASSET_SKIN, SH_ASSET_ENV, SH_ASSET_RIBBON,
    SH_ASSET_FLARE, SH_ASSET_EBOLT, SH_ASSET_ICON, SH_ASSET_SNAPDEF, SH_ASSET_MATERIAL, SH_ASSET_IMAGE,
    SH_ASSET_DECALATLAS, SH_ASSET_LIGHT, SH_ASSET_SWF, SH_ASSET_FONT, SH_ASSET_CLIPMODEL, SH_ASSET_BMODEL,
    SH_ASSET_MODULE, SH_ASSET_SOUND
};

/* The member name a key's value belongs to: the last segment, or the list's own name for `list/item[3]`. */
static void gp_leaf(const char *key, char *out, size_t cap)
{
    const char *end = key + strlen(key), *s = end;
    while (s > key && s[-1] != '/') s--;
    if ((size_t)(end - s) > 5 && _strnicmp(s, "item[", 5) == 0 && s > key) {
        end = s - 1;
        s = end;
        while (s > key && s[-1] != '/') s--;
    }
    size_t n = (size_t)(end - s);
    const char *b = (const char *)memchr(s, '[', n);
    if (b) n = (size_t)(b - s);
    if (n >= cap) n = cap - 1;
    for (size_t i = 0; i < n; i++) out[i] = (char)tolower((unsigned char)s[i]);
    out[n] = 0;
}

/* A row the browser lists: the first unhidden row of the name, either source. */
static int gp_lookup(int kind, const char *name, gp_ref *out)
{
    static const int flags[3] = { 0, SH_ASSET_FLAG_SNAPMAP, SH_ASSET_FLAG_CAMPAIGN };
    sh_imgpreview_record rec;
    for (int i = 0; i < 3; i++) {
        if (!sh_imgpreview_lookup(kind | flags[i], name, &rec)) return 0;
        if (rec.hidden) continue;
        int k = rec.kind;
        if (k == SH_ASSET_LIGHTATLAS) k = SH_ASSET_LIGHT;
        else if (k == SH_ASSET_PARTMESH) k = SH_ASSET_MODEL;
        else if (k == SH_ASSET_VTONLY) k = SH_ASSET_MATERIAL;
        else if (k == SH_ASSET_SNDBANK) k = SH_ASSET_SOUND;
        if (k < 0 || k >= SH_ASSET_COUNT) return 0;
        out->kind = k;
        gp_copy_name(out->name, rec.name ? rec.name : name);
        return 1;
    }
    return 0;
}

/* Resolves `value` of member `key` to a listed asset, trying the key's hinted catalogs first, then (for a
 * path-shaped value) every listed catalog. The selected decl itself is never its own reference. */
static int gp_resolve(const char *key, const char *value, int self_kind, const char *self_name, gp_ref *out)
{
    char leaf[GP_NAME_MAX];
    signed char tried[SH_ASSET_COUNT];
    int sound_hint = 0;
    if (!value || !gp_ref_candidate(value)) return 0;
    memset(tried, 0, sizeof tried);
    gp_leaf(key, leaf, sizeof leaf);
    for (int pass = 0; pass < 2; pass++) {
        int count = pass ? (int)sizeof g_general : (int)(sizeof g_hints / sizeof g_hints[0]);
        if (pass && !strchr(value, '/') && !strchr(value, '.')) break;
        for (int h = 0; h < count; h++) {
            const signed char *ks = pass ? &g_general[h] : g_hints[h].kinds;
            int nk = pass ? 1 : 4;
            if (!pass && !strstr(leaf, g_hints[h].sub)) continue;
            for (int i = 0; i < nk && ks[i] >= 0; i++) {
                int k = ks[i];
                if (tried[k]) continue;
                tried[k] = 1;
                if (k == SH_ASSET_SOUND && !pass) sound_hint = 1;
                if (k == self_kind && _stricmp(value, self_name) == 0) continue;
                if (gp_lookup(k, value, out)) return !(out->kind == self_kind && _stricmp(out->name, self_name) == 0);
            }
        }
    }
    /* A Wwise event with no sound decl, named by a sound member: listed under Sounds as written. */
    if (sound_hint && sh_imgpreview_has(SH_ASSET_SOUND, value)) {
        out->kind = SH_ASSET_SOUND;
        gp_copy_name(out->name, value);
        return 1;
    }
    return 0;
}

static void gp_json_ref(sh_text_buf *out, const gp_ref *r)
{
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "type", 0);  sh_asset_json_string(out, gp_type_id(r->kind));
    sh_asset_json_key(out, "path", 1);  sh_asset_json_string(out, r->name);
    sh_text_append(out, "}", 1);
}

/* ---- per-family stats and lists (keys from the installed decls' census) ---- */

typedef struct { const char *label, *path; } gp_stat;
typedef struct { const char *label, *sub; } gp_col;
typedef struct { const char *title, *base; gp_col cols[4]; } gp_list;
typedef struct { const char *decl_type; const gp_stat *stats; const gp_list *lists; } gp_family;

#define END_STATS { NULL, NULL }
#define END_LISTS { NULL, NULL, { { NULL, NULL } } }

static const gp_stat s_weapon[] = {
    { "Display name", "edit/displayName" }, { "Category", "edit/weaponCategory" },
    { "Trigger", "edit/triggerMode" }, { "Fire interval (ms)", "edit/firingInterval" },
    { "Ammo", "edit/initialAmmoDecl" }, { "Clip size", "edit/validAmmoClips/item[0]/clipSize" },
    { "Spread", "edit/spreadParams/spread" }, { "Max range", "edit/maxRange" },
    { "Optimal range from", "edit/minOptimalRange" }, { "Optimal range to", "edit/maxOptimalRange" },
    { "Selection group", "edit/weaponSelectionGroup" }, { "Reticle", "edit/reticle" },
    { "Hands model", "edit/handsModelMD6" }, { "World model", "edit/thirdPersonMD6" },
    { "Weapon FX", "edit/weaponFX" }, { "Weapon entity", "edit/weaponEntityDef" }, { "Entity", "edit/entityDef" },
    { "Melee", "edit/meleeProjectile" }, END_STATS };
static const gp_list l_weapon[] = {
    { "Ammo clips", "edit/validAmmoClips", { { "Ammo", "validAmmoDecl" }, { "Clip type", "clipType" }, { "Size", "clipSize" } } },
    END_LISTS };

static const gp_stat s_damage[] = {
    { "Name", "edit/damageParms/damageName" }, { "Min damage", "edit/damageParms/minDamage" },
    { "Max damage", "edit/damageParms/maxDamage" }, { "Radius", "edit/damageParms/radius" },
    { "Inner radius", "edit/damageParms/radiusInner" }, { "Damage types", "edit/damageParms/damageTypes" },
    { "Source", "edit/damageParms/damageSource" }, { "Knockback", "edit/damageParms/knockBack" },
    { "Player scale", "edit/damageParms/playerDamageScale" }, { "Self scale", "edit/damageParms/selfDamageScale" },
    { "Ragdoll impulse", "edit/damageParms/ragdollImpulseMag" }, { "Intensity", "edit/damageParms/intensity" },
    { "Weapon damage type", "edit/damageParms/weaponDamageType" }, { "Gore behavior", "edit/damageParms/declGoreBehavior" },
    { "Hit sound", "edit/damageParms/damageSoundWhenLocalPlayerIsHit" }, { "Damage icon", "edit/damageParms/damageIcon" },
    END_STATS };

static const gp_stat s_projectile[] = {
    { "Damage", "edit/damageDecl" }, { "Splash damage", "edit/splashDamageDecl" }, { "Hitscan", "edit/hitscan" },
    { "Speed", "edit/notHitscanInfo/speed" }, { "Max range", "edit/maxRange" },
    { "Impact effects", "edit/impactEffectTable" }, { "FX", "edit/fxDecl" }, { "Fire sound", "edit/fireSound" },
    { "Fly sound", "edit/notHitscanInfo/flySound" }, { "Explode sound", "edit/notHitscanInfo/explodeSound" },
    { "Projectile entity", "edit/notHitscanInfo/entityDef" },
    { "No gravity", "edit/notHitscanInfo/physicsProperties/noGravity" },
    { "Fuse from (ms)", "edit/notHitscanInfo/grenadeInfo/minDetonationDelay" },
    { "Fuse to (ms)", "edit/notHitscanInfo/grenadeInfo/maxDetonationDelay" }, { "Tracers", "edit/tracerInfo/tracers" },
    END_STATS };
static const gp_list l_projectile[] = {
    { "Tracer ribbons", "edit/tracerInfo/ribbonDecls", { { "Ribbon", "ribbonDecl" } } }, END_LISTS };

static const gp_stat s_ammo[] = {
    { "Display name", "edit/displayName" }, { "Max count", "edit/maxCount" }, { "Starting count", "edit/count" },
    { "Low warning at", "edit/lowAmmoWarningCount" }, { "Projectile", "edit/projectileDecl" },
    { "Shared pool", "edit/sharedAmmoPoolDecl" }, { "Ammo type", "edit/ammoType" }, { "Entity", "edit/entityDef" },
    { "Low-ammo sound", "edit/lowAmmoWarningSound" }, END_STATS };

static const gp_stat s_perk[] = {
    { "Display name", "edit/displayName" }, { "Description", "edit/description" }, { "Item", "edit/item" },
    { "Flags", "edit/descriptionFlags" }, { "Icon", "edit/iconMaterial" }, { "Completed icon", "edit/completedIconMat" },
    { "Build points", "edit/schematicData/buildPoints" }, { "Auto activate", "edit/autoActivate" }, END_STATS };
static const gp_list l_perk[] = {
    { "Upgrades", "edit/upgrades", { { "Upgrade", "" } } }, { "Stats", "edit/addStats", { { "Stat", "" } } }, END_LISTS };

static const gp_stat s_upgrade[] = {
    { "Display name", "edit/displayName" }, { "Description", "edit/description" },
    { "Award condition", "edit/awardCondition" }, { "Fire mode", "edit/fireMode" },
    { "Modifiers", "edit/modifiersWeapon/num" }, END_STATS };
static const gp_list l_upgrade[] = {
    { "Weapon modifiers", "edit/modifiersWeapon", { { "Type", "type" }, { "Integer", "data/valueInt" },
      { "Decl", "data/valueDecl" }, { "FX", "data/valueDeclFX" } } }, END_LISTS };

static const gp_stat s_explosion[] = {
    { "Damage", "edit/explosionDamage" }, { "FX entity", "edit/fxEntityDef" }, { "Fires", "edit/numFires" },
    { "Fire duration", "edit/fireDuration" }, { "Fire radius", "edit/fireRadius" },
    { "Heat duration", "edit/heatSourceDuration" }, { "Intensity", "edit/explosionIntensity" }, END_STATS };

static const gp_stat s_status[] = {
    { "Display name", "edit/displayName" }, { "Class", "edit/effectClass" }, { "Duration (ms)", "edit/lifeTimeMS" },
    { "FX", "edit/fxDecl" }, { "Start sound", "edit/startUsingSound" }, { "Stop sound", "edit/stopUsingSound" },
    { "Running-out sound", "edit/runningOutSound" }, { "In multiplayer", "edit/supportedInMP" }, END_STATS };

static const gp_stat s_throwable[] = {
    { "Display name", "edit/displayName" }, { "Projectile", "edit/projectileDecl" }, { "Max count", "edit/maxCount" },
    { "Cooldown (ms)", "edit/quickUseCoolDown" }, { "Use", "edit/itemUse" }, { "Hands model", "edit/handsModelMD6" },
    { "Icon", "edit/quickIcon" }, { "Recharge sound", "edit/rechargeSound" }, END_STATS };

static const gp_stat s_inventory[] = {
    { "Display name", "edit/displayName" }, { "Use", "edit/itemUse" }, { "Class", "edit/inventoryClass" },
    { "Usable", "edit/usable" }, { "Stackable", "edit/stackable" }, { "Droppable", "edit/droppable" },
    { "Remove on use", "edit/removeOnUse" }, END_STATS };
static const gp_list l_inventory[] = {
    { "Upgrades", "edit/upgrades", { { "Upgrade", "" } } },
    { "Perks on pickup", "edit/givePerksOnReceive", { { "Perk", "" } } }, END_LISTS };

static const gp_stat s_loot[] = {
    { "Item type", "edit/itemType" }, { "Gives", "edit/decl" }, { "Entity", "edit/entityDef" },
    { "Drop mode", "edit/dropMode" }, { "Chance from", "edit/item_dropChanceMin" },
    { "Chance to", "edit/item_dropChanceMax" }, { "Max drop", "edit/item_maxDrop" },
    { "Amount rule", "edit/item_amt_calc" }, { "Restriction", "edit/dropRestriction" }, END_STATS };

static const gp_stat s_encounter[] = {
    { "Display name", "edit/displayStringId" }, { "Description", "edit/descriptionStringId" },
    { "Members", "edit/memberList/num" }, { "Ends when", "edit/endCondition" }, END_STATS };
static const gp_list l_encounter[] = {
    { "Members", "edit/memberList", { { "AI type", "memberType" }, { "Spawn", "numToSpawn" },
      { "Max active", "maxNumActive" }, { "Archetype", "memberArchetype" } } }, END_LISTS };

static const gp_stat s_enctable[] = {
    { "Table type", "edit/encounterTableType" }, { "Difficulty", "edit/difficulty" },
    { "Entries", "edit/weightedEncounterTable/num" }, END_STATS };
static const gp_list l_enctable[] = {
    { "Encounters", "edit/weightedEncounterTable", { { "Encounter", "encounter" }, { "Weight", "weight" } } }, END_LISTS };

static const gp_stat s_callout[] = {
    { "Text", "edit/text" }, { "Sub text", "edit/subText" }, { "Sound", "edit/sound" }, { "Stinger", "edit/soundStinger" },
    { "Personal", "edit/personal" }, { "All personal", "edit/allPersonal" }, { "Priority", "edit/priorityOverride" },
    END_STATS };

static const gp_stat s_advshake[] = {
    { "Duration (ms)", "edit/shakeTimeMS" }, { "Rotation curve", "edit/rotationShakeParam/amplitudeTable" },
    { "Rotation Hz from", "edit/rotationShakeParam/minFrequencyHz" },
    { "Rotation Hz to", "edit/rotationShakeParam/maxFrequencyHz" },
    { "Translation curve", "edit/translationShakeParam/amplitudeTable" },
    { "Translation Hz from", "edit/translationShakeParam/minFrequencyHz" },
    { "Translation Hz to", "edit/translationShakeParam/maxFrequencyHz" }, END_STATS };

static const gp_stat s_shake[] = {
    { "Duration (ms)", "edit/shakeDuration" }, { "Method", "edit/camShakeMethod" },
    { "Scale power", "edit/shakeScalePower" }, { "Max scale", "edit/playerMaxShakeScale" },
    { "Max pitch", "edit/maxShakeAngles/pitch" }, { "Max yaw", "edit/maxShakeAngles/yaw" },
    { "Max roll", "edit/maxShakeAngles/roll" }, END_STATS };
static const gp_list l_shake[] = {
    { "Shake modes", "edit/shakeViewInfoList", { { "Mode", "camShakeMode" } } }, END_LISTS };

static const gp_stat s_rumble[] = {
    { "Duration (s)", "edit/durationSec" }, { "Low motor", "edit/rumbleLow" }, { "High motor", "edit/rumbleHigh" },
    { "Inner radius", "edit/innerRadius" }, { "Outer radius", "edit/outerRadius" }, { "Priority", "edit/priority" },
    { "Looping", "edit/looping" }, END_STATS };

static const gp_stat s_impact[] = {
    { "Default sound", "edit/defaultEffect/sndImpact" }, { "Default particle", "edit/defaultEffect/particleImpact/item[0]" },
    { "Default decal", "edit/defaultEffect/decalMaterial/item[0]" }, { "Flesh sound", "edit/fleshEffect/sndImpact" },
    { "Flesh particle", "edit/fleshEffect/particleImpact/item[0]" }, END_STATS };

static const gp_stat s_breakable[] = {
    { "Model", "model" }, { "Bounciness", "bouncyness" }, { "Gravity", "gravity" },
    { "Max simulation (ms)", "maxSimulationTime" }, { "Linear friction", "linearFriction" },
    { "Angular friction", "angularFriction" }, { "Trail particle", "trail/particleTrail" }, END_STATS };

static const gp_stat s_sync[] = {
    { "Flags", "edit/syncFlags" }, { "Filter", "edit/syncFilter" }, { "Max yaw delta", "edit/validation/yawDeltaMax" },
    { "Max height", "edit/validation/maxRadiusZ" }, { "Stat", "edit/syncStats/item[0]" }, END_STATS };
static const gp_list l_sync[] = {
    { "Animations", "edit/animations/anims", { { "State", "stateName" }, { "Subweb", "subwebName" } } }, END_LISTS };

static const gp_stat s_wounds[] = {
    { "Wound type", "edit/woundType" }, { "Spray FX", "edit/visuals/goreSpray/sprayFX" },
    { "Clipping spheres", "edit/visuals/clippingSpheres/num" }, END_STATS };
static const gp_list l_wounds[] = {
    { "Damage groups", "edit/damageRequirements/damageGroups", { { "Group", "" } } }, END_LISTS };

static const gp_stat s_gorebehavior[] = {
    { "Gore type", "edit/goreType" }, { "Gib impulse", "edit/gibImpulse" }, { "Min impulse", "edit/minImpulse" },
    { "Max impulse", "edit/maxImpulse" }, { "Limbs from", "edit/multiGibInfo/minLimbsToRemove" },
    { "Limbs to", "edit/multiGibInfo/maxLimbsToRemove" }, { "Weapon gore", "edit/weaponSpecificGoreType" },
    { "Blood radius", "edit/bloodRadius" }, END_STATS };

static const gp_stat s_goregraph[] = {
    { "Splatter decal", "edit/object/damageSplatterDecals/item[0]/decalMat" }, END_STATS };

static const gp_stat s_aibehavior[] = {
    { "Monster type", "edit/monsterType" }, { "Movement graph", "edit/movementBehaviors/movementGraph" },
    { "Pain graph", "edit/damageBehaviors/painGraph" }, { "Stagger (ms)", "edit/damageBehaviors/staggerLength" },
    { "FSM layers", "edit/aiFSMManagerDeclLayersConfig" },
    { "Traversal", "edit/traversalBehaviors/traversalMonsterType" }, END_STATS };

static const gp_stat s_faction[] = {
    { "Name", "edit/factionNameId" }, { "Parent", "edit/parentFaction" },
    { "Relationships", "edit/relationships/relationships/num" }, END_STATS };
static const gp_list l_faction[] = {
    { "Relationships", "edit/relationships/relationships", { { "Faction", "otherFaction" }, { "Attitude", "attitude" } } },
    END_LISTS };

/* A path starting with '#' counts that member's occurrences (repeated blocks such as an FSM's graphs). */
static const gp_stat s_fsm[] = {
    { "State graphs", "#edit/subGraphs/subGraph/object/object/name" },
    { "States", "#edit/subGraphs/subGraph/nodes/node/object/object/name" },
    { "First graph", "edit/subGraphs/subGraph/object/object/name" }, { "Layer", "edit/layers/layer" }, END_STATS };

static const gp_stat s_entitydef[] = {
    { "Class", "class" }, { "Model", "edit/renderModelInfo/model" }, { "Anim web", "edit/animWeb" },
    { "FX", "edit/fxDecl" }, { "Health", "edit/aiHealth/components/components[0]/starting" },
    { "Collision", "edit/clipModelInfo/type" }, { "Team", "edit/team" },
    { "Ragdoll", "edit/afProperties/articulatedFigure" }, { "Projectile", "edit/projectileDecl" },
    { "Use component", "edit/useableComponentDecl" }, END_STATS };

static const gp_stat s_snapdef[] = {
    { "Display name", "edit/displayNameTag" }, { "Description", "edit/displayDescriptionTag" },
    { "Entity", "edit/entityDef" }, { "Tile image", "edit/previewImage" }, { "Category", "edit/categoryNameTag" },
    { "Meta category", "edit/metaCategoryNameTag" }, { "Placement", "edit/placementFlags" },
    { "Editor model", "edit/renderInfo/renderModelName" }, { "Model icon", "edit/renderInfo/modelIcon" }, END_STATS };
static const gp_list l_snapdef[] = {
    { "Inputs", "edit/inputs", { { "Input", "" } } }, { "Outputs", "edit/outputs", { { "Output", "" } } }, END_LISTS };

static const gp_stat s_none[] = { END_STATS };
static const gp_list l_none[] = { END_LISTS };

static const gp_family g_families[] = {
    { "weapon", s_weapon, l_weapon },          { "damage", s_damage, l_none },
    { "projectile", s_projectile, l_projectile }, { "ammo", s_ammo, l_none },
    { "perks", s_perk, l_perk },               { "upgrade", s_upgrade, l_upgrade },
    { "explosion", s_explosion, l_none },      { "statusEffect", s_status, l_none },
    { "throwable", s_throwable, l_none },      { "inventoryItem", s_inventory, l_inventory },
    { "lootDrop", s_loot, l_none },            { "snapAIEncounter", s_encounter, l_encounter },
    { "snapAIEncounterTable", s_enctable, l_enctable }, { "gameEventCallout", s_callout, l_none },
    { "advancedScreenViewShake", s_advshake, l_none }, { "screenViewShake", s_shake, l_shake },
    { "rumble", s_rumble, l_none },            { "projectileImpactEffect", s_impact, l_none },
    { "breakable", s_breakable, l_none },      { "syncInteractions", s_sync, l_sync },
    { "gorewounds", s_wounds, l_wounds },      { "goreBehavior", s_gorebehavior, l_none },
    { "goreGraph", s_goregraph, l_none },      { "aiBehavior", s_aibehavior, l_none },
    { "faction", s_faction, l_faction },       { "aiFSMManager", s_fsm, l_none },
    { "entityDef", s_entitydef, l_none },
    { "snapEditorEntityDef", s_snapdef, l_snapdef }
};

static const gp_family *gp_family_of(const char *decl_type)
{
    for (int i = 0; decl_type && i < (int)(sizeof g_families / sizeof g_families[0]); i++)
        if (strcmp(g_families[i].decl_type, decl_type) == 0) return &g_families[i];
    return NULL;
}

/* ---- JSON pieces ---- */

static void gp_json_number(sh_text_buf *out, double v)
{
    char n[48];
    if (!isfinite(v)) { sh_text_append_str(out, "0"); return; }
    _snprintf_s(n, sizeof n, _TRUNCATE, "%.9g", v);
    sh_text_append_str(out, n);
}


typedef struct {
    sh_text_buf *out;
    int self_kind;
    const char *self_name;
} gp_ctx;

static char *(*gp_label)(const char *tag);
void sh_asset_gameplay_labels(char *(*lookup)(const char *tag)) { gp_label = lookup; }

/* {"label","key","value"[,"from"][,"ref"][,"via"]}; `comma` before it. `from`: the ancestor the value is
 * inherited from; `via`: the decl a derived value was read from. */
static void gp_json_stat_via(gp_ctx *g, int comma, const char *label, const char *key, const char *value, const char *from,
                             const gp_ref *via)
{
    gp_ref r;
    if (comma) sh_text_append(g->out, ",", 1);
    sh_text_append(g->out, "{", 1);
    sh_asset_json_key(g->out, "label", 0); sh_asset_json_string(g->out, label);
    sh_asset_json_key(g->out, "key", 1);   sh_asset_json_string(g->out, key);
    sh_asset_json_key(g->out, "value", 1); sh_asset_json_string(g->out, value);
    if (gp_label && value && !_strnicmp(value, "#str_", 5)) {
        char *caption = gp_label(value);
        if (caption && *caption && _stricmp(caption, value)) {
            sh_asset_json_key(g->out, "caption", 1);
            sh_asset_json_string(g->out, caption);
        }
        free(caption);
    }
    if (from) { sh_asset_json_key(g->out, "from", 1); sh_asset_json_string(g->out, from); }
    if (gp_resolve(key, value, g->self_kind, g->self_name, &r)) { sh_asset_json_key(g->out, "ref", 1); gp_json_ref(g->out, &r); }
    if (via) { sh_asset_json_key(g->out, "via", 1); gp_json_ref(g->out, via); }
    sh_text_append(g->out, "}", 1);
}

static void gp_json_stat(gp_ctx *g, int comma, const char *label, const char *key, const char *value, const char *from)
{
    gp_json_stat_via(g, comma, label, key, value, from, NULL);
}

static void gp_via(gp_ref *v, int kind, const char *name)
{
    v->kind = kind;
    gp_copy_name(v->name, name);
}

static void gp_json_stats(gp_ctx *g, const gp_chain *c, const gp_stat *stats)
{
    int n = 0;
    sh_asset_json_key(g->out, "stats", 1);
    sh_text_append(g->out, "[", 1);
    for (int i = 0; stats && stats[i].label; i++) {
        int level = 0;
        if (stats[i].path[0] == '#') {
            char count[16];
            int found = 0;
            for (level = 0; level < c->n && !found; level++) {
                for (int f = 0; f < c->flat[level].n; f++) found += _stricmp(c->flat[level].f[f].key, stats[i].path + 1) == 0;
                if (found) break;
            }
            if (!found) continue;
            _snprintf_s(count, sizeof count, _TRUNCATE, "%d", found);
            gp_json_stat(g, n++ > 0, stats[i].label, stats[i].path + 1, count, level ? c->name[level] : NULL);
            continue;
        }
        const char *v = gp_get(c, stats[i].path, &level);
        if (!v) continue;
        gp_json_stat(g, n++ > 0, stats[i].label, stats[i].path, v, level ? c->name[level] : NULL);
    }
    sh_text_append(g->out, "]", 1);
}

/* An item list: `base/item[i]` (with `num`, else until the first missing item), read from the nearest level that
 * has the list. A column with an empty sub is the item's own value. */
static void gp_json_lists(gp_ctx *g, const gp_chain *c, const gp_list *lists)
{
    char path[GP_PATH_MAX];
    int nl = 0;
    sh_asset_json_key(g->out, "lists", 1);
    sh_text_append(g->out, "[", 1);
    for (int li = 0; lists && lists[li].title; li++) {
        const gp_list *L = &lists[li];
        int level = -1, cols = 0;
        while (cols < 4 && L->cols[cols].label) cols++;
        for (int lv = 0; lv < c->n && level < 0; lv++) {
            _snprintf_s(path, sizeof path, _TRUNCATE, "%s/num", L->base);
            if (gp_flat_get(&c->flat[lv], path)) { level = lv; break; }
            for (int ci = 0; ci < cols && level < 0; ci++) {
                _snprintf_s(path, sizeof path, _TRUNCATE, L->cols[ci].sub[0] ? "%s/item[0]/%s" : "%s/item[0]",
                            L->base, L->cols[ci].sub);
                if (gp_flat_get(&c->flat[lv], path)) level = lv;
            }
        }
        if (level < 0) continue;
        const gp_flat *fl = &c->flat[level];
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s/num", L->base);
        const char *num = gp_flat_get(fl, path);
        int total = num ? atoi(num) : -1, rows = 0, truncated = 0;
        int limit = total >= 0 ? (total < 4096 ? total : 4096) : 4096;
        sh_text_buf body = {0};
        for (int i = 0; i < limit; i++) {
            int any = 0;
            sh_text_buf row = {0};
            sh_text_append(&row, "[", 1);
            for (int ci = 0; ci < cols; ci++) {
                _snprintf_s(path, sizeof path, _TRUNCATE, L->cols[ci].sub[0] ? "%s/item[%d]/%s" : "%s/item[%d]",
                            L->base, i, L->cols[ci].sub);
                const char *v = gp_flat_get(fl, path);
                gp_ref r;
                if (ci) sh_text_append(&row, ",", 1);
                if (v) any = 1;
                if (v && gp_resolve(path, v, g->self_kind, g->self_name, &r)) {
                    sh_text_append(&row, "{", 1);
                    sh_asset_json_key(&row, "value", 0); sh_asset_json_string(&row, v);
                    sh_asset_json_key(&row, "ref", 1);   gp_json_ref(&row, &r);
                    sh_text_append(&row, "}", 1);
                } else {
                    sh_asset_json_string(&row, v ? v : "");
                }
            }
            sh_text_append(&row, "]", 1);
            if (!any && total < 0) { free(row.p); break; }
            if (rows >= GP_LIST_ROWS) { truncated = 1; free(row.p); break; }
            if (rows) sh_text_append(&body, ",", 1);
            if (row.p) sh_text_append(&body, row.p, row.n);
            rows++;
            if (row.oom) body.oom = 1;
            free(row.p);
        }
        if (nl++) sh_text_append(g->out, ",", 1);
        sh_text_append(g->out, "{", 1);
        sh_asset_json_key(g->out, "title", 0); sh_asset_json_string(g->out, L->title);
        sh_asset_json_key(g->out, "key", 1);   sh_asset_json_string(g->out, L->base);
        if (level) { sh_asset_json_key(g->out, "from", 1); sh_asset_json_string(g->out, c->name[level]); }
        sh_asset_json_key(g->out, "columns", 1);
        sh_text_append(g->out, "[", 1);
        for (int ci = 0; ci < cols; ci++) { if (ci) sh_text_append(g->out, ",", 1); sh_asset_json_string(g->out, L->cols[ci].label); }
        sh_text_append(g->out, "]", 1);
        sh_asset_json_key(g->out, "rows", 1);
        sh_text_append(g->out, "[", 1);
        if (body.p) sh_text_append(g->out, body.p, body.n);
        sh_text_append(g->out, "]", 1);
        if (body.oom) g->out->oom = 1;
        free(body.p);
        if (num) { sh_asset_json_key(g->out, "count", 1); gp_json_number(g->out, total >= 0 ? total : 0); }
        sh_asset_json_key(g->out, "truncated", 1); sh_text_append_str(g->out, truncated ? "true" : "false");
        sh_text_append(g->out, "}", 1);
    }
    sh_text_append(g->out, "]", 1);
}

/* Derived stats: what this decl's references resolve to (weapon -> ammo -> projectile -> damage). */
static void gp_derive_damage(gp_ctx *g, int *n, const char *label, const char *damage_name)
{
    gp_chain d;
    char value[128];
    if (!gp_chain_read(&d, SH_ASSET_DAMAGE, damage_name)) return;
    const char *lo = gp_get(&d, "edit/damageParms/minDamage", NULL), *hi = gp_get(&d, "edit/damageParms/maxDamage", NULL);
    const char *radius = gp_get(&d, "edit/damageParms/radius", NULL);
    if (lo || hi) {
        if (lo && hi && strcmp(lo, hi) != 0) _snprintf_s(value, sizeof value, _TRUNCATE, "%s - %s", lo, hi);
        else _snprintf_s(value, sizeof value, _TRUNCATE, "%s", hi ? hi : lo);
        gp_json_stat(g, (*n)++ > 0, label, "edit/damageDecl", value, d.name[0]);
    }
    if (radius) {
        char rl[64];
        _snprintf_s(rl, sizeof rl, _TRUNCATE, "%s radius", label);
        gp_json_stat(g, (*n)++ > 0, rl, "edit/damageParms/radius", radius, d.name[0]);
    }
    gp_chain_free(&d);
}

static void gp_derive_projectile(gp_ctx *g, int *n, const char *projectile_name, int show_name)
{
    gp_chain p;
    if (!gp_chain_read(&p, SH_ASSET_PROJECTILE, projectile_name)) return;
    if (show_name) gp_json_stat(g, (*n)++ > 0, "Projectile", "edit/projectileDecl", p.name[0], NULL);
    const char *speed = gp_get(&p, "edit/notHitscanInfo/speed", NULL), *hitscan = gp_get(&p, "edit/hitscan", NULL);
    if (speed) gp_json_stat(g, (*n)++ > 0, "Projectile speed", "edit/notHitscanInfo/speed", speed, p.name[0]);
    if (hitscan && strcmp(hitscan, "true") == 0) gp_json_stat(g, (*n)++ > 0, "Hitscan", "edit/hitscan", hitscan, p.name[0]);
    const char *dmg = gp_get(&p, "edit/damageDecl", NULL), *splash = gp_get(&p, "edit/splashDamageDecl", NULL);
    char d1[GP_NAME_MAX] = "", d2[GP_NAME_MAX] = "";
    if (dmg) gp_copy_name(d1, dmg);
    if (splash) gp_copy_name(d2, splash);
    gp_chain_free(&p);
    if (d1[0]) gp_derive_damage(g, n, "Damage", d1);
    if (d2[0]) gp_derive_damage(g, n, "Splash damage", d2);
}

static void gp_json_derived(gp_ctx *g, const char *decl_type, const gp_chain *c)
{
    int n = 0;
    sh_asset_json_key(g->out, "derived", 1);
    sh_text_append(g->out, "[", 1);
    if (strcmp(decl_type, "weapon") == 0) {
        const char *ammo = gp_get(c, "edit/initialAmmoDecl", NULL);
        if (!ammo || !gp_ref_candidate(ammo)) ammo = gp_get(c, "edit/validAmmoClips/item[0]/validAmmoDecl", NULL);
        gp_chain a;
        if (ammo && gp_chain_read(&a, SH_ASSET_AMMO, ammo)) {
            const char *proj = gp_get(&a, "edit/projectileDecl", NULL);
            char pn[GP_NAME_MAX] = "";
            if (proj) gp_copy_name(pn, proj);
            gp_chain_free(&a);
            if (pn[0]) gp_derive_projectile(g, &n, pn, 1);
        }
    } else if (strcmp(decl_type, "ammo") == 0 || strcmp(decl_type, "throwable") == 0 || strcmp(decl_type, "entityDef") == 0) {
        const char *proj = gp_get(c, "edit/projectileDecl", NULL);
        if (proj) { char pn[GP_NAME_MAX]; gp_copy_name(pn, proj); gp_derive_projectile(g, &n, pn, 0); }
    } else if (strcmp(decl_type, "projectile") == 0) {
        const char *dmg = gp_get(c, "edit/damageDecl", NULL), *splash = gp_get(c, "edit/splashDamageDecl", NULL);
        if (dmg) { char dn[GP_NAME_MAX]; gp_copy_name(dn, dmg); gp_derive_damage(g, &n, "Damage", dn); }
        if (splash) { char sn[GP_NAME_MAX]; gp_copy_name(sn, splash); gp_derive_damage(g, &n, "Splash damage", sn); }
    } else if (strcmp(decl_type, "snapEditorEntityDef") == 0) {
        const char *ent = gp_get(c, "edit/entityDef", NULL);
        gp_chain e;
        if (ent && gp_chain_read(&e, SH_ASSET_ENTITYDEF, ent)) {
            const char *cls = gp_get(&e, "class", NULL), *model = gp_get(&e, "edit/renderModelInfo/model", NULL);
            if (cls) gp_json_stat(g, n++ > 0, "Entity class", "class", cls, e.name[0]);
            if (model) gp_json_stat(g, n++ > 0, "Entity model", "edit/renderModelInfo/model", model, e.name[0]);
            gp_chain_free(&e);
        }
    }
    sh_text_append(g->out, "]", 1);
}

/* Related assets: every distinct value of the decl (then of its ancestors) that names a listed asset. */
static void gp_json_related(gp_ctx *g, const gp_chain *c)
{
    gp_ref *seen = (gp_ref *)malloc(GP_RELATED_MAX * sizeof *seen);
    char **tried = (char **)calloc(GP_PROBES_MAX, sizeof *tried);
    int nseen = 0, ntried = 0, truncated = 0;
    sh_asset_json_key(g->out, "related", 1);
    sh_text_append(g->out, "[", 1);
    for (int lv = 0; seen && tried && lv < c->n && !truncated; lv++) {
        const gp_flat *fl = &c->flat[lv];
        for (int i = 0; i < fl->n && !truncated; i++) {
            const char *v = fl->f[i].val;
            gp_ref r;
            int dup = 0;
            if (_stricmp(fl->f[i].key, "inherit") == 0 || !gp_ref_candidate(v)) continue;
            for (int t = 0; t < ntried && !dup; t++) dup = _stricmp(tried[t], v) == 0;
            if (dup) continue;
            if (ntried >= GP_PROBES_MAX) { truncated = 1; break; }
            tried[ntried] = _strdup(v);
            if (!tried[ntried]) break;
            ntried++;
            if (!gp_resolve(fl->f[i].key, v, g->self_kind, g->self_name, &r)) continue;
            for (int s = 0; s < nseen && !dup; s++) dup = seen[s].kind == r.kind && _stricmp(seen[s].name, r.name) == 0;
            if (dup) continue;
            if (nseen >= GP_RELATED_MAX) { truncated = 1; break; }
            seen[nseen++] = r;
            if (nseen > 1) sh_text_append(g->out, ",", 1);
            sh_text_append(g->out, "{", 1);
            sh_asset_json_key(g->out, "type", 0); sh_asset_json_string(g->out, gp_type_id(r.kind));
            sh_asset_json_key(g->out, "path", 1); sh_asset_json_string(g->out, r.name);
            sh_asset_json_key(g->out, "key", 1);  sh_asset_json_string(g->out, fl->f[i].key);
            if (lv) { sh_asset_json_key(g->out, "from", 1); sh_asset_json_string(g->out, c->name[lv]); }
            sh_text_append(g->out, "}", 1);
        }
    }
    sh_text_append(g->out, "]", 1);
    sh_asset_json_key(g->out, "relatedTruncated", 1); sh_text_append_str(g->out, truncated ? "true" : "false");
    for (int t = 0; tried && t < ntried; t++) free(tried[t]);
    free(tried);
    free(seen);
}

/* ---- table: the curve ---- */

static int gp_parse_number(const char *s, size_t n, double *v)
{
    char buf[64];
    char *end = NULL;
    if (!n || n >= sizeof buf) return 0;
    memcpy(buf, s, n);
    buf[n] = 0;
    *v = strtod(buf, &end);
    return end && *end == 0 && isfinite(*v);
}

/* `{ [clamp] [snap] [spline] [min a max b left c right d] { t:v, ... } }` or `{ { v, v, ... } }`. */
static void gp_json_table(sh_text_buf *out, const char *text, size_t len)
{
    const char *s = text, *e = text + len;
    int clamp = 0, snap = 0, spline = 0, keyed = 0, count = 0, have[4] = {0};
    double bounds[4] = {0, 0, 0, 0}, lo = 0, hi = 0;
    static const char *const names[4] = { "min", "max", "left", "right" };
    sh_text_buf ts = {0}, vs = {0};
    while (s < e && *s != '{') s++;
    if (s < e) s++;
    /* The head: flags and bounds, up to the inner brace. */
    while (s < e && *s != '{' && *s != '}') {
        while (s < e && (unsigned char)*s <= ' ') s++;
        const char *w = s;
        while (s < e && (unsigned char)*s > ' ' && *s != '{' && *s != '}') s++;
        size_t wn = (size_t)(s - w);
        if (!wn) continue;
        if (wn == 5 && _strnicmp(w, "clamp", 5) == 0) clamp = 1;
        else if (wn == 4 && _strnicmp(w, "snap", 4) == 0) snap = 1;
        else if (wn == 6 && _strnicmp(w, "spline", 6) == 0) spline = 1;
        else for (int b = 0; b < 4; b++) if (wn == strlen(names[b]) && _strnicmp(w, names[b], wn) == 0) {
            while (s < e && (unsigned char)*s <= ' ') s++;
            const char *nv = s;
            while (s < e && (unsigned char)*s > ' ' && *s != '{' && *s != '}') s++;
            have[b] = gp_parse_number(nv, (size_t)(s - nv), &bounds[b]);
        }
    }
    if (s < e && *s == '{') {
        s++;
        while (s < e && *s != '}' && count < GP_TABLE_MAX) {
            while (s < e && ((unsigned char)*s <= ' ' || *s == ',')) s++;
            const char *w = s;
            while (s < e && (unsigned char)*s > ' ' && *s != ',' && *s != '}') s++;
            size_t wn = (size_t)(s - w);
            if (!wn) continue;
            const char *colon = (const char *)memchr(w, ':', wn);
            double t = 0, v = 0;
            int ok = colon ? gp_parse_number(w, (size_t)(colon - w), &t) &&
                             gp_parse_number(colon + 1, (size_t)(w + wn - colon - 1), &v)
                           : gp_parse_number(w, wn, &v);
            if (!ok) continue;
            if (colon) keyed = 1;
            if (count) { sh_text_append(&ts, ",", 1); sh_text_append(&vs, ",", 1); }
            gp_json_number(&ts, t);
            gp_json_number(&vs, v);
            if (!count || v < lo) lo = v;
            if (!count || v > hi) hi = v;
            count++;
        }
    }
    sh_asset_json_key(out, "table", 1);
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "form", 0);
    sh_asset_json_string(out, !count ? "empty" : keyed ? "keyed" : "plain");
    sh_asset_json_key(out, "clamp", 1);  sh_text_append_str(out, clamp ? "true" : "false");
    sh_asset_json_key(out, "snap", 1);   sh_text_append_str(out, snap ? "true" : "false");
    sh_asset_json_key(out, "spline", 1); sh_text_append_str(out, spline ? "true" : "false");
    for (int b = 0; b < 4; b++) if (have[b]) { sh_asset_json_key(out, names[b], 1); gp_json_number(out, bounds[b]); }
    sh_asset_json_key(out, "count", 1);  gp_json_number(out, count);
    sh_asset_json_key(out, "vmin", 1);   gp_json_number(out, lo);
    sh_asset_json_key(out, "vmax", 1);   gp_json_number(out, hi);
    sh_asset_json_key(out, "truncated", 1); sh_text_append_str(out, count >= GP_TABLE_MAX ? "true" : "false");
    if (keyed) { sh_asset_json_key(out, "times", 1); sh_text_append(out, "[", 1); if (ts.p) sh_text_append(out, ts.p, ts.n); sh_text_append(out, "]", 1); }
    sh_asset_json_key(out, "values", 1);
    sh_text_append(out, "[", 1);
    if (vs.p) sh_text_append(out, vs.p, vs.n);
    sh_text_append(out, "]", 1);
    sh_text_append(out, "}", 1);
    if (ts.oom || vs.oom) out->oom = 1;
    free(ts.p);
    free(vs.p);
}

/* ---- snapEditorEntityDef: the tile's property sheets, as the editor's native tile resolves them ---- */

static sh_dt *gp_sheet_tree(int flag, const char *name)
{
    unsigned char *bytes = NULL;
    size_t n = 0;
    if (!gp_read(SH_ASSET_SNAPDEF | flag, name, &bytes, &n, NULL)) return NULL;
    sh_dt *tree = sh_dt_parse((const char *)bytes, n, NULL, 0);
    free(bytes);
    return tree;
}

static int gp_sheet_inherit(int flag, sh_dt *tree, int depth)
{
    sh_dt_node *node = sh_dt_child(sh_dt_root(tree), "inherit");
    if (!node) return 1;
    if (depth >= GP_SHEET_DEPTH || !node->val || node->val_n < 3 || node->val[0] != '"') return 0;
    char *name = sh_textn(node->val + 1, node->val_n - 2);
    sh_dt *parent = name ? gp_sheet_tree(flag, name) : NULL;
    free(name);
    int ok = parent && gp_sheet_inherit(flag, parent, depth + 1) && sh_editor_sheets_inherit(tree, parent) >= 0;
    sh_dt_free(parent);
    return ok;
}

static void gp_json_sheets(sh_text_buf *out, int flag, const char *name)
{
    sh_dt *tree = gp_sheet_tree(flag, name);
    char *ids = tree && gp_sheet_inherit(flag, tree, 0) ? sh_editor_sheet_ids(tree) : NULL;
    sh_asset_json_key(out, "sheets", 1);
    sh_text_append_str(out, ids ? ids : "[]");
    if (!tree) {
        sh_asset_json_key(out, "sheetsNote", 1);
        sh_asset_json_string(out, "The tile's declaration could not be read as a decl.");
    } else if (!ids) {
        sh_asset_json_key(out, "sheetsNote", 1);
        sh_asset_json_string(out, "This tile has no property sheets.");
    }
    free(ids);
    sh_dt_free(tree);
}

/* ---- binary decl inspection ---- */

static const char *gp_binary_magic(const unsigned char *b, size_t n, char *buf, size_t cap)
{
    if (n >= 4 && b[0] == 0x05 && memcmp(b + 1, "SER", 3) == 0) return "idResourceIndex (SER)";
    if (n >= 8 && memcmp(b + 4, "\x07MIB", 4) == 0) return "idBinaryImage (BIM v7)";
    if (n >= 4 && memcmp(b, "RIFF", 4) == 0) return "RIFF";
    if (n >= 4 && memcmp(b, "BKHD", 4) == 0) return "Wwise SoundBank (BKHD)";
    if (n >= 4 && memcmp(b, "AKPK", 4) == 0) return "Wwise Package (AKPK)";
    if (n >= 4 && memcmp(b, "ZION", 4) == 0) return "idAAS2 (ZION)";
    if (n >= 4 && memcmp(b, "BMDC", 4) == 0) return "idBinaryModel (BMDC)";
    if (n >= 4 && memcmp(b, "MD6M", 4) == 0) return "idMD6Mesh";
    if (n >= 4 && memcmp(b, "MD6S", 4) == 0) return "idMD6Skel";
    if (n >= 4 && memcmp(b, "MD6A", 4) == 0) return "idMD6Anim";
    if (n >= 4 && (memcmp(b, "CWS", 3) == 0 || memcmp(b, "FWS", 3) == 0 || memcmp(b, "ZWS", 3) == 0)) return "SWF";
    if (n >= 4 && b[0] == 0x89 && memcmp(b + 1, "PNG", 3) == 0) return "PNG";
    if (n >= 4 && memcmp(b, "DDS ", 4) == 0) return "DDS";
    if (n >= 4 && memcmp(b, "OggS", 4) == 0) return "Ogg";
    if (n >= 4 && memcmp(b, "PK\x03\x04", 4) == 0) return "ZIP";
    if (n >= 4 && b[0] >= 0x21 && b[0] < 0x7F && b[1] >= 0x21 && b[1] < 0x7F &&
        b[2] >= 0x21 && b[2] < 0x7F && b[3] >= 0x21 && b[3] < 0x7F) {
        _snprintf_s(buf, cap, _TRUNCATE, "4CC:%c%c%c%c", (char)b[0], (char)b[1], (char)b[2], (char)b[3]);
        return buf;
    }
    return "unknown";
}

/* Structured inspection for binary payloads (containing NUL bytes): magic/header ID, byte statistics,
 * extracted printable ASCII strings, verified catalog references from those strings, and bounded hex preview. */
static void gp_json_binary(sh_text_buf *out, int self_kind, const char *self_name,
                           const unsigned char *bytes, size_t len)
{
    char magic_buf[16] = {0}, magic_hex[32] = {0};
    const char *magic = gp_binary_magic(bytes, len, magic_buf, sizeof magic_buf);
    size_t nul_count = 0, printable_count = 0, mh_len = len < 8 ? len : 8, mh_pos = 0;
    for (size_t i = 0; i < mh_len && mh_pos + 3 < sizeof magic_hex; i++) {
        if (i) magic_hex[mh_pos++] = ' ';
        _snprintf_s(magic_hex + mh_pos, sizeof magic_hex - mh_pos, _TRUNCATE, "%02x", bytes[i]);
        mh_pos += 2;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = bytes[i];
        if (c == 0) nul_count++;
        else if ((c >= 0x20 && c < 0x7F) || c == '\t' || c == '\n' || c == '\r') printable_count++;
    }
    /* Extract distinct printable ASCII runs (length >= 4). */
    char (*strs)[GP_BIN_STR_LEN] = (char (*)[GP_BIN_STR_LEN])calloc(GP_BIN_STR_MAX, GP_BIN_STR_LEN);
    int nstr = 0, str_trunc = 0;
    if (strs) {
        size_t i = 0;
        while (i < len) {
            if (bytes[i] < 0x20 || bytes[i] >= 0x7F) { i++; continue; }
            size_t start = i;
            while (i < len && bytes[i] >= 0x20 && bytes[i] < 0x7F) i++;
            size_t s = start, e = i;
            while (s < e && bytes[s] == ' ') s++;
            while (e > s && bytes[e - 1] == ' ') e--;
            if (e - s < 4) continue;
            size_t copy_n = (e - s) < GP_BIN_STR_LEN - 1 ? (e - s) : GP_BIN_STR_LEN - 1;
            char cand[GP_BIN_STR_LEN];
            memcpy(cand, bytes + s, copy_n);
            cand[copy_n] = 0;
            int dup = 0;
            for (int k = 0; k < nstr; k++) if (_stricmp(strs[k], cand) == 0) { dup = 1; break; }
            if (dup) continue;
            if (nstr >= GP_BIN_STR_MAX) { str_trunc = 1; break; }
            memcpy(strs[nstr++], cand, copy_n + 1);
        }
    }
    /* Bounded hex + ASCII preview of the opening GP_BIN_HEX_MAX bytes. */
    size_t hex_shown = len < GP_BIN_HEX_MAX ? len : GP_BIN_HEX_MAX;
    sh_text_buf hex = {0};
    for (size_t row = 0; row < hex_shown; row += 16) {
        char line[96];
        size_t p = (size_t)_snprintf_s(line, sizeof line, _TRUNCATE, "%04zx: ", row);
        for (size_t col = 0; col < 16; col++) {
            if (row + col < hex_shown) p += (size_t)_snprintf_s(line + p, sizeof line - p, _TRUNCATE, "%02x ", bytes[row + col]);
            else p += (size_t)_snprintf_s(line + p, sizeof line - p, _TRUNCATE, "   ");
        }
        if (p + 2 < sizeof line) line[p++] = '|';
        for (size_t col = 0; col < 16 && row + col < hex_shown && p + 2 < sizeof line; col++) {
            unsigned char c = bytes[row + col];
            line[p++] = (c >= 0x20 && c < 0x7F) ? (char)c : '.';
        }
        if (p + 2 < sizeof line) line[p++] = '|';
        line[p] = 0;
        if (row) sh_text_append(&hex, "\n", 1);
        sh_text_append(&hex, line, p);
    }

    sh_asset_json_key(out, "dialect", 1);    sh_asset_json_string(out, "binary");
    sh_asset_json_key(out, "binary", 1);     sh_text_append_str(out, "true");
    sh_asset_json_key(out, "inherit", 1);    sh_text_append_str(out, "null");
    sh_asset_json_key(out, "chain", 1);      sh_text_append_str(out, "[]");
    sh_asset_json_key(out, "stats", 1);      sh_text_append_str(out, "[]");
    sh_asset_json_key(out, "derived", 1);    sh_text_append_str(out, "[]");
    sh_asset_json_key(out, "lists", 1);      sh_text_append_str(out, "[]");
    sh_asset_json_key(out, "binaryInfo", 1);
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "bytes", 0);            gp_json_number(out, (double)len);
    sh_asset_json_key(out, "magic", 1);            sh_asset_json_string(out, magic);
    sh_asset_json_key(out, "magicHex", 1);         sh_asset_json_string(out, magic_hex);
    sh_asset_json_key(out, "nulCount", 1);         gp_json_number(out, (double)nul_count);
    sh_asset_json_key(out, "printableRatio", 1);   gp_json_number(out, len ? floor((double)printable_count * 1000.0 / (double)len + 0.5) / 1000.0 : 0.0);
    sh_asset_json_key(out, "strings", 1);
    sh_text_append(out, "[", 1);
    for (int i = 0; i < nstr; i++) {
        if (i) sh_text_append(out, ",", 1);
        sh_asset_json_string(out, strs[i]);
    }
    sh_text_append(out, "]", 1);
    sh_asset_json_key(out, "stringsTruncated", 1); sh_text_append_str(out, str_trunc ? "true" : "false");
    sh_asset_json_key(out, "hexBytesShown", 1);    gp_json_number(out, (double)hex_shown);
    sh_asset_json_key(out, "hexTruncated", 1);     sh_text_append_str(out, len > GP_BIN_HEX_MAX ? "true" : "false");
    sh_asset_json_key(out, "hexPreview", 1);       sh_json_append_quoted(out, hex.p ? hex.p : "", hex.n);
    sh_text_append(out, "}", 1);
    if (hex.oom) out->oom = 1;
    free(hex.p);

    /* Resolve any extracted strings that name installed assets into Related assets. */
    gp_ref *seen = (gp_ref *)malloc(GP_RELATED_MAX * sizeof *seen);
    int nseen = 0, rel_trunc = 0;
    sh_asset_json_key(out, "related", 1);
    sh_text_append(out, "[", 1);
    for (int i = 0; seen && strs && i < nstr && !rel_trunc; i++) {
        gp_ref r;
        int dup = 0;
        if (!gp_resolve("", strs[i], self_kind, self_name, &r)) continue;
        for (int k = 0; k < nseen && !dup; k++) dup = seen[k].kind == r.kind && _stricmp(seen[k].name, r.name) == 0;
        if (dup) continue;
        if (nseen >= GP_RELATED_MAX) { rel_trunc = 1; break; }
        seen[nseen++] = r;
        if (nseen > 1) sh_text_append(out, ",", 1);
        sh_text_append(out, "{", 1);
        sh_asset_json_key(out, "type", 0); sh_asset_json_string(out, gp_type_id(r.kind));
        sh_asset_json_key(out, "path", 1); sh_asset_json_string(out, r.name);
        sh_asset_json_key(out, "key", 1);  sh_asset_json_string(out, "binaryString");
        sh_text_append(out, "}", 1);
    }
    sh_text_append(out, "]", 1);
    sh_asset_json_key(out, "relatedTruncated", 1); sh_text_append_str(out, rel_trunc ? "true" : "false");
    free(seen);
    free(strs);
}

static int gp_entity_placeable_class(const char *cls)
{
    return cls && cls[0] &&
           strcmp(cls, "idWorldspawn") != 0 &&
           strcmp(cls, "idPlayer") != 0 &&
           strcmp(cls, "idDemonPlayer") != 0 &&
           strncmp(cls, "idDemonPlayer_", 14) != 0;
}

static void gp_json_entity_placement_fields(sh_text_buf *out, const gp_chain *c, int first_comma)
{
    const char *cls = gp_get(c, "class", NULL);
    const char *hide_rm = gp_get(c, "edit/hideRenderModel", NULL);
    const char *rm_model = gp_get(c, "edit/renderModelInfo/model", NULL);
    const char *att_model = gp_get(c, "edit/attachments/item[0]/renderModel", NULL);
    const char *model = "";
    int is_hide = hide_rm && _stricmp(hide_rm, "true") == 0;
    if (is_hide && att_model && att_model[0] && _stricmp(att_model, "_empty") != 0) model = att_model;
    else if (rm_model && rm_model[0] && _stricmp(rm_model, "_empty") != 0) model = rm_model;
    else if (att_model && att_model[0] && _stricmp(att_model, "_empty") != 0) model = att_model;
    sh_asset_json_key(out, "className", first_comma); sh_asset_json_string(out, cls ? cls : "");
    sh_asset_json_key(out, "model", 1); sh_asset_json_string(out, model);
    sh_asset_json_key(out, "placeable", 1); sh_text_append_str(out, gp_entity_placeable_class(cls) ? "true" : "false");
}

static void gp_json_entity_placement(sh_text_buf *out, const gp_chain *c)
{
    sh_asset_json_key(out, "entityPlacement", 1);
    sh_text_append(out, "{", 1);
    gp_json_entity_placement_fields(out, c, 0);
    sh_text_append(out, "}", 1);
}

static int gameplay_placement(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    sh_imgpreview_record rec;
    unsigned char *bytes = NULL;
    size_t len = 0;
    int base = req->kind & SH_ASSET_KIND_MASK, flag = req->kind & ~SH_ASSET_KIND_MASK;
    if (base != SH_ASSET_ENTITYDEF)
        return sh_asset_fail(why, why_cap, "Placement info is available for entity definitions only.");
    if (!sh_asset_read(req, SH_ASSETS_DECL_MAX, &rec, &bytes, &len, why, why_cap)) return 0;
    for (size_t i = 0; i < len; i++) {
        if (bytes[i] == 0) {
            free(bytes);
            return sh_asset_fail(why, why_cap, "This declaration is binary and cannot be placed directly.");
        }
    }
    const char *text = (const char *)bytes;
    if (len >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) { text += 3; len -= 3; }
    char name[GP_NAME_MAX];
    gp_copy_name(name, rec.name ? rec.name : req->name);
    gp_chain *c = (gp_chain *)calloc(1, sizeof *c);
    if (!c) { free(bytes); return sh_asset_fail(why, why_cap, "There was not enough memory to read this declaration."); }
    gp_chain_load(c, base | flag, name, text, len);
    sh_text_append(out, "{", 1);
    sh_asset_json_record(out, &rec);
    gp_json_entity_placement_fields(out, c, 1);
    sh_text_append(out, "}", 1);
    gp_chain_free(c);
    free(c);
    free(bytes);
    if (out->oom) return sh_asset_fail(why, why_cap, "There was not enough memory to read this declaration.");
    return 1;
}

/* ---- the action ---- */

static int gameplay_analyze(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    sh_imgpreview_record rec;
    unsigned char *bytes = NULL;
    size_t len = 0;
    int base = req->kind & SH_ASSET_KIND_MASK, flag = req->kind & ~SH_ASSET_KIND_MASK;
    if (!sh_asset_read(req, SH_ASSETS_DECL_MAX, &rec, &bytes, &len, why, why_cap)) return 0;
    int is_binary = 0;
    for (size_t i = 0; i < len; i++) if (bytes[i] == 0) { is_binary = 1; break; }
    const char *decl_type = rec.type ? rec.type : "";
    char name[GP_NAME_MAX];
    gp_copy_name(name, rec.name ? rec.name : req->name);
    if (is_binary) {
        sh_text_append(out, "{", 1);
        sh_asset_json_record(out, &rec);
        sh_asset_json_key(out, "family", 1); sh_asset_json_string(out, gp_type_id(base));
        {
            char *lower = gp_dup_ascii(decl_type, strlen(decl_type));
            for (char *p = lower; p && *p; p++) *p = (char)tolower((unsigned char)*p);
            char *path = lower ? sh_textf("native/generated/decls/%s/%s.decl", lower, name) : NULL;
            sh_asset_json_key(out, "overridePath", 1); sh_asset_json_string(out, path ? path : "");
            free(path);
            free(lower);
        }
        gp_json_binary(out, base, name, bytes, len);
        sh_text_append(out, "}", 1);
        free(bytes);
        if (out->oom) return sh_asset_fail(why, why_cap, "There was not enough memory to read this declaration.");
        return 1;
    }
    const char *text = (const char *)bytes;
    if (len >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) { text += 3; len -= 3; }
    int lines = len ? 1 : 0;
    for (size_t i = 0; i < len; i++) if (text[i] == '\n' && i + 1 < len) lines++;

    sh_text_append(out, "{", 1);
    sh_asset_json_record(out, &rec);
    sh_asset_json_key(out, "family", 1);  sh_asset_json_string(out, gp_type_id(base));
    sh_asset_json_key(out, "lines", 1);   gp_json_number(out, lines);
    {
        char *lower = gp_dup_ascii(decl_type, strlen(decl_type));
        for (char *p = lower; p && *p; p++) *p = (char)tolower((unsigned char)*p);
        char *path = lower ? sh_textf("native/generated/decls/%s/%s.decl", lower, name) : NULL;
        sh_asset_json_key(out, "overridePath", 1); sh_asset_json_string(out, path ? path : "");
        free(path);
        free(lower);
    }

    if (strcmp(decl_type, "table") == 0) {
        sh_asset_json_key(out, "dialect", 1); sh_asset_json_string(out, "table");
        gp_json_table(out, text, len);
        sh_text_append(out, "}", 1);
        free(bytes);
        return 1;
    }

    gp_chain *c = (gp_chain *)calloc(1, sizeof *c);
    if (!c) { free(bytes); return sh_asset_fail(why, why_cap, "There was not enough memory to read this declaration."); }
    gp_chain_load(c, base | flag, name, text, len);
    gp_ctx g = { out, base, name };
    sh_asset_json_key(out, "dialect", 1); sh_asset_json_string(out, c->flat[0].assign ? "assign" : "line");
    sh_asset_json_key(out, "fields", 1);  gp_json_number(out, c->flat[0].n);

    /* The parent and the resolved chain. */
    const char *parent = gp_flat_get(&c->flat[0], "inherit");
    sh_asset_json_key(out, "inherit", 1);
    if (parent && parent[0]) {
        gp_ref r;
        int found = gp_lookup(base, parent, &r) && r.kind == base;
        sh_text_append(out, "{", 1);
        sh_asset_json_key(out, "name", 0);  sh_asset_json_string(out, parent);
        sh_asset_json_key(out, "found", 1); sh_text_append_str(out, found ? "true" : "false");
        if (found) {
            sh_asset_json_key(out, "type", 1); sh_asset_json_string(out, gp_type_id(base));
            sh_asset_json_key(out, "path", 1); sh_asset_json_string(out, r.name);
        }
        sh_text_append(out, "}", 1);
    } else {
        sh_text_append_str(out, "null");
    }
    sh_asset_json_key(out, "chain", 1);
    sh_text_append(out, "[", 1);
    for (int i = 1; i < c->n; i++) { if (i > 1) sh_text_append(out, ",", 1); sh_asset_json_string(out, c->name[i]); }
    sh_text_append(out, "]", 1);
    if (c->missing[0]) { sh_asset_json_key(out, "chainMissing", 1); sh_asset_json_string(out, c->missing); }
    if (c->cycle) { sh_asset_json_key(out, "chainLoop", 1); sh_text_append_str(out, "true"); }
    if (c->cut) { sh_asset_json_key(out, "chainCut", 1); sh_text_append_str(out, "true"); }

    const gp_family *fam = gp_family_of(decl_type);
    gp_json_stats(&g, c, fam ? fam->stats : s_none);
    gp_json_derived(&g, decl_type, c);
    gp_json_lists(&g, c, fam ? fam->lists : l_none);
    gp_json_related(&g, c);
    if (strcmp(decl_type, "entityDef") == 0) gp_json_entity_placement(out, c);
    if (base == SH_ASSET_SNAPDEF) gp_json_sheets(out, flag ? flag : (rec.box ? SH_ASSET_FLAG_CAMPAIGN : SH_ASSET_FLAG_SNAPMAP), name);
    sh_text_append(out, "}", 1);
    gp_chain_free(c);
    free(c);
    free(bytes);
    if (out->oom) return sh_asset_fail(why, why_cap, "There was not enough memory to read this declaration.");
    return 1;
}

static const sh_asset_action g_gameplay_actions[] = {
    { "analyze", gameplay_analyze },
    { "placement", gameplay_placement },
    { NULL, NULL }
};

const sh_asset_stage sh_asset_stage_gameplay = { "gameplay", g_gameplay_actions };
