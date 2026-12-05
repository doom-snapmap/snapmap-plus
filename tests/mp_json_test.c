/* mp_json_test.c -- unit tests for mp_json.c: raw DOM round-trip, decoded UTF-8 DOM with surrogate pairs and
 * embedded NULs, canonical serialization with key sorting and number validation, and zero-alloc span cursor. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/backend/mp_json.h"

static int g_failed, g_checks;
#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)

static void test_raw_dom(void)
{
    const char *src = "{\"a\":\"hi\\n\\\"there\\\"\",\"n\":-42.5,\"arr\":[true,false,null,0]}";
    mpj *root = mpj_parse(src, strlen(src));
    char *dumped;
    size_t dlen = 0;
    CHECK(root != NULL);
    CHECK(root->type == MPJ_OBJ && root->n == 3);
    CHECK(mpj_str_is(mpj_get(root, "a"), "hi\\n\\\"there\\\""));
    CHECK(mpj_is_num(mpj_get(root, "n")) && mpj_num(mpj_get(root, "n")) == -42.5);
    dumped = mpj_dump(root, &dlen);
    CHECK(dumped != NULL && dlen == strlen(src) && strcmp(dumped, src) == 0);
    free(dumped);
    {
        mpj *copy = mpj_clone(root);
        char *dropped;
        size_t droplen = 0;
        CHECK(copy != NULL);
        CHECK(mpj_set(copy, "a", mpj_new_str("replaced")) == 1);
        CHECK(mpj_str_is(mpj_get(copy, "a"), "replaced"));
        /* Drop a key whose length differs from the following key, verifying klens shifts cleanly. */
        CHECK(mpj_set(copy, "longkey", mpj_new_int(1)) == 1);
        CHECK(mpj_set(copy, "x", mpj_new_int(2)) == 1);
        CHECK(mpj_drop(copy, "longkey") == 1);
        CHECK(mpj_drop(copy, "longkey") == 0);
        CHECK(mpj_get(copy, "x") != NULL && mpj_int(mpj_get(copy, "x")) == 2);
        dropped = mpj_dump(copy, &droplen);
        CHECK(dropped != NULL && strstr(dropped, "\"x\":2}") != NULL && strstr(dropped, "longkey") == NULL);
        free(dropped);
        mpj_free(copy);
    }
    mpj_free(root);
    CHECK(mpj_parse("{\"a\":1} trailing", 16) == NULL);
    CHECK(mpj_parse("{\"a\":", 5) == NULL);
}

static void test_decoded_and_canonical(void)
{
    /* Escapes, surrogate pair (U+1F600 -> F0 9F 98 80), embedded NUL (\u0000), unsorted keys, -0. */
    const char *src = "{\"z\":-0,\"a\":\"line1\\n\\t\\\"q\\\"\",\"u\":\"\\uD83D\\uDE00\",\"nul\":\"a\\u0000b\",\"dec\":1.250}";
    mpj *root = mpj_parse_decoded(src, strlen(src), 16);
    const mpj *u, *nul, *a;
    char *canon, bad[64];
    size_t clen = 0;
    CHECK(root != NULL && root->type == MPJ_OBJ && root->n == 5);
    a = mpj_get(root, "a");
    CHECK(a && a->type == MPJ_STR && a->len == 10 && memcmp(a->text, "line1\n\t\"q\"", 10) == 0);
    u = mpj_get(root, "u");
    CHECK(u && u->type == MPJ_STR && u->len == 4 &&
          (unsigned char)u->text[0] == 0xF0 && (unsigned char)u->text[1] == 0x9F &&
          (unsigned char)u->text[2] == 0x98 && (unsigned char)u->text[3] == 0x80);
    nul = mpj_get(root, "nul");
    CHECK(nul && nul->type == MPJ_STR && nul->len == 3 && strlen(nul->text) == 1 && nul->text[2] == 'b');

    canon = mpj_dump_canonical(root, &clen, bad, sizeof bad);
    CHECK(canon != NULL);
    CHECK(strcmp(canon, "{\"a\":\"line1\\n\\t\\\"q\\\"\",\"dec\":1.250,\"nul\":\"a\\u0000b\",\"u\":\"\xF0\x9F\x98\x80\",\"z\":0}") == 0);
    CHECK(clen == strlen(canon));
    free(canon);
    mpj_free(root);

    /* Reject lone surrogates in decoded parse. */
    CHECK(mpj_parse_decoded("\"\\uD800\"", 8, 16) == NULL);
    CHECK(mpj_parse_decoded("\"\\uDC00\"", 8, 16) == NULL);
    CHECK(mpj_parse_decoded("\"\\uD800abc\"", 11, 16) == NULL);

    /* Depth limit. */
    CHECK(mpj_parse_decoded("[[[]]]", 6, 3) != NULL);
    CHECK(mpj_parse_decoded("[[[[]]]]", 8, 3) == NULL);

    /* Non-plain numbers rejected by canonical serializer with offending text reported. */
    {
        mpj *e = mpj_parse_decoded("{\"x\":1e5}", 9, 16);
        CHECK(e != NULL);
        bad[0] = 0;
        CHECK(mpj_dump_canonical(e, &clen, bad, sizeof bad) == NULL);
        CHECK(strcmp(bad, "1e5") == 0);
        mpj_free(e);
    }

    /* Key with embedded NUL must not match shorter prefix key. */
    {
        mpj *nk = mpj_parse_decoded("{\"a\\u0000b\":1}", 14, 16);
        CHECK(nk != NULL);
        CHECK(mpj_get(nk, "a") == NULL);
        CHECK(nk->n == 1 && nk->klens[0] == 3);
        mpj_free(nk);
    }

    /* Plain int and decimal predicates. */
    CHECK(mpj_is_plain_int("0", 1) == 1);
    CHECK(mpj_is_plain_int("-0", 2) == 1);
    CHECK(mpj_is_plain_int("01", 2) == 0);
    CHECK(mpj_is_plain_int("123456789012345", 15) == 1);
    CHECK(mpj_is_plain_int("1234567890123456", 16) == 0);
    CHECK(mpj_is_plain_decimal("0.5", 3) == 1);
    CHECK(mpj_is_plain_decimal("-12.3450", 8) == 1);
    CHECK(mpj_is_plain_decimal("1.", 2) == 0);
    CHECK(mpj_is_plain_decimal(".5", 2) == 0);
    CHECK(mpj_is_plain_decimal("1e2", 3) == 0);
}

static void test_span_cursor(void)
{
    const char *doc = " { \"name\" : \"imp\\t1\" , \"size\" : 4096 , \"items\" : [ {\"k\":\"v1\"} , {\"k\":\"v2\"} ] } ";
    mpj_cursor c = { doc, doc + strlen(doc) };
    char key[32], str[64];
    const char *v, *ve;
    double num = 0;
    size_t n = 0;
    int seen_name = 0, seen_size = 0, item_count = 0;

    CHECK(mpj_enter(&c, '{') == 1);
    while (mpj_next(&c, '}')) {
        CHECK(mpj_member(&c, key, sizeof key, &v, &ve) == 1);
        if (!strcmp(key, "name")) {
            CHECK(mpj_decode_str(v, (size_t)(ve - v), str, sizeof str, &n) == 1);
            CHECK(n == 5 && strcmp(str, "imp\t1") == 0);
            seen_name = 1;
        } else if (!strcmp(key, "size")) {
            CHECK(mpj_parse_num(v, ve, &num) == 1 && num == 4096.0);
            seen_size = 1;
        } else if (!strcmp(key, "items")) {
            mpj_cursor a = { v, ve };
            CHECK(mpj_enter(&a, '[') == 1);
            while (mpj_next(&a, ']')) {
                mpj_cursor o = { a.p, mpj_skip_value(a.p, a.e) };
                a.p = o.e;
                CHECK(mpj_enter(&o, '{') == 1);
                while (mpj_next(&o, '}')) {
                    const char *ov, *ove;
                    CHECK(mpj_member(&o, key, sizeof key, &ov, &ove) == 1);
                    CHECK(strcmp(key, "k") == 0);
                    CHECK(mpj_decode_str(ov, (size_t)(ove - ov), str, sizeof str, &n) == 1);
                    CHECK((item_count == 0 && strcmp(str, "v1") == 0) ||
                          (item_count == 1 && strcmp(str, "v2") == 0));
                    item_count++;
                }
            }
        }
    }
    CHECK(seen_name == 1 && seen_size == 1 && item_count == 2);
}

int main(void)
{
    test_raw_dom();
    test_decoded_and_canonical();
    test_span_cursor();
    if (g_failed) {
        fprintf(stderr, "mp_json_test: %d of %d checks failed\n", g_failed, g_checks);
        return 1;
    }
    printf("mp_json_test: all %d checks passed\n", g_checks);
    return 0;
}
