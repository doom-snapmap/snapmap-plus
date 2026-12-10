/* script_logic_node_test.c -- Phase 3 Lane E1 pure unit tests:
 *   1. `type logic_node` SDK compiler (multi-pin inputs/outputs, typed sh_props defaults,
 *      Toybox row sedef, JSON schema output, error diagnostics).
 *   2. Runtime multi-pin dispatch (`on.node_input`, `node:node_props()`, `node:fire_output()`,
 *      `sh_script_node_reset()` teardown).
 *   3. Timeline dynamic `player1..player8` target parsing, extraction, and live spawnId binding. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "sdk_logic_node.h"
#include "modlook.h"
#include "timeline_tile.h"
#include "script/api/snapmap/script_node.h"
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/api/snapmap/script_api_snapmap.h"
#include "script/script_handles.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

static void test_sdk_logic_node_compiler(void)
{
    static const char k_src[] =
        "{\n"
        "  type logic_node\n"
        "  label \"Boss Wave Gate\"\n"
        "  description \"Controls a multi-phase boss wave.\"\n"
        "  category \"Boss Logic\"\n"
        "  inputs {\n"
        "    start \"Start Wave\"\n"
        "    abort \"Abort Wave\"\n"
        "  }\n"
        "  outputs {\n"
        "    on_clear \"On Wave Cleared\"\n"
        "    on_fail \"On Wave Failed\"\n"
        "  }\n"
        "  properties {\n"
        "    damage { type float default 42.5 label \"Damage\" description \"Base hit damage per wave.\" min 0 max 500 }\n"
        "    waves { type int default 3 label \"Waves\" min 1 max 10 }\n"
        "    boss_name { type string default \"Cyberdemon\" label \"Boss\" }\n"
        "    hard_mode { type bool default true label \"Hard Mode\" }\n"
        "    tier { type enum default \"nightmare\" options [ \"normal\" \"hard\" \"nightmare\" ] }\n"
        "    offset { type vec3 default [ 10 20 30 ] }\n"
        "  }\n"
        "}\n";
    sh_logic_node_result res;
    char why[512] = {0};
    char *needs = NULL;
    int rc;

    sh_sdk_logic_node_registry_reset();
    memset(&res, 0, sizeof res);
    rc = sh_sdk_logic_node_build("generated/decls/entitydef/mods/abcd1234/logic/boss_gate.decl",
                                 k_src, strlen(k_src), 0, &res, why, sizeof why, &needs);
    if (rc != SH_LOOK_CHANGED) printf("  compiler error: %s\n", why);
    CHECK(rc == SH_LOOK_CHANGED);
    CHECK(res.ninputs == 2);
    CHECK(res.noutputs == 2);
    CHECK(res.nprops == 6);
    CHECK(res.entity_def_text != NULL && strstr(res.entity_def_text, "snapmaps/logic/relay") != NULL);
    CHECK(res.entity_def_text != NULL && strstr(res.entity_def_text, "sh_node_type") != NULL);
    CHECK(res.entity_def_text != NULL && strstr(res.entity_def_text, "sh_props") != NULL);
    CHECK(res.entity_def_text != NULL && strstr(res.entity_def_text, "Cyberdemon") != NULL);
    CHECK(res.row_sedef_text != NULL && strstr(res.row_sedef_text, "logic/relay") != NULL);
    CHECK(res.schema_json != NULL && strstr(res.schema_json, "\"damage\"") != NULL);
    CHECK(res.schema_json != NULL && strstr(res.schema_json, "Base hit damage per wave.") != NULL);
    CHECK(res.schema_json != NULL && strstr(res.schema_json, "\"nightmare\"") != NULL);
    sh_sdk_logic_node_register_runtime(&res);
    {
        char *all = sh_sdk_logic_node_all_schemas_json();
        CHECK(all != NULL && strstr(all, "mods/abcd1234/logic/boss_gate") != NULL &&
              strstr(all, "Base hit damage per wave.") != NULL);
        free(all);
    }
    CHECK(strcmp(res.inputs[0].name, "start") == 0);
    CHECK(strcmp(res.inputs[1].name, "abort") == 0);
    CHECK(strcmp(res.outputs[0].name, "on_clear") == 0);
    CHECK(strcmp(res.outputs[1].name, "on_fail") == 0);

    /* Verify sh_props parser reads all typed defaults back cleanly */
    {
        sh_node_prop_bag bag;
        int n;
        memset(&bag, 0, sizeof bag);
        n = sh_script_node_parse_props_decl(res.entity_def_text, res.entity_def_len, &bag);
        CHECK(n >= 5);
        sh_node_prop_bag_free(&bag);
    }

    free(needs);
    sh_sdk_logic_node_free(&res);

    /* sh_sdk_logic_node_compile must not register duplicate hashed snapEditorEntityDef decls;
     * it records provides for canonical pin entityDefs and populates runtime pin lookups. */
    {
        char *compiled = NULL, *cneeds = NULL;
        size_t clen = 0;
        char nt[160] = {0}, pn[64] = {0};
        sh_sdk_logic_node_registry_reset();
        rc = sh_sdk_logic_node_compile("generated/decls/entitydef/mods/abcd1234/logic/boss_gate.decl",
                                       k_src, strlen(k_src), &compiled, &clen, why, sizeof why, &cneeds);
        CHECK(rc == SH_LOOK_CHANGED && compiled != NULL && clen > 0);
        CHECK(cneeds != NULL && strstr(cneeds, "snapEditorEntityDef") == NULL);
        CHECK(cneeds != NULL && strstr(cneeds, "snapmapplus/sdk/") == NULL);
        CHECK(cneeds != NULL && strstr(cneeds, "provides entityDef mods/abcd1234/logic/boss_gate/in/start\n") != NULL);
        CHECK(cneeds != NULL && strstr(cneeds, "provides entityDef mods/abcd1234/logic/boss_gate/out/on_clear\n") != NULL);
        CHECK(sh_sdk_logic_node_find_input_pin("mods/abcd1234/logic/boss_gate/in/start", nt, sizeof nt, pn, sizeof pn) == 1);
        CHECK(strcmp(nt, "mods/abcd1234/logic/boss_gate") == 0 && strcmp(pn, "start") == 0);
        CHECK(sh_sdk_logic_node_find_output_pin("mods/abcd1234/logic/boss_gate/out/on_clear", nt, sizeof nt, pn, sizeof pn) == 1);
        CHECK(strcmp(nt, "mods/abcd1234/logic/boss_gate") == 0 && strcmp(pn, "on_clear") == 0);
        free(compiled);
        free(cneeds);
    }

    /* Pin-path parser check */
    {
        char nt[128] = {0}, pin[64] = {0};
        int is_out = -1;
        CHECK(sh_script_node_parse_pin_path("mods/abcd1234/logic/boss_gate/in/start", nt, sizeof nt, pin, sizeof pin, &is_out) == 1);
        CHECK(is_out == 0 && strcmp(pin, "start") == 0);
        CHECK(sh_script_node_parse_pin_path("mods/abcd1234/logic/boss_gate/out/on_clear", nt, sizeof nt, pin, sizeof pin, &is_out) == 1);
        CHECK(is_out == 1 && strcmp(pin, "on_clear") == 0);
    }
    printf("[ok] sdk_logic_node_compiler\n");
}

static int g_fired_count = 0;
static char g_fired_pin[64] = {0};
static sh_script_handle g_fired_node = 0;
static sh_script_handle g_fired_act = 0;
static int g_hook_wanted = 0;

static const char k_parent_decl[] =
    "{\n"
    "  edit = {\n"
    "    sh_node_type = \"mods/abcd1234/logic/boss_gate\";\n"
    "    sh_props = {\n"
    "      damage = 42.5;\n"
    "      waves = 3;\n"
    "      hard_mode = true;\n"
    "      boss_name = \"Cyberdemon\";\n"
    "    }\n"
    "  }\n"
    "}\n";

static const char k_inst_decl[] =
    "{\n"
    "  edit = {\n"
    "    sh_props = {\n"
    "      waves = 7;\n"
    "      boss_name = \"Tyrant\";\n"
    "    }\n"
    "  }\n"
    "}\n";

static int fake_fire_output(void *ctx, sh_script_handle node, const char *pin, sh_script_handle act)
{
    (void)ctx;
    g_fired_count++;
    g_fired_node = node;
    g_fired_act = act;
    strncpy_s(g_fired_pin, sizeof g_fired_pin, pin ? pin : "", _TRUNCATE);
    return 1;
}

static int fake_read_decls(void *ctx, sh_script_handle node, const char **op, size_t *opl,
                           const char **oi, size_t *oil, int *ouid)
{
    (void)ctx; (void)node;
    if (op) *op = k_parent_decl;
    if (opl) *opl = strlen(k_parent_decl);
    if (oi) *oi = k_inst_decl;
    if (oil) *oil = strlen(k_inst_decl);
    if (ouid) *ouid = 63;
    return 1;
}

static void fake_want_hook(void *ctx) { (void)ctx; g_hook_wanted++; }

static const char k_test_lua[] =
    "api = 1\n"
    "seen_waves = 0\n"
    "seen_name = ''\n"
    "seen_dmg = 0\n"
    "on.node_input('boss_gate', 'start', function(n, act, props)\n"
    "  seen_waves = props.waves\n"
    "  seen_name = props.boss_name\n"
    "  seen_dmg = props.damage\n"
    "  local p2 = n:node_props()\n"
    "  if p2 and p2.waves == 7 then\n"
    "    n:fire_output('on_clear', act)\n"
    "  end\n"
    "end)\n";

static int mem_list(void *c, const char *salt, sh_script_file_fn fn, void *fc)
{
    (void)c;
    if (salt && strcmp(salt, "abcd1234") == 0) {
        fn(fc, "main.lua");
        return 1;
    }
    return 0;
}

static int mem_read(void *c, const char *salt, const char *relpath, char **text, size_t *len)
{
    (void)c;
    if (salt && strcmp(salt, "abcd1234") == 0 && relpath && strcmp(relpath, "main.lua") == 0) {
        size_t n = strlen(k_test_lua);
        char *buf = (char *)malloc(n + 1);
        if (!buf) return -1;
        memcpy(buf, k_test_lua, n + 1);
        *text = buf;
        *len = n;
        return 1;
    }
    return 0;
}

static void mem_release(void *c, char *text) { (void)c; free(text); }

static int g_fake_ent_token;
static void *fake_resolve(uint32_t spawn_id) { (void)spawn_id; return &g_fake_ent_token; }

static void test_runtime_logic_node_lua(void)
{
    sh_script_engine eng;
    sh_script_logic_node_ops lops;
    sh_script_mod_desc mod;
    sh_script_source src;
    sh_script_handle h_node = 0, h_act = 0;

    memset(&eng, 0, sizeof eng);
    memset(&lops, 0, sizeof lops);
    lops.fire_output = fake_fire_output;
    lops.read_decls = fake_read_decls;
    lops.want_input_hook = fake_want_hook;

    sh_script_handles_reset();
    sh_script_handles_set_resolver(fake_resolve);
    sh_script_node_reset();
    sh_script_api_set_engine(&eng);
    sh_script_logic_node_set_ops(&lops);
    sh_script_api_register();
    sh_script_node_api_register();

    memset(&mod, 0, sizeof mod);
    mod.name = "Test";
    mod.salt = "abcd1234";
    memset(&src, 0, sizeof src);
    src.list = mem_list;
    src.read = mem_read;
    src.release = mem_release;

    g_fired_count = 0;
    g_hook_wanted = 0;
    CHECK(sh_script_map_start(&mod, 1, &src, 1, 0.0) == 1);
    CHECK(g_hook_wanted >= 1);
    CHECK(sh_script_node_input_listener_count() == 1);

    h_node = sh_script_handles_add_named(0, 101, "boss_gate_63\nmods/abcd1234/logic/boss_gate", NULL);
    h_act = sh_script_handles_add_named(0, 102, "player1\nplayer/coop/player", NULL);
    CHECK(h_node != 0 && h_act != 0);

    CHECK(sh_script_node_dispatch_input(h_node, h_act, "mods/abcd1234/logic/boss_gate", "Gate 1", "start",
                                        k_parent_decl, strlen(k_parent_decl),
                                        k_inst_decl, strlen(k_inst_decl)) == 1);
    CHECK(g_fired_count == 1);
    CHECK(g_fired_node == h_node);
    CHECK(g_fired_act == h_act);
    CHECK(strcmp(g_fired_pin, "on_clear") == 0);

    /* Non-matching pin must not fire */
    CHECK(sh_script_node_dispatch_input(h_node, h_act, "mods/abcd1234/logic/boss_gate", "Gate 1", "abort",
                                        k_parent_decl, strlen(k_parent_decl),
                                        k_inst_decl, strlen(k_inst_decl)) == 0);
    CHECK(g_fired_count == 1);

    sh_script_map_close(1);
    sh_script_node_reset();
    CHECK(sh_script_node_input_listener_count() == 0);

    /* Client realm: top-level on.node_input must no-op without stopping the client VM. */
    sh_script_set_realm(SH_API_REALM_CLIENT);
    CHECK(sh_script_map_start(&mod, 1, &src, 1, 0.0) == 1);
    CHECK(sh_script_status("abcd1234") == SH_SCRIPT_RUNNING);
    CHECK(sh_script_node_input_listener_count() == 0);
    sh_script_map_close(1);
    sh_script_node_reset();
    sh_script_set_realm(SH_API_REALM_SERVER);
    printf("[ok] runtime_logic_node_lua\n");
}

static uint32_t fake_player_sid(void *ctx, int idx)
{
    const uint32_t *sids = (const uint32_t *)ctx;
    if (idx < 0 || idx >= 8) return SH_TL_SPAWN_ID_NONE;
    return sids[idx];
}

static void test_timeline_dynamic_player_targets(void)
{
    static const char k_tl_decl[] =
        "{\n"
        "  edit = {\n"
        "    componentTimeLine = {\n"
        "      entityEvents = {\n"
        "        num = 3;\n"
        "        item[0] = {\n"
        "          entity = \"player1\";\n"
        "        }\n"
        "        item[1] = {\n"
        "          entity = \"door_main\";\n"
        "        }\n"
        "        item[2] = {\n"
        "          entity = \"PLAYER4\";\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "  }\n"
        "}\n";
    int tracks[8];
    int n;

    CHECK(sh_tl_parse_player_target("player1") == 0);
    CHECK(sh_tl_parse_player_target("PLAYER8") == 7);
    CHECK(sh_tl_parse_player_target("player0") == -1);
    CHECK(sh_tl_parse_player_target("player9") == -1);
    CHECK(sh_tl_parse_player_target("door_main") == -1);

    n = sh_tl_extract_dynamic_tracks(k_tl_decl, strlen(k_tl_decl), tracks, 8);
    CHECK(n == 2);
    CHECK(tracks[0] == 0);
    CHECK(tracks[1] == -1);
    CHECK(tracks[2] == 3);

    /* Fake idComponentTimeLine + 3 track structs of stride SH_TL_TRACK_STRIDE (0x70) */
    {
        uint8_t comp[0x80];
        uint8_t track_buf[3 * SH_TL_TRACK_STRIDE];
        uint32_t sids[8] = { 0x01000011u, SH_TL_SPAWN_ID_NONE, SH_TL_SPAWN_ID_NONE, 0x01000044u,
                             SH_TL_SPAWN_ID_NONE, SH_TL_SPAWN_ID_NONE, SH_TL_SPAWN_ID_NONE, SH_TL_SPAWN_ID_NONE };
        sh_tl_player_resolver res = { sids, fake_player_sid };
        uint8_t *p_tracks = track_buf;
        int32_t cnt = 3;
        int bound;

        memset(comp, 0, sizeof comp);
        memset(track_buf, 0, sizeof track_buf);
        memcpy(comp + SH_TL_TRACKS_DATA_OFF, &p_tracks, sizeof p_tracks);
        memcpy(comp + SH_TL_TRACKS_COUNT_OFF, &cnt, sizeof cnt);

        /* Initialize unresolved spawnIds on tracks 0 and 2 */
        *(uint32_t *)(track_buf + 0 * SH_TL_TRACK_STRIDE + 0x00) = SH_TL_SPAWN_ID_NONE;
        *(uint32_t *)(track_buf + 2 * SH_TL_TRACK_STRIDE + 0x00) = SH_TL_SPAWN_ID_NONE;

        bound = sh_tl_resolve_dynamic_targets(comp, tracks, 3, &res);
        CHECK(bound == 2);
        CHECK(*(uint32_t *)(track_buf + 0 * SH_TL_TRACK_STRIDE + 0x00) == 0x01000011u);
        CHECK(*(uint32_t *)(track_buf + 2 * SH_TL_TRACK_STRIDE + 0x00) == 0x01000044u);
    }
    printf("[ok] timeline_dynamic_player_targets\n");
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    test_sdk_logic_node_compiler();
    test_runtime_logic_node_lua();
    test_timeline_dynamic_player_targets();
    if (g_fail) {
        printf("script_logic_node_test: FAILED\n");
        return 1;
    }
    printf("script_logic_node_test: ok\n");
    return 0;
}
