/* modworkshop.c -- the Workshop on this computer (modworkshop.h). */
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "backend_log.h"
#include "modworkshop.h"
#include "modunit.h"
#include "modcache.h"
#include "modlibrary.h"
#include "modmanifest.h"
#include "modpin.h"
#include "modsalt.h"
#include "saved_maps.h"
#include "mp_json.h"
#include "../common/text.h"

#ifndef SNAPMAP_PLUS_VERSION
#define SNAPMAP_PLUS_VERSION "dev"
#endif

/* ------------------------------------------------------------------ state */

static SRWLOCK g_lock = SRWLOCK_INIT;          /* the settings below and the notices */
static char *g_root;                           /* sh_ws_set_root */
static char *g_version;                        /* sh_ws_set_product_version */
static sh_mb_resolver g_resolver;
static int g_resolver_set;
static sh_ws_signer_fn g_signer;
static int (*g_safe)(void);
static int (*g_rescan)(void);
static int g_rescan_pending;   /* main thread: one safe swap awaiting publication */
static int g_sweep_after_rescan;
static void (*g_browser)(const char *url);
static long long (*g_clock_ms)(void);
static char *g_notices;                        /* newline-separated sentences for the Mods tab */
static volatile LONG g_sync_running, g_sync_done, g_sync_rescan, g_sync_again;
static SRWLOCK g_known_lock = SRWLOCK_INIT;
static SRWLOCK g_materialize_lock = SRWLOCK_INIT;
static char *g_known;                            /* ",<id>,<id>,"; NULL before the first sync */
static long long g_known_checked;
static long long g_last_sync_ms;                 /* timestamp of last sync start or finish */
static long long g_account_checked;              /* last time sh_ws_linked() was checked for periodic account poll */
static long long g_retry_at_ms;                  /* earliest time a transient-failure retry may fire */
static int g_retry_streak;                       /* consecutive transient sync failures (0 when healthy) */
static int g_retry_needed;                       /* 1 when a transient sync failure awaits automatic retry */
#define WS_KNOWN_CHECK_MS      15000LL           /* local record check for snapmapplus:// subscriptions */
#define WS_ACCOUNT_POLL_MS     60000LL           /* periodic linked-account sync cadence outside Play */
#define WS_RETRY_BASE_MS       30000LL           /* initial transient-failure retry backoff */
#define WS_RETRY_MAX_MS       300000LL           /* capped exponential retry backoff (5 min) */

static long long ws_retry_delay_ms(int streak)
{
    if (streak <= 1) return WS_RETRY_BASE_MS;
    if (streak == 2) return 60000LL;
    if (streak == 3) return 120000LL;
    return WS_RETRY_MAX_MS;
}

static void ws_sync_reset_backoff(void)
{
    AcquireSRWLockExclusive(&g_known_lock);
    g_retry_streak = 0;
    g_retry_at_ms = 0;
    g_retry_needed = 0;
    ReleaseSRWLockExclusive(&g_known_lock);
}
/* The release the sync downloads (g_lock): its transfers' bytes, the finished ones in base. */
static struct { int on; char id[SH_WS_ID_LEN + 1]; long long seq; unsigned long long base, cur, total; } g_dl;

/* Live publish upload progress (queried from any thread via sh_ws_ui(SH_WS_UI_READ, "publishProgress", ...)). */
static SRWLOCK g_pub_prog_lock = SRWLOCK_INIT;
static struct {
    int active;
    char stage[32];
    unsigned long long done_bytes;
    unsigned long long total_bytes;
    unsigned long long done_files;
    unsigned long long total_files;
    unsigned long long media_done;
    unsigned long long media_total;
    char label[128];
    unsigned long long base_bytes;
    unsigned long long cur_bytes;
} g_pub_prog;

static void ws_pub_prog_clear(void)
{
    AcquireSRWLockExclusive(&g_pub_prog_lock);
    memset(&g_pub_prog, 0, sizeof g_pub_prog);
    ReleaseSRWLockExclusive(&g_pub_prog_lock);
}

static void ws_pub_prog_begin(const char *label, unsigned long long media_total)
{
    AcquireSRWLockExclusive(&g_pub_prog_lock);
    memset(&g_pub_prog, 0, sizeof g_pub_prog);
    g_pub_prog.active = 1;
    strcpy_s(g_pub_prog.stage, sizeof g_pub_prog.stage, "packaging");
    g_pub_prog.media_total = media_total;
    if (label && label[0]) strncpy_s(g_pub_prog.label, sizeof g_pub_prog.label, label, _TRUNCATE);
    ReleaseSRWLockExclusive(&g_pub_prog_lock);
}

static void ws_pub_prog_stage(const char *stage, const char *label)
{
    AcquireSRWLockExclusive(&g_pub_prog_lock);
    if (stage) strncpy_s(g_pub_prog.stage, sizeof g_pub_prog.stage, stage, _TRUNCATE);
    if (label) strncpy_s(g_pub_prog.label, sizeof g_pub_prog.label, label, _TRUNCATE);
    ReleaseSRWLockExclusive(&g_pub_prog_lock);
}

static void ws_pub_prog_set_unit(unsigned long long files, unsigned long long bytes)
{
    AcquireSRWLockExclusive(&g_pub_prog_lock);
    g_pub_prog.total_files = files;
    g_pub_prog.total_bytes = bytes;
    g_pub_prog.done_files = 0;
    g_pub_prog.done_bytes = 0;
    g_pub_prog.base_bytes = 0;
    g_pub_prog.cur_bytes = 0;
    ReleaseSRWLockExclusive(&g_pub_prog_lock);
}

static void ws_pub_prog_upload_cb(void *context, unsigned long long done, unsigned long long total)
{
    const modnet_io *outer = (const modnet_io *)context;
    AcquireSRWLockExclusive(&g_pub_prog_lock);
    if (done < g_pub_prog.cur_bytes) g_pub_prog.base_bytes += g_pub_prog.cur_bytes;
    g_pub_prog.cur_bytes = done;
    {
        unsigned long long sum = g_pub_prog.base_bytes + g_pub_prog.cur_bytes;
        if (g_pub_prog.total_bytes && sum > g_pub_prog.total_bytes) sum = g_pub_prog.total_bytes;
        else if (!g_pub_prog.total_bytes && total) g_pub_prog.total_bytes = total;
        g_pub_prog.done_bytes = sum;
        if (g_pub_prog.total_files && g_pub_prog.total_bytes && !strcmp(g_pub_prog.stage, "uploading"))
            g_pub_prog.done_files = (sum * g_pub_prog.total_files) / g_pub_prog.total_bytes;
    }
    ReleaseSRWLockExclusive(&g_pub_prog_lock);
    if (outer && outer->progress) outer->progress(outer->context, done, total);
}

static void ws_logf(const char *fmt, ...)
{
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(line, sizeof line, _TRUNCATE, fmt, ap);
    va_end(ap);
    backend_log(line);
}

static void ws_notice(const char *sentence)
{
    char *next;
    if (!sentence || !sentence[0]) return;
    AcquireSRWLockExclusive(&g_lock);
    if (!g_notices || !strstr(g_notices, sentence)) {
        next = g_notices ? sh_textf("%s\n%s", g_notices, sentence) : sh_text(sentence);
        if (next) { free(g_notices); g_notices = next; }
    }
    ReleaseSRWLockExclusive(&g_lock);
    ws_logf("MODS: workshop: %s", sentence);
}

char *sh_ws_take_notices(void)
{
    char *n;
    AcquireSRWLockExclusive(&g_lock);
    n = g_notices;
    g_notices = NULL;
    ReleaseSRWLockExclusive(&g_lock);
    return n;
}

void sh_ws_reset(void)
{
    AcquireSRWLockExclusive(&g_lock);
    free(g_notices);
    g_notices = NULL;
    ReleaseSRWLockExclusive(&g_lock);
    AcquireSRWLockExclusive(&g_known_lock);
    free(g_known);
    g_known = NULL;
    g_known_checked = 0;
    g_last_sync_ms = 0;
    g_account_checked = 0;
    g_retry_at_ms = 0;
    g_retry_streak = 0;
    g_retry_needed = 0;
    ReleaseSRWLockExclusive(&g_known_lock);
    InterlockedExchange(&g_sync_done, 0);
    InterlockedExchange(&g_sync_rescan, 0);
    g_rescan_pending = 0;
    g_sweep_after_rescan = 0;
    InterlockedExchange(&g_sync_again, 0);
    ws_pub_prog_clear();
}

int sh_ws_id_valid(const char *id)
{
    size_t i;
    if (!id || !(id[0] >= 'a' && id[0] <= 'z')) return 0;
    for (i = 1; i < SH_WS_ID_LEN; i++)
        if (!((id[i] >= 'a' && id[i] <= 'z') || (id[i] >= '0' && id[i] <= '9'))) return 0;
    return id[SH_WS_ID_LEN] == 0;
}

static int ws_hex64(const char *s)
{
    size_t i;
    if (!s) return 0;
    for (i = 0; i < MODNET_HASH_HEX; i++) if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return 0;
    return s[MODNET_HASH_HEX] == 0;
}

void sh_ws_set_root(const char *root)
{
    AcquireSRWLockExclusive(&g_lock);
    free(g_root);
    g_root = root ? sh_text(root) : NULL;
    ReleaseSRWLockExclusive(&g_lock);
}

char *sh_ws_root(void)
{
    char *r = NULL, *cache, *cut;
    AcquireSRWLockShared(&g_lock);
    if (g_root) r = sh_text(g_root);
    ReleaseSRWLockShared(&g_lock);
    if (r) return r;
    /* <data>\cache\content -> <data>\workshop */
    if (!(cache = sh_cache_root())) return NULL;
    if ((cut = strrchr(cache, '\\')) != NULL) *cut = 0;
    if ((cut = strrchr(cache, '\\')) != NULL) *cut = 0;
    r = sh_textf("%s\\workshop", cache);
    free(cache);
    return r;
}

char *sh_ws_release_dir(const char *id)
{
    char *root, *dir;
    if (!sh_ws_id_valid(id) || !(root = sh_ws_root())) return NULL;
    dir = sh_textf("%s\\%s", root, id);
    free(root);
    return dir;
}

void sh_ws_set_product_version(const char *version)
{
    AcquireSRWLockExclusive(&g_lock);
    free(g_version);
    g_version = version ? sh_text(version) : NULL;
    ReleaseSRWLockExclusive(&g_lock);
}

/* "v1.2.3" or "1.2.3" into four numbers; 0 when it is no version (a local "dev" build). */
static int ws_version(const char *v, unsigned long parts[4])
{
    int n = 0;
    memset(parts, 0, 4 * sizeof *parts);
    if (!v) return 0;
    if (*v == 'v' || *v == 'V') v++;
    while (n < 4 && *v >= '0' && *v <= '9') {
        char *end;
        parts[n++] = strtoul(v, &end, 10);
        v = end;
        if (*v != '.') break;
        v++;
    }
    return n;
}

int sh_ws_product_ok(const char *product_min)
{
    unsigned long need[4], have[4];
    char *mine;
    int ok = 1, i;
    if (!product_min || !product_min[0] || !ws_version(product_min, need)) return 1;
    AcquireSRWLockShared(&g_lock);
    mine = sh_text(g_version ? g_version : SNAPMAP_PLUS_VERSION);
    ReleaseSRWLockShared(&g_lock);
    if (mine && ws_version(mine, have)) {
        for (i = 0; i < 4; i++) {
            if (have[i] > need[i]) break;
            if (have[i] < need[i]) { ok = 0; break; }
        }
    }
    /* a build without a release tag ("dev") is newer than every release */
    free(mine);
    return ok;
}

void sh_ws_set_resolver(const sh_mb_resolver *resolver)
{
    AcquireSRWLockExclusive(&g_lock);
    if (resolver) { g_resolver = *resolver; g_resolver_set = 1; }
    else { memset(&g_resolver, 0, sizeof g_resolver); g_resolver_set = 0; }
    ReleaseSRWLockExclusive(&g_lock);
}

static sh_mb_resolver ws_resolver(void)
{
    sh_mb_resolver r;
    AcquireSRWLockShared(&g_lock);
    r = g_resolver;
    ReleaseSRWLockShared(&g_lock);
    return r;
}

void sh_ws_set_signer(sh_ws_signer_fn fn) { g_signer = fn; }
void sh_ws_set_safe_point(int (*fn)(void)) { g_safe = fn; }
void sh_ws_set_rescan(int (*fn)(void)) { g_rescan = fn; }
void sh_ws_set_browser(void (*open)(const char *url)) { g_browser = open; }
void sh_ws_set_clock_ms(long long (*now)(void)) { g_clock_ms = now; }

static long long ws_now_ms(void)
{
    FILETIME ft;
    ULARGE_INTEGER u;
    if (g_clock_ms) return g_clock_ms();
    GetSystemTimeAsFileTime(&ft);
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return (long long)((u.QuadPart - 116444736000000000ull) / 10000ull);
}

/* ------------------------------------------------------------------ JSON text */

static void ws_put(sh_text_buf *b, const char *s) { sh_text_append_str(b, s); }

static void ws_putf(sh_text_buf *b, const char *fmt, ...)
{
    char *s;
    va_list ap;
    va_start(ap, fmt);
    s = sh_vtextf(fmt, ap);
    va_end(ap);
    if (!s) { b->oom = 1; return; }
    sh_text_append_str(b, s);
    free(s);
}

/* A JSON string of UTF-8 `s`. */
static void ws_put_str(sh_text_buf *b, const char *s)
{
    const unsigned char *p = (const unsigned char *)(s ? s : "");
    sh_text_append(b, "\"", 1);
    for (; *p; p++) {
        if (*p == '"' || *p == '\\') { char e[2] = { '\\', (char)*p }; sh_text_append(b, e, 2); }
        else if (*p < 0x20) { char e[8]; _snprintf_s(e, sizeof e, _TRUNCATE, "\\u%04x", *p); sh_text_append_str(b, e); }
        else sh_text_append(b, (const char *)p, 1);
    }
    sh_text_append(b, "\"", 1);
}

/* The decoded UTF-8 of an mpj_parse string (its escaped body), malloc'd. */
static char *ws_dec(const mpj *v)
{
    char *quoted, *out;
    size_t got = 0;
    if (!v || v->type != MPJ_STR) return NULL;
    if (!(quoted = sh_textf("\"%s\"", v->text))) return NULL;
    out = (char *)malloc(v->len + 1);
    if (out && !mpj_decode_str(quoted, strlen(quoted), out, v->len + 1, &got)) { free(out); out = NULL; }
    if (out) out[got] = 0;
    free(quoted);
    return out;
}

static long long ws_int(const mpj *o, const char *key)
{
    const mpj *v = o ? mpj_get(o, key) : NULL;
    return v && mpj_is_num(v) ? mpj_int(v) : 0;
}

/* The store's error as a player reads it: its few codes (accounts.js, workshop.js) said in words, a sentence as it is,
 * and anything else as the network's own words. */
static const char *ws_store_words(const char *message, int code)
{
    static const struct { const char *code, *words; } known[] = {
        { "link_required", "this PC is not linked to a Workshop account. Use Link this PC first." },
        { "sign_in_required", "this PC is not linked to a Workshop account. Use Link this PC first." },
        { "account_inactive", "your Workshop account is not active." },
        { "quota", "you reached the Workshop's limit for this. Try again later." },
        { "removed", "this mod was removed from the Workshop." },
        { "code_unavailable", "the link code is no longer available. Start the link again." },
        { "device_code_expired", "the link code expired. Start the link again." },
        { "provider_unconfigured", "the Workshop cannot sign in right now. Try again later." },
    };
    size_t i;
    if (message && message[0]) {
        for (i = 0; i < sizeof known / sizeof known[0]; i++)
            if (!strcmp(message, known[i].code)) return known[i].words;
        if (strchr(message, ' ')) return message;
    }
    return modnet_code_text(code);
}

static const char *ws_str(const mpj *o, const char *key)
{
    const mpj *v = o ? mpj_get(o, key) : NULL;
    return v && v->type == MPJ_STR ? v->text : NULL;
}

/* ------------------------------------------------------------------ the record */

static const char *const g_listing_words[] = { "listed", "unlisted", "unpublished", "removed", "missing" };

static int ws_listing_of(const char *word)
{
    int i;
    for (i = 0; word && i < 5; i++) if (!strcmp(word, g_listing_words[i])) return i;
    return SH_WS_LISTED;
}

static void ws_sub_free(sh_ws_sub *s)
{
    free(s->name);
    free(s->published);
    memset(s, 0, sizeof *s);
}

void sh_ws_list_free(sh_ws_list *l)
{
    size_t i;
    if (!l) return;
    for (i = 0; i < l->count; i++) ws_sub_free(&l->subs[i]);
    free(l->subs);
    memset(l, 0, sizeof *l);
}

const sh_ws_sub *sh_ws_find(const sh_ws_list *l, const char *id)
{
    size_t i;
    for (i = 0; l && id && i < l->count; i++) if (!strcmp(l->subs[i].id, id)) return &l->subs[i];
    return NULL;
}

static sh_ws_sub *ws_find(sh_ws_list *l, const char *id) { return (sh_ws_sub *)sh_ws_find(l, id); }

static void ws_release_read(const mpj *o, sh_ws_release *r)
{
    const char *unit = ws_str(o, "unit");
    memset(r, 0, sizeof *r);
    if (!o || o->type != MPJ_OBJ || !ws_hex64(unit)) return;
    r->seq = ws_int(o, "seq");
    if (r->seq <= 0) r->seq = 1;
    strcpy_s(r->unit, sizeof r->unit, unit);
    r->bytes = (unsigned long long)ws_int(o, "bytes");
}

/* Parse the section's text into `out` (appended). 1, 0 not an object. */
static int ws_parse(const char *json, sh_ws_list *out)
{
    mpj *m = json ? mpj_parse(json, strlen(json)) : NULL;
    int i, oom = 0;
    if (!m || m->type != MPJ_OBJ) { mpj_free(m); return 0; }
    for (i = 0; i < m->n && !oom; i++) {
        const mpj *e = m->items[i];
        sh_ws_sub s, *grown;
        const char *pm;
        if (!e || e->type != MPJ_OBJ || !sh_ws_id_valid(m->keys[i])) continue;
        memset(&s, 0, sizeof s);
        strcpy_s(s.id, sizeof s.id, m->keys[i]);
        s.name = ws_dec(mpj_get(e, "name"));
        if (!s.name || !s.name[0]) { free(s.name); s.name = sh_text(s.id); }
        s.subscribed = !mpj_str_is(mpj_get(e, "state"), "unsubscribed");
        s.changed_at = ws_int(e, "changed_at");
        s.owned = ws_int(e, "owned") != 0;
        ws_release_read(mpj_get(e, "active"), &s.active);
        if (ws_hex64(ws_str(e, "head_unit")))
            strcpy_s(s.head_unit, sizeof s.head_unit, ws_str(e, "head_unit"));
        s.head_bytes = (unsigned long long)ws_int(e, "head_bytes");
        s.head_seq = ws_int(e, "head_seq");
        pm = ws_str(e, "product_min");
        if (pm && strlen(pm) < sizeof s.product_min) strcpy_s(s.product_min, sizeof s.product_min, pm);
        s.listing = ws_listing_of(ws_str(e, "listing"));
        s.turn_off = ws_int(e, "turn_off") != 0;
        {
            const mpj *pub = mpj_get(e, "published");
            int k;
            for (k = 0; pub && pub->type == MPJ_OBJ && k < pub->n && !oom; k++) {
                const mpj *v = pub->items[k];
                const char *key = pub->keys[k];
                sh_ws_published *g;
                size_t kl = key ? strlen(key) : 0, c;
                if (!kl || kl >= sizeof g->local || !v || v->type != MPJ_NUM) continue;
                for (c = 0; c < kl && ((key[c] >= '0' && key[c] <= '9') || (key[c] >= 'a' && key[c] <= 'z') ||
                                        (key[c] >= 'A' && key[c] <= 'Z')); c++) {}
                if (c != kl) continue;
                if (!(g = (sh_ws_published *)realloc(s.published, (s.npublished + 1) * sizeof *g))) { oom = 1; break; }
                s.published = g;
                strcpy_s(g[s.npublished].local, sizeof g->local, key);
                g[s.npublished++].seq = ws_int(pub, key);
            }
        }
        if (!s.name || !(grown = (sh_ws_sub *)realloc(out->subs, (out->count + 1) * sizeof *grown))) {
            ws_sub_free(&s);
            oom = 1;
            break;
        }
        out->subs = grown;
        out->subs[out->count++] = s;
    }
    mpj_free(m);
    return !oom;
}

static void ws_put_release(sh_text_buf *b, const char *key, const sh_ws_release *r)
{
    if (!r->seq || !ws_hex64(r->unit)) return;
    ws_putf(b, ",\"%s\":{\"bytes\":%llu,\"seq\":%lld,\"unit\":\"%s\"}", key, r->bytes, r->seq, r->unit);
}

static int ws_id_cmp(const void *a, const void *b) { return strcmp(((const sh_ws_sub *)a)->id, ((const sh_ws_sub *)b)->id); }

/* The section's text (malloc'd), entries by id, keys sorted. */
static char *ws_format(sh_ws_list *l)
{
    sh_text_buf b = { NULL, 0, 0, 0 };
    size_t i;
    if (l->count > 1) qsort(l->subs, l->count, sizeof *l->subs, ws_id_cmp);
    ws_put(&b, "{");
    for (i = 0; i < l->count; i++) {
        const sh_ws_sub *s = &l->subs[i];
        if (i) ws_put(&b, ",");
        ws_putf(&b, "\"%s\":{", s->id);
        ws_putf(&b, "\"changed_at\":%lld", s->changed_at);
        ws_put_release(&b, "active", &s->active);
        if (s->head_unit[0]) ws_putf(&b, ",\"head_unit\":\"%s\",\"head_bytes\":%llu", s->head_unit, s->head_bytes);
        if (s->head_seq) ws_putf(&b, ",\"head_seq\":%lld", s->head_seq);
        if (s->listing != SH_WS_LISTED) ws_putf(&b, ",\"listing\":\"%s\"", g_listing_words[s->listing]);
        ws_put(&b, ",\"name\":");
        ws_put_str(&b, s->name ? s->name : s->id);
        if (s->owned) ws_put(&b, ",\"owned\":1");
        if (s->product_min[0]) { ws_put(&b, ",\"product_min\":"); ws_put_str(&b, s->product_min); }
        if (s->npublished) {
            size_t k;
            ws_put(&b, ",\"published\":{");
            for (k = 0; k < s->npublished; k++) ws_putf(&b, "%s\"%s\":%lld", k ? "," : "", s->published[k].local, s->published[k].seq);
            ws_put(&b, "}");
        }
        ws_putf(&b, ",\"state\":\"%s\"", s->subscribed ? "subscribed" : "unsubscribed");
        if (s->turn_off) ws_put(&b, ",\"turn_off\":1");
        ws_put(&b, "}");
    }
    ws_put(&b, "}");
    if (b.oom) { free(b.p); return NULL; }
    return b.p;
}

/* Under the store lock (the caller holds it): the section into `l`. 1, -1 the record cannot be read. */
static int ws_load_locked(const char *mods, sh_ws_list *l)
{
    char *json = NULL;
    int got;
    memset(l, 0, sizeof *l);
    got = sh_mb_record_get(mods, SH_WS_SECTION, &json);
    if (got < 0) return -1;
    if (got > 0 && !ws_parse(json, l)) {
        /* a section that does not read is never overwritten by an empty one */
        free(json);
        sh_ws_list_free(l);
        return -1;
    }
    free(json);
    return 1;
}

static int ws_save_locked(const char *mods, sh_ws_list *l)
{
    char *json = ws_format(l);
    int ok = json && sh_mb_record_put(mods, SH_WS_SECTION, json);
    free(json);
    return ok;
}

int sh_ws_read(sh_ws_list *out)
{
    const char *mods = sh_ms_root();
    int r;
    memset(out, 0, sizeof *out);
    if (!mods) return -1;
    sh_mb_record_lock(mods);
    r = ws_load_locked(mods, out);
    sh_mb_record_unlock();
    return r < 0 ? -1 : out->count ? 1 : 0;
}

/* One read-modify-write of the record: `fn` changes the list (returns >0 changed, 0 nothing, <0 refuse). */
typedef int (*ws_edit_fn)(sh_ws_list *l, void *context);
static int ws_edit(ws_edit_fn fn, void *context)
{
    const char *mods = sh_ms_root();
    sh_ws_list l;
    int r;
    if (!mods) return -1;
    sh_mb_record_lock(mods);
    if (ws_load_locked(mods, &l) < 0) { sh_mb_record_unlock(); return -1; }
    r = fn(&l, context);
    if (r > 0 && !ws_save_locked(mods, &l)) r = -1;
    sh_mb_record_unlock();
    sh_ws_list_free(&l);
    return r;
}

static sh_ws_sub *ws_add(sh_ws_list *l, const char *id)
{
    sh_ws_sub *grown, *s;
    if ((s = ws_find(l, id)) != NULL) return s;
    if (!(grown = (sh_ws_sub *)realloc(l->subs, (l->count + 1) * sizeof *grown))) return NULL;
    l->subs = grown;
    s = &l->subs[l->count];
    memset(s, 0, sizeof *s);
    strcpy_s(s->id, sizeof s->id, id);
    if (!(s->name = sh_text(id))) return NULL;
    l->count++;
    return s;
}

/* ------------------------------------------------------------------ folders */

static wchar_t *ws_w(const char *p) { return p ? sh_mb_wpath(p) : NULL; }

#ifndef FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE
#define FILE_DISPOSITION_FLAG_DELETE                   0x00000001
#define FILE_DISPOSITION_FLAG_POSIX_SEMANTICS          0x00000002
#define FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE 0x00000010
#endif
typedef struct ws_disposition_ex { DWORD Flags; } ws_disposition_ex;
#define WS_FILE_DISPOSITION_INFO_EX ((FILE_INFO_BY_HANDLE_CLASS)21)

/* Unlink one file without stripping FILE_ATTRIBUTE_READONLY from shared hardlinked cache inodes. */
static void ws_delete_file(const wchar_t *path)
{
    HANDLE h = CreateFileW(path, DELETE | FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    DWORD links = 1;
    if (h != INVALID_HANDLE_VALUE) {
        BY_HANDLE_FILE_INFORMATION fi;
        ws_disposition_ex d;
        BOOL done;
        if (GetFileInformationByHandle(h, &fi)) links = fi.nNumberOfLinks;
        d.Flags = FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS |
                  FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE;
        done = SetFileInformationByHandle(h, WS_FILE_DISPOSITION_INFO_EX, &d, sizeof d);
        if (!done) {
            d.Flags = FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE;
            done = SetFileInformationByHandle(h, WS_FILE_DISPOSITION_INFO_EX, &d, sizeof d);
        }
        CloseHandle(h);
        if (done) return;
    }
    if (links <= 1) SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
    if (!DeleteFileW(path) && links > 1) {
        SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(path);
    }
}

static void ws_rmtree_w(const wchar_t *top)
{
    WIN32_FIND_DATAW fd;
    wchar_t *pat;
    HANDLE h;
    DWORD a = GetFileAttributesW(top);
    if (a == INVALID_FILE_ATTRIBUTES) return;
    if (a & FILE_ATTRIBUTE_REPARSE_POINT) { RemoveDirectoryW(top); return; }
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) { ws_delete_file(top); return; }
    if ((pat = sh_wtextf(L"%s\\*", top)) == NULL) return;
    h = FindFirstFileW(pat, &fd);
    free(pat);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            wchar_t *child;
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            if ((child = sh_wtextf(L"%s\\%s", top, fd.cFileName)) == NULL) continue;
            ws_rmtree_w(child);
            free(child);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    SetFileAttributesW(top, FILE_ATTRIBUTE_NORMAL);
    RemoveDirectoryW(top);
}

static void ws_rmtree(const char *dir)
{
    wchar_t *w = ws_w(dir);
    if (w) ws_rmtree_w(w);
    free(w);
}

static int ws_exists(const char *path)
{
    wchar_t *w = ws_w(path);
    int ok = w && GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES;
    free(w);
    return ok;
}

static int ws_mkdirs(const char *dir)
{
    wchar_t *w = ws_w(dir), *p;
    int ok;
    if (!w) return 0;
    p = w;
    if (!wcsncmp(w, L"\\\\?\\UNC\\", 8)) {
        p = w + 8;
        while (*p && *p != L'\\') p++;
        if (*p == L'\\') p++;
        while (*p && *p != L'\\') p++;
        if (*p == L'\\') p++;
    } else if (!wcsncmp(w, L"\\\\?\\", 4)) {
        p = w + 4;
        if (p[0] && p[1] == L':' && p[2] == L'\\') p += 3;
    } else if (w[0] == L'\\' && w[1] == L'\\') {
        p = w + 2;
        while (*p && *p != L'\\') p++;
        if (*p == L'\\') p++;
        while (*p && *p != L'\\') p++;
        if (*p == L'\\') p++;
    } else if (w[0] && w[1] == L':' && w[2] == L'\\') {
        p = w + 3;
    }
    for (; *p; p++) {
        if (*p != L'\\') continue;
        *p = 0;
        CreateDirectoryW(w, NULL);
        *p = L'\\';
    }
    ok = CreateDirectoryW(w, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
    free(w);
    return ok;
}

/* 1 when the release folder is built: mod.json and .build\ there and the build loads. */
static int ws_built(const char *dir)
{
    sh_mb_bundle b;
    char *mj = dir ? sh_textf("%s\\mod.json", dir) : NULL, *bd = dir ? sh_textf("%s\\.build", dir) : NULL;
    int ok = mj && bd && ws_exists(mj) && ws_exists(bd);
    free(mj);
    free(bd);
    if (!ok) return 0;
    memset(&b, 0, sizeof b);
    ok = sh_mb_load_folder(dir, &b) && !b.errors;
    sh_mb_free(&b);
    return ok;
}

/* The release's files from the cache by their hashes (a materialize's source): sorted index with an O(1)
 * sequential cursor and O(log N) bsearch fallback for out-of-order lookups. */
typedef struct ws_src_entry {
    const char *path;
    const char *sha256;
    int index;
} ws_src_entry;

typedef struct ws_src {
    mpj *m;
    ws_src_entry *entries;
    size_t count;
    size_t cursor;
    int missing;
} ws_src;

static int ws_src_cmp(const void *a, const void *b)
{
    const ws_src_entry *ea = (const ws_src_entry *)a, *eb = (const ws_src_entry *)b;
    int d = strcmp(ea->path, eb->path);
    return d ? d : (ea->index < eb->index ? -1 : (ea->index > eb->index ? 1 : 0));
}

static int ws_src_key_cmp(const void *key, const void *elem)
{
    return strcmp((const char *)key, ((const ws_src_entry *)elem)->path);
}

static int ws_src_init(ws_src *s, mpj *m)
{
    const mpj *files = m ? mpj_get(m, "files") : NULL;
    int i;
    s->m = m;
    s->entries = NULL;
    s->count = 0;
    s->cursor = 0;
    if (!files || files->type != MPJ_ARR || files->n <= 0) return 1;
    s->entries = (ws_src_entry *)malloc((size_t)files->n * sizeof *s->entries);
    if (!s->entries) return 0;
    for (i = 0; i < files->n; i++) {
        const mpj *p = mpj_get(files->items[i], "path"), *sha = mpj_get(files->items[i], "sha256");
        if (p && p->type == MPJ_STR && sha && sha->type == MPJ_STR) {
            s->entries[s->count].path = p->text;
            s->entries[s->count].sha256 = sha->text;
            s->entries[s->count].index = i;
            s->count++;
        }
    }
    if (s->count > 1) qsort(s->entries, s->count, sizeof *s->entries, ws_src_cmp);
    return 1;
}

static char *ws_source(void *context, const char *path)
{
    ws_src *s = (ws_src *)context;
    const ws_src_entry *hit;
    if (!s || !path || !s->entries || !s->count) return NULL;
    if (s->cursor < s->count && !strcmp(s->entries[s->cursor].path, path)) hit = &s->entries[s->cursor++];
    else {
        hit = (const ws_src_entry *)bsearch(path, s->entries, s->count, sizeof *s->entries, ws_src_key_cmp);
        if (!hit) return NULL;
        while (hit > s->entries && !strcmp(hit[-1].path, path)) hit--;
        s->cursor = (size_t)(hit - s->entries) + 1;
    }
    /* Unit state includes installed files. Hard links need physical blobs, imported by sh_cache_fetch_unit. */
    char *blob = sh_cache_blob_path(hit->sha256);
    if (!blob) s->missing = 1;
    return blob;
}

static int ws_move_dir(const wchar_t *src, const wchar_t *dst, DWORD *err_out)
{
    int tries;
    DWORD err = ERROR_SUCCESS;
    for (tries = 0; tries < 30; tries++) {
        if (MoveFileW(src, dst)) return 1;
        err = GetLastError();
        if (err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION && err != ERROR_ALREADY_EXISTS) break;
        Sleep(100);
    }
    if (err_out) *err_out = err;
    return 0;
}

/* Build the next folder out of sight of both the serving index and local blob lookup.
 * The unit marker is written last. A crash during assembly can never activate a partial tree. */
static int ws_materialize(const char *id, const char *unit, char **why)
{
    char *dir = sh_ws_release_dir(id), *tmp = dir ? sh_textf("%s.tmp", dir) : NULL, *manifest = NULL;
    size_t len = 0;
    ws_src src;
    sh_mb_bundle out;
    sh_mb_resolver r = ws_resolver();
    int rc = -1;
    memset(&src, 0, sizeof src);
    memset(&out, 0, sizeof out);
    if (why) *why = NULL;
    if (!tmp) { if (why) *why = sh_text("out of memory"); goto done; }
    if (sh_cache_unit_state(unit, NULL, NULL, NULL) != 1 || !(manifest = sh_cache_manifest(unit, &len))) {
        rc = 0;
        goto done;
    }
    src.m = mpj_parse(manifest, len);
    if (!src.m || !ws_src_init(&src, src.m)) { if (why) *why = sh_text("out of memory"); goto done; }
    ws_rmtree(tmp);
    {
        char *parent = sh_text(tmp), *cut;
        if (parent && (cut = strrchr(parent, '\\')) != NULL) { *cut = 0; ws_mkdirs(parent); }
        free(parent);
    }
    if (!sh_unit_materialize_release(manifest, len, ws_source, &src, g_resolver_set ? &r : NULL, tmp, &out, why))
        goto done;
    if (strcmp(out.id, id)) {
        if (why) *why = sh_text("The Workshop sent a different mod. Check for updates and try again.");
        sh_mb_free(&out);
        goto done;
    }
    sh_mb_release_index(tmp, &out);
    sh_mb_free(&out);
    {
        sh_mb_bundle check;
        int loaded;
        memset(&check, 0, sizeof check);
        loaded = sh_mb_load_folder(tmp, &check) && !check.errors;
        if (!loaded) {
            const char *cause = sh_mb_first_cause(&check);
            if (why) *why = sh_text(cause && cause[0] ? cause : "the release folder did not validate on reload");
            sh_mb_free(&check);
            goto done;
        }
        sh_mb_free(&check);
    }
    if (!sh_mb_build_file_write(tmp, "workshop.unit", unit, MODNET_HASH_HEX)) goto done;
    rc = 1;
done:
    if (rc < 0 && tmp) ws_rmtree(tmp);
    if (rc < 0 && src.missing) {
        if (why) { free(*why); *why = NULL; }
        rc = 0;
    }
    free(src.entries);
    mpj_free(src.m);
    free(manifest);
    free(tmp);
    free(dir);
    return rc;
}

static int ws_read_mod_salt(const char *dir, char salt_out[SH_SALT_LEN + 1]);

/* The serving index does not exist at boot, and may be stale after Explorer changes.
 * Read just the descriptors, once per walk, including mods in organizing folders. */
static int ws_shadow_visit(void *context, const char *folder, const char *name)
{
    char salt[SH_SALT_LEN + 1];
    sh_ws_sub *s;
    (void)name;
    if (ws_read_mod_salt(folder, salt) && (s = ws_find((sh_ws_list *)context, salt)) != NULL)
        s->shadowed = 1;
    return 0;
}

static void ws_shadows(sh_ws_list *l)
{
    if (l && l->count) (void)sh_ms_walk(ws_shadow_visit, l);
}

void sh_ws_mark_shadows(sh_ws_list *l)
{
    ws_shadows(l);
}

static int ws_ready(const char *dir, const char *unit)
{
    size_t n = 0;
    unsigned char *mark = unit[0] ? sh_mb_build_file_read(dir, "workshop.unit", &n) : NULL;
    int ok = mark && n == MODNET_HASH_HEX && !memcmp(mark, unit, n);
    free(mark);
    return ok;
}

static int ws_installed(const sh_ws_sub *s)
{
    char *dir = s->active.seq ? sh_ws_release_dir(s->id) : NULL;
    int ok = dir && ws_built(dir);
    free(dir);
    return ok;
}

static int ws_allowed(const sh_ws_sub *s)
{
    return s && s->subscribed && !s->shadowed && !s->turn_off && s->listing < SH_WS_UNPUBLISHED &&
           s->head_seq > 0 && s->head_unit[0] && sh_ws_product_ok(s->product_min);
}

/* A completed download can wait here for Play or a lobby to end. The folder's
 * final marker is the source of truth, including when Studio is reopened. */
static int ws_pending(const sh_ws_sub *s)
{
    char *dir = sh_ws_release_dir(s->id), *tmp = dir ? sh_textf("%s.tmp", dir) : NULL;
    int pending = tmp && ws_ready(tmp, s->head_unit);
    free(tmp);
    free(dir);
    return pending;
}

static int ws_move(const char *from, const char *to)
{
    wchar_t *src = ws_w(from), *dst = ws_w(to);
    int ok = src && dst && ws_move_dir(src, dst, NULL);
    free(src);
    free(dst);
    return ok;
}

/* ------------------------------------------------------------------ subscribe */

typedef struct ws_sub_ctx { const char *id, *name; int on; } ws_sub_ctx;

static void ws_clear_releases(sh_ws_sub *s)
{
    memset(&s->active, 0, sizeof s->active);
    s->turn_off = 0;
}

static int ws_subscribe_edit(sh_ws_list *l, void *context)
{
    ws_sub_ctx *c = (ws_sub_ctx *)context;
    sh_ws_sub *s = ws_find(l, c->id);
    if (c->on) {
        if (s && s->subscribed) return 0;
        if (!s && !(s = ws_add(l, c->id))) return -1;
        ws_clear_releases(s);
        if (s->listing == SH_WS_REMOVED || s->listing == SH_WS_MISSING) s->listing = SH_WS_LISTED;
        s->subscribed = 1;
        s->changed_at = ws_now_ms();
        if (c->name && c->name[0]) { char *n = sh_text(c->name); if (n) { free(s->name); s->name = n; } }
        return 1;
    }
    if (!s || !s->subscribed) return 0;
    s->subscribed = 0;
    s->changed_at = ws_now_ms();
    ws_clear_releases(s);
    return 1;
}

/* Remove `id` from g_known so a later snapmapplus:// re-subscribe is immediately detected. */
static void ws_known_drop(const char *id)
{
    char key[SH_WS_ID_LEN + 3];
    if (!id || !id[0]) return;
    _snprintf_s(key, sizeof key, _TRUNCATE, ",%s,", id);
    AcquireSRWLockExclusive(&g_known_lock);
    if (g_known) {
        char *hit = strstr(g_known, key);
        if (hit) {
            size_t tail = strlen(hit + strlen(key) - 1);
            memmove(hit, hit + strlen(key) - 1, tail + 1);
        }
    }
    ReleaseSRWLockExclusive(&g_known_lock);
}

int sh_ws_subscribe(const char *id, const char *name)
{
    ws_sub_ctx c = { id, name, 1 };
    if (!sh_ws_id_valid(id)) return -1;
    return ws_edit(ws_subscribe_edit, &c);
}

int sh_ws_unsubscribe(const char *id)
{
    ws_sub_ctx c = { id, NULL, 0 };
    int r;
    if (!sh_ws_id_valid(id)) return -1;
    r = ws_edit(ws_subscribe_edit, &c);
    if (r > 0) {
        ws_known_drop(id);
        InterlockedExchange(&g_sync_rescan, 1);
        InterlockedExchange(&g_sync_done, 1);
    }
    return r;
}

void sh_ws_impacts_free(sh_ws_impacts *im)
{
    size_t i, k;
    if (!im) return;
    for (i = 0; i < im->count; i++) {
        free(im->maps[i].map);
        free(im->maps[i].local_id);
        for (k = 0; k < im->maps[i].nobjects; k++) free(im->maps[i].objects[k]);
        free(im->maps[i].objects);
    }
    free(im->maps);
    memset(im, 0, sizeof *im);
}

/* Read game.details for `local_id` across all profiles when sh_saved_map_details finds none (multi-profile saves). */
static char *ws_map_details_any(const char *local_id)
{
    char *details = sh_saved_map_details(local_id), *root, *pat;
    wchar_t *wpat;
    WIN32_FIND_DATAW fd;
    HANDLE h;
    const char *c;
    if (details || !local_id || !local_id[0] || strlen(local_id) > 40) return details;
    for (c = local_id; *c; c++)
        if (!((*c >= '0' && *c <= '9') || (*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z'))) return NULL;
    if (!(root = sh_saved_maps_root())) return NULL;
    pat = sh_textf("%s\\*", root);
    wpat = ws_w(pat);
    free(pat);
    h = wpat ? FindFirstFileW(wpat, &fd) : INVALID_HANDLE_VALUE;
    free(wpat);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            char *prof, *dpath;
            size_t len = 0;
            unsigned char *raw;
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
            prof = sh_mb_utf8(fd.cFileName);
            dpath = prof ? sh_textf("%s\\%s\\SNAPMAPS%s\\game.details", root, prof, local_id) : NULL;
            raw = dpath ? sh_mb_read_file(dpath, 1u << 20, &len) : NULL;
            free(dpath);
            free(prof);
            if (raw) { details = (char *)raw; break; }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    free(root);
    return details;
}

/* The map's name from its game.details ("metadata={...,"name":...}"), malloc'd; NULL when it has none. */
static char *ws_map_name(const char *local_id)
{
    char *details = ws_map_details_any(local_id), *name = NULL;
    const char *meta = details ? strstr(details, "metadata=") : NULL;
    if (meta) {
        const char *end = strchr(meta, '\n');
        size_t n = end ? (size_t)(end - meta - 9) : strlen(meta + 9);
        mpj *m;
        while (n && (meta[9 + n - 1] == '\r' || meta[9 + n - 1] == ' ')) n--;
        if ((m = mpj_parse(meta + 9, n)) != NULL) {
            name = ws_dec(mpj_get(m, "name"));
            mpj_free(m);
        }
    }
    free(details);
    if (name && !name[0]) { free(name); name = NULL; }
    return name;
}

typedef struct ws_scan {
    const char *id;
    const sh_mb_bundle *b;             /* the active release's build */
    sh_ws_impacts *out;
    int oom;
} ws_scan;

static void ws_scan_rows(ws_scan *sc, const sh_modmanifest_list *rows, const char *local_id, const char *fallback_name)
{
    size_t r, k;
    sh_ws_impact im;
    memset(&im, 0, sizeof im);
    for (r = 0; r < rows->count && !sc->oom; r++) {
        const sh_modmanifest_row *row = &rows->rows[r];
        if (strcmp(row->salt, sc->id) || row->pinned) continue;   /* a pinned row keeps its own release */
        for (k = 0; k < row->name_count && !sc->oom; k++) {
            char *root = sc->b ? sh_unit_object_root(sc->b, row->names[k]) : NULL, *label;
            if (!root) continue;
            label = sh_modmanifest_row_label(row, row->names[k]);
            {
                char **grown = (char **)realloc(im.objects, (im.nobjects + 1) * sizeof *grown);
                if (!grown) { sc->oom = 1; free(label); free(root); break; }
                im.objects = grown;
                im.objects[im.nobjects++] = label ? label : sh_text(root);
                free(root);
            }
        }
        if (row->uses_map && !sc->oom) {
            char *root = sh_text("Apply to map");
            if (!root) { sc->oom = 1; break; }
            {
                char **grown = (char **)realloc(im.objects, (im.nobjects + 1) * sizeof *grown);
                if (!grown) { sc->oom = 1; free(root); break; }
                im.objects = grown;
                im.objects[im.nobjects++] = root;
            }
        }
    }
    if (!im.nobjects) { free(im.objects); return; }
    im.local_id = sh_text(local_id ? local_id : "");
    im.map = (local_id && local_id[0]) ? ws_map_name(local_id) : NULL;
    if (!im.map) im.map = sh_text(fallback_name ? fallback_name : "A map without a name");
    {
        sh_ws_impact *grown = (sh_ws_impact *)realloc(sc->out->maps, (sc->out->count + 1) * sizeof *grown);
        if (!grown || !im.local_id || !im.map) {
            for (k = 0; k < im.nobjects; k++) free(im.objects[k]);
            free(im.objects);
            free(im.map);
            free(im.local_id);
            if (grown) sc->out->maps = grown;
            sc->oom = 1;
            return;
        }
        sc->out->maps = grown;
        sc->out->maps[sc->out->count++] = im;
    }
}

static void ws_scan_map(void *context, const char *local_id, const char *item_id, const char *text, size_t len)
{
    ws_scan *sc = (ws_scan *)context;
    sh_modmanifest_list rows;
    unsigned rejected = 0;
    (void)item_id;
    memset(&rows, 0, sizeof rows);
    sh_modmanifest_read(text, len, &rows, &rejected);
    ws_scan_rows(sc, &rows, local_id, "A map without a name");
    sh_modmanifest_list_free(&rows);
}

int sh_ws_maps_placing(const char *id, sh_ws_impacts *out)
{
    sh_ws_list l;
    const sh_ws_sub *s;
    sh_mb_bundle b;
    char *dir = NULL;
    ws_scan sc;
    size_t bad = 0;
    int got;
    sh_modmanifest_list open_rows;
    memset(out, 0, sizeof *out);
    memset(&b, 0, sizeof b);
    memset(&open_rows, 0, sizeof open_rows);
    if (!sh_ws_id_valid(id) || sh_ws_read(&l) < 0) return -1;
    s = sh_ws_find(&l, id);
    if (s && s->active.seq && (dir = sh_ws_release_dir(id)) != NULL && !sh_mb_load_folder(dir, &b))
        sh_mb_free(&b), memset(&b, 0, sizeof b);
    memset(&sc, 0, sizeof sc);
    sc.id = id;
    sc.b = b.id[0] ? &b : NULL;
    sc.out = out;
    got = sh_saved_maps_each(ws_scan_map, &sc, &bad);
    /* Also include the currently open unsaved map for objects not yet written to disk. */
    if (got >= 0 && !sc.oom && sh_modmanifest_current(&open_rows) > 0)
        ws_scan_rows(&sc, &open_rows, "", "Current open map");
    sh_modmanifest_list_free(&open_rows);
    sh_mb_free(&b);
    free(dir);
    sh_ws_list_free(&l);
    if (got < 0 || sc.oom) { sh_ws_impacts_free(out); return -1; }
    return (int)out->count;
}

/* ------------------------------------------------------------------ boot */

static int ws_turn_off(sh_ws_sub *s)
{
    if (!s->turn_off) return 0;
    ws_clear_releases(s);
    /* Only emit a takedown notice when the mod was actually removed by moderation, not on a cross-PC unsubscribe. */
    if (s->listing == SH_WS_REMOVED || s->subscribed) {
        char *line = sh_textf("%s was removed from the Workshop and turned off on this computer.",
                              s->name ? s->name : s->id);
        ws_notice(line);
        free(line);
    }
    return 1;
}

/* The only writers of a canonical directory are boot and the main-thread safe point.
 * .old is a rename journal, never a serving area. Recovery finishes a completed switch
 * or restores the original tree if the second rename never happened. */
static int ws_apply_folder(sh_ws_sub *s, const char *dir, const char *tmp, const char *old, int boot)
{
    int changed = 0;
    if (!s->subscribed || s->turn_off || s->listing == SH_WS_REMOVED || s->shadowed) {
        changed = s->active.seq || ws_exists(dir) || ws_exists(tmp) || ws_exists(old);
        if (!ws_turn_off(s)) ws_clear_releases(s);
        ws_rmtree(tmp);
        ws_rmtree(dir);
        ws_rmtree(old);
        return changed;
    }
    if (ws_exists(old)) {
        if (!ws_exists(dir) && !ws_move(old, dir)) return -1;
        if (ws_exists(dir)) ws_rmtree(old);
    }
    if (boot && s->active.seq && ws_exists(dir) && !ws_built(dir)) {
        char *legacy = sh_textf("%s\\r-%.16s", dir, s->active.unit);
        if (legacy && ws_built(legacy)) {
            char *from = sh_textf("%s\\r-%.16s", old, s->active.unit);
            int ok = from && ws_move(dir, old) && ws_move(from, dir);
            free(from);
            if (!ok) {
                if (!ws_exists(dir)) (void)ws_move(old, dir);
                free(legacy);
                return -1;
            }
            ws_rmtree(old);
            changed = 1;
        }
        free(legacy);
    }
    if (ws_exists(tmp)) {
        if (ws_allowed(s) && ws_ready(tmp, s->head_unit) && ws_built(tmp)) {
            int had = ws_exists(dir);
            if (had && !ws_move(dir, old)) return -1;
            if (!ws_move(tmp, dir)) {
                if (had) (void)ws_move(old, dir);
                return -1;
            }
            changed = 1;
        } else ws_rmtree(tmp);
    }
    if (ws_allowed(s) && (changed || boot || strcmp(s->active.unit, s->head_unit)) &&
        ws_ready(dir, s->head_unit) && ws_built(dir)) {
        if (strcmp(s->active.unit, s->head_unit) || s->active.seq != s->head_seq) changed = 1;
        s->active.seq = s->head_seq;
        strcpy_s(s->active.unit, sizeof s->active.unit, s->head_unit);
        s->active.bytes = s->head_bytes;
    } else if (boot && !ws_built(dir) && (s->active.seq || ws_exists(dir))) {
        /* Missing active or only stale legacy folders. Fetch the latest head on sync. */
        ws_rmtree(dir);
        ws_clear_releases(s);
        changed = 1;
    }
    return changed;
}

static int ws_apply(int boot)
{
    const char *mods = sh_ms_root();
    sh_ws_list l;
    int changed = 0, failed = 0;
    if (!mods) return -1;
    sh_mb_record_lock(mods);
    if (ws_load_locked(mods, &l) < 0) { sh_mb_record_unlock(); return -1; }
    ws_shadows(&l);
    for (size_t i = 0; i < l.count; i++) {
        sh_ws_sub *s = &l.subs[i];
        char *dir = sh_ws_release_dir(s->id);
        char *tmp = dir ? sh_textf("%s.tmp", dir) : NULL;
        char *old = dir ? sh_textf("%s.old", dir) : NULL;
        int r = old && tmp ? ws_apply_folder(s, dir, tmp, old, boot) : -1;
        if (r > 0) {
            ws_logf("MODS: workshop: %s %s (release %lld)", s->id,
                    s->shadowed ? "uses the copy in mods" : s->active.seq ? "installed" : "cleared", s->active.seq);
            changed++;
        } else if (r < 0) {
            failed = 1;
            ws_notice("Snapmap+ could not replace a Workshop folder. Close files in that folder and check for updates.");
        }
        free(tmp);
        free(old);
        free(dir);
    }
    /* Canonicalize legacy records even when the active folder was already absent. */
    if ((changed || (boot && l.count)) && !ws_save_locked(mods, &l)) {
        /* Keep the previous directory until the next pass can confirm the marker. */
        ws_notice("The Workshop could not save your subscriptions. Check for updates to try again.");
        failed = 1;
    }
    sh_mb_record_unlock();
    if (changed && !failed) {
        for (size_t i = 0; i < l.count; i++) {
            char *dir = sh_ws_release_dir(l.subs[i].id);
            char *old = dir ? sh_textf("%s.old", dir) : NULL;
            if (old) ws_rmtree(old);
            free(old);
            free(dir);
        }
    }
    sh_ws_list_free(&l);
    if (changed || boot) sh_cache_local_changed();
    /* Until publication, the previous generation may still need a blob
     * whose canonical Workshop path already holds a newer release. */
    if (changed && boot) sh_cache_sweep_async();
    else if (changed) g_sweep_after_rescan = 1;
    return failed && !changed ? -1 : changed;
}

int sh_ws_boot(void) { return ws_apply(1); }

size_t sh_ws_each_active(sh_ws_folder_fn fn, void *context)
{
    sh_ws_list l;
    size_t i, n = 0;
    if (sh_ws_read(&l) <= 0) return 0;
    for (i = 0; i < l.count; i++) {
        const sh_ws_sub *s = &l.subs[i];
        char *dir;
        if (!s->subscribed || !s->active.seq || s->turn_off) continue;
        if ((dir = sh_ws_release_dir(s->id)) != NULL && ws_built(dir)) {
            if (fn) fn(context, s->id, dir);
            n++;
        }
        free(dir);
    }
    sh_ws_list_free(&l);
    return n;
}

/* ------------------------------------------------------------------ network */

static int ws_signer(modnet_signer *s, char **why)
{
    if (!g_signer) { if (why) *why = sh_text("this computer has no publishing key"); return 0; }
    return g_signer(s, why);
}

int sh_ws_linked(void)
{
    const char *mods = sh_ms_root();
    char *json = NULL;
    int linked = 0;
    if (!mods) return 0;
    sh_mb_record_lock(mods);
    if (sh_mb_record_get(mods, SH_WS_ACCOUNT, &json) > 0 && json) {
        mpj *m = mpj_parse(json, strlen(json));
        const mpj *v = m && m->type == MPJ_OBJ ? mpj_get(m, "linked") : NULL;
        linked = v && v->type == MPJ_BOOL && v->b;
        mpj_free(m);
    }
    sh_mb_record_unlock();
    free(json);
    return linked;
}

static int ws_link_recheck_needed(void)
{
    const char *mods = sh_ms_root();
    char *json = NULL;
    int recheck = 0;
    if (!mods) return 0;
    sh_mb_record_lock(mods);
    if (sh_mb_record_get(mods, SH_WS_ACCOUNT, &json) > 0 && json) {
        mpj *m = mpj_parse(json, strlen(json));
        const mpj *v = m && m->type == MPJ_OBJ ? mpj_get(m, "recheck") : NULL;
        recheck = v && v->type == MPJ_BOOL && v->b;
        mpj_free(m);
    }
    sh_mb_record_unlock();
    free(json);
    return recheck;
}

static void ws_set_linked(int linked)
{
    const char *mods = sh_ms_root();
    if (!mods) return;
    sh_mb_record_lock(mods);
    (void)sh_mb_record_put(mods, SH_WS_ACCOUNT, linked ? "{\"linked\":true}" : "{\"linked\":false}");
    sh_mb_record_unlock();
    if (linked) {
        AcquireSRWLockExclusive(&g_known_lock);
        g_account_checked = 0;
        ReleaseSRWLockExclusive(&g_known_lock);
    }
}

void sh_ws_link_free(sh_ws_link *l)
{
    if (!l) return;
    free(l->verification_uri);
    memset(l, 0, sizeof *l);
}

int sh_ws_link_start(const char *device_name, sh_ws_link *out, const modnet_io *io, char **why)
{
    modnet_signer s;
    sh_text_buf b = { NULL, 0, 0, 0 };
    char *resp = NULL;
    modnet_result r;
    mpj *m;
    const char *code, *dev, *uri;
    int rc;
    memset(out, 0, sizeof *out);
    if (why) *why = NULL;
    if (!ws_signer(&s, why)) return -1;
    ws_put(&b, "{\"name\":");
    ws_put_str(&b, device_name && device_name[0] ? device_name : "Desktop PC");
    ws_put(&b, "}");
    if (b.oom) { free(b.p); if (why) *why = sh_text("out of memory"); return -1; }
    rc = modnet_json("POST", "/account/device/start", b.p, b.n, &s, 15000, &resp, NULL, io, &r);
    free(b.p);
    if (rc != MODNET_OK) {
        if (why) *why = sh_textf("The link could not start: %s", ws_store_words(r.message, rc));
        return -1;
    }
    m = mpj_parse(resp, strlen(resp));
    free(resp);
    code = ws_str(m, "user_code");
    dev = ws_str(m, "device_code");
    uri = ws_str(m, "verification_uri");
    if (!code || strlen(code) >= sizeof out->user_code || !ws_hex64(dev) || !uri) {
        mpj_free(m);
        if (why) *why = sh_text("The store's answer to the link was not understood.");
        return -1;
    }
    strcpy_s(out->user_code, sizeof out->user_code, code);
    strcpy_s(out->device_code, sizeof out->device_code, dev);
    out->verification_uri = ws_dec(mpj_get(m, "verification_uri"));
    out->expires = ws_int(m, "expires");
    out->interval = (int)ws_int(m, "interval");
    if (out->interval <= 0) out->interval = 5;
    mpj_free(m);
    if (!out->verification_uri) { if (why) *why = sh_text("out of memory"); return -1; }
    if (g_browser) {
        g_browser(out->verification_uri);
        out->browser_opened = 1;
    } else if (!strncmp(out->verification_uri, "https://", 8) ||
               !strncmp(out->verification_uri, "http://127.0.0.1", 16)) {
        int wn = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, out->verification_uri, -1, NULL, 0);
        wchar_t *w = wn > 0 ? (wchar_t *)malloc(sizeof(wchar_t) * (size_t)wn) : NULL;
        if (w && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, out->verification_uri, -1, w, wn) > 0) {
            HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            SHELLEXECUTEINFOW sei;
            memset(&sei, 0, sizeof sei);
            sei.cbSize = sizeof sei;
            sei.fMask = SEE_MASK_NOASYNC;
            sei.lpVerb = L"open";
            sei.lpFile = w;
            sei.nShow = SW_SHOWNORMAL;
            out->browser_opened = ShellExecuteExW(&sei) != 0;
            if (!out->browser_opened)
                ws_logf("MODS: workshop: browser open failed (err %lu) for %s",
                        (unsigned long)GetLastError(), out->verification_uri);
            if (SUCCEEDED(hr)) CoUninitialize();
        }
        free(w);
    }
    ws_logf("MODS: workshop: link started (code %s); %s", out->user_code,
            out->browser_opened ? "the browser confirms it" : "open the link page in a browser to confirm it");
    return 1;
}

int sh_ws_link_poll(const sh_ws_link *l, const modnet_io *io, char **why)
{
    modnet_signer s;
    char body[128], *resp = NULL;
    modnet_result r;
    int rc, linked;
    if (why) *why = NULL;
    if (!l || !ws_hex64(l->device_code) || !ws_signer(&s, why)) return -1;
    _snprintf_s(body, sizeof body, _TRUNCATE, "{\"device_code\":\"%s\"}", l->device_code);
    rc = modnet_json("POST", "/account/device/poll", body, strlen(body), &s, 15000, &resp, NULL, io, &r);
    if (rc != MODNET_OK) {
        if (why) *why = r.status == 410 ? sh_text("The link code expired. Start the link again.")
                                        : sh_textf("The link could not be checked: %s", ws_store_words(r.message, rc));
        return -1;
    }
    {
        mpj *m = mpj_parse(resp, strlen(resp));
        linked = m && m->type == MPJ_OBJ && mpj_str_is(mpj_get(m, "state"), "linked");
        mpj_free(m);
    }
    free(resp);
    if (linked) { ws_set_linked(1); ws_logf("MODS: workshop: this computer is linked to an account"); }
    return linked ? 1 : 0;
}

int sh_ws_mod_info(const char *id, char **name, int *listing, const modnet_io *io)
{
    char route[64], *resp = NULL;
    modnet_result r;
    mpj *m;
    int rc;
    if (name) *name = NULL;
    if (!sh_ws_id_valid(id)) return MODNET_E_ARG;
    _snprintf_s(route, sizeof route, _TRUNCATE, "/workshop/mods/%s", id);
    rc = modnet_json("GET", route, NULL, 0, NULL, 15000, &resp, NULL, io, &r);
    if (rc != MODNET_OK) return rc;
    m = mpj_parse(resp, strlen(resp));
    if (name) *name = ws_dec(mpj_get(m, "name"));
    if (listing) *listing = ws_listing_of(ws_str(m, "state"));
    mpj_free(m);
    free(resp);
    return MODNET_OK;
}

static void ws_put_query(sh_text_buf *b, const char *s)
{
    static const char hex[] = "0123456789ABCDEF";
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~') sh_text_append(b, (const char *)&c, 1);
        else { char e[3] = { '%', hex[c >> 4], hex[c & 15] }; sh_text_append(b, e, 3); }
    }
}

int sh_ws_detail(const char *id, char **json, const modnet_io *io)
{
    char route[64];
    modnet_result r;
    if (json) *json = NULL;
    if (!json || !sh_ws_id_valid(id)) return MODNET_E_ARG;
    _snprintf_s(route, sizeof route, _TRUNCATE, "/workshop/mods/%s", id);
    return modnet_json("GET", route, NULL, 0, NULL, 15000, json, NULL, io, &r);
}

static int ws_has_tokens(const char *s)
{
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c >= 0x80)
            return 1;
    }
    return 0;
}

static int ws_valid_sort(const char *sort)
{
    return sort && (!strcmp(sort, "relevance") || !strcmp(sort, "updated") || !strcmp(sort, "rated") ||
                    !strcmp(sort, "subscribers") || !strcmp(sort, "comments") || !strcmp(sort, "newest"));
}

static int ws_browse(const char *query, const char *cursor, const char *tag, const char *sort,
                     char **json, const modnet_io *io)
{
    sh_text_buf b = { NULL, 0, 0, 0 };
    modnet_result r;
    const char *eff_sort;
    int has_tok = ws_has_tokens(query);
    int rc;
    *json = NULL;
    if (ws_valid_sort(sort)) eff_sort = (!strcmp(sort, "relevance") && !has_tok) ? "updated" : sort;
    else eff_sort = has_tok ? "relevance" : "updated";
    ws_put(&b, "/workshop/mods?sort=");
    ws_put(&b, eff_sort);
    if (has_tok) { ws_put(&b, "&q="); ws_put_query(&b, query); }
    if (tag && tag[0]) { ws_put(&b, "&tag="); ws_put_query(&b, tag); }
    if (cursor && cursor[0]) {
        if (!strncmp(cursor, "page:", 5) && cursor[5] >= '1' && cursor[5] <= '9') {
            ws_put(&b, "&page=");
            ws_put_query(&b, cursor + 5);
        } else if (strcmp(eff_sort, "relevance") != 0) {
            ws_put(&b, "&cursor=");
            ws_put_query(&b, cursor);
        }
    }
    if (b.oom) { free(b.p); return MODNET_E_NOMEM; }
    rc = modnet_json("GET", b.p, NULL, 0, NULL, 15000, json, NULL, io, &r);
    free(b.p);
    return rc;
}

int sh_ws_browse(const char *query, const char *cursor, char **json, const modnet_io *io)
{
    return ws_browse(query, cursor, NULL, NULL, json, io);
}

/* ------------------------------------------------------------------ sync */

/* The account's subscriptions merged with this computer's: last writer wins per mod, an unsubscribe winning a tie;
 * what this computer changed more recently goes back, at most 256 per request. */
static int ws_sync_account(const modnet_io *io, sh_ws_sync_stats *st)
{
    modnet_signer s;
    char *resp = NULL, *why = NULL;
    modnet_result r;
    mpj *m;
    const mpj *list;
    const char *mods = sh_ms_root();
    sh_ws_list l;
    int rc, i, changed = 0;
    size_t k;
    if (!ws_signer(&s, &why)) { free(why); return MODNET_OK; }
    rc = modnet_json("GET", "/account/subscriptions", NULL, 0, &s, 15000, &resp, NULL, io, &r);
    if (rc == MODNET_E_FORBIDDEN) { ws_set_linked(0); return MODNET_OK; }   /* the link was removed */
    if (rc != MODNET_OK) return rc;
    /* Confirmed linked (also clears any post-key-restore recheck marker). */
    ws_set_linked(1);
    m = mpj_parse(resp, strlen(resp));
    free(resp);
    list = m ? mpj_get(m, "subscriptions") : NULL;
    if (!mods) { mpj_free(m); return MODNET_E_LOCAL; }
    sh_mb_record_lock(mods);
    if (ws_load_locked(mods, &l) < 0) { sh_mb_record_unlock(); mpj_free(m); return MODNET_E_LOCAL; }
    for (i = 0; list && list->type == MPJ_ARR && i < list->n; i++) {
        const char *id = ws_str(list->items[i], "mod");
        int on = mpj_str_is(mpj_get(list->items[i], "state"), "subscribed");
        long long at = ws_int(list->items[i], "changed_at");
        sh_ws_sub *sub;
        if (!sh_ws_id_valid(id)) continue;
        sub = ws_find(&l, id);
        if (sub && (sub->changed_at > at || (sub->changed_at == at && (!sub->subscribed || on)))) continue;
        if (!sub && !(sub = ws_add(&l, id))) break;
        if (sub->subscribed == on && sub->changed_at == at) continue;
        if (on && !sub->subscribed) {
            /* Clean re-subscribe transition: drop stale local installation state. */
            ws_clear_releases(sub);
            if (sub->listing == SH_WS_REMOVED || sub->listing == SH_WS_MISSING) sub->listing = SH_WS_LISTED;
        }
        sub->subscribed = on;
        sub->changed_at = at;
        if (!on) {
            /* Leave cleanup for sh_ws_poll outside Play or a lobby. */
            if (sub->active.seq) {
                sub->turn_off = 1;
                InterlockedExchange(&g_sync_rescan, 1);
            }
        }
        changed++;
        st->merged_in++;
    }
    if (changed && !ws_save_locked(mods, &l)) rc = MODNET_E_LOCAL;
    sh_mb_record_unlock();
    if (changed) sh_cache_local_changed();
    /* what this computer knows newer than the account */
    for (k = 0; rc == MODNET_OK && k < l.count;) {
        sh_text_buf b = { NULL, 0, 0, 0 };
        size_t sent = 0;
        ws_put(&b, "{\"subscriptions\":[");
        for (; k < l.count && sent < 256; k++) {
            const sh_ws_sub *sub = &l.subs[k];
            int newer = 1;
            for (i = 0; list && list->type == MPJ_ARR && i < list->n; i++) {
                const char *id = ws_str(list->items[i], "mod");
                if (id && !strcmp(id, sub->id)) {
                    long long at = ws_int(list->items[i], "changed_at");
                    int on = mpj_str_is(mpj_get(list->items[i], "state"), "subscribed");
                    newer = sub->changed_at > at || (sub->changed_at == at && !sub->subscribed && on);
                    break;
                }
            }
            if (!newer || !sub->changed_at) continue;
            if (sent) ws_put(&b, ",");
            ws_putf(&b, "{\"changed_at\":%lld,\"mod\":\"%s\",\"state\":\"%s\"}", sub->changed_at, sub->id,
                    sub->subscribed ? "subscribed" : "unsubscribed");
            sent++;
        }
        ws_put(&b, "]}");
        if (sent && !b.oom) {
            rc = modnet_json("POST", "/account/subscriptions", b.p, b.n, &s, 15000, &resp, NULL, io, &r);
            free(resp);
            resp = NULL;
            if (rc == MODNET_OK) st->merged_out += sent;
        }
        free(b.p);
    }
    sh_ws_list_free(&l);
    mpj_free(m);
    if (rc == MODNET_OK) st->linked = 1;
    return rc;
}

typedef struct ws_head {
    char id[SH_WS_ID_LEN + 1];
    int listing;
    long long seq;
    char unit[MODNET_HASH_HEX + 1];    /* "" for none */
    unsigned long long bytes;
    char product_min[41];
    char *name;
} ws_head;

typedef struct ws_heads_ctx { ws_head *heads; size_t n; } ws_heads_ctx;

static int ws_unpublished(int listing)
{
    return listing == SH_WS_UNPUBLISHED || listing == SH_WS_MISSING;
}

static char *ws_kept_notice(const sh_ws_sub *s)
{
    return sh_textf("%s is no longer on the Workshop. Your installed copy stays on this computer.", s->name);
}

/* The heads' facts that need no download: names, listings, product_min, takedowns. */
static int ws_heads_edit(sh_ws_list *l, void *context)
{
    ws_heads_ctx *c = (ws_heads_ctx *)context;
    size_t i;
    int changed = 0;
    for (i = 0; i < c->n; i++) {
        const ws_head *h = &c->heads[i];
        sh_ws_sub *s = ws_find(l, h->id);
        int gone = ws_unpublished(h->listing);
        if (!s || (!s->subscribed && !s->owned)) continue;
        if (h->name && h->name[0] && strcmp(s->name ? s->name : "", h->name)) {
            char *n = sh_text(h->name);
            if (n) { free(s->name); s->name = n; changed++; }
        }
        if (s->listing != h->listing) {
            if (gone && !ws_unpublished(s->listing) && s->subscribed && s->active.seq) {
                char *line = ws_kept_notice(s);
                ws_notice(line);
                free(line);
            }
            s->listing = h->listing;
            changed++;
        }
        if (gone) {
            if (s->owned) { s->owned = 0; changed++; }
            if (!s->subscribed && s->head_seq) { s->head_seq = 0; changed++; }
        }
        if (h->listing == SH_WS_REMOVED && s->active.seq && !s->turn_off) {
            s->turn_off = 1;
            changed++;
        } else if (s->subscribed && h->listing != SH_WS_REMOVED && s->turn_off) {
            s->turn_off = 0;
            changed++;
        }
        if (s->head_seq != h->seq || s->head_bytes != h->bytes || strcmp(s->head_unit, h->unit)) {
            s->head_seq = h->seq;
            s->head_bytes = h->bytes;
            strcpy_s(s->head_unit, sizeof s->head_unit, h->unit);
            changed++;
        }
        if (strcmp(s->product_min, h->product_min)) {
            strcpy_s(s->product_min, sizeof s->product_min, h->product_min);
            changed++;
        }
    }
    return changed;
}

static int ws_heads(const char *const *ids, size_t n, ws_head **out, size_t *count, const modnet_io *io)
{
    sh_text_buf b = { NULL, 0, 0, 0 };
    char *resp = NULL;
    modnet_result r;
    mpj *m;
    size_t i;
    int rc;
    *out = NULL;
    *count = 0;
    ws_put(&b, "{\"mods\":[");
    for (i = 0; i < n; i++) { if (i) ws_put(&b, ","); ws_putf(&b, "\"%s\"", ids[i]); }
    ws_put(&b, "]}");
    if (b.oom) { free(b.p); return MODNET_E_NOMEM; }
    /* the store's heads are public: no key is made or used for them */
    rc = modnet_json("POST", "/workshop/heads", b.p, b.n, NULL, SH_WS_HEADS_MS, &resp, NULL, io, &r);
    free(b.p);
    if (rc != MODNET_OK) return rc;
    m = mpj_parse(resp, strlen(resp));
    free(resp);
    if (!m || m->type != MPJ_OBJ) { mpj_free(m); return MODNET_E_PROTOCOL; }
    if (!(*out = (ws_head *)calloc(n ? n : 1, sizeof **out))) { mpj_free(m); return MODNET_E_NOMEM; }
    for (i = 0; i < n; i++) {
        const mpj *e = mpj_get(m, ids[i]);
        ws_head *h = &(*out)[(*count)++];
        const char *unit = ws_str(e, "unit"), *pm = ws_str(e, "product_min");
        strcpy_s(h->id, sizeof h->id, ids[i]);
        h->listing = ws_listing_of(ws_str(e, "state"));
        if (!e) h->listing = SH_WS_MISSING;
        h->seq = ws_int(e, "seq");
        if (ws_hex64(unit)) strcpy_s(h->unit, sizeof h->unit, unit);
        h->bytes = (unsigned long long)ws_int(e, "bytes");
        if (pm && strlen(pm) < sizeof h->product_min) strcpy_s(h->product_min, sizeof h->product_min, pm);
        h->name = ws_dec(mpj_get(e, "name"));
    }
    mpj_free(m);
    return MODNET_OK;
}

static void ws_heads_free(ws_head *h, size_t n)
{
    size_t i;
    for (i = 0; h && i < n; i++) {
        free(h[i].name);
    }
    free(h);
}

/* One transfer's progress into the release's: a transfer that starts again from fewer bytes is a new one. */
static void ws_dl_progress(void *context, unsigned long long done, unsigned long long total)
{
    const modnet_io *outer = (const modnet_io *)context;
    AcquireSRWLockExclusive(&g_lock);
    if (done < g_dl.cur) g_dl.base += g_dl.cur;
    g_dl.cur = done;
    /* The transfer plan knows how much remains after local reuse. */
    if (total) g_dl.total = g_dl.base + total;
    if (g_dl.base + g_dl.cur > g_dl.total) g_dl.total = g_dl.base + g_dl.cur;
    ReleaseSRWLockExclusive(&g_lock);
    if (outer && outer->progress) outer->progress(outer->context, done, total);
}

static int ws_download(const sh_ws_sub *s, const modnet_io *io, sh_ws_sync_stats *st, int *transient)
{
    sh_cache_fetch_stats fs;
    char *why = NULL;
    int cause;
    modnet_io dio;
    memset(&dio, 0, sizeof dio);
    if (io) dio = *io;
    dio.progress = ws_dl_progress;
    dio.context = (void *)io;
    AcquireSRWLockExclusive(&g_lock);
    memset(&g_dl, 0, sizeof g_dl);
    g_dl.on = 1;
    strcpy_s(g_dl.id, sizeof g_dl.id, s->id);
    g_dl.seq = s->head_seq;
    g_dl.total = s->head_bytes;
    ReleaseSRWLockExclusive(&g_lock);
    if (s->active.seq) {
        char *current = sh_ws_release_dir(s->id);
        if (current) sh_mb_release_index(current, NULL);
        free(current);
        sh_cache_local_changed();
    }
    cause = sh_cache_fetch_unit(s->head_unit, &dio, &fs);
    if (cause < 0) return MODNET_E_CANCELLED;
    if (cause) {
        if (cause == SH_CACHE_ABSENT_DISK) {
            char *line = sh_textf("Not enough disk space to download %s.", s->name ? s->name : s->id);
            ws_notice(line);
            free(line);
            return MODNET_E_LOCAL;
        }
        if (cause == SH_CACHE_ABSENT_REMOVED) {
            ws_head rem;
            ws_heads_ctx hc = { &rem, 1 };
            memset(&rem, 0, sizeof rem);
            strcpy_s(rem.id, sizeof rem.id, s->id);
            rem.listing = SH_WS_REMOVED;
            (void)ws_edit(ws_heads_edit, &hc);
            st->removed++;
            return MODNET_E_BLOCKED;
        }
        if (transient) *transient = 1;
        ws_logf("MODS: workshop: %s release %lld did not download (absence cause %d)", s->id, s->head_seq, cause);
        return MODNET_E_NET;
    }
    st->downloaded_units++;
    st->bytes += fs.bytes;
    ws_logf("MODS: workshop: %s release %lld: %zu file(s) fetched (%s), %zu from local mods, %llu bytes", s->id, s->head_seq,
            fs.fetched, fs.ranges ? "parallel ranges" : fs.archive ? "one archive" : "file by file", fs.imported, fs.bytes);
    if (ws_materialize(s->id, s->head_unit, &why) <= 0) {
        if (transient) *transient = 1;
        ws_logf("MODS: workshop: %s release %lld could not be made: %s", s->id, s->head_seq, why ? why : "?");
        free(why);
        return MODNET_E_LOCAL;
    }
    return MODNET_OK;
}

/* Serialize folder writers, never the game thread. Re-read the record after queuing:
 * a moved local copy, a new head or an unsubscribe can invalidate the original request. */
static int ws_fetch(const char *id, const char *unit, int manual, const modnet_io *io,
                    sh_ws_sync_stats *st, int *transient)
{
    int rc = MODNET_OK;
    sh_ws_list l;
    const sh_ws_sub *s;
    char *dir = sh_ws_release_dir(id), *tmp = dir ? sh_textf("%s.tmp", dir) : NULL;
    AcquireSRWLockExclusive(&g_materialize_lock);
    if (!tmp || sh_ws_read(&l) < 0) { rc = MODNET_E_LOCAL; goto done; }
    ws_shadows(&l);
    s = sh_ws_find(&l, id);
    if (ws_allowed(s) && !strcmp(s->head_unit, unit) &&
        (!ws_installed(s) || (manual && strcmp(s->active.unit, unit))) &&
        !(ws_ready(tmp, unit) && ws_built(tmp))) {
        sh_cache_hold_unit(unit);
        rc = ws_download(s, io, st, transient);
        sh_cache_release_unit(unit);
        AcquireSRWLockExclusive(&g_lock);
        g_dl.on = 0;
        ReleaseSRWLockExclusive(&g_lock);
    }
    sh_ws_list_free(&l);
done:
    free(tmp);
    free(dir);
    ReleaseSRWLockExclusive(&g_materialize_lock);
    InterlockedExchange(&g_sync_done, 1);
    return rc;
}

typedef struct ws_request {
    char id[SH_WS_ID_LEN + 1], unit[MODNET_HASH_HEX + 1];
} ws_request;

static int ws_update_job(void *context, const modnet_io *io)
{
    const ws_request *req = context;
    sh_ws_sync_stats st = {0};
    return ws_fetch(req->id, req->unit, 1, io, &st, NULL);
}

static void ws_update_done(void *context, int result)
{
    free(context);
    if (result != MODNET_OK && result != MODNET_E_CANCELLED && result != MODNET_E_BLOCKED)
        ws_notice("The Workshop update did not finish. Check for updates and try again.");
}

int sh_ws_update_now(const char *id, char **why)
{
    sh_ws_list l = {0};
    const sh_ws_sub *s;
    ws_request *req;
    int ok = 0;
    if (why) *why = NULL;
    if (sh_ws_id_valid(id) && sh_ws_read(&l) > 0) {
        ws_shadows(&l);
        s = sh_ws_find(&l, id);
        if (ws_allowed(s) && strcmp(s->active.unit, s->head_unit) && ws_installed(s) && !ws_pending(s) &&
            (req = calloc(1, sizeof *req)) != NULL) {
            strcpy_s(req->id, sizeof req->id, id);
            strcpy_s(req->unit, sizeof req->unit, s->head_unit);
            ok = modnet_bg_submit("Workshop update", ws_update_job, ws_update_done, req);
            if (!ok) free(req);
        }
    }
    sh_ws_list_free(&l);
    if (!ok && why) *why = sh_text("The update is unavailable. Check for updates and try again.");
    return ok ? 1 : -1;
}

int sh_ws_sync(const modnet_io *io, sh_ws_sync_stats *st)
{
    sh_ws_sync_stats local;
    sh_ws_list l;
    const char **ids = NULL;
    size_t i, n = 0, at;
    int rc = MODNET_OK, transient_fail = 0;
    if (!st) st = &local;
    memset(st, 0, sizeof *st);
    if (sh_ws_linked() || ws_link_recheck_needed()) {
        int a = ws_sync_account(io, st);
        if (a == MODNET_E_CANCELLED) return a;
        if (a != MODNET_OK) {
            if (rc == MODNET_OK) rc = a;
            if (modnet_transient(a)) transient_fail = 1;
        }
    }
    if (sh_ws_read(&l) < 0) return MODNET_E_LOCAL;
    ids = (const char **)calloc(l.count + 1, sizeof *ids);
    for (i = 0; ids && i < l.count; i++)
        if (l.subs[i].subscribed || l.subs[i].owned) ids[n++] = l.subs[i].id;
    for (at = 0; ids && at < n;) {
        ws_head *heads = NULL;
        size_t count = 0, chunk = n - at > SH_WS_HEADS_MAX ? SH_WS_HEADS_MAX : n - at, k;
        ws_heads_ctx hc;
        int h = ws_heads(ids + at, chunk, &heads, &count, io);
        at += chunk;
        if (h != MODNET_OK) {
            if (rc == MODNET_OK) rc = h;
            if (modnet_transient(h)) transient_fail = 1;
            ws_heads_free(heads, count);
            break;
        }
        st->heads += count;
        hc.heads = heads;
        hc.n = count;
        sh_ws_list cur;
        if (ws_edit(ws_heads_edit, &hc) < 0 || sh_ws_read(&cur) < 0) {
            ws_heads_free(heads, count);
            rc = MODNET_E_LOCAL;
            break;
        }
        ws_shadows(&cur);
        for (k = 0; k < count; k++) {
            const ws_head *hd = &heads[k];
            const sh_ws_sub *s = sh_ws_find(&cur, hd->id);
            int one;
            if (hd->listing == SH_WS_UNPUBLISHED ||
                (hd->listing == SH_WS_MISSING && s && s->subscribed && s->active.seq)) st->unpublished++;
            if (hd->listing == SH_WS_REMOVED) st->removed++;
            if (!s || !s->subscribed || s->shadowed || s->turn_off || s->listing >= SH_WS_UNPUBLISHED) continue;
            if (!sh_ws_product_ok(s->product_min)) { st->too_new++; continue; }
            if (!ws_allowed(s) || ws_installed(s)) continue;
            one = ws_fetch(s->id, s->head_unit, 0, io, st, &transient_fail);
            if (one == MODNET_E_CANCELLED) { rc = one; break; }
            if (one != MODNET_OK && rc == MODNET_OK) rc = one;
        }
        sh_ws_list_free(&cur);
        ws_heads_free(heads, count);
        if (rc == MODNET_E_CANCELLED) break;
    }
    if (rc != MODNET_E_CANCELLED) {
        sh_ws_list fresh;
        char *synced_ids = NULL;
        int have_fresh = sh_ws_read(&fresh) > 0;
        if (have_fresh) {
            size_t len = 1;
            /* Record exactly the subscriptions this sync processed that are still subscribed, so website-merged
             * failures respect retry backoff while concurrent snapmapplus:// subscribes/unsubscribes stay visible. */
            for (i = 0; i < n; i++) len += strlen(ids[i]) + 1;
            if ((synced_ids = (char *)malloc(len + 1)) != NULL) {
                char *p = synced_ids;
                *p++ = ',';
                for (i = 0; i < n; i++) {
                    const sh_ws_sub *cur = sh_ws_find(&fresh, ids[i]);
                    if (cur && cur->subscribed) {
                        size_t idl = strlen(ids[i]);
                        memcpy(p, ids[i], idl);
                        p += idl;
                        *p++ = ',';
                    }
                }
                *p = 0;
            }
            sh_ws_list_free(&fresh);
        } else {
            synced_ids = sh_text(",");
        }
        {
            long long now = ws_now_ms();
            AcquireSRWLockExclusive(&g_known_lock);
            if (synced_ids) {
                free(g_known);
                g_known = synced_ids;
            }
            g_last_sync_ms = now;
            if (transient_fail) {
                g_retry_streak++;
                g_retry_at_ms = now + ws_retry_delay_ms(g_retry_streak);
                g_retry_needed = 1;
            } else {
                g_retry_streak = 0;
                g_retry_at_ms = 0;
                g_retry_needed = 0;
            }
            ReleaseSRWLockExclusive(&g_known_lock);
        }
        InterlockedExchange(&g_sync_done, 1);
    }
    free((void *)ids);
    sh_ws_list_free(&l);
    ws_logf("MODS: workshop: sync: %zu head(s), %zu downloaded, %zu unpublished, %zu removed, %zu too new, "
            "%llu bytes%s", st->heads, st->downloaded_units, st->unpublished, st->removed, st->too_new, st->bytes,
            st->linked ? ", account merged" : "");
    st->code = rc;
    return rc;
}

static int ws_sync_job(void *context, const modnet_io *io)
{
    (void)context;
    return sh_ws_sync(io, NULL);
}

static void ws_sync_done(void *context, int result)
{
    (void)context;
    InterlockedExchange(&g_sync_done, 1);
    InterlockedExchange(&g_sync_running, 0);
    if (InterlockedExchange(&g_sync_again, 0) && result != MODNET_E_CANCELLED)
        (void)sh_ws_sync_start();
}

/* The subscriptions the last sync was started for: a subscription recorded since (the installer's snapmapplus://
 * link, while DOOM runs) starts a sync of its own from the frame's poll. */
static char *ws_subscribed_ids(void)
{
    sh_ws_list l;
    size_t i, n = 1;
    char *out, *at;
    if (sh_ws_read(&l) < 0) return NULL;
    for (i = 0; i < l.count; i++) if (l.subs[i].subscribed) n += SH_WS_ID_LEN + 1;
    if ((out = (char *)malloc(n + 1)) != NULL) {
        at = out;
        *at++ = ',';
        for (i = 0; i < l.count; i++)
            if (l.subs[i].subscribed) { memcpy(at, l.subs[i].id, strlen(l.subs[i].id)); at += strlen(l.subs[i].id); *at++ = ','; }
        *at = 0;
    }
    sh_ws_list_free(&l);
    return out;
}

/* 1 when the record holds a subscription the last sync was not started for. */
static int ws_new_subscription(void)
{
    char *now = ws_subscribed_ids(), *id, *end, key[SH_WS_ID_LEN + 3];
    int fresh = 0;
    if (!now) return 0;
    AcquireSRWLockShared(&g_known_lock);
    for (id = now + 1; g_known && *id && !fresh; id = end + 1) {
        if (!(end = strchr(id, ','))) break;
        _snprintf_s(key, sizeof key, _TRUNCATE, ",%.*s,", (int)(end - id), id);
        if (!strstr(g_known, key)) fresh = 1;
    }
    ReleaseSRWLockShared(&g_known_lock);
    free(now);
    return fresh;
}

/* A descriptor can move in or out of mods, or a Workshop folder can disappear,
 * independently of subscription changes and without a linked account. */
static int ws_folder_changed(void)
{
    sh_ws_list l;
    int changed = 0;
    if (sh_ws_read(&l) <= 0) return 0;
    ws_shadows(&l);
    for (size_t i = 0; i < l.count && !changed; i++) {
        const sh_ws_sub *s = &l.subs[i];
        if (!s->subscribed) continue;
        if (s->shadowed) changed = s->active.seq != 0;
        else if (ws_allowed(s)) {
            char *dir = sh_ws_release_dir(s->id);
            changed = !s->active.seq || !ws_exists(dir);
            free(dir);
        }
    }
    sh_ws_list_free(&l);
    return changed;
}

int sh_ws_sync_start(void)
{
    char *ids;
    if (InterlockedCompareExchange(&g_sync_running, 1, 0)) {
        InterlockedExchange(&g_sync_again, 1);
        return 0;
    }
    ids = ws_subscribed_ids();
    AcquireSRWLockExclusive(&g_known_lock);
    if (ids) {
        free(g_known);
        g_known = ids;
    }
    g_last_sync_ms = ws_now_ms();
    ReleaseSRWLockExclusive(&g_known_lock);
    if (!modnet_bg_submit("workshop sync", ws_sync_job, ws_sync_done, NULL)) {
        InterlockedExchange(&g_sync_running, 0);
        return 0;
    }
    return 1;
}

int sh_ws_sync_running(void) { return InterlockedCompareExchange(&g_sync_running, 0, 0) != 0; }

/* ------------------------------------------------------------------ safe swaps */

static void ws_rescan(void)
{
    int r = g_rescan ? g_rescan() : 0;
    g_rescan_pending = r == SH_WS_RESCAN_PENDING;
    if (!g_rescan_pending && r >= 0 && g_sweep_after_rescan) {
        g_sweep_after_rescan = 0;
        sh_cache_sweep_async();
    }
    if (r < 0 && !g_rescan_pending)
        ws_notice("Press Refresh in the Mods tab to load your Workshop changes.");
}

static int ws_poll_locked(int *publish)
{
    int r, rescan;
    long long now = ws_now_ms();
    if (!InterlockedCompareExchange(&g_sync_running, 0, 0)) {
        int want_sync = 0;
        const char *reason = NULL;
        int known = 0, retry_needed = 0;
        long long known_checked = 0, last_sync = 0, retry_at = 0, acct_checked = 0;
        AcquireSRWLockShared(&g_known_lock);
        known = g_known != NULL;
        known_checked = g_known_checked;
        last_sync = g_last_sync_ms;
        retry_needed = g_retry_needed;
        retry_at = g_retry_at_ms;
        acct_checked = g_account_checked;
        ReleaseSRWLockShared(&g_known_lock);
        /* 1. Every 15 s outside Play: check local record for external snapmapplus:// links or key recheck. */
        if (now - known_checked >= WS_KNOWN_CHECK_MS) {
            AcquireSRWLockExclusive(&g_known_lock);
            g_known_checked = now;
            ReleaseSRWLockExclusive(&g_known_lock);
            if (known && g_safe && g_safe() != SH_WS_SAFE_NEVER &&
                (ws_new_subscription() ||
                 (!retry_needed && !InterlockedCompareExchange(&g_sync_done, 0, 0) && ws_folder_changed()) ||
                 (g_signer && ws_link_recheck_needed()))) {
                ws_sync_reset_backoff();
                want_sync = 1;
                reason = "refreshing subscriptions in the background";
            }
        }
        /* 2. Transient failure retry (exponential backoff 30 s -> 60 s -> 120 s -> 300 s) outside Play. */
        if (!want_sync && retry_needed && now >= retry_at && g_safe && g_safe() != SH_WS_SAFE_NEVER) {
            if (sh_ws_linked()) {
                want_sync = 1;
                reason = "retrying Workshop sync after transient failure";
            } else {
                sh_ws_list tmp;
                size_t i;
                int any_sub = 0;
                if (sh_ws_read(&tmp) > 0) {
                    for (i = 0; i < tmp.count; i++) if (tmp.subs[i].subscribed) { any_sub = 1; break; }
                    sh_ws_list_free(&tmp);
                }
                if (any_sub) {
                    want_sync = 1;
                    reason = "retrying Workshop sync after transient failure";
                } else {
                    ws_sync_reset_backoff();
                }
            }
        }
        /* 3. Periodic linked-account sync (every 60 s outside Play when healthy) picks up website subscriptions. */
        if (!want_sync && !retry_needed && last_sync > 0 &&
            now - last_sync >= WS_ACCOUNT_POLL_MS && now - acct_checked >= WS_ACCOUNT_POLL_MS &&
            g_safe && g_safe() != SH_WS_SAFE_NEVER) {
            AcquireSRWLockExclusive(&g_known_lock);
            g_account_checked = now;
            ReleaseSRWLockExclusive(&g_known_lock);
            if (sh_ws_linked()) {
                want_sync = 1;
                reason = "checking linked account subscriptions in the background";
            }
        }
        if (want_sync) {
            ws_logf("MODS: workshop: %s", reason);
            if (!sh_ws_sync_start() && retry_needed) {
                AcquireSRWLockExclusive(&g_known_lock);
                g_retry_at_ms = now + WS_RETRY_BASE_MS;
                ReleaseSRWLockExclusive(&g_known_lock);
            }
        }
    }
    if (!InterlockedCompareExchange(&g_sync_done, 0, 0)) return 0;
    if (!g_safe || g_safe() == SH_WS_SAFE_NEVER) return 0;
    if (!TryAcquireSRWLockExclusive(&g_materialize_lock)) return 0;
    InterlockedExchange(&g_sync_done, 0);
    rescan = InterlockedExchange(&g_sync_rescan, 0);
    r = ws_apply(0);
    ReleaseSRWLockExclusive(&g_materialize_lock);
    *publish = r > 0 || rescan;
    return r < 0 ? 0 : r;
}

int sh_ws_poll(void)
{
    /* A prepared table can outlive its first safe point. No record lock
     * is held during publication or while the worker is preparing it. */
    if (g_rescan_pending) {
        if (g_safe && g_safe() != SH_WS_SAFE_NEVER) ws_rescan();
        return 0;
    }
    if (!InterlockedCompareExchange(&g_sync_done, 0, 0)) {
        if (InterlockedCompareExchange(&g_sync_running, 0, 0)) return 0;
        long long now = ws_now_ms();
        AcquireSRWLockShared(&g_known_lock);
        int due = now - g_known_checked >= WS_KNOWN_CHECK_MS ||
                  (g_retry_needed && now >= g_retry_at_ms) ||
                  (!g_retry_needed && g_last_sync_ms > 0 && now - g_last_sync_ms >= WS_ACCOUNT_POLL_MS &&
                   now - g_account_checked >= WS_ACCOUNT_POLL_MS);
        ReleaseSRWLockShared(&g_known_lock);
        if (!due) return 0;
    }
    /* The record and the library use the same recursive, process-shared
     * mutex. A background build must never stall a frame here, including
     * when it starts between a busy check and a subscription read. */
    if (modlibrary_lock_busy(NULL)) return 0;
    HANDLE store = sh_mb_store_mutex(sh_ms_root());
    if (!store) return 0;
    DWORD got = WaitForSingleObject(store, 0);
    if (got != WAIT_OBJECT_0 && got != WAIT_ABANDONED) return 0;
    int result = 0, publish = 0;
    __try { result = ws_poll_locked(&publish); }
    __finally { ReleaseMutex(store); }
    if (publish) ws_rescan();
    return result;
}

/* ------------------------------------------------------------------ editable copies */

static char *ws_active_dir(const char *id, char **name, char **why)
{
    sh_ws_list l;
    const sh_ws_sub *s;
    char *dir = NULL;
    if (name) *name = NULL;
    if (!sh_ws_id_valid(id) || sh_ws_read(&l) < 0) { if (why) *why = sh_text("That is not a Workshop mod."); return NULL; }
    s = sh_ws_find(&l, id);
    if (!s || !s->subscribed || !s->active.seq) { if (why) *why = sh_text("No release of this mod is on this computer."); }
    else if (!(dir = sh_ws_release_dir(id)) || !ws_built(dir)) {
        free(dir);
        dir = NULL;
        if (why) *why = sh_textf("%s is still downloading.", s->name);
    } else if (name) *name = sh_text(s->name);
    sh_ws_list_free(&l);
    return dir;
}

static int ws_write_bytes(const char *path, const char *data, size_t len)
{
    wchar_t *w = ws_w(path);
    HANDLE h;
    DWORD wrote = 0;
    int ok = 0;
    if (!w) return 0;
    ws_delete_file(w); /* unlink any hardlink without stripping read-only on shared cache inodes */
    h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        ok = !len || (WriteFile(h, data, (DWORD)len, &wrote, NULL) && wrote == (DWORD)len);
        CloseHandle(h);
    }
    free(w);
    return ok;
}

#include "strcatalog.h"

/* Unfold the release into editable editor files, keeping strings inline if there is no editor folder.
 * Owned tiles (with "entity") are already compiled into decls/snapeditorentitydef/*.decl and are dropped
 * from editor/editor.json because their author templates are not shipped in release units. */
static int ws_unfold_editor(const char *dir, const char *rename_to)
{
    char *mj = dir ? sh_textf("%s\\mod.json", dir) : NULL;
    size_t len = 0;
    unsigned char *raw = mj ? sh_mb_read_file(mj, 1u << 22, &len) : NULL;
    mpj *doc = raw ? mpj_parse((const char *)raw, len) : NULL;
    mpj *ed, *ed_out = NULL;
    int dirty = 0, ok = 1;
    free(raw);
    if (!doc || doc->type != MPJ_OBJ) { mpj_free(doc); free(mj); return 0; }
    if (rename_to && rename_to[0]) {
        sh_text_buf enc = { NULL, 0, 0, 0 };
        ws_put_str(&enc, rename_to);
        if (!enc.oom && enc.p && enc.n >= 2) {
            enc.p[enc.n - 1] = 0; /* strip trailing quote; mpj_new_str expects escaped body without quotes */
            if (mpj_set(doc, "name", mpj_new_str(enc.p + 1))) dirty = 1;
        }
        free(enc.p);
    }
    mpj *strings = mpj_get(doc, "strings");
    if (strings) {
        if (!sh_catalog_fold(strings, 0, NULL)) { mpj_free(doc); free(mj); return 0; }
        dirty = 1;
    }
    ed = mpj_get(doc, "editor");
    if (ed && ed->type == MPJ_OBJ) {
        int i;
        ed_out = mpj_new(MPJ_OBJ);
        for (i = 0; ed_out && i < ed->n; i++) {
            const char *k = ed->keys[i];
            const mpj *v = ed->items[i];
            if (!strcmp(k, "tiles") && v && v->type == MPJ_OBJ) {
                mpj *kept = mpj_new(MPJ_OBJ);
                int j;
                for (j = 0; kept && j < v->n; j++) {
                    if (v->items[j] && v->items[j]->type == MPJ_OBJ && !mpj_get(v->items[j], "entity")) {
                        mpj *cl = mpj_clone(v->items[j]);
                        if (cl) mpj_set(kept, v->keys[j], cl);
                    }
                }
                if (kept && kept->n > 0) mpj_set(ed_out, "tiles", kept);
                else mpj_free(kept);
            } else if (v) {
                mpj *cl = mpj_clone(v);
                if (cl) mpj_set(ed_out, k, cl);
            }
        }
        mpj_drop(doc, "editor");
        dirty = 1;
        if (ed_out && ed_out->n > 0) {
            char *ed_dir = sh_textf("%s\\editor", dir), *ed_file = sh_textf("%s\\editor\\editor.json", dir);
            size_t elen = 0;
            char *etext = mpj_dump(ed_out, &elen);
            if (!ed_dir || !ed_file || !etext || !ws_mkdirs(ed_dir) || !ws_write_bytes(ed_file, etext, elen)) ok = 0;
            free(etext);
            free(ed_file);
            free(ed_dir);
        }
        mpj_free(ed_out);
    }
    if (ok && strings) {
        char *dirpath = sh_textf("%s\\editor", dir);
        if (!dirpath) ok = 0;
        else if (ws_exists(dirpath)) {
            size_t n = 0;
            char *body = mpj_dump(strings, &n);
            char *path = sh_textf("%s\\strings.json", dirpath);
            ok = body && path && ws_write_bytes(path, body, n);
            free(body);
            free(path);
            if (ok) mpj_drop(doc, "strings");
        }
        free(dirpath);
    }
    if (ok && dirty) {
        size_t dlen = 0;
        char *dtext = mpj_dump(doc, &dlen);
        if (!dtext || !ws_write_bytes(mj, dtext, dlen)) ok = 0;
        free(dtext);
        /* Remove any copied .build so the editable folder builds fresh from its unfolded layout. */
        if (ok) {
            char *bd = sh_textf("%s\\.build", dir);
            if (bd) ws_rmtree(bd);
            free(bd);
        }
    }
    mpj_free(doc);
    free(mj);
    return ok;
}

static int ws_stage_tree_w(const wchar_t *src, const wchar_t *dst)
{
    WIN32_FIND_DATAW fd;
    wchar_t *pat;
    HANDLE h;
    int ok = 1;
    if (!CreateDirectoryW(dst, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return 0;
    if (!(pat = sh_wtextf(L"%s\\*", src))) return 0;
    h = FindFirstFileW(pat, &fd);
    free(pat);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        wchar_t *cs, *cd;
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..") || !_wcsicmp(fd.cFileName, L".build")) continue;
        cs = sh_wtextf(L"%s\\%s", src, fd.cFileName);
        cd = sh_wtextf(L"%s\\%s", dst, fd.cFileName);
        if (!cs || !cd) { ok = 0; }
        else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { ok = ws_stage_tree_w(cs, cd); }
        else if (!CreateHardLinkW(cd, cs, NULL)) {
            ok = CopyFileW(cs, cd, FALSE) != 0;
            if (ok) SetFileAttributesW(cd, FILE_ATTRIBUTE_NORMAL);
        }
        free(cs);
        free(cd);
    } while (ok && FindNextFileW(h, &fd));
    FindClose(h);
    return ok;
}

/* Read the builder block's salt from `<dir>\mod.json`. 1 on success. */
static int ws_read_mod_salt(const char *dir, char salt_out[SH_SALT_LEN + 1])
{
    char *mj = dir ? sh_textf("%s\\mod.json", dir) : NULL;
    size_t len = 0;
    unsigned char *raw = mj ? sh_mb_read_file(mj, 1u << 22, &len) : NULL;
    mpj *doc = raw ? mpj_parse((const char *)raw, len) : NULL;
    const mpj *blk = doc && doc->type == MPJ_OBJ ? mpj_get(doc, SH_MB_BLOCK_KEY) : NULL;
    const char *salt = blk && blk->type == MPJ_OBJ ? ws_str(blk, "salt") : NULL;
    int ok = salt && sh_salt_valid(salt, strlen(salt));
    if (ok) strcpy_s(salt_out, SH_SALT_LEN + 1, salt);
    mpj_free(doc);
    free(raw);
    free(mj);
    return ok;
}

int sh_ws_make_copy(const char *id, char **name_out, char **why)
{
    char *name = NULL, *dir = ws_active_dir(id, &name, why), *mj = NULL, *copyname = NULL, *leaf = NULL;
    unsigned char *text = NULL;
    size_t len = 0;
    int ok = 0;
    if (name_out) *name_out = NULL;
    if (!dir) { free(name); return 0; }
    mj = sh_textf("%s\\mod.json", dir);
    text = mj ? sh_mb_read_file(mj, 1u << 22, &len) : NULL;
    copyname = name ? sh_textf("%s (my copy)", name) : NULL;
    if (!text || !copyname) { if (why) *why = sh_text("The release's mod.json could not be read."); }
    else ok = sh_ms_add_copy(dir, (const char *)text, len, id, copyname, &leaf, why) == 1;
    if (ok && leaf) {
        const char *mods = sh_ms_root();
        char *dest = mods ? sh_textf("%s\\%s", mods, leaf) : NULL;
        char copy_salt[SH_SALT_LEN + 1] = "";
        modlibrary_lock();
        __try {
            if (!dest || !ws_unfold_editor(dest, copyname) || !ws_read_mod_salt(dest, copy_salt)) {
                if (dest) ws_rmtree(dest);
                if (why && !*why) *why = sh_text("The copy's files could not be prepared.");
                ok = 0;
            } else {
                sh_mb_resolver r = ws_resolver();
                sh_mb_bundle nb;
                char *bwhy = NULL;
                memset(&nb, 0, sizeof nb);
                if (!sh_mb_build(dest, copy_salt, g_resolver_set ? &r : NULL, &nb) || nb.errors ||
                    !sh_mb_write(&nb, dest, &bwhy)) {
                    const char *first = sh_mb_first_cause(&nb);
                    const char *err = bwhy ? bwhy : (first ? first : "unknown error");
                    sh_ms_note_build_failure(dest, err);
                    if (why && !*why) *why = sh_textf("The copy could not be built: %s", err);
                    ok = 0;
                } else {
                    (void)sh_ms_note_build(dest, &nb);
                }
                free(bwhy);
                sh_mb_free(&nb);
            }
        } __finally {
            modlibrary_unlock();
        }
        free(dest);
        /* The Mods worker owns this file action's rescan. Only a folder
         * swap from sh_ws_poll calls the safe-point callback. */
        if (ok && name_out) { *name_out = leaf; leaf = NULL; }
    }
    free(leaf);
    free(text);
    free(mj);
    free(copyname);
    free(name);
    free(dir);
    return ok;
}

int sh_ws_edit_here(const char *id, char **name_out, char **why)
{
    sh_ws_list l;
    const sh_ws_sub *s;
    char *dir, *name = NULL, *stage = NULL, *root = NULL;
    wchar_t *ws = NULL, *wd = NULL;
    int owned = 0, ok = 0;
    if (name_out) *name_out = NULL;
    if (sh_ws_read(&l) >= 0 && (s = sh_ws_find(&l, id)) != NULL) owned = s->owned;
    sh_ws_list_free(&l);
    if (!owned) {
        if (why) *why = sh_text("Only the author's own computer can edit this mod here; make your own copy instead.");
        return 0;
    }
    if (!(dir = ws_active_dir(id, &name, why))) return 0;
    root = sh_ws_root();
    stage = root ? sh_textf("%s\\_edit-%lu", root, GetCurrentProcessId()) : NULL;
    if (stage) {
        ws_rmtree(stage);
        ws = ws_w(dir);
        wd = ws_w(stage);
        if (ws && wd && ws_stage_tree_w(ws, wd) && ws_unfold_editor(stage, NULL)) {
            sh_mb_resolver r = ws_resolver();
            sh_ms_install_stats st;
            memset(&st, 0, sizeof st);
            ok = sh_ms_install_to_root_as(stage, name, g_resolver_set ? &r : NULL, name_out, &st, NULL, why);
        } else if (why && !*why) {
            *why = sh_text("The release could not be prepared for editing.");
        }
        ws_rmtree(stage);
    } else if (why) {
        *why = sh_text("out of memory");
    }
    free(ws);
    free(wd);
    free(stage);
    free(root);
    free(name);
    free(dir);
    if (ok) {
        /* The new editable folder shadows this subscription. Prune and rescan at the safe point. */
        InterlockedExchange(&g_sync_rescan, 1);
        InterlockedExchange(&g_sync_done, 1);
    }
    return ok;
}

/* ------------------------------------------------------------------ published maps */

typedef struct ws_pub_ctx { const char *local; const char *const *salts; size_t n; } ws_pub_ctx;

static int ws_pub_edit(sh_ws_list *l, void *context)
{
    ws_pub_ctx *c = (ws_pub_ctx *)context;
    size_t i, k;
    int changed = 0;
    for (i = 0; i < c->n; i++) {
        sh_ws_sub *s = ws_find(l, c->salts[i]);
        sh_ws_published *g;
        if (!s || !s->subscribed || !s->active.seq) continue;
        for (k = 0; k < s->npublished && _stricmp(s->published[k].local, c->local); k++) {}
        if (k < s->npublished) {
            if (s->published[k].seq != s->active.seq) { s->published[k].seq = s->active.seq; changed++; }
            continue;
        }
        if (!(g = (sh_ws_published *)realloc(s->published, (s->npublished + 1) * sizeof *g))) return -1;
        s->published = g;
        strcpy_s(g[s->npublished].local, sizeof g->local, c->local);
        g[s->npublished++].seq = s->active.seq;
        changed++;
    }
    return changed;
}

int sh_ws_note_published(const char *local_id, const char *const *salts, size_t n)
{
    ws_pub_ctx c = { local_id, salts, n };
    size_t i;
    if (!local_id || !local_id[0] || strlen(local_id) >= sizeof(((sh_ws_published *)0)->local) || !salts || !n) return 0;
    for (i = 0; local_id[i]; i++)
        if (!((local_id[i] >= '0' && local_id[i] <= '9') || (local_id[i] >= 'a' && local_id[i] <= 'z') ||
              (local_id[i] >= 'A' && local_id[i] <= 'Z'))) return 0;
    {
        int r = ws_edit(ws_pub_edit, &c);
        return r < 0 ? -1 : r > 0;
    }
}

/* ------------------------------------------------------------------ publish */

static int ws_game_where(void *context, const char *request, char sha[SH_MB_HASH_HEX + 1], char *source, size_t cap)
{
    (void)context;
    return sh_modpin_game_installed(NULL, request, sha, source, cap);
}

static sh_unit_game_fn g_unit_game = ws_game_where;
void sh_ws_test_set_game(sh_unit_game_fn fn) { g_unit_game = fn ? fn : ws_game_where; }

/* The release unit of the built folder, stored in the cache. 1, 0 with *why. */
static int ws_release_of(const char *folder, sh_unit *u, char *salt, sh_text_buf *listing, char **why)
{
    sh_mb_bundle b;
    sh_unit_env env;
    int ok;
    memset(&b, 0, sizeof b);
    if (!sh_mb_load_folder(folder, &b) || b.errors || !sh_salt_valid(b.id, strlen(b.id))) {
        sh_mb_free(&b);
        if (why) *why = sh_text("Build the mod first: press Refresh in the Mods tab.");
        return 0;
    }
    strcpy_s(salt, SH_WS_ID_LEN + 1, b.id);
    memset(&env, 0, sizeof env);
    env.game = g_unit_game;
    sh_mb_load_file_times(&b, folder);
    ok = sh_unit_release(&b, folder, &env, u, why);
    if (ok) {
        /* Build the listing from the same descriptor used to slice the release. */
        mpj *extra = b.extra ? mpj_parse_decoded(b.extra, strlen(b.extra), 0) : NULL;
        const mpj *tags = mpj_get(extra, "tags");
        if (b.extra && !extra) listing->oom = 1;
        ws_put(listing, "{\"name\":");
        ws_put_str(listing, b.name);
        ws_put(listing, ",\"summary\":");
        ws_put_str(listing, ws_str(extra, "description"));
        ws_put(listing, ",\"tags\":[");
        for (int i = 0; tags && i < tags->n; i++) {
            if (i) ws_put(listing, ",");
            ws_put_str(listing, tags->items[i]->text);
        }
        ws_put(listing, "],");
        mpj_free(extra);
    }
    sh_mb_free(&b);
    if (ok && !sh_cache_put_manifest(u->hash, u->manifest, u->manifest_len)) {
        sh_unit_free(u);
        if (why) *why = sh_text("The release could not be written to the content cache.");
        return 0;
    }
    return ok;
}

typedef struct ws_owned_ctx {
    const char *id;
    const char *name;
    long long seq;
    const char *unit;
    unsigned long long bytes;
} ws_owned_ctx;

static int ws_owned_edit(sh_ws_list *l, void *context)
{
    ws_owned_ctx *c = (ws_owned_ctx *)context;
    sh_ws_sub *s = ws_find(l, c->id);
    int changed = 0;
    if (!s) {
        if (!(s = ws_add(l, c->id))) return -1;
        s->subscribed = 0;   /* the author's own: served from mods\, never subscribed by publishing */
        s->changed_at = 0;
        changed = 1;
    }
    if (!s->owned) { s->owned = 1; changed = 1; }
    if (c->seq && c->seq != s->head_seq) { s->head_seq = c->seq; changed = 1; }
    if (c->unit && ws_hex64(c->unit) && strcmp(s->head_unit, c->unit)) {
        strcpy_s(s->head_unit, sizeof s->head_unit, c->unit);
        changed = 1;
    }
    if (c->bytes && s->head_bytes != c->bytes) {
        s->head_bytes = c->bytes;
        changed = 1;
    }
    if (c->name && c->name[0] && (!s->name || strcmp(s->name, c->name))) {
        char *n = sh_text(c->name);
        if (n) { free(s->name); s->name = n; changed = 1; }
    }
    return changed;
}

int sh_ws_publish(const char *folder, const char *label, const char *notes, const modnet_io *io,
                  sh_ws_publish_result *out, char **why)
{
    modnet_signer s;
    sh_unit u;
    char salt[SH_WS_ID_LEN + 1] = "";
    int attempt, rc = -1, own_prog = 0;
    modnet_io pio;
    memset(out, 0, sizeof *out);
    if (why) *why = NULL;
    if (!folder || !ws_signer(&s, why)) return 0;
    AcquireSRWLockShared(&g_pub_prog_lock);
    own_prog = !g_pub_prog.active;
    ReleaseSRWLockShared(&g_pub_prog_lock);
    if (own_prog) ws_pub_prog_begin(label && label[0] ? label : "", 0);
    memset(&pio, 0, sizeof pio);
    if (io) pio = *io;
    pio.progress = ws_pub_prog_upload_cb;
    pio.context = (void *)io;
    for (attempt = 0; attempt < 2; attempt++) {
        sh_cache_upload_stats ust;
        sh_text_buf b = { NULL, 0, 0, 0 };
        char route[80], *resp = NULL, *up = NULL;
        modnet_result r;
        ULONGLONG transfer_started;
        mpj *m;
        int code;
        memset(&u, 0, sizeof u);
        ws_pub_prog_stage("packaging", label && label[0] ? label : NULL);
        if (!ws_release_of(folder, &u, salt, &b, why)) { free(b.p); goto done; }
        ws_pub_prog_stage("checking", NULL);
        ws_pub_prog_set_unit(u.files, u.bytes);
        ws_pub_prog_stage("uploading", NULL);
        memset(&ust, 0, sizeof ust);
        transfer_started = GetTickCount64();
        code = sh_cache_publish_unit(u.hash, &s, &pio, &ust, &up);
        if (code != MODNET_OK) {
            if (why) *why = sh_textf("The release could not be uploaded: %s", up ? up : modnet_code_text(code));
            free(up);
            free(b.p);
            sh_unit_free(&u);
            goto done;
        }
        ws_logf("MODS: workshop: release transfer %s (raw=%llu wire=%llu requests=%u archives=%u parts=%u elapsed_ms=%llu)",
                salt, u.bytes, ust.bytes_sent, ust.requests, ust.archives, ust.parts,
                GetTickCount64() - transfer_started);
        free(up);
        AcquireSRWLockExclusive(&g_pub_prog_lock);
        g_pub_prog.done_bytes = g_pub_prog.total_bytes;
        g_pub_prog.done_files = g_pub_prog.total_files;
        ReleaseSRWLockExclusive(&g_pub_prog_lock);
        ws_pub_prog_stage("finalizing", NULL);
        if (label && label[0]) { ws_put(&b, "\"label\":"); ws_put_str(&b, label); ws_put(&b, ","); }
        if (notes && notes[0]) { ws_put(&b, "\"notes\":"); ws_put_str(&b, notes); ws_put(&b, ","); }
        ws_putf(&b, "\"unit\":\"%s\"}", u.hash);
        _snprintf_s(route, sizeof route, _TRUNCATE, "/workshop/mods/%s/releases", salt);
        code = b.oom ? MODNET_E_NOMEM : modnet_json("POST", route, b.p, b.n, &s, 30000, &resp, NULL, io, &r);
        free(b.p);
        if (code == MODNET_E_CONFLICT && attempt == 0 && r.message && strstr(r.message, "belongs to another author")) {
            sh_unit_free(&u);
            /* A different linked account can conflict with our own listing.
             * Never turn an update into a new mod and strand existing maps. */
            sh_ws_list history;
            int readable = sh_ws_read(&history) >= 0;
            const sh_ws_sub *prior = readable ? sh_ws_find(&history, salt) : NULL;
            int preserve = !readable || (prior && prior->owned);
            sh_ws_list_free(&history);
            if (preserve) {
                if (why) *why = sh_text("Check that this PC is linked to the account that published this mod, then try the update again.");
                goto done;
            }
            /* A new mod collided on its first publication. Resalt atomically
             * in staging, keeping its binary namespace mapping. */
            char fresh[SH_SALT_LEN + 1], *cause = NULL;
            ws_pub_prog_stage("packaging", NULL);
            if (sh_ms_resalt_folder(folder, salt, fresh, &cause) != 1) {
                if (why) *why = sh_textf("This mod's name on the Workshop belongs to another author, and it could not take a new one: %s",
                                         cause ? cause : "");
                free(cause);
                goto done;
            }
            free(cause);
            {
                sh_mb_bundle nb;
                sh_mb_resolver rr = ws_resolver();
                int built_ok;
                memset(&nb, 0, sizeof nb);
                modlibrary_lock();
                __try {
                    built_ok = sh_mb_build(folder, fresh, g_resolver_set ? &rr : NULL, &nb) && !nb.errors &&
                               sh_mb_write(&nb, folder, NULL);
                    if (built_ok) (void)sh_ms_note_build(folder, &nb);
                } __finally {
                    modlibrary_unlock();
                }
                sh_mb_free(&nb);
                if (!built_ok) {
                    if (why) *why = sh_text("The mod took a new name for the Workshop but did not build; press Refresh and publish again.");
                    goto done;
                }
                sh_cache_local_changed();
            }
            ws_logf("MODS: workshop: salt %s belongs to another author; the mod took %s and publishes again", salt, fresh);
            out->resalted = 1;
            continue;
        }
        if (code != MODNET_OK) {
            if (why) *why = sh_textf("The Workshop refused the release: %s", ws_store_words(r.message, code));
            sh_unit_free(&u);
            goto done;
        }
        m = mpj_parse(resp, strlen(resp));
        out->seq = ws_int(m, "seq");
        out->bytes = (unsigned long long)ws_int(m, "bytes");
        out->created = r.status == 201;
        strcpy_s(out->unit, sizeof out->unit, u.hash);
        strcpy_s(out->id, sizeof out->id, salt);
        mpj_free(m);
        free(resp);
        {
            sh_mb_bundle b2;
            ws_owned_ctx oc;
            memset(&b2, 0, sizeof b2);
            oc.id = salt;
            oc.name = sh_mb_load_folder(folder, &b2) ? b2.name : NULL;
            oc.seq = out->seq;
            oc.unit = out->unit;
            oc.bytes = out->bytes;
            (void)ws_edit(ws_owned_edit, &oc);
            sh_mb_free(&b2);
        }
        ws_logf("MODS: workshop: published %s release %lld (unit %.16s, %s)", salt, out->seq, u.hash,
                out->created ? "new" : "the store had it");
        sh_unit_free(&u);
        rc = 1;
        break;
    }
done:
    if (own_prog) ws_pub_prog_clear();
    return rc > 0;
}

static const char *ws_media_content_type(const unsigned char *buf, size_t len)
{
    if (len >= 8 && buf[0] == 0x89 && buf[1] == 0x50 && buf[2] == 0x4E && buf[3] == 0x47 &&
        buf[4] == 0x0D && buf[5] == 0x0A && buf[6] == 0x1A && buf[7] == 0x0A)
        return "image/png";
    if (len >= 3 && buf[0] == 0xFF && buf[1] == 0xD8 && buf[2] == 0xFF)
        return "image/jpeg";
    if (len >= 12 && !memcmp(buf, "RIFF", 4) && !memcmp(buf + 8, "WEBP", 4))
        return "image/webp";
    return NULL;
}

static int ws_upload_media(const char *id, const char *path, const modnet_io *io, char **key, char **why)
{
    modnet_signer s;
    wchar_t *wpath = NULL;
    HANDLE hf = INVALID_HANDLE_VALUE;
    LARGE_INTEGER fsz;
    unsigned char *buf = NULL;
    size_t len = 0;
    DWORD rd = 0;
    const char *ct;
    char route[80], *resp = NULL;
    modnet_result r;
    int code;
    if (why) *why = NULL;
    if (!sh_ws_id_valid(id)) {
        if (why) *why = sh_text("That is not a Workshop mod.");
        return 0;
    }
    if (!path || !path[0]) {
        if (why) *why = sh_text("Choose a screenshot file to upload.");
        return 0;
    }
    if (!ws_signer(&s, why)) return 0;
    wpath = ws_w(path);
    if (!wpath) {
        if (why) *why = sh_text("The screenshot file path could not be read.");
        return 0;
    }
    hf = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wpath);
    if (hf == INVALID_HANDLE_VALUE) {
        if (why) *why = sh_text("The screenshot file could not be opened.");
        return 0;
    }
    if (!GetFileSizeEx(hf, &fsz) || fsz.QuadPart <= 0) {
        CloseHandle(hf);
        if (why) *why = sh_text("The screenshot file is empty.");
        return 0;
    }
    if ((unsigned long long)fsz.QuadPart > SH_WS_MEDIA_MAX_BYTES) {
        CloseHandle(hf);
        if (why) *why = sh_text("Screenshots must be 4 MB or smaller.");
        return 0;
    }
    len = (size_t)fsz.QuadPart;
    buf = (unsigned char *)malloc(len);
    if (!buf) {
        CloseHandle(hf);
        if (why) *why = sh_text("Out of memory.");
        return 0;
    }
    if (!ReadFile(hf, buf, (DWORD)len, &rd, NULL) || rd != (DWORD)len) {
        CloseHandle(hf);
        free(buf);
        if (why) *why = sh_text("The screenshot file could not be read.");
        return 0;
    }
    CloseHandle(hf);
    ct = ws_media_content_type(buf, len);
    if (!ct) {
        free(buf);
        if (why) *why = sh_text("Screenshots must be PNG, JPEG, or WebP images.");
        return 0;
    }
    _snprintf_s(route, sizeof route, _TRUNCATE, "/workshop/mods/%s/media", id);
    code = modnet_post_bytes(route, ct, buf, len, &s, 30000, &resp, NULL, io, &r);
    free(buf);
    if (code == MODNET_OK && key) {
        mpj *reply = resp ? mpj_parse_decoded(resp, strlen(resp), 0) : NULL;
        const char *value = ws_str(reply, "key");
        *key = value && *value ? sh_text(value) : NULL;
        mpj_free(reply);
        if (!*key) {
            free(resp);
            if (why) *why = sh_text("The Workshop did not return the uploaded screenshot key.");
            return 0;
        }
    }
    free(resp);
    if (code != MODNET_OK) {
        if (why) *why = sh_textf("The Workshop refused the screenshot: %s", ws_store_words(r.message, code));
        return 0;
    }
    ws_logf("MODS: workshop: uploaded media for %s (%s, %zu bytes)", id, ct, len);
    return 1;
}

int sh_ws_upload_media(const char *id, const char *path, const modnet_io *io, char **why)
{
    return ws_upload_media(id, path, io, NULL, why);
}

/* Only a draft that loaded its original gallery can remove images or change the cover. */
static int ws_sync_media(const char *id, char **slots, size_t count, int manage, const modnet_io *io,
                         size_t *uploaded, char **why)
{
    modnet_signer signer;
    char route[128], endpoint[256], *reply = NULL, *keys[SH_WS_MEDIA_MAX_COUNT] = {0};
    const char *order[SH_WS_MEDIA_MAX_COUNT];
    size_t n = 0, kept = 0, i, j;
    mpj *doc = NULL;
    const mpj *media = NULL;
    modnet_result result;
    sh_text_buf body = {0};
    int upload_failed = 0, ok = 0, code;
    if (count > SH_WS_MEDIA_MAX_COUNT) goto invalid;
    sprintf_s(route, sizeof route, "/workshop/mods/%s/media", id);
    if (manage) {
        if (!ws_signer(&signer, why)) goto done;
        code = modnet_json("GET", route, NULL, 0, NULL, 15000, &reply, NULL, io, &result);
        if (code != MODNET_OK) goto network;
        doc = reply ? mpj_parse_decoded(reply, strlen(reply), 0) : NULL;
        media = mpj_get(doc, "media");
        if (!media || media->type != MPJ_ARR || media->n > SH_WS_MEDIA_MAX_COUNT) goto invalid;
        /* Validate both sides before the first delete. Only address files belonging to this listing. */
        for (int at = 0; at < media->n; at++) {
            const char *key = ws_str(media->items[at], "key");
            char prefix[40];
            sprintf_s(prefix, sizeof prefix, "workshop/%s/", id);
            if (!key || strncmp(key, prefix, strlen(prefix))) goto invalid;
            const char *leaf = key + strlen(prefix);
            if (!*leaf || strlen(leaf) > 60 || strspn(leaf, "abcdefghijklmnopqrstuvwxyz0123456789.") != strlen(leaf) ||
                leaf[0] == '.') goto invalid;
        }
        for (i = 0; i < count; i++) {
            if (!slots[i][0]) goto invalid;
            if (strncmp(slots[i], "remote:", 7)) continue;
            const char *key = slots[i] + 7;
            for (j = 0; j < (size_t)media->n; j++) if (!strcmp(ws_str(media->items[j], "key"), key)) break;
            if (j == (size_t)media->n) goto invalid;
            for (j = 0; j < i; j++) if (!strcmp(slots[j], slots[i])) goto invalid;
        }
        for (int at = 0; at < media->n; at++) {
            const char *key = ws_str(media->items[at], "key");
            for (i = 0; i < count; i++) if (!strncmp(slots[i], "remote:", 7) && !strcmp(slots[i] + 7, key)) break;
            if (i < count) { order[kept++] = key; continue; }
            sprintf_s(endpoint, sizeof endpoint, "%s/%s", route, strrchr(key, '/') + 1);
            free(reply); reply = NULL;
            code = modnet_json("DELETE", endpoint, NULL, 0, &signer, 15000, &reply, NULL, io, &result);
            if (code != MODNET_OK) goto network;
        }
    }
    for (i = 0; i < count; i++) {
        if (!slots[i][0]) continue;
        if (!strncmp(slots[i], "remote:", 7)) {
            if (!manage) continue;
            keys[n] = sh_text(slots[i] + 7);
            if (!keys[n]) goto invalid;
        } else {
            char *upload_error = NULL;
            if (!ws_upload_media(id, slots[i], io, manage ? &keys[n] : NULL, &upload_error)) {
                if (!*why) *why = upload_error;
                else free(upload_error);
                upload_failed = 1;
                if (manage) goto done;
                continue;
            }
            order[kept++] = keys[n];
            ++*uploaded;
            AcquireSRWLockExclusive(&g_pub_prog_lock);
            g_pub_prog.media_done = *uploaded;
            ReleaseSRWLockExclusive(&g_pub_prog_lock);
        }
        n++;
    }
    if (manage) {
        for (i = 0; i < n && !strcmp(order[i], keys[i]); i++) {}
        if (i < n) {
            ws_put(&body, "{\"keys\":[");
            for (i = 0; i < n; i++) {
                if (i) ws_put(&body, ",");
                ws_put_str(&body, keys[i]);
            }
            ws_put(&body, "]}");
            if (body.oom) goto invalid;
            sprintf_s(endpoint, sizeof endpoint, "%s/order", route);
            free(reply); reply = NULL;
            code = modnet_json("PUT", endpoint, body.p, body.n, &signer, 15000, &reply, NULL, io, &result);
            if (code != MODNET_OK) {
                *why = sh_textf("Could not save the screenshot order: %s", ws_store_words(result.message, code));
                goto done;
            }
        }
    }
    ok = !upload_failed;
    goto done;
invalid:
    *why = sh_text("The Workshop gallery changed or could not be read. Reopen Publish update to review it.");
    goto done;
network:
    *why = sh_text(ws_store_words(result.message, code));
done:
    for (i = 0; i < count && i < SH_WS_MEDIA_MAX_COUNT; i++) free(keys[i]);
    free(reply); free(body.p); mpj_free(doc);
    return ok;
}

/* ------------------------------------------------------------------ the Mods tab */

int sh_ws_downloading(char id[SH_WS_ID_LEN + 1], long long *seq, unsigned long long *done, unsigned long long *total)
{
    int on;
    AcquireSRWLockShared(&g_lock);
    on = g_dl.on;
    if (on) {
        if (id) strcpy_s(id, SH_WS_ID_LEN + 1, g_dl.id);
        if (seq) *seq = g_dl.seq;
        if (done) *done = g_dl.base + g_dl.cur;
        if (total) *total = g_dl.total;
    }
    ReleaseSRWLockShared(&g_lock);
    return on;
}

static unsigned long long ws_mb(unsigned long long bytes) { return (bytes + (1u << 20) - 1) >> 20; }

char *sh_ws_state_sentence(const sh_ws_sub *s, const char **state)
{
    char dl_id[SH_WS_ID_LEN + 1];
    long long dl_seq = 0;
    unsigned long long done = 0, total = 0;
    const char *st;
    char *out;
    if (!s) return NULL;
    if (s->turn_off || s->listing == SH_WS_REMOVED) {
        st = "removed";
        out = sh_textf("%s was removed from the Workshop and turned off on this computer.", s->name);
    } else if (s->shadowed) {
        st = "shadowed";
        out = sh_text("Your copy in mods is used");
    } else if (sh_ws_downloading(dl_id, &dl_seq, &done, &total) && !strcmp(dl_id, s->id)) {
        st = "downloading";
        out = total ? sh_textf("Downloading (%llu of %llu MB)", ws_mb(done), ws_mb(total))
                    : sh_text("Downloading");
    } else if (ws_allowed(s) && ws_pending(s)) {
        st = "applying";
        out = sh_text("Update will load in the editor or menus.");
    } else if (ws_unpublished(s->listing) && s->active.seq) {
        st = "unpublished";
        out = ws_kept_notice(s);
    } else if (!sh_ws_product_ok(s->product_min) && strcmp(s->active.unit, s->head_unit)) {
        st = "newer";
        out = sh_textf("%s needs a newer Snapmap+. Run the installer to update.", s->name);
    } else if (ws_allowed(s) && strcmp(s->active.unit, s->head_unit) && ws_installed(s)) {
        st = "available";
        out = sh_text("");
    } else if (s->active.seq) {
        st = "current";
        out = sh_textf("%s is up to date.", s->name);
    } else {
        st = "waiting";
        out = ws_unpublished(s->listing)
            ? sh_textf("%s is no longer on the Workshop.", s->name)
            : sh_textf("%s downloads the next time Snapmap+ reaches the Workshop.", s->name);
    }
    if (state) *state = st;
    return out;
}

/* The fields of a request, split at tabs (publish carries up to SH_WS_MEDIA_MAX_COUNT screenshot paths). */
/* Keep the four original fields. An explicit marker distinguishes listing edits
 * from an older client's first screenshot path. */
#define WSU_FIELDS_MAX (9 + SH_WS_MEDIA_MAX_COUNT)
static size_t wsu_fields(const char *arg, char **f, size_t cap, int *complete)
{
    size_t n = 0;
    const char *p = arg ? arg : "";
    *complete = 0;
    while (n < cap) {
        const char *tab = strchr(p, '\t');
        size_t len = tab ? (size_t)(tab - p) : strlen(p);
        if (!(f[n] = sh_textn(p, len))) break;
        n++;
        if (!tab) { *complete = 1; break; }
        p = tab + 1;
    }
    return n;
}

static void wsu_say(char **message, const char *sentence)
{
    free(*message);
    *message = sh_text(sentence ? sentence : "");
}

static void wsu_impacts(sh_text_buf *b, const char *key, const sh_ws_impacts *im)
{
    size_t i, k;
    ws_putf(b, ",\"%s\":[", key);
    for (i = 0; im && i < im->count; i++) {
        if (i) ws_put(b, ",");
        ws_put(b, "{\"map\":");
        ws_put_str(b, im->maps[i].map);
        ws_put(b, ",\"objects\":[");
        for (k = 0; k < im->maps[i].nobjects; k++) { if (k) ws_put(b, ","); ws_put_str(b, im->maps[i].objects[k]); }
        ws_put(b, "]}");
    }
    ws_put(b, "]");
}

static void wsu_list(sh_text_buf *b)
{
    sh_ws_list l;
    size_t i, k, n = 0;
    char *notices = sh_ws_take_notices();
    if (g_signer && ws_link_recheck_needed()) (void)sh_ws_sync_start();
    ws_putf(b, ",\"linked\":%s", sh_ws_linked() ? "true" : "false");
    ws_put(b, ",\"notices\":[");
    if (notices) {
        char *p = notices, *nl;
        for (; p && *p; p = nl ? nl + 1 : NULL) {
            nl = strchr(p, '\n');
            if (nl) *nl = 0;
            if (n++) ws_put(b, ",");
            ws_put_str(b, p);
            if (!nl) break;
        }
        free(notices);
    }
    ws_put(b, "],\"subs\":[");
    if (sh_ws_read(&l) < 0) memset(&l, 0, sizeof l);
    ws_shadows(&l);
    for (i = 0, n = 0; i < l.count; i++) {
        const sh_ws_sub *s = &l.subs[i];
        const char *state = "";
        char *sentence;
        if (!s->subscribed) continue;
        sentence = sh_ws_state_sentence(s, &state);
        if (n++) ws_put(b, ",");
        ws_put(b, "{\"id\":");
        ws_put_str(b, s->id);
        ws_put(b, ",\"name\":");
        ws_put_str(b, s->name);
        ws_putf(b, ",\"release\":%lld,\"size\":%llu,\"headBytes\":%llu", s->active.seq, s->active.bytes, s->head_bytes);
        ws_putf(b, ",\"state\":\"%s\",\"sentence\":", state);
        ws_put_str(b, sentence ? sentence : "");
        ws_putf(b, ",\"owned\":%s,\"updateAvailable\":%s}", s->owned ? "true" : "false",
                !strcmp(state, "available") ? "true" : "false");
        free(sentence);
    }
    /* Published maps that pin an older release than the one available: "uses release 6; release 8 is available". */
    ws_put(b, "],\"published\":[");
    for (i = 0, n = 0; i < l.count; i++) {
        const sh_ws_sub *s = &l.subs[i];
        long long latest = s->active.seq;
        if (!s->subscribed || s->turn_off || s->listing >= SH_WS_UNPUBLISHED) continue;
        if (s->head_seq > latest) latest = s->head_seq;
        for (k = 0; k < s->npublished; k++) {
            char *map;
            if (!s->published[k].seq || s->published[k].seq >= latest) continue;
            map = ws_map_name(s->published[k].local);
            if (n++) ws_put(b, ",");
            ws_put(b, "{\"map\":");
            ws_put_str(b, map ? map : "A map without a name");
            ws_put(b, ",\"mod\":");
            ws_put_str(b, s->name);
            ws_putf(b, ",\"uses\":%lld,\"latest\":%lld}", s->published[k].seq, latest);
            free(map);
        }
    }
    /* Your mods that this computer published: Publish update instead of Publish to the Workshop. */
    ws_put(b, "],\"owned\":[");
    for (i = 0, n = 0; i < l.count; i++) {
        if (!l.subs[i].owned) continue;
        if (n++) ws_put(b, ",");
        ws_putf(b, "{\"id\":\"%s\",\"release\":%lld}", l.subs[i].id,
                l.subs[i].head_seq > l.subs[i].active.seq ? l.subs[i].head_seq : l.subs[i].active.seq);
    }
    ws_put(b, "]");
    sh_ws_list_free(&l);
}

/* The link of this computer the page started: its code shows on the page, the device code stays here. */
static SRWLOCK g_link_lock = SRWLOCK_INIT;
static sh_ws_link g_link;
static int g_link_on;

typedef struct ws_find_local_ctx {
    const char *id;
    char *folder;
} ws_find_local_ctx;

static int ws_find_local_visit(void *context, const char *folder, const char *name)
{
    ws_find_local_ctx *c = (ws_find_local_ctx *)context;
    char salt[SH_SALT_LEN + 1];
    (void)name;
    if (!c->folder && ws_read_mod_salt(folder, salt) && !_stricmp(salt, c->id)) {
        c->folder = sh_text(folder);
        return 1;
    }
    return 0;
}

/* Compare a local folder's release unit with the published Workshop release unit.
 * Returns 1 when files changed (or local build is dirty), 0 when identical, -1 when unknown. */
static int ws_local_files_changed(const char *id, const char *detail_json)
{
    ws_find_local_ctx fc = { id, NULL };
    char remote_unit[MODNET_HASH_HEX + 1] = "";
    sh_mb_bundle b;
    sh_unit_env env;
    sh_unit u;
    int changed = -1;
    if (!sh_ws_id_valid(id)) return -1;
    (void)sh_ms_walk(ws_find_local_visit, &fc);
    if (!fc.folder) return -1;
    if (detail_json && detail_json[0] == '{') {
        mpj *m = mpj_parse(detail_json, strlen(detail_json));
        const mpj *rels = m ? mpj_get(m, "releases") : NULL;
        const char *ru = NULL;
        if (rels && rels->type == MPJ_ARR && rels->n > 0) ru = ws_str(rels->items[0], "unit");
        if (!ws_hex64(ru)) ru = ws_str(m, "head_unit");
        if (!ws_hex64(ru)) ru = ws_str(m, "unit");
        if (ws_hex64(ru)) strcpy_s(remote_unit, sizeof remote_unit, ru);
        mpj_free(m);
    }
    if (!remote_unit[0]) {
        sh_ws_list l;
        const sh_ws_sub *s;
        if (sh_ws_read(&l) >= 0) {
            s = sh_ws_find(&l, id);
            if (s && ws_hex64(s->head_unit)) strcpy_s(remote_unit, sizeof remote_unit, s->head_unit);
            else if (s && ws_hex64(s->active.unit)) strcpy_s(remote_unit, sizeof remote_unit, s->active.unit);
            sh_ws_list_free(&l);
        }
    }
    if (!remote_unit[0]) {
        free(fc.folder);
        return -1;
    }
    memset(&b, 0, sizeof b);
    if (!sh_mb_load_folder(fc.folder, &b) || b.errors || !sh_salt_valid(b.id, strlen(b.id))) {
        sh_mb_free(&b);
        free(fc.folder);
        return 1;
    }
    {
        char tree[SH_MB_HASH_HEX + 1];
        if (!b.tree[0] || !sh_mb_tree_hash(fc.folder, tree) || strcmp(tree, b.tree) != 0) {
            sh_mb_free(&b);
            free(fc.folder);
            return 1;
        }
    }
    memset(&env, 0, sizeof env);
    env.game = g_unit_game;
    sh_mb_load_file_times(&b, fc.folder);
    memset(&u, 0, sizeof u);
    if (!sh_unit_release(&b, fc.folder, &env, &u, NULL)) changed = 1;
    else {
        changed = strcmp(u.hash, remote_unit) != 0 ? 1 : 0;
        sh_unit_free(&u);
    }
    sh_mb_free(&b);
    free(fc.folder);
    return changed;
}

static char *wsu_folder(const char *key)
{
    const char *mods = sh_ms_root();
    if (!key || !key[0] || strstr(key, "..")) return NULL;
    if ((key[0] && key[1] == ':') || (key[0] == '\\' && key[1] == '\\')) return sh_text(key);
    return mods ? sh_textf("%s\\%s", mods, key) : NULL;
}

/* Unescape \\n, \\t, \\\\ in the tab-delimited release notes and listing description. */
static char *wsu_unescape_notes(const char *in)
{
    size_t n = in ? strlen(in) : 0, i, w = 0;
    char *out = (char *)malloc(n + 1);
    if (!out) return NULL;
    for (i = 0; i < n; i++) {
        if (in[i] == '\\' && i + 1 < n) {
            if (in[i + 1] == 'n') { out[w++] = '\n'; i++; continue; }
            if (in[i + 1] == 't') { out[w++] = '\t'; i++; continue; }
            if (in[i + 1] == '\\') { out[w++] = '\\'; i++; continue; }
        }
        out[w++] = in[i];
    }
    out[w] = 0;
    return out;
}

static unsigned long long wsu_file_size(const char *path)
{
    wchar_t *w = ws_w(path);
    WIN32_FILE_ATTRIBUTE_DATA fad;
    unsigned long long sz = 0;
    if (w && GetFileAttributesExW(w, GetFileExInfoStandard, &fad)) {
        ULARGE_INTEGER u;
        u.LowPart = fad.nFileSizeLow;
        u.HighPart = fad.nFileSizeHigh;
        sz = u.QuadPart;
    }
    free(w);
    return sz;
}

static int wsu_apply_listing(const char *folder, const char *name, const char *description,
                             const char *tags, int *changed, char **why)
{
    sh_mb_bundle build = {0};
    sh_mb_resolver resolver = ws_resolver();
    char salt[SH_SALT_LEN + 1];
    int ok = 0;
    modlibrary_lock();
    __try {
        if (!ws_read_mod_salt(folder, salt)) {
            *why = sh_text("Press Refresh in the Mods tab before publishing.");
        } else {
            int saved = sh_mb_save_listing(folder, name, description, tags, why);
            /* A previous save may have succeeded before its build failed. Never publish the older build. */
            char *retry = saved == 0 ? sh_ms_build_cause(folder) : NULL;
            if (saved == 0 && !retry) ok = 1;
            if (saved > 0 || retry) {
                free(retry);
                *changed = 1;
                ok = sh_mb_build(folder, salt, g_resolver_set ? &resolver : NULL, &build) &&
                     !build.errors && sh_mb_write(&build, folder, why);
                if (ok) (void)sh_ms_note_build(folder, &build);
                else {
                    if (!*why) *why = sh_text("The mod did not build. Press Refresh and check the mod before publishing.");
                    sh_ms_note_build_failure(folder, *why);
                }
            }
        }
    } __finally {
        modlibrary_unlock();
    }
    sh_mb_free(&build);
    if (*changed) sh_cache_local_changed();
    return ok;
}

int sh_ws_ui(int kind, const char *arg, char **message, char **members, int *changed)
{
    char *f[WSU_FIELDS_MAX];
    char *why = NULL;
    size_t nf;
    const char *verb, *id;
    sh_text_buf b = { NULL, 0, 0, 0 };
    int ok = 0, r, complete;
    memset(f, 0, sizeof f);
    nf = wsu_fields(arg, f, WSU_FIELDS_MAX, &complete);
    verb = nf ? f[0] : "";
    id = nf > 1 ? f[1] : "";
    *message = NULL;
    *members = NULL;
    *changed = 0;
    if (!complete) wsu_say(message, "The Workshop request could not be read in full. Try again.");
    else if (kind == SH_WS_UI_READ && !strcmp(verb, "publishProgress")) {
        int active;
        char stage[32], label[128];
        unsigned long long done_b, total_b, done_f, total_f, m_done, m_total;
        AcquireSRWLockShared(&g_pub_prog_lock);
        active = g_pub_prog.active;
        strcpy_s(stage, sizeof stage, g_pub_prog.stage);
        strcpy_s(label, sizeof label, g_pub_prog.label);
        done_b = g_pub_prog.done_bytes;
        total_b = g_pub_prog.total_bytes;
        done_f = g_pub_prog.done_files;
        total_f = g_pub_prog.total_files;
        m_done = g_pub_prog.media_done;
        m_total = g_pub_prog.media_total;
        ReleaseSRWLockShared(&g_pub_prog_lock);
        ws_putf(&b, ",\"progress\":{\"active\":%s,\"stage\":", active ? "true" : "false");
        ws_put_str(&b, stage);
        ws_putf(&b, ",\"doneBytes\":%llu,\"totalBytes\":%llu,\"doneFiles\":%llu,\"totalFiles\":%llu,"
                    "\"mediaDone\":%llu,\"mediaTotal\":%llu,\"label\":",
                done_b, total_b, done_f, total_f, m_done, m_total);
        ws_put_str(&b, label);
        ws_put(&b, "}");
        ok = 1;
    } else if (kind == SH_WS_UI_READ && !strcmp(verb, "sync")) {
        ws_sync_reset_backoff();
        (void)sh_ws_sync_start();
        ws_put(&b, ",\"syncing\":true");
        wsu_say(message, "Checking the Workshop for updates.");
        ok = 1;
    } else if (kind == SH_WS_UI_READ && !strcmp(verb, "list")) {
        char *base = modnet_base_url();
        if (base && base[0]) { ws_put(&b, ",\"store\":"); ws_put_str(&b, base); }
        free(base);
        wsu_list(&b);
        ok = 1;
    } else if (kind == SH_WS_UI_READ && !strcmp(verb, "browse")) {
        char *json = NULL;
        r = ws_browse(id, nf > 2 ? f[2] : NULL, nf > 3 ? f[3] : NULL, nf > 4 ? f[4] : NULL, &json, NULL);
        if (r == MODNET_OK && json && json[0] == '{') {
            char *base = modnet_base_url();
            if (base && base[0]) { ws_put(&b, ",\"store\":"); ws_put_str(&b, base); }
            free(base);
            ws_put(&b, ",\"browse\":");
            ws_put(&b, json);
            ok = 1;
        } else wsu_say(message, "The Workshop could not be reached. Check your connection and try again.");
        free(json);
    } else if (kind == SH_WS_UI_READ && !strcmp(verb, "detail")) {
        char *json = NULL;
        if (!sh_ws_id_valid(id)) wsu_say(message, "That is not a Workshop mod.");
        else {
            r = sh_ws_detail(id, &json, NULL);
            if (r == MODNET_OK && json && json[0] == '{') {
                char *base = modnet_base_url();
                int fc = ws_local_files_changed(id, json);
                if (base && base[0]) { ws_put(&b, ",\"store\":"); ws_put_str(&b, base); }
                free(base);
                ws_put(&b, ",\"detail\":");
                ws_put(&b, json);
                if (fc >= 0) ws_putf(&b, ",\"filesChanged\":%s", fc ? "true" : "false");
                ok = 1;
            } else if (r == MODNET_E_NOT_FOUND) wsu_say(message, "That mod is no longer on the Workshop.");
            else wsu_say(message, "The Workshop could not be reached. Check your connection and try again.");
        }
        free(json);
    } else if (kind == SH_WS_UI_READ && !strcmp(verb, "linkStart")) {
        sh_ws_link l;
        wchar_t whost[MAX_COMPUTERNAME_LENGTH + 1];
        DWORD hn = MAX_COMPUTERNAME_LENGTH + 1;
        char *host = GetComputerNameW(whost, &hn) ? sh_mb_utf8(whost) : NULL;
        if (sh_ws_link_start(host && host[0] ? host : "Desktop PC", &l, NULL, &why) > 0) {
            AcquireSRWLockExclusive(&g_link_lock);
            if (g_link_on) sh_ws_link_free(&g_link);
            g_link = l;
            g_link_on = 1;
            ReleaseSRWLockExclusive(&g_link_lock);
            ws_put(&b, ",\"code\":");
            ws_put_str(&b, l.user_code);
            if (l.verification_uri) {
                ws_put(&b, ",\"url\":");
                ws_put_str(&b, l.verification_uri);
            }
            ws_putf(&b, ",\"opened\":%s,\"interval\":%d", l.browser_opened ? "true" : "false",
                    l.interval > 0 ? l.interval : 5);
            wsu_say(message, l.browser_opened
                ? "Your browser opened the Workshop. Sign in there and confirm this code."
                : "Open the Workshop link page in your browser, sign in, and enter this code.");
            ok = 1;
        } else wsu_say(message, why ? why : "This computer could not be linked. Try again.");
        free(host);
    } else if (kind == SH_WS_UI_READ && !strcmp(verb, "linkPoll")) {
        sh_ws_link l;
        int on;
        AcquireSRWLockShared(&g_link_lock);
        on = g_link_on;
        if (on) {
            l = g_link;
            l.verification_uri = NULL;
        }
        ReleaseSRWLockShared(&g_link_lock);
        if (!on) wsu_say(message, "Press Link this PC to start.");
        else if ((r = sh_ws_link_poll(&l, NULL, &why)) > 0) {
            AcquireSRWLockExclusive(&g_link_lock);
            if (g_link_on) sh_ws_link_free(&g_link);
            g_link_on = 0;
            ReleaseSRWLockExclusive(&g_link_lock);
            ws_put(&b, ",\"linked\":true");
            wsu_say(message, "This computer is linked to your Workshop account.");
            ws_sync_reset_backoff();
            (void)sh_ws_sync_start();
            ok = 1;
        } else if (r == 0) {
            ws_put(&b, ",\"pending\":true");
            ok = 1;
        } else {
            AcquireSRWLockExclusive(&g_link_lock);
            if (g_link_on) sh_ws_link_free(&g_link);
            g_link_on = 0;
            ReleaseSRWLockExclusive(&g_link_lock);
            wsu_say(message, why ? why : "The code expired. Press Link this PC to get a new one.");
        }
    } else if (kind == SH_WS_UI_READ && !strcmp(verb, "unsubscribePreview")) {
        sh_ws_list l;
        const sh_ws_sub *s;
        sh_ws_impacts im;
        memset(&im, 0, sizeof im);
        if (sh_ws_read(&l) < 0 || !(s = sh_ws_find(&l, id)) || !s->subscribed) {
            wsu_say(message, "You are not subscribed to this mod.");
        } else {
            ws_shadows(&l);
            int got = s->shadowed ? 0 : sh_ws_maps_placing(id, &im);
            if (got < 0) wsu_say(message, "Snapmap+ could not read your maps. Try again.");
            else {
                ws_putf(&b, ",\"id\":\"%s\",\"name\":", s->id);
                ws_put_str(&b, s->name);
                if (s->shadowed) ws_put(&b, ",\"shadowed\":true");
                wsu_impacts(&b, "maps", &im);
                ok = 1;
            }
        }
        sh_ws_impacts_free(&im);
        sh_ws_list_free(&l);
    } else if (kind == SH_WS_UI_CHANGE && !strcmp(verb, "subscribe")) {
        if (!sh_ws_id_valid(id)) wsu_say(message, "That is not a Workshop mod.");
        else if ((r = sh_ws_subscribe(id, nf > 2 && f[2][0] ? f[2] : id)) < 0)
            wsu_say(message, "Snapmap+ could not write its record of your mods.");
        else {
            char *line;
            ws_sync_reset_backoff();
            (void)sh_ws_sync_start();
            line = sh_textf("Subscribed to %s. It downloads in the background.", nf > 2 && f[2][0] ? f[2] : "the mod");
            wsu_say(message, line);
            free(line);
            ok = 1;
        }
    } else if (kind == SH_WS_UI_CHANGE && !strcmp(verb, "unsubscribe")) {
        if ((r = sh_ws_unsubscribe(id)) < 0) wsu_say(message, "Snapmap+ could not write its record of your mods.");
        else {
            if (r > 0) (void)sh_ws_sync_start();
            wsu_say(message, r ? "Unsubscribed." : "");
            *changed = r > 0;
            ok = 1;
        }
    } else if (kind == SH_WS_UI_CHANGE && !strcmp(verb, "update")) {
        if (sh_ws_update_now(id, &why) < 0) wsu_say(message, why ? why : "Check for updates and try again.");
        else ok = 1;
    } else if (kind == SH_WS_UI_CHANGE && (!strcmp(verb, "copy") || !strcmp(verb, "edit"))) {
        char *name = NULL;
        r = !strcmp(verb, "copy") ? sh_ws_make_copy(id, &name, &why) : sh_ws_edit_here(id, &name, &why);
        if (r <= 0) wsu_say(message, why ? why : "That could not be done. Try again.");
        else {
            char *line = !strcmp(verb, "copy")
                ? sh_textf("%s is in your mods now, as a mod of your own.", name ? name : "Your copy")
                : sh_textf("%s is in your mods now. Your folder serves instead of the Workshop download.", name ? name : "The mod");
            wsu_say(message, line);
            free(line);
            if (name) { ws_put(&b, ",\"key\":"); ws_put_str(&b, name); }
            *changed = 1;
            ok = 1;
        }
        free(name);
    } else if (kind == SH_WS_UI_CHANGE && !strcmp(verb, "publish")) {
        char *folder = wsu_folder(id);
        char *notes = nf > 3 ? wsu_unescape_notes(f[3]) : sh_text("");
        int editing = nf > 4 && !strcmp(f[4], "@listing");
        char *description = editing && nf >= 8 ? wsu_unescape_notes(f[6]) : NULL;
        size_t first_image = editing ? 8 : 4;
        int manage = editing && first_image < nf && !strcmp(f[first_image], "@media");
        if (manage) first_image++;
        sh_ws_publish_result res;
        size_t mi, planned_imgs = 0;
        unsigned long long media_total_bytes = 0;
        for (mi = first_image; mi < nf; mi++) {
            if (!f[mi][0] || !strncmp(f[mi], "remote:", 7)) continue;
            planned_imgs++;
            media_total_bytes += wsu_file_size(f[mi]);
        }
        ws_pub_prog_begin(editing && nf >= 8 ? f[5] : nf > 2 ? f[2] : "", planned_imgs);
        if (!folder) wsu_say(message, "Choose one of your mods to publish.");
        else if (!notes || (editing && !description)) wsu_say(message, "Could not read the listing. Try publishing again.");
        else if (editing && !wsu_apply_listing(folder, f[5], description, f[7], changed, &why))
            wsu_say(message, why ? why : "Could not save the Workshop listing in mod.json.");
        else if (!sh_ws_publish(folder, nf > 2 ? f[2] : "", notes, NULL, &res, &why))
            wsu_say(message, why ? why : "The mod could not be published. Try again.");
        else {
            size_t total_imgs = 0, uploaded = 0, failed = 0;
            char *first_err = NULL;
            char *line;
            modnet_io mio;
            memset(&mio, 0, sizeof mio);
            mio.progress = ws_pub_prog_upload_cb;
            mio.context = NULL;
            if (planned_imgs > 0) {
                AcquireSRWLockExclusive(&g_pub_prog_lock);
                strcpy_s(g_pub_prog.stage, sizeof g_pub_prog.stage, "screenshots");
                g_pub_prog.done_bytes = 0;
                g_pub_prog.total_bytes = media_total_bytes;
                g_pub_prog.base_bytes = 0;
                g_pub_prog.cur_bytes = 0;
                g_pub_prog.media_done = 0;
                g_pub_prog.media_total = planned_imgs;
                ReleaseSRWLockExclusive(&g_pub_prog_lock);
            }
            total_imgs = planned_imgs;
            if (!ws_sync_media(res.id, f + first_image, nf > first_image ? nf - first_image : 0,
                               manage && !res.resalted, &mio, &uploaded, &first_err)) failed++;
            if (failed && uploaded == total_imgs) {
                line = sh_textf("Published. Screenshot changes could not be saved: %s", first_err ? first_err : "Try again.");
            } else if (total_imgs == 0) {
                line = res.created
                    ? sh_textf("Published to the Workshop.%s",
                               res.resalted ? " Another author already used this mod's identity, so it took a new one." : "")
                    : sh_text("Updated Workshop listing.");
            } else if (failed == 0) {
                line = res.created
                    ? sh_textf("Published to the Workshop (%zu screenshot%s uploaded).%s",
                               uploaded, uploaded == 1 ? "" : "s",
                               res.resalted ? " Another author already used this mod's identity, so it took a new one." : "")
                    : sh_textf("Updated Workshop listing. Uploaded %zu screenshot%s.",
                               uploaded, uploaded == 1 ? "" : "s");
            } else {
                line = res.created
                    ? sh_textf("Published to the Workshop (%zu of %zu screenshots uploaded: %s).",
                               uploaded, total_imgs, first_err ? first_err : "upload failed")
                    : sh_textf("Updated Workshop listing (%zu of %zu screenshots uploaded: %s).",
                               uploaded, total_imgs, first_err ? first_err : "upload failed");
            }
            free(first_err);
            wsu_say(message, line);
            free(line);
            ws_putf(&b, ",\"release\":%lld,\"id\":\"%s\"", res.seq, res.id);
            if (total_imgs > 0) ws_putf(&b, ",\"imagesUploaded\":%zu", uploaded);
            *changed |= res.resalted;
            ok = 1;
        }
        ws_pub_prog_clear();
        free(description);
        free(notes);
        free(folder);
    } else wsu_say(message, "Unknown Workshop request.");
    free(why);
    while (nf) free(f[--nf]);
    if (!*message) *message = sh_text("");
    if (b.oom) { free(b.p); free(*message); *message = NULL; return -1; }
    *members = b.p;
    return ok;
}
