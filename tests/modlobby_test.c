/* modlobby_test -- a co-op lobby for a modded map (modlobby.h): the state codes a joiner sends in the ready
 * command's ignored bytes, the host's table of what members said, the host's start decision and its sentence, and
 * the host's waiting line. The engine binding is not linked (SH_MODLOBBY_PURE). */
#include <stdio.h>
#include <string.h>
#include "../src/backend/modlobby.h"

static int g_failed, g_checks;
#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)

static void codes(void)
{
    int state = -1, percent = -1;
    printf("-- the codes live in the bytes the engine ignores, and decode back\n");
    /* The engine's ready command applies 0 toggle, 1 set and 2 unset: none of them is ours. */
    for (unsigned b = 0; b <= 2; b++) CHECK(!sh_modlobby_decode(b, &state, &percent));
    CHECK(!sh_modlobby_decode(0x7F, NULL, NULL) && !sh_modlobby_decode(0xE5, NULL, NULL) && !sh_modlobby_decode(0xFF, NULL, NULL));
    CHECK(sh_modlobby_progress_code(0, 0) == SH_MODLOBBY_CODE_PROGRESS);
    CHECK(sh_modlobby_progress_code(42, 100) == SH_MODLOBBY_CODE_PROGRESS + 40);   /* steps of 5 % */
    CHECK(sh_modlobby_progress_code(300, 100) == SH_MODLOBBY_CODE_PROGRESS + 100);
    CHECK(sh_modlobby_decode(SH_MODLOBBY_CODE_PROGRESS + 40, &state, &percent) && state == SH_MODLOBBY_DOWNLOADING && percent == 40);
    CHECK(sh_modlobby_decode(SH_MODLOBBY_CODE_HOLDS, &state, &percent) && state == SH_MODLOBBY_HOLDS);
    CHECK(sh_modlobby_decode(SH_MODLOBBY_CODE_FAILED, &state, &percent) && state == SH_MODLOBBY_FAILED);
    for (unsigned b = 3; b < 256; b++) {
        int s;
        if (sh_modlobby_decode(b, &s, NULL)) CHECK(b >= SH_MODLOBBY_CODE_PROGRESS);
    }
}

static void table(void)
{
    int percent;
    printf("-- the host keeps what each member said last; an engine byte is never a state\n");
    sh_modlobby_test_reset();
    CHECK(sh_modlobby_state_of(7, &percent) == SH_MODLOBBY_UNKNOWN);
    sh_modlobby_note(7, 1);                                  /* an engine READY_SET */
    CHECK(sh_modlobby_state_of(7, &percent) == SH_MODLOBBY_UNKNOWN);
    sh_modlobby_note(7, SH_MODLOBBY_CODE_PROGRESS + 25);
    CHECK(sh_modlobby_state_of(7, &percent) == SH_MODLOBBY_DOWNLOADING && percent == 25);
    sh_modlobby_note(7, SH_MODLOBBY_CODE_HOLDS);
    CHECK(sh_modlobby_state_of(7, &percent) == SH_MODLOBBY_HOLDS);
    for (uint64_t u = 100; u < 140; u++) sh_modlobby_note(u, SH_MODLOBBY_CODE_FAILED);   /* the table stays bounded */
    CHECK(sh_modlobby_state_of(139, NULL) == SH_MODLOBBY_FAILED);
    sh_modlobby_forget();
    CHECK(sh_modlobby_state_of(139, NULL) == SH_MODLOBBY_UNKNOWN);
}

static void gate(void)
{
    char out[256];
    sh_modlobby_member m[5] = {
        { "Sam", 1, 1 }, { "Alex", 2, 0 }, { "Robin", 3, 1 }, { "", 4, 1 }, { "Kai", 5, 0 },
    };
    printf("-- the host's start: held while a member has not answered the map check, with one sentence\n");
    sh_modlobby_test_reset();
    CHECK(sh_modlobby_gate(NULL, 0, out, sizeof out) == 1 && !out[0]);
    CHECK(sh_modlobby_gate(&m[1], 1, out, sizeof out) == 1);                 /* everyone answered */
    sh_modlobby_note(1, SH_MODLOBBY_CODE_PROGRESS + 40);
    sh_modlobby_note(3, SH_MODLOBBY_CODE_FAILED);
    CHECK(sh_modlobby_gate(m, 5, out, sizeof out) == 0);
    CHECK(!strcmp(out, "The match starts when every player has this map's mod content. Still getting it: "
                       "Sam (40%), Robin (could not get it) and a player."));
    CHECK(strlen(out) < 256);
    /* A member who said it holds the content but has not answered yet (its CacheReady runs) is still waited for. */
    sh_modlobby_note(1, SH_MODLOBBY_CODE_HOLDS);
    CHECK(sh_modlobby_gate(m, 1, out, sizeof out) == 0 && strstr(out, "Still getting it: Sam.") != NULL);

    printf("-- the host's waiting line names each member still getting the content\n");
    sh_modlobby_test_reset();
    sh_modlobby_note(1, SH_MODLOBBY_CODE_PROGRESS + 40);
    CHECK(sh_modlobby_waiting_line(m, 3, out, sizeof out) == 1);
    CHECK(!strcmp(out, "Waiting for this map's mod content: Sam 40%, Robin."));
    CHECK(sh_modlobby_waiting_line(&m[1], 1, out, sizeof out) == 0 && !out[0]);
    sh_modlobby_test_reset();
    sh_modlobby_note(1, SH_MODLOBBY_CODE_PROGRESS);
    CHECK(sh_modlobby_waiting_line(m, 1, out, sizeof out) && !strstr(out, "0%"));

    printf("-- long names give way to \"and N more\" within the dialog's 255 bytes\n");
    {
        static char names[8][64];
        sh_modlobby_member many[8];
        for (int i = 0; i < 8; i++) {
            memset(names[i], 'n', 60); names[i][60] = 0; names[i][0] = (char)('A' + i);
            many[i].name = names[i]; many[i].user = 50 + (uint64_t)i; many[i].pending = 1;
        }
        CHECK(sh_modlobby_gate(many, 8, out, sizeof out) == 0 && strlen(out) < 256 && strstr(out, "more.") != NULL);
    }
}

/* Every player plays the same bytes; stand-ins for content nobody can get are the same everywhere. */
static void standins(void)
{
    char out[256];
    int state = -1;
    sh_modlobby_member m[3] = { { "Sam", 1, 0 }, { "Alex", 2, 0 }, { "Robin", 3, 0 } };
    printf("-- the host and its joiners play the same content: stand-ins for what nobody can get, or the content\n");
    sh_modlobby_test_reset();
    CHECK(sh_modlobby_decode(SH_MODLOBBY_CODE_STANDS_IN, &state, NULL) && state == SH_MODLOBBY_STANDS_IN);
    /* solo: nothing to agree with */
    CHECK(sh_modlobby_standins_agree(1, NULL, 0, out, sizeof out) == 1 && !out[0]);
    CHECK(sh_modlobby_standins_agree(0, NULL, 0, out, sizeof out) == 1);
    /* the host stands in; joiners that stand in alike, or said nothing, agree */
    sh_modlobby_note(1, SH_MODLOBBY_CODE_STANDS_IN);
    CHECK(sh_modlobby_standins_agree(1, m, 3, out, sizeof out) == 1 && !out[0]);
    /* a joiner holds the real content the host cannot get: the start is refused, naming it */
    sh_modlobby_note(2, SH_MODLOBBY_CODE_HOLDS);
    CHECK(sh_modlobby_standins_agree(1, m, 3, out, sizeof out) == 0);
    CHECK(!strcmp(out, "The match cannot start: Alex has this map's mod content, which this computer cannot get, and "
                       "every player needs the same content. Ask Alex to host it.") || (printf("%s\n", out), 0));
    sh_modlobby_note(3, SH_MODLOBBY_CODE_HOLDS);
    CHECK(sh_modlobby_standins_agree(1, m, 3, out, sizeof out) == 0 && strstr(out, "Alex and Robin have") &&
          strstr(out, "Ask one of them to host it.") && strlen(out) < 256);
    /* the host holds the content; a joiner standing in for it cannot play the same bytes */
    CHECK(sh_modlobby_standins_agree(0, m, 3, out, sizeof out) == 0 && strstr(out, "Sam cannot get some of this map's") &&
          strlen(out) < 256);
    sh_modlobby_note(1, SH_MODLOBBY_CODE_HOLDS);
    CHECK(sh_modlobby_standins_agree(0, m, 3, out, sizeof out) == 1);
    sh_modlobby_test_reset();
}

static void protocol(void)
{
    int p = -1;
    printf("-- the protocol byte: 0x40 + n, apart from the state codes and the engine's bytes\n");
    for (unsigned b = 0; b <= 2; b++) CHECK(!sh_modlobby_decode_protocol(b, &p));
    CHECK(sh_modlobby_decode_protocol(SH_MODLOBBY_CODE_PROTOCOL, &p) && p == 0);
    CHECK(sh_modlobby_decode_protocol(SH_MODLOBBY_CODE_PROTOCOL + SH_MODLOBBY_PROTOCOL, &p) && p == SH_MODLOBBY_PROTOCOL);
    CHECK(sh_modlobby_decode_protocol(SH_MODLOBBY_CODE_PROTOCOL + 63, &p) && p == 63);
    CHECK(!sh_modlobby_decode_protocol(SH_MODLOBBY_CODE_PROTOCOL - 1, NULL));
    CHECK(!sh_modlobby_decode_protocol(SH_MODLOBBY_CODE_PROTOCOL + 64, NULL));
    for (unsigned b = 0; b < 256; b++)   /* no byte is both a protocol and a state */
        CHECK(!(sh_modlobby_decode_protocol(b, NULL) && sh_modlobby_decode(b, NULL, NULL)));
    sh_modlobby_test_reset();
    CHECK(sh_modlobby_protocol_of(9) == -1);
    sh_modlobby_note_protocol(9, 1);
    CHECK(sh_modlobby_protocol_of(9) == 1);
    sh_modlobby_note(9, SH_MODLOBBY_CODE_HOLDS);   /* the state joins the same row */
    CHECK(sh_modlobby_protocol_of(9) == 1 && sh_modlobby_state_of(9, NULL) == SH_MODLOBBY_HOLDS);
    sh_modlobby_note_protocol(9, 64);              /* out of range: ignored */
    CHECK(sh_modlobby_protocol_of(9) == 1);
    sh_modlobby_test_reset();
}

static void rule_h1(void)
{
    char out[256];
    sh_modlobby_member vanilla = { "Pat", 21, 0, 2 }, plus = { "Sam", 22, 0, 3 }, asking = { "Lee", 23, 1, 4 };
    sh_modlobby_member older = { "Old", 24, 0, 5 }, newer = { "New", 25, 0, 6 }, nobody = { "", 0, 0, 7 };
    printf("-- rule H1: a member that answered the map check with no Snapmap+ code is removed\n");
    sh_modlobby_test_reset();
    /* A Snapmap+ joiner sends its protocol and a state before its answer: admitted. */
    sh_modlobby_note(22, SH_MODLOBBY_PROTOCOL + SH_MODLOBBY_CODE_PROTOCOL);   /* the engine's ready byte: no state */
    sh_modlobby_note_protocol(22, SH_MODLOBBY_PROTOCOL);
    sh_modlobby_note(22, SH_MODLOBBY_CODE_HOLDS);
    CHECK(sh_modlobby_verdict(&plus, 1000) == SH_MODLOBBY_ADMIT);
    /* A vanilla joiner answers the map check with no code: removed, with the host's sentence. */
    CHECK(sh_modlobby_verdict(&vanilla, 1000) == SH_MODLOBBY_NO_PRODUCT);
    CHECK(sh_modlobby_removal_sentence(&vanilla, SH_MODLOBBY_NO_PRODUCT, out, sizeof out));
    CHECK(!strcmp(out, "Pat does not have Snapmap+, which this map needs, and was removed from the lobby."));
    /* Still asked for the map: it waits (the code may still come), never removed. The countdown's end asks again. */
    CHECK(sh_modlobby_verdict(&asking, 1000) == SH_MODLOBBY_WAIT_MAP);
    asking.pending = 0;   /* it answered during the countdown, still with no code */
    CHECK(sh_modlobby_verdict(&asking, 1001) == SH_MODLOBBY_NO_PRODUCT);
    sh_modlobby_note_protocol(23, SH_MODLOBBY_PROTOCOL);
    sh_modlobby_note(23, SH_MODLOBBY_CODE_PROGRESS + 50);   /* a Snapmap+ joiner still downloading */
    CHECK(sh_modlobby_verdict(&asking, 1002) == SH_MODLOBBY_ADMIT);
    /* Another protocol, either way: another version. A state with no protocol: a Snapmap+ before the protocol. */
    sh_modlobby_note_protocol(24, 0);
    sh_modlobby_note(24, SH_MODLOBBY_CODE_HOLDS);
    CHECK(sh_modlobby_verdict(&older, 1000) == SH_MODLOBBY_OTHER_VERSION);
    sh_modlobby_note_protocol(25, SH_MODLOBBY_PROTOCOL + 1);
    CHECK(sh_modlobby_verdict(&newer, 1000) == SH_MODLOBBY_OTHER_VERSION);
    newer.pending = 1;    /* a known other protocol is removed even before its answer */
    CHECK(sh_modlobby_verdict(&newer, 1000) == SH_MODLOBBY_OTHER_VERSION);
    sh_modlobby_note(26, SH_MODLOBBY_CODE_HOLDS);
    {
        sh_modlobby_member legacy = { "Leg", 26, 0, 8 };
        CHECK(sh_modlobby_verdict(&legacy, 1000) == SH_MODLOBBY_OTHER_VERSION);
    }
    CHECK(sh_modlobby_removal_sentence(&older, SH_MODLOBBY_OTHER_VERSION, out, sizeof out));
    CHECK(!strcmp(out, "Old has a different version of Snapmap+."));
    CHECK(sh_modlobby_removal_sentence(&nobody, SH_MODLOBBY_OTHER_VERSION, out, sizeof out));
    CHECK(!strcmp(out, "A player has a different version of Snapmap+."));
    CHECK(!sh_modlobby_removal_sentence(&plus, SH_MODLOBBY_ADMIT, out, sizeof out) && out[0] == 0);
    /* A peer with no user yet is never removed. */
    CHECK(sh_modlobby_verdict(&nobody, 1000) == SH_MODLOBBY_WAIT_MAP);
    sh_modlobby_test_reset();
}

static void removal(void)
{
    printf("-- a removed peer is kicked once; still connected 5 s later it is dropped, once\n");
    sh_modlobby_test_reset();
    CHECK(!sh_modlobby_removals_pending());
    CHECK(sh_modlobby_removal_begin(2, 21, 10000));
    CHECK(!sh_modlobby_removal_begin(2, 21, 10250));   /* the next tick does not kick again */
    CHECK(sh_modlobby_removals_pending());              /* the start waits for it to be gone */
    CHECK(!sh_modlobby_removal_due(2, 21, 1, 10000 + SH_MODLOBBY_KICK_GRACE_MS - 1));
    CHECK(sh_modlobby_removal_due(2, 21, 1, 10000 + SH_MODLOBBY_KICK_GRACE_MS));
    CHECK(!sh_modlobby_removal_due(2, 21, 1, 10000 + SH_MODLOBBY_KICK_GRACE_MS + 250));   /* dropped once */
    CHECK(sh_modlobby_removal_due(2, 0, 0, 20000) == 0 && !sh_modlobby_removals_pending());  /* gone: forgotten */
    /* A peer that left on its own after the kick is forgotten, never dropped. */
    CHECK(sh_modlobby_removal_begin(3, 31, 10000));
    CHECK(!sh_modlobby_removal_due(3, 31, 0, 12000));
    CHECK(!sh_modlobby_removal_due(3, 31, 1, 20000));
    /* The slot taken by another member before the grace ends: the newcomer is not dropped. */
    CHECK(sh_modlobby_removal_begin(4, 41, 10000));
    CHECK(!sh_modlobby_removal_due(4, 42, 1, 20000));
    CHECK(!sh_modlobby_removals_pending());
    /* A kicked peer whose user left the list (user 0) but stays connected is still dropped. */
    CHECK(sh_modlobby_removal_begin(5, 51, 10000));
    CHECK(sh_modlobby_removal_due(5, 0, 1, 15000));
    /* Clock earlier than removal timestamp does not underflow and trigger an early drop. */
    CHECK(sh_modlobby_removal_begin(6, 61, 10000));
    CHECK(!sh_modlobby_removal_due(6, 61, 1, 9000));
    CHECK(!sh_modlobby_removal_begin(-1, 1, 0) && !sh_modlobby_removal_begin(16, 1, 0));
    sh_modlobby_test_reset();
    CHECK(!sh_modlobby_removals_pending());
}

static void attribution(void)
{
    printf("-- a code counts only from the peer that owns the user it names\n");
    CHECK(sh_modlobby_sender_owns(1, 2, 2));       /* peer 2 reports its own user */
    CHECK(!sh_modlobby_sender_owns(1, 3, 2));      /* peer 3 names peer 2's user: spoofed */
    CHECK(!sh_modlobby_sender_owns(1, 2, -1));     /* a user the lobby does not have */
    CHECK(!sh_modlobby_sender_owns(1, 2, -2));     /* a code over another lobby */
    CHECK(!sh_modlobby_sender_owns(1, -1, -1));
    CHECK(sh_modlobby_sender_owns(0, -1, -1));     /* no network sender: the host's own apply */
}

static void migration(void)
{
    const uint64_t carried[2] = { 31, 32 };
    sh_modlobby_member a = { "Ann", 31, 0, 1 }, b = { "Ben", 32, 0, 2 }, c = { "Cy", 33, 0, 3 };
    uint8_t frame[8];
    char out[128];
    int protocol, migrated, notice, reply;
    printf("-- a host migration in the lobby: forget, greet, hold the start, remove the silent after 10 s\n");
    sh_modlobby_test_reset();
    /* Before the migration both had answered the old host. */
    sh_modlobby_note_protocol(31, SH_MODLOBBY_PROTOCOL);
    sh_modlobby_note(31, SH_MODLOBBY_CODE_HOLDS);
    CHECK(sh_modlobby_migration_action(1, 1, 0) == SH_MODLOBBY_MIGRATION_GREET);
    sh_modlobby_migration_begin(carried, 2, 50000);
    CHECK(sh_modlobby_state_of(31, NULL) == SH_MODLOBBY_UNKNOWN);   /* the old host's answers are gone */
    /* H1 is suspended for carried-over peers: they wait (their map check is not asked again). */
    CHECK(sh_modlobby_verdict(&a, 50000) == SH_MODLOBBY_WAIT_REPLY);
    CHECK(sh_modlobby_verdict(&b, 59999) == SH_MODLOBBY_WAIT_REPLY);
    /* Ann answers the HELLO with protocol and state: admitted. Ben stays silent: removed after 10 s. */
    sh_modlobby_note_protocol(31, SH_MODLOBBY_PROTOCOL);
    sh_modlobby_note(31, SH_MODLOBBY_CODE_HOLDS);
    CHECK(sh_modlobby_verdict(&a, 52000) == SH_MODLOBBY_ADMIT);
    CHECK(sh_modlobby_verdict(&b, 50000 + SH_MODLOBBY_REPLY_HOLD_MS) == SH_MODLOBBY_NO_PRODUCT);
    /* A protocol alone is not an answer; a state without a protocol identifies a pre-protocol Snapmap+. */
    sh_modlobby_note_protocol(32, SH_MODLOBBY_PROTOCOL);
    CHECK(sh_modlobby_verdict(&b, 51000) == SH_MODLOBBY_WAIT_REPLY);
    CHECK(sh_modlobby_verdict(&b, 49000) == SH_MODLOBBY_WAIT_REPLY);   /* earlier clock never underflows */
    {
        const uint64_t legacy_carried[1] = { 34 };
        sh_modlobby_member leg = { "Leg", 34, 0, 4 };
        sh_modlobby_migration_begin(legacy_carried, 1, 50000);
        sh_modlobby_note(34, SH_MODLOBBY_CODE_HOLDS);
        CHECK(sh_modlobby_verdict(&leg, 51000) == SH_MODLOBBY_OTHER_VERSION);
        CHECK(sh_modlobby_verdict(&leg, 65000) == SH_MODLOBBY_OTHER_VERSION);
        sh_modlobby_migration_begin(carried, 2, 50000);
    }
    /* A newcomer after the migration is under rule H1 as usual. */
    CHECK(sh_modlobby_verdict(&c, 51000) == SH_MODLOBBY_NO_PRODUCT);
    /* The HELLO frame: [kind][protocol][flags], the migrated flag set. */
    CHECK(sh_modlobby_hello_frame(frame, sizeof frame, 1) == 3);
    CHECK(frame[0] == SH_MODLOBBY_FRAME_HELLO && frame[1] == SH_MODLOBBY_PROTOCOL && frame[2] == 1);
    CHECK(sh_modlobby_hello_frame(frame, 2, 1) == 0);
    CHECK(sh_modlobby_hello_parse(frame, 3, &protocol, &migrated) && protocol == SH_MODLOBBY_PROTOCOL && migrated == 1);
    /* The joiner answers its host's HELLO after a migration (sends protocol and state again); another peer's is
     * ignored. */
    CHECK(sh_modlobby_hello_received(0, 0, frame, 3, &notice, &reply, out, sizeof out) && reply && !notice);
    CHECK(!sh_modlobby_hello_received(2, 0, frame, 3, &notice, &reply, out, sizeof out) && !reply);
    CHECK(!sh_modlobby_hello_received(-1, -1, frame, 3, &notice, &reply, out, sizeof out));
    sh_modlobby_hello_frame(frame, sizeof frame, 0);
    CHECK(sh_modlobby_hello_received(0, 0, frame, 3, &notice, &reply, out, sizeof out) && !reply && !notice);
    sh_modlobby_test_reset();
    CHECK(sh_modlobby_verdict(&b, 51000) == SH_MODLOBBY_NO_PRODUCT);   /* the hold ends with the lobby */
}

static void skew(void)
{
    uint8_t frame[8];
    char out[128];
    int notice, reply;
    printf("-- protocol skew: a joiner told its host is newer, nothing for an older or equal host\n");
    CHECK(!sh_modlobby_hello_newer(SH_MODLOBBY_PROTOCOL, out, sizeof out) && out[0] == 0);
    CHECK(!sh_modlobby_hello_newer(SH_MODLOBBY_PROTOCOL - 1, out, sizeof out));
    CHECK(sh_modlobby_hello_newer(SH_MODLOBBY_PROTOCOL + 1, out, sizeof out));
    CHECK(!strcmp(out, "This lobby's host uses a newer Snapmap+. Run the installer to update."));
    frame[0] = SH_MODLOBBY_FRAME_HELLO; frame[1] = SH_MODLOBBY_PROTOCOL + 1; frame[2] = 0; frame[3] = 0xAA;
    CHECK(sh_modlobby_hello_received(1, 1, frame, 4, &notice, &reply, out, sizeof out) && notice && !reply);
    CHECK(!strcmp(out, "This lobby's host uses a newer Snapmap+. Run the installer to update."));
    frame[1] = 64;   /* not a protocol */
    CHECK(!sh_modlobby_hello_parse(frame, 3, NULL, NULL));
    frame[0] = 0x02;
    frame[1] = 1;
    CHECK(!sh_modlobby_hello_parse(frame, 3, NULL, NULL));
    CHECK(!sh_modlobby_hello_parse(frame, 2, NULL, NULL));
}

static void in_match_and_jip(void)
{
    printf("-- a host migration in a modded match ends it; a join in progress is refused\n");
    CHECK(sh_modlobby_migration_action(1, 1, 1) == SH_MODLOBBY_MIGRATION_LEAVE);
    CHECK(sh_modlobby_migration_action(1, 0, 1) == SH_MODLOBBY_MIGRATION_NONE);   /* a vanilla map's match */
    CHECK(sh_modlobby_migration_action(0, 1, 1) == SH_MODLOBBY_MIGRATION_NONE);   /* the party lobby */
    CHECK(sh_modlobby_migration_action(1, 0, 0) == SH_MODLOBBY_MIGRATION_NONE);
    CHECK(!strcmp(SH_MODLOBBY_HOST_LEFT, "The host left, so the match ended."));
    /* Session states 5 (loading) and 6 (in a match) refuse a requester not on the migration invite list. */
    CHECK(sh_modlobby_refuse_join(1, 5, 0));
    CHECK(sh_modlobby_refuse_join(1, 6, 0));
    CHECK(!sh_modlobby_refuse_join(1, 6, 1));   /* a peer of the match reconnecting after a migration */
    CHECK(!sh_modlobby_refuse_join(1, 4, 0));   /* the game lobby: joining is the lobby's business */
    CHECK(!sh_modlobby_refuse_join(0, 6, 0));   /* a vanilla map: the engine's own rules */
}

static void user_key_masking(void)
{
    const uint64_t clean = 0x00000001be9536beULL;
    const uint64_t dirty_proto = 0xFFFF0001be9536beULL;
    const uint64_t dirty_state = 0x007FF601be9536beULL;
    const uint64_t dirty_query = 0xABCDEF01be9536beULL;
    const uint64_t dirty_zero  = 0x7FF61E0000000000ULL;
    sh_modlobby_member m = { "Joiner", clean, 0, 0 };
    sh_modlobby_member m_dirty = { "Joiner", dirty_query, 0, 0 };
    sh_modlobby_member m_zero = { "Nobody", dirty_zero, 0, 1 };
    int percent = -1;

    printf("-- 40-bit lobbyUserID_t masking: dirty upper 24 bits match clean 40-bit member keys\n");
    CHECK(sh_modlobby_user_key(0x7FF61E01be9536beULL) == clean);
    CHECK(sh_modlobby_user_key(0x000000FFFFFFFFFFULL) == 0x000000FFFFFFFFFFULL);
    CHECK(sh_modlobby_user_key(0xFFFFFFFFFFFFFFFFULL) == 0x000000FFFFFFFFFFULL);
    CHECK(sh_modlobby_user_key(dirty_zero) == 0);

    /* Regression: host receives reliable 0xB6 with uninitialized stack bytes in RDX[63:40];
     * verdict looks up the clean 40-bit key from idLobbyUser and must admit, not kick. */
    sh_modlobby_test_reset();
    sh_modlobby_note_protocol(dirty_proto, SH_MODLOBBY_PROTOCOL);
    sh_modlobby_note(dirty_state, SH_MODLOBBY_CODE_HOLDS);
    CHECK(sh_modlobby_protocol_of(clean) == SH_MODLOBBY_PROTOCOL);
    CHECK(sh_modlobby_protocol_of(dirty_query) == SH_MODLOBBY_PROTOCOL);
    CHECK(sh_modlobby_state_of(clean, &percent) == SH_MODLOBBY_HOLDS && percent == 100);
    CHECK(sh_modlobby_state_of(dirty_query, NULL) == SH_MODLOBBY_HOLDS);
    CHECK(sh_modlobby_verdict(&m, 1000) == SH_MODLOBBY_ADMIT);
    CHECK(sh_modlobby_verdict(&m_dirty, 1000) == SH_MODLOBBY_ADMIT);
    CHECK(sh_modlobby_verdict(&m_zero, 1000) == SH_MODLOBBY_WAIT_MAP);

    /* Host migration: dirty carried-over key matches clean member lookup and dirty reply. */
    {
        const uint64_t carried[2] = { 0xAA550001be9536beULL, dirty_zero };
        sh_modlobby_migration_begin(carried, 2, 50000);
        CHECK(sh_modlobby_verdict(&m, 51000) == SH_MODLOBBY_WAIT_REPLY);
        sh_modlobby_note_protocol(0x11223301be9536beULL, SH_MODLOBBY_PROTOCOL);
        sh_modlobby_note(0x44556601be9536beULL, SH_MODLOBBY_CODE_HOLDS);
        CHECK(sh_modlobby_verdict(&m, 52000) == SH_MODLOBBY_ADMIT);
    }

    /* Removals: dirty upper bits deduplicate the same peer's kick and match on grace expiry. */
    sh_modlobby_test_reset();
    CHECK(sh_modlobby_removal_begin(2, 0xDEAD0001be9536beULL, 10000));
    CHECK(!sh_modlobby_removal_begin(2, clean, 10250));
    CHECK(sh_modlobby_removal_due(2, 0xBEEF0001be9536beULL, 1, 10000 + SH_MODLOBBY_KICK_GRACE_MS));
    CHECK(sh_modlobby_removal_begin(3, 0x12340001be9536beULL, 20000));
    CHECK(!sh_modlobby_removal_due(3, 0x12340001be9536bfULL, 1, 30000));
    sh_modlobby_test_reset();
}

static void disband_and_lobby_place(void)
{
    printf("-- disbanded party / BecomeHost: active_place distinguishes host replay from joiner peer holds\n");
    /* A connected game peer can Verify before the session leaves CONNECTING. */
    for (int s = 0; s < 4; s++) {
        CHECK(!sh_modlobby_active_place(s, 1, 1, 0, 0));
        CHECK(sh_modlobby_active_place(s, 1, 0, 1, 1) == (s == 2));
        CHECK(!sh_modlobby_active_place(s, 1, 0, 0, 1));
        CHECK(!sh_modlobby_active_place(s, 1, 1, 1, 1));
    }
    /* partyLobby (type 0) is never a game lobby even at state 4. */
    CHECK(!sh_modlobby_active_place(4, 0, 1, 0, 0));
    CHECK(!sh_modlobby_active_place(4, 0, 0, 1, 1));
    /* Shut-down gameLobby (neither host nor peer) is inactive. */
    CHECK(!sh_modlobby_active_place(4, 1, 0, 0, 0));
    CHECK(!sh_modlobby_active_place(4, 1, 0, 0, 1));
    /* Connected joiner (is_host=0, is_peer=1) in GAME_LOBBY (4): active for both general and peer_only checks. */
    CHECK(sh_modlobby_active_place(4, 1, 0, 1, 0));
    CHECK(sh_modlobby_active_place(4, 1, 0, 1, 1));
    /* Party disbanded (GDM 0x88) + PrePickNewHost -> BecomeHost promotes client (is_host=1, is_peer=0):
     * general lobby check stays active (host replay), while peer_only immediately reports 0 so joiner holds unwind. */
    CHECK(sh_modlobby_active_place(4, 1, 1, 0, 0));
    CHECK(!sh_modlobby_active_place(4, 1, 1, 0, 1));
    /* Dedicated lobby (type 2) obeys the same peer/host distinction. */
    CHECK(sh_modlobby_active_place(4, 2, 0, 1, 1));
    CHECK(!sh_modlobby_active_place(4, 2, 1, 0, 1));

    /* BecomeHost in the SnapMap lobby clears any pre-migration joiner wait spinner for both modded and vanilla maps,
     * before SetupMapInfo cancels screen+0x1E8 and early-exits via ApplyCachedMapInfo. */
    CHECK(sh_modlobby_migration_clears_wait(1, 1, 0));
    CHECK(!sh_modlobby_migration_clears_wait(0, 1, 0));   /* partyLobby */
    CHECK(!sh_modlobby_migration_clears_wait(1, 0, 0));   /* not host */
    CHECK(!sh_modlobby_migration_clears_wait(1, 1, 1));   /* in match (leaves instead) */
}

int main(void)
{
    codes();
    table();
    gate();
    standins();
    protocol();
    rule_h1();
    removal();
    attribution();
    migration();
    skew();
    in_match_and_jip();
    user_key_masking();
    disband_and_lobby_place();
    printf("modlobby_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
