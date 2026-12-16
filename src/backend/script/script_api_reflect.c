/* Reading and writing the game's objects by field name from a mod script (script_api_reflect.h). The first half is
 * values and the Lua calls over a host (the game's types and memory, or a test's); the second binds them to the
 * engine without SH_SCRIPT_PURE. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script_api_common.h"
#include "script_api_reflect.h"
#include "script_policy.h"
#include <math.h>

static sh_rf_host g_host;
static sh_rf_bounds_layout g_bounds;
static sh_script_reflect_ops g_ops;
static int g_bound;

static int enum_known(const char *type)
{
    int lo = 0, hi = SH_API_ENUM_COUNT;
    while (lo < hi) {
        int mid = (lo + hi) / 2, cmp = strcmp(type, SH_API_ENUMS[mid]);
        if (!cmp) return 1;
        if (cmp < 0) hi = mid; else lo = mid + 1;
    }
    return 0;
}

const char *sh_script_enum_member_name(const char *type, long long value)
{
    return type && enum_known(type) && g_host.enum_name ? g_host.enum_name(g_host.ctx, type, value) : NULL;
}
int sh_script_enum_value(const char *type, const char *name, long long *value)
{
    return type && enum_known(type) && g_host.enum_value && g_host.enum_value(g_host.ctx, type, name, value);
}

/* A declaration is indexed by its registry type, then by its reflected class.
 * Array subscripts select an element without changing the policy key. */
static const sh_api_field_policy *field_policy(const char *cls, const char *path, const char *decl_type)
{
    const char *names[514];
    char key[256];
    unsigned i = 0;
    sh_policy_context ctx = { 0 };
    static const sh_api_field_policy invalid = { "", SH_API_ACCESS_NONE, 0, 0, 0, 0, "the field path is invalid" };
    while (*path) {
        if (*path == '[') {
            path = strchr(path, ']');
            if (!path) return &invalid;
        } else {
            if (i + 1 == sizeof key) return &invalid;
            key[i++] = *path;
        }
        ++path;
    }
    key[i] = 0;
    ctx.table = sh_policy_table_of(decl_type ? SH_POLICY_DECL_FIELD : SH_POLICY_FIELD);
    ctx.names = names;
    ctx.path = key;
    ctx.named = 1;
    if (decl_type) names[ctx.count++] = decl_type;
    while (cls && *cls && ctx.count < 514) {
        const char *parent = g_host.class_super ? g_host.class_super(g_host.ctx, cls) : NULL;
        names[ctx.count++] = cls;
        if (!parent || !strcmp(parent, cls)) break;
        cls = parent;
    }
    return (const sh_api_field_policy *)sh_policy_field_entry(&ctx, 1, NULL);
}

static unsigned field_access(const sh_api_field_policy *policy)
{
    if (!policy) return SH_API_ACCESS_READ;
    if (sh_script_realm() == SH_API_REALM_CLIENT && policy->realm == SH_API_REALM_SERVER &&
        policy->access > SH_API_ACCESS_READ) return SH_API_ACCESS_READ;
    return policy->access;
}

void sh_script_api_reflect_set(const sh_rf_host *host, const sh_script_reflect_ops *ops)
{
    memset(&g_bounds, 0, sizeof g_bounds);
    if (host && ops) { g_host = *host; g_ops = *ops; g_bound = 1; }
    else { memset(&g_host, 0, sizeof g_host); memset(&g_ops, 0, sizeof g_ops); g_bound = 0; }
}

static void say(char *err, size_t cap, const char *fmt, ...)
{
    va_list ap;
    if (!err || !cap) return;
    va_start(ap, fmt);
    vsnprintf(err, cap, fmt, ap);
    va_end(ap);
    err[cap - 1] = 0;
}

/* 1 when class `type` is `base` or descends from it. */
static int is_a(const char *type, const char *base)
{
    const char *c = type;
    int guard = 0;
    while (c && c[0] && guard++ < 512) {
        const char *super;
        if (!strcmp(c, base)) return 1;
        super = g_host.class_super ? g_host.class_super(g_host.ctx, c) : NULL;
        if (!super || !strcmp(super, c)) break;
        c = super;
    }
    return 0;
}

static int is_resource_class(const char *type)
{
    return is_a(type, "idResource") || is_a(type, "idDecl") || !strncmp(type, "idDecl", 6);
}

/* The game's types answer (they do once a map is up). */
static int ready(void)
{
    uint32_t size = 0;
    return g_bound && g_host.class_size && g_host.class_size(g_host.ctx, "idEntity", &size) && size;
}

static int rd(const void *addr, void *out, size_t n)
{
    return g_host.read && g_host.read(g_host.ctx, addr, out, n);
}

/* What a script changed in an object that outlives the map (a decl, reached directly or through a pointer from an
 * entity): put back at the map's end, newest first. A record names the object by class and name, never by an address
 * a re-parse can free, and the field by its path from it; a field no longer holding the script's value is left. */
typedef struct undo {
    char *cls, *name;          /* the anchor: the object's class and name */
    char *path;                /* the field, from the anchor */
    int kind;                  /* SH_RF_STR (texts), SH_RF_POINTER to a named resource (names), or bytes */
    uint32_t n;
    uint8_t was[8], now[8];    /* bytes; for a bit field, its unit's */
    uint8_t shift, width;      /* a bit field: only its bits are compared and put back */
    char *was_text, *now_text; /* texts, or the names of the resources a pointer named (NULL: none) */
} undo;
static undo *g_undo;
static int g_nundo, g_cundo;

/* The write being made, while a set keeps its undo: the anchor and the path from it to the field being stored
 * (extended as a table of fields or a list is stored field by field). */
typedef struct undo_at { int on; const void *object; const char *cls; const char *name; char *path; size_t len, cap; } undo_at;
static undo_at g_at;

static int at_put(const char *s, size_t n)
{
    if (g_at.len + n + 1 > g_at.cap) {
        size_t cap = g_at.cap ? g_at.cap : 64;
        char *grown;
        while (cap < g_at.len + n + 1) cap *= 2;
        if (!(grown = (char *)realloc(g_at.path, cap))) return 0;
        g_at.path = grown;
        g_at.cap = cap;
    }
    memcpy(g_at.path + g_at.len, s, n);
    g_at.len += n;
    g_at.path[g_at.len] = 0;
    return 1;
}

static char *dup_text(const char *s) { size_t n; char *d; if (!s) return NULL; n = strlen(s) + 1; d = (char *)malloc(n); if (d) memcpy(d, s, n); return d; }

static void undo_free(undo *u)
{
    free(u->cls); free(u->name); free(u->path); free(u->was_text); free(u->now_text);
    memset(u, 0, sizeof *u);
}

static undo *undo_add(int kind)
{
    undo *u;
    if (g_nundo == g_cundo) {
        int cap = g_cundo ? g_cundo * 2 : 32;
        undo *grown = (undo *)realloc(g_undo, (size_t)cap * sizeof *grown);
        if (!grown) return NULL;
        g_undo = grown;
        g_cundo = cap;
    }
    u = &g_undo[g_nundo];
    memset(u, 0, sizeof *u);
    u->kind = kind;
    u->cls = dup_text(g_at.cls);
    u->name = g_at.name ? dup_text(g_at.name) : NULL;
    u->path = dup_text(g_at.path ? g_at.path : "");
    if (!u->cls || !u->name || !u->path) { undo_free(u); return NULL; }
    g_nundo++;
    return u;
}

static void undo_drop_last(void) { if (g_nundo > 0) undo_free(&g_undo[--g_nundo]); }

static int rd(const void *addr, void *out, size_t n);
static int is_resource_class(const char *type);

void sh_script_reflect_restore(void)
{
    while (g_nundo > 0) {
        undo *u = &g_undo[--g_nundo];
        const void *obj = (u->name && g_ops.resource_find) ? g_ops.resource_find(g_ops.ctx, u->cls, u->name) : NULL;
        sh_rf_loc loc;
        char err[64];
        if (obj && sh_rf_resolve(&g_host, obj, u->cls, u->path, &loc, err, sizeof err)) {
            if (u->kind == SH_RF_STR) {
                size_t len = 0;
                char *cur = g_ops.str_read ? g_ops.str_read(g_ops.ctx, loc.addr, &len) : NULL;
                if (cur && u->now_text && !strcmp(cur, u->now_text) && g_ops.str_assign)
                    g_ops.str_assign(g_ops.ctx, (void *)loc.addr, u->was_text ? u->was_text : "");
                free(cur);
            } else if (u->kind == SH_RF_POINTER) {
                const void *cur = NULL, *was = NULL;
                const char *cur_name;
                if (rd(loc.addr, (void *)&cur, sizeof cur)) {
                    cur_name = cur && g_ops.resource_name ? g_ops.resource_name(g_ops.ctx, cur) : NULL;
                    if ((!cur && !u->now_text) || (cur_name && u->now_text && !strcmp(cur_name, u->now_text))) {
                        was = u->was_text && g_ops.resource_find ? g_ops.resource_find(g_ops.ctx, loc.type, u->was_text) : NULL;
                        if ((was || !u->was_text) && g_ops.write) g_ops.write(g_ops.ctx, (void *)loc.addr, &was, sizeof was);
                    }
                }
            } else if (u->width) {
                uint64_t cur = 0, was = 0, now = 0;
                memcpy(&was, u->was, u->n);
                memcpy(&now, u->now, u->n);
                if (loc.bit_width == u->width && loc.bit_shift == u->shift && loc.size == u->n &&
                    rd(loc.addr, &cur, u->n) && sh_rf_bits_value(&loc, cur) == sh_rf_bits_value(&loc, now) && g_ops.write) {
                    cur = sh_rf_bits_with(&loc, cur, sh_rf_bits_value(&loc, was));
                    g_ops.write(g_ops.ctx, (void *)loc.addr, &cur, u->n);
                }
            } else {
                uint8_t cur[8];
                if (u->n <= sizeof cur && rd(loc.addr, cur, u->n) && !memcmp(cur, u->now, u->n) && g_ops.write)
                    g_ops.write(g_ops.ctx, (void *)loc.addr, u->was, u->n);
            }
            sh_rf_loc_free(&loc);
        }
        undo_free(u);
    }
}

static int wr(const void *addr, const void *in, size_t n)
{
    if (!g_ops.write) return 0;
    if (g_at.on) {
        undo *u;
        uint8_t old[8];
        if (n > sizeof old || !rd(addr, old, n)) return 0;
        if (!(u = undo_add(0))) return 0;
        u->n = (uint32_t)n;
        memcpy(u->was, old, n);
        memcpy(u->now, in, n);
    }
    if (g_ops.write(g_ops.ctx, (void *)addr, in, n)) return 1;
    if (g_at.on) undo_drop_last();
    return 0;
}

/* A bit field's unit: its `size` bytes, little-endian. */
static int read_unit(const sh_rf_loc *loc, uint64_t *unit)
{
    *unit = 0;
    return (loc->size == 1 || loc->size == 2 || loc->size == 4 || loc->size == 8) && rd(loc->addr, unit, loc->size);
}

/* Store a bit field's value: only its bits change, and a set that keeps its undo keeps those bits' old value. */
static int write_bits(const sh_rf_loc *loc, long long v)
{
    uint64_t was, now;
    if (!g_ops.write || !read_unit(loc, &was)) return 0;
    now = sh_rf_bits_with(loc, was, v);
    if (g_at.on) {
        undo *u = undo_add(0);
        if (!u) return 0;
        u->n = loc->size;
        u->shift = loc->bit_shift;
        u->width = loc->bit_width;
        memcpy(u->was, &was, loc->size);
        memcpy(u->now, &now, loc->size);
    }
    if (g_ops.write(g_ops.ctx, (void *)loc->addr, &now, loc->size)) return 1;
    if (g_at.on) undo_drop_last();
    return 0;
}

static int read_int(const sh_rf_loc *loc, int is_signed, long long *out)
{
    unsigned char b[8] = { 0 };
    uint32_t n = loc->size;
    if (loc->bit_width) {
        uint64_t unit;
        if (!read_unit(loc, &unit)) return 0;
        *out = sh_rf_bits_value(loc, unit);
        return 1;
    }
    if (n != 1 && n != 2 && n != 4 && n != 8) return 0;
    if (!rd(loc->addr, b, n)) return 0;
    switch (n) {
    case 1: *out = is_signed ? (long long)(signed char)b[0] : (long long)b[0]; break;
    case 2: { uint16_t v; memcpy(&v, b, 2); *out = is_signed ? (long long)(int16_t)v : (long long)v; break; }
    case 4: { uint32_t v; memcpy(&v, b, 4); *out = is_signed ? (long long)(int32_t)v : (long long)v; break; }
    default: memcpy(out, b, 8); break;
    }
    return 1;
}

static int write_int(const sh_rf_loc *loc, long long v)
{
    uint32_t n = loc->size;
    if (n != 1 && n != 2 && n != 4 && n != 8) return 0;
    return wr(loc->addr, &v, n);          /* little-endian: the low bytes are the value */
}

/* A table assignment or whole-object read visits the same paths a dotted
 * lookup would visit. Keep the root while descending into items and structs. */
typedef struct field_root {
    const void *object;
    const char *cls, *decl;
} field_root;

static const sh_api_field_policy *path_policy(const field_root *root, const char *path)
{
    const sh_api_field_policy *entry = field_policy(root->cls, path, root->decl);
    const char *dot = path;
    static const sh_api_field_policy closed = { "", SH_API_ACCESS_NONE };
    while ((dot = strchr(dot, '.')) != NULL) {
        sh_rf_loc step;
        const sh_api_field_policy *inner;
        const char *decl;
        char prefix[512], why[120];
        size_t n = (size_t)(dot - path);
        if (entry && (!entry->access || strchr(entry->key, '.'))) break;
        if (n >= sizeof prefix) return &closed;
        memcpy(prefix, path, n);
        prefix[n] = 0;
        ++dot;
        if (!sh_rf_resolve(&g_host, root->object, root->cls, prefix, &step, why, sizeof why)) break;
        if (step.kind == SH_RF_STRUCT || step.kind == SH_RF_POINTER || step.kind == SH_RF_REF) {
            int indirect = step.kind != SH_RF_STRUCT;
            int resource = indirect && is_resource_class(step.type);
            int named = resource || is_a(step.type, "idEntity");
            decl = indirect ? (resource ? step.type : NULL) : root->decl;
            inner = field_policy(step.type, dot, decl);
            /* A class permission cannot follow an arbitrary pointer. A
             * resource or an entity starts its own named context. */
            if (indirect && !named) entry = inner && !inner->access ? inner : NULL;
            else if (indirect || inner) entry = inner;
        }
        sh_rf_loc_free(&step);
    }
    return entry;
}

static int push_fields(lua_State *L, const uint8_t *object, const char *cls, char *err, size_t cap,
                       const field_root *root, const char *path);
static int push_checked(lua_State *L, const sh_rf_loc *loc, char *err, size_t cap, const field_root *root, const char *path);

int sh_script_reflect_push(lua_State *L, const sh_rf_loc *loc, char *err, size_t cap)
{
    return push_checked(L, loc, err, cap, NULL, "");
}

static int push_checked(lua_State *L, const sh_rf_loc *loc, char *err, size_t cap, const field_root *root, const char *path)
{
    long long i = 0;
    switch (loc->kind) {
    case SH_RF_BOOL: {
        unsigned char b = 0;
        if (loc->bit_width) {
            if (!read_int(loc, 0, &i)) break;
            lua_pushboolean(L, i != 0);
            return 1;
        }
        if (!rd(loc->addr, &b, 1)) break;
        lua_pushboolean(L, b != 0);
        return 1;
    }
    case SH_RF_INT:
    case SH_RF_UINT:
        if (!read_int(loc, loc->kind == SH_RF_INT, &i)) break;
        lua_pushinteger(L, (lua_Integer)i);
        return 1;
    case SH_RF_FLOAT: {
        float f = 0;
        if (!rd(loc->addr, &f, sizeof f)) break;
        lua_pushnumber(L, (lua_Number)f);
        return 1;
    }
    case SH_RF_DOUBLE: {
        double d = 0;
        if (!rd(loc->addr, &d, sizeof d)) break;
        lua_pushnumber(L, (lua_Number)d);
        return 1;
    }
    case SH_RF_ENUM: {
        const char *name;
        if (!read_int(loc, 1, &i)) break;
        name = g_host.enum_name ? g_host.enum_name(g_host.ctx, loc->type, i) : NULL;
        if (name) lua_pushstring(L, name);
        else lua_pushinteger(L, (lua_Integer)i);
        return 1;
    }
    case SH_RF_STR: {
        size_t len = 0;
        char *text = g_ops.str_read ? g_ops.str_read(g_ops.ctx, loc->addr, &len) : NULL;
        if (!text) break;
        lua_pushlstring(L, text, len);
        free(text);
        return 1;
    }
    case SH_RF_STRUCT:
        if (!push_fields(L, loc->addr, loc->type, err, cap, root, path)) return 0;
        if (!strcmp(loc->type, "idVec3")) {
            lua_getfield(L, LUA_REGISTRYINDEX, "snapmap.Vec3");
            lua_setmetatable(L, -2);
        }
        return 1;
    case SH_RF_POINTER: {
        const void *p = NULL;
        if (!rd(loc->addr, (void *)&p, sizeof p)) break;
        if (!p) { lua_pushnil(L); return 1; }
        if (is_a(loc->type, "idEntity") && g_ops.push_entity) { g_ops.push_entity(L, g_ops.ctx, (void *)p); return 1; }
        if (is_resource_class(loc->type) && g_ops.resource_name) {
            const char *name = g_ops.resource_name(g_ops.ctx, p);
            if (name) { lua_pushstring(L, name); return 1; }
        }
        lua_pushboolean(L, 1);     /* set, and of a class only a path can step into */
        return 1;
    }
    case SH_RF_REF: {
        const void *obj = NULL;
        const char *cls = NULL;
        if (g_host.follow_ref && g_host.follow_ref(g_host.ctx, loc->addr, loc->type, &obj, &cls) && obj) {
            if (cls && is_a(cls, "idEntity") && g_ops.push_entity)
                g_ops.push_entity(L, g_ops.ctx, (void *)obj);
            else lua_pushboolean(L, 1); /* as for a class pointer, a dotted path can enter it */
        }
        else lua_pushnil(L);
        return 1;
    }
    case SH_RF_LIST:
    case SH_RF_ARRAY: {
        long long n = sh_rf_count(&g_host, loc), k;
        if (n < 0) break;
        lua_createtable(L, n > 0x7fffffff ? 0 : (int)n, 0);
        for (k = 0; k < n; k++) {
            sh_rf_loc el;
            int ok;
            if (!sh_rf_element(&g_host, loc, (uint32_t)k, &el, err, cap)) { lua_pop(L, 1); return 0; }
            {
                char item[512];
                int nitem = snprintf(item, sizeof item, "%s[%lld]", path, k + 1);
                ok = nitem >= 0 && nitem < (int)sizeof item;
                if (ok) ok = push_checked(L, &el, err, cap, root, item);
                else say(err, cap, "the field path is too long");
            }
            sh_rf_loc_free(&el);
            if (!ok) { lua_pop(L, 1); return 0; }
            lua_rawseti(L, -2, (lua_Integer)(k + 1));
        }
        return 1;
    }
    default:
        lua_pushnil(L);            /* a type the game does not describe has no value a script can hold */
        return 1;
    }
    say(err, cap, "the game's memory there could not be read");
    return 0;
}

/* A table of every field of the object (ancestors first). */
static int push_fields(lua_State *L, const uint8_t *object, const char *cls, char *err, size_t cap,
                       const field_root *root, const char *path)
{
    const char *chain[512];
    int depth = 0, d;
    const char *c = cls;
    while (c && c[0] && depth < 512) {
        const char *super;
        chain[depth++] = c;
        super = g_host.class_super ? g_host.class_super(g_host.ctx, c) : NULL;
        if (!super || !strcmp(super, c)) break;
        c = super;
    }
    lua_newtable(L);
    for (d = depth - 1; d >= 0; d--) {
        uint32_t i;
        sh_rf_field f;
        for (i = 0; g_host.class_field && (memset(&f, 0, sizeof f), g_host.class_field(g_host.ctx, chain[d], i, &f)); i++) {
            sh_rf_loc loc;
            char why[160];
            int ok;
            if (!f.name || !f.name[0]) continue;
            char child[512];
            int n = snprintf(child, sizeof child, "%s%s%s", path, *path ? "." : "", f.name);
            if (n < 0 || n >= (int)sizeof child ||
                !field_access(root ? path_policy(root, child) : field_policy(cls, f.name, NULL))) continue;
            if (!sh_rf_field_place(&g_host, object, &f, &loc, why, sizeof why)) {
                if ((int32_t)f.size < 0) continue;      /* a bit field the game's accessors do not place */
                lua_pop(L, 1);
                say(err, cap, "there was not enough memory");
                return 0;
            }
            ok = push_checked(L, &loc, err, cap, root, child);
            sh_rf_loc_free(&loc);
            if (!ok) { lua_pop(L, 1); return 0; }
            lua_setfield(L, -2, f.name);
        }
    }
    return 1;
}

static const char *lua_kind(lua_State *L, int idx)
{
    switch (lua_type(L, idx)) {
    case LUA_TNIL: return "nothing";
    case LUA_TBOOLEAN: return "true or false";
    case LUA_TNUMBER: return "a number";
    case LUA_TSTRING: return "text";
    case LUA_TTABLE: return "a table";
    default: return luaL_typename(L, idx);
    }
}

static int store_checked(lua_State *L, const sh_rf_loc *loc, int idx, char *err, size_t cap,
                         const field_root *root, const char *path);

int sh_script_reflect_store(lua_State *L, const sh_rf_loc *loc, int idx, char *err, size_t cap)
{
    return store_checked(L, loc, idx, err, cap, NULL, "");
}

static int store_checked(lua_State *L, const sh_rf_loc *loc, int idx, char *err, size_t cap,
                         const field_root *root, const char *path)
{
    idx = lua_absindex(L, idx);
    if (root) {
        const sh_api_field_policy *p = path_policy(root, path);
        if (field_access(p) < SH_API_ACCESS_WRITE || (p->access == SH_API_ACCESS_WRITE_RESTORE && !g_at.on)) {
            say(err, cap, "%s is read-only here", path);
            return 0;
        }
        if (p->ranged && (lua_type(L, idx) != LUA_TNUMBER || !isfinite(lua_tonumber(L, idx)) ||
            lua_tonumber(L, idx) < p->min || lua_tonumber(L, idx) > p->max)) {
            say(err, cap, "%s needs a value in the allowed range", path);
            return 0;
        }
    }
    switch (loc->kind) {
    case SH_RF_BOOL: {
        unsigned char b;
        if (!lua_isboolean(L, idx)) { say(err, cap, "it takes true or false, not %s", lua_kind(L, idx)); return 0; }
        b = (unsigned char)lua_toboolean(L, idx);
        if (loc->bit_width ? !write_bits(loc, b) : !wr(loc->addr, &b, 1)) break;
        return 1;
    }
    case SH_RF_INT:
    case SH_RF_UINT: {
        int isnum = 0;
        lua_Integer v = lua_tointegerx(L, idx, &isnum);
        if (!isnum) { say(err, cap, "it takes a whole number, not %s", lua_kind(L, idx)); return 0; }
        if (loc->bit_width) {
            if (!sh_rf_bits_fits(loc, (long long)v)) {
                long long span = (long long)1 << loc->bit_width;
                if (loc->kind == SH_RF_INT)
                    say(err, cap, "it is a %u-bit field, which holds %lld to %lld", (unsigned)loc->bit_width, -(span / 2), span / 2 - 1);
                else
                    say(err, cap, "it is a %u-bit field, which holds 0 to %lld", (unsigned)loc->bit_width, span - 1);
                return 0;
            }
            if (!write_bits(loc, (long long)v)) break;
            return 1;
        }
        if (!write_int(loc, (long long)v)) break;
        return 1;
    }
    case SH_RF_FLOAT: {
        float f;
        if (lua_type(L, idx) != LUA_TNUMBER) { say(err, cap, "it takes a number, not %s", lua_kind(L, idx)); return 0; }
        f = (float)lua_tonumber(L, idx);
        if (!wr(loc->addr, &f, sizeof f)) break;
        return 1;
    }
    case SH_RF_DOUBLE: {
        double d;
        if (lua_type(L, idx) != LUA_TNUMBER) { say(err, cap, "it takes a number, not %s", lua_kind(L, idx)); return 0; }
        d = (double)lua_tonumber(L, idx);
        if (!wr(loc->addr, &d, sizeof d)) break;
        return 1;
    }
    case SH_RF_ENUM: {
        long long v = 0;
        if (lua_type(L, idx) == LUA_TSTRING) {
            const char *name = lua_tostring(L, idx);
            if (!sh_script_enum_value(loc->type, name, &v)) {
                say(err, cap, "%s has no member named %s", loc->type, name);
                return 0;
            }
        } else {
            int isnum = 0;
            v = (long long)lua_tointegerx(L, idx, &isnum);
            if (!isnum || !sh_script_enum_member_name(loc->type, v)) { say(err, cap, "it takes a member of %s by name or number, not %s", loc->type, lua_kind(L, idx)); return 0; }
        }
        if (!write_int(loc, v)) break;
        return 1;
    }
    case SH_RF_STR:
        if (lua_type(L, idx) != LUA_TSTRING) { say(err, cap, "it takes text, not %s", lua_kind(L, idx)); return 0; }
        if (g_at.on) {
            size_t len = 0;
            char *was = g_ops.str_read ? g_ops.str_read(g_ops.ctx, loc->addr, &len) : NULL;
            undo *u = was ? undo_add(SH_RF_STR) : NULL;
            if (!u || !(u->now_text = dup_text(lua_tostring(L, idx)))) {
                if (u) undo_drop_last();
                free(was);
                say(err, cap, "the game's text there could not be read");
                return 0;
            }
            u->was_text = was;
        }
        if (!g_ops.str_assign || !g_ops.str_assign(g_ops.ctx, (void *)loc->addr, lua_tostring(L, idx))) {
            if (g_at.on) undo_drop_last();
            say(err, cap, "the game's text could not be changed in this session");
            return 0;
        }
        return 1;
    case SH_RF_STRUCT:
        if (!lua_istable(L, idx)) { say(err, cap, "it is an object and takes a table of its fields, not %s", lua_kind(L, idx)); return 0; }
        lua_pushnil(L);
        while (lua_next(L, idx)) {
            sh_rf_loc field;
            char why[256];
            int ok;
            if (lua_type(L, -2) != LUA_TSTRING) { lua_pop(L, 2); say(err, cap, "an object's fields are named with text"); return 0; }
            if (!sh_rf_resolve(&g_host, loc->addr, loc->type, lua_tostring(L, -2), &field, why, sizeof why)) {
                say(err, cap, "%s", why);
                lua_pop(L, 2);
                return 0;
            }
            {
                size_t mark = g_at.len;
                const char *fname = lua_tostring(L, -2);
                ok = !g_at.on || (at_put(".", 1) && at_put(fname, strlen(fname)));
                if (ok) {
                    char child[512];
                    int n = snprintf(child, sizeof child, "%s%s%s", path, *path ? "." : "", fname);
                    if (n < 0 || n >= (int)sizeof child || strchr(fname, '.') || strchr(fname, '[')) {
                        say(why, sizeof why, "an object takes individual field names");
                        ok = 0;
                    } else ok = store_checked(L, &field, -1, why, sizeof why, root, child);
                }
                else say(why, sizeof why, "there was not enough memory");
                if (g_at.on && g_at.path) { g_at.len = mark; g_at.path[mark] = 0; }
            }
            sh_rf_loc_free(&field);
            if (!ok) { say(err, cap, "%s: %s", lua_tostring(L, -2), why); lua_pop(L, 2); return 0; }
            lua_pop(L, 1);
        }
        return 1;
    case SH_RF_POINTER: {
        void *p = NULL;
        if (lua_isnil(L, idx)) p = NULL;
        else if (is_a(loc->type, "idEntity")) {
            const char *actual;
            p = g_ops.to_entity ? g_ops.to_entity(L, g_ops.ctx, idx) : NULL;
            if (!p) { say(err, cap, "it takes an entity or nil, not %s", lua_kind(L, idx)); return 0; }
            actual = g_ops.entity_class ? g_ops.entity_class(g_ops.ctx, p) : NULL;
            if (!actual || !actual[0] || !is_a(actual, loc->type)) {
                say(err, cap, "it takes a %s or nil, not %s", loc->type,
                    (actual && actual[0]) ? actual : "an unknown entity");
                return 0;
            }
        } else if (is_resource_class(loc->type)) {
            if (lua_type(L, idx) != LUA_TSTRING) { say(err, cap, "it takes the name of a %s or nil, not %s", loc->type, lua_kind(L, idx)); return 0; }
            p = g_ops.resource_find ? g_ops.resource_find(g_ops.ctx, loc->type, lua_tostring(L, idx)) : NULL;
            if (!p) { say(err, cap, "the game has no %s named %s", loc->type, lua_tostring(L, idx)); return 0; }
        } else {
            say(err, cap, "it points at a %s, which a script cannot make; set the fields inside it", loc->type);
            return 0;
        }
        if (g_at.on && is_resource_class(loc->type)) {
            /* a pointer to a named resource is put back by the name it held */
            const void *old = NULL;
            const char *old_name;
            undo *u;
            if (!rd(loc->addr, (void *)&old, sizeof old) || !(u = undo_add(SH_RF_POINTER))) break;
            old_name = old && g_ops.resource_name ? g_ops.resource_name(g_ops.ctx, old) : NULL;
            u->was_text = old_name ? dup_text(old_name) : NULL;
            u->now_text = p ? dup_text(lua_tostring(L, idx)) : NULL;
            if ((old_name && !u->was_text) || (p && !u->now_text) || !g_ops.write ||
                !g_ops.write(g_ops.ctx, (void *)loc->addr, &p, sizeof p)) {
                undo_drop_last();
                break;
            }
            return 1;
        }
        if (!wr(loc->addr, &p, sizeof p)) break;
        return 1;
    }
    case SH_RF_LIST:
    case SH_RF_ARRAY: {
        long long n = sh_rf_count(&g_host, loc), k;
        if (n < 0) break;
        if (!lua_istable(L, idx)) { say(err, cap, "it is a list and takes a list, not %s", lua_kind(L, idx)); return 0; }
        if ((long long)lua_rawlen(L, idx) != n) {
            say(err, cap, "the list holds %lld element%s and the value has %lld; a script sets a list's elements, not its length",
                n, n == 1 ? "" : "s", (long long)lua_rawlen(L, idx));
            return 0;
        }
        for (k = 0; k < n; k++) {
            sh_rf_loc el;
            char why[256];
            int ok;
            if (!sh_rf_element(&g_host, loc, (uint32_t)k, &el, err, cap)) return 0;
            lua_rawgeti(L, idx, (lua_Integer)(k + 1));
            {
                size_t mark = g_at.len;
                char index[24];
                int ni = snprintf(index, sizeof index, "[%lld]", k + 1);
                ok = !g_at.on || at_put(index, (size_t)ni);
                if (ok) {
                    char child[512];
                    int nn = snprintf(child, sizeof child, "%s%s", path, index);
                    if (nn < 0 || nn >= (int)sizeof child) { say(why, sizeof why, "the field path is too long"); ok = 0; }
                    else ok = store_checked(L, &el, -1, why, sizeof why, root, child);
                }
                else say(why, sizeof why, "there was not enough memory");
                if (g_at.on && g_at.path) { g_at.len = mark; g_at.path[mark] = 0; }
            }
            lua_pop(L, 1);
            sh_rf_loc_free(&el);
            if (!ok) { say(err, cap, "[%lld]: %s", k + 1, why); return 0; }
        }
        return 1;
    }
    case SH_RF_REF:
        say(err, cap, "it is a reference the game keeps by itself; send the event that sets it instead");
        return 0;
    default:
        say(err, cap, "the game does not describe the type %s, so a script cannot write it", loc->type ? loc->type : "there");
        return 0;
    }
    say(err, cap, "the game's memory there could not be written");
    return 0;
}

static const char *kind_name(int kind)
{
    switch (kind) {
    case SH_RF_BOOL: return "boolean";
    case SH_RF_INT: case SH_RF_UINT: return "integer";
    case SH_RF_FLOAT: case SH_RF_DOUBLE: return "number";
    case SH_RF_ENUM: return "enum";
    case SH_RF_STR: return "text";
    case SH_RF_STRUCT: return "object";
    case SH_RF_POINTER: return "pointer";
    case SH_RF_REF: return "entity";
    case SH_RF_LIST: case SH_RF_ARRAY: return "list";
    default: return "unknown";
    }
}

/* The entity of argument 1 and its class; refuses when reflection is not bound. */
static void *subject(lua_State *L, const char *call, const char **cls)
{
    int kind;
    uint64_t key;
    void *ent;
    if (sh_script_handle_at(L, 1, &kind, &key) == 2) {
        if (kind == SH_API_KIND_DAMAGE_VIEW && !strcmp(call, "set"))
            sh_script_refuse(L, "damage parameters are read-only");
        ent = sh_script_handle_object(kind, key, cls);
        if (ent && (!*cls || !ready())) sh_script_refuse(L, "%s needs a reflected object", call);
        return ent;
    }
    ent = sh_script_api_entity(L, 1, call, NULL);
    if (!ready()) sh_script_refuse(L, "\"%s\" is unavailable: the game's type information could not be read in this session", call);
    if (!ent) return NULL;
    *cls = g_ops.entity_class ? g_ops.entity_class(g_ops.ctx, ent) : NULL;
    if (!*cls || !(*cls)[0]) *cls = "idEntity";
    return ent;
}

int sh_script_reflect_ready(void)
{
    return ready();
}

const sh_rf_host *sh_script_reflect_host(void)
{
    return ready() ? &g_host : NULL;
}

const char *sh_script_reflect_class_of(void *ent)
{
    const char *cls = (ready() && ent && g_ops.entity_class) ? g_ops.entity_class(g_ops.ctx, ent) : NULL;
    return cls && cls[0] ? cls : NULL;
}

const char *sh_script_reflect_name_of(const void *object)
{
    return (ready() && object && g_ops.resource_name) ? g_ops.resource_name(g_ops.ctx, object) : NULL;
}

int sh_script_reflect_is_a(const char *cls, const char *base)
{
    return cls && base && ready() && is_a(cls, base);
}

int sh_script_reflect_get(lua_State *L, const void *object, const char *cls, const char *path, const char *call, const char *decl_type)
{
    const field_root root = { object, cls, decl_type };
    sh_rf_loc loc;
    char err[320];
    int ok;
    if (!field_access(path_policy(&root, path)))
        return sh_script_refuse(L, "%s cannot read %s: the field is not available to scripts", call, path);
    if (!sh_rf_resolve(&g_host, object, cls, path, &loc, err, sizeof err))
        return sh_script_refuse(L, "\"%s\" could not read \"%s\": %s", call, path, err);
    ok = push_checked(L, &loc, err, sizeof err, &root, path);
    sh_rf_loc_free(&loc);
    if (!ok) return sh_script_refuse(L, "\"%s\" could not read \"%s\": %s", call, path, err);
    return 1;
}

int sh_script_reflect_set(lua_State *L, void *object, const char *cls, const char *path, int idx, const char *call,
                          int restore_at_map_end, const char *decl_type)
{
    const field_root root = { object, cls, decl_type };
    field_root target = root;
    const char *target_path = path;
    sh_rf_loc loc;
    sh_rf_anchor anchor;
    char err[320];
    int ok;
    if (!path[0]) return sh_script_refuse(L, "\"%s\" needs the field to write, such as \"team\"", call);
    {
        const sh_api_field_policy *policy = path_policy(&root, path);
        const char *why = NULL;
        if (decl_type && !sh_policy_decl_allows(decl_type, SH_POLICY_DECL_EDIT, &why))
            return sh_script_refuse(L, "%s cannot edit %s: %s", call, decl_type, why);
        if (field_access(policy) < SH_API_ACCESS_WRITE)
            return sh_script_refuse(L, "%s cannot write %s: %s", call, path, policy && policy->reason ? policy->reason : "the field is read-only");
        if (policy->ranged) {
            double v = lua_tonumber(L, idx);
            if (lua_type(L, idx) != LUA_TNUMBER || !isfinite(v) || v < policy->min || v > policy->max)
                return sh_script_refuse(L, "%s needs a value for %s in the allowed range", call, path);
        }
        if (policy->access == SH_API_ACCESS_WRITE_RESTORE) restore_at_map_end = 1;
    }
    if (!sh_rf_resolve_anchored(&g_host, object, cls, path, is_resource_class, &loc, &anchor, err, sizeof err))
        return sh_script_refuse(L, "\"%s\" could not write \"%s\": %s", call, path, err);
    /* The undo is decided by where the write lands, not by the call: a field of an object that outlives the map
     * (the decl itself, or one a pointer on the way leads to) is put back at the map's end; an entity's own fields
     * end with the entity. */
    memset(&g_at, 0, sizeof g_at);
    if (anchor.object) {
        /* Even an explicit write grant for a dotted entity path cannot
         * grant access to fields on the resource it points to. Recheck
         * the leaf and any children in the same context we journal. */
        target.object = anchor.object;
        target.cls = target.decl = anchor.cls;
        target_path = path + anchor.at;
        g_at.on = 1;
        g_at.object = anchor.object;
        g_at.cls = anchor.cls;
        ok = at_put(target_path, strlen(target_path));
    } else if (restore_at_map_end) {
        g_at.on = 1;
        g_at.object = object;
        g_at.cls = cls;
        ok = at_put(path, strlen(path));
    } else ok = 1;
    if (g_at.on) {
        g_at.name = g_ops.resource_name ? g_ops.resource_name(g_ops.ctx, g_at.object) : NULL;
        /* Only allow persistent writes on objects that can be re-resolved by (cls, name) at map end,
         * so restore never dereferences a stale raw pointer after a reload or re-parse. */
        if (!g_at.name || !g_at.name[0] || !g_ops.resource_find ||
            g_ops.resource_find(g_ops.ctx, g_at.cls, g_at.name) != g_at.object) {
            g_at.name = NULL;
            if (ok) {
                say(err, sizeof err, "the object %s cannot be safely restored at map end by name",
                    g_at.cls ? g_at.cls : "there");
                ok = 0;
            }
        } else if (!ok) {
            say(err, sizeof err, "there was not enough memory");
        }
    }
    if (ok) ok = store_checked(L, &loc, idx, err, sizeof err, &target, target_path);
    free(g_at.path);
    memset(&g_at, 0, sizeof g_at);
    free(anchor.cls);
    sh_rf_loc_free(&loc);
    if (!ok) return sh_script_refuse(L, "\"%s\" could not write \"%s\": %s", call, path, err);
    lua_pushboolean(L, 1);
    return 1;
}

int sh_script_reflect_fields(lua_State *L, const void *object, const char *cls, const char *path, const char *call, const char *decl_type)
{
    const field_root root = { object, cls, decl_type };
    sh_rf_loc loc;
    char err[320];
    const char *chain[512];
    int depth = 0, d, n = 0;
    const char *c;
    if (!field_access(path_policy(&root, path)))
        return sh_script_refuse(L, "%s cannot read %s: the field is not available to scripts", call, path);
    if (!sh_rf_resolve(&g_host, object, cls, path, &loc, err, sizeof err))
        return sh_script_refuse(L, "\"%s\" could not read \"%s\": %s", call, path, err);
    if (loc.kind != SH_RF_STRUCT) {
        lua_newtable(L);
        lua_pushstring(L, kind_name(loc.kind)); lua_setfield(L, -2, "kind");
        lua_pushstring(L, loc.type ? loc.type : ""); lua_setfield(L, -2, "type");
        sh_rf_loc_free(&loc);
        return 1;
    }
    c = loc.type;
    while (c && c[0] && depth < 512) {
        const char *super;
        chain[depth++] = c;
        super = g_host.class_super ? g_host.class_super(g_host.ctx, c) : NULL;
        if (!super || !strcmp(super, c)) break;
        c = super;
    }
    lua_newtable(L);
    for (d = depth - 1; d >= 0; d--) {
        uint32_t i;
        sh_rf_field f;
        for (i = 0; g_host.class_field && (memset(&f, 0, sizeof f), g_host.class_field(g_host.ctx, chain[d], i, &f)); i++) {
            sh_rf_loc fl;
            char why[160];
            if (!f.name || !f.name[0]) continue;
            if (!sh_rf_field_place(&g_host, loc.addr, &f, &fl, why, sizeof why)) continue;
            lua_createtable(L, 0, 3);
            lua_pushstring(L, f.name); lua_setfield(L, -2, "name");
            lua_pushfstring(L, "%s%s", f.type ? f.type : "", f.ops ? f.ops : ""); lua_setfield(L, -2, "type");
            {
                char key[512];
                int nkey = snprintf(key, sizeof key, "%s%s%s", path, *path ? "." : "", f.name);
                unsigned access = nkey < 0 || nkey >= (int)sizeof key ? SH_API_ACCESS_NONE
                    : field_access(path_policy(&root, key));
                lua_pushstring(L, sh_policy_access_word(access)); lua_setfield(L, -2, "access");
            }
            lua_pushstring(L, kind_name(fl.kind)); lua_setfield(L, -2, "kind");
            lua_rawseti(L, -2, (lua_Integer)++n);
            sh_rf_loc_free(&fl);
        }
    }
    sh_rf_loc_free(&loc);
    return 1;
}

static int l_get(lua_State *L)
{
    const char *cls = NULL, *path = luaL_optstring(L, 2, "");
    void *ent = subject(L, "get", &cls);
    if (!ent) { lua_pushnil(L); return 1; }
    return sh_script_reflect_get(L, ent, cls, path, "get", NULL);
}

static int l_set(lua_State *L)
{
    const char *cls = NULL, *path = luaL_checkstring(L, 2);
    void *ent = subject(L, "set", &cls);
    luaL_checkany(L, 3);
    if (!ent) { lua_pushboolean(L, 0); return 1; }
    return sh_script_reflect_set(L, ent, cls, path, 3, "set", 0, NULL);
}

static int l_fields(lua_State *L)
{
    const char *cls = NULL, *path = luaL_optstring(L, 2, "");
    void *ent = subject(L, "fields", &cls);
    if (!ent) { lua_pushnil(L); return 1; }
    return sh_script_reflect_fields(L, ent, cls, path, "fields", NULL);
}

static int l_class(lua_State *L)
{
    const char *cls = NULL;
    void *ent = subject(L, "class", &cls);
    if (!ent) { lua_pushnil(L); return 1; }
    lua_pushstring(L, cls);
    return 1;
}

static int l_bounds(lua_State *L)
{
    float mins[3], maxs[3];
    void *ent = sh_script_api_entity(L, 1, "bounds", NULL);
    if (!sh_rf_bounds(&g_host, &g_bounds, ent, mins, maxs)) { lua_pushnil(L); return 1; }
    sh_script_api_push_vec(L, mins);
    sh_script_api_push_vec(L, maxs);
    return 2;
}

/* enum(name) -> { MEMBER = number, ... } */
static int l_enum(lua_State *L)
{
    const char *name = luaL_checkstring(L, 1), *member = NULL;
    long long value = 0;
    uint32_t i;
    if (!ready()) return sh_script_refuse(L, "\"enum\" is unavailable: the game's type information could not be read in this session");
    if (!enum_known(name) || !g_ops.enum_member || !g_ops.enum_member(g_ops.ctx, name, 0, &member, &value))
        return sh_script_refuse(L, "\"enum\" found no enum named %s in the game", name);
    lua_newtable(L);
    for (i = 0; g_ops.enum_member(g_ops.ctx, name, i, &member, &value); i++) {
        lua_pushinteger(L, (lua_Integer)value);
        lua_setfield(L, -2, member);
    }
    return 1;
}

#include "script_api_core_reflect.gen.h"

void sh_script_api_reflect_register(void)
{
    static int done;
    if (done) return;
    done = 1;
    sh_script_api_add_rows(k_api_core_reflect, K_API_CORE_REFLECT_COUNT);
    sh_script_api_add_closer(sh_script_reflect_restore);
}

#ifndef SH_SCRIPT_PURE
#include <windows.h>
#include "../typeinfo.h"
#include "script_hook_sites.h"

#define ENT_DECL_OFF        0x6D0u      /* idEntity: its entityDef */
#define DECL_CLASSNAME_OFF  0x60u       /* idDeclEntityDef: the class name */
#define RESOURCE_NAME_OFF   0x08u       /* idResource: its name */
#define IDSTR_LEN_OFF       0x08u
#define IDSTR_DATA_OFF      0x10u

int sh_script_node_idstr_assign(void *str, const char *text);   /* script_api_snapmap_node.c: the engine's idStr assign */
void *sh_script_combat_decl(const char *type, const char *name); /* script_api_render_combat.c: a decl by type and name */

static int e_class_size(void *c, const char *type, uint32_t *size) { (void)c; return sh_typeinfo_class(type, size, NULL); }
static const char *e_class_super(void *c, const char *type)
{
    const char *super = NULL;
    (void)c;
    return sh_typeinfo_class(type, NULL, &super) ? super : NULL;
}
static int e_class_field(void *c, const char *type, uint32_t index, sh_rf_field *out)
{
    sh_ti_field f;
    (void)c;
    if (!sh_typeinfo_class_field(type, index, &f)) return 0;
    out->type = f.type; out->ops = f.ops; out->name = f.name; out->offset = f.offset; out->size = f.size;
    out->getter = f.getter; out->setter = f.setter;
    return 1;
}
static int e_enum_member(void *c, const char *type, uint32_t index, const char **member, long long *value)
{
    (void)c;
    return sh_typeinfo_enum_member(type, index, member, value);
}
static int e_enum_value(void *c, const char *type, const char *member, long long *value)
{
    uint32_t i;
    const char *name = NULL;
    long long v = 0;
    (void)c;
    for (i = 0; sh_typeinfo_enum_member(type, i, &name, &v); i++) {
        if (!member) return 1;
        if (name && !_stricmp(name, member)) { if (value) *value = v; return 1; }
    }
    return 0;
}
static const char *e_enum_name(void *c, const char *type, long long value)
{
    uint32_t i;
    const char *name = NULL;
    long long v = 0;
    (void)c;
    for (i = 0; sh_typeinfo_enum_member(type, i, &name, &v); i++)
        if (v == value) return name;
    return NULL;
}
static int e_read(void *c, const void *addr, void *out, size_t n)
{
    (void)c;
    if (!addr) return 0;
    __try { memcpy(out, addr, n); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return 1;
}

/* Empty static bodies can return the world's fallback clip. GetBounds(0) identifies the actual body. */
static const void *e_body_clip(void *ctx, const void *physics, uint32_t bounds_offset)
{
    (void)ctx;
    __try {
        void *const *methods = *(void *const *const *)physics;
        const void *(*clip)(const void *, int) = (const void *(*)(const void *, int))methods[0x10 / sizeof(void *)];
        const void *(*bounds)(const void *, int) = (const void *(*)(const void *, int))methods[0x50 / sizeof(void *)];
        const uint8_t *body = clip ? (const uint8_t *)clip(physics, 0) : NULL;
        return body && bounds && bounds(physics, 0) == body + bounds_offset ? body : NULL;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return NULL; }
}
static int e_write(void *c, void *addr, const void *in, size_t n)
{
    (void)c;
    if (!addr) return 0;
    __try { memcpy(addr, in, n); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return 1;
}
static const char *e_entity_class(void *c, void *ent)
{
    const char *name = NULL;
    (void)c;
    __try {
        const uint8_t *decl = *(const uint8_t *const *)((const uint8_t *)ent + ENT_DECL_OFF);
        if (decl) name = *(const char *const *)(decl + DECL_CLASSNAME_OFF);
        if (name && !name[0]) name = NULL;
    } __except (EXCEPTION_EXECUTE_HANDLER) { name = NULL; }
    return name;
}
static int e_follow_ref(void *c, const void *addr, const char *declared, const void **object, const char **cls)
{
    const sh_script_engine *e = sh_script_api_engine();
    uint32_t id = 0;
    void *ent;
    (void)c;
    if (!e || !e->resolve || !e_read(NULL, (const uint8_t *)addr + SH_RF_REF_SPAWN_ID, &id, sizeof id)) return 0;
    if (!is_a(declared, "idEntity") && is_a(declared, "idEventReceiver")) {
        /* Managed non-entities have object numbers, outside the entity table.
         * Follow only a resolved weak reference. A pending reference can still
         * carry the previous target in its cache. */
        uint32_t serial;
        const void *const *vt;
        if (!e_read(NULL, (const uint8_t *)addr + 4, &serial, sizeof serial) || serial != id ||
            !e_read(NULL, (const uint8_t *)addr + 8, &ent, sizeof ent) || !ent ||
            !e_read(NULL, ent, &vt, sizeof vt) || !(*cls = sh_rtti_class_of(vt)) ||
            !is_a(*cls, declared)) return 0;
        *object = ent;
        return 1;
    }
    /* An encounter can publish its idAI2 in spawnedAI before populating
     * the weak cache. Resolve the complete serialized generation only for
     * that pending AI reference. Never revive a stale live generation. */
    if (id == 0x01fffffeu && declared && !strcmp(declared, "idAI2")) {
        uint32_t serial;
        if (!e_read(NULL, (const uint8_t *)addr + 4, &serial, sizeof serial) ||
            serial == id || !(ent = e->resolve(serial))) return 0;
        *cls = e_entity_class(NULL, ent);
        if (!*cls || !is_a(*cls, declared)) return 0;
        *object = ent;
        return 1;
    }
    ent = e->resolve(id);
    if (!ent) return 0;
    *object = ent;
    *cls = e_entity_class(NULL, ent);
    if (!*cls) *cls = declared;
    return 1;
}
static const char *e_object_class(void *c, const void *object, const char *declared)
{
    (void)c;
    if (is_a(declared, "idEntity")) return e_entity_class(NULL, (void *)object);
    if (is_a(declared, "idEventReceiver")) {
        const void *const *vt;
        const char *actual = e_read(NULL, object, &vt, sizeof vt) ? sh_rtti_class_of(vt) : NULL;
        if (actual && is_a(actual, declared)) return actual;
    }
    return NULL;
}
static char *e_str_read(void *c, const void *idstr, size_t *len)
{
    char *out = NULL;
    (void)c;
    __try {
        int n = *(const int *)((const uint8_t *)idstr + IDSTR_LEN_OFF);
        const char *data = *(const char *const *)((const uint8_t *)idstr + IDSTR_DATA_OFF);
        if (n >= 0 && data && (out = (char *)malloc((size_t)n + 1)) != NULL) {
            memcpy(out, data, (size_t)n);
            out[n] = 0;
            *len = (size_t)n;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { free(out); out = NULL; }
    return out;
}
static int e_str_assign(void *c, void *idstr, const char *text) { (void)c; return sh_script_node_idstr_assign(idstr, text); }
static const char *e_resource_name(void *c, const void *object)
{
    const char *name = NULL;
    (void)c;
    __try { name = *(const char *const *)((const uint8_t *)object + RESOURCE_NAME_OFF); if (name && !name[0]) name = NULL; }
    __except (EXCEPTION_EXECUTE_HANDLER) { name = NULL; }
    return name;
}
/* A class name does not always invert the registry key. For instance
 * idDeclWeapon_ArcCannonData is registered as weaponDataArcCannon.
 * Resolve the class in the same registry used by decl() before journaling
 * a pointer edit or looking up its owner during map-end restoration. */
static int registered_class(const char *type, const char *cls)
{
    const uint8_t *m = sh_script_decl_type_manager(type);
    const char *actual = NULL;
    if (!m || !e_read(NULL, m + 0x10, &actual, sizeof actual) || !actual) return 0;
    __try { return !strcmp(cls, actual); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
static void *e_resource_find(void *c, const char *cls, const char *name)
{
    char type[256];
    const char *t = cls;
    (void)c;
    if (!strncmp(t, "idDecl", 6)) t += 6;
    else if (!strncmp(t, "id", 2)) t += 2;
    if (!t[0] || strlen(t) >= sizeof type) return NULL;
    strcpy_s(type, sizeof type, t);
    type[0] = (char)tolower((unsigned char)type[0]);
    if (!registered_class(type, cls)) {
        for (size_t i = 0; i < SH_API_DECL_POLICY_COUNT; ++i) {
            const sh_api_decl_policy *entry = &SH_API_DECL_POLICY[i];
            if (entry->read && registered_class(entry->type, cls)) {
                void *match = sh_script_combat_decl(entry->type, name);
                if (match) return match;
            }
        }
    }
    return sh_script_combat_decl(type, name);
}
static void e_push_entity(lua_State *L, void *c, void *ent) { (void)c; sh_script_api_push_engine_entity(L, ent); }
static void *e_to_entity(lua_State *L, void *c, int idx)
{
    (void)c;
    if (!luaL_testudata(L, idx, "entity")) return NULL;
    return sh_script_api_entity(L, idx, "set", NULL);
}

int sh_script_api_reflect_install(void)
{
    static const sh_rf_host host = { NULL, e_class_size, e_class_super, e_class_field, e_enum_value, e_enum_name, e_read,
                                     e_follow_ref, e_object_class, e_body_clip };
    static const sh_script_reflect_ops ops = { NULL, e_entity_class, e_write, e_str_read, e_str_assign, e_resource_name,
                                               e_resource_find, e_push_entity, e_to_entity, e_enum_member };
    sh_script_api_reflect_register();
    sh_script_api_reflect_set(&host, &ops);
    return 1;
}
#endif /* SH_SCRIPT_PURE */
