/* script_event_bus.c -- every engine event a script observes or cancels (script_event_bus.h). The pure half (the
 * classifier, the registry, the dispatch and the Lua calls) builds standalone under SH_SCRIPT_PURE; the engine half
 * places the two sites of src/sdk/hooks/core.json on the first registration that needs each. */
#include <windows.h>
#include <intrin.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script_event_bus.h"
#include "script_api_common.h"
#include "script_runtime.h"
#include "script_internal.h"
#include "script_policy.h"
#include "script_api_reflect.h"
#include "script_api_table.gen.h"

#ifndef SH_SCRIPT_PURE
#include "../backend_log.h"
#include "../hook.h"
#include "../typeinfo.h"
#include "../engine_globals.h"
#include "script_hook_sites.h"
#endif

/* The record layout this file reads, checked against the offsets the engine uses. */
typedef char sh_evbus_check_arg_sz[sizeof(sh_evbus_arg) == SH_ENG_EVENT_ARG_SIZE ? 1 : -1];
typedef char sh_evbus_check_def_fmt[offsetof(sh_evbus_def, format_spec) == SH_EVDEF_FORMAT_OFF ? 1 : -1];
typedef char sh_evbus_check_def_types[offsetof(sh_evbus_def, cpp_types) == SH_EVDEF_TYPES_OFF ? 1 : -1];
typedef char sh_evbus_check_def_names[offsetof(sh_evbus_def, arg_names) == SH_EVDEF_ARGNAMES_OFF ? 1 : -1];
typedef char sh_evbus_check_def_ret[offsetof(sh_evbus_def, returns) == SH_EVDEF_RETURNS_OFF ? 1 : -1];
typedef char sh_evbus_check_def_nargs[offsetof(sh_evbus_def, numargs) == SH_EVDEF_NUMARGS_OFF ? 1 : -1];
typedef char sh_evbus_check_def_num[offsetof(sh_evbus_def, eventnum) == SH_EVDEF_NUM_OFF ? 1 : -1];
typedef char sh_evbus_check_def_flags[offsetof(sh_evbus_def, flags) == SH_EVDEF_FLAGS_OFF ? 1 : -1];
typedef char sh_evbus_check_def_type[offsetof(sh_evbus_def, event_type) == SH_EVDEF_TYPE_OFF ? 1 : -1];
typedef char sh_evbus_check_def_cat[offsetof(sh_evbus_def, category) == SH_EVDEF_CATEGORY_OFF ? 1 : -1];
typedef char sh_evbus_check_def_help[offsetof(sh_evbus_def, help) == SH_EVDEF_HELP_OFF ? 1 : -1];
typedef char sh_evbus_check_def_notify[offsetof(sh_evbus_def, notify_def) == SH_EVDEF_NOTIFY_OFF ? 1 : -1];

#define SHS_REG_EVBUS    "snapmap-plus.evbus"
#define SHS_REG_EVBUS_GC "snapmap-plus.evbus_gc"
#define SHS_MT_EVBUS_GC  "snapmap-plus.evbus_gc_mt"

enum {
    EV_TARGET_ANY    = 0,
    EV_TARGET_ENTITY = 1,
};

#define EV_PASS_BEFORE 2u
#define EV_PASS_NOTIFY 4u
#define EV_PASS_ALL    (EV_PASS_BEFORE | EV_PASS_NOTIFY)

typedef struct evbus_entry {
    uint32_t         id;            /* 0 = free slot */
    uint32_t         evnum;         /* 0 .. SH_EVBUS_MAX_EVENTS - 1 */
    unsigned char    filter;        /* 1 for on.before_event */
    int              target_kind;   /* EV_TARGET_*: uses ANY (a named key) or ENTITY (an entity key) */
    sh_script_handle target_handle; /* EV_TARGET_ENTITY */
    uint32_t         target_sid;    /* EV_TARGET_ENTITY */
    char            *key;           /* named key (malloc'd), NULL for an entity key */
    char            *cls, *def;     /* options (malloc'd), NULL for none */
    char            *event;         /* the event's name (malloc'd) */
    char             salt[SH_SCRIPT_SALT_CAP];
    int              priority;
    int              row;           /* the map's mod order */
    unsigned         seq;           /* registration order */
    lua_State       *L;
    int32_t          next;          /* next index in g_ev_head[evnum] list, or -1 */
} evbus_entry;


typedef struct evbus_active_frame {
    const void *self;
    uint32_t    evnum;
} evbus_active_frame;

/* Hot O(1) fast-path state: zero locks, zero allocations on unfiltered calls. */
static volatile LONG g_evbus_any = 0;
static uint8_t       g_evbus_mask[SH_EVBUS_MASK_BYTES];
static uint16_t      g_evbus_evcount[SH_EVBUS_MAX_EVENTS];

/* Cold per-event listener table (mutated and read on the owning script thread). */
static int32_t      g_ev_head[SH_EVBUS_MAX_EVENTS];
static int          g_ev_heads_init = 0;
static evbus_entry *g_entries = NULL;
static int          g_nentries = 0;
static int          g_centries = 0;
static uint32_t     g_next_id = 1;
static unsigned     g_seq = 0;

static sh_script_event_bus_ops g_ops;
static int g_have_ops = 0;
static int g_registered = 0;

static __declspec(thread) evbus_active_frame t_stack[SH_EVBUS_MAX_DEPTH];
static __declspec(thread) int                t_depth = 0;

#define OP(fn) (g_have_ops && g_ops.fn)

static void ensure_heads(void)
{
    int i;
    if (g_ev_heads_init) return;
    for (i = 0; i < (int)SH_EVBUS_MAX_EVENTS; i++) g_ev_head[i] = -1;
    g_ev_heads_init = 1;
}

void sh_script_event_bus_set_ops(const sh_script_event_bus_ops *ops)
{
    if (ops) { g_ops = *ops; g_have_ops = 1; }
    else { memset(&g_ops, 0, sizeof g_ops); g_have_ops = 0; }
}

const sh_script_event_bus_ops *sh_script_event_bus_ops_get(void)
{
    return g_have_ops ? &g_ops : NULL;
}

int sh_script_event_bus_active(void)
{
    return InterlockedCompareExchange(&g_evbus_any, 0, 0) > 0;
}

int sh_script_event_bus_bit_set(uint32_t evnum)
{
    if (evnum >= SH_EVBUS_MAX_EVENTS) return 0;
    return (g_evbus_mask[evnum >> 3] & (uint8_t)(1u << (evnum & 7))) != 0;
}

const uint8_t *sh_script_event_bus_mask(void)
{
    return g_evbus_mask;
}

static char *dup_text(const char *s)
{
    size_t n;
    char *d;
    if (!s) return NULL;
    n = strlen(s) + 1;
    d = (char *)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

/* ---- safe memory reads (fenced in the engine build) --------------------- */

#ifndef SH_SCRIPT_PURE
static int av_only(DWORD code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}
#endif

static int safe_copy(const void *src, void *dst, size_t n)
{
    if (!src || !dst || !n) return 0;
    if (OP(read)) return g_ops.read(src, dst, n);
#ifndef SH_SCRIPT_PURE
    __try { memcpy(dst, src, n); return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
#else
    memcpy(dst, src, n);
    return 1;
#endif
}

static int safe_read_cstr(const char *src, char *out, size_t cap)
{
    size_t i = 0;
    if (!out || !cap) return 0;
    out[0] = 0;
    if (!src) return 0;
#ifndef SH_SCRIPT_PURE
    __try {
        for (; i + 1 < cap && src[i]; i++) out[i] = src[i];
        out[i] = 0;
        return 1;
    } __except (av_only(GetExceptionCode())) {
        out[0] = 0;
        return 0;
    }
#else
    for (; i + 1 < cap && src[i]; i++) out[i] = src[i];
    out[i] = 0;
    return 1;
#endif
}

static const void *read_pointer(const void *base, size_t off)
{
    const void *p = NULL;
    if (!base || !safe_copy((const uint8_t *)base + off, (void *)&p, sizeof p)) return NULL;
    return p;
}

/* ---- the classifier ----------------------------------------------------- */

/* The bare type: no const, no reference or pointer marks, no spaces at either end. */
static void bare_type(const char *t, char *out, size_t cap)
{
    size_t n;
    if (!cap) return;
    out[0] = 0;
    if (!t) return;
    while (*t == ' ') t++;
    if (!strncmp(t, "const ", 6)) t += 6;
    while (*t == ' ') t++;
    n = strlen(t);
    while (n && (t[n - 1] == ' ' || t[n - 1] == '*' || t[n - 1] == '&')) n--;
    if (n >= cap) n = cap - 1;
    memcpy(out, t, n);
    out[n] = 0;
}

static int entity_class(const sh_evarg_classes *c, const char *cls)
{
    if (!strcmp(cls, "idEntity")) return 1;
    return c && c->is_entity_class && c->is_entity_class(cls) == 1;
}

void sh_evarg_classify(char fmt, const char *cpp_type, const sh_evarg_classes *classes, sh_evarg_type *out)
{
    char t[96];
    memset(out, 0, sizeof *out);
    out->fmt = fmt;
    bare_type(cpp_type, t, sizeof t);
    switch (fmt) {
    case 'i':
        if (!t[0] || !strcmp(t, "int") || !strcmp(t, "unsigned int") || !strcmp(t, "int32") || !strcmp(t, "uint32") ||
            !strcmp(t, "short") || !strcmp(t, "char") || !strcmp(t, "unsigned char") || !strcmp(t, "byte") ||
            !strcmp(t, "unsigned short"))
            out->kind = SH_EVARG_INT;
        else if (!strcmp(t, "bool"))
            out->kind = SH_EVARG_BOOL;
        else {
            out->kind = SH_EVARG_ENUM;
            strcpy_s(out->cls, sizeof out->cls, t);
        }
        return;
    case 'b': out->kind = SH_EVARG_BOOL; return;
    case 'f': out->kind = SH_EVARG_FLOAT; return;
    case 'v': out->kind = SH_EVARG_VEC; return;
    case 'a': out->kind = SH_EVARG_ANGLES; return;
    case 'c': out->kind = SH_EVARG_COLOR; return;
    case 's': out->kind = SH_EVARG_TEXT; return;
    case '1': out->kind = SH_EVARG_ANIM_PATH; return;
    case '2': out->kind = SH_EVARG_JOINT; return;
    case '4': out->kind = SH_EVARG_CLIP; strcpy_s(out->cls, sizeof out->cls, "idMD6Anim"); return;
    case 'e':
        out->kind = SH_EVARG_ENTITY;
        strcpy_s(out->cls, sizeof out->cls, t[0] ? t : "idEntity");
        return;
    case 'd':
        out->kind = SH_EVARG_DECL;
        strcpy_s(out->cls, sizeof out->cls, t[0] ? t : "idDecl");
        return;
    case 'r': case '7':
        strcpy_s(out->cls, sizeof out->cls, t[0] ? t : (fmt == '7' ? "idDamageParms" : "idEventReceiver"));
        if (!strcmp(out->cls, "idEventReceiver") || !strcmp(out->cls, "idClass")) out->kind = SH_EVARG_RECEIVER;
        else if (entity_class(classes, out->cls)) out->kind = SH_EVARG_ENTITY;
        else if (classes && classes->handle_kind_of && classes->handle_kind_of(out->cls) >= 0) out->kind = SH_EVARG_HANDLE;
        else out->kind = SH_EVARG_VIEW;
        return;
    default:
        out->kind = SH_EVARG_UNKNOWN;
        return;
    }
}

const char *sh_evarg_word(const sh_evarg_type *t)
{
    switch (t->kind) {
    case SH_EVARG_INT: return "integer";
    case SH_EVARG_ENUM: return "enum";
    case SH_EVARG_BOOL: return "boolean";
    case SH_EVARG_FLOAT: return "number";
    case SH_EVARG_VEC: return "vec3";
    case SH_EVARG_ANGLES: return "angles";
    case SH_EVARG_COLOR: return "color";
    case SH_EVARG_TEXT: return "string";
    case SH_EVARG_ANIM_PATH: return "anim_path";
    case SH_EVARG_JOINT: return "joint";
    case SH_EVARG_CLIP: return "clip";
    case SH_EVARG_ENTITY: return "entity";
    case SH_EVARG_RECEIVER: case SH_EVARG_HANDLE: return "handle";
    case SH_EVARG_DECL: return "decl";
    case SH_EVARG_VIEW: return "view";
    default: return "unknown";
    }
}

const char *sh_evtype_name(int type)
{
    static const char *const k[SH_EVTYPE_COUNT] = { "GAME", "ACTION", "ANIMEVENT", "FSM", "NOTICE", "SSACTION" };
    return type >= 0 && type < SH_EVTYPE_COUNT ? k[type] : "UNKNOWN";
}

/* The n-th ';'-separated part of `list` into out ("" when it has none). */
static void list_part(const char *list, int n, char *out, size_t cap)
{
    const char *p = list, *end;
    size_t len;
    out[0] = 0;
    if (!p) return;
    while (n-- > 0) {
        p = strchr(p, ';');
        if (!p) return;
        p++;
    }
    end = strchr(p, ';');
    len = end ? (size_t)(end - p) : strlen(p);
    if (len >= cap) len = cap - 1;
    memcpy(out, p, len);
    out[len] = 0;
}

int sh_evdef_read(const void *def, const sh_evarg_classes *classes, sh_evdef_info *out)
{
    sh_evbus_def d;
    char types[1024], names[512];
    int i;
    memset(out, 0, sizeof *out);
    if (!def || !safe_copy(def, &d, sizeof d)) return 0;
    out->def = def;
    if (!d.name || !safe_read_cstr(d.name, out->name, sizeof out->name) || !out->name[0]) return 0;
    if (d.format_spec && !safe_read_cstr(d.format_spec, out->format, sizeof out->format)) return 0;
    if (d.format_spec && strlen(out->format) >= sizeof out->format - 1) {
        char probe[SH_EVBUS_MAX_ARGS + 3];
        if (safe_read_cstr(d.format_spec, probe, sizeof probe) && strlen(probe) > SH_EVBUS_MAX_ARGS) return 0;
    }
    out->numargs = (int)strlen(out->format);
    out->returns = d.returns;
    out->type = d.event_type;
    out->eventnum = d.eventnum;
    out->flags = d.flags;
    out->notify = d.notify_def;
    if (d.category) (void)safe_read_cstr(d.category, out->category, sizeof out->category);
    if (d.help) (void)safe_read_cstr(d.help, out->help, sizeof out->help);
    types[0] = names[0] = 0;
    if (d.cpp_types) (void)safe_read_cstr(d.cpp_types, types, sizeof types);
    if (d.arg_names) (void)safe_read_cstr(d.arg_names, names, sizeof names);
    for (i = 0; i < out->numargs; i++) {
        char t[128];
        list_part(types[0] ? types : NULL, i, t, sizeof t);
        sh_evarg_classify(out->format[i], t, classes, &out->args[i]);
        list_part(names[0] ? names : NULL, i, out->args[i].name, sizeof out->args[i].name);
    }
    return 1;
}

/* ---- the registry -------------------------------------------------------- */

static int find_entry_by_id(uint32_t id)
{
    int i;
    if (!id) return -1;
    for (i = 0; i < g_nentries; i++)
        if (g_entries[i].id == id) return i;
    return -1;
}

static void entry_free_texts(evbus_entry *e)
{
    free(e->key);
    free(e->cls);
    free(e->def);
    free(e->event);
}

/* Unlink and free slot `idx`. If `clear_lua_ref` is 1, drop its closure from L's registry. */
static void remove_slot(int idx, int clear_lua_ref)
{
    evbus_entry *e;
    uint32_t evnum, id;
    lua_State *L;
    int32_t *pp;
    if (idx < 0 || idx >= g_nentries || !g_entries[idx].id) return;
    e = &g_entries[idx];
    evnum = e->evnum;
    id = e->id;
    L = e->L;

    pp = &g_ev_head[evnum];
    while (*pp >= 0) {
        if (*pp == idx) {
            *pp = e->next;
            break;
        }
        pp = &g_entries[*pp].next;
    }

    entry_free_texts(e);
    memset(e, 0, sizeof *e);
    e->next = -1;

    if (g_evbus_evcount[evnum] > 0) {
        g_evbus_evcount[evnum]--;
        if (g_evbus_evcount[evnum] == 0)
            g_evbus_mask[evnum >> 3] &= (uint8_t)~(1u << (evnum & 7));
    }
    if (InterlockedCompareExchange(&g_evbus_any, 0, 0) > 0)
        InterlockedDecrement(&g_evbus_any);

    if (clear_lua_ref && L) {
        if (lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_EVBUS) == LUA_TTABLE) {
            lua_pushnil(L);
            lua_rawseti(L, -2, (lua_Integer)id);
        }
        lua_pop(L, 1);
    }
}

static void remove_all_for_state(lua_State *L)
{
    int i;
    if (!L) return;
    for (i = 0; i < g_nentries; i++) {
        if (g_entries[i].id && g_entries[i].L == L)
            remove_slot(i, 0);
    }
}

void sh_script_event_bus_reset(void)
{
    int i;
    InterlockedExchange(&g_evbus_any, 0);
    memset(g_evbus_mask, 0, sizeof g_evbus_mask);
    memset(g_evbus_evcount, 0, sizeof g_evbus_evcount);
    ensure_heads();
    for (i = 0; i < (int)SH_EVBUS_MAX_EVENTS; i++) g_ev_head[i] = -1;
    for (i = 0; i < g_nentries; i++) entry_free_texts(&g_entries[i]);
    free(g_entries);
    g_entries = NULL;
    g_nentries = 0;
    g_centries = 0;
    g_next_id = 1;
}

static int alloc_slot(void)
{
    int i;
    for (i = 0; i < g_nentries; i++)
        if (!g_entries[i].id) return i;
    if (g_nentries == g_centries) {
        int cap = g_centries ? g_centries * 2 : 32;
        evbus_entry *grown = (evbus_entry *)realloc(g_entries, (size_t)cap * sizeof *grown);
        if (!grown) return -1;
        g_entries = grown;
        g_centries = cap;
    }
    i = g_nentries++;
    memset(&g_entries[i], 0, sizeof g_entries[i]);
    g_entries[i].next = -1;
    return i;
}

/* Link a filled slot at the tail of its event's list and arm the mask. */
static void link_slot(int slot)
{
    evbus_entry *e = &g_entries[slot];
    int32_t *pp = &g_ev_head[e->evnum];
    while (*pp >= 0) pp = &g_entries[*pp].next;
    *pp = slot;
    g_evbus_evcount[e->evnum]++;
    g_evbus_mask[e->evnum >> 3] |= (uint8_t)(1u << (e->evnum & 7));
    _WriteBarrier();
    InterlockedIncrement(&g_evbus_any);
}

/* ---- the subject of an event --------------------------------------------- */

/* Verify that `obj` is an idEntity of this map (not a component whose +0x08 resembles an entity number) by
 * round-tripping spawn id -> resolve. */
static void *verify_entity(const sh_script_engine *e, void *obj, uint32_t *out_sid)
{
    uint32_t sid;
    if (out_sid) *out_sid = SH_SCRIPT_SPAWN_ID_NONE;
    if (!obj || !e || !e->spawn_id || !e->resolve) return NULL;
    sid = e->spawn_id(obj);
    if (sid == SH_SCRIPT_SPAWN_ID_NONE || sid == SH_SCRIPT_SPAWN_ID_WORLD) return NULL;
    if (e->resolve(sid) != obj) return NULL;
    if (out_sid) *out_sid = sid;
    return obj;
}

static int class_is(const char *cls, const char *base)
{
    if (!cls || !base) return 0;
    if (!strcmp(cls, base)) return 1;
    return OP(class_is_a) && g_ops.class_is_a(cls, base) == 1;
}

/* The object an idManagedClassPtr at `at` holds, when the engine still knows it by its spawn id. */
static void *managed_ptr(const sh_script_engine *e, const uint8_t *at)
{
    uint32_t sid = 0;
    void *obj = NULL;
    if (!safe_copy(at, &sid, sizeof sid) || !safe_copy(at + 8, (void *)&obj, sizeof obj) || !obj) return NULL;
    if (!e || !e->resolve || e->resolve(sid) != obj) return NULL;
    return obj;
}

void *sh_script_event_bus_subject(void *receiver, const char *receiver_class)
{
    const sh_script_engine *e = sh_script_api_engine();
    void *ent = verify_entity(e, receiver, NULL), *owner;
    const char *cls = receiver_class;
    if (ent) return ent;
    if (!receiver) return NULL;
    if (!cls && OP(object_class)) cls = g_ops.object_class(receiver);
    if (!cls) return NULL;
    if (class_is(cls, "idDemonPlayerHands"))
        return managed_ptr(e, (const uint8_t *)receiver + SH_EVBUS_DEMON_HANDS_OWNER);
    if (class_is(cls, "idDemonPlayerHorns"))
        return managed_ptr(e, (const uint8_t *)receiver + SH_EVBUS_DEMON_HORNS_OWNER);
    if (class_is(cls, "idHands")) {
        owner = (void *)read_pointer(receiver, SH_EVBUS_HANDS_OWNER);
        return verify_entity(e, owner, NULL);
    }
    return NULL;
}

/* 1 when the subject entity's entityDef is `def` or inherits it (engine table: def_name, decl and decl_inherit). */
static int subject_def_is(const sh_script_engine *e, void *ent, const char *def)
{
    char name[256];
    int guard = 0;
    if (!e || !e->def_name || !ent || !def || !e->def_name(ent, name, sizeof name)) return 0;
    for (;;) {
        void *decl;
        if (!_stricmp(name, def)) return 1;
        if (++guard > 32 || !e->decl || !e->decl_inherit) return 0;
        decl = e->decl("entityDef", name);
        if (!decl || !e->decl_inherit(decl, name, sizeof name) || !name[0]) return 0;
    }
}

/* ---- views ---------------------------------------------------------------- */

/* A view is an engine object a dispatch hands a script that no other handle names (a receiver that is no entity, an
 * idDamageParms): valid while the handler runs, read through get and fields. A slot's generation changes when the
 * dispatch ends, so a view kept past it answers nil. */
#define VIEW_SLOTS 64
typedef struct view_slot { const void *object; char cls[96]; uint32_t gen; } view_slot;
static view_slot g_views[VIEW_SLOTS];
static int       g_view_top;
static uint32_t  g_view_gen = 1;

static void *view_object(int kind, uint64_t key, const char **class_name)
{
    unsigned slot = (unsigned)(key & 0xFFu);
    uint32_t gen = (uint32_t)(key >> 8);
    (void)kind;
    if (slot >= (unsigned)g_view_top || g_views[slot].gen != gen || !g_views[slot].object) return NULL;
    if (class_name && g_views[slot].cls[0]) *class_name = g_views[slot].cls;
    return (void *)g_views[slot].object;
}

static const sh_script_handle_ops k_view_ops = { view_object };

static void view_push(lua_State *L, const void *object, const char *cls)
{
    view_slot *v;
    if (!object || g_view_top >= VIEW_SLOTS) { lua_pushnil(L); return; }
    v = &g_views[g_view_top];
    v->object = object;
    v->cls[0] = 0;
    if (cls) strcpy_s(v->cls, sizeof v->cls, cls);
    else if (OP(object_class) && g_ops.object_class(object)) strcpy_s(v->cls, sizeof v->cls, g_ops.object_class(object));
    v->gen = g_view_gen++ & 0xFFFFFFu;
    if (!v->gen) v->gen = g_view_gen++ & 0xFFFFFFu;
    sh_script_push_handle(L, SH_API_KIND_VIEW, ((uint64_t)v->gen << 8) | (uint64_t)g_view_top);
    g_view_top++;
}

static void views_end(int mark)
{
    while (g_view_top > mark) {
        g_view_top--;
        g_views[g_view_top].object = NULL;
        g_views[g_view_top].gen = 0;
    }
}

/* ---- pushing values ---------------------------------------------------- */

static void push_entity_or_nil(lua_State *L, void *ent)
{
    if (ent) sh_script_api_push_engine_entity(L, ent);
    else lua_pushnil(L);
}

static void push_angles(lua_State *L, const float v[3])
{
    lua_createtable(L, 0, 3);
    lua_pushnumber(L, (lua_Number)v[0]); lua_setfield(L, -2, "pitch");
    lua_pushnumber(L, (lua_Number)v[1]); lua_setfield(L, -2, "yaw");
    lua_pushnumber(L, (lua_Number)v[2]); lua_setfield(L, -2, "roll");
}

static void push_color(lua_State *L, const float c[4])
{
    lua_createtable(L, 0, 4);
    lua_pushnumber(L, (lua_Number)c[0]); lua_setfield(L, -2, "r");
    lua_pushnumber(L, (lua_Number)c[1]); lua_setfield(L, -2, "g");
    lua_pushnumber(L, (lua_Number)c[2]); lua_setfield(L, -2, "b");
    lua_pushnumber(L, (lua_Number)c[3]); lua_setfield(L, -2, "a");
}

static void push_text_ptr(lua_State *L, uint64_t value)
{
    const char *ptr = (const char *)(uintptr_t)value;
    char buf[512];
    if (ptr && safe_read_cstr(ptr, buf, sizeof buf)) lua_pushstring(L, buf);
    else lua_pushnil(L);
}

/* idMD6Anim inherits idResource's idAtomicString at +8 on both renderers.
 * Copy the whole name through the same fenced reader as the argument. Lua
 * must never scan an engine string after only its first byte was checked. */
#define RESOURCE_NAME 0x08u
static void push_clip(lua_State *L, const void *clip)
{
    const char *name = (const char *)read_pointer(clip, RESOURCE_NAME);
    luaL_Buffer b;
    char ch;
    luaL_buffinit(L, &b);
    while (name && safe_copy(name++, &ch, 1)) {
        if (!ch) {
            if (luaL_bufflen(&b)) { luaL_pushresult(&b); return; }
            break;
        }
        luaL_addchar(&b, ch);
    }
    luaL_pushresult(&b);
    lua_pop(L, 1);
    lua_pushnil(L);
}

/* by the value's C++ type (R-architecture 4.1). */
static void push_typed_arg(lua_State *L, const sh_script_engine *eng, const sh_evbus_arg *a, const sh_evarg_type *t)
{
    switch (t->kind) {
    case SH_EVARG_INT: {
        int32_t v = 0;
        memcpy(&v, &a->value, 4);
        lua_pushinteger(L, (lua_Integer)v);
        return;
    }
    case SH_EVARG_ENUM: {
        int32_t v = 0;
        const char *name;
        memcpy(&v, &a->value, 4);
        name = sh_script_enum_member_name(t->cls, (long long)v);
        if (name) lua_pushstring(L, name);
        else lua_pushinteger(L, (lua_Integer)v);
        return;
    }
    case SH_EVARG_BOOL: {
        int32_t v = 0;
        memcpy(&v, &a->value, 4);
        lua_pushboolean(L, (v & 0xFF) != 0);
        return;
    }
    case SH_EVARG_FLOAT: {
        float f = 0.0f;
        memcpy(&f, &a->value, 4);
        lua_pushnumber(L, (lua_Number)f);
        return;
    }
    case SH_EVARG_VEC: {
        float v[3] = { 0, 0, 0 };
        memcpy(v, &a->value, 3 * sizeof(float));
        sh_script_api_push_vec(L, v);
        return;
    }
    case SH_EVARG_ANGLES: {
        float v[3] = { 0, 0, 0 };
        memcpy(v, &a->value, 3 * sizeof(float));
        push_angles(L, v);
        return;
    }
    case SH_EVARG_COLOR: {
        float c[4] = { 0, 0, 0, 1 };
        memcpy(c, &a->value, 4 * sizeof(float));
        push_color(L, c);
        return;
    }
    case SH_EVARG_TEXT: case SH_EVARG_ANIM_PATH: case SH_EVARG_JOINT:
        push_text_ptr(L, a->value);
        return;
    case SH_EVARG_CLIP:
        push_clip(L, (const void *)(uintptr_t)a->value);
        return;
    case SH_EVARG_ENTITY:
        if (a->type == 'e') {
            uint32_t sid = SH_SCRIPT_SPAWN_ID_NONE;
            memcpy(&sid, &a->value, 4);
            push_entity_or_nil(L, (sid != SH_SCRIPT_SPAWN_ID_NONE && sid != SH_SCRIPT_SPAWN_ID_WORLD && eng && eng->resolve)
                                      ? eng->resolve(sid) : NULL);
        } else {
            push_entity_or_nil(L, verify_entity(eng, (void *)(uintptr_t)a->value, NULL));
        }
        return;
    case SH_EVARG_RECEIVER: case SH_EVARG_HANDLE: case SH_EVARG_VIEW: {
        void *p = (void *)(uintptr_t)a->value;
        void *ent = verify_entity(eng, p, NULL);
        if (ent) sh_script_api_push_engine_entity(L, ent);
        else view_push(L, p, t->kind == SH_EVARG_VIEW ? t->cls : NULL);
        return;
    }
    case SH_EVARG_DECL: {
        const void *decl = (const void *)(uintptr_t)a->value;
        const char *dn = (decl && OP(decl_name)) ? g_ops.decl_name(decl) : NULL;
        if (dn) lua_pushstring(L, dn);
        else lua_pushnil(L);
        return;
    }
    default:
        lua_pushnil(L);
        return;
    }
}

/* ---- dispatch ------------------------------------------------------------ */

typedef struct evbus_decoded {
    void          *receiver;
    void          *subject;          /* the entity the event is about (hands map to their player) */
    const char    *receiver_class;
    char           ev_name[128];
    char           format[32];
    int            numargs;
    sh_evbus_arg   args[SH_EVBUS_MAX_ARGS];
    sh_evdef_info  info;             /* the record, read once */
    int            have_info;
} evbus_decoded;

typedef struct evbus_job_ctx {
    uint32_t             listener_id;
    const evbus_decoded *ev;
    int                  suppress;
} evbus_job_ctx;

static int is_entity_class_cb(const char *cls)
{
    const sh_script_engine *e = sh_script_api_engine();
    (void)e;
    return class_is(cls, "idEntity");
}

static int handle_kind_of_cb(const char *cls)
{
    int k;
    for (k = 0; k < SH_API_KIND_COUNT; k++) {
        const char *kc = SH_API_KINDS[k].engine_class;
        if (!SH_API_KINDS[k].entity && k != SH_API_KIND_VIEW && kc && class_is(kc, cls)) return k;
    }
    return -1;
}

static const sh_evarg_classes k_classes = { is_entity_class_cb, handle_kind_of_cb };

const sh_evarg_classes *sh_script_event_bus_classes(void) { return &k_classes; }

static int evbus_dispatch_job(lua_State *L)
{
    evbus_job_ctx *ctx = (evbus_job_ctx *)lua_touserdata(L, 1);
    const evbus_decoded *ev = ctx->ev;
    const sh_script_engine *eng = sh_script_api_engine();
    int i, mark = g_view_top;

    if (lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_EVBUS) != LUA_TTABLE) {
        lua_pop(L, 1);
        return 0;
    }
    if (lua_rawgeti(L, -1, (lua_Integer)ctx->listener_id) != LUA_TFUNCTION) {
        lua_pop(L, 2);
        return 0;
    }
    lua_remove(L, -2);

    {
        if (ev->subject) sh_script_api_push_engine_entity(L, ev->subject);
        else view_push(L, ev->receiver, ev->receiver_class);
        lua_createtable(L, ev->numargs, 0);
        for (i = 0; i < ev->numargs; i++) {
            push_typed_arg(L, eng, &ev->args[i], &ev->info.args[i]);
            lua_rawseti(L, -2, (lua_Integer)(i + 1));
        }
    }
    lua_pushstring(L, ev->ev_name);

    /* a handler error is the runtime's to report; the views end with the dispatch either way */
    if (lua_pcall(L, 3, 1, 0) != LUA_OK) {
        views_end(mark);
        return lua_error(L);
    }
    views_end(mark);
    if (lua_type(L, -1) == LUA_TBOOLEAN && !lua_toboolean(L, -1))
        ctx->suppress = 1;
    lua_pop(L, 1);
    return 0;
}

static void decode_event(const void *ev, const void *args, int numargs_override, evbus_decoded *out)
{
    const char *name_ptr = NULL;
    const char *fmt_ptr = NULL;
    int32_t numargs = 0;
    if (ev) {
        (void)safe_copy((const uint8_t *)ev + SH_EVDEF_NAME_OFF, (void *)&name_ptr, sizeof name_ptr);
        (void)safe_copy((const uint8_t *)ev + SH_EVDEF_FORMAT_OFF, (void *)&fmt_ptr, sizeof fmt_ptr);
        (void)safe_copy((const uint8_t *)ev + SH_EVDEF_NUMARGS_OFF, &numargs, sizeof numargs);
    }
    if (name_ptr) (void)safe_read_cstr(name_ptr, out->ev_name, sizeof out->ev_name);
    if (fmt_ptr)  (void)safe_read_cstr(fmt_ptr, out->format, sizeof out->format);
    if (numargs_override >= 0) numargs = numargs_override;
    if (numargs < 0) numargs = 0;
    if (numargs > SH_EVBUS_MAX_ARGS) numargs = SH_EVBUS_MAX_ARGS;
    if (numargs > 0 && args) {
        if (safe_copy(args, out->args, (size_t)numargs * sizeof(sh_evbus_arg)))
            out->numargs = numargs;
    }
}

/* 1 when a registration's filters take this event. */
static int listener_matches(const evbus_entry *e, const evbus_decoded *ev, const sh_script_engine *eng)
{
    if (e->target_kind == EV_TARGET_ENTITY) {
        uint32_t sid = SH_SCRIPT_SPAWN_ID_NONE;
        if (!ev->subject || !verify_entity(eng, ev->subject, &sid) || sid != e->target_sid) return 0;
    }
    if (e->cls) {
        if (ev->subject) {
            if (!eng || !eng->is_class || eng->is_class(ev->subject, e->cls) != 1) return 0;
        } else if (!class_is(ev->receiver_class, e->cls)) {
            return 0;
        }
    }
    if (e->def) {
        char full[256];
        if (!ev->subject) return 0;
        if (!subject_def_is(eng, ev->subject, e->def)) {
            if (!_strnicmp(e->def, "mods/", 5)) return 0;
            _snprintf_s(full, sizeof full, _TRUNCATE, "mods/%s/%s", e->salt, e->def);
            if (!subject_def_is(eng, ev->subject, full)) return 0;
        }
    }
    return 1;
}

typedef struct match { uint32_t id; int filter, priority, row; unsigned seq; } match;

static int match_order(const void *pa, const void *pb)
{
    const match *a = (const match *)pa, *b = (const match *)pb;
    if (a->filter != b->filter) return b->filter - a->filter;     /* filters before observers */
    if (a->priority != b->priority) return b->priority - a->priority;
    if (a->row != b->row) return a->row - b->row;
    return a->seq < b->seq ? -1 : a->seq > b->seq;
}

/* Run the listeners of one event that the passes allow. `ev` is decoded lazily: the record (name, format, args) is
 * read only when a listener matches. Returns 1 to continue, 0 when a filter cancelled. */
static int run_listeners(void *self, uint32_t evnum, const void *def, const void *args, int numargs_override,
                         unsigned passes)
{
    const sh_script_engine *eng;
    int subject_checked = 0;
    match matched_stack[64];
    match *matched = matched_stack;
    int nmatched = 0, cmatched = 64;
    int32_t idx;
    int i, suppress = 0;
    evbus_decoded *decoded;

    if (evnum >= SH_EVBUS_MAX_EVENTS) return 1;
    if (!sh_script_on_owner_thread() || !g_ev_heads_init) return 1;

    /* Re-entrancy guard: bound depth and break same-(self, evnum) cycles. */
    if (t_depth >= SH_EVBUS_MAX_DEPTH) return 1;
    for (i = 0; i < t_depth; i++)
        if (t_stack[i].self == self && t_stack[i].evnum == evnum) return 1;

    eng = sh_script_api_engine();
    decoded = (evbus_decoded *)calloc(1, sizeof *decoded);
    if (!decoded) return 1;
    decoded->receiver = self;

    idx = g_ev_head[evnum];
    while (idx >= 0) {
        evbus_entry *e = &g_entries[idx];
        int32_t next_idx = e->next;
        int hit = 0;

        if (e->target_kind == EV_TARGET_ENTITY && !sh_script_handle_known(e->target_handle)) {
            remove_slot(idx, 0);                         /* its entity left the map */
            idx = next_idx;
            continue;
        }
        {
            if (!(passes & (e->filter ? EV_PASS_BEFORE : EV_PASS_NOTIFY))) { idx = next_idx; continue; }
            if (!subject_checked) {
                if (OP(object_class)) decoded->receiver_class = g_ops.object_class(self);
                decoded->subject = sh_script_event_bus_subject(self, decoded->receiver_class);
                subject_checked = 1;
            }
            hit = listener_matches(e, decoded, eng);
        }

        if (hit) {
            if (nmatched == cmatched) {
                int ncap = cmatched * 2;
                match *grown = (match *)malloc((size_t)ncap * sizeof *grown);
                if (!grown) break;
                memcpy(grown, matched, (size_t)nmatched * sizeof *grown);
                if (matched != matched_stack) free(matched);
                matched = grown;
                cmatched = ncap;
            }
            matched[nmatched].id = e->id;
            matched[nmatched].filter = e->filter;
            matched[nmatched].priority = e->priority;
            matched[nmatched].row = e->row;
            matched[nmatched].seq = e->seq;
            nmatched++;
        }
        idx = next_idx;
    }

    if (nmatched == 0) {
        if (matched != matched_stack) free(matched);
        free(decoded);
        return 1;
    }
    qsort(matched, (size_t)nmatched, sizeof *matched, match_order);

    decode_event(def, args, numargs_override, decoded);
    decoded->have_info = sh_evdef_read(def, &k_classes, &decoded->info);

    t_stack[t_depth].self = self;
    t_stack[t_depth].evnum = evnum;
    t_depth++;

    for (i = 0; i < nmatched && !suppress; i++) {
        int slot = find_entry_by_id(matched[i].id);
        evbus_job_ctx jctx;
        if (slot < 0) continue;                          /* removed by an earlier handler or a mod's stop */
        if (!decoded->have_info) continue;
        jctx.listener_id = matched[i].id;
        jctx.ev = decoded;
        jctx.suppress = 0;
        (void)sh_script_call_on_state(g_entries[slot].L, evbus_dispatch_job, &jctx);
        if (jctx.suppress && matched[i].filter) suppress = 1;
    }

    t_depth--;
    if (matched != matched_stack) free(matched);
    free(decoded);
    return !suppress;
}

int sh_script_event_bus_dispatch(void *self, uint32_t evnum, const void *ev, const void *args)
{
    return run_listeners(self, evnum, ev, args, -1, EV_PASS_ALL);
}

static int mask_hit(uint32_t evnum)
{
    return evnum < SH_EVBUS_MAX_EVENTS && (g_evbus_mask[evnum >> 3] & (uint8_t)(1u << (evnum & 7)));
}

static int def_evnum(const void *def, uint32_t *evnum)
{
    return def && safe_copy((const uint8_t *)def + SH_EVDEF_NUM_OFF, evnum, sizeof *evnum);
}

/* A notice's observers: `values` are its values after the receiver, which NotifyListeners prepends as an 'r'. */
static void notice_observers(void *receiver, const void *notice, int n, const sh_evbus_arg *values)
{
    sh_evbus_arg all[SH_EVBUS_MAX_ARGS];
    uint32_t evnum = 0;
    int numargs = 0;
    if (!def_evnum(notice, &evnum) || !mask_hit(evnum)) return;
    (void)safe_copy((const uint8_t *)notice + SH_EVDEF_NUMARGS_OFF, &numargs, sizeof numargs);
    if (numargs < 1 || numargs > SH_EVBUS_MAX_ARGS) return;
    memset(all, 0, sizeof all);
    all[0].type = 'r';
    all[0].value = (uint64_t)(uintptr_t)receiver;
    if (n > numargs - 1) n = numargs - 1;
    if (n > 0 && values) memcpy(&all[1], values, (size_t)n * sizeof all[0]);
    (void)run_listeners(receiver, evnum, notice, all, numargs, EV_PASS_NOTIFY);
}

void sh_script_event_bus_notice(void *receiver, const void *notice_def, int n, const sh_evbus_arg *const *args)
{
    sh_evbus_arg values[SH_EVBUS_MAX_ARGS];
    int i;
    if (!InterlockedCompareExchange(&g_evbus_any, 0, 0) || !notice_def) return;
    if (n < 0) n = 0;
    if (n > SH_EVBUS_MAX_ARGS - 1) n = SH_EVBUS_MAX_ARGS - 1;
    memset(values, 0, sizeof values);
    for (i = 0; i < n; i++)
        if (!args || !args[i] || !safe_copy(args[i], &values[i], sizeof values[i])) return;
    notice_observers(receiver, notice_def, n, values);
}

/* A mod animation can change the time manager even without a Lua listener.
 * Index only those frame commands at map open, outside the dispatch path. */
static uint8_t time_mask[SH_EVBUS_MASK_BYTES];
static int watch_time;

static void time_watch_open(void)
{
    int i;
    if (watch_time || !OP(resolve_event)) return;
    for (i = 0; i < SH_API_EVENT_POLICY_COUNT; ++i) {
        const sh_api_event_policy *p = &SH_API_EVENT_POLICY[i];
        uint32_t num;
        const char *name = NULL;
        if (!(p->teardown & (1u << SH_API_TEARDOWN_TIME)) || strncmp(p->name, "ae_", 3)) continue;
        if (g_ops.resolve_event(p->name, &num, &name) && num < SH_EVBUS_MAX_EVENTS) {
            time_mask[num >> 3] |= 1u << (num & 7);
            watch_time = 1;
        }
    }
    if (watch_time && OP(ensure_hook) && !g_ops.ensure_hook()) watch_time = 0;
}

static void time_watch_close(void)
{
    watch_time = 0;
    memset(time_mask, 0, sizeof time_mask);
}

void *sh_script_event_bus_intercept(void *self, void *retbuf, const void *ev, const void *args,
                                    sh_evbus_orig_fn orig)
{
    uint32_t evnum;
    const void *notice = NULL;
    uint32_t trigger = SH_SCRIPT_SPAWN_ID_NONE, toucher = SH_SCRIPT_SPAWN_ID_NONE;
    int which = -1, stopped = 0;
    if (!ev || (!watch_time && !g_evbus_any && !sh_script_touch_pairs()))
        return orig ? orig(self, retbuf, ev, args) : retbuf;
    if (!def_evnum(ev, &evnum)) return orig ? orig(self, retbuf, ev, args) : retbuf;
    if (sh_script_touch_pairs() || mask_hit(evnum)) {
        const char *name = (const char *)read_pointer(ev, SH_EVDEF_NAME_OFF);
        if (name && args) {
            if (!_stricmp(name, "startTouch")) which = SH_SCRIPT_TOUCH_START;
            else if (!_stricmp(name, "touch")) which = SH_SCRIPT_TOUCH_TOUCH;
            else if (!_stricmp(name, "untouch")) which = SH_SCRIPT_TOUCH_UNTOUCH;
        }
        if (which >= 0) {
            sh_evbus_arg first;
            if (verify_entity(sh_script_api_engine(), self, &trigger) && safe_copy(args, &first, sizeof first)) {
                toucher = (uint32_t)first.value;
                stopped = sh_script_touch_swallow(which, trigger, toucher);
            }
        }
    }
    if (!stopped && mask_hit(evnum) && !run_listeners(self, evnum, ev, args, -1, EV_PASS_ALL))
        stopped = which != SH_SCRIPT_TOUCH_START || sh_script_touch_stopped(trigger, toucher);
    if (stopped) {
        if (retbuf) memset(retbuf, 0, SH_ENG_EVENT_ARG_SIZE);
        return retbuf;
    }
    if (watch_time && evnum < SH_EVBUS_MAX_EVENTS && (time_mask[evnum >> 3] & (1u << (evnum & 7))) &&
        GetCurrentThreadId() == sh_script_owner_thread()) sh_script_time_changed();
    /* the notice the event fans out after its handler reaches the listeners without passing here */
    notice = read_pointer(ev, SH_EVDEF_NOTIFY_OFF);
    if (notice && g_evbus_any) {
        uint32_t nn = 0;
        if (def_evnum(notice, &nn) && mask_hit(nn)) {
            int32_t numargs = 0;
            sh_evbus_arg values[SH_EVBUS_MAX_ARGS];
            memset(values, 0, sizeof values);
            (void)safe_copy((const uint8_t *)ev + SH_EVDEF_NUMARGS_OFF, &numargs, sizeof numargs);
            if (numargs < 0) numargs = 0;
            if (numargs > SH_EVBUS_MAX_ARGS - 1) numargs = SH_EVBUS_MAX_ARGS - 1;
            if (!numargs || (args && safe_copy(args, values, (size_t)numargs * sizeof values[0])))
                notice_observers(self, notice, numargs, values);
        }
    }
    return orig ? orig(self, retbuf, ev, args) : retbuf;
}

/* ---- Lua: on.event, on.before_event, on.unhook ---------- */

static int evbus_state_gc(lua_State *L)
{
    remove_all_for_state(L);
    return 0;
}


static lua_State *main_state(lua_State *L)
{
    lua_State *main_L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
    main_L = lua_tothread(L, -1);
    lua_pop(L, 1);
    return main_L ? main_L : L;
}

/* The registration of this state on `evnum` (both modes when filter < 0) under the key at `key_idx`. */
static int listener_find(lua_State *L, uint32_t evnum, int filter, int key_idx)
{
    lua_State *main_L = main_state(L);
    int32_t idx;
    const char *key = lua_type(L, key_idx) == LUA_TSTRING ? lua_tostring(L, key_idx) : NULL;
    sh_script_handle h = 0;
    if (!key) {
        void *ent = sh_script_api_entity(L, key_idx, "on.event", &h);
        (void)ent;
        if (!h) return -1;
    }
    if (evnum >= SH_EVBUS_MAX_EVENTS || !g_ev_heads_init) return -1;
    for (idx = g_ev_head[evnum]; idx >= 0; idx = g_entries[idx].next) {
        const evbus_entry *e = &g_entries[idx];
        if (e->L != main_L || (filter >= 0 && e->filter != filter)) continue;
        if (key ? (e->key && !strcmp(e->key, key)) : (e->target_kind == EV_TARGET_ENTITY && e->target_handle == h))
            return idx;
    }
    return -1;
}

static int unhook_arg(lua_State *L, int idx)
{
    uint32_t evnum = 0;
    const char *canonical = NULL;
    int slot, removed = 0;
    if (lua_type(L, idx) != LUA_TSTRING || lua_isnoneornil(L, idx + 1) || !OP(resolve_event)) return -1;
    if (!g_ops.resolve_event(lua_tostring(L, idx), &evnum, &canonical)) return -1;
    while ((slot = listener_find(L, evnum, -1, idx + 1)) >= 0) {
        remove_slot(slot, 1);
        removed = 1;
    }
    return removed;
}

/* Store fn in L's registry under id. */
static void keep_fn(lua_State *L, uint32_t id, int fn_idx)
{
    if (lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_EVBUS) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_EVBUS);
    }
    lua_pushvalue(L, fn_idx);
    lua_rawseti(L, -2, (lua_Integer)id);
    lua_pop(L, 1);
}

static uint32_t next_id(void)
{
    uint32_t id = g_next_id++;
    if (!id) id = g_next_id++;
    return id;
}

/* Registration options: priority, class and def, as every hook takes them (script_runtime.h). */
typedef struct listener_opts { int priority; const char *cls; const char *def; } listener_opts;

static void read_opts(lua_State *L, int opts, const char *call, listener_opts *o)
{
    memset(o, 0, sizeof *o);
    if (lua_isnoneornil(L, opts)) return;
    if (lua_type(L, opts) != LUA_TTABLE)
        sh_script_refuse(L, "\"%s\" takes its options as a table, got %s", call, luaL_typename(L, opts));
    lua_pushnil(L);
    while (lua_next(L, opts)) {
        const char *k = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : NULL;
        if (k && !strcmp(k, "priority")) {
            int isint = 0;
            lua_Integer p = lua_tointegerx(L, -1, &isint);
            if (!isint || p < SH_SCRIPT_HOOK_PRIORITY_MIN || p > SH_SCRIPT_HOOK_PRIORITY_MAX)
                sh_script_refuse(L, "\"%s\" needs a whole number from %d to %d as its priority", call,
                                 SH_SCRIPT_HOOK_PRIORITY_MIN, SH_SCRIPT_HOOK_PRIORITY_MAX);
            o->priority = (int)p;
        } else if (k && !strcmp(k, "class")) {
            const char *v = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : NULL;
            int i, ok = v && v[0];
            for (i = 0; ok && v[i]; i++)
                ok = (v[i] >= 'a' && v[i] <= 'z') || (v[i] >= 'A' && v[i] <= 'Z') || v[i] == '_' || v[i] == ':' ||
                     (i && v[i] >= '0' && v[i] <= '9');
            if (!ok) sh_script_refuse(L, "\"%s\" needs a kind name or an engine class name as its class", call);
            o->cls = v;
            for (i = 0; i < SH_API_KIND_COUNT; i++)
                if (!strcmp(SH_API_KINDS[i].name, v) && SH_API_KINDS[i].engine_class) o->cls = SH_API_KINDS[i].engine_class;
        } else if (k && !strcmp(k, "def")) {
            const char *v = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : NULL;
            if (!v || !v[0]) sh_script_refuse(L, "\"%s\" needs an entityDef name as its def", call);
            o->def = v;
        } else {
            sh_script_refuse(L, "\"%s\" does not take the option \"%s\"; its options are priority, class and def", call,
                             k ? k : luaL_typename(L, -2));
        }
        lua_pop(L, 1);
    }
}

/* on.event / on.before_event (name, key, fn | nil [, opts]) -> true */
static int register_event(lua_State *L, int filter)
{
    const char *call = filter ? "on.before_event" : "on.event";
    const char *ev_name, *canonical = NULL, *why = NULL;
    uint32_t evnum = 0;
    sh_script_handle key_handle = 0;
    uint32_t key_sid = SH_SCRIPT_SPAWN_ID_NONE;
    int removing, slot;
    listener_opts o;
    evbus_entry *e;
    shs_mod *m = shs_mod_of(L);

    if (lua_type(L, 1) != LUA_TSTRING || !lua_tostring(L, 1)[0])
        return sh_script_refuse(L, "\"%s\" needs the engine event's name as its first value, such as \"activate\"", call);
    ev_name = lua_tostring(L, 1);
    if (lua_type(L, 2) == LUA_TSTRING) {
        if (!lua_tostring(L, 2)[0]) return sh_script_refuse(L, "\"%s\" needs a non-empty key", call);
    } else if (luaL_testudata(L, 2, "entity")) {
        void *ent = sh_script_api_entity(L, 2, call, &key_handle);
        const sh_script_engine *eng = sh_script_api_engine();
        if (!ent || !key_handle) return sh_script_refuse(L, "\"%s\" was given an entity that is no longer in the map", call);
        key_sid = eng && eng->spawn_id ? eng->spawn_id(ent) : SH_SCRIPT_SPAWN_ID_NONE;
        if (key_sid == SH_SCRIPT_SPAWN_ID_NONE)
            return sh_script_refuse(L, "\"%s\" could not read the key entity's spawn id", call);
    } else {
        return sh_script_refuse(L, "\"%s\" needs a key, a name of this mod's choosing or an entity, as its second value, got %s",
                                call, lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
    }
    removing = lua_isnoneornil(L, 3);
    if (!removing && lua_type(L, 3) != LUA_TFUNCTION)
        return sh_script_refuse(L, "\"%s\" needs a function (or nil to remove) as its third value, got %s", call,
                                luaL_typename(L, 3));
    read_opts(L, 4, call, &o);

    if (!OP(resolve_event))
        return sh_script_refuse(L, "\"%s\" is unavailable: the game's event registry could not be reached in this session", call);
    if (!g_ops.resolve_event(ev_name, &evnum, &canonical) || evnum >= SH_EVBUS_MAX_EVENTS)
        return sh_script_refuse(L, "\"%s\" found no engine event named %s in the game", call, ev_name);
    if (!canonical) canonical = ev_name;

    if (removing) {
        ensure_heads();
        if ((slot = listener_find(L, evnum, filter, 2)) >= 0) remove_slot(slot, 1);
        lua_pushboolean(L, 1);
        return 1;
    }
    if (!sh_policy_event_allows(canonical, filter ? (SH_POLICY_WANT_OBSERVE | SH_POLICY_WANT_CANCEL)
                                                  : SH_POLICY_WANT_OBSERVE, &why))
        return sh_script_refuse(L, "\"%s\" cannot %s %s: %s", call, filter ? "cancel" : "observe", canonical, why);
    if (sh_script_realm() == SH_API_REALM_CLIENT) {
        const sh_api_event_policy *p = sh_policy_event(canonical);
        if (!p || p->realm == SH_API_REALM_SERVER) { lua_pushboolean(L, 0); return 1; }   /* the host observes it */
    }
    if (OP(ensure_hook) && !g_ops.ensure_hook())
        return sh_script_refuse(L, "\"%s\" is not available in this game build: the event site could not be placed", call);
    if (OP(ensure_notices) && !g_ops.ensure_notices())
        return sh_script_refuse(L, "\"%s\" is not available in this game build: the notice site could not be placed", call);

    ensure_heads();
    slot = listener_find(L, evnum, filter, 2);
    if (slot < 0) {
        uint32_t id;
        slot = alloc_slot();
        if (slot < 0) return luaL_error(L, "not enough memory");
        id = next_id();
        e = &g_entries[slot];
        memset(e, 0, sizeof *e);
        e->id = id;
        e->evnum = evnum;
        e->filter = (unsigned char)filter;
        e->target_kind = key_handle ? EV_TARGET_ENTITY : EV_TARGET_ANY;
        e->target_handle = key_handle;
        e->target_sid = key_sid;
        e->key = key_handle ? NULL : dup_text(lua_tostring(L, 2));
        e->event = dup_text(canonical);
        e->L = main_state(L);
        e->seq = ++g_seq;
        e->next = -1;
        e->row = m ? m->row : 0;
        strcpy_s(e->salt, sizeof e->salt, sh_script_salt(L) ? sh_script_salt(L) : "");
        if ((!key_handle && !e->key) || !e->event) {
            entry_free_texts(e);
            memset(e, 0, sizeof *e);
            e->next = -1;
            return luaL_error(L, "not enough memory");
        }
        link_slot(slot);
    }
    e = &g_entries[slot];
    free(e->cls);
    free(e->def);
    e->cls = dup_text(o.cls);
    e->def = dup_text(o.def);
    e->priority = o.priority;
    keep_fn(L, e->id, 3);
    lua_pushboolean(L, 1);
    return 1;
}

static int l_on_event(lua_State *L) { return register_event(L, 0); }
static int l_on_before_event(lua_State *L) { return register_event(L, 1); }

int sh_script_event_bus_list(void (*fn)(void *context, const sh_evbus_reg *reg), void *context)
{
    int n = 0;
    uint32_t evnum;
    if (!fn || !g_ev_heads_init) return 0;
    for (evnum = 0; evnum < SH_EVBUS_MAX_EVENTS; evnum++) {
        int filter;
        if (g_ev_head[evnum] < 0) continue;
        for (filter = 1; filter >= 0; filter--) {
            match order[256];
            int count = 0, i;
            int32_t idx;
            for (idx = g_ev_head[evnum]; idx >= 0 && count < 256; idx = g_entries[idx].next) {
                const evbus_entry *e = &g_entries[idx];
                if (e->filter != filter) continue;
                order[count].id = e->id; order[count].filter = filter;
                order[count].priority = e->priority; order[count].row = e->row; order[count].seq = e->seq;
                count++;
            }
            qsort(order, (size_t)count, sizeof order[0], match_order);
            for (i = 0; i < count; i++) {
                int slot = find_entry_by_id(order[i].id);
                const evbus_entry *e;
                sh_evbus_reg r;
                char key[48];
                if (slot < 0) continue;
                e = &g_entries[slot];
                if (!e->key) _snprintf_s(key, sizeof key, _TRUNCATE, "entity %llu", (unsigned long long)e->target_handle);
                r.salt = e->salt;
                r.event = e->event ? e->event : "";
                r.mode = filter ? "before_event" : "event";
                r.key = e->key ? e->key : key;
                r.priority = e->priority;
                r.position = i + 1;
                r.class_name = e->cls;
                r.def = e->def;
                fn(context, &r);
                n++;
            }
        }
    }
    return n;
}

static void list_for_mod(lua_State *L, int out, int n)
{
    const shs_mod *m = shs_mod_of(L);
    uint32_t num;
    if (!g_ev_heads_init) return;
    for (num = 0; num < SH_EVBUS_MAX_EVENTS; ++num) {
        int32_t i;
        for (i = g_ev_head[num]; i >= 0; i = g_entries[i].next) {
            const evbus_entry *e = &g_entries[i];
            if (e->L != m->L) continue;
            lua_createtable(L, 0, 6);
            lua_pushstring(L, e->filter ? "before_event" : "event"); lua_setfield(L, -2, "hook");
            lua_pushstring(L, e->event); lua_setfield(L, -2, "event");
            if (e->key) lua_pushstring(L, e->key); else sh_script_push_entity(L, e->target_handle);
            lua_setfield(L, -2, "key");
            lua_pushinteger(L, e->priority); lua_setfield(L, -2, "priority");
            if (e->cls) { lua_pushstring(L, e->cls); lua_setfield(L, -2, "class"); }
            if (e->def) { lua_pushstring(L, e->def); lua_setfield(L, -2, "def"); }
            lua_rawseti(L, out, ++n);
        }
    }
}

static void open_event_bus(lua_State *L)
{
    time_watch_open();
    lua_newtable(L);
    lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_EVBUS);

    /* per-state __gc sentinel: stopping one mod drops its listeners at once */
    luaL_newmetatable(L, SHS_MT_EVBUS_GC);
    lua_pushcfunction(L, evbus_state_gc);
    lua_setfield(L, -2, "__gc");
    lua_pop(L, 1);

    (void)lua_newuserdatauv(L, sizeof(int), 0);
    luaL_setmetatable(L, SHS_MT_EVBUS_GC);
    lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_EVBUS_GC);
}

#include "script_api_core_event_bus.gen.h"

static int touch_alive(uint32_t id)
{
    const sh_script_engine *e = sh_script_api_engine();
    return e && e->resolve && e->resolve(id) != NULL;
}

void sh_script_event_bus_register(void)
{
    sh_script_touch_set_alive(touch_alive);
    if (g_registered) return;
    g_registered = 1;
    ensure_heads();
    sh_script_api_add_rows(k_api_core_event_bus, K_API_CORE_EVENT_BUS_COUNT);
    sh_script_api_add_opener(open_event_bus);
    sh_script_api_add_closer(time_watch_close);
    sh_script_api_add_closer(sh_script_event_bus_reset);
    sh_script_set_event_unhook(unhook_arg);
    sh_script_set_event_list(list_for_mod);
    (void)sh_script_handle_kind_ops(SH_API_KIND_VIEW, &k_view_ops);
}

/* ============================================================ engine side */
#ifndef SH_SCRIPT_PURE

#define EVMGR_VSLOT        0x90u
#define EV_FIND_VSLOT      0x10u
#define RESPONDS_TO_VSLOT  0x30u   /* idEventReceiver::RespondsTo(const idEventDef *) */
#define RESLIST_CLASS      0x10u   /* idResourceList: its class name */
#define RESLIST_NEXT       0x18u
#define RESLIST_ENTRIES    0x20u
#define RESLIST_COUNT      0x28u

typedef void *(*vfn0r_fn)(void *self);
typedef void *(*vfn_name_fn)(void *self, const char *name);
typedef unsigned char (*responds_fn)(const void *self, const void *def);
typedef unsigned char (*post_notice_fn)(void *receiver, const void *def, int n, ...);

static const void *g_res_head;
static const void *g_res_lock;

static void *read_ptr(const void *base, size_t off)
{
    void *p = NULL;
    if (!base) return NULL;
    __try { p = *(void *const *)((const uint8_t *)base + off); }
    __except (av_only(GetExceptionCode())) { p = NULL; }
    return p;
}

static void *vfn(const void *obj, size_t slot)
{
    void *vt = read_ptr(obj, 0);
    return vt ? read_ptr(vt, slot) : NULL;
}

static const void *eng_find_def(const char *name)
{
    void *declmgr = sh_typeinfo_get_declmgr();
    vfn0r_fn acc = (vfn0r_fn)vfn(declmgr, EVMGR_VSLOT);
    void *mgr = NULL, *def = NULL;
    vfn_name_fn find;
    if (!name || !name[0] || !acc) return NULL;
    __try { mgr = acc(declmgr); } __except (av_only(GetExceptionCode())) { mgr = NULL; }
    find = (vfn_name_fn)vfn(mgr, EV_FIND_VSLOT);
    if (!find) return NULL;
    __try { def = find(mgr, name); } __except (av_only(GetExceptionCode())) { def = NULL; }
    return def;
}

static int eng_resolve_event(const char *name, uint32_t *out_evnum, const char **out_canonical)
{
    const void *def = eng_find_def(name);
    uint32_t evnum = SH_EVBUS_MAX_EVENTS;
    const char *cname = NULL;
    if (!def) return 0;
    __try {
        evnum = *(const uint32_t *)((const uint8_t *)def + SH_EVDEF_NUM_OFF);
        cname = *(const char *const *)((const uint8_t *)def + SH_EVDEF_NAME_OFF);
    } __except (av_only(GetExceptionCode())) {
        return 0;
    }
    if (evnum >= SH_EVBUS_MAX_EVENTS) return 0;
    if (out_evnum) *out_evnum = evnum;
    if (out_canonical) *out_canonical = cname;
    return 1;
}

static const char *eng_decl_name(const void *decl)
{
    const char *name = NULL;
    if (!decl) return NULL;
    __try {
        name = *(const char *const *)((const uint8_t *)decl + RESOURCE_NAME);
        if (name && !name[0]) name = NULL;
    } __except (av_only(GetExceptionCode())) {
        name = NULL;
    }
    return name;
}

static const char *eng_object_class(const void *object)
{
    const void *const *vt = (const void *const *)read_ptr(object, 0);
    return vt && sh_rtti_classes() ? sh_rtti_class_of(vt) : NULL;
}

static int eng_class_is_a(const char *cls, const char *base)
{
    return sh_rtti_classes() && sh_rtti_is_a(cls, base);
}

static int eng_responds_to(const void *receiver, const void *def)
{
    responds_fn fn = (responds_fn)vfn(receiver, RESPONDS_TO_VSLOT);
    unsigned char yes = 0;
    if (!fn || !def) return 0;
    __try { yes = fn(receiver, def); } __except (av_only(GetExceptionCode())) { yes = 0; }
    return yes != 0;
}

/* A clip by name: the resource list whose class is idMD6Anim, walked under the resource lock (the loader's threads
 * add to it). */
static const void *eng_clip_find(const char *name)
{
    CRITICAL_SECTION *cs = NULL;
    const void *found = NULL;
    if (!name || !name[0] || !g_res_head) return NULL;
    if (g_res_lock) { __try { cs = *(CRITICAL_SECTION *const *)g_res_lock; } __except (av_only(GetExceptionCode())) { cs = NULL; } }
    if (cs) EnterCriticalSection(cs);
    __try {
        const uint8_t *l = *(const uint8_t *const *)g_res_head;
        int lists = 0;
        for (; l && lists < 4096 && !found; l = *(const uint8_t *const *)(l + RESLIST_NEXT), lists++) {
            const char *cls = *(const char *const *)(l + RESLIST_CLASS);
            const uint8_t *const *entries;
            int count, i;
            if (!cls || strcmp(cls, "idMD6Anim")) continue;
            entries = *(const uint8_t *const *const *)(l + RESLIST_ENTRIES);
            count = *(const int *)(l + RESLIST_COUNT);
            for (i = 0; entries && i < count && i < (1 << 22); i++) {
                const char *n = entries[i] ? *(const char *const *)(entries[i] + RESOURCE_NAME) : NULL;
                if (n && !_stricmp(n, name)) { found = entries[i]; break; }
            }
        }
    } __except (av_only(GetExceptionCode())) {
        found = NULL;
    }
    if (cs) LeaveCriticalSection(cs);
    return found;
}

static int eng_read(const void *addr, void *out, size_t n)
{
    if (!addr) return 0;
    __try { memcpy(out, addr, n); return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

/* The two sites' bodies. Each continues to the stock function through its site's original. */
static void *detour_process_event(void *self, void *retbuf, const void *ev, const void *args)
{
    sh_evbus_orig_fn orig = (sh_evbus_orig_fn)sh_hook_site_original(SH_API_SITE_CORE_PROCESS_EVENT, self);
    return sh_script_event_bus_intercept(self, retbuf, ev, args, orig);
}

static unsigned char detour_post_notice(void *receiver, const void *def, int n, ...)
{
    post_notice_fn orig = (post_notice_fn)sh_hook_site_original(SH_API_SITE_CORE_POST_NOTICE, receiver);
    const sh_evbus_arg *a[SH_EVBUS_MAX_ARGS];
    va_list ap;
    int i, m = n < 0 ? 0 : n > SH_EVBUS_MAX_ARGS ? SH_EVBUS_MAX_ARGS : n;
    memset((void *)a, 0, sizeof a);
    va_start(ap, n);
    for (i = 0; i < m; i++) a[i] = va_arg(ap, const sh_evbus_arg *);
    va_end(ap);
    if (g_evbus_any) sh_script_event_bus_notice(receiver, def, m, a);
    /* PostNotice reads n pointers and copies at most eight: every one it can read is forwarded */
    return orig(receiver, def, n, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
}

static int eng_ensure_hook(void)
{
    return sh_hook_site_place_with(SH_API_SITE_CORE_PROCESS_EVENT, (void *)detour_process_event);
}

static int eng_ensure_notices(void)
{
    return sh_hook_site_place_with(SH_API_SITE_CORE_POST_NOTICE, (void *)detour_post_notice);
}

static const sh_script_event_bus_ops k_eng_ops = {
    eng_resolve_event, eng_decl_name, eng_ensure_hook, eng_ensure_notices, eng_find_def, eng_object_class,
    eng_class_is_a, eng_responds_to, eng_clip_find, eng_read
};

int sh_script_event_bus_install(const uint8_t *module_base)
{
    if (!module_base) return 0;
    if (!sh_rtti_build(module_base, (uintptr_t)module_base)) return 0;
    g_res_head = (const void *)glb_resolve(module_base, "decl_resource_head", NULL);
    g_res_lock = (const void *)glb_resolve(module_base, "resource_lock", NULL);
    sh_script_event_bus_set_ops(&k_eng_ops);
    sh_script_event_bus_register();
    backend_log(sh_sig_available(SH_SIG_ProcessEventArgPtr)
                ? "SCRIPTS: the engine event bus (on.event) resolved"
                : "SCRIPTS: ProcessEventArgPtr not found; on.event will be unavailable");
    return sh_sig_available(SH_SIG_ProcessEventArgPtr);
}

#endif /* SH_SCRIPT_PURE */
