/* episode_transition.c -- see episode_transition.h. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "episode_transition.h"
#include "script/script_internal.h"
#include "script/script_store.h"

static SRWLOCK             g_ep_lock = SRWLOCK_INIT;
static sh_episode_handoff  g_handoff;
static char                g_workspace[SH_EPISODE_MAP_MAX];
static sh_episode_flush_fn g_flush_fn;
static volatile LONG       g_flush_calls;
static int                 g_ep_registered;

static void ep_err(char *out, size_t cap, const char *msg)
{
    if (!out || !cap) return;
    strncpy_s(out, cap, msg ? msg : "invalid episode transition", _TRUNCATE);
}

static int ep_ident_ok(const char *s, size_t max_len, int allow_empty)
{
    size_t i, n;
    if (!s || !s[0]) return allow_empty ? 1 : 0;
    n = strlen(s);
    if (n >= max_len) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-' || c == '.' || c == ':'))
            return 0;
    }
    if (strstr(s, "..") != NULL) return 0;
    return 1;
}

/* A map target is optional: either a Workshop reference ("ws:<id>" / item id) or a relative
 * chapter path inside the Episode workspace ("chapters/ch02.rawmap"). Host paths and ".." are refused. */
static int ep_map_target_ok(const char *s)
{
    size_t i, n;
    if (!s || !s[0]) return 1;
    n = strlen(s);
    if (n >= SH_EPISODE_MAP_MAX) return 0;
    if (s[0] == '/' || s[0] == '\\' || strstr(s, "..") != NULL) return 0;
    if (n >= 2 && s[1] == ':') return 0; /* drive letter refused */
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7F || strchr("*?\"<>|", c) != NULL) return 0;
    }
    return 1;
}

static int ep_salt_matches(const char *want, const char *have)
{
    if (!want || !want[0]) return 1;
    return have && _stricmp(want, have) == 0;
}

void sh_episode_transition_set_flush(sh_episode_flush_fn fn)
{
    AcquireSRWLockExclusive(&g_ep_lock);
    g_flush_fn = fn;
    ReleaseSRWLockExclusive(&g_ep_lock);
}

unsigned sh_episode_transition_flush_count(void)
{
    return (unsigned)InterlockedCompareExchange(&g_flush_calls, 0, 0);
}

int sh_episode_transition_set_workspace(const char *workspace_dir_utf8)
{
    size_t n;
    AcquireSRWLockExclusive(&g_ep_lock);
    if (!workspace_dir_utf8 || !workspace_dir_utf8[0]) {
        g_workspace[0] = 0;
        ReleaseSRWLockExclusive(&g_ep_lock);
        return 1;
    }
    n = strlen(workspace_dir_utf8);
    if (n >= sizeof g_workspace) {
        ReleaseSRWLockExclusive(&g_ep_lock);
        return 0;
    }
    memcpy(g_workspace, workspace_dir_utf8, n + 1);
    while (n > 3 && (g_workspace[n - 1] == '\\' || g_workspace[n - 1] == '/'))
        g_workspace[--n] = 0;
    ReleaseSRWLockExclusive(&g_ep_lock);
    return 1;
}

int sh_episode_transition_stage(const char *salt, const char *episode_id, const char *target_chapter_id,
                                const char *spawn_tag, int save_slot, const char *map_target,
                                int checkpoint, char *err_out, size_t err_cap)
{
    sh_episode_flush_fn flush_cb;
    if (err_out && err_cap) err_out[0] = 0;
    if (!ep_ident_ok(target_chapter_id, SH_EPISODE_CHAPTER_MAX, 0)) {
        ep_err(err_out, err_cap, "campaign.transition needs a valid target chapter_id");
        return 0;
    }
    if (!ep_ident_ok(episode_id, SH_EPISODE_ID_MAX, 1)) {
        ep_err(err_out, err_cap, "campaign.transition received an invalid episode_id");
        return 0;
    }
    if (!ep_ident_ok(spawn_tag, SH_EPISODE_SPAWN_MAX, 1)) {
        ep_err(err_out, err_cap, "campaign.transition received an invalid spawn tag");
        return 0;
    }
    if (save_slot == 0) save_slot = 1;
    if (save_slot < SH_EPISODE_SLOT_MIN || save_slot > SH_EPISODE_SLOT_MAX) {
        ep_err(err_out, err_cap, "campaign.transition save_slot must be 1, 2, or 3");
        return 0;
    }
    if (!ep_map_target_ok(map_target)) {
        ep_err(err_out, err_cap, "campaign.transition map path must be a relative workspace path without '..'");
        return 0;
    }

    AcquireSRWLockShared(&g_ep_lock);
    flush_cb = g_flush_fn;
    ReleaseSRWLockShared(&g_ep_lock);

    /* Flush dirty mod/map/player stores synchronously before staging the chapter handoff. */
    InterlockedIncrement(&g_flush_calls);
    if (flush_cb) {
        (void)flush_cb(5000);
    } else {
        (void)sh_script_store_flush(5000);
    }

    AcquireSRWLockExclusive(&g_ep_lock);
    memset(&g_handoff, 0, sizeof g_handoff);
    g_handoff.active = 1;
    g_handoff.spawn_pending = 1;
    g_handoff.save_slot = save_slot;
    g_handoff.checkpoint = checkpoint ? 1 : 0;
    strncpy_s(g_handoff.salt, sizeof g_handoff.salt, salt ? salt : "", _TRUNCATE);
    strncpy_s(g_handoff.episode_id, sizeof g_handoff.episode_id, episode_id ? episode_id : "", _TRUNCATE);
    strncpy_s(g_handoff.target_chapter_id, sizeof g_handoff.target_chapter_id, target_chapter_id, _TRUNCATE);
    strncpy_s(g_handoff.spawn_tag, sizeof g_handoff.spawn_tag, spawn_tag ? spawn_tag : "", _TRUNCATE);
    strncpy_s(g_handoff.map_target, sizeof g_handoff.map_target, map_target ? map_target : "", _TRUNCATE);
    ReleaseSRWLockExclusive(&g_ep_lock);
    return 1;
}

int sh_episode_transition_peek(const char *salt, sh_episode_handoff *out)
{
    int found = 0;
    if (out) memset(out, 0, sizeof *out);
    AcquireSRWLockShared(&g_ep_lock);
    if ((g_handoff.active || g_handoff.spawn_pending) && ep_salt_matches(salt, g_handoff.salt)) {
        if (out) *out = g_handoff;
        found = 1;
    }
    ReleaseSRWLockShared(&g_ep_lock);
    return found;
}

int sh_episode_transition_consume_launch(sh_episode_handoff *out)
{
    int found = 0;
    if (out) memset(out, 0, sizeof *out);
    AcquireSRWLockExclusive(&g_ep_lock);
    if (g_handoff.active) {
        if (out) *out = g_handoff;
        g_handoff.active = 0;
        found = 1;
    }
    ReleaseSRWLockExclusive(&g_ep_lock);
    return found;
}

int sh_episode_transition_pending_spawn(const char *salt, sh_episode_handoff *out, int consume)
{
    int found = 0;
    if (out) memset(out, 0, sizeof *out);
    AcquireSRWLockExclusive(&g_ep_lock);
    if (g_handoff.spawn_pending && ep_salt_matches(salt, g_handoff.salt)) {
        if (out) *out = g_handoff;
        if (consume) {
            g_handoff.spawn_pending = 0;
            g_handoff.active = 0;
        }
        found = 1;
    }
    ReleaseSRWLockExclusive(&g_ep_lock);
    return found;
}

void sh_episode_transition_reset(void)
{
    AcquireSRWLockExclusive(&g_ep_lock);
    memset(&g_handoff, 0, sizeof g_handoff);
    g_workspace[0] = 0;
    g_flush_fn = NULL;
    ReleaseSRWLockExclusive(&g_ep_lock);
    InterlockedExchange(&g_flush_calls, 0);
}

/* ---- Lua SDK bridge (require("episode-bridge") inside campaign.lua) ---- */

static void ep_push_handoff(lua_State *L, const sh_episode_handoff *h)
{
    lua_createtable(L, 0, 6);
    lua_pushstring(L, h->episode_id);        lua_setfield(L, -2, "episode_id");
    lua_pushstring(L, h->target_chapter_id); lua_setfield(L, -2, "chapter_id");
    lua_pushstring(L, h->spawn_tag);         lua_setfield(L, -2, "spawn");
    lua_pushstring(L, h->map_target);        lua_setfield(L, -2, "map");
    lua_pushinteger(L, h->save_slot);        lua_setfield(L, -2, "slot");
    lua_pushboolean(L, h->checkpoint);       lua_setfield(L, -2, "checkpoint");
}

static int l_ep_stage(lua_State *L)
{
    const char *ep_id = luaL_optstring(L, 1, "");
    const char *ch_id = luaL_checkstring(L, 2);
    const char *spawn = luaL_optstring(L, 3, "");
    int slot = (int)luaL_optinteger(L, 4, 1);
    const char *map_t = luaL_optstring(L, 5, "");
    int cp = lua_toboolean(L, 6);
    char err[160];

    if (sh_script_realm() == SH_API_REALM_CLIENT) {
        lua_pushboolean(L, 0);
        lua_pushliteral(L, "campaign.transition runs on the host; this peer is a client");
        return 2;
    }
    if (!sh_episode_transition_stage(sh_script_salt(L), ep_id, ch_id, spawn, slot, map_t, cp, err, sizeof err)) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, err);
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int l_ep_pending_spawn(lua_State *L)
{
    int consume = lua_isnoneornil(L, 1) ? 1 : lua_toboolean(L, 1);
    sh_episode_handoff h;
    if (!sh_episode_transition_pending_spawn(sh_script_salt(L), &h, consume)) {
        lua_pushnil(L);
        return 1;
    }
    ep_push_handoff(L, &h);
    return 1;
}

static int l_ep_peek(lua_State *L)
{
    sh_episode_handoff h;
    if (!sh_episode_transition_peek(sh_script_salt(L), &h)) {
        lua_pushnil(L);
        return 1;
    }
    ep_push_handoff(L, &h);
    return 1;
}

static void ep_open_state(lua_State *L)
{
    lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_LOADED);
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return;
    }
    lua_createtable(L, 0, 3);
    lua_pushcfunction(L, l_ep_stage);         lua_setfield(L, -2, "stage");
    lua_pushcfunction(L, l_ep_pending_spawn); lua_setfield(L, -2, "pending_spawn");
    lua_pushcfunction(L, l_ep_peek);          lua_setfield(L, -2, "peek");
    lua_setfield(L, -2, "episode-bridge");
    lua_pop(L, 1);
}

void sh_episode_transition_register(void)
{
    if (g_ep_registered) return;
    g_ep_registered = 1;
    (void)sh_script_api_add_opener(ep_open_state);
}

#ifndef SH_EPISODE_TRANSITION_PURE
#include "backend_log.h"
#include "rawmap.h"

void sh_episode_transition_editor_tick(void *editor)
{
    sh_episode_handoff h;
    char full[560];
    char ws[SH_EPISODE_MAP_MAX];
    char *why = NULL;
    size_t i;
    (void)editor;

    AcquireSRWLockShared(&g_ep_lock);
    if (!g_handoff.active || !g_handoff.map_target[0] || !g_workspace[0] ||
        !_strnicmp(g_handoff.map_target, "ws:", 3)) {
        ReleaseSRWLockShared(&g_ep_lock);
        return;
    }
    strcpy_s(ws, sizeof ws, g_workspace);
    ReleaseSRWLockShared(&g_ep_lock);

    if (!sh_episode_transition_consume_launch(&h)) return;
    _snprintf_s(full, sizeof full, _TRUNCATE, "%s\\%s", ws, h.map_target);
    for (i = 0; full[i]; i++) if (full[i] == '/') full[i] = '\\';
    if (!sh_rawmap_open_now(full, &why)) {
        char line[360];
        _snprintf_s(line, sizeof line, _TRUNCATE, "EPISODE: local chapter handoff to %s refused: %s",
                    h.target_chapter_id, why ? why : "unable to open rawmap");
        backend_log(line);
    } else {
        char line[360];
        _snprintf_s(line, sizeof line, _TRUNCATE, "EPISODE: transitioning to chapter %s (spawn=%s, slot=%d)",
                    h.target_chapter_id, h.spawn_tag[0] ? h.spawn_tag : "(default)", h.save_slot);
        backend_log(line);
    }
    free(why);
}
#endif /* SH_EPISODE_TRANSITION_PURE */
