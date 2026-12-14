/* modclaim_test.c -- Claim First through modclaim.h and the real store client (modnet.c) against a scripted store on
 * loopback (mod_store_stub.h): the provisional claim's whole life, a crash at every step and what the next start does
 * about it, a cancel and a failed publish, recovery from a stale revision through GET /mods/map/claim, the quota
 * refusal (403) against the rate limit (429), a record that cannot be written, and the launch's reconcile against a
 * listing (the 10-minute margin and the incomplete-listing hold). Offline: nothing leaves 127.0.0.1.
 *
 *   modclaim_test.exe
 */
#include "heap_out.h"
#include "mod_store_stub.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modclaim.h"
#include "modcache.h"
#include "modzip.h"
#include "modkey.h"
#include "modbundle.h"
#include "mp_json.h"
#include "mod_test_util.h"
#include "text.h"
#include "../src/backend/script/script_compile.h"
#include "../src/backend/nav_bake.h"
#include "../src/backend/script/script_runtime.h"

static int g_checks, g_failed;
#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)

void backend_log(const char *message) { (void)message; }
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

#define U1 "1111111111111111111111111111111111111111111111111111111111111111"
#define U2 "2222222222222222222222222222222222222222222222222222222222222222"
#define U3 "3333333333333333333333333333333333333333333333333333333333333333"
#define DAY 86400LL

/* ------------------------------------------------------------ the clock */

static long long g_now = 1700000000;
static long long t_now(void) { return g_now; }

/* ------------------------------------------------------------ the store */

#define S_MAX 64
#define S_UNITS 8
typedef struct s_claim {
    char ref[96];
    long long rev;
    int active;
    char units[S_UNITS][MODNET_HASH_HEX + 1];
    int n;
} s_claim;

static struct {
    s_claim c[S_MAX];
    int nc;
    int send_units;              /* the claim read names the set (else only its digest) */
    /* the next `n` claims or releases answer `status` */
    int claim_fail, claim_fail_n, release_fail, release_fail_n;
    int bump_on_conflict;        /* >0: advance stored rev with U3 on 409 stale to force a second merge */
    int missing_409;             /* >0: 409 missing unit + report missing on /mods/units */
    int empty_claims;            /* count of claims sent with empty units:[] */
    int claims, releases, reads, others;
} S;

static s_claim *s_find(const char *ref)
{
    for (int i = 0; i < S.nc; i++) if (!strcmp(S.c[i].ref, ref)) return &S.c[i];
    return NULL;
}

/* A claim the store holds (another computer's, or an answer this computer never got). */
static s_claim *s_put(const char *ref, long long rev, int active, const char *u1, const char *u2)
{
    s_claim *c = s_find(ref);
    if (!c && S.nc < S_MAX) c = &S.c[S.nc++];
    if (!c) return NULL;
    memset(c, 0, sizeof *c);
    strcpy_s(c->ref, sizeof c->ref, ref);
    c->rev = rev;
    c->active = active;
    if (u1) strcpy_s(c->units[c->n++], MODNET_HASH_HEX + 1, u1);
    if (u2) strcpy_s(c->units[c->n++], MODNET_HASH_HEX + 1, u2);
    return c;
}

static int s_has(const s_claim *c, const char *u)
{
    for (int i = 0; c && i < c->n; i++) if (!strcmp(c->units[i], u)) return 1;
    return 0;
}

static void s_fail(SOCKET s, int status)
{
    if (status == 403) stub_json(s, 403, "{\"error\":\"quota\",\"claimedBytes\":1073741824,\"limitBytes\":1073741824}");
    else if (status == 429) stub_json(s, 429, "{\"error\":\"too many requests\"}");
    else stub_json(s, status, "{\"error\":\"the store is busy\"}");
}

static int s_route(SOCKET s, const char *method, const char *path, const char *body, size_t len)
{
    char out[1024];
    mpj *root = len ? mpj_parse(body, len) : NULL;
    if (!strcmp(method, "POST") && !strcmp(path, "/mods/units")) {
        const mpj *u = root ? mpj_get(root, "units") : NULL;
        size_t o = (size_t)_snprintf_s(out, sizeof out, _TRUNCATE, "{");
        for (int i = 0; u && u->type == MPJ_ARR && i < u->n; i++)
            o += (size_t)_snprintf_s(out + o, sizeof out - o, _TRUNCATE, "%s\"%s\":\"%s\"", i ? "," : "",
                                     u->items[i]->text, S.missing_409 ? "missing" : "held");
        _snprintf_s(out + o, sizeof out - o, _TRUNCATE, "}");
        stub_json(s, 200, out);
        S.others++;
    } else if (!strcmp(method, "POST") && !strcmp(path, "/mods/map/claim")) {
        const mpj *ref = mpj_get(root, "ref"), *rev = mpj_get(root, "rev"), *u = mpj_get(root, "units");
        s_claim *c = ref ? s_find(ref->text) : NULL;
        S.claims++;
        if (u && u->type == MPJ_ARR && u->n == 0) S.empty_claims++;
        if (S.claim_fail_n > 0) { S.claim_fail_n--; s_fail(s, S.claim_fail); }
        else if (S.missing_409) stub_json(s, 409, "{\"error\":\"missing unit\"}");
        else if (!ref || !rev) stub_json(s, 400, "{\"error\":\"bad claim\"}");
        else if (c && mpj_int(rev) != c->rev + 1) {
            _snprintf_s(out, sizeof out, _TRUNCATE, "{\"error\":\"stale\",\"rev\":%lld}", c->rev);
            if (S.bump_on_conflict > 0) {
                S.bump_on_conflict--;
                c->rev++;
                if (c->n < S_UNITS && !s_has(c, U3)) strcpy_s(c->units[c->n++], MODNET_HASH_HEX + 1, U3);
            }
            stub_json(s, 409, out);
        } else {
            if (!c) c = s_put(ref->text, 0, 0, NULL, NULL);
            c->rev = mpj_int(rev);
            c->active = 1;
            c->n = 0;
            for (int i = 0; u && u->type == MPJ_ARR && i < u->n && c->n < S_UNITS; i++)
                strcpy_s(c->units[c->n++], MODNET_HASH_HEX + 1, u->items[i]->text);
            _snprintf_s(out, sizeof out, _TRUNCATE, "{\"rev\":%lld}", c->rev);
            stub_json(s, 200, out);
        }
    } else if (!strcmp(method, "POST") && !strcmp(path, "/mods/map/release")) {
        const mpj *ref = mpj_get(root, "ref"), *rev = mpj_get(root, "rev");
        s_claim *c = ref ? s_find(ref->text) : NULL;
        S.releases++;
        if (S.release_fail_n > 0) { S.release_fail_n--; s_fail(s, S.release_fail); }
        else if (!c) stub_json(s, 404, "{\"error\":\"no such claim\"}");
        else if (!rev || mpj_int(rev) != c->rev + 1) {
            _snprintf_s(out, sizeof out, _TRUNCATE, "{\"error\":\"stale\",\"rev\":%lld}", c->rev);
            stub_json(s, 409, out);
        } else {
            c->rev = mpj_int(rev);
            c->active = 0;
            stub_send_ex(s, 204, "application/json", NULL, 0, 0);
        }
    } else if (!strcmp(method, "GET") && !strncmp(path, "/mods/map/claim?ref=", 20)) {
        char ref[96];
        size_t i, o = 0;
        s_claim *c;
        S.reads++;
        for (i = 20; path[i] && o + 1 < sizeof ref; i++) {
            if (path[i] == '%' && path[i + 1] && path[i + 2]) {
                char hx[3] = { path[i + 1], path[i + 2], 0 };
                ref[o++] = (char)strtoul(hx, NULL, 16);
                i += 2;
            } else ref[o++] = path[i];
        }
        ref[o] = 0;
        c = s_find(ref);
        if (!c || !g_stub.head || !strstr(g_stub.head, "X-Claim-Secret: ")) stub_json(s, 404, "{\"error\":\"no such claim\"}");
        else {
            const char *list[S_UNITS];
            char digest[MODNET_HASH_HEX + 1];
            size_t w;
            for (int k = 0; k < c->n; k++) list[k] = c->units[k];
            (void)modnet_units_digest(list, (size_t)c->n, digest);
            w = (size_t)_snprintf_s(out, sizeof out, _TRUNCATE, "{\"ref\":\"%s\",\"rev\":%lld,\"state\":\"%s\",\"digest\":\"%s\"",
                                    c->ref, c->rev, c->active ? "active" : "released", digest);
            if (S.send_units) {
                w += (size_t)_snprintf_s(out + w, sizeof out - w, _TRUNCATE, ",\"units\":[");
                for (int k = 0; k < c->n; k++)
                    w += (size_t)_snprintf_s(out + w, sizeof out - w, _TRUNCATE, "%s\"%s\"", k ? "," : "", c->units[k]);
                w += (size_t)_snprintf_s(out + w, sizeof out - w, _TRUNCATE, "]");
            }
            _snprintf_s(out + w, sizeof out - w, _TRUNCATE, "}");
            stub_json(s, 200, out);
        }
    } else {
        mpj_free(root);
        return 0;
    }
    mpj_free(root);
    return 1;
}

/* ------------------------------------------------------------ the record */

static struct {
    int batch_begin_404;
    volatile LONG batch_begins, single_begins, archive_puts, completes, shared_entries_in_zips;
    char h0[65], h1[65], h2[65];
    char shared_sha[65], u0_sha[65], u1_sha[65];
} g_bp;

static int batch_publish_route(SOCKET s, const char *method, const char *path, const char *body, size_t len)
{
    if (!strcmp(method, "POST") && !strcmp(path, "/mods/units")) {
        char out[512];
        _snprintf_s(out, sizeof out, _TRUNCATE, "{\"%s\":\"missing\",\"%s\":\"missing\",\"%s\":\"missing\"}",
                    g_bp.h0, g_bp.h1, g_bp.h2);
        stub_json(s, 200, out);
        return 1;
    }
    if (!strcmp(method, "POST") && !strcmp(path, "/mods/units/begin")) {
        char out[1536];
        InterlockedIncrement(&g_bp.batch_begins);
        if (g_bp.batch_begin_404) { stub_json(s, 404, "{\"error\":\"Not found\"}"); return 1; }
        _snprintf_s(out, sizeof out, _TRUNCATE,
                    "{\"units\":{"
                    "\"%s\":{\"held\":false,\"missing\":[\"%s\",\"%s\"]},"
                    "\"%s\":{\"held\":false,\"missing\":[\"%s\",\"%s\"]},"
                    "\"%s\":{\"held\":false,\"missing\":[\"%s\"]}"
                    "}}",
                    g_bp.h0, g_bp.shared_sha, g_bp.u0_sha,
                    g_bp.h1, g_bp.shared_sha, g_bp.u1_sha,
                    g_bp.h2, g_bp.shared_sha);
        stub_json(s, 200, out);
        return 1;
    }
    if (!strcmp(method, "POST") && !strncmp(path, "/mods/unit/", 11) && strstr(path, "/begin")) {
        char out[512];
        InterlockedIncrement(&g_bp.single_begins);
        if (!strncmp(path + 11, g_bp.h0, 64))
            _snprintf_s(out, sizeof out, _TRUNCATE, "{\"held\":false,\"missing\":[\"%s\",\"%s\"]}", g_bp.shared_sha, g_bp.u0_sha);
        else if (!strncmp(path + 11, g_bp.h1, 64))
            _snprintf_s(out, sizeof out, _TRUNCATE, "{\"held\":false,\"missing\":[\"%s\",\"%s\"]}", g_bp.shared_sha, g_bp.u1_sha);
        else
            _snprintf_s(out, sizeof out, _TRUNCATE, "{\"held\":false,\"missing\":[\"%s\"]}", g_bp.shared_sha);
        stub_json(s, 200, out);
        return 1;
    }
    if (!strcmp(method, "PUT") && !strncmp(path, "/mods/unit/", 11) && strstr(path, "/archive")) {
        const char *h = g_stub.head;
        size_t want = 0, got = len;
        unsigned char *zbuf;
        while (h && (h = strchr(h, '\n')) != NULL) {
            h++;
            if (!_strnicmp(h, "Content-Length:", 15)) { want = (size_t)strtoul(h + 15, NULL, 10); break; }
        }
        zbuf = want ? (unsigned char *)malloc(want) : NULL;
        InterlockedIncrement(&g_bp.archive_puts);
        if (zbuf) {
            if (got) memcpy(zbuf, body, got > want ? want : got);
            while (got < want) {
                int rd = recv(s, (char *)zbuf + got, (int)(want - got), 0);
                if (rd <= 0) break;
                got += (size_t)rd;
            }
            /* Count ZIP local file header entries (PK\x03\x04) whose entry name is "images/shared.bimage". */
            for (size_t z = 0; z + 50 <= got; z++) {
                if (zbuf[z] == 0x50 && zbuf[z + 1] == 0x4b && zbuf[z + 2] == 0x03 && zbuf[z + 3] == 0x04 &&
                    zbuf[z + 26] == 20 && zbuf[z + 27] == 0 && !memcmp(zbuf + z + 30, "images/shared.bimage", 20)) {
                    InterlockedIncrement(&g_bp.shared_entries_in_zips);
                }
            }
            free(zbuf);
        }
        stub_json(s, 200, "{\"held\":false}");
        return 1;
    }
    if (!strcmp(method, "POST") && !strncmp(path, "/mods/unit/", 11) && strstr(path, "/complete")) {
        InterlockedIncrement(&g_bp.completes);
        stub_json(s, 200, "{\"held\":true}");
        return 1;
    }
    return 0;
}

static char g_top[MAX_PATH], g_root[MAX_PATH * 2];
static int g_roots;

/* A new mods folder: an empty record, as a fresh installation has. */
static void fresh(void)
{
    _snprintf_s(g_root, sizeof g_root, _TRUNCATE, "%s\\mods%d", g_top, ++g_roots);
    CreateDirectoryA(g_root, NULL);
    modclaim_set_root(g_root);
    memset(&S, 0, sizeof S);
    S.send_units = 1;
}

/* The entry `ref` of `section` (a copy, NULL none). */
static mpj *entry(const char *section, const char *ref)
{
    char *text = NULL;
    mpj *m = NULL, *e = NULL;
    if (sh_mb_record_get(g_root, section, &text) == 1 && text) m = mpj_parse(text, strlen(text));
    free(text);
    if (m && mpj_get(m, ref)) e = mpj_clone(mpj_get(m, ref));
    mpj_free(m);
    return e;
}

static long long num_of(const char *section, const char *ref, const char *key)
{
    mpj *e = entry(section, ref);
    const mpj *v = e ? mpj_get(e, key) : NULL;
    long long n = v && mpj_is_num(v) ? mpj_int(v) : -1;
    mpj_free(e);
    return n;
}

static int str_is(const char *section, const char *ref, const char *key, const char *want)
{
    mpj *e = entry(section, ref);
    int same = e && mpj_str_is(mpj_get(e, key), want);
    mpj_free(e);
    return same;
}

static int has(const char *section, const char *ref)
{
    mpj *e = entry(section, ref);
    int there = e != NULL;
    mpj_free(e);
    return there;
}

static int pending_count(void)
{
    char *text = NULL;
    mpj *m = NULL;
    int n = 0;
    if (sh_mb_record_get(g_root, MODCLAIM_PENDING_SECTION, &text) == 1 && text) m = mpj_parse(text, strlen(text));
    free(text);
    n = m && m->type == MPJ_OBJ ? m->n : 0;
    mpj_free(m);
    return n;
}

static const char *const BOTH[2] = { U1, U2 };
static const char *const ONE[1] = { U1 };
static const char *const THIRD[1] = { U3 };

/* A provisional claim acknowledged by the store, as FINISH makes it. */
static void protect(char ref[MODCLAIM_PROVISIONAL_CAP], const char *cloud)
{
    modclaim_map map = { cloud, "LOCAL-1", "Author" };
    char *why = NULL;
    CHECK(modclaim_provisional_ref(ref));
    CHECK(modclaim_protect(ref, BOTH, 2, &map, NULL, NULL, NULL, &why) == MODNET_OK);
    free(why);
}

static modclaim_launch_stats launch(void)
{
    modclaim_launch_stats st;
    memset(&st, 0, sizeof st);
    CHECK(modclaim_launch(NULL, &st) == MODNET_OK);
    return st;
}

int main(void)
{
    char keys[MAX_PATH * 2], url[64], *why = NULL;
    CHECK(mt_temp_dir("modclaim", g_top, sizeof g_top));
    _snprintf_s(keys, sizeof keys, _TRUNCATE, "%s\\publishing", g_top);
    modclaim_set_key_folder(keys);
    modclaim_set_clock(t_now);
    modclaim_set_budget(0);   /* a busy store is not waited out: every failure shows at once */
    CHECK(stub_start() > 0);
    stub_url(url, sizeof url);
    CHECK(modnet_set_base_url(url));
    g_stub.route = s_route;

    printf("-- the provisional ref: 128 random bits\n");
    {
        char a[MODCLAIM_PROVISIONAL_CAP], b[MODCLAIM_PROVISIONAL_CAP];
        size_t i;
        CHECK(modclaim_provisional_ref(a) && modclaim_provisional_ref(b));
        CHECK(!strncmp(a, MODCLAIM_PROVISIONAL_PREFIX, 8) && strlen(a) == 8 + 32 && strcmp(a, b));
        for (i = 8; i < strlen(a); i++) CHECK((a[i] >= '0' && a[i] <= '9') || (a[i] >= 'a' && a[i] <= 'f'));
        CHECK(modnet_valid_ref(a));
    }

    printf("-- happy path: protect, promote at the feed post, claim the item, release the provisional claim\n");
    {
        char ref[MODCLAIM_PROVISIONAL_CAP], found[MODCLAIM_PROVISIONAL_CAP];
        modclaim_provisional *v = NULL;
        char (*held)[MODNET_HASH_HEX + 1] = NULL;
        size_t n;
        fresh();
        protect(ref, "CLOUD-1");
        /* the record first, then the store: both hold it now */
        CHECK(s_find(ref) && s_find(ref)->active && s_find(ref)->n == 2 && s_find(ref)->rev == 1);
        CHECK(str_is(MODCLAIM_PENDING_SECTION, ref, "do", "provisional") && num_of(MODCLAIM_PENDING_SECTION, ref, "claimed") == 1);
        CHECK(num_of(MODCLAIM_PENDING_SECTION, ref, "created") == g_now && num_of(MODCLAIM_PENDING_SECTION, ref, "rev") == 1);
        CHECK(str_is(MODCLAIM_PENDING_SECTION, ref, "cloud", "CLOUD-1") && str_is(MODCLAIM_PENDING_SECTION, ref, "account", "Author"));
        CHECK(!has(MODCLAIM_CLAIMS_SECTION, ref));   /* never listed as a published map */
        n = modclaim_provisionals(&v);
        CHECK(n == 1 && v && !strcmp(v[0].ref, ref) && v[0].claimed && !v[0].item[0] && !strcmp(v[0].local, "LOCAL-1"));
        free(v);
        CHECK(modclaim_provisional_find("CLOUD-1", NULL, found) && !strcmp(found, ref));
        CHECK(modclaim_provisional_find(NULL, "LOCAL-1", found) && !strcmp(found, ref));
        CHECK(!modclaim_provisional_find("OTHER", "OTHER", found));
        /* A provisional is visible in the claim inventory. */
        n = modclaim_held(&held);
        CHECK(n == 2);
        free(held);
        /* the feed post */
        CHECK(modclaim_promote(ref, "item1", BOTH, 2));
        CHECK(str_is(MODCLAIM_PENDING_SECTION, "item1", "do", "claim") &&
              str_is(MODCLAIM_PENDING_SECTION, "item1", "provisional", ref) &&
              str_is(MODCLAIM_PENDING_SECTION, ref, "item", "item1"));
        CHECK(!modclaim_provisional_find("CLOUD-1", NULL, found));   /* promoted: no longer a fallback */
        CHECK(modclaim_claim("item1", BOTH, 2, NULL, NULL, NULL, &why) == MODNET_OK);
        CHECK(s_find("item1") && s_find("item1")->active && s_has(s_find("item1"), U1) && s_has(s_find("item1"), U2));
        CHECK(!s_find(ref)->active);   /* released once the item's claim landed */
        CHECK(has(MODCLAIM_CLAIMS_SECTION, "item1") && num_of(MODCLAIM_CLAIMS_SECTION, "item1", "rev") == 1);
        CHECK(pending_count() == 0 && modclaim_known("item1"));
        free(why); why = NULL;
    }

    printf("-- a crash at every step, and what the next start does\n");
    {
        char ref[MODCLAIM_PROVISIONAL_CAP];
        modclaim_launch_stats st;
        modclaim_reconcile_stats rs;
        const char *items[1];

        /* (1) before the provisional claim: nothing recorded, nothing sent */
        fresh();
        st = launch();
        CHECK(st.retried == 0 && st.provisional == 0 && S.claims == 0 && S.releases == 0 && pending_count() == 0);

        /* (2) recorded, then the crash before the acknowledgement was recorded (the store took it): released at the
         * next start, since the game publishes only after the acknowledgement is recorded */
        fresh();
        CHECK(modclaim_provisional_ref(ref));
        {
            char *t = sh_textf("{\"%s\":{\"do\":\"provisional\",\"units\":[\"%s\",\"%s\"],\"cloud\":\"C2\",\"local\":\"L2\","
                               "\"account\":\"Author\",\"created\":%lld}}", ref, U1, U2, g_now);
            CHECK(t && sh_mb_record_put(g_root, MODCLAIM_PENDING_SECTION, t));
            free(t);
        }
        s_put(ref, 1, 1, U1, U2);
        st = launch();
        CHECK(st.released == 1 && !s_find(ref)->active && pending_count() == 0);
        /* the same when the store never got it: its release finds none, and the entry goes */
        CHECK(modclaim_provisional_ref(ref));
        {
            char *t = sh_textf("{\"%s\":{\"do\":\"provisional\",\"units\":[\"%s\"],\"created\":%lld}}", ref, U1, g_now);
            CHECK(t && sh_mb_record_put(g_root, MODCLAIM_PENDING_SECTION, t));
            free(t);
        }
        st = launch();
        CHECK(st.released == 1 && pending_count() == 0);

        /* (3) acknowledged, then the crash before Bethesda accepted: kept until a complete listing past the margin */
        fresh();
        protect(ref, "C3");
        st = launch();
        CHECK(st.provisional == 1 && st.released == 0 && s_find(ref)->active);
        CHECK(MODCLAIM_MARGIN_SECONDS == 600);
        modclaim_set_active(ref);
        CHECK(modclaim_reconcile(ref, NULL, 0, 1, g_now + DAY, NULL, &rs, &why) == MODNET_OK);
        CHECK(rs.held && !rs.released && s_find(ref)->active);
        st = launch();
        CHECK(!st.provisional && !st.released && s_find(ref)->active);
        modclaim_set_active(NULL);
        CHECK(modclaim_reconcile(ref, NULL, 0, 1, g_now + 599, NULL, &rs, &why) == MODNET_OK);
        CHECK(rs.held && !rs.released && s_find(ref)->active && has(MODCLAIM_PENDING_SECTION, ref));
        CHECK(modclaim_reconcile(ref, NULL, 0, 0, g_now + 8 * DAY, NULL, &rs, &why) == MODNET_OK);
        CHECK(rs.held && !rs.released && s_find(ref)->active);   /* an incomplete listing holds it, however old */
        CHECK(modclaim_reconcile(ref, NULL, 0, 1, g_now + 600, NULL, &rs, &why) == MODNET_OK);
        CHECK(rs.released && !s_find(ref)->active && pending_count() == 0);

        /* (4) Bethesda accepted, then the crash before the feed post: the listing names the item, which is claimed
         * with the provisional units; the provisional claim goes only after the margin */
        fresh();
        protect(ref, "C4");
        items[0] = "item4";
        CHECK(modclaim_reconcile(ref, items, 1, 1, g_now + 599, NULL, &rs, &why) == MODNET_OK);
        CHECK(rs.listed == 1 && rs.claimed == 1 && rs.accounted == 1 && rs.held && s_find(ref)->active);
        CHECK(s_find("item4") && s_find("item4")->active && s_has(s_find("item4"), U1) && s_has(s_find("item4"), U2));
        CHECK(has(MODCLAIM_CLAIMS_SECTION, "item4"));
        S.claims = 0;
        CHECK(modclaim_reconcile(ref, items, 1, 1, g_now + 8 * DAY, NULL, &rs, &why) == MODNET_OK);
        CHECK(rs.accounted == 1 && rs.claimed == 0 && rs.released && S.claims == 0 && !s_find(ref)->active);

        /* (5) the feed post recorded the item's claim, then the crash before it was sent: the start sends it and
         * releases the provisional claim */
        fresh();
        protect(ref, "C5");
        CHECK(modclaim_promote(ref, "item5", BOTH, 2));
        st = launch();
        CHECK(st.settled >= 1 && s_find("item5") && s_find("item5")->active && !s_find(ref)->active);
        CHECK(pending_count() == 0 && has(MODCLAIM_CLAIMS_SECTION, "item5"));

        /* (6) the item's claim landed, then the release of the provisional claim did not: the start releases it */
        fresh();
        protect(ref, "C6");
        CHECK(modclaim_promote(ref, "item6", BOTH, 2));
        S.release_fail = 503;
        S.release_fail_n = 1;
        CHECK(modclaim_claim("item6", BOTH, 2, NULL, NULL, NULL, &why) == MODNET_OK);
        CHECK(s_find("item6")->active && s_find(ref)->active && has(MODCLAIM_PENDING_SECTION, ref));
        CHECK(!has(MODCLAIM_PENDING_SECTION, "item6"));
        st = launch();
        CHECK(st.released == 1 && !s_find(ref)->active && pending_count() == 0);
        free(why); why = NULL;
    }

    printf("-- a cancelled or failed publish releases its provisional claim, or records the release for the next start\n");
    {
        char ref[MODCLAIM_PROVISIONAL_CAP];
        modclaim_launch_stats st;
        fresh();
        protect(ref, "C7");
        CHECK(modclaim_abandon(ref, NULL, &why) == MODNET_OK && !s_find(ref)->active && pending_count() == 0);
        /* offline: recorded as a release, sent at the next start */
        protect(ref, "C7");
        S.release_fail = 503;
        S.release_fail_n = 1;
        CHECK(modclaim_abandon(ref, NULL, &why) == MODNET_E_UNAVAILABLE);
        CHECK(str_is(MODCLAIM_PENDING_SECTION, ref, "do", "release") && s_find(ref)->active);
        free(why); why = NULL;
        st = launch();
        CHECK(st.settled == 1 && !s_find(ref)->active && pending_count() == 0);
        /* the provisional claim itself got no answer: the publish stops and nothing is left behind */
        CHECK(modclaim_provisional_ref(ref));
        S.claim_fail = 503;
        S.claim_fail_n = 1;
        {
            modclaim_map map = { "C8", "L8", "Author" };
            CHECK(modclaim_protect(ref, BOTH, 2, &map, NULL, NULL, NULL, &why) == MODNET_E_UNAVAILABLE);
        }
        CHECK(pending_count() == 0 && !s_find(ref));
        free(why); why = NULL;
    }

    printf("-- a stale revision is recovered through GET /mods/map/claim, never rebased blindly\n");
    {
        modclaim_launch_stats st;
        /* the store holds the same set at rev 5 (this computer lost its record): recorded, nothing claimed again */
        fresh();
        s_put("item10", 5, 1, U1, NULL);
        CHECK(modclaim_claim("item10", ONE, 1, NULL, NULL, NULL, &why) == MODNET_OK);
        CHECK(S.reads == 1 && s_find("item10")->rev == 5 && num_of(MODCLAIM_CLAIMS_SECTION, "item10", "rev") == 5);
        /* only the digest: the same answer */
        fresh();
        S.send_units = 0;
        s_put("item10", 5, 1, U1, NULL);
        CHECK(modclaim_claim("item10", ONE, 1, NULL, NULL, NULL, &why) == MODNET_OK && s_find("item10")->rev == 5);
        /* a publish now with another set: sent again after the stored rev */
        fresh();
        s_put("item11", 5, 1, U1, NULL);
        CHECK(modclaim_claim("item11", BOTH, 2, NULL, NULL, NULL, &why) == MODNET_OK);
        CHECK(s_find("item11")->rev == 6 && s_has(s_find("item11"), U2) && num_of(MODCLAIM_CLAIMS_SECTION, "item11", "rev") == 6);
        /* a queued claim older than the store's newer claim of another set: the claim names both */
        fresh();
        s_put("item12", 3, 1, U3, NULL);
        CHECK(modclaim_queue("item12", ONE, 1));
        st = launch();
        CHECK(st.settled == 1 && s_find("item12")->rev == 4 && s_has(s_find("item12"), U1) && s_has(s_find("item12"), U3));
        CHECK(pending_count() == 0);
        /* the same when the store names only the digest: neither set may replace the other; it stays queued */
        fresh();
        S.send_units = 0;
        s_put("item13", 3, 1, U3, NULL);
        CHECK(modclaim_queue("item13", ONE, 1));
        st = launch();
        CHECK(st.settled == 0 && s_find("item13")->rev == 3 && s_has(s_find("item13"), U3) && !s_has(s_find("item13"), U1));
        CHECK(num_of(MODCLAIM_PENDING_SECTION, "item13", "error") == MODNET_E_CONFLICT &&
              num_of(MODCLAIM_PENDING_SECTION, "item13", "retry_at") == -1);   /* a conflict is asked again at the next start */
        /* a queued release older than a newer claim of the item: the newer claim stands */
        fresh();
        s_put("item14", 1, 1, U1, NULL);
        CHECK(modclaim_claim("item14", ONE, 1, NULL, NULL, NULL, &why) == MODNET_OK);   /* rev 1 recorded */
        CHECK(modclaim_queue("item14", NULL, 0) && num_of(MODCLAIM_PENDING_SECTION, "item14", "base") == 1);
        s_find("item14")->rev = 3;   /* claimed again elsewhere */
        st = launch();
        CHECK(st.settled == 1 && s_find("item14")->active && s_find("item14")->rev == 3 && pending_count() == 0);
        /* a live release after a stale answer: sent at the stored rev */
        fresh();
        s_put("item15", 1, 1, U1, NULL);
        CHECK(modclaim_claim("item15", ONE, 1, NULL, NULL, NULL, &why) == MODNET_OK);
        s_find("item15")->rev = 4;
        CHECK(modclaim_release("item15", NULL, &why) == MODNET_OK && !s_find("item15")->active && s_find("item15")->rev == 5);
        free(why); why = NULL;
    }

    printf("-- 403 quota against 429 rate\n");
    {
        modclaim_launch_stats st;
        int claims;
        fresh();
        /* a quota refusal is its own code; queued, it waits a day and is not asked at every start */
        S.claim_fail = 403;
        S.claim_fail_n = 1;
        CHECK(modclaim_claim("item20", ONE, 1, NULL, NULL, NULL, &why) == MODNET_E_QUOTA);
        CHECK(why && strstr(why, "MB") != NULL);
        free(why); why = NULL;
        CHECK(modclaim_queue_failed("item20", ONE, 1, MODNET_E_QUOTA));
        CHECK(num_of(MODCLAIM_PENDING_SECTION, "item20", "error") == MODNET_E_QUOTA &&
              num_of(MODCLAIM_PENDING_SECTION, "item20", "retry_at") == g_now + DAY);
        claims = S.claims;
        st = launch();
        CHECK(st.deferred == 1 && st.retried == 0 && S.claims == claims);
        g_now += DAY + 1;
        /* asked again a day later; refused again, the day starts over and the launch counts it */
        S.claim_fail = 403;
        S.claim_fail_n = 1;
        st = launch();
        CHECK(st.retried == 1 && st.quota == 1 && num_of(MODCLAIM_PENDING_SECTION, "item20", "retry_at") == g_now + DAY);
        g_now += DAY + 1;
        st = launch();
        CHECK(st.settled == 1 && s_find("item20")->active && pending_count() == 0);
        /* a rate limit is transient: queued without a wait, retried at the very next start */
        S.claim_fail = 429;
        S.claim_fail_n = 1;
        CHECK(modclaim_claim("item21", ONE, 1, NULL, NULL, NULL, &why) == MODNET_E_RATE);
        free(why); why = NULL;
        CHECK(modclaim_queue_failed("item21", ONE, 1, MODNET_E_RATE));
        CHECK(num_of(MODCLAIM_PENDING_SECTION, "item21", "retry_at") == -1);
        st = launch();
        CHECK(st.settled == 1 && s_find("item21")->active);
        /* a protect refused for the quota stops the publish with that code */
        {
            char ref[MODCLAIM_PROVISIONAL_CAP];
            modclaim_map map = { "C9", "L9", "Author" };
            CHECK(modclaim_provisional_ref(ref));
            S.claim_fail = 403;
            S.claim_fail_n = 1;
            CHECK(modclaim_protect(ref, BOTH, 2, &map, NULL, NULL, NULL, &why) == MODNET_E_QUOTA);
            CHECK(!has(MODCLAIM_PENDING_SECTION, ref));
            free(why); why = NULL;
        }
    }

    printf("-- a record that cannot be written stops the step that needs it (fail closed)\n");
    {
        char blocked[MAX_PATH * 2], ref[MODCLAIM_PROVISIONAL_CAP];
        modclaim_map map = { "C10", "L10", "Author" };
        FILE *f;
        int claims;
        fresh();
        /* the mods folder's parent is a file: nothing under it can be written */
        _snprintf_s(blocked, sizeof blocked, _TRUNCATE, "%s\\blocked", g_top);
        CHECK(fopen_s(&f, blocked, "wb") == 0 && f);
        if (f) fclose(f);
        _snprintf_s(g_root, sizeof g_root, _TRUNCATE, "%s\\mods", blocked);
        modclaim_set_root(g_root);
        claims = S.claims;
        CHECK(modclaim_provisional_ref(ref));
        CHECK(modclaim_protect(ref, BOTH, 2, &map, NULL, NULL, NULL, &why) == MODNET_E_LOCAL);
        CHECK(S.claims == claims);   /* the store is never asked to protect what this computer could not record */
        free(why); why = NULL;
        CHECK(!modclaim_queue("item30", ONE, 1));
        CHECK(!modclaim_promote(ref, "item30", BOTH, 2));
        /* the store took a claim this computer could not record: reported, never reported as done */
        CHECK(modclaim_claim("item31", ONE, 1, NULL, NULL, NULL, &why) == MODNET_E_LOCAL && s_find("item31")->active);
        free(why); why = NULL;
    }

    printf("-- the launch's reconcile: what it accounts for, and what holds the provisional claim\n");
    {
        char ref[MODCLAIM_PROVISIONAL_CAP];
        modclaim_reconcile_stats rs;
        const char *items[3];
        fresh();
        protect(ref, "C11");
        /* recorded here and covering: accounted without a request */
        CHECK(modclaim_claim("item40", BOTH, 2, NULL, NULL, NULL, &why) == MODNET_OK);
        /* at the store, covering, recorded nowhere here: recorded now */
        s_put("item41", 2, 1, U1, U2);
        items[0] = "item40";
        items[1] = "item41";
        S.reads = 0;
        CHECK(modclaim_reconcile(ref, items, 2, 1, g_now + 8 * DAY, NULL, &rs, &why) == MODNET_OK);
        CHECK(rs.listed == 2 && rs.accounted == 2 && rs.claimed == 0 && rs.released && S.reads == 1);
        CHECK(has(MODCLAIM_CLAIMS_SECTION, "item41") && num_of(MODCLAIM_CLAIMS_SECTION, "item41", "rev") == 2);
        /* an item whose active claim names another set the store does not show: unaccounted, so the provisional
         * claim is held even on a complete listing past the margin */
        fresh();
        S.send_units = 0;
        protect(ref, "C12");
        s_put("item42", 2, 1, U3, NULL);
        items[0] = "item42";
        CHECK(modclaim_reconcile(ref, items, 1, 1, g_now + 8 * DAY, NULL, &rs, &why) == MODNET_OK);
        CHECK(rs.unaccounted == 1 && rs.held && !rs.released && s_find(ref)->active && s_find("item42")->n == 1);
        /* an item with a queued claim of its own: the queue settles it first; held */
        fresh();
        protect(ref, "C13");
        CHECK(modclaim_queue("item43", THIRD, 1));
        items[0] = "item43";
        CHECK(modclaim_reconcile(ref, items, 1, 1, g_now + 8 * DAY, NULL, &rs, &why) == MODNET_OK);
        CHECK(rs.unaccounted == 1 && rs.held && s_find(ref)->active);
        /* an item claimed with fewer units than the publish protected: claimed again with both sets */
        fresh();
        protect(ref, "C14");
        s_put("item44", 1, 1, U3, NULL);
        items[0] = "item44";
        CHECK(modclaim_reconcile(ref, items, 1, 1, g_now + 8 * DAY, NULL, &rs, &why) == MODNET_OK);
        CHECK(rs.claimed == 1 && rs.released && s_has(s_find("item44"), U1) && s_has(s_find("item44"), U2) &&
              s_has(s_find("item44"), U3));
        /* the store does not answer: nothing is judged; held */
        fresh();
        protect(ref, "C15");
        items[0] = "item45";
        S.claim_fail = 503;
        S.claim_fail_n = 4;
        CHECK(modclaim_reconcile(ref, items, 1, 1, g_now + 8 * DAY, NULL, &rs, &why) != MODNET_OK);
        CHECK(rs.held && !rs.released && s_find(ref)->active);
        /* a provisional claim settled meanwhile: nothing to do */
        CHECK(modclaim_abandon(ref, NULL, &why) == MODNET_OK);
        CHECK(modclaim_reconcile(ref, items, 1, 1, g_now + 8 * DAY, NULL, &rs, &why) == MODNET_OK && !rs.listed);
        free(why); why = NULL;
    }

    printf("-- double stale 409 merge without UAF, empty-units guard, and promoted provisional isolation\n");
    {
        modclaim_launch_stats st;
        modclaim_reconcile_stats rs;
        char ref[MODCLAIM_PROVISIONAL_CAP];
        const char *items[2];
        /* (1) Two consecutive 409 stale conflicts during merge=1 claim: value-copies hashes and retains all 3 units */
        fresh();
        s_put("item50", 2, 1, U2, NULL);
        S.bump_on_conflict = 1;
        CHECK(modclaim_queue("item50", ONE, 1));
        CHECK(modclaim_launch(NULL, &st) == MODNET_OK && st.settled == 1);
        CHECK(s_find("item50") && s_find("item50")->rev == 4 && s_has(s_find("item50"), U1) &&
              s_has(s_find("item50"), U2) && s_has(s_find("item50"), U3));
        /* (2) When all units are absent locally and missing at the store, never send an empty "units":[] claim */
        fresh();
        S.missing_409 = 1;
        CHECK(modclaim_claim("item51", ONE, 1, NULL, NULL, NULL, &why) == MODNET_E_CONFLICT);
        CHECK(S.empty_claims == 0 && why && why[0]);
        S.missing_409 = 0;
        free(why); why = NULL;
        /* (3) Promoted provisional whose item is still queued: launch does not trigger reconcile,
         * and reconcile never attaches its units to another item in the same cloud slot. */
        fresh();
        protect(ref, "C20");
        CHECK(modclaim_promote(ref, "item52", BOTH, 2));
        CHECK(modclaim_queue_failed("item52", BOTH, 2, MODNET_E_QUOTA));
        CHECK(modclaim_launch(NULL, &st) == MODNET_OK && st.provisional == 0 && st.deferred == 1);
        s_put("item51_other", 1, 1, U3, NULL);
        items[0] = "item51_other";
        items[1] = "item52";
        CHECK(modclaim_reconcile(ref, items, 2, 1, g_now + 8 * DAY, NULL, &rs, &why) == MODNET_OK);
        CHECK(rs.listed == 1 && rs.unaccounted == 1 && rs.held && !rs.released);
        CHECK(s_find("item51_other")->n == 1 && !s_has(s_find("item51_other"), U1));
        /* Queuing a release over a queued claim carrying a provisional converts the provisional to release. */
        CHECK(modclaim_queue("item52", NULL, 0));
        CHECK(str_is(MODCLAIM_PENDING_SECTION, ref, "do", "release"));
        /* Responses to an older worker request cannot erase a release queued by Unpublish. */
        CHECK(modclaim_queue_failed("item52", BOTH, 2, MODNET_E_UNAVAILABLE));
        CHECK(str_is(MODCLAIM_PENDING_SECTION, "item52", "do", "release"));
        CHECK(modclaim_claim("item52", BOTH, 2, NULL, NULL, NULL, &why) == MODNET_OK);
        CHECK(str_is(MODCLAIM_PENDING_SECTION, "item52", "do", "release"));
        free(why); why = NULL;
    }

    printf("-- POST /mods/units/begin batch planning, cross-unit missing-blob byte deduplication, 404 fallback, and deduplicated upload\n");
    {
        /* 3 units sharing one 32 KB blob B_SHARED; units 0 and 1 also carry unique 4 KB blobs B0 and B1, while unit 2
         * carries ONLY B_SHARED (so after cross-unit dedup, unit 2 uploads 0 archives and completes directly). */
        int (*prev_route)(SOCKET, const char *, const char *, const char *, size_t) = g_stub.route;
        unsigned char *shared_bytes = (unsigned char *)malloc(32768);
        unsigned char *b0_bytes = (unsigned char *)malloc(4096);
        unsigned char *b1_bytes = (unsigned char *)malloc(4096);
        char m0[1024], m1[1024], m2[1024], cmods[MAX_PATH * 2];
        const char *u_list[3];
        int damaged = 0;
        modclaim_plan plan;

        CHECK(shared_bytes && b0_bytes && b1_bytes);
        memset(&g_bp, 0, sizeof g_bp);
        memset(shared_bytes, 0xA5, 32768);
        memset(b0_bytes, 0x11, 4096);
        memset(b1_bytes, 0x22, 4096);
        sh_mb_sha256_hex(shared_bytes, 32768, g_bp.shared_sha);
        sh_mb_sha256_hex(b0_bytes, 4096, g_bp.u0_sha);
        sh_mb_sha256_hex(b1_bytes, 4096, g_bp.u1_sha);

        _snprintf_s(cmods, sizeof cmods, _TRUNCATE, "%s\\batch_claim_mods", g_top);
        CreateDirectoryA(cmods, NULL);
        sh_cache_set_mods_root(cmods);
        strcpy_s(g_root, sizeof g_root, cmods);
        modclaim_set_root(g_root);
        CHECK(sh_cache_import_blob(g_bp.shared_sha, shared_bytes, 32768, &damaged) && !damaged);
        CHECK(sh_cache_import_blob(g_bp.u0_sha, b0_bytes, 4096, &damaged) && !damaged);
        CHECK(sh_cache_import_blob(g_bp.u1_sha, b1_bytes, 4096, &damaged) && !damaged);

        _snprintf_s(m0, sizeof m0, _TRUNCATE,
                    "{\"files\":[{\"path\":\"images/shared.bimage\",\"sha256\":\"%s\",\"size\":32768},"
                    "{\"path\":\"images/u0.bimage\",\"sha256\":\"%s\",\"size\":4096}],\"format\":2,"
                    "\"root\":{\"kind\":\"entity\",\"name\":\"entities/u0\"}}",
                    g_bp.shared_sha, g_bp.u0_sha);
        _snprintf_s(m1, sizeof m1, _TRUNCATE,
                    "{\"files\":[{\"path\":\"images/shared.bimage\",\"sha256\":\"%s\",\"size\":32768},"
                    "{\"path\":\"images/u1.bimage\",\"sha256\":\"%s\",\"size\":4096}],\"format\":2,"
                    "\"root\":{\"kind\":\"entity\",\"name\":\"entities/u1\"}}",
                    g_bp.shared_sha, g_bp.u1_sha);
        _snprintf_s(m2, sizeof m2, _TRUNCATE,
                    "{\"files\":[{\"path\":\"images/shared.bimage\",\"sha256\":\"%s\",\"size\":32768}],\"format\":2,"
                    "\"root\":{\"kind\":\"entity\",\"name\":\"entities/u2\"}}",
                    g_bp.shared_sha);
        sh_mb_sha256_hex(m0, strlen(m0), g_bp.h0);
        sh_mb_sha256_hex(m1, strlen(m1), g_bp.h1);
        sh_mb_sha256_hex(m2, strlen(m2), g_bp.h2);
        CHECK(sh_cache_put_manifest(g_bp.h0, m0, strlen(m0)));
        CHECK(sh_cache_put_manifest(g_bp.h1, m1, strlen(m1)));
        CHECK(sh_cache_put_manifest(g_bp.h2, m2, strlen(m2)));
        u_list[0] = g_bp.h0;
        u_list[1] = g_bp.h1;
        u_list[2] = g_bp.h2;

        g_stub.route = batch_publish_route;

        /* 1. Batch POST /mods/units/begin + cross-unit missing-blob byte deduplication + upload skipping 2nd begin. */
        CHECK(modclaim_plan_units(u_list, 3, &plan, NULL, &why) == MODNET_OK);
        CHECK(g_bp.batch_begins == 1 && g_bp.single_begins == 0);
        CHECK(plan.missing == 3 && plan.absent == 0 && plan.removed == 0);
        /* Exact deduplicated missing bytes: 32768 + 4096 + 4096 = 40960 (NOT 3*32768 + 8192 = 106496!). */
        CHECK(plan.missing_bytes == 40960ull);
        sh_cache_set_map_folders(cmods, cmods);
        {
            sh_cache_sweep_stats preview;
            sh_cache_preview_clear(&preview);
            CHECK(!preview.unreadable && preview.bytes_kept == 40960ull && !preview.bytes_removed);
        }
        CHECK(plan.bytes[0] == 36864ull && plan.bytes[1] == 4096ull && plan.bytes[2] == 0ull);
        CHECK(modclaim_upload(&plan, NULL, &why) == MODNET_OK);
        /* Upload skipped 2nd begin completely, uploaded 2 archives (units 0 & 1), sent shared.bimage ONCE, completed all 3! */
        CHECK(g_bp.batch_begins == 1 && g_bp.single_begins == 0);
        CHECK(g_bp.archive_puts == 2);
        CHECK(g_bp.shared_entries_in_zips == 1);
        CHECK(g_bp.completes == 3);
        modclaim_plan_free(&plan);

        /* 2. 404 fallback on POST /mods/units/begin -> 6-way parallel modnet_begin_unit with identical deduped bytes. */
        g_bp.batch_begin_404 = 1;
        g_bp.batch_begins = g_bp.single_begins = g_bp.archive_puts = g_bp.completes = g_bp.shared_entries_in_zips = 0;
        CHECK(modclaim_plan_units(u_list, 3, &plan, NULL, &why) == MODNET_OK);
        CHECK(g_bp.batch_begins == 1 && g_bp.single_begins == 3);
        CHECK(plan.missing == 3 && plan.missing_bytes == 40960ull);
        modclaim_plan_free(&plan);

        free(why); why = NULL;
        free(shared_bytes);
        free(b0_bytes);
        free(b1_bytes);
        g_stub.route = prev_route;
        {
            modclaim_map map = {"CLOUD-2", "LOCAL-2", "Author"};
            char ref[MODCLAIM_PROVISIONAL_CAP], (*held)[MODNET_HASH_HEX + 1] = NULL;
            sh_cache_sweep_stats preview, swept;
            modclaim_launch_stats st;
            int claims;
            memset(&S, 0, sizeof S);
            S.send_units = 1;
            CHECK(modclaim_claim("item60", u_list, 3, NULL, NULL, NULL, &why) == MODNET_OK);
            CHECK(modclaim_provisional_ref(ref));
            CHECK(modclaim_protect(ref, u_list, 3, &map, NULL, NULL, NULL, &why) == MODNET_OK);
            sh_cache_preview_clear(&preview);
            CHECK(!preview.unreadable && !preview.bytes_kept && preview.bytes_removed == 40960ull);
            CHECK(sh_cache_sweep_kept(1, &swept) && swept.bytes_removed == preview.bytes_removed && !swept.bytes_kept);
            CHECK(modclaim_held(&held) == 3);
            CHECK(has(MODCLAIM_CLAIMS_SECTION, "item60") && has(MODCLAIM_PENDING_SECTION, ref));
            free(held);
            S.missing_409 = 1;
            claims = S.claims;
            CHECK(modclaim_launch(NULL, &st) == MODNET_OK && !st.uploaded && !st.repaired && S.claims == claims);
            free(why); why = NULL;
        }
        sh_cache_set_map_folders(NULL, NULL);
        sh_cache_set_mods_root(NULL);
    }

    g_stub.route = NULL;
    modnet_shutdown();
    stub_stop();
    mt_remove_tree(g_top);
    printf("modclaim_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
