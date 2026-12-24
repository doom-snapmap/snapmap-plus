/* modlobby -- a co-op lobby for a map whose content comes from the mod store (modlobby.h). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modlobby.h"

uint64_t sh_modlobby_user_key(uint64_t raw)
{
    return raw & SH_MODLOBBY_USER_MASK;
}

unsigned sh_modlobby_progress_code(unsigned long long done, unsigned long long total)
{
    /* In steps of 5 %: one message per step at most. */
    unsigned long long pct = total ? done * 100 / total : 0;
    if (pct > 100) pct = 100;
    return SH_MODLOBBY_CODE_PROGRESS + (unsigned)(pct - pct % 5);
}

int sh_modlobby_decode(unsigned code, int *state, int *percent)
{
    int s, p = 0;
    if (code >= SH_MODLOBBY_CODE_PROGRESS && code <= SH_MODLOBBY_CODE_PROGRESS + 100) {
        s = SH_MODLOBBY_DOWNLOADING;
        p = (int)(code - SH_MODLOBBY_CODE_PROGRESS);
    } else if (code == SH_MODLOBBY_CODE_HOLDS) {
        s = SH_MODLOBBY_HOLDS;
        p = 100;
    } else if (code == SH_MODLOBBY_CODE_FAILED) {
        s = SH_MODLOBBY_FAILED;
    } else if (code == SH_MODLOBBY_CODE_STANDS_IN) {
        s = SH_MODLOBBY_STANDS_IN;
        p = 100;
    } else {
        return 0;
    }
    if (state) *state = s;
    if (percent) *percent = p;
    return 1;
}

#define LB_MEMBERS 16   /* a SnapMap lobby holds four players; the table outlives a few who came and went */

/* What each member said: its state code and its protocol (-1 none), and whether a migration waits for it. */
static struct { uint64_t user; int state, percent, protocol, carried; } g_table[LB_MEMBERS];
static size_t g_table_count;
static unsigned long long g_migrated_at;   /* 0: no migration hold */
static SRWLOCK g_table_lock = SRWLOCK_INIT;   /* noted on the network's thread of the main loop, read by the tick */

/* The user's row, made when absent (the oldest row gives way when full). Holds the lock exclusively. */
static size_t lb_row(uint64_t user)
{
    size_t i;
    user = sh_modlobby_user_key(user);
    for (i = 0; i < g_table_count && g_table[i].user != user; i++) {}
    if (i < g_table_count) return i;
    if (g_table_count < LB_MEMBERS) i = g_table_count++;
    else { memmove(g_table, g_table + 1, sizeof g_table[0] * (LB_MEMBERS - 1)); i = LB_MEMBERS - 1; }
    memset(&g_table[i], 0, sizeof g_table[i]);
    g_table[i].user = user;
    g_table[i].protocol = -1;
    return i;
}

void sh_modlobby_note(uint64_t user, unsigned code)
{
    int state, percent;
    size_t i;
    if (!sh_modlobby_decode(code, &state, &percent)) return;
    AcquireSRWLockExclusive(&g_table_lock);
    i = lb_row(user);
    g_table[i].state = state;
    g_table[i].percent = percent;
    ReleaseSRWLockExclusive(&g_table_lock);
}

int sh_modlobby_decode_protocol(unsigned code, int *protocol)
{
    if (code < SH_MODLOBBY_CODE_PROTOCOL || code > SH_MODLOBBY_CODE_PROTOCOL + 63) return 0;
    if (protocol) *protocol = (int)(code - SH_MODLOBBY_CODE_PROTOCOL);
    return 1;
}

void sh_modlobby_note_protocol(uint64_t user, int protocol)
{
    if (protocol < 0 || protocol > 63) return;
    AcquireSRWLockExclusive(&g_table_lock);
    g_table[lb_row(user)].protocol = protocol;
    ReleaseSRWLockExclusive(&g_table_lock);
}

int sh_modlobby_protocol_of(uint64_t user)
{
    int protocol = -1;
    user = sh_modlobby_user_key(user);
    AcquireSRWLockShared(&g_table_lock);
    for (size_t i = 0; i < g_table_count; i++) if (g_table[i].user == user) protocol = g_table[i].protocol;
    ReleaseSRWLockShared(&g_table_lock);
    return protocol;
}

void sh_modlobby_forget(void)
{
    AcquireSRWLockExclusive(&g_table_lock);
    g_table_count = 0;
    g_migrated_at = 0;
    ReleaseSRWLockExclusive(&g_table_lock);
}

int sh_modlobby_state_of(uint64_t user, int *percent)
{
    int state = SH_MODLOBBY_UNKNOWN;
    user = sh_modlobby_user_key(user);
    if (percent) *percent = 0;
    AcquireSRWLockShared(&g_table_lock);
    for (size_t i = 0; i < g_table_count; i++)
        if (g_table[i].user == user) { state = g_table[i].state; if (percent) *percent = g_table[i].percent; }
    ReleaseSRWLockShared(&g_table_lock);
    return state;
}

int sh_modlobby_sender_owns(int sender_known, int sender_peer, int user_peer)
{
    return !sender_known || (sender_peer >= 0 && sender_peer == user_peer);
}

void sh_modlobby_migration_begin(const uint64_t *users, size_t count, unsigned long long now_ms)
{
    AcquireSRWLockExclusive(&g_table_lock);
    g_table_count = 0;
    for (size_t i = 0; users && i < count; i++) {
        uint64_t uid = sh_modlobby_user_key(users[i]);
        if (uid) g_table[lb_row(uid)].carried = 1;
    }
    g_migrated_at = now_ms ? now_ms : 1;
    ReleaseSRWLockExclusive(&g_table_lock);
}

int sh_modlobby_verdict(const sh_modlobby_member *m, unsigned long long now_ms)
{
    int state = SH_MODLOBBY_UNKNOWN, protocol = -1, carried = 0;
    unsigned long long migrated_at;
    uint64_t user;
    if (!m) return SH_MODLOBBY_WAIT_MAP;
    user = sh_modlobby_user_key(m->user);
    if (!user) return SH_MODLOBBY_WAIT_MAP;
    AcquireSRWLockShared(&g_table_lock);
    migrated_at = g_migrated_at;
    for (size_t i = 0; i < g_table_count; i++)
        if (g_table[i].user == user) {
            state = g_table[i].state;
            protocol = g_table[i].protocol;
            carried = g_table[i].carried;
        }
    ReleaseSRWLockShared(&g_table_lock);
    if (protocol >= 0 && protocol != SH_MODLOBBY_PROTOCOL) return SH_MODLOBBY_OTHER_VERSION;
    /* A peer carried over by a migration answers the new host's HELLO with its protocol and its state; until then,
     * or for SH_MODLOBBY_REPLY_HOLD_MS, rule H1 waits for it (the new host may not ask it for the map again).
     * A state code without a protocol byte already identifies an older pre-protocol Snapmap+. */
    if (carried && migrated_at && (protocol < 0 || state == SH_MODLOBBY_UNKNOWN)) {
        if (state != SH_MODLOBBY_UNKNOWN && protocol < 0) return SH_MODLOBBY_OTHER_VERSION;
        return (now_ms < migrated_at || now_ms - migrated_at < SH_MODLOBBY_REPLY_HOLD_MS)
            ? SH_MODLOBBY_WAIT_REPLY : SH_MODLOBBY_NO_PRODUCT;
    }
    if (m->pending) return SH_MODLOBBY_WAIT_MAP;
    /* Rule H1: the map check is answered, and a Snapmap+ joiner always sends its code before its answer. */
    if (state == SH_MODLOBBY_UNKNOWN) return SH_MODLOBBY_NO_PRODUCT;
    /* A code with no protocol: a Snapmap+ from before the protocol byte. */
    if (protocol < 0) return SH_MODLOBBY_OTHER_VERSION;
    return SH_MODLOBBY_ADMIT;
}

int sh_modlobby_removal_sentence(const sh_modlobby_member *m, int verdict, char *out, size_t cap)
{
    const char *name = m && m->name && m->name[0] ? m->name : "A player";
    if (out && cap) out[0] = 0;
    if (verdict == SH_MODLOBBY_NO_PRODUCT)
        _snprintf_s(out, cap, _TRUNCATE, "%s does not have Snapmap+, which this map needs, and was removed from the "
                    "lobby.", name);
    else if (verdict == SH_MODLOBBY_OTHER_VERSION)
        _snprintf_s(out, cap, _TRUNCATE, "%s has a different version of Snapmap+.", name);
    else
        return 0;
    return 1;
}

/* Removals in flight, by the removed peer's index. */
static struct { uint64_t user; unsigned long long at; int used, dropped; } g_removal[16];

int sh_modlobby_removal_begin(int peer, uint64_t user, unsigned long long now_ms)
{
    if (peer < 0 || peer >= 16) return 0;
    user = sh_modlobby_user_key(user);
    if (g_removal[peer].used && g_removal[peer].user == user) return 0;
    g_removal[peer].used = 1;
    g_removal[peer].user = user;
    g_removal[peer].at = now_ms;
    g_removal[peer].dropped = 0;
    return 1;
}

int sh_modlobby_removal_due(int peer, uint64_t user, int connected, unsigned long long now_ms)
{
    if (peer < 0 || peer >= 16 || !g_removal[peer].used) return 0;
    user = sh_modlobby_user_key(user);
    if (!connected || (user && user != g_removal[peer].user)) {
        memset(&g_removal[peer], 0, sizeof g_removal[peer]);
        return 0;
    }
    if (g_removal[peer].dropped || now_ms < g_removal[peer].at ||
        now_ms - g_removal[peer].at < SH_MODLOBBY_KICK_GRACE_MS) return 0;
    g_removal[peer].dropped = 1;
    return 1;
}

int sh_modlobby_removals_pending(void)
{
    for (int i = 0; i < 16; i++) if (g_removal[i].used) return 1;
    return 0;
}

void sh_modlobby_removals_clear(void) { memset(g_removal, 0, sizeof g_removal); }

int sh_modlobby_hello_newer(int host_protocol, char *out, size_t cap)
{
    if (out && cap) out[0] = 0;
    if (host_protocol <= SH_MODLOBBY_PROTOCOL) return 0;
    if (out && cap) _snprintf_s(out, cap, _TRUNCATE, "This lobby's host uses a newer Snapmap+. Run the installer to update.");
    return 1;
}

int sh_modlobby_refuse_join(int hosting_modded, int session_state, int on_invite_list)
{
    return hosting_modded && session_state > 4 && !on_invite_list;
}

int sh_modlobby_migration_action(int game_lobby, int modded, int in_match)
{
    if (!game_lobby || !modded) return SH_MODLOBBY_MIGRATION_NONE;
    return in_match ? SH_MODLOBBY_MIGRATION_LEAVE : SH_MODLOBBY_MIGRATION_GREET;
}

int sh_modlobby_active_place(int session_state, int lobby_type, int is_host, int is_peer, int peer_only)
{
    if (lobby_type != 1 && lobby_type != 2) return 0;
    /* Verify can complete during CONNECTING. IsPeer already requires a
     * connected host record. Party, idle and a promoted host do not qualify. */
    if (session_state < 4 && !(session_state == 2 && !is_host && is_peer)) return 0;
    return peer_only ? (!is_host && is_peer != 0) : (is_host != 0 || is_peer != 0);
}

int sh_modlobby_migration_clears_wait(int game_lobby, int is_host, int in_match)
{
    return game_lobby != 0 && is_host != 0 && !in_match;
}

size_t sh_modlobby_hello_frame(uint8_t *out, size_t cap, int migrated)
{
    if (!out || cap < 3) return 0;
    out[0] = SH_MODLOBBY_FRAME_HELLO;
    out[1] = (uint8_t)SH_MODLOBBY_PROTOCOL;
    out[2] = migrated ? 1u : 0u;
    return 3;
}

int sh_modlobby_hello_parse(const uint8_t *body, size_t len, int *protocol, int *migrated)
{
    /* Later protocols may append fields: only the first three bytes are this protocol's. */
    if (!body || len < 3 || body[0] != SH_MODLOBBY_FRAME_HELLO || body[1] > 63) return 0;
    if (protocol) *protocol = body[1];
    if (migrated) *migrated = body[2] & 1;
    return 1;
}

int sh_modlobby_hello_received(int sender, int host_peer, const uint8_t *body, size_t len, int *notice, int *reply,
                               char *out, size_t cap)
{
    int protocol = 0, migrated = 0;
    if (notice) *notice = 0;
    if (reply) *reply = 0;
    if (out && cap) out[0] = 0;
    if (sender < 0 || sender != host_peer || !sh_modlobby_hello_parse(body, len, &protocol, &migrated)) return 0;
    if (notice) *notice = sh_modlobby_hello_newer(protocol, out, cap);
    if (reply) *reply = migrated;
    return 1;
}

/* One pending member as the sentences say it: "Sam (42%)", "Sam (could not get it)", or "Sam". */
static void lb_member_text(const sh_modlobby_member *m, int with_parens, char *out, size_t cap)
{
    int percent, state = sh_modlobby_state_of(m->user, &percent);
    const char *name = m->name && m->name[0] ? m->name : "a player";
    if (state == SH_MODLOBBY_DOWNLOADING && percent > 0)
        _snprintf_s(out, cap, _TRUNCATE, with_parens ? "%s (%d%%)" : "%s %d%%", name, percent);
    else if (state == SH_MODLOBBY_FAILED)
        _snprintf_s(out, cap, _TRUNCATE, with_parens ? "%s (could not get it)" : "%s could not get it", name);
    else
        _snprintf_s(out, cap, _TRUNCATE, "%s", name);
}

/* The pending members joined as "A, B and C", fitting `cap` (those that do not fit: "and N more"). The number of
 * pending members is returned. */
static size_t lb_pending_list(const sh_modlobby_member *members, size_t count, int with_parens, const char *join_last,
                              char *out, size_t cap)
{
    size_t pending = 0, listed = 0, i;
    out[0] = 0;
    for (i = 0; i < count; i++) if (members[i].pending) pending++;
    for (i = 0; i < count; i++) {
        char one[96], more[32] = "";
        size_t sep, rest;
        if (!members[i].pending) continue;
        lb_member_text(&members[i], with_parens, one, sizeof one);
        rest = pending - listed - 1;
        if (rest) _snprintf_s(more, sizeof more, _TRUNCATE, " and %u more", (unsigned)rest);
        sep = listed ? (rest ? 2 : strlen(join_last)) : 0;
        if (strlen(out) + sep + strlen(one) + strlen(more) >= cap) break;
        if (listed) strcat_s(out, cap, rest ? ", " : join_last);
        strcat_s(out, cap, one);
        listed++;
    }
    if (listed < pending) {
        char more[32];
        _snprintf_s(more, sizeof more, _TRUNCATE, listed ? " and %u more" : "%u players", (unsigned)(pending - listed));
        if (strlen(out) + strlen(more) < cap) strcat_s(out, cap, more);
    }
    return pending;
}

int sh_modlobby_gate(const sh_modlobby_member *members, size_t count, char *out, size_t cap)
{
    static const char head[] = "The match starts when every player has this map's mod content. Still getting it: ";
    char list[256];
    if (out && cap) out[0] = 0;
    if (!members || !lb_pending_list(members, count, 1, " and ", list, sizeof list - sizeof head)) return 1;
    if (out && cap) _snprintf_s(out, cap, _TRUNCATE, "%s%s.", head, list);
    return 0;
}

int sh_modlobby_standins_agree(int host_stands_in, const sh_modlobby_member *members, size_t count, char *out,
                               size_t cap)
{
    char names[160] = "";
    const char *who[3] = { NULL, NULL, NULL };
    size_t n = 0, i;
    int against = host_stands_in ? SH_MODLOBBY_HOLDS : SH_MODLOBBY_STANDS_IN;
    if (out && cap) out[0] = 0;
    for (i = 0; members && i < count; i++) {
        if (sh_modlobby_state_of(members[i].user, NULL) != against) continue;
        if (n < 3) who[n] = members[i].name && members[i].name[0] ? members[i].name : "a player";
        n++;
    }
    if (!n) return 1;
    for (i = 0; i < n && i < 3; i++) {
        if (i) strncat_s(names, sizeof names, i + 1 == (n < 3 ? n : 3) && n <= 3 ? " and " : ", ", _TRUNCATE);
        strncat_s(names, sizeof names, who[i], _TRUNCATE);
    }
    if (out && cap) {
        if (host_stands_in)
            _snprintf_s(out, cap, _TRUNCATE, "The match cannot start: %s%s %s this map's mod content, which this computer "
                        "cannot get, and every player needs the same content. Ask %s to host it.", names,
                        n > 3 ? " and more" : "", n > 1 ? "have" : "has", n > 1 ? "one of them" : names);
        else
            _snprintf_s(out, cap, _TRUNCATE, "The match cannot start: %s%s cannot get some of this map's mod content, which "
                        "the mod store no longer has, and every player needs the same content.", names,
                        n > 3 ? " and more" : "");
    }
    return 0;
}

int sh_modlobby_waiting_line(const sh_modlobby_member *members, size_t count, char *out, size_t cap)
{
    static const char head[] = "Waiting for this map's mod content: ";
    char list[256];
    if (out && cap) out[0] = 0;
    if (!members || !lb_pending_list(members, count, 0, ", ", list, sizeof list - sizeof head)) return 0;
    if (out && cap) _snprintf_s(out, cap, _TRUNCATE, "%s%s.", head, list);
    return 1;
}

/* Engine side (build 13954591, both renderers): the sites are located by signature and their offsets are equal on
 * both. Every engine read and call is SEH-guarded; a failed bind installs nothing. */

/* The target of a RIP-relative operand whose opcode bytes are `opcode` at p, else NULL. */
static void *lb_rip(const uint8_t *p, const char *opcode, size_t n)
{
    int32_t d;
    if (memcmp(p, opcode, n)) return NULL;
    memcpy(&d, p + n, 4);
    return (void *)(p + n + 4 + d);
}

/* The target of a direct call (E8) at p, else NULL. */
static const void *lb_call(const uint8_t *p)
{
    int32_t d;
    if (p[0] != 0xE8) return NULL;
    memcpy(&d, p + 1, 4);
    return p + 5 + d;
}

static int lb_has(const uint8_t *from, size_t span, const char *bytes, size_t n)
{
    for (size_t i = 0; i + n <= span; i++) if (!memcmp(from + i, bytes, n)) return 1;
    return 0;
}

/* Every offset the detours, the callers and the sender rely on, in the bytes of both renderers' functions. */
const char *sh_modlobby_check_sites(const sh_modlobby_sites *s, sh_modlobby_bound *bound)
{
    void **session;
    const void *acting, *invite_match;
    const uint8_t *in_match;
    if (bound) memset(bound, 0, sizeof *bound);
    if (!s || !s->try_start || !s->controller || !s->ready || !s->peer || !s->send || !s->confirm) return "a site is missing";
    if (!s->kick || !s->drop || !s->become_host || !s->connect || !s->goodbye || !s->kicked) return "a site is missing";
    /* The sender: the session global at +0x54, the session's game lobby (vtable +0x210) at +0x76, the 0xB6 ready
     * command at +0x179, the host's own apply on the controller (shell manager +0x918) at +0x146. */
    if (!(session = (void **)lb_rip(s->send + 0x54, "\x48\x8b\x0d", 3))) return "sender +0x54: the session global";
    if (memcmp(s->send + 0x76, "\xff\x90\x10\x02\x00\x00", 6)) return "sender +0x76: the session's game lobby";
    if (memcmp(s->send + 0x179, "\xba\xb6\x00\x00\x00", 5)) return "sender +0x179: the ready command";
    if (memcmp(s->send + 0x146, "\x48\x8d\x8f\x18\x09\x00\x00", 7)) return "sender +0x146: the host's own apply";
    /* The controller's start step reads the same session, then its game lobby (session vtable +0x210) and that
     * lobby's parameters (LB_PARAMETERS, lobby vtable +0x2B8, the slot CacheReady calls): call [rax+0x210];
     * mov rcx, rax; mov rdx, [rax]; call [rdx+0x2B8]. The lobby's vtable is in rdx, not rax. */
    if (lb_rip(s->controller + 0x10, "\x48\x8b\x0d", 3) != (void *)session) return "controller +0x10: the session global";
    if (memcmp(s->controller + 0xF6, "\xff\x90\x10\x02\x00\x00\x48\x8b\xc8\x48\x8b\x10\xff\x92\xb8\x02\x00\x00", 18))
        return "controller +0xF6: the game lobby's parameters";
    /* The joiner's peer state: the acting lobby's call at +0x57, then its start byte. */
    if (!(acting = lb_call(s->peer + 0x57))) return "peer state +0x57: the acting lobby's call";
    if (memcmp(s->peer + 0x5C, "\x80\xb8\x8a\xf5\x00\x00\x00", 7)) return "peer state +0x5C: the lobby's start byte";
    /* The peer records and the users list, as the host's map confirmation and SetLobbyUserReady read them. */
    if (memcmp(s->confirm + 0x15, "\x48\x69\xdf\xb8\x04\x00\x00\x48\x03\x99\x28\xb7\x00\x00\x83\x3b\x02", 17))
        return "map confirmation +0x15: the peer records";
    if (memcmp(s->confirm + 0x28, "\x83\x7b\x04\x01", 4)) return "map confirmation +0x28: the peer's map check";
    if (!lb_has(s->ready, 0x40, "\x48\x8b\x83\x20\x4e\x00\x00", 7)) return "user ready: the users list";
    /* The kick: the reason's byte goes out as reliable 0x1B (mov r8b, 0x1b before QueueReliableMessage). */
    if (memcmp(s->kick + 0x71, "\x41\xb0\x1b", 3)) return "kick +0x71: reliable 0x1B";
    /* SetPeerConnectionState says goodbye through the same SendGoodbye the guard calls. */
    if (lb_call(s->drop + 0x10E) != (const void *)s->goodbye) return "peer state change +0x10E: SendGoodbye";
    /* BecomeHost keeps its lobby in rdi. */
    if (memcmp(s->become_host + 0x48, "\x48\x8b\xf9", 3)) return "become host +0x48: the lobby";
    /* HandleConnectionRequest: SnapMap's own refusal (parameters +0x164 == 1, session +0x3150 state > 4) and its
     * SendGoodbye; the migration invite list (+0x3170, count +0x3178, entries 0x230) and its address compare; the
     * in-match flag +0x4E12 through the migration getter. */
    if (memcmp(s->connect + 0xE1, "\x48\x8b\x07\x48\x8b\xcf\xff\x90\xb8\x02\x00\x00\x83\xb8\x64\x01\x00\x00\x01", 19))
        return "connection request +0xE1: SnapMap's join refusal";
    if (memcmp(s->connect + 0xF6, "\x48\x8b\x8f\x50\x31\x00\x00\x48\x8b\x01\xff\x50\x58\x83\xf8\x05\x7c", 17))
        return "connection request +0xF6: the session state";
    if (lb_call(s->connect + 0x134) != (const void *)s->goodbye) return "connection request +0x134: SendGoodbye";
    if (memcmp(s->connect + 0x139, "\x83\xc8\xff", 3)) return "connection request +0x139: the refusal's -1";
    if (memcmp(s->connect + 0x144, "\x8b\x9f\x78\x31\x00\x00", 6)) return "connection request +0x144: the invite count";
    if (memcmp(s->connect + 0x152, "\x4c\x69\xf0\x30\x02\x00\x00", 7)) return "connection request +0x152: the invite stride";
    if (memcmp(s->connect + 0x160, "\x48\x8b\x8f\x70\x31\x00\x00\x49\x03\xce\x48\x8b\xd6", 13))
        return "connection request +0x160: the invite list";
    if (!(invite_match = lb_call(s->connect + 0x16D))) return "connection request +0x16D: the invite compare";
    if (memcmp(s->connect + 0x1AF, "\x80\xbf\x10\x4e\x00\x00\x00", 7)) return "connection request +0x1AF: the migration flag";
    if (!(in_match = (const uint8_t *)lb_call(s->connect + 0x1BB))) return "connection request +0x1BB: the migration getter";
    if (memcmp(in_match + 0x48, "\x0f\xb6\x83\x12\x4e\x00\x00", 7)) return "migration getter +0x48: the in-match flag";
    /* HandleKickedFromLobby (session = lobby +0x3150): for generic kick (reason 0, +0x89), calls session vtable
     * +0x2B0 (1) only when partyLobby (session +0x140) is host (vtable +0x8), then unconditionally calls +0x2C8;
     * at +0x124 (reasons 1..3), both calls sit behind the same +0x140 vtable +0x8 check. */
    if (memcmp(s->kicked + 0x89, "\x48\x8d\x8b\x40\x01\x00\x00\x48\x8b\x01\xff\x50\x08\x84\xc0"
               "\x0f\x84\xa8\x00\x00\x00\xe9\x92\x00\x00\x00", 26))
        return "kicked +0x89: the generic kick leave";
    if (memcmp(s->kicked + 0x124, "\x48\x8d\x8b\x40\x01\x00\x00\x48\x8b\x01\xff\x50\x08\x84\xc0\x74\x1d\x48\x8b\x03"
               "\xba\x01\x00\x00\x00\x48\x8b\xcb\xff\x90\xb0\x02\x00\x00\x48\x8b\x03\x48\x8b\xcb\xff\x90\xc8\x02\x00\x00", 46))
        return "kicked +0x124: the session's leave";
    if (bound) {
        bound->session_slot = session;
        bound->acting_lobby = acting;
        bound->invite_match = invite_match;
    }
    return NULL;
}


#ifndef SH_MODLOBBY_PURE
#include <stdarg.h>
#include "hook.h"
#include "backend_log.h"
#include "engine_globals.h"
#include "modpublished.h"
#include "script/api/net/script_api_net.h"
#include "../fault_shield/load_screen_stop.h"

/* idLobby (the session's game lobby, session vtable +0x210). */
#define LB_TYPE          0x1E80   /* 1: a game lobby */
#define LB_HOST_PEER     0x1E90   /* a peer's index of its host (HandleReliableMsg's 0x1B check) */
#define LB_SESSION       0x3150   /* idSessionLocal *: vtable +0x58 its state */
#define LB_INVITES       0x3170   /* the migration invite list: entries LB_INVITE_SIZE */
#define LB_INVITE_COUNT  0x3178
#define LB_INVITE_SIZE   0x230
#define LB_INVITE_USER_ID 0x220   /* lobbyUserID_t inside each migration invite entry (BuildMigrationInviteList) */
#define LB_IN_MATCH      0x4E12   /* a migration began in a match (PickNewHost writes session state == 6) */
#define LB_USERS         0x4E20   /* idLobbyUser *[] */
#define LB_USER_COUNT    0x4E28
#define LB_PEERS         0xB728   /* peer records, stride LB_PEER_SIZE */
#define LB_PEER_COUNT    0xB730
#define LB_PEER_SIZE     0x4B8
#define LB_PEER_STATE    0x0      /* 2: connected */
#define LB_PEER_VERIFY   0x4      /* the map check: 0 none or answered, 1 asked, 2 sent its start */
#define LB_PARAMETERS    0x2B8    /* vtable: the launch parameters */
#define LB_PARAM_ITEM    0x550    /* parameters: the published item id (idStr) */
#define LB_PARAM_REV     0x600    /* parameters: its revision (idStr) */
#define LB_START_BYTE    0xF58A   /* the acting game lobby: a peer's start was asked (reliable 3 or 5) */
/* idLobbyUser. */
#define LU_PEER          0x10     /* its peer index in the host's lobby */
#define LU_ID            0x14     /* lobbyUserID_t: int, then a byte */
#define LU_NAME          0x681    /* the name the lobby shows */
/* idSessionLocal. */
#define SESSION_GAME_LOBBY 0x210  /* vtable: the game lobby */
#define SESSION_STATE    0x58     /* vtable: the state (above 4: loading or in a match) */
#define SESSION_LEAVE_GATE 0x140  /* member whose vtable +0x8 answers whether the leave runs (HandleKickedFromLobby) */
#define SESSION_END      0x2B0    /* vtable (session, 1) */
#define SESSION_LEAVE    0x2C8    /* vtable (session) */
#define CONTROLLER_IDLE  0        /* idLobbyController's first state, the one its pump drops a countdown to */
#define SHELL_MANAGER    0x18     /* shell: the menu manager */
#define LB_KICK_REASON   0        /* RELIABLE_KICK_PLAYER reason 0: the generic kicked dialog */
#define LB_GOODBYE_JIP   0        /* SendGoodbye reason 0, as the engine's own SnapMap join-in-progress refusal sends */
#define LB_MAX_PEERS     16

typedef void (*lb_screen_fn)(void *screen);
typedef void (*lb_controller_fn)(int *controller);
typedef void (*lb_ready_fn)(void *lobby, uint64_t user, int command);
typedef unsigned long long (*lb_peer_fn)(void *session);
typedef unsigned long long (*lb_send_fn)(void *screen, unsigned command);
typedef void *(*lb_lobby_of_fn)(void *session);
typedef void (*lb_kick_fn)(void *lobby, int peer, int reason);
typedef void (*lb_drop_fn)(void *lobby, int peer, int state, const char *goodbye, char skip_goodbye, char flag);
typedef void (*lb_become_host_fn)(void *lobby);
typedef int (*lb_connect_fn)(void *lobby, void *msg, void *address, int peer);
typedef void (*lb_goodbye_fn)(void *lobby, void *address, const char *message, int reason, char once);
typedef unsigned char (*lb_invite_match_fn)(void *entry, void *address);

static struct {
    const uint8_t *site_try, *site_controller, *site_ready, *site_peer, *send, *site_become, *site_connect;
    void *orig_try, *orig_controller, *orig_ready, *orig_peer, *orig_become, *orig_connect;
    void **session_slot, **shell_slot;
    lb_lobby_of_fn acting_lobby;
    lb_kick_fn kick;
    lb_drop_fn drop;
    lb_goodbye_fn goodbye;
    lb_invite_match_fn invite_match;
    volatile LONG ready;
    char line[256];
    int line_shown;
    ULONGLONG line_at;
    char item[128], rev[128];       /* the lobby map the host's table belongs to */
    /* Host: the peers greeted in this epoch (a migration or another map starts a new one), and whether the epoch
     * follows a migration. */
    void *hello_lobby;
    uint32_t greeted;
    int hello_migrated;
    /* Joiner: the last state code sent, keyed to the modded lobby map it belongs to; HELLO requests for main thread. */
    char join_item[128], join_rev[128];
    volatile LONG last_code, reply_due, newer_due;
    /* Every side: the lobby a modded match left because its host did (once per migration). */
    void *left_lobby;
} g_lb;

static void lb_logf(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(line, sizeof line, _TRUNCATE, fmt, ap);
    va_end(ap);
    backend_log(line);
}

static void *lb_game_lobby(void)
{
    __try {
        void *session = g_lb.session_slot ? *g_lb.session_slot : NULL;
        return session ? ((void *(*)(void *))(*(void ***)session)[SESSION_GAME_LOBBY / sizeof(void *)])(session) : NULL;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return NULL; }
}

/* A native idStr's text into `out` (length at +8, data at +0x10). */
static int lb_idstr(const uint8_t *s, char *out, size_t cap)
{
    out[0] = 0;
    __try {
        int length = *(const int *)(s + 8);
        const char *data = *(const char *const *)(s + 0x10);
        if (length < 0 || (size_t)length >= cap || (length && !data)) return 0;
        memcpy(out, data, (size_t)length);
        out[length] = 0;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; return 0; }
}

static int lb_is_host(void *lobby)
{
    __try { return lobby && ((unsigned char (*)(void *))(*(void ***)lobby)[1])(lobby) != 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static int lb_int(void *lobby, size_t off)
{
    __try { return lobby ? *(const int *)((const uint8_t *)lobby + off) : -1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

/* A game lobby's published map: its item and revision from the launch parameters. */
static int lb_lobby_ids(void *lobby, char *item, size_t icap, char *rev, size_t rcap)
{
    const uint8_t *parameters = NULL;
    item[0] = rev[0] = 0;
    if (!lobby || lb_int(lobby, LB_TYPE) != 1) return 0;
    __try {
        parameters = ((const uint8_t *(*)(void *))(*(void ***)lobby)[LB_PARAMETERS / sizeof(void *)])(lobby);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return parameters && lb_idstr(parameters + LB_PARAM_ITEM, item, icap) && lb_idstr(parameters + LB_PARAM_REV, rev, rcap);
}

/* A game lobby (host or peer) whose map a gate of this process saw with content rows: its item and revision. */
static int lb_lobby_modded(void *lobby, char *item, size_t icap, char *rev, size_t rcap)
{
    return lb_lobby_ids(lobby, item, icap, rev, rcap) && sh_modpub_lobby_map_modded(item, rev);
}

/* This machine hosts a game lobby whose map a gate saw with content rows: its item and revision. */
static int lb_hosting_modded(void *lobby, char *item, size_t icap, char *rev, size_t rcap)
{
    item[0] = rev[0] = 0;
    return lb_is_host(lobby) && lb_lobby_modded(lobby, item, icap, rev, rcap);
}

static int lb_in_match(void *lobby)
{
    __try { return lobby && *((const uint8_t *)lobby + LB_IN_MATCH) != 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static void *lb_session_of(void *lobby)
{
    __try { return lobby ? *(void **)((uint8_t *)lobby + LB_SESSION) : NULL; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return NULL; }
}

static int lb_session_state(void *lobby)
{
    void *session = lb_session_of(lobby);
    __try { return session ? ((int (*)(void *))(*(void ***)session)[SESSION_STATE / sizeof(void *)])(session) : -1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

int sh_modlobby_scope_state(void)
{
    void *lobby;
    int state, peers = 0;
    if (!InterlockedCompareExchange(&g_lb.ready, 0, 0)) return -1;
    lobby = lb_game_lobby();
    if (!lobby) return -1;
    if (lb_in_match(lobby)) return 1;
    __try {
        int count = *(const int *)((const uint8_t *)lobby + LB_PEER_COUNT);
        if (count > 0 && count <= 64) peers = 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { peers = 0; }
    if (peers) return 1;
    state = lb_session_state(lobby);
    if (state < 0) return -1;
    if (state == 4 || state == 5 || state == 6) return 1;
    if (state == 2 || state == 7) return 2;
    return 0;
}

int sh_modlobby_session_item(char *item, size_t cap)
{
    char rev[128];
    if (!item || !cap) return 0;
    item[0] = 0;
    if (sh_modlobby_scope_state() != 1) return 0;
    if (!lb_lobby_ids(lb_game_lobby(), item, cap, rev, sizeof rev) || !item[0]) { item[0] = 0; return 0; }
    return 1;
}

int sh_modlobby_in_lobby(void)
{
    void *lobby;
    int in = 0, state;
    if (!InterlockedCompareExchange(&g_lb.ready, 0, 0)) return 0;
    lobby = lb_game_lobby();
    if (!lobby) return 0;
    if (lb_in_match(lobby)) return 1;
    __try {
        int count = *(const int *)((const uint8_t *)lobby + LB_PEER_COUNT);
        in = count > 0 && count <= 64;
    } __except (EXCEPTION_EXECUTE_HANDLER) { in = 0; }
    if (in) return 1;
    state = lb_session_state(lobby);
    return state == 4;
}

static int lb_peer_connected(void *lobby, int p)
{
    __try {
        const uint8_t *lb = (const uint8_t *)lobby;
        const uint8_t *peers = *(const uint8_t *const *)(lb + LB_PEERS);
        int count = *(const int *)(lb + LB_PEER_COUNT);
        return peers && p >= 0 && p < count && count <= 64 &&
               *(const int *)(peers + (size_t)p * LB_PEER_SIZE + LB_PEER_STATE) == 2;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static uint64_t lb_user_id_at(const uint8_t *p)
{
    return sh_modlobby_user_key((uint64_t)*(const uint32_t *)p | ((uint64_t)p[4] << 32));
}

static uint64_t lb_user_id(const uint8_t *user)
{
    return lb_user_id_at(user + LU_ID);
}

static size_t lb_carried_add(uint64_t *out, size_t n, size_t cap, uint64_t id)
{
    id = sh_modlobby_user_key(id);
    if (!id || n >= cap) return n;
    for (size_t i = 0; i < n; i++) if (out[i] == id) return n;
    out[n++] = id;
    return n;
}

/* The peer index of the lobby's user `id` (LU_PEER), -1 when the lobby has no such user. */
static int lb_user_peer(void *lobby, uint64_t id)
{
    id = sh_modlobby_user_key(id);
    __try {
        const uint8_t *lb = (const uint8_t *)lobby;
        void *const *users = *(void *const *const *)(lb + LB_USERS);
        int count = *(const int *)(lb + LB_USER_COUNT);
        for (int u = 0; users && u < count && u < 64; u++) {
            const uint8_t *user = (const uint8_t *)users[u];
            if (user && lb_user_id(user) == id) return *(const int *)(user + LU_PEER);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return -1;
}

/* The host lobby's members: each connected peer, pending while it has not answered the map check, named by its user. */
static size_t lb_members(void *lobby, sh_modlobby_member *out, char (*names)[64], size_t cap)
{
    size_t n = 0;
    __try {
        const uint8_t *lb = (const uint8_t *)lobby;
        const uint8_t *peers = *(const uint8_t *const *)(lb + LB_PEERS);
        int peer_count = *(const int *)(lb + LB_PEER_COUNT);
        void *const *users = *(void *const *const *)(lb + LB_USERS);
        int user_count = *(const int *)(lb + LB_USER_COUNT);
        for (int p = 0; peers && p < peer_count && n < cap; p++) {
            const uint8_t *peer = peers + (size_t)p * LB_PEER_SIZE;
            if (*(const int *)(peer + LB_PEER_STATE) != 2) continue;
            memset(&out[n], 0, sizeof out[n]);
            names[n][0] = 0;
            out[n].pending = *(const int *)(peer + LB_PEER_VERIFY) == 1;
            out[n].peer = p;
            for (int u = 0; users && u < user_count; u++) {
                const uint8_t *user = (const uint8_t *)users[u];
                if (!user || *(const int *)(user + LU_PEER) != p) continue;
                out[n].user = lb_user_id(user);
                strncpy_s(names[n], 64, (const char *)(user + LU_NAME), _TRUNCATE);
                break;
            }
            out[n].name = names[n];
            n++;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return n;
}

/* Reap departed/replaced removal slots and force-drop any kicked peer still connected past the 5 s grace. */
static void lb_reap_removals(void *lobby, const sh_modlobby_member *members, size_t n, unsigned long long now)
{
    for (int p = 0; p < LB_MAX_PEERS; p++) {
        uint64_t user = 0;
        int connected = lb_peer_connected(lobby, p);
        if (!connected) g_lb.greeted &= ~(1u << p);
        for (size_t i = 0; i < n; i++) if (members[i].peer == p) user = members[i].user;
        if (sh_modlobby_removal_due(p, user, connected, now)) {
            lb_logf("MODS: lobby: peer %d is still connected 5 s after its kick; dropping it", p);
            __try { g_lb.drop(lobby, p, 0, "This map needs Snapmap+.", 0, 0); }
            __except (EXCEPTION_EXECUTE_HANDLER) { backend_log("MODS: lobby: the forced drop faulted"); }
        }
    }
}

/* Rule H1 and the protocol check on the host's modded lobby: removes (kicks) each member that has no Snapmap+ or
 * another version, once, with the host's notice, and marks those a migration still waits for as pending so the
 * gate's sentence names them. 1 when no member is being removed or waited for. */
static int lb_admit(void *lobby, sh_modlobby_member *members, size_t n, unsigned long long now)
{
    int clear = 1;
    lb_reap_removals(lobby, members, n, now);
    for (size_t i = 0; i < n; i++) {
        int verdict = sh_modlobby_verdict(&members[i], now);
        if (verdict == SH_MODLOBBY_WAIT_REPLY) { members[i].pending = 1; clear = 0; continue; }
        if (verdict != SH_MODLOBBY_NO_PRODUCT && verdict != SH_MODLOBBY_OTHER_VERSION) continue;
        clear = 0;
        if (sh_modlobby_removal_begin(members[i].peer, members[i].user, now)) {
            char sentence[256];
            sh_modlobby_removal_sentence(&members[i], verdict, sentence, sizeof sentence);
            lb_logf("MODS: lobby: removing peer %d (%s)", members[i].peer,
                    verdict == SH_MODLOBBY_NO_PRODUCT ? "no Snapmap+" : "another Snapmap+ version");
            __try { g_lb.kick(lobby, members[i].peer, LB_KICK_REASON); }
            __except (EXCEPTION_EXECUTE_HANDLER) { backend_log("MODS: lobby: the kick faulted"); }
            sh_modpublished_notice(sentence);
        }
    }
    if (sh_modlobby_removals_pending()) clear = 0;
    return clear;
}

/* Reset member states and pending removals when the hosted (item, rev) changes. */
static void lb_host_epoch_sync(const char *item, const char *rev)
{
    if (strcmp(item, g_lb.item) || strcmp(rev, g_lb.rev)) {
        /* Another map: what members said was about the last one. */
        sh_modlobby_forget();
        sh_modlobby_removals_clear();
        strcpy_s(g_lb.item, sizeof g_lb.item, item);
        strcpy_s(g_lb.rev, sizeof g_lb.rev, rev);
        g_lb.hello_lobby = NULL;
    }
}

/* The host's decision: 1 when the start may run (not a modded map's lobby we host, or everyone answered). */
static int lb_host_may_start(const char *where)
{
    sh_modlobby_member members[8];
    char names[8][64], item[128], rev[128], sentence[256];
    void *lobby = lb_game_lobby();
    size_t n;
    int content, admitted;
    if (!lb_hosting_modded(lobby, item, sizeof item, rev, sizeof rev)) return 1;
    lb_host_epoch_sync(item, rev);
    /* Every player plays the same bytes. A host whose copy stands in for content some player could get waits for it
     * (its cause's sentence); one that stands in only for content nobody can get starts, solo or with joiners that
     * compose the same stand-ins. */
    content = sh_modpub_lobby_host_content(item, rev, sentence, sizeof sentence);
    if (content == SH_MODPUB_HOST_REFUSED) {
        lb_logf("MODS: lobby: the %s of '%s' waits: this computer lacks content a player could get", where, item);
        sh_modpublished_notice(sentence);
        return 0;
    }
    n = lb_members(lobby, members, names, 8);
    /* Rule H1: a peer that answered the map check with no Snapmap+ code is removed, and the start waits until it is
     * gone (the countdown's end too: a vanilla joiner who answered during the countdown). */
    admitted = lb_admit(lobby, members, n, GetTickCount64());
    if (!sh_modlobby_gate(members, n, sentence, sizeof sentence)) {
        lb_logf("MODS: lobby: the %s of '%s' waits: a player has not got the map's mod content yet", where, item);
        sh_modpublished_notice(sentence);
        return 0;
    }
    if (!admitted) {
        lb_logf("MODS: lobby: the %s of '%s' waits: a player without this Snapmap+ is being removed", where, item);
        return 0;
    }
    if (!sh_modlobby_standins_agree(content == SH_MODPUB_HOST_SHARED, members, n, sentence, sizeof sentence)) {
        lb_logf("MODS: lobby: the %s of '%s' is refused: a player's content and this computer's differ", where, item);
        sh_modpublished_notice(sentence);
        return 0;
    }
    if (content == SH_MODPUB_HOST_SHARED)
        lb_logf("MODS: lobby: the %s of '%s' runs with stand-ins for content no player can get", where, item);
    return 1;
}

/* idMenuScreen_Shell_SnapmapLobby::TryToStartMatch (the lobby's Start, and the Update that starts after a kick). */
static void lb_try_detour(void *screen)
{
    int pass = 1;
    if (InterlockedCompareExchange(&g_lb.ready, 0, 0)) {
        __try { pass = lb_host_may_start("start"); }
        __except (EXCEPTION_EXECUTE_HANDLER) { backend_log("MODS: lobby: the start gate faulted; the start runs"); pass = 1; }
    }
    if (pass) ((lb_screen_fn)g_lb.orig_try)(screen);
}

/* The lobby controller's start step, at the countdown's end: a player who joined during the countdown has not got the
 * content, or has no Snapmap+, so the countdown goes back to idle, as the controller's own pump drops it when players
 * leave. */
static void lb_controller_detour(int *controller)
{
    int pass = 1;
    if (InterlockedCompareExchange(&g_lb.ready, 0, 0)) {
        __try { pass = lb_host_may_start("countdown"); if (!pass && controller) *controller = CONTROLLER_IDLE; }
        __except (EXCEPTION_EXECUTE_HANDLER) { backend_log("MODS: lobby: the countdown gate faulted; the start runs"); pass = 1; }
    }
    if (pass) ((lb_controller_fn)g_lb.orig_controller)(controller);
}

/* idLobby::SetLobbyUserReady on the host: a product joiner's protocol or state code. The ready command (reliable
 * 0xB6) reaches it inside idLobby::HandleReliableMsg on the same thread (idCommonLocal +0x3D8, the shell's +0x70
 * handler, the controller's apply), so the transport's record names the sending peer; a code counts only when the
 * user it names is that peer's. The engine applies the bytes it knows and ignores ours; it runs unchanged for every
 * byte. */
static void lb_ready_detour(void *lobby, uint64_t user, int command)
{
    if (InterlockedCompareExchange(&g_lb.ready, 0, 0) && command > 2) {
        int protocol = -1, is_state = sh_modlobby_decode((unsigned)command, NULL, NULL);
        int is_protocol = sh_modlobby_decode_protocol((unsigned)command, &protocol);
        if (is_state || is_protocol) {
            uint64_t uid = sh_modlobby_user_key(user);
            void *from_lobby = NULL;
            int sender = sh_script_net_current_sender(&from_lobby);
            int known = from_lobby != NULL;
            int owner = lb_user_peer(lobby, uid);
            if (known && from_lobby != lobby) owner = -2;   /* a code over another lobby names none of this one's users */
            if (!sh_modlobby_sender_owns(known, sender, owner)) {
                if (user != uid)
                    lb_logf("MODS: lobby: ignored code 0x%02x for member %010llx (raw %016llx) from peer %d "
                            "(the member is peer %d's)",
                            (unsigned)command, (unsigned long long)uid, (unsigned long long)user, sender, owner);
                else
                    lb_logf("MODS: lobby: ignored code 0x%02x for member %010llx from peer %d "
                            "(the member is peer %d's)",
                            (unsigned)command, (unsigned long long)uid, sender, owner);
            } else if (is_protocol) {
                sh_modlobby_note_protocol(uid, protocol);
                lb_logf("MODS: lobby: member %010llx runs co-op protocol %d", (unsigned long long)uid, protocol);
            } else {
                sh_modlobby_note(uid, (unsigned)command);
                lb_logf("MODS: lobby: member %010llx reports content code 0x%02x",
                        (unsigned long long)uid, (unsigned)command);
            }
        }
    }
    ((lb_ready_fn)g_lb.orig_ready)(lobby, user, command);
}

/* idSessionLocal::State_Game_Lobby_Peer: a joiner whose content is still downloading must not load. */
static unsigned long long lb_peer_detour(void *session)
{
    if (InterlockedCompareExchange(&g_lb.ready, 0, 0)) {
        __try {
            uint8_t *lobby = g_lb.acting_lobby ? (uint8_t *)g_lb.acting_lobby(session) : NULL;
            if (lobby && lobby[LB_START_BYTE] && sh_modpub_joiner_start_held()) lobby[LB_START_BYTE] = 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) { backend_log("MODS: lobby: the joiner's start guard faulted"); }
    }
    return ((lb_peer_fn)g_lb.orig_peer)(session);
}

/* Leave the session the way the engine leaves on a generic kick (HandleKickedFromLobby +0x89): set the graceful
 * end flag (vt+0x2B0(1)) when partyLobby (session+0x140) is host, then always leave through vt+0x2C8 so both party
 * hosts and party peers exit cleanly. Then show `notice`. */
static void lb_leave(void *lobby, const char *notice)
{
    void *session = lb_session_of(lobby);
    g_lb.left_lobby = lobby;
    if (!session) return;
    __try {
        void *gate = (uint8_t *)session + SESSION_LEAVE_GATE;
        if (((unsigned char (*)(void *))(*(void ***)gate)[1])(gate))
            ((void (*)(void *, int))(*(void ***)session)[SESSION_END / sizeof(void *)])(session, 1);
        ((void (*)(void *))(*(void ***)session)[SESSION_LEAVE / sizeof(void *)])(session);
    } __except (EXCEPTION_EXECUTE_HANDLER) { backend_log("MODS: lobby: leaving the session faulted"); }
    if (notice) sh_modpublished_notice(notice);
}

/* idLobby::BecomeHost, after the engine's own: this PC took over a lobby whose host left (the migration update calls
 * it only then). BecomeHost calls idLobby::Shutdown(lobby, 1) which clears peers[] and users[] while keeping the
 * migration invite list (+0x3170), so carried-over remote users are captured before orig_become and supplemented
 * from the invite list (+0x220) afterward. In a modded map's lobby the members' answers were the old host's, so the
 * start waits for each to answer again; in a modded map's match the scripts ran on the host that left, so it ends. */
static void lb_become_host_detour(void *lobby)
{
    char item[128], rev[128];
    int action = SH_MODLOBBY_MIGRATION_NONE;
    uint64_t carried[LB_MAX_PEERS];
    size_t n = 0;
    if (InterlockedCompareExchange(&g_lb.ready, 0, 0)) {
        __try {
            const uint8_t *lb = (const uint8_t *)lobby;
            void *const *users = *(void *const *const *)(lb + LB_USERS);
            int count = *(const int *)(lb + LB_USER_COUNT);
            for (int u = 0; users && u < count && u < 64 && n < LB_MAX_PEERS; u++) {
                const uint8_t *user = (const uint8_t *)users[u];
                if (user && *(const int *)(user + LU_PEER) >= 0)
                    n = lb_carried_add(carried, n, LB_MAX_PEERS, lb_user_id(user));
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) { n = 0; }
    }
    ((lb_become_host_fn)g_lb.orig_become)(lobby);
    if (!InterlockedCompareExchange(&g_lb.ready, 0, 0) || !lb_is_host(lobby)) return;
    item[0] = rev[0] = 0;
    {
        int is_game = lb_int(lobby, LB_TYPE) == 1;
        int in_match = lb_in_match(lobby);
        if (sh_modlobby_migration_clears_wait(is_game, 1, in_match)) {
            g_lb.line_at = 0;
            sh_modpub_lobby_migrated();
        }
        __try {
            action = sh_modlobby_migration_action(is_game,
                                                  lb_lobby_modded(lobby, item, sizeof item, rev, sizeof rev),
                                                  in_match);
        } __except (EXCEPTION_EXECUTE_HANDLER) { action = SH_MODLOBBY_MIGRATION_NONE; }
    }
    if (action == SH_MODLOBBY_MIGRATION_LEAVE) {
        lb_logf("MODS: lobby: became host of '%s' during its match; the match ends", item);
        lb_leave(lobby, SH_MODLOBBY_HOST_LEFT);
    } else if (action == SH_MODLOBBY_MIGRATION_GREET) {
        __try {
            const uint8_t *lb = (const uint8_t *)lobby;
            const uint8_t *invites = *(const uint8_t *const *)(lb + LB_INVITES);
            int icount = *(const int *)(lb + LB_INVITE_COUNT);
            for (int i = 0; invites && i < icount && i < 64 && n < LB_MAX_PEERS; i++) {
                uint64_t id = lb_user_id_at(invites + (size_t)i * LB_INVITE_SIZE + LB_INVITE_USER_ID);
                n = lb_carried_add(carried, n, LB_MAX_PEERS, id);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        sh_modlobby_removals_clear();
        sh_modlobby_migration_begin(carried, n, GetTickCount64());   /* forgets the old host's answers */
        strcpy_s(g_lb.item, sizeof g_lb.item, item);
        strcpy_s(g_lb.rev, sizeof g_lb.rev, rev);
        g_lb.hello_lobby = lobby;
        g_lb.greeted = 0;
        g_lb.hello_migrated = 1;
        lb_logf("MODS: lobby: became host of '%s'; the start waits for %u carried-over players to answer",
                item, (unsigned)n);
    }
}

/* The migration invite list holds the peer at `address` (the engine's own compare). */
static int lb_on_invite_list(void *lobby, void *address)
{
    __try {
        uint8_t *entries = *(uint8_t **)((uint8_t *)lobby + LB_INVITES);
        int count = *(const int *)((const uint8_t *)lobby + LB_INVITE_COUNT);
        for (int i = 0; entries && i < count && i < 64; i++)
            if (g_lb.invite_match(entries + (size_t)i * LB_INVITE_SIZE, address)) return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return 0;
}

/* idLobby::HandleConnectionRequest, before the engine's own: no one joins a modded map's match in progress. Stock
 * SnapMap refuses the same (match parameters +0x164 == 1, session state above 4); this holds when that does not. */
static int lb_connect_detour(void *lobby, void *msg, void *address, int peer)
{
    if (InterlockedCompareExchange(&g_lb.ready, 0, 0)) {
        char item[128], rev[128];
        int refuse = 0;
        __try {
            if (lb_hosting_modded(lobby, item, sizeof item, rev, sizeof rev))
                refuse = sh_modlobby_refuse_join(1, lb_session_state(lobby), lb_on_invite_list(lobby, address));
        } __except (EXCEPTION_EXECUTE_HANDLER) { refuse = 0; }
        if (refuse) {
            lb_logf("MODS: lobby: refused a connection to the match of '%s' in progress", item);
            __try {
                g_lb.goodbye(lobby, address, "This Snapmap+ match cannot be joined while it is running.", LB_GOODBYE_JIP, 0);
            } __except (EXCEPTION_EXECUTE_HANDLER) { backend_log("MODS: lobby: the goodbye faulted"); }
            return -1;
        }
    }
    return ((lb_connect_fn)g_lb.orig_connect)(lobby, msg, address, peer);
}

/* A product control frame (scope 0 of reliable 0x32), on the thread of HandleReliableMsg: the main thread acts. */
static void lb_product_frame(int sender, const uint8_t *body, size_t len)
{
    void *lobby = NULL;
    int notice = 0, reply = 0;
    char sentence[128];
    (void)sh_script_net_current_sender(&lobby);
    if (!lobby || lb_is_host(lobby)) return;
    if (!sh_modlobby_hello_received(sender, lb_int(lobby, LB_HOST_PEER), body, len, &notice, &reply, sentence,
                                    sizeof sentence))
        return;
    if (notice) InterlockedExchange(&g_lb.newer_due, 1);
    if (reply) InterlockedExchange(&g_lb.reply_due, 1);
}

static void lb_send_raw(unsigned code)
{
    /* The screen's own sender reads only the screen's menu manager (+0x18, else +0x20's): the shell's. */
    void *fake[5] = { 0 };
    __try {
        void *shell = g_lb.shell_slot ? *g_lb.shell_slot : NULL;
        fake[3] = shell ? *(void **)((uint8_t *)shell + SHELL_MANAGER) : NULL;
        if (!fake[3]) return;
        if (((lb_send_fn)g_lb.send)(fake, code))
            lb_logf("MODS: lobby: told the host code 0x%02x", code);
    } __except (EXCEPTION_EXECUTE_HANDLER) { backend_log("MODS: lobby: sending the content state faulted"); }
}

void sh_modlobby_send(unsigned code)
{
    if (!InterlockedCompareExchange(&g_lb.ready, 0, 0) || !g_lb.send || code <= 2) return;
    /* The protocol goes ahead of every state code on the same ordered channel, so a host that sees the code has
     * already seen which Snapmap+ sent it. */
    lb_send_raw(SH_MODLOBBY_CODE_PROTOCOL + SH_MODLOBBY_PROTOCOL);
    lb_send_raw(code);
    InterlockedExchange(&g_lb.last_code, (LONG)code);
}

/* Every side: a modded map's match whose host left ends (the new host's at once, in BecomeHost; each peer's when its
 * lobby marks the migration as begun in a match). */
static void lb_host_left_tick(void *lobby)
{
    char item[128], rev[128];
    if (!lobby || !lb_in_match(lobby)) { if (g_lb.left_lobby == lobby) g_lb.left_lobby = NULL; return; }
    if (g_lb.left_lobby == lobby || !lb_lobby_modded(lobby, item, sizeof item, rev, sizeof rev)) return;
    lb_logf("MODS: lobby: the host of '%s' left during its match; the match ends", item);
    lb_leave(lobby, SH_MODLOBBY_HOST_LEFT);
}

/* The joiner: clears stale cached state/HELLO requests outside a peer game lobby, and answers a HELLO's requests. */
static void lb_joiner_tick(void *lobby)
{
    char item[128], rev[128];
    if (!lobby || lb_is_host(lobby)) {
        g_lb.join_item[0] = g_lb.join_rev[0] = 0;
        InterlockedExchange(&g_lb.last_code, 0);
        InterlockedExchange(&g_lb.reply_due, 0);
        if (!lobby) InterlockedExchange(&g_lb.newer_due, 0);
        return;
    }
    if (!lb_lobby_modded(lobby, item, sizeof item, rev, sizeof rev)) {
        if (g_lb.join_item[0]) {
            g_lb.join_item[0] = g_lb.join_rev[0] = 0;
            InterlockedExchange(&g_lb.last_code, 0);
        }
    } else if (strcmp(item, g_lb.join_item) || strcmp(rev, g_lb.join_rev)) {
        if (g_lb.join_item[0]) InterlockedExchange(&g_lb.last_code, 0);
        strcpy_s(g_lb.join_item, sizeof g_lb.join_item, item);
        strcpy_s(g_lb.join_rev, sizeof g_lb.join_rev, rev);
    }
    if (InterlockedExchange(&g_lb.newer_due, 0)) {
        char sentence[128];
        sh_modlobby_hello_newer(SH_MODLOBBY_PROTOCOL + 1, sentence, sizeof sentence);
        sh_modpublished_notice(sentence);
    }
    if (InterlockedExchange(&g_lb.reply_due, 0)) {
        LONG code = InterlockedCompareExchange(&g_lb.last_code, 0, 0);
        /* A HELLO can arrive after the native Verify or a role change
         * cleared last_code. Only replay a fully gated matching selection. */
        if (code <= 2 && g_lb.join_item[0] && sh_modpub_lobby_replay()) {
            int status = sh_modpub_lobby_host_content(g_lb.join_item, g_lb.join_rev, NULL, 0);
            if (status == SH_MODPUB_HOST_WHOLE) code = SH_MODLOBBY_CODE_HOLDS;
            if (status == SH_MODPUB_HOST_SHARED) code = SH_MODLOBBY_CODE_STANDS_IN;
        }
        if (code > 2) sh_modlobby_send((unsigned)code);
    }
}

/* The host of a modded lobby: greets each connected peer once per epoch, removes, and drops a removed peer still
 * connected after the grace. */
static void lb_host_tick(void *lobby, unsigned long long now)
{
    sh_modlobby_member members[8];
    char names[8][64];
    size_t n = lb_members(lobby, members, names, 8);
    uint8_t body[8];
    size_t len;
    if (g_lb.hello_lobby != lobby) { g_lb.hello_lobby = lobby; g_lb.greeted = 0; g_lb.hello_migrated = 0; }
    len = sh_modlobby_hello_frame(body, sizeof body, g_lb.hello_migrated);
    for (size_t i = 0; i < n; i++) {
        int p = members[i].peer;
        if (p < 0 || p >= LB_MAX_PEERS || (g_lb.greeted & (1u << p))) continue;
        if (sh_script_net_send_product(lobby, p, body, len)) g_lb.greeted |= 1u << p;
    }
    (void)lb_admit(lobby, members, n, now);
}

static void lb_map_cancel(int aborting)
{
    if (!InterlockedCompareExchange(&g_lb.ready, 0, 0)) return;
    g_lb.line_at = 0;
    if (aborting && g_lb.line_shown) {
        sh_modpublished_lobby_line(NULL);
        g_lb.line_shown = 0;
        g_lb.line[0] = 0;
    }
}

void sh_modlobby_poll(void)
{
    sh_modlobby_member members[8];
    char names[8][64], item[128], rev[128], line[256];
    void *lobby;
    size_t n;
    ULONGLONG now = GetTickCount64();
    if (!InterlockedCompareExchange(&g_lb.ready, 0, 0) || now - g_lb.line_at < 250) return;
    g_lb.line_at = now;
    lobby = lb_game_lobby();
    __try {
        lb_host_left_tick(lobby);
        lb_joiner_tick(lobby);
    } __except (EXCEPTION_EXECUTE_HANDLER) { backend_log("MODS: lobby: the lobby tick faulted"); }
    if (!lb_hosting_modded(lobby, item, sizeof item, rev, sizeof rev)) {
        if (g_lb.item[0]) {
            sh_modlobby_forget();
            sh_modlobby_removals_clear();
            g_lb.item[0] = g_lb.rev[0] = 0;
            g_lb.hello_lobby = NULL;
        }
        if (g_lb.line_shown) { sh_modpublished_lobby_line(NULL); g_lb.line_shown = 0; g_lb.line[0] = 0; }
        return;
    }
    lb_host_epoch_sync(item, rev);
    __try { lb_host_tick(lobby, now); }
    __except (EXCEPTION_EXECUTE_HANDLER) { backend_log("MODS: lobby: the host's admission tick faulted"); }
    n = lb_members(lobby, members, names, 8);
    for (size_t i = 0; i < n; i++)
        if (sh_modlobby_verdict(&members[i], now) == SH_MODLOBBY_WAIT_REPLY) members[i].pending = 1;
    if (sh_modlobby_waiting_line(members, n, line, sizeof line)) {
        if (!g_lb.line_shown || strcmp(line, g_lb.line)) {
            sh_modpublished_lobby_line(line);
            strcpy_s(g_lb.line, sizeof g_lb.line, line);
            g_lb.line_shown = 1;
        }
    } else if (g_lb.line_shown) {
        sh_modpublished_lobby_line(NULL);
        g_lb.line_shown = 0;
        g_lb.line[0] = 0;
    }
}

static const uint8_t *lb_site(const sig_result *results, size_t count, const uint8_t *base, const char *name)
{
    const uint8_t *site = NULL;
    for (size_t i = 0; i < count; i++) if (results[i].name && !strcmp(results[i].name, name)) {
        if (site || results[i].status != SIG_OK || !results[i].addr || results[i].addr != (uintptr_t)base + results[i].rva)
            return NULL;
        site = (const uint8_t *)results[i].addr;
    }
    return site;
}

static int lb_bind(const sig_result *results, size_t count, const uint8_t *base)
{
    sh_modlobby_sites sites;
    sh_modlobby_bound bound;
    const char *failed;
    memset(&sites, 0, sizeof sites);
    g_lb.site_try = sites.try_start = lb_site(results, count, base, "SnapmapLobbyTryToStartMatch");
    g_lb.site_controller = sites.controller = lb_site(results, count, base, "LobbyControllerStartMatch");
    g_lb.site_ready = sites.ready = lb_site(results, count, base, "LobbySetUserReady");
    g_lb.site_peer = sites.peer = lb_site(results, count, base, "SessionStateGameLobbyPeer");
    g_lb.send = sites.send = lb_site(results, count, base, "SnapmapLobbySendReadyCommand");
    sites.confirm = lb_site(results, count, base, "LobbyPeerConfirmsMap");
    sites.kick = lb_site(results, count, base, "LobbyKickPeer");
    sites.drop = lb_site(results, count, base, "LobbySetPeerConnectionState");
    g_lb.site_become = sites.become_host = lb_site(results, count, base, "LobbyBecomeHost");
    g_lb.site_connect = sites.connect = lb_site(results, count, base, "LobbyHandleConnectionRequest");
    sites.goodbye = lb_site(results, count, base, "LobbySendGoodbye");
    sites.kicked = lb_site(results, count, base, "SessionHandleKickedFromLobby");
    __try { failed = sh_modlobby_check_sites(&sites, &bound); }
    __except (EXCEPTION_EXECUTE_HANDLER) { failed = "a site's bytes could not be read"; }
    if (failed) {
        lb_logf("MODS: lobby: the co-op lobby check '%s' did not hold", failed);
        return 0;
    }
    g_lb.session_slot = bound.session_slot;
    g_lb.acting_lobby = (lb_lobby_of_fn)bound.acting_lobby;
    g_lb.invite_match = (lb_invite_match_fn)bound.invite_match;
    g_lb.kick = (lb_kick_fn)sites.kick;
    g_lb.drop = (lb_drop_fn)sites.drop;
    g_lb.goodbye = (lb_goodbye_fn)sites.goodbye;
    g_lb.shell_slot = (void **)glb_resolve(base, "shell_ptr_slot", NULL);
    if (!g_lb.shell_slot) backend_log("MODS: lobby: the shell global did not resolve");
    return g_lb.shell_slot != NULL;
}

#define LB_HOOKS 6

int sh_modlobby_install(const sig_result *results, size_t count, const uint8_t *module_base)
{
    void **orig[LB_HOOKS];
    if (InterlockedCompareExchange(&g_lb.ready, 0, 0)) return 1;
    if (!results || !module_base || !lb_bind(results, count, module_base)) {
        backend_log("MODS: lobby: the co-op lobby sites did not verify; lobbies run as the engine runs them");
        memset(&g_lb, 0, sizeof g_lb);
        return 0;
    }
    /* The reliable transport the lobby speaks through: product frames out, each reliable message's sender in. */
    if (!sh_script_net_bind_lobby_transport(module_base)) {
        backend_log("MODS: lobby: the reliable transport did not bind; lobbies run as the engine runs them");
        memset(&g_lb, 0, sizeof g_lb);
        return 0;
    }
    sh_script_net_set_product_receiver(lb_product_frame);
    /* Every window is whole, position-independent instructions (detour_windows_test). */
    g_lb.orig_try = hook_prepare((void *)g_lb.site_try, (void *)lb_try_detour, 16);
    g_lb.orig_controller = hook_prepare((void *)g_lb.site_controller, (void *)lb_controller_detour, 16);
    g_lb.orig_ready = hook_prepare((void *)g_lb.site_ready, (void *)lb_ready_detour, 18);
    g_lb.orig_peer = hook_prepare((void *)g_lb.site_peer, (void *)lb_peer_detour, 16);
    g_lb.orig_become = hook_prepare((void *)g_lb.site_become, (void *)lb_become_host_detour, 17);
    g_lb.orig_connect = hook_prepare((void *)g_lb.site_connect, (void *)lb_connect_detour, 21);
    orig[0] = &g_lb.orig_try; orig[1] = &g_lb.orig_controller; orig[2] = &g_lb.orig_ready;
    orig[3] = &g_lb.orig_peer; orig[4] = &g_lb.orig_become; orig[5] = &g_lb.orig_connect;
    for (size_t i = 0; i < LB_HOOKS; i++) if (!*orig[i]) goto failed;
    for (size_t i = 0; i < LB_HOOKS; i++) if (hook_commit(*orig[i]) != B2_PATCH_OK) goto failed;
    (void)sh_load_screen_stop_add_map_end(lb_map_cancel);
    InterlockedExchange(&g_lb.ready, 1);
    backend_log("MODS: lobby: co-op lobbies for modded maps installed (the host's start waits for every player's map "
                "content and removes players without this Snapmap+; a joiner downloads in the lobby; a host "
                "migration checks every player again)");
    return 1;
failed:
    for (size_t i = LB_HOOKS; i-- > 0;) if (*orig[i]) (void)hook_unpatch(*orig[i]);
    sh_script_net_set_product_receiver(NULL);
    memset(&g_lb, 0, sizeof g_lb);
    backend_log("MODS: lobby: the co-op lobby hooks could not be installed; lobbies run as the engine runs them");
    return 0;
}
#endif

#ifdef SH_MODLOBBY_TESTING
void sh_modlobby_test_reset(void) { sh_modlobby_forget(); sh_modlobby_removals_clear(); }
#endif
