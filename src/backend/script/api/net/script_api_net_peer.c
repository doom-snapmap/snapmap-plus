/* script_api_net_peer.c -- The session's people as peer handles (net.peers, net.peer) and the player slots
 * (net.slot_player, player:slot).
 *
 * A peer is a lobby user in one presence: a handle of kind SH_API_KIND_PEER whose key is the presence generation. A
 * person who leaves and comes back is a new presence, so a handle from before stays stale (exists() is false and its
 * calls answer by the stale rule). The people come from script_api_net.c (sh_script_net_people), which reads the
 * acting lobby and notes presence. Pure: builds under SH_SCRIPT_PURE with the net module's fake engine. */
#include <windows.h>
#include <string.h>
#include "script_api_net.h"
#include "../../script_api_common.h"

static int g_peer_registered;

static int l_net_peers(lua_State *L)
{
    sh_net_user users[SH_NET_MAX_USERS];
    uint32_t gens[SH_NET_MAX_USERS];
    int n = sh_script_net_people(users, gens, SH_NET_MAX_USERS), i, k = 0;
    lua_createtable(L, n, 0);
    for (i = 0; i < n; i++) {
        if (!gens[i]) continue;
        sh_script_push_handle(L, SH_API_KIND_PEER, gens[i]);
        lua_rawseti(L, -2, ++k);
    }
    return 1;
}

static int l_net_peer(lua_State *L)
{
    sh_net_user users[SH_NET_MAX_USERS];
    uint32_t gens[SH_NET_MAX_USERS];
    int is_int = 0, n, i;
    lua_Integer index = lua_tointegerx(L, 1, &is_int);
    if (!is_int || lua_type(L, 1) != LUA_TNUMBER)
        sh_script_refuse(L, "\"net.peer\" needs a peer index (-1 for the host, 0 to 15 for a client), got %s",
                         lua_isnoneornil(L, 1) ? "nothing" : luaL_typename(L, 1));
    n = sh_script_net_people(users, gens, SH_NET_MAX_USERS);
    for (i = 0; i < n; i++) {
        if (gens[i] && users[i].peer == index) {
            sh_script_push_handle(L, SH_API_KIND_PEER, gens[i]);
            return 1;
        }
    }
    lua_pushnil(L);
    return 1;
}

static int l_net_slot_player(lua_State *L)
{
    int is_int = 0;
    lua_Integer slot = lua_tointegerx(L, 1, &is_int);
    if (!is_int || lua_type(L, 1) != LUA_TNUMBER || slot < 0 || slot >= SH_NET_MAX_PLAYERS)
        sh_script_refuse(L, "\"net.slot_player\" needs a player slot, 0 to %d", SH_NET_MAX_PLAYERS - 1);
    sh_script_api_push_engine_entity(L, sh_script_net_slot_player((int)slot));
    return 1;
}

static int l_player_slot(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "slot", NULL);
    int slot = ent ? sh_script_net_slot_of(ent) : -1;
    if (slot < 0) lua_pushnil(L);
    else lua_pushinteger(L, (lua_Integer)slot);
    return 1;
}

static int l_peer_name(lua_State *L)
{
    sh_net_user u;
    if (!sh_script_net_check_peer(L, 1, "name", &u) || !u.name[0]) lua_pushnil(L);
    else lua_pushstring(L, u.name);
    return 1;
}

static int l_peer_is_host(lua_State *L)
{
    sh_net_user u;
    lua_pushboolean(L, sh_script_net_check_peer(L, 1, "is_host", &u) && u.peer == -1);
    return 1;
}

static int l_peer_index(lua_State *L)
{
    sh_net_user u;
    if (!sh_script_net_check_peer(L, 1, "index", &u)) lua_pushnil(L);
    else lua_pushinteger(L, (lua_Integer)u.peer);
    return 1;
}

/* Slot keys move independently of lobby order. A solo session can have no lobby row. */
static int peer_slot(const sh_net_user *u)
{
    int s;
    if (!u->key) return sh_script_net_slot_of(sh_script_api_local_player());
    for (s = 0; s < SH_NET_MAX_PLAYERS; s++) {
        uint64_t key;
        if (sh_script_net_slot_key(s, &key) && key == u->key) return s;
    }
    return -1;
}

static int l_peer_slot(lua_State *L)
{
    sh_net_user u;
    int slot = sh_script_net_check_peer(L, 1, "slot", &u) ? peer_slot(&u) : -1;
    if (slot < 0) lua_pushnil(L);
    else lua_pushinteger(L, slot);
    return 1;
}

static int l_peer_player(lua_State *L)
{
    sh_net_user u;
    void *ent = NULL;
    if (sh_script_net_check_peer(L, 1, "player", &u))
        ent = u.key ? sh_script_net_slot_player(peer_slot(&u)) : sh_script_api_local_player();
    sh_script_api_push_engine_entity(L, ent);
    return 1;
}

static int l_peer_team(lua_State *L)
{
    sh_net_user u;
    if (sh_script_net_check_peer(L, 1, "team", &u) && u.key) lua_pushinteger(L, u.team);
    else lua_pushnil(L);
    return 1;
}

static int l_peer_ping(lua_State *L)
{
    sh_net_user u;
    /* The lobby initializes and resets unmeasured samples to 9999. */
    if (!sh_script_net_check_peer(L, 1, "ping", &u) || !u.key) lua_pushnil(L);
    else if (u.peer < 0) lua_pushinteger(L, 0);
    else if (u.ping >= 9999 || u.ping < 0) lua_pushnil(L);
    else lua_pushinteger(L, u.ping);
    return 1;
}

static int l_peer_voice_state(lua_State *L)
{
    sh_net_user u;
    int state = sh_script_net_check_peer(L, 1, "voice_state", &u) ? sh_script_net_voice(u.key) : -1;
    switch (state) {
    case 0: lua_pushliteral(L, "VOICECHAT_STATE_NO_MIC"); break;
    case 1: lua_pushliteral(L, "VOICECHAT_STATE_MUTED_LOCAL"); break;
    case 4: lua_pushliteral(L, "VOICECHAT_STATE_NOT_TALKING"); break;
    case 5: lua_pushliteral(L, "VOICECHAT_STATE_TALKING"); break;
    default: lua_pushnil(L); break; /* INVALID (7), absent manager or unknown talker */
    }
    return 1;
}

/* The object behind a peer handle: the presence's record while the person is in the session. */
static void *peer_object(int kind, uint64_t key, const char **class_name)
{
    (void)kind;
    (void)class_name;
    return key <= 0xFFFFFFFFu ? sh_script_net_presence((uint32_t)key) : NULL;
}

static const sh_script_handle_ops k_peer_ops = { peer_object };

#include "script_api_net_peer.gen.h"

void sh_script_net_peer_register(void)
{
    if (g_peer_registered) return;
    g_peer_registered = 1;
    sh_script_api_add_rows(k_api_net_peer, K_API_NET_PEER_COUNT);
    (void)sh_script_handle_kind_ops(SH_API_KIND_PEER, &k_peer_ops);
}
