/* modscope_test.c -- hub launch state machine and end-of-lobby Play-scope teardown (modscope.h).
 *
 * Exercises:
 *   1. Joiner kicked from a co-op lobby right after sh_modscope_launch("lobby join"), before AT_PLAY;
 *   2. Host launching from the browser, waiting through pre-lobby and host-migration transitions without
 *      clearing prematurely, then leaving the lobby before AT_PLAY;
 *   3. Load aborting from MS_LAUNCH_LOADING back to hub idle before AT_PLAY;
 *   4. Normal Play lifecycle (LAUNCHED -> PLAYING -> RUNNING -> hub idle -> NONE);
 *   5. Unbound lobby_state callback (SH_MODSCOPE_LOBBY_UNKNOWN) never clearing prematurely.
 *
 *   modscope_test.exe
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/backend/modscope.h"
#include "../src/backend/modmanifest.h"
#include "../src/backend/modserve.h"
#include "../src/backend/modlibrary.h"
#include "mod_test_util.h"

static int g_checks, g_failed;
#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)

static char g_log[16384];
static size_t g_log_n;
void backend_log(const char *message)
{
    size_t n = message ? strlen(message) : 0;
    if (!n || g_log_n + n + 2 > sizeof g_log) return;
    memcpy(g_log + g_log_n, message, n);
    g_log_n += n;
    g_log[g_log_n++] = '\n';
    g_log[g_log_n] = 0;
}
static void log_clear(void) { g_log_n = 0; g_log[0] = 0; }

/* Satisfy modmanifest's activation link dependency in pure tests. */
int modserve_activate_bundles(const char *const *bundle_hashes, int n)
{
    (void)bundle_hashes;
    (void)n;
    return 0;
}

static char g_tmp[MAX_PATH];
static char g_mods_root[MAX_PATH];
static char g_bundle_hash[SH_MODMANIFEST_HASH_CAP];
static char g_bundle_salt[32];

static int g_editor;
static int g_busy;
static int g_lobby = SH_MODSCOPE_LOBBY_NONE;
static int g_apply_count;
static char g_last_apply[64];

static int fake_on_main(void) { return 1; }
static int fake_busy(char *cause, size_t cap)
{
    if (g_busy && cause && cap) strcpy_s(cause, cap, "Play is running");
    return g_busy;
}
static int fake_map_info(sh_modscope_map_info *out)
{
    if (!g_editor) return 0;
    if (out) memset(out, 0, sizeof *out);
    return 1;
}
static int fake_scope_apply(const char *phase)
{
    g_apply_count++;
    strncpy_s(g_last_apply, sizeof g_last_apply, phase ? phase : "", _TRUNCATE);
    return 1;
}
static int fake_lobby_state(void) { return g_lobby; }

static int setup_fixture_mod(void)
{
    char mod_dir[MAX_PATH * 2];
    sh_ms_list list;
    int ok = 0;
    if (!mt_temp_dir("modscope_test", g_tmp, sizeof g_tmp)) return 0;
    _snprintf_s(g_mods_root, sizeof g_mods_root, _TRUNCATE, "%s\\mods", g_tmp);
    CreateDirectoryA(g_mods_root, NULL);
    _snprintf_s(mod_dir, sizeof mod_dir, _TRUNCATE, "%s\\test_pack", g_mods_root);
    CreateDirectoryA(mod_dir, NULL);
    mt_write(mod_dir, "mod.json", "{\"name\":\"Test Pack\",\"version\":\"1.0.0\"}\n");
    mt_write(mod_dir, "entities\\crate.decl", "{\r\n\tinherit = \"snapmaps/props/crate\";\r\n}\r\n");
    sh_ms_set_root(g_mods_root);
    if (!sh_ms_sync(NULL, NULL)) return 0;
    if (sh_modserve_index_build(g_mods_root) < 0) return 0;
    memset(&list, 0, sizeof list);
    if (sh_ms_enumerate(&list)) {
        for (size_t i = 0; i < list.count; i++) {
            if (sh_ms_entry_usable(&list.items[i]) && list.items[i].salt[0] && list.items[i].bundle.hash[0]) {
                strcpy_s(g_bundle_salt, sizeof g_bundle_salt, list.items[i].salt);
                strcpy_s(g_bundle_hash, sizeof g_bundle_hash, list.items[i].bundle.hash);
                ok = 1;
                break;
            }
        }
        sh_ms_list_free(&list);
    }
    return ok;
}

static void declare_fixture_manifest(void)
{
    sh_modmanifest_row row;
    memset(&row, 0, sizeof row);
    strcpy_s(row.salt, sizeof row.salt, g_bundle_salt);
    strcpy_s(row.build, sizeof row.build, g_bundle_hash);
    row.name = "Test Pack";
    row.uses_map = 1;
    CHECK(sh_modmanifest_current_add_row(&row) == 1);
}

static int scope_has_fixture_bundle(void)
{
    char hashes[8][SH_MODMANIFEST_HASH_CAP];
    int n = sh_modserve_scope_hashes(hashes, 8);
    for (int i = 0; i < n; i++)
        if (!_stricmp(hashes[i], g_bundle_hash)) return 1;
    return 0;
}

static void bind_engine(int with_lobby)
{
    sh_modscope_engine e;
    memset(&e, 0, sizeof e);
    e.on_main_thread = fake_on_main;
    e.busy = fake_busy;
    e.map_info = fake_map_info;
    e.scope_apply = fake_scope_apply;
    e.lobby_state = with_lobby ? fake_lobby_state : NULL;
    sh_modscope_bind(&e);
    sh_modserve_scope_enable(1);
}

static void reset_state(int with_lobby)
{
    g_editor = 0;
    g_busy = 0;
    g_lobby = SH_MODSCOPE_LOBBY_NONE;
    g_apply_count = 0;
    g_last_apply[0] = 0;
    log_clear();
    bind_engine(with_lobby);
    (void)sh_modscope_launch_refused("test reset");
    sh_modmanifest_reset();
    g_apply_count = 0;
    g_last_apply[0] = 0;
    log_clear();
}

static void joiner_kicked_before_play(void)
{
    sh_modmanifest_list cur;
    printf("-- joiner kicked right after lobby-join launch clears Play scope and lobby rows at the hub\n");
    reset_state(1);
    declare_fixture_manifest();
    /* Joiner is already in the game lobby when PublishedMapCacheReady runs sh_modscope_launch. */
    g_lobby = SH_MODSCOPE_LOBBY_ACTIVE;
    (void)sh_modscope_launch("lobby join");
    CHECK(!strcmp(sh_modscope_test_launch_state(), "launched"));
    CHECK(sh_modscope_test_launch_lobby() == 1);
    CHECK(sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY);
    CHECK(sh_modserve_scope_map_open() == 1);
    CHECK(scope_has_fixture_bundle());
    sh_modscope_poll_now();
    CHECK(sh_modscope_poll_due() == 1);

    /* Still in the lobby: Play scope and lobby bundle hold. */
    (void)sh_modscope_poll_main(NULL);
    CHECK(!strcmp(sh_modscope_test_launch_state(), "launched"));
    CHECK(sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY);
    CHECK(scope_has_fixture_bundle());

    /* Kicked to the hub before AT_PLAY ever ran: next idle poll clears Play scope and withdraws rows. */
    g_lobby = SH_MODSCOPE_LOBBY_NONE;
    g_apply_count = 0;
    g_last_apply[0] = 0;
    log_clear();
    (void)sh_modscope_poll_main(NULL);
    CHECK(!strcmp(sh_modscope_test_launch_state(), "none"));
    CHECK(sh_modscope_test_launch_lobby() == 0);
    CHECK(sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_EDITOR);
    CHECK(sh_modserve_scope_map_open() == 0);
    CHECK(!scope_has_fixture_bundle());
    memset(&cur, 0, sizeof cur);
    CHECK(sh_modmanifest_current(&cur) == 0);
    sh_modmanifest_list_free(&cur);
    CHECK(g_apply_count == 1 && !strcmp(g_last_apply, "lobby exit"));
    CHECK(strstr(g_log, "left the lobby before Play began") != NULL);
}

static void host_browser_gap_migration_and_exit(void)
{
    printf("-- host launch holds through pre-lobby gap and migration, then clears on lobby exit\n");
    reset_state(1);
    declare_fixture_manifest();
    /* Host launches from the SnapMap browser: not in a game lobby yet. */
    g_lobby = SH_MODSCOPE_LOBBY_NONE;
    (void)sh_modscope_launch("published launch");
    CHECK(!strcmp(sh_modscope_test_launch_state(), "launched"));
    CHECK(sh_modscope_test_launch_lobby() == 0);
    CHECK(sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY);
    CHECK(scope_has_fixture_bundle());

    /* Brief idle/transition polls before entering the lobby must NOT clear prematurely. */
    (void)sh_modscope_poll_main(NULL);
    (void)sh_modscope_poll_main(NULL);
    g_lobby = SH_MODSCOPE_LOBBY_TRANSITION;
    (void)sh_modscope_poll_main(NULL);
    CHECK(!strcmp(sh_modscope_test_launch_state(), "launched"));
    CHECK(sh_modscope_test_launch_lobby() == 0);
    CHECK(sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY);
    CHECK(scope_has_fixture_bundle());

    /* Host enters the game lobby (even solo with 0 peers). */
    g_lobby = SH_MODSCOPE_LOBBY_ACTIVE;
    (void)sh_modscope_poll_main(NULL);
    CHECK(!strcmp(sh_modscope_test_launch_state(), "launched"));
    CHECK(sh_modscope_test_launch_lobby() == 1);
    CHECK(sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY);

    /* Host migration / connecting flicker must NOT clear Play scope. */
    g_lobby = SH_MODSCOPE_LOBBY_TRANSITION;
    (void)sh_modscope_poll_main(NULL);
    CHECK(!strcmp(sh_modscope_test_launch_state(), "launched"));
    CHECK(sh_modscope_test_launch_lobby() == 1);
    CHECK(sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY);

    /* Back in lobby, then host exits lobby to the hub without starting Play. */
    g_lobby = SH_MODSCOPE_LOBBY_ACTIVE;
    (void)sh_modscope_poll_main(NULL);
    g_lobby = SH_MODSCOPE_LOBBY_NONE;
    g_apply_count = 0;
    g_last_apply[0] = 0;
    (void)sh_modscope_poll_main(NULL);
    CHECK(!strcmp(sh_modscope_test_launch_state(), "none"));
    CHECK(sh_modscope_test_launch_lobby() == 0);
    CHECK(sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_EDITOR);
    CHECK(sh_modserve_scope_map_open() == 0);
    CHECK(!scope_has_fixture_bundle());
    CHECK(g_apply_count == 1 && !strcmp(g_last_apply, "lobby exit"));
}

static void loading_aborted_before_play(void)
{
    printf("-- launch aborted from MS_LAUNCH_LOADING back to hub idle clears Play scope\n");
    reset_state(1);
    declare_fixture_manifest();
    g_lobby = SH_MODSCOPE_LOBBY_NONE;
    (void)sh_modscope_launch("published launch");
    g_busy = 1;
    g_lobby = SH_MODSCOPE_LOBBY_ACTIVE;
    (void)sh_modscope_poll_main(NULL);
    CHECK(!strcmp(sh_modscope_test_launch_state(), "loading"));
    CHECK(sh_modscope_test_launch_lobby() == 1);

    /* Load fails/aborts before AT_PLAY and drops back to hub idle. */
    g_busy = 0;
    g_lobby = SH_MODSCOPE_LOBBY_NONE;
    g_apply_count = 0;
    g_last_apply[0] = 0;
    (void)sh_modscope_poll_main(NULL);
    CHECK(!strcmp(sh_modscope_test_launch_state(), "none"));
    CHECK(sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_EDITOR);
    CHECK(!scope_has_fixture_bundle());
    CHECK(g_apply_count == 1 && !strcmp(g_last_apply, "lobby exit"));
}

static void normal_play_lifecycle(void)
{
    printf("-- normal lobby -> AT_PLAY -> RUNNING -> hub idle clears via Play-over path\n");
    reset_state(1);
    declare_fixture_manifest();
    g_lobby = SH_MODSCOPE_LOBBY_ACTIVE;
    (void)sh_modscope_launch("lobby join");
    CHECK(!strcmp(sh_modscope_test_launch_state(), "launched"));
    CHECK(sh_modscope_test_launch_lobby() == 1);

    /* Match starts: AT_PLAY transitions to playing and hands off from lobby tracking. */
    (void)sh_modserve_scope_source(SH_MODSERVE_AT_PLAY);
    CHECK(!strcmp(sh_modscope_test_launch_state(), "playing"));
    CHECK(sh_modscope_test_launch_lobby() == 0);

    /* Idle poll before busy is seen does not end a playing launch. */
    g_lobby = SH_MODSCOPE_LOBBY_NONE;
    (void)sh_modscope_poll_main(NULL);
    CHECK(!strcmp(sh_modscope_test_launch_state(), "playing"));
    CHECK(sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY);

    /* Busy seen -> running; then idle at hub -> cleared as hub Play-over. */
    g_busy = 1;
    (void)sh_modscope_poll_main(NULL);
    CHECK(!strcmp(sh_modscope_test_launch_state(), "running"));
    g_busy = 0;
    g_apply_count = 0;
    g_last_apply[0] = 0;
    log_clear();
    (void)sh_modscope_poll_main(NULL);
    CHECK(!strcmp(sh_modscope_test_launch_state(), "none"));
    CHECK(sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_EDITOR);
    CHECK(!scope_has_fixture_bundle());
    CHECK(g_apply_count == 1 && !strcmp(g_last_apply, "hub"));
    CHECK(strstr(g_log, "Play is over") != NULL);
}

static void unbound_lobby_state_holds(void)
{
    printf("-- unbound lobby_state (UNKNOWN) never clears a launched scope prematurely\n");
    reset_state(0);
    declare_fixture_manifest();
    (void)sh_modscope_launch("published launch");
    CHECK(!strcmp(sh_modscope_test_launch_state(), "launched"));
    CHECK(sh_modscope_test_launch_lobby() == 0);
    (void)sh_modscope_poll_main(NULL);
    (void)sh_modscope_poll_main(NULL);
    CHECK(!strcmp(sh_modscope_test_launch_state(), "launched"));
    CHECK(sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY);
    CHECK(scope_has_fixture_bundle());
    (void)sh_modscope_launch_refused("cleanup");
    CHECK(!strcmp(sh_modscope_test_launch_state(), "none"));
    CHECK(sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_EDITOR);
    CHECK(!scope_has_fixture_bundle());
}

int main(void)
{
    CHECK(setup_fixture_mod());
    if (!g_failed) {
        joiner_kicked_before_play();
        host_browser_gap_migration_and_exit();
        loading_aborted_before_play();
        normal_play_lifecycle();
        unbound_lobby_state_holds();
    }
    if (g_tmp[0]) mt_remove_tree(g_tmp);
    printf("modscope_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
