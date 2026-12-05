/* map_carrier_test -- the map's "snapmap-plus" root member (map_carrier.h): found only at the root, read by part,
 * stripped, written compact and last with its parts in order, removed when it carries nothing, refused (read as
 * absent, still stripped) when malformed, and a map without it untouched. Unknown parts (such as "place") are ignored
 * on read and dropped by a put of another part; sh_map_old_shape detects maps in an earlier shape. */
#define WIN32_LEAN_AND_MEAN
#include "heap_out.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/backend/map_carrier.h"

static int g_failed, g_checks;
#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)

/* An engine map, compact, with an author variable that mentions the key. */
#define ENGINE_HEAD "{\"entities\":[],\"variables\":{\"allocCount\":[0,0,0,0,1,0,0,0,0,0],\"string\":[" \
    "{\"info\":{\"name\":\"snapmap-plus\",\"~type\":\"snapVarInfo_t\"},\"initialValue\":\"\\\"snapmap-plus\\\":1\"," \
    "\"~type\":\"snapVarString_t\"}],\"~type\":\"idSnapVariables\"},\"version\":111,\"~type\":\"idSnapMap\""
static const char ENGINE[] = ENGINE_HEAD "}";

#define MODS "[{\"mod\":\"aaaabbbb\",\"size\":1,\"roots\":[]}]"
#define SETTINGS "{\"render\":\"4;0\",\"bounds\":\"1;32671\"}"
#define NAV "[{\"module\":\"a/b\",\"class\":\"monster48\",\"digest\":\"0123456789abcdef\",\"geom\":\"fedcba9876543210\",\"data\":[\"QUJD\",\"RUZH\"]}]"
#define MEMBER(parts) ",\"snapmap-plus\":{\"format\":3" parts "}"

static char *put(const char *json, const char *part, const char *value, size_t *n, char *err, size_t cap)
{
    return sh_carrier_put(json, strlen(json), part, value, value ? strlen(value) : 0, n, err, cap);
}

static int span_is(const char *json, size_t from, size_t to, const char *want)
{
    return to - from == strlen(want) && !memcmp(json + from, want, to - from);
}

static void vanilla(void)
{
    sh_carrier_view v;
    size_t n = 7;
    char err[128];
    printf("-- a map without the member: untouched, and the author's own text is not a member\n");
    CHECK(sh_carrier_view_read(ENGINE, sizeof ENGINE - 1, &v) == 1 && v.state == SH_CARRIER_ABSENT && v.members == 0);
    CHECK(sh_carrier_strip(ENGINE, sizeof ENGINE - 1, &n) == NULL && n == 0);
    CHECK(sh_carrier_part(ENGINE, sizeof ENGINE - 1, "mods", NULL, NULL) == 0);
    /* Removing a part the map does not carry changes nothing. */
    CHECK(put(ENGINE, "mods", NULL, &n, err, sizeof err) == NULL && !err[0]);
    CHECK(put(ENGINE, "nav", NULL, &n, err, sizeof err) == NULL && !err[0]);
    /* A member nested below the root is not the carrier. */
    {
        static const char nested[] = "{\"a\":{\"snapmap-plus\":{\"format\":3,\"mods\":[]}}}";
        CHECK(sh_carrier_view_read(nested, sizeof nested - 1, &v) == 1 && v.state == SH_CARRIER_ABSENT);
        CHECK(sh_carrier_strip(nested, sizeof nested - 1, &n) == NULL);
    }
    /* Text that is not one object does not read. */
    CHECK(sh_carrier_view_read("[1]", 3, &v) == 0);
    CHECK(sh_carrier_view_read("{\"snapmap-plus\":{\"format\":3}", 28, &v) == 0);
    CHECK(put("not json", "mods", "[]", &n, err, sizeof err) == NULL && err[0]);
    CHECK(put(ENGINE, "other", "[]", &n, err, sizeof err) == NULL && err[0]);
}

static void three_parts(void)
{
    char err[128], *a, *b, *c, *d;
    size_t n = 0, from = 0, to = 0;
    sh_carrier_view v;
    static const char ALL[] = ENGINE_HEAD MEMBER(",\"mods\":" MODS ",\"settings\":" SETTINGS ",\"nav\":" NAV) "}";
    printf("-- all three parts: written in order whatever the order put, read back, removed one by one\n");
    /* The save's order is settings, nav, mods; the member's is mods, settings, nav. */
    a = put(ENGINE, "settings", SETTINGS, &n, err, sizeof err);
    CHECK(a && n == strlen(a) && !strcmp(a, ENGINE_HEAD MEMBER(",\"settings\":" SETTINGS) "}"));
    b = a ? put(a, "nav", NAV, &n, err, sizeof err) : NULL;
    c = b ? put(b, "mods", MODS, &n, err, sizeof err) : NULL;
    CHECK(c && !strcmp(c, ALL));
    if (c) {
        CHECK(sh_carrier_view_read(c, n, &v) == 1 && v.state == SH_CARRIER_PRESENT && v.members == 1);
        CHECK(v.mods.present && span_is(c, v.mods.from, v.mods.to, MODS));
        CHECK(v.settings.present && span_is(c, v.settings.from, v.settings.to, SETTINGS));
        CHECK(v.nav.present && span_is(c, v.nav.from, v.nav.to, NAV));
        CHECK(sh_carrier_part(c, n, "nav", &from, &to) == 1 && span_is(c, from, to, NAV));
        /* Putting a part to what it already is changes nothing. */
        CHECK(put(c, "mods", MODS, &n, err, sizeof err) == NULL && !err[0]);
        /* Strip gives the engine's bytes back. */
        d = sh_carrier_strip(c, strlen(c), &n);
        CHECK(d && n == sizeof ENGINE - 1 && !strcmp(d, ENGINE));
        if (d) HeapFree(GetProcessHeap(), 0, d);
        /* One part removed: the others stay, in order. */
        d = put(c, "settings", NULL, &n, err, sizeof err);
        CHECK(d && !strcmp(d, ENGINE_HEAD MEMBER(",\"mods\":" MODS ",\"nav\":" NAV) "}"));
        if (d) {
            char *e = put(d, "mods", NULL, &n, err, sizeof err), *f = e ? put(e, "nav", NULL, &n, err, sizeof err) : NULL;
            /* Nothing left to carry: the member goes and the bytes are the engine's. */
            CHECK(f && !strcmp(f, ENGINE));
            if (e) HeapFree(GetProcessHeap(), 0, e);
            if (f) HeapFree(GetProcessHeap(), 0, f);
            HeapFree(GetProcessHeap(), 0, d);
        }
    }
    if (a) HeapFree(GetProcessHeap(), 0, a);
    if (b) HeapFree(GetProcessHeap(), 0, b);
    if (c) HeapFree(GetProcessHeap(), 0, c);
}

static void placement(void)
{
    char err[128], *out;
    size_t n = 0;
    sh_carrier_view v;
    printf("-- found anywhere at the root, rewritten last; whitespace and the first-member case\n");
    /* A member not last (written by hand) is moved to the end. */
    {
        static const char first[] = "{\"snapmap-plus\":{\"format\":3,\"mods\":[]} , \"version\":111}";
        CHECK(sh_carrier_view_read(first, sizeof first - 1, &v) == 1 && v.state == SH_CARRIER_PRESENT);
        out = sh_carrier_strip(first, sizeof first - 1, &n);
        CHECK(out && !strcmp(out, "{\"version\":111}"));
        if (out) HeapFree(GetProcessHeap(), 0, out);
        out = put(first, "settings", "{}", &n, err, sizeof err);
        CHECK(out && !strcmp(out, "{\"version\":111,\"snapmap-plus\":{\"format\":3,\"mods\":[],\"settings\":{}}}"));
        if (out) HeapFree(GetProcessHeap(), 0, out);
    }
    {
        static const char middle[] = "{\"a\":1,\"snapmap-plus\":{\"format\":3},\"b\":2}";
        out = sh_carrier_strip(middle, sizeof middle - 1, &n);
        CHECK(out && !strcmp(out, "{\"a\":1,\"b\":2}"));
        if (out) HeapFree(GetProcessHeap(), 0, out);
    }
    /* The only member. */
    out = put("{}", "mods", "[]", &n, err, sizeof err);
    CHECK(out && !strcmp(out, "{\"snapmap-plus\":{\"format\":3,\"mods\":[]}}"));
    if (out) {
        char *back = sh_carrier_strip(out, n, &n);
        CHECK(back && !strcmp(back, "{}"));
        if (back) HeapFree(GetProcessHeap(), 0, back);
        HeapFree(GetProcessHeap(), 0, out);
    }
    /* Pretty text: read with its whitespace, written before the root's close. */
    {
        static const char pretty[] = "{\n  \"version\": 111,\n  \"snapmap-plus\" : { \"format\" : 3 ,\n"
                                     "    \"mods\" : [ ] }\n}\n";
        CHECK(sh_carrier_view_read(pretty, sizeof pretty - 1, &v) == 1 && v.state == SH_CARRIER_PRESENT &&
              v.mods.present && span_is(pretty, v.mods.from, v.mods.to, "[ ]"));
        out = sh_carrier_strip(pretty, sizeof pretty - 1, &n);
        CHECK(out && !strcmp(out, "{\n  \"version\": 111\n}\n"));
        if (out) HeapFree(GetProcessHeap(), 0, out);
    }
    /* Large values: a string of a megabyte is one token to skip. */
    {
        size_t big = 1u << 20, head;
        char *text = (char *)malloc(big + 128);
        CHECK(text != NULL);
        if (text) {
            head = (size_t)sprintf_s(text, 128, "{\"version\":111,\"snapmap-plus\":{\"format\":3,\"nav\":[\"");
            memset(text + head, 'A', big);
            strcpy_s(text + head + big, 128 - 1, "\"]}}");
            CHECK(sh_carrier_part(text, strlen(text), "nav", NULL, NULL) == 1);
            out = sh_carrier_strip(text, strlen(text), &n);
            CHECK(out && !strcmp(out, "{\"version\":111}"));
            if (out) HeapFree(GetProcessHeap(), 0, out);
            free(text);
        }
    }
}

static void malformed(void)
{
    sh_carrier_view v;
    size_t n = 0, i;
    char err[128], *out;
    static const char *const bad[] = {
        "{\"version\":111,\"snapmap-plus\":[1,2]}",                                   /* not an object */
        "{\"version\":111,\"snapmap-plus\":{\"mods\":[]}}",                            /* no format */
        "{\"version\":111,\"snapmap-plus\":{\"format\":4,\"mods\":[]}}",               /* a later format */
        "{\"version\":111,\"snapmap-plus\":{\"format\":1,\"mods\":[]}}",               /* an earlier one than is read */
        "{\"version\":111,\"snapmap-plus\":{\"format\":3,\"mods\":\"garbage\"}}",      /* a part of the wrong type */
        "{\"version\":111,\"snapmap-plus\":{\"format\":3,\"settings\":[]}}",
        "{\"version\":111,\"snapmap-plus\":{\"format\":3,\"nav\":{}}}",
        "{\"version\":111,\"snapmap-plus\":{\"format\":3,\"mods\":[],\"mods\":[]}}",   /* a part twice */
        "{\"version\":111,\"snapmap-plus\":{\"format\":3},\"snapmap-plus\":{\"format\":3}}",  /* the member twice */
    };
    printf("-- a malformed member is refused (read as absent) and still removed; the map is kept\n");
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        CHECK(sh_carrier_view_read(bad[i], strlen(bad[i]), &v) == 1 && v.state == SH_CARRIER_MALFORMED && v.why[0]);
        CHECK(!v.mods.present && !v.settings.present && !v.nav.present);
        CHECK(sh_carrier_part(bad[i], strlen(bad[i]), "mods", NULL, NULL) == -1);
        out = sh_carrier_strip(bad[i], strlen(bad[i]), &n);
        CHECK(out && !strcmp(out, "{\"version\":111}"));
        if (out) HeapFree(GetProcessHeap(), 0, out);
        /* A save replaces it with a good one. */
        out = put(bad[i], "mods", "[]", &n, err, sizeof err);
        CHECK(out && !strcmp(out, "{\"version\":111,\"snapmap-plus\":{\"format\":3,\"mods\":[]}}"));
        if (out) HeapFree(GetProcessHeap(), 0, out);
        {
            char line[200];
            sh_carrier_describe(&v, line, sizeof line);
            CHECK(strstr(line, "refused") != NULL);
        }
    }
    /* Unknown parts are ignored on read and not written back. */
    {
        static const char future[] = "{\"snapmap-plus\":{\"format\":3,\"later\":{\"x\":[1]},\"mods\":[]}}";
        CHECK(sh_carrier_view_read(future, sizeof future - 1, &v) == 1 && v.state == SH_CARRIER_PRESENT && v.mods.present);
        out = put(future, "nav", "[]", &n, err, sizeof err);
        CHECK(out && !strcmp(out, "{\"snapmap-plus\":{\"format\":3,\"mods\":[],\"nav\":[]}}"));
        if (out) HeapFree(GetProcessHeap(), 0, out);
    }
}

static void readers(void)
{
    static const char obj[] = "{ \"render\" : \"4;0\", \"n\": 3, \"s\":\"a\\\"b\", \"data\": [\"x\" , \"y\"] }";
    const char *body = NULL, *cursor, *elem;
    size_t len = 0, count = 0;
    printf("-- object and array readers\n");
    CHECK(sh_carrier_object_string(obj, obj + sizeof obj - 1, "render", &body, &len) == 1 && len == 3 && !memcmp(body, "4;0", 3));
    CHECK(sh_carrier_object_string(obj, obj + sizeof obj - 1, "n", &body, &len) == -1);
    CHECK(sh_carrier_object_string(obj, obj + sizeof obj - 1, "s", &body, &len) == 1 && len == 4);
    CHECK(sh_carrier_object_string(obj, obj + sizeof obj - 1, "none", &body, &len) == 0);
    CHECK(sh_carrier_object_member(obj, obj + sizeof obj - 1, "data", &cursor, &len) == 1 && *cursor == '[');
    {
        const char *end = cursor + len;
        int r;
        while ((r = sh_carrier_array_next(&cursor, end, &elem, &len)) == 1) count++;
        CHECK(r == 0 && count == 2);
    }
    cursor = "[1,,2]";
    CHECK(sh_carrier_array_next(&cursor, cursor + 6, &elem, &len) == 1 &&
          sh_carrier_array_next(&cursor, cursor + 4, &elem, &len) == -1);
}

/* One pass names a map in an earlier shape: a variables.string name in a retired family, or a member row with "id" or
 * "bundle". A family's text that is not a variable's name (prose, an entity name, a value) is not one. */
static void old_shapes(void)
{
    static const struct {const char *name,*value; int result;} vars[] = {
        {"smpkg.my_pack.0.2.0123456789abcdef","QUJD",SH_MAP_OLD_VARIABLES},
        {"smpmod1.0.1","{\\\"id\\\":\\\"tiny\\\",\\\"bundle\\\":\\\"damaged\\\"}",SH_MAP_OLD_VARIABLES},
        {"smp.render.v1","1;0;0;0;0;0;0;0",SH_MAP_OLD_VARIABLES},
        {"smp.render.v1","2;check the west door",0},{"smp.bounds.v1","2;900",0},
        {"smp.render.v1","2;1;400;",SH_MAP_OLD_VARIABLES},
        {"smp.bounds.v1","1;32672",SH_MAP_OLD_VARIABLES},
        {"smnav1.cat/mod.monster48.0.1.0123456789abcdef.fedcba9876543210","QUJD",SH_MAP_OLD_VARIABLES},
        {"smpkg.digest","0123456789abcdef",0},{"smpkg.my-lighting","QUJD",0},
        {"smpmod1.favorite","soldier",0},{"smpmod1.0.1","{\\\"score\\\":2}",0},
        {"smp.render.v1.custom","1;0",0},{"smpprod1.v0.2.1","",0},
        {"smpbind.x.0123456789abcdef","",0},{"smpref.y.0123456789abcdef","",0}
    };
    char map[1024];
    size_t i;
    printf("-- historical mod data in its owning variable or map member\n");
    const char old_empty[] = "{\"snapmap-plus\":{\"format\":1,\"settings\":{\"season\":\"autumn\"},\"mods\":[]}}";
    sh_carrier_view v;
    CHECK(sh_map_old_shape(old_empty,sizeof old_empty - 1) == SH_MAP_OLD_NONE);
    CHECK(sh_carrier_view_read(old_empty,sizeof old_empty - 1,&v) && v.state == SH_CARRIER_MALFORMED);
    CHECK(sh_map_old_shape(ENGINE, sizeof ENGINE - 1) == SH_MAP_OLD_NONE);
    for (i = 0; i < sizeof vars / sizeof vars[0]; i++) {
        _snprintf_s(map, sizeof map, _TRUNCATE,
                    "{\"entities\":[],\"variables\":{\"allocCount\":[0,0,0,0,1],\"string\":[{\"info\":{\"~type\":\"snapVarInfo_t\","
                    "\"name\":\"%s\"},\"initialValue\":\"%s\",\"~type\":\"snapVarString_t\"}]}}", vars[i].name,vars[i].value);
        CHECK(sh_map_old_shape(map, strlen(map)) == vars[i].result);
    }
    /* The same words elsewhere are not variables. */
    {
        static const char prose[] = "{\"entities\":[{\"note\":\"smpmod1.0.1\",\"inherit\":\"smp.render.v1\"}],"
                                    "\"variables\":{\"string\":[{\"info\":{\"name\":\"door\"},\"initialValue\":\"smnav1.x\"}]}}";
        CHECK(sh_map_old_shape(prose, sizeof prose - 1) == SH_MAP_OLD_NONE);
    }
    /* An entity or object an author named like a family is not a variable. */
    for (i = 0; i < sizeof vars / sizeof vars[0]; i++) {
        _snprintf_s(map, sizeof map, _TRUNCATE,
                    "{\"entities\":[{\"entityDef\":{\"name\":\"%s\",\"className\":\"idSnapEntity\"}}],"
                    "\"variables\":{\"allocCount\":[0,0,0,0,0],\"string\":[]}}", vars[i].name);
        CHECK(sh_map_old_shape(map, strlen(map)) == SH_MAP_OLD_NONE);
    }
    /* Member rows: the current row passes; an id or a bundle row is named. */
    {
        static const char now[] = ENGINE_HEAD MEMBER(",\"mods\":" MODS) "}";
        static const char id_row[] = ENGINE_HEAD MEMBER(",\"mods\":[{\"id\":\"a.b\",\"version\":\"1\",\"size\":1}]") "}";
        static const char bundle_row[] = ENGINE_HEAD MEMBER(",\"mods\":[" "{\"mod\":\"aaaabbbb@x\",\"size\":1},"
                                                            "{\"bundle\":\"x\",\"size\":1}]") "}";
        static const char names_only[] = ENGINE_HEAD MEMBER(",\"mods\":[{\"mod\":\"aaaabbbb\",\"roots\":[\"id\",\"bundle\"]}]") "}";
        /* A format 1 row names a mod "<salt>@<build hash>" (an earlier shape); a later row names the salt. */
        static const char at_row[] = "{\"entities\":[],\"~type\":\"idSnapMap\",\"snapmap-plus\":{\"format\":1,\"mods\":[{\"mod\":\"aaaabbbb@"
            "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"size\":1,\"roots\":[]}]}}";
        static const char fmt3_row[] = "{\"entities\":[],\"~type\":\"idSnapMap\",\"snapmap-plus\":{\"format\":3,\"mods\":[{\"mod\":\"aaaabbbb\","
            "\"size\":1,\"roots\":[]}]}}";
        /* A member of format 2 (an unreleased build's) is an earlier format like format 1: a row, a setting or a
         * navigation set in it names the map as one the installer updates; an empty one names nothing. */
        static const char fmt2_row[] = "{\"entities\":[],\"~type\":\"idSnapMap\",\"snapmap-plus\":{\"format\":2,\"mods\":[{\"mod\":\"aaaabbbb\","
            "\"size\":1,\"names\":[],\"attached\":true}]}}";
        static const char fmt2_settings[] = "{\"entities\":[],\"~type\":\"idSnapMap\",\"snapmap-plus\":{\"format\":2,\"settings\":" SETTINGS "}}";
        static const char fmt2_empty[] = "{\"entities\":[],\"~type\":\"idSnapMap\",\"snapmap-plus\":{\"format\":2,\"mods\":[]}}";
        CHECK(sh_map_old_shape(now, sizeof now - 1) == SH_MAP_OLD_NONE);
        CHECK(sh_map_old_shape(id_row, sizeof id_row - 1) == SH_MAP_OLD_NONE);
        CHECK(sh_map_old_shape(bundle_row, sizeof bundle_row - 1) == SH_MAP_OLD_ROWS);
        CHECK(sh_map_old_shape(names_only, sizeof names_only - 1) == SH_MAP_OLD_NONE);
        CHECK(sh_map_old_shape(at_row, sizeof at_row - 1) == SH_MAP_OLD_FORMAT);
        CHECK(sh_map_old_shape(fmt3_row, sizeof fmt3_row - 1) == SH_MAP_OLD_NONE);
        CHECK(sh_map_old_shape(fmt2_row, sizeof fmt2_row - 1) == SH_MAP_OLD_FORMAT);
        CHECK(sh_map_old_shape(fmt2_settings, sizeof fmt2_settings - 1) == SH_MAP_OLD_FORMAT);
        CHECK(sh_map_old_shape(fmt2_empty, sizeof fmt2_empty - 1) == SH_MAP_OLD_NONE);
    }
    /* Prototype delivery/binding string variables (G9d): refused as SH_MAP_OLD_VARIABLES. */
    {
        static const char proto_ref[] =
            "{\"entities\":[],\"variables\":{\"string\":[{\"info\":{\"~type\":\"snapVarInfo_t\","
            "\"name\":\"smpref.delivery.0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef.0123456789abcdef\"},"
            "\"initialValue\":\"e30=\"}]}}";
        static const char proto_bind[] =
            "{\"entities\":[],\"variables\":{\"string\":[{\"info\":{\"~type\":\"snapVarInfo_t\","
            "\"name\":\"smpbind.0.1.0123456789abcdef\"},\"initialValue\":\"e30=\"}]}}";
        static const char proto_bad[] =
            "{\"entities\":[],\"variables\":{\"string\":[{\"info\":{\"~type\":\"snapVarInfo_t\","
            "\"name\":\"smpbind.bad.1.0123456789abcdef\"},\"initialValue\":\"e30=\"}]}}";
        static const char proto_empty[] =
            "{\"entities\":[],\"variables\":{\"string\":[{\"info\":{\"~type\":\"snapVarInfo_t\","
            "\"name\":\"smpbind.0.1.0123456789abcdef\"},\"initialValue\":\"\"}]}}";
        CHECK(sh_map_old_shape(proto_ref, sizeof proto_ref - 1) == SH_MAP_OLD_VARIABLES);
        CHECK(sh_map_old_shape(proto_bind, sizeof proto_bind - 1) == SH_MAP_OLD_VARIABLES);
        CHECK(sh_map_old_shape(proto_bad, sizeof proto_bad - 1) == SH_MAP_OLD_NONE);
        CHECK(sh_map_old_shape(proto_empty, sizeof proto_empty - 1) == SH_MAP_OLD_NONE);
    }
    CHECK(!strcmp(SH_MAP_OLD_REFUSAL, "This map was saved by an earlier Snapmap+; run the Snapmap+ installer to update it."));
}

/* One format is read. A member of any other is malformed: none of its parts is read, a put of a part replaces it
 * with a member of the current format holding that part alone, and a strip still removes it. */
static void test_one_format(void)
{
    static const char two[] = ENGINE_HEAD ",\"snapmap-plus\":{\"format\":2,\"mods\":" MODS ",\"settings\":" SETTINGS ",\"nav\":" NAV "}}";
    static const char four[] = ENGINE_HEAD ",\"snapmap-plus\":{\"format\":4,\"mods\":" MODS "}}";
    static const char ONLY[] = ENGINE_HEAD MEMBER(",\"settings\":" SETTINGS) "}";
    sh_carrier_view v;
    size_t n = 0, from = 0, to = 0;
    char err[128], *out;
    printf("-- a member of another format is malformed: no part of it is read\n");
    CHECK(!strcmp(SH_CARRIER_FORMAT, "3"));
    CHECK(sh_carrier_view_read(two, sizeof two - 1, &v) == 1 && v.state == SH_CARRIER_MALFORMED && v.format == 2);
    CHECK(!v.mods.present && !v.settings.present && !v.nav.present && strstr(v.why, "format"));
    CHECK(sh_carrier_part(two, sizeof two - 1, "mods", &from, &to) == -1);
    CHECK(sh_carrier_view_read(four, sizeof four - 1, &v) == 1 && v.state == SH_CARRIER_MALFORMED && !v.mods.present);
    CHECK(sh_map_old_shape(four, sizeof four - 1) == SH_MAP_OLD_NONE);
    out = put(two, "settings", SETTINGS, &n, err, sizeof err);
    CHECK(out && !strcmp(out, ONLY));
    if (out) HeapFree(GetProcessHeap(), 0, out);
    out = sh_carrier_strip(two, sizeof two - 1, &n);
    CHECK(out && !strcmp(out, ENGINE));
    if (out) HeapFree(GetProcessHeap(), 0, out);
}

/* "place" is not a part: an unknown one is ignored on read and not written back. */
static void place_retired(void)
{
    static const char with_place[] = ENGINE_HEAD MEMBER(",\"mods\":" MODS ",\"place\":\"Caf\xc3\xa9 arena\"") "}";
    static const char only_place[] = ENGINE_HEAD MEMBER(",\"place\":\"Caf\xc3\xa9 arena\"") "}";
    static const char bad_place[] = ENGINE_HEAD MEMBER(",\"mods\":" MODS ",\"place\":7") "}";
    char err[128], *a, *b, *c;
    size_t n = 0, from = 0, to = 0;
    sh_carrier_view v;
    printf("-- the retired place: read as an unknown part (ignored), dropped by a put of another part\n");
    CHECK(sh_carrier_view_read(with_place, sizeof with_place - 1, &v) == 1 && v.state == SH_CARRIER_PRESENT);
    CHECK(v.mods.present && span_is(with_place, v.mods.from, v.mods.to, MODS) && !v.settings.present && !v.nav.present);
    CHECK(sh_carrier_part(with_place, sizeof with_place - 1, "mods", &from, &to) == 1 && span_is(with_place, from, to, MODS));
    /* Asking for "place" is a refused name, and a wrong-typed place does not malform the member. */
    CHECK(sh_carrier_part(with_place, sizeof with_place - 1, "place", &from, &to) != 1);
    CHECK(sh_carrier_view_read(bad_place, sizeof bad_place - 1, &v) == 1 && v.state == SH_CARRIER_PRESENT && v.mods.present);
    /* A put of another part writes the member without it. */
    a = put(with_place, "settings", SETTINGS, &n, err, sizeof err);
    CHECK(a && !strcmp(a, ENGINE_HEAD MEMBER(",\"mods\":" MODS ",\"settings\":" SETTINGS) "}") && !strstr(a, "place"));
    b = put(with_place, "mods", NULL, &n, err, sizeof err);
    CHECK(b && !strstr(b, "place"));
    /* A member holding only the place part carries nothing readable. */
    c = put(only_place, "nav", NAV, &n, err, sizeof err);
    CHECK(c && !strcmp(c, ENGINE_HEAD MEMBER(",\"nav\":" NAV) "}"));
    if (a) HeapFree(GetProcessHeap(), 0, a);
    if (b) HeapFree(GetProcessHeap(), 0, b);
    if (c) HeapFree(GetProcessHeap(), 0, c);
}

/* Exhaustive parity check: sh_carrier_put_all() produces byte-identical output to 3 sequential
 * sh_carrier_put() calls (settings -> nav -> mods) across all 27 KEEP/SET/REMOVE combinations and
 * every carrier placement (absent, last, first, middle, pretty, malformed). */
static void put_all_parity(void)
{
    static const char *const inputs[] = {
        ENGINE,
        ENGINE_HEAD MEMBER(",\"mods\":" MODS) "}",
        ENGINE_HEAD MEMBER(",\"settings\":" SETTINGS) "}",
        ENGINE_HEAD MEMBER(",\"nav\":" NAV) "}",
        ENGINE_HEAD MEMBER(",\"mods\":" MODS ",\"settings\":" SETTINGS ",\"nav\":" NAV) "}",
        "{\"snapmap-plus\":{\"format\":3,\"mods\":" MODS "},\"version\":111}",
        "{\"a\":1,\"snapmap-plus\":{\"format\":3,\"nav\":" NAV "},\"b\":2}",
        "{\n  \"version\": 111,\n  \"snapmap-plus\" : { \"format\" : 3 ,\n    \"mods\" : [ ] }\n}\n",
        "{}",
        "{\"snapmap-plus\":{\"format\":3,\"mods\":[]}}",
        "{\"version\":111,\"snapmap-plus\":{\"format\":2,\"mods\":[]}}",
        "{\"version\":111,\"snapmap-plus\":{\"format\":3},\"snapmap-plus\":{\"format\":3}}",
    };
    static const char MODS2[] = "[{\"mod\":\"ccccdddd\",\"size\":2,\"roots\":[\"a\"]}]";
    static const char SETTINGS2[] = "{\"render\":\"4;0\"}";
    static const char NAV2[] = "[{\"module\":\"x/y\",\"class\":\"monster48\",\"digest\":\"1111111111111111\",\"geom\":\"2222222222222222\",\"data\":[\"QQ==\"]}]";
    size_t idx;
    int om, os, on;
    printf("-- sh_carrier_put_all: byte-identical to sequential 3-pass sh_carrier_put across all 27 op combos\n");
    for (idx = 0; idx < sizeof inputs / sizeof inputs[0]; idx++) {
        const char *base = inputs[idx];
        size_t base_len = strlen(base);
        for (os = 0; os < 3; os++) {
            for (on = 0; on < 3; on++) {
                for (om = 0; om < 3; om++) {
                    /* Reference: 3 sequential sh_carrier_put passes in save order (settings -> nav -> mods). */
                    const char *cur = base;
                    size_t cur_len = base_len;
                    char *owned = NULL;
                    char ref_err[128] = "";
                    const int ops[3] = { os, on, om };
                    const char *const names[3] = { "settings", "nav", "mods" };
                    const char *const vals[3] = { SETTINGS2, NAV2, MODS2 };
                    int step;
                    for (step = 0; step < 3; step++) {
                        if (ops[step] == SH_CARRIER_PART_KEEP) continue;
                        {
                            size_t next_len = 0;
                            const char *v = ops[step] == SH_CARRIER_PART_SET ? vals[step] : NULL;
                            char *next = sh_carrier_put(cur, cur_len, names[step], v, v ? strlen(v) : 0,
                                                        &next_len, ref_err, sizeof ref_err);
                            CHECK(!ref_err[0]);
                            if (next) {
                                if (owned) HeapFree(GetProcessHeap(), 0, owned);
                                owned = next;
                                cur = next;
                                cur_len = next_len;
                            }
                        }
                    }
                    /* Single-pass sh_carrier_put_all. */
                    {
                        sh_carrier_put_spec spec;
                        char all_err[128] = "";
                        size_t all_len = 0;
                        char *all;
                        memset(&spec, 0, sizeof spec);
                        spec.mods.op = om;
                        if (om == SH_CARRIER_PART_SET) { spec.mods.value = MODS2; spec.mods.value_len = sizeof MODS2 - 1; }
                        spec.settings.op = os;
                        if (os == SH_CARRIER_PART_SET) { spec.settings.value = SETTINGS2; spec.settings.value_len = sizeof SETTINGS2 - 1; }
                        spec.nav.op = on;
                        if (on == SH_CARRIER_PART_SET) { spec.nav.value = NAV2; spec.nav.value_len = sizeof NAV2 - 1; }

                        all = sh_carrier_put_all(base, base_len, &spec, &all_len, all_err, sizeof all_err);
                        CHECK(!all_err[0]);
                        {
                            const char *got = all ? all : base;
                            size_t got_len = all ? all_len : base_len;
                            CHECK(got_len == cur_len && !memcmp(got, cur, cur_len));
                            /* Must return NULL whenever the final text equals input. */
                            if (cur_len == base_len && !memcmp(cur, base, base_len))
                                CHECK(all == NULL);
                            else
                                CHECK(all != NULL);
                        }
                        if (all) HeapFree(GetProcessHeap(), 0, all);
                    }
                    if (owned) HeapFree(GetProcessHeap(), 0, owned);
                }
            }
        }
    }
    /* Invalid op and unreadable input errors. */
    {
        sh_carrier_put_spec bad;
        char err[128] = "";
        size_t n = 99;
        memset(&bad, 0, sizeof bad);
        bad.mods.op = 99;
        CHECK(sh_carrier_put_all(ENGINE, sizeof ENGINE - 1, &bad, &n, err, sizeof err) == NULL && err[0] && n == 0);
        memset(&bad, 0, sizeof bad);
        bad.mods.op = SH_CARRIER_PART_SET; bad.mods.value = "[]"; bad.mods.value_len = 2;
        CHECK(sh_carrier_put_all("not json", 8, &bad, &n, err, sizeof err) == NULL && err[0] && n == 0);
        CHECK(sh_carrier_put_all(ENGINE, sizeof ENGINE - 1, NULL, &n, err, sizeof err) == NULL && !err[0]);
    }
}

int main(void)
{
    printf("map_carrier_test\n");
    vanilla();
    three_parts();
    put_all_parity();
    placement();
    malformed();
    readers();
    place_retired();
    old_shapes();
    test_one_format();
    printf("\n%s -- %d checks, %d failed\n", g_failed ? "FAILED" : "ok", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
