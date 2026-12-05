/* modlobby_sites_test.c -- the co-op lobby's bind checks (sh_modlobby_check_sites) against each build 13954591
 * executable given on the command line: the twelve lobby signatures resolve at their recorded RVAs, every byte check
 * holds on the executable's own code (also with the six detours' stolen windows written over), the callers' targets
 * agree with one another, and a changed byte at the controller's lobby-parameters call, the kick's message type, the
 * join refusal or the in-match flag is refused and named. Run via run-tests.ps1 with -Doom / -DoomAlt. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <process.h>
#include "signatures.h"
#include "host_image.h"
#include "modlobby.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

#include "image_map.h"

static const uint8_t *site(const uint8_t *base, const sig_result *results, size_t n, const char *name, int vulkan)
{
    const sig_result *r = sig_lookup(results, n, name);
    const sig_entry *e = NULL;
    size_t i;
    for (i = 0; BACKEND_ENGINE_SIGNATURES[i].name; i++)
        if (!strcmp(BACKEND_ENGINE_SIGNATURES[i].name, name)) { e = &BACKEND_ENGINE_SIGNATURES[i]; break; }
    CHECK(e != NULL && r != NULL);
    if (!e || !r) return NULL;
    CHECK(r->status == SIG_OK && r->rva == (vulkan ? e->rva_vk : e->rva_gl));
    if (r->status != SIG_OK) { printf("  %s: %s\n", name, sig_status_reason(r->status)); return NULL; }
    return base + r->rva;
}

/* What a detour leaves in its window: a jump, then the window's remaining bytes as the hook pads them. */
static void write_over(uint8_t *at, size_t stolen)
{
    memset(at, 0xCC, stolen);
    at[0] = 0xFF; at[1] = 0x25; memset(at + 2, 0, 4);   /* jmp [rip+0] */
}

static void check_image(const char *path)
{
    wchar_t wide[MAX_PATH];
    uint8_t *base = test_image_read(path, NULL, NULL);
    const sh_build_identity *identity;
    sig_result *results;
    size_t n, cap = sig_db_count();
    sh_modlobby_sites s;
    sh_modlobby_bound bound;
    const char *failed;
    if (!base) { printf("FAIL cannot map %s\n", path); g_fail = 1; return; }
    MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH);
    identity = sh_host_test_bind_image(base, wide);
    if (!identity) { printf("FAIL %s is not a supported executable\n", path); g_fail = 1; free(base); return; }
    printf("image %s: %s\n", path, identity->label);
    results = (sig_result *)calloc(cap, sizeof *results);
    if (!results) { g_fail = 1; free(base); return; }
    n = sig_resolve_all(base, results, cap);
    s.try_start = site(base, results, n, "SnapmapLobbyTryToStartMatch", identity->vulkan);
    s.controller = site(base, results, n, "LobbyControllerStartMatch", identity->vulkan);
    s.ready = site(base, results, n, "LobbySetUserReady", identity->vulkan);
    s.peer = site(base, results, n, "SessionStateGameLobbyPeer", identity->vulkan);
    s.send = site(base, results, n, "SnapmapLobbySendReadyCommand", identity->vulkan);
    s.confirm = site(base, results, n, "LobbyPeerConfirmsMap", identity->vulkan);
    s.kick = site(base, results, n, "LobbyKickPeer", identity->vulkan);
    s.drop = site(base, results, n, "LobbySetPeerConnectionState", identity->vulkan);
    s.become_host = site(base, results, n, "LobbyBecomeHost", identity->vulkan);
    s.connect = site(base, results, n, "LobbyHandleConnectionRequest", identity->vulkan);
    s.goodbye = site(base, results, n, "LobbySendGoodbye", identity->vulkan);
    s.kicked = site(base, results, n, "SessionHandleKickedFromLobby", identity->vulkan);
    if (s.try_start && s.controller && s.ready && s.peer && s.send && s.confirm && s.kick && s.drop && s.become_host &&
        s.connect && s.goodbye && s.kicked) {
        uint32_t text_end = ((IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew))->OptionalHeader.SizeOfImage;
        void **session;
        failed = sh_modlobby_check_sites(&s, &bound);
        printf("  the lobby's checks on the executable's code: %s\n", failed ? failed : "all hold");
        CHECK(failed == NULL);
        session = bound.session_slot;
        CHECK(session && (const uint8_t *)session > base && (const uint8_t *)session < base + text_end);
        CHECK(bound.acting_lobby && (const uint8_t *)bound.acting_lobby > base &&
              (const uint8_t *)bound.acting_lobby < base + text_end);
        /* The invite compare is the engine's address compare: the same function at its recorded RVA. */
        CHECK((const uint8_t *)bound.invite_match - base == (identity->vulkan ? 0x19797D0 : 0x196E110));
        /* The kick queues through the reliable queue the transport binds (QueueReliableMessage, +0x8E). */
        {
            const sig_result *q = sig_lookup(results, n, "NetLobbyQueueReliable");
            int32_t d;
            memcpy(&d, s.kick + 0x8F, 4);
            CHECK(s.kick[0x8E] == 0xE8 && (!q || q->status != SIG_OK || s.kick + 0x93 + d == base + q->rva));
            CHECK((uint32_t)(s.kick + 0x93 + d - base) == (identity->vulkan ? 0x18093E0u : 0x180A070u));
        }
        /* The controller reads the session through the same global again before its lobby call (+0xEC). */
        {
            int32_t d;
            memcpy(&d, s.controller + 0xEF, 4);
            CHECK(!memcmp(s.controller + 0xEC, "\x48\x8b\x0d", 3) && (void *)(s.controller + 0xF3 + d) == (void *)session);
        }
        /* The six detours in place (modlobby.c sh_modlobby_install's windows: 16, 16, 18, 16, 17, 21 bytes). */
        write_over((uint8_t *)s.try_start, 16);
        write_over((uint8_t *)s.controller, 16);
        write_over((uint8_t *)s.ready, 18);
        write_over((uint8_t *)s.peer, 16);
        write_over((uint8_t *)s.become_host, 17);
        write_over((uint8_t *)s.connect, 21);
        failed = sh_modlobby_check_sites(&s, NULL);
        printf("  with the six detours written: %s\n", failed ? failed : "all hold");
        CHECK(failed == NULL);
        /* Each new check names what changed. */
        {
            static const struct { int which; size_t at; uint8_t value; const char *named; } BREAKS[] = {
                { 0, 0x73,  0x1C, "kick +0x71" },                 /* reliable 0x1C, not the kick */
                { 1, 0xF3,  0x02, "connection request +0xE1" },   /* GameType == 2 */
                { 1, 0x1B1, 0x11, "connection request +0x1AF" },  /* +0x4E11, not the flag */
                { 1, 0x163, 0x78, "connection request +0x160" },  /* +0x3178, not the list */
                { 2, 0x4A,  0xF8, "become host +0x48" },
                { 3, 0x99,  0x85, "kicked +0x89" },               /* JNZ instead of JZ to +0x2C8 */
                { 3, 0x142, 0xB8, "kicked +0x124" },              /* session +0x2B8, not the end call */
            };
            for (size_t i = 0; i < sizeof BREAKS / sizeof BREAKS[0]; i++) {
                const uint8_t *fn = BREAKS[i].which == 0 ? s.kick : BREAKS[i].which == 1 ? s.connect :
                                    BREAKS[i].which == 2 ? s.become_host : s.kicked;
                uint8_t *at = (uint8_t *)fn + BREAKS[i].at, keep = *at;
                *at = BREAKS[i].value;
                failed = sh_modlobby_check_sites(&s, NULL);
                CHECK(failed && strstr(failed, BREAKS[i].named));
                if (!failed || !strstr(failed, BREAKS[i].named))
                    printf("  break %u: expected '%s', got '%s'\n", (unsigned)i, BREAKS[i].named, failed ? failed : "none");
                *at = keep;
            }
            /* The migration getter reads the in-match flag (+0x4E12). */
            {
                int32_t d;
                uint8_t *getter, keep;
                memcpy(&d, s.connect + 0x1BC, 4);
                getter = (uint8_t *)s.connect + 0x1C0 + d;
                keep = getter[0x4B];
                getter[0x4B] = 0x13;
                failed = sh_modlobby_check_sites(&s, NULL);
                CHECK(failed && strstr(failed, "migration getter +0x48"));
                getter[0x4B] = keep;
            }
            CHECK(sh_modlobby_check_sites(&s, NULL) == NULL);
        }
        /* The lobby-parameters call is pinned to its slot and its receiver: the game lobby the +0x210 call gave. */
        {
            uint8_t *slot = (uint8_t *)s.controller + 0x104, *receiver = (uint8_t *)s.controller + 0xFF;
            uint8_t keep = *slot, keep_receiver = *receiver;
            *slot = 0xB0;   /* +0x2B0, another slot */
            failed = sh_modlobby_check_sites(&s, NULL);
            CHECK(failed && strstr(failed, "controller +0xF6"));
            *slot = keep;
            *receiver = 0x49;   /* mov rdx, [r8]-style: not the lobby the +0x210 call returned */
            failed = sh_modlobby_check_sites(&s, NULL);
            CHECK(failed && strstr(failed, "controller +0xF6"));
            *receiver = keep_receiver;
            CHECK(sh_modlobby_check_sites(&s, NULL) == NULL);
        }
    }
    free(results);
    (void)sh_host_test_bind_image(NULL, NULL);
    free(base);
}

int main(int argc, char **argv)
{
    int i;
    if (argc == 3 && strcmp(argv[1], "--one") == 0) {
        check_image(argv[2]);
        return g_fail;
    }
    if (argc < 2) { printf("modlobby_sites_test: no images given; skipped\n"); return 0; }
    for (i = 1; i < argc; i++) {
        intptr_t rc;
        fflush(stdout);
        rc = _spawnl(_P_WAIT, argv[0], argv[0], "--one", argv[i], NULL);
        if (rc != 0) { printf("FAIL %s (exit %d)\n", argv[i], (int)rc); g_fail = 1; }
    }
    printf(g_fail ? "modlobby_sites_test: FAIL\n" : "modlobby_sites_test: PASS\n");
    return g_fail;
}
