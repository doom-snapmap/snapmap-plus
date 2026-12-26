/* budget_virtualize_episode_test.c -- offline unit tests for:
 *   1. Profiled SnapMap 5-meter budget virtualization (src/backend/budget_virtualize.c):
 *      - Profile 0 ("Vanilla 100%") exact retail 12-int32 array at idSnapMapEditor + 0x23670.
 *      - Profile 1 ("Snapmap+ PC Expanded") exact 12-int32 array at +0x23670 on modded maps.
 *      - Strict hard Error6 engine pool bounds (entities < 16382, renderModels < 16384, lights < 4096).
 *      - Automatic immediate restoration of exact vanilla constants on transition back to a vanilla map,
 *        plus sh_budget_profile lock/map-scoped opt-in and +0x236d0 reached-byte recalculation.
 *   2. Multi-map episode_transition.c + embedded require("campaign") (tests/campaign_sdk_test.lua):
 *      - Synchronous script_store disk flush before chapter transition staging.
 *      - Local .rawmap / Workshop chapter handoff inspection and next-map pending_spawn resolution.
 *      - Client-realm refusal of host-authoritative campaign mutations. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "budget_virtualize.h"
#include "episode_transition.h"
#include "script/script_runtime.h"
#include "script/script_store.h"
#include "script/api/net/script_api_net.h"

static int g_fail = 0;
#define CHECK(c) do { \
    if (!(c)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
        g_fail = 1; \
    } \
} while (0)

#define SALT_EP "campmod1"

/* ---- budget_virtualize tests on mock idSnapMapEditor buffer ---- */

static void test_budget_virtualization(void)
{
    static const int k_want_vanilla[SH_BUDGET_VIRTUALIZE_FIELDS] = {
        768, 14284, 10384, 2038, 672, 1000, 8192, 8192, 0, 0, 500000, 64
    };
    static const int k_want_expanded[SH_BUDGET_VIRTUALIZE_FIELDS] = {
        768, 14800, 13800, 3200, 2048, 1000, 8192, 16384, 0, 0, 2500000, 256
    };
    unsigned char *editor = (unsigned char *)calloc(1, 0x24000);
    int *ed_limits, *ed_usage;
    int bad[SH_BUDGET_VIRTUALIZE_FIELDS];
    const char *con_arg;
    char con_out[512];

    CHECK(editor != NULL);
    if (!editor) return;

    ed_limits = (int *)(editor + SH_BUDGET_EDITOR_LIMITS_OFF);
    ed_usage  = (int *)(editor + SH_BUDGET_EDITOR_USAGE_OFF);

    sh_budget_virtualize_reset();

    /* 1. Hard Error6 pool safety oracle. */
    CHECK(sh_budget_virtualize_limits_safe(k_want_vanilla) == 1);
    CHECK(sh_budget_virtualize_limits_safe(k_want_expanded) == 1);
    CHECK(k_want_expanded[SH_BV_ENTITIES] < SH_BV_HARD_MAX_ENTITIES);
    CHECK(k_want_expanded[SH_BV_RENDER_MODELS] < SH_BV_HARD_MAX_RENDER_MODELS);
    CHECK(k_want_expanded[SH_BV_LIGHTS] < SH_BV_HARD_MAX_LIGHTS);

    memcpy(bad, k_want_expanded, sizeof bad);
    bad[SH_BV_ENTITIES] = 16382;
    CHECK(sh_budget_virtualize_limits_safe(bad) == 0);

    memcpy(bad, k_want_expanded, sizeof bad);
    bad[SH_BV_RENDER_MODELS] = 16384;
    CHECK(sh_budget_virtualize_limits_safe(bad) == 0);

    memcpy(bad, k_want_expanded, sizeof bad);
    bad[SH_BV_LIGHTS] = 4096;
    CHECK(sh_budget_virtualize_limits_safe(bad) == 0);

    /* 2. Vanilla map applies exact Profile 0 constants; 64 placed AI does NOT trip reached, 65 does. */
    ed_usage[SH_BV_GENERAL_KB] = 200000;
    ed_usage[SH_BV_NUM_AI]     = 64;
    CHECK(sh_budget_virtualize_apply(editor, 0) == SH_BUDGET_PROFILE_VANILLA);
    CHECK(memcmp(ed_limits, k_want_vanilla, sizeof k_want_vanilla) == 0);
    CHECK(editor[SH_BUDGET_EDITOR_REACHED_OFF] == 0);

    ed_usage[SH_BV_NUM_AI] = 65;
    CHECK(sh_budget_virtualize_compute_reached(ed_limits, ed_usage, 0) == 1);

    /* 3. Modded map upgrades +0x23670 to Profile 1 and clears a soft 1.2 GB memory reached flag. */
    ed_usage[SH_BV_GENERAL_KB] = 1200000;
    ed_usage[SH_BV_NUM_AI]     = 120;
    /* Re-apply vanilla first so reached trips to 1. */
    memset(ed_limits, 0, sizeof k_want_vanilla);
    CHECK(sh_budget_virtualize_apply(editor, 0) == SH_BUDGET_PROFILE_VANILLA);
    CHECK(editor[SH_BUDGET_EDITOR_REACHED_OFF] == 1);

    CHECK(sh_budget_virtualize_apply(editor, 1) == SH_BUDGET_PROFILE_EXPANDED);
    CHECK(memcmp(ed_limits, k_want_expanded, sizeof k_want_expanded) == 0);
    CHECK(editor[SH_BUDGET_EDITOR_REACHED_OFF] == 0);

    /* 4. Transition back to an unmodded map immediately restores exact Profile 0 retail constants! */
    CHECK(sh_budget_virtualize_apply(editor, 0) == SH_BUDGET_PROFILE_VANILLA);
    CHECK(memcmp(ed_limits, k_want_vanilla, sizeof k_want_vanilla) == 0);
    CHECK(editor[SH_BUDGET_EDITOR_REACHED_OFF] == 1);

    /* 5. sh_budget_profile modes: VANILLA lock on a modded map, and map-scoped EXPANDED resetting on map switch. */
    sh_budget_profile_set(SH_BUDGET_MODE_VANILLA);
    CHECK(sh_budget_virtualize_apply(editor, 1) == SH_BUDGET_PROFILE_VANILLA);
    CHECK(memcmp(ed_limits, k_want_vanilla, sizeof k_want_vanilla) == 0);

    sh_budget_virtualize_on_map_change(101);
    sh_budget_profile_set(SH_BUDGET_MODE_EXPANDED);
    CHECK(sh_budget_virtualize_apply(editor, 0) == SH_BUDGET_PROFILE_EXPANDED);
    CHECK(memcmp(ed_limits, k_want_expanded, sizeof k_want_expanded) == 0);

    /* Opening another map (context 102) drops map-scoped EXPANDED back to AUTO -> vanilla map gets Profile 0! */
    sh_budget_virtualize_on_map_change(102);
    CHECK(sh_budget_profile_get() == SH_BUDGET_MODE_AUTO);
    CHECK(sh_budget_virtualize_apply(editor, 0) == SH_BUDGET_PROFILE_VANILLA);
    CHECK(memcmp(ed_limits, k_want_vanilla, sizeof k_want_vanilla) == 0);

    con_out[0] = 0;
    con_arg = "status";
    sh_budget_profile_console(1, &con_arg, NULL, con_out);
    free(editor);
}

/* ---- episode_transition + campaign_sdk_test.lua harness ---- */

static wchar_t g_store_root[MAX_PATH];
static char    g_store_root8[MAX_PATH];
static char    g_active_map_id[SH_STORE_MAP_ID_MAX + 1];
static char    g_mod_main_lua[32768];
static char    g_mod_log[16384];

static int ep_store_root(wchar_t *out, size_t cap)
{
    wcscpy_s(out, cap, g_store_root);
    return 1;
}

static int ep_store_map_id(char *out, size_t cap)
{
    if (!g_active_map_id[0]) return 0;
    strcpy_s(out, cap, g_active_map_id);
    return 1;
}

static void ep_store_log(const char *line)
{
    (void)line;
}

static const sh_script_store_ops k_ep_store_ops = { ep_store_root, ep_store_map_id, ep_store_log };

static int ep_src_list(void *ctx, const char *salt, sh_script_file_fn fn, void *fnctx)
{
    (void)ctx;
    if (_stricmp(salt, SALT_EP) != 0) return 0;
    fn(fnctx, "main.lua");
    return 1;
}

static int ep_src_read(void *ctx, const char *salt, const char *rel, char **text, size_t *len)
{
    (void)ctx;
    if (_stricmp(salt, SALT_EP) != 0 || _stricmp(rel, "main.lua") != 0) return 0;
    *len = strlen(g_mod_main_lua);
    *text = (char *)malloc(*len + 1);
    if (!*text) return -1;
    memcpy(*text, g_mod_main_lua, *len + 1);
    return 1;
}

static void ep_src_release(void *ctx, char *text)
{
    (void)ctx;
    free(text);
}

static const sh_script_source k_ep_source = { NULL, ep_src_list, ep_src_read, ep_src_release };

static void cat_log_line(void *ctx, const char *line)
{
    (void)ctx;
    strcat_s(g_mod_log, sizeof g_mod_log, line);
    strcat_s(g_mod_log, sizeof g_mod_log, "\n");
}

static char *slurp_file(const char *path)
{
    FILE *f = NULL;
    long sz;
    char *buf;
    if (fopen_s(&f, path, "rb") != 0 || !f) return NULL;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return NULL; }
    buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    buf[fread(buf, 1, (size_t)sz, f)] = 0;
    fclose(f);
    return buf;
}

static int file_exists_a(const char *path)
{
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

static void cleanup_dir_flat(const char *dir)
{
    char pat[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    _snprintf_s(pat, sizeof pat, _TRUNCATE, "%s\\*", dir);
    h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            char child[MAX_PATH];
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            _snprintf_s(child, sizeof child, _TRUNCATE, "%s\\%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                cleanup_dir_flat(child);
            else
                DeleteFileA(child);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir);
}

static void test_episode_and_campaign_sdk(const char *lua_test_path)
{
    wchar_t tmp_base[MAX_PATH];
    size_t conv = 0;
    char *sdk_body;
    sh_script_mod_desc mod;
    sh_episode_handoff h;
    char store_file[MAX_PATH];

    CHECK(lua_test_path != NULL && lua_test_path[0] != 0);
    sdk_body = slurp_file(lua_test_path);
    CHECK(sdk_body != NULL);
    if (!sdk_body) return;

    GetTempPathW(MAX_PATH, tmp_base);
    _snwprintf_s(g_store_root, MAX_PATH, _TRUNCATE, L"%ssnapmap_ep_test_%lu",
                 tmp_base, (unsigned long)GetCurrentProcessId());
    wcstombs_s(&conv, g_store_root8, sizeof g_store_root8, g_store_root, _TRUNCATE);
    CreateDirectoryW(g_store_root, NULL);

    sh_episode_transition_reset();
    sh_episode_transition_register();
    sh_script_net_reset();
    sh_script_net_register();
    sh_script_store_set_ops(&k_ep_store_ops);
    sh_script_store_register();
    CHECK(sh_episode_transition_set_workspace(g_store_root8) == 1);

    /* Chapter 1: execute tests/campaign_sdk_test.lua inside a real script_runtime mod VM. */
    strcpy_s(g_active_map_id, sizeof g_active_map_id, "local-chapter01aaaaaaaa");
    _snprintf_s(g_mod_main_lua, sizeof g_mod_main_lua, _TRUNCATE,
                "api = %d\n%s\nif campaign_test_passed then print(\"CAMPAIGN_CH1_OK\") end\n",
                SH_SCRIPT_API_VERSION, sdk_body);
    free(sdk_body);

    mod.salt = SALT_EP;
    mod.name = "Episode Campaign Mod";
    CHECK(sh_script_map_start(&mod, 1, &k_ep_source, 99, 10.0) == 1);
    sh_script_tick(10.016, 0.016);
    if (sh_script_status(SALT_EP) != SH_SCRIPT_RUNNING) {
        char *stop = sh_script_stop_line_dup(SALT_EP);
        printf("  Chapter 1 stop: %s\n", stop ? stop : "(none)");
        free(stop);
    }
    CHECK(sh_script_status(SALT_EP) == SH_SCRIPT_RUNNING);

    g_mod_log[0] = 0;
    sh_script_log_read(SALT_EP, cat_log_line, NULL);
    CHECK(strstr(g_mod_log, "CAMPAIGN_CH1_OK") != NULL);

    /* Verify campaign.transition flushed dirty script_store files synchronously BEFORE map end! */
    CHECK(sh_episode_transition_flush_count() >= 1);
    _snprintf_s(store_file, sizeof store_file, _TRUNCATE, "%s\\store\\%s\\mod.json", g_store_root8, SALT_EP);
    CHECK(file_exists_a(store_file));
    _snprintf_s(store_file, sizeof store_file, _TRUNCATE, "%s\\store\\%s\\player.json", g_store_root8, SALT_EP);
    CHECK(file_exists_a(store_file));

    /* Verify staged C handoff record and consume the launch trigger while preserving spawn_pending. */
    CHECK(sh_episode_transition_peek(SALT_EP, &h) == 1);
    CHECK(h.active == 1 && h.spawn_pending == 1);
    CHECK(strcmp(h.episode_id, "mars_episode") == 0);
    CHECK(strcmp(h.target_chapter_id, "ch02_alpha_labs") == 0);
    CHECK(strcmp(h.spawn_tag, "airlock_entry") == 0);
    CHECK(strcmp(h.map_target, "chapters/ch02_alpha_labs.rawmap") == 0);
    CHECK(h.save_slot == 2 && h.checkpoint == 1);

    CHECK(sh_episode_transition_consume_launch(&h) == 1);
    CHECK(sh_episode_transition_consume_launch(&h) == 0); /* launch consumed once */

    sh_script_map_end();
    CHECK(sh_script_store_flush(5000) == 1);

    /* Chapter 2 load: pending_spawn() resolves "airlock_entry", restores slot 2 & auto-checkpoint, and consumes! */
    strcpy_s(g_active_map_id, sizeof g_active_map_id, "local-chapter02bbbbbbbb");
    _snprintf_s(g_mod_main_lua, sizeof g_mod_main_lua, _TRUNCATE,
        "api = %d\n"
        "local campaign = require(\"campaign\")\n"
        "local tag, info = campaign.pending_spawn()\n"
        "assert(tag == \"airlock_entry\", \"expected airlock_entry spawn tag\")\n"
        "assert(info and info.chapter_id == \"ch02_alpha_labs\" and info.slot == 2)\n"
        "assert(campaign.get_slot() == 2, \"slot 2 must carry into destination chapter\")\n"
        "local cp = campaign.load_checkpoint()\n"
        "assert(cp and cp.state and cp.state.keycard == \"blue\" and cp.state.power_cores == 3)\n"
        "assert(campaign.pending_spawn() == nil, \"pending_spawn must consume handoff once\")\n"
        "print(\"CAMPAIGN_CH2_OK\")\n",
        SH_SCRIPT_API_VERSION);

    CHECK(sh_script_map_start(&mod, 1, &k_ep_source, 100, 20.0) == 1);
    sh_script_tick(20.016, 0.016);
    if (sh_script_status(SALT_EP) != SH_SCRIPT_RUNNING) {
        char *stop = sh_script_stop_line_dup(SALT_EP);
        printf("  Chapter 2 stop: %s\n", stop ? stop : "(none)");
        free(stop);
    }
    CHECK(sh_script_status(SALT_EP) == SH_SCRIPT_RUNNING);
    g_mod_log[0] = 0;
    sh_script_log_read(SALT_EP, cat_log_line, NULL);
    CHECK(strstr(g_mod_log, "CAMPAIGN_CH2_OK") != NULL);
    sh_script_map_end();

    /* Client presentation realm: host-authoritative campaign.checkpoint and campaign.transition are refused cleanly. */
    sh_script_set_realm(SH_API_REALM_CLIENT);
    _snprintf_s(g_mod_main_lua, sizeof g_mod_main_lua, _TRUNCATE,
        "api = %d\n"
        "local campaign = require(\"campaign\")\n"
        "local ok_cp = campaign.checkpoint(\"x\", {})\n"
        "local ok_tr = campaign.transition(\"ch03\", {})\n"
        "assert(ok_cp == false and ok_tr == false)\n"
        "print(\"CAMPAIGN_CLIENT_GUARD_OK\")\n",
        SH_SCRIPT_API_VERSION);
    CHECK(sh_script_map_start(&mod, 1, &k_ep_source, 101, 30.0) == 1);
    sh_script_tick(30.016, 0.016);
    CHECK(sh_script_status(SALT_EP) == SH_SCRIPT_RUNNING);
    g_mod_log[0] = 0;
    sh_script_log_read(SALT_EP, cat_log_line, NULL);
    CHECK(strstr(g_mod_log, "CAMPAIGN_CLIENT_GUARD_OK") != NULL);
    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);

    sh_script_store_shutdown();
    sh_episode_transition_reset();
    sh_script_net_reset();
    cleanup_dir_flat(g_store_root8);
}

int main(int argc, char **argv)
{
    const char *lua_path = (argc > 1 && argv[1] && argv[1][0]) ? argv[1] : "campaign_sdk_test.lua";
    test_budget_virtualization();
    test_episode_and_campaign_sdk(lua_path);
    if (!g_fail) printf("PASS budget_virtualize_episode_test\n");
    return g_fail ? 1 : 0;
}
