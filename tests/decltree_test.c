/* decltree_test.c -- tests the decl_tree.c grammar round trip, the diff, and applying several sources.
 * With an install (decltree_test.exe [doom=<root>] [mods=<folder>]...) it also checks the game's own texts
 * and the real mod copies; without one those cases print one line and are skipped. */
#define WIN32_LEAN_AND_MEAN
#include "heap_out.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/backend/decl_tree.c"
#include "modbundle.h"
#include "modstock.h"

/* Compare round trips with the same order-insensitive comparison used when applying edits. */
static int texts_equal(const char *a, size_t alen, const char *b, size_t blen)
{
    sh_dt *x = sh_dt_parse(a, alen, NULL, 0), *y = sh_dt_parse(b, blen, NULL, 0);
    int equal = x && y && dt_same(sh_dt_root(x), sh_dt_root(y), 0);
    sh_dt_free(x);
    sh_dt_free(y);
    return equal;
}

static int g_failed, g_checks;
#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)

void backend_log(const char *message) { (void)message; }

/* ------------------------------------------------------------------ helpers */

/* The token sequence of a text, comments and blanks dropped, list indices as
 * written: two texts are the same to the engine's lexer when they agree. */
static int next_tok(const char *t, size_t n, size_t *i, size_t *s, size_t *l)
{
    size_t p = *i;
    for (;;) {
        while (p < n && strchr(" \t\r\n\f", t[p])) p++;
        if (p + 1 < n && t[p] == '/' && t[p + 1] == '/') { while (p < n && t[p] != '\n') p++; continue; }
        if (p + 1 < n && t[p] == '/' && t[p + 1] == '*') { p += 2; while (p + 1 < n && !(t[p] == '*' && t[p + 1] == '/')) p++; p += 2; continue; }
        break;
    }
    if (p >= n) { *i = p; return 0; }
    *s = p;
    if (t[p] == '"') { p++; while (p < n && t[p] != '"') p++; p++; }
    else if (strchr("{}=;", t[p])) p++;
    else if (t[p] == '(') { int d = 0; for (; p < n; p++) { if (t[p] == '(') d++; else if (t[p] == ')' && --d == 0) { p++; break; } } }
    else while (p < n && !strchr(" \t\r\n\f{}=;\"()", t[p])) p++;
    *l = p - *s;
    *i = p;
    return 1;
}

static int same_tokens(const char *a, size_t an, const char *b, size_t bn)
{
    size_t i = 0, j = 0, s1, l1, s2, l2;
    for (;;) {
        int x = next_tok(a, an, &i, &s1, &l1), y = next_tok(b, bn, &j, &s2, &l2);
        if (!x && !y) return 1;
        if (x != y || l1 != l2 || memcmp(a + s1, b + s2, l1)) return 0;
    }
}

/* Parse, write, parse again: semantically equal and lexed the same. */
static int round_trips(const char *text)
{
    size_t n = strlen(text), out_n = 0;
    sh_dt *t = sh_dt_parse(text, n, NULL, 0);
    char *out = t ? sh_dt_text(t, &out_n) : NULL;
    int ok = out && texts_equal(text, n, out, out_n) && same_tokens(text, n, out, out_n);
    if (!ok && out) fprintf(stderr, "  round trip of:\n%s\n  gave:\n%s\n", text, out);
    free(out);
    sh_dt_free(t);
    return ok;
}

static char *wrap(const char *element)
{
    size_t n = strlen(element);
    char *a = (char *)malloc(n + 3);
    if (!a) return NULL;
    a[0] = '[';
    memcpy(a + 1, element, n);
    a[n + 1] = ']';
    a[n + 2] = 0;
    return a;
}

static char g_lines[65536];
static void line_cb(void *c, const char *t)
{
    (void)c;
    strcat_s(g_lines, sizeof g_lines, t);
    strcat_s(g_lines, sizeof g_lines, "\n");
}

/* The stock text with the edits of copies[0..n-1] (in that row order), written out. */
static char *apply_copies(const char *request, const char *stock, const char *const *copies, int n, const sh_dt_choice *ch,
                          int nch, sh_dt_report *rep_out)
{
    /* As many copies as find_copies collects (16). */
    sh_dt_source src[16];
    char *arr[16], who[16][16], *text = NULL;
    sh_dt_report rep;
    sh_dt *t;
    int i;
    memset(src, 0, sizeof src);
    if (n > 16) n = 16;
    for (i = 0; i < n; ++i) {
        char cause[300], *one = sh_dt_diff(request, stock, strlen(stock), copies[i], strlen(copies[i]), NULL, cause, sizeof cause);
        if (!one) fprintf(stderr, "  diff %d: %s\n", i, cause);
        arr[i] = one ? wrap(one) : NULL;
        free(one);
        _snprintf_s(who[i], sizeof who[i], _TRUNCATE, "k.%c", 'a' + i);
        src[i].key = who[i];
        src[i].who = who[i];
        src[i].edits = arr[i];
        src[i].edits_len = arr[i] ? strlen(arr[i]) : 0;
    }
    memset(&rep, 0, sizeof rep);
    rep.line = line_cb;
    g_lines[0] = 0;
    t = sh_dt_apply(request, stock, strlen(stock), src, n, ch, nch, &rep);
    if (t) text = sh_dt_text(t, NULL);
    sh_dt_free(t);
    for (i = 0; i < n; ++i) free(arr[i]);
    if (rep_out) *rep_out = rep;
    return text;
}

/* ------------------------------------------------------------------ the grammar */

static void test_grammar(void)
{
    char cause[300];
    printf("-- the grammar: every statement form survives a round trip, token for token\n");
    CHECK(round_trips("{\r\n\tinherit = \"player/mp\";\r\n\teditorVars {\r\n\t\tplaceable = false;\r\n\t}\r\n\tedit = {\r\n"
                      "\t\tcolor = ( 1, 1, 1, 1 );\r\n\t\tsize = 0 0 0;\r\n\t}\r\n}"));
    CHECK(round_trips("{\n\tinit {\n\t\tmesh \"md6/x.md6mesh\"\n\t}\n\tevents {\n\t\tanim \"md6/a.md6anim\" {\n"
                      "\t\t\tevent \"ae_x\" {\n\t\t\t\tframe 1\n\t\t\t}\n\t\t\tevent \"ae_x\" {\n\t\t\t\tframe 2\n\t\t\t}\n\t\t}\n\t}\n"
                      "\taliases {\n\t\talias { name \"m/x\" anim \"md6/x.md6anim\" }\n\t}\n}\n"));
    /* md6Def: bare members, multi-word values, a named statement with '=' */
    CHECK(round_trips("{\n\tgroup \"legs\" {\n\t\tLeftFoot\n\t\tLeftToeBase\n\t}\n\ttags far scramble p/far\n"
                      "\tpainGroup \"head\" = damageGroup \"head\"\n\tmodel box( ( -5, -6.5, -5 ), ( 5, 6.5, 5 ) )\n}\n"));
    CHECK(round_trips("{ { 0, 1 } }"));                         /* a table's anonymous block */
    CHECK(round_trips("{ \"MD6_WEIGHTGROUP_ALL\" }"));          /* a bare member before the brace */
    CHECK(round_trips("{\n\t// a comment\n\tnum = 2; /* another */\n\titem[0] = \"a\";\n\titem[1] = \"b\";\n}\n"));
    /* Refused, with the line. */
    CHECK(!sh_dt_parse("{\r\n\t= 3;\r\n}", 11, cause, sizeof cause) && strstr(cause, "line 2: expected a key, found '='"));
    CHECK(!sh_dt_parse("{ edit = { ", 11, cause, sizeof cause) && strstr(cause, "a block is not closed"));
    CHECK(!sh_dt_parse("edit = { }", 10, cause, sizeof cause) && strstr(cause, "is not one { ... } decl body"));
    CHECK(!sh_dt_parse("{ } x", 5, cause, sizeof cause) && strstr(cause, "text after the decl's closing brace"));
    /* Semantic equality: fields in any order, list items in order. */
    CHECK(texts_equal("{ a = 1; b { c = 2; } }", 23, "{ b { c = 2; } a = 1 }", 22));
    CHECK(!texts_equal("{ l = { num = 2; item[0] = \"x\"; item[1] = \"y\"; } }", 50,
                             "{ l = { num = 2; item[0] = \"y\"; item[1] = \"x\"; } }", 50));
    CHECK(texts_equal("{ size = 0 0 1; }", 17, "{ size = 0  0\t1; }", 18));
}

/* ------------------------------------------------------------------ the diff */

static void test_diff(void)
{
    static const char STOCK[] =
        "{\r\n\tinherit = \"player/mp\";\r\n\teditorVars {\r\n\t\tplaceable = false;\r\n\t}\r\n\tedit = {\r\n"
        "\t\tmasterWeaponList = {\r\n\t\t\tnum = 2;\r\n\t\t\titem[0] = \"weapon/a\";\r\n\t\t\titem[1] = \"weapon/b\";\r\n\t\t}\r\n"
        "\t\tsyncGroups = {\r\n\t\t\tnum = 3;\r\n\t\t}\r\n\t\tlayers = {\r\n\t\t\tlayer = \"common\";\r\n\t\t\tlayer = \"imp\";\r\n\t\t}\r\n"
        "\t\tsubGraphs = {\r\n\t\t\tsubGraph = {\r\n\t\t\t\tobject = {\r\n\t\t\t\t\tname = \"root\";\r\n\t\t\t\t\tx = 1;\r\n\t\t\t\t}\r\n"
        "\t\t\t}\r\n\t\t\tsubGraph = {\r\n\t\t\t\tobject = {\r\n\t\t\t\t\tname = \"wounded\";\r\n\t\t\t\t}\r\n\t\t\t}\r\n\t\t}\r\n\t}\r\n}";
    static const char COPY[] =
        "{\r\n\tinherit = \"player/mp\";\r\n\tedit = {\r\n\t\thands = \"player/fp_hands.md6\";\r\n"
        "\t\tmasterWeaponList = {\r\n\t\t\tnum = 3;\r\n\t\t\titem[0] = \"weapon/a\";\r\n\t\t\titem[1] = \"weapon/b\";\r\n"
        "\t\t\titem[2] = \"weapon/c\";\r\n\t\t}\r\n"
        "\t\tsyncGroups = {\r\n\t\t\tnum = 3;\r\n\t\t}\r\n\t\tlayers = {\r\n\t\t\tlayer = \"common\";\r\n\t\t\tlayer = \"imp\";\r\n"
        "\t\t\tlayer = \"spider\";\r\n\t\t}\r\n"
        "\t\tsubGraphs = {\r\n\t\t\tsubGraph = {\r\n\t\t\t\tobject = {\r\n\t\t\t\t\tname = \"root\";\r\n\t\t\t\t\tx = 2;\r\n\t\t\t\t}\r\n"
        "\t\t\t}\r\n\t\t\tsubGraph = {\r\n\t\t\t\tobject = {\r\n\t\t\t\t\tname = \"root_old\";\r\n\t\t\t\t}\r\n\t\t\t}\r\n"
        "\t\t\tsubGraph = {\r\n\t\t\t\tobject = {\r\n\t\t\t\t\tname = \"wounded\";\r\n\t\t\t\t}\r\n\t\t\t}\r\n\t\t}\r\n"
        "\t\tdamageGroups = {\r\n\t\t\titem[0] = {\r\n\t\t\t\tdamageScale = 1.5;\r\n\t\t\t}\r\n\t\t\titem[4] = {\r\n"
        "\t\t\t\tdamageScale = 2;\r\n\t\t\t}\r\n\t\t}\r\n\t}\r\n}";
    sh_dt_counts c;
    char cause[300], *e, *text;
    const char *copies[1];
    printf("-- the diff: fields set and removed, list entries, keyed entries, bag entries\n");
    e = sh_dt_diff("generated/decls/entitydef/player/coop.decl", STOCK, strlen(STOCK), COPY, strlen(COPY), &c, cause, sizeof cause);
    CHECK(e != NULL);
    if (!e) { fprintf(stderr, "  %s\n", cause); return; }
    CHECK(c.set == 2 && c.remove == 1 && c.list == 1 && c.keyed == 2 && c.bag == 1 && c.drop == 0);
    if (c.set != 2 || c.keyed != 2) fprintf(stderr, "  %s\n", e);
    CHECK(strstr(e, "{\"op\":\"remove\",\"path\":[\"editorVars\"]}") &&
          strstr(e, "{\"op\":\"set\",\"path\":[\"edit\",\"hands\"],\"entry\":\"hands = \\\"player/fp_hands.md6\\\";\"}") &&
          strstr(e, "{\"op\":\"list\",\"path\":[\"edit\",\"masterWeaponList\"],\"entry\":\"\\\"weapon/c\\\"\"}") &&
          strstr(e, "{\"op\":\"bag\",\"path\":[\"edit\",\"layers\"],\"entry\":\"layer = \\\"spider\\\";\"}") &&
          strstr(e, "\"op\":\"keyed\",\"path\":[\"edit\",\"subGraphs\"],\"word\":\"subGraph\",\"name\":\"root\"") &&
          strstr(e, "\"name\":\"root_old\"") && !strstr(e, "wounded") &&
          strstr(e, "\"op\":\"set\",\"path\":[\"edit\",\"damageGroups\"]") && !strstr(e, "syncGroups"));
    free(e);
    /* Applied to the game's text: the copy, semantically. */
    copies[0] = COPY;
    text = apply_copies("generated/decls/entitydef/player/coop.decl", STOCK, copies, 1, NULL, 0, NULL);
    CHECK(text && texts_equal(text, strlen(text), COPY, strlen(COPY)));
    CHECK(text && strstr(text, "\t\t\tnum = 3;\r\n\t\t\titem[0] = \"weapon/a\";") && strstr(text, "item[4] = {"));
    free(text);
    /* A list the copy reorders is written whole; a copy equal to the game's has no edits. */
    e = sh_dt_diff("x", "{ l = { num = 2; item[0] = \"a\"; item[1] = \"b\"; } }", 50,
                   "{ l = { num = 2; item[0] = \"b\"; item[1] = \"a\"; } }", 50, &c, cause, sizeof cause);
    CHECK(e && c.set == 1 && c.list == 0 && strstr(e, "\"op\":\"set\",\"path\":[\"l\"]"));
    free(e);
    e = sh_dt_diff("x", STOCK, strlen(STOCK), STOCK, strlen(STOCK), &c, cause, sizeof cause);
    CHECK(e && sh_dt_counts_total(&c) == 0 && strstr(e, "\"ops\":[]"));
    free(e);
    /* A copy outside the grammar is refused with the line; the game's text likewise. */
    CHECK(!sh_dt_diff("x", STOCK, strlen(STOCK), "{\n\t= 1;\n}", 9, &c, cause, sizeof cause) && strstr(cause, "line 2:"));
    CHECK(!sh_dt_diff("x", "{ ", 2, STOCK, strlen(STOCK), &c, cause, sizeof cause) && strstr(cause, "the game's text does not parse"));
}

/* ------------------------------------------------------------------ the apply */

static void test_apply(void)
{
    static const char BODY[] =
        "{\n\tinit {\n\t\tmesh \"m\"\n\t}\n\tevents {\n\t\tanim \"md6/a.md6anim\" {\n\t\t\tevent \"ae_x\" {\n\t\t\t\tframe 1\n"
        "\t\t\t}\n\t\t}\n\t}\n\taliases {\n\t}\n}\n";
    static const char B1[] =
        "{\n\tinit {\n\t\tmesh \"m\"\n\t}\n\tevents {\n\t\tanim \"md6/a.md6anim\" {\n\t\t\tevent \"ae_x\" {\n\t\t\t\tframe 1\n"
        "\t\t\t}\n\t\t\tevent \"ae_one\" {\n\t\t\t\tframe 5\n\t\t\t}\n\t\t}\n\t\tanim \"md6/new.md6anim\" {\n\t\t\tevent \"ae_p\" {\n"
        "\t\t\t\tframe 1\n\t\t\t}\n\t\t}\n\t}\n\taliases {\n\t\talias { name \"k/x\" anim \"md6/x.md6anim\" }\n\t}\n}\n";
    static const char B2[] =
        "{\n\tinit {\n\t\tmesh \"m\"\n\t}\n\tevents {\n\t\tanim \"md6/a.md6anim\" {\n\t\t\tevent \"ae_x\" {\n\t\t\t\tframe 1\n"
        "\t\t\t}\n\t\t}\n\t\tanim \"md6/new.md6anim\" {\n\t\t\tevent \"ae_q\" {\n\t\t\t\tframe 2\n\t\t\t}\n\t\t}\n\t}\n"
        "\taliases {\n\t\talias { name \"k/x\" anim \"md6/x.md6anim\" }\n\t}\n}\n";
    static const char P[] = "{\n\tedit = {\n\t\thands = \"stock\";\n\t\tbody = \"stock\";\n\t}\n}\n";
    static const char P1[] = "{\n\tedit = {\n\t\thands = \"k.a/hands\";\n\t\tbody = \"stock\";\n\t}\n}\n";
    static const char P2[] = "{\n\tedit = {\n\t\thands = \"k.b/hands\";\n\t\tbody = \"k.b/body\";\n\t}\n}\n";
    static const char P3[] = "{\n\tedit = {\n\t\thands = \"k.a/hands\";\n\t\tbody = \"stock\";\n\t}\n}\n";
    const char *copies[3];
    char *t1, *t2;
    sh_dt_report rep;
    sh_dt_choice ch;
    printf("-- the apply: identical edits merge, additions union, a clash by row order or by choice\n");
    /* Two bodies: a clip both add merges its rows; the stock clip one edits keeps the game's row;
     * the alias both add is one; either order gives the same text. */
    copies[0] = B1; copies[1] = B2;
    t1 = apply_copies("generated/decls/md6def/player/mp/tp_body_mp.md6.decl", BODY, copies, 2, NULL, 0, &rep);
    copies[0] = B2; copies[1] = B1;
    t2 = apply_copies("generated/decls/md6def/player/mp/tp_body_mp.md6.decl", BODY, copies, 2, NULL, 0, NULL);
    CHECK(t1 && t2 && texts_equal(t1, strlen(t1), t2, strlen(t2)));
    CHECK(t1 && strstr(t1, "ae_p") && strstr(t1, "ae_q") && strstr(t1, "ae_one") && strstr(t1, "ae_x"));
    CHECK(t1 && strstr(strstr(t1, "alias"), "alias") == strstr(t1, "alias") && !strstr(strstr(t1, "alias {") + 1, "alias {"));
    CHECK(rep.clashes == 0 && rep.merged >= 1);
    free(t1);
    free(t2);
    /* A field two sources set to different values: row order, one line naming the slot; the choice. */
    copies[0] = P1; copies[1] = P2; copies[2] = P3;
    t1 = apply_copies("generated/decls/entitydef/player/coop.decl", P, copies, 3, NULL, 0, &rep);
    CHECK(t1 && strstr(t1, "hands = \"k.a/hands\";") && strstr(t1, "body = \"k.b/body\";") && rep.clashes == 1);
    CHECK(strstr(g_lines, "entitydef/player/coop/edit/hands: set by k.a, k.b, k.c; serving k.a (row order; choose with "
                          "sh_mods choose \"entitydef/player/coop/edit/hands\" \"<mod name>\")") != NULL);
    if (!strstr(g_lines, "serving k.a (row order")) fprintf(stderr, "%s", g_lines);
    free(t1);
    ch.slot = "entitydef/player/coop/edit/hands";
    ch.key = "k.b";
    t1 = apply_copies("generated/decls/entitydef/player/coop.decl", P, copies, 3, &ch, 1, &rep);
    CHECK(t1 && strstr(t1, "hands = \"k.b/hands\";") && strstr(g_lines, "serving k.b (the map's choice)"));
    free(t1);
    /* A choice naming a key that does not set it: row order, said so. */
    ch.key = "k.z";
    t1 = apply_copies("generated/decls/entitydef/player/coop.decl", P, copies, 3, &ch, 1, NULL);
    CHECK(t1 && strstr(t1, "hands = \"k.a/hands\";") && strstr(g_lines, "the map chose k.z, which does not set it"));
    free(t1);
    /* Slots of one source's edits, as the Mods tab reads them. */
    {
        char cause[200], *one = sh_dt_diff("generated/decls/entitydef/player/coop.decl", P, strlen(P), P2, strlen(P2), NULL, cause,
                                          sizeof cause), *arr = one ? wrap(one) : NULL;
        CHECK(arr && sh_dt_edits_slots("generated/decls/entitydef/player/coop.decl", arr, strlen(arr), NULL, NULL) == 2);
        CHECK(arr && sh_dt_edits_files(arr, strlen(arr), NULL, NULL) == 1);
        free(one);
        free(arr);
    }
}

/* ------------------------------------------------------------------ the game's texts, the real copies */

static char *stock_text(const char *request, size_t *len)
{
    char sha[SH_MB_HASH_HEX + 1], cause[300];
    unsigned long long size = 0;
    unsigned char *bytes = NULL;
    char *t;
    *len = 0;
    if (sh_mb_stock_identify(request, sha, &size) != SH_MB_STOCK_OK ||
        HO(cause, sh_mb_stock_read(request, sha, &bytes, len, request, HO_P(0))) != SH_MB_STOCK_OK) return NULL;
    t = (char *)malloc(*len + 1);
    if (t) { memcpy(t, bytes, *len); t[*len] = 0; }
    HeapFree(GetProcessHeap(), 0, bytes);
    return t;
}

static char *read_all(const char *path, size_t *len)
{
    FILE *f = NULL;
    char *b;
    long n;
    if (fopen_s(&f, path, "rb") || !f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = (char *)malloc((size_t)n + 1);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    fclose(f);
    if (b) { b[n] = 0; *len = (size_t)n; }
    return b;
}

/* Every mod folder below `root` (two levels) carrying assets/<request>. */
typedef struct found { char path[16][MAX_PATH]; char folder[16][MAX_PATH]; int n; } found;
static void find_copies(const char *root, const char *request, int depth, found *out)
{
    char pattern[MAX_PATH], path[MAX_PATH], *p;
    WIN32_FIND_DATAA fd;
    HANDLE h;
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\assets\\%s", root, request);
    for (p = path; *p; ++p) if (*p == '/') *p = '\\';
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES && out->n < 16) {
        strcpy_s(out->path[out->n], MAX_PATH, path);
        strcpy_s(out->folder[out->n], MAX_PATH, root);
        out->n++;
        return;
    }
    if (depth <= 0) return;
    _snprintf_s(pattern, sizeof pattern, _TRUNCATE, "%s\\*", root);
    h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.' || !_stricmp(fd.cFileName, "assets")) continue;
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", root, fd.cFileName);
        find_copies(path, request, depth - 1, out);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

#define R_CONDUCTOR "generated/decls/entitydef/ai/conductor/coop/snapmap_default.decl"
#define R_BODY      "generated/decls/md6def/player/mp/tp_body_mp.md6.decl"
#define R_COOP      "generated/decls/entitydef/player/coop.decl"
#define R_SPIDER    "generated/decls/aifsmmanager/states/spidermastermind.decl"
#define R_PISTOL    "generated/decls/weapon/weapon/zion/player/sp/pistol.decl"
#define R_HANDS     "generated/decls/animweb/player/fp_hands_mp.decl"

static int clips_of(const char *text, int *aliases)
{
    sh_dt *t = sh_dt_parse(text, strlen(text), NULL, 0);
    sh_dt_node *ev = t ? sh_dt_at(sh_dt_root(t), "events") : NULL, *al = t ? sh_dt_at(sh_dt_root(t), "aliases") : NULL;
    int i, c = 0;
    for (i = 0; ev && i < ev->nkids; ++i) c += ev->kids[i]->block && ev->kids[i]->name && ev->kids[i]->key_n == 4 && !strncmp(ev->kids[i]->key, "anim", 4);
    *aliases = al ? al->nkids : 0;
    sh_dt_free(t);
    return c;
}

static void test_scripted_enemy_route(void)
{
    static const char modded[] = "{ edit = { subGraphs = { subGraph = { object = { object = { name = \"fsm_behaviors\"; } } "
        "nodes = { node = { object = { object = { name = \"behaviors_default\"; } } } } links = { behaviors_default = { "
        "link = { object = { object = { name = \"other_mod_route\"; orderIndex = 73; } } } } } } } } }";
    size_t len;
    char *out = sh_dt_scripted_enemy_route(0, modded, sizeof modded - 1, &len);
    CHECK(out && strstr(out, "\"other_mod_route\"") && strstr(out, "orderIndex = 74;"));
    CHECK(out && strstr(out, "childFSMName = \"behavior_shared\";") && strstr(out, "layer = \"common\";"));
    CHECK(out && strstr(out, "\"idAICondition_Shared_HasTempMemoryKey\"") && strstr(out, "keyName = \"smp_scripted_combat\";") &&
          strstr(out, "keyValue = 1;") && strstr(out, "acceptGreaterThan = false;"));
    CHECK(out && !sh_dt_scripted_enemy_route(0, out, len, NULL));
    CHECK(!sh_dt_scripted_enemy_route(0, "{}", 2, NULL));
    free(out);
    {
        static const char alert[] = "{ edit = { subGraphs = { subGraph = { object = { object = { name = \"FSM_alertCycle\"; } } "
            "nodes = { node = { object = { object = { name = \"behaviors\"; } } } node = { object = { object = { name = \"ac_default\"; } } } } "
            "links = { behaviors = { link = { object = { object = { name = \"authored_order\"; orderIndex = 74; } } } } } } } } }";
        out = sh_dt_scripted_enemy_route(1, alert, sizeof alert - 1, &len);
        CHECK(out && strstr(out, "\"authored_order\"") && strstr(out, "orderIndex = 75;"));
        CHECK(out && strstr(out, "endNode = \"ac_default\";") && strstr(out, "startNode = \"behaviors\";"));
        CHECK(out && strstr(out, "\"Shared_ExecutingScript\"") && strstr(out, "keyName = \"smp_scripted_combat\";"));
        CHECK(out && !sh_dt_scripted_enemy_route(1, out, len, NULL));
        CHECK(!sh_dt_scripted_enemy_route(1, modded, sizeof modded - 1, NULL));
        free(out);
    }
    {
        static const char combat[] = "{ edit = { subGraphs = { subGraph = { object = { object = { name = \"behaviors_combat\"; } } "
            "nodes = { node = { object = { object = { name = \"combat_default\"; } } } } "
            "links = { combat_default = { link = { object = { object = { name = \"combat_last\"; orderIndex = 17; } } } } } } } } }";
        out = sh_dt_scripted_enemy_route(2, combat, sizeof combat - 1, &len);
        CHECK(out && strstr(out, "\"combat_last\"") && strstr(out, "orderIndex = 18;"));
        CHECK(out && strstr(out, "name = \"smp_scripted_combat\";") && strstr(out, "className = \"idShared_IdleStage\";"));
        CHECK(out && strstr(out, "endNode = \"smp_scripted_combat\";") && strstr(out, "keyName = \"smp_scripted_combat\";"));
        CHECK(out && !sh_dt_scripted_enemy_route(2, out, len, NULL));
        CHECK(!sh_dt_scripted_enemy_route(2, modded, sizeof modded - 1, NULL));
        free(out);
    }
}

static void test_enemy_wake_from_game(void)
{
    size_t len = 0, changed_len = 0, n;
    char *stock = stock_text("generated/decls/aifsmmanager/states/alertcycle.decl", &len);
    char *out = stock ? sh_dt_scripted_enemy_route(1, stock, len, &changed_len) : NULL;
    sh_dt *tree = out ? sh_dt_parse(out, changed_len, NULL, 0) : NULL;
    sh_dt_node *graph, *from, *wake;
    CHECK(out && !sh_dt_scripted_enemy_route(1, out, changed_len, NULL));
    if (tree && dt_named_member(sh_dt_at(tree->root, "edit/subGraphs"), "subGraph", "FSM_alertCycle", &graph) && graph &&
        (from = sh_dt_at(graph, "links/behaviors")) && dt_named_member(from, "link", "smp_reclaim_scripted_body", &wake) && wake) {
        char *original;
        CHECK(wake == from->kids[from->nkids - 1]);
        CHECK(strstr(out, "\"Shared_ExecutingScript\";") && strstr(out, "keyName = \"smp_scripted_combat\";"));
        CHECK(strstr(out, "keyValue = 1;") && strstr(out, "acceptGreaterThan = false;"));
        CHECK(strstr(out, "orderIndex = 16;"));
        {
            sh_dt_node *move, *type, *guard;
            if (dt_named_member(sh_dt_at(graph, "links/ac_default"), "link", "ac_default_To_force_move_to_entity", &move) &&
                move && (type = sh_dt_at(move, "object/object/transitionType")) && type->nkids == 2) {
                guard = sh_dt_at(type, "object/requiredConditions");
                CHECK(guard && guard->list && guard->nkids == 2 && !guard->num_delta);
                if (guard && guard->nkids == 2) {
                    sh_dt_node *condition = sh_dt_at(guard->kids[1], "object");
                    sh_dt_node *invert = condition ? sh_dt_child(condition, "invertLogic") : NULL;
                    sh_dt_node *key = condition ? sh_dt_child(condition, "keyName") : NULL;
                    CHECK(invert && invert->val && dt_val_eq(invert->val, invert->val_n, "true", 4));
                    static const char marker[] = "\"smp_scripted_combat\"";
                    CHECK(key && key->val && dt_val_eq(key->val, key->val_n, marker, sizeof marker - 1));
                }
                sh_dt_remove_child(type, 1);
            } else CHECK(0);
        }
        sh_dt_remove_child(from, from->nkids - 1);
        original = sh_dt_text(tree, &n);
        CHECK(original && same_tokens(stock, len, original, n));
        free(original);
    } else CHECK(0);
    sh_dt_free(tree);
    free(out);
    free(stock);
}

static void test_enemy_fallback_from_game(void)
{
    size_t len = 0, changed_len = 0;
    char *stock = stock_text("generated/decls/aifsmmanager/states/behaviors.decl", &len);
    char *out = stock ? sh_dt_scripted_enemy_route(0, stock, len, &changed_len) : NULL;
    sh_dt *tree = out ? sh_dt_parse(out, changed_len, NULL, 0) : NULL;
    sh_dt_node *graph = NULL, *combat = NULL;
    CHECK(out && strstr(out, "orderIndex = 19;") && strstr(out, "smp_enter_scripted_behaviors"));
    CHECK(out && !sh_dt_scripted_enemy_route(0, out, changed_len, NULL));
    if (tree && dt_named_member(sh_dt_at(tree->root, "edit/subGraphs"), "subGraph", "fsm_behaviors", &graph) && graph) {
        sh_dt_node *nodes = sh_dt_child(graph, "nodes"), *links = sh_dt_child(graph, "links");
        sh_dt_node *from = sh_dt_child(links, "behaviors_default");
        char *original;
        size_t n;
        /* Removing the new guarded route must recover every effective stock field and transition. */
        sh_dt_remove_child(nodes, nodes->nkids - 1);
        sh_dt_remove_child(from, from->nkids - 1);
        sh_dt_remove_child(links, links->nkids - 1);
        original = sh_dt_text(tree, &n);
        CHECK(original && texts_equal(stock, len, original, n));
        free(original);
    } else CHECK(0);
    sh_dt_free(tree);
    free(out);
    free(stock);
    stock = stock_text("generated/decls/aifsmmanager/states/behaviors_combat.decl", &len);
    tree = stock ? sh_dt_parse(stock, len, NULL, 0) : NULL;
    if (tree && dt_named_member(sh_dt_at(tree->root, "edit/subGraphs"), "subGraph", "behaviors_combat", &combat) && combat) {
        sh_dt_node *nodes = sh_dt_child(combat, "nodes");
        int i, j, active = 0;
        for (i = 0; i < nodes->nkids; i++) {
            sh_dt_node *node = nodes->kids[i], *layers = sh_dt_child(node, "layers");
            for (j = 0; layers && j < layers->nkids; j++) {
                sh_dt_node *layer = layers->kids[j], *type;
                if (!layer->val || !dt_ieq(layer->val, layer->val_n, "\"common\"", 8)) continue;
                type = sh_dt_child(sh_dt_at(node, "object/object/stateType"), "className");
                CHECK(type && dt_ieq(type->val, type->val_n, "\"idAIState\"", 11));
                active++;
            }
        }
        CHECK(active == 1);
    } else CHECK(0);
    sh_dt_free(tree);
    out = stock ? sh_dt_scripted_enemy_route(2, stock, len, &changed_len) : NULL;
    tree = out ? sh_dt_parse(out, changed_len, NULL, 0) : NULL;
    CHECK(out && strstr(out, "orderIndex = 18;") && strstr(out, "smp_hold_scripted_combat"));
    CHECK(out && !sh_dt_scripted_enemy_route(2, out, changed_len, NULL));
    if (tree && dt_named_member(sh_dt_at(tree->root, "edit/subGraphs"), "subGraph", "behaviors_combat", &combat) && combat) {
        sh_dt_node *nodes = sh_dt_child(combat, "nodes"), *links = sh_dt_child(combat, "links");
        sh_dt_node *from = sh_dt_child(links, "combat_default");
        char *original;
        size_t n;
        sh_dt_remove_child(nodes, nodes->nkids - 1);
        sh_dt_remove_child(from, from->nkids - 1);
        sh_dt_remove_child(links, links->nkids - 1);
        original = sh_dt_text(tree, &n);
        CHECK(original && texts_equal(stock, len, original, n));
        free(original);
    } else CHECK(0);
    sh_dt_free(tree);
    free(out);
    free(stock);
}

static void test_real(const char *const *mods, int nmods)
{
    static const char *const requests[] = { R_CONDUCTOR, R_BODY, R_COOP, R_SPIDER, R_PISTOL, R_HANDS };
    int r, m, k, copies_seen = 0;
    printf("-- the game's texts of the files mods edit, and the real edited copies\n");
    test_enemy_fallback_from_game();
    test_enemy_wake_from_game();
    for (r = 0; r < (int)(sizeof requests / sizeof requests[0]); ++r) {
        size_t sl = 0;
        char *stock = stock_text(requests[r], &sl);
        found f;
        CHECK(stock != NULL);
        if (!stock) { fprintf(stderr, "  %s: not readable from the install\n", requests[r]); continue; }
        CHECK(round_trips(stock));
        printf("   %s: %zu bytes, parses and round-trips token for token\n", requests[r], sl);
        memset(&f, 0, sizeof f);
        for (m = 0; m < nmods; ++m) find_copies(mods[m], requests[r], 2, &f);
        for (k = 0; k < f.n; ++k) {
            size_t cl = 0;
            char *copy = read_all(f.path[k], &cl), cause[300], *e, *applied;
            const char *one[1];
            sh_dt_counts c;
            if (!copy) continue;
            if (cl == sl && !memcmp(copy, stock, sl)) { free(copy); continue; }   /* a surface, not an edit */
            e = sh_dt_diff(requests[r], stock, sl, copy, cl, &c, cause, sizeof cause);
            CHECK(e != NULL);
            if (!e) { fprintf(stderr, "  %s: %s\n", f.path[k], cause); free(copy); continue; }
            copies_seen++;
            printf("   copy in %s: %d set, %d removed, %d list, %d keyed, %d bag, %d dropped\n", f.folder[k], c.set, c.remove, c.list,
                   c.keyed, c.bag, c.drop);
            if (!strcmp(requests[r], R_COOP))   /* bare-hands: field sets, removed blocks, the added damageGroups block */
                CHECK(c.set >= 4 && c.remove >= 6 && c.list == 0 && c.bag == 0 && strstr(e, "\"path\":[\"edit\",\"damageGroups\"]") &&
                      strstr(e, "\"op\":\"remove\",\"path\":[\"edit\",\"masterWeaponList\"]"));
            if (!strcmp(requests[r], R_BODY))   /* a pack's body: only additions */
                CHECK(c.set == 0 && c.remove == 0 && c.drop == 0 && c.bag > 0);
            if (!strcmp(requests[r], R_CONDUCTOR))   /* a boss pack's conductor: items added */
                CHECK(c.list > 0 && c.set == 0 && c.remove == 0 && c.keyed == 0 && c.bag == 0 && c.drop == 0);
            if (!strcmp(requests[r], R_SPIDER))   /* the root graph takes the stock name, the stock graph renamed */
                CHECK(c.keyed == 2 && sh_dt_counts_total(&c) == 2 && strstr(e, "\"name\":\"spiderMastermind\"") &&
                      strstr(e, "\"name\":\"spiderMastermind_attacks\""));
            one[0] = copy;
            applied = apply_copies(requests[r], stock, one, 1, NULL, 0, NULL);
            CHECK(applied && texts_equal(applied, strlen(applied), copy, cl));
            free(applied);
            free(e);
            free(copy);
        }
        if (!strcmp(requests[r], R_BODY) && f.n > 1) {
            /* Every pack's body merged per clip, in both orders: one text. */
            const char *texts[16], *rev[16];
            size_t lens[16];
            char *a, *b;
            int n = 0, i, aliases = 0, clips;
            for (k = 0; k < f.n; ++k) { char *t = read_all(f.path[k], &lens[n]); if (t) texts[n++] = t; }
            for (i = 0; i < n; ++i) rev[i] = texts[n - 1 - i];
            a = apply_copies(R_BODY, stock, texts, n, NULL, 0, NULL);
            b = apply_copies(R_BODY, stock, rev, n, NULL, 0, NULL);
            CHECK(a && b && texts_equal(a, strlen(a), b, strlen(b)));
            clips = a ? clips_of(a, &aliases) : 0;
            printf("   %d bodies merged in both orders: %d clips, %d alias%s, %zu bytes\n", n, clips, aliases,
                   aliases == 1 ? "" : "es", a ? strlen(a) : 0);
            for (i = 0; i < n; ++i) free((void *)texts[i]);
            free(a);
            free(b);
        }
        free(stock);
    }
    printf("   %d real edited copies diffed and applied\n", copies_seen);
}

/* ------------------------------------------------------------------ Automatic support and whole-map edits */

#define SC_REQ "generated/decls/entitydef/ai/conductor/coop/snapmap_default.decl"
static const char sc_stock[] =
    "{\n\tinherit = \"ai/base/conductor\";\n\tedit = {\n\t\tstartingInventory = \"weapon/player/pistol\";\n"
    "\t\tspeed = 10;\n\t\taiTypeList = {\n\t\t\tnum = 1;\n"
    "\t\t\titem[0] = {\n\t\t\t\taiType = \"1\";\n\t\t\t\tentityDef = \"ai/demon/imp\";\n\t\t\t}\n\t\t}\n\t}\n}\n";

/* The element of one edited copy, classified for the mod "mods/kscope00/" under `root`. */
static char *sc_element(const char *copy, const char *root, sh_dt_scope *sc)
{
    char cause[300], *one = sh_dt_diff(SC_REQ, sc_stock, strlen(sc_stock), copy, strlen(copy), NULL, cause, sizeof cause), *out;
    if (!one) { fprintf(stderr, "  diff: %s\n", cause); return NULL; }
    out = sh_dt_classify(one, strlen(one), sc_stock, strlen(sc_stock), "mods/kscope00/", root, sc);
    free(one);
    return out;
}

/* The same against another stock text. */
static char *sc_element_from(const char *stock, const char *copy, const char *root, sh_dt_scope *sc)
{
    char cause[300], *one = sh_dt_diff(SC_REQ, stock, strlen(stock), copy, strlen(copy), NULL, cause, sizeof cause), *out;
    if (!one) { fprintf(stderr, "  diff: %s\n", cause); return NULL; }
    out = sh_dt_classify(one, strlen(one), stock, strlen(stock), "mods/kscope00/", root, sc);
    free(one);
    return out;
}

static void test_scope(void)
{
    /* an addition naming the mod's own entityDef: support */
    static const char own[] =
        "{\n\tinherit = \"ai/base/conductor\";\n\tedit = {\n\t\tstartingInventory = \"weapon/player/pistol\";\n"
        "\t\tspeed = 10;\n\t\taiTypeList = {\n\t\t\tnum = 2;\n"
        "\t\t\titem[0] = {\n\t\t\t\taiType = \"1\";\n\t\t\t\tentityDef = \"ai/demon/imp\";\n\t\t\t}\n"
        "\t\t\titem[1] = {\n\t\t\t\taiType = \"524288\";\n\t\t\t\tentityDef = \"mods/kscope00/tyrant\";\n\t\t\t}\n\t\t}\n\t}\n}\n";
    /* a changed value, a removed field, an addition naming DOOM's, a new field naming nothing */
    static const char rule[] =
        "{\n\tinherit = \"ai/base/conductor\";\n\tedit = {\n\t\tspeed = 20;\n\t\taiTypeList = {\n\t\t\tnum = 2;\n"
        "\t\t\titem[0] = {\n\t\t\t\taiType = \"1\";\n\t\t\t\tentityDef = \"ai/demon/imp\";\n\t\t\t}\n"
        "\t\t\titem[1] = {\n\t\t\t\taiType = \"2\";\n\t\t\t\tentityDef = \"ai/demon/baron\";\n\t\t\t}\n\t\t}\n"
        "\t\tgravity = 3;\n\t}\n}\n";
    /* an addition naming the mod's own and DOOM's at once */
    static const char mixed[] =
        "{\n\tinherit = \"ai/base/conductor\";\n\tedit = {\n\t\tstartingInventory = \"weapon/player/pistol\";\n"
        "\t\tspeed = 10;\n\t\taiTypeList = {\n\t\t\tnum = 2;\n"
        "\t\t\titem[0] = {\n\t\t\t\taiType = \"1\";\n\t\t\t\tentityDef = \"ai/demon/imp\";\n\t\t\t}\n"
        "\t\t\titem[1] = {\n\t\t\t\tentityDef = \"mods/kscope00/tyrant\";\n\t\t\t\tdeclName = \"ai/demon/baron\";\n\t\t\t}\n"
        "\t\t}\n\t}\n}\n";
    sh_dt_scope sc;
    char *e;
    printf("-- declarations follow the mod's support or whole-map selection\n");
    e = sc_element(own, "support", &sc);
    CHECK(e && sc.support >= 1 && sc.rule == 0 && !sc.edits);
    CHECK(e && strstr(e, "\"rule\":\"support\"") && !strstr(e, "\"rule\":1"));
    free(e);
    sh_dt_scope_free(&sc);
    e = sc_element(rule, "map", &sc);
    CHECK(e && sc.support == 0 && sc.rule >= 4);
    CHECK(sc.edits && strstr(sc.edits, "speed changed") && strstr(sc.edits, "startingInventory removed"));
    CHECK(sc.edits && strstr(sc.edits, "added (names DOOM's ai/demon/baron)") && strstr(sc.edits, "gravity set (DOOM's decl leaves it at its default)"));
    if (sc.edits) printf("   rule edits: %s\n", sc.edits);
    free(e);
    sh_dt_scope_free(&sc);
    e = sc_element(mixed, "map", &sc);
    CHECK(e && sc.support == 0 && sc.rule >= 1 && sc.edits && strstr(sc.edits, "names DOOM's ai/demon/baron"));
    free(e);
    sh_dt_scope_free(&sc);
    /* An added list entry that spells no name (a conductor row of the mod's aiType mask, as the Eternal and Dark
     * Ages demon mods add to globalAIMods) registers the mod's objects: support. */
    {
        static const char mask_stock[] =
            "{\n\tinherit = \"ai/base/conductor\";\n\tedit = {\n\t\tglobalAIMods = {\n\t\t\tnum = 1;\n"
            "\t\t\titem[0] = {\n\t\t\t\taiType = \"SPAWN_AI_TYPE_IMP\";\n\t\t\t}\n\t\t}\n\t}\n}\n";
        static const char mask_mod[] =
            "{\n\tinherit = \"ai/base/conductor\";\n\tedit = {\n\t\tglobalAIMods = {\n\t\t\tnum = 2;\n"
            "\t\t\titem[0] = {\n\t\t\t\taiType = \"SPAWN_AI_TYPE_IMP\";\n\t\t\t}\n"
            "\t\t\titem[1] = {\n\t\t\t\thealthMod = 1;\n\t\t\t\tdamageMod = 1;\n\t\t\t\taiType = \"524288\";\n\t\t\t}\n"
            "\t\t}\n\t}\n}\n";
        char *el = sc_element_from(mask_stock, mask_mod, "support", &sc);
        CHECK(el && sc.support >= 1 && sc.rule == 0 && !sc.edits);
        if (sc.edits) printf("   unexpected rule edits: %s\n", sc.edits);
        free(el);
        sh_dt_scope_free(&sc);
    }
    /* Even a new entry is gated when the mod has nothing to place. */
    e = sc_element(own, "map", &sc);
    CHECK(e && sc.support == 0 && sc.rule >= 1 && strstr(e, "\"rule\":1"));
    free(e);
    sh_dt_scope_free(&sc);
    /* an element already classified is classified again, never twice marked */
    {
        char *once = sc_element(rule, "map", &sc), *twice;
        sh_dt_scope sc2;
        sh_dt_scope_free(&sc);
        twice = once ? sh_dt_classify(once, strlen(once), sc_stock, strlen(sc_stock), "mods/kscope00/", "map", &sc2) : NULL;
        CHECK(once && twice && !strcmp(once, twice));
        sh_dt_scope_free(&sc2);
        free(once);
        free(twice);
    }
    CHECK(sh_dt_rules_has("map\n", "MAP") &&
          !sh_dt_rules_has("map\n", "ma") && !sh_dt_rules_has("", "map") &&
          !sh_dt_rules_has(NULL, "map"));
}

/* At apply: support always, rule operations only for the rules the map turns on, and nothing of an element derived
 * from another text of the game's file. */
static void test_scope_apply(void)
{
    static const char copy[] =
        "{\n\tinherit = \"ai/base/conductor\";\n\tedit = {\n\t\tstartingInventory = \"weapon/player/pistol\";\n"
        "\t\tspeed = 99;\n\t\taiTypeList = {\n\t\t\tnum = 2;\n"
        "\t\t\titem[0] = {\n\t\t\t\taiType = \"1\";\n\t\t\t\tentityDef = \"ai/demon/imp\";\n\t\t\t}\n"
        "\t\t\titem[1] = {\n\t\t\t\taiType = \"524288\";\n\t\t\t\tentityDef = \"mods/kscope00/tyrant\";\n\t\t\t}\n\t\t}\n\t}\n}\n";
    sh_dt_scope sc;
    sh_dt_source src;
    sh_dt_report rep;
    sh_dt *t;
    char *e = sc_element(copy, "map", &sc), *arr = NULL, *text;
    size_t el = e ? strlen(e) : 0;
    printf("-- whole-map edits wait for selection\n");
    sh_dt_scope_free(&sc);
    if (!e) { CHECK(0); return; }
    arr = (char *)malloc(el + 3);
    if (!arr) { free(e); CHECK(0); return; }
    arr[0] = '[';
    memcpy(arr + 1, e, el);
    arr[el + 1] = ']';
    arr[el + 2] = 0;
    memset(&src, 0, sizeof src);
    src.key = "kscope00";
    src.who = "kscope00@test";
    src.edits = arr;
    src.edits_len = strlen(arr);
    src.rule_filter = 1;
    src.rules = "";
    memset(&rep, 0, sizeof rep);
    t = sh_dt_apply(SC_REQ, sc_stock, strlen(sc_stock), &src, 1, NULL, 0, &rep);
    text = t ? sh_dt_text(t, NULL) : NULL;
    CHECK(!t && !text);   /* no active operations, use the unchanged game file */
    CHECK(rep.held >= 1 && rep.stale == 0);
    free(text);
    sh_dt_free(t);
    src.rules = "map\n";
    memset(&rep, 0, sizeof rep);
    t = sh_dt_apply(SC_REQ, sc_stock, strlen(sc_stock), &src, 1, NULL, 0, &rep);
    text = t ? sh_dt_text(t, NULL) : NULL;
    CHECK(text && strstr(text, "mods/kscope00/tyrant") && strstr(text, "speed = 99"));
    CHECK(rep.held == 0);
    free(text);
    sh_dt_free(t);
    /* an editor tweak or an unclassified element: every operation */
    src.rule_filter = 0;
    src.rules = NULL;
    memset(&rep, 0, sizeof rep);
    t = sh_dt_apply(SC_REQ, sc_stock, strlen(sc_stock), &src, 1, NULL, 0, &rep);
    text = t ? sh_dt_text(t, NULL) : NULL;
    CHECK(text && strstr(text, "speed = 99"));
    free(text);
    sh_dt_free(t);
    /* the game's file changed since the mod was built: none of the element applies, and a line says which file */
    {
        static const char moved[] =
            "{\n\tinherit = \"ai/base/conductor\";\n\tedit = {\n\t\tstartingInventory = \"weapon/player/pistol\";\n"
            "\t\tspeed = 11;\n\t\taiTypeList = {\n\t\t\tnum = 1;\n"
            "\t\t\titem[0] = {\n\t\t\t\taiType = \"1\";\n\t\t\t\tentityDef = \"ai/demon/imp\";\n\t\t\t}\n\t\t}\n\t}\n}\n";
        memset(&rep, 0, sizeof rep);
        rep.line = line_cb;
        g_lines[0] = 0;
        t = sh_dt_apply(SC_REQ, moved, strlen(moved), &src, 1, NULL, 0, &rep);
        text = t ? sh_dt_text(t, NULL) : NULL;
        CHECK(rep.stale == 1 && rep.applied == 0);
        CHECK(!text || (!strstr(text, "mods/kscope00/tyrant") && strstr(text, "speed = 11")));
        CHECK(strstr(g_lines, "were made from another version of DOOM's") && strstr(g_lines, "ai/conductor/coop/snapmap_default"));
        if (!strstr(g_lines, "another version")) fprintf(stderr, "  lines: %s\n", g_lines);
        free(text);
        sh_dt_free(t);
    }
    /* sh_dt_edits_slots_rules: rule-scope slots stay out when their rule is off and surface when it is on. */
    {
        int n_off = sh_dt_edits_slots_rules(SC_REQ, arr, strlen(arr), "", NULL, NULL);
        int n_on = sh_dt_edits_slots_rules(SC_REQ, arr, strlen(arr), "map\n", NULL, NULL);
        CHECK(n_off == 0 && n_on > 0);
    }
    free(arr);
    free(e);
}

/* Two independent copies can both use the next free outgoing priority. */
static void test_fsm_priorities(void)
{
#define EDGE(name_, order_) "link = { object = { object = { name = \"" name_ "\"; " order_ " } } } "
#define GRAPH(extra_) "{ edit = { subGraphs = { subGraph = { object = { object = { name = \"fsm\"; } } " \
    "links = { root = { " EDGE("second", "orderIndex = 1;") EDGE("first", "") extra_ \
    "} other = { " EDGE("other", "") "} } } } } }"
    const char *stock = GRAPH("");
    const char *copies[] = { GRAPH(EDGE("a", "orderIndex = 2;") EDGE("b", "orderIndex = 3;")),
                             GRAPH(EDGE("c", "orderIndex = 2;")), GRAPH(EDGE("d", "orderIndex = 2;")) };
    const char *want = GRAPH(EDGE("a", "orderIndex = 2;") EDGE("b", "orderIndex = 5;")
                             EDGE("c", "orderIndex = 3;") EDGE("d", "orderIndex = 4;"));
    sh_dt_report report;
    char *out = apply_copies("generated/decls/aifsmmanager/states/behaviors.decl", stock, copies, 3, NULL, 0, &report);
    CHECK(!report.clashes && !report.skipped);
    CHECK(out && texts_equal(out, strlen(out), want, strlen(want)));
    free(out);
    out = apply_copies("generated/decls/entitydef/control.decl", stock, copies, 3, NULL, 0, NULL);
    CHECK(out && !strstr(out, "orderIndex = 4;"));
    free(out);
#undef GRAPH
#undef EDGE
}

int main(int argc, char **argv)
{
    const char *doom = NULL, *mods[8];
    int nmods = 0, i;
    for (i = 1; i < argc; ++i) {
        if (!strncmp(argv[i], "doom=", 5) && argv[i][5]) doom = argv[i] + 5;
        else if (!strncmp(argv[i], "mods=", 5) && argv[i][5] && nmods < 8) mods[nmods++] = argv[i] + 5;
    }
    {
        char env[MAX_PATH];
        static char extra[MAX_PATH];
        if (GetEnvironmentVariableA("SNAPMAP_EDITS_ROOT", env, sizeof env) && nmods < 8) {
            strcpy_s(extra, sizeof extra, env);
            mods[nmods++] = extra;
        }
    }
    printf("decltree_test\n");
    test_grammar();
    test_fsm_priorities();
    test_diff();
    test_apply();
    test_scripted_enemy_route();
    test_scope();
    test_scope_apply();
    if (doom) {
        sh_modstock_set_install(doom);
        sh_modstock_register();
        test_real(mods, nmods);
    } else printf("-- the game's texts: no install given (doom=<root>); skipped\n");
    printf("%s -- %d checks, %d failed\n", g_failed ? "FAILED" : "ok", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
