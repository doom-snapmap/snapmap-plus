/* modworkshop_test.c -- the Workshop on this computer (modworkshop.h) against a store stub on 127.0.0.1: subscribe,
 * the background sync's heads, manifest ranges and per-file downloads, release folders, boot promotion, the brake and
 * its choices, rollback, takedowns, the product_min guard, renames, the account merge, the device link, publish with a
 * salt another author holds, the cache sweep's protection, and recovery at every step a crash can stop. */
#include "heap_out.h"
#include "mod_store_stub.h"
#include "mod_test_util.h"
#include "../src/backend/modworkshop.h"
#include "../src/backend/modunit.h"
#include "../src/backend/modcache.h"
#include "../src/backend/modlibrary.h"
#include "../src/backend/modmanifest.h"
#include "../src/backend/modpin.h"
#include "../src/backend/modserve.h"
#include "../src/backend/modbundle.h"
#include "../src/backend/modsalt.h"
#include "../src/backend/saved_maps.h"
#include "../src/backend/mp_json.h"
#include "../src/backend/nav_bake.h"
#include "../src/backend/script/script_runtime.h"
#include "../src/common/text.h"

/* The engine's side, which this suite does not run. */
void backend_log(const char *line) { if (line && getenv("WS_VERBOSE")) printf("    log: %s\n", line); }
void sh_nav_bake_source_update_begin(void) {}
void sh_nav_bake_source_update_end(int committed) { (void)committed; }
int sh_nav_bake_open(const char *name, sh_nav_bake_reader read_shipped, unsigned char **out_bytes, size_t *out_len)
{ (void)name; (void)read_shipped; if (out_bytes) *out_bytes = NULL; if (out_len) *out_len = 0; return 0; }
int sh_nav_bake_overlay_open(const char *name, unsigned char **out, size_t *length)
{ (void)name; if (out) *out = NULL; if (length) *length = 0; return 0; }
int sh_navmesh_open(const char *name, unsigned char **out_bytes, size_t *out_len)
{ (void)name; *out_bytes = NULL; *out_len = 0; return 0; }
int sh_navmesh_validate_aas(const unsigned char *p, size_t n, char *e, size_t cap)
{ (void)p; (void)n; if (e && cap) e[0] = 0; return 0; }
void sh_script_set_map_provider(sh_script_map_mods_fn fn, void *context) { (void)fn; (void)context; }
int modserve_activate_bundles(const char *const *bundle_hashes, int count) { (void)bundle_hashes; (void)count; return 0; }

#define SALT "wkshop01"
#define OTHER "bbbbbbbb"

static int failures;
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); failures++; } } while (0)

static char g_top[MAX_PATH * 2], g_mods[MAX_PATH * 2], g_ws[MAX_PATH * 2], g_author[MAX_PATH * 2], g_srv[MAX_PATH * 2],
            g_saves[MAX_PATH * 2];

/* ------------------------------------------------------------------ the game and the key */

static int game_exists(void *ctx, const char *request) { (void)ctx; return strstr(request, "mods/") ? 0 : 1; }
static const sh_mb_resolver g_game = { game_exists, NULL };

static int game_where(void *ctx, const char *request, char sha[SH_MB_HASH_HEX + 1], char *source, size_t cap)
{
    (void)ctx;
    if (strstr(request, "mods/")) return 0;
    memset(sha, 'a', SH_MB_HASH_HEX);
    sha[SH_MB_HASH_HEX] = 0;
    strcpy_s(source, cap, "snap_gameresources");
    return 1;
}

static int g_signed;
static int t_sign(void *c, const char *method, const char *route, const char *ts, const char *body_sha, wchar_t **headers)
{
    (void)c; (void)method; (void)route;
    g_signed++;
    *headers = ts ? sh_wtextf(L"X-Publisher-Key: test\r\nX-Publisher-Signature: %S\r\nX-SP-Timestamp: %S\r\n", body_sha, ts)
                  : sh_wtextf(L"X-Publisher-Key: test\r\nX-Publisher-Signature: %S\r\n", body_sha);
    return *headers != NULL;
}
static int test_signer(modnet_signer *out, char **why) { (void)why; out->sign = t_sign; out->context = NULL; return 1; }

static int g_where = SH_WS_SAFE_MENU, g_rescans;
static int safe_point(void) { return g_where; }
static int rescan(void) { g_rescans++; return 0; }
static char g_opened[256];
static void browser(const char *url) { strncpy_s(g_opened, sizeof g_opened, url, _TRUNCATE); }
static long long g_now = 1767225600000LL;
static long long clock_ms(void) { return g_now; }

/* ------------------------------------------------------------------ the author's mod and its releases */

static void put_binary(const char *folder, const char *rel, size_t pad, unsigned seed)
{
    char path[MAX_PATH * 2];
    FILE *f = NULL;
    size_t i;
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", folder, rel);
    mt_mkdirs_for(path);
    if (fopen_s(&f, path, "wb") || !f) return;
    for (i = 0; i < pad; i++) fputc((int)((i * 7 + seed) % 251), f);
    fclose(f);
}

static void add_object(const char *folder, const char *salt, const char *n, const char *variant)
{
    char rel[MAX_PATH], text[1024];
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "entities\\%s.decl", n);
    _snprintf_s(text, sizeof text, _TRUNCATE,
                "{\n\tinherit = \"snapmaps/props/crate\";\n\tedit = {\n\t\trenderModelInfo = {\n"
                "\t\t\tmodel = \"mods/%s/models/%s.lwo\";\n\t\t}\n%s\t}\n}\n", salt, n, variant ? variant : "");
    mt_write(folder, rel, text);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "meshes\\models\\%s.bmodel", n);
    put_binary(folder, rel, 300 + strlen(n) * 17, 1);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "decls\\snapeditorentitydef\\%s_row.decl", n);
    _snprintf_s(text, sizeof text, _TRUNCATE,
                "{\n\tinherit = \"action/door/open\";\n\tedit = {\n\t\tentityDef = \"mods/%s/%s\";\n"
                "\t\tname = \"#str_%s_name\";\n\t}\n}\n", salt, n, n);
    mt_write(folder, rel, text);
}

static void drop_object(const char *folder, const char *n)
{
    char rel[MAX_PATH];
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "entities\\%s.decl", n); mt_delete(folder, rel);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "meshes\\models\\%s.bmodel", n); mt_delete(folder, rel);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "decls\\snapeditorentitydef\\%s_row.decl", n); mt_delete(folder, rel);
}

static void write_modjson(const char *folder, const char *salt, const char *name, const char *renamed)
{
    char text[2048];
    _snprintf_s(text, sizeof text, _TRUNCATE,
                "{\n  \"name\": \"%s\",\n  \"description\": \"Props.\",\n%s"
                "  \"strings\": { \"en\": { \"crate_name\": \"Crate\", \"barrel_name\": \"Barrel\", \"lamp_name\": \"Lamp\" } },\n"
                "  \"snapmap-plus\": { \"format\": 2, \"salt\": \"%s\" }\n}\n",
                name, renamed ? renamed : "", salt);
    mt_write(folder, "mod.json", text);
}

/* A release on the stub store. */
typedef struct srv_release { long long seq; char unit[65]; char *manifest; size_t len; unsigned long long bytes; } srv_release;
static srv_release g_rel[16];
static int g_nrel;

/* Build the author's folder and hold its release on the store (its files under srv\<sha>). Returns its index. */
static int release_now(void)
{
    sh_mb_bundle b;
    sh_unit u;
    sh_unit_env env;
    char *why = NULL;
    size_t i;
    memset(&b, 0, sizeof b);
    memset(&env, 0, sizeof env);
    env.game = game_where;
    if (!sh_mb_build(g_author, SALT, &g_game, &b) || b.errors) {
        fprintf(stderr, "author build: %s\n", sh_mb_first_cause(&b) ? sh_mb_first_cause(&b) : "?");
        failures++;
        sh_mb_free(&b);
        return -1;
    }
    if (!sh_unit_release(&b, g_author, &env, &u, &why)) {
        fprintf(stderr, "release: %s\n", why ? why : "?");
        free(why);
        failures++;
        sh_mb_free(&b);
        return -1;
    }
    for (i = 0; i < b.file_count; i++) {
        char from[MAX_PATH * 2], to[MAX_PATH * 2], *q;
        if (b.files[i].stock || b.files[i].absent) continue;
        _snprintf_s(from, sizeof from, _TRUNCATE, "%s\\%s", g_author, b.files[i].path);
        for (q = from; *q; q++) if (*q == '/') *q = '\\';
        _snprintf_s(to, sizeof to, _TRUNCATE, "%s\\%s", g_srv, b.files[i].blob);
        CopyFileA(from, to, FALSE);
    }
    sh_mb_free(&b);
    g_rel[g_nrel].seq = g_nrel + 1;
    strcpy_s(g_rel[g_nrel].unit, sizeof g_rel[g_nrel].unit, u.hash);
    g_rel[g_nrel].manifest = sh_textn(u.manifest, u.manifest_len);
    g_rel[g_nrel].len = u.manifest_len;
    g_rel[g_nrel].bytes = u.bytes;
    sh_unit_free(&u);
    return g_nrel++;
}

/* ------------------------------------------------------------------ the stub store */

static int g_head = -1;                 /* the release the heads name for SALT */
static const char *g_state = "listed";
static const char *g_product_min = "";
static int g_heads_requests, g_blob_gets, g_range_gets, g_archive_gets;
static char g_account[1024] = "{\"subscriptions\":[]}";
static char g_account_post[1024];
static int g_collide, g_release_posts, g_unlinked, g_quota_scope;
static char g_release_salt[16];

static void send_bytes(SOCKET s, int status, const unsigned char *p, size_t n, const char *extra)
{
    char head[512];
    int k = _snprintf_s(head, sizeof head, _TRUNCATE, "HTTP/1.1 %d %s\r\nContent-Type: application/octet-stream\r\n%s"
                        "Content-Length: %u\r\nConnection: close\r\n\r\n", status, status == 206 ? "Partial Content" : "OK",
                        extra ? extra : "", (unsigned)n);
    send(s, head, k, 0);
    if (n) send(s, (const char *)p, (int)n, 0);
}

static unsigned char *read_all(const char *path, size_t *n) { return sh_mb_read_file(path, 1u << 26, n); }

/* A stored ZIP of any number of binary entries. */
static int zip_write(const char *path, size_t n, const char *const *names, const unsigned char *const *datas, const size_t *lens)
{
    size_t total = 22, i;
    unsigned char *buf, *p, *cd0;
    unsigned long *offs = (unsigned long *)calloc(n + 1, sizeof *offs);
    FILE *f = NULL;
    int ok;
    for (i = 0; i < n; i++) total += 30 + 46 + 2 * strlen(names[i]) + lens[i];
    if (!offs || !(buf = (unsigned char *)malloc(total))) { free(offs); return 0; }
    p = buf;
    for (i = 0; i < n; i++) {
        size_t nl = strlen(names[i]);
        offs[i] = (unsigned long)(p - buf);
        memset(p, 0, 30);
        mt_put32(p, 0x04034b50ul); mt_put16(p + 4, 20); mt_put16(p + 12, 0x21);
        mt_put32(p + 14, mt_crc32(datas[i], lens[i])); mt_put32(p + 18, (unsigned long)lens[i]);
        mt_put32(p + 22, (unsigned long)lens[i]); mt_put16(p + 26, (unsigned)nl);
        memcpy(p + 30, names[i], nl);
        if (lens[i]) memcpy(p + 30 + nl, datas[i], lens[i]);
        p += 30 + nl + lens[i];
    }
    cd0 = p;
    for (i = 0; i < n; i++) {
        size_t nl = strlen(names[i]);
        memset(p, 0, 46);
        mt_put32(p, 0x02014b50ul); mt_put16(p + 4, 20); mt_put16(p + 6, 20); mt_put16(p + 14, 0x21);
        mt_put32(p + 16, mt_crc32(datas[i], lens[i])); mt_put32(p + 20, (unsigned long)lens[i]);
        mt_put32(p + 24, (unsigned long)lens[i]); mt_put16(p + 28, (unsigned)nl); mt_put32(p + 42, offs[i]);
        memcpy(p + 46, names[i], nl);
        p += 46 + nl;
    }
    memset(p, 0, 22);
    mt_put32(p, 0x06054b50ul); mt_put16(p + 8, (unsigned)n); mt_put16(p + 10, (unsigned)n);
    mt_put32(p + 12, (unsigned long)(p - cd0)); mt_put32(p + 16, (unsigned long)(cd0 - buf));
    p += 22;
    ok = fopen_s(&f, path, "wb") == 0 && f && fwrite(buf, 1, (size_t)(p - buf), f) == (size_t)(p - buf);
    if (f) fclose(f);
    free(buf);
    free(offs);
    return ok;
}

/* The unit's archive whole: unit.json, then each file the mask names (every file without one) by its path. */
static int archive_reply(SOCKET s, int rel, const char *want)
{
    mpj *m = mpj_parse(g_rel[rel].manifest, g_rel[rel].len);
    const mpj *files = m ? mpj_get(m, "files") : NULL;
    unsigned char mask[512];
    size_t mlen = 0, n = 0, zn = 0;
    const char **names = NULL;
    const unsigned char **datas = NULL;
    size_t *lens = NULL;
    char **owned = NULL, zip[MAX_PATH * 2];
    unsigned char *z;
    int i;
    memset(mask, 0, sizeof mask);
    if (want) {
        /* unpadded base64url */
        unsigned long acc = 0;
        int bits = 0;
        for (want += 6; *want && *want != '&'; want++) {
            const char *al = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_", *at = strchr(al, *want);
            if (!at) break;
            acc = (acc << 6) | (unsigned long)(at - al);
            bits += 6;
            if (bits >= 8 && mlen < sizeof mask) { bits -= 8; mask[mlen++] = (unsigned char)(acc >> bits); }
        }
    }
    if (!files || files->type != MPJ_ARR) { mpj_free(m); stub_json(s, 500, "{}"); return 1; }
    names = (const char **)calloc((size_t)files->n + 1, sizeof *names);
    datas = (const unsigned char **)calloc((size_t)files->n + 1, sizeof *datas);
    lens = (size_t *)calloc((size_t)files->n + 1, sizeof *lens);
    owned = (char **)calloc((size_t)files->n + 1, sizeof *owned);
    names[n] = "unit.json";
    lens[n] = g_rel[rel].len;
    datas[n++] = (const unsigned char *)g_rel[rel].manifest;
    for (i = 0; i < files->n; i++) {
        const mpj *fp = mpj_get(files->items[i], "path"), *sha = mpj_get(files->items[i], "sha256");
        char file[MAX_PATH * 2];
        if (want && !(mask[i >> 3] & (1u << (i & 7)))) continue;
        _snprintf_s(file, sizeof file, _TRUNCATE, "%s\\%s", g_srv, sha->text);
        owned[i] = (char *)read_all(file, &lens[n]);
        names[n] = fp->text;
        datas[n++] = (const unsigned char *)(owned[i] ? owned[i] : "");
    }
    _snprintf_s(zip, sizeof zip, _TRUNCATE, "%s\\archive-%d.zip", g_top, rel);
    zip_write(zip, n, names, datas, lens);
    z = read_all(zip, &zn);
    g_archive_gets++;
    send_bytes(s, 200, z, zn, NULL);
    free(z);
    for (i = 0; i < files->n; i++) free(owned[i]);
    free(owned);
    free((void *)names);
    free((void *)datas);
    free(lens);
    mpj_free(m);
    return 1;
}

static int g_browse_gets, g_detail_gets, g_media_posts, g_media_fail;
static int g_account_forbid, g_sync_delay_ms, g_fail_unit_503;
static size_t g_media_len;
static char g_browse_path[256], g_media_ct[128], g_release_body[2048], g_live_progress[512];

static int srv_route(SOCKET s, const char *method, const char *path, const char *body, size_t len)
{
    char out[4096];
    if (!strcmp(method, "POST") && !strcmp(path, "/workshop/heads")) {
        if (g_sync_delay_ms > 0) Sleep((DWORD)g_sync_delay_ms);
        g_heads_requests++;
        /* public: the client sends no key for heads */
        if (strstr(g_stub.head, "X-Publisher-Signature: ")) { stub_json(s, 400, "{\"error\":\"signed heads\"}"); return 1; }
        if (g_head < 0 || !strstr(body, SALT)) _snprintf_s(out, sizeof out, _TRUNCATE, "{\"" SALT "\":{\"state\":\"missing\"}}");
        else if (strcmp(g_state, "listed") && strcmp(g_state, "unlisted"))
            _snprintf_s(out, sizeof out, _TRUNCATE, "{\"" SALT "\":{\"seq\":%lld,\"unit\":null,\"bytes\":0,\"name\":\"Crates\","
                        "\"state\":\"%s\",\"removed_roots\":[],\"changed_roots\":[],\"product_min\":\"\"}}", g_rel[g_head].seq, g_state);
        else
            _snprintf_s(out, sizeof out, _TRUNCATE, "{\"" SALT "\":{\"seq\":%lld,\"unit\":\"%s\",\"bytes\":%llu,\"name\":\"Crates\","
                        "\"state\":\"%s\",\"removed_roots\":[],\"changed_roots\":[],\"product_min\":\"%s\"}%s}",
                        g_rel[g_head].seq, g_rel[g_head].unit, g_rel[g_head].bytes, g_state, g_product_min,
                        strstr(body, OTHER) ? ",\"" OTHER "\":{\"state\":\"missing\"}" : "");
        stub_json(s, 200, out);
        return 1;
    }
    if (!strcmp(method, "GET") && !strncmp(path, "/mods/unit/", 11) && strstr(path, "/archive")) {
        /* the unit's archive by ranges: unit.json first, stored */
        int i, a = 0, b = 0;
        const char *range = strstr(g_stub.head, "Range: bytes=");
        if (g_fail_unit_503) { stub_json(s, 503, "{\"error\":\"unavailable\"}"); return 1; }
        for (i = 0; i < g_nrel; i++) if (!strncmp(path + 11, g_rel[i].unit, 64)) break;
        if (i < g_nrel && !range) return archive_reply(s, i, strstr(path, "?want="));
        if (i == g_nrel || !range || sscanf_s(range, "Range: bytes=%d-%d", &a, &b) != 2) { stub_json(s, 404, "{}"); return 1; }
        {
            char zip[MAX_PATH * 2], cr[128];
            const char *names[1] = { "unit.json" }, *datas[1];
            unsigned char *z;
            size_t zn = 0;
            datas[0] = g_rel[i].manifest;
            _snprintf_s(zip, sizeof zip, _TRUNCATE, "%s\\unit-%d.zip", g_top, i);
            mt_zip_stored(zip, 1, names, datas);
            z = read_all(zip, &zn);
            if (!z || (size_t)a >= zn) { free(z); stub_json(s, 416, "{}"); return 1; }
            if ((size_t)b >= zn) b = (int)zn - 1;
            _snprintf_s(cr, sizeof cr, _TRUNCATE, "Content-Range: bytes %d-%d/%u\r\n", a, b, (unsigned)zn);
            g_range_gets++;
            send_bytes(s, 206, z + a, (size_t)(b - a + 1), cr);
            free(z);
        }
        return 1;
    }
    if (!strcmp(method, "GET") && !strncmp(path, "/mods/blob/", 11)) {
        char file[MAX_PATH * 2];
        unsigned char *p;
        size_t n = 0;
        if (g_fail_unit_503) { stub_json(s, 503, "{\"error\":\"unavailable\"}"); return 1; }
        _snprintf_s(file, sizeof file, _TRUNCATE, "%s\\%.64s", g_srv, path + 11);
        if (!(p = read_all(file, &n))) { stub_json(s, 404, "{\"error\":\"not found\"}"); return 1; }
        g_blob_gets++;
        send_bytes(s, 200, p, n, NULL);
        free(p);
        return 1;
    }
    if (!strcmp(path, "/account/subscriptions")) {
        if (!strcmp(method, "GET")) {
            if (g_account_forbid) stub_json(s, 403, "{\"error\":\"link_required\"}");
            else stub_json(s, 200, g_account);
        } else { strncpy_s(g_account_post, sizeof g_account_post, body, _TRUNCATE); stub_json(s, 200, "{\"merged\":1}"); }
        return 1;
    }
    if (!strcmp(method, "GET") && !strncmp(path, "/workshop/mods?", 15)) {
        g_browse_gets++;
        strncpy_s(g_browse_path, sizeof g_browse_path, path, _TRUNCATE);
        stub_json(s, 200, "{\"mods\":[{\"id\":\"" SALT "\",\"slug\":\"crates\",\"name\":\"Crates\",\"summary\":\"Boxes.\","
                          "\"tags\":[],\"state\":\"listed\",\"head_seq\":3,\"subscribers\":2,\"created\":1,\"updated\":2}],"
                          "\"cursor\":null}");
        return 1;
    }
    if (!strcmp(method, "POST") && !strcmp(path, "/account/device/start")) {
        stub_json(s, 200, "{\"user_code\":\"ABCD-EFGH\",\"device_code\":\"0123456789abcdef0123456789abcdef0123456789abcdef"
                          "0123456789abcdef\",\"expires\":1767226500,\"verification_uri\":\"https://www.snapmapplus.com/link\","
                          "\"interval\":5}");
        return 1;
    }
    if (!strcmp(method, "POST") && !strcmp(path, "/account/device/poll")) {
        stub_json(s, 200, "{\"state\":\"linked\"}");
        return 1;
    }
    if (!strcmp(method, "POST") && !strncmp(path, "/mods/unit/", 11) && strstr(path, "/begin")) {
        stub_json(s, 200, "{\"held\":true}");
        return 1;
    }
    if (!strcmp(method, "GET") && !strncmp(path, "/workshop/mods/", 15) && !strchr(path + 15, '/')) {
        g_detail_gets++;
        stub_json(s, 200, "{\"id\":\"" SALT "\",\"name\":\"Crates\",\"author\":\"jo\",\"summary\":\"Boxes.\","
                          "\"head_seq\":3,\"subscribers\":2,\"cover\":\"/media/" SALT "/1.png\","
                          "\"media\":[{\"key\":\"k1\",\"url\":\"/media/" SALT "/1.png\",\"position\":0}]}");
        return 1;
    }
    if (!strcmp(method, "POST") && !strncmp(path, "/workshop/mods/", 15) && strstr(path, "/media")) {
        const char *ct = strstr(g_stub.head, "Content-Type: ");
        g_media_posts++;
        g_media_len = len;
        g_media_ct[0] = 0;
        if (ct) {
            const char *eol = strstr(ct, "\r\n");
            size_t n = eol ? (size_t)(eol - (ct + 14)) : strlen(ct + 14);
            if (n >= sizeof g_media_ct) n = sizeof g_media_ct - 1;
            memcpy(g_media_ct, ct + 14, n);
            g_media_ct[n] = 0;
        }
        if (!strstr(g_stub.head, "X-Publisher-Signature: ")) { stub_json(s, 401, "{\"error\":\"unsigned\"}"); return 1; }
        if (g_media_fail) { stub_json(s, 413, "{\"error\":\"too_large\"}"); return 1; }
        stub_send_ex(s, 201, "application/json", "{\"key\":\"k1\",\"url\":\"/media/x.png\",\"position\":0}", 46, 0);
        return 1;
    }
    if (!strcmp(method, "POST") && !strncmp(path, "/workshop/mods/", 15) && strstr(path, "/releases")) {
        g_release_posts++;
        strncpy_s(g_release_salt, sizeof g_release_salt, path + 15, 8);
        {
            size_t cp = len < sizeof g_release_body - 1 ? len : sizeof g_release_body - 1;
            memcpy(g_release_body, body, cp);
            g_release_body[cp] = 0;
        }
        /* Probe live publishProgress from another thread while publish is in flight. */
        {
            char *pmsg = NULL, *pmem = NULL;
            int pch = 0;
            if (sh_ws_ui(SH_WS_UI_READ, "publishProgress", &pmsg, &pmem, &pch) == 1 && pmem)
                strncpy_s(g_live_progress, sizeof g_live_progress, pmem, _TRUNCATE);
            free(pmsg);
            free(pmem);
        }
        if (g_collide) { g_collide = 0; stub_json(s, 409, "{\"error\":\"This salt belongs to another author.\"}"); return 1; }
        if (g_unlinked) { stub_json(s, 403, "{\"error\":\"link_required\"}"); return 1; }
        if (g_quota_scope) {
            stub_json(s, 403, "{\"error\":\"quota\",\"scope\":\"release\",\"limit\":4294967296,\"caps\":{\"release\":4294967296}}");
            return 1;
        }
        stub_send_ex(s, 201, "application/json", "{\"seq\":1,\"bytes\":10}", 20, 0);
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ helpers */

static sh_ws_sub g_sub;            /* a copy of the record's entry for SALT (its pointers are not kept) */
static int load(void)
{
    sh_ws_list l;
    const sh_ws_sub *s;
    int found = 0;
    memset(&g_sub, 0, sizeof g_sub);
    if (sh_ws_read(&l) >= 0 && (s = sh_ws_find(&l, SALT)) != NULL) {
        g_sub = *s;
        g_sub.name = NULL;
        g_sub.removed_roots = g_sub.changed_roots = NULL;
        g_sub.nremoved = s->nremoved;
        g_sub.nchanged = s->nchanged;
        found = 1;
    }
    sh_ws_list_free(&l);
    return found;
}

static int has_root(const char *list_root, int removed)
{
    sh_ws_list l;
    const sh_ws_sub *s;
    size_t i;
    int found = 0;
    if (sh_ws_read(&l) >= 0 && (s = sh_ws_find(&l, SALT)) != NULL) {
        char **r = removed ? s->removed_roots : s->changed_roots;
        size_t n = removed ? s->nremoved : s->nchanged;
        for (i = 0; i < n; i++) if (!strcmp(r[i], list_root)) found = 1;
    }
    sh_ws_list_free(&l);
    return found;
}

static int dir_of(int rel, char *out, size_t cap)
{
    char *d = sh_ws_release_dir(SALT, g_rel[rel].unit);
    if (!d) return 0;
    strcpy_s(out, cap, d);
    free(d);
    return 1;
}

static int folder_built(int rel)
{
    char d[MAX_PATH * 2], p[MAX_PATH * 2];
    if (!dir_of(rel, d, sizeof d)) return 0;
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\mod.json", d);
    if (!mt_exists(p)) return 0;
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\.build", d);
    return mt_exists(p);
}

static void clear_ro(const char *dir)
{
    char pat[MAX_PATH * 2];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    _snprintf_s(pat, sizeof pat, _TRUNCATE, "%s\\*", dir);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        char sub[MAX_PATH * 2];
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        _snprintf_s(sub, sizeof sub, _TRUNCATE, "%s\\%s", dir, fd.cFileName);
        SetFileAttributesA(sub, FILE_ATTRIBUTE_NORMAL);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) clear_ro(sub);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static void remove_release(int rel)
{
    char d[MAX_PATH * 2];
    if (!dir_of(rel, d, sizeof d)) return;
    clear_ro(d);
    mt_remove_tree(d);
}

static int sync_now(sh_ws_sync_stats *st)
{
    int rc = sh_ws_sync(NULL, st);
    return rc;
}

static int sync_on_lane(void)
{
    CHECK(sh_ws_sync_start());
    CHECK(modnet_bg_wait(20000));
    return !sh_ws_sync_running();
}

static int count_entries(const char *dir)
{
    char pat[MAX_PATH * 2];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    int n = 0;
    _snprintf_s(pat, sizeof pat, _TRUNCATE, "%s\\*", dir);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do { if (strcmp(fd.cFileName, ".") && strcmp(fd.cFileName, "..")) n++; } while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}

static char *notices(void) { return sh_ws_take_notices(); }

/* A local save placing `names` of SALT (a local row). */
static void write_map(const char *id, const char *const *names, size_t n)
{
    char text[2048], roots[1024] = "";
    size_t i;
    char dir[MAX_PATH * 2], path[MAX_PATH * 2];
    FILE *f = NULL;
    unsigned char *z;
    size_t len, at = 0, off;
    unsigned long a = 1, bsum = 0;
    for (i = 0; i < n; i++) {
        strcat_s(roots, sizeof roots, i ? ",\"" : "\"");
        strcat_s(roots, sizeof roots, names[i]);
        strcat_s(roots, sizeof roots, "\"");
    }
    _snprintf_s(text, sizeof text, _TRUNCATE,
                "{\"entities\":[{\"entityDef\":{\"className\":\"idInteractable\",\"inherit\":\"%s\"},\"uniqueId\":0}],"
                "\"snapmap-plus\":{\"format\":3,\"mods\":[{\"mod\":\"" SALT "\",\"name\":\"Crates\",\"size\":10,"
                "\"local\":true,\"roots\":[%s]}]}}", names[0], roots);
    len = strlen(text);
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\76561198000000001", g_saves);
    CreateDirectoryA(dir, NULL);
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\76561198000000001\\SNAPMAPS%s", g_saves, id);
    CreateDirectoryA(dir, NULL);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\game.details", dir);
    if (!fopen_s(&f, path, "wb") && f) { fprintf(f, "checksum=1\nitemId=\nmetadata={\"name\":\"Warehouse\"}\nmodified=0\n"); fclose(f); }
    z = (unsigned char *)malloc(len + 64);
    if (!z) return;
    memset(z, 0, 4);
    at = 4;
    z[at++] = 0x78;
    z[at++] = 0x01;
    z[at++] = 1;
    z[at++] = (unsigned char)(len & 0xff); z[at++] = (unsigned char)(len >> 8);
    z[at++] = (unsigned char)(~len & 0xff); z[at++] = (unsigned char)((~len >> 8) & 0xff);
    memcpy(z + at, text, len);
    at += len;
    for (off = 0; off < len; off++) { a = (a + (unsigned char)text[off]) % 65521; bsum = (bsum + a) % 65521; }
    a |= bsum << 16;
    z[at++] = (unsigned char)(a >> 24); z[at++] = (unsigned char)(a >> 16); z[at++] = (unsigned char)(a >> 8); z[at++] = (unsigned char)a;
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\map.decl", dir);
    if (!fopen_s(&f, path, "wb") && f) { fwrite(z, 1, at, f); fclose(f); }
    free(z);
}

/* A Mods tab request: its members and sentence (both freed by the caller). */
static int ui(int kind, const char *arg, char **message, char **members, int *changed)
{
    int ch = 0, r = sh_ws_ui(kind, arg, message, members, &ch);
    if (changed) *changed = ch;
    return r;
}

/* ------------------------------------------------------------------ tests */

static void test_words(void)
{
    char **removed = NULL, **changed = NULL;
    size_t nr = 0, nc = 0;
    printf("-- ids, versions and the Workshop's roots\n");
    CHECK(sh_ws_id_valid("wkshop01") && sh_ws_id_valid("a0000000"));
    CHECK(!sh_ws_id_valid("0kshop01") && !sh_ws_id_valid("wkshop0") && !sh_ws_id_valid("wkshop011") && !sh_ws_id_valid("Wkshop01"));
    sh_ws_set_product_version("dev");
    CHECK(sh_ws_product_ok("99.0.0"));        /* a local build is newer than every release */
    sh_ws_set_product_version("v1.2.0");
    CHECK(sh_ws_product_ok("") && sh_ws_product_ok(NULL) && sh_ws_product_ok("1.2.0") && sh_ws_product_ok("v1.1.9"));
    CHECK(!sh_ws_product_ok("1.3.0") && !sh_ws_product_ok("1.2.1") && !sh_ws_product_ok("2.0"));
    sh_ws_set_product_version(NULL);
    {
        static const char a[] =
            "{\"files\":[{\"path\":\"entities/crate.decl\",\"sha256\":\"11\"},{\"path\":\"entities/barrel.decl\",\"sha256\":\"22\"},"
            "{\"path\":\"decls/snapeditorentitydef/crate_row.decl\",\"sha256\":\"33\"},{\"path\":\"map-modules/palettes/x.decl\",\"sha256\":\"44\"},"
            "{\"path\":\"map-modules/rooms/hall.decl\",\"sha256\":\"55\"},{\"path\":\"rules/doors/rule.json\",\"sha256\":\"66\"},"
            "{\"path\":\"meshes/models/crate.bmodel\",\"sha256\":\"77\"},{\"path\":\"entities/old_lamp.decl\",\"sha256\":\"88\"}],"
            "\"game\":[{\"path\":\"generated/x\",\"at\":\"entities/stocky.decl\",\"sha256\":\"99\"}]}";
        static const char b[] =
            "{\"mod\":{\"renamed\":{\"entities/old_lamp\":\"entities/lamp\"}},"
            "\"files\":[{\"path\":\"entities/crate.decl\",\"sha256\":\"1x\"},"
            "{\"path\":\"decls/snapeditorentitydef/crate_row.decl\",\"sha256\":\"33\"},{\"path\":\"map-modules/palettes/x.decl\",\"sha256\":\"4x\"},"
            "{\"path\":\"map-modules/rooms/hall.decl\",\"sha256\":\"55\"},{\"path\":\"meshes/models/crate.bmodel\",\"sha256\":\"7x\"},"
            "{\"path\":\"entities/lamp.decl\",\"sha256\":\"88\"}],"
            "\"game\":[{\"path\":\"generated/x\",\"at\":\"entities/stocky.decl\",\"sha256\":\"99\"}]}";
        CHECK(sh_ws_compare(a, strlen(a), b, strlen(b), &removed, &nr, &changed, &nc));
        /* barrel and the rule are gone; crate changed; the renamed lamp is a change; a palette or a mesh is no root */
        CHECK(nr == 2 && !strcmp(removed[0], "entities/barrel") && !strcmp(removed[1], "rules/doors"));
        CHECK(nc == 2 && !strcmp(changed[0], "entities/crate") && !strcmp(changed[1], "entities/old_lamp"));
        sh_ws_roots_free(removed, nr);
        sh_ws_roots_free(changed, nc);
        /* a first release: nothing changed or removed */
        CHECK(sh_ws_compare(NULL, 0, b, strlen(b), &removed, &nr, &changed, &nc) && !nr && !nc);
    }
}

static void test_record_words(void)
{
    sh_ws_list l;
    const sh_ws_sub *s;
    printf("-- the record: the installer's entries read, unknown keys of a newer product kept out\n");
    sh_mb_record_lock(g_mods);
    CHECK(sh_mb_record_put(g_mods, SH_WS_SECTION,
                           "{\"cccccccc\":{\"state\":\"subscribed\",\"changed_at\":5,\"name\":\"Caf\\u00e9 \\\"props\\\"\",\"updates\":\"auto\"},"
                           "\"BAD\":{\"state\":\"subscribed\"},\"dddddddd\":7}"));
    sh_mb_record_unlock();
    CHECK(sh_ws_read(&l) == 1 && l.count == 1);
    s = sh_ws_find(&l, "cccccccc");
    CHECK(s && s->subscribed && s->changed_at == 5 && !s->ask && s->name && !strcmp(s->name, "Caf\xc3\xa9 \"props\"") && !s->active.seq);
    sh_ws_list_free(&l);
    CHECK(sh_ws_set_ask("cccccccc", 1) == 1);
    CHECK(sh_ws_read(&l) == 1 && (s = sh_ws_find(&l, "cccccccc")) && s->ask && !strcmp(s->name, "Caf\xc3\xa9 \"props\""));
    sh_ws_list_free(&l);
    CHECK(sh_ws_unsubscribe("cccccccc") == 1);
    CHECK(sh_ws_read(&l) == 1 && (s = sh_ws_find(&l, "cccccccc")) && !s->subscribed && s->changed_at == g_now);
    sh_ws_list_free(&l);
    /* a section that does not read is never replaced */
    sh_mb_record_lock(g_mods);
    CHECK(sh_mb_record_put(g_mods, SH_WS_SECTION, "[1,2]"));
    sh_mb_record_unlock();
    CHECK(sh_ws_read(&l) == -1);
    CHECK(sh_ws_subscribe(SALT, "Crates") == -1);
    sh_mb_record_lock(g_mods);
    CHECK(sh_mb_record_put(g_mods, SH_WS_SECTION, NULL));
    sh_mb_record_unlock();
}

static void test_subscribe_and_sync(void)
{
    sh_ws_sync_stats st;
    char d[MAX_PATH * 2], p[MAX_PATH * 2], *n;
    DWORD attrs;
    printf("-- subscribe, the first sync, the boot's promotion\n");
    CHECK(sh_ws_subscribe(SALT, "Crates") == 1);
    CHECK(sh_ws_subscribe(SALT, "Crates") == 0);
    CHECK(load() && g_sub.subscribed && !g_sub.active.seq);
    /* a sync with no release yet: the heads only */
    g_head = -1;
    g_heads_requests = 0;
    CHECK(sync_now(&st) == MODNET_OK && st.heads == 1 && !st.staged && g_heads_requests == 1);
    CHECK(load() && g_sub.listing == SH_WS_MISSING);
    g_head = 0;
    g_blob_gets = g_range_gets = 0;
    CHECK(sync_now(&st) == MODNET_OK && st.staged == 1 && st.downloaded_units == 1 && !st.breaking);
    CHECK(g_range_gets >= 2 && g_blob_gets >= 3);
    CHECK(load() && g_sub.staged.seq == 1 && !strcmp(g_sub.staged.unit, g_rel[0].unit) && !g_sub.active.seq &&
          g_sub.listing == SH_WS_LISTED);
    CHECK(folder_built(0));
    /* the release folder is read-only links to the cache, with a real mod.json */
    CHECK(dir_of(0, d, sizeof d));
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\entities\\crate.decl", d);
    attrs = GetFileAttributesA(p);
    CHECK(attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY));
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\mod.json", d);
    n = (char *)sh_mb_read_file(p, 1u << 20, NULL);
    CHECK(n && strstr(n, "\"Crates\"") && strstr(n, SALT));
    free(n);
    /* a second sync: nothing new, nothing downloaded */
    g_blob_gets = g_range_gets = 0;
    CHECK(sync_now(&st) == MODNET_OK && !st.staged && !g_blob_gets && !g_range_gets);
    /* subscribing never writes to mods\ but the record */
    CHECK(count_entries(g_mods) == 1);
    /* the boot: the staged release becomes active in one write */
    CHECK(sh_ws_boot() == 1);
    CHECK(load() && g_sub.active.seq == 1 && !g_sub.staged.seq && !g_sub.previous.seq);
    CHECK(sh_ws_each_active(NULL, NULL) == 1);
}

/* A subscriber has cleared the entire content cache after installing release 1. */
static void test_workshop_pin(void)
{
    char d[MAX_PATH * 2], path[MAX_PATH * 2];
    sh_modmanifest_row row = {0};
    sh_modmanifest_list list = {0};
    sh_modpin_row_result pr = {0};
    sh_modserve_hit hit = {0};
    sh_cache_sweep_stats preview;
    const char *req = "generated/decls/entitydef/mods/" SALT "/crate.decl";
    const char *pins[] = {row.build};
    unsigned char *buf = NULL, *expected;
    size_t len = 0, n = 0;
    int complete = 0, gets = g_blob_gets, ranges = g_range_gets;
    CHECK(dir_of(0, d, sizeof d));
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\entities\\crate.decl", d);
    expected = sh_mb_read_file(path, 1u << 20, &n);
    sh_modserve_set_workshop_source(sh_ws_each_active);
    sh_modserve_set_blob_source(sh_cache_file_source, sh_cache_local_changed);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(g_mods) >= 1);
    sh_modpin_set_game(game_where, NULL);
    strcpy_s(row.salt, sizeof row.salt, SALT);
    strcpy_s(row.build, sizeof row.build, SH_MODMANIFEST_LOCAL_BUILD);
    CHECK(sh_modmanifest_row_add_name(&row, "mods/" SALT "/crate"));
    CHECK(sh_modpin_publish_row(&row, &pr) == SH_MODPIN_PINNED);
    CHECK(sh_modmanifest_list_add(&list, &row));
    sh_cache_note_rows(&list, NULL, 0);
    CHECK(sh_cache_prepare(row.build, NULL) == 0);
    CHECK(sh_cache_composed(row.build, &complete) && complete);
    CHECK(g_blob_gets == gets && g_range_gets == ranges);
    sh_cache_preview_clear(&preview);
    CHECK(!preview.bytes_removed && !preview.bytes_kept);
    CHECK(sh_modserve_index_build(g_mods) >= 1);
    (void)sh_modserve_scope_set(pins, 1, 1);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
    CHECK(sh_modserve_lookup(req, &hit) && !strcmp(hit.bundle_hash, row.build) && strstr(hit.disk_path, d));
    CHECK(sh_modserve_open(req, &buf, &len) == 1 && expected && n && len == n && !memcmp(buf, expected, n));
    if (buf) HeapFree(GetProcessHeap(), 0, buf);
    free(expected);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    (void)sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(0);
    sh_modserve_set_workshop_source(NULL);
    sh_modserve_set_blob_source(NULL, NULL);
    sh_modpin_set_game(NULL, NULL);
    sh_modmanifest_row_free(&row);
    sh_modmanifest_list_free(&list);
    free(pr.why);
}

static void test_recovery(void)
{
    char d[MAX_PATH * 2], part[MAX_PATH * 2];
    sh_ws_sync_stats st;
    printf("-- a deleted folder is no unsubscribe; a crash's leftovers go\n");
    remove_release(0);
    CHECK(!folder_built(0) && sh_ws_each_active(NULL, NULL) == 0);
    CHECK(sh_ws_boot() == 0);                 /* linked again from the cache: no record change */
    CHECK(folder_built(0) && load() && g_sub.subscribed && g_sub.active.seq == 1);
    /* a half-made folder of a crashed process, beside the release */
    CHECK(dir_of(0, d, sizeof d));
    _snprintf_s(part, sizeof part, _TRUNCATE, "%s.part-99999", d);
    CreateDirectoryA(part, NULL);
    mt_write(part, "mod.json", "{}");
    CHECK(mt_exists(part));
    (void)sh_ws_boot();
    CHECK(!mt_exists(part) && folder_built(0));
    /* the folder and the cache's files gone: the boot cannot link it; the sync downloads it again */
    remove_release(0);
    {
        sh_cache_sweep_stats sw;
        sh_cache_set_held_releases(NULL);
        memset(&sw, 0, sizeof sw);
        CHECK(sh_cache_sweep_kept(1, &sw));
        size_t gone = 0;
        CHECK(!sh_cache_manifest(g_rel[0].unit, &gone));
    }
    (void)sh_ws_boot();
    CHECK(!folder_built(0) && load() && g_sub.subscribed && g_sub.active.seq == 1);
    g_blob_gets = 0;
    CHECK(sync_now(&st) == MODNET_OK && g_blob_gets >= 3);
    CHECK(folder_built(0));
    /* A complete folder owns its links. Clear cache can remove the other names and the manifest. */
    sh_cache_set_held_releases(sh_ws_held);
    {
        sh_cache_sweep_stats sw;
        sh_cache_sweep_stats preview;
        char p[MAX_PATH * 2];
        sh_cache_preview_clear(&preview);
        CHECK(!preview.unreadable && preview.bytes_removed > 0 && preview.bytes_kept == 0);
        CHECK(sh_cache_sweep_kept(1, &sw) && sw.bytes_removed == preview.bytes_removed && !sw.bytes_kept);
        CHECK(!sh_cache_manifest_exists(g_rel[0].unit) && folder_built(0));
        CHECK(dir_of(0, d, sizeof d));
        _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\entities\\crate.decl", d);
        CHECK(mt_exists(p) && (GetFileAttributesA(p) & FILE_ATTRIBUTE_READONLY));
    }
}

static void test_harmless_update(void)
{
    char *t;
    int r2;
    printf("-- a harmless update: staged, ready in the editor, swapped in the menus; a rename's alias\n");
    add_object(g_author, SALT, "lamp", NULL);
    write_modjson(g_author, SALT, "Crates", "  \"renamed\": { \"entities/old_crate\": \"entities/crate\" },\n");
    r2 = release_now();
    CHECK(r2 == 1);
    g_head = r2;
    g_rescans = 0;
    CHECK(sync_on_lane());
    CHECK(load() && g_sub.staged.seq == 2 && !g_sub.breaking && g_sub.active.seq == 1);
    /* Play, a lobby, a match: nothing moves */
    g_where = SH_WS_SAFE_NEVER;
    CHECK(sh_ws_poll() == 0 && load() && g_sub.active.seq == 1);
    /* the editor shows a map: "ready", once */
    g_where = SH_WS_SAFE_EDITOR;
    CHECK(sh_ws_poll() == 0 && load() && g_sub.active.seq == 1);
    t = notices();
    CHECK(t && strstr(t, "Crates release 2 is ready."));
    free(t);
    CHECK(sh_ws_poll() == 0);
    t = notices();
    CHECK(!t);
    free(t);
    /* the menus: the swap, then the Refresh path */
    g_where = SH_WS_SAFE_MENU;
    CHECK(sh_ws_poll() == 1 && g_rescans == 1);
    CHECK(load() && g_sub.active.seq == 2 && g_sub.previous.seq == 1 && !g_sub.staged.seq);
    CHECK(sh_ws_poll() == 0);   /* once per sync */
    CHECK(folder_built(0) && folder_built(1));
    /* the rename: the release folder serves the old name through an alias the author never wrote */
    {
        char d[MAX_PATH * 2], p[MAX_PATH * 2];
        CHECK(dir_of(r2, d, sizeof d));
        _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\entities\\old_crate.decl", d);
        t = (char *)sh_mb_read_file(p, 1u << 20, NULL);
        CHECK(t && strstr(t, "inherit = \"mods/" SALT "/crate\";"));
        free(t);
    }
    {
        sh_modmanifest_list rows;
        sh_modmanifest_row row;
        char *names[1];
        memset(&rows, 0, sizeof rows);
        memset(&row, 0, sizeof row);
        strcpy_s(row.salt, sizeof row.salt, SALT);
        names[0] = "mods/" SALT "/old_crate";
        row.names = names;
        row.name_count = 1;
        rows.rows = &row;
        rows.count = 1;
        CHECK(sh_ws_map_loaded(&rows, NULL, 0) == 1);
        t = notices();
        CHECK(t && strstr(t, "Crates renamed 1 object this map places"));
        free(t);
        names[0] = "mods/" SALT "/crate";
        CHECK(sh_ws_map_loaded(&rows, NULL, 0) == 0);
        /* truncated module prefix without trailing slash must not read out of bounds */
        names[0] = "maps/modules/mods/" SALT;
        CHECK(sh_ws_map_loaded(&rows, NULL, 0) == 0);
    }
}

static char *pin_folder_for(void *ctx, const sh_modmanifest_row *row)
{
    (void)row;
    return ctx ? _strdup((const char *)ctx) : NULL;
}

static void test_brake(void)
{
    const char *placed[] = { "mods/" SALT "/barrel", "mods/" SALT "/crate" };
    sh_ws_sync_stats st;
    sh_ws_impacts im;
    char *why = NULL;
    int r3, r4;
    printf("-- the brake: a release that removes what a map places waits for the player\n");
    write_map("0123456789ABCDEF0123", placed, 2);
    drop_object(g_author, "barrel");
    add_object(g_author, SALT, "crate", "\t\tcolor = \"1 0 0\";\n");
    r3 = release_now();
    CHECK(r3 == 2);
    g_head = r3;
    CHECK(sync_now(&st) == MODNET_OK && st.staged == 1 && st.breaking == 1);
    CHECK(load() && g_sub.staged.seq == 3 && g_sub.breaking);
    CHECK(has_root("entities/barrel", 1) && has_root("entities/crate", 0));
    /* the boot and the menus leave a breaking release staged */
    CHECK(sh_ws_boot() == 0 && load() && g_sub.active.seq == 2 && g_sub.staged.seq == 3);
    CHECK(sync_on_lane() && sh_ws_poll() == 0 && load() && g_sub.active.seq == 2);
    /* the Mods tab: the state sentence counts what the maps place, the impact lists them */
    {
        char *msg = NULL, *mem = NULL;
        int ch = 0;
        CHECK(ui(SH_WS_UI_READ, "list", &msg, &mem, &ch) == 1 && !ch && mem);
        CHECK(mem && strstr(mem, "\"state\":\"affects\"") &&
              strstr(mem, "Crates release 3 changes 1 object and removes 1 that your maps place. See the list."));
        CHECK(mem && strstr(mem, "\"breaking\":true") && strstr(mem, "\"canUpdate\":true") && strstr(mem, "\"linked\":false"));
        free(msg); free(mem); msg = mem = NULL;
        CHECK(ui(SH_WS_UI_READ, "impact\t" SALT, &msg, &mem, NULL) == 1 && mem &&
              strstr(mem, "\"maps\":[{\"map\":\"Warehouse\",\"removed\":true,\"objects\":[") &&
              strstr(mem, "\"release\":2,\"staged\":3"));
        free(msg); free(mem); msg = mem = NULL;
        CHECK(ui(SH_WS_UI_READ, "unsubscribePreview\t" SALT, &msg, &mem, NULL) == 1 && mem && strstr(mem, "Warehouse"));
        free(msg); free(mem); msg = mem = NULL;
        CHECK(ui(SH_WS_UI_READ, "impact\tzzzzzzzz", &msg, &mem, NULL) == 0 && msg && strstr(msg, "not subscribed"));
        free(msg); free(mem); msg = mem = NULL;
        CHECK(ui(SH_WS_UI_MAP, "keep\t" SALT, &msg, &mem, &ch) == 1 && !ch && strstr(msg, "does not place"));
        free(msg); free(mem); msg = mem = NULL;
        CHECK(ui(SH_WS_UI_READ, "nonsense", &msg, &mem, NULL) == 0 && msg && msg[0]);
        free(msg); free(mem);
        /* the published map pins release 2 */
        {
            const char *salts[] = { SALT, OTHER };
            CHECK(sh_ws_note_published("0123456789ABCDEF0123", salts, 2) == 1);
            CHECK(sh_ws_note_published("0123456789ABCDEF0123", salts, 2) == 0);   /* already so */
            CHECK(sh_ws_note_published("not an id!", salts, 2) == 0);
        }
    }
    /* the impact: the map and what it places */
    {
        const char *roots[] = { "entities/barrel", "entities/crate" };
        const char *removed[] = { "entities/barrel" };
        CHECK(sh_ws_maps_placing(SALT, roots, 2, removed, 1, &im) == 1);
        CHECK(im.count == 1 && !strcmp(im.maps[0].map, "Warehouse") && im.maps[0].removed && im.maps[0].nobjects == 2);
        sh_ws_impacts_free(&im);
        /* Unsubscribe's list: every object of the mod */
        CHECK(sh_ws_maps_placing(SALT, NULL, 0, NULL, 0, &im) == 1 && !im.maps[0].removed);
        sh_ws_impacts_free(&im);
    }
    /* Active, previous and staged are all built. Only a missing folder needs its unit held. */
    {
        char (*held)[MODNET_HASH_HEX + 1] = NULL;
        CHECK(sh_ws_held(&held) == 0);
        free(held);
        remove_release(0);
        CHECK(sh_ws_held(&held) == 1 && held && !strcmp(held[0], g_rel[0].unit));
        free(held);
    }
    /* Update (the Mods tab's): the staged release becomes active; what it removed stands in */
    {
        char *msg = NULL, *mem = NULL;
        int ch = 0;
        g_rescans = 0;
        CHECK(ui(SH_WS_UI_CHANGE, "update\t" SALT, &msg, &mem, &ch) == 1 && ch && !strcmp(msg, "Updated.") && g_rescans == 1);
        free(msg); free(mem); msg = mem = NULL;
        /* the published map still uses release 2; release 3 is available */
        CHECK(ui(SH_WS_UI_READ, "list", &msg, &mem, NULL) == 1 && mem &&
              strstr(mem, "\"published\":[{\"map\":\"Warehouse\",\"mod\":\"Crates\",\"uses\":2,\"latest\":3}]") &&
              strstr(mem, "Crates is up to date (release 3)."));
        free(msg); free(mem);
    }
    CHECK(load() && g_sub.active.seq == 3 && g_sub.previous.seq == 2 && !g_sub.staged.seq && !g_sub.breaking);
    CHECK(sh_ws_update_now(SALT, &why) == -1 && why && strstr(why, "no newer release"));
    free(why); why = NULL;
    /* Roll back: active and previous swap; automatic updates wait for a release newer than 3 */
    CHECK(sh_ws_roll_back(SALT, &why) == 1 && !why);
    CHECK(load() && g_sub.active.seq == 2 && g_sub.previous.seq == 3 && g_sub.paused_seq == 3);
    {
        char *msg = NULL, *mem = NULL;
        CHECK(ui(SH_WS_UI_READ, "list", &msg, &mem, NULL) == 1 && mem &&
              strstr(mem, "Crates is rolled back to release 2. Automatic updates wait for a newer release.") &&
              strstr(mem, "\"canRollBack\":true") && strstr(mem, "\"published\":[{"));
        free(msg); free(mem);
    }
    CHECK(sync_now(&st) == MODNET_OK && !st.staged && load() && !g_sub.staged.seq);
    (void)sh_ws_boot();
    CHECK(folder_built(r3) && folder_built(1) && !folder_built(0));   /* release 1 is no longer kept */
    /* a newer release: staged again (breaking against release 2) */
    add_object(g_author, SALT, "chair", NULL);
    r4 = release_now();
    g_head = r4;
    CHECK(sync_now(&st) == MODNET_OK && st.staged == 1);
    CHECK(load() && g_sub.staged.seq == 4 && g_sub.breaking);
    /* ask: every update waits (the Mods tab's switch) */
    {
        char *msg = NULL, *mem = NULL;
        CHECK(ui(SH_WS_UI_CHANGE, "ask\t" SALT "\t1", &msg, &mem, NULL) == 1);
        free(msg); free(mem); msg = mem = NULL;
        CHECK(load() && g_sub.ask);
        /* browse: the store's page, as it answered */
        g_browse_gets = 0;
        CHECK(ui(SH_WS_UI_READ, "browse\tcrates", &msg, &mem, NULL) == 1 && mem && g_browse_gets == 1 &&
              strstr(mem, ",\"browse\":{\"mods\":[{\"id\":\"" SALT "\"") && strstr(g_browse_path, "q=crates"));
        free(msg); free(mem);
    }
    CHECK(sh_ws_update_now(SALT, &why) == 1);
    CHECK(load() && g_sub.active.seq == 4 && g_sub.ask && g_sub.paused_seq == 0);
    CHECK(sh_ws_set_ask(SALT, 0) == 1);
    /* no open map: nothing is kept */
    CHECK(sh_ws_keep_open_map(SALT, &why) == 0);
    /* Keep the open map on active release when the map has TWO local mods: ONLY SALT becomes pinned, OTHER stays local! */
    {
        sh_modmanifest_row r1, r2;
        sh_modmanifest_list cur;
        char d[MAX_PATH * 2];
        const char *kept_names[] = { "mods/" SALT "/crate" };
        memset(&r1, 0, sizeof r1);
        memset(&r2, 0, sizeof r2);
        memset(&cur, 0, sizeof cur);
        strcpy_s(r1.salt, sizeof r1.salt, SALT);
        strcpy_s(r1.build, sizeof r1.build, SH_MODMANIFEST_LOCAL_BUILD);
        CHECK(sh_modmanifest_row_add_name(&r1, "mods/" SALT "/crate"));
        strcpy_s(r2.salt, sizeof r2.salt, OTHER);
        strcpy_s(r2.build, sizeof r2.build, SH_MODMANIFEST_LOCAL_BUILD);
        CHECK(sh_modmanifest_row_add_name(&r2, "mods/" OTHER "/thing"));
        sh_modmanifest_reset();
        CHECK(sh_modmanifest_current_add_row(&r1) == 1);
        CHECK(sh_modmanifest_current_add_row(&r2) == 1);
        sh_modmanifest_row_free(&r1);
        sh_modmanifest_row_free(&r2);
        CHECK(dir_of(r4, d, sizeof d));
        {
            /* modpin's folder + game hooks return the active release folder for SALT */
            sh_modpin_set_folder(pin_folder_for, d);
            sh_modpin_set_game(game_where, NULL);
            CHECK(sh_ws_keep_open_map(SALT, &why) == 1 && !why);
            sh_modpin_set_folder(NULL, NULL);
            sh_modpin_set_game(NULL, NULL);
        }
        CHECK(sh_modmanifest_current(&cur) == 2);
        CHECK(!strcmp(cur.rows[0].salt, SALT) && cur.rows[0].pinned && cur.rows[0].unit_count >= 1);
        CHECK(!strcmp(cur.rows[1].salt, OTHER) && !cur.rows[1].pinned &&
              !strcmp(cur.rows[1].build, SH_MODMANIFEST_LOCAL_BUILD));
        /* reversible via sh_modmanifest_current_make_local */
        CHECK(sh_modmanifest_current_make_local(SALT, SH_MODMANIFEST_LOCAL_BUILD, kept_names, 1) == 1);
        sh_modmanifest_list_free(&cur);
        CHECK(sh_modmanifest_current(&cur) == 2 && !cur.rows[0].pinned && !cur.rows[1].pinned);
        sh_modmanifest_list_free(&cur);
        sh_modmanifest_reset();
    }
    /* Map Rules (rule/<id> -> rules/<id>) are detected by sh_ws_maps_placing for the brake and Unsubscribe */
    {
        char rdir[MAX_PATH * 2];
        const char *rule_placed[] = { "rule/hardcore" };
        const char *rule_roots[] = { "rules/hardcore" };
        sh_ws_impacts rim;
        write_map("11223344556677889900", rule_placed, 1);
        CHECK(sh_ws_maps_placing(SALT, rule_roots, 1, rule_roots, 1, &rim) == 1);
        CHECK(rim.count == 1 && !strcmp(rim.maps[0].map, "Warehouse") && rim.maps[0].removed &&
              rim.maps[0].nobjects == 1 && !strcmp(rim.maps[0].objects[0], "rules/hardcore"));
        sh_ws_impacts_free(&rim);
        _snprintf_s(rdir, sizeof rdir, _TRUNCATE, "%s\\76561198000000001\\SNAPMAPS11223344556677889900", g_saves);
        mt_remove_tree(rdir);
    }
}

static void test_guards_and_takedowns(void)
{
    sh_ws_sync_stats st;
    char *t;
    int r5;
    printf("-- product_min, unpublished, removed\n");
    add_object(g_author, SALT, "table", NULL);
    r5 = release_now();
    g_head = r5;
    g_product_min = "99.0.0";
    sh_ws_set_product_version("1.0.0");
    CHECK(sync_now(&st) == MODNET_OK && !st.staged && st.too_new == 1);
    CHECK(load() && !g_sub.staged.seq && !strcmp(g_sub.product_min, "99.0.0") && g_sub.active.seq == 4);
    t = notices();
    CHECK(t && strstr(t, "needs a newer Snapmap+"));
    free(t);
    g_product_min = "";
    sh_ws_set_product_version(NULL);
    /* unpublished: the release this computer has is kept */
    g_state = "unpublished";
    CHECK(sync_now(&st) == MODNET_OK && st.unpublished == 1 && !st.staged);
    CHECK(load() && g_sub.listing == SH_WS_UNPUBLISHED && g_sub.active.seq == 4 && !g_sub.product_min[0]);
    t = notices();
    CHECK(t && strstr(t, "Crates is no longer on the Workshop. You keep release 4."));
    free(t);
    CHECK(sh_ws_each_active(NULL, NULL) == 1);
    /* The same disappearance reported as missing is not another notice. */
    g_head = -1;
    CHECK(sync_now(&st) == MODNET_OK && st.unpublished == 1 && !notices());
    CHECK(load() && !g_sub.turn_off && g_sub.active.seq == 4 && g_sub.listing == SH_WS_MISSING);
    {
        const char *state = NULL;
        char *why = NULL;
        t = sh_ws_state_sentence(&g_sub, &state);
        CHECK(t && !strcmp(state, "unpublished") && strstr(t, "You keep release 4."));
        free(t);
        /* Rollback, a fresh disappearance, then a new v1 with the same salt. */
        g_state = "listed";
        g_head = 3;
        CHECK(sync_now(&st) == MODNET_OK && !st.staged);
        CHECK(sh_ws_roll_back(SALT, &why) == 1 && load() && g_sub.paused_seq == 4);
        g_head = -1;
        CHECK(sync_now(&st) == MODNET_OK && st.unpublished == 1);
        CHECK(load() && !g_sub.paused_seq && !g_sub.turn_off && g_sub.active.seq == 2);
        t = notices();
        CHECK(t && strstr(t, "You keep release 2."));
        free(t);
        CHECK(sync_now(&st) == MODNET_OK && !notices());
        g_head = r5;
        g_rel[r5].seq = 1;
        CHECK(sync_now(&st) == MODNET_OK && st.staged == 1);
        CHECK(sh_ws_update_now(SALT, &why) == 1 && load() && g_sub.active.seq == 1 &&
              !strcmp(g_sub.active.unit, g_rel[r5].unit));
        /* If the listing vanished between polls, a lower sequence with a new unit also resumes updates. */
        g_rel[r5].seq = 5;
        g_head = 3;
        CHECK(sync_now(&st) == MODNET_OK && st.staged == 1);
        CHECK(sh_ws_update_now(SALT, &why) == 1 && sh_ws_roll_back(SALT, &why) == 1);
        CHECK(load() && g_sub.paused_seq == 4);
        g_head = r5;
        g_rel[r5].seq = 1;
        CHECK(sync_now(&st) == MODNET_OK && !st.staged && load() && g_sub.paused_seq == 4);
        g_head = 0;
        CHECK(sync_now(&st) == MODNET_OK && st.staged == 1 && load() && !g_sub.paused_seq);
        CHECK(sh_ws_update_now(SALT, &why) == 1 && load() && !strcmp(g_sub.active.unit, g_rel[0].unit));
        g_rel[r5].seq = 5;
        g_head = 3;
        CHECK(sync_now(&st) == MODNET_OK && st.staged == 1 && sh_ws_update_now(SALT, &why) == 1);
        free(why);
    }
    /* removed: off at the next safe point, folders gone */
    g_state = "removed";
    CHECK(sync_on_lane());
    CHECK(load() && g_sub.turn_off && g_sub.active.seq == 4);
    g_where = SH_WS_SAFE_EDITOR;
    CHECK(sh_ws_poll() == 0 && load() && g_sub.turn_off);
    g_where = SH_WS_SAFE_MENU;
    CHECK(sh_ws_poll() == 1);
    CHECK(load() && !g_sub.turn_off && !g_sub.active.seq && !g_sub.previous.seq && g_sub.subscribed);
    CHECK(sh_ws_each_active(NULL, NULL) == 0 && !folder_built(3));
    t = notices();
    CHECK(t && strstr(t, "Crates was removed from the Workshop and turned off on this computer."));
    free(t);
    g_state = "listed";
}

static void test_archive(void)
{
    sh_ws_sync_stats st;
    char name[16];
    int i, r;
    printf("-- more than 64 files lacking: one archive of them (a mask), each checked\n");
    for (i = 0; i < 35; i++) {
        _snprintf_s(name, sizeof name, _TRUNCATE, "prop%02d", i);
        add_object(g_author, SALT, name, NULL);
    }
    r = release_now();
    g_head = r;
    g_archive_gets = g_blob_gets = 0;
    CHECK(sync_now(&st) == MODNET_OK && st.staged == 1);
    CHECK(g_archive_gets == 1 && g_blob_gets == 0);
    CHECK(load() && g_sub.staged.seq == r + 1 && folder_built(r));
    CHECK(sh_ws_boot() == 1 && load() && g_sub.active.seq == r + 1);
}

static void test_outside_subscription(void)
{
    int before, where = g_where;
    printf("-- a subscription the installer records while DOOM runs downloads from the frame's poll\n");
    CHECK(sync_on_lane());
    (void)sh_ws_poll();
    g_now += 15000;
    before = g_heads_requests;
    (void)sh_ws_poll();                        /* nothing new: no sync */
    CHECK(g_heads_requests == before && !sh_ws_sync_running());
    CHECK(sh_ws_subscribe("dddddddd", "Doors") == 1);   /* as snapmap-plus.exe url "snapmapplus://subscribe/..." writes it */
    (void)sh_ws_poll();                        /* within 15 s of the last look: waits */
    CHECK(g_heads_requests == before && !sh_ws_sync_running());
    g_now += 15000;
    g_where = SH_WS_SAFE_NEVER;
    (void)sh_ws_poll();                        /* in Play: waits */
    CHECK(g_heads_requests == before && !sh_ws_sync_running());
    g_now += 15000;
    g_where = SH_WS_SAFE_MENU;
    (void)sh_ws_poll();
    CHECK(modnet_bg_wait(20000) && g_heads_requests == before + 1);
    g_now += 15000;
    (void)sh_ws_poll();                        /* the sync was for it: no other */
    CHECK(modnet_bg_wait(20000) && g_heads_requests == before + 1);
    CHECK(sh_ws_unsubscribe("dddddddd") == 1);
    (void)sh_ws_poll();
    g_where = where;
}

static void test_account(void)
{
    sh_ws_link link;
    sh_ws_sync_stats st;
    sh_ws_list l;
    const sh_ws_sub *s;
    char *why = NULL;
    printf("-- Link this PC, then the account's subscriptions merged both ways\n");
    CHECK(!sh_ws_linked());
    CHECK(sh_ws_link_start("Desktop PC", &link, NULL, &why) == 1 && !why);
    CHECK(!strcmp(link.user_code, "ABCD-EFGH") && link.interval == 5 && !strcmp(g_opened, "https://www.snapmapplus.com/link"));
    CHECK(sh_ws_link_poll(&link, NULL, &why) == 1 && sh_ws_linked());
    sh_ws_link_free(&link);
    /* the account: OTHER subscribed later elsewhere; SALT unsubscribed earlier than this computer subscribed */
    _snprintf_s(g_account, sizeof g_account, _TRUNCATE,
                "{\"subscriptions\":[{\"mod\":\"" OTHER "\",\"state\":\"subscribed\",\"changed_at\":%lld},"
                "{\"mod\":\"" SALT "\",\"state\":\"unsubscribed\",\"changed_at\":1}]}", g_now + 5);
    g_account_post[0] = 0;
    g_head = 0;
    CHECK(sync_now(&st) == MODNET_OK && st.linked && st.merged_in == 1 && st.merged_out == 1);
    CHECK(sh_ws_read(&l) == 1);
    s = sh_ws_find(&l, OTHER);
    CHECK(s && s->subscribed && s->changed_at == g_now + 5);
    s = sh_ws_find(&l, SALT);
    CHECK(s && s->subscribed);
    sh_ws_list_free(&l);
    CHECK(strstr(g_account_post, "\"mod\":\"" SALT "\",\"state\":\"subscribed\"") && !strstr(g_account_post, OTHER));
    /* a tie: the unsubscribe wins */
    _snprintf_s(g_account, sizeof g_account, _TRUNCATE,
                "{\"subscriptions\":[{\"mod\":\"" OTHER "\",\"state\":\"unsubscribed\",\"changed_at\":%lld}]}", g_now + 5);
    CHECK(sync_now(&st) == MODNET_OK && st.merged_in == 1);
    CHECK(sh_ws_read(&l) == 1 && (s = sh_ws_find(&l, OTHER)) && !s->subscribed);
    sh_ws_list_free(&l);
    strcpy_s(g_account, sizeof g_account, "{\"subscriptions\":[]}");
}

static void test_copies(void)
{
    char *name = NULL, *why = NULL, p[MAX_PATH * 2];
    printf("-- Make my own copy, Edit this mod here, Unsubscribe\n");
    /* the account's sync staged release 1 again (the store's head went back): the player takes it */
    CHECK(load() && g_sub.staged.seq == 1);
    CHECK(sh_ws_update_now(SALT, &why) == 1);
    CHECK(load() && g_sub.active.seq == 1 && folder_built(0));
    CHECK(sh_ws_make_copy(SALT, &name, &why) == 1);
    if (why) { fprintf(stderr, "copy: %s\n", why); free(why); why = NULL; }
    CHECK(name && !strcmp(name, "Crates (my copy)"));
    if (name) {
        sh_mb_bundle cb;
        char cdir[MAX_PATH * 2], cfile[MAX_PATH * 2];
        BY_HANDLE_FILE_INFORMATION fi;
        HANDLE hf;
        DWORD attrs;
        _snprintf_s(cdir, sizeof cdir, _TRUNCATE, "%s\\%s", g_mods, name);
        _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\mod.json", cdir);
        CHECK(mt_exists(p));
        /* #103 #5: copied mod folder is built immediately so it serves without manual Refresh */
        memset(&cb, 0, sizeof cb);
        CHECK(sh_mb_load_folder(cdir, &cb) && !cb.errors);
        sh_mb_free(&cb);
        /* #103 #1: copied files are independent writable copies (NOT hardlinked to cache\content\files\) */
        _snprintf_s(cfile, sizeof cfile, _TRUNCATE, "%s\\entities\\crate.decl", cdir);
        attrs = GetFileAttributesA(cfile);
        CHECK(attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_READONLY));
        hf = CreateFileA(cfile, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
        CHECK(hf != INVALID_HANDLE_VALUE && GetFileInformationByHandle(hf, &fi) && fi.nNumberOfLinks == 1);
        if (hf != INVALID_HANDLE_VALUE) CloseHandle(hf);
    }
    free(name); name = NULL;
    /* not the author's computer: refused */
    CHECK(sh_ws_edit_here(SALT, &name, &why) == 0 && why && strstr(why, "make your own copy"));
    free(why); why = NULL;
    {
        char *json = NULL, *at, *next;
        sh_mb_record_lock(g_mods);
        CHECK(sh_mb_record_get(g_mods, SH_WS_SECTION, &json) == 1);
        at = json ? strstr(json, "\"" SALT "\":{") : NULL;
        next = at ? sh_textf("%.*s\"owned\":1,%s", (int)(at - json + 12), json, at + 12) : NULL;
        CHECK(next && sh_mb_record_put(g_mods, SH_WS_SECTION, next));
        sh_mb_record_unlock();
        free(json);
        free(next);
    }
    CHECK(sh_ws_edit_here(SALT, &name, &why) == 1);
    if (why) { fprintf(stderr, "edit here: %s\n", why); free(why); why = NULL; }
    if (name && strcmp(name, "Crates")) fprintf(stderr, "edit here named %s\n", name);
    CHECK(name && !strcmp(name, "Crates"));
    free(name); name = NULL;
    /* Unsubscribe: the folders go; the record keeps a tombstone for the account */
    g_now += 1000;
    CHECK(sh_ws_unsubscribe(SALT) == 1);
    CHECK(load() && !g_sub.subscribed && g_sub.changed_at == g_now && !g_sub.active.seq);
    _snprintf_s(p, sizeof p, _TRUNCATE, "%s\\" SALT, g_ws);
    CHECK(!mt_exists(p));
    CHECK(sh_ws_unsubscribe(SALT) == 0);
}

static void test_publish(void)
{
    char folder[MAX_PATH * 2], *why = NULL;
    sh_ws_publish_result res;
    sh_mb_bundle b;
    const char *salt2 = "pubsalt1";
    sh_ws_list l;
    const sh_ws_sub *s;
    printf("-- Publish to the Workshop: a salt another author holds takes a new one\n");
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\Mine", g_mods);
    add_object(folder, salt2, "stool", NULL);
    write_modjson(folder, salt2, "Mine", NULL);
    memset(&b, 0, sizeof b);
    CHECK(sh_mb_build(folder, salt2, &g_game, &b) && !b.errors && sh_mb_write(&b, folder, NULL));
    sh_mb_free(&b);
    g_collide = 1;
    g_release_posts = 0;
    CHECK(sh_ws_publish(folder, "First", "Notes.", NULL, &res, &why) == 1);
    if (why) { fprintf(stderr, "publish: %s\n", why); free(why); why = NULL; }
    CHECK(g_release_posts == 2 && res.resalted && res.created && res.seq == 1);
    CHECK(sh_ws_id_valid(res.id) && strcmp(res.id, salt2) && !strcmp(g_release_salt, res.id));
    CHECK(sh_ws_read(&l) >= 0 && (s = sh_ws_find(&l, res.id)) && s->owned && !s->subscribed && s->head_seq == 1);
    sh_ws_list_free(&l);
    /* Publish update: the same salt, no collision */
    g_release_posts = 0;
    CHECK(sh_ws_publish(folder, NULL, NULL, NULL, &res, &why) == 1 && g_release_posts == 1 && !res.resalted);
    CHECK(sh_ws_read(&l) >= 0 && (s = sh_ws_find(&l, res.id)) && s->owned && s->head_seq == res.seq && res.seq >= 1);
    sh_ws_list_free(&l);
    free(why);
    why = NULL;
    /* An author's local folder is owned but unsubscribed. Missing heads remove its update action. */
    {
        sh_ws_sync_stats sync;
        char *msg = NULL, *mem = NULL;
        int before = g_heads_requests;
        CHECK(sync_now(&sync) == MODNET_OK && g_heads_requests > before);
        CHECK(sh_ws_read(&l) >= 0 && (s = sh_ws_find(&l, res.id)) && !s->owned && !s->head_seq &&
              !s->subscribed && s->listing == SH_WS_MISSING);
        sh_ws_list_free(&l);
        CHECK(ui(SH_WS_UI_READ, "list", &msg, &mem, NULL) == 1 && mem && !strstr(mem, res.id));
        free(msg);
        free(mem);
    }
    /* the store's code for a key no account holds is said in words */
    g_unlinked = 1;
    CHECK(sh_ws_publish(folder, NULL, NULL, NULL, &res, &why) == 0 && why &&
          !strcmp(why, "The Workshop refused the release: this PC is not linked to a Workshop account. Use Link this PC first."));
    g_unlinked = 0;
    free(why);
    why = NULL;
    /* Workshop 403 quota with scope="release" shows the Workshop release limit, not the map-store 0 MB sentence */
    g_quota_scope = 1;
    CHECK(sh_ws_publish(folder, NULL, NULL, NULL, &res, &why) == 0 && why &&
          strstr(why, "Workshop's 4096 MB limit for one release") && !strstr(why, "0 MB") && !strstr(why, "unpublish maps"));
    g_quota_scope = 0;
    free(why);
}

static void write_raw(const char *path, const unsigned char *head, size_t hlen, size_t total)
{
    FILE *f = NULL;
    size_t i;
    mt_mkdirs_for(path);
    if (fopen_s(&f, path, "wb") || !f) return;
    if (hlen) fwrite(head, 1, hlen, f);
    for (i = hlen; i < total; i++) fputc(0x55, f);
    fclose(f);
}

static void test_media_and_detail(void)
{
    static const unsigned char PNG_HDR[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
    static const unsigned char JPG_HDR[4] = { 0xff, 0xd8, 0xff, 0xe0 };
    static const unsigned char WEBP_HDR[12] = { 'R', 'I', 'F', 'F', 0x20, 0, 0, 0, 'W', 'E', 'B', 'P' };
    static const unsigned char BAD_HDR[8] = { 'n', 'o', 't', ' ', 'i', 'm', 'g', '!' };
    char png[MAX_PATH * 2], jpg[MAX_PATH * 2], webp[MAX_PATH * 2], bad[MAX_PATH * 2], huge[MAX_PATH * 2];
    char arg[MAX_PATH * 6];
    char *why = NULL, *body = NULL, *msg = NULL, *members = NULL;
    int changed = 0;

    printf("-- Workshop media upload, detail fetch, and partial-failure publish tolerance\n");
    _snprintf_s(png, sizeof png, _TRUNCATE, "%s\\shot.png", g_top);
    _snprintf_s(jpg, sizeof jpg, _TRUNCATE, "%s\\shot.jpg", g_top);
    _snprintf_s(webp, sizeof webp, _TRUNCATE, "%s\\shot.webp", g_top);
    _snprintf_s(bad, sizeof bad, _TRUNCATE, "%s\\bad.txt", g_top);
    _snprintf_s(huge, sizeof huge, _TRUNCATE, "%s\\huge.png", g_top);
    write_raw(png, PNG_HDR, sizeof PNG_HDR, 64);
    write_raw(jpg, JPG_HDR, sizeof JPG_HDR, 64);
    write_raw(webp, WEBP_HDR, sizeof WEBP_HDR, 64);
    write_raw(bad, BAD_HDR, sizeof BAD_HDR, 32);
    write_raw(huge, PNG_HDR, sizeof PNG_HDR, SH_WS_MEDIA_MAX_BYTES + 16);

    g_media_posts = 0;
    g_media_fail = 0;
    CHECK(sh_ws_upload_media(SALT, png, NULL, &why) == 1 && !why);
    CHECK(g_media_posts == 1 && !strcmp(g_media_ct, "image/png") && g_media_len == 64);
    CHECK(sh_ws_upload_media(SALT, jpg, NULL, &why) == 1 && !why);
    CHECK(g_media_posts == 2 && !strcmp(g_media_ct, "image/jpeg") && g_media_len == 64);
    CHECK(sh_ws_upload_media(SALT, webp, NULL, &why) == 1 && !why);
    CHECK(g_media_posts == 3 && !strcmp(g_media_ct, "image/webp") && g_media_len == 64);

    /* invalid magic and oversized files are refused before hitting the network */
    CHECK(sh_ws_upload_media(SALT, bad, NULL, &why) == 0 && why && strstr(why, "PNG, JPEG, or WebP"));
    CHECK(g_media_posts == 3);
    free(why); why = NULL;
    CHECK(sh_ws_upload_media(SALT, huge, NULL, &why) == 0 && why && strstr(why, "4 MB"));
    CHECK(g_media_posts == 3);
    free(why); why = NULL;

    /* detail fetch directly and via sh_ws_ui */
    g_detail_gets = 0;
    CHECK(sh_ws_detail(SALT, &body, NULL) == MODNET_OK && body && strstr(body, "\"media\""));
    CHECK(g_detail_gets == 1);
    free(body); body = NULL;

    CHECK(ui(SH_WS_UI_READ, "detail\t" SALT, &msg, &members, NULL) == 1 && members && strstr(members, "\"detail\":{"));
    free(msg); msg = NULL;
    free(members); members = NULL;

    /* publish with 1 valid + 1 invalid image: release succeeds, 1 image uploaded, warning reported */
    g_media_posts = 0;
    _snprintf_s(arg, sizeof arg, _TRUNCATE, "publish\tMine\tV2\tNotes\t%s\t%s", png, bad);
    CHECK(ui(SH_WS_UI_CHANGE, arg, &msg, &members, &changed) == 1 && !changed);
    CHECK(g_media_posts == 1);
    CHECK(members && strstr(members, "\"imagesUploaded\":1"));
    CHECK(msg && strstr(msg, "1 of 2 screenshots uploaded"));
    free(msg); msg = NULL;
    free(members); members = NULL;

    /* server upload refusal still keeps the published release ok */
    g_media_posts = 0;
    g_media_fail = 1;
    _snprintf_s(arg, sizeof arg, _TRUNCATE, "publish\tMine\tV3\tNotes\t%s", png);
    CHECK(ui(SH_WS_UI_CHANGE, arg, &msg, &members, &changed) == 1 && !changed);
    CHECK(g_media_posts == 1);
    CHECK(members && strstr(members, "\"imagesUploaded\":0"));
    CHECK(msg && strstr(msg, "0 of 1 screenshots uploaded"));
    g_media_fail = 0;
    free(msg); msg = NULL;
    free(members); members = NULL;
}

static void test_regressions_and_progress(void)
{
    char *msg = NULL, *mem = NULL, *why = NULL, *t = NULL;
    int changed = 0;
    sh_ws_sync_stats st;
    printf("-- regressions: publishProgress, sync verb, multiline notes, g_sync_again, rollback, cross-PC unsub, ask=0, recheck\n");

    /* 1. publishProgress when idle reports active:false with exact schema */
    CHECK(ui(SH_WS_UI_READ, "publishProgress", &msg, &mem, &changed) == 1 && !changed);
    CHECK(msg && msg[0] == 0 && mem && strstr(mem, "\"progress\":{\"active\":false") &&
          strstr(mem, "\"doneBytes\":0") && strstr(mem, "\"totalBytes\":0") &&
          strstr(mem, "\"doneFiles\":0") && strstr(mem, "\"totalFiles\":0") &&
          strstr(mem, "\"mediaDone\":0") && strstr(mem, "\"mediaTotal\":0"));
    free(msg); free(mem); msg = mem = NULL;

    /* 2. Multiline release notes unescape \\n, \\t, \\\\ while leaving paths untouched + live publishProgress active:true */
    g_release_body[0] = 0;
    g_live_progress[0] = 0;
    CHECK(ui(SH_WS_UI_CHANGE, "publish\tMine\tv1.5\tLine 1\\n\\tLine 2\\\\end", &msg, &mem, &changed) == 1);
    CHECK(strstr(g_release_body, "\"notes\":\"Line 1\\u000a\\u0009Line 2\\\\end\"") != NULL);
    CHECK(strstr(g_live_progress, "\"active\":true") && strstr(g_live_progress, "\"stage\":\"finalizing\"") &&
          strstr(g_live_progress, "\"label\":\"v1.5\""));
    free(msg); free(mem); msg = mem = NULL;
    /* After publish returns, publishProgress is unconditionally inactive */
    CHECK(ui(SH_WS_UI_READ, "publishProgress", &msg, &mem, &changed) == 1 && mem && strstr(mem, "\"active\":false"));
    free(msg); free(mem); msg = mem = NULL;

    /* 3. publishProgress also resets to active:false on publish failure */
    CHECK(ui(SH_WS_UI_CHANGE, "publish\tNoSuchFolder\tV0\tNotes", &msg, &mem, &changed) == 0);
    free(msg); free(mem); msg = mem = NULL;
    CHECK(ui(SH_WS_UI_READ, "publishProgress", &msg, &mem, &changed) == 1 && mem && strstr(mem, "\"active\":false"));
    free(msg); free(mem); msg = mem = NULL;

    /* 4. Manual "sync" verb triggers background sync and returns exact message + syncing:true */
    CHECK(ui(SH_WS_UI_READ, "sync", &msg, &mem, &changed) == 1 && !changed);
    CHECK(msg && !strcmp(msg, "Checking the Workshop for updates.") && mem && !strcmp(mem, ",\"syncing\":true"));
    free(msg); free(mem); msg = mem = NULL;
    CHECK(modnet_bg_wait(10000));

    /* 5. g_sync_again: calling sh_ws_sync_start while a sync is already running queues a follow-up sync */
    CHECK(sh_ws_subscribe(SALT, "Crates") == 1);
    g_head = 0;
    g_sync_delay_ms = 120;
    g_heads_requests = 0;
    CHECK(sh_ws_sync_start() == 1);
    Sleep(20);
    CHECK(sh_ws_sync_start() == 0); /* in flight -> sets g_sync_again */
    CHECK(modnet_bg_wait(15000));
    g_sync_delay_ms = 0;
    CHECK(g_heads_requests >= 2);
    CHECK(sh_ws_boot() >= 0 && load() && g_sub.active.seq == 1);

    /* 6. sh_ws_set_ask(id, 0) sets g_sync_done so sh_ws_poll promotes an already-staged release immediately */
    CHECK(sh_ws_set_ask(SALT, 1) == 1);
    g_head = 1;
    CHECK(sync_now(&st) == MODNET_OK && st.staged == 1);
    CHECK(load() && g_sub.active.seq == 1 && g_sub.staged.seq == 2 && g_sub.ask);
    g_where = SH_WS_SAFE_MENU;
    CHECK(sh_ws_poll() == 0 && load() && g_sub.active.seq == 1);
    CHECK(sh_ws_set_ask(SALT, 0) == 1);
    CHECK(sh_ws_poll() == 1 && load() && g_sub.active.seq == 2 && g_sub.previous.seq == 1 && !g_sub.staged.seq);

    /* 7. sh_ws_roll_back: (a) does not lock out newer staged release; (b) rolling forward clears paused_seq */
    g_head = 2; /* release 3 (breaking against Warehouse) */
    CHECK(sync_now(&st) == MODNET_OK && st.staged == 1 && load() && g_sub.active.seq == 2 && g_sub.previous.seq == 1 &&
          g_sub.staged.seq == 3);
    CHECK(sh_ws_roll_back(SALT, &why) == 1 && !why);
    /* paused_seq must be 2 (old active), NOT 3 (staged/head), so release 3 is NOT permanently locked out */
    CHECK(load() && g_sub.active.seq == 1 && g_sub.previous.seq == 2 && g_sub.paused_seq == 2);
    CHECK(sync_now(&st) == MODNET_OK && st.staged == 1 && load() && g_sub.staged.seq == 3);
    /* Rolling forward back to 2 clears paused_seq */
    CHECK(sh_ws_roll_back(SALT, &why) == 1 && !why);
    CHECK(load() && g_sub.active.seq == 2 && g_sub.previous.seq == 1 && g_sub.paused_seq == 0);

    /* 8. Cross-PC unsubscribe: boot clears turn_off without false takedown notice, and re-subscribe works cleanly */
    g_now += 5000;
    _snprintf_s(g_account, sizeof g_account, _TRUNCATE,
                "{\"subscriptions\":[{\"mod\":\"" SALT "\",\"state\":\"unsubscribed\",\"changed_at\":%lld}]}", g_now + 100);
    CHECK(sync_now(&st) == MODNET_OK && st.merged_in == 1);
    CHECK(load() && !g_sub.subscribed && g_sub.turn_off && g_sub.active.seq == 2);
    t = notices(); free(t);
    CHECK(sh_ws_boot() == 1);
    CHECK(load() && !g_sub.subscribed && !g_sub.turn_off && !g_sub.active.seq);
    t = notices();
    CHECK(!t || !strstr(t, "removed from the Workshop"));
    free(t);
    g_now += 5000;
    strcpy_s(g_account, sizeof g_account, "{\"subscriptions\":[]}");
    CHECK(sh_ws_subscribe(SALT, "Crates") == 1);
    g_head = 0;
    CHECK(sync_now(&st) == MODNET_OK && st.staged == 1 && load() && g_sub.staged.seq == 1 && !g_sub.turn_off);

    /* 9. Post-key-restore workshop.recheck updates sh_ws_linked() on sh_ws_sync() */
    sh_mb_record_lock(g_mods);
    CHECK(sh_mb_record_put(g_mods, SH_WS_ACCOUNT, "{\"linked\":false,\"recheck\":true}"));
    sh_mb_record_unlock();
    CHECK(!sh_ws_linked());
    g_account_forbid = 0;
    CHECK(sync_now(&st) == MODNET_OK && st.linked && sh_ws_linked());
    sh_mb_record_lock(g_mods);
    CHECK(sh_mb_record_put(g_mods, SH_WS_ACCOUNT, "{\"linked\":true,\"recheck\":true}"));
    sh_mb_record_unlock();
    g_account_forbid = 1;
    CHECK(sync_now(&st) == MODNET_OK && !sh_ws_linked());
    g_account_forbid = 0;

    /* 10. Resalting a colliding mod with a binary spelling mods/<old_salt>/ succeeds via sh_ms_resalt_folder (from_name=0) */
    {
        char bfolder[MAX_PATH * 2], bpath[MAX_PATH * 2];
        const char *bsalt = "binsalt1";
        sh_mb_bundle bb;
        sh_ws_publish_result bres;
        unsigned char bin[64];
        memset(bin, 0, sizeof bin);
        memcpy(bin + 4, "mods/binsalt1/box_mat", 21);
        _snprintf_s(bfolder, sizeof bfolder, _TRUNCATE, "%s\\BinMod", g_mods);
        add_object(bfolder, bsalt, "box", NULL);
        _snprintf_s(bpath, sizeof bpath, _TRUNCATE, "%s\\meshes\\box.bmodel", bfolder);
        write_raw(bpath, bin, sizeof bin, sizeof bin);
        write_modjson(bfolder, bsalt, "BinMod", NULL);
        memset(&bb, 0, sizeof bb);
        CHECK(sh_mb_build(bfolder, bsalt, &g_game, &bb) && !bb.errors && sh_mb_write(&bb, bfolder, NULL));
        sh_mb_free(&bb);
        g_collide = 1;
        g_release_posts = 0;
        CHECK(sh_ws_publish(bfolder, "B1", "Binary resalt", NULL, &bres, &why) == 1);
        if (why) { fprintf(stderr, "bin publish: %s\n", why); free(why); why = NULL; }
        CHECK(g_release_posts == 2 && bres.resalted && strcmp(bres.id, bsalt) != 0);
    }

    /* 11. Open unsaved map + case-insensitive root match in sh_ws_maps_placing */
    {
        sh_modmanifest_row orow;
        sh_ws_impacts oim;
        const char *uroots[] = { "ENTITIES/CRATE" };
        CHECK(sh_ws_boot() >= 0);
        memset(&orow, 0, sizeof orow);
        strcpy_s(orow.salt, sizeof orow.salt, SALT);
        strcpy_s(orow.build, sizeof orow.build, SH_MODMANIFEST_LOCAL_BUILD);
        CHECK(sh_modmanifest_row_add_name(&orow, "mods/" SALT "/crate"));
        sh_modmanifest_reset();
        CHECK(sh_modmanifest_current_add_row(&orow) == 1);
        sh_modmanifest_row_free(&orow);
        CHECK(sh_ws_maps_placing(SALT, uroots, 1, uroots, 1, &oim) >= 1);
        {
            size_t mi;
            int saw_open = 0;
            for (mi = 0; mi < oim.count; mi++)
                if (!strcmp(oim.maps[mi].map, "Current open map") && oim.maps[mi].removed) saw_open = 1;
            CHECK(saw_open);
        }
        sh_ws_impacts_free(&oim);
        sh_modmanifest_reset();
    }

    CHECK(sh_ws_unsubscribe(SALT) >= 0);
}

static void collect_active_folder(void *ctx, const char *id, const char *folder)
{
    char *out = (char *)ctx;
    if (!strcmp(id, SALT) && out && folder) strcpy_s(out, MAX_PATH * 2, folder);
}

/* Rebuild `manifest` with its "files" array reversed (out-of-order paths) to exercise ws_source's sorted lookup. */
static char *reverse_manifest_files(const char *manifest, size_t len, size_t *out_len)
{
    const char *key = "\"files\":[", *arr = strstr(manifest, key), *p, *end;
    const char **starts = NULL, **ends = NULL;
    size_t count = 0, cap = 0, prefix, suffix, total, i;
    char *out, *w;
    if (!arr) return NULL;
    p = arr + strlen(key);
    while (*p && *p != ']') {
        int depth = 0, in_str = 0;
        const char *item_start;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',') p++;
        if (*p == ']' || !*p) break;
        item_start = p;
        for (; *p; p++) {
            if (in_str) { if (*p == '\\' && p[1]) p++; else if (*p == '"') in_str = 0; continue; }
            if (*p == '"') in_str = 1;
            else if (*p == '{' || *p == '[') depth++;
            else if (*p == '}' || *p == ']') {
                if (depth == 0) break;
                depth--;
                if (depth == 0 && *p == '}') { p++; break; }
            } else if (*p == ',' && depth == 0) break;
        }
        if (count == cap) {
            size_t ncap = cap ? cap * 2 : 64;
            const char **ns = (const char **)realloc((void *)starts, ncap * sizeof *ns);
            const char **ne = (const char **)realloc((void *)ends, ncap * sizeof *ne);
            if (!ns || !ne) { free((void *)ns); free((void *)ne); if (!ns) free((void *)starts); if (!ne) free((void *)ends); return NULL; }
            starts = ns; ends = ne; cap = ncap;
        }
        starts[count] = item_start;
        ends[count] = p;
        count++;
    }
    if (*p != ']' || count < 2) { free((void *)starts); free((void *)ends); return NULL; }
    end = p;
    prefix = (size_t)((arr + strlen(key)) - manifest);
    suffix = len - (size_t)(end - manifest);
    total = prefix + suffix + count;
    for (i = 0; i < count; i++) total += (size_t)(ends[i] - starts[i]);
    out = (char *)malloc(total + 1);
    if (!out) { free((void *)starts); free((void *)ends); return NULL; }
    w = out;
    memcpy(w, manifest, prefix); w += prefix;
    for (i = count; i > 0; i--) {
        size_t n = (size_t)(ends[i - 1] - starts[i - 1]);
        if (i < count) *w++ = ',';
        memcpy(w, starts[i - 1], n); w += n;
    }
    memcpy(w, end, suffix); w += suffix;
    *w = 0;
    *out_len = (size_t)(w - out);
    free((void *)starts);
    free((void *)ends);
    return out;
}

static void verify_release_files(int rel, int min_files)
{
    mpj *m = mpj_parse(g_rel[rel].manifest, g_rel[rel].len);
    const mpj *files = m ? mpj_get(m, "files") : NULL;
    char dir[MAX_PATH * 2];
    int i, checked = 0;
    CHECK(files && files->type == MPJ_ARR && files->n >= min_files);
    CHECK(dir_of(rel, dir, sizeof dir));
    for (i = 0; files && files->type == MPJ_ARR && i < files->n; i++) {
        const mpj *fp = mpj_get(files->items[i], "path"), *sha = mpj_get(files->items[i], "sha256");
        char full[MAX_PATH * 2], have[SH_MB_HASH_HEX + 1], *q;
        unsigned long long sz = 0;
        if (!fp || fp->type != MPJ_STR || !sha || sha->type != MPJ_STR) continue;
        _snprintf_s(full, sizeof full, _TRUNCATE, "%s\\%s", dir, fp->text);
        for (q = full; *q; q++) if (*q == '/') *q = '\\';
        CHECK(sh_mb_sha256_file(full, &sz, have) && !strcmp(have, sha->text));
        checked++;
    }
    CHECK(checked >= min_files);
    mpj_free(m);
}

static void test_toybox_live_sync_and_materialize(void)
{
    sh_ws_sync_stats st;
    char *t, *expected_dir, found_dir[MAX_PATH * 2];
    int where = g_where, before_heads, r_big, r_oob, i;
    printf("-- editor first-time promotion, active update deferral, linked-account poll, 503 retry, O(N log N) materialize\n");

    /* 1. First-time subscription (active.seq == 0) promotes immediately in SH_WS_SAFE_EDITOR and fires g_rescans == 1 */
    CHECK(sh_ws_unsubscribe(SALT) >= 0);
    strcpy_s(g_account, sizeof g_account, "{\"subscriptions\":[]}");
    sh_ws_reset();
    g_where = SH_WS_SAFE_EDITOR;
    g_head = 0;
    g_rescans = 0;
    CHECK(sh_ws_subscribe(SALT, "Crates") == 1);
    CHECK(sync_now(&st) == MODNET_OK && st.staged == 1);
    CHECK(load() && !g_sub.active.seq && g_sub.staged.seq == 1);
    CHECK(sh_ws_poll() == 1 && g_rescans == 1);
    CHECK(load() && g_sub.active.seq == 1 && !g_sub.staged.seq);
    found_dir[0] = 0;
    CHECK(sh_ws_each_active(collect_active_folder, found_dir) == 1);
    expected_dir = sh_ws_release_dir(SALT, g_rel[0].unit);
    CHECK(expected_dir && !_stricmp(found_dir, expected_dir));
    free(expected_dir);
    CHECK(sh_ws_poll() == 0);   /* g_sync_done cleared when nothing remained deferred */

    /* 2. Existing active release update (active.seq == 1 -> release 2) STILL defers in SH_WS_SAFE_EDITOR and promotes on MENU */
    g_head = 1;
    g_rescans = 0;
    t = notices(); free(t);
    CHECK(sync_now(&st) == MODNET_OK && st.staged == 1);
    CHECK(sh_ws_poll() == 0 && g_rescans == 0);
    CHECK(load() && g_sub.active.seq == 1 && g_sub.staged.seq == 2);
    t = notices();
    CHECK(t && strstr(t, "Crates release 2 is ready. It is used when you return to the menus or restart DOOM."));
    free(t);
    g_where = SH_WS_SAFE_MENU;
    CHECK(sh_ws_poll() == 1 && g_rescans == 1);
    CHECK(load() && g_sub.active.seq == 2 && g_sub.previous.seq == 1 && !g_sub.staged.seq);

    /* 3. Linked-account periodic background sync picks up a new server-side subscription without restart */
    CHECK(sh_ws_unsubscribe(SALT) == 1);
    if (!sh_ws_linked()) {
        sh_ws_link link;
        char *why = NULL;
        CHECK(sh_ws_link_start("Desktop PC", &link, NULL, &why) == 1 && !why);
        CHECK(sh_ws_link_poll(&link, NULL, &why) == 1 && sh_ws_linked());
        sh_ws_link_free(&link);
    }
    strcpy_s(g_account, sizeof g_account, "{\"subscriptions\":[]}");
    g_head = 0;
    g_where = SH_WS_SAFE_EDITOR;
    CHECK(sync_on_lane());
    (void)sh_ws_poll();
    /* Server-side website subscribe arrives after baseline sync */
    g_now += 1000;
    _snprintf_s(g_account, sizeof g_account, _TRUNCATE,
                "{\"subscriptions\":[{\"mod\":\"" SALT "\",\"state\":\"subscribed\",\"changed_at\":%lld}]}", g_now + 100);
    before_heads = g_heads_requests;
    g_rescans = 0;
    /* Before 60 s cadence: no background poll */
    g_now += 30000;
    (void)sh_ws_poll();
    CHECK(!sh_ws_sync_running() && g_heads_requests == before_heads);
    /* Past 60 s cadence: background sync fetches account subscription, downloads release 1, and promotes in Editor */
    g_now += 30000;
    (void)sh_ws_poll();
    CHECK(modnet_bg_wait(20000) && g_heads_requests == before_heads + 1);
    CHECK(sh_ws_poll() == 1 && g_rescans == 1);
    CHECK(load() && g_sub.subscribed && g_sub.active.seq == 1 && !g_sub.staged.seq);
    strcpy_s(g_account, sizeof g_account, "{\"subscriptions\":[]}");

    /* 4. Transient HTTP 503 failure on ws_stage_head retries after exponential backoff (30 s -> 60 s) and activates */
    CHECK(sh_ws_unsubscribe(SALT) == 1);
    {
        sh_cache_sweep_stats sw;
        sh_cache_set_held_releases(NULL);
        memset(&sw, 0, sizeof sw);
        CHECK(sh_cache_sweep_kept(1, &sw));
    }
    CHECK(sh_ws_subscribe(SALT, "Crates") == 1);
    g_head = 0;
    g_where = SH_WS_SAFE_EDITOR;
    g_fail_unit_503 = 1;
    g_rescans = 0;
    CHECK(sync_now(&st) == MODNET_E_NET && !st.staged);
    CHECK(load() && g_sub.subscribed && !g_sub.active.seq && !g_sub.staged.seq && g_sub.listing == SH_WS_LISTED);
    before_heads = g_heads_requests;
    /* Before 30 s first backoff: must not retry */
    g_now += 29000;
    (void)sh_ws_poll();
    CHECK(!sh_ws_sync_running() && g_heads_requests == before_heads);
    /* At 31 s: first retry runs and fails again (503), escalating backoff to 60 s */
    g_now += 2000;
    (void)sh_ws_poll();
    CHECK(modnet_bg_wait(20000) && g_heads_requests == before_heads + 1);
    CHECK(load() && !g_sub.active.seq && !g_sub.staged.seq);
    /* Server recovers; before 60 s second backoff: must wait */
    g_fail_unit_503 = 0;
    g_now += 35000;
    (void)sh_ws_poll();
    CHECK(!sh_ws_sync_running() && g_heads_requests == before_heads + 1);
    /* Past 60 s second backoff: retry succeeds and promotes immediately in Editor */
    g_now += 26000;
    (void)sh_ws_poll();
    CHECK(modnet_bg_wait(20000) && g_heads_requests == before_heads + 2);
    CHECK(sh_ws_poll() == 1 && g_rescans == 1);
    CHECK(load() && g_sub.active.seq == 1 && !g_sub.staged.seq);
    sh_cache_set_held_releases(sh_ws_held);

    /* 5. Materialization ws_source parity across hundreds of files: both sorted (in-order) and reversed (out-of-order) */
    for (i = 0; i < 80; i++) {
        char name[16];
        _snprintf_s(name, sizeof name, _TRUNCATE, "mat%03d", i);
        add_object(g_author, SALT, name, NULL);
    }
    r_big = release_now();
    CHECK(r_big > 0);
    g_head = r_big;
    CHECK(sync_now(&st) == MODNET_OK && st.staged == 1);
    CHECK(folder_built(r_big));
    verify_release_files(r_big, 250);
    /* Build an out-of-order manifest (reversed files array) with a fresh unit hash and verify every file matches */
    r_oob = g_nrel++;
    memset(&g_rel[r_oob], 0, sizeof g_rel[r_oob]);
    g_rel[r_oob].seq = r_oob + 1;
    g_rel[r_oob].manifest = reverse_manifest_files(g_rel[r_big].manifest, g_rel[r_big].len, &g_rel[r_oob].len);
    CHECK(g_rel[r_oob].manifest != NULL && g_rel[r_oob].len > 0);
    sh_mb_sha256_hex(g_rel[r_oob].manifest, g_rel[r_oob].len, g_rel[r_oob].unit);
    g_rel[r_oob].bytes = g_rel[r_big].bytes;
    g_head = r_oob;
    CHECK(sync_now(&st) == MODNET_OK && st.staged == 1);
    CHECK(folder_built(r_oob));
    verify_release_files(r_oob, 250);

    CHECK(sh_ws_unsubscribe(SALT) >= 0);
    g_where = where;
}

int main(void)
{
    char url[64], cache[MAX_PATH * 2], saved[MAX_PATH * 2], played[MAX_PATH * 2];
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!mt_temp_dir("modworkshop", g_top, sizeof g_top)) { fprintf(stderr, "no temp dir\n"); return 1; }
    _snprintf_s(g_mods, sizeof g_mods, _TRUNCATE, "%s\\data\\mods", g_top);
    _snprintf_s(g_ws, sizeof g_ws, _TRUNCATE, "%s\\data\\workshop", g_top);
    _snprintf_s(g_author, sizeof g_author, _TRUNCATE, "%s\\author", g_top);
    _snprintf_s(g_srv, sizeof g_srv, _TRUNCATE, "%s\\srv", g_top);
    _snprintf_s(g_saves, sizeof g_saves, _TRUNCATE, "%s\\saves", g_top);
    _snprintf_s(saved, sizeof saved, _TRUNCATE, "%s\\game\\saved-maps", g_top);
    _snprintf_s(played, sizeof played, _TRUNCATE, "%s\\game\\published-maps", g_top);
    mt_mkdirs_for(saved);
    CreateDirectoryA(saved, NULL);
    CreateDirectoryA(played, NULL);
    mt_mkdirs_for(g_mods);
    CreateDirectoryA(g_mods, NULL);
    CreateDirectoryA(g_srv, NULL);
    CreateDirectoryA(g_saves, NULL);
    CHECK(sh_ms_set_root(g_mods));
    sh_cache_set_mods_root(g_mods);
    sh_cache_set_map_folders(saved, played);
    sh_saved_maps_set_root(g_saves);
    {
        char *c = sh_cache_root();
        _snprintf_s(cache, sizeof cache, _TRUNCATE, "%s", c ? c : "");
        free(c);
    }
    CHECK(strstr(cache, "\\data\\cache") != NULL);
    sh_ws_set_root(NULL);
    {
        char *r = sh_ws_root();
        CHECK(r && !_stricmp(r, g_ws));   /* <data>\workshop beside cache\ */
        free(r);
    }
    sh_ws_set_resolver(&g_game);
    sh_ws_set_signer(test_signer);
    sh_ws_set_safe_point(safe_point);
    sh_ws_set_rescan(rescan);
    sh_ws_set_browser(browser);
    sh_ws_set_clock_ms(clock_ms);
    sh_ws_test_set_game(game_where);
    if (!stub_start()) { fprintf(stderr, "no stub\n"); return 1; }
    stub_url(url, sizeof url);
    CHECK(modnet_set_base_url(url));
    g_stub.route = srv_route;

    add_object(g_author, SALT, "crate", NULL);
    add_object(g_author, SALT, "barrel", NULL);
    write_modjson(g_author, SALT, "Crates", NULL);
    CHECK(release_now() == 0);

    test_words();
    test_record_words();
    test_subscribe_and_sync();
    test_recovery();
    test_workshop_pin();
    test_harmless_update();
    test_brake();
    test_guards_and_takedowns();
    test_archive();
    test_account();
    test_copies();
    test_publish();
    test_media_and_detail();
    test_outside_subscription();
    test_regressions_and_progress();
    test_toybox_live_sync_and_materialize();

    g_stub.route = NULL;
    modnet_bg_cancel();
    modnet_bg_wait(5000);
    stub_stop();
    sh_saved_maps_set_root(NULL);
    clear_ro(g_top);
    mt_remove_tree(g_top);
    if (failures) { printf("modworkshop_test: %d failure(s)\n", failures); return 1; }
    printf("modworkshop_test: all checks passed\n");
    return 0;
}
