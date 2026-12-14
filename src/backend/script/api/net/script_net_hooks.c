/* Native half of the co-op events. Multi-user changes and the queue's
 * not-yet-decoded message need hand-written adapters for the site table. */
#ifndef SH_SCRIPT_PURE
#include <windows.h>
#include <string.h>
#include "script_api_net.h"
#include "../../script_api_common.h"
#include "../../script_hook_sites.h"
#include "../../../backend_log.h"
#include "../../../entity.h"

typedef struct net_list {
    void *data;
    int count;
} net_list;

typedef struct net_str { uint64_t storage[6]; } net_str;
typedef unsigned (*groups_fn)(void *);
typedef void (*make_fn)(net_str *, const char *);
typedef void (*drop_fn)(net_str *);
typedef void (*send_fn)(void *, const net_str *, unsigned);
typedef void *(*hud_fn)(void *, int);
typedef void (*append_fn)(void *, const net_str *, const net_str *, unsigned);
typedef const char *(*reason_fn)(void *);

static void **session_slot;
static make_fn make_str;
static drop_fn drop_str;
static send_fn send_chat;
static hud_fn local_hud;
static append_fn append_chat;
static groups_fn recipients, membership;
static reason_fn reason_name;
static void *backend_pump;

static uint64_t lobby_key(const void *address)
{
    uint64_t id;
    memcpy(&id, address, sizeof id);
    return id & 0xFFFFFFFFFFull; /* u32 handle and u8 lobby, excluding padding */
}

static int playing(void)
{
    return sh_script_on_owner_thread() && sh_script_started();
}

int sh_net_native_admin(void)
{
    typedef unsigned char (*fn)(void *);
    void *lobby = sh_net_acting_lobby();
    return lobby && ((fn)(*(void ***)lobby)[0x20 / 8])(lobby);
}

int sh_net_native_voice(uint64_t key)
{
    typedef unsigned char (*fn)(void *, const void *);
    const uint8_t *lobby = sh_net_acting_lobby();
    const uint8_t *session = session_slot ? *session_slot : NULL;
    if (!session || !lobby || !key) return -1;
    /* Session init installs the Steam manager here. Slot 9 takes the
     * lobbyUser_t itself, not the ID or the connection index. */
    void *mgr = *(void **)(session + 0x305D8);
    const net_list *users = (const net_list *)(lobby + SH_NET_LOBBY_USERS_OFF);
    if (!mgr || !users->data || users->count > 64) return -1;
    for (int i = 0; i < users->count; i++) {
        const uint8_t *user = ((const uint8_t **)users->data)[i];
        if (user && lobby_key(user + SH_NET_USER_ID_OFF) == key)
            return ((fn)(*(void ***)mgr)[0x48 / 8])(mgr, user);
    }
    return -1;
}

static int in_game(void)
{
    typedef int (*state_fn)(void *);
    void *session = session_slot ? *session_slot : NULL;
    return session && ((state_fn)(*(void ***)session)[0x58 / 8])(session) == 6;
}

unsigned sh_net_native_groups(int team_only)
{
    void *player = sh_script_api_local_player();
    if (!player || !recipients || !in_game()) return 0;
    unsigned mask = recipients(player);
    if (team_only) {
        unsigned own = membership ? membership(player) & 255u : 0;
        if (!own || (own & (own - 1))) return 0;
        mask &= own | (own << 4) | (own >> 4);
    }
    return mask;
}

int sh_net_native_say(const char *text, unsigned groups)
{
    net_str line;
    void *game = sh_entity_gamemgr();
    if (!game || !send_chat || !make_str || !drop_str || !in_game()) return 0;
    /* SendChatText builds BroadcastTextChat on the stack with the local
     * user's ID, calls SendReliable and destroys its copy of the string. */
    make_str(&line, text);
    send_chat(game, &line, groups);
    drop_str(&line);
    return 1;
}

int sh_net_native_print(const char *text, const char *speaker)
{
    net_str name, line;
    void *game = sh_entity_gamemgr();
    int slot = sh_script_net_slot_of(sh_script_api_local_player());
    if (!game || slot < 0 || !local_hud || !append_chat || !make_str || !drop_str) return 0;
    uint8_t *hud = local_hud(game, slot);
    if (!hud || !*(void **)(hud + 0x18)) return 0;
    make_str(&name, speaker);
    make_str(&line, text);
    append_chat(hud, &name, &line, ~0u);
    drop_str(&line);
    drop_str(&name);
    return 1;
}

static unsigned char add_users(void *lobby, void *bits, int sender, void *ids, int *used, net_list *added)
{
    typedef unsigned char (*fn)(void *, void *, int, void *, int *, net_list *);
    fn original = (fn)sh_hook_site_original(SH_API_SITE_NET_ADD_USERS, lobby);
    int start = added ? added->count : 0;
    unsigned char ok = original(lobby, bits, sender, ids, used, added);
    if (ok && playing() && sh_script_hook_active(SH_SCRIPT_HOOK_PEER_JOIN) &&
        lobby == sh_net_acting_lobby() && added && added->data && start >= 0 && added->count <= 64) {
        /* The sixth argument is an output list of accepted lobbyUser_t*. */
        uint64_t keys[64];
        int count = 0;
        for (int i = start; i < added->count; i++) {
            const uint8_t *user = ((const uint8_t **)added->data)[i];
            if (user) keys[count++] = lobby_key(user + SH_NET_USER_ID_OFF);
        }
        for (int i = 0; i < count; i++) sh_script_net_peer_join(keys[i]);
    }
    return ok;
}

static const char *disconnect_reason(uint8_t *lobby)
{
    /* RemoveUsers carries only IDs. The engine names the local Steam lobby
     * state, not an individual cause for each guest in the list. */
    uint8_t *backend = *(uint8_t **)(lobby + 8);
    if (!backend || !backend_pump || (*(void ***)backend)[0x58 / 8] != backend_pump) return NULL;
    void *steam = *(void **)(backend + 0x17D8);
    return steam && reason_name ? reason_name(steam) : NULL;
}

static void remove_users(uint8_t *lobby, const net_list *removed)
{
    typedef void (*fn)(void *, const net_list *);
    fn original = (fn)sh_hook_site_original(SH_API_SITE_NET_REMOVE_USERS, lobby);
    if (!playing() || lobby != sh_net_acting_lobby() || !removed || !removed->data ||
        removed->count <= 0 || removed->count > 64) {
        original(lobby, removed);
        return;
    }
    sh_net_user users[SH_NET_MAX_USERS];
    int n = sh_script_net_people(users, NULL, SH_NET_MAX_USERS);
    uint16_t mask = 0;
    const char *reason = sh_script_hook_active(SH_SCRIPT_HOOK_PEER_LEAVE) ? disconnect_reason(lobby) : NULL;
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < removed->count; k++) {
            if (users[i].key && lobby_key((uint8_t *)removed->data + k * 8) == users[i].key) {
                if ((unsigned)users[i].peer < SH_NET_MAX_PEERS) mask |= (uint16_t)(1u << users[i].peer);
                if (sh_script_hook_active(SH_SCRIPT_HOOK_PEER_LEAVE))
                    sh_script_net_peer_leave(users[i].key, reason);
                break;
            }
        }
    }
    original(lobby, removed);
    /* Force a presence refresh even if the same ID reconnects this tick. */
    sh_script_net_left(mask);
}

static unsigned char player_join(void *challenge, void *data, void *player, unsigned char flag)
{
    typedef unsigned char (*fn)(void *, void *, void *, unsigned char);
    fn original = (fn)sh_hook_site_original(SH_API_SITE_NET_PLAYER_JOIN, challenge);
    unsigned char ok = original(challenge, data, player, flag);
    if (ok) sh_script_net_player_join(player);
    return ok;
}

static void process_chat(uint8_t *message)
{
    typedef void (*fn)(void *);
    fn original = (fn)sh_hook_site_original(SH_API_SITE_NET_CHAT, message);
    if (playing() && sh_script_hook_active(SH_SCRIPT_HOOK_CHAT) && in_game()) {
        uint64_t key = lobby_key(message + 0x10);
        unsigned groups = *(unsigned *)(message + 0x48);
        void *player = sh_script_api_local_player();
        if ((uint32_t)key && (key >> 32) != 255 && player && membership && (groups & membership(player)))
            sh_script_net_chat(key, *(const char **)(message + 0x28), groups);
    }
    original(message);
}

static void queue_message(void *game, void *message, sh_net_bitmsg *bits, int sender)
{
    typedef void (*fn)(void *, void *, sh_net_bitmsg *, int);
    typedef unsigned char (*type_fn)(void *);
    typedef void (*destroy_fn)(void *, unsigned);
    fn original = (fn)sh_hook_site_original(SH_API_SITE_NET_BEFORE_CHAT, game);
    if (message && playing() && sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_CHAT)) {
        void **vt = *(void ***)message;
        int type = ((type_fn)vt[0x18 / 8])(message);
        uint8_t edited[SH_NET_CHAT_MAX + 7];
        int size = sh_script_net_filter_chat(type, sender, bits, edited);
        if (size < 0) {
            /* The receive switch allocated this object. The queue normally
             * takes ownership, or calls its deleting destructor on rejection. */
            ((destroy_fn)vt[0])(message, 1);
            return;
        }
        if (size > 0) {
            sh_net_bitmsg replacement = {0};
            replacement.read_data = edited;
            replacement.max_size = replacement.cur_size = size;
            original(game, message, &replacement, sender);
            return;
        }
    }
    original(game, message, bits, sender);
}

static const struct { int kind; unsigned site; void *callback; } sites[] = {
    { SH_SCRIPT_HOOK_PEER_JOIN,   SH_API_SITE_NET_ADD_USERS,    add_users },
    { SH_SCRIPT_HOOK_PEER_LEAVE,  SH_API_SITE_NET_REMOVE_USERS, remove_users },
    { SH_SCRIPT_HOOK_PLAYER_JOIN, SH_API_SITE_NET_PLAYER_JOIN,  player_join },
    { SH_SCRIPT_HOOK_CHAT,        SH_API_SITE_NET_CHAT,         process_chat },
    { SH_SCRIPT_HOOK_BEFORE_CHAT, SH_API_SITE_NET_BEFORE_CHAT,  queue_message }
};

static const char *place(int kind)
{
    for (size_t i = 0; i < sizeof sites / sizeof *sites; i++) {
        if (sites[i].kind == kind && !sh_hook_site_place_with(sites[i].site, sites[i].callback))
            return sh_hook_site_why(sites[i].site);
    }
    return NULL;
}

/* A map that only writes net vars still needs join snapshots. Retirement is
 * likewise independent of whether a mod registered a peer_leave handler. */
void sh_net_hooks_open(void)
{
    const char *why = place(SH_SCRIPT_HOOK_PLAYER_JOIN);
    if (why) backend_log(why);
    why = place(SH_SCRIPT_HOOK_PEER_LEAVE);
    if (why) backend_log(why);
}

static void *resolve(const uint8_t *base, sh_sig_id id)
{
    sig_result r;
    return sh_sig_resolve_id(base, id, &r) == SIG_OK ? (void *)r.addr : NULL;
}

void sh_net_hooks_install(const uint8_t *base, void **session)
{
    session_slot = session;
    make_str = (make_fn)resolve(base, SH_SIG_IdStrCtor);
    drop_str = (drop_fn)resolve(base, SH_SIG_IdStrDtor);
    send_chat = (send_fn)resolve(base, SH_SIG_NetSendChatText);
    local_hud = (hud_fn)resolve(base, SH_SIG_NetLocalHud);
    append_chat = (append_fn)resolve(base, SH_SIG_NetChatAppend);
    membership = (groups_fn)resolve(base, SH_SIG_NetChatMembership);
    recipients = (groups_fn)resolve(base, SH_SIG_NetChatRecipients);
    backend_pump = resolve(base, SH_SIG_NetBackendPump);
    reason_name = (reason_fn)resolve(base, SH_SIG_NetDisconnectReason);
    for (size_t i = 0; i < sizeof sites / sizeof *sites; i++)
        sh_script_set_hook_place(sites[i].kind, place);
}
#endif
