/* script_api_core_store_test.c -- store.mod, store.map and store.player (src/backend/script/script_store.c): values
 * through the encoder and back, the refusals, the size caps, the files the worker writes and reads back, a file that is
 * not a store, a newer file, the map identity rule, file-name safety and the isolation of one mod's data from another's.
 * Each scope call (store_scope.get, set, remove, keys and usage: l_store_get, l_store_set, l_store_remove, l_store_keys
 * and l_store_usage) runs its happy path and its refusals here; a scope is no handle, so none goes stale. */
// run-tests: ..\src\backend\script\script_store.c
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "heap_out.h"
#include "script/script_runtime.h"
#include "script/script_store.h"

static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)
#define SALT_A "storeaa1"
#define SALT_B "storebb2"

/* ---- the scripts */
static char g_text_a[16384], g_text_b[16384];
static int src_list(void *ctx, const char *salt, sh_script_file_fn fn, void *fnctx)
{
    (void)ctx;
    if (strcmp(salt, SALT_A) && strcmp(salt, SALT_B)) return 0;
    fn(fnctx, "main.lua");
    return 1;
}
static int src_read(void *ctx, const char *salt, const char *rel, char **text, size_t *len)
{
    const char *t = !strcmp(salt, SALT_A) ? g_text_a : !strcmp(salt, SALT_B) ? g_text_b : NULL;
    (void)ctx;
    if (!t || _stricmp(rel, "main.lua")) return 0;
    *len = strlen(t);
    *text = (char *)malloc(*len + 1);
    memcpy(*text, t, *len + 1);
    return 1;
}
static void src_release(void *ctx, char *text) { (void)ctx; free(text); }
static const sh_script_source g_src = { NULL, src_list, src_read, src_release };

/* ---- the product */
static wchar_t g_root[MAX_PATH];
static char g_root8[MAX_PATH];
static char g_map[SH_STORE_MAP_ID_MAX + 1] = "local-0123456789abcdef0123";
static char g_lines[16384];
static int f_root(wchar_t *out, size_t cap) { wcscpy_s(out, cap, g_root); return 1; }
static int f_map_id(char *out, size_t cap) { if (!g_map[0]) return 0; strcpy_s(out, cap, g_map); return 1; }
static void f_log(const char *line)
{
    if (strlen(g_lines) + strlen(line) + 2 < sizeof g_lines) { strcat_s(g_lines, sizeof g_lines, line); strcat_s(g_lines, sizeof g_lines, "\n"); }
}
static const sh_script_store_ops k_ops = { f_root, f_map_id, f_log };

static char g_log[65536];
static void log_cat(void *ctx, const char *line)
{
    (void)ctx;
    if (strlen(g_log) + strlen(line) + 2 < sizeof g_log) { strcat_s(g_log, sizeof g_log, line); strcat_s(g_log, sizeof g_log, "\n"); }
}
static const char *log_of(const char *salt)
{
    g_log[0] = 0;
    sh_script_log_read(salt, log_cat, NULL);
    return g_log;
}
static char g_stop[4096];
static const char *stop_of(const char *salt)
{
    g_stop[0] = 0;
    HOS(g_stop, sh_script_stop_line_dup(salt));
    return g_stop;
}
static int has(const char *hay, const char *needle)
{
    int ok = strstr(hay, needle) != NULL;
    if (!ok) printf("  missing \"%s\" in:\n%s\n", needle, hay);
    return ok;
}

/* One map: mod A runs body_a (and mod B body_b when not NULL), then the map ends and the writer is flushed. */
static void play(const char *body_a, const char *body_b)
{
    sh_script_mod_desc d[2];
    int n = 1;
    sh_script_map_end();
    sprintf_s(g_text_a, sizeof g_text_a, "api = %d\n%s", SH_SCRIPT_API_VERSION, body_a);
    d[0].salt = SALT_A;
    d[0].name = "Store Test";
    if (body_b) {
        sprintf_s(g_text_b, sizeof g_text_b, "api = %d\n%s", SH_SCRIPT_API_VERSION, body_b);
        d[1].salt = SALT_B;
        d[1].name = "Other Mod";
        n = 2;
    }
    sh_script_map_start(d, n, &g_src, 3, 5.0);
    sh_script_tick(5.0, 0.016);
}
static void end_map(void)
{
    sh_script_map_end();
    CHECK(sh_script_store_flush(5000));
}

static void path_of(char *out, size_t cap, const char *salt, const char *leaf)
{
    sprintf_s(out, cap, "%s\\store\\%s\\%s", g_root8, salt, leaf);
}
static char *read_text(const char *path)
{
    FILE *f;
    long n;
    char *t;
    if (fopen_s(&f, path, "rb")) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    t = (char *)malloc((size_t)n + 1);
    t[fread(t, 1, (size_t)n, f)] = 0;
    fclose(f);
    return t;
}
static void write_text(const char *path, const char *text)
{
    FILE *f;
    if (fopen_s(&f, path, "wb")) { printf("FAIL cannot write %s\n", path); g_fail = 1; return; }
    fwrite(text, 1, strlen(text), f);
    fclose(f);
}
static int exists(const char *path) { return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES; }
static int file_is(const char *path, const char *want)
{
    char *t = read_text(path);
    int ok = t && !strcmp(t, want);
    if (!ok) printf("  %s is:\n%s\n  want:\n%s\n", path, t ? t : "(no file)", want);
    free(t);
    return ok;
}

/* ------------------------------------------------------------------ pure */

static void test_names(void)
{
    char out[SH_STORE_MAP_ID_MAX + 1];
    CHECK(sh_script_store_safe_name("local", "0123456789abcdef0123", out, sizeof out) && !strcmp(out, "local-0123456789abcdef0123"));
    CHECK(sh_script_store_safe_name("item", "12345", out, sizeof out) && !strcmp(out, "item-12345"));
    /* a changed byte: '_' and the hash of the original, so "a/b" and "a_b" never share a name */
    CHECK(sh_script_store_safe_name("item", "a/b", out, sizeof out) && !strncmp(out, "item-a_b-", 9) && strlen(out) == 17);
    {
        char other[SH_STORE_MAP_ID_MAX + 1];
        CHECK(sh_script_store_safe_name("item", "a_b", other, sizeof other) && !strcmp(other, "item-a_b"));
        CHECK(strcmp(out, other) != 0);
    }
    CHECK(sh_script_store_safe_name("item", "..\\..\\x", out, sizeof out) && !strchr(out, '\\') && !strncmp(out, "item-.._.._x-", 13));
    CHECK(sh_script_store_safe_name("item", "ends.", out, sizeof out) && out[strlen(out) - 1] != '.');
    /* cut to fit, with the hash */
    {
        char longid[300];
        memset(longid, 'a', 299);
        longid[299] = 0;
        CHECK(sh_script_store_safe_name("item", longid, out, sizeof out) && strlen(out) == SH_STORE_MAP_ID_MAX);
        CHECK(out[SH_STORE_MAP_ID_MAX - 9] == '-');
    }
    CHECK(!sh_script_store_safe_name("item", "", out, sizeof out));
    CHECK(!sh_script_store_safe_name(NULL, "x", out, sizeof out));
    CHECK(!sh_script_store_safe_name("item", "x", out, 8));
}

static void test_map_id(void)
{
    char out[SH_STORE_MAP_ID_MAX + 1];
    /* a My Maps play names its saved map */
    CHECK(sh_script_store_pick_map_id(SH_STORE_LAUNCH_LOCAL, "aaaa", 0, "bbbb", "1234", out, sizeof out) && !strcmp(out, "local-aaaa"));
    /* a published launch: its own item, else the lobby's */
    CHECK(sh_script_store_pick_map_id(SH_STORE_LAUNCH_PUBLISHED, "777", 0, "", "1234", out, sizeof out) && !strcmp(out, "item-777"));
    CHECK(sh_script_store_pick_map_id(SH_STORE_LAUNCH_PUBLISHED, "", 0, "", "1234", out, sizeof out) && !strcmp(out, "item-1234"));
    CHECK(!sh_script_store_pick_map_id(SH_STORE_LAUNCH_PUBLISHED, NULL, 0, NULL, "", out, sizeof out) && !out[0]);
    /* an editor Play names the edit's saved map */
    CHECK(sh_script_store_pick_map_id(SH_STORE_LAUNCH_NONE, NULL, 1, "cccc", "", out, sizeof out) && !strcmp(out, "local-cccc"));
    CHECK(!sh_script_store_pick_map_id(SH_STORE_LAUNCH_NONE, NULL, 1, "", "", out, sizeof out));
    /* a joiner with no launch noted: the lobby's item */
    CHECK(sh_script_store_pick_map_id(SH_STORE_LAUNCH_NONE, NULL, 0, "cccc", "55", out, sizeof out) && !strcmp(out, "item-55"));
    CHECK(!sh_script_store_pick_map_id(SH_STORE_LAUNCH_NONE, NULL, 0, NULL, NULL, out, sizeof out));
    CHECK(!sh_script_store_pick_map_id(SH_STORE_LAUNCH_LOCAL, "", 0, NULL, NULL, out, sizeof out));
}

/* ------------------------------------------------------------------- Lua */

static void test_round_trip(void)
{
    char path[MAX_PATH * 2];
    play("local ok, why\n"
         "ok = store.mod:set('flags', { shotgun = true, chainsaw = false, list = { 1, 2.5, -0.0, 3.0, 'x' } })\n"
         "print('set', ok)\n"
         "store.mod:set('n', 9007199254740993)\n"
         "store.mod:set('f', 0.1)\n"
         "store.mod:set('big', 1e300)\n"
         "store.mod:set('text', 'line\\n\"q\" \\\\ tab\\t\\1 \\u{e9}\\u{1F600}')\n"
         "store.mod:set('empty', {})\n"
         "store.mod:set('nested', { a = { b = { c = { d = { e = { f = { g = 'deep' } } } } } } })\n"
         "local t = store.mod:get('flags')\n"
         "print('flags', t.shotgun, t.chainsaw, #t.list, t.list[2], math.type(t.list[3]), 1 / t.list[3], math.type(t.list[4]), t.list[5])\n"
         "t.shotgun = 'changed'\n"
         "print('copy', store.mod:get('flags').shotgun)\n"
         "print('int', store.mod:get('n'), math.type(store.mod:get('n')))\n"
         "print('float', store.mod:get('f') == 0.1, store.mod:get('big') == 1e300)\n"
         "print('text', store.mod:get('text') == 'line\\n\"q\" \\\\ tab\\t\\1 \\u{e9}\\u{1F600}')\n"
         "print('empty', type(store.mod:get('empty')), next(store.mod:get('empty')))\n"
         "print('deep', store.mod:get('nested').a.b.c.d.e.f.g)\n"
         "print('default', store.mod:get('missing'), store.mod:get('missing', 42))\n"
         "print('remove', store.mod:remove('n'), store.mod:remove('n'), store.mod:get('n'))\n"
         "print('keys', table.concat(store.mod:keys(), ','))\n"
         "store.mod:set('gone', 1); store.mod:set('gone', nil)\n"
         "print('nil removes', store.mod:get('gone'))\n"
         "print('scope', tostring(store.mod), tostring(store.map), tostring(store.player))\n",
         NULL);
    CHECK(sh_script_status(SALT_A) == SH_SCRIPT_RUNNING);
    CHECK(has(log_of(SALT_A), "set\ttrue"));
    CHECK(has(g_log, "flags\ttrue\tfalse\t5\t2.5\tfloat\t-inf\tfloat\tx"));
    CHECK(has(g_log, "copy\ttrue"));
    CHECK(has(g_log, "int\t9007199254740993\tinteger"));
    CHECK(has(g_log, "float\ttrue\ttrue"));
    CHECK(has(g_log, "text\ttrue"));
    CHECK(has(g_log, "empty\ttable\tnil"));
    CHECK(has(g_log, "deep\tdeep"));
    CHECK(has(g_log, "default\tnil\t42"));
    CHECK(has(g_log, "remove\ttrue\tfalse\tnil"));
    CHECK(has(g_log, "keys\tbig,empty,f,flags,nested,text"));
    CHECK(has(g_log, "nil removes\tnil"));
    CHECK(has(g_log, "scope\tstore.mod\tstore.map\tstore.player"));
    end_map();
    /* the canonical file: keys and object keys in byte order, no white space, finite floats that read back exactly */
    path_of(path, sizeof path, SALT_A, "mod.json");
    CHECK(file_is(path, "{\"version\":1,\"data\":{\"big\":1e+300,\"empty\":{},\"f\":0.1,"
                        "\"flags\":{\"chainsaw\":false,\"list\":[1,2.5,-0.0,3.0,\"x\"],\"shotgun\":true},"
                        "\"nested\":{\"a\":{\"b\":{\"c\":{\"d\":{\"e\":{\"f\":{\"g\":\"deep\"}}}}}}},"
                        "\"text\":\"line\\n\\\"q\\\" \\\\ tab\\t\\u0001 \xc3\xa9\xf0\x9f\x98\x80\"}}"));
    /* the next map reads it back */
    play("print('again', store.mod:get('flags').list[4], math.type(store.mod:get('flags').list[4]), store.mod:get('text'):sub(1, 4))\n"
         "local used, cap = store.mod:usage()\n"
         "print('usage', used, cap)\n", NULL);
    CHECK(has(log_of(SALT_A), "again\t3.0\tfloat\tline"));
    {
        char *t = read_text(path), want[64];
        sprintf_s(want, sizeof want, "usage\t%u\t262144", t ? (unsigned)strlen(t) : 0u);
        CHECK(has(g_log, want));
        free(t);
    }
    end_map();
}

static void refused(const char *body, const char *want)
{
    play(body, NULL);
    CHECK(sh_script_status(SALT_A) == SH_SCRIPT_STOPPED);
    CHECK(has(stop_of(SALT_A), want));
    sh_script_map_end();
}

static void test_refusals(void)
{
    refused("store.mod:set('', 1)\n", "store.mod:set needs a key of 1 to 64 characters, got 0");
    refused("store.mod:set(string.rep('k', 65), 1)\n", "store.mod:set needs a key of 1 to 64 characters, got 65");
    refused("store.map:get('a\"b')\n", "store.map:get needs a key of printable ASCII characters without quotes or backslashes");
    refused("store.player:remove('caf\\u{e9}')\n", "store.player:remove needs a key of printable ASCII characters");
    refused("store.mod:get(5)\n", "store.mod:get needs a key (text) as its first value, got number");
    refused("store.mod:set('f', print)\n", "store.mod:set cannot save a function; a store keeps nil, booleans, numbers, text and tables of these");
    refused("store.mod:set('t', { a = { b = coroutine.create(print) } })\n", "store.mod:set cannot save a thread");
    refused("store.mod:set('t', { 1, 2, x = 3 })\n", "store.mod:set saves tables whose keys are all strings or are the indexes 1 to n");
    refused("store.mod:set('t', { [1] = 1, [3] = 3 })\n", "store.mod:set saves lists without holes");
    refused("store.mod:set('t', { [0.5] = 1 })\n", "store.mod:set saves tables whose keys are all strings");
    refused("store.mod:set('t', 1 / 0)\n", "store.mod:set cannot save inf or nan");
    refused("store.mod:set('t', { 0 / 0 })\n", "store.mod:set cannot save inf or nan");
    refused("store.mod:set('t', { { { { { { { { { 1 } } } } } } } } })\n", "store.mod:set cannot save tables nested more than 8 deep");
    refused("local t = {} t.self = t store.mod:set('t', t)\n", "or a table that holds itself");
    refused("store.mod:set('t', '\\xff')\n", "store.mod:set saves text that is UTF-8; this text is not");
    refused("store.mod:set('t', { ['\\xc0\\x80'] = 1 })\n", "store.mod:set saves text that is UTF-8; a table key is not");
    refused("store.mod.get('k')\n", "\"get\" is a call on a store, written store.mod:get(...) with a colon");
    refused("store.map.set('k', 1)\n", "\"set\" is a call on a store, written store.mod:set(...) with a colon");
    refused("store.player.remove('k')\n", "\"remove\" is a call on a store, written store.mod:remove(...) with a colon");
    refused("store.mod.keys()\n", "\"keys\" is a call on a store, written store.mod:keys(...) with a colon");
    refused("store.player.usage()\n", "\"usage\" is a call on a store, written store.mod:usage(...) with a colon");
    refused("store.mod = 1\n", "store cannot be changed; save a value with store.mod:set(key, value).");
    refused("store.mod.answer = 1\n", "store.mod cannot be changed; save a value with store.mod:set(key, value)");
    /* 8 tables deep is allowed */
    play("print('eight', store.mod:set('t8', { { { { { { { { 1 } } } } } } } }))\n", NULL);
    CHECK(has(log_of(SALT_A), "eight\ttrue"));
    play("print('cleanup', store.mod:remove('t8'))\n", NULL);
    CHECK(has(log_of(SALT_A), "cleanup\ttrue"));
    end_map();
}

static void test_caps(void)
{
    char path[MAX_PATH * 2], *t;
    play("local ok, why = store.map:set('big', string.rep('x', 70000))\n"
         "print('too big', ok, why)\n"
         "print('fits', store.map:set('a', string.rep('y', 65000)))\n"
         "local ok2, why2 = store.map:set('b', string.rep('z', 1000))\n"
         "print('over', ok2, why2)\n"
         "print('shrink', store.map:set('a', 'small'))\n"
         "print('now fits', store.map:set('b', string.rep('z', 1000)))\n"
         "local used, cap = store.map:usage()\n"
         "print('map usage', used, cap)\n"
         "print('mod cap', select(2, store.mod:usage()), 'player cap', select(2, store.player:usage()))\n", NULL);
    CHECK(has(log_of(SALT_A), "too big\tfalse\tthe value takes more than the 65536 bytes store.map holds"));
    CHECK(has(g_log, "fits\ttrue"));
    CHECK(has(g_log, "over\tfalse\tstore.map would take 66036 bytes, more than the 65536 it holds"));
    CHECK(has(g_log, "shrink\ttrue"));
    CHECK(has(g_log, "now fits\ttrue"));
    CHECK(has(g_log, "map usage\t1041\t65536"));
    CHECK(has(g_log, "mod cap\t262144\tplayer cap\t262144"));
    end_map();
    sprintf_s(path, sizeof path, "%s\\store\\%s\\maps\\%s.json", g_root8, SALT_A, g_map);
    t = read_text(path);
    CHECK(t && strlen(t) == 1041);
    free(t);
}

static void test_scopes(void)
{
    char path[MAX_PATH * 2];
    /* store.player and store.map have their own files; another map id has its own map store */
    play("store.player:set('kills', 10)\n"
         "store.map:set('best', 12.5)\n"
         "print('scopes', store.mod:get('kills'), store.player:get('kills'), store.map:get('best'))\n", NULL);
    CHECK(has(log_of(SALT_A), "scopes\tnil\t10\t12.5"));
    end_map();
    path_of(path, sizeof path, SALT_A, "player.json");
    CHECK(file_is(path, "{\"version\":1,\"data\":{\"kills\":10}}"));
    strcpy_s(g_map, sizeof g_map, "item-4242");
    play("print('other map', store.map:get('best'), store.player:get('kills'))\n"
         "store.map:set('best', 1)\n", NULL);
    CHECK(has(log_of(SALT_A), "other map\tnil\t10"));
    end_map();
    sprintf_s(path, sizeof path, "%s\\store\\%s\\maps\\item-4242.json", g_root8, SALT_A);
    CHECK(file_is(path, "{\"version\":1,\"data\":{\"best\":1}}"));
    strcpy_s(g_map, sizeof g_map, "local-0123456789abcdef0123");
    play("print('first map', store.map:get('best'))\n", NULL);
    CHECK(has(log_of(SALT_A), "first map\t12.5"));
    end_map();
    /* a map without identity keeps store.map in memory until it ends, and says so once */
    g_map[0] = 0;
    g_lines[0] = 0;
    play("store.map:set('m', 1) print('memory', store.map:get('m'), store.map:get('m'))\n", NULL);
    CHECK(has(log_of(SALT_A), "memory\t1\t1"));
    CHECK(has(g_lines, "store.map is kept in memory until the map ends: this map has no saved or published identity"));
    CHECK(strstr(g_lines, "kept in memory") == strstr(g_lines, "kept in memory until") &&
          !strstr(strstr(g_lines, "kept in memory") + 1, "kept in memory"));
    end_map();
    play("print('forgotten', store.map:get('m'))\n", NULL);
    CHECK(has(log_of(SALT_A), "forgotten\tnil"));
    end_map();
    strcpy_s(g_map, sizeof g_map, "local-0123456789abcdef0123");
}

static void test_isolation(void)
{
    char path[MAX_PATH * 2];
    play("store.mod:set('secret', 'a') store.player:set('who', 'a')\n",
         "print('b sees', store.mod:get('secret'), store.player:get('who')) store.mod:set('secret', 'b')\n");
    CHECK(has(log_of(SALT_B), "b sees\tnil\tnil"));
    end_map();
    path_of(path, sizeof path, SALT_B, "mod.json");
    CHECK(file_is(path, "{\"version\":1,\"data\":{\"secret\":\"b\"}}"));
    play("print('a has', store.mod:get('secret'))\n", NULL);
    CHECK(has(log_of(SALT_A), "a has\ta"));
    end_map();
}

static void test_files(void)
{
    char path[MAX_PATH * 2], bad[MAX_PATH * 2];
    /* a hand-edited file: white space, escapes, a null, keys the rule refuses, unknown members */
    path_of(path, sizeof path, SALT_A, "mod.json");
    g_lines[0] = 0;
    write_text(path, "\xEF\xBB\xBF{ \"note\": \"by hand\",\n \"data\": { \"a\" : [ 1 , 2 ] , \"u\": \"\\u00e9\\ud83d\\ude00\\/\",\n"
                     "  \"skip\": null, \"bad\\\"key\": 1, \"\": 2 },\n \"version\": 1 }\n");
    play("print('hand', #store.mod:get('a'), store.mod:get('u') == '\\u{e9}\\u{1F600}/', store.mod:get('skip'), #store.mod:keys())\n", NULL);
    CHECK(has(log_of(SALT_A), "hand\t2\ttrue\tnil\t2"));
    CHECK(has(g_lines, "store.mod of Store Test left out 2 key(s)"));
    end_map();
    /* unchanged since read: not rewritten */
    CHECK(file_is(path, "\xEF\xBB\xBF{ \"note\": \"by hand\",\n \"data\": { \"a\" : [ 1 , 2 ] , \"u\": \"\\u00e9\\ud83d\\ude00\\/\",\n"
                        "  \"skip\": null, \"bad\\\"key\": 1, \"\": 2 },\n \"version\": 1 }\n"));
    /* a change writes it canonical */
    play("store.mod:set('b', true)\n", NULL);
    end_map();
    CHECK(file_is(path, "{\"version\":1,\"data\":{\"a\":[1,2],\"b\":true,\"u\":\"\\u00e9\\ud83d\\ude00\\/\"}}"));

    /* not a store file: set aside whole as .bad, the store starts empty and is saved again */
    write_text(path, "{\"version\":1,\"data\":{\"a\":[1,2}}");
    g_lines[0] = 0;
    play("print('after bad', store.mod:get('a'), #store.mod:keys()) store.mod:set('fresh', 1)\n", NULL);
    CHECK(has(log_of(SALT_A), "after bad\tnil\t0"));
    CHECK(has(g_lines, "store.mod of Store Test was not a readable store file; it was set aside with the ending .bad"));
    end_map();
    sprintf_s(bad, sizeof bad, "%s.bad", path);
    CHECK(file_is(bad, "{\"version\":1,\"data\":{\"a\":[1,2}}"));
    CHECK(file_is(path, "{\"version\":1,\"data\":{\"fresh\":1}}"));
    /* no version, a version of 0, trailing text, a table nested 9 deep: each not a store file */
    {
        static const char *const k_bad[] = {
            "{\"data\":{}}", "{\"version\":0,\"data\":{}}", "{\"version\":1,\"data\":{}} x", "[]", "",
            "{\"version\":1,\"data\":{\"t\":[[[[[[[[[1]]]]]]]]]}}", "{\"version\":1,\"data\":{\"s\":\"\\ud800\"}}",
            "{\"version\":1,\"data\":{\"s\":\"\xff\"}}", "{\"version\":1.5,\"data\":{}}",
        };
        size_t i;
        for (i = 0; i < sizeof k_bad / sizeof k_bad[0]; i++) {
            write_text(path, k_bad[i]);
            DeleteFileA(bad);
            play("print('empty', #store.mod:keys())\n", NULL);
            CHECK(has(log_of(SALT_A), "empty\t0"));
            end_map();
            CHECK(exists(bad));
            if (!exists(bad)) printf("  case %u\n", (unsigned)i);
        }
        /* nested 8 deep is a store file */
        write_text(path, "{\"version\":1,\"data\":{\"t\":[[[[[[[[1]]]]]]]]}}");
        DeleteFileA(bad);
        play("print('eight deep', store.mod:get('t')[1][1][1][1][1][1][1][1])\n", NULL);
        CHECK(has(log_of(SALT_A), "eight deep\t1"));
        end_map();
        CHECK(!exists(bad));
    }

    /* written by a newer Snapmap+: read as empty, never overwritten */
    write_text(path, "{\"version\":2,\"data\":{\"x\":1},\"more\":[1,{\"y\":null}]}");
    g_lines[0] = 0;
    play("local ok, why = store.mod:set('x', 2)\n"
         "print('newer', store.mod:get('x'), ok, why, store.mod:remove('x'))\n", NULL);
    CHECK(has(log_of(SALT_A), "newer\tnil\tfalse\tstore.mod cannot be saved this time; the log says why\tfalse"));
    CHECK(has(g_lines, "store.mod of Store Test was saved by a newer Snapmap+; it is read as empty and left unchanged"));
    end_map();
    CHECK(file_is(path, "{\"version\":2,\"data\":{\"x\":1},\"more\":[1,{\"y\":null}]}"));
    DeleteFileA(path);
    DeleteFileA(bad);
}

static void test_flush_and_shutdown(void)
{
    char path[MAX_PATH * 2];
    /* nothing to write is clean at once */
    CHECK(sh_script_store_flush(0));
    play("store.player:set('flush', 1)\n", NULL);
    /* written without a map end when asked */
    CHECK(sh_script_store_flush(5000));
    path_of(path, sizeof path, SALT_A, "player.json");
    CHECK(file_is(path, "{\"version\":1,\"data\":{\"flush\":1,\"kills\":10,\"who\":\"a\"}}"));
    play("store.player:set('flush', 2)\n", NULL);
    sh_script_map_end();
    sh_script_store_shutdown();
    CHECK(file_is(path, "{\"version\":1,\"data\":{\"flush\":2,\"kills\":10,\"who\":\"a\"}}"));
    /* after a shutdown the store comes back on first use */
    sh_script_store_set_ops(&k_ops);
    play("print('back', store.player:get('flush'))\n", NULL);
    CHECK(has(log_of(SALT_A), "back\t2"));
    end_map();
}

static void remove_tree(const char *dir)
{
    char pattern[MAX_PATH * 2], child[MAX_PATH * 2];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    sprintf_s(pattern, sizeof pattern, "%s\\*", dir);
    h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            sprintf_s(child, sizeof child, "%s\\%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree(child);
            else DeleteFileA(child);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir);
}

int main(void)
{
    char tmp[MAX_PATH];
    GetTempPathA(sizeof tmp, tmp);
    sprintf_s(g_root8, sizeof g_root8, "%ssh_store_test_%lu", tmp, GetCurrentProcessId());
    remove_tree(g_root8);
    CreateDirectoryA(g_root8, NULL);
    MultiByteToWideChar(CP_UTF8, 0, g_root8, -1, g_root, MAX_PATH);
    sh_script_store_set_ops(&k_ops);
    sh_script_store_register();
    sh_script_store_register();   /* idempotent */

    test_names();
    test_map_id();
    test_round_trip();
    test_refusals();
    test_caps();
    test_scopes();
    test_isolation();
    test_files();
    test_flush_and_shutdown();

    sh_script_map_end();
    sh_script_store_shutdown();
    CHECK(sh_script_bytes_in_use() == 0);
    remove_tree(g_root8);
    printf(g_fail ? "script_api_core_store_test: FAILED\n" : "script_api_core_store_test: ok\n");
    return g_fail;
}
