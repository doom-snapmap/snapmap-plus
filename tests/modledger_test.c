/* modledger_test.c -- the served-bytes ledger (modledger.c) and the refresh decision it feeds, including the
 * anim refresh kinds against a fixture mods tree served by modserve.c. */
#define WIN32_LEAN_AND_MEAN
#include "cache_paths.h"
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/backend/modauthor.h"
#include "../src/backend/modbundle.h"
#include "../src/backend/modledger.h"
#include "../src/backend/modserve.h"

static int g_failed, g_checks;
#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)

void backend_log(const char *line) { (void)line; }
int modserve_activate_bundles(const char *const *bundle_hashes, int n) { (void)bundle_hashes; (void)n; return 0; }

#define SHA_A "aaaaaaaaaaaaaaaa11111111111111111111111111111111111111111111111111"
#define SHA_B "bbbbbbbbbbbbbbbb22222222222222222222222222222222222222222222222222"
#define BUNDLE_1 "1111111111111111111111111111111111111111111111111111111111111111"
#define BUNDLE_2 "2222222222222222222222222222222222222222222222222222222222222222"

/* ------------------------------------------------------------------ identities */

static void test_identity(void)
{
    sh_modledger_ident a, b, c;
    printf("-- ledger: identities\n");
    CHECK(sh_modledger_ident_of(BUNDLE_1, SHA_A, NULL, 100, &a) && a.kind == SH_MODLEDGER_ID_SHA);
    CHECK(a.file == 0xaaaaaaaaaaaaaaaaull && a.bundle == 0x1111111111111111ull && a.length == 100);
    /* The same file from another build is the same bytes; a stock pointer's size may read 0. */
    CHECK(sh_modledger_ident_of(BUNDLE_2, SHA_A, NULL, 0, &b) && sh_modledger_same(&a, &b));
    CHECK(sh_modledger_ident_of(BUNDLE_1, SHA_B, NULL, 100, &c) && !sh_modledger_same(&a, &c));
    /* No recorded hash: the bytes. */
    CHECK(sh_modledger_ident_of(BUNDLE_1, NULL, (const unsigned char *)"abc", 3, &b) && b.kind == SH_MODLEDGER_ID_FNV);
    CHECK(sh_modledger_ident_of(BUNDLE_2, NULL, (const unsigned char *)"abc", 3, &c) && sh_modledger_same(&b, &c));
    CHECK(sh_modledger_ident_of(BUNDLE_1, NULL, (const unsigned char *)"abd", 3, &c) && !sh_modledger_same(&b, &c));
    CHECK(sh_modledger_ident_of(BUNDLE_1, NULL, (const unsigned char *)"abcd", 3, &c) && sh_modledger_same(&b, &c));
    CHECK(!sh_modledger_same(&a, &b));                /* a hash and bytes never compare */
    /* A malformed hash falls back to the bytes; neither: no identity. */
    CHECK(sh_modledger_ident_of(BUNDLE_1, "zz", (const unsigned char *)"abc", 3, &c) && c.kind == SH_MODLEDGER_ID_FNV);
    CHECK(!sh_modledger_ident_of(BUNDLE_1, NULL, NULL, 10, &c) && c.kind == SH_MODLEDGER_ID_NONE);
    CHECK(!sh_modledger_same(&c, &c));
}

/* ------------------------------------------------------------------ records */

static void test_records(void)
{
    sh_modledger_ident a, b;
    sh_modledger_rec r;
    sh_modledger_stats st;
    int obj = 0;
    printf("-- ledger: records, updates and binding\n");
    sh_modledger_reset();
    CHECK(!sh_modledger_find("cooked/anim/md6/mods/k/x.bmd6anim", &r));
    (void)sh_modledger_ident_of(BUNDLE_1, SHA_A, NULL, 100, &a);
    (void)sh_modledger_ident_of(BUNDLE_2, SHA_B, NULL, 120, &b);
    CHECK(sh_modledger_record("cooked/anim/md6/mods/k/x.bmd6anim", &a) == 1);
    CHECK(sh_modledger_find("COOKED\\anim\\md6\\mods\\K\\x.bmd6anim", &r) && sh_modledger_same(&r.id, &a) && r.serves == 1);
    CHECK(r.obj == NULL);
    CHECK(sh_modledger_record("cooked/anim/md6/mods/k/x.bmd6anim", &b) == 1);
    CHECK(sh_modledger_find("cooked/anim/md6/mods/k/x.bmd6anim", &r) && sh_modledger_same(&r.id, &b) && r.serves == 2);
    CHECK(r.id.bundle == 0x2222222222222222ull && r.seq == 2);
    CHECK(sh_modledger_bind("cooked/anim/md6/mods/k/x.bmd6anim", &obj) == 1);
    CHECK(sh_modledger_find("cooked/anim/md6/mods/k/x.bmd6anim", &r) && r.obj == &obj && r.serves == 2);
    CHECK(!sh_modledger_bind("cooked/anim/md6/mods/k/y.bmd6anim", &obj));
    CHECK(sh_modledger_record("generated/decls/entitydef/mods/k/y.decl", &a) == 1);
    CHECK(sh_modledger_record(NULL, &a) == 0 && sh_modledger_record("", &a) == 0);
    sh_modledger_get_stats(&st);
    CHECK(st.records == 2 && st.serves == 3 && st.overflow == 0 && st.complete && st.cap == SH_MODLEDGER_SLOTS / 2);
    sh_modledger_set_complete(0);
    CHECK(!sh_modledger_complete());
    sh_modledger_set_complete(1);
    CHECK(sh_modledger_complete());
}

static int g_each;
static void count_each(void *context, const sh_modledger_rec *rec) { (void)context; if (rec->request) g_each++; }

/* Generate distinct paths with a fixed stride for the growth and concurrency tests. */
#define NAME_LEN 48
static char *make_names(unsigned n, const char *fmt)
{
    char *names = (char *)malloc((size_t)n * NAME_LEN);
    unsigned i;
    if (!names) { fprintf(stderr, "out of memory\n"); exit(1); }
    for (i = 0; i < n; ++i) _snprintf_s(names + (size_t)i * NAME_LEN, NAME_LEN, _TRUNCATE, fmt, i);
    return names;
}

static void name_ident(const char *name, sh_modledger_ident *out)
{
    (void)sh_modledger_ident_of(BUNDLE_1, NULL, (const unsigned char *)name, strlen(name), out);
}

/* No fixed bound: past level 0's half (16384 paths) the next level takes new paths, and every earlier record
 * stays in place. */
#define GROW_N 100000u
static void test_growth(void)
{
    char *names = make_names(GROW_N, "generated/image/mods/k/%06u.bimage");
    sh_modledger_ident a, b;
    sh_modledger_stats st;
    sh_modledger_rec r, first;
    unsigned i, ok = 0, all = 1;
    printf("-- ledger: grows past level 0\n");
    sh_modledger_reset();
    for (i = 0; i < GROW_N; ++i) {
        name_ident(names + (size_t)i * NAME_LEN, &a);
        ok += (unsigned)sh_modledger_record(names + (size_t)i * NAME_LEN, &a);
        if (i + 1 == SH_MODLEDGER_SLOTS / 2) {
            /* Level 0 is half full: still one level, and the first path as published. */
            sh_modledger_get_stats(&st);
            CHECK(st.records == SH_MODLEDGER_SLOTS / 2 && st.cap == SH_MODLEDGER_SLOTS / 2);
            CHECK(sh_modledger_find(names, &first) && !strcmp(first.request, names) && first.serves == 1 && first.seq == 1);
        } else if (i == SH_MODLEDGER_SLOTS / 2) {
            sh_modledger_get_stats(&st);   /* one more: level 1 */
            CHECK(st.records == SH_MODLEDGER_SLOTS / 2 + 1 && st.cap == SH_MODLEDGER_SLOTS / 2 * 3);
        }
    }
    sh_modledger_get_stats(&st);
    CHECK(ok == GROW_N && st.records == GROW_N && st.serves == GROW_N && st.overflow == 0 && st.complete);
    CHECK(st.cap == SH_MODLEDGER_SLOTS / 2 * 7);   /* levels 0, 1 and 2 */
    for (i = 0; i < GROW_N; ++i) {
        const char *n = names + (size_t)i * NAME_LEN;
        name_ident(n, &a);
        if (!sh_modledger_find(n, &r) || strcmp(r.request, n) || !sh_modledger_same(&r.id, &a) || r.serves != 1) all = 0;
    }
    CHECK(all);
    g_each = 0;
    CHECK(sh_modledger_each(count_each, NULL) == (int)GROW_N && g_each == (int)GROW_N);
    /* A path recorded before growth updates in place. */
    (void)sh_modledger_ident_of(BUNDLE_2, SHA_B, NULL, 7, &b);
    CHECK(sh_modledger_record(names, &b) == 1);
    CHECK(sh_modledger_find("GENERATED\\image\\mods\\k\\000000.bimage", &r) && r.request == first.request && r.serves == 2);
    CHECK(sh_modledger_same(&r.id, &b) && r.seq == GROW_N + 1);
    sh_modledger_get_stats(&st);
    CHECK(st.records == GROW_N && st.serves == GROW_N + 1);
    sh_modledger_reset();
    sh_modledger_get_stats(&st);
    CHECK(st.records == 0 && st.cap == 0 && !sh_modledger_find(names, &r));
    free(names);
}

/* Serves arrive on the engine's loader threads: many threads, shared paths. */
#define TH_N 8
#define TH_PATHS 1500
static char g_paths[TH_PATHS][48];
static DWORD WINAPI serve_thread(LPVOID p)
{
    int t = (int)(intptr_t)p, i, k;
    sh_modledger_ident a;
    sh_modledger_rec r;
    (void)sh_modledger_ident_of(BUNDLE_1, SHA_A, NULL, (size_t)t + 1, &a);
    for (k = 0; k < 4; ++k)
        for (i = 0; i < TH_PATHS; ++i) {
            (void)sh_modledger_record(g_paths[(i * 7 + t * 13) % TH_PATHS], &a);
            (void)sh_modledger_find(g_paths[i], &r);
        }
    return 0;
}

static void test_threads(void)
{
    HANDLE h[TH_N];
    sh_modledger_stats st;
    sh_modledger_rec r;
    int i, all = 1;
    long serves = 0;
    printf("-- ledger: concurrent serves\n");
    sh_modledger_reset();
    for (i = 0; i < TH_PATHS; ++i) _snprintf_s(g_paths[i], sizeof g_paths[i], _TRUNCATE, "cooked/anim/mods/k/%04d.bmd6anim", i);
    for (i = 0; i < TH_N; ++i) h[i] = CreateThread(NULL, 0, serve_thread, (LPVOID)(intptr_t)i, 0, NULL);
    WaitForMultipleObjects(TH_N, h, TRUE, INFINITE);
    for (i = 0; i < TH_N; ++i) CloseHandle(h[i]);
    sh_modledger_get_stats(&st);
    CHECK(st.records == TH_PATHS && st.serves == (unsigned long)TH_N * 4 * TH_PATHS && st.overflow == 0);
    for (i = 0; i < TH_PATHS; ++i) {
        if (!sh_modledger_find(g_paths[i], &r) || r.id.kind != SH_MODLEDGER_ID_SHA || r.id.length < 1 || r.id.length > TH_N)
            all = 0;
        else serves += r.serves;
    }
    CHECK(all && serves == (long)TH_N * 4 * TH_PATHS);
    sh_modledger_reset();
}

/* Many threads serving one set of new paths at once, across two level
 * allocations: each path gets one record, and no serve is lost. */
#define NEW_N 60000u
static char *g_new_names;
static HANDLE g_go;
static DWORD WINAPI new_thread(LPVOID p)
{
    unsigned t = (unsigned)(intptr_t)p, i;
    sh_modledger_ident a;
    WaitForSingleObject(g_go, INFINITE);
    for (i = 0; i < NEW_N; ++i) {
        const char *n = g_new_names + (size_t)((i * 7u + t * 4099u) % NEW_N) * NAME_LEN;
        name_ident(n, &a);
        (void)sh_modledger_record(n, &a);
    }
    return 0;
}

static unsigned char g_seen[NEW_N];
static int g_seen_bad;
static void seen_each(void *context, const sh_modledger_rec *rec)
{
    unsigned index;
    (void)context;
    if (sscanf_s(rec->request, "cooked/anim/mods/n/%6u", &index) != 1 || index >= NEW_N ||
        strcmp(rec->request, g_new_names + (size_t)index * NAME_LEN)) {
        g_seen_bad++;
        return;
    }
    g_seen[index]++;
}

static void test_threads_new(void)
{
    HANDLE h[TH_N];
    sh_modledger_stats st;
    sh_modledger_rec r;
    unsigned i, once = 1, all = 1;
    long serves = 0;
    printf("-- ledger: concurrent first serves across growth\n");
    sh_modledger_reset();
    g_new_names = make_names(NEW_N, "cooked/anim/mods/n/%06u.bmd6anim");
    g_go = CreateEventA(NULL, TRUE, FALSE, NULL);
    for (i = 0; i < TH_N; ++i) h[i] = CreateThread(NULL, 0, new_thread, (LPVOID)(intptr_t)i, 0, NULL);
    SetEvent(g_go);
    WaitForMultipleObjects(TH_N, h, TRUE, INFINITE);
    for (i = 0; i < TH_N; ++i) CloseHandle(h[i]);
    CloseHandle(g_go);
    sh_modledger_get_stats(&st);
    CHECK(st.records == NEW_N && st.serves == (unsigned long)TH_N * NEW_N && st.overflow == 0 && st.complete);
    memset(g_seen, 0, sizeof g_seen);
    g_seen_bad = 0;
    CHECK(sh_modledger_each(seen_each, NULL) == (int)NEW_N && g_seen_bad == 0);
    for (i = 0; i < NEW_N; ++i) {
        const char *n = g_new_names + (size_t)i * NAME_LEN;
        if (g_seen[i] != 1) once = 0;
        if (!sh_modledger_find(n, &r) || strcmp(r.request, n) || r.serves != TH_N) all = 0;
        else serves += r.serves;
    }
    CHECK(once && all && serves == (long)TH_N * NEW_N);
    sh_modledger_reset();
    free(g_new_names);
}

/* ------------------------------------------------------------------ decision */

static void test_decide(void)
{
    sh_modledger_ident a, b;
    sh_modledger_rec r;
    printf("-- ledger: the refresh decision\n");
    (void)sh_modledger_ident_of(BUNDLE_1, SHA_A, NULL, 100, &a);
    (void)sh_modledger_ident_of(BUNDLE_2, SHA_B, NULL, 100, &b);
    memset(&r, 0, sizeof r);
    r.request = "cooked/anim/md6/mods/k/x.bmd6anim";
    r.id = a;
    CHECK(sh_modledger_decide(&r, &a, 0, 1) == SH_MODLEDGER_KEEP);      /* held with the bytes served now */
    CHECK(sh_modledger_decide(&r, &b, 0, 1) == SH_MODLEDGER_REFRESH);   /* another build's bytes */
    CHECK(sh_modledger_decide(&r, NULL, 0, 1) == SH_MODLEDGER_REFRESH); /* the identity served now is unknown */
    CHECK(sh_modledger_decide(NULL, &a, 0, 1) == SH_MODLEDGER_GAME);    /* never given a mod's bytes */
    CHECK(sh_modledger_decide(NULL, &a, 0, 0) == SH_MODLEDGER_REFRESH); /* an incomplete ledger is not trusted */
    CHECK(sh_modledger_decide(&r, &a, 1, 1) == SH_MODLEDGER_REFRESH);   /* a stock path: the marks decide */
    CHECK(sh_modledger_decide(NULL, NULL, 1, 1) == SH_MODLEDGER_REFRESH);
    CHECK(!strcmp(sh_modledger_decision_name(SH_MODLEDGER_GAME), "game"));
}

/* ------------------------------------------------------------------ fixture */

static void mkdirs(const char *path)
{
    char tmp[MAX_PATH];
    char *p;
    strcpy_s(tmp, sizeof tmp, path);
    for (p = tmp + 3; *p; ++p)
        if (*p == '\\') { *p = 0; CreateDirectoryA(tmp, NULL); *p = '\\'; }
    CreateDirectoryA(tmp, NULL);
}

static void write_file(const char *path, const char *body, size_t len)
{
    char dir[MAX_PATH], *slash;
    FILE *f;
    strcpy_s(dir, sizeof dir, path);
    slash = strrchr(dir, '\\');
    if (slash) { *slash = 0; mkdirs(dir); }
    if (fopen_s(&f, path, "wb") || !f) { fprintf(stderr, "cannot write %s\n", path); g_failed++; return; }
    fwrite(body, 1, len, f);
    fclose(f);
}

typedef struct fx { const char *path, *body, *ptype, *pname; char blob; } fx;

static const char *hash64(char c, char *out)
{
    memset(out, c, 64);
    out[64] = 0;
    return out;
}

static void make_bundle(const char *root, const char *folder, const char *id, char hash_digit, int built,
                        const fx *files, int n)
{
    char dir[MAX_PATH], path[MAX_PATH], h[65], b[65];
    static char json[16384];
    size_t at = 0;
    int i;
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\%s", root, folder);
    mkdirs(dir);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\mod.json", dir);
    _snprintf_s(json, sizeof json, _TRUNCATE, "{\"name\":\"%s\",\"snapmap-plus\":{\"format\":2,\"salt\":\"%s\"}}", id, id);
    write_file(path, json, strlen(json));
    at += _snprintf_s(json, sizeof json, _TRUNCATE,
                      "{\"format\":2,\"salt\":\"%s\",\"rules\":8,\"build\":\"%s\",\"built\":%d,"
                      "\"shadows\":[],\"files\":[\n", id, hash64(hash_digit, h), built);
    for (i = 0; i < n; ++i) {
        char *p, *ap = sh_ma_path(id, files[i].path);   /* the mod folder holds each file at its author path */
        at += _snprintf_s(json + at, sizeof json - at, _TRUNCATE,
                          "      {\"path\": \"%s\", \"sha256\": \"%s\", \"size\": %zu, "
                          "\"provides\": {\"type\": \"%s\", \"name\": \"%s\"}, \"needs\": []}%s\n",
                          ap, hash64(files[i].blob, b), strlen(files[i].body), files[i].ptype,
                          files[i].pname, i + 1 < n ? "," : "");
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", dir, ap);
        free(ap);
        for (p = path; *p; ++p) if (*p == '/') *p = '\\';
        write_file(path, files[i].body, strlen(files[i].body));
    }
    at += _snprintf_s(json + at, sizeof json - at, _TRUNCATE, "]}\n");
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\" SH_MB_BUILD_MANIFEST, dir);
    write_file(path, json, at);
    (void)mt_folder_as_view(dir);   /* a bundle in the content place is that row's composition: a view */
}

#define AN_WALK "cooked/anim/md6/mods/kanim000/walk.bmd6anim"
#define AN_IDLE "cooked/anim/md6/mods/kanim000/idle.bmd6anim"
#define AN_SKEL "generated/skeleton/md6/mods/kanim000/body.bmd6skl"
#define AN_DECL "generated/decls/md6def/mods/kanim000/body.md6.decl"

typedef struct seen { int walk, idle, skel, decl, other, kinds_ok; } seen;
static int on_refresh(void *context, const sh_modserve_refresh_item *it)
{
    seen *s = (seen *)context;
    if (!strcmp(it->request, AN_WALK)) { s->walk++; s->kinds_ok += it->kind == SH_MODSERVE_RF_ANIM; }
    else if (!strcmp(it->request, AN_IDLE)) s->idle++;
    else if (!strcmp(it->request, AN_SKEL)) s->skel++;
    else if (!strcmp(it->request, AN_DECL)) s->decl++;
    else s->other++;
    return 1;
}

/* What the serve listener records, as modserve_engine.c does. */
static void listen(const char *request, const char *bundle_hash, const char *file_hash, const unsigned char *bytes,
                   size_t length, uint64_t source, uintptr_t text)
{
    sh_modledger_ident id;
    if (sh_modledger_ident_of(bundle_hash, file_hash, bytes, length, &id)) {
        id.source = source;
        id.text = text;
        (void)sh_modledger_record(request, &id);
    }
}

static int now_ident(const char *request, sh_modledger_ident *out)
{
    const char *bundle = NULL, *file = NULL;
    const unsigned char *body = NULL;
    size_t body_len = 0;
    uint64_t size = 0;
    if (!sh_modserve_serve_identity(request, &bundle, &file, &body, &body_len, &size) || (!file && !body)) return 0;
    return sh_modledger_ident_of(bundle, file, body, body ? body_len : (size_t)size, out);
}

static int serve(const char *request)
{
    unsigned char *bytes = NULL;
    size_t len = 0;
    int r = sh_modserve_open(request, &bytes, &len);
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    return r;
}

static void test_anim_kind(const char *top)
{
    static const fx b1[] = {
        { AN_WALK, "MA-walk-one", "anim", "md6/mods/kanim000/walk.md6anim", '1' },
        { AN_IDLE, "MA-idle", "anim", "md6/mods/kanim000/idle.md6anim", '2' },
        { AN_SKEL, "SK-one", "skeleton", "md6/mods/kanim000/body.md6skl", '5' },
        { AN_DECL, "md6Def body { anim \"md6/mods/kanim000/walk.md6anim\" }", "md6Def", "mods/kanim000/body.md6", '7' },
    };
    static const fx b2[] = {
        { AN_WALK, "MA-walk-two!", "anim", "md6/mods/kanim000/walk.md6anim", '3' },
        { AN_IDLE, "MA-idle", "anim", "md6/mods/kanim000/idle.md6anim", '2' },
        { AN_SKEL, "SK-one", "skeleton", "md6/mods/kanim000/body.md6skl", '5' },
        { AN_DECL, "md6Def body { anim \"md6/mods/kanim000/walk.md6anim\" }", "md6Def", "mods/kanim000/body.md6", '7' },
    };
    static const fx b3[] = {
        { AN_WALK, "MA-walk-three", "anim", "md6/mods/kanim000/walk.md6anim", '4' },
        { AN_IDLE, "MA-idle", "anim", "md6/mods/kanim000/idle.md6anim", '2' },
        { AN_SKEL, "SK-two", "skeleton", "md6/mods/kanim000/body.md6skl", '6' },
        { AN_DECL, "md6Def body { anim \"md6/mods/kanim000/walk.md6anim\" }", "md6Def", "mods/kanim000/body.md6", '7' },
    };
    char root[MAX_PATH], h1[65], h2[65];
    const char *list[1];
    sh_modserve_diff d;
    sh_modserve_hit hit;
    sh_modledger_rec rec;
    sh_modledger_ident now;
    seen s;
    printf("-- refresh: the anim kind, one salt at two hashes (a composition and the root)\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\anims\\mods", top);
    mkdirs(root);
    make_bundle(mt_cache_dir(root), "content\\served\\aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "kanim000", 'a', 100, b1, 4);
    make_bundle(root, "anim-b", "kanim000", 'b', 200, b2, 4);
    hash64('a', h1);
    hash64('b', h2);
    sh_modledger_reset();
    sh_modserve_set_serve_listener(listen);
    sh_modserve_scope_enable(0);
    CHECK(sh_modserve_index_build(root) == 2);
    memset(&s, 0, sizeof s);
    sh_modserve_each_refresh(on_refresh, &s);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_lookup(AN_WALK, &hit) && !strcmp(hit.bundle_hash, h2));   /* no map: the root build */

    /* Served once with no map open: the ledger holds the root build's bytes. */
    CHECK(serve(AN_WALK) == 1 && serve(AN_IDLE) == 1);
    sh_modserve_read_begin();
    CHECK(sh_modledger_find(AN_WALK, &rec) && sh_modserve_source_current(rec.id.source, rec.id.text, rec.id.length));
    CHECK(!sh_modserve_source_current(rec.id.source, rec.id.text + 1, rec.id.length));
    sh_modserve_read_end();
    CHECK(sh_modledger_find(AN_WALK, &rec) && now_ident(AN_WALK, &now));
    CHECK(sh_modledger_decide(&rec, &now, 0, 1) == SH_MODLEDGER_KEEP);
    CHECK(rec.id.bundle == 0xbbbbbbbbbbbbbbbbull && rec.id.file == 0x3333333333333333ull);

    /* A map pinning the composition's build: the anim whose bytes differ is marked,
     * as an anim; the one both builds carry is not. */
    list[0] = h1;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 1);
    CHECK(sh_modserve_lookup(AN_WALK, &hit) && !strcmp(hit.bundle_hash, h1));
    sh_modserve_read_begin();
    CHECK(sh_modledger_find(AN_WALK, &rec) && !sh_modserve_source_current(rec.id.source, rec.id.text, rec.id.length));
    sh_modserve_read_end();
    /* One anim waits for the map pass; settling it there leaves none (ADD-L6 K). */
    CHECK(sh_modserve_refresh_pending_anims() == 1);
    memset(&s, 0, sizeof s);
    sh_modserve_each_refresh(on_refresh, &s);
    CHECK(s.walk == 1 && s.kinds_ok == 1 && s.idle == 0 && s.decl == 0);
    CHECK(sh_modserve_refresh_pending_anims() == 0);
    /* The ledger agrees: the held walk carries the other build's bytes, idle the same bytes. */
    CHECK(sh_modledger_find(AN_WALK, &rec) && now_ident(AN_WALK, &now));
    CHECK(sh_modledger_decide(&rec, &now, 0, 1) == SH_MODLEDGER_REFRESH);
    CHECK(sh_modledger_find(AN_IDLE, &rec) && now_ident(AN_IDLE, &now));
    CHECK(sh_modledger_decide(&rec, &now, 0, 1) == SH_MODLEDGER_KEEP);
    /* The reload reads through the provider: the ledger follows it. */
    CHECK(serve(AN_WALK) == 1 && sh_modledger_find(AN_WALK, &rec) && now_ident(AN_WALK, &now));
    CHECK(sh_modledger_decide(&rec, &now, 0, 1) == SH_MODLEDGER_KEEP && rec.serves == 2);
    /* A name the provider never served: no mod bytes are held under it. */
    CHECK(!sh_modledger_find(AN_SKEL, &rec) && now_ident(AN_SKEL, &now));
    CHECK(sh_modledger_decide(NULL, &now, 0, sh_modledger_complete()) == SH_MODLEDGER_GAME);

    /* The same listing again: nothing is marked. */
    long selected = sh_modserve_skeleton_revision();
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 0);
    CHECK(sh_modserve_skeleton_revision() == selected);
    memset(&s, 0, sizeof s);
    sh_modserve_each_refresh(on_refresh, &s);
    CHECK(s.walk == 0 && s.idle == 0 && s.skel == 0 && s.other == 0);

    /* Back to the second build: marked again. */
    list[0] = h2;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 1);
    memset(&s, 0, sizeof s);
    sh_modserve_each_refresh(on_refresh, &s);
    CHECK(s.walk == 1 && s.idle == 0);
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    sh_modserve_scope_enable(0);

    /* Both files changed. Only the animation queues a map reload. A
     * skeleton restart depends on residency, checked by the engine. */
    {
        char dir[MAX_PATH];
        _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\anim-b", root);
        make_bundle(root, "anim-b", "kanim000", 'c', 300, b3, 4);
        (void)dir;
    }
    memset(&s, 0, sizeof s);
    sh_modserve_each_refresh(on_refresh, &s);
    CHECK(sh_modserve_index_build(root) == 2);
    sh_modserve_last_diff(&d);
    CHECK(d.changed == 2 && d.changed_anims == 1);
    CHECK(d.changed_restart == 0 && !d.restart_first[0]);
    CHECK(d.changed_images == 0 && d.changed_models == 0);
    memset(&s, 0, sizeof s);
    sh_modserve_each_refresh(on_refresh, &s);
    CHECK(s.walk == 1 && s.kinds_ok == 1 && s.skel == 0 && s.idle == 0);
    sh_modserve_scope_enable(1);
    list[0] = h1;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 1 && serve(AN_SKEL));
    CHECK(sh_modledger_find(AN_SKEL, &rec) && now_ident(AN_SKEL, &now) && sh_modledger_same(&rec.id, &now));
    selected = sh_modserve_skeleton_revision();
    char updated[65];
    hash64('c', updated);
    list[0] = updated;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 1 && sh_modserve_skeleton_revision() != selected);
    CHECK(now_ident(AN_SKEL, &now) && !sh_modledger_same(&rec.id, &now));
    list[0] = h1;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 1 && now_ident(AN_SKEL, &now) && sh_modledger_same(&rec.id, &now));
    sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(0);
    sh_modserve_set_serve_listener(NULL);
}

/* The re-parse log's per-type tally keeps its own copy of an anim dependent's type, not the stack buffer filled
 * from its request path. */
static void tally_one(sh_modledger_tally *t, const char *request)
{
    char type[64];
    const char *slash = strchr(request, '/');
    size_t n = slash ? (size_t)(slash - request) : strlen(request);
    memcpy(type, request, n);
    type[n] = 0;
    (void)sh_modledger_tally_add(t, type, slash ? slash + 1 : request);
    memset(type, 0xA5, sizeof type);   /* the frame is reused after the call */
}

static void test_tally(void)
{
    sh_modledger_tally t;
    char longname[64];
    int i;
    memset(&t, 0, sizeof t);
    tally_one(&t, "md6Def/mods/v3-anim/imp.md6");
    tally_one(&t, "animWeb/mods/v3-anim/imp");
    tally_one(&t, "md6Def/mods/v3-anim/other.md6");
    CHECK(t.ntypes == 2);
    CHECK(!strcmp(t.types[0].type, "md6Def") && t.types[0].count == 2);
    CHECK(!strcmp(t.types[0].names, "mods/v3-anim/imp.md6, mods/v3-anim/other.md6"));
    CHECK(!strcmp(t.types[1].type, "animWeb") && t.types[1].count == 1);
    CHECK(!sh_modledger_tally_truncated(&t.types[0]));
    /* Names stop before the row fills; the log then says ", ...". */
    for (i = 0; i < 20; i++) {
        _snprintf_s(longname, sizeof longname, _TRUNCATE, "entityDef/mods/x/a_rather_long_decl_name_%02d", i);
        tally_one(&t, longname);
    }
    CHECK(t.types[2].count == 20 && sh_modledger_tally_truncated(&t.types[2]));
    CHECK(strlen(t.types[2].names) < sizeof t.types[2].names);
    /* A full table counts further types in its last row. */
    memset(&t, 0, sizeof t);
    for (i = 0; i < SH_MODLEDGER_TALLY_TYPES + 3; i++) {
        _snprintf_s(longname, sizeof longname, _TRUNCATE, "type%02d/n", i);
        tally_one(&t, longname);
    }
    CHECK(t.ntypes == SH_MODLEDGER_TALLY_TYPES);
    CHECK(!strcmp(t.types[SH_MODLEDGER_TALLY_TYPES - 1].type, "type11"));
    CHECK(t.types[SH_MODLEDGER_TALLY_TYPES - 1].count == 4);
    CHECK(sh_modledger_tally_add(NULL, "x", "y") == NULL);
}

/* `sh_mods held <filter>` folds names as the product does: '-' and '_' are
 * one, in any case, with either slash. */
static void test_name_filter(void)
{
    const char *req = "cooked/anim/md6/mods/v3_anim/loop.bmd6anim";
    CHECK(sh_modledger_name_contains(req, "v3-anim") && sh_modledger_name_contains(req, "v3_anim"));
    CHECK(sh_modledger_name_contains(req, "MODS/V3-ANIM/") && sh_modledger_name_contains(req, "mods\\v3_anim"));
    CHECK(sh_modledger_name_contains(req, "") && sh_modledger_name_contains(req, NULL));
    CHECK(!sh_modledger_name_contains(req, "v3.anim") && !sh_modledger_name_contains(NULL, "x"));
    CHECK(!sh_modledger_name_contains("ab", "abc"));
}

int main(void)
{
    char top[MAX_PATH], tmp[MAX_PATH];
    GetTempPathA(sizeof tmp, tmp);
    _snprintf_s(top, sizeof top, _TRUNCATE, "%smodledger_test_%lu", tmp, (unsigned long)GetCurrentProcessId());
    mkdirs(top);
    test_identity();
    {
        char path[] = "mods/bench/test.decl";
        sh_modledger_ident id;
        sh_modledger_rec record;
        sh_modledger_reset();
        name_ident(path, &id);
        CHECK(sh_modledger_record(path, &id));
        path[0] = 'X';
        CHECK(sh_modledger_find("mods/bench/test.decl", &record));
        sh_modledger_reset();
    }
    test_records();
    test_growth();
    test_threads();
    test_threads_new();
    test_decide();
    test_anim_kind(top);
    test_tally();
    test_name_filter();
    printf("modledger_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
