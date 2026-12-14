/* The session admits bots synchronously, but player creation can lag.
 * Keep the lobby user ID until removal, never a reused player slot. */
#include "script_api_ai_internal.h"
#include "../../script_api_common.h"
#include <stdio.h>
#include <string.h>
#ifndef SH_SCRIPT_PURE
#include "../net/script_api_net.h"
#include "../../../entity.h"
#endif

enum { CLIENTS = 12 };
typedef struct { uint64_t id; void *lobby; char salt[SH_SCRIPT_SALT_CAP]; } owned_bot;
typedef struct { void *lobby; uint64_t ids[CLIENTS]; int count; } roster;
static owned_bot bots[CLIENTS];
static int nbots;
static sh_ai_bot_host host;

#ifdef SH_SCRIPT_PURE
void sh_ai_bot_set_host(const sh_ai_bot_host *ops) { host = *ops; }
#endif

static uint64_t user_id(const uint8_t *p)
{
    uint32_t low;
    memcpy(&low, p, sizeof low);
    return low && p[4] != 255 ? ((uint64_t)p[4] << 32) | low : 0;
}

static int snapshot(roster *r)
{
    typedef int (*status_fn)(void *);
    typedef uint8_t *(*lobby_fn)(void *);
    void *session = host.session ? *host.session : NULL;
    status_fn status = session ? (status_fn)sh_ai_vfn(session, 0x58) : NULL;
    lobby_fn current = session ? (lobby_fn)sh_ai_vfn(session, 0x340) : NULL;
    typedef int (*count_fn)(void *);
    typedef uint64_t *(*id_fn)(void *, uint64_t *, int);
    count_fn count;
    id_fn read_id;
    uint8_t *lobby;
    int n;
    if (!status || !current || status(session) != 6 || !(lobby = current(session))) return 0;
    /* BotAdd uses the lobby's user-ID accessor. A valid entry can have
     * its first byte clear, including a locally admitted session user. */
    count = (count_fn)sh_ai_vfn(lobby, 0x30);
    read_id = (id_fn)sh_ai_vfn(lobby, 0x40);
    if (!count || !read_id) return 0;
    n = count(lobby);
    if (n < 0 || n > CLIENTS) return 0;
    r->lobby = lobby;
    r->count = 0;
    for (int i = 0; i < n; i++) {
        uint64_t raw = 0, id;
        read_id(lobby, &raw, i);
        id = user_id((const uint8_t *)&raw);
        if (id) r->ids[r->count++] = id;
    }
    return 1;
}

static int contains(const roster *r, uint64_t id)
{
    for (int i = 0; i < r->count; i++) if (r->ids[i] == id) return 1;
    return 0;
}

static int client_for(uint64_t id, void *player)
{
    uint8_t *game = host.game ? host.game() : NULL;
    if (game && host.player) for (int i = 0; i < CLIENTS; i++) {
        if (user_id(game + 0x49d494 + 8 * i) == id) {
            uint8_t *p = host.player(game, i);
            if (p && (!player || p == player) && *(void **)(p + 0x4288)) return i;
        }
    }
    return -1;
}

static void forget(int i)
{
    nbots--;
    memmove(bots + i, bots + i + 1, (size_t)(nbots - i) * sizeof *bots);
}

static int add_bot(const char *salt, const char *def, int team, int *client)
{
    roster before, after;
    sh_ai_command cmd = { 1, {"bot_add"} };
    char digit[2] = { (char)('0' + team), 0 };
    if (def) cmd.argv[cmd.argc++] = def;
    if (team >= 0) cmd.argv[cmd.argc++] = digit;
    __try {
        if (!host.add || !host.remove || !snapshot(&before) || !sh_ai_vfn(before.lobby, 0x288)) return 0;
        for (int i = nbots - 1; i >= 0; --i)
            if (bots[i].lobby != before.lobby || !contains(&before, bots[i].id)) forget(i);
        if (nbots == CLIENTS) return 0;
        host.add(&cmd);
        if (!snapshot(&after) || after.lobby != before.lobby || after.count != before.count + 1) return 0;
        for (int i = 0; i < after.count; ++i) {
            if (!contains(&before, after.ids[i])) {
                owned_bot *b = &bots[nbots++];
                b->id = after.ids[i];
                b->lobby = after.lobby;
                strcpy_s(b->salt, sizeof b->salt, salt);
                *client = client_for(b->id, NULL);
                return 1;
            }
        }
    } __except (sh_ai_av_only(GetExceptionCode())) { return 0; }
    return 0;
}

static int remove_bot(const char *salt, int wanted, void *player, int closing)
{
    typedef void (*remove_fn)(void *, uint64_t);
    int removed = 0;
    for (int i = nbots - 1; i >= 0; --i) {
        owned_bot b = bots[i];
        roster r;
        int client;
        if (strcmp(b.salt, salt)) continue;
        __try {
            if (!snapshot(&r) || r.lobby != b.lobby || !contains(&r, b.id)) {
                forget(i);
                continue;
            }
            client = client_for(b.id, player);
            if ((player && client < 0) || (wanted >= 0 && client != wanted)) continue;
            if (client >= 0 && !closing) {
                char index[12];
                sh_ai_command cmd = { 2, {"bot_remove", index} };
                sprintf_s(index, sizeof index, "%d", client);
                host.remove(&cmd);
            } else {
                /* Direct ID removal also works before the player joins. */
                remove_fn drop = (remove_fn)sh_ai_vfn(r.lobby, 0x288);
                if (drop) drop(r.lobby, b.id);
            }
            removed = snapshot(&r) && !contains(&r, b.id);
        } __except (sh_ai_av_only(GetExceptionCode())) { removed = 0; }
        if (removed || closing) forget(i);
        if (!closing) break;
    }
    return removed;
}

static void close_bots(const char *salt) { remove_bot(salt, -1, NULL, 1); }

static int l_bot_add(lua_State *L)
{
    int opts = lua_istable(L, 1) ? 1 : 2, team = -1, client = -1, ok;
    const char *def = opts == 1 ? NULL : luaL_optstring(L, 1, NULL);
    if (!lua_isnoneornil(L, opts)) {
        lua_Integer t;
        luaL_checktype(L, opts, LUA_TTABLE);
        lua_getfield(L, opts, "team");
        if (!lua_isnil(L, -1)) {
            t = luaL_checkinteger(L, -1);
            if (t < 0 || t >= 4) return sh_script_refuse(L, "bot.add needs a team from 0 to 3");
            team = (int)t;
        }
        lua_pop(L, 1);
    }
    ok = (!def || (*def && sh_script_decl_find("botDef", def))) && add_bot(sh_script_salt(L), def, team, &client);
    lua_pushboolean(L, ok);
    if (client < 0) lua_pushnil(L); else lua_pushinteger(L, client);
    return 2;
}

static int l_bot_remove(lua_State *L)
{
    void *player = NULL;
    int client = -1;
    if (lua_isinteger(L, 1)) {
        lua_Integer index = lua_tointeger(L, 1);
        if (index < 0 || index >= CLIENTS) return sh_script_refuse(L, "bot.remove needs a client from 0 to 11");
        client = (int)index;
    } else if (!lua_isnoneornil(L, 1)) {
        player = sh_script_api_entity(L, 1, "bot.remove", NULL);
        if (!player || sh_script_api_kind(player) != SH_SCRIPT_KIND_PLAYER) { lua_pushboolean(L, 0); return 1; }
    }
    lua_pushboolean(L, remove_bot(sh_script_salt(L), client, player, 0));
    return 1;
}

#include "script_api_ai_bot.gen.h"

int sh_ai_bot_register(const uint8_t *base)
{
#ifndef SH_SCRIPT_PURE
    sig_result r;
    /* BotAdd reads the same session as GetPeerMask. Net installs first. */
    host.session = sh_script_net_session_slot();
    host.game = sh_entity_gamemgr;
    if (sh_sig_resolve_id(base, SH_SIG_BotAdd, &r) == SIG_OK) host.add = (void *)r.addr;
    if (sh_sig_resolve_id(base, SH_SIG_BotRemove, &r) == SIG_OK) host.remove = (void *)r.addr;
    if (sh_sig_resolve_id(base, SH_SIG_AiBotPlayer, &r) == SIG_OK) host.player = (void *)r.addr;
#else
    (void)base;
#endif
    sh_script_api_add_mod_closer(close_bots);
    return sh_script_api_add_rows(k_api_ai_bot, K_API_AI_BOT_COUNT);
}
