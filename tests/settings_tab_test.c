/* Pure category arithmetic of the Snapmap+ settings tab. Native code wraps
 * modulo 2 (and 0x80000001); the tab wraps modulo the session's count. Also
 * native category navigation.
 * Compile settings_tab.c with /DSH_SETTINGS_TAB_PURE. */
#include "../src/backend/settings_tab.h"
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include "image_sites.h"
static int synthetic_main(void)
{
    int c,i;
    /* Two categories reproduce the native cycle in both directions. */
    assert(sh_settings_tab_wrap(0,1,2)==1&&sh_settings_tab_wrap(1,1,2)==0);
    assert(sh_settings_tab_wrap(0,-1,2)==1&&sh_settings_tab_wrap(1,-1,2)==0);
    /* Three categories visit the Snapmap+ tab and come back. */
    for(c=0,i=0;i<3;i++)c=sh_settings_tab_wrap(c,1,3);
    assert(c==0);
    assert(sh_settings_tab_wrap(1,1,3)==2&&sh_settings_tab_wrap(2,1,3)==0);
    assert(sh_settings_tab_wrap(0,-1,3)==2&&sh_settings_tab_wrap(2,-1,3)==1);
    /* A remembered category beyond a smaller count folds back into range. */
    assert(sh_settings_tab_wrap(2,0,2)==0);
    assert(sh_settings_tab_wrap(INT_MAX,1,3)>=0&&sh_settings_tab_wrap(INT_MIN,-1,3)>=0);
    assert(sh_settings_tab_wrap(5,0,0)==0);

    /* Typed setting types, validation, clamping, and JSON round-trip for all 8 types. */
    {
        sh_setting_type t;
        sh_setting_value v, copy, parsed;
        sh_setting_range r;
        sh_setting_option *opts = NULL;
        size_t opt_n = 0, json_len = 0;
        char *json;

        assert(sh_setting_type_parse("bool", &t) && t == SH_SETTING_BOOL && !strcmp(sh_setting_type_name(t), "bool"));
        assert(sh_setting_type_parse("boolean", &t) && t == SH_SETTING_BOOL);
        assert(sh_setting_type_parse("int", &t) && t == SH_SETTING_INT && !strcmp(sh_setting_type_name(t), "int"));
        assert(sh_setting_type_parse("integer", &t) && t == SH_SETTING_INT);
        assert(sh_setting_type_parse("float", &t) && t == SH_SETTING_FLOAT && !strcmp(sh_setting_type_name(t), "float"));
        assert(sh_setting_type_parse("number", &t) && t == SH_SETTING_FLOAT);
        assert(sh_setting_type_parse("string", &t) && t == SH_SETTING_STRING);
        assert(sh_setting_type_parse("enum", &t) && t == SH_SETTING_ENUM);
        assert(sh_setting_type_parse("vec3", &t) && t == SH_SETTING_VEC3);
        assert(sh_setting_type_parse("color", &t) && t == SH_SETTING_COLOR);
        assert(sh_setting_type_parse("decl", &t) && t == SH_SETTING_DECL);
        assert(sh_setting_type_parse("asset", &t) && t == SH_SETTING_DECL);
        assert(!sh_setting_type_parse("unknown", &t) && !sh_setting_type_parse("", &t));

        /* bool */
        sh_setting_value_init(&v, SH_SETTING_BOOL);
        assert(sh_setting_value_parse_json(SH_SETTING_BOOL, "true", 4, NULL, NULL, 0, &v) && v.b == 1);
        assert(!sh_setting_validate_json_value(SH_SETTING_BOOL, "1", 1, NULL, NULL, 0));
        json = sh_setting_value_to_json(&v, &json_len);
        assert(json && !strcmp(json, "true") && json_len == 4);
        free(json);
        sh_setting_value_free(&v);

        /* int with range + clamp */
        memset(&r, 0, sizeof r);
        r.has_min = 1; r.min = 1; r.has_max = 1; r.max = 20; r.has_step = 1; r.step = 1;
        sh_setting_value_init(&v, SH_SETTING_INT);
        assert(sh_setting_value_parse_json(SH_SETTING_INT, "12", 2, &r, NULL, 0, &v) && v.i == 12);
        assert(!sh_setting_validate_json_value(SH_SETTING_INT, "12.5", 4, &r, NULL, 0));
        assert(!sh_setting_validate_json_value(SH_SETTING_INT, "25", 2, &r, NULL, 0));
        v.i = 99;
        assert(sh_setting_value_clamp(&v, &r) && v.i == 20);
        v.i = -5;
        assert(sh_setting_value_clamp(&v, &r) && v.i == 1);
        json = sh_setting_value_to_json(&v, NULL);
        assert(json && !strcmp(json, "1"));
        free(json);
        sh_setting_value_free(&v);

        /* float with range + clamp */
        r.min = 0.25; r.max = 4.0; r.step = 0.05;
        sh_setting_value_init(&v, SH_SETTING_FLOAT);
        assert(sh_setting_value_parse_json(SH_SETTING_FLOAT, "1.75", 4, &r, NULL, 0, &v) && fabs(v.f - 1.75) < 1e-9);
        assert(!sh_setting_validate_json_value(SH_SETTING_FLOAT, "5.0", 3, &r, NULL, 0));
        v.f = 10.0;
        assert(sh_setting_value_clamp(&v, &r) && fabs(v.f - 4.0) < 1e-9);
        json = sh_setting_value_to_json(&v, NULL);
        assert(json && !strcmp(json, "4"));
        free(json);
        sh_setting_value_free(&v);

        /* string with escapes */
        {
            static const char raw_str[] = "\"Hold \\\"Gate\\\"\"";
            sh_setting_value_init(&v, SH_SETTING_STRING);
            sh_setting_value_init(&copy, SH_SETTING_STRING);
            sh_setting_value_init(&parsed, SH_SETTING_STRING);
            assert(sh_setting_value_parse_json(SH_SETTING_STRING, raw_str, strlen(raw_str), NULL, NULL, 0, &v));
            assert(v.s && !strcmp(v.s, "Hold \"Gate\""));
            assert(sh_setting_value_copy(&copy, &v) && sh_setting_value_equal(&copy, &v));
            json = sh_setting_value_to_json(&v, &json_len);
            assert(json && sh_setting_value_parse_json(SH_SETTING_STRING, json, json_len, NULL, NULL, 0, &parsed));
            assert(sh_setting_value_equal(&v, &parsed));
            free(json);
            sh_setting_value_free(&v);
            sh_setting_value_free(&copy);
            sh_setting_value_free(&parsed);
        }

        /* enum with labeled options and plain options */
        {
            static const char raw_opts[] = "[{\"value\":\"normal\",\"label\":\"Normal\"},{\"value\":\"hard\",\"label\":\"Hard\"}]";
            assert(sh_setting_parse_options_json(raw_opts, strlen(raw_opts), &opts, &opt_n) && opt_n == 2);
            assert(!strcmp(opts[0].value, "normal") && !strcmp(opts[1].label, "Hard"));
            sh_setting_value_init(&v, SH_SETTING_ENUM);
            assert(sh_setting_value_parse_json(SH_SETTING_ENUM, "\"hard\"", 6, NULL, opts, opt_n, &v));
            assert(!sh_setting_validate_json_value(SH_SETTING_ENUM, "\"ultra\"", 7, NULL, opts, opt_n));
            sh_setting_value_free(&v);
            sh_setting_free_options(opts, opt_n);
            opts = NULL; opt_n = 0;
            /* duplicate enum options rejected */
            assert(!sh_setting_parse_options_json("[\"a\",\"a\"]", 9, &opts, &opt_n));
            assert(!sh_setting_parse_options_json("[]", 2, &opts, &opt_n));
        }

        /* vec3 */
        {
            static const char raw_v3[] = "{\"x\":1.5,\"y\":-2,\"z\":64}";
            static const char bad_v3[] = "{\"x\":1,\"y\":2}";
            sh_setting_value_init(&v, SH_SETTING_VEC3);
            sh_setting_value_init(&parsed, SH_SETTING_VEC3);
            assert(sh_setting_value_parse_json(SH_SETTING_VEC3, raw_v3, strlen(raw_v3), NULL, NULL, 0, &v));
            assert(fabs(v.v3.x - 1.5) < 1e-9 && fabs(v.v3.y + 2.0) < 1e-9 && fabs(v.v3.z - 64.0) < 1e-9);
            assert(!sh_setting_validate_json_value(SH_SETTING_VEC3, bad_v3, strlen(bad_v3), NULL, NULL, 0));
            json = sh_setting_value_to_json(&v, &json_len);
            assert(json && sh_setting_value_parse_json(SH_SETTING_VEC3, json, json_len, NULL, NULL, 0, &parsed));
            assert(sh_setting_value_equal(&v, &parsed));
            free(json);
            sh_setting_value_free(&v);
            sh_setting_value_free(&parsed);
        }

        /* color (optional alpha defaults to 1, out-of-range rejected, clamp works) */
        {
            static const char raw_col[] = "{\"r\":0.2,\"g\":0.5,\"b\":1}";
            static const char bad_col[] = "{\"r\":1.5,\"g\":0,\"b\":0,\"a\":1}";
            sh_setting_value_init(&v, SH_SETTING_COLOR);
            sh_setting_value_init(&parsed, SH_SETTING_COLOR);
            assert(sh_setting_value_parse_json(SH_SETTING_COLOR, raw_col, strlen(raw_col), NULL, NULL, 0, &v));
            assert(fabs(v.col.a - 1.0) < 1e-9);
            assert(!sh_setting_validate_json_value(SH_SETTING_COLOR, bad_col, strlen(bad_col), NULL, NULL, 0));
            v.col.r = 2.0; v.col.b = -0.5;
            assert(sh_setting_value_clamp(&v, NULL) && fabs(v.col.r - 1.0) < 1e-9 && fabs(v.col.b) < 1e-9);
            json = sh_setting_value_to_json(&v, &json_len);
            assert(json && sh_setting_value_parse_json(SH_SETTING_COLOR, json, json_len, NULL, NULL, 0, &parsed));
            assert(sh_setting_value_equal(&v, &parsed));
            free(json);
            sh_setting_value_free(&v);
            sh_setting_value_free(&parsed);
        }

        /* decl/asset */
        {
            static const char raw_decl[] = "\"textures/sky/mars\"";
            sh_setting_value_init(&v, SH_SETTING_DECL);
            assert(sh_setting_value_parse_json(SH_SETTING_DECL, raw_decl, strlen(raw_decl), NULL, NULL, 0, &v));
            assert(v.s && !strcmp(v.s, "textures/sky/mars"));
            sh_setting_value_free(&v);
        }
    }

    printf("settings_tab_test: all passed\n");
    return 0;
}

/* The install's byte checks (settings_tab.c sh_settings_tab_check_*, the functions the bind calls) on each build
 * 13954591 executable named on the command line. */
static void check_image(const char *path)
{
    const sh_build_identity *identity;
    uint8_t *base = image_open(path, &identity);
    sig_result *results;
    size_t n, cap = sig_db_count();
    uintptr_t lo, hi;
    if (!base) return;
    lo = (uintptr_t)base;
    hi = lo + ((IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew))->OptionalHeader.SizeOfImage;
    results = (sig_result *)calloc(cap, sizeof *results);
    if (!results) { g_image_fail = 1; free(base); return; }
    n = sig_resolve_all(base, results, cap);
    const uint8_t *dirty = image_site(base, results, n, "RenderSettingsDirtyCall", identity->vulkan);
    const uint8_t *call = image_site(base, results, n, "SettingsPanelClearCall", identity->vulkan);
    const uint8_t *clear = image_site(base, results, n, "SettingsPanelClear", identity->vulkan);
    uintptr_t target = 0;
    if (dirty) {
        int ok = sh_settings_tab_check_dirty((uintptr_t)dirty, &target);
        printf("  RenderSettingsDirtyCall E8 + dirty prefix: %s\n", ok ? "holds" : "FAIL");
        IMG_CHECK(ok);
        IMG_CHECK(target > lo && target < hi);
    }
    if (call && clear) {
        int ok = sh_settings_tab_check_clear((uintptr_t)call, (uintptr_t)clear);
        printf("  SettingsPanelClearCall -> SettingsPanelClear: %s\n", ok ? "holds" : "FAIL");
        IMG_CHECK(ok);
        IMG_CHECK(!sh_settings_tab_check_clear((uintptr_t)call, (uintptr_t)clear + 1));   /* the check is exact */
    }
    free(results);
    (void)sh_host_test_bind_image(NULL, NULL);
    free(base);
}

IMAGE_TEST_MAIN("settings_tab_test", check_image, synthetic_main)
