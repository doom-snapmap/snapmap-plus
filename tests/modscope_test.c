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
#include "../src/backend/modbundle.h"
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
static int g_same_revision;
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
static int fake_lobby_replay(void) { return g_same_revision; }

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
    e.lobby_replay = with_lobby ? fake_lobby_replay : NULL;
    sh_modscope_bind(&e);
    sh_modserve_scope_enable(1);
}

static void reset_state(int with_lobby)
{
    g_editor = 0;
    g_busy = 0;
    g_lobby = SH_MODSCOPE_LOBBY_NONE;
    g_same_revision = 0;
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

static void aborted_and_direct_editor_return(void)
{
    for (int direct = 0; direct <= 1; direct++) {
        sh_modmanifest_list cur = {0};
        reset_state(1);
        declare_fixture_manifest();
        (void)sh_modscope_launch("published launch");
        CHECK(scope_has_fixture_bundle());
        if (!direct) {
            g_busy = 1;
            sh_modscope_map_cancel(1);
            (void)sh_modscope_poll_main(NULL);
            CHECK(scope_has_fixture_bundle());
            g_busy = 0;
        } else g_editor = 1;
        (void)sh_modscope_poll_main(NULL);
        CHECK(!strcmp(sh_modscope_test_launch_state(), "none"));
        CHECK(!scope_has_fixture_bundle());
        CHECK(sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_EDITOR);
        CHECK(!sh_modmanifest_current(&cur));
        sh_modmanifest_list_free(&cur);
    }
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

static void repeated_lobby_play(void)
{
    for (int exit = 0; exit < 4; exit++) {
        reset_state(1);
        declare_fixture_manifest();
        g_lobby = SH_MODSCOPE_LOBBY_ACTIVE;
        g_same_revision = 1;
        (void)sh_modscope_launch("published launch");
        int applies = g_apply_count;
        for (int play = 0; play < 3; play++) {
            (void)sh_modserve_scope_source(SH_MODSERVE_AT_PLAY);
            g_busy = 1;
            (void)sh_modscope_poll_main(NULL);
            if (play != 0) sh_modscope_map_cancel(0);
            g_busy = 0;
            g_lobby = SH_MODSCOPE_LOBBY_TRANSITION;
            (void)sh_modscope_poll_main(NULL);
            g_lobby = SH_MODSCOPE_LOBBY_ACTIVE;
            (void)sh_modscope_poll_main(NULL);
            CHECK(scope_has_fixture_bundle() && sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY);
            CHECK(g_apply_count == applies);
        }
        if (exit == 0) g_lobby = SH_MODSCOPE_LOBBY_NONE;
        if (exit == 1) g_same_revision = 0;
        if (exit == 2) g_editor = 1;
        if (exit == 3) sh_modscope_map_cancel(1);
        (void)sh_modscope_poll_main(NULL);
        CHECK(!scope_has_fixture_bundle() && sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_EDITOR);
        CHECK(g_apply_count == applies + 1);
    }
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

static const char *g_placed_items[4];
static int g_placed_count;
static int g_activate_count;
static char g_last_activate[64];
static int g_stock_unit_calls;
static int g_stock_ready_calls;
static char g_last_stock_chash[SH_MODMANIFEST_HASH_CAP];

static int fake_placed_names(sh_modscope_name_fn fn, void *context)
{
    int i;
    for (i = 0; i < g_placed_count; i++) fn(context, g_placed_items[i]);
    return g_placed_count;
}

static int fake_scope_activate(const char *phase)
{
    g_activate_count++;
    strncpy_s(g_last_activate, sizeof g_last_activate, phase ? phase : "", _TRUNCATE);
    return 1;
}

static int fake_stock_unit(const char *name, char unit[SH_MODMANIFEST_HASH_CAP])
{
    if (!name || _stricmp(name, "maps/game/sp/intro/intro/_combo/_world.bmodel") != 0) return 0;
    g_stock_unit_calls++;
    strcpy_s(unit, SH_MODMANIFEST_HASH_CAP, "1111111111111111222222222222222233333333333333334444444444444444");
    return 1;
}

static void fake_stock_ready(const sh_modmanifest_list *rows)
{
    static const char gen[] = "00000000000000000000000000000001";
    char stage_dir[MAX_PATH * 2], served_dir[MAX_PATH * 2], rel[MAX_PATH], side_json[256];
    char mod_path[MAX_PATH * 2], *man = NULL, *view = NULL, *why = NULL;
    unsigned char *mod = NULL;
    size_t mlen = 0, blen = 0;
    sh_mb_bundle b;
    if (!rows || !rows->count || !sh_modmanifest_row_is_stock(&rows->rows[0])) return;
    g_stock_ready_calls++;
    strcpy_s(g_last_stock_chash, sizeof g_last_stock_chash, rows->rows[0].build);
    _snprintf_s(stage_dir, sizeof stage_dir, _TRUNCATE, "%s\\stock_stage", g_tmp);
    mt_write(stage_dir, "mod.json",
             "{\"name\":\"DOOM campaign content\","
             "\"requirements\":{\"cvars\":{\"g_useResourceBlackList\":\"0\"}},"
             "\"snapmap-plus\":{\"format\":2,\"salt\":\"zzstock0\"}}\n");
    if (sh_mb_build(stage_dir, "zzstock0", NULL, &b)) {
        (void)sh_mb_write(&b, stage_dir, &why);
        free(why);
    }
    sh_mb_free(&b);
    _snprintf_s(mod_path, sizeof mod_path, _TRUNCATE, "%s\\mod.json", stage_dir);
    mod = sh_mb_read_file(mod_path, 1u << 20, &mlen);
    man = sh_mb_read_manifest_file(stage_dir, &blen);
    if (mod && man) {
        size_t cap = mlen + blen + 128;
        view = (char *)malloc(cap);
        if (view) {
            _snprintf_s(served_dir, sizeof served_dir, _TRUNCATE, "%s\\cache\\content\\served", g_tmp);
            _snprintf_s(rel, sizeof rel, _TRUNCATE, "%s\\.keep", rows->rows[0].build);
            mt_write(served_dir, rel, "");
            mt_delete(served_dir, rel);
            _snprintf_s(side_json, sizeof side_json, _TRUNCATE,
                        "{\"virtual\":true,\"rules\":%d,\"generation\":\"%s\"}", SH_MB_RULES, gen);
            _snprintf_s(rel, sizeof rel, _TRUNCATE, "%s.json", rows->rows[0].build);
            mt_write(served_dir, rel, side_json);
            _snprintf_s(view, cap, _TRUNCATE, "snapmap-plus view 1\nM %zu\n%.*s\nB %zu\n%.*s\n",
                        mlen, (int)mlen, (const char *)mod, blen, (int)blen, man);
            _snprintf_s(rel, sizeof rel, _TRUNCATE, "%s.v-%s", rows->rows[0].build, gen);
            mt_write(served_dir, rel, view);
        }
    }
    free(view);
    free(man);
    free(mod);
    (void)sh_modserve_index_build(g_mods_root);
}

static int scope_has_hash(const char *want)
{
    char hashes[8][SH_MODMANIFEST_HASH_CAP];
    int i, n = sh_modserve_scope_hashes(hashes, 8);
    if (!want || !want[0]) return 0;
    for (i = 0; i < n; i++)
        if (!_stricmp(hashes[i], want)) return 1;
    return 0;
}

static void editor_campaign_stock_placement_activates_scope(void)
{
    sh_modscope_engine e;
    printf("-- live editor placement poll detects non-mods/ Campaign stock names and activates updated scope\n");
    reset_state(1);
    g_placed_count = 0;
    g_activate_count = 0;
    g_last_activate[0] = 0;
    g_stock_unit_calls = 0;
    g_stock_ready_calls = 0;
    g_last_stock_chash[0] = 0;

    memset(&e, 0, sizeof e);
    e.on_main_thread = fake_on_main;
    e.busy = fake_busy;
    e.map_info = fake_map_info;
    e.scope_apply = fake_scope_apply;
    e.scope_activate = fake_scope_activate;
    e.placed_names = fake_placed_names;
    e.lobby_state = fake_lobby_state;
    sh_modscope_bind(&e);
    sh_modserve_scope_enable(1);
    sh_modmanifest_set_stock(fake_stock_unit, fake_stock_ready);

    /* Open an empty map in the editor: initial poll sees 0 placed names and records known = 1, last = 0. */
    g_editor = 1;
    CHECK(sh_modscope_poll_main(NULL) == 1);
    CHECK(sh_modserve_scope_map_open() == 1);
    CHECK(g_activate_count == 0);
    CHECK(g_stock_unit_calls == 0);

    /* Mapper places a non-mods/ Campaign stock asset (_world.bmodel) and an unrelated vanilla prop. */
    g_placed_items[0] = "snapmaps/props/barrel";
    g_placed_items[1] = "maps/game/sp/intro/intro/_combo/_world.bmodel";
    g_placed_count = 2;
    Sleep(1050);
    CHECK(sh_modscope_poll_main(NULL) == 1);
    CHECK(g_stock_unit_calls == 1);
    CHECK(g_stock_ready_calls == 1);
    CHECK(g_last_stock_chash[0] != 0 && scope_has_hash(g_last_stock_chash));
    CHECK(g_activate_count == 1 && !strcmp(g_last_activate, "editor placement"));

    /* Removing the Campaign stock asset from the open map withdraws the stock composition and reactivates scope. */
    g_placed_count = 1;   /* only snapmaps/props/barrel remains */
    Sleep(1050);
    CHECK(sh_modscope_poll_main(NULL) == 1);
    CHECK(!scope_has_hash(g_last_stock_chash));
    CHECK(g_activate_count == 2 && !strcmp(g_last_activate, "editor placement"));

    /* Leave the editor cleanly so placement poll state resets. */
    g_editor = 0;
    (void)sh_modscope_poll_main(NULL);
    sh_modmanifest_set_stock(NULL, NULL);
}

static int g_owed;
static int fake_activation_owed(void) { return g_owed; }

/* A save can list what was just placed before the poll reads the map, and a save only applies: the poll then finds
 * the listing unchanged, and activates when a listed build is still owed its activation. */
static void editor_placement_poll_activates_an_owed_listing(void)
{
    sh_modscope_engine e;
    printf("-- live editor placement poll activates a listing another path set without activating\n");
    reset_state(1);
    g_placed_count = 0;
    g_activate_count = 0;
    g_owed = 0;

    memset(&e, 0, sizeof e);
    e.on_main_thread = fake_on_main;
    e.busy = fake_busy;
    e.map_info = fake_map_info;
    e.scope_apply = fake_scope_apply;
    e.scope_activate = fake_scope_activate;
    e.activation_owed = fake_activation_owed;
    e.placed_names = fake_placed_names;
    e.lobby_state = fake_lobby_state;
    sh_modscope_bind(&e);
    sh_modserve_scope_enable(1);

    g_editor = 1;
    CHECK(sh_modscope_poll_main(NULL) == 1);
    CHECK(g_activate_count == 0);

    /* The placed set changes and the listing does not (a stock prop): nothing owed, nothing activated. */
    g_placed_items[0] = "snapmaps/props/barrel";
    g_placed_count = 1;
    Sleep(1050);
    CHECK(sh_modscope_poll_main(NULL) == 1);
    CHECK(g_activate_count == 0);

    /* The same, with a listed build owed its activation. */
    g_placed_items[1] = "snapmaps/props/crate";
    g_placed_count = 2;
    g_owed = 1;
    Sleep(1050);
    CHECK(sh_modscope_poll_main(NULL) == 1);
    CHECK(g_activate_count == 1 && !strcmp(g_last_activate, "editor placement"));

    /* An unchanged placed set is not read again, owed or not. */
    Sleep(1050);
    CHECK(sh_modscope_poll_main(NULL) == 1);
    CHECK(g_activate_count == 1);

    g_owed = 0;
    g_editor = 0;
    (void)sh_modscope_poll_main(NULL);
}

static const char *g_history_items[4];
static size_t g_history_count;
static int g_history_reads;
static int fake_history_names(sh_modscope_name_fn emit, void *context)
{
    ++g_history_reads;
    size_t i;
    for (i = 0; i < g_history_count; i++) emit(context, g_history_items[i]);
    return (int)g_history_count;
}

/* Undoing a placement takes its entity out of the map and leaves it in the history, where one redo brings it back
 * and a purge has it read its definition again: its stock content stays declared until the history lets go. */
static void editor_undo_history_keeps_its_content_declared(void)
{
    sh_modscope_engine e;
    char **names = NULL;
    size_t count = 0;
    char placed_hash[SH_MODMANIFEST_HASH_CAP];
    printf("-- content only the undo history holds stays in the live listing\n");
    reset_state(1);
    g_placed_count = 0;
    g_history_count = 0;
    g_activate_count = 0;
    g_stock_unit_calls = 0;
    g_stock_ready_calls = 0;
    g_last_stock_chash[0] = 0;

    memset(&e, 0, sizeof e);
    e.on_main_thread = fake_on_main;
    e.busy = fake_busy;
    e.map_info = fake_map_info;
    e.scope_apply = fake_scope_apply;
    e.scope_activate = fake_scope_activate;
    e.placed_names = fake_placed_names;
    e.history_names = fake_history_names;
    e.lobby_state = fake_lobby_state;
    sh_modscope_bind(&e);
    sh_modserve_scope_enable(1);
    sh_modmanifest_set_stock(fake_stock_unit, fake_stock_ready);

    g_editor = 1;
    CHECK(sh_modscope_poll_main(NULL) == 1);

    /* placed */
    g_placed_items[0] = "snapmaps/props/barrel";
    g_placed_items[1] = "maps/game/sp/intro/intro/_combo/_world.bmodel";
    g_placed_count = 2;
    Sleep(1050);
    CHECK(sh_modscope_poll_main(NULL) == 1);
    CHECK(g_last_stock_chash[0] != 0 && scope_has_hash(g_last_stock_chash));
    CHECK(g_activate_count == 1);
    strcpy_s(placed_hash, sizeof placed_hash, g_last_stock_chash);

    /* undone: the map no longer places it, the history holds it; the listing and its activation stand */
    g_placed_count = 1;
    g_history_items[0] = "maps/game/sp/intro/intro/_combo/_world.bmodel";
    g_history_items[1] = "mods/abcdefgh/undone_prop";   /* a mod is declared by what the map places */
    g_history_items[2] = "MaPs\\MoDuLeS\\MoDs\\abcdefgh\\undo.decl";
    g_history_items[3] = "generated/maps/modules/mods/abcdefgh/undo/undo.baas_monster48";
    g_history_count = 4;
    Sleep(1050);
    CHECK(sh_modscope_poll_main(NULL) == 1);
    CHECK(scope_has_hash(placed_hash));
    CHECK(g_activate_count == 1);

    /* Play entry and every other live reading declare it too; what a save or a publish reads stays the map's. */
    CHECK(sh_modserve_scope_source(SH_MODSERVE_AT_RESCAN) >= 0);
    CHECK(sh_modscope_now("test") == 0 && scope_has_hash(placed_hash));
    CHECK(sh_modscope_live_names(&names, &count) == 2 && count == 2);
    sh_modmanifest_names_free(names, count);
    CHECK(sh_modscope_placed_names(&names, &count) == 1 && count == 1 && !strcmp(names[0], "snapmaps/props/barrel"));
    sh_modmanifest_names_free(names, count);

    /* Two serializations need only one editor listing. Do not drop the
     * undo-only unit even for a frame while the save is being written. */
    g_history_reads = 0;
    for (int i = 0; i < 2; ++i) {
        sh_modmanifest_save_state state;
        sh_modmanifest_save_prepare("{}", 2, &state);
        sh_modmanifest_save_finish(&state, 2, 2, 1, NULL);
        CHECK(!g_history_reads && scope_has_hash(placed_hash));
    }
    CHECK(sh_modscope_poll_main(NULL) == 1);
    CHECK(g_history_reads == 1 && scope_has_hash(placed_hash) && g_activate_count == 1);

    /* the history lets go of it (a new edit drops the redo tail): withdrawn */
    g_history_count = 0;
    g_placed_items[1] = "snapmaps/props/crate";
    g_placed_count = 2;
    Sleep(1050);
    CHECK(sh_modscope_poll_main(NULL) == 1);
    CHECK(!scope_has_hash(placed_hash));
    CHECK(g_activate_count == 2);

    g_editor = 0;
    (void)sh_modscope_poll_main(NULL);
    sh_modmanifest_set_stock(NULL, NULL);
    g_history_count = 0;
}

/* The game copies the editor's map when a Play is asked for and loads the copy some frames later. An edit that
 * lands in between or while the Play runs (a console command, an operation queued that frame) is in the editor's
 * map and not in the Play's: the Play keeps the listing it was asked with, and the edit is listed when the editor
 * is back. */
static void an_edit_during_a_play_waits_for_the_editor(void)
{
    sh_modscope_engine e;
    char placed_hash[SH_MODMANIFEST_HASH_CAP];
    printf("-- an edit of the editor's map during a Play waits; the Play keeps the listing it was asked with\n");
    reset_state(1);
    g_placed_count = 0;
    g_activate_count = 0;
    g_last_stock_chash[0] = 0;

    memset(&e, 0, sizeof e);
    e.on_main_thread = fake_on_main;
    e.busy = fake_busy;
    e.map_info = fake_map_info;
    e.scope_apply = fake_scope_apply;
    e.scope_activate = fake_scope_activate;
    e.placed_names = fake_placed_names;
    e.lobby_state = fake_lobby_state;
    sh_modscope_bind(&e);
    sh_modserve_scope_enable(1);
    sh_modmanifest_set_stock(fake_stock_unit, fake_stock_ready);

    g_editor = 1;
    CHECK(sh_modscope_poll_main(NULL) == 1);
    g_placed_items[0] = "snapmaps/props/barrel";
    g_placed_items[1] = "maps/game/sp/intro/intro/_combo/_world.bmodel";
    g_placed_count = 2;
    Sleep(1050);
    CHECK(sh_modscope_poll_main(NULL) == 1);
    CHECK(g_last_stock_chash[0] != 0 && scope_has_hash(g_last_stock_chash) && g_activate_count == 1);
    strcpy_s(placed_hash, sizeof placed_hash, g_last_stock_chash);

    /* Play is asked for with both in the map. The edit lands in the editor's map before the level loads. */
    g_busy = 1;
    g_placed_items[1] = "snapmaps/props/crate";
    CHECK(sh_modscope_refresh("entity edit") == 0);
    CHECK(scope_has_hash(placed_hash) && g_activate_count == 1);

    /* The Play entry does not read the edited map: what the Play's map places stays listed. */
    (void)sh_modserve_scope_source(SH_MODSERVE_AT_PLAY);
    CHECK(scope_has_hash(placed_hash));

    /* Back in the editor the poll reads its map at once (no second passes first): the edit is listed now. */
    g_busy = 0;
    CHECK(sh_modscope_poll_main(NULL) == 1);
    CHECK(!scope_has_hash(placed_hash));

    /* With no edit refused, the Play entry reads the editor's map as it is: a change the poll has not seen yet. */
    g_placed_items[1] = "maps/game/sp/intro/intro/_combo/_world.bmodel";
    Sleep(1050);
    CHECK(sh_modscope_poll_main(NULL) == 1);
    CHECK(scope_has_hash(placed_hash));
    g_placed_items[1] = "snapmaps/props/crate";
    (void)sh_modserve_scope_source(SH_MODSERVE_AT_PLAY);
    CHECK(!scope_has_hash(placed_hash));

    CHECK(sh_modscope_poll_main(NULL) == 1);
    g_editor = 0;
    (void)sh_modscope_poll_main(NULL);
    sh_modmanifest_set_stock(NULL, NULL);
    g_placed_count = 0;
}

/* Place in map lists its paste's builds in place of the map's and keeps the map's listing (modserve.h
 * sh_modserve_scope_prefab_keep). The end of the paste sets it again before the live listing is computed, so the names
 * are read through the builds the map declared; during a Play it is forgotten and the Play's listing stays. */
static void a_finished_paste_puts_the_maps_listing_back(void)
{
    char other[SH_MODMANIFEST_HASH_CAP], now[4][SH_MODMANIFEST_HASH_CAP], pending[1][SH_MODMANIFEST_HASH_CAP];
    const char *list[1];
    sh_modscope_engine e;
    printf("-- a finished paste puts the map's listing back before the live one is computed\n");
    reset_state(1);
    memset(&e, 0, sizeof e);
    e.on_main_thread = fake_on_main;
    e.busy = fake_busy;
    e.map_info = fake_map_info;
    e.scope_apply = fake_scope_apply;
    e.scope_activate = fake_scope_activate;
    e.placed_names = fake_placed_names;
    e.lobby_state = fake_lobby_state;
    sh_modscope_bind(&e);
    sh_modserve_scope_enable(1);
    memset(other, 'f', sizeof other - 1);
    other[sizeof other - 1] = 0;
    strcpy_s(pending[0], sizeof pending[0], g_bundle_hash);
    g_editor = 1;
    g_placed_count = 0;

    /* The paste ends while a Play is entered: the listing is the Play's and is not touched. */
    list[0] = g_bundle_hash;
    (void)sh_modserve_scope_set(list, 1, 1);
    CHECK(sh_modserve_scope_prefab_keep() == 1);
    list[0] = other;
    (void)sh_modserve_scope_set(list, 1, 1);
    CHECK(sh_modserve_prefab_files((const char (*)[SH_MODMANIFEST_HASH_CAP])pending, 1) == 1);
    g_busy = 1;
    sh_modscope_prefab_finished();
    CHECK(sh_modserve_scope_hashes(now, 4) == 1 && !strcmp(now[0], other));
    CHECK(sh_modserve_scope_prefab_restore(1) == 0 && !sh_modserve_prefab_pending());
    g_busy = 0;

    /* In the editor: the map's listing is set again and used up, then the live listing replaces it (this map
     * places nothing and has no row, so nothing is listed). */
    list[0] = g_bundle_hash;
    (void)sh_modserve_scope_set(list, 1, 1);
    CHECK(sh_modserve_scope_prefab_keep() == 1);
    list[0] = other;
    (void)sh_modserve_scope_set(list, 1, 1);
    CHECK(sh_modserve_prefab_files((const char (*)[SH_MODMANIFEST_HASH_CAP])pending, 1) == 1);
    g_activate_count = 0;
    sh_modscope_prefab_finished();
    CHECK(sh_modserve_scope_prefab_restore(1) == 0 && !sh_modserve_prefab_pending());
    CHECK(sh_modserve_scope_hashes(NULL, 0) == 0);
    CHECK(g_activate_count == 1 && !strcmp(g_last_activate, "prefab placement"));

    g_editor = 0;
    (void)sh_modserve_scope_set(NULL, 0, 0);
}

int main(void)
{
    CHECK(setup_fixture_mod());
    if (!g_failed) {
        aborted_and_direct_editor_return();
        joiner_kicked_before_play();
        host_browser_gap_migration_and_exit();
        loading_aborted_before_play();
        normal_play_lifecycle();
        repeated_lobby_play();
        unbound_lobby_state_holds();
        editor_campaign_stock_placement_activates_scope();
        editor_placement_poll_activates_an_owed_listing();
        editor_undo_history_keeps_its_content_declared();
        an_edit_during_a_play_waits_for_the_editor();
        a_finished_paste_puts_the_maps_listing_back();
    }
    if (g_tmp[0]) mt_remove_tree(g_tmp);
    printf("modscope_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
