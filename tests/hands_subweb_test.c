/* hands_subweb_test.c -- unit tests for additive first-person hands animWeb subWeb composition
 * (hands_subweb.c): native bare DOOM 2016 animWeb syntax, assignment-style syntax, multi-mod
 * multi-model non-colliding modelIndex remapping, modelIndex 0 preservation, duplicate model
 * deduplication, duplicate subWeb skipping, num count updates, vanilla byte preservation,
 * the weapon-switch edges between added subWebs and the rest of the web, and the mod.json
 * registry builder/reader. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hands_subweb.h"

static int g_checks, g_failed;
#define CHECK(x) do { g_checks++; if (!(x)) { g_failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

static int has(const char *hay, const char *needle)
{
    return hay && needle && strstr(hay, needle) != NULL;
}

/* ---- 1. Native bare DOOM 2016 animWeb single-mod + multi-mod composition ---- */

static const char *STOCK_BARE =
"{\n"
"\tprops {\n"
"\t\teditPos ( 100 -20 1.5 )\n"
"\t\tgridSize 32\n"
"\t\tmodelInfos {\n"
"\t\t\t\"zion/player/human/base/mp.md6\" \"\"\t// modelIndex 0\n"
"\t\t\t\"zion/objects/weapons/stock_a.md6\" \"\"\t// modelIndex 1\n"
"\t\t\t\"zion/objects/weapons/stock_b.md6\" \"\"\t// modelIndex 2\n"
"\t\t}\n"
"\t}\n"
"\tstates {\n"
"\t\tstate \"idle\" {\n"
"\t\t}\n"
"\t\tstate \"shoot\" {\n"
"\t\t}\n"
"\t}\n"
"\tscalars {\n"
"\t\tbringDownAnimRate 1\n"
"\t}\n"
"\tsubWebs {\n"
"\t\tsubWeb \"stock_one\" {\n"
"\t\t\tnode \"idle\" {\n"
"\t\t\t\tblendTrees {\n"
"\t\t\t\t\ttree {\n"
"\t\t\t\t\t\tmodelIndex 0\t// untouched hands\n"
"\t\t\t\t\t\tblendEq \"anim0\"\n"
"\t\t\t\t\t}\n"
"\t\t\t\t\ttree {\n"
"\t\t\t\t\t\tmodelIndex 1\t// untouched stock weapon\n"
"\t\t\t\t\t\tblendEq \"anim0\"\n"
"\t\t\t\t\t}\n"
"\t\t\t\t}\n"
"\t\t\t}\n"
"\t\t}\n"
"\t}\n"
"}\n";

static void test_bare_single_and_multi_mod(void)
{
    /* Mod A adds 2 models (local 1 -> global 3, local 2 -> global 4) and 1 subweb */
    const char *frag_a =
        "{\n"
        "\tmodelInfos {\n"
        "\t\t\"mods/aaaa1111/arm_a.md6\" \"\"\n"
        "\t\t\"mods/aaaa1111/arm_a_aux.md6\" \"\"\n"
        "\t}\n"
        "\tstates {\n"
        "\t\tstate \"idle\" { }\n"
        "\t\tstate \"custom_vent\" { }\n"
        "\t}\n"
        "\tscalars {\n"
        "\t\tbringDownAnimRate 1\n"
        "\t\tventCharge 0\n"
        "\t}\n"
        "\tsubWebs {\n"
        "\t\tsubWeb \"custom_alpha\" {\n"
        "\t\t\tnode \"shoot\" {\n"
        "\t\t\t\t// comment mentioning modelIndex 1 must not be edited\n"
        "\t\t\t\tlabel \"modelIndex 2 inside string\"\n"
        "\t\t\t\tblendTrees {\n"
        "\t\t\t\t\ttree {\n"
        "\t\t\t\t\t\tmodelIndex 0\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t\ttree {\n"
        "\t\t\t\t\t\tmodelIndex 1\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t\ttree {\n"
        "\t\t\t\t\t\tmodelIndex 2\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        "}\n";

    /* Mod B reuses one stock model (local 1 -> global 2), reuses Mod A's model (local 2 -> global 3),
     * adds one brand-new model (local 3 -> global 5), and tries a duplicate subweb name plus a new one. */
    const char *frag_b =
        "{\n"
        "\tmodelInfos {\n"
        "\t\t\"ZION/objects/weapons/stock_b.md6\" \"\"\n"
        "\t\t\"mods/aaaa1111/arm_a.md6\" \"\"\n"
        "\t\t\"mods/bbbb2222/arm_b.md6\" \"\"\n"
        "\t}\n"
        "\tsubWebs {\n"
        "\t\tsubWeb \"custom_alpha\" {\n"
        "\t\t\tnode \"dup\" { }\n"
        "\t\t}\n"
        "\t\tsubWeb \"custom_beta\" {\n"
        "\t\t\tnode \"idle\" {\n"
        "\t\t\t\tblendTrees {\n"
        "\t\t\t\t\ttree { modelIndex 0 }\n"
        "\t\t\t\t\ttree { modelIndex 1 }\n"
        "\t\t\t\t\ttree { modelIndex 2 }\n"
        "\t\t\t\t\ttree { modelIndex 3 }\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        "}\n";

    char *out = NULL;
    size_t out_len = 0;
    sh_hs_stats st;

    /* Single-mod compose */
    {
        const char *frags[1] = { frag_a };
        size_t flens[1] = { strlen(frag_a) };
        int rc = sh_hands_subweb_compose(STOCK_BARE, strlen(STOCK_BARE), frags, flens, 1, &out, &out_len, &st);
        CHECK(rc == 1 && out && out_len == strlen(out));
        CHECK(st.models_before == 3 && st.models_added == 2 && st.models_reused == 0);
        CHECK(st.subwebs_before == 1 && st.subwebs_added == 1 && st.subwebs_skipped == 0);
        /* Vanilla prefix and stock subweb preserved verbatim */
        CHECK(has(out, "\t\teditPos ( 100 -20 1.5 )\n\t\tgridSize 32\n"));
        CHECK(has(out, "modelIndex 1\t// untouched stock weapon"));
        /* New models appended with indices 3 and 4 */
        CHECK(has(out, "\"mods/aaaa1111/arm_a.md6\" \"\"\t// modelIndex 3"));
        CHECK(has(out, "\"mods/aaaa1111/arm_a_aux.md6\" \"\"\t// modelIndex 4"));
        /* Remapped indices inside custom_alpha, modelIndex 0 preserved, comments/strings untouched */
        CHECK(has(out, "subWeb \"custom_alpha\""));
        CHECK(has(out, "// comment mentioning modelIndex 1 must not be edited"));
        CHECK(has(out, "label \"modelIndex 2 inside string\""));
        {
            const char *sw = strstr(out, "subWeb \"custom_alpha\"");
            CHECK(sw && has(sw, "modelIndex 0"));
            CHECK(sw && has(sw, "modelIndex 3"));
            CHECK(sw && has(sw, "modelIndex 4"));
            CHECK(sw && !has(sw, "\t\t\t\t\t\tmodelIndex 1"));
            CHECK(sw && !has(sw, "\t\t\t\t\t\tmodelIndex 2"));
        }
        /* Custom state and scalar added without duplicating existing idle / bringDownAnimRate */
        CHECK(has(out, "state \"custom_vent\""));
        CHECK(has(out, "ventCharge 0"));
        free(out);
        out = NULL;
    }

    /* Two-mod multi-model compose with dedup + duplicate subweb guard */
    {
        const char *frags[2] = { frag_a, frag_b };
        size_t flens[2] = { strlen(frag_a), strlen(frag_b) };
        int rc = sh_hands_subweb_compose(STOCK_BARE, strlen(STOCK_BARE), frags, flens, 2, &out, &out_len, &st);
        CHECK(rc == 1 && out && out_len == strlen(out));
        CHECK(st.models_before == 3 && st.models_added == 3 && st.models_reused == 2);
        CHECK(st.subwebs_before == 1 && st.subwebs_added == 2 && st.subwebs_skipped == 1);
        CHECK(has(out, "\"mods/bbbb2222/arm_b.md6\" \"\"\t// modelIndex 5"));
        /* Duplicate custom_alpha from Mod B was skipped */
        CHECK(!has(out, "node \"dup\""));
        {
            const char *swb = strstr(out, "subWeb \"custom_beta\"");
            CHECK(swb != NULL);
            /* local 0 -> 0, local 1 (stock_b) -> 2, local 2 (arm_a) -> 3, local 3 (arm_b) -> 5 */
            CHECK(swb && has(swb, "tree { modelIndex 0 }"));
            CHECK(swb && has(swb, "tree { modelIndex 2 }"));
            CHECK(swb && has(swb, "tree { modelIndex 3 }"));
            CHECK(swb && has(swb, "tree { modelIndex 5 }"));
        }
        free(out);
        out = NULL;
    }
}

/* ---- 2. Assignment-style (`edit = { modelInfos = { num = ... } subWebs = { num = ... } }`) ---- */

static const char *STOCK_ASSIGN =
"{\n"
"\tedit = {\n"
"\t\theaderFlag = true;\n"
"\t\tmodelInfos = {\n"
"\t\t\tnum = 2;\n"
"\t\t\titem[0] = {\n"
"\t\t\t\tmodel = \"zion/player/human/base/mp.md6\";\n"
"\t\t\t}\n"
"\t\t\titem[1] = {\n"
"\t\t\t\tmodel = \"zion/objects/weapons/stock_a.md6\";\n"
"\t\t\t}\n"
"\t\t}\n"
"\t\tmiddleTag = \"keep_me_exact\";\n"
"\t\tsubWebs = {\n"
"\t\t\tnum = 1;\n"
"\t\t\titem[0] = {\n"
"\t\t\t\tname = \"stock_one\";\n"
"\t\t\t\tmodelIndex = 1;\n"
"\t\t\t}\n"
"\t\t}\n"
"\t\tfooterFlag = 99;\n"
"\t}\n"
"}\n";

static void test_assign_style_compose(void)
{
    /* Fragment 1 omits `num` to verify num-optional parsing; adds 1 model and 1 subweb */
    const char *frag1 =
        "{\n"
        "\tedit = {\n"
        "\t\tmodelInfos = {\n"
        "\t\t\titem[0] = {\n"
        "\t\t\t\tmodel = \"mods/1111aaaa/tool_one.md6\";\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tsubWebs = {\n"
        "\t\t\titem[0] = {\n"
        "\t\t\t\tname = \"tool_one_web\";\n"
        "\t\t\t\thands = { modelIndex = 0; }\n"
        "\t\t\t\tprop = { modelIndex = 1; }\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        "}\n";

    /* Fragment 2 includes explicit `num`, reuses tool_one.md6, adds tool_two.md6 */
    const char *frag2 =
        "{\n"
        "\tedit = {\n"
        "\t\tmodelInfos = {\n"
        "\t\t\tnum = 2;\n"
        "\t\t\titem[0] = { model = \"mods/1111aaaa/tool_one.md6\"; }\n"
        "\t\t\titem[1] = { model = \"mods/2222bbbb/tool_two.md6\"; }\n"
        "\t\t}\n"
        "\t\tsubWebs = {\n"
        "\t\t\tnum = 1;\n"
        "\t\t\titem[0] = {\n"
        "\t\t\t\tname = \"tool_two_web\";\n"
        "\t\t\t\thands = { modelIndex = 0; }\n"
        "\t\t\t\tfirst = { modelIndex = 1; }\n"
        "\t\t\t\tsecond = { modelIndex = 2; }\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        "}\n";

    const char *frags[2] = { frag1, frag2 };
    size_t flens[2] = { strlen(frag1), strlen(frag2) };
    char *out = NULL;
    size_t out_len = 0;
    sh_hs_stats st;

    int rc = sh_hands_subweb_compose(STOCK_ASSIGN, strlen(STOCK_ASSIGN), frags, flens, 2, &out, &out_len, &st);
    CHECK(rc == 1 && out && out_len == strlen(out));
    CHECK(st.models_before == 2 && st.models_added == 2 && st.models_reused == 1);
    CHECK(st.subwebs_before == 1 && st.subwebs_added == 2 && st.subwebs_skipped == 0);

    /* num counts updated: modelInfos 2 -> 4, subWebs 1 -> 3 */
    CHECK(has(out, "modelInfos = {\n\t\t\tnum = 4;"));
    CHECK(has(out, "subWebs = {\n\t\t\tnum = 3;"));
    /* Unrelated stock fields preserved byte-for-byte */
    CHECK(has(out, "\t\theaderFlag = true;\n"));
    CHECK(has(out, "\t\tmiddleTag = \"keep_me_exact\";\n"));
    CHECK(has(out, "\t\tfooterFlag = 99;\n"));
    /* Added model items at indices 2 and 3 */
    CHECK(has(out, "item[2] = {\n\t\t\t\tmodel = \"mods/1111aaaa/tool_one.md6\";"));
    CHECK(has(out, "item[3] = {\n\t\t\t\tmodel = \"mods/2222bbbb/tool_two.md6\";"));
    /* Subweb 1 (tool_one_web): local 0 -> 0, local 1 -> 2 */
    {
        const char *s1 = strstr(out, "name = \"tool_one_web\"");
        const char *s2 = strstr(out, "name = \"tool_two_web\"");
        CHECK(s1 && s2 && s1 < s2);
        CHECK(has(s1, "hands = { modelIndex = 0; }"));
        CHECK(has(s1, "prop = { modelIndex = 2; }"));
        /* Subweb 2 (tool_two_web): local 0 -> 0, local 1 (reused tool_one) -> 2, local 2 (tool_two) -> 3 */
        CHECK(has(s2, "hands = { modelIndex = 0; }"));
        CHECK(has(s2, "first = { modelIndex = 2; }"));
        CHECK(has(s2, "second = { modelIndex = 3; }"));
    }
    free(out);
}

/* ---- 3. Registry builder & request extractor ---- */

typedef struct fake_file { const char *path, *req, *text; } fake_file;
static const fake_file *g_files;
static int g_nfiles;
static char g_warns[8][320];
static int g_nwarns;

static int fake_read(void *ctx, const char *path, char **text, size_t *len, char **request)
{
    int i;
    (void)ctx;
    for (i = 0; i < g_nfiles; i++) {
        if (_stricmp(g_files[i].path, path) == 0) {
            if (!g_files[i].text) return -1;
            *len = strlen(g_files[i].text);
            *text = (char *)malloc(*len + 1);
            memcpy(*text, g_files[i].text, *len + 1);
            if (request) *request = _strdup(g_files[i].req);
            return 1;
        }
    }
    return 0;
}

static void fake_warn(void *ctx, const char *line)
{
    (void)ctx;
    if (g_nwarns < 8) {
        strncpy(g_warns[g_nwarns], line, sizeof g_warns[0] - 1);
        g_warns[g_nwarns][sizeof g_warns[0] - 1] = 0;
    }
    g_nwarns++;
}

static void test_registry(void)
{
    static const fake_file files[] = {
        { "decls/hands_subweb/alpha.decl", "mods/abcd1234/hands_subweb/alpha.decl",
          "{ modelInfos { \"mods/abcd1234/alpha.md6\" \"\" } subWebs { subWeb \"alpha_web\" { } } }" },
        { "decls/hands_subweb/empty.decl", "mods/abcd1234/hands_subweb/empty.decl",
          "{ modelInfos { \"mods/abcd1234/unused.md6\" \"\" } }" },
        { "decls/hands_subweb/locked.decl", "mods/abcd1234/hands_subweb/locked.decl", NULL },
    };
    const char *paths[] = {
        "decls/hands_subweb/alpha.decl",
        "decls/hands_subweb/alpha.decl",   /* duplicate */
        "decls/hands_subweb/empty.decl",   /* no subWeb */
        "decls/hands_subweb/missing.decl", /* not found */
        "decls/hands_subweb/locked.decl"   /* unreadable */
    };
    int oom = 0;
    char *json;
    char reg_obj[512];
    char **reqs = NULL;
    int nreqs = 0;

    g_files = files;
    g_nfiles = 3;
    g_nwarns = 0;
    json = sh_hs_build_registry("abcd1234", paths, 5, fake_read, NULL, fake_warn, NULL, &oom);
    CHECK(!oom && json != NULL);
    CHECK(g_nwarns == 4);
    CHECK(has(json, "\"request\":\"mods/abcd1234/hands_subweb/alpha.decl\""));
    CHECK(has(json, "\"models\":[\"mods/abcd1234/alpha.md6\"]"));
    CHECK(has(json, "\"subwebs\":[\"alpha_web\"]"));

    snprintf(reg_obj, sizeof reg_obj, "{\"handsSubwebs\":%s}", json);
    CHECK(sh_hs_registry_requests(reg_obj, &reqs, &nreqs) == 1);
    CHECK(nreqs == 1 && reqs && strcmp(reqs[0], "mods/abcd1234/hands_subweb/alpha.decl") == 0);
    sh_hs_requests_free(reqs, nreqs);
    free(json);
}

/* ---- 4. Weapon-switch edges between added subWebs and the rest of the web ---- */

static int count_text(const char *hay, const char *needle)
{
    int n = 0;
    const char *p;
    for (p = strstr(hay, needle); p; p = strstr(p + 1, needle)) n++;
    return n;
}

/* How many edges `node` of `subweb` has to `to_state` of `to_subweb` in the composed text. */
static int count_switch_edges(const char *web, const char *subweb, const char *node,
                              const char *to_state, const char *to_subweb)
{
    char open[160], next[] = "\n\t\tsubWeb \"", want[320];
    const char *sw, *sw_end, *nd, *nd_end, *p;
    int n = 0;
    snprintf(open, sizeof open, "\t\tsubWeb \"%s\" {", subweb);
    sw = strstr(web, open);
    if (!sw) return -1;
    sw_end = strstr(sw + 1, next);
    if (!sw_end) sw_end = web + strlen(web);
    snprintf(open, sizeof open, "node \"%s\" {", node);
    nd = strstr(sw, open);
    if (!nd || nd >= sw_end) return -1;
    nd_end = strstr(nd + 1, "node \"");
    if (!nd_end || nd_end > sw_end) nd_end = sw_end;
    snprintf(want, sizeof want, "toState \"%s\"\n\t\t\t\t\t\ttoSubWeb \"%s\"", to_state, to_subweb);
    for (p = strstr(nd, want); p && p < nd_end; p = strstr(p + 1, want)) n++;
    return n;
}

static const char *STOCK_SWITCH =
"{\n"
"\tprops {\n"
"\t\tmodelInfos {\n"
"\t\t\t\"hands.md6\" \"\"\n"
"\t\t\t\"stock_gun.md6\" \"\"\n"
"\t\t}\n"
"\t}\n"
"\tstates {\n"
"\t\tstate \"bringdown\" {\n"
"\t\t}\n"
"\t}\n"
"\tscalars {\n"
"\t\tzoomPCT 0\n"
"\t}\n"
"\tsubWebs {\n"
"\t\tsubWeb \"stock_intro\" {\n"
"\t\t\tnode \"bringdown\" {\n"
"\t\t\t\tedges {\n"
"\t\t\t\t\tedge {\n"
"\t\t\t\t\t\ttoState \"bringup\"\n"
"\t\t\t\t\t\ttoSubWeb \"stock_plain\"\n"
"\t\t\t\t\t}\n"
"\t\t\t\t}\n"
"\t\t\t}\n"
"\t\t\tnode \"bringup\" {\n"
"\t\t\t}\n"
"\t\t\tnode \"bringup_intro\" {\n"
"\t\t\t}\n"
"\t\t}\n"
"\t\tsubWeb \"stock_plain\" {\n"
"\t\t\tnode \"bringdown\" {\n"
"\t\t\t}\n"
"\t\t\tnode \"bringup\" {\n"
"\t\t\t}\n"
"\t\t}\n"
"\t\tsubWeb \"stock_no_switch\" {\n"
"\t\t\tnode \"idle\" {\n"
"\t\t\t}\n"
"\t\t}\n"
"\t}\n"
"}\n";

static void test_switch_edges(void)
{
    /* Mod A: an intro node, and one switch edge its author already wrote (kept, not doubled). */
    const char *frag_a =
        "{\n"
        "\tmodelInfos {\n"
        "\t\t\"mods/aaaa1111/gun_a.md6\" \"\"\n"
        "\t}\n"
        "\tscalars {\n"
        "\t\tzoomPCT 0\n"
        "\t\tgunCharge 0\n"
        "\t}\n"
        "\tsubWebs {\n"
        "\t\tsubWeb \"gun_a\" {\n"
        "\t\t\tnode \"bringdown\" {\n"
        "\t\t\t\tedges {\n"
        "\t\t\t\t\tedge {\n"
        "\t\t\t\t\t\ttoState \"bringup\"\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t\tedge {\n"
        "\t\t\t\t\t\ttoState \"bringup\"\n"
        "\t\t\t\t\t\ttoSubWeb \"stock_plain\"\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t\tnode \"bringup\" {\n"
        "\t\t\t}\n"
        "\t\t\tnode \"bringup_intro\" {\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        "}\n";
    /* Mod B: no intro node, a bringdown with no edges block at all. */
    const char *frag_b =
        "{\n"
        "\tmodelInfos {\n"
        "\t\t\"mods/bbbb2222/gun_b.md6\" \"\"\n"
        "\t}\n"
        "\tsubWebs {\n"
        "\t\tsubWeb \"gun_b\" {\n"
        "\t\t\tnode \"bringdown\" {\n"
        "\t\t\t}\n"
        "\t\t\tnode \"bringup\" {\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        "}\n";
    const char *frags[2] = { frag_a, frag_b };
    size_t flens[2] = { strlen(frag_a), strlen(frag_b) };
    char *out = NULL;
    size_t out_len = 0;
    sh_hs_stats st;
    int rc = sh_hands_subweb_compose(STOCK_SWITCH, strlen(STOCK_SWITCH), frags, flens, 2, &out, &out_len, &st);
    CHECK(rc == 1 && out && out_len == strlen(out));
    CHECK(st.subwebs_added == 2);

    /* Into each added subWeb, from every stock bringdown: its bringup, and its intro only where it has one. */
    CHECK(count_switch_edges(out, "stock_intro", "bringdown", "bringup", "gun_a") == 1);
    CHECK(count_switch_edges(out, "stock_intro", "bringdown", "bringup_intro", "gun_a") == 1);
    CHECK(count_switch_edges(out, "stock_intro", "bringdown", "bringup", "gun_b") == 1);
    CHECK(count_switch_edges(out, "stock_intro", "bringdown", "bringup_intro", "gun_b") == 0);
    /* A stock bringdown with no edges block gains one. */
    CHECK(count_switch_edges(out, "stock_plain", "bringdown", "bringup", "gun_a") == 1);
    CHECK(count_switch_edges(out, "stock_plain", "bringdown", "bringup_intro", "gun_a") == 1);
    CHECK(count_switch_edges(out, "stock_plain", "bringdown", "bringup", "gun_b") == 1);
    CHECK(has(out, "\t\t\tnode \"bringdown\" {\n\t\t\t\tedges {\n\t\t\t\t\tedge {\n\t\t\t\t\t\ttoState \"bringup\"\n"
                   "\t\t\t\t\t\ttoSubWeb \"gun_a\"\n"));
    /* The stock edge that was there stays, once. */
    CHECK(count_switch_edges(out, "stock_intro", "bringdown", "bringup", "stock_plain") == 1);

    /* Out of each added subWeb, to every other subWeb that has a bringup. */
    CHECK(count_switch_edges(out, "gun_a", "bringdown", "bringup", "stock_intro") == 1);
    CHECK(count_switch_edges(out, "gun_a", "bringdown", "bringup_intro", "stock_intro") == 1);
    CHECK(count_switch_edges(out, "gun_a", "bringdown", "bringup", "stock_plain") == 1);   /* the author's own */
    CHECK(count_switch_edges(out, "gun_a", "bringdown", "bringup", "gun_b") == 1);
    CHECK(count_switch_edges(out, "gun_a", "bringdown", "bringup", "gun_a") == 0);
    CHECK(count_switch_edges(out, "gun_a", "bringdown", "bringup", "stock_no_switch") == 0);
    CHECK(count_switch_edges(out, "gun_b", "bringdown", "bringup", "gun_a") == 1);
    CHECK(count_switch_edges(out, "gun_b", "bringdown", "bringup_intro", "gun_a") == 1);
    CHECK(count_switch_edges(out, "gun_b", "bringdown", "bringup", "stock_intro") == 1);
    CHECK(count_switch_edges(out, "gun_b", "bringdown", "bringup", "stock_plain") == 1);
    CHECK(count_switch_edges(out, "gun_b", "bringdown", "bringup", "gun_b") == 0);

    /* stock_intro +3, stock_plain +3, gun_a +3 (one was its own), gun_b +5. */
    CHECK(st.switch_edges_added == 14);
    /* An edge is written as the stock web writes one. */
    CHECK(has(out, "\t\t\t\t\t\ttoSubWeb \"gun_b\"\n\t\t\t\t\t\tblendParms {\n\t\t\t\t\t\t\tsrcAnim \"\"\n"));
    CHECK(has(out, "\t\t\t\t\t\t\tdestDuration 3\n\t\t\t\t\t\t\tsourceEndRelative\n\t\t\t\t\t\t}\n\t\t\t\t\t}\n"));
    /* A scalar the web lacks is declared once; one it has is not repeated. */
    CHECK(has(out, "\t\tgunCharge 0\n"));
    CHECK(count_text(out, "zoomPCT 0") == 1);
    /* The subWeb with no switch nodes is untouched. */
    CHECK(has(out, "\t\tsubWeb \"stock_no_switch\" {\n\t\t\tnode \"idle\" {\n\t\t\t}\n\t\t}\n"));
    free(out);

    /* Composing the composed text again adds nothing: every edge is already there. */
    {
        char *first = NULL, *second = NULL;
        size_t n1 = 0, n2 = 0;
        const char *one[1] = { frag_b };
        size_t one_len[1] = { strlen(frag_b) };
        CHECK(sh_hands_subweb_compose(STOCK_SWITCH, strlen(STOCK_SWITCH), one, one_len, 1, &first, &n1, &st) == 1);
        CHECK(st.switch_edges_added == 5);
        CHECK(sh_hands_subweb_compose(first, n1, one, one_len, 1, &second, &n2, &st) == 1);
        CHECK(st.subwebs_added == 0 && st.subwebs_skipped == 1 && st.switch_edges_added == 0);
        CHECK(second && n2 == n1 && memcmp(first, second, n1) == 0);
        free(first);
        free(second);
    }
}

/* ---- 5. Scale test (80 subWebs) and int16 32,767 edge-ceiling refusal ---- */

static void test_scale_and_edge_limit(void)
{
    /* 80 custom subWebs without bringup_intro / generic_unhide_mod_select on top of STOCK_SWITCH (3 stock):
     * 82 subWebs with bringdown/bringup -> ~82*81 switch edges + ~600 internal edges << 32,767. */
    enum { N_SAFE = 80 };
    char *frags[N_SAFE];
    size_t flens[N_SAFE];
    char *out = NULL;
    size_t out_len = 0;
    sh_hs_stats st;
    int i, rc;

    for (i = 0; i < N_SAFE; i++) {
        char buf[512];
        int n = snprintf(buf, sizeof buf,
            "{\n"
            "\tmodelInfos {\n"
            "\t\t\"mods/pack0001/w_%03d.md6\" \"\"\n"
            "\t}\n"
            "\tsubWebs {\n"
            "\t\tsubWeb \"pack_w_%03d\" {\n"
            "\t\t\tnode \"bringdown\" {\n"
            "\t\t\t}\n"
            "\t\t\tnode \"bringup\" {\n"
            "\t\t\t\tedges {\n"
            "\t\t\t\t\tedge { toState \"idle\" }\n"
            "\t\t\t\t}\n"
            "\t\t\t}\n"
            "\t\t\tnode \"idle\" {\n"
            "\t\t\t\tedges {\n"
            "\t\t\t\t\tedge { toState \"bringdown\" }\n"
            "\t\t\t\t}\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}\n"
            "}\n", i, i);
        frags[i] = (char *)malloc((size_t)n + 1);
        memcpy(frags[i], buf, (size_t)n + 1);
        flens[i] = (size_t)n;
    }

    rc = sh_hands_subweb_compose(STOCK_SWITCH, strlen(STOCK_SWITCH),
                                 (const char *const *)frags, flens, N_SAFE, &out, &out_len, &st);
    CHECK(rc == 1 && out != NULL && out_len == strlen(out));
    CHECK(st.subwebs_added == N_SAFE);
    CHECK(st.edges_before == 1);
    CHECK(st.internal_edges_added == N_SAFE * 2);
    CHECK(st.edges_total == st.edges_before + st.internal_edges_added + st.switch_edges_added);
    CHECK(st.edges_total < SH_HS_EDGE_WARN && st.edge_warn == 0 && st.edge_limit_hit == 0);
    /* Verify no bringup_intro / generic_unhide_mod_select edges were emitted to subWebs that lack them. */
    CHECK(!has(out, "toState \"generic_unhide_mod_select\""));
    CHECK(count_switch_edges(out, "pack_w_000", "bringdown", "bringup", "pack_w_079") == 1);
    CHECK(count_switch_edges(out, "pack_w_000", "bringdown", "bringup_intro", "pack_w_079") == 0);
    CHECK(count_switch_edges(out, "pack_w_000", "bringdown", "bringup_intro", "stock_intro") == 1);
    free(out);
    out = NULL;
    for (i = 0; i < N_SAFE; i++) free(frags[i]);

    /* Exceeding SH_HS_EDGE_LIMIT (31,500) must refuse cleanly with SH_HS_ERR_EDGE_LIMIT (-2)
     * before DOOM 2016's signed int16 edgeIndex overflows at 32,767.
     * 115 subWebs each with bringup + bringup_intro + generic_unhide_mod_select -> ~115 * 114 * 3 > 39,000 edges. */
    {
        enum { N_OVER = 115 };
        char *ofrags[N_OVER];
        size_t oflens[N_OVER];
        for (i = 0; i < N_OVER; i++) {
            char buf[512];
            int n = snprintf(buf, sizeof buf,
                "{\n"
                "\tmodelInfos { \"mods/over0001/w_%03d.md6\" \"\" }\n"
                "\tsubWebs {\n"
                "\t\tsubWeb \"over_w_%03d\" {\n"
                "\t\t\tnode \"bringdown\" { }\n"
                "\t\t\tnode \"bringup\" { }\n"
                "\t\t\tnode \"bringup_intro\" { }\n"
                "\t\t\tnode \"generic_unhide_mod_select\" { }\n"
                "\t\t}\n"
                "\t}\n"
                "}\n", i, i);
            ofrags[i] = (char *)malloc((size_t)n + 1);
            memcpy(ofrags[i], buf, (size_t)n + 1);
            oflens[i] = (size_t)n;
        }
        rc = sh_hands_subweb_compose(STOCK_SWITCH, strlen(STOCK_SWITCH),
                                     (const char *const *)ofrags, oflens, N_OVER, &out, &out_len, &st);
        CHECK(rc == SH_HS_ERR_EDGE_LIMIT);
        CHECK(out == NULL && out_len == 0);
        CHECK(st.edge_limit_hit == 1 && st.edge_warn == 1);
        CHECK(st.edges_total > SH_HS_EDGE_LIMIT);
        for (i = 0; i < N_OVER; i++) free(ofrags[i]);
    }
}

int main(void)
{
    test_bare_single_and_multi_mod();
    test_assign_style_compose();
    test_registry();
    test_switch_edges();
    test_scale_and_edge_limit();
    printf("hands_subweb_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
