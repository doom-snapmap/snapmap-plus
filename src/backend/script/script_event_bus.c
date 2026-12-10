/* script_event_bus.c -- Universal O(1) Event Receive Bus (on.event).
 * Pure half builds standalone under SH_SCRIPT_PURE; engine half binds
 * idClass::ProcessEventArgPtr (VK 0x140B47250 / GL 0x140B46840) lazily on
 * the first on.event registration. */
#include <windows.h>
#include <intrin.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script_event_bus.h"
#include "script_api_common.h"
#include "script_runtime.h"

#ifndef SH_SCRIPT_PURE
#include "../backend_log.h"
#include "../hook.h"
#include "../typeinfo.h"
#include "script_api_reflect.h"
#endif

/* Compile-time ABI checks for DOOM 2016 idEventArg and idEventDef layouts. */
typedef char sh_evbus_check_arg_sz[sizeof(sh_evbus_arg) == SH_ENG_EVENT_ARG_SIZE ? 1 : -1];
typedef char sh_evbus_check_def_fmt[offsetof(sh_evbus_def, format_spec) == SH_EVDEF_FORMAT_OFF ? 1 : -1];
typedef char sh_evbus_check_def_nargs[offsetof(sh_evbus_def, numargs) == SH_EVDEF_NUMARGS_OFF ? 1 : -1];
typedef char sh_evbus_check_def_num[offsetof(sh_evbus_def, eventnum) == SH_EVDEF_NUM_OFF ? 1 : -1];

#define SHS_REG_EVBUS    "snapmap-plus.evbus"
#define SHS_REG_EVBUS_GC "snapmap-plus.evbus_gc"
#define SHS_MT_EVHOOK    "event_hook"
#define SHS_MT_EVBUS_GC  "snapmap-plus.evbus_gc_mt"

enum {
    EV_TARGET_ANY    = 0,
    EV_TARGET_ENTITY = 1,
    EV_TARGET_NAME   = 2
};

typedef struct evbus_entry {
    uint32_t         id;            /* 0 = free slot */
    uint32_t         evnum;         /* 0 .. SH_EVBUS_MAX_EVENTS - 1 */
    int              target_kind;
    sh_script_handle target_handle; /* EV_TARGET_ENTITY */
    uint32_t         target_sid;    /* EV_TARGET_ENTITY */
    char            *target_name;   /* EV_TARGET_NAME (malloc'd) */
    lua_State       *L;
    int32_t          next;          /* next index in g_ev_head[evnum] list, or -1 */
} evbus_entry;

typedef struct evhook_ud {
    uint32_t id;
} evhook_ud;

typedef struct evbus_active_frame {
    const void *self;
    uint32_t    evnum;
} evbus_active_frame;

/* Hot O(1) fast-path state: zero locks, zero allocations on unfiltered calls. */
static volatile LONG g_evbus_any = 0;
static uint8_t       g_evbus_mask[SH_EVBUS_MASK_BYTES];
static uint16_t      g_evbus_evcount[SH_EVBUS_MAX_EVENTS];

/* Cold per-event listener table (mutated & read on the owning script thread). */
static int32_t      g_ev_head[SH_EVBUS_MAX_EVENTS];
static int          g_ev_heads_init = 0;
static evbus_entry *g_entries = NULL;
static int          g_nentries = 0;
static int          g_centries = 0;
static uint32_t     g_next_id = 1;

static sh_script_event_bus_ops g_ops;
static int g_have_ops = 0;
static int g_registered = 0;

static __declspec(thread) evbus_active_frame t_stack[SH_EVBUS_MAX_DEPTH];
static __declspec(thread) int                t_depth = 0;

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

static int find_entry_by_id(uint32_t id)
{
    int i;
    if (!id) return -1;
    for (i = 0; i < g_nentries; i++)
        if (g_entries[i].id == id) return i;
    return -1;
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

    /* Unlink from per-evnum list */
    pp = &g_ev_head[evnum];
    while (*pp >= 0) {
        if (*pp == idx) {
            *pp = e->next;
            break;
        }
        pp = &g_entries[*pp].next;
    }

    free(e->target_name);
    memset(e, 0, sizeof *e);
    e->next = -1;

    if (g_evbus_evcount[evnum] > 0) {
        g_evbus_evcount[evnum]--;
        if (g_evbus_evcount[evnum] == 0) {
            g_evbus_mask[evnum >> 3] &= (uint8_t)~(1u << (evnum & 7));
        }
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

static void remove_by_id(uint32_t id, int clear_lua_ref)
{
    int idx = find_entry_by_id(id);
    if (idx >= 0) remove_slot(idx, clear_lua_ref);
}

/* Remove every listener owned by `L` (called from L's __gc sentinel during lua_close). */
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
    for (i = 0; i < g_nentries; i++) free(g_entries[i].target_name);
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

/* ---- safe memory reads (SEH-guarded in live engine build) --------------- */

#ifndef SH_SCRIPT_PURE
static int av_only(DWORD code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}
#endif

static int safe_copy(const void *src, void *dst, size_t n)
{
    if (!src || !dst || !n) return 0;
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

/* Verify that `obj` is actually an idEntity (and not a non-entity idClass component
 * whose +0x08 happens to resemble an entity number) by round-tripping spawn_id -> resolve. */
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

/* ---- Lua argument decoding & dispatch job ------------------------------ */

typedef struct evbus_decoded {
    void        *entity;        /* verified idEntity* or NULL */
    char         ev_name[128];
    char         format[32];
    int          numargs;
    sh_evbus_arg args[SH_SCRIPT_EVENT_ARGS];
} evbus_decoded;

typedef struct evbus_job_ctx {
    uint32_t             listener_id;
    const evbus_decoded *ev;
    int                  suppress;
} evbus_job_ctx;

static void push_decoded_arg(lua_State *L, const sh_script_engine *eng, const sh_evbus_arg *a, char fmt_ch)
{
    char t = a->type;
    if (!t) { lua_pushnil(L); return; }
    switch (t) {
    case 'i': {
        int32_t v = 0;
        memcpy(&v, &a->value, 4);
        if (fmt_ch == 'b') lua_pushboolean(L, v != 0);
        else lua_pushinteger(L, (lua_Integer)v);
        break;
    }
    case 'b': {
        int32_t v = 0;
        memcpy(&v, &a->value, 4);
        lua_pushboolean(L, v != 0);
        break;
    }
    case 'f': {
        float f = 0.0f;
        memcpy(&f, &a->value, 4);
        lua_pushnumber(L, (lua_Number)f);
        break;
    }
    case 'v': {
        float v[3] = { 0, 0, 0 };
        memcpy(v, &a->value, 3 * sizeof(float));
        sh_script_api_push_vec(L, v);
        break;
    }
    case 'a': {
        float v[3] = { 0, 0, 0 };
        memcpy(v, &a->value, 3 * sizeof(float));
        lua_createtable(L, 0, 3);
        lua_pushnumber(L, (lua_Number)v[0]); lua_setfield(L, -2, "pitch");
        lua_pushnumber(L, (lua_Number)v[1]); lua_setfield(L, -2, "yaw");
        lua_pushnumber(L, (lua_Number)v[2]); lua_setfield(L, -2, "roll");
        break;
    }
    case 'c': {
        float c[4] = { 0, 0, 0, 1 };
        memcpy(c, &a->value, 4 * sizeof(float));
        lua_createtable(L, 0, 4);
        lua_pushnumber(L, (lua_Number)c[0]); lua_setfield(L, -2, "r");
        lua_pushnumber(L, (lua_Number)c[1]); lua_setfield(L, -2, "g");
        lua_pushnumber(L, (lua_Number)c[2]); lua_setfield(L, -2, "b");
        lua_pushnumber(L, (lua_Number)c[3]); lua_setfield(L, -2, "a");
        break;
    }
    case 's': case '1': case '2': {
        const char *ptr = (const char *)(uintptr_t)a->value;
        char buf[512];
        if (ptr && safe_read_cstr(ptr, buf, sizeof buf)) lua_pushstring(L, buf);
        else lua_pushnil(L);
        break;
    }
    case 'e': {
        uint32_t sid = SH_SCRIPT_SPAWN_ID_NONE;
        void *ent = NULL;
        memcpy(&sid, &a->value, 4);
        if (sid != SH_SCRIPT_SPAWN_ID_NONE && sid != SH_SCRIPT_SPAWN_ID_WORLD && eng && eng->resolve)
            ent = eng->resolve(sid);
        sh_script_api_push_engine_entity(L, ent);
        break;
    }
    case 'r': {
        void *ptr = (void *)(uintptr_t)a->value;
        void *ent = verify_entity(eng, ptr, NULL);
        sh_script_api_push_engine_entity(L, ent);
        break;
    }
    case 'd': {
        const void *decl = (const void *)(uintptr_t)a->value;
        const char *dn = (decl && g_have_ops && g_ops.decl_name) ? g_ops.decl_name(decl) : NULL;
        if (dn) lua_pushstring(L, dn);
        else lua_pushnil(L);
        break;
    }
    default:
        /* '4' (anim sender), '7' (engine-internal), etc.: safe nil */
        lua_pushnil(L);
        break;
    }
}

static int evbus_dispatch_job(lua_State *L)
{
    evbus_job_ctx *ctx = (evbus_job_ctx *)lua_touserdata(L, 1);
    const evbus_decoded *ev = ctx->ev;
    const sh_script_engine *eng = sh_script_api_engine();
    size_t fmt_len = strlen(ev->format);
    int i;

    if (lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_EVBUS) != LUA_TTABLE) {
        lua_pop(L, 1);
        return 0;
    }
    if (lua_rawgeti(L, -1, (lua_Integer)ctx->listener_id) != LUA_TFUNCTION) {
        lua_pop(L, 2);
        return 0;
    }
    lua_remove(L, -2); /* drop registry table, keep fn on top */

    /* Arg 1: entity or nil */
    if (ev->entity) sh_script_api_push_engine_entity(L, ev->entity);
    else lua_pushnil(L);

    /* Arg 2: 1-based decoded args table */
    lua_createtable(L, ev->numargs, 0);
    for (i = 0; i < ev->numargs; i++) {
        char fmt_ch = ((size_t)i < fmt_len) ? ev->format[i] : 0;
        push_decoded_arg(L, eng, &ev->args[i], fmt_ch);
        lua_rawseti(L, -2, (lua_Integer)(i + 1));
    }

    /* Arg 3: canonical event_name */
    lua_pushstring(L, ev->ev_name);

    lua_call(L, 3, 1);
    if (lua_type(L, -1) == LUA_TBOOLEAN && !lua_toboolean(L, -1))
        ctx->suppress = 1;
    lua_pop(L, 1);
    return 0;
}

static void decode_event(const void *ev, const void *args, void *verified_ent, evbus_decoded *out)
{
    const char *name_ptr = NULL;
    const char *fmt_ptr = NULL;
    int32_t numargs = 0;
    memset(out, 0, sizeof *out);
    out->entity = verified_ent;

    if (ev) {
        (void)safe_copy((const uint8_t *)ev + SH_EVDEF_NAME_OFF, &name_ptr, sizeof name_ptr);
        (void)safe_copy((const uint8_t *)ev + SH_EVDEF_FORMAT_OFF, &fmt_ptr, sizeof fmt_ptr);
        (void)safe_copy((const uint8_t *)ev + SH_EVDEF_NUMARGS_OFF, &numargs, sizeof numargs);
    }
    if (name_ptr) (void)safe_read_cstr(name_ptr, out->ev_name, sizeof out->ev_name);
    if (fmt_ptr)  (void)safe_read_cstr(fmt_ptr, out->format, sizeof out->format);
    if (numargs < 0) numargs = 0;
    if (numargs > SH_SCRIPT_EVENT_ARGS) numargs = SH_SCRIPT_EVENT_ARGS;
    if (numargs > 0 && args) {
        if (safe_copy(args, out->args, (size_t)numargs * sizeof(sh_evbus_arg)))
            out->numargs = numargs;
    }
}

int sh_script_event_bus_dispatch(void *self, uint32_t evnum, const void *ev, const void *args)
{
    const sh_script_engine *eng;
    uint32_t owner_tid;
    uint32_t self_sid = SH_SCRIPT_SPAWN_ID_NONE;
    void *verified_ent = NULL;
    int entity_checked = 0;
    int meta_checked = 0;
    const char *ent_cls = NULL;
    char ent_def[160] = { 0 };
    uint32_t matched_stack[64];
    uint32_t *matched = matched_stack;
    int nmatched = 0, cmatched = 64;
    int32_t idx;
    int i, suppress = 0;
    evbus_decoded decoded;

    if (evnum >= SH_EVBUS_MAX_EVENTS) return 1;
    if (!g_ev_heads_init) return 1;

    /* Main-thread safety: never touch Lua from background engine worker threads. */
    owner_tid = sh_script_owner_thread();
    if (!owner_tid || GetCurrentThreadId() != owner_tid) return 1;

    /* Re-entrancy guard: bound depth and break same-(self, evnum) cycles. */
    if (t_depth >= SH_EVBUS_MAX_DEPTH) return 1;
    for (i = 0; i < t_depth; i++) {
        if (t_stack[i].self == self && t_stack[i].evnum == evnum)
            return 1;
    }

    eng = sh_script_api_engine();

    /* Collect matching listener IDs in registration order before entering Lua. */
    idx = g_ev_head[evnum];
    while (idx >= 0) {
        evbus_entry *e = &g_entries[idx];
        int32_t next_idx = e->next;
        int hit = 0;

        if (e->target_kind == EV_TARGET_ANY) {
            hit = 1;
        } else {
            if (!entity_checked) {
                verified_ent = verify_entity(eng, self, &self_sid);
                entity_checked = 1;
            }
            if (e->target_kind == EV_TARGET_ENTITY) {
                if (!sh_script_handle_known(e->target_handle)) {
                    /* Target entity left the map: auto-GC this listener. */
                    remove_slot(idx, 0);
                    idx = next_idx;
                    continue;
                }
                if (verified_ent && self_sid == e->target_sid) hit = 1;
            } else if (e->target_kind == EV_TARGET_NAME && verified_ent && e->target_name) {
                if (!meta_checked) {
                    if (eng && eng->class_name) ent_cls = eng->class_name(verified_ent);
                    if (eng && eng->def_name) (void)eng->def_name(verified_ent, ent_def, sizeof ent_def);
                    meta_checked = 1;
                }
                if (ent_cls && _stricmp(ent_cls, e->target_name) == 0) {
                    hit = 1;
                } else if (eng && eng->is_class && eng->is_class(verified_ent, e->target_name) > 0) {
                    hit = 1;
                } else if (ent_def[0] && _stricmp(ent_def, e->target_name) == 0) {
                    hit = 1;
                }
            }
        }

        if (hit) {
            if (nmatched == cmatched) {
                int ncap = cmatched * 2;
                uint32_t *grown = (uint32_t *)malloc((size_t)ncap * sizeof *grown);
                if (!grown) break;
                memcpy(grown, matched, (size_t)nmatched * sizeof *grown);
                if (matched != matched_stack) free(matched);
                matched = grown;
                cmatched = ncap;
            }
            matched[nmatched++] = e->id;
        }
        idx = next_idx;
    }

    if (nmatched == 0) {
        if (matched != matched_stack) free(matched);
        return 1;
    }

    if (!entity_checked) {
        verified_ent = verify_entity(eng, self, &self_sid);
        entity_checked = 1;
    }
    decode_event(ev, args, verified_ent, &decoded);

    t_stack[t_depth].self = self;
    t_stack[t_depth].evnum = evnum;
    t_depth++;

    for (i = 0; i < nmatched && !suppress; i++) {
        int slot = find_entry_by_id(matched[i]);
        evbus_job_ctx jctx;
        if (slot < 0) continue; /* removed by an earlier handler or mod stop */
        jctx.listener_id = matched[i];
        jctx.ev = &decoded;
        jctx.suppress = 0;
        (void)sh_script_call_on_state(g_entries[slot].L, evbus_dispatch_job, &jctx);
        if (jctx.suppress) suppress = 1;
    }

    t_depth--;
    if (matched != matched_stack) free(matched);
    return !suppress;
}

void *sh_script_event_bus_intercept(void *self, void *retbuf, const void *ev, const void *args,
                                    sh_evbus_orig_fn orig)
{
    uint32_t evnum;
    if (!g_evbus_any)
        return orig ? orig(self, retbuf, ev, args) : retbuf;
    if (!ev)
        return orig ? orig(self, retbuf, ev, args) : retbuf;
    evnum = *(const uint32_t *)((const uint8_t *)ev + SH_EVDEF_NUM_OFF);
    if (evnum >= SH_EVBUS_MAX_EVENTS || !(g_evbus_mask[evnum >> 3] & (uint8_t)(1u << (evnum & 7))))
        return orig ? orig(self, retbuf, ev, args) : retbuf;
    if (!sh_script_event_bus_dispatch(self, evnum, ev, args)) {
        if (retbuf) memset(retbuf, 0, SH_ENG_EVENT_ARG_SIZE);
        return retbuf;
    }
    return orig ? orig(self, retbuf, ev, args) : retbuf;
}

/* ---- Lua API: on.event, handle:remove(), on.unhook --------------------- */

static int evbus_state_gc(lua_State *L)
{
    remove_all_for_state(L);
    return 0;
}

static int evhook_tostring(lua_State *L)
{
    evhook_ud *u = (evhook_ud *)luaL_testudata(L, 1, SHS_MT_EVHOOK);
    if (u && find_entry_by_id(u->id) >= 0)
        lua_pushfstring(L, "event_hook(%u)", (unsigned)u->id);
    else
        lua_pushstring(L, "event_hook (removed)");
    return 1;
}

static int unhook_arg(lua_State *L, int idx)
{
    evhook_ud *u = (evhook_ud *)luaL_testudata(L, idx, SHS_MT_EVHOOK);
    if (!u) return 0;
    if (u->id) {
        remove_by_id(u->id, 1);
        u->id = 0;
    }
    return 1;
}

static int l_event_hook_remove(lua_State *L)
{
    evhook_ud *u = (evhook_ud *)luaL_testudata(L, 1, SHS_MT_EVHOOK);
    if (!u) sh_script_refuse(L, "\"remove\" is a call on an event_hook returned by on.event");
    if (u->id) {
        remove_by_id(u->id, 1);
        u->id = 0;
    }
    return 0;
}

/* on.event(target_or_nil, event_name, fn) -> event_hook */
static int l_on_event(lua_State *L)
{
    int target_kind = EV_TARGET_ANY;
    sh_script_handle target_handle = 0;
    uint32_t target_sid = SH_SCRIPT_SPAWN_ID_NONE;
    const char *target_str = NULL;
    const char *ev_name;
    size_t ev_len = 0;
    uint32_t evnum = 0;
    const char *canonical = NULL;
    int slot;
    uint32_t id;
    evbus_entry *e;
    evhook_ud *u;
    int32_t *pp;
    lua_State *main_L;

    if (sh_script_realm() == SH_API_REALM_CLIENT) {
        u = (evhook_ud *)lua_newuserdatauv(L, sizeof *u, 0);
        u->id = 0;
        luaL_setmetatable(L, SHS_MT_EVHOOK);
        return 1;
    }

    /* Arg 1: target (nil | Entity | string) */
    if (lua_isnil(L, 1)) {
        target_kind = EV_TARGET_ANY;
    } else if (luaL_testudata(L, 1, "entity")) {
        void *ent = sh_script_api_entity(L, 1, "on.event", &target_handle);
        const sh_script_engine *eng = sh_script_api_engine();
        if (!ent || !target_handle)
            return sh_script_refuse(L, "\"on.event\" was given an entity that is no longer in the map");
        target_sid = (eng && eng->spawn_id) ? eng->spawn_id(ent) : SH_SCRIPT_SPAWN_ID_NONE;
        if (target_sid == SH_SCRIPT_SPAWN_ID_NONE)
            return sh_script_refuse(L, "\"on.event\" could not read the target entity's spawn id");
        target_kind = EV_TARGET_ENTITY;
    } else if (lua_type(L, 1) == LUA_TSTRING) {
        size_t n = 0;
        target_str = lua_tolstring(L, 1, &n);
        if (!target_str || !n)
            return sh_script_refuse(L, "\"on.event\" needs a non-empty class or entityDef name when targeting by string");
        target_kind = EV_TARGET_NAME;
    } else {
        return sh_script_refuse(L, "\"on.event\" needs nil, an entity, or a class/entityDef name as its first value, got %s",
                                lua_isnone(L, 1) ? "nothing" : luaL_typename(L, 1));
    }

    /* Arg 2: event_name */
    if (lua_type(L, 2) != LUA_TSTRING)
        return sh_script_refuse(L, "\"on.event\" needs the engine event's name as its second value, got %s",
                                lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
    ev_name = lua_tolstring(L, 2, &ev_len);
    if (!ev_name || !ev_len)
        return sh_script_refuse(L, "\"on.event\" needs a non-empty engine event name");

    /* Arg 3: fn */
    if (lua_type(L, 3) != LUA_TFUNCTION)
        return sh_script_refuse(L, "\"on.event\" needs a function as its third value, got %s",
                                lua_isnoneornil(L, 3) ? "nothing" : luaL_typename(L, 3));

    /* Resolve event_name -> evnum immediately; fail loudly if unknown or unavailable */
    if (!g_have_ops || !g_ops.resolve_event)
        return sh_script_refuse(L, "\"on.event\" is unavailable: the game's event registry could not be reached in this session");
    if (!g_ops.resolve_event(ev_name, &evnum, &canonical) || evnum >= SH_EVBUS_MAX_EVENTS)
        return sh_script_refuse(L, "\"on.event\" found no engine event named %s in the game", ev_name);
    if (g_ops.ensure_hook && !g_ops.ensure_hook())
        return sh_script_refuse(L, "\"on.event\" is unavailable: the engine event hook could not be installed in this session");

    ensure_heads();
    slot = alloc_slot();
    if (slot < 0) return luaL_error(L, "not enough memory");

    id = g_next_id++;
    if (!id) id = g_next_id++;

    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
    main_L = lua_tothread(L, -1);
    lua_pop(L, 1);
    if (!main_L) main_L = L;

    e = &g_entries[slot];
    memset(e, 0, sizeof *e);
    e->id = id;
    e->evnum = evnum;
    e->target_kind = target_kind;
    e->target_handle = target_handle;
    e->target_sid = target_sid;
    e->L = main_L;
    e->next = -1;
    if (target_kind == EV_TARGET_NAME) {
        e->target_name = _strdup(target_str);
        if (!e->target_name) {
            e->id = 0;
            return luaL_error(L, "not enough memory");
        }
    }

    /* Store callback closure in L's registry keyed by id */
    if (lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_EVBUS) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_EVBUS);
    }
    lua_pushvalue(L, 3);
    lua_rawseti(L, -2, (lua_Integer)id);
    lua_pop(L, 1);

    /* Append to tail of per-evnum list for deterministic registration order */
    pp = &g_ev_head[evnum];
    while (*pp >= 0) pp = &g_entries[*pp].next;
    *pp = slot;

    /* Arm O(1) bitmask and global active count (release barrier before exposing) */
    g_evbus_evcount[evnum]++;
    g_evbus_mask[evnum >> 3] |= (uint8_t)(1u << (evnum & 7));
    _WriteBarrier();
    InterlockedIncrement(&g_evbus_any);

    /* Return event_hook handle */
    u = (evhook_ud *)lua_newuserdatauv(L, sizeof *u, 0);
    u->id = id;
    luaL_setmetatable(L, SHS_MT_EVHOOK);
    return 1;
}

static void open_event_bus(lua_State *L)
{
    /* event_hook handle metatable */
    luaL_newmetatable(L, SHS_MT_EVHOOK);
    lua_newtable(L);
    sh_script_api_fill(L, SH_API_NS_EVENT_HOOK);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, evhook_tostring);
    lua_setfield(L, -2, "__tostring");
    lua_pushstring(L, SHS_MT_EVHOOK);
    lua_setfield(L, -2, "__metatable");
    lua_pop(L, 1);

    /* Registry table holding active handler closures for this state */
    lua_newtable(L);
    lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_EVBUS);

    /* Per-state __gc sentinel so stopping one mod cleans up its listeners immediately */
    luaL_newmetatable(L, SHS_MT_EVBUS_GC);
    lua_pushcfunction(L, evbus_state_gc);
    lua_setfield(L, -2, "__gc");
    lua_pop(L, 1);

    (void)lua_newuserdatauv(L, sizeof(int), 0);
    luaL_setmetatable(L, SHS_MT_EVBUS_GC);
    lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_EVBUS_GC);
}

#include "script_api_core_event_bus.gen.h"

void sh_script_event_bus_register(void)
{
    if (g_registered) return;
    g_registered = 1;
    ensure_heads();
    sh_script_api_add_rows(k_api_core_event_bus, K_API_CORE_EVENT_BUS_COUNT);
    sh_script_api_add_opener(open_event_bus);
    sh_script_api_add_closer(sh_script_event_bus_reset);
    sh_script_set_event_unhook(unhook_arg);
}

/* ============================================================ engine side */
#ifndef SH_SCRIPT_PURE

#define EVMGR_VSLOT    0x90u
#define EV_FIND_VSLOT  0x10u
#define DECL_NAME_OFF  0x08u

typedef void *(*vfn0r_fn)(void *self);
typedef void *(*vfn_name_fn)(void *self, const char *name);

static sh_evbus_orig_fn g_fn_process = NULL;
static void            *g_tramp_process = NULL;
static int              g_process_hooked = 0;
static int              g_process_failed = 0;

static void *read_ptr(const void *base, size_t off)
{
    void *p = NULL;
    if (!base) return NULL;
    __try { p = *(void *const *)((const uint8_t *)base + off); }
    __except (av_only(GetExceptionCode())) { p = NULL; }
    return p;
}

static void *vfn(void *obj, size_t slot)
{
    void *vt = read_ptr(obj, 0);
    return vt ? read_ptr(vt, slot) : NULL;
}

static int eng_resolve_event(const char *name, uint32_t *out_evnum, const char **out_canonical)
{
    void *declmgr = sh_typeinfo_get_declmgr();
    vfn0r_fn acc = (vfn0r_fn)vfn(declmgr, EVMGR_VSLOT);
    void *mgr = NULL, *def = NULL;
    vfn_name_fn find;
    uint32_t evnum = SH_EVBUS_MAX_EVENTS;
    const char *cname = NULL;
    if (!name || !name[0] || !acc) return 0;
    __try { mgr = acc(declmgr); } __except (av_only(GetExceptionCode())) { mgr = NULL; }
    find = (vfn_name_fn)vfn(mgr, EV_FIND_VSLOT);
    if (!find) return 0;
    __try { def = find(mgr, name); } __except (av_only(GetExceptionCode())) { def = NULL; }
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
        name = *(const char *const *)((const uint8_t *)decl + DECL_NAME_OFF);
        if (name && !name[0]) name = NULL;
    } __except (av_only(GetExceptionCode())) {
        name = NULL;
    }
    return name;
}

/* Detour on canonical idClass::ProcessEventArgPtr (VK 0x140B47250 / GL 0x140B46840). */
static void *detour_process_event_arg_ptr(void *self, void *retbuf, const void *ev, const void *args)
{
    sh_evbus_orig_fn orig = (sh_evbus_orig_fn)g_tramp_process;
    uint32_t evnum;
    if (!g_evbus_any)
        return orig(self, retbuf, ev, args);
    if (!ev)
        return orig(self, retbuf, ev, args);
    evnum = *(const uint32_t *)((const uint8_t *)ev + SH_EVDEF_NUM_OFF);
    if (evnum >= SH_EVBUS_MAX_EVENTS || !(g_evbus_mask[evnum >> 3] & (uint8_t)(1u << (evnum & 7))))
        return orig(self, retbuf, ev, args);
    if (!sh_script_event_bus_dispatch(self, evnum, ev, args)) {
        if (retbuf) memset(retbuf, 0, SH_ENG_EVENT_ARG_SIZE);
        return retbuf;
    }
    return orig(self, retbuf, ev, args);
}

static int eng_ensure_hook(void)
{
    void *tramp;
    char line[256];
    if (g_process_hooked) return 1;
    if (g_process_failed || !g_fn_process) return 0;
    tramp = hook_prepare((void *)g_fn_process, (void *)detour_process_event_arg_ptr, SH_EVBUS_PROCESS_STOLEN);
    if (!tramp) {
        g_process_failed = 1;
        _snprintf_s(line, sizeof line, _TRUNCATE,
                    "SCRIPTS: on.event unavailable: ProcessEventArgPtr detour prepare failed (%s)",
                    hook_last_failure());
        backend_log(line);
        return 0;
    }
    g_tramp_process = tramp;
    _WriteBarrier();
    if (hook_commit(tramp) != B2_PATCH_OK) {
        g_tramp_process = NULL;
        g_process_failed = 1;
        _snprintf_s(line, sizeof line, _TRUNCATE,
                    "SCRIPTS: on.event unavailable: ProcessEventArgPtr detour commit failed (%s)",
                    hook_last_failure());
        backend_log(line);
        return 0;
    }
    g_process_hooked = 1;
    _snprintf_s(line, sizeof line, _TRUNCATE,
                "SCRIPTS: universal event receive bus (on.event) hooked at %p", (void *)g_fn_process);
    backend_log(line);
    return 1;
}

static const sh_script_event_bus_ops k_eng_ops = {
    eng_resolve_event,
    eng_decl_name,
    eng_ensure_hook
};

int sh_script_event_bus_install(const uint8_t *module_base)
{
    sig_result r;
    if (!module_base) return 0;
    if (sig_resolve_one(module_base, &SH_EVENT_BUS_SIGNATURES[SH_EVBUS_SIG_PROCESS_EVENT_ARG_PTR], &r) == SIG_OK && r.addr) {
        g_fn_process = (sh_evbus_orig_fn)r.addr;
        sh_script_event_bus_set_ops(&k_eng_ops);
        sh_script_event_bus_register();
        backend_log("SCRIPTS: universal event receive bus (on.event) resolved");
        return 1;
    }
    sh_script_event_bus_register();
    backend_log("SCRIPTS: ProcessEventArgPtr not found; on.event will be unavailable");
    return 0;
}

#endif /* SH_SCRIPT_PURE */
