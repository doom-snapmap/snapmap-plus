/* modlobby.h -- a co-op lobby for a map whose content comes from the mod store (docs/architecture.md).
 *
 * The engine's lobby asks each joining peer for the map (reliable 4; the answer is reliable 0x2C, and until then its
 * verify state in the host's lobby is 1). The product holds the start (the 5 or 15 s countdown and the controller's
 * start step) while a peer of a modded map's lobby has not answered. A joiner reports its download state in the ready
 * command's (reliable 0xB6) bytes above 2, which the engine ignores, and while its content is missing clears its start
 * byte and leaves the engine's way. A lobby whose map no gate saw with content rows is never held.
 *
 * Admission (rule H1): a Snapmap+ joiner sends its protocol byte and a state code before it answers the map check,
 * on the same ordered reliable channel. On a hosted modded map a peer that answered with no code does not have
 * Snapmap+, and one whose protocol differs runs another version: either is removed (reliable 0x1B kick, reason 0;
 * a forced drop if still connected 5 s later). A code counts only when the peer that sent it owns the user it names.
 * After a host migration the new host greets every peer (HELLO, product scope of reliable 0x32), holds the start
 * until each carried-over peer answers again, and removes those silent for 10 s; in a match on a modded map the new
 * host leaves, since the match's scripts ran on the host that left.
 */
#ifndef SH_MODLOBBY_H
#define SH_MODLOBBY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* State codes: one byte of the ready command. The engine applies 0, 1 and 2 and ignores the rest. */
#define SH_MODLOBBY_CODE_PROGRESS 0x80   /* + percent (0..100): downloading the map's content */
#define SH_MODLOBBY_CODE_HOLDS    0xF0   /* the map's content is here */
#define SH_MODLOBBY_CODE_FAILED   0xF1   /* the content could not be had; the joiner leaves */
#define SH_MODLOBBY_CODE_STANDS_IN 0xF2  /* some of the content no player can get (removed, never uploaded, another
                                          * DOOM revision): the joiner plays the stand-ins every player composes */
#define SH_MODLOBBY_CODE_PROTOCOL 0x40   /* + n (0..63): the joiner's co-op protocol, sent ahead of each state code */
#define SH_MODLOBBY_PROTOCOL      2      /* this build's co-op protocol number */

#define SH_MODLOBBY_KICK_GRACE_MS  5000ull   /* a kicked peer still connected after this is dropped */
#define SH_MODLOBBY_REPLY_HOLD_MS  10000ull  /* how long a new host waits for a carried-over peer's answer */

/* lobbyUserID_t is 5 bytes (uint32_t + uint8_t) passed by value in a 64-bit register whose upper 24 bits may hold
 * uninitialized stack bytes when the engine reads a reliable message (idLobby::SetLobbyUserReady). */
#define SH_MODLOBBY_USER_MASK 0x000000FFFFFFFFFFull
uint64_t sh_modlobby_user_key(uint64_t raw);

enum sh_modlobby_state {
    SH_MODLOBBY_UNKNOWN = 0,   /* no code from this member (no product, or nothing said yet) */
    SH_MODLOBBY_DOWNLOADING,
    SH_MODLOBBY_HOLDS,
    SH_MODLOBBY_FAILED,
    SH_MODLOBBY_STANDS_IN
};

/* The code for a download at `done` of `total` bytes (total 0: 0 %). */
unsigned sh_modlobby_progress_code(unsigned long long done, unsigned long long total);

/* A received byte as a state: 1 with *state and *percent set when `code` is ours, else 0. */
int sh_modlobby_decode(unsigned code, int *state, int *percent);

/* The host's table: the states members sent, keyed by lobby user id, for one lobby map. */
void sh_modlobby_note(uint64_t user, unsigned code);
/* Forget every state (the lobby or its map changed). */
void sh_modlobby_forget(void);
/* The state a member sent last (SH_MODLOBBY_UNKNOWN when none), with its percent. */
int  sh_modlobby_state_of(uint64_t user, int *percent);

/* A received byte as a protocol number: 1 with *protocol set when `code` is 0x40..0x7F, else 0. */
int  sh_modlobby_decode_protocol(unsigned code, int *protocol);
/* The host's table: the protocol a member sent last (-1 when none). */
void sh_modlobby_note_protocol(uint64_t user, int protocol);
int  sh_modlobby_protocol_of(uint64_t user);

/* A code is the sending peer's to give: 1 when `sender_known` is 0 (no network sender, the host's own apply) or the
 * user it names belongs to `sender_peer` (idLobbyUser +0x10 == sender), else 0. */
int  sh_modlobby_sender_owns(int sender_known, int sender_peer, int user_peer);

typedef struct sh_modlobby_member {
    const char *name;     /* the member's name as the lobby shows it */
    uint64_t user;        /* its lobby user id (the table's key); 0 when its peer has no user yet */
    int pending;          /* its peer has not answered the map check (verify state 1) */
    int peer;             /* its peer index in the host's lobby */
} sh_modlobby_member;

/* What the host does with one member of a hosted modded map's lobby. */
enum sh_modlobby_verdict {
    SH_MODLOBBY_ADMIT = 0,        /* a Snapmap+ peer of this protocol that answered */
    SH_MODLOBBY_WAIT_MAP,         /* it has not answered the map check (or has no user yet): the start waits */
    SH_MODLOBBY_WAIT_REPLY,       /* carried over by a migration, not answered the new host yet: the start waits */
    SH_MODLOBBY_NO_PRODUCT,       /* rule H1, or silent 10 s after a migration: removed */
    SH_MODLOBBY_OTHER_VERSION     /* a Snapmap+ of another protocol: removed */
};
int  sh_modlobby_verdict(const sh_modlobby_member *m, unsigned long long now_ms);
/* The host's notice for a removed member (verdict NO_PRODUCT or OTHER_VERSION), under 256 bytes. 0 otherwise. */
int  sh_modlobby_removal_sentence(const sh_modlobby_member *m, int verdict, char *out, size_t cap);

/* A host migration in the lobby: the users carried over must answer the new host within SH_MODLOBBY_REPLY_HOLD_MS.
 * Begins with the table forgotten (their old answers were the old host's). */
void sh_modlobby_migration_begin(const uint64_t *users, size_t count, unsigned long long now_ms);

/* Removals in flight, by peer index: 1 when `peer` (now `user`) is not yet being removed and was recorded now. */
int  sh_modlobby_removal_begin(int peer, uint64_t user, unsigned long long now_ms);
/* 1 once, when a peer kicked SH_MODLOBBY_KICK_GRACE_MS ago is still connected: drop it. A peer no longer
 * connected, or now another member's (`user` nonzero and not the removed one), is forgotten. */
int  sh_modlobby_removal_due(int peer, uint64_t user, int connected, unsigned long long now_ms);
/* 1 while any removal is recorded (the start waits for the removed peers to be gone). */
int  sh_modlobby_removals_pending(void);
void sh_modlobby_removals_clear(void);

/* The joiner's side of a HELLO from its host: 1 when the host's protocol is newer than ours, with the sentence to
 * show in `out` (under 128 bytes). */
int  sh_modlobby_hello_newer(int host_protocol, char *out, size_t cap);

/* The join-in-progress guard: refuse (1) when this PC hosts a modded map, the session state is above 4 and the
 * requester is not on the migration invite list. */
int  sh_modlobby_refuse_join(int hosting_modded, int session_state, int on_invite_list);

/* The sentence both sides show when a modded map's match ends because its host left. */
#define SH_MODLOBBY_HOST_LEFT "The host left, so the match ended."

/* What a lobby does after a host migration (idLobby::BecomeHost), from the in-match flag (idLobby +0x4E12) and
 * whether the lobby's map is modded. */
enum sh_modlobby_migration_action {
    SH_MODLOBBY_MIGRATION_NONE = 0,   /* a vanilla map, or not a game lobby: the engine's way */
    SH_MODLOBBY_MIGRATION_GREET,      /* in the lobby: forget, hold the start, greet every peer */
    SH_MODLOBBY_MIGRATION_LEAVE       /* in a match: leave, with SH_MODLOBBY_HOST_LEFT */
};
int  sh_modlobby_migration_action(int game_lobby, int modded, int in_match);

/* 1 when `session_state` (idSession::GetState, 4+ or a connected peer in state 2), `lobby_type` (1 game, 2 dedicated) and
 * the lobby's host/peer flags describe a live game lobby (`peer_only`: only while connected to a remote host as peer,
 * so a disbanded party whose game lobby migrated to this machine via BecomeHost answers 0 for joiner holds/waits). */
int  sh_modlobby_active_place(int session_state, int lobby_type, int is_host, int is_peer, int peer_only);

/* 1 when a BecomeHost transition in the SnapMap lobby (modded or vanilla, outside an active match) must clear any
 * pre-migration joiner wait spinner before SetupMapInfo cancels screen+0x1E8 and early-exits on cached map history. */
int  sh_modlobby_migration_clears_wait(int game_lobby, int is_host, int in_match);

/* The product's lobby control frames (scope 0 of reliable 0x32, script_api_net.h): body [kind][protocol][flags]. */
#define SH_MODLOBBY_FRAME_HELLO 0x01   /* host -> peer: the host's protocol; flags bit 0: after a migration */
size_t sh_modlobby_hello_frame(uint8_t *out, size_t cap, int migrated);
/* A received frame as a HELLO: 1 with *protocol and *migrated set. */
int  sh_modlobby_hello_parse(const uint8_t *body, size_t len, int *protocol, int *migrated);
/* The joiner's handling of a HELLO from `sender` (`host_peer`: its lobby's host peer index): 0 ignores it (not the
 * host's); else 1 with *notice set when the host is newer (sentence in out) and *reply set when the joiner must send
 * its protocol and state again (after a migration). */
int  sh_modlobby_hello_received(int sender, int host_peer, const uint8_t *body, size_t len, int *notice, int *reply,
                                char *out, size_t cap);

/* The decision for a modded map's lobby: 1 when every member answered the map check, else 0 with the sentence for
 * the native dialog in `out` (under 256 bytes). */
int sh_modlobby_gate(const sh_modlobby_member *members, size_t count, char *out, size_t cap);

/* Every player must play the same bytes (a stand-in differs from its content, a fatal snapshot mismatch).
 * `host_stands_in`: the host's copy stands in. 1 when members agree with the host, else 0 with the sentence in `out`
 * (under 256 bytes); a member that said nothing is not counted. */
int sh_modlobby_standins_agree(int host_stands_in, const sh_modlobby_member *members, size_t count, char *out,
                               size_t cap);

/* The host's waiting line for the lobby's progress line; 0 (and "") when nobody is pending. */
int sh_modlobby_waiting_line(const sh_modlobby_member *members, size_t count, char *out, size_t cap);

/* Send the host this joiner's state (a code above). Main thread; does nothing without the engine binding or off a lobby peer. */
void sh_modlobby_send(unsigned code);

/* The engine functions the lobby binds, each at its signature's address in the running image (or in a mapped
 * executable, for the image test). */
typedef struct sh_modlobby_sites {
    const uint8_t *try_start;    /* SnapmapLobbyTryToStartMatch (detoured) */
    const uint8_t *controller;   /* LobbyControllerStartMatch (detoured) */
    const uint8_t *ready;        /* LobbySetUserReady (detoured) */
    const uint8_t *peer;         /* SessionStateGameLobbyPeer (detoured) */
    const uint8_t *send;         /* SnapmapLobbySendReadyCommand (called) */
    const uint8_t *confirm;      /* LobbyPeerConfirmsMap (read only) */
    const uint8_t *kick;         /* LobbyKickPeer: reliable 0x1B sender (lobby, peer, reason) (called) */
    const uint8_t *drop;         /* LobbySetPeerConnectionState (lobby, peer, state, goodbye, skip, flag) (called) */
    const uint8_t *become_host;  /* LobbyBecomeHost (lobby) (detoured, post) */
    const uint8_t *connect;      /* LobbyHandleConnectionRequest (lobby, msg, address, peer) (detoured, pre) */
    const uint8_t *goodbye;      /* LobbySendGoodbye (lobby, address, message, reason, once) (called) */
    const uint8_t *kicked;       /* SessionHandleKickedFromLobby (session, reason) (read only: the leave sequence) */
} sh_modlobby_sites;

/* What the binding reads out of the sites' own code. */
typedef struct sh_modlobby_bound {
    void **session_slot;         /* the session global (the sender's +0x54) */
    const void *acting_lobby;    /* the acting game lobby call (the peer state's +0x57) */
    const void *invite_match;    /* the migration invite entry's address compare (HandleConnectionRequest +0x16D) */
} sh_modlobby_bound;

/* Checks every byte the detours, the callers and the sender rely on in the functions' own code: NULL when each holds
 * (with what it read in *bound), else the name of the first failed check. No check reads a detour's stolen window,
 * so hooks written or not do not change the result. */
const char *sh_modlobby_check_sites(const sh_modlobby_sites *sites, sh_modlobby_bound *bound);

#ifndef SH_MODLOBBY_PURE
#include "signatures.h"
/* Bind and install the four lobby sites and the sender (both renderers, by signature). 1 when installed; 0 leaves
 * every lobby as the engine runs it. */
int  sh_modlobby_install(const sig_result *results, size_t count, const uint8_t *module_base);
/* Main-thread tick: the host's waiting line. */
void sh_modlobby_poll(void);
/* 1 while this computer is in a game lobby or its match (a peer is listed or the session is in GAME_LOBBY),
 * 0 in the menus, the editor or solo Play, or when the lobby's sites are not bound. Main thread. */
int  sh_modlobby_in_lobby(void);
/* Game-lobby state for modscope (matches SH_MODSCOPE_LOBBY_*): -1 unbound/unreadable, 0 settled outside any game
 * lobby or match, 1 in a game lobby or match, 2 connecting/searching/busy transition. Main thread. */
int  sh_modlobby_scope_state(void);
/* The published item of the game lobby this computer is in, or whose match it plays (sh_modlobby_scope_state 1):
 * 1 with the item in `item`, else 0 (item empty). Main thread. */
int  sh_modlobby_session_item(char *item, size_t cap);
#endif

#ifdef SH_MODLOBBY_TESTING
void sh_modlobby_test_reset(void);
#endif

#ifdef __cplusplus
}
#endif
#endif
