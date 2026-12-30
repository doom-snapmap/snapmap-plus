/* The calls that reach the whole game (script_api_game.h): engine events by
 * name, SnapMap events, cvars and decls. The first half is the Lua side over
 * the engine seams; the second half, without SH_SCRIPT_PURE, binds them. */
#include <stdio.h>
#include <ctype.h>
#include <math.h>
#include "script_internal.h"
#include <stdlib.h>
#include <string.h>
#include "script_api_game.h"
#include "script_policy.h"
#include "script_event_bus.h"
#include "../map_cvars.h"
#include "../config_json.h"
#include "script_api_reflect.h"

static sh_script_game_ops g_ops;
static int g_have_ops;
static int g_target_cvars_held;
#define OP(fn) (g_have_ops && g_ops.fn)

#ifndef SH_SCRIPT_PURE
int sh_script_player_start_tick(void);
#endif

void sh_script_api_game_set(const sh_script_game_ops *ops)
{
    if (ops) { g_ops = *ops; g_have_ops = 1; }
    else { memset(&g_ops, 0, sizeof g_ops); g_have_ops = 0; }
    g_target_cvars_held = 0;
    sh_map_cvars_writer(g_ops.cvar_journal);
    sh_map_cvars_journal_filter(g_ops.cvar_archived);
}

static const char *value_words(lua_State *L, int arg)
{
    if (lua_isnoneornil(L, arg)) return "nothing";
    if (luaL_testudata(L, arg, "entity")) return "an entity";
    if (luaL_testudata(L, arg, "decl")) return "a decl";
    switch (lua_type(L, arg)) {
    case LUA_TNUMBER: return "a number";
    case LUA_TSTRING: return "text";
    case LUA_TBOOLEAN: return "true or false";
    case LUA_TTABLE: return "a table";
    default: return luaL_typename(L, arg);
    }
}

typedef struct decl_ud {
    void *ptr;
    const char *type;   /* the type as the script named it, kept in the userdata after the struct */
    const char *full;
    const char *cls;    /* "" when the game does not describe the type; after the type */
} decl_ud;

static decl_ud *check_decl_ud(lua_State *L, const char *call)
{
    decl_ud *d = (decl_ud *)luaL_testudata(L, 1, "decl");
    if (!d) sh_script_refuse(L, "\"%s\" is a call on a decl (from decl()), got %s", call, value_words(L, 1));
    return d;
}

static int decl_current(const decl_ud *d)
{
    return OP(decl) && g_ops.decl(d->type, d->full) == d->ptr;
}

static const char *decl_cls(lua_State *L, decl_ud *d, const char *call)
{
    if (!decl_current(d)) sh_script_refuse(L, "%s cannot use a decl that was removed or replaced", call);
    if (!sh_script_reflect_ready())
        sh_script_refuse(L, "\"%s\" is unavailable: the game's type information could not be read in this session", call);
    if (!d->cls[0]) sh_script_refuse(L, "\"%s\" cannot look inside a %s decl: the game does not describe that type", call, d->type);
    return d->cls;
}

static int d_get(lua_State *L)
{
    decl_ud *d = check_decl_ud(L, "get");
    return sh_script_reflect_get(L, d->ptr, decl_cls(L, d, "get"), luaL_optstring(L, 2, ""), "get", d->type);
}

static int d_set(lua_State *L)
{
    decl_ud *d = check_decl_ud(L, "set");
    const char *path = luaL_checkstring(L, 2);
    luaL_checkany(L, 3);
    return sh_script_reflect_set(L, d->ptr, decl_cls(L, d, "set"), path, 3, "set", 1, d->type);
}

static int d_fields(lua_State *L)
{
    decl_ud *d = check_decl_ud(L, "fields");
    return sh_script_reflect_fields(L, d->ptr, decl_cls(L, d, "fields"), luaL_optstring(L, 2, ""), "fields", d->type);
}

static int d_name(lua_State *L)
{
    decl_ud *d = check_decl_ud(L, "name");
    const char *name = OP(decl_name) && decl_current(d) ? g_ops.decl_name(d->ptr) : NULL;
    if (name) lua_pushstring(L, name);
    else lua_pushnil(L);
    return 1;
}

static int d_type(lua_State *L)
{
    lua_pushstring(L, check_decl_ud(L, "type")->type);
    return 1;
}

static int d_class(lua_State *L)
{
    decl_ud *d = check_decl_ud(L, "class");
    if (*d->cls) lua_pushstring(L, d->cls); else lua_pushnil(L);
    return 1;
}

static int d_exists(lua_State *L)
{
    decl_ud *d = check_decl_ud(L, "exists");
    lua_pushboolean(L, decl_current(d));
    return 1;
}

static int d_eq(lua_State *L)
{
    decl_ud *a = (decl_ud *)luaL_testudata(L, 1, "decl"), *b = (decl_ud *)luaL_testudata(L, 2, "decl");
    lua_pushboolean(L, a && b && a->ptr == b->ptr);
    return 1;
}

/* decl(type, name) */
static int l_decl(lua_State *L)
{
    const char *type = sh_script_api_check_text(L, 1, "decl", "the decl's type (such as \"damage\")", SH_SCRIPT_TEXT_ANY);
    const char *full, *cls;
    int is_game = 0;
    void *ptr;
    decl_ud *d;
    const char *why = NULL;
    if (!sh_policy_decl_allows(type, SH_POLICY_DECL_READ, &why))
        return sh_script_refuse(L, "decl cannot read %s: %s", type, why);
    if (lua_type(L, 2) != LUA_TSTRING && !lua_isuserdata(L, 2))
        sh_script_refuse(L, "\"decl\" needs the decl's name as its second value, got %s", value_words(L, 2));
    full = sh_script_check_name(L, 2, "decl", 1, &is_game);
    if (!OP(decl)) return sh_script_refuse(L, "\"decl\" is unavailable: the game's decls could not be reached in this session");
    ptr = g_ops.decl(type, full);
    if (!ptr)
        return sh_script_refuse(L, is_game ? "\"decl\" found no %s decl named %s in the game"
                                           : "\"decl\" found no %s decl \"%s\" in this mod; a decl of the game is "
                                             "decl(type, native(name))", type, is_game ? full : lua_tostring(L, 2));
    cls = OP(decl_class) ? g_ops.decl_class(type) : NULL;
    if (!cls) cls = "";
    {
        /* the names live in the userdata itself, whatever their length */
        size_t tl = strlen(type) + 1, cl = strlen(cls) + 1;
        char *text;
        d = (decl_ud *)lua_newuserdatauv(L, sizeof *d + tl + cl + strlen(full) + 1, 0);
        text = (char *)(d + 1);
        memcpy(text, type, tl);
        memcpy(text + tl, cls, cl);
        d->ptr = ptr;
        d->type = text;
        d->cls = text + tl;
        d->full = text + tl + cl;
        memcpy(text + tl + cl, full, strlen(full) + 1);
    }
    luaL_setmetatable(L, "decl");
    return 1;
}

/* Keep identities through script reload. A lookup must still return the same
 * fileless resource before a previous registration can be reused. */
typedef struct created_decl {
    struct created_decl *next;
    void *ptr;
    char *type, *name;
} created_decl;
static created_decl *g_created;

static void prune_decls(void)
{
    created_decl **at = &g_created;
    while (*at) {
        created_decl *d = *at;
        if (OP(decl) && g_ops.decl(d->type, d->name) == d->ptr) at = &d->next;
        else { *at = d->next; free(d->type); free(d->name); free(d); }
    }
}

int sh_script_decl_created(const void *decl)
{
    created_decl *d;
    for (d = g_created; d; d = d->next)
        if (decl && d->ptr == decl && OP(decl) && g_ops.decl(d->type, d->name) == decl) return 1;
    return 0;
}

static int identifier(const char *name)
{
    if (!name || !*name) return 0;
    for (; *name; name++) if (!isalnum((unsigned char)*name) && *name != '_') return 0;
    return 1;
}

static void decl_text(lua_State *L, luaL_Buffer *b, int idx, int depth)
{
    idx = lua_absindex(L, idx);
    if (!lua_checkstack(L, 6) || depth > 32) luaL_error(L, "create_decl needs a finite table");
    switch (lua_type(L, idx)) {
    case LUA_TTABLE:
        luaL_addstring(b, "{\n");
        lua_pushnil(L);
        while (lua_next(L, idx)) {
            if (lua_type(L, -2) != LUA_TSTRING || !identifier(lua_tostring(L, -2)))
                luaL_error(L, "create_decl needs field names made of letters, digits and underscores");
            luaL_addstring(b, lua_tostring(L, -2));
            luaL_addstring(b, " = ");
            decl_text(L, b, -1, depth + 1);
            luaL_addstring(b, ";\n");
            lua_pop(L, 1);
        }
        luaL_addchar(b, '}');
        break;
    case LUA_TBOOLEAN: luaL_addstring(b, lua_toboolean(L, idx) ? "true" : "false"); break;
    case LUA_TNUMBER:
        if (!isfinite(lua_tonumber(L, idx))) luaL_error(L, "create_decl needs finite numbers");
        luaL_addstring(b, lua_tostring(L, idx));
        break;
    case LUA_TSTRING: {
        size_t n, i;
        const char *v = lua_tolstring(L, idx, &n);
        luaL_addchar(b, '"');
        for (i = 0; i < n; i++) {
            if ((unsigned char)v[i] < 32) luaL_error(L, "create_decl needs printable text");
            if (v[i] == '"' || v[i] == '\\') luaL_addchar(b, '\\');
            luaL_addchar(b, v[i]);
        }
        luaL_addchar(b, '"');
        break;
    }
    default: luaL_error(L, "create_decl takes text, numbers, booleans and nested tables");
    }
}

static int l_create_decl(lua_State *L)
{
    const char *type = sh_script_api_check_text(L, 1, "create_decl", "a declaration type", SH_SCRIPT_TEXT_ANY);
    const char *why = NULL, *name, *text;
    void *ptr;
    if (!sh_policy_decl_allows(type, SH_POLICY_DECL_CREATE, &why))
        return sh_script_refuse(L, "create_decl cannot create %s: %s", type, why);
    if (!OP(create) || !OP(decl)) return sh_script_refuse(L, "create_decl is unavailable in this game build");
    if (lua_gettop(L) != 3) return sh_script_refuse(L, "create_decl needs a type, a name and text or a table");
    name = sh_script_check_name(L, 2, "create_decl", 0, NULL);
    if (lua_istable(L, 3)) {
        luaL_Buffer buf;
        luaL_buffinit(L, &buf);
        decl_text(L, &buf, 3, 0);
        luaL_pushresult(&buf);
        text = lua_tostring(L, -1);
    } else text = sh_script_api_check_text(L, 3, "create_decl", "text or a table", SH_SCRIPT_TEXT_ANY);
    prune_decls();
    ptr = g_ops.decl(type, name);
    if (ptr && !sh_script_decl_created(ptr))
        return sh_script_refuse(L, "create_decl cannot replace the existing %s declaration %s", type, name);
    if (!ptr) {
        created_decl *d = (created_decl *)calloc(1, sizeof *d);
        if (!d) return luaL_error(L, "not enough memory");
        d->type = _strdup(type);
        d->name = _strdup(name);
        if (!d->type || !d->name || !(d->ptr = g_ops.create(type, name, text))) {
            free(d->type); free(d->name); free(d);
            return sh_script_refuse(L, "create_decl could not create %s as a map declaration", name);
        }
        d->next = g_created;
        g_created = d;
    }
    lua_settop(L, 2);
    return l_decl(L);
}

typedef struct {
    const char *prefix, *mod;
    char **names;
    int count, capacity;
} decl_names;

static int collect_name(void *context, const char *name)
{
    decl_names *list = (decl_names *)context;
    if (!name || !*name || _strnicmp(name, list->prefix, strlen(list->prefix))) return 1;
    if (list->mod) {
        size_t n = strlen(list->mod);
        if (_strnicmp(name, "mods/", 5) || _strnicmp(name + 5, list->mod, n) || name[5 + n] != '/') return 1;
    }
    if (list->count == list->capacity) {
        int cap = list->capacity ? list->capacity * 2 : 32;
        char **names = (char **)realloc(list->names, (size_t)cap * sizeof *names);
        if (!names) return 0;
        list->names = names;
        list->capacity = cap;
    }
    if (!(list->names[list->count] = _strdup(name))) return 0;
    list->count++;
    return 1;
}

static int free_names(lua_State *L)
{
    decl_names *list = (decl_names *)lua_touserdata(L, 1);
    int i;
    for (i = 0; i < list->count; i++) free(list->names[i]);
    free(list->names);
    return 0;
}

static int compare_names(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static const char *readable_type(lua_State *L, const char *call)
{
    const char *why = NULL, *type;
    /* The callable decl namespace supports decl.list(type) as well as the
     * method spelling shown in the generated Decl reference. */
    if (lua_istable(L, 1)) {
        lua_getglobal(L, "decl");
        if (lua_rawequal(L, 1, -1)) lua_remove(L, 1);
        lua_pop(L, 1);
    } else if (luaL_testudata(L, 1, "decl")) {
        lua_remove(L, 1);
    }
    type = sh_script_api_check_text(L, 1, call, "a decl type", SH_SCRIPT_TEXT_ANY);
    if (!sh_policy_decl_allows(type, SH_POLICY_DECL_READ, &why))
        sh_script_refuse(L, "%s cannot read %s: %s", call, type, why);
    return type;
}

static int l_decl_list(lua_State *L)
{
    const char *type = readable_type(L, "decl.list"), *prefix = "", *mod = NULL;
    decl_names *list;
    int i;
    if (lua_gettop(L) > 2) return sh_script_refuse(L, "decl.list takes a type and an optional prefix or options");
    if (lua_istable(L, 2)) {
        lua_pushnil(L);
        while (lua_next(L, 2)) {
            const char *key = sh_script_api_check_text(L, -2, "decl.list", "an option name", SH_SCRIPT_TEXT_ANY);
            if (!strcmp(key, "prefix")) {
                if (lua_type(L, -1) != LUA_TSTRING || strlen(prefix = lua_tostring(L, -1)) != lua_rawlen(L, -1))
                    return sh_script_refuse(L, "decl.list needs a text prefix");
            } else if (!strcmp(key, "mod")) {
                if (lua_isboolean(L, -1)) mod = lua_toboolean(L, -1) ? sh_script_salt(L) : NULL;
                else {
                    mod = sh_script_api_check_text(L, -1, "decl.list", "a mod salt", SH_SCRIPT_TEXT_ANY);
                    if (!identifier(mod)) return sh_script_refuse(L, "decl.list needs a mod salt or a boolean");
                }
            } else return sh_script_refuse(L, "decl.list does not know option %s", key);
            lua_pop(L, 1);
        }
    } else if (!lua_isnoneornil(L, 2)) {
        if (lua_type(L, 2) != LUA_TSTRING || strlen(prefix = lua_tostring(L, 2)) != lua_rawlen(L, 2))
            return sh_script_refuse(L, "decl.list needs a prefix or options");
    }
    list = (decl_names *)lua_newuserdatauv(L, sizeof *list, 0);
    memset(list, 0, sizeof *list);
    list->prefix = prefix;
    list->mod = mod;
    if (luaL_newmetatable(L, "snapmap-plus.decl-names")) {
        lua_pushcfunction(L, free_names);
        lua_setfield(L, -2, "__close");
    }
    lua_setmetatable(L, -2);
    lua_toclose(L, -1);
    if (!OP(each_decl) || !g_ops.each_decl(type, collect_name, list))
        return sh_script_refuse(L, "decl.list could not read the game's %s list", type);
    if (list->count > 1) qsort(list->names, list->count, sizeof *list->names, compare_names);
    lua_createtable(L, list->count, 0);
    for (i = 0; i < list->count; i++) {
        lua_pushstring(L, list->names[i]);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static int l_decl_precache(lua_State *L)
{
    const char *type = readable_type(L, "decl.precache");
    if (lua_gettop(L) != 2) return sh_script_refuse(L, "decl.precache takes a type and a name");
    const char *name = sh_script_check_name(L, 2, "decl.precache", 1, NULL);
    /* DeclFind with makeDefault off still materializes a real source on a
     * miss. Never leave a default resource behind for an unknown name. */
    lua_pushboolean(L, OP(decl) && g_ops.decl(type, name));
    return 1;
}

static int call_decl(lua_State *L)
{
    lua_remove(L, 1);
    return l_decl(L);
}

static void open_decl(lua_State *L)
{
    luaL_newmetatable(L, "decl");
    lua_newtable(L);
    sh_script_api_fill(L, SH_API_NS_DECL);
    /* decl(type, name) is a callable namespace. Only the two type-level
     * operations can be called without a decl handle. */
    lua_newtable(L);
    lua_getfield(L, -2, "list"); lua_setfield(L, -2, "list");
    lua_getfield(L, -2, "precache"); lua_setfield(L, -2, "precache");
    lua_newtable(L);
    lua_pushcfunction(L, call_decl); lua_setfield(L, -2, "__call");
    lua_pushboolean(L, 0); lua_setfield(L, -2, "__metatable");
    lua_setmetatable(L, -2);
    lua_setglobal(L, "decl");
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, d_eq);
    lua_setfield(L, -2, "__eq");
    lua_pushstring(L, "decl");
    lua_setfield(L, -2, "__metatable");
    lua_pop(L, 1);
}

static const char *arg_word(char t)
{
    switch (t) {
    case 'i': return "whole number";
    case 'b': return "true or false";
    case 'f': return "number";
    case 'v': return "position";
    case 'a': return "angles";
    case 'c': return "color";
    case 's': return "text";
    case '1': return "animation state";
    case '2': return "joint name";
    case 'e': case 'r': return "entity";
    case 'd': return "decl";
    default: return NULL;
    }
}

/* The event's format, or a refusal. Returns how many values a script passes. */
static int event_shape(lua_State *L, const char *call, const char *name, char *format, size_t cap)
{
    const sh_script_engine *e = sh_script_api_engine();
    int want = 0, i, n;
    if (!e || !e->event_format || !e->event)
        sh_script_refuse(L, "\"%s\" is unavailable: the game's events could not be reached in this session", call);
    if (!e->event_format(name, format, cap))
        sh_script_refuse(L, "\"%s\" found no event named %s in the game", call, name);
    n = (int)strlen(format);
    if (n > SH_SCRIPT_EVENT_ARGS)
        sh_script_refuse(L, "\"%s\" cannot send %s: it takes %d values and the game passes at most %d", call, name, n,
                         SH_SCRIPT_EVENT_ARGS);
    for (i = 0; i < n; i++) {
        if (format[i] == '4') continue;            /* the animation that sent it: none, from a script */
        if (!arg_word(format[i]))
            sh_script_refuse(L, "\"%s\" cannot send %s: value %d is of a kind only the game makes", call, name, want + 1);
        want++;
    }
    return want;
}

static void push_shape(lua_State *L, const char *format)
{
    luaL_Buffer b;
    int i, any = 0;
    luaL_buffinit(L, &b);
    for (i = 0; format[i]; i++) {
        if (format[i] == '4') continue;
        if (any++) luaL_addstring(&b, ", ");
        luaL_addstring(&b, arg_word(format[i]));
    }
    if (!any) luaL_addstring(&b, "nothing");
    luaL_pushresult(&b);
}

static float table_number(lua_State *L, int t, const char *key, int index, int *ok)
{
    double v = 0;
    lua_getfield(L, t, key);
    if (lua_isnil(L, -1)) { lua_pop(L, 1); lua_rawgeti(L, t, index); }
    if (lua_type(L, -1) == LUA_TNUMBER) v = lua_tonumber(L, -1);
    else *ok = 0;
    lua_pop(L, 1);
    return (float)v;
}

static void bad_value(lua_State *L, const char *call, const char *name, int pos, char t, int arg)
{
    sh_script_refuse(L, "\"%s\" needs %s %s as value %d of %s, got %s", call,
                     strchr("aie", arg_word(t)[0]) ? "an" : "a", arg_word(t), pos, name, value_words(L, arg));
}

static int event_is(const char *cls, const char *base)
{
    const sh_script_event_bus_ops *ops = sh_script_event_bus_ops_get();
    return cls && base && *base && (!strcmp(cls, base) ||
        (ops && ops->class_is_a && ops->class_is_a(cls, base)) || sh_script_reflect_is_a(cls, base));
}

static void *event_object(lua_State *L, int arg, const char *call, const char **cls)
{
    uint64_t key;
    int kind;
    void *obj;
    *cls = NULL;
    if (sh_script_handle_at(L, arg, &kind, &key) == 2)
        return sh_script_handle_object(kind, key, cls);
    obj = sh_script_api_entity(L, arg, call, NULL);
    if (obj) *cls = sh_script_reflect_class_of(obj);
    return obj;
}

/* The player's first-person hands are another receiver. Check both the
 * dynamic class and its back-reference before asking it about the event. */
static void *event_receiver(void *obj, const char *cls, const void *def)
{
    const sh_script_event_bus_ops *ops = sh_script_event_bus_ops_get();
    const sh_script_engine *e = sh_script_api_engine();
    void *hands;
    const char *hc;
    if (!def || !ops || !ops->responds_to || ops->responds_to(obj, def)) return obj;
    if (!ops->object_class || !(event_is(cls, "idPlayer") ||
        (event_is(cls, "idEntity") && e && e->is_class && e->is_class(obj, "idPlayer")))) return NULL;
    hands = (void *)((uintptr_t)obj + 0x17078u);
    hc = ops->object_class(hands);
    if (!event_is(hc, "idHands") || sh_script_event_bus_subject(hands, hc) != obj) return NULL;
    return ops->responds_to(hands, def) ? hands : NULL;
}

/* Use the record's spelling for policy, even on a case-insensitive lookup.
 * A host with format-only events has no C++ annotations. */
static int describe_event(const char *name, sh_evdef_info *out)
{
    const sh_script_event_bus_ops *ops = sh_script_event_bus_ops_get();
    const sh_script_engine *e = sh_script_api_engine();
    int i;
    if (ops && ops->find_def)
        return sh_evdef_read(ops->find_def(name), sh_script_event_bus_classes(), out);
    memset(out, 0, sizeof *out);
    if (!e || !e->event_format || !e->event_format(name, out->format, sizeof out->format) ||
        strlen(name) >= sizeof out->name) return 0;
    strcpy_s(out->name, sizeof out->name, name);
    out->numargs = (int)strlen(out->format);
    for (i = 0; i < out->numargs; i++) sh_evarg_classify(out->format[i], NULL, NULL, &out->args[i]);
    return 1;
}

static int event_call(lua_State *L, int post)
{
    const char *call = post ? "queue_event" : "run_event";
    const char *cls, *why = NULL;
    void *ent = event_object(L, 1, call, &cls);
    const char *name = sh_script_api_check_text(L, 2, call, "the event's name", SH_SCRIPT_TEXT_ANY);
    const sh_script_engine *e = sh_script_api_engine();
    char format[40];
    sh_evdef_info info;
    sh_script_earg a[SH_SCRIPT_EVENT_ARGS], r;
    int want, given = lua_gettop(L) - 2;
    int n, i, arg = 3, pos = 0, ok;
    if (!ent) { lua_pushnil(L); return 1; }
    if (!luaL_testudata(L, 1, "entity") && !event_is(cls, "idEventReceiver"))
        return sh_script_refuse(L, "\"%s\" needs an event receiver", call);
    want = event_shape(L, call, name, format, sizeof format);
    if (!describe_event(name, &info) || strcmp(format, info.format))
        return sh_script_refuse(L, "\"%s\" could not read the definition of %s", call, name);
    name = info.name;
    if (!sh_policy_event_allows(name, post ? SH_POLICY_WANT_QUEUE : SH_POLICY_WANT_RUN, &why))
        return sh_script_refuse(L, "\"%s\" cannot send %s: %s", call, name, why);
    ent = event_receiver(ent, cls, info.def);
    if (!ent) return sh_script_refuse(L, "\"%s\" cannot send %s to this receiver", call, name);
    n = info.numargs;
    if (given != want) {
        push_shape(L, format);
        return sh_script_refuse(L, "\"%s\" got %d value%s for %s, which takes %d (%s)", call, given, given == 1 ? "" : "s",
                                name, want, lua_tostring(L, -1));
    }
    memset(a, 0, sizeof a);
    for (i = 0; i < n; i++) {
        const sh_evarg_type *type = &info.args[i];
        char t = format[i];
        if (t == '4') { a[i] = sh_script_earg_no_anim(); continue; }
        pos++;
        switch (t) {
        case 'i':
            if (type->kind == SH_EVARG_ENUM) {
                long long v = lua_tointeger(L, arg);
                if (!(lua_isinteger(L, arg) ? sh_script_enum_member_name(type->cls, v) != NULL :
                    (lua_type(L, arg) == LUA_TSTRING && sh_script_enum_value(type->cls, lua_tostring(L, arg), &v))))
                    return sh_script_refuse(L, "\"%s\" needs a member of %s", call, type->cls);
                a[i] = sh_script_earg_int((int)v);
            }
            else if (lua_isboolean(L, arg)) a[i] = sh_script_earg_int(lua_toboolean(L, arg));
            else {
                int isnum = 0;
                lua_Integer v = lua_tointegerx(L, arg, &isnum);
                if (!isnum) bad_value(L, call, name, pos, t, arg);
                a[i] = sh_script_earg_int((int)v);
            }
            break;
        case 'b':
            if (lua_isboolean(L, arg)) a[i] = sh_script_earg_int(lua_toboolean(L, arg));
            else if (lua_isinteger(L, arg)) a[i] = sh_script_earg_int(lua_tointeger(L, arg) != 0);
            else bad_value(L, call, name, pos, t, arg);
            break;
        case 'f':
            if (lua_type(L, arg) != LUA_TNUMBER) bad_value(L, call, name, pos, t, arg);
            a[i] = sh_script_earg_float((float)lua_tonumber(L, arg));
            break;
        case 'v': {
            float v[3];
            if (!lua_istable(L, arg)) bad_value(L, call, name, pos, t, arg);
            sh_script_api_check_vec(L, arg, call, "the position", v);
            a[i] = sh_script_earg_vec(v);
            break;
        }
        case 'a': {
            float v[3];
            int fine = 1;
            if (!lua_istable(L, arg)) bad_value(L, call, name, pos, t, arg);
            v[0] = table_number(L, arg, "pitch", 1, &fine);
            v[1] = table_number(L, arg, "yaw", 2, &fine);
            v[2] = table_number(L, arg, "roll", 3, &fine);
            if (!fine)
                sh_script_refuse(L, "\"%s\" needs angles with pitch, yaw and roll as numbers as value %d of %s", call, pos, name);
            a[i] = sh_script_earg_vec(v);
            a[i].type = 'a';
            break;
        }
        case 'c': {
            int fine = 1;
            if (!lua_istable(L, arg)) bad_value(L, call, name, pos, t, arg);
            a[i].type = 'c';
            a[i].v[0] = table_number(L, arg, "r", 1, &fine);
            a[i].v[1] = table_number(L, arg, "g", 2, &fine);
            a[i].v[2] = table_number(L, arg, "b", 3, &fine);
            if (!fine)
                sh_script_refuse(L, "\"%s\" needs a color with r, g and b as numbers as value %d of %s", call, pos, name);
            fine = 1;
            a[i].w = table_number(L, arg, "a", 4, &fine);
            if (!fine) a[i].w = 1.0f;
            break;
        }
        case 's': case '1': case '2':
            if (lua_type(L, arg) != LUA_TSTRING) bad_value(L, call, name, pos, t, arg);
            a[i] = sh_script_earg_text('s', lua_tostring(L, arg));
            a[i].type = t;
            break;
        case 'e': case 'r': {
            const char *actual = NULL;
            int entity = !!luaL_testudata(L, arg, "entity");
            a[i].type = t == 'e' ? 'E' : 'r';
            if (type->kind == SH_EVARG_VIEW)
                return sh_script_refuse(L, "\"%s\" cannot send %s: only the game makes a %s", call, name, type->cls);
            if (!lua_isnoneornil(L, arg)) {
                if (!entity && (t == 'e' || !sh_script_handle_at(L, arg, NULL, NULL)))
                    bad_value(L, call, name, pos, t, arg);
                a[i].p = event_object(L, arg, call, &actual);
                if (a[i].p && !(entity && (type->kind == SH_EVARG_RECEIVER ||
                    !strcmp(type->cls, "idEntity") || (e->is_class && e->is_class(a[i].p, type->cls)))) &&
                    !event_is(actual, type->cls))
                    return sh_script_refuse(L, "\"%s\" needs a %s as value %d of %s", call, type->cls, pos, name);
            }
            if (t == 'r' && !a[i].p)
                sh_script_refuse(L, "\"%s\" needs an entity that is still in the map as value %d of %s", call, pos, name);
            break;
        }
        case 'd': {
            decl_ud *d = (decl_ud *)luaL_testudata(L, arg, "decl");
            if (!d && !lua_isnoneornil(L, arg)) bad_value(L, call, name, pos, t, arg);
            if (d && info.def && !event_is(d->cls, type->cls))
                return sh_script_refuse(L, "\"%s\" needs a %s decl as value %d of %s", call, type->cls, pos, name);
            a[i].type = 'd';
            a[i].p = d ? d->ptr : NULL;
            break;
        }
        default: break;
        }
        arg++;
    }
    if (post) {
        ok = sh_script_api_post(ent, name, a, n);
        if (ok && (sh_policy_event_teardown(name) & (1u << SH_API_TEARDOWN_TIME))) sh_script_time_changed();
        lua_pushboolean(L, ok);
        return 1;
    }
    memset(&r, 0, sizeof r);
    ok = sh_script_api_event(ent, name, a, n, &r);
    if (!ok) return sh_script_refuse(L, "\"run_event\" could not run %s: the game did not take it", name);
    if (sh_policy_event_teardown(name) & (1u << SH_API_TEARDOWN_TIME)) sh_script_time_changed();
    switch (r.type) {
    case 'i': lua_pushinteger(L, r.i); return 1;
    case 'b': lua_pushboolean(L, r.i != 0); return 1;
    case 'f': lua_pushnumber(L, (lua_Number)r.f); return 1;
    case 'v': sh_script_api_push_vec(L, r.v); return 1;
    case 'a':
        lua_createtable(L, 0, 3);
        lua_pushnumber(L, r.v[0]); lua_setfield(L, -2, "pitch");
        lua_pushnumber(L, r.v[1]); lua_setfield(L, -2, "yaw");
        lua_pushnumber(L, r.v[2]); lua_setfield(L, -2, "roll");
        return 1;
    case 's': case '1': case '2':
        if (r.s) lua_pushstring(L, r.s);
        else lua_pushnil(L);
        return 1;
    case 'e':
        sh_script_api_push_engine_entity(L, e && e->resolve ? e->resolve((uint32_t)r.i) : NULL);
        return 1;
    case 'd': {
        const char *dn = r.p && OP(decl_name) ? g_ops.decl_name(r.p) : NULL;
        if (dn) lua_pushstring(L, dn);
        else lua_pushnil(L);
        return 1;
    }
    default: lua_pushboolean(L, 1); return 1;
    }
}

static int l_event(lua_State *L) { return event_call(L, 0); }
static int l_post(lua_State *L) { return event_call(L, 1); }

static int l_event_args(lua_State *L)
{
    const char *name = sh_script_api_check_text(L, 1, "events.info", "the event's name", SH_SCRIPT_TEXT_ANY);
    static const char *const calls[] = { "none", "run", "queue", "both" };
    const sh_api_event_policy *policy;
    sh_evdef_info info;
    int i, n = 0;
    if (!describe_event(name, &info)) { lua_pushnil(L); return 1; }
    policy = sh_policy_event(info.name);
    lua_newtable(L);
    lua_newtable(L);
    for (i = 0; i < info.numargs; i++) {
        const sh_evarg_type *t = &info.args[i];
        if (t->kind == SH_EVARG_CLIP) continue;
        lua_newtable(L);
        if (*t->name) { lua_pushstring(L, t->name); lua_setfield(L, -2, "name"); }
        if (*t->cls) { lua_pushstring(L, t->cls); lua_setfield(L, -2, "class"); }
        if (*t->cls && (t->kind == SH_EVARG_ENUM || t->kind == SH_EVARG_DECL))
            lua_pushfstring(L, "%s:%s", sh_evarg_word(t), t->cls);
        else lua_pushstring(L, sh_evarg_word(t));
        lua_setfield(L, -2, "type");
        lua_rawseti(L, -2, ++n);
    }
    lua_setfield(L, -2, "args");
    if (info.returns) {
        sh_evarg_type result;
        sh_evarg_classify(info.returns, NULL, NULL, &result);
        lua_pushstring(L, sh_evarg_word(&result)); lua_setfield(L, -2, "returns");
    }
    lua_pushstring(L, sh_evtype_name(info.type)); lua_setfield(L, -2, "kind");
    if (*info.category) { lua_pushstring(L, info.category); lua_setfield(L, -2, "category"); }
    if (*info.help) { lua_pushstring(L, info.help); lua_setfield(L, -2, "doc"); }
    lua_pushstring(L, calls[policy ? policy->call : 0]); lua_setfield(L, -2, "call");
    lua_pushboolean(L, policy && policy->observe); lua_setfield(L, -2, "observe");
    lua_pushboolean(L, policy && policy->cancel); lua_setfield(L, -2, "cancel");
    return 1;
}

static int g_signals_wanted;   /* a script of this map handles a SnapMap event */

/* The event's key: lower case, without snap_event_ (malloc'd, any length), or NULL without memory. */
char *sh_script_signal_key(const char *s)
{
    size_t i = 0, n = strlen(s);
    char *out = (char *)malloc(n + 1);
    if (!out) return NULL;
    for (; *s; s++) out[i++] = (*s >= 'A' && *s <= 'Z') ? (char)(*s + 32) : *s;
    out[i] = 0;
    if (!strncmp(out, "snap_event_", 11)) memmove(out, out + 11, strlen(out + 11) + 1);
    return out;
}

#ifndef SH_SCRIPT_PURE
static int place_signal(int number, const char **why);
#endif

static int signal_known(const char *event, const char **why)
{
    int number;
    if (!sh_policy_signal_allows(event, SH_POLICY_WANT_OBSERVE, why)) return 0;
    if (!OP(signal_number)) return 1;
    number = g_ops.signal_number(event);
    if (number < 0) return 0;
#ifndef SH_SCRIPT_PURE
    if (!place_signal(number, why)) return 0;
#endif
    return 1;
}

void sh_script_game_signal_seen(void *ent, const char *event, void *activator)
{
    sh_script_handle self;
    if (!g_signals_wanted || !ent || !event || !event[0]) return;
    self = sh_script_api_handle_of(ent);
    if (!self) return;
    sh_script_signal_post(event, self, activator ? sh_script_api_handle_of(activator) : 0);
}

int sh_script_game_signal_number(const char *key)
{
    int number;
    if (!key || !OP(signal_number)) return -2;
    number = g_ops.signal_number(key);
    return number >= 0 ? number : -1;
}

int sh_script_game_signal_fire(void *ent, int number, void *activator)
{
    return ent && number >= 0 && OP(signal_fire) && g_ops.signal_fire(ent, number, activator) ? 1 : 0;
}

int sh_script_game_map_setting(const char *salt, const char *key)
{
    if (!salt || !key || !OP(map_setting)) return -1;
    return g_ops.map_setting(salt, key) ? 1 : 0;
}

/* e:signal(event[, activator]) */

static int set_script_cvar(void *context, const char *name, const char *value)
{
    (void)context;
    return OP(cvar_set) ? g_ops.cvar_set(name, value) : -2;
}

char *sh_script_game_cvar_read(const char *name)
{
    return name && *name && OP(cvar_get) ? g_ops.cvar_get(name) : NULL;
}

int sh_script_game_target_cvar_note(const char *name, const char *before, const char *after)
{
    if (!name || !*name || !before || !after || !strcmp(before, after)) return 0;
    if (sh_map_cvar_hold(SH_CVAR_SCRIPT, name, before, after, NULL, NULL) <= 0) return 0;
    g_target_cvars_held = 1;
#ifndef SH_SCRIPT_PURE
    (void)sh_script_player_start_tick();
#endif
    return 1;
}

int sh_script_game_target_cvars_running(void)
{
    return g_target_cvars_held;
}

void sh_script_game_map_cvars_end(void)
{
    g_target_cvars_held = 0;
    sh_map_cvars_end(SH_CVAR_SCRIPT, g_ops.cvar_get, set_script_cvar, NULL);
}

static void map_ended(void)
{
    sh_script_game_map_cvars_end();
    g_signals_wanted = 0;
}

static char *journal_value(const sh_json_field_span *fields, size_t count, const char *key)
{
    for (size_t i = 0; i < count; ++i) {
        const sh_json_field_span *f = &fields[i];
        if (f->kind != SH_JSON_STRING || f->key_length != strlen(key) || memcmp(f->key, key, f->key_length)) continue;
        char *text = malloc(f->value_length + 1);
        size_t len;
        if (text && sh_json_decode_string(f->value, f->value_length, text, f->value_length + 1, &len) &&
            strlen(text) == len) return text;
        free(text);
    }
    return NULL;
}

static int recover_row(void *context, const sh_json_field_span *fields, size_t count, unsigned depth)
{
    if (depth != 1) return 1;
    char *name = journal_value(fields, count, "name"), *was = journal_value(fields, count, "was"),
         *set = journal_value(fields, count, "set");
    char *now = name && was && set ? g_ops.cvar_get(name) : NULL;
    if (now && !strcmp(now, set) && OP(cvar_archived) && g_ops.cvar_archived(name) > 0 && g_ops.cvar_set(name, was) == 1)
        ++*(int *)context;
    free(name); free(was); free(set); free(now);
    return 1;
}

int sh_script_game_cvar_recover(const char *journal)
{
    sh_json_object root;
    int restored = 0;
    if (!journal || !OP(cvar_get) || !OP(cvar_set) || !sh_json_parse_object(journal, strlen(journal), 8, &root)) return 0;
    const char *format = sh_json_object_get(&root, "format");
    const char *rows = sh_json_object_get(&root, "cvars");
    if (format && !strcmp(format, "1") && rows && *rows == '[')
        sh_json_visit_objects_filtered(rows, strlen(rows), 8, recover_row, NULL, &restored);
    sh_json_object_free(&root);
    return restored;
}

static void signals_wanted(void)
{
    g_signals_wanted = 1;
}

static int mod_variable(lua_State *L, const char *name, int setting);

/* Shared access includes unclassified engine controls. In a shared session
 * only explicitly classified settings have a writer. A bundle requirement
 * is evaluated on every machine before the Lua realm has been selected. */
int sh_script_game_requirement_allowed(const char *name, const char *value)
{
    if (!sh_script_dev_locked()) return 1;
    /* Campaign assets require the same resource availability at level load.
     * These two build requirements never grant a Lua or console write. */
    if (name && value && !strcmp(value, "0") &&
        (!_stricmp(name, "g_useResourceBlackList") || !_stricmp(name, "g_useImageBlackList"))) return 1;
    const sh_api_cvar_policy *p = sh_policy_cvar(name);
    return p && p->access == SH_API_ACCESS_WRITE_RESTORE && p->realm == SH_API_REALM_CLIENT;
}

static int restricted_setting(const char *name)
{
    const sh_api_cvar_policy *p = sh_policy_cvar(name);
    if (!p || p->access != SH_API_ACCESS_WRITE_RESTORE) return 1;
    return p->realm != SH_API_REALM_CLIENT &&
           !(p->realm == SH_API_REALM_SERVER && sh_script_realm() == SH_API_REALM_SERVER);
}

static int console_cvar(lua_State *L, int setting)
{
    const char *call = setting ? "console.set" : "console.get", *why = NULL;
    const char *name = sh_script_api_check_text(L, 1, call, "the cvar's name", SH_SCRIPT_TEXT_ANY);
    unsigned access = sh_policy_cvar_access(name, &why);
    char *was;
    if (lua_gettop(L) != 1 + setting) return sh_script_refuse(L, "%s takes %s", call, setting ? "a name and a value" : "one name");
    if (mod_variable(L, name, setting)) return 1;
    if (setting && (access != SH_API_ACCESS_WRITE_RESTORE || (OP(cvar_archived) && g_ops.cvar_archived(name) > 0)))
        return sh_script_refuse(L, "console.set cannot change %s: %s", name, why ? why : "the game saves this setting");
    if (setting && sh_script_dev_locked() && restricted_setting(name))
        return sh_script_refuse(L, "console.set cannot change %s in this shared session", name);
    if (!access || !OP(cvar_get) || !(was = g_ops.cvar_get(name))) {
        if (setting) return sh_script_refuse(L, "console.set found no cvar named %s", name);
        lua_pushnil(L); return 1;
    }
    if (!setting) {
        char *end = NULL;
        double v = was[0] ? strtod(was, &end) : 0;
        if (was[0] && end && !*end) {
            if (v == (double)(lua_Integer)v && !strpbrk(was, ".eE")) lua_pushinteger(L, (lua_Integer)v);
            else lua_pushnumber(L, v);
        } else lua_pushstring(L, was);
        free(was);
        return 1;
    }
    {
        const char *text;
        int r;
        if (lua_isboolean(L, 2)) text = lua_toboolean(L, 2) ? "1" : "0";
        else if (lua_type(L, 2) == LUA_TNUMBER || lua_type(L, 2) == LUA_TSTRING) text = lua_tostring(L, 2);
        else {
            free(was);
            return sh_script_refuse(L, "\"console.set\" needs the value as a number, true or false, or text, got %s", value_words(L, 2));
        }
        r = sh_map_cvar_hold(SH_CVAR_SCRIPT, name, was, text, set_script_cvar, NULL);
        sh_map_cvars_flush();
        free(was);
        if (r == -1) return sh_script_refuse(L, "\"console.set\" cannot set %s: the game only takes it when it starts", name);
        if (r != 1) return sh_script_refuse(L, "\"console.set\" could not set %s: the game refused the value %s", name, text);
        lua_pushboolean(L, 1);
        return 1;
    }
}


static int l_console_get(lua_State *L) { return console_cvar(L, 0); }
static int l_console_set(lua_State *L) { return console_cvar(L, 1); }

/* Command names outlive maps. Only the active binding and its queued arguments
 * belong to a Lua state. Never retain a pointer into the engine's idCmdArgs. */
typedef struct {
    int type, integer, has_min, has_max;
    double min, max;
} variable_spec;
typedef struct {
    char salt[SH_SCRIPT_SALT_CAP];
    char *name, *help;
    lua_State *L;
    int ref;
    variable_spec var; /* type 0 for an ordinary command */
} mod_command;
typedef struct command_job {
    struct command_job *next;
    mod_command *cmd;
    int count;
    char *args[];
} command_job;
static mod_command g_commands[256];
static int g_ncommands;
static command_job *g_first, *g_last;

static mod_command *command_find(const char *name)
{
    int i;
    for (i = 0; i < g_ncommands; ++i) if (!_stricmp(g_commands[i].name, name)) return &g_commands[i];
    return NULL;
}
static void free_job(command_job *j)
{
    int i;
    for (i = 0; i < j->count; ++i) free(j->args[i]);
    free(j);
}
static void command_close(const char *salt)
{
    int i;
    command_job **at = &g_first;
    g_last = NULL;
    while (*at) {
        command_job *j = *at;
        if (!strcmp(salt, j->cmd->salt)) { *at = j->next; free_job(j); }
        else { g_last = j; at = &j->next; }
    }
    for (i = 0; i < g_ncommands; ++i) {
        mod_command *cmd = &g_commands[i];
        if (strcmp(salt, cmd->salt)) continue;
        cmd->L = NULL;
        cmd->var = (variable_spec){0};
    }
}

static int command_live(const char *salt)
{
    int n = 0, i;
    for (i = 0; i < g_ncommands; i++)
        if (g_commands[i].L && (!salt || !strcmp(g_commands[i].salt, salt))) n++;
    return n;
}

static int command_census(void) { return command_live(NULL); }
static const sh_script_teardown_ops command_owner = { command_live, command_census };

static int valid_value(lua_State *L, int idx, const variable_spec *v)
{
    if (lua_type(L, idx) != v->type) return 0;
    if (v->type == LUA_TSTRING) {
        const char *s = lua_tostring(L, idx);
        return strlen(s) == lua_rawlen(L, idx) && !strpbrk(s, "\r\n");
    }
    if (v->type == LUA_TNUMBER) {
        double n = lua_tonumber(L, idx);
        return isfinite(n) && (!v->integer || lua_isinteger(L, idx)) &&
               (!v->has_min || n >= v->min) && (!v->has_max || n <= v->max);
    }
    return v->type == LUA_TBOOLEAN;
}

static void store_variable(lua_State *L, mod_command *cmd, int idx)
{
    lua_pushvalue(L, idx);
    lua_rawseti(L, LUA_REGISTRYINDEX, cmd->ref);
}

/* The unqualified name is local to this VM. A console spelling works only
 * for the declaring state, even when another mod knows the full name. */
static int mod_variable(lua_State *L, const char *name, int setting)
{
    mod_command *cmd = command_find(lua_pushfstring(L, "%s_%s", sh_script_salt(L), name));
    lua_pop(L, 1);
    if (!cmd) cmd = command_find(name);
    if (!cmd || !cmd->var.type || cmd->L != shs_mod_of(L)->L) return 0;
    if (setting) {
        if (!valid_value(L, 2, &cmd->var))
            return sh_script_refuse(L, "console.set needs a value of the declared type and range for %s", name);
        store_variable(L, cmd, 2);
        lua_pushboolean(L, 1);
    } else lua_rawgeti(L, LUA_REGISTRYINDEX, cmd->ref);
    return 1;
}

void sh_script_command_dispatch(int argc, const char *const *argv)
{
    mod_command *cmd = argc > 0 && argv && argv[0] ? command_find(argv[0]) : NULL;
    command_job *j;
    int i;
    if (!cmd || sh_script_dev_locked()) return;
    if (!cmd->L) {
        if (OP(print)) {
            size_t n = strlen(cmd->name) + 64;
            char *line = (char *)malloc(n);
            if (line) {
                sprintf_s(line, n, "%s belongs to a mod that is not in this map", cmd->name);
                g_ops.print(line);
                free(line);
            }
        }
        return;
    }
    j = (command_job *)calloc(1, sizeof *j + (size_t)(argc - 1) * sizeof(char *));
    if (!j) return;
    j->cmd = cmd;
    for (i = 1; i < argc; i++) {
        if (!argv[i] || !(j->args[i-1] = _strdup(argv[i]))) { free_job(j); return; }
        j->count++;
    }
    if (g_last) g_last->next = j; else g_first = j;
    g_last = j;
}

/* A mistyped console value must never stop the mod. */
static int variable_call(lua_State *L, command_job *j)
{
    mod_command *cmd = j->cmd;
    if (j->count) {
        const char *s = j->args[0];
        lua_pushnil(L);
        if (j->count == 1) {
            if (cmd->var.type == LUA_TSTRING) lua_pushstring(L, s);
            else if (cmd->var.type == LUA_TNUMBER) lua_stringtonumber(L, s);
            else if (!_stricmp(s, "true") || !strcmp(s, "1")) lua_pushboolean(L, 1);
            else if (!_stricmp(s, "false") || !strcmp(s, "0")) lua_pushboolean(L, 0);
        }
        if (!valid_value(L, -1, &cmd->var)) {
            if (OP(print)) g_ops.print(lua_pushfstring(L, "%s needs one value of its declared type and range", cmd->name));
            return 0;
        }
        store_variable(L, cmd, -1);
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, cmd->ref);
    if (OP(print)) g_ops.print(lua_pushfstring(L, "%s = %s", cmd->name, luaL_tolstring(L, -1, NULL)));
    return 0;
}

static int command_call(lua_State *L)
{
    command_job *j = (command_job *)lua_touserdata(L, 1);
    int i;
    if (j->cmd->var.type) return variable_call(L, j);
    lua_rawgeti(L, LUA_REGISTRYINDEX, j->cmd->ref);
    lua_createtable(L, j->count, 0);
    for (i = 0; i < j->count; ++i) { lua_pushstring(L, j->args[i]); lua_rawseti(L, -2, i + 1); }
    lua_call(L, 1, 0);
    return 0;
}
static void command_tick(void)
{
    int locked = sh_script_dev_locked();
    if (locked)
        sh_map_cvars_end_if(SH_CVAR_SCRIPT, g_ops.cvar_get, set_script_cvar, NULL, restricted_setting);
    command_job *batch = g_first;
    g_first = g_last = NULL;
    while (batch) {
        command_job *j = batch;
        batch = j->next;
        if (!locked && j->cmd->L) sh_script_call_on_state(j->cmd->L, command_call, j);
        free_job(j);
    }
}
static int register_command(lua_State *L, const char *call, const char *name, const char *help,
                            const variable_spec *var)
{
    const char *salt = sh_script_salt(L);
    const char *full;
    mod_command *cmd;
    int i, count = 0;
    full = lua_pushfstring(L, "%s_%s", salt, name);
    cmd = command_find(full);
    if (cmd && (strcmp(cmd->salt, salt) || (cmd->L && (var || cmd->var.type))))
        return sh_script_refuse(L, "%s name already in use", call);
    if (!cmd) {
        for (i = 0; i < g_ncommands; i++) if (!strcmp(salt, g_commands[i].salt)) count++;
        if (count >= 32 || g_ncommands >= 256)
            return sh_script_refuse(L, "%s allows 32 commands and variables per mod and 256 per session", call);
        cmd = &g_commands[g_ncommands];
        cmd->name = _strdup(full);
        cmd->help = _strdup(help);
        if (!cmd->name || !cmd->help || !OP(add_command) || !g_ops.add_command(cmd->name, cmd->help)) {
            free(cmd->name); free(cmd->help);
            return sh_script_refuse(L, "%s could not register %s", call, full);
        }
        strcpy_s(cmd->salt, sizeof cmd->salt, salt);
        g_ncommands++;
    }
    if (cmd->L) luaL_unref(L, LUA_REGISTRYINDEX, cmd->ref);
    cmd->L = shs_mod_of(L)->L;
    if (var) cmd->var = *var;
    lua_pushvalue(L, 2);
    cmd->ref = luaL_ref(L, LUA_REGISTRYINDEX);
    lua_pushboolean(L, 1);
    return 1;
}

static int l_console_command(lua_State *L)
{
    const char *name = sh_script_api_check_text(L, 1, "console.command", "a command name", SH_SCRIPT_TEXT_ANY);
    if (!identifier(name) || !lua_isfunction(L, 2))
        return sh_script_refuse(L, "console.command needs a simple name and a function");
    return register_command(L, "console.command", name, luaL_optstring(L, 3, ""), NULL);
}

static int l_console_variable(lua_State *L)
{
    const char *name = sh_script_api_check_text(L, 1, "console.variable", "a variable name", SH_SCRIPT_TEXT_ANY);
    const char *help = "";
    variable_spec v = {0};
    v.type = lua_type(L, 2);
    if (!identifier(name) || sh_policy_cvar(name))
        return sh_script_refuse(L, "console.variable needs a simple name distinct from a game variable");
    if (lua_gettop(L) > 3 || !(lua_isnoneornil(L, 3) || lua_istable(L, 3)))
        return sh_script_refuse(L, "console.variable takes a name, a default and optional settings");
    if (lua_istable(L, 3)) {
        lua_pushnil(L);
        while (lua_next(L, 3)) {
            const char *key = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : NULL;
            if (!key || strlen(key) != lua_rawlen(L, -2))
                return sh_script_refuse(L, "console.variable needs named options");
            if (!strcmp(key, "type")) {
                const char *type = sh_script_api_check_text(L, -1, "console.variable", "type", SH_SCRIPT_TEXT_ANY);
                if (!strcmp(type, "number")) v.type = LUA_TNUMBER;
                else if (!strcmp(type, "integer")) { v.type = LUA_TNUMBER; v.integer = 1; }
                else if (!strcmp(type, "boolean")) v.type = LUA_TBOOLEAN;
                else if (!strcmp(type, "string")) v.type = LUA_TSTRING;
                else return sh_script_refuse(L, "console.variable type must be number, integer, boolean or string");
            } else if (!strcmp(key, "min") || !strcmp(key, "max")) {
                double n = lua_tonumber(L, -1);
                if (!lua_isnumber(L, -1) || !isfinite(n) || lua_type(L, -1) != LUA_TNUMBER)
                    return sh_script_refuse(L, "console.variable needs finite numeric limits");
                if (!strcmp(key, "min")) { v.min = n; v.has_min = 1; }
                else { v.max = n; v.has_max = 1; }
            } else if (!strcmp(key, "description")) {
                help = sh_script_api_check_text(L, -1, "console.variable", "description", SH_SCRIPT_TEXT_ANY);
                if (strpbrk(help, "\r\n")) return sh_script_refuse(L, "console.variable needs one line of help");
            } else return sh_script_refuse(L, "console.variable does not know option %s", key);
            lua_pop(L, 1);
        }
    }
    if (((v.has_min || v.has_max) && v.type != LUA_TNUMBER) || !valid_value(L, 2, &v))
        return sh_script_refuse(L, "console.variable needs a default of the declared type and range");
    return register_command(L, "console.variable", name, help, &v);
}
static int l_console_run(lua_State *L)
{
    const char *text = sh_script_api_check_text(L, 1, "console.run", "one command", SH_SCRIPT_TEXT_ANY);
    const char *why = NULL, *name, *dispatch = text;
    mod_command *cmd;
    if (strpbrk(text, ";\r\n\"") || strlen(text) != lua_rawlen(L, 1))
        return sh_script_refuse(L, "console.run needs one command without quotes or separators");
    name = lua_pushlstring(L, text, strcspn(text, " \t"));
    cmd = command_find(name);
    if (!cmd && identifier(name)) {
        mod_command *own = command_find(lua_pushfstring(L, "%s_%s", sh_script_salt(L), name));
        lua_pop(L, 1);
        if (own && own->L == shs_mod_of(L)->L) {
            cmd = own;
            dispatch = lua_pushfstring(L, "%s_%s", sh_script_salt(L), text);
        }
    }
    /* Buffered commands may execute after a change of role. */
    if (!cmd && sh_script_realm() == SH_API_REALM_CLIENT)
        return sh_script_refuse(L, "console.run cannot run an engine command on a client");
    if (sh_script_dev_locked()) return sh_script_refuse(L, "console.run is unavailable in a shared session");
    if (!identifier(name) || (cmd ? cmd->L != shs_mod_of(L)->L : !sh_policy_command_runs(name, &why)))
        return sh_script_refuse(L, "console.run cannot run %s: %s", name, why ? why : "use a command registered by this mod");
    lua_pushboolean(L, OP(run_command) && g_ops.run_command(lua_pushfstring(L, "%s\n", dispatch)));
    return 1;
}

int sh_script_bound_call(lua_State *L, const sh_api_binding *b)
{
    if (b->via == SH_API_BIND_FIELD) {
        char base[128];
        const char *cls, *path = strchr(b->key, '.');
        void *obj = event_object(L, 1, b->name, &cls);
        if (!obj) { lua_pushnil(L); return 1; }
        if (!path || (size_t)(path - b->key) >= sizeof base) return sh_script_refuse(L, "Invalid field binding");
        memcpy(base, b->key, path - b->key);
        base[path - b->key] = 0;
        if (!event_is(cls, base)) return sh_script_refuse(L, "\"%s\" needs a %s", b->name, base);
        return b->setter ? sh_script_reflect_set(L, obj, cls, path + 1, 2, b->name, 0, NULL) :
                           sh_script_reflect_get(L, obj, cls, path + 1, b->name, NULL);
    }
    lua_pushstring(L, b->key);
    if (b->via == SH_API_BIND_EVENT) {
        lua_insert(L, 2);
        return event_call(L, 0);
    }
    if (b->via != SH_API_BIND_CVAR) return sh_script_refuse(L, "Unknown binding");
    if (b->form == SH_API_FORM_METHOD) lua_remove(L, 1);
    lua_insert(L, 1);
    return console_cvar(L, b->setter);
}

#include "script_api_core_game.gen.h"

void sh_script_api_game_register(void)
{
    static int done;
    if (done) return;
    done = 1;
    sh_script_api_add_rows(k_api_core_game, K_API_CORE_GAME_COUNT);
    sh_script_api_add_opener(open_decl);
    sh_script_api_add_closer(map_ended);
    sh_script_api_set_decl_created(sh_script_decl_created);
    sh_script_api_add_mod_closer(command_close);
    sh_script_teardown_owner(SH_API_TEARDOWN_COMMAND, &command_owner);
    sh_script_api_add_ticker(command_tick);
    sh_script_set_signal_ops(signal_known, signals_wanted);
}

#ifndef SH_SCRIPT_PURE
#include <windows.h>
#include "../backend_log.h"
#include "../hook.h"
#include "../engine_globals.h"
#include "../engine_build.h"
#include "../engine_cvar_read.h"
#include "../map_settings.h"
#include "script_source.h"
#include "../typeinfo.h"
#include "script_walk.h"
#include "script_hook_sites.h"
#include <shlobj.h>
#include "../../common/profile_dir.h"
#include "../../common/wide_path.h"

#define DECL_NAME_OFF       0x08u
#define IDCVAR_VALUE_TEXT   0x10u       /* idCVar: its value as text */
#define CVAR_CONFIG_FLAGS   0x30000u    /* DOOMConfig.cfg and DOOMConfig.local writer masks */
#define CVAR_READ_ONLY      0x8000u
#define CVAR_INIT_ONLY      0x4000u
#define SIGNAL_ENUM         "snapListenerEvent_t"
#define SIGNALS_MAX         256

int   sh_script_node_fire_output(void *ent, int event, void *activator);   /* script_api_snapmap_node.c */
void *sh_script_node_fire_address(void);
void *sh_script_combat_decl(const char *type, const char *name);           /* script_api_render_combat.c */

typedef unsigned char (*cvar_set_fn)(void *cvar, const char *text, unsigned char force);
typedef void (*walk_fn)(void *ent, int *event, void **activator);

static const void *g_cvar_slot;
static cvar_set_fn g_cvar_set;
static char *g_signal_names[SIGNALS_MAX];   /* by number: the key, or NULL */
static int g_signals_read;
static void *g_walk_target;
static walk_fn g_walk_orig;
static int g_walk_failed;

static const char *g_decl_name(void *decl)
{
    const char *name = NULL;
    __try { name = *(const char *const *)((const uint8_t *)decl + DECL_NAME_OFF); if (name && !name[0]) name = NULL; }
    __except (EXCEPTION_EXECUTE_HANDLER) { name = NULL; }
    return name;
}

static void signals_read(void)
{
    uint32_t i;
    const char *member = NULL;
    long long value = 0;
    if (g_signals_read) return;
    for (i = 0; sh_typeinfo_enum_member(SIGNAL_ENUM, i, &member, &value); i++) {
        if (!member || value < 0 || value >= SIGNALS_MAX || g_signal_names[value]) continue;
        g_signal_names[value] = sh_script_signal_key(member);
    }
    if (i) g_signals_read = 1;        /* the types answer once a map is up: ask again until they do */
}

static int g_signal_number(const char *event)
{
    int i;
    signals_read();
    for (i = 1; i < SIGNALS_MAX; i++)
        if (g_signal_names[i] && !strcmp(g_signal_names[i], event)) return i;
    return -1;
}

static int g_signal_fire(void *ent, int number, void *activator)
{
    return sh_script_node_fire_output(ent, number, activator);
}

static void walk_detour(void *ent, int *event, void **activator)
{
    if (g_signals_wanted && ent && event) {
        int number = -1;
        void *by = NULL;
        __try { number = *event; by = activator ? *activator : NULL; }
        __except (EXCEPTION_EXECUTE_HANDLER) { number = -1; }
        if (number > 0 && number < SIGNALS_MAX) {
            signals_read();
            if (g_signal_names[number]) sh_script_game_signal_seen(ent, g_signal_names[number], by);
        }
    }
    g_walk_orig(ent, event, activator);
}

/* Unlike the simple walker these take two candidate activators.
 * Observe one raise per source even with no wires. on.wire reports the
 * actual activator chosen by each listener, including the alternate. */
typedef void (*pair_walk)(void *, int *, void **, void **);
typedef void (*kill_walk)(void *, void **, void **, int *);
typedef void (*incap_walk)(void *, void **, void **);

static void typed_seen(void *source, int number, void **activator)
{
    if (g_signals_wanted && number > 0 && number < SIGNALS_MAX && g_signal_names[number])
        sh_script_game_signal_seen(source, g_signal_names[number], activator ? *activator : NULL);
}

static void activator_walk(void *source, int *event, void **first, void **second)
{
    pair_walk orig = (pair_walk)sh_hook_site_original(SH_API_SITE_SNAPMAP_ACTIVATOR, source);
    if (event) typed_seen(source, *event, first);
    orig(source, event, first, second);
}

static void droppable_walk(void *source, int *event, void **first, void **second)
{
    pair_walk orig = (pair_walk)sh_hook_site_original(SH_API_SITE_SNAPMAP_DROPPABLE, source);
    if (event) typed_seen(source, *event, second);
    orig(source, event, first, second);
}

static void killed_walk(void *source, void **first, void **second, int *cause)
{
    kill_walk orig = (kill_walk)sh_hook_site_original(SH_API_SITE_SNAPMAP_AI_KILLED, source);
    typed_seen(source, 2, first);
    orig(source, first, second, cause);
}

static void incapacitated_walk(void *source, void **first, void **second)
{
    incap_walk orig = (incap_walk)sh_hook_site_original(SH_API_SITE_SNAPMAP_INCAPACITATED, source);
    typed_seen(source, 21, first);
    orig(source, first, second);
}

static int need_walk(unsigned site, void *trampoline, const char **why)
{
    if (sh_hook_site_place_with(site, trampoline)) return 1;
    if (why) *why = sh_hook_site_why(site);
    return 0;
}

static int place_signal(int number, const char **why)
{
    switch (number) {
    case 2: /* AI killed also has a cause-of-death walker. */
        if (!need_walk(SH_API_SITE_SNAPMAP_AI_KILLED, killed_walk, why)) return 0;
        /* fall through */
    case 3: case 18: case 20: case 25: case 28:
        return need_walk(SH_API_SITE_SNAPMAP_ACTIVATOR, activator_walk, why);
    case 37: case 38:
        return need_walk(SH_API_SITE_SNAPMAP_DROPPABLE, droppable_walk, why);
    case 21:
        return need_walk(SH_API_SITE_SNAPMAP_INCAPACITATED, incapacitated_walk, why);
    default:
        return 1;
    }
}

/* Where the game walks an entity's listeners: the call inside FireOutput (script_walk.h). */
static void *walk_find(void)
{
    return sh_script_walk_find((const uint8_t *)sh_script_node_fire_address());
}

/* A script handles a SnapMap event: watch the game fire them (once). */
static void signals_hook(void)
{
    void *tramp;
    char line[256];
    signals_wanted();
    if (g_walk_orig || g_walk_failed) return;
    g_walk_target = walk_find();
    if (!g_walk_target) {
        g_walk_failed = 1;
        backend_log("SCRIPTS: on.signal is unavailable: SnapMap's event function is not the expected one in this executable");
        return;
    }
    tramp = hook_prepare(g_walk_target, (void *)walk_detour, WALK_STOLEN);
    if (!tramp || (g_walk_orig = (walk_fn)tramp, hook_commit(tramp) != B2_PATCH_OK)) {
        g_walk_orig = NULL;
        g_walk_failed = 1;
        _snprintf_s(line, sizeof line, _TRUNCATE,
                    "SCRIPTS: on.signal is unavailable: the hook on SnapMap's events could not be placed (%s)",
                    hook_last_failure());
        backend_log(line);
        return;
    }
    _snprintf_s(line, sizeof line, _TRUNCATE, "SCRIPTS: SnapMap event hook installed at %p", g_walk_target);
    backend_log(line);
}

static void *cvar_find(const char *name)
{
    return sh_engine_cvar_find(g_cvar_slot, SH_IDCVAR_NAME_FOR_LOOKUP, name);
}

/* An idCVar's text at `off` (its value, or its default), malloc'd whatever its length; NULL when unreadable. */
static char *cvar_text_at(const char *name, unsigned off)
{
    const uint8_t *c = (const uint8_t *)cvar_find(name);
    char *out = NULL;
    if (!c) return NULL;
    __try {
        const char *text = *(const char *const *)(c + off);
        size_t n = text ? strlen(text) : 0;
        if ((out = (char *)malloc(n + 1)) != NULL) { if (n) memcpy(out, text, n); out[n] = 0; }
    } __except (EXCEPTION_EXECUTE_HANDLER) { free(out); out = NULL; }
    return out;
}

static char *g_cvar_get(const char *name) { return cvar_text_at(name, IDCVAR_VALUE_TEXT); }
static int g_cvar_archived(const char *name)
{
    const uint8_t *c = cvar_find(name);
    if (!c) return -1;
    __try { return (*(const unsigned *)(c + SH_IDCVAR_FLAGS) & CVAR_CONFIG_FLAGS) != 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

static int g_cvar_set_text(const char *name, const char *value)
{
    uint8_t *c = (uint8_t *)cvar_find(name);
    unsigned flags = 0;
    unsigned char ok = 0;
    if (!c) return 0;
    if (!g_cvar_set) return -2;
    __try { flags = *(const unsigned *)(c + SH_IDCVAR_FLAGS); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -2; }
    if (flags & (CVAR_READ_ONLY | CVAR_INIT_ONLY)) return -1;
    /* The engine reports a change, so an exact repeat can return zero. Only
     * accept a no-op after the normal scope, policy and flag checks. */
    {
        char *before = g_cvar_get(name);
        int same = before && !strcmp(before, value);
        free(before);
        if (same) return 1;
    }
    __try { ok = g_cvar_set(c, value, 1); }
    __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    return ok ? 1 : -2;
}

#include "../commands.h"
void *sh_script_decl_list(const char *type, void **registry);
static CRITICAL_SECTION **g_resource_lock;

static int g_each_decl(const char *type, int (*visit)(void *, const char *), void *context)
{
    const uint8_t *list = (const uint8_t *)sh_script_decl_list(type, NULL);
    CRITICAL_SECTION *lock = NULL;
    int ok = 0, locked = 0;
    if (!list || !g_resource_lock) return 0;
    __try {
        const uint8_t *const *entries;
        int i, count;
        lock = *g_resource_lock;
        if (!lock) return 0;
        EnterCriticalSection(lock);
        locked = 1;
        /* idResourceList.resourceList is an idList of idResource pointers.
         * Skip loading and failed entries just as the normal lookup does. */
        entries = *(const uint8_t *const *const *)(list + 0x20);
        count = *(const int *)(list + 0x28);
        for (i = 0; i < count; i++) {
            const uint8_t *d = entries[i];
            if (d && !(d[0x2c] & 3) && !visit(context, *(const char *const *)(d + DECL_NAME_OFF))) break;
        }
        ok = i == count;
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    if (locked) LeaveCriticalSection(lock);
    return ok;
}

static const char *g_decl_class(const char *type)
{
    const unsigned char *list = (const unsigned char *)sh_script_decl_list(type, NULL);
    __try { return list ? *(const char *const *)(list + 0x10) : NULL; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return NULL; }
}

static void *g_create(const char *type, const char *name, const char *text)
{
    typedef void *(*create_fn)(void *, void *, const char *, const char *, const char *);
    void *registry = NULL, *list = sh_script_decl_list(type, &registry);
    if (!registry || !list) return NULL;
    __try {
        create_fn create = (create_fn)(*(void ***)registry)[14];
        unsigned char *d = (unsigned char *)create(registry, list, name, NULL, text);
        return d && *(unsigned *)(d + 0x28) == 1 && !*(void **)(d + 0x50) ? d : NULL;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return NULL; }
}
static void *g_cmdsys;
static void script_command(idCmdArgs *args)
{
    int n = cmd_argc(args);
    if (n > 0) sh_script_command_dispatch(n, args->argv);
}
static int g_add_cmd(const char *name, const char *help)
{
    typedef void (*add_fn)(void *, const char *, void *, const char *, void *, unsigned);
    if (!g_cmdsys) return 0;
    __try { ((add_fn)(*(void ***)g_cmdsys)[4])(g_cmdsys, name, (void *)script_command, help, NULL, 2); return 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
static int g_run_cmd(const char *line)
{
    typedef void (*run_fn)(void *, const char *);
    if (!g_cmdsys) return 0;
    __try { ((run_fn)(*(void ***)g_cmdsys)[10])(g_cmdsys, line); return 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
static void g_print_line(const char *line) { sh_printf("%s\n", line); }

static int journal_path(wchar_t *out, size_t cap)
{
    return sh_profile_long(out, cap) && sh_wpath_append(out, cap, L"script-cvars.json");
}

static int g_cvar_journal(const char *json)
{
    wchar_t path[MAX_PATH * 2], tmp[MAX_PATH * 2 + 8];
    HANDLE f;
    DWORD wrote = 0;
    size_t n;
    int ok;
    if (!journal_path(path, sizeof path / sizeof path[0])) return 0;
    if (!json) return DeleteFileW(path) || GetLastError() == ERROR_FILE_NOT_FOUND;
    if (swprintf_s(tmp, sizeof tmp / sizeof tmp[0], L"%ls.tmp", path) < 0) return 0;
    n = strlen(json);
    if (n > MAXDWORD) return 0;
    f = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    ok = WriteFile(f, json, (DWORD)n, &wrote, NULL) && wrote == n && FlushFileBuffers(f);
    CloseHandle(f);
    if (ok) ok = MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok) DeleteFileW(tmp);
    return ok;
}

void sh_script_game_cvar_recover_poll(void)
{
    static LONG done;
    wchar_t path[MAX_PATH * 2];
    HANDLE f;
    char *text;
    DWORD size, got = 0;
    int n;
    /* Not before the game's cvars are reachable: a frame before the script install would otherwise latch it off. */
    if (InterlockedCompareExchange(&done, 0, 0) || !g_cvar_slot || !g_cvar_set || !cvar_find("com_showFPS")) return;
    if (InterlockedExchange(&done, 1)) return;
    if (!journal_path(path, sizeof path / sizeof path[0])) return;
    f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    size = GetFileSize(f, NULL);
    text = size != INVALID_FILE_SIZE ? (char *)malloc((size_t)size + 1) : NULL;
    if (!text || !ReadFile(f, text, size, &got, NULL) || got != size) { free(text); CloseHandle(f); return; }
    {
        text[got] = 0;
        n = sh_script_game_cvar_recover(text);
        if (n) {
            char line[160];
            _snprintf_s(line, sizeof line, _TRUNCATE, "MODS: %d map cvar(s) were put back: the last "
                        "session ended mid-map", n);
            backend_log(line);
        }
    }
    free(text);
    CloseHandle(f);
    DeleteFileW(path);
}

static int g_map_setting(const char *salt, const char *key)
{
    return sh_map_settings_bool(salt, key, sh_script_source_setting_default(salt, key));
}

int sh_script_api_game_install(const sig_result *results, size_t count, const uint8_t *module_base)
{
    static const sh_script_game_ops ops = {
        g_decl_name, g_signal_number, g_signal_fire, g_cvar_get, g_cvar_set_text, sh_script_combat_decl, g_decl_class,
        g_cvar_archived, g_cvar_journal, g_map_setting, g_create, g_add_cmd, g_run_cmd, g_print_line, g_each_decl
    };
    (void)results; (void)count;   /* the boot results, read by id (sh_sig_address) */
    g_cmdsys = sh_resolve_cmdsys(results, count, module_base);
    g_resource_lock = module_base ? (CRITICAL_SECTION **)glb_resolve(module_base, "resource_lock", NULL) : NULL;
    sh_script_api_game_register();
    sh_script_api_game_set(&ops);
    g_cvar_slot = module_base ? (const void *)glb_resolve(module_base, "cvar_system_slot", NULL) : NULL;
    g_cvar_set = (cvar_set_fn)sh_sig_address(SH_SIG_CvarSetString);
    if (!g_cvar_slot || !g_cvar_set) backend_log("SCRIPTS: console.set() is unavailable: the game's cvars were not found");
    sh_script_set_signal_ops(signal_known, signals_hook);
    return 1;
}
#endif /* SH_SCRIPT_PURE */
